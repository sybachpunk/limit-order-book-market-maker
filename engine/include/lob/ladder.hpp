#pragma once

#include "lob/order.hpp"
#include "lob/price_level.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

// A ladder holds one side of the book: price levels ordered from the best
// price (closest to the spread) outward. Both ladders expose the same
// interface so BasicOrderBook can be benchmarked with either:
//
//   insert(order)        append to the FIFO at order->price
//   remove(order)        unlink; drop the level when it empties
//   find(price)          level at price, or nullptr if empty
//   empty(), size()      number of non-empty levels
//   best_price(), best_level()   precondition: !empty()
//   visit(f, n)          f(price, level) for up to n levels, best first

namespace lob {

// True when price a is better than price b for this side.
template <Side S>
struct BetterPrice {
    constexpr bool operator()(std::uint64_t a, std::uint64_t b) const noexcept {
        if constexpr (S == Side::Buy) {
            return a > b;
        } else {
            return a < b;
        }
    }
};

// Baseline: a red-black tree keyed by price.
template <Side S>
class MapLadder {
public:
    explicit MapLadder(std::uint64_t /*tick_size*/ = 1) {}

    void insert(Order* order) {
        levels_[order->price].append(order);
    }

    void remove(Order* order) {
        const auto it = levels_.find(order->price);
        assert(it != levels_.end());
        it->second.unlink(order);
        if (it->second.empty()) {
            levels_.erase(it);
        }
    }

    [[nodiscard]] PriceLevel* find(std::uint64_t price) noexcept {
        const auto it = levels_.find(price);
        return it == levels_.end() ? nullptr : &it->second;
    }

    [[nodiscard]] const PriceLevel* find(std::uint64_t price) const noexcept {
        const auto it = levels_.find(price);
        return it == levels_.end() ? nullptr : &it->second;
    }

    [[nodiscard]] bool empty() const noexcept {
        return levels_.empty();
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return levels_.size();
    }

    [[nodiscard]] std::uint64_t best_price() const noexcept {
        return levels_.begin()->first;
    }

    [[nodiscard]] PriceLevel& best_level() noexcept {
        return levels_.begin()->second;
    }

    template <typename F>
    void visit(F&& visitor, std::size_t max_levels) const {
        std::size_t emitted = 0;
        for (const auto& [price, level] : levels_) {
            if (emitted++ == max_levels) break;
            visitor(price, level);
        }
    }

private:
    std::map<std::uint64_t, PriceLevel, BetterPrice<S>> levels_;
};

// Flat array of price levels indexed by (price - base) / tick. A window of
// kWindowLevels ticks is anchored around the first price seen; levels outside
// the window (stub quotes, a large intraday move) spill into a std::map so the
// ladder stays correct for any price, and only the rare far-away level pays
// the tree cost. The window re-anchors whenever the side becomes empty.
template <Side S>
class ArrayLadder {
public:
    static constexpr std::size_t kWindowLevels = std::size_t{1} << 16;

    explicit ArrayLadder(std::uint64_t tick_size = 1)
        : tick_(tick_size == 0 ? 1 : tick_size), levels_(kWindowLevels) {}

    void insert(Order* order) {
        if (window_count_ == 0 && overflow_.empty()) {
            anchor(order->price);
        }
        std::size_t index = 0;
        if (to_index(order->price, index)) {
            PriceLevel& level = levels_[index];
            if (level.empty()) {
                if (window_count_ == 0 || better_index(index, best_index_)) {
                    best_index_ = index;
                }
                ++window_count_;
            }
            level.append(order);
        } else {
            overflow_[order->price].append(order);
        }
    }

    void remove(Order* order) {
        std::size_t index = 0;
        if (to_index(order->price, index)) {
            PriceLevel& level = levels_[index];
            level.unlink(order);
            if (level.empty()) {
                --window_count_;
                if (window_count_ != 0 && index == best_index_) {
                    best_index_ = next_worse(index);
                }
            }
        } else {
            const auto it = overflow_.find(order->price);
            assert(it != overflow_.end());
            it->second.unlink(order);
            if (it->second.empty()) {
                overflow_.erase(it);
            }
        }
    }

    [[nodiscard]] PriceLevel* find(std::uint64_t price) noexcept {
        std::size_t index = 0;
        if (to_index(price, index)) {
            return levels_[index].empty() ? nullptr : &levels_[index];
        }
        const auto it = overflow_.find(price);
        return it == overflow_.end() ? nullptr : &it->second;
    }

    [[nodiscard]] const PriceLevel* find(std::uint64_t price) const noexcept {
        return const_cast<ArrayLadder*>(this)->find(price);
    }

    [[nodiscard]] bool empty() const noexcept {
        return window_count_ == 0 && overflow_.empty();
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return window_count_ + overflow_.size();
    }

    [[nodiscard]] std::uint64_t best_price() const noexcept {
        if (window_count_ == 0) {
            return overflow_.begin()->first;
        }
        const std::uint64_t window_best = price_at(best_index_);
        if (overflow_.empty()) {
            return window_best;
        }
        const std::uint64_t overflow_best = overflow_.begin()->first;
        return BetterPrice<S>{}(overflow_best, window_best) ? overflow_best
                                                            : window_best;
    }

    [[nodiscard]] PriceLevel& best_level() noexcept {
        if (window_count_ == 0) {
            return overflow_.begin()->second;
        }
        if (!overflow_.empty() &&
            BetterPrice<S>{}(overflow_.begin()->first, price_at(best_index_))) {
            return overflow_.begin()->second;
        }
        return levels_[best_index_];
    }

    // Merges the window (scanned outward from the best index) with the
    // overflow map, both already in best-first order.
    template <typename F>
    void visit(F&& visitor, std::size_t max_levels) const {
        std::size_t emitted = 0;
        std::size_t window_left = window_count_;
        std::size_t index = best_index_;
        auto overflow_it = overflow_.begin();
        while (emitted < max_levels &&
               (window_left != 0 || overflow_it != overflow_.end())) {
            const bool take_window =
                window_left != 0 &&
                (overflow_it == overflow_.end() ||
                 !BetterPrice<S>{}(overflow_it->first, price_at(index)));
            if (take_window) {
                visitor(price_at(index), levels_[index]);
                if (--window_left != 0) {
                    index = next_worse(index);
                }
            } else {
                visitor(overflow_it->first, overflow_it->second);
                ++overflow_it;
            }
            ++emitted;
        }
    }

private:
    void anchor(std::uint64_t price) noexcept {
        const std::uint64_t steps_below =
            std::min<std::uint64_t>(price / tick_, kWindowLevels / 2);
        base_ = price - steps_below * tick_;
    }

    [[nodiscard]] bool to_index(std::uint64_t price,
                                std::size_t& index) const noexcept {
        if (price < base_) return false;
        const std::uint64_t steps = (price - base_) / tick_;
        if (steps >= kWindowLevels) return false;
        index = static_cast<std::size_t>(steps);
        return true;
    }

    [[nodiscard]] std::uint64_t price_at(std::size_t index) const noexcept {
        return base_ + static_cast<std::uint64_t>(index) * tick_;
    }

    [[nodiscard]] static bool better_index(std::size_t a,
                                           std::size_t b) noexcept {
        if constexpr (S == Side::Buy) {
            return a > b;
        } else {
            return a < b;
        }
    }

    // Precondition: a non-empty level exists on the worse side of index.
    [[nodiscard]] std::size_t next_worse(std::size_t index) const noexcept {
        if constexpr (S == Side::Buy) {
            do {
                --index;
            } while (levels_[index].empty());
        } else {
            do {
                ++index;
            } while (levels_[index].empty());
        }
        return index;
    }

    std::uint64_t tick_;
    std::uint64_t base_ = 0;
    std::vector<PriceLevel> levels_;
    std::size_t window_count_ = 0;
    std::size_t best_index_ = 0;
    std::map<std::uint64_t, PriceLevel, BetterPrice<S>> overflow_;
};

}  // namespace lob
