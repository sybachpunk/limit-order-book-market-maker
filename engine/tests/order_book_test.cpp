#include "lob/order_book.hpp"

#include <gtest/gtest.h>

#include <random>
#include <tuple>
#include <unordered_map>
#include <vector>

using lob::Fill;
using lob::Side;

// Every core test runs against both ladder implementations.
template <typename Book>
class OrderBookCore : public ::testing::Test {};

using BookTypes = ::testing::Types<lob::OrderBook, lob::MapOrderBook>;
TYPED_TEST_SUITE(OrderBookCore, BookTypes);

TYPED_TEST(OrderBookCore, EmptyBook) {
    TypeParam book(1'000);
    EXPECT_EQ(book.best_bid(), 0u);
    EXPECT_EQ(book.best_ask(), 0u);
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_EQ(book.level_count(), 0u);
    EXPECT_EQ(book.total_quantity(), 0);
    EXPECT_FALSE(book.cancel(42));
    EXPECT_TRUE(book.add_market(1, Side::Buy, 10).empty());
}

TYPED_TEST(OrderBookCore, CrossingOrdersFillAtRestingPrice) {
    TypeParam book(1'000);
    book.add(1, Side::Sell, 10'000, 100);
    const auto fills = book.add(2, Side::Buy, 10'500, 40);

    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].incoming_id, 2u);
    EXPECT_EQ(fills[0].resting_id, 1u);
    EXPECT_EQ(fills[0].buyer_id, 2u);
    EXPECT_EQ(fills[0].seller_id, 1u);
    EXPECT_EQ(fills[0].price, 10'000u);
    EXPECT_EQ(fills[0].quantity, 40);
    EXPECT_EQ(book.best_ask(), 10'000u);
    EXPECT_EQ(book.ask_quantity(10'000), 60);
    EXPECT_EQ(book.best_bid(), 0u);
    EXPECT_EQ(book.check_invariants(), "");
}

TYPED_TEST(OrderBookCore, AggressorWalksSeveralLevels) {
    TypeParam book(1'000);
    book.add(1, Side::Sell, 10'000, 10);
    book.add(2, Side::Sell, 10'001, 10);
    book.add(3, Side::Sell, 10'003, 10);
    const auto fills = book.add(4, Side::Buy, 10'002, 25);
    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].price, 10'000u);
    EXPECT_EQ(fills[1].price, 10'001u);
    EXPECT_EQ(book.best_bid(), 10'002u);
    EXPECT_EQ(book.bid_quantity(10'002), 5);
    EXPECT_EQ(book.best_ask(), 10'003u);
    EXPECT_EQ(book.check_invariants(), "");
}

TYPED_TEST(OrderBookCore, PartialFillAndCancel) {
    TypeParam book(1'000);
    book.add(1, Side::Buy, 9'999, 100);
    const auto fills = book.add(2, Side::Sell, 9'999, 150);

    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].quantity, 100);
    EXPECT_EQ(book.order_count(), 1u);
    EXPECT_EQ(book.best_ask(), 9'999u);
    EXPECT_EQ(book.ask_quantity(9'999), 50);

    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_EQ(book.level_count(), 0u);
}

TYPED_TEST(OrderBookCore, CancelOfFilledOrderDoesNotExist) {
    TypeParam book(1'000);
    book.add(1, Side::Sell, 10'100, 20);
    book.add(2, Side::Buy, 10'100, 20);
    EXPECT_FALSE(book.cancel(1));
    EXPECT_FALSE(book.cancel(2));
    EXPECT_EQ(book.order_count(), 0u);
}

TYPED_TEST(OrderBookCore, PriceTimePriorityAcrossThreeOrders) {
    TypeParam book(1'000);
    book.add(11, Side::Sell, 10'000, 10);
    book.add(12, Side::Sell, 10'000, 10);
    book.add(13, Side::Sell, 10'000, 10);

    const auto fills = book.add(20, Side::Buy, 10'000, 25);
    ASSERT_EQ(fills.size(), 3u);
    EXPECT_EQ(fills[0].resting_id, 11u);
    EXPECT_EQ(fills[0].quantity, 10);
    EXPECT_EQ(fills[1].resting_id, 12u);
    EXPECT_EQ(fills[1].quantity, 10);
    EXPECT_EQ(fills[2].resting_id, 13u);
    EXPECT_EQ(fills[2].quantity, 5);
    EXPECT_EQ(book.ask_quantity(10'000), 5);
}

TYPED_TEST(OrderBookCore, PartialCancelPreservesPriority) {
    TypeParam book(1'000);
    book.add(1, Side::Buy, 9'900, 100);
    book.add(2, Side::Buy, 9'900, 100);
    EXPECT_TRUE(book.cancel(1, 40));
    EXPECT_EQ(book.bid_quantity(9'900), 160);

    const auto fills = book.add(3, Side::Sell, 9'900, 50);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].resting_id, 1u);
    EXPECT_EQ(fills[0].quantity, 50);
}

TYPED_TEST(OrderBookCore, IncreaseQuantityByModifyLosesPriority) {
    TypeParam book(1'000);
    book.add(1, Side::Buy, 9'900, 100);
    book.add(2, Side::Buy, 9'900, 100);
    std::vector<Fill> fills;
    EXPECT_TRUE(book.modify(1, 9'900, 150, fills));
    EXPECT_TRUE(fills.empty());

    fills = book.add(3, Side::Sell, 9'900, 120);
    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].resting_id, 2u);
    EXPECT_EQ(fills[1].resting_id, 1u);
}

TYPED_TEST(OrderBookCore, DecreaseQuantityByModifyKeepsPriority) {
    TypeParam book(1'000);
    book.add(1, Side::Buy, 9'900, 100);
    book.add(2, Side::Buy, 9'900, 100);
    std::vector<Fill> fills;
    EXPECT_TRUE(book.modify(1, 9'900, 30, fills));
    EXPECT_EQ(book.bid_quantity(9'900), 130);
    fills = book.add(3, Side::Sell, 9'900, 10);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].resting_id, 1u);
}

TYPED_TEST(OrderBookCore, ModifyToCrossingPriceReportsFills) {
    TypeParam book(1'000);
    book.add(1, Side::Sell, 10'010, 50);
    book.add(2, Side::Buy, 10'000, 80);
    std::vector<Fill> fills;
    EXPECT_TRUE(book.modify(2, 10'010, 80, fills));
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].resting_id, 1u);
    EXPECT_EQ(fills[0].quantity, 50);
    EXPECT_EQ(book.best_bid(), 10'010u);
    EXPECT_EQ(book.bid_quantity(10'010), 30);
    EXPECT_EQ(book.best_ask(), 0u);
}

TYPED_TEST(OrderBookCore, ExecuteReducesRestingOrder) {
    TypeParam book(1'000);
    book.add(7, Side::Sell, 10'000, 30);
    std::vector<Fill> fills;
    EXPECT_EQ(book.execute(7, 10, fills), 10);
    EXPECT_EQ(book.quantity(7), 20);
    EXPECT_EQ(book.execute(7, 50, fills), 20);
    EXPECT_FALSE(book.contains(7));
    EXPECT_EQ(book.execute(7, 5, fills), 0);
    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].incoming_id, 0u);
    EXPECT_EQ(fills[0].seller_id, 7u);
    EXPECT_EQ(fills[0].buyer_id, 0u);
}

TYPED_TEST(OrderBookCore, InvalidInputThrowsWithoutChangingBook) {
    TypeParam book(2, 100);
    book.add(1, Side::Buy, 9'900, 10);
    EXPECT_THROW(book.add(1, Side::Buy, 9'800, 10), std::invalid_argument);
    EXPECT_THROW(book.add(2, Side::Buy, 9'850, 10), std::invalid_argument);
    EXPECT_THROW(book.add(3, Side::Buy, 9'800, 0), std::invalid_argument);
    book.add(4, Side::Buy, 9'800, 10);
    EXPECT_THROW(book.add(5, Side::Sell, 10'000, 10), std::overflow_error);
    EXPECT_EQ(book.order_count(), 2u);
    EXPECT_EQ(book.check_invariants(), "");
}

TYPED_TEST(OrderBookCore, FarAwayPricesStayOrdered) {
    // Exercises the ArrayLadder overflow map: prices far outside the window
    // around the first order must still sort and match correctly.
    TypeParam book(1'000);
    book.add(1, Side::Sell, 1'000'000, 5);
    book.add(2, Side::Sell, 10'000'000'000ULL, 5);  // stub quote
    book.add(3, Side::Sell, 1'000, 5);             // far below the window
    book.add(4, Side::Buy, 1, 5);
    book.add(5, Side::Buy, 900, 5);
    EXPECT_EQ(book.best_ask(), 1'000u);
    EXPECT_EQ(book.best_bid(), 900u);
    EXPECT_EQ(book.check_invariants(), "");

    const auto fills = book.add_market(6, Side::Buy, 15);
    ASSERT_EQ(fills.size(), 3u);
    EXPECT_EQ(fills[0].price, 1'000u);
    EXPECT_EQ(fills[1].price, 1'000'000u);
    EXPECT_EQ(fills[2].price, 10'000'000'000ULL);
    EXPECT_EQ(book.best_ask(), 0u);
    EXPECT_EQ(book.check_invariants(), "");

    // Once a side is empty the window re-anchors around the next price.
    book.add(7, Side::Sell, 50'000'000, 5);
    book.add(8, Side::Sell, 50'000'100, 5);
    EXPECT_EQ(book.best_ask(), 50'000'000u);
    EXPECT_EQ(book.level_count(), 4u);
    EXPECT_EQ(book.check_invariants(), "");
}

TEST(OrderIndex, InsertFindEraseWithCollisions) {
    lob::OrderIndex index(64);
    std::vector<lob::Order> orders(64);
    for (std::uint64_t i = 0; i < 64; ++i) {
        index.insert(i * 1'024, &orders[i]);  // many keys share low bits
    }
    EXPECT_EQ(index.size(), 64u);
    for (std::uint64_t i = 0; i < 64; i += 2) {
        EXPECT_TRUE(index.erase(i * 1'024));
    }
    EXPECT_FALSE(index.erase(0));
    for (std::uint64_t i = 0; i < 64; ++i) {
        EXPECT_EQ(index.find(i * 1'024), i % 2 == 0 ? nullptr : &orders[i]);
    }
    EXPECT_EQ(index.size(), 32u);
}

TEST(OrderIndex, RandomOperationsMatchStdUnorderedMap) {
    lob::OrderIndex index(5'000);
    std::unordered_map<std::uint64_t, lob::Order*> reference;
    std::vector<lob::Order> orders(1);
    std::mt19937_64 rng(11);
    for (int step = 0; step < 200'000; ++step) {
        const std::uint64_t key = rng() % 8'000;
        if (reference.contains(key)) {
            EXPECT_TRUE(index.erase(key));
            reference.erase(key);
        } else if (reference.size() < 5'000) {
            index.insert(key, &orders[0]);
            reference[key] = &orders[0];
        }
    }
    EXPECT_EQ(index.size(), reference.size());
    for (std::uint64_t key = 0; key < 8'000; ++key) {
        EXPECT_EQ(index.contains(key), reference.contains(key)) << key;
    }
}

// Differential test: the array-ladder book and the map-ladder book must
// produce identical fills and depth for the same random command stream.
TEST(OrderBookDifferential, ArrayAndMapLaddersAgree) {
    lob::OrderBook array_book(100'000, 1);
    lob::MapOrderBook map_book(100'000, 1);
    std::mt19937_64 rng(2024);
    std::vector<std::uint64_t> live;
    std::vector<Fill> array_fills;
    std::vector<Fill> map_fills;
    std::uint64_t next_id = 1;
    std::int64_t mid = 50'000;

    const auto same_fills = [&] {
        ASSERT_EQ(array_fills.size(), map_fills.size());
        for (std::size_t i = 0; i < array_fills.size(); ++i) {
            const Fill& a = array_fills[i];
            const Fill& m = map_fills[i];
            ASSERT_EQ(std::tie(a.incoming_id, a.resting_id, a.buyer_id,
                               a.seller_id, a.price, a.quantity),
                      std::tie(m.incoming_id, m.resting_id, m.buyer_id,
                               m.seller_id, m.price, m.quantity));
        }
    };

    for (int step = 0; step < 100'000; ++step) {
        array_fills.clear();
        map_fills.clear();
        mid += static_cast<std::int64_t>(rng() % 3) - 1;
        const int action = static_cast<int>(rng() % 100);
        const Side side = rng() % 2 == 0 ? Side::Buy : Side::Sell;
        const auto quantity = static_cast<std::int64_t>(1 + rng() % 50);
        if (action < 55 || live.empty()) {
            // Occasionally place a far-away order to exercise the overflow map.
            const std::int64_t offset =
                rng() % 200 == 0 ? 100'000 : static_cast<std::int64_t>(rng() % 40) - 20;
            const auto price = static_cast<std::uint64_t>(
                std::max<std::int64_t>(1, mid + (side == Side::Buy ? -offset : offset)));
            const std::uint64_t id = next_id++;
            array_book.add(id, side, price, quantity, array_fills);
            map_book.add(id, side, price, quantity, map_fills);
            if (array_book.contains(id)) live.push_back(id);
        } else {
            const std::size_t pick = rng() % live.size();
            const std::uint64_t id = live[pick];
            if (action < 75) {
                EXPECT_EQ(array_book.cancel(id), map_book.cancel(id));
            } else if (action < 85) {
                EXPECT_EQ(array_book.cancel(id, quantity), map_book.cancel(id, quantity));
            } else if (action < 92) {
                const auto price = static_cast<std::uint64_t>(
                    std::max<std::int64_t>(1, mid + static_cast<std::int64_t>(rng() % 40) - 20));
                EXPECT_EQ(array_book.modify(id, price, quantity, array_fills),
                          map_book.modify(id, price, quantity, map_fills));
            } else if (action < 96) {
                EXPECT_EQ(array_book.execute(id, quantity, array_fills),
                          map_book.execute(id, quantity, map_fills));
            } else {
                const std::uint64_t market_id = next_id++;
                array_book.add_market(market_id, side, quantity * 3, array_fills);
                map_book.add_market(market_id, side, quantity * 3, map_fills);
            }
            if (!array_book.contains(id)) {
                live[pick] = live.back();
                live.pop_back();
            }
        }
        same_fills();
        ASSERT_EQ(array_book.best_bid(), map_book.best_bid()) << "step " << step;
        ASSERT_EQ(array_book.best_ask(), map_book.best_ask()) << "step " << step;
        ASSERT_EQ(array_book.order_count(), map_book.order_count());
        ASSERT_EQ(array_book.level_count(), map_book.level_count());
        if (step % 5'000 == 0) {
            ASSERT_EQ(array_book.check_invariants(), "") << "step " << step;
            ASSERT_EQ(map_book.check_invariants(), "") << "step " << step;
        }
    }
    EXPECT_EQ(array_book.total_quantity(), map_book.total_quantity());
    EXPECT_EQ(array_book.check_invariants(), "");
}
