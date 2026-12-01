import numpy as np
import pytest

from lobmm import LobsterReplay, MatchingEngine
from lobmm import events as ev

pytestmark = pytest.mark.skipif(MatchingEngine is None, reason="C++ extension not built")


def test_numpy_batch_limit_events() -> None:
    engine = MatchingEngine()
    arrivals = np.array([[1, 1, 10_000, 10], [2, 0, 10_000, 4]], dtype=np.int64)
    events = engine.batch_limits(arrivals)

    assert events.shape[1] == 11
    fill_rows = events[events[:, ev.EVENT_TYPE] == ev.FILL]
    assert len(fill_rows) == 1
    fill = fill_rows[0]
    assert fill[ev.EVENT_INCOMING_ID] == 2
    assert fill[ev.EVENT_RESTING_ID] == 1
    assert fill[ev.EVENT_BUYER_ID] == 2
    assert fill[ev.EVENT_SELLER_ID] == 1
    assert fill[ev.EVENT_PRICE] == 10_000
    assert fill[ev.EVENT_QUANTITY] == 4
    assert engine.best_bid == 0
    assert engine.best_ask == 10_000
    assert engine.quantity(1) == 6


def test_mixed_batch_modify_reduce_execute_and_rejects() -> None:
    engine = MatchingEngine(order_capacity=100, tick_size=10)
    events = engine.batch(ev.commands([
        ev.command(ev.OP_LIMIT, 1, ev.BUY, 1_000, 50),
        ev.command(ev.OP_LIMIT, 2, ev.SELL, 1_020, 30),
        ev.command(ev.OP_MODIFY, 1, ev.BUY, 1_020, 50),   # crosses: fills 30
        ev.command(ev.OP_REDUCE, 1, ev.BUY, 0, 5),
        ev.command(ev.OP_EXECUTE, 1, ev.BUY, 0, 5),
        ev.command(ev.OP_LIMIT, 3, ev.BUY, 1_005, 5),     # off tick
        ev.command(ev.OP_CANCEL, 99, ev.BUY, 0, 0),       # unknown id
    ]))
    fills = events[events[:, ev.EVENT_TYPE] == ev.FILL]
    assert fills[:, ev.EVENT_QUANTITY].tolist() == [30, 5]
    assert fills[0, ev.EVENT_BUYER_ID] == 1 and fills[0, ev.EVENT_SELLER_ID] == 2
    assert fills[1, ev.EVENT_INCOMING_ID] == 0  # execution: unknown aggressor
    rejects = events[events[:, ev.EVENT_TYPE] == ev.REJECT]
    assert rejects[:, ev.EVENT_REASON].tolist() == [ev.REJECT_OFF_TICK_PRICE, ev.REJECT_UNKNOWN_ID]
    assert engine.quantity(1) == 10
    np.testing.assert_array_equal(engine.depth(2), [[0, 0, 1_020, 10], [0, 0, 0, 0]])


def test_cancel_returns_events_and_bad_input_raises_before_applying() -> None:
    engine = MatchingEngine()
    engine.batch_limits(np.array([[1, 0, 100, 10]], dtype=np.int64))
    events = engine.cancel(1)
    assert events[0, ev.EVENT_TYPE] == ev.CANCEL
    assert events[0, ev.EVENT_QUANTITY] == 10
    with pytest.raises(ValueError):
        engine.batch(np.array([[0, 5, 0, 100, 1], [9, 6, 0, 100, 1]], dtype=np.int64))
    assert engine.order_count == 0  # the valid first row was not applied
    with pytest.raises(ValueError):
        engine.batch_limits(np.zeros((2, 3), dtype=np.int64))


def test_lobster_replay_snapshots_and_stats() -> None:
    replay = LobsterReplay(order_capacity=100, tick_size=100)
    replay.seed(1, 10_100, 300)
    messages = np.array([
        [1, 5, 100, 10_000, 1],
        [4, 77, 100, 10_100, -1],  # pre-window order: applied to the seed
        [3, 5, 100, 10_000, 1],
    ], dtype=np.int64)
    snapshots = replay.apply(messages, 2)
    assert snapshots.shape == (3, 8)
    assert snapshots[0].tolist() == [10_100, 300, 10_000, 100, 0, 0, 0, 0]
    assert snapshots[1].tolist() == [10_100, 200, 10_000, 100, 0, 0, 0, 0]
    assert snapshots[2].tolist() == [10_100, 200, 0, 0, 0, 0, 0, 0]
    assert replay.stats["seed_redirects"] == 1
    assert replay.stats["messages"] == 3
