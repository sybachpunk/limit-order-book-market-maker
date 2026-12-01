"""Render README.md from docs/README.template.md and reports/summary.json.

Every result in the README is a {{placeholder}} filled from the summary
(which embeds the benchmark headline numbers), so no result is ever typed by
hand. Rendering fails if any placeholder is left unfilled.
"""

from __future__ import annotations

import json
import re
from pathlib import Path

PLACEHOLDER = re.compile(r"\{\{\s*([a-z0-9_]+)\s*\}\}")
NOT_MEASURED = "not measured yet (run `make bench`)"


def money(value: float) -> str:
    sign = "-" if value < 0 else ""
    return f"{sign}${abs(value):,.2f}"


def _count(value: float) -> str:
    return f"{value:,.0f}"


def _adverse(row: dict) -> str:
    return " / ".join(money(v) for v in row["adverse_selection"].values())


def values(summary: dict) -> dict[str, str]:
    data = summary["data"]
    validation = summary["validation"]
    bench = summary.get("bench") or {}
    binding = summary["binding"]
    fs = summary["strategies"]["fixed_spread"]
    av = summary["strategies"]["avellaneda_stoikov"]
    calibration = summary["calibration"]
    sweep = summary["gamma_sweep"]

    if data["source"] == "synthetic":
        data_sentence = (
            f"a synthetic trading day in LOBSTER format ({data['message_file']}), "
            "generated because no LOBSTER sample is in `data/lobster/` yet; "
            "the strategy results below are therefore synthetic, not market results"
        )
    else:
        data_sentence = f"the LOBSTER sample {data['message_file']}"

    causes = validation["mismatch_causes"]
    if causes:
        cause_text = "; ".join(f"{count:,} level comparisons: {cause}"
                               for cause, count in causes.items())
    else:
        cause_text = "none"

    replay_rates = bench.get("replay_msgs_per_sec") or {}
    array_rate = replay_rates.get("array")
    map_rate = replay_rates.get("map")

    index_rates = bench.get("index_ops_per_sec") or {}
    open_rate = index_rates.get("open_addressing")
    std_rate = index_rates.get("std_unordered_map")
    cancel = (bench.get("mean_ns") or {}).get("CancelLatency", {})

    low, high = sweep[0], sweep[-1]
    out = {
        "index_speedup": (f"{open_rate / std_rate:.1f}x" if open_rate and std_rate
                          else NOT_MEASURED),
        "cancel_array_ns": _count(cancel["array"]) if cancel.get("array") else NOT_MEASURED,
        "cancel_map_ns": _count(cancel["map"]) if cancel.get("map") else NOT_MEASURED,
        "data_sentence": data_sentence,
        "n_messages": _count(data["n_messages"]),
        "match_pct": f"{validation['match_pct']:.2f}%",
        "levels": str(validation["levels"]),
        "mismatch_causes": cause_text,
        "python_matches_cpp": "yes" if validation["python_matches_cpp"] else "no",
        "msgs_per_sec": _count(array_rate) if array_rate else NOT_MEASURED,
        "map_msgs_per_sec": _count(map_rate) if map_rate else NOT_MEASURED,
        "ladder_speedup": f"{array_rate / map_rate:.1f}x" if array_rate and map_rate else NOT_MEASURED,
        "p50_add_ns": _count(bench["p50_add_ns"]) if bench.get("p50_add_ns") else NOT_MEASURED,
        "p99_add_ns": _count(bench["p99_add_ns"]) if bench.get("p99_add_ns") else NOT_MEASURED,
        "hardware": bench.get("hardware") or NOT_MEASURED,
        "compiler": bench.get("compiler") or NOT_MEASURED,
        "cxx_flags": bench.get("cxx_flags") or NOT_MEASURED,
        "dataset_msgs_per_sec": _count(summary["replay"]["msgs_per_sec"]),
        "binding_overhead_ns": _count(binding["overhead_ns_per_call"]),
        "batch_ns_per_message": f"{binding['batch_ns_per_message']:,.0f}",
        "single_ns_per_message": f"{binding['single_call_ns_per_message']:,.0f}",
        "fs_pnl": money(fs["net_pnl"]),
        "fs_spread": money(fs["spread_capture"]),
        "fs_inv": money(fs["inventory_pnl"]),
        "fs_adv": _adverse(fs),
        "fs_maxinv": _count(fs["max_inventory"]),
        "fs_fills": _count(fs["n_fills"]),
        "as_pnl": money(av["net_pnl"]),
        "as_spread": money(av["spread_capture"]),
        "as_inv": money(av["inventory_pnl"]),
        "as_adv": _adverse(av),
        "as_maxinv": _count(av["max_inventory"]),
        "as_fills": _count(av["n_fills"]),
        "sigma_dollars": money(calibration["sigma_price_units_per_session"] / data["price_scale"]),
        "inventory_limit": _count(calibration["inventory_limit"]),
        "main_skew_ticks": f"{calibration['main_skew_ticks']:g}",
        "sweep_low_skew": f"{low['skew_ticks']:g}",
        "sweep_low_std": _count(low["inventory_std"]),
        "sweep_low_spread": money(low["spread_capture"]),
        "sweep_high_skew": f"{high['skew_ticks']:g}",
        "sweep_high_std": _count(high["inventory_std"]),
        "sweep_high_spread": money(high["spread_capture"]),
    }
    return out


def render(template: str, summary: dict) -> str:
    filled = values(summary)

    def replace(match: re.Match) -> str:
        key = match.group(1)
        if key not in filled:
            raise KeyError(f"README placeholder {{{{{key}}}}} has no value")
        return filled[key]

    return PLACEHOLDER.sub(replace, template)


def write_readme(root: Path, summary: dict | None = None) -> Path:
    if summary is None:
        summary = json.loads((root / "reports" / "summary.json").read_text(encoding="utf-8"))
    template = (root / "docs" / "README.template.md").read_text(encoding="utf-8")
    target = root / "README.md"
    target.write_text(render(template, summary), encoding="utf-8")
    return target


if __name__ == "__main__":
    write_readme(Path(__file__).resolve().parents[2])
