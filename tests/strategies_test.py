import pytest

from lobmm.strategies import AvellanedaStoikov, FixedSpread
from lobmm.strategies.reinforcement_learning import RLEnvironment, RLState


def test_fixed_spread_quotes_symmetric_around_mid() -> None:
    bid, ask, quantity = FixedSpread(half_spread_ticks=50).quote(1_000_050, 300, 0.5)
    assert (bid, ask, quantity) == (1_000_000, 1_000_100, 100)


def test_avellaneda_stoikov_inventory_skews_quotes() -> None:
    strategy = AvellanedaStoikov()
    positive_bid, positive_ask, _ = strategy.quote(10_000, 100, 0.5)
    negative_bid, negative_ask, _ = strategy.quote(10_000, -100, 0.5)
    assert positive_bid < negative_bid
    assert positive_ask < negative_ask


def test_avellaneda_stoikov_formula() -> None:
    strategy = AvellanedaStoikov(gamma=0.01, sigma=20.0, kappa=0.02)
    # reservation = 1000 - 50 * 0.01 * 400 * 0.5 = 900
    assert strategy.reservation_price(1_000, 50, 0.5) == pytest.approx(900.0)
    # spread = 0.01 * 400 * 0.5 + 200 * ln(1.5)
    assert strategy.total_spread(0.5) == pytest.approx(2.0 + 200 * 0.4054651081)
    bid, ask, _ = strategy.quote(1_000, 50, 0.5)
    assert bid < 900 < ask
    with pytest.raises(ValueError):
        strategy.quote(1_000, 0, 1.5)


def test_reinforcement_learning_scaffold_state_and_reward() -> None:
    state = RLState(mid_tick=10_000, inventory=10, time_remaining=0.5,
                    bid_depth=100, ask_depth=120)
    environment = RLEnvironment(inventory_limit=100)
    bid, ask, quantity = environment.action_to_quotes(
        state.mid_tick, state.inventory, bid_offset_ticks=4, ask_offset_ticks=6,
    )
    assert (bid, ask, quantity) == (9_996, 10_006, 100)
    assert environment.reward(5.0, 10, 1.0) > 0.0
