"""1 million random messages through the C++ engine and the slow Python
reference book; both must produce identical fills, rejects and depth."""

import numpy as np
import pytest

from lobmm import MatchingEngine
from lobmm import events as ev
from lobmm.reference import ReferenceBook

pytestmark = pytest.mark.skipif(MatchingEngine is None, reason="C++ extension not built")

TOTAL = 1_000_000
CHUNK = 50_000
OP_WEIGHTS = {
    ev.OP_LIMIT: 0.45,
    ev.OP_MARKET: 0.08,
    ev.OP_CANCEL: 0.17,
    ev.OP_REDUCE: 0.10,
    ev.OP_MODIFY: 0.12,
    ev.OP_EXECUTE: 0.08,
}


def random_commands(rng: np.random.Generator, count: int, first_id: int) -> np.ndarray:
    ops = rng.choice(list(OP_WEIGHTS), size=count, p=list(OP_WEIGHTS.values()))
    is_new = np.isin(ops, (ev.OP_LIMIT, ev.OP_MARKET))
    new_ids = first_id + np.cumsum(is_new) - 1
    # Existing-order commands target one of the ~2,000 most recent ids,
    # so most hit a live order and some hit filled or cancelled ones.
    issued_before = first_id + np.cumsum(is_new) - is_new.astype(np.int64) - 1
    recent = issued_before - rng.integers(0, 2_000, size=count)
    targets = np.maximum(recent, 1)
    commands = np.empty((count, 5), dtype=np.int64)
    commands[:, 0] = ops
    commands[:, 1] = np.where(is_new, new_ids, targets)
    commands[:, 2] = rng.integers(0, 2, size=count)
    commands[:, 3] = np.maximum(1, np.rint(10_000 + rng.normal(0, 20, size=count)))
    commands[:, 4] = rng.integers(1, 101, size=count)
    return commands


def apply_reference(book: ReferenceBook, commands: np.ndarray) -> tuple[list, int]:
    fills: list[tuple[int, int, int, int]] = []
    rejects = 0
    for op, order_id, side, price, quantity in commands.tolist():
        if op == ev.OP_LIMIT:
            result = book.add(order_id, side, price, quantity)
        elif op == ev.OP_MARKET:
            result = book.market(order_id, side, quantity)
        elif op == ev.OP_CANCEL:
            result = book.cancel(order_id)
        elif op == ev.OP_REDUCE:
            result = book.reduce(order_id, quantity)
        elif op == ev.OP_MODIFY:
            result = book.modify(order_id, price, quantity)
        else:
            result = book.execute(order_id, quantity)
        if result is None:
            rejects += 1
        elif isinstance(result, list):
            fills.extend((f.incoming_id, f.resting_id, f.price, f.quantity) for f in result)
    return fills, rejects


def reference_depth(book: ReferenceBook, levels: int) -> np.ndarray:
    return np.asarray(book.depth_row(levels), dtype=np.int64).reshape(levels, 4)


def test_one_million_random_messages_match_reference_book() -> None:
    rng = np.random.default_rng(20261130)
    engine = MatchingEngine(order_capacity=TOTAL)
    reference = ReferenceBook()
    next_id = 1
    total_fills = 0
    for _ in range(TOTAL // CHUNK):
        commands = random_commands(rng, CHUNK, next_id)
        next_id = int(commands[np.isin(commands[:, 0], (ev.OP_LIMIT, ev.OP_MARKET)), 1].max()) + 1

        events = engine.batch(commands)
        expected_fills, expected_rejects = apply_reference(reference, commands)

        fill_rows = events[events[:, ev.EVENT_TYPE] == ev.FILL]
        actual_fills = fill_rows[:, [ev.EVENT_INCOMING_ID, ev.EVENT_RESTING_ID,
                                     ev.EVENT_PRICE, ev.EVENT_QUANTITY]]
        np.testing.assert_array_equal(actual_fills, np.asarray(expected_fills).reshape(-1, 4))
        assert int(np.count_nonzero(events[:, ev.EVENT_TYPE] == ev.REJECT)) == expected_rejects

        levels = 1_000
        np.testing.assert_array_equal(engine.depth(levels), reference_depth(reference, levels))
        assert engine.order_count == len(reference.orders)
        assert engine.best_bid == reference.best_bid
        assert engine.best_ask == reference.best_ask
        total_fills += len(expected_fills)
    assert total_fills > 100_000  # the stream really exercises matching
