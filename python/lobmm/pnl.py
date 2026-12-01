"""PnL attribution for a market maker.

Conventions (all amounts in price units x shares; divide by the price scale,
10,000 for LOBSTER, to get dollars):

* ``mark_path[i]`` is the mid price at step i and ``inventory_path[i]`` is the
  inventory held after the fills of step i. A fill at step i must carry
  ``mid == mark_path[i]``.
* spread capture  = sum over fills of side * quantity * (mid at fill - price),
  side +1 for buys, -1 for sells: what we earned versus trading at mid.
* inventory PnL   = sum over steps of inventory[i-1] * (mark[i] - mark[i-1]):
  mark-to-market on what we held between trades.
* net PnL         = cash + final inventory * final mark, computed directly from
  the fills. Under the conventions above it equals spread capture plus
  inventory PnL exactly; tests check this identity.
* adverse selection at horizon h = sum over fills of
  side * quantity * (mid at fill - mid h later). Positive means the price
  moved against us after we traded (the cost of trading with someone who
  knew more). It explains part of inventory PnL; it is not added to net PnL.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Iterable, Sequence

import numpy as np


@dataclass(frozen=True)
class Fill:
    step: int
    side: str  # "buy" or "sell"
    price: float
    mid: float
    quantity: int
    time: float | None = None  # seconds; needed for time-based horizons


@dataclass(frozen=True)
class PnLAttribution:
    net_pnl: float
    spread_capture: float
    inventory_pnl: float
    adverse_selection: dict[float, float]
    max_inventory: int
    n_fills: int = 0
    volume: int = 0
    final_inventory: int = 0
    inventory_std: float = 0.0


def _as_array(values: Iterable, dtype) -> np.ndarray:
    """Arrays and sequences convert directly; only true iterators are listed."""
    if isinstance(values, np.ndarray) or hasattr(values, "__len__"):
        return np.asarray(values, dtype=dtype)
    return np.asarray(list(values), dtype=dtype)


def _sign(side: str) -> float:
    if side == "buy":
        return 1.0
    if side == "sell":
        return -1.0
    raise ValueError("fill side must be buy or sell")


def spread_capture(fills: Iterable[Fill]) -> float:
    return sum(_sign(fill.side) * (fill.mid - fill.price) * fill.quantity
               for fill in fills)


def inventory_pnl(inventory_path: Iterable[int],
                  mark_path: Iterable[float]) -> tuple[float, int]:
    """Returns (mark-to-market PnL on held inventory, max absolute inventory)."""
    inventory = _as_array(inventory_path, np.float64)
    marks = _as_array(mark_path, np.float64)
    if len(inventory) != len(marks):
        raise ValueError("inventory and mark paths must have equal length")
    if len(inventory) == 0:
        return 0.0, 0
    total = float(np.dot(inventory[:-1], np.diff(marks)))
    return total, int(np.max(np.abs(inventory)))


def cash_pnl(fills: Iterable[Fill], final_mark: float) -> float:
    """PnL if the final inventory is valued at final_mark."""
    return sum(_sign(fill.side) * fill.quantity * (final_mark - fill.price)
               for fill in fills)


def adverse_selection(fills: Iterable[Fill],
                      mark_path: Sequence[float],
                      horizons: tuple[float, ...] = (1, 10, 60),
                      times: Sequence[float] | None = None) -> dict[float, float]:
    """Markout cost per horizon. With ``times`` (seconds per step), horizons
    are seconds; without, they are step offsets. Fills whose horizon runs
    past the end of the data are skipped."""
    marks = np.asarray(mark_path, dtype=np.float64)
    fill_list = list(fills)
    totals = {horizon: 0.0 for horizon in horizons}
    if not fill_list or len(marks) == 0:
        return totals
    steps = np.array([fill.step for fill in fill_list], dtype=np.int64)
    signs = np.array([_sign(fill.side) for fill in fill_list])
    mids = np.array([fill.mid for fill in fill_list], dtype=np.float64)
    quantities = np.array([fill.quantity for fill in fill_list], dtype=np.float64)
    if times is not None:
        time_axis = np.asarray(times, dtype=np.float64)
        starts = np.array([time_axis[fill.step] if fill.time is None else fill.time
                           for fill in fill_list], dtype=np.float64)
    for horizon in horizons:
        if times is None:
            future = steps + int(horizon)
            ok = future < len(marks)
            future = future[ok]
        else:
            target = starts + horizon
            ok = target <= time_axis[-1]
            future = np.searchsorted(time_axis, target[ok], side="left")
        totals[horizon] = float(np.sum(
            signs[ok] * (mids[ok] - marks[future]) * quantities[ok]))
    return totals


def attribute_pnl(fills: Iterable[Fill],
                  inventory_path: Iterable[int],
                  mark_path: Iterable[float],
                  horizons: tuple[float, ...] = (1, 10, 60),
                  times: Sequence[float] | None = None) -> PnLAttribution:
    fill_list = list(fills)
    inventory = _as_array(inventory_path, np.int64)
    marks = _as_array(mark_path, np.float64)
    spread = spread_capture(fill_list)
    inv, max_inventory = inventory_pnl(inventory, marks)
    net = cash_pnl(fill_list, float(marks[-1])) if len(marks) else 0.0
    return PnLAttribution(
        net_pnl=net,
        spread_capture=spread,
        inventory_pnl=inv,
        adverse_selection=adverse_selection(fill_list, marks, horizons, times),
        max_inventory=max_inventory,
        n_fills=len(fill_list),
        volume=int(sum(fill.quantity for fill in fill_list)),
        final_inventory=int(inventory[-1]) if len(inventory) else 0,
        inventory_std=float(np.std(inventory)) if len(inventory) else 0.0,
    )
