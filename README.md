# py-lib-with-c

Three examples of Python libraries backed by compiled extensions, all
compiled automatically as part of the normal packaging build — no manual
compile step, no separate build script to remember to run:

| Package | Language | Binding tool | What it demonstrates |
|---|---|---|---|
| [`string_utils`](#string_utils) | C | [cffi](https://cffi.readthedocs.io/) (API mode) | The simplest way to wrap a handful of C functions for Python. |
| [`fixengine`](#fixengine) | C++ | [pybind11](https://pybind11.readthedocs.io/) | Real classes, a background I/O thread, Python callbacks invoked from C++, and proper exception translation. |
| [`ftpcomm`](#ftpcomm) | C++ | [pybind11](https://pybind11.readthedocs.io/) | A multi-client server (not a single session): per-connection threads, a security-critical sandboxing layer, and the same GIL-safe callback pattern reused across a second, independent extension. |

## Requirements

- Python >= 3.13
- A C/C++ compiler toolchain (`cc`/`gcc`/`clang`) available on `PATH`
- [`uv`](https://docs.astral.sh/uv/) for dependency management and builds
- **Linux or macOS only.** `fixengine` and `ftpcomm` use raw POSIX sockets
  (`<sys/socket.h>`, `<poll.h>`, `pthread`) directly with no Windows
  portability shim; `string_utils` is cross-platform but has not been
  built/tested on Windows here.

## Setup

```bash
uv sync --dev
```

This resolves dependencies into `.venv` and builds all three extensions as
part of the package build:

- `string_utils._string_ops` via `setup.py`'s `cffi_modules` (see
  `src/string_utils/_build.py`).
- `fixengine._fixengine` and `ftp_comm_core` (the compiled module backing
  `ftpcomm`) via `setuptools.Extension` entries in `setup.py`'s
  `ext_modules`, both compiled with `-std=c++17 -pthread`.

All three extensions are declared in the same `setup.py` call and build
side-by-side without conflict; `pybind11` and `cffi` are build-time-only
requirements (`[build-system] requires` in `pyproject.toml`) — only `cffi`
remains a runtime dependency, because the cffi-generated extension needs
the `_cffi_backend` module at import time. `fixengine` and `ftpcomm` have
no runtime Python dependency at all.

If you change any `.c`/`.h`/`.cpp` source and the extension doesn't seem to
rebuild, force it:

```bash
rm -rf build src/*.egg-info
uv sync --dev --reinstall-package py-lib-with-c
```

## Project layout

```
src/
  string_utils/
    string_ops.c, string_ops.h   # word_count, reverse, is_palindrome
    _build.py                    # cffi build script (API mode)
    __init__.py                  # Python-facing API
  fixengine/
    message.h, message.cpp       # FIX wire encode/decode (BodyLength + checksum)
    session.h, session.cpp       # FixSession state machine + background I/O thread
    bindings.cpp                 # pybind11 module: classes, callbacks, exceptions
    __init__.py                  # re-exports the compiled extension's API
  ftpcomm/
    sandbox.h, sandbox.cpp       # path-traversal-safe sandboxing (security-critical)
    server.h, server.cpp         # FtpServerConfiguration, FtpServer: accept loop, user registry
    session.h, session.cpp       # FtpSession: per-connection command state machine
    bindings.cpp                 # pybind11 module, compiled as top-level `ftp_comm_core`
    __init__.py                  # `import ftp_comm_core`, re-exported as `ftpcomm.*`
  py_lib_with_c/
    __init__.py                  # `py-lib-with-c` CLI, demonstrates string_utils
examples/
  fix_demo.py                    # standalone runnable fixengine demo
  fix_blotter_gui.py             # live Tk grid of FIX wire traffic (mini blotter)
  ftp_repository_manager.py      # ftpcomm orchestration script (accounts, pipeline, SIGINT)
test_string_utils.py
test_fixengine.py
test_ftpcomm.py
setup.py                         # cffi_modules + ext_modules (the actual C/C++ build)
pyproject.toml                   # project metadata, build-system, [project.scripts]
MANIFEST.in                      # ensures .c/.h/.cpp sources ship in the sdist
```

## `string_utils`

C functions (`word_count`, `reverse`, `is_palindrome`) compiled once at
package-build time into a real C extension module — no `dlopen`, no
separate compile step at import time.

```python
import string_utils

string_utils.word_count("hello world")     # 2
string_utils.reverse("hello")              # "olleh"
string_utils.is_palindrome("racecar")      # True
```

A small CLI wraps it:

```bash
uv run py-lib-with-c "A man a plan a canal Panama"
```

## `fixengine`

A small **FIX 4.2 session-layer engine**, written in C++, wrapped for
Python with pybind11. One `FixSession` class plays either role:

- **Initiator** — connects out and sends orders.
- **Acceptor** — listens, accepts one connection, and receives orders.

Supported message types: `Logon (A)`, `Heartbeat (0)`, `TestRequest (1)`,
`Logout (5)`, `NewOrderSingle (D)`, `ExecutionReport (8)`.

### Quick example

See [`examples/fix_demo.py`](examples/fix_demo.py) for a complete, runnable
version of this:

```bash
uv run python examples/fix_demo.py
```

```python
import threading
import fixengine

acceptor = fixengine.FixSession(fixengine.Role.Acceptor, "VENUE", "TRADER", 30)
initiator = fixengine.FixSession(fixengine.Role.Initiator, "TRADER", "VENUE", 30)

acceptor.on_new_order_single(lambda order: acceptor.send_execution_report(
    fixengine.ExecutionReport(
        order_id="1", cl_ord_id=order.cl_ord_id, exec_id="1",
        exec_type="F", ord_status="2", symbol=order.symbol, side=order.side,
        cum_qty=order.order_qty, avg_px=order.price,
    )
))
initiator.on_execution_report(lambda report: print("filled:", report))

threading.Thread(target=acceptor.accept, args=(5000,)).start()
initiator.connect("127.0.0.1", 5000)  # blocks until Logon completes

initiator.send_new_order_single(
    fixengine.NewOrderSingle(cl_ord_id="1", symbol="AAPL", side="1", order_qty=100, price=150.0)
)
```

### API surface

- `FixSession(role, sender_comp_id, target_comp_id, heartbeat_interval_sec=30)`
  — `role` is `fixengine.Role.Initiator` or `.Acceptor`.
- `session.connect(host, port)` / `session.accept(port)` — block until the
  Logon handshake completes, then start the background I/O thread. Blocking
  socket calls release the GIL, so other Python threads (including another
  session in the same process) keep running while these block.
- `session.send_new_order_single(order)`, `session.send_execution_report(report)`,
  `session.logout(text="")` — safe to call from any thread.
- `session.close()` — shuts the connection down and joins the background
  thread (blocks; also releases the GIL).
- `session.state` — a `fixengine.State` enum value.
- Event callbacks, invoked from the background I/O thread: `on_logon(fn)`,
  `on_logout(fn)`, `on_new_order_single(fn)`, `on_execution_report(fn)`,
  `on_session_error(fn)`.
- `session.on_raw_message(fn)` — `fn(direction, raw)` fires for every
  complete FIX message actually sent (`direction="SENT"`) or received
  (`"RECV"`), with the exact wire bytes. `raw` uses the real SOH (`0x01`)
  field delimiter, not `"|"` — pass it through `fixengine.format_wire(raw)`
  to render it for display (substitutes SOH with `|`, a common FIX-tooling
  convention; it does not change what's actually on the wire). See
  `examples/fix_demo.py --verbose`, or the live grid below.
- `NewOrderSingle(cl_ord_id, symbol, side, order_qty, ord_type="2", price=0.0)`
  and `ExecutionReport(order_id, cl_ord_id, exec_id, exec_type, ord_status,
  symbol, side, last_shares=0.0, last_px=0.0, leaves_qty=0.0, cum_qty=0.0,
  avg_px=0.0)` — plain attribute-bearing objects (`side`/`ord_type`/
  `exec_type`/`ord_status` are single-character FIX codes, e.g. `"1"` =
  Buy, `"2"` = Sell/Limit).
- `FixSessionError` — raised for protocol violations (bad checksum, bad
  BodyLength, a missing required field, a sequence gap, a heartbeat
  timeout, sending while not `Active`, ...). A real Python exception, not
  an error code.
- `FixMessage` — the raw encode/decode layer (`set`/`get`/`has`, `.encode(...)`,
  `.parse(raw)`), exposed mainly so it can be unit-tested directly without
  a socket; not needed for normal use.

### Design notes and scope

This is intentionally a teaching example of the harder parts of wrapping
C/C++ for Python, not a production FIX engine:

- **One background thread per session** does all the socket I/O
  (`poll()`/`recv()`) after the initial Logon handshake, which itself runs
  synchronously on the calling thread.
- **GIL discipline** is the central technique on display: `connect`,
  `accept`, and `close` release the GIL (`py::call_guard<gil_scoped_release>`)
  because they block; every Python callback is invoked from the background
  thread (which never holds the GIL on its own) through a wrapper that
  acquires it first and routes any Python-side exception through
  `on_session_error` instead of crashing the thread.
- **Sequence numbers are tracked but not recovered.** Any gap between
  expected and received `MsgSeqNum` is a hard session error and tears the
  connection down — there's no `ResendRequest`/`SequenceReset` gap-fill
  logic (out of scope by design; see the "Full recovery" option not taken
  during planning).
- **One connection per `FixSession`.** `accept()` takes exactly one inbound
  connection and stops listening.
- **`close()` vs. garbage collection:** call `session.close()` explicitly
  for a synchronous, deadlock-free shutdown. The destructor deliberately
  does *not* join the background thread (only detaches it) — joining from
  a destructor that might run while Python's garbage collector holds the
  GIL could deadlock against a background thread blocked trying to
  re-acquire that same GIL to run a callback.

### Live message blotter (`examples/fix_blotter_gui.py`)

```bash
uv run python examples/fix_blotter_gui.py
```

A mini Tk grid, in the spirit of an ION/Fidessa order blotter: runs the
8-symbol buy-10/sell-3 demo scenario and shows every FIX message actually
sent/received, live, as it happens — no file round-trip. Click a row to see
its full raw wire message (SOH shown as `|`) in the detail pane below the
grid.

This is also the reference example for consuming `on_raw_message` safely:
Tk is not thread-safe, so the background trading thread only ever pushes
`(who, direction, raw)` tuples onto a `queue.Queue`; all `Treeview` updates
happen on the main thread via `root.after()` polling that queue.

## `ftpcomm`

A small **FTP file-repository server**, written in C++, wrapped for
Python with pybind11. Unlike `fixengine` (a single peer-to-peer session),
`FtpServer` is a real multi-client server: one background thread runs the
accept loop, and each accepted connection gets its own `FtpSession`
thread.

Supported commands: `USER`, `PASS`, `SYST`, `TYPE`, `PASV`, `PORT`,
`LIST`, `STOR`, `RETR`, `QUIT`. There is **no `CWD`/virtual-filesystem
concept** — `STOR` always writes into the authenticated client's sandboxed
*inbound* folder, `LIST`/`RETR` always read from its sandboxed *outbound*
folder, matching the upload/process/download repository workflow this
server is built around.

### Quick example

See [`examples/ftp_repository_manager.py`](examples/ftp_repository_manager.py)
for a complete, runnable version of this — registers client accounts,
wires a mock "processing pipeline" to `on_file_received`, self-drives one
real upload via `ftplib` so the whole flow is visible on startup, and
handles `SIGINT` for a clean shutdown:

```bash
uv run python examples/ftp_repository_manager.py
```

```python
import ftpcomm

config = ftpcomm.FtpServerConfiguration(
    listen_address="127.0.0.1", port=2121,
    data_port_range_start=30000, data_port_range_end=30100,
    root_storage_directory="./repository",
)
server = ftpcomm.FtpServer(config)
server.register_user("client_alpha", "alpha-secret", "alpha")

server.on_file_received(lambda event: print(f"{event.username} uploaded {event.absolute_path}"))
server.on_file_sent(lambda event: print(f"{event.username} downloaded {event.absolute_path}"))

server.start()   # spawns its own background accept-loop thread and returns
...
server.stop()    # blocks until every background thread has been joined
```

Any standard FTP client works against it — the test suite drives it with
Python's stdlib `ftplib` rather than reconstructed protocol messages.

### API surface

- `FtpServerConfiguration(listen_address="0.0.0.0", port=2121, max_connections=32, data_port_range_start=30000, data_port_range_end=30100, root_storage_directory="./repository")`
  — mutable; fields can be read/written directly too.
- `server.register_user(username, password, isolated_subfolder)` —
  immediately creates `root_storage_directory/inbound/{isolated_subfolder}`
  and `.../outbound/{isolated_subfolder}` on disk.
- `server.start()` / `server.stop()` — both release the GIL. `start()`
  binds/listens and spawns the accept loop, then returns; `stop()` signals
  every background thread and blocks until all of them (accept loop + every
  active session) have been joined.
- `server.is_running` — read-only property.
- `server.on_file_received(fn)` / `server.on_file_sent(fn)` — `fn(event)`
  fires (from a session's background thread) when a `STOR`/`RETR`
  completes successfully; `event` is a `FileEvent(username,
  absolute_path, size_bytes)`.
- `server.on_error(fn)` — `fn(message)` fires on session-level failures
  instead of them being silently swallowed.

### Design notes and scope

Like `fixengine`, this is a teaching/internal-tool-grade implementation,
not a production or internet-facing FTP server:

- **Plain FTP has no transport encryption.** Credentials and data travel
  in clear text on the wire — a protocol-level limitation, not something
  fixable here short of wrapping it in FTPS/TLS, which is out of scope.
  Registered passwords are still salted-and-hashed *at rest* in server
  memory (not a cryptographic hash — this repo has no crypto dependency —
  just avoiding keeping raw passwords sitting around), but that doesn't
  change what's exposed on the wire.
- **Sandboxing (`src/ftpcomm/sandbox.cpp`) is the security-critical piece.**
  Every `LIST`/`STOR`/`RETR` path argument is resolved with two combined
  defenses: pure lexical normalization (collapses `../` traversal
  syntactically, even against files that don't exist yet, e.g. a new
  `STOR` target) followed by filesystem canonicalization (resolves
  symlinks in whatever portion of the path actually exists on disk, so a
  symlink planted inside the sandbox can't be used to escape it), then a
  component-wise (not naive string) prefix check against the sandboxed
  root. Covered directly by dedicated path-traversal and symlink-escape
  tests.
- **Thread-per-connection, not a single-reactor event loop.** Each
  accepted control connection blocks on its own thread for its own
  command loop and any data transfer; `max_connections` caps concurrent
  sessions (further connections get `421` and are closed immediately).
- **Shutdown reuses the exact lesson learned in `fixengine`:** waking a
  thread blocked in `accept()`/`poll()`/`recv()` requires `shutdown()`
  before `close()` on that fd — `close()` alone doesn't reliably do it —
  and `stop()` does this for the listening socket and every active
  session before joining their threads.

## Testing

```bash
uv run pytest -v
```

`test_string_utils.py` covers the C extension; `test_fixengine.py` covers
`FixMessage` encode/parse/checksum validation directly, plus a full
threaded Acceptor+Initiator loopback integration test (Logon → order →
fill → Logout); `test_ftpcomm.py` drives the server with a real `ftplib`
client — login/upload/process/download, path-traversal and symlink-escape
rejection, multi-user isolation, `max_connections` enforcement, and a
bounded-time `stop()` check with an active session still connected.

## Building a distributable wheel

```bash
uv build
```

produces a wheel in `dist/` containing all three compiled extensions,
ready to `pip install` on a machine without a compiler.
