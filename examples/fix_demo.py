"""Standalone demo of the fixengine Python wrapper around the C++ FIX 4.2 engine.

Runs an Acceptor ("VENUE") and an Initiator ("TRADER") in the same process
over a loopback TCP connection: Logon handshake, one NewOrderSingle sent by
the trader, a simulated fill sent back by the venue, then a clean Logout.

Run with:
    uv run python examples/fix_demo.py
    uv run python examples/fix_demo.py --verbose   # also print raw wire traffic
"""

import argparse
import sys
import threading
import time

import fixengine


def _wire_logger(who: str):
    def _log(direction: str, raw: str) -> None:
        # format_wire() substitutes the real SOH (0x01) delimiter with '|'
        # purely for display -- the bytes actually sent/received use SOH.
        print(f"[wire {who:<6} {direction}] {fixengine.format_wire(raw)}")

    return _log


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--verbose", "-v", action="store_true",
        help="also print every raw FIX message actually sent/received on the wire",
    )
    args = parser.parse_args()

    port = 5000
    heartbeat_interval_sec = 30

    acceptor = fixengine.FixSession(fixengine.Role.Acceptor, "VENUE", "TRADER", heartbeat_interval_sec)
    initiator = fixengine.FixSession(fixengine.Role.Initiator, "TRADER", "VENUE", heartbeat_interval_sec)

    if args.verbose:
        acceptor.on_raw_message(_wire_logger("venue"))
        initiator.on_raw_message(_wire_logger("trader"))

    fill_received = threading.Event()
    logout_complete = threading.Event()

    # --- Venue (acceptor) side: on each incoming order, simulate an
    # immediate full fill and send back an ExecutionReport. ---
    def on_new_order(order: fixengine.NewOrderSingle) -> None:
        print(f"[venue]  received order: cl_ord_id={order.cl_ord_id} "
              f"{order.symbol} qty={order.order_qty} px={order.price}")
        report = fixengine.ExecutionReport(
            order_id="VENUE-ORD-1",
            cl_ord_id=order.cl_ord_id,
            exec_id="VENUE-EXEC-1",
            exec_type="F",       # Trade/Fill
            ord_status="2",      # Filled
            symbol=order.symbol,
            side=order.side,
            last_shares=order.order_qty,
            last_px=order.price,
            cum_qty=order.order_qty,
            avg_px=order.price,
        )
        acceptor.send_execution_report(report)
        print(f"[venue]  sent fill: exec_id={report.exec_id}")

    # --- Trader (initiator) side: record the fill. ---
    def on_execution_report(report: fixengine.ExecutionReport) -> None:
        print(f"[trader] received fill: exec_id={report.exec_id} "
              f"cum_qty={report.cum_qty} avg_px={report.avg_px}")
        fill_received.set()

    def on_logout(who: str) -> None:
        print(f"[{who}] logout complete")
        if who == "trader":
            logout_complete.set()

    acceptor.on_logon(lambda: print("[venue]  logon complete"))
    initiator.on_logon(lambda: print("[trader] logon complete"))
    acceptor.on_new_order_single(on_new_order)
    initiator.on_execution_report(on_execution_report)
    acceptor.on_logout(lambda: on_logout("venue"))
    initiator.on_logout(lambda: on_logout("trader"))
    acceptor.on_session_error(lambda e: print(f"[venue]  session error: {e}"))
    initiator.on_session_error(lambda e: print(f"[trader] session error: {e}"))

    print(f"starting venue acceptor on port {port}...")
    acceptor_thread = threading.Thread(target=acceptor.accept, args=(port,))
    acceptor_thread.start()
    time.sleep(0.2)  # give the acceptor a moment to reach listen()

    print("trader connecting...")
    initiator.connect("127.0.0.1", port)
    acceptor_thread.join()

    order = fixengine.NewOrderSingle(
        cl_ord_id="CL-1", symbol="AAPL", side="1", order_qty=100, ord_type="2", price=150.25,
    )
    print(f"[trader] sending order: {order.symbol} qty={order.order_qty} px={order.price}")
    initiator.send_new_order_single(order)

    if not fill_received.wait(timeout=5):
        print("ERROR: never received a fill", file=sys.stderr)
        sys.exit(1)

    print("[trader] logging out...")
    initiator.logout("done trading")
    logout_complete.wait(timeout=5)

    initiator.close()
    acceptor.close()
    print("demo complete.")


if __name__ == "__main__":
    main()
