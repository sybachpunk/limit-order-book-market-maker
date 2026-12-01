"""Regenerate every figure, reports/summary.json, and README.md.

    uv run python -m lobmm.report          (or: make report)

Data: the first LOBSTER pair in data/lobster/ (or $LOBMM_DATA_DIR), e.g.
AAPL_2012-06-21_34200000_57600000_message_10.csv plus its _orderbook_10.csv.
Without one, a deterministic synthetic day is generated into data/synthetic/
and every output is labelled synthetic.
"""

from __future__ import annotations

import json
import os
import time
from dataclasses import dataclass
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

from lobmm import benchreport, readme, require_engine  # noqa: E402
from lobmm.backtest import (  # noqa: E402
    BacktestConfig,
    BacktestResult,
    estimate_sigma,
    mid_path,
    run_backtest,
)
from lobmm.lobster import (  # noqa: E402
    EVENT_NEW_LIMIT,
    find_lobster_pair,
    infer_tick_size,
    load_lobster_messages,
    load_lobster_order_book,
    messages_to_array,
)
from lobmm.replay import (  # noqa: E402
    VisibleLimitBook,
    initial_book,
    replay_cpp,
    validate_replay,
)
from lobmm.strategies import AvellanedaStoikov, FixedSpread  # noqa: E402
from lobmm.synthetic import SyntheticConfig, generate_day, write_lobster_files  # noqa: E402

PRICE_SCALE = 10_000.0  # LOBSTER price units per dollar
VALIDATION_LEVELS = 5
BACKTEST_LEVELS = 10
SKEW_TARGETS_TICKS = (0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0)
MAIN_SKEW_TICKS = 4.0


@dataclass
class Dataset:
    source: str
    message_path: Path
    order_book_path: Path
    messages: np.ndarray
    order_book: np.ndarray
    tick_size: int


def load_dataset(root: Path) -> Dataset:
    data_dir = Path(os.environ.get("LOBMM_DATA_DIR", root / "data" / "lobster"))
    pair = find_lobster_pair(data_dir)
    source = "lobster"
    if pair is None:
        source = "synthetic"
        pair = find_lobster_pair(root / "data" / "synthetic")
        if pair is None:
            pair = write_lobster_files(generate_day(SyntheticConfig()),
                                       root / "data" / "synthetic")
    messages = load_lobster_messages(pair[0])
    order_book = load_lobster_order_book(pair[1])
    tick = infer_tick_size(messages["price"][messages["event_type"] == EVENT_NEW_LIMIT])
    return Dataset(source, pair[0], pair[1], messages, order_book, tick)


def measure_binding(dataset: Dataset, sample: int = 20_000) -> dict:
    """Cost of crossing the Python/C++ boundary: the same messages applied in
    one batch call versus one call per message."""
    LobsterReplay = require_engine("LobsterReplay")
    seeds = initial_book(dataset.messages, dataset.order_book)
    rows = messages_to_array(dataset.messages[:sample])
    singles = [rows[i:i + 1] for i in range(len(rows))]

    def fresh():
        replay = LobsterReplay(order_capacity=len(rows) + len(seeds) + 16,
                               tick_size=dataset.tick_size)
        for seed in seeds:
            replay.seed(seed.side, seed.price, seed.size)
        return replay

    best_batch = best_single = float("inf")
    for _ in range(3):
        replay = fresh()
        start = time.perf_counter()
        replay.apply(rows, 0)
        best_batch = min(best_batch, time.perf_counter() - start)
        replay = fresh()
        start = time.perf_counter()
        for single in singles:
            replay.apply(single, 0)
        best_single = min(best_single, time.perf_counter() - start)
    batch_ns = best_batch / len(rows) * 1e9
    single_ns = best_single / len(rows) * 1e9
    return {
        "messages": len(rows),
        "batch_ns_per_message": batch_ns,
        "single_call_ns_per_message": single_ns,
        "overhead_ns_per_call": single_ns - batch_ns,
    }


def dollars(value: float) -> float:
    return value / PRICE_SCALE


def strategy_summary(result: BacktestResult) -> dict:
    a = result.attribution
    return {
        "net_pnl": dollars(a.net_pnl),
        "spread_capture": dollars(a.spread_capture),
        "inventory_pnl": dollars(a.inventory_pnl),
        "adverse_selection": {f"{int(h)}s": dollars(v) for h, v in a.adverse_selection.items()},
        "max_inventory": a.max_inventory,
        "final_inventory": a.final_inventory,
        "inventory_std": a.inventory_std,
        "n_fills": a.n_fills,
        "volume": a.volume,
        "quotes_sent": result.quotes_sent,
        "identity_residual": dollars(a.net_pnl - a.spread_capture - a.inventory_pnl),
    }


def plot_inventory(path: Path, results: dict[str, BacktestResult]) -> None:
    fig, ax = plt.subplots(figsize=(9, 4.5))
    for label, result in results.items():
        hours = (result.times - result.times[0]) / 3600.0
        ax.plot(hours, result.inventory, label=label, linewidth=1.0)
    ax.axhline(0, color="0.6", linewidth=0.8)
    ax.set_xlabel("Hours since the open")
    ax.set_ylabel("Inventory (shares)")
    ax.set_title("Inventory through the day")
    ax.legend()
    fig.tight_layout()
    fig.savefig(path, dpi=150)
    plt.close(fig)


def plot_attribution(path: Path, summaries: dict[str, dict]) -> None:
    parts = ("spread_capture", "inventory_pnl", "net_pnl")
    labels = ("Spread capture", "Inventory PnL", "Net PnL")
    x = np.arange(len(parts))
    width = 0.38
    fig, ax = plt.subplots(figsize=(8, 4.5))
    for offset, (name, summary) in zip((-width / 2, width / 2), summaries.items()):
        ax.bar(x + offset, [summary[p] for p in parts], width, label=name)
    ax.axhline(0, color="0.4", linewidth=0.8)
    ax.set_xticks(x, labels)
    ax.set_ylabel("Dollars")
    ax.set_title("Where the money came from")
    ax.legend()
    fig.tight_layout()
    fig.savefig(path, dpi=150)
    plt.close(fig)


def plot_gamma_sweep(path: Path, sweep: list[dict]) -> None:
    fig, (left, right) = plt.subplots(1, 2, figsize=(11, 4.5))
    risk = [row["inventory_std"] for row in sweep]
    capture = [row["spread_capture"] for row in sweep]
    left.plot(risk, capture, marker="o")
    for row in sweep:
        left.annotate(f"{row['skew_ticks']:g}", (row["inventory_std"], row["spread_capture"]),
                      textcoords="offset points", xytext=(4, 4), fontsize=8)
    left.set_xlabel("Inventory standard deviation (shares)")
    left.set_ylabel("Spread capture ($)")
    left.set_title("Inventory risk vs spread capture\n(labels: skew at the limit, ticks)")
    gammas = [row["gamma"] for row in sweep]
    right.semilogx(gammas, [row["net_pnl"] for row in sweep], marker="o", label="Net PnL")
    right.semilogx(gammas, [row["inventory_pnl"] for row in sweep], marker="s", label="Inventory PnL")
    right.semilogx(gammas, capture, marker="^", label="Spread capture")
    right.axhline(0, color="0.6", linewidth=0.8)
    right.set_xlabel("gamma (risk aversion)")
    right.set_ylabel("Dollars")
    right.set_title("PnL components across gamma")
    right.legend()
    fig.tight_layout()
    fig.savefig(path, dpi=150)
    plt.close(fig)


def write_report(root: Path) -> dict:
    reports = root / "reports"
    reports.mkdir(parents=True, exist_ok=True)
    dataset = load_dataset(root)
    messages = dataset.messages

    validation = validate_replay(messages, dataset.order_book, VALIDATION_LEVELS,
                                 dataset.tick_size, engine="cpp", check_reference=True)
    binding = measure_binding(dataset)

    seeds = initial_book(messages, dataset.order_book)
    snapshots, _, replay_seconds = replay_cpp(messages, seeds, BACKTEST_LEVELS, dataset.tick_size)
    initial_row = np.asarray(VisibleLimitBook(dataset.tick_size, seeds).row(BACKTEST_LEVELS))
    times = messages["time"].astype(np.float64)
    sigma = estimate_sigma(mid_path(snapshots), times)
    tick = dataset.tick_size
    config = BacktestConfig(tick_size=tick)
    kappa = 2.0 / tick  # base AS spread of one tick, comparable to the baseline

    def gamma_for(skew_ticks: float) -> float:
        return skew_ticks * tick / (config.inventory_limit * sigma ** 2)

    def run(strategy) -> BacktestResult:
        return run_backtest(messages, snapshots, strategy, config, initial_row)

    fixed = run(FixedSpread(half_spread_ticks=tick // 2))
    main_gamma = gamma_for(MAIN_SKEW_TICKS)
    avellaneda = run(AvellanedaStoikov(gamma=main_gamma, sigma=sigma, kappa=kappa))
    summaries = {"Fixed spread": strategy_summary(fixed),
                 "Avellaneda-Stoikov": strategy_summary(avellaneda)}

    sweep = []
    for skew in SKEW_TARGETS_TICKS:
        gamma = gamma_for(skew)
        row = strategy_summary(run(AvellanedaStoikov(gamma=gamma, sigma=sigma, kappa=kappa)))
        sweep.append({"skew_ticks": skew, "gamma": gamma, **row})

    plot_inventory(reports / "inventory_paths.png",
                   {"Fixed spread": fixed, "Avellaneda-Stoikov": avellaneda})
    plot_attribution(reports / "pnl_attribution.png", summaries)
    plot_gamma_sweep(reports / "gamma_sweep.png", sweep)

    bench_path = reports / "bench.json"
    bench = benchreport.summary(benchreport.load(bench_path)) if bench_path.exists() else None

    summary = {
        "generated_by": "python -m lobmm.report",
        "data": {
            "source": dataset.source,
            "message_file": dataset.message_path.name,
            "order_book_file": dataset.order_book_path.name,
            "n_messages": int(len(messages)),
            "tick_size": tick,
            "price_scale": PRICE_SCALE,
            "session_seconds": float(times[-1] - times[0]),
        },
        "validation": {
            "levels": VALIDATION_LEVELS,
            "matched_messages": validation.matched_messages,
            "match_pct": validation.match_pct,
            "mismatch_causes": validation.mismatch_causes,
            "first_mismatches": [m.__dict__ for m in validation.mismatches[:20]],
            "python_matches_cpp": validation.python_matches_cpp,
            "seed_levels": validation.seed_levels,
            "replay_stats": validation.replay_stats,
        },
        "replay": {
            "levels_recorded": BACKTEST_LEVELS,
            "seconds": replay_seconds,
            "msgs_per_sec": len(messages) / replay_seconds,
        },
        "binding": binding,
        "bench": bench,
        "calibration": {
            "sigma_price_units_per_session": sigma,
            "kappa": kappa,
            "inventory_limit": config.inventory_limit,
            "requote_seconds": config.requote_seconds,
            "main_skew_ticks": MAIN_SKEW_TICKS,
            "main_gamma": main_gamma,
        },
        "strategies": {
            "fixed_spread": summaries["Fixed spread"],
            "avellaneda_stoikov": summaries["Avellaneda-Stoikov"],
        },
        "gamma_sweep": sweep,
    }
    (reports / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    readme.write_readme(root, summary)
    return summary


def main() -> None:
    root = Path(__file__).resolve().parents[2]
    summary = write_report(root)
    validation = summary["validation"]
    print(f"data: {summary['data']['source']} ({summary['data']['n_messages']:,} messages)")
    print(f"replay match: {validation['match_pct']:.3f}% "
          f"(python == c++: {validation['python_matches_cpp']})")
    for name, row in summary["strategies"].items():
        print(f"{name}: net ${row['net_pnl']:,.2f}, fills {row['n_fills']:,}, "
              f"max inventory {row['max_inventory']:,}")


if __name__ == "__main__":
    main()
