#include "lob/lobster.hpp"

#include <algorithm>
#include <stdexcept>

namespace lob {

LobsterReplayer::LobsterReplayer(std::size_t order_capacity,
                                 std::uint64_t tick_size)
    : book_(order_capacity, tick_size) {
    fills_.reserve(256);
}

void LobsterReplayer::seed(Side side, std::uint64_t price, std::int64_t size) {
    if (size <= 0) return;
    auto& seeds = side == Side::Buy ? bid_seeds_ : ask_seeds_;
    const auto existing = seeds.find(price);
    if (existing != seeds.end() && book_.contains(existing->second)) {
        throw std::invalid_argument("price level already seeded");
    }
    const std::uint64_t id = next_seed_id_++;
    fills_.clear();
    book_.add(id, side, price, size, fills_);
    seeds[price] = id;
}

void LobsterReplayer::apply_to_seed(Side side, std::int64_t price,
                                    std::int64_t size) {
    auto& seeds = side == Side::Buy ? bid_seeds_ : ask_seeds_;
    const auto found = price > 0 ? seeds.find(static_cast<std::uint64_t>(price))
                                 : seeds.end();
    if (found == seeds.end() || !book_.cancel(found->second, size)) {
        ++stats_.unknown_orders;
        return;
    }
    ++stats_.seed_redirects;
    if (!book_.contains(found->second)) {
        seeds.erase(found);
    }
}

void LobsterReplayer::apply(int type, std::uint64_t order_id,
                            std::int64_t size, std::int64_t price,
                            int direction) {
    ++stats_.messages;
    const Side side = direction == 1 ? Side::Buy : Side::Sell;
    switch (type) {
        case 1: {
            ++stats_.adds;
            if (size <= 0 || price <= 0 || (direction != 1 && direction != -1)) {
                ++stats_.rejected;
                return;
            }
            const auto limit = static_cast<std::uint64_t>(price);
            if (book_.contains(order_id) || !book_.on_tick(limit) ||
                book_.available() == 0) {
                ++stats_.rejected;
                return;
            }
            const std::uint64_t opposite_best =
                side == Side::Buy ? book_.best_ask() : book_.best_bid();
            if (opposite_best != 0 &&
                (side == Side::Buy ? limit >= opposite_best
                                   : limit <= opposite_best)) {
                ++stats_.crossed_adds;
            }
            fills_.clear();
            book_.add(order_id, side, limit, size, fills_);
            return;
        }
        case 2:
            ++stats_.partial_cancels;
            if (size > 0 && !book_.cancel(order_id, size)) {
                apply_to_seed(side, price, size);
            }
            return;
        case 3:
            ++stats_.deletes;
            if (!book_.cancel(order_id) && size > 0) {
                apply_to_seed(side, price, size);
            }
            return;
        case 4:
            ++stats_.executions;
            fills_.clear();
            if (size > 0 && book_.execute(order_id, size, fills_) == 0) {
                apply_to_seed(side, price, size);
            }
            return;
        case 5:
            ++stats_.hidden_executions;
            return;
        case 6:
            ++stats_.cross_trades;
            return;
        case 7:
            ++stats_.halts;
            return;
        default:
            ++stats_.rejected;
            return;
    }
}

void LobsterReplayer::write_levels(std::size_t levels,
                                   std::int64_t* row) const {
    std::fill(row, row + 4 * levels, std::int64_t{0});
    std::size_t level = 0;
    book_.visit_asks(
        [&](std::uint64_t price, const PriceLevel& price_level) {
            row[4 * level] = static_cast<std::int64_t>(price);
            row[4 * level + 1] = price_level.quantity();
            ++level;
        },
        levels);
    level = 0;
    book_.visit_bids(
        [&](std::uint64_t price, const PriceLevel& price_level) {
            row[4 * level + 2] = static_cast<std::int64_t>(price);
            row[4 * level + 3] = price_level.quantity();
            ++level;
        },
        levels);
}

}  // namespace lob
