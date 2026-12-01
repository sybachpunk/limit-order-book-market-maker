from pathlib import Path

import numpy as np
import pytest

from lobmm import MatchingEngine
from lobmm.lobster import load_lobster_messages, load_lobster_order_book
from lobmm.replay import (
    CAUSE_BEYOND_SEEDED_DEPTH,
    CAUSE_UNEXPLAINED,
    initial_book,
    replay_and_validate,
    validate_replay,
)
from lobmm.synthetic import SyntheticConfig, generate_day, write_lobster_files

needs_engine = pytest.mark.skipif(MatchingEngine is None, reason="C++ extension not built")


def write(tmp_path: Path, messages: list, book: list) -> tuple[Path, Path]:
    np.savetxt(tmp_path / "messages.txt", np.array(messages, dtype=np.float64),
               delimiter=",", fmt="%.9g")
    np.savetxt(tmp_path / "book.txt", np.array(book, dtype=np.int64), delimiter=",", fmt="%d")
    return tmp_path / "messages.txt", tmp_path / "book.txt"


def test_synthetic_lobster_top_two(tmp_path: Path) -> None:
    paths = write(
        tmp_path,
        [
            [0.0, 1, 11, 100, 9900, 1],
            [1.0, 1, 12, 80, 9910, 1],
            [2.0, 1, 21, 60, 10000, -1],
            [3.0, 1, 22, 40, 10010, -1],
            [4.0, 2, 11, 25, 9900, 1],
        ],
        [
            [0, 0, 9900, 100, 0, 0, 0, 0],
            [0, 0, 9910, 80, 0, 0, 9900, 100],
            [10000, 60, 9910, 80, 0, 0, 9900, 100],
            [10000, 60, 9910, 80, 10010, 40, 9900, 100],
            [10000, 60, 9910, 80, 10010, 40, 9900, 75],
        ],
    )
    count, mismatches = replay_and_validate(*paths, levels=2)
    assert count == 5
    assert not mismatches


def test_placeholders_cross_trades_and_preexisting_orders(tmp_path: Path) -> None:
    """Real files use +/-9999999999 for empty levels, contain type 6 cross
    trades, and refer to orders that rested before the file began."""
    ask_empty, bid_empty = 9_999_999_999, -9_999_999_999
    paths = write(
        tmp_path,
        [
            [34200.0, 1, 50, 100, 10_000, 1],   # new bid behind 200 pre-existing
            [34200.5, 4, 7, 100, 10_100, -1],   # executes a pre-window ask
            [34201.0, 6, -1, 5_000, 10_050, 0],  # opening cross: no book change
            [34201.5, 3, 8, 200, 10_000, 1],    # deletes the pre-window bids
        ],
        [
            [10_100, 300, 10_000, 300, ask_empty, 0, bid_empty, 0],
            [10_100, 200, 10_000, 300, ask_empty, 0, bid_empty, 0],
            [10_100, 200, 10_000, 300, ask_empty, 0, bid_empty, 0],
            [10_100, 200, 10_000, 100, ask_empty, 0, bid_empty, 0],
        ],
    )
    messages = load_lobster_messages(paths[0])
    book = load_lobster_order_book(paths[1])
    assert book["ask_price"][0, 1] == 0  # placeholder normalized
    seeds = initial_book(messages, book)
    assert [(s.side, s.price, s.size) for s in seeds] == [(0, 10_000, 200), (1, 10_100, 300)]
    for engine in (["python"] + (["cpp"] if MatchingEngine is not None else [])):
        report = validate_replay(messages, book, levels=2, tick_size=100, engine=engine)
        assert report.match_pct == 100.0, engine


def test_mismatches_are_classified(tmp_path: Path) -> None:
    # The file claims a size the messages cannot explain.
    paths = write(
        tmp_path,
        [[0.0, 1, 1, 100, 9_900, 1], [1.0, 1, 2, 100, 9_800, 1]],
        [[0, 0, 9_900, 100, 0, 0, 0, 0], [0, 0, 9_900, 999, 0, 0, 9_800, 100]],
    )
    count, mismatches = replay_and_validate(*paths, levels=2)
    assert count == 2
    assert [(m.message_index, m.side, m.cause) for m in mismatches] == [
        (1, "bid", CAUSE_UNEXPLAINED)
    ]


def test_hidden_depth_counts_from_first_snapshot_not_seeds(tmp_path: Path) -> None:
    """Message 0 adds a new best bid, which pushes the real second level
    (9,800) out of the 2-level snapshot. Undoing message 0 leaves one seeded
    level, but the side was not fully visible, so the 9,800 level that
    appears later is pre-window depth, not an unexplained mismatch."""
    paths = write(
        tmp_path,
        [[0.0, 1, 1, 50, 9_950, 1], [1.0, 3, 77, 100, 9_900, 1]],
        [[0, 0, 9_950, 50, 0, 0, 9_900, 100], [0, 0, 9_950, 50, 0, 0, 9_800, 100]],
    )
    count, mismatches = replay_and_validate(*paths, levels=2)
    assert count == 2
    assert [(m.message_index, m.level, m.cause) for m in mismatches] == [
        (1, 1, CAUSE_BEYOND_SEEDED_DEPTH)
    ]


@needs_engine
def test_synthetic_day_cpp_matches_python_and_file(tmp_path: Path) -> None:
    config = SyntheticConfig(seed=3, end_time=34_200.0 + 1_800.0)  # 30 minutes
    message_path, book_path = write_lobster_files(generate_day(config), tmp_path)
    messages = load_lobster_messages(message_path)
    book = load_lobster_order_book(book_path)
    assert len(messages) > 5_000
    report = validate_replay(messages, book, levels=5, tick_size=100,
                             engine="cpp", check_reference=True)
    assert report.python_matches_cpp is True
    assert report.replay_stats["seed_redirects"] > 0
    assert report.replay_stats["crossed_adds"] == 0
    # Only liquidity that rested before the file, deeper than its 10 levels,
    # can be missing; it shows up when the price drifts that far early on.
    assert set(report.mismatch_causes) <= {CAUSE_BEYOND_SEEDED_DEPTH}
    assert report.match_pct > 90.0
