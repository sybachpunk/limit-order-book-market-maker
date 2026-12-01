from dataclasses import dataclass
import math


@dataclass(frozen=True)
class FixedSpread:
    """Naive baseline: quote mid +/- a fixed half spread, ignoring inventory.

    half_spread_ticks is in exchange price units (LOBSTER: dollars x 10,000;
    one cent = 100).
    """

    half_spread_ticks: int = 10
    quantity: int = 100

    def quote(self, mid_tick: float, inventory: int = 0,
              time_remaining: float = 1.0) -> tuple[int, int, int]:
        del inventory, time_remaining
        return (
            math.floor(mid_tick - self.half_spread_ticks),
            math.ceil(mid_tick + self.half_spread_ticks),
            self.quantity,
        )
