#include "lob/matching_engine.hpp"

#include <algorithm>

namespace lob {

MatchingEngine::MatchingEngine(std::size_t order_capacity,
                               std::size_t event_capacity,
                               std::uint64_t tick_size)
    : book_(order_capacity, tick_size) {
    events_.reserve(event_capacity);
    fills_.reserve(256);
}

bool MatchingEngine::accept_new(std::uint64_t id, Side side,
                                std::uint64_t price, std::int64_t quantity,
                                bool resting) {
    RejectReason reason = RejectReason::None;
    if (quantity <= 0) {
        reason = RejectReason::NonPositiveQuantity;
    } else if (book_.contains(id)) {
        reason = RejectReason::DuplicateId;
    } else if (resting && !book_.on_tick(price)) {
        reason = RejectReason::OffTickPrice;
    } else if (resting && book_.available() == 0) {
        reason = RejectReason::CapacityExceeded;
    }
    if (reason == RejectReason::None) return true;
    emit_reject(id, side, price, quantity, reason);
    return false;
}

void MatchingEngine::emit_ack(std::uint64_t id, Side side,
                              std::uint64_t price, std::int64_t quantity) {
    Event event;
    event.type = EventType::Ack;
    event.side = side;
    event.incoming_id = id;
    event.price = price;
    event.quantity = quantity;
    events_.push_back(event);
}

void MatchingEngine::emit_fills(Side aggressor_side) {
    for (const Fill& fill : fills_) {
        Event event;
        event.type = EventType::Fill;
        event.side = aggressor_side;
        event.incoming_id = fill.incoming_id;
        event.resting_id = fill.resting_id;
        event.buyer_id = fill.buyer_id;
        event.seller_id = fill.seller_id;
        event.price = fill.price;
        event.quantity = fill.quantity;
        events_.push_back(event);
    }
}

void MatchingEngine::emit_cancel(std::uint64_t id, Side side,
                                 std::uint64_t price, std::int64_t quantity) {
    Event event;
    event.type = EventType::Cancel;
    event.side = side;
    event.incoming_id = id;
    event.price = price;
    event.quantity = quantity;
    events_.push_back(event);
}

void MatchingEngine::emit_reject(std::uint64_t id, Side side,
                                 std::uint64_t price, std::int64_t quantity,
                                 RejectReason reason) {
    Event event;
    event.type = EventType::Reject;
    event.side = side;
    event.reason = reason;
    event.incoming_id = id;
    event.price = price;
    event.quantity = quantity;
    events_.push_back(event);
}

void MatchingEngine::emit_book_update() {
    Event event;
    event.type = EventType::BookUpdate;
    event.bid = book_.best_bid();
    event.ask = book_.best_ask();
    events_.push_back(event);
}

void MatchingEngine::add_limit(std::uint64_t id, Side side,
                               std::uint64_t price, std::int64_t quantity) {
    if (!accept_new(id, side, price, quantity, true)) return;
    emit_ack(id, side, price, quantity);
    fills_.clear();
    book_.add(id, side, price, quantity, fills_);
    emit_fills(side);
    emit_book_update();
}

void MatchingEngine::add_market(std::uint64_t id, Side side,
                                std::int64_t quantity) {
    if (!accept_new(id, side, 0, quantity, false)) return;
    emit_ack(id, side, 0, quantity);
    fills_.clear();
    book_.add_market(id, side, quantity, fills_);
    emit_fills(side);
    emit_book_update();
}

void MatchingEngine::cancel(std::uint64_t id) {
    const Order* order = book_.find(id);
    if (order == nullptr) {
        emit_reject(id, Side::Buy, 0, 0, RejectReason::UnknownId);
        return;
    }
    const Side side = order->side;
    const std::uint64_t price = order->price;
    const std::int64_t quantity = order->quantity;
    book_.cancel(id);
    emit_cancel(id, side, price, quantity);
    emit_book_update();
}

void MatchingEngine::reduce(std::uint64_t id, std::int64_t quantity) {
    const Order* order = book_.find(id);
    if (quantity <= 0 || order == nullptr) {
        emit_reject(id, Side::Buy, 0, quantity,
                    quantity <= 0 ? RejectReason::NonPositiveQuantity
                                  : RejectReason::UnknownId);
        return;
    }
    const Side side = order->side;
    const std::uint64_t price = order->price;
    const std::int64_t removed = std::min(quantity, order->quantity);
    book_.cancel(id, quantity);
    emit_cancel(id, side, price, removed);
    emit_book_update();
}

void MatchingEngine::modify(std::uint64_t id, std::uint64_t price,
                            std::int64_t quantity) {
    const Order* order = book_.find(id);
    RejectReason reason = RejectReason::None;
    if (quantity <= 0) {
        reason = RejectReason::NonPositiveQuantity;
    } else if (order == nullptr) {
        reason = RejectReason::UnknownId;
    } else if (!book_.on_tick(price)) {
        reason = RejectReason::OffTickPrice;
    }
    if (reason != RejectReason::None) {
        emit_reject(id, order ? order->side : Side::Buy, price, quantity, reason);
        return;
    }
    const Side side = order->side;
    emit_ack(id, side, price, quantity);
    fills_.clear();
    book_.modify(id, price, quantity, fills_);
    emit_fills(side);
    emit_book_update();
}

void MatchingEngine::execute(std::uint64_t id, std::int64_t quantity) {
    const Order* order = book_.find(id);
    if (quantity <= 0 || order == nullptr) {
        emit_reject(id, Side::Buy, 0, quantity,
                    quantity <= 0 ? RejectReason::NonPositiveQuantity
                                  : RejectReason::UnknownId);
        return;
    }
    const Side aggressor = opposite(order->side);
    fills_.clear();
    book_.execute(id, quantity, fills_);
    emit_fills(aggressor);
    emit_book_update();
}

}  // namespace lob
