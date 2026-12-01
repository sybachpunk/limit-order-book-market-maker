from dataclasses import dataclass


@dataclass(frozen=True)
class RLState:
    mid_tick: int
    inventory: int
    time_remaining: float
    bid_depth: int
    ask_depth: int


@dataclass(frozen=True)
class RLEnvironment:
    inventory_limit: int = 100

    def action_to_quotes(
        self,
        mid_tick: int,
        inventory: int,
        bid_offset_ticks: int,
        ask_offset_ticks: int,
        quantity: int = 100,
    ) -> tuple[int, int, int]:
        del inventory
        bid = mid_tick - max(1, bid_offset_ticks)
        ask = mid_tick + max(1, ask_offset_ticks)
        return bid, ask, quantity

    def reward(
        self,
        spread_capture: float,
        inventory_change: int,
        mark_change: float,
        risk_aversion: float = 0.001,
    ) -> float:
        mark_risk = risk_aversion * inventory_change * inventory_change
        return spread_capture + inventory_change * mark_change - mark_risk
