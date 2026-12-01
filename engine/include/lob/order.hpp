#pragma once

#include <cstddef>
#include <cstdint>

namespace lob {

enum class Side : std::uint8_t {
    Buy = 0,
    Sell = 1,
};

[[nodiscard]] constexpr Side opposite(Side side) noexcept {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // padding from alignas is intentional
#endif

// One resting order. The fields touched on every match (queue links and
// quantity) come first, and the struct fills exactly one 64-byte cache line
// so two orders never share a line.
struct alignas(64) Order {
    Order* prev = nullptr;
    Order* next = nullptr;
    std::int64_t quantity = 0;
    std::uint64_t price = 0;
    std::uint64_t id = 0;
    Side side = Side::Buy;

    [[nodiscard]] bool is_buy() const noexcept {
        return side == Side::Buy;
    }
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

static_assert(sizeof(Order) == 64, "Order should fill one cache line");

// A trade between an incoming (aggressive) order and a resting order.
// For replayed exchange executions the aggressor is unknown, so
// incoming_id is 0 and only the resting side's buyer_id or seller_id is set.
struct Fill {
    std::uint64_t incoming_id = 0;
    std::uint64_t resting_id = 0;
    std::uint64_t buyer_id = 0;
    std::uint64_t seller_id = 0;
    std::uint64_t price = 0;
    std::int64_t quantity = 0;
};

}  // namespace lob
