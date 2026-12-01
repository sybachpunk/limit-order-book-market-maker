"""Synthetic trading day in LOBSTER format.

Used when no real LOBSTER sample is present, so the whole pipeline (loader,
replay validation, strategies, report) runs offline and deterministically.

The model, kept deliberately simple:
  * a latent fair value follows a random walk;
  * limit orders arrive near the touch (geometric distance in ticks) and
    sometimes improve the spread; they never cross, as on a real exchange;
  * each resting order is cancelled at a constant rate (fully or partly);
  * market orders walk the book and produce one type-4 execution message per
    resting order hit; they lean toward the fair value (informed flow), which
    is what creates adverse selection for a market maker;
  * a small share of market orders hit hidden liquidity (type 5, no visible
    change);
  * the book already holds orders before the file starts, deeper than the
    order-book file shows, exactly the situation a real LOBSTER file is in.

Matching uses the pure-Python ReferenceBook, so validating the C++ replay
against these files compares two independent implementations.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from pathlib import Path

import numpy as np

from lobmm.lobster import (
    BOOK_DTYPE,
    EVENT_DELETE,
    EVENT_EXECUTE_HIDDEN,
    EVENT_EXECUTE_VISIBLE,
    EVENT_NEW_LIMIT,
    EVENT_PARTIAL_CANCEL,
    MESSAGE_DTYPE,
    flat_to_book,
)
from lobmm.reference import BUY, SELL, ReferenceBook

ASK_PLACEHOLDER = 9_999_999_999
BID_PLACEHOLDER = -9_999_999_999


@dataclass(frozen=True)
class SyntheticConfig:
    seed: int = 7
    start_time: float = 34_200.0  # 09:30:00
    end_time: float = 57_600.0  # 16:00:00
    events_per_second: float = 5.0
    tick_size: int = 100  # one cent in LOBSTER price units
    initial_price: int = 1_000_000  # $100.00
    levels: int = 10  # depth of the order-book file
    initial_levels: int = 30  # pre-window depth per side
    fair_vol_ticks: float = 0.25  # fair-value volatility, ticks per sqrt(second)
    limit_weight: float = 0.50
    market_weight: float = 0.14
    cancel_rate_per_order: float = 0.0015  # relative weight per resting order
    informed_strength: float = 0.35  # tilt of market-order direction toward fair
    hidden_share: float = 0.05


@dataclass
class SyntheticDay:
    messages: np.ndarray  # MESSAGE_DTYPE
    order_book: np.ndarray  # BOOK_DTYPE, shape (n, levels), with placeholders
    config: SyntheticConfig


_LOTS = np.array([100, 100, 100, 200, 200, 300, 500])


class _LiveOrders:
    """Resting ids with O(1) random choice and removal."""

    def __init__(self) -> None:
        self.ids: list[int] = []
        self.position: dict[int, int] = {}

    def add(self, order_id: int) -> None:
        self.position[order_id] = len(self.ids)
        self.ids.append(order_id)

    def discard(self, order_id: int) -> None:
        index = self.position.pop(order_id, None)
        if index is None:
            return
        last = self.ids.pop()
        if last != order_id:
            self.ids[index] = last
            self.position[last] = index

    def __len__(self) -> int:
        return len(self.ids)


def generate_day(config: SyntheticConfig = SyntheticConfig()) -> SyntheticDay:
    rng = np.random.default_rng(config.seed)
    tick = config.tick_size
    book = ReferenceBook(tick)
    live = _LiveOrders()
    next_id = 1

    def lot() -> int:
        return int(rng.choice(_LOTS))

    # Orders resting before the file begins: no messages for these.
    for distance in range(1, config.initial_levels + 1):
        for side in (BUY, SELL):
            price = config.initial_price + (-distance if side == BUY else distance) * tick
            for _ in range(int(rng.integers(1, 4))):
                book.add(next_id, side, price, lot())
                live.add(next_id)
                next_id += 1

    rows: list[tuple] = []
    snapshots: list[list[int]] = []
    fair = float(config.initial_price)
    now = config.start_time

    def emit(event_type: int, order_id: int, size: int, price: int, direction: int) -> None:
        rows.append((now, event_type, order_id, size, price, direction))
        snapshots.append(book.depth_row(config.levels))

    while True:
        dt = rng.exponential(1.0 / config.events_per_second)
        now += dt
        if now >= config.end_time:
            break
        fair += rng.normal(0.0, config.fair_vol_ticks * tick * math.sqrt(dt))

        best_bid, best_ask = book.best_bid, book.best_ask
        if best_bid and best_ask:
            mid = 0.5 * (best_bid + best_ask)
        else:
            mid = float(best_bid or best_ask or fair)

        weights = np.array([
            config.limit_weight,
            config.cancel_rate_per_order * len(live),
            config.market_weight,
        ])
        action = rng.choice(3, p=weights / weights.sum())

        if action == 0:  # new limit order near the touch
            signal = math.tanh((fair - mid) / (2.0 * tick))
            side = BUY if rng.random() < 0.5 + 0.2 * signal else SELL
            depth = int(rng.geometric(0.3)) - 1
            spread_open = best_bid and best_ask and best_ask - best_bid > tick
            anchor = int(round(fair / tick)) * tick
            if side == BUY:
                if spread_open and rng.random() < 0.3:
                    price = best_bid + tick
                else:
                    price = (best_bid or (best_ask - tick if best_ask else anchor - tick)) - depth * tick
                if best_ask and price >= best_ask:
                    price = best_ask - tick
            else:
                if spread_open and rng.random() < 0.3:
                    price = best_ask - tick
                else:
                    price = (best_ask or (best_bid + tick if best_bid else anchor + tick)) + depth * tick
                if best_bid and price <= best_bid:
                    price = best_bid + tick
            if price <= 0:
                continue
            size = lot()
            book.add(next_id, side, price, size)
            live.add(next_id)
            emit(EVENT_NEW_LIMIT, next_id, size, price, 1 if side == BUY else -1)
            next_id += 1

        elif action == 1 and len(live):  # cancel
            order_id = live.ids[int(rng.integers(len(live)))]
            order = book.orders[order_id]
            direction = 1 if order.side == BUY else -1
            if order.quantity > 100 and rng.random() < 0.25:
                reduce_by = 100 * int(rng.integers(1, order.quantity // 100 + (order.quantity % 100 > 0)))
                reduce_by = min(reduce_by, order.quantity - 1)
                price = order.price
                book.reduce(order_id, reduce_by)
                emit(EVENT_PARTIAL_CANCEL, order_id, reduce_by, price, direction)
            else:
                size, price = order.quantity, order.price
                book.cancel(order_id)
                live.discard(order_id)
                emit(EVENT_DELETE, order_id, size, price, direction)

        elif action == 2:  # market order
            signal = math.tanh((fair - mid) / (1.5 * tick))
            side = BUY if rng.random() < 0.5 + config.informed_strength * signal else SELL
            resting_side = SELL if side == BUY else BUY
            direction = -1 if resting_side == SELL else 1
            remaining = lot() * int(rng.integers(1, 4))
            if rng.random() < config.hidden_share:
                touch = book.best(resting_side)
                if touch:
                    emit(EVENT_EXECUTE_HIDDEN, 0, remaining, touch, direction)
                continue
            while remaining > 0:
                head = book.head(resting_side)
                if head is None:
                    break
                order_id, quantity, price = head
                traded = min(remaining, quantity)
                book.execute(order_id, traded)
                if book.quantity(order_id) == 0:
                    live.discard(order_id)
                remaining -= traded
                emit(EVENT_EXECUTE_VISIBLE, order_id, traded, price, direction)

    messages = np.empty(len(rows), dtype=MESSAGE_DTYPE)
    if rows:
        columns = list(zip(*rows))
        for name, column in zip(MESSAGE_DTYPE.names, columns):
            messages[name] = np.asarray(column)
    flat = np.asarray(snapshots, dtype=np.int64).reshape(len(rows), 4 * config.levels)
    order_book = flat_to_book(flat)
    order_book["ask_price"][order_book["ask_size"] == 0] = ASK_PLACEHOLDER
    order_book["bid_price"][order_book["bid_size"] == 0] = BID_PLACEHOLDER
    return SyntheticDay(messages, order_book, config)


def write_lobster_files(day: SyntheticDay, directory: str | Path,
                        ticker: str = "SYNTH", date: str = "2026-01-02") -> tuple[Path, Path]:
    """Write the day with LOBSTER file names and column formats."""
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    config = day.config
    stem = (f"{ticker}_{date}_{int(config.start_time * 1000)}_"
            f"{int(config.end_time * 1000)}")
    message_path = directory / f"{stem}_message_{config.levels}.csv"
    book_path = directory / f"{stem}_orderbook_{config.levels}.csv"

    m = day.messages
    with message_path.open("w", encoding="ascii", newline="\n") as handle:
        for row in zip(m["time"].tolist(), m["event_type"].tolist(), m["order_id"].tolist(),
                       m["size"].tolist(), m["price"].tolist(), m["direction"].tolist()):
            handle.write(f"{row[0]:.9f},{row[1]},{row[2]},{row[3]},{row[4]},{row[5]}\n")

    flat = np.empty((len(day.order_book), 4 * config.levels), dtype=np.int64)
    for offset, name in enumerate(BOOK_DTYPE.names):
        flat[:, offset::4] = day.order_book[name]
    with book_path.open("w", encoding="ascii", newline="\n") as handle:
        for row in flat.tolist():
            handle.write(",".join(map(str, row)))
            handle.write("\n")
    return message_path, book_path
