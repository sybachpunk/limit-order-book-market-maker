// Verifies the "no heap allocation on the hot path" claim by replacing the
// global operator new with a counting version and running a steady-state mix
// of operations. Its own executable, because the replacement is global.

#include "lob/lobster.hpp"
#include "lob/matching_engine.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <new>
#include <random>
#include <vector>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(memory_sanitizer)
#define LOB_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define LOB_SANITIZED 1
#endif

#ifndef LOB_SANITIZED
namespace {
std::atomic<long long> g_allocations{0};
std::atomic<bool> g_counting{false};
}  // namespace

void* operator new(std::size_t size) {
    if (g_counting.load(std::memory_order_relaxed)) ++g_allocations;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return operator new(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
#endif

namespace {

using lob::Side;

struct Op {
    int kind;  // 0 passive add, 1 cancel, 2 partial cancel, 3 aggressive add,
               // 4 market, 5 execute, 6 modify
    std::uint64_t id;
    Side side;
    std::uint64_t price;
    std::int64_t quantity;
};

constexpr std::uint64_t kMid = 1'000'000;
constexpr std::size_t kOps = 100'000;

// Pre-generated (outside the counted window) mix around a fixed mid; all
// prices stay well inside the array ladder's window.
std::vector<Op> make_ops(std::uint64_t first_id) {
    std::mt19937_64 rng(42);
    std::vector<Op> ops;
    ops.reserve(kOps);
    std::uint64_t next_id = first_id;
    for (std::size_t i = 0; i < kOps; ++i) {
        const Side side = (rng() & 1) ? Side::Buy : Side::Sell;
        const auto depth = static_cast<std::uint64_t>(1 + rng() % 50);
        const std::uint64_t passive = side == Side::Buy ? kMid - depth : kMid + depth;
        const auto quantity = static_cast<std::int64_t>(1 + rng() % 200);
        const auto target = 1 + rng() % (next_id - 1);  // may be dead: fine
        switch (rng() % 7) {
            case 0: ops.push_back({0, next_id++, side, passive, quantity}); break;
            case 1: ops.push_back({1, target, side, 0, 0}); break;
            case 2: ops.push_back({2, target, side, 0, quantity}); break;
            case 3: ops.push_back({3, next_id++, side, side == Side::Buy ? kMid + 2 : kMid - 2, quantity}); break;
            case 4: ops.push_back({4, next_id++, side, 0, quantity}); break;
            case 5: ops.push_back({5, target, side, 0, quantity}); break;
            default: ops.push_back({6, target, side, passive, quantity}); break;
        }
    }
    return ops;
}

template <typename Book>
long long count_book_allocations() {
#ifdef LOB_SANITIZED
    return -1;
#else
    Book book(200'000);
    std::vector<lob::Fill> fills;
    fills.reserve(4'096);
    std::uint64_t id = 1;
    for (std::uint64_t depth = 1; depth <= 50; ++depth) {
        for (int k = 0; k < 20; ++k) {
            book.add(id++, Side::Buy, kMid - depth, 100, fills);
            book.add(id++, Side::Sell, kMid + depth, 100, fills);
        }
    }
    const auto ops = make_ops(id);
    g_allocations = 0;
    g_counting = true;
    for (const Op& op : ops) {
        fills.clear();
        switch (op.kind) {
            case 0: case 3: book.add(op.id, op.side, op.price, op.quantity, fills); break;
            case 1: book.cancel(op.id); break;
            case 2: book.cancel(op.id, op.quantity); break;
            case 4: book.add_market(op.id, op.side, op.quantity, fills); break;
            case 5: book.execute(op.id, op.quantity, fills); break;
            default: book.modify(op.id, op.price, op.quantity, fills); break;
        }
    }
    g_counting = false;
    return g_allocations.load();
#endif
}

}  // namespace

TEST(HotPathAllocations, ArrayLadderBookAllocatesNothing) {
#ifdef LOB_SANITIZED
    GTEST_SKIP() << "operator new is owned by the sanitizer runtime";
#else
    EXPECT_EQ(count_book_allocations<lob::OrderBook>(), 0);
#endif
}

// Positive control: proves the counter works, and shows the cost the array
// ladder avoids (std::map allocates a node per new price level).
TEST(HotPathAllocations, MapLadderBookAllocatesPerLevel) {
#ifdef LOB_SANITIZED
    GTEST_SKIP() << "operator new is owned by the sanitizer runtime";
#else
    EXPECT_GT(count_book_allocations<lob::MapOrderBook>(), 0);
#endif
}

TEST(HotPathAllocations, MatchingEngineAllocatesNothing) {
#ifdef LOB_SANITIZED
    GTEST_SKIP() << "operator new is owned by the sanitizer runtime";
#else
    lob::MatchingEngine engine(200'000, 4'096);
    std::uint64_t id = 1;
    for (std::uint64_t depth = 1; depth <= 50; ++depth) {
        for (int k = 0; k < 20; ++k) {
            engine.add_limit(id++, Side::Buy, kMid - depth, 100);
            engine.add_limit(id++, Side::Sell, kMid + depth, 100);
            engine.clear_events();
        }
    }
    const auto ops = make_ops(id);
    g_allocations = 0;
    g_counting = true;
    for (const Op& op : ops) {
        engine.clear_events();
        switch (op.kind) {
            case 0: case 3: engine.add_limit(op.id, op.side, op.price, op.quantity); break;
            case 1: engine.cancel(op.id); break;
            case 2: engine.reduce(op.id, op.quantity); break;
            case 4: engine.add_market(op.id, op.side, op.quantity); break;
            case 5: engine.execute(op.id, op.quantity); break;
            default: engine.modify(op.id, op.price, op.quantity); break;
        }
    }
    g_counting = false;
    EXPECT_EQ(g_allocations.load(), 0);
#endif
}

TEST(HotPathAllocations, LobsterReplayAllocatesNothingAfterSeeding) {
#ifdef LOB_SANITIZED
    GTEST_SKIP() << "operator new is owned by the sanitizer runtime";
#else
    lob::LobsterReplayer replay(200'000, 100);
    for (std::uint64_t level = 1; level <= 10; ++level) {
        replay.seed(Side::Buy, 1'000'000 - 100 * level, 500);
        replay.seed(Side::Sell, 1'000'000 + 100 * level, 500);
    }
    std::vector<std::int64_t> row(40);
    g_allocations = 0;
    g_counting = true;
    for (std::int64_t i = 1; i <= 50'000; ++i) {
        const std::int64_t price = 1'000'000 - 100 * (1 + i % 10);
        replay.apply(1, static_cast<std::uint64_t>(i), 100, price, 1);
        replay.apply(4, static_cast<std::uint64_t>(i), 40, price, 1);
        replay.apply(2, static_cast<std::uint64_t>(i), 10, price, 1);
        replay.apply(3, static_cast<std::uint64_t>(i), 50, price, 1);
        replay.apply(4, 999'999'999, 1, 1'000'000 + 100, -1);  // pre-window order
        replay.write_levels(10, row.data());
    }
    g_counting = false;
    EXPECT_EQ(g_allocations.load(), 0);
#endif
}
