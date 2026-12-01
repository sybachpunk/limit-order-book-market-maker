#pragma once

#include "lob/order.hpp"

#include <cstddef>

namespace lob {

class PriceLevel {
public:
    void append(Order* order) noexcept {
        order->prev = tail_;
        order->next = nullptr;
        if (tail_) {
            tail_->next = order;
        } else {
            head_ = order;
        }
        tail_ = order;
        quantity_ += order->quantity;
    }

    void unlink(Order* order) noexcept {
        if (order->prev) {
            order->prev->next = order->next;
        } else {
            head_ = order->next;
        }
        if (order->next) {
            order->next->prev = order->prev;
        } else {
            tail_ = order->prev;
        }
        quantity_ -= order->quantity;
        order->prev = nullptr;
        order->next = nullptr;
    }

    void reduce_quantity(std::int64_t amount) noexcept {
        quantity_ -= amount;
    }

    [[nodiscard]] Order* head() const noexcept {
        return head_;
    }
    [[nodiscard]] Order* tail() const noexcept {
        return tail_;
    }
    [[nodiscard]] std::int64_t quantity() const noexcept {
        return quantity_;
    }
    [[nodiscard]] bool empty() const noexcept {
        return head_ == nullptr;
    }

private:
    Order* head_ = nullptr;
    Order* tail_ = nullptr;
    std::int64_t quantity_ = 0;
};

}  // namespace lob
