#pragma once

#include "lob/ladder.hpp"
#include "lob/order.hpp"
#include "lob/order_index.hpp"
#include "lob/pool.hpp"
#include "lob/price_level.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace lob {

// Price-time priority limit order book over a pluggable ladder type.
//
// The hot-path methods append fills to a caller-owned vector, so once that
// vector has capacity the book performs no heap allocation: orders come from
// a fixed pool, the id index is preallocated, and (for ArrayLadder) price
// levels live in a preallocated array.
//
// Methods that receive invalid input (non-positive quantity, duplicate id,
// off-tick price, full pool) throw before changing any state.
template <template <Side> class LadderT>
class BasicOrderBook {
public:
    static constexpr std::size_t kAllLevels =
        std::numeric_limits<std::size_t>::max();

    explicit BasicOrderBook(std::size_t order_capacity = 1'000'000,
                            std::uint64_t tick_size = 1)
        : tick_size_(tick_size == 0 ? 1 : tick_size),
          pool_(order_capacity),
          index_(order_capacity),
          bids_(tick_size_),
          asks_(tick_size_) {}

    // Limit order: matches against the opposite side while prices cross,
    // then rests any remainder at the back of the queue at `price`.
    void add(std::uint64_t id, Side side, std::uint64_t price,
             std::int64_t quantity, std::vector<Fill>& fills) {
        check_new(id, quantity);
        if (!on_tick(price)) {
            throw std::invalid_argument("price is not a multiple of the tick size");
        }
        if (pool_.available() == 0) {
            throw std::overflow_error("order pool exhausted");
        }
        Order incoming;
        incoming.id = id;
        incoming.side = side;
        incoming.price = price;
        incoming.quantity = quantity;
        if (side == Side::Buy) {
            match(asks_, incoming,
                  [price](std::uint64_t level) { return level <= price; }, fills);
        } else {
            match(bids_, incoming,
                  [price](std::uint64_t level) { return level >= price; }, fills);
        }
        if (incoming.quantity > 0) {
            rest(incoming);
        }
    }

    // Market order: walks the opposite side; any unfilled remainder is
    // discarded (immediate-or-cancel). Never rests, never uses the pool.
    void add_market(std::uint64_t id, Side side, std::int64_t quantity,
                    std::vector<Fill>& fills) {
        check_new(id, quantity);
        Order incoming;
        incoming.id = id;
        incoming.side = side;
        incoming.quantity = quantity;
        const auto always = [](std::uint64_t) { return true; };
        if (side == Side::Buy) {
            match(asks_, incoming, always, fills);
        } else {
            match(bids_, incoming, always, fills);
        }
    }

    // Convenience overloads for tests and cold paths.
    std::vector<Fill> add(std::uint64_t id, Side side, std::uint64_t price,
                          std::int64_t quantity) {
        std::vector<Fill> fills;
        add(id, side, price, quantity, fills);
        return fills;
    }

    std::vector<Fill> add_market(std::uint64_t id, Side side,
                                 std::int64_t quantity) {
        std::vector<Fill> fills;
        add_market(id, side, quantity, fills);
        return fills;
    }

    // Full cancel. Returns false if the id is not resting.
    bool cancel(std::uint64_t id) noexcept {
        Order* order = index_.find(id);
        if (order == nullptr) return false;
        remove(order);
        return true;
    }

    // Partial cancel: removes `quantity` (or the whole order if that is
    // larger) and keeps the order's queue position.
    bool cancel(std::uint64_t id, std::int64_t quantity) noexcept {
        if (quantity <= 0) return false;
        Order* order = index_.find(id);
        if (order == nullptr) return false;
        reduce(order, quantity);
        return true;
    }

    // Executes up to `quantity` of a resting order against an unknown
    // aggressor (an exchange execution message). Returns the traded amount.
    std::int64_t execute(std::uint64_t id, std::int64_t quantity,
                         std::vector<Fill>& fills) {
        if (quantity <= 0) return 0;
        Order* order = index_.find(id);
        if (order == nullptr) return 0;
        const std::int64_t traded = std::min(quantity, order->quantity);
        Fill fill;
        fill.resting_id = id;
        (order->is_buy() ? fill.buyer_id : fill.seller_id) = id;
        fill.price = order->price;
        fill.quantity = traded;
        fills.push_back(fill);
        reduce(order, traded);
        return traded;
    }

    // Reducing quantity at the same price keeps queue priority. A price
    // change or a size increase re-enters the order at the back of the queue
    // and may trade if the new price crosses; those fills are appended.
    bool modify(std::uint64_t id, std::uint64_t price, std::int64_t quantity,
                std::vector<Fill>& fills) {
        if (quantity <= 0 || !on_tick(price)) return false;
        Order* order = index_.find(id);
        if (order == nullptr) return false;
        if (price == order->price && quantity <= order->quantity) {
            reduce(order, order->quantity - quantity);
            return true;
        }
        const Side side = order->side;
        remove(order);
        add(id, side, price, quantity, fills);
        return true;
    }

    [[nodiscard]] std::uint64_t best_bid() const noexcept {
        return bids_.empty() ? 0 : bids_.best_price();
    }

    [[nodiscard]] std::uint64_t best_ask() const noexcept {
        return asks_.empty() ? 0 : asks_.best_price();
    }

    [[nodiscard]] std::int64_t bid_quantity(std::uint64_t price) const noexcept {
        const PriceLevel* level = bids_.find(price);
        return level == nullptr ? 0 : level->quantity();
    }

    [[nodiscard]] std::int64_t ask_quantity(std::uint64_t price) const noexcept {
        const PriceLevel* level = asks_.find(price);
        return level == nullptr ? 0 : level->quantity();
    }

    [[nodiscard]] std::size_t order_count() const noexcept {
        return index_.size();
    }

    [[nodiscard]] std::size_t level_count() const noexcept {
        return bids_.size() + asks_.size();
    }

    [[nodiscard]] std::int64_t total_quantity() const noexcept {
        std::int64_t total = 0;
        const auto sum = [&total](std::uint64_t, const PriceLevel& level) {
            total += level.quantity();
        };
        bids_.visit(sum, kAllLevels);
        asks_.visit(sum, kAllLevels);
        return total;
    }

    [[nodiscard]] const Order* find(std::uint64_t id) const noexcept {
        return index_.find(id);
    }

    [[nodiscard]] bool contains(std::uint64_t id) const noexcept {
        return index_.contains(id);
    }

    [[nodiscard]] std::int64_t quantity(std::uint64_t id) const noexcept {
        const Order* order = index_.find(id);
        return order == nullptr ? 0 : order->quantity;
    }

    // visitor(price, const PriceLevel&) for up to max_levels, best first.
    template <typename F>
    void visit_bids(F&& visitor, std::size_t max_levels = kAllLevels) const {
        bids_.visit(visitor, max_levels);
    }

    template <typename F>
    void visit_asks(F&& visitor, std::size_t max_levels = kAllLevels) const {
        asks_.visit(visitor, max_levels);
    }

    [[nodiscard]] bool on_tick(std::uint64_t price) const noexcept {
        return price % tick_size_ == 0;
    }

    [[nodiscard]] std::uint64_t tick_size() const noexcept {
        return tick_size_;
    }

    [[nodiscard]] std::size_t available() const noexcept {
        return pool_.available();
    }

    // Walks every level and order. Returns an empty string when the book is
    // consistent, otherwise a description of the first problem. O(n); tests only.
    [[nodiscard]] std::string check_invariants() const {
        std::string problem;
        std::size_t orders_seen = 0;
        const auto check_side = [&](Side side, const auto& ladder) {
            bool first = true;
            std::uint64_t previous = 0;
            ladder.visit(
                [&](std::uint64_t price, const PriceLevel& level) {
                    if (!problem.empty()) return;
                    const bool ordered = side == Side::Buy ? previous > price
                                                           : previous < price;
                    if (!first && !ordered) {
                        problem = "levels out of order";
                    }
                    first = false;
                    previous = price;
                    std::int64_t sum = 0;
                    const Order* prev = nullptr;
                    for (const Order* order = level.head(); order != nullptr;
                         order = order->next) {
                        ++orders_seen;
                        sum += order->quantity;
                        if (order->prev != prev) problem = "broken back link";
                        if (order->price != price) problem = "order at wrong level";
                        if (order->side != side) problem = "order on wrong side";
                        if (order->quantity <= 0) problem = "non-positive resting quantity";
                        if (index_.find(order->id) != order) problem = "order missing from index";
                        prev = order;
                    }
                    if (level.tail() != prev) problem = "tail mismatch";
                    if (sum != level.quantity()) problem = "level quantity mismatch";
                    if (level.empty()) problem = "empty level still listed";
                },
                kAllLevels);
        };
        check_side(Side::Buy, bids_);
        check_side(Side::Sell, asks_);
        if (problem.empty() && orders_seen != index_.size()) {
            problem = "index size differs from resting orders";
        }
        if (problem.empty() && best_bid() != 0 && best_ask() != 0 &&
            best_bid() >= best_ask()) {
            problem = "book is crossed or locked";
        }
        return problem;
    }

private:
    void check_new(std::uint64_t id, std::int64_t quantity) const {
        if (quantity <= 0) {
            throw std::invalid_argument("order quantity must be positive");
        }
        if (index_.contains(id)) {
            throw std::invalid_argument("duplicate order id");
        }
    }

    template <typename Ladder, typename Crosses>
    void match(Ladder& ladder, Order& incoming, Crosses crosses,
               std::vector<Fill>& fills) {
        while (incoming.quantity > 0 && !ladder.empty()) {
            if (!crosses(ladder.best_price())) break;
            PriceLevel& level = ladder.best_level();
            Order* resting = level.head();
            const std::int64_t traded =
                std::min(incoming.quantity, resting->quantity);
            incoming.quantity -= traded;

            Fill fill;
            fill.incoming_id = incoming.id;
            fill.resting_id = resting->id;
            fill.buyer_id = incoming.is_buy() ? incoming.id : resting->id;
            fill.seller_id = incoming.is_buy() ? resting->id : incoming.id;
            fill.price = resting->price;
            fill.quantity = traded;
            fills.push_back(fill);

            if (traded == resting->quantity) {
                remove(resting);
            } else {
                resting->quantity -= traded;
                level.reduce_quantity(traded);
            }
        }
    }

    void rest(const Order& incoming) {
        Order* order = pool_.acquire();
        order->id = incoming.id;
        order->side = incoming.side;
        order->price = incoming.price;
        order->quantity = incoming.quantity;
        if (order->is_buy()) {
            bids_.insert(order);
        } else {
            asks_.insert(order);
        }
        index_.insert(order->id, order);
    }

    void remove(Order* order) noexcept {
        if (order->is_buy()) {
            bids_.remove(order);
        } else {
            asks_.remove(order);
        }
        index_.erase(order->id);
        pool_.release(order);
    }

    void reduce(Order* order, std::int64_t amount) noexcept {
        if (amount <= 0) return;
        if (amount >= order->quantity) {
            remove(order);
            return;
        }
        order->quantity -= amount;
        PriceLevel* level = order->is_buy() ? bids_.find(order->price)
                                            : asks_.find(order->price);
        level->reduce_quantity(amount);
    }

    std::uint64_t tick_size_;
    FixedPool<Order> pool_;
    OrderIndex index_;
    LadderT<Side::Buy> bids_;
    LadderT<Side::Sell> asks_;
};

// The array ladder won the Phase 4 comparison (see reports/bench.md), so it
// is the default. MapOrderBook stays as the benchmark baseline and as a
// differential-test oracle.
using OrderBook = BasicOrderBook<ArrayLadder>;
using MapOrderBook = BasicOrderBook<MapLadder>;

}  // namespace lob
