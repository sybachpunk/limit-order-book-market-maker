#include "lob/lobster.hpp"
#include "lob/matching_engine.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <iterator>
#include <random>
#include <unordered_map>
#include <vector>

using lob::Event;
using lob::EventType;
using lob::RejectReason;
using lob::Side;

namespace {

std::vector<Event> of_type(const lob::MatchingEngine& engine, EventType type) {
    std::vector<Event> out;
    for (const Event& event : engine.events()) {
        if (event.type == type) out.push_back(event);
    }
    return out;
}

}  // namespace

// Property test over a random mixed stream. After every command:
//   * the book is never crossed or locked, and its internal links are sound;
//   * every fill pairs a distinct buyer and seller at a price both accepted;
//   * quantity is conserved: an independent per-order ledger, updated only
//     from emitted events, equals the book's resting quantity per order.
TEST(MatchingEngine, RandomStreamsConserveQuantityAndNeverCross) {
    lob::MatchingEngine engine(50'000, 4'096);
    std::mt19937_64 rng(0x5EED);
    std::unordered_map<std::uint64_t, std::int64_t> open;      // ledger
    std::unordered_map<std::uint64_t, std::uint64_t> limit_of;  // limit prices
    std::unordered_map<std::uint64_t, Side> side_of;
    std::vector<std::uint64_t> ids;
    std::uint64_t next_id = 1;

    for (int step = 0; step < 20'000; ++step) {
        engine.clear_events();
        const Side side = rng() % 2 == 0 ? Side::Buy : Side::Sell;
        const auto price = static_cast<std::uint64_t>(9'900 + rng() % 201);
        const auto quantity = static_cast<std::int64_t>(1 + rng() % 20);
        const int action = static_cast<int>(rng() % 10);
        const std::uint64_t target = ids.empty() ? 0 : ids[rng() % ids.size()];

        if (action < 5 || ids.empty()) {
            const std::uint64_t id = next_id++;
            engine.add_limit(id, side, price, quantity);
            ids.push_back(id);
            limit_of[id] = price;
            side_of[id] = side;
        } else if (action == 5) {
            const std::uint64_t id = next_id++;
            side_of[id] = side;
            limit_of[id] = side == Side::Buy ? UINT64_MAX : 0;
            engine.add_market(id, side, quantity);
        } else if (action == 6) {
            engine.cancel(target);
        } else if (action == 7) {
            engine.reduce(target, quantity);
        } else if (action == 8) {
            engine.modify(target, price, quantity);
            limit_of[target] = price;
        } else {
            engine.execute(target, quantity);
        }

        for (const Event& event : engine.events()) {
            switch (event.type) {
                case EventType::Ack:
                    if (event.price != 0) open[event.incoming_id] = event.quantity;
                    break;
                case EventType::Fill: {
                    ASSERT_GT(event.quantity, 0);
                    ASSERT_NE(event.buyer_id, event.seller_id);
                    if (event.incoming_id != 0) {
                        ASSERT_NE(event.buyer_id, 0u);
                        ASSERT_NE(event.seller_id, 0u);
                        ASSERT_LE(event.price, limit_of[event.buyer_id]);
                        ASSERT_GE(event.price, limit_of[event.seller_id]);
                        if (open.contains(event.incoming_id)) {
                            open[event.incoming_id] -= event.quantity;
                        }
                    }
                    open[event.resting_id] -= event.quantity;
                    break;
                }
                case EventType::Cancel:
                    open[event.incoming_id] -= event.quantity;
                    break;
                default:
                    break;
            }
        }
        std::int64_t ledger_total = 0;
        for (auto it = open.begin(); it != open.end();) {
            ASSERT_GE(it->second, 0) << "order " << it->first;
            ASSERT_EQ(engine.book().quantity(it->first), it->second)
                << "order " << it->first << " step " << step;
            ledger_total += it->second;
            it = it->second == 0 ? open.erase(it) : std::next(it);
        }
        ASSERT_EQ(ledger_total, engine.book().total_quantity()) << "step " << step;
        ASSERT_EQ(open.size(), engine.book().order_count()) << "step " << step;
        const auto& book = engine.book();
        if (book.best_bid() != 0 && book.best_ask() != 0) {
            ASSERT_LT(book.best_bid(), book.best_ask()) << "step " << step;
        }
        if (step % 1'000 == 0) {
            ASSERT_EQ(book.check_invariants(), "") << "step " << step;
        }
    }
}

TEST(MatchingEngine, TypedEventsIncludeAckFillAndUpdate) {
    lob::MatchingEngine engine(100, 128);
    engine.add_limit(1, Side::Sell, 10'000, 10);
    EXPECT_EQ(of_type(engine, EventType::Ack).size(), 1u);
    ASSERT_EQ(of_type(engine, EventType::BookUpdate).size(), 1u);
    EXPECT_EQ(of_type(engine, EventType::BookUpdate)[0].ask, 10'000u);

    engine.clear_events();
    engine.add_market(2, Side::Buy, 10);
    const auto fills = of_type(engine, EventType::Fill);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].side, Side::Buy);
    EXPECT_EQ(fills[0].buyer_id, 2u);
    EXPECT_EQ(fills[0].seller_id, 1u);
    EXPECT_EQ(fills[0].price, 10'000u);
    EXPECT_EQ(fills[0].quantity, 10);
}

TEST(MatchingEngine, ModifyEmitsFillsAndKeepsSide) {
    lob::MatchingEngine engine(100, 128);
    engine.add_limit(1, Side::Buy, 10'000, 50);
    engine.add_limit(2, Side::Sell, 10'010, 20);
    engine.clear_events();
    engine.modify(1, 10'010, 50);

    const auto acks = of_type(engine, EventType::Ack);
    ASSERT_EQ(acks.size(), 1u);
    EXPECT_EQ(acks[0].side, Side::Buy);
    const auto fills = of_type(engine, EventType::Fill);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].buyer_id, 1u);
    EXPECT_EQ(fills[0].seller_id, 2u);
    EXPECT_EQ(fills[0].quantity, 20);
    EXPECT_EQ(engine.book().quantity(1), 30);
}

TEST(MatchingEngine, InvalidRequestsRejectWithoutThrowing) {
    lob::MatchingEngine engine(1, 128, 10);
    const auto expect_reject = [&](RejectReason reason) {
        const auto rejects = of_type(engine, EventType::Reject);
        ASSERT_EQ(rejects.size(), 1u);
        EXPECT_EQ(rejects[0].reason, reason);
        EXPECT_EQ(engine.events().size(), 1u);
        engine.clear_events();
    };
    engine.add_limit(1, Side::Buy, 10'000, 0);
    expect_reject(RejectReason::NonPositiveQuantity);
    engine.add_limit(1, Side::Buy, 10'005, 5);
    expect_reject(RejectReason::OffTickPrice);
    engine.add_limit(1, Side::Buy, 10'000, 5);
    engine.clear_events();
    engine.add_limit(1, Side::Sell, 10'100, 5);
    expect_reject(RejectReason::DuplicateId);
    engine.add_limit(2, Side::Sell, 10'100, 5);
    expect_reject(RejectReason::CapacityExceeded);
    engine.cancel(99);
    expect_reject(RejectReason::UnknownId);
    engine.modify(99, 10'000, 5);
    expect_reject(RejectReason::UnknownId);
    engine.execute(99, 5);
    expect_reject(RejectReason::UnknownId);
    EXPECT_EQ(engine.book().order_count(), 1u);
}

TEST(MatchingEngine, ReduceAndExecuteEmitEvents) {
    lob::MatchingEngine engine(100, 128);
    engine.add_limit(1, Side::Sell, 10'000, 50);
    engine.clear_events();
    engine.reduce(1, 20);
    const auto cancels = of_type(engine, EventType::Cancel);
    ASSERT_EQ(cancels.size(), 1u);
    EXPECT_EQ(cancels[0].quantity, 20);
    EXPECT_EQ(cancels[0].side, Side::Sell);

    engine.clear_events();
    engine.execute(1, 100);
    const auto fills = of_type(engine, EventType::Fill);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].quantity, 30);
    EXPECT_EQ(fills[0].incoming_id, 0u);
    EXPECT_EQ(fills[0].seller_id, 1u);
    EXPECT_EQ(fills[0].side, Side::Buy);
    EXPECT_EQ(engine.book().order_count(), 0u);
}

TEST(LobsterReplayer, SeededLiquidityAbsorbsUnknownIds) {
    lob::LobsterReplayer replay(1'000, 100);
    replay.seed(Side::Sell, 10'100, 300);  // three pre-existing orders, say
    replay.seed(Side::Buy, 10'000, 200);

    replay.apply(1, 5, 100, 10'000, 1);   // new bid joins behind the seed
    replay.apply(4, 77, 100, 10'100, -1); // execution of a pre-window ask
    replay.apply(3, 78, 50, 10'000, 1);   // delete of a pre-window bid
    replay.apply(2, 5, 40, 10'000, 1);    // partial cancel of a known order
    replay.apply(5, 0, 300, 10'050, 1);   // hidden execution: no book change
    replay.apply(6, 0, 1'000, 10'050, 0); // cross trade: no book change
    replay.apply(7, 0, 0, -1, -1);        // halt: no book change
    replay.apply(3, 79, 10, 99'900, 1);   // unknown id, no seed at that price

    std::array<std::int64_t, 8> row{};
    replay.write_levels(2, row.data());
    EXPECT_EQ(row[0], 10'100);
    EXPECT_EQ(row[1], 200);
    EXPECT_EQ(row[2], 10'000);
    EXPECT_EQ(row[3], 150 + 60);
    EXPECT_EQ(row[4], 0);  // only one ask level
    EXPECT_EQ(row[6], 0);  // only one bid level

    const auto& stats = replay.stats();
    EXPECT_EQ(stats.messages, 8u);
    EXPECT_EQ(stats.seed_redirects, 2u);
    EXPECT_EQ(stats.unknown_orders, 1u);
    EXPECT_EQ(stats.hidden_executions, 1u);
    EXPECT_EQ(stats.cross_trades, 1u);
    EXPECT_EQ(stats.halts, 1u);
    EXPECT_EQ(stats.rejected, 0u);
}
