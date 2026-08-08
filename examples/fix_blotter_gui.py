"""A mini live FIX message blotter, Tk-based, in the spirit of an ION/Fidessa
order grid: every raw FIX message actually sent/received during a trading
session shows up as a new row, live, as it happens.

No file round-trip: FixSession.on_raw_message() fires on the background I/O
thread, which only ever pushes (timestamp, who, direction, raw) tuples onto
a thread-safe queue.Queue -- Tk itself is not thread-safe, so all widget
updates happen on the main thread via Tk's own after() polling loop, which
drains the queue and inserts rows.

Run with:
    uv run python examples/fix_blotter_gui.py
"""

import queue
import threading
import time
import tkinter as tk
from tkinter import ttk

import fixengine

MSG_TYPE_NAMES = {
    "A": "Logon", "0": "Heartbeat", "1": "TestRequest", "5": "Logout",
    "D": "NewOrderSingle", "8": "ExecutionReport",
}

# Row color by MsgType, loosely matching common blotter conventions:
# admin traffic muted grey, new orders blue, fills green.
MSG_TYPE_COLORS = {
    "A": "#888888", "0": "#bbbbbb", "1": "#bbbbbb", "5": "#888888",
    "D": "#1a56db", "8": "#15803d",
}

SIDE_NAMES = {"1": "Buy", "2": "Sell"}

# Nominal demo prices only (not real market data).
SYMBOLS = {
    "AMZN": 178.25, "AAPL": 227.50, "TSLA": 248.10, "NDVIA": 135.40, "TGT": 223.4, "BBY" : 82,
    "ORCL": 168.75, "BRK": 465.00, "WMT": 92.30, "MSFT": 425.60, "DG" : 241.3, "DLTR" : 130.90,
    "BLK" : 1136.39, "C" : 135.00, "JPM": 357.52, "IBM": 237.28, "META" : 592.10, "XOM" : 153.04,
    "COIN" : 153.60

}
BUY_QTY = 15
SELL_QTY = 6
PORT = 34750


class FixBlotter:
    """The grid itself: a ttk.Treeview fed from a background-safe queue."""

    COLUMNS = ("time", "who", "dir", "type", "cl_ord_id", "symbol", "side", "qty", "price", "seq")

    def __init__(self, root: tk.Tk):
        self.root = root
        self.queue: "queue.Queue[tuple[float, str, str, str]]" = queue.Queue()
        self._raw_by_item: dict[str, str] = {}
        self._count = 0
        self._build_ui()
        self.root.after(80, self._poll_queue)

    def _build_ui(self) -> None:
        self.root.title("FIX Blotter (live)")
        self.root.geometry("980x520")

        tree_frame = ttk.Frame(self.root)
        tree_frame.pack(fill="both", expand=True, padx=6, pady=(6, 3))

        self.tree = ttk.Treeview(tree_frame, columns=self.COLUMNS, show="headings", height=18)
        headings = {
            "time": ("Time", 90), "who": ("Who", 60), "dir": ("Dir", 45),
            "type": ("MsgType", 110), "cl_ord_id": ("ClOrdID", 90),
            "symbol": ("Symbol", 70), "side": ("Side", 50), "qty": ("Qty", 60),
            "price": ("Price", 80), "seq": ("Seq", 40),
        }
        for col, (label, width) in headings.items():
            self.tree.heading(col, text=label)
            self.tree.column(col, width=width, anchor="center" if col != "cl_ord_id" else "w")

        vsb = ttk.Scrollbar(tree_frame, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=vsb.set)
        self.tree.pack(side="left", fill="both", expand=True)
        vsb.pack(side="right", fill="y")

        for msg_type, color in MSG_TYPE_COLORS.items():
            self.tree.tag_configure(msg_type, foreground=color)
        self.tree.bind("<<TreeviewSelect>>", self._on_select)

        detail_frame = ttk.Frame(self.root)
        detail_frame.pack(fill="x", padx=6, pady=(0, 3))
        ttk.Label(detail_frame, text="Raw FIX message (SOH shown as '|'):").pack(anchor="w")
        self.detail = tk.Text(detail_frame, height=3, wrap="char", font=("Courier", 9))
        self.detail.pack(fill="x")
        self.detail.configure(state="disabled")

        self.status = ttk.Label(self.root, text="0 messages", anchor="w")
        self.status.pack(fill="x", padx=6, pady=(0, 6))

    def push(self, who: str, direction: str, raw: str) -> None:
        """Thread-safe: called from FixSession's background I/O thread."""
        self.queue.put((time.time(), who, direction, raw))

    def _poll_queue(self) -> None:
        # Cap per-tick work so a burst of traffic can't freeze the UI loop.
        for _ in range(200):
            try:
                _ts, who, direction, raw = self.queue.get_nowait()
            except queue.Empty:
                break
            self._insert_row(who, direction, raw)
        self.root.after(80, self._poll_queue)

    def _insert_row(self, who: str, direction: str, raw: str) -> None:
        try:
            msg = fixengine.FixMessage.parse(raw)
        except fixengine.FixSessionError:
            return

        msg_type = msg.get(35)
        wall_time = msg.get(52).split("-")[1] if msg.has(52) else ""
        qty, price = "", ""
        if msg_type == "D":
            qty, price = msg.get(38), (msg.get(44) if msg.has(44) else "")
        elif msg_type == "8":
            qty, price = msg.get(14), (msg.get(6) if msg.has(6) else "")

        values = (
            wall_time,
            who,
            direction,
            MSG_TYPE_NAMES.get(msg_type, msg_type),
            msg.get(11) if msg.has(11) else "",
            msg.get(55) if msg.has(55) else "",
            SIDE_NAMES.get(msg.get(54), "") if msg.has(54) else "",
            qty,
            price,
            msg.get(34),
        )
        item_id = self.tree.insert("", "end", values=values, tags=(msg_type,))
        self._raw_by_item[item_id] = raw
        self.tree.see(item_id)

        self._count += 1
        self.status.configure(text=f"{self._count} messages")

    def _on_select(self, _event: object) -> None:
        selection = self.tree.selection()
        if not selection:
            return
        raw = self._raw_by_item.get(selection[0], "")
        self.detail.configure(state="normal")
        self.detail.delete("1.0", "end")
        self.detail.insert("1.0", fixengine.format_wire(raw))
        self.detail.configure(state="disabled")


def run_traffic(blotter: FixBlotter) -> None:
    """Runs the full demo trading session and feeds every raw wire message
    into the blotter's queue. Runs on a background thread; touches nothing
    Tk-related directly."""
    acceptor = fixengine.FixSession(fixengine.Role.Acceptor, "VENUE", "TRADER", 30)
    initiator = fixengine.FixSession(fixengine.Role.Initiator, "TRADER", "VENUE", 30)

    acceptor.on_raw_message(lambda direction, raw: blotter.push("VENUE", direction, raw))
    initiator.on_raw_message(lambda direction, raw: blotter.push("TRADER", direction, raw))

    def on_new_order(order: fixengine.NewOrderSingle) -> None:
        acceptor.send_execution_report(fixengine.ExecutionReport(
            order_id=f"VENUE-{order.cl_ord_id}", cl_ord_id=order.cl_ord_id,
            exec_id=f"EXEC-{order.cl_ord_id}", exec_type="F", ord_status="2",
            symbol=order.symbol, side=order.side,
            last_shares=order.order_qty, last_px=order.price,
            cum_qty=order.order_qty, avg_px=order.price,
        ))

    fills_received = threading.Event()
    expected_fills = len(SYMBOLS) * 2
    fills = {"count": 0}

    def on_execution_report(_report: fixengine.ExecutionReport) -> None:
        fills["count"] += 1
        if fills["count"] >= expected_fills:
            fills_received.set()

    acceptor.on_new_order_single(on_new_order)
    initiator.on_execution_report(on_execution_report)

    acceptor_thread = threading.Thread(target=acceptor.accept, args=(PORT,))
    acceptor_thread.start()
    time.sleep(0.2)
    initiator.connect("127.0.0.1", PORT)
    acceptor_thread.join()

    for symbol, price in SYMBOLS.items():
        initiator.send_new_order_single(fixengine.NewOrderSingle(
            cl_ord_id=f"{symbol}-BUY", symbol=symbol, side="1",
            order_qty=BUY_QTY, ord_type="2", price=price,
        ))
        initiator.send_new_order_single(fixengine.NewOrderSingle(
            cl_ord_id=f"{symbol}-SELL", symbol=symbol, side="2",
            order_qty=SELL_QTY, ord_type="2", price=price,
        ))

    fills_received.wait(timeout=10)
    time.sleep(0.2)
    initiator.logout("done")
    time.sleep(0.3)
    initiator.close()
    acceptor.close()


def main() -> None:
    root = tk.Tk()
    blotter = FixBlotter(root)
    threading.Thread(target=run_traffic, args=(blotter,), daemon=True).start()
    root.mainloop()


if __name__ == "__main__":
    main()
