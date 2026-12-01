"""Loader and validator for LOBSTER message and order-book files.

Works for the free LOBSTER samples and for paid LOBSTER data with the same
schema (https://lobsterdata.com/info/DataStructure.php):

message file, one row per event:
    time (seconds after midnight), event type, order id, size,
    price (dollars x 10,000), direction (1 buy order, -1 sell order)

order-book file, one row per message (the book after that message):
    ask price 1, ask size 1, bid price 1, bid size 1, ask price 2, ...

Empty levels in the order-book file hold placeholder prices
(9999999999 for asks, -9999999999 for bids) with size 0; the loader turns
them into price 0 so they compare equal to an empty level in our engine.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

import numpy as np
import pandas as pd

EVENT_NEW_LIMIT = 1
EVENT_PARTIAL_CANCEL = 2
EVENT_DELETE = 3
EVENT_EXECUTE_VISIBLE = 4
EVENT_EXECUTE_HIDDEN = 5
EVENT_CROSS_TRADE = 6
EVENT_HALT = 7
EVENT_TYPES = frozenset({
    EVENT_NEW_LIMIT, EVENT_PARTIAL_CANCEL, EVENT_DELETE, EVENT_EXECUTE_VISIBLE,
    EVENT_EXECUTE_HIDDEN, EVENT_CROSS_TRADE, EVENT_HALT,
})

MESSAGE_DTYPE = np.dtype([
    ("time", np.float64),
    ("event_type", np.int32),
    ("order_id", np.int64),
    ("size", np.int64),
    ("price", np.int64),
    ("direction", np.int8),
])

BOOK_DTYPE = np.dtype([
    ("ask_price", np.int64),
    ("ask_size", np.int64),
    ("bid_price", np.int64),
    ("bid_size", np.int64),
])


@dataclass(frozen=True)
class LobsterMessage:
    time: float
    event_type: int
    order_id: int
    size: int
    price: int
    direction: int


def _read_csv(path: str | Path) -> pd.DataFrame:
    frame = pd.read_csv(path, header=None)
    if frame.empty:
        raise ValueError(f"{path} is empty")
    return frame


def load_lobster_messages(path: str | Path) -> np.ndarray:
    """Load a message file into a structured array (MESSAGE_DTYPE)."""
    frame = _read_csv(path)
    if frame.shape[1] != 6:
        raise ValueError(
            f"LOBSTER message file must have 6 columns, found {frame.shape[1]}"
        )
    values = frame.to_numpy()
    result = np.empty(len(frame), dtype=MESSAGE_DTYPE)
    result["time"] = values[:, 0].astype(np.float64)
    for column, name in enumerate(MESSAGE_DTYPE.names[1:], start=1):
        result[name] = values[:, column].astype(MESSAGE_DTYPE[name])
    validate_messages(result)
    return result


def validate_messages(messages: np.ndarray) -> None:
    invalid = set(np.unique(messages["event_type"]).tolist()) - EVENT_TYPES
    if invalid:
        raise ValueError(f"unsupported LOBSTER event types: {sorted(invalid)}")
    if np.any(messages["size"] < 0):
        raise ValueError("LOBSTER message sizes must be non-negative")
    if np.any(~np.isin(messages["direction"], (-1, 0, 1))):
        raise ValueError("LOBSTER directions must be -1, 0, or 1")
    book_events = np.isin(messages["event_type"], (
        EVENT_NEW_LIMIT, EVENT_PARTIAL_CANCEL, EVENT_DELETE, EVENT_EXECUTE_VISIBLE))
    if np.any(~np.isin(messages["direction"][book_events], (-1, 1))):
        raise ValueError("order events (types 1-4) need direction 1 or -1")
    if np.any(np.diff(messages["time"]) < 0):
        raise ValueError("LOBSTER message times must be non-decreasing")


def load_lobster_order_book(path: str | Path, normalize: bool = True) -> np.ndarray:
    """Load an order-book file into a structured array of shape (n, levels)."""
    data = _read_csv(path).to_numpy(dtype=np.int64)
    if data.shape[1] % 4 != 0:
        raise ValueError(
            f"LOBSTER order-book file must have 4*N columns, found {data.shape[1]}"
        )
    result = flat_to_book(data)
    return normalize_order_book(result) if normalize else result


def flat_to_book(data: np.ndarray) -> np.ndarray:
    """(n, 4 * levels) int array in LOBSTER column order -> structured (n, levels)."""
    levels = data.shape[1] // 4
    result = np.empty((data.shape[0], levels), dtype=BOOK_DTYPE)
    for offset, name in enumerate(BOOK_DTYPE.names):
        result[name] = data[:, offset::4]
    return result


def book_to_flat(book: np.ndarray) -> np.ndarray:
    """Structured (n, levels) -> (n, 4 * levels) int64 in LOBSTER column order."""
    n, levels = book.shape
    flat = np.empty((n, 4 * levels), dtype=np.int64)
    for offset, name in enumerate(BOOK_DTYPE.names):
        flat[:, offset::4] = book[name]
    return flat


def normalize_order_book(book: np.ndarray) -> np.ndarray:
    """Return a copy where every empty level is (price 0, size 0)."""
    book = book.copy()
    for side in ("ask", "bid"):
        empty = book[f"{side}_size"] <= 0
        book[f"{side}_price"][empty] = 0
        book[f"{side}_size"][empty] = 0
    return book


def messages_to_array(messages: np.ndarray) -> np.ndarray:
    """Structured messages -> (n, 5) int64 rows for LobsterReplay.apply:
    event type, order id, size, price, direction."""
    out = np.empty((len(messages), 5), dtype=np.int64)
    out[:, 0] = messages["event_type"]
    out[:, 1] = messages["order_id"]
    out[:, 2] = messages["size"]
    out[:, 3] = messages["price"]
    out[:, 4] = messages["direction"]
    return out


def find_lobster_pair(directory: str | Path) -> tuple[Path, Path] | None:
    """First (message file, order-book file) pair in directory, by LOBSTER
    naming: TICKER_DATE_START_END_message_LEVELS.csv / ..._orderbook_LEVELS.csv."""
    directory = Path(directory)
    if not directory.is_dir():
        return None
    for message_path in sorted(directory.glob("*_message_*.csv")):
        book_path = message_path.with_name(
            message_path.name.replace("_message_", "_orderbook_")
        )
        if book_path.exists():
            return message_path, book_path
    return None


def infer_tick_size(prices: np.ndarray) -> int:
    """Largest power of ten (up to 100 = one cent) dividing every price."""
    prices = np.asarray(prices, dtype=np.int64)
    prices = prices[prices > 0]
    for tick in (100, 10, 1):
        if prices.size == 0 or np.all(prices % tick == 0):
            return tick
    return 1
