"""Orchestrates the FTP COMM repository server as a centralized file
repository: registers mock API client accounts (each mapped to its own
sandboxed inbound/outbound folders), wires a mock "processing pipeline" to
on_file_received, exposes a simulated "API endpoint" check for processed
files, and demonstrates the full upload -> process -> outbound -> alert
flow by driving one real upload via ftplib on startup.

Run with:
    uv run python examples/ftp_repository_manager.py

Then Ctrl+C for a graceful shutdown -- the server's background threads are
signalled and joined before the process exits (no hang).
"""

import ftplib
import io
import logging
import os
import signal
import sys
import threading
import time

import ftpcomm

logging.basicConfig(level=logging.INFO, format="%(asctime)s [%(levelname)s] %(message)s")
log = logging.getLogger("ftp_repository_manager")

REPO_ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "repository")
LISTEN_PORT = 2121

# Mock API clients this repository serves, each mapped to a distinct
# isolated inbound/outbound subfolder (register_user() creates both).
CLIENTS = {
    "client_alpha": {"password": "alpha-secret", "subfolder": "alpha"},
    "client_beta": {"password": "beta-secret", "subfolder": "beta"},
}


def processing_pipeline(event: ftpcomm.FileEvent) -> None:
    """Mock 'Processing Pipeline': reads the uploaded file, transforms it,
    and drops a processed result directly into that client's outbound
    folder. A real system might parse/validate the payload and run a
    model; here it just uppercases the content and adds a header, to
    demonstrate the on_file_received -> outbound wiring.
    """
    log.info("processing upload from %s: %s (%d bytes)",
              event.username, event.absolute_path, event.size_bytes)
    try:
        with open(event.absolute_path, "rb") as f:
            raw = f.read()
    except OSError as e:
        log.error("failed to read uploaded file %s: %s", event.absolute_path, e)
        return

    processed = b"PROCESSED:\n" + raw.upper()

    subfolder = CLIENTS[event.username]["subfolder"]
    outbound_dir = os.path.join(REPO_ROOT, "outbound", subfolder)
    os.makedirs(outbound_dir, exist_ok=True)
    result_path = os.path.join(outbound_dir, f"processed_{os.path.basename(event.absolute_path)}")
    with open(result_path, "wb") as f:
        f.write(processed)

    log.info("processing complete for %s -> %s", event.username, result_path)


def on_file_sent(event: ftpcomm.FileEvent) -> None:
    log.info("delivered %s to %s (%d bytes)", event.absolute_path, event.username, event.size_bytes)


def on_server_error(message: str) -> None:
    log.warning("server error: %s", message)


def check_for_processed_file(username: str, filename: str) -> bool:
    """Simulates a client-facing API endpoint: "is my processed file ready
    yet?" This checks the outbound folder directly since it shares a
    filesystem with the server here, but stands in for whatever real check
    a production API would perform (e.g. querying a database row the
    pipeline updates)."""
    subfolder = CLIENTS[username]["subfolder"]
    path = os.path.join(REPO_ROOT, "outbound", subfolder, filename)
    exists = os.path.isfile(path)
    if exists:
        log.info("ALERT for %s: processed file ready at %s", username, path)
    else:
        log.info("no processed file yet for %s at %s", username, path)
    return exists


def run_self_demo(port: int) -> None:
    """Drives one real upload through the real server via ftplib, so the
    full upload -> process -> outbound -> alert flow is visible even when
    this script is run non-interactively."""
    time.sleep(0.3)
    try:
        client = ftplib.FTP()
        client.connect("127.0.0.1", port, timeout=5)
        client.login("client_alpha", CLIENTS["client_alpha"]["password"])
        payload = b"raw trade file contents from client_alpha\n"
        client.storbinary("STOR trades.csv", io.BytesIO(payload))
        client.quit()
    except Exception:
        log.exception("self-demo upload failed")
        return

    for _ in range(30):
        if check_for_processed_file("client_alpha", "processed_trades.csv"):
            return
        time.sleep(0.1)
    log.warning("self-demo: processed file never appeared within timeout")


def main() -> None:
    os.makedirs(REPO_ROOT, exist_ok=True)

    config = ftpcomm.FtpServerConfiguration(
        listen_address="127.0.0.1",
        port=LISTEN_PORT,
        max_connections=32,
        data_port_range_start=30000,
        data_port_range_end=30100,
        root_storage_directory=REPO_ROOT,
    )
    server = ftpcomm.FtpServer(config)

    for username, info in CLIENTS.items():
        server.register_user(username, info["password"], info["subfolder"])
        log.info("registered client %s -> inbound/outbound %s", username, info["subfolder"])

    # Registered before start(), per FtpServer's documented convention:
    # callbacks are read without a lock from session threads.
    server.on_file_received(processing_pipeline)
    server.on_file_sent(on_file_sent)
    server.on_error(on_server_error)

    log.info("starting FTP COMM server on %s:%d", config.listen_address, config.port)
    server.start()  # spawns its own background accept-loop thread and returns
    log.info("server running (repository root: %s)", REPO_ROOT)

    shutdown_event = threading.Event()

    def handle_sigint(_signum, _frame):
        log.info("SIGINT received, shutting down...")
        shutdown_event.set()

    signal.signal(signal.SIGINT, handle_sigint)

    threading.Thread(target=run_self_demo, args=(LISTEN_PORT,), daemon=True).start()

    log.info("waiting for Ctrl+C to shut down...")
    while not shutdown_event.is_set():
        shutdown_event.wait(timeout=0.5)

    server.stop()  # blocks until every background thread has been joined
    log.info("server stopped cleanly")


if __name__ == "__main__":
    sys.exit(main())
