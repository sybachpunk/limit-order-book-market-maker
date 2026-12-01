import math

import numpy as np
import pytest

from lobmm import MatchingEngine
from lobmm.backtest import BacktestConfig, run_backtest, visible_ahead
from lobmm.lobster import MESSAGE_DTYPE
from lobmm.replay import VisibleLimitBook, initial_book, replay_cpp
from lobmm.strategies import AvellanedaStoikov, FixedSpread
from lobmm.synthetic import SyntheticConfig, generate_day


class StaticQuotes:
    def __init__(self, bid: int, ask: int, quantity: int = 100) -> None:
        self.bid, self.ask, self.quantity = bid, ask, quantity

    def quote(self, mid, inventory, time_remaining):
        return self.bid, self.ask, self.quantity


def make_messages(rows: list[tuple]) -> np.ndarray:
    out = np.empty(len(rows), dtype=MESSAGE_DTYPE)
    for index, row in enumerate(rows):
        out[index] = row
    return out


def test_queue_position_model() -> None:
    # Book: 300 bid at 10,000 (ahead of us), 200 offered at 10,100.
    row = np.array([10_100, 200, 10_000, 300], dtype=np.int64)
    messages = make_messages([
        (0.0, 1, 50, 100, 10_000, 1),   # joins the bid queue behind us
        (1.0, 4, 1, 200, 10_000, 1),    # ahead of us executes: 100 left ahead
        (2.0, 3, 2, 50, 10_000, 1),     # ahead of us cancels: 50 left ahead
        (3.0, 4, 3, 50, 10_000, 1),     # last order ahead executes
        (4.0, 4, 50, 100, 10_000, 1),   # order behind us executes: we fill first
        (5.0, 4, 9, 80, 10_100, -1),    # ask queue ahead of us shrinks to 120
        (6.0, 4, 10, 30, 10_200, -1),   # trade through our ask: we fill 30
    ])
    snapshots = np.tile(row, (len(messages), 1))
    config = BacktestConfig(tick_size=100, requote_seconds=1_000.0, inventory_limit=10_000)
    result = run_backtest(messages, snapshots, StaticQuotes(10_000, 10_100), config, row)
    assert [(f.step, f.side, f.price, f.quantity) for f in result.fills] == [
        (4, "buy", 10_000, 100),
        (6, "sell", 10_100, 30),
    ]
    assert result.inventory.tolist() == [0, 0, 0, 0, 100, 100, 70]
    assert result.quotes_sent == 2


def test_crossing_limit_and_hidden_execution_fill_improved_quote() -> None:
    row = np.array([10_300, 200, 10_000, 300], dtype=np.int64)
    messages = make_messages([
        (0.0, 1, 60, 100, 10_200, -1),  # sell limit at our improved bid price
        (1.0, 5, 0, 40, 10_000, 1),     # hidden buy executed below our bid
        (2.0, 5, 0, 40, 10_250, 1),     # hidden mid-point execution above our bid
    ])
    snapshots = np.tile(row, (len(messages), 1))
    config = BacktestConfig(tick_size=100, requote_seconds=1_000.0, inventory_limit=10_000)
    result = run_backtest(messages, snapshots, StaticQuotes(10_200, 10_300, 200), config, row)
    assert [(f.side, f.quantity) for f in result.fills] == [("buy", 100), ("buy", 40)]


def test_visible_ahead() -> None:
    row = np.array([10_200, 50, 10_000, 300, 10_300, 70, 9_900, 10], dtype=np.int64)
    assert visible_ahead(row, 0, 10_000) == 300
    assert visible_ahead(row, 0, 10_100) == 0          # inside the spread
    assert math.isinf(visible_ahead(row, 0, 9_800))    # beyond the shown depth
    assert visible_ahead(row, 1, 10_300) == 70
    assert math.isinf(visible_ahead(row, 1, 10_400))


@pytest.mark.skipif(MatchingEngine is None, reason="C++ extension not built")
def test_strategies_run_on_synthetic_day() -> None:
    day = generate_day(SyntheticConfig(seed=5, end_time=34_200.0 + 3_600.0))
    seeds = initial_book(day.messages, day.order_book)
    snapshots, _, _ = replay_cpp(day.messages, seeds, 10, 100)
    initial_row = np.asarray(VisibleLimitBook(100, seeds).row(10))
    config = BacktestConfig(tick_size=100, inventory_limit=1_000)
    for strategy in (FixedSpread(half_spread_ticks=50),
                     AvellanedaStoikov(gamma=1e-6, sigma=2_000.0, kappa=0.02)):
        result = run_backtest(day.messages, snapshots, strategy, config, initial_row)
        attribution = result.attribution
        assert attribution.n_fills > 50
        assert attribution.max_inventory <= config.inventory_limit + 100
        assert attribution.net_pnl == pytest.approx(
            attribution.spread_capture + attribution.inventory_pnl, abs=1e-3)
