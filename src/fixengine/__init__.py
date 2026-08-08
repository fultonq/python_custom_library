"""A small FIX 4.2 session engine implemented in C++ and exposed via pybind11."""

from fixengine._fixengine import (
    ExecutionReport,
    FixMessage,
    FixSession,
    FixSessionError,
    NewOrderSingle,
    Role,
    State,
)

__all__ = [
    "ExecutionReport",
    "FixMessage",
    "FixSession",
    "FixSessionError",
    "NewOrderSingle",
    "Role",
    "State",
    "format_wire",
]


def format_wire(raw: str) -> str:
    """Renders a raw FIX message (as delivered by FixSession.on_raw_message)
    for human-readable display.

    The real wire format delimits fields with SOH (0x01), an invisible
    control character -- not a literal pipe. Substituting '|' here is
    purely a display convention (matching common FIX tooling/log output);
    it does not reflect what's actually sent over the socket.
    """
    return raw.replace("\x01", "|")
