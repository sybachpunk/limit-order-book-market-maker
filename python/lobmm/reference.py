"""A slow, obviously correct price-time priority order book in pure Python.

It is the test oracle for the C++ engine (tests/fuzz_test.py drives both with
the same random stream and requires identical fills and depth) and the
matching core of the synthetic LOBSTER generator. Clarity beats speed here:
each price level is an insertion-ordered dict of order id -> quantity.
"""

from __future__ import annotations

from bisect import bisect_left, insort
from dataclasses import dataclass

BUY = 0
SELL = 1


@dataclass(frozen=True)
class RefFill:
    incoming_id: int  # 0 when the aggressor is unknown (execute)
    resting_id: int
    price: int
    quantity: int


@dataclass
class RefOrder:
    side: int
    price: int
    quantity: int


class ReferenceBook:
    def __init__(self, tick_size: int = 1) -> None:
        self.tick_size = tick_size
        self.orders: dict[int, RefOrder] = {}
        # side -> price -> {order_id: None}, insertion order = time priority
        self.queues: tuple[dict[int, dict[int, None]], dict[int, dict[int, None]]] = ({}, {})
        self.level_quantity: tuple[dict[int, int], dict[int, int]] = ({}, {})
        self.prices: tuple[list[int], list[int]] = ([], [])  # ascending

    # ----- queries -------------------------------------------------------
    def best(self, side: int) -> int:
        prices = self.prices[side]
        if not prices:
            return 0
        return prices[-1] if side == BUY else prices[0]

    @property
    def best_bid(self) -> int:
        return self.best(BUY)

    @property
    def best_ask(self) -> int:
        return self.best(SELL)

    def levels(self, side: int, count: int | None = None) -> list[tuple[int, int]]:
        """(price, quantity) best first."""
        prices = self.prices[side]  # ascending
        if side == BUY:
            chosen = prices[::-1] if count is None else prices[:-count - 1:-1]
        else:
            chosen = prices if count is None else prices[:count]
        quantities = self.level_quantity[side]
        return [(price, quantities[price]) for price in chosen]

    def depth_row(self, count: int) -> list[int]:
        """Top `count` levels in LOBSTER layout; empty levels are zeros."""
        row = [0] * (4 * count)
        for i, (price, quantity) in enumerate(self.levels(SELL, count)):
            row[4 * i] = price
            row[4 * i + 1] = quantity
        for i, (price, quantity) in enumerate(self.levels(BUY, count)):
            row[4 * i + 2] = price
            row[4 * i + 3] = quantity
        return row

    def head(self, side: int) -> tuple[int, int, int] | None:
        """(order id, quantity, price) of the first order at the best price."""
        if not self.prices[side]:
            return None
        price = self.best(side)
        order_id = next(iter(self.queues[side][price]))
        return order_id, self.orders[order_id].quantity, price

    def quantity(self, order_id: int) -> int:
        order = self.orders.get(order_id)
        return 0 if order is None else order.quantity

    # ----- internal level bookkeeping -----------------------------------
    def _rest(self, order_id: int, side: int, price: int, quantity: int) -> None:
        self.orders[order_id] = RefOrder(side, price, quantity)
        queue = self.queues[side].get(price)
        if queue is None:
            queue = self.queues[side][price] = {}
            self.level_quantity[side][price] = 0
            insort(self.prices[side], price)
        queue[order_id] = None
        self.level_quantity[side][price] += quantity

    def _take(self, order_id: int, amount: int) -> int:
        """Remove up to `amount` from a resting order; returns amount removed."""
        order = self.orders[order_id]
        amount = min(amount, order.quantity)
        order.quantity -= amount
        self.level_quantity[order.side][order.price] -= amount
        if order.quantity == 0:
            del self.orders[order_id]
            queue = self.queues[order.side][order.price]
            del queue[order_id]
            if not queue:
                del self.queues[order.side][order.price]
                del self.level_quantity[order.side][order.price]
                prices = self.prices[order.side]
                del prices[bisect_left(prices, order.price)]
        return amount

    def _match(self, order_id: int, side: int, limit: int | None,
               quantity: int) -> tuple[list[RefFill], int]:
        fills: list[RefFill] = []
        opposite = SELL if side == BUY else BUY
        while quantity > 0 and self.prices[opposite]:
            price = self.best(opposite)
            if limit is not None and (price > limit if side == BUY else price < limit):
                break
            resting_id = next(iter(self.queues[opposite][price]))
            traded = self._take(resting_id, quantity)
            quantity -= traded
            fills.append(RefFill(order_id, resting_id, price, traded))
        return fills, quantity

    # ----- commands (same semantics as the C++ MatchingEngine) ----------
    def valid_new(self, order_id: int, quantity: int, price: int | None) -> bool:
        if quantity <= 0 or order_id in self.orders:
            return False
        return price is None or price % self.tick_size == 0

    def add(self, order_id: int, side: int, price: int, quantity: int) -> list[RefFill] | None:
        if not self.valid_new(order_id, quantity, price):
            return None
        fills, remaining = self._match(order_id, side, price, quantity)
        if remaining > 0:
            self._rest(order_id, side, price, remaining)
        return fills

    def market(self, order_id: int, side: int, quantity: int) -> list[RefFill] | None:
        if not self.valid_new(order_id, quantity, None):
            return None
        fills, _ = self._match(order_id, side, None, quantity)
        return fills

    def cancel(self, order_id: int) -> int | None:
        order = self.orders.get(order_id)
        if order is None:
            return None
        return self._take(order_id, order.quantity)

    def reduce(self, order_id: int, quantity: int) -> int | None:
        if quantity <= 0 or order_id not in self.orders:
            return None
        return self._take(order_id, quantity)

    def modify(self, order_id: int, price: int, quantity: int) -> list[RefFill] | None:
        order = self.orders.get(order_id)
        if order is None or quantity <= 0 or price % self.tick_size != 0:
            return None
        if price == order.price and quantity <= order.quantity:
            self._take(order_id, order.quantity - quantity)
            return []
        side = order.side
        self._take(order_id, order.quantity)
        return self.add(order_id, side, price, quantity)

    def execute(self, order_id: int, quantity: int) -> list[RefFill] | None:
        order = self.orders.get(order_id)
        if order is None or quantity <= 0:
            return None
        price = order.price
        traded = self._take(order_id, quantity)
        return [RefFill(0, order_id, price, traded)]
