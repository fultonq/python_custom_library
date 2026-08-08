import threading
import time

import pytest

import fixengine


def _connect_with_retry(session, host, port, attempts=20, delay=0.05):
    # accept() runs on its own thread and needs a moment to reach listen()
    # before the socket at `port` will accept connections; retry rather
    # than sleep-and-hope.
    for attempt in range(attempts):
        try:
            session.connect(host, port)
            return
        except fixengine.FixSessionError:
            if attempt == attempts - 1:
                raise
            time.sleep(delay)


def test_message_encode_parse_round_trip():
    msg = fixengine.FixMessage()
    msg.set(98, "0")
    msg.set(108, "30")
    wire = msg.encode("A", "INITIATOR", "ACCEPTOR", 1)

    parsed = fixengine.FixMessage.parse(wire)
    assert parsed.get(35) == "A"
    assert parsed.get(49) == "INITIATOR"
    assert parsed.get(56) == "ACCEPTOR"
    assert parsed.get(34) == "1"
    assert parsed.get(98) == "0"
    assert parsed.get(108) == "30"
    assert parsed.has(999) is False


def test_message_parse_rejects_bad_checksum():
    msg = fixengine.FixMessage()
    msg.set(98, "0")
    wire = msg.encode("A", "INITIATOR", "ACCEPTOR", 1)
    # Flip the last checksum digit before the trailing SOH.
    corrupted = wire[:-2] + ("0" if wire[-2] != "0" else "1") + wire[-1]

    with pytest.raises(fixengine.FixSessionError):
        fixengine.FixMessage.parse(corrupted)


def test_message_get_missing_tag_raises():
    msg = fixengine.FixMessage()
    with pytest.raises(fixengine.FixSessionError):
        msg.get(999)


def _run_round_trip(port: int) -> tuple[list, "fixengine.FixSession", "fixengine.FixSession"]:
    acceptor = fixengine.FixSession(fixengine.Role.Acceptor, "ACCEPTOR", "INITIATOR", 2)
    initiator = fixengine.FixSession(fixengine.Role.Initiator, "INITIATOR", "ACCEPTOR", 2)

    events: list = []
    fill_received = threading.Event()
    logout_events = threading.Event()
    both_logged_out = {"acceptor": False, "initiator": False}

    def on_new_order(order):
        events.append(("order", order.cl_ord_id, order.symbol, order.order_qty))
        report = fixengine.ExecutionReport(
            order_id="ORD-1",
            cl_ord_id=order.cl_ord_id,
            exec_id="EXEC-1",
            exec_type="F",
            ord_status="2",
            symbol=order.symbol,
            side=order.side,
            last_shares=order.order_qty,
            last_px=order.price,
            cum_qty=order.order_qty,
            avg_px=order.price,
        )
        acceptor.send_execution_report(report)

    def on_fill(report):
        events.append(("fill", report.exec_id, report.cum_qty, report.avg_px))
        fill_received.set()

    def on_logout(who):
        both_logged_out[who] = True
        if all(both_logged_out.values()):
            logout_events.set()

    acceptor.on_new_order_single(on_new_order)
    acceptor.on_logout(lambda: on_logout("acceptor"))
    initiator.on_execution_report(on_fill)
    initiator.on_logout(lambda: on_logout("initiator"))
    acceptor.on_session_error(lambda e: events.append(("acceptor_error", e)))
    initiator.on_session_error(lambda e: events.append(("initiator_error", e)))

    acceptor_thread = threading.Thread(target=acceptor.accept, args=(port,))
    acceptor_thread.start()
    _connect_with_retry(initiator, "127.0.0.1", port)
    acceptor_thread.join(timeout=5)

    assert acceptor.state == fixengine.State.Active
    assert initiator.state == fixengine.State.Active

    order = fixengine.NewOrderSingle(
        cl_ord_id="CLORD-1", symbol="AAPL", side="1", order_qty=100, ord_type="2", price=150.25
    )
    initiator.send_new_order_single(order)

    assert fill_received.wait(timeout=5), "never received ExecutionReport"

    initiator.logout("done")
    assert logout_events.wait(timeout=5), "logout handshake did not complete on both sides"

    return events, acceptor, initiator


def test_session_logon_order_fill_logout_round_trip():
    events, acceptor, initiator = _run_round_trip(34901)
    try:
        assert events[0] == ("order", "CLORD-1", "AAPL", 100.0)
        assert events[1][:2] == ("fill", "EXEC-1")
        assert events[1][2] == 100.0  # cum_qty
        assert events[1][3] == 150.25  # avg_px
        assert not any(e[0].endswith("_error") for e in events)
    finally:
        initiator.close()
        acceptor.close()


def test_send_before_active_raises():
    session = fixengine.FixSession(fixengine.Role.Initiator, "A", "B", 30)
    order = fixengine.NewOrderSingle(cl_ord_id="x", symbol="AAPL", side="1", order_qty=1)
    with pytest.raises(fixengine.FixSessionError):
        session.send_new_order_single(order)


def test_format_wire_substitutes_soh_for_display_only():
    raw = "8=FIX.4.2\x019=5\x0135=A\x0110=000\x01"
    assert fixengine.format_wire(raw) == "8=FIX.4.2|9=5|35=A|10=000|"
    # The helper is purely cosmetic: it must not touch the real bytes.
    assert "\x01" in raw


def test_on_raw_message_reports_real_wire_bytes():
    acceptor = fixengine.FixSession(fixengine.Role.Acceptor, "ACCEPTOR", "INITIATOR", 30)
    initiator = fixengine.FixSession(fixengine.Role.Initiator, "INITIATOR", "ACCEPTOR", 30)

    acceptor_wire: list[tuple[str, str]] = []
    initiator_wire: list[tuple[str, str]] = []
    acceptor.on_raw_message(lambda direction, raw: acceptor_wire.append((direction, raw)))
    initiator.on_raw_message(lambda direction, raw: initiator_wire.append((direction, raw)))

    port = 34902
    acceptor_thread = threading.Thread(target=acceptor.accept, args=(port,))
    acceptor_thread.start()
    _connect_with_retry(initiator, "127.0.0.1", port)
    acceptor_thread.join(timeout=5)

    try:
        # Logon handshake: one SENT + one RECV on each side, and the bytes
        # must be the real SOH-delimited wire format, not "|"-delimited.
        assert ("SENT", initiator_wire[0][1]) == initiator_wire[0]
        assert "\x01" in initiator_wire[0][1]
        assert "|" not in initiator_wire[0][1]
        assert initiator_wire[0][1].startswith("8=FIX.4.2\x01")

        assert acceptor_wire[0][0] == "RECV"
        assert acceptor_wire[0][1] == initiator_wire[0][1]  # exact bytes match on both ends

        assert acceptor_wire[1][0] == "SENT"
        assert initiator_wire[1] == ("RECV", acceptor_wire[1][1])

        # And it must parse back cleanly through the real validation path.
        parsed = fixengine.FixMessage.parse(initiator_wire[0][1])
        assert parsed.get(35) == "A"
    finally:
        initiator.close()
        acceptor.close()
