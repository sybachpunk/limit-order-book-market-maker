from pathlib import Path

from lobmm.readme import PLACEHOLDER, render

ROOT = Path(__file__).resolve().parents[1]


def fake_summary() -> dict:
    strategy = {
        "net_pnl": 12.5, "spread_capture": 20.0, "inventory_pnl": -7.5,
        "adverse_selection": {"1s": 1.0, "10s": 2.0, "60s": 3.0},
        "max_inventory": 900, "n_fills": 42, "inventory_std": 100.0,
    }
    sweep_row = {"skew_ticks": 1.0, "inventory_std": 100.0, "spread_capture": 20.0}
    return {
        "data": {"source": "synthetic", "message_file": "x_message_10.csv",
                 "n_messages": 1000, "price_scale": 10_000.0},
        "validation": {"match_pct": 99.5, "levels": 5, "mismatch_causes": {},
                       "python_matches_cpp": True},
        "bench": None,
        "binding": {"overhead_ns_per_call": 900.0, "batch_ns_per_message": 50.0,
                    "single_call_ns_per_message": 950.0},
        "replay": {"msgs_per_sec": 1e6},
        "strategies": {"fixed_spread": strategy, "avellaneda_stoikov": strategy},
        "calibration": {"sigma_price_units_per_session": 5_000.0, "inventory_limit": 2_000,
                        "main_skew_ticks": 4.0},
        "gamma_sweep": [sweep_row, sweep_row],
    }


def test_template_renders_every_placeholder() -> None:
    template = (ROOT / "docs" / "README.template.md").read_text(encoding="utf-8")
    rendered = render(template, fake_summary())
    assert not PLACEHOLDER.search(rendered)
    assert "$12.50" in rendered
    assert "synthetic" in rendered
