#pragma once
#include "read.hpp"
#include <cstdint>
#include <cstring>

// Several CGoodsPool side by side (SProductionAndConsumptionChanges has eight), seen with one good
// changed. Shares the arrays of the original instead of copying them; only a changed pool gets its
// own array of amounts. Never pass it to anything that writes to it or destroys it.
namespace v3mac::goods_view {

constexpr std::size_t kPool = 0x50;
constexpr std::int32_t kGoods = 128;  // as many as a pool has bits for

template<std::size_t Pools, std::size_t Changes>
class View {
    alignas(16) std::uint8_t bytes_[Pools * kPool];
    std::int64_t amounts_[Changes][kGoods];
    std::size_t used_ = 0;

    template<class T>
    void put(std::size_t offset, T value) { std::memcpy(bytes_ + offset, &value, sizeof(T)); }

public:
    explicit View(const void* original) { std::memcpy(bytes_, original, sizeof(bytes_)); }
    const void* data() const { return bytes_; }

    // CGoodsPool::Add on one pool, given by its offset. `goods` is how many goods the game has, which
    // is the size a pool takes on when it first gets one. False if only the game can do it.
    bool add(std::size_t pool, std::uint32_t index, std::int64_t amount, std::int32_t goods) {
        if (!amount) return true;
        auto size = read<std::int32_t>(bytes_, pool + 0x14);
        if (used_ == Changes || goods > kGoods || size > kGoods || index >= static_cast<std::uint32_t>(goods)) return false;
        if (size && index >= static_cast<std::uint32_t>(size)) return false;
        const auto bits_at = pool + 0x20 + index / 64 * 8;
        const auto bit = std::uint64_t{1} << (index & 63);
        auto bits = read<std::uint64_t>(bytes_, bits_at);
        const auto* from = read<const std::int64_t*>(bytes_, pool + 8);
        const auto before = bits & bit ? from[index] : 0;
        const auto after = static_cast<std::int64_t>(static_cast<std::uint64_t>(before) + static_cast<std::uint64_t>(amount));
        const bool drop = !after && !read<std::int32_t>(bytes_, pool + 0x48);  // some pools keep zeros
        if (drop && read<std::int32_t>(bytes_, pool + 0x3c)) return false;  // may take a prestige entry with it
        auto* own = amounts_[used_++];
        if (size) {
            std::memcpy(own, from, static_cast<std::size_t>(size) * 8);
        } else {
            size = goods;
            std::memset(own, 0, static_cast<std::size_t>(size) * 8);
        }
        own[index] = after;
        bits = drop ? bits & ~bit : bits | bit;
        put(pool + 8, static_cast<const std::int64_t*>(own));
        put(pool + 0x10, size);
        put(pool + 0x14, size);
        put(bits_at, bits);
        return true;
    }
};

} // namespace v3mac::goods_view
