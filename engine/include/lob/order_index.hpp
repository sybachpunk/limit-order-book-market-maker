#pragma once

#include "lob/order.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lob {

// Open-addressing hash map from order id to Order*, with linear probing and
// backward-shift deletion (no tombstones). Slots are allocated once, sized to
// at least twice the maximum number of live orders, so the load factor never
// exceeds 0.5 and the table never rehashes on the hot path.
class OrderIndex {
public:
    explicit OrderIndex(std::size_t max_entries) {
        std::size_t capacity = 16;
        while (capacity < max_entries * 2) {
            capacity <<= 1;
        }
        slots_.resize(capacity);
        mask_ = capacity - 1;
    }

    [[nodiscard]] Order* find(std::uint64_t key) const noexcept {
        for (std::size_t i = home(key);; i = (i + 1) & mask_) {
            const Slot& slot = slots_[i];
            if (slot.value == nullptr) return nullptr;
            if (slot.key == key) return slot.value;
        }
    }

    [[nodiscard]] bool contains(std::uint64_t key) const noexcept {
        return find(key) != nullptr;
    }

    // Precondition: key is absent and value is non-null.
    void insert(std::uint64_t key, Order* value) noexcept {
        std::size_t i = home(key);
        while (slots_[i].value != nullptr) {
            i = (i + 1) & mask_;
        }
        slots_[i] = Slot{key, value};
        ++size_;
    }

    bool erase(std::uint64_t key) noexcept {
        std::size_t i = home(key);
        for (;; i = (i + 1) & mask_) {
            if (slots_[i].value == nullptr) return false;
            if (slots_[i].key == key) break;
        }
        // Shift later members of the probe run back into the hole so lookups
        // never stop early at a gap.
        std::size_t hole = i;
        for (std::size_t j = (i + 1) & mask_; slots_[j].value != nullptr;
             j = (j + 1) & mask_) {
            const std::size_t j_home = home(slots_[j].key);
            if (((j - j_home) & mask_) >= ((j - hole) & mask_)) {
                slots_[hole] = slots_[j];
                hole = j;
            }
        }
        slots_[hole] = Slot{};
        --size_;
        return true;
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return size_;
    }

private:
    struct Slot {
        std::uint64_t key = 0;
        Order* value = nullptr;
    };

    // fmix64 finalizer from MurmurHash3: sequential ids spread evenly.
    [[nodiscard]] std::size_t home(std::uint64_t key) const noexcept {
        key ^= key >> 33;
        key *= 0xff51afd7ed558ccdULL;
        key ^= key >> 33;
        key *= 0xc4ceb9fe1a85ec53ULL;
        key ^= key >> 33;
        return static_cast<std::size_t>(key) & mask_;
    }

    std::vector<Slot> slots_;
    std::size_t mask_ = 0;
    std::size_t size_ = 0;
};

}  // namespace lob
