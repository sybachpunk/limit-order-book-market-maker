from dataclasses import dataclass
import math


@dataclass(frozen=True)
class AvellanedaStoikov:
    """Avellaneda-Stoikov (2008) quotes.

    reservation price = mid - inventory * gamma * sigma^2 * t
    total spread      = gamma * sigma^2 * t + (2 / gamma) * ln(1 + gamma / kappa)

    Units: prices in exchange price units (LOBSTER: dollars x 10,000),
    inventory in shares, t = fraction of the session remaining in [0, 1].
    So sigma is the mid-price volatility in price units over a whole session,
    gamma (risk aversion) is per price unit per share, and kappa (order-arrival
    decay) is per price unit. For small gamma the spread term is about
    2 / kappa, so kappa sets the base spread and gamma sets the inventory skew.
    """

    gamma: float = 0.1
    sigma: float = 1.0
    kappa: float = 1.5
    quantity: int = 100

    def reservation_price(self, mid: float, inventory: int,
                          time_remaining: float) -> float:
        return mid - inventory * self.gamma * self.sigma ** 2 * time_remaining

    def total_spread(self, time_remaining: float) -> float:
        return (
            self.gamma * self.sigma ** 2 * time_remaining
            + (2.0 / self.gamma) * math.log1p(self.gamma / self.kappa)
        )

    def quote(self, mid_tick: float, inventory: int,
              time_remaining: float) -> tuple[int, int, int]:
        if not 0.0 <= time_remaining <= 1.0:
            raise ValueError("time_remaining must be in [0, 1]")
        if self.gamma <= 0.0 or self.kappa <= 0.0 or self.sigma < 0.0:
            raise ValueError("gamma and kappa must be positive; sigma non-negative")

        reservation = self.reservation_price(mid_tick, inventory, time_remaining)
        half_spread = self.total_spread(time_remaining) / 2.0
        bid = math.floor(reservation - half_spread)
        ask = math.ceil(reservation + half_spread)
        bid = min(bid, ask - 1)
        return bid, ask, self.quantity
