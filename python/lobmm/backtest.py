"""Simulate a quoting strategy against replayed exchange order flow.

Our quotes are virtual: they never enter the replayed book (the historical
messages refer to historical order ids and could not react to us), so the
book after each message comes from the C++ replay and our fills come from an
explicit queue-position model:

* Joining. A new quote joins the back of the queue at its price. The visible
  size already resting there is "ahead" of us; orders that arrive at our price
  later are "behind" us. A price beyond the displayed depth has unknown
  queue ahead and is treated as never reached by the queue.
* Queue progress. Cancels and executions at our price of orders that were
  ahead of us shrink the queue ahead.
* Fills. We fill (up to the message's size) when
    - an execution at our price hits an order behind us, or one when nothing
      is ahead (price-time priority means we would have been hit first);
    - an execution, visible or hidden, happens at a worse price than ours
      (the aggressor traded through our price);
    - a hidden execution happens at our price (displayed orders, which ours
      is, have priority over hidden ones at the same price);
    - a new limit order arrives on the other side at a price that crosses our
      quote (possible when we improved the market).
* Quotes are post-only: they are snapped to the tick grid (bids down, asks
  up) and moved back from the opposite touch if they would cross it. A quote
  whose price is unchanged at a requote keeps its queue position.

Simplifications, listed in the README: no market impact (the replayed flow
does not react to our trades), no latency, no fees or rebates, and fills are
capped by the size of each triggering message.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field

import numpy as np

from lobmm.lobster import (
    EVENT_DELETE,
    EVENT_EXECUTE_HIDDEN,
    EVENT_EXECUTE_VISIBLE,
    EVENT_NEW_LIMIT,
    EVENT_PARTIAL_CANCEL,
)
from lobmm.pnl import Fill, PnLAttribution, attribute_pnl

BUY = 0
SELL = 1


@dataclass(frozen=True)
class BacktestConfig:
    tick_size: int = 100
    requote_seconds: float = 1.0
    inventory_limit: int = 2_000
    horizons: tuple[float, ...] = (1.0, 10.0, 60.0)


@dataclass
class QueueOrder:
    side: int
    price: int
    remaining: int
    ahead: float
    behind: set[int] = field(default_factory=set)


@dataclass
class BacktestResult:
    fills: list[Fill]
    inventory: np.ndarray  # after the fills of each message
    marks: np.ndarray  # mid just before each message
    times: np.ndarray
    attribution: PnLAttribution
    quotes_sent: int


def mid_path(rows: np.ndarray) -> np.ndarray:
    """Mid from LOBSTER-layout rows (zeros = empty), forward/back-filled."""
    ask = rows[:, 0].astype(np.float64)
    bid = rows[:, 2].astype(np.float64)
    mid = np.where((ask > 0) & (bid > 0), 0.5 * (ask + bid), np.nan)
    valid = ~np.isnan(mid)
    if not valid.any():
        raise ValueError("the book never has both a bid and an ask")
    index = np.where(valid, np.arange(len(mid)), 0)
    np.maximum.accumulate(index, out=index)
    mid = mid[index]
    first = int(np.argmax(valid))
    mid[:first] = mid[first]
    return mid


def visible_ahead(row: np.ndarray, side: int, price: int) -> float:
    """Displayed size we would queue behind if we joined `price` now."""
    offset = 2 if side == BUY else 0
    prices = row[offset::4].tolist()  # one conversion, then plain ints
    sizes = row[offset + 1::4].tolist()
    shown = [(p, s) for p, s in zip(prices, sizes) if p > 0]
    for level_price, size in shown:
        if level_price == price:
            return float(size)
    if not shown:
        return 0.0
    best, deepest = shown[0][0], shown[-1][0]
    if side == BUY:
        if price > best or price > deepest:
            return 0.0  # inside the spread, or an empty level within the shown depth
    elif price < best or price < deepest:
        return 0.0
    return math.inf if len(shown) == len(prices) else 0.0


def run_backtest(messages: np.ndarray, snapshots: np.ndarray, strategy,
                 config: BacktestConfig = BacktestConfig(),
                 initial_row: np.ndarray | None = None) -> BacktestResult:
    """Run `strategy` over replayed messages.

    snapshots: (n, 4 * levels) book after each message, LOBSTER layout with
    zeros for empty levels (LobsterReplay.apply output). initial_row: the book
    before the first message (defaults to the first snapshot).
    """
    n = len(messages)
    if snapshots.shape[0] != n:
        raise ValueError("one snapshot per message is required")
    tick = config.tick_size
    pre = np.empty_like(snapshots)
    pre[1:] = snapshots[:-1]
    pre[0] = snapshots[0] if initial_row is None else initial_row
    marks = mid_path(pre)
    times = messages["time"].astype(np.float64)
    start, end = float(times[0]), float(times[-1])
    session = max(end - start, 1e-9)

    types = messages["event_type"].tolist()
    ids = messages["order_id"].tolist()
    sizes = messages["size"].tolist()
    prices = messages["price"].tolist()
    directions = messages["direction"].tolist()
    marks_list = marks.tolist()
    times_list = times.tolist()

    inventory = 0
    inventory_path = np.empty(n, dtype=np.int64)
    fills: list[Fill] = []
    quotes: list[QueueOrder | None] = [None, None]
    quotes_sent = 0
    next_requote = start

    for j in range(n):
        now = times_list[j]
        if now >= next_requote:
            next_requote = now + config.requote_seconds
            time_remaining = min(1.0, max(0.0, (end - now) / session))
            bid, ask, quantity = strategy.quote(marks_list[j], inventory, time_remaining)
            bid = math.floor(bid / tick) * tick
            ask = math.ceil(ask / tick) * tick
            best_ask, best_bid = int(pre[j, 0]), int(pre[j, 2])
            if best_ask > 0 and bid >= best_ask:
                bid = best_ask - tick
            if best_bid > 0 and ask <= best_bid:
                ask = best_bid + tick
            if ask <= bid:
                ask = bid + tick
            wanted = [
                bid if inventory + quantity <= config.inventory_limit else None,
                ask if inventory - quantity >= -config.inventory_limit else None,
            ]
            for side in (BUY, SELL):
                current = quotes[side]
                if wanted[side] is None or wanted[side] <= 0:
                    quotes[side] = None
                elif current is None or current.price != wanted[side]:
                    quotes[side] = QueueOrder(
                        side, wanted[side], quantity,
                        visible_ahead(pre[j], side, wanted[side]),
                    )
                    quotes_sent += 1

        event_type, order_id, size = types[j], ids[j], sizes[j]
        price, direction = prices[j], directions[j]
        for side in (BUY, SELL):
            our = quotes[side]
            if our is None:
                continue
            ours = 1 if side == BUY else -1  # LOBSTER direction of our side
            # "worse" = further from the spread than our price
            worse = price < our.price if side == BUY else price > our.price
            filled = 0
            if event_type == EVENT_NEW_LIMIT:
                if direction == ours and price == our.price:
                    our.behind.add(order_id)
                elif direction == -ours and (price <= our.price if side == BUY
                                             else price >= our.price):
                    filled = min(our.remaining, size)
            elif event_type in (EVENT_PARTIAL_CANCEL, EVENT_DELETE):
                if (direction == ours and price == our.price
                        and order_id not in our.behind):
                    our.ahead = max(0.0, our.ahead - size)
            elif event_type == EVENT_EXECUTE_VISIBLE and direction == ours:
                if worse:
                    filled = min(our.remaining, size)
                elif price == our.price:
                    if order_id in our.behind or our.ahead <= 0:
                        filled = min(our.remaining, size)
                    else:
                        our.ahead = max(0.0, our.ahead - size)
            elif (event_type == EVENT_EXECUTE_HIDDEN and direction == ours
                  and (worse or price == our.price)):
                filled = min(our.remaining, size)

            if filled > 0:
                our.remaining -= filled
                inventory += filled if side == BUY else -filled
                fills.append(Fill(
                    step=j,
                    side="buy" if side == BUY else "sell",
                    price=our.price,
                    mid=marks_list[j],
                    quantity=filled,
                    time=now,
                ))
                if our.remaining == 0:
                    quotes[side] = None
        inventory_path[j] = inventory

    attribution = attribute_pnl(fills, inventory_path, marks, config.horizons, times)
    return BacktestResult(fills, inventory_path, marks, times, attribution, quotes_sent)


def estimate_sigma(marks: np.ndarray, times: np.ndarray, interval: float = 1.0) -> float:
    """Mid volatility over the whole session, in price units, from returns
    sampled every `interval` seconds."""
    grid = np.arange(times[0], times[-1], interval)
    if len(grid) < 3:
        raise ValueError("session too short to estimate volatility")
    sampled = marks[np.searchsorted(times, grid, side="right") - 1]
    per_interval = float(np.std(np.diff(sampled)))
    return per_interval * math.sqrt((times[-1] - times[0]) / interval)
