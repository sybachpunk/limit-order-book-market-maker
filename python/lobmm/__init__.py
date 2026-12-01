"""lobmm: Python layer over the C++ limit order book (lobmm.pylob).

Stable API (downstream code depends on it): MatchingEngine, LobsterReplay, the
column constants in lobmm.events, the loaders in lobmm.lobster, and the
strategy ``quote(mid, inventory, time_remaining)`` signature.
"""

from lobmm.lobster import (
    LobsterMessage,
    load_lobster_messages,
    load_lobster_order_book,
)
from lobmm.replay import ReplayMismatch, ReplayReport, replay_and_validate, validate_replay

try:
    from lobmm.pylob import LobsterReplay, MatchingEngine
except ImportError:  # extension not built; pure-Python parts still work
    LobsterReplay = None
    MatchingEngine = None


def require_engine(name: str = "MatchingEngine"):
    """Return a class from the compiled extension, or explain how to build it."""
    value = globals().get(name)
    if value is None:
        raise ImportError(
            f"lobmm.pylob.{name} is unavailable: build the C++ extension with "
            "`uv sync` (or `uv pip install -e .`)"
        )
    return value


__all__ = [
    "LobsterMessage",
    "LobsterReplay",
    "MatchingEngine",
    "ReplayMismatch",
    "ReplayReport",
    "load_lobster_messages",
    "load_lobster_order_book",
    "replay_and_validate",
    "require_engine",
    "validate_replay",
]
