#pragma once
#include "read.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

// What the names in scripts stand for, such as law_type:law_serfdom. A name has a number, and what is
// in a database never changes once it is loaded.
namespace v3mac::named_links {

// Remembers a number for a key. Entries stay where they are, so that reading needs no lock.
template<std::size_t N>
class Memo {
    static_assert(N % 2 == 0 && (N & (N - 1)) == 0);
public:
    // Zero if it is not known. Keys must not be zero.
    std::uint64_t find(std::uint64_t key) const {
        for (std::size_t i = place(key), end = i + kReach; i < end; ++i) {
            const auto& entry = entries_[i % N];
            const auto k = entry.key.load(std::memory_order_acquire);
            if (k == key) return entry.value.load(std::memory_order_acquire);
            if (!k) return 0;
        }
        return 0;
    }
    // Does nothing if there is no room near its place.
    void set(std::uint64_t key, std::uint64_t value) {
        std::lock_guard guard(lock_);
        for (std::size_t i = place(key), end = i + kReach; i < end; ++i) {
            auto& entry = entries_[i % N];
            const auto k = entry.key.load(std::memory_order_relaxed);
            if (k && k != key) continue;
            if (!k && !value) return;
            entry.value.store(value, std::memory_order_release);
            entry.key.store(key, std::memory_order_release);
            size_ += !k;
            return;
        }
        ++left_out_;
    }
    std::size_t size() const { return size_; }
    std::size_t left_out() const { return left_out_; }

private:
    static constexpr std::size_t kReach = 16;
    static std::size_t place(std::uint64_t key) { return static_cast<std::size_t>((key ^ key >> 29) * 0x9e3779b97f4a7c15 >> 32) & (N - 1); }
    struct Entry { std::atomic<std::uint64_t> key, value; } entries_[N];
    std::mutex lock_;
    std::size_t size_, left_out_;
};

struct Found { std::uint64_t type, value; };  // a scope: its type, 0 for none, and which one it is

// The entry for a modifier in the table of an object (CObjectModifier): 24 bytes for each slot, with the
// distance from its place at 4, the number of the modifier at 8 and the amount at 16.
inline std::int64_t amount_in(const void* modifier, std::uint16_t number) {
    const auto* slots = read<const std::uint8_t*>(modifier, 0x10);
    const auto hash = ((0x811c9dc5u ^ (number & 0xff)) * 0x01000193u ^ number >> 8) * 0x01000193u;
    const auto* slot = slots + std::size_t{hash & read<std::uint32_t>(modifier, 0x1c)} * 0x18;
    for (std::uint8_t distance = 1; read<std::uint8_t>(slot, 4) >= distance; ++distance, slot += 0x18)
        if (read<std::uint16_t>(slot, 8) == number) return read<std::uint8_t>(slot, 4) == 0xff ? 0 : read<std::int64_t>(slot, 0x10);
    return 0;
}

// Which kind of name a link takes, by the function that follows it; 0 if it is not about a name, or
// its answer is not remembered.
std::uint8_t kind_of(std::uintptr_t function);

// False if it is not known what the link stands for. Then learn() takes the answer of the game.
// `from` is the scope that the link starts from; only modifiers look at it.
bool find(std::uint8_t kind, const void* link, const Found& from, Found& found);
void learn(std::uint8_t kind, const void* link, const void* context, const Found& found);

} // namespace v3mac::named_links
