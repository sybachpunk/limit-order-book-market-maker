// Phase 4 benchmarks. Every operation is measured for both ladders
// (flat tick-indexed array vs std::map) so the faster one can be chosen on
// evidence. Latency benchmarks time each operation individually and report
// p50 / p99 / p99.9; throughput benchmarks report items per second.
//
// Run:  lob_bench --benchmark_out=reports/bench.json --benchmark_out_format=json
// then: uv run python -m lobmm.benchreport  (renders reports/bench.md)

#include "cycle_timer.hpp"
#include "lob/order_book.hpp"
#include "lob/order_index.hpp"

#include <benchmark/benchmark.h>

#include <cstdint>
#include <memory>
#include <random>
#include <unordered_map>
#include <vector>

#ifndef LOB_COMPILER
#define LOB_COMPILER "unknown"
#endif
#ifndef LOB_BUILD_TYPE
#define LOB_BUILD_TYPE "unknown"
#endif
#ifndef LOB_CXX_FLAGS
#define LOB_CXX_FLAGS ""
#endif

using lob::Fill;
using lob::Side;

namespace {

constexpr std::uint64_t kMid = 1'000'000;
constexpr std::uint64_t kLevels = 50;          // per side in the steady-state book
constexpr std::uint64_t kOrdersPerLevel = 10;
constexpr std::size_t kSamples = 200'000;

const lob::bench::CycleTimer& timer() {
    static const lob::bench::CycleTimer instance = lob::bench::CycleTimer::calibrate();
    return instance;
}

void report(benchmark::State& state, std::vector<double>& samples) {
    const auto p = lob::bench::summarize(samples);
    state.counters["p50_ns"] = p.p50;
    state.counters["p99_ns"] = p.p99;
    state.counters["p999_ns"] = p.p999;
    state.counters["mean_ns"] = p.mean;
}

std::uint64_t price_for(Side side, std::uint64_t level) {
    return side == Side::Buy ? kMid - level : kMid + level;
}

// Book with kLevels levels per side, kOrdersPerLevel orders each. Returns
// the ids of all resting orders.
template <typename Book>
std::vector<std::uint64_t> fill_book(Book& book, std::uint64_t& next_id) {
    std::vector<std::uint64_t> ids;
    std::vector<Fill> fills;
    for (std::uint64_t level = 1; level <= kLevels; ++level) {
        for (std::uint64_t k = 0; k < kOrdersPerLevel; ++k) {
            for (Side side : {Side::Buy, Side::Sell}) {
                book.add(next_id, side, price_for(side, level), 100, fills);
                ids.push_back(next_id++);
            }
        }
    }
    return ids;
}

// Add a non-crossing limit order at a random level, then (untimed) cancel it.
template <typename Book>
void BM_AddLatency(benchmark::State& state) {
    Book book(1'000'000);
    std::uint64_t next_id = 1;
    fill_book(book, next_id);
    std::mt19937_64 rng(1);
    std::vector<Fill> fills;
    fills.reserve(64);
    std::vector<double> samples(kSamples);
    for (auto _ : state) {
        for (std::size_t i = 0; i < kSamples; ++i) {
            const Side side = (rng() & 1) ? Side::Buy : Side::Sell;
            const std::uint64_t price = price_for(side, 1 + rng() % kLevels);
            const std::uint64_t id = next_id++;
            const std::uint64_t start = lob::bench::now_ticks();
            book.add(id, side, price, 100, fills);
            const std::uint64_t stop = lob::bench::now_ticks();
            samples[i] = timer().to_ns(stop - start);
            book.cancel(id);
        }
    }
    report(state, samples);
}

// Cancel a random resting order, then (untimed) replace it.
template <typename Book>
void BM_CancelLatency(benchmark::State& state) {
    Book book(1'000'000);
    std::uint64_t next_id = 1;
    auto live = fill_book(book, next_id);
    std::mt19937_64 rng(2);
    std::vector<Fill> fills;
    fills.reserve(64);
    std::vector<double> samples(kSamples);
    for (auto _ : state) {
        for (std::size_t i = 0; i < kSamples; ++i) {
            const std::size_t pick = rng() % live.size();
            const lob::Order* order = book.find(live[pick]);
            const Side side = order->side;
            const std::uint64_t price = order->price;
            const std::uint64_t start = lob::bench::now_ticks();
            book.cancel(live[pick]);
            const std::uint64_t stop = lob::bench::now_ticks();
            samples[i] = timer().to_ns(stop - start);
            live[pick] = next_id;
            book.add(next_id++, side, price, 100, fills);
        }
    }
    report(state, samples);
}

// Aggressive order that trades against the head of the best level (and
// sometimes the next order), then (untimed) replenish the consumed liquidity.
template <typename Book>
void BM_MatchLatency(benchmark::State& state) {
    Book book(1'000'000);
    std::uint64_t next_id = 1;
    fill_book(book, next_id);
    std::mt19937_64 rng(3);
    std::vector<Fill> fills;
    std::vector<Fill> scratch;
    fills.reserve(64);
    std::size_t fill_count = 0;
    std::vector<double> samples(kSamples);
    for (auto _ : state) {
        for (std::size_t i = 0; i < kSamples; ++i) {
            const Side side = (rng() & 1) ? Side::Buy : Side::Sell;
            const std::uint64_t touch = side == Side::Buy ? book.best_ask() : book.best_bid();
            const auto quantity = static_cast<std::int64_t>(1 + rng() % 150);
            fills.clear();
            const std::uint64_t start = lob::bench::now_ticks();
            book.add(next_id++, side, touch, quantity, fills);
            const std::uint64_t stop = lob::bench::now_ticks();
            samples[i] = timer().to_ns(stop - start);
            // Replenish: replace each fully consumed resting order with a fresh
            // 100-share order near the touch (replacing only the filled amount
            // would fragment the queue into tiny orders), and remove any
            // remainder of the aggressor that came to rest.
            book.cancel(next_id - 1);
            const Side hit = side == Side::Buy ? Side::Sell : Side::Buy;
            for (const Fill& fill : fills) {
                if (!book.contains(fill.resting_id)) {
                    book.add(next_id++, hit, price_for(hit, 1 + rng() % 3), 100, scratch);
                }
            }
            fill_count += fills.size();
        }
    }
    report(state, samples);
    state.counters["fills_per_op"] =
        static_cast<double>(fill_count) / static_cast<double>(kSamples);
}

// A LOBSTER-like message stream (adds, cancels, partial cancels and
// executions around a drifting mid), recorded once against the map book
// and replayed into a fresh book each iteration.
struct Command {
    int op;  // 0 add, 1 cancel, 2 partial cancel, 3 execute
    std::uint64_t id;
    Side side;
    std::uint64_t price;
    std::int64_t quantity;
};

const std::vector<Command>& replay_stream() {
    static const std::vector<Command> stream = [] {
        constexpr std::size_t kMessages = 1'000'000;
        std::vector<Command> commands;
        commands.reserve(kMessages);
        lob::MapOrderBook book(kMessages);
        std::vector<std::uint64_t> live;
        std::vector<Fill> fills;
        std::mt19937_64 rng(4);
        std::uint64_t next_id = 1;
        std::int64_t mid = static_cast<std::int64_t>(kMid);
        while (commands.size() < kMessages) {
            mid += static_cast<std::int64_t>(rng() % 3) - 1;
            const int roll = static_cast<int>(rng() % 100);
            fills.clear();
            if (roll < 50 || live.size() < 100) {
                const Side side = (rng() & 1) ? Side::Buy : Side::Sell;
                const std::uint64_t best_opposite =
                    side == Side::Buy ? book.best_ask() : book.best_bid();
                auto price = static_cast<std::uint64_t>(
                    side == Side::Buy ? mid - static_cast<std::int64_t>(1 + rng() % 30)
                                      : mid + static_cast<std::int64_t>(1 + rng() % 30));
                // Exchange messages never cross: clamp to the passive side.
                if (best_opposite != 0 && side == Side::Buy && price >= best_opposite) {
                    price = best_opposite - 1;
                }
                if (best_opposite != 0 && side == Side::Sell && price <= best_opposite) {
                    price = best_opposite + 1;
                }
                const auto quantity = static_cast<std::int64_t>(100 * (1 + rng() % 5));
                book.add(next_id, side, price, quantity, fills);
                commands.push_back({0, next_id, side, price, quantity});
                live.push_back(next_id++);
            } else if (roll < 85) {
                const std::size_t pick = rng() % live.size();
                const std::uint64_t id = live[pick];
                live[pick] = live.back();
                live.pop_back();
                if (!book.contains(id)) continue;
                if (roll < 78) {
                    book.cancel(id);
                    commands.push_back({1, id, Side::Buy, 0, 0});
                } else {
                    book.cancel(id, 50);
                    commands.push_back({2, id, Side::Buy, 0, 50});
                    if (book.contains(id)) live.push_back(id);
                }
            } else {
                const Side resting = (rng() & 1) ? Side::Buy : Side::Sell;
                std::uint64_t head = 0;
                const auto take_head = [&head](std::uint64_t, const lob::PriceLevel& level) {
                    head = level.head()->id;
                };
                if (resting == Side::Buy) book.visit_bids(take_head, 1);
                else book.visit_asks(take_head, 1);
                if (head == 0) continue;
                book.execute(head, 100, fills);
                commands.push_back({3, head, resting, 0, 100});
            }
        }
        return commands;
    }();
    return stream;
}

template <typename Book>
void BM_ReplayThroughput(benchmark::State& state) {
    const auto& stream = replay_stream();
    std::vector<Fill> fills;
    fills.reserve(64);
    for (auto _ : state) {
        state.PauseTiming();
        auto book = std::make_unique<Book>(stream.size());
        state.ResumeTiming();
        for (const Command& command : stream) {
            fills.clear();
            switch (command.op) {
                case 0: book->add(command.id, command.side, command.price, command.quantity, fills); break;
                case 1: book->cancel(command.id); break;
                case 2: book->cancel(command.id, command.quantity); break;
                default: book->execute(command.id, command.quantity, fills); break;
            }
        }
        benchmark::DoNotOptimize(book->best_bid());
        state.PauseTiming();
        book.reset();
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(stream.size()));
}

// Order-id index: one erase + one insert + one lookup per item, with 100k
// live keys, for the open-addressing index vs std::unordered_map.
template <typename Index>
struct IndexOps;

template <>
struct IndexOps<lob::OrderIndex> {
    static lob::OrderIndex make() { return lob::OrderIndex(1'000'000); }
    static void insert(lob::OrderIndex& index, std::uint64_t key, lob::Order* value) { index.insert(key, value); }
    static void erase(lob::OrderIndex& index, std::uint64_t key) { index.erase(key); }
    static lob::Order* find(const lob::OrderIndex& index, std::uint64_t key) { return index.find(key); }
};

using StdIndex = std::unordered_map<std::uint64_t, lob::Order*>;
template <>
struct IndexOps<StdIndex> {
    static StdIndex make() {
        StdIndex index;
        index.reserve(1'000'000);
        return index;
    }
    static void insert(StdIndex& index, std::uint64_t key, lob::Order* value) { index.emplace(key, value); }
    static void erase(StdIndex& index, std::uint64_t key) { index.erase(key); }
    static lob::Order* find(const StdIndex& index, std::uint64_t key) {
        const auto it = index.find(key);
        return it == index.end() ? nullptr : it->second;
    }
};

template <typename Index>
void BM_IndexChurn(benchmark::State& state) {
    using Ops = IndexOps<Index>;
    Index index = Ops::make();
    lob::Order order;
    std::vector<std::uint64_t> live(100'000);
    std::uint64_t next_key = 1;
    for (auto& key : live) {
        key = next_key;
        next_key += 7;  // exchange ids are increasing with gaps
        Ops::insert(index, key, &order);
    }
    std::mt19937_64 rng(5);
    for (auto _ : state) {
        const std::size_t pick = rng() % live.size();
        Ops::erase(index, live[pick]);
        live[pick] = next_key;
        next_key += 7;
        Ops::insert(index, live[pick], &order);
        benchmark::DoNotOptimize(Ops::find(index, live[rng() % live.size()]));
    }
    state.SetItemsProcessed(state.iterations());
}

}  // namespace

BENCHMARK(BM_AddLatency<lob::OrderBook>)->Name("AddLatency/array")->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_AddLatency<lob::MapOrderBook>)->Name("AddLatency/map")->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_CancelLatency<lob::OrderBook>)->Name("CancelLatency/array")->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_CancelLatency<lob::MapOrderBook>)->Name("CancelLatency/map")->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_MatchLatency<lob::OrderBook>)->Name("MatchLatency/array")->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_MatchLatency<lob::MapOrderBook>)->Name("MatchLatency/map")->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ReplayThroughput<lob::OrderBook>)->Name("ReplayThroughput/array")->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ReplayThroughput<lob::MapOrderBook>)->Name("ReplayThroughput/map")->Unit(benchmark::kMillisecond);
BENCHMARK(BM_IndexChurn<lob::OrderIndex>)->Name("IndexChurn/open_addressing");
BENCHMARK(BM_IndexChurn<StdIndex>)->Name("IndexChurn/std_unordered_map");

int main(int argc, char** argv) {
    benchmark::AddCustomContext("compiler", LOB_COMPILER);
    benchmark::AddCustomContext("build_type", LOB_BUILD_TYPE);
    benchmark::AddCustomContext("cxx_flags", LOB_CXX_FLAGS);
    benchmark::AddCustomContext(
        "timer", LOB_HAVE_TSC ? "rdtsc, calibrated against steady_clock"
                              : "steady_clock");
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
