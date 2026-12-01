import numpy as np
import pytest

from lobmm.pnl import Fill, adverse_selection, attribute_pnl


def test_pnl_spread_inventory_and_adverse_selection() -> None:
    fills = [
        Fill(step=10, side="buy", price=99, mid=100, quantity=2),
        Fill(step=20, side="sell", price=102, mid=100, quantity=1),
    ]
    inventory = [2, -1]
    marks = [100.0, 101.0]

    result = attribute_pnl(fills, inventory, marks)
    assert result.spread_capture == 4.0
    assert result.inventory_pnl == 2.0
    assert result.adverse_selection[1] == 0.0


def test_net_equals_spread_plus_inventory_on_random_paths() -> None:
    rng = np.random.default_rng(0)
    marks = 10_000 + np.cumsum(rng.normal(0, 3, size=2_000))
    inventory = np.zeros(len(marks), dtype=np.int64)
    fills = []
    position = 0
    for step in range(len(marks)):
        if rng.random() < 0.2:
            side = "buy" if rng.random() < 0.5 else "sell"
            quantity = int(rng.integers(1, 5)) * 100
            price = marks[step] + (-1 if side == "buy" else 1) * rng.uniform(0, 5)
            fills.append(Fill(step, side, price, marks[step], quantity))
            position += quantity if side == "buy" else -quantity
        inventory[step] = position
    result = attribute_pnl(fills, inventory, marks)
    assert result.net_pnl == pytest.approx(result.spread_capture + result.inventory_pnl,
                                           rel=1e-9, abs=1e-6)
    assert result.final_inventory == position
    assert result.n_fills == len(fills)


def test_adverse_selection_horizons_in_seconds() -> None:
    times = [0.0, 0.5, 1.0, 5.0, 12.0]
    marks = [100.0, 100.0, 99.0, 98.0, 97.0]
    fills = [Fill(step=0, side="buy", price=99.5, mid=100.0, quantity=10, time=0.0)]
    costs = adverse_selection(fills, marks, horizons=(1, 10, 60), times=times)
    assert costs[1] == pytest.approx(10.0)   # mid fell 1 within a second
    assert costs[10] == pytest.approx(30.0)  # first mark at or after 10 s is 97
    assert costs[60] == 0.0                  # beyond the data: skipped
