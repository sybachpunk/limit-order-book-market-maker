#pragma once

#include "lob/order_book.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace lob {

struct ReplayStats {
    std::uint64_t messages = 0;
    std::uint64_t adds = 0;
    std::uint64_t partial_cancels = 0;
    std::uint64_t deletes = 0;
    std::uint64_t executions = 0;
    std::uint64_t hidden_executions = 0;
    std::uint64_t cross_trades = 0;
    std::uint64_t halts = 0;
    std::uint64_t seed_redirects = 0;   // messages applied to seeded liquidity
    std::uint64_t unknown_orders = 0;   // ids neither resting nor seeded
    std::uint64_t crossed_adds = 0;     // adds that traded on arrival
    std::uint64_t rejected = 0;         // malformed messages
};

// Rebuilds the visible book from LOBSTER message rows.
//
// LOBSTER event types: 1 new limit order, 2 partial cancel, 3 full delete,
// 4 visible execution, 5 hidden execution, 6 cross trade, 7 trading halt.
// Direction is the side of the order the message refers to (1 buy, -1 sell).
//
// A LOBSTER file starts mid-session, so it refers to orders that were
// submitted before the file begins. seed() places one synthetic order per
// visible level of the starting book (ids from kSeedIdBase upward); when a
// cancel or execution names an unknown id, it is applied to the seeded order
// at the same side and price instead.
class LobsterReplayer {
public:
    static constexpr std::uint64_t kSeedIdBase = std::uint64_t{1} << 62;

    explicit LobsterReplayer(std::size_t order_capacity = 1'000'000,
                             std::uint64_t tick_size = 1);

    void seed(Side side, std::uint64_t price, std::int64_t size);

    void apply(int type, std::uint64_t order_id, std::int64_t size,
               std::int64_t price, int direction);

    // Writes 4 * levels values in LOBSTER order-book layout
    // (ask price, ask size, bid price, bid size per level); empty levels are 0.
    void write_levels(std::size_t levels, std::int64_t* row) const;

    [[nodiscard]] const OrderBook& book() const noexcept {
        return book_;
    }

    [[nodiscard]] const ReplayStats& stats() const noexcept {
        return stats_;
    }

private:
    void apply_to_seed(Side side, std::int64_t price, std::int64_t size);

    OrderBook book_;
    std::vector<Fill> fills_;
    ReplayStats stats_;
    std::unordered_map<std::uint64_t, std::uint64_t> bid_seeds_;
    std::unordered_map<std::uint64_t, std::uint64_t> ask_seeds_;
    std::uint64_t next_seed_id_ = kSeedIdBase;
};

}  // namespace lob
