"""Column layouts for the arrays exchanged with the C++ engine (lobmm.pylob).

Event arrays returned by ``MatchingEngine.batch`` and friends have shape
(n, 11); command arrays passed to ``MatchingEngine.batch`` have shape (n, 5).
"""

from __future__ import annotations

import numpy as np

# Event types (column EVENT_TYPE)
ACK = 0
FILL = 1
CANCEL = 2
BOOK_UPDATE = 3
REJECT = 4

# Event columns
EVENT_TYPE = 0
EVENT_SIDE = 1  # 0 buy, 1 sell; for fills, the aggressor's side
EVENT_INCOMING_ID = 2  # 0 for replayed executions (unknown aggressor)
EVENT_RESTING_ID = 3
EVENT_BUYER_ID = 4
EVENT_SELLER_ID = 5
EVENT_PRICE = 6
EVENT_BID = 7  # BookUpdate only; 0 = empty side
EVENT_ASK = 8
EVENT_QUANTITY = 9
EVENT_REASON = 10  # Reject only

# Reject reasons (column EVENT_REASON)
REJECT_NONE = 0
REJECT_DUPLICATE_ID = 1
REJECT_UNKNOWN_ID = 2
REJECT_NON_POSITIVE_QUANTITY = 3
REJECT_OFF_TICK_PRICE = 4
REJECT_CAPACITY_EXCEEDED = 5

# Command op codes (column 0 of a command row: op, id, side, price, quantity)
OP_LIMIT = 0
OP_MARKET = 1
OP_CANCEL = 2
OP_REDUCE = 3  # partial cancel, keeps queue priority
OP_MODIFY = 4  # price change or size increase loses priority
OP_EXECUTE = 5  # execution against a resting order by an unknown aggressor

BUY = 0
SELL = 1


def command(op: int, order_id: int, side: int = BUY, price: int = 0,
            quantity: int = 0) -> list[int]:
    """One command row, for building small batches by hand."""
    return [op, order_id, side, price, quantity]


def commands(rows: list[list[int]]) -> np.ndarray:
    """Stack command rows into the (n, 5) int64 array the engine expects."""
    return np.asarray(rows, dtype=np.int64).reshape(-1, 5)
