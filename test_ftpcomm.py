"""Tests use Python's stdlib ftplib as a genuine FTP client against the
real server -- not reconstructed protocol messages -- mirroring how
test_fixengine.py validates wire interoperability rather than internals.
"""

import ftplib
import io
import os
import shutil
import tempfile
import time

import pytest

import ftpcomm

_next_port = [21300]


def _make_server(tmp_path, max_connections=32):
    port = _next_port[0]
    _next_port[0] += 1
    config = ftpcomm.FtpServerConfiguration(
        listen_address="127.0.0.1",
        port=port,
        max_connections=max_connections,
        data_port_range_start=41000 + (port - 21300) * 20,
        data_port_range_end=41000 + (port - 21300) * 20 + 19,
        root_storage_directory=str(tmp_path),
    )
    server = ftpcomm.FtpServer(config)
    return server, port


@pytest.fixture
def repo_dir():
    path = tempfile.mkdtemp(prefix="ftpcomm_test_")
    yield path
    shutil.rmtree(path, ignore_errors=True)


def _connect_with_retry(port, attempts=20, delay=0.05):
    client = ftplib.FTP()
    for attempt in range(attempts):
        try:
            client.connect("127.0.0.1", port, timeout=5)
            return client
        except (ConnectionRefusedError, OSError):
            if attempt == attempts - 1:
                raise
            time.sleep(delay)


def test_login_upload_process_download_round_trip(repo_dir):
    server, port = _make_server(repo_dir)
    server.register_user("acme_client", "s3cret", "acme")

    received, sent, errors = [], [], []
    server.on_file_received(received.append)
    server.on_file_sent(sent.append)
    server.on_error(errors.append)

    server.start()
    try:
        client = _connect_with_retry(port)
        client.login("acme_client", "s3cret")

        payload = b"raw data from an external client\n"
        client.storbinary("STOR upload.bin", io.BytesIO(payload))

        assert len(received) == 1
        assert received[0].username == "acme_client"
        assert received[0].size_bytes == len(payload)
        uploaded_path = os.path.join(repo_dir, "inbound", "acme", "upload.bin")
        assert os.path.exists(uploaded_path)
        with open(uploaded_path, "rb") as f:
            assert f.read() == payload

        # Simulate the processing pipeline: inbound -> transform -> outbound.
        outbound_dir = os.path.join(repo_dir, "outbound", "acme")
        os.makedirs(outbound_dir, exist_ok=True)
        with open(os.path.join(outbound_dir, "result.bin"), "wb") as f:
            f.write(payload.upper())

        listing = []
        client.dir(listing.append)
        assert any("result.bin" in line for line in listing)

        buf = io.BytesIO()
        client.retrbinary("RETR result.bin", buf.write)
        assert buf.getvalue() == payload.upper()
        assert len(sent) == 1
        assert sent[0].username == "acme_client"

        client.quit()
        assert errors == []
    finally:
        server.stop()
    assert not server.is_running


def test_bad_password_rejected(repo_dir):
    server, port = _make_server(repo_dir)
    server.register_user("alice", "correct-password", "alice")
    server.start()
    try:
        client = _connect_with_retry(port)
        with pytest.raises(ftplib.error_perm):
            client.login("alice", "wrong-password")
        client.close()
    finally:
        server.stop()


@pytest.mark.parametrize(
    "command,arg",
    [
        ("STOR", "../../etc/evil.txt"),
        ("STOR", "/etc/evil.txt"),
        ("RETR", "../../../etc/passwd"),
    ],
)
def test_path_traversal_rejected(repo_dir, command, arg):
    server, port = _make_server(repo_dir)
    server.register_user("alice", "pw", "alice")
    server.start()
    try:
        client = _connect_with_retry(port)
        client.login("alice", "pw")
        with pytest.raises(ftplib.error_perm) as exc_info:
            if command == "STOR":
                client.storbinary(f"STOR {arg}", io.BytesIO(b"x"))
            else:
                client.retrbinary(f"RETR {arg}", lambda _chunk: None)
        assert "550" in str(exc_info.value)
        client.quit()
    finally:
        server.stop()

    # And confirm nothing actually escaped onto disk anywhere near the repo.
    for dirpath, _dirs, filenames in os.walk(os.path.dirname(repo_dir)):
        assert "evil.txt" not in filenames


def test_multi_user_isolation(repo_dir):
    server, port = _make_server(repo_dir)
    server.register_user("alice", "pw-a", "alice")
    server.register_user("bob", "pw-b", "bob")
    server.start()
    try:
        client_a = _connect_with_retry(port)
        client_a.login("alice", "pw-a")
        client_a.storbinary("STOR secret_a.txt", io.BytesIO(b"alice's data"))

        client_b = _connect_with_retry(port)
        client_b.login("bob", "pw-b")
        client_b.storbinary("STOR secret_b.txt", io.BytesIO(b"bob's data"))

        assert os.path.exists(os.path.join(repo_dir, "inbound", "alice", "secret_a.txt"))
        assert os.path.exists(os.path.join(repo_dir, "inbound", "bob", "secret_b.txt"))
        assert not os.path.exists(os.path.join(repo_dir, "inbound", "bob", "secret_a.txt"))

        os.makedirs(os.path.join(repo_dir, "outbound", "alice"), exist_ok=True)
        with open(os.path.join(repo_dir, "outbound", "alice", "only_alice.txt"), "w") as f:
            f.write("x")

        with pytest.raises(ftplib.error_perm):
            client_b.retrbinary("RETR only_alice.txt", lambda _chunk: None)

        client_a.quit()
        client_b.quit()
    finally:
        server.stop()


def test_max_connections_enforced(repo_dir):
    server, port = _make_server(repo_dir, max_connections=2)
    server.register_user("alice", "pw", "alice")
    server.start()
    try:
        c1 = _connect_with_retry(port)
        c2 = _connect_with_retry(port)
        c3 = ftplib.FTP()
        # 421 is a transient/temporary error per RFC 959, which ftplib
        # correctly surfaces as error_temp (not error_perm, which is 5xx).
        with pytest.raises(ftplib.error_temp) as exc_info:
            c3.connect("127.0.0.1", port, timeout=5)
        assert "421" in str(exc_info.value)
        c1.close()
        c2.close()
    finally:
        server.stop()


def test_pre_auth_commands_rejected(repo_dir):
    server, port = _make_server(repo_dir)
    server.register_user("alice", "pw", "alice")
    server.start()
    try:
        client = _connect_with_retry(port)
        with pytest.raises(ftplib.error_perm):
            client.dir()
        client.quit()
    finally:
        server.stop()


def test_stop_returns_promptly_with_active_sessions(repo_dir):
    server, port = _make_server(repo_dir)
    server.register_user("alice", "pw", "alice")
    server.start()
    client = _connect_with_retry(port)
    client.login("alice", "pw")
    # Deliberately leave the client connected (no QUIT) when stop() runs,
    # to exercise the forced-shutdown path, not just the graceful one.

    start = time.monotonic()
    server.stop()
    elapsed = time.monotonic() - start

    assert not server.is_running
    assert elapsed < 5.0
    client.close()
