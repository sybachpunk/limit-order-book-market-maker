"""Replay LOBSTER messages and validate the rebuilt book against LOBSTER's
own order-book file after every message.

A LOBSTER file starts mid-session, so its messages refer to orders that were
submitted before the file begins. We seed the book from the first snapshot
(with the first message undone) using one synthetic order per visible level;
later cancels and executions of unknown order ids are applied to the seeded
order at the same side and price. Liquidity deeper than the snapshot's
levels at the start is invisible to us, so mismatches whose price lies beyond
the seeded depth are attributed to that cause; anything else is unexplained.
"""

from __future__ import annotations

import time
from dataclasses import dataclass
from pathlib import Path

import numpy as np

from lobmm.lobster import (
    EVENT_DELETE,
    EVENT_EXECUTE_VISIBLE,
    EVENT_NEW_LIMIT,
    EVENT_PARTIAL_CANCEL,
    book_to_flat,
    infer_tick_size,
    load_lobster_messages,
    load_lobster_order_book,
    messages_to_array,
)
from lobmm.reference import BUY, SELL, ReferenceBook

CAUSE_BEYOND_SEEDED_DEPTH = (
    "liquidity that rested before the file began, deeper than the seeded levels"
)
CAUSE_UNEXPLAINED = "unexplained"

SEED_ID_BASE = 1 << 62  # matches lob::LobsterReplayer::kSeedIdBase


@dataclass(frozen=True)
class ReplayMismatch:
    message_index: int
    level: int
    side: str
    expected_price: int
    expected_size: int
    reconstructed_price: int
    reconstructed_size: int
    cause: str


@dataclass(frozen=True)
class SeedLevel:
    side: int  # 0 buy, 1 sell
    price: int
    size: int


@dataclass
class ReplayReport:
    n_messages: int
    levels: int
    matched_messages: int
    match_pct: float
    mismatch_causes: dict[str, int]
    mismatches: list[ReplayMismatch]
    replay_stats: dict
    seconds: float
    messages_per_second: float
    seed_levels: int
    engine: str
    python_matches_cpp: bool | None = None


def initial_book(messages: np.ndarray, order_book: np.ndarray) -> list[SeedLevel]:
    """The visible book just before message 0: snapshot 0 with message 0 undone."""
    levels: dict[tuple[int, int], int] = {}
    first = order_book[0]
    for level in range(first.shape[0]):
        if first["ask_size"][level] > 0:
            levels[(SELL, int(first["ask_price"][level]))] = int(first["ask_size"][level])
        if first["bid_size"][level] > 0:
            levels[(BUY, int(first["bid_price"][level]))] = int(first["bid_size"][level])

    message = messages[0]
    event_type = int(message["event_type"])
    key = (BUY if int(message["direction"]) == 1 else SELL, int(message["price"]))
    size = int(message["size"])
    if event_type == EVENT_NEW_LIMIT:
        levels[key] = levels.get(key, 0) - size
    elif event_type in (EVENT_PARTIAL_CANCEL, EVENT_DELETE, EVENT_EXECUTE_VISIBLE):
        levels[key] = levels.get(key, 0) + size
    return [
        SeedLevel(side, price, size)
        for (side, price), size in sorted(levels.items())
        if size > 0
    ]


class VisibleLimitBook:
    """Pure-Python LOBSTER replay (the slow reference for the C++ replayer)."""

    def __init__(self, tick_size: int = 1, seeds: list[SeedLevel] | tuple = ()) -> None:
        self.book = ReferenceBook(tick_size)
        self.seed_ids: tuple[dict[int, int], dict[int, int]] = ({}, {})
        next_id = SEED_ID_BASE
        for seed in seeds:
            self.book.add(next_id, seed.side, seed.price, seed.size)
            self.seed_ids[seed.side][seed.price] = next_id
            next_id += 1

    def _apply_to_seed(self, side: int, price: int, size: int) -> None:
        seed_id = self.seed_ids[side].get(price)
        if seed_id is not None and self.book.reduce(seed_id, size) is not None:
            if self.book.quantity(seed_id) == 0:
                del self.seed_ids[side][price]

    def apply_fields(self, event_type: int, order_id: int, size: int,
                     price: int, direction: int) -> None:
        side = BUY if direction == 1 else SELL
        if event_type == EVENT_NEW_LIMIT:
            if direction in (1, -1) and size > 0 and price > 0:
                self.book.add(order_id, side, price, size)
        elif event_type == EVENT_PARTIAL_CANCEL:
            if size > 0 and self.book.reduce(order_id, size) is None:
                self._apply_to_seed(side, price, size)
        elif event_type == EVENT_DELETE:
            if self.book.cancel(order_id) is None and size > 0:
                self._apply_to_seed(side, price, size)
        elif event_type == EVENT_EXECUTE_VISIBLE:
            if size > 0 and self.book.execute(order_id, size) is None:
                self._apply_to_seed(side, price, size)
        # hidden executions, cross trades and halts don't change the visible book

    def row(self, levels: int) -> list[int]:
        return self.book.depth_row(levels)


def replay_python(messages: np.ndarray, seeds: list[SeedLevel], levels: int,
                  tick_size: int = 1) -> np.ndarray:
    book = VisibleLimitBook(tick_size, seeds)
    rows = messages_to_array(messages).tolist()
    out = np.zeros((len(rows), 4 * levels), dtype=np.int64)
    for index, (event_type, order_id, size, price, direction) in enumerate(rows):
        book.apply_fields(event_type, order_id, size, price, direction)
        out[index] = book.row(levels)
    return out


def replay_cpp(messages: np.ndarray, seeds: list[SeedLevel], levels: int,
               tick_size: int = 1) -> tuple[np.ndarray, dict, float]:
    from lobmm import require_engine

    LobsterReplay = require_engine("LobsterReplay")
    adds = int(np.count_nonzero(messages["event_type"] == EVENT_NEW_LIMIT))
    replay = LobsterReplay(order_capacity=adds + len(seeds) + 16, tick_size=tick_size)
    for seed in seeds:
        replay.seed(seed.side, seed.price, seed.size)
    rows = messages_to_array(messages)
    start = time.perf_counter()
    snapshots = replay.apply(rows, levels)
    seconds = time.perf_counter() - start
    return snapshots, replay.stats, seconds


def _seeded_bounds(first_snapshot: np.ndarray) -> tuple[float, float]:
    """Prices beyond these bounds may hold liquidity we never saw: anything
    deeper than the deepest level of the first snapshot, when that snapshot
    shows every level the file has. A side showing fewer levels was fully
    visible, so nothing lies beyond it. (Counting seeds instead would be
    wrong: undoing message 0 can drop a level the snapshot did show.)"""
    bids = first_snapshot["bid_price"][first_snapshot["bid_size"] > 0]
    asks = first_snapshot["ask_price"][first_snapshot["ask_size"] > 0]
    levels = first_snapshot.shape[0]
    bid_floor = float(bids.min()) if len(bids) >= levels else -np.inf
    ask_ceiling = float(asks.max()) if len(asks) >= levels else np.inf
    return bid_floor, ask_ceiling


def validate_replay(
    messages: np.ndarray,
    order_book: np.ndarray,
    levels: int = 5,
    tick_size: int | None = None,
    engine: str = "auto",
    check_reference: bool = False,
    max_mismatches: int | None = 1_000,
) -> ReplayReport:
    """Replay `messages` and compare the top `levels` after every message with
    `order_book` (normalized, from load_lobster_order_book)."""
    if len(messages) != len(order_book):
        raise ValueError(
            f"message/snapshot row count mismatch: "
            f"{len(messages)} messages, {len(order_book)} snapshots"
        )
    if order_book.shape[1] < levels:
        raise ValueError(
            f"snapshot has {order_book.shape[1]} levels, but {levels} were requested"
        )
    if tick_size is None:
        tick_size = infer_tick_size(messages["price"][messages["event_type"] == EVENT_NEW_LIMIT])

    seeds = initial_book(messages, order_book)
    if engine == "auto":
        from lobmm import MatchingEngine

        engine = "cpp" if MatchingEngine is not None else "python"

    python_matches_cpp = None
    if engine == "cpp":
        snapshots, stats, seconds = replay_cpp(messages, seeds, levels, tick_size)
        if check_reference:
            reference = replay_python(messages, seeds, levels, tick_size)
            python_matches_cpp = bool(np.array_equal(reference, snapshots))
    elif engine == "python":
        start = time.perf_counter()
        snapshots = replay_python(messages, seeds, levels, tick_size)
        seconds = time.perf_counter() - start
        stats = {}
    else:
        raise ValueError("engine must be 'auto', 'cpp' or 'python'")

    expected = book_to_flat(order_book[:, :levels])
    bid_floor, ask_ceiling = _seeded_bounds(order_book[0])

    side_masks = {}
    explained = {}
    for side, offset in (("ask", 0), ("bid", 2)):
        exp_price = expected[:, offset::4]
        exp_size = expected[:, offset + 1::4]
        got_price = snapshots[:, offset::4]
        got_size = snapshots[:, offset + 1::4]
        mask = (exp_price != got_price) | (exp_size != got_size)
        if side == "ask":
            beyond = ((exp_price > 0) & (exp_price > ask_ceiling)) | (
                (got_price > 0) & (got_price > ask_ceiling))
        else:
            beyond = ((exp_price > 0) & (exp_price < bid_floor)) | (
                (got_price > 0) & (got_price < bid_floor))
        side_masks[side] = mask
        explained[side] = mask & beyond

    any_mismatch = side_masks["ask"].any(axis=1) | side_masks["bid"].any(axis=1)
    matched = int(len(messages) - np.count_nonzero(any_mismatch))
    n_explained = int(explained["ask"].sum() + explained["bid"].sum())
    n_total = int(side_masks["ask"].sum() + side_masks["bid"].sum())
    causes = {}
    if n_explained:
        causes[CAUSE_BEYOND_SEEDED_DEPTH] = n_explained
    if n_total - n_explained:
        causes[CAUSE_UNEXPLAINED] = n_total - n_explained

    mismatches: list[ReplayMismatch] = []
    rows, cols = np.nonzero(side_masks["ask"] | side_masks["bid"])
    for message_index, level in zip(rows.tolist(), cols.tolist()):
        if max_mismatches is not None and len(mismatches) >= max_mismatches:
            break
        for side, offset in (("ask", 0), ("bid", 2)):
            if not side_masks[side][message_index, level]:
                continue
            column = 4 * level + offset
            mismatches.append(ReplayMismatch(
                message_index=message_index,
                level=level,
                side=side,
                expected_price=int(expected[message_index, column]),
                expected_size=int(expected[message_index, column + 1]),
                reconstructed_price=int(snapshots[message_index, column]),
                reconstructed_size=int(snapshots[message_index, column + 1]),
                cause=(CAUSE_BEYOND_SEEDED_DEPTH
                       if explained[side][message_index, level]
                       else CAUSE_UNEXPLAINED),
            ))

    return ReplayReport(
        n_messages=len(messages),
        levels=levels,
        matched_messages=matched,
        match_pct=100.0 * matched / len(messages) if len(messages) else 100.0,
        mismatch_causes=causes,
        mismatches=mismatches,
        replay_stats=stats,
        seconds=seconds,
        messages_per_second=len(messages) / seconds if seconds > 0 else float("inf"),
        seed_levels=len(seeds),
        engine=engine,
        python_matches_cpp=python_matches_cpp,
    )


def replay_and_validate(
    message_path: str | Path,
    order_book_path: str | Path,
    levels: int = 5,
) -> tuple[int, list[ReplayMismatch]]:
    """Load both files, replay, and return (message count, every mismatch)."""
    messages = load_lobster_messages(message_path)
    order_book = load_lobster_order_book(order_book_path)
    report = validate_replay(messages, order_book, levels, max_mismatches=None)
    return report.n_messages, report.mismatches
