#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace lob {

// Fixed-capacity object pool. All storage is allocated once in the
// constructor, so acquire/release never touch the heap.
template <typename T>
class FixedPool {
public:
    explicit FixedPool(std::size_t capacity)
        : storage_(capacity), free_(capacity) {
        if (capacity > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error("pool capacity exceeds 2^32 objects");
        }
        // Hand out low indices first so a lightly used pool stays compact.
        for (std::size_t i = 0; i < capacity; ++i) {
            free_[i] = static_cast<std::uint32_t>(capacity - 1 - i);
        }
        free_count_ = capacity;
    }

    // Returns a default-initialized object.
    T* acquire() {
        if (free_count_ == 0) {
            throw std::overflow_error("fixed object pool exhausted");
        }
        return &storage_[free_[--free_count_]];
    }

    void release(T* object) noexcept {
        assert(object >= storage_.data());
        const auto index = static_cast<std::size_t>(object - storage_.data());
        assert(index < storage_.size());
        *object = T{};
        free_[free_count_++] = static_cast<std::uint32_t>(index);
    }

    [[nodiscard]] std::size_t available() const noexcept {
        return free_count_;
    }

private:
    std::vector<T> storage_;
    std::vector<std::uint32_t> free_;
    std::size_t free_count_ = 0;
};

}  // namespace lob
