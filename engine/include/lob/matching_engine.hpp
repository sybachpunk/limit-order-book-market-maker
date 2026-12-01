#pragma once

#include "lob/order_book.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lob {

enum class EventType : std::uint8_t {
    Ack = 0,
    Fill = 1,
    Cancel = 2,
    BookUpdate = 3,
    Reject = 4,
};

enum class RejectReason : std::uint8_t {
    None = 0,
    DuplicateId = 1,
    UnknownId = 2,
    NonPositiveQuantity = 3,
    OffTickPrice = 4,
    CapacityExceeded = 5,
};

// Field meaning by type:
//   Ack        incoming_id, side, price (0 for market orders), quantity
//   Fill       incoming_id (0 = unknown aggressor), resting_id, buyer_id,
//              seller_id, price, quantity; side = aggressor side
//   Cancel     incoming_id, side, price, quantity removed
//   BookUpdate bid, ask (0 = empty side)
//   Reject     incoming_id, side, price, quantity, reason
// Events are written sequentially, so the struct is packed (80 bytes) rather
// than cache-line aligned.
struct Event {
    EventType type = EventType::Ack;
    Side side = Side::Buy;
    RejectReason reason = RejectReason::None;
    std::uint64_t incoming_id = 0;
    std::uint64_t resting_id = 0;
    std::uint64_t buyer_id = 0;
    std::uint64_t seller_id = 0;
    std::uint64_t price = 0;
    std::uint64_t bid = 0;
    std::uint64_t ask = 0;
    std::int64_t quantity = 0;
};

// Wraps the order book and records typed events into a reusable buffer
// instead of invoking callbacks. Invalid requests never throw; they produce
// a Reject event and leave the book untouched, so a batch can't stop halfway.
class MatchingEngine {
public:
    explicit MatchingEngine(std::size_t order_capacity = 1'000'000,
                            std::size_t event_capacity = 4096,
                            std::uint64_t tick_size = 1);

    void add_limit(std::uint64_t id, Side side, std::uint64_t price,
                   std::int64_t quantity);
    void add_market(std::uint64_t id, Side side, std::int64_t quantity);
    void cancel(std::uint64_t id);
    void reduce(std::uint64_t id, std::int64_t quantity);
    void modify(std::uint64_t id, std::uint64_t price, std::int64_t quantity);
    void execute(std::uint64_t id, std::int64_t quantity);

    [[nodiscard]] const std::vector<Event>& events() const noexcept {
        return events_;
    }

    [[nodiscard]] const OrderBook& book() const noexcept {
        return book_;
    }

    void clear_events() noexcept {
        events_.clear();
    }

private:
    bool accept_new(std::uint64_t id, Side side, std::uint64_t price,
                    std::int64_t quantity, bool resting);
    void emit_ack(std::uint64_t id, Side side, std::uint64_t price,
                  std::int64_t quantity);
    void emit_fills(Side aggressor_side);
    void emit_cancel(std::uint64_t id, Side side, std::uint64_t price,
                     std::int64_t quantity);
    void emit_reject(std::uint64_t id, Side side, std::uint64_t price,
                     std::int64_t quantity, RejectReason reason);
    void emit_book_update();

    OrderBook book_;
    std::vector<Event> events_;
    std::vector<Fill> fills_;
};

}  // namespace lob
