#pragma once
#include <atomic>
#include <cstdint>
#include <memory>

namespace v3mac::communities {

inline constexpr std::uint32_t kNobody = ~0u;

// Whether the game looks at this community today: every one has its turn once in 28 ticks of six hours.
inline bool due(std::int32_t hours, std::uint32_t id) { return static_cast<std::uint32_t>(hours / 6) % 28 == id % 28; }

// The culture of each community, by the lower 24 bits of its number. An entry also holds the full
// number, so that one left by a predecessor is not mistaken for that of its successor.
class Cultures {
public:
    static constexpr std::uint32_t kSize = 1u << 20;
    static bool fits(std::uint32_t id) { return (id & 0xffffff) < kSize; }
    // False if it is not known.
    bool get(std::uint32_t id, std::uint32_t& culture) const {
        const auto entry = entries_[id & 0xffffff].load(std::memory_order_relaxed);
        culture = static_cast<std::uint32_t>(entry >> 32);
        return entry && static_cast<std::uint32_t>(entry) == id;
    }
    void set(std::uint32_t id, std::uint32_t culture) {
        if (culture != kNobody) entries_[id & 0xffffff].store(std::uint64_t{culture} << 32 | id, std::memory_order_relaxed);
    }
    void clear() {
        for (std::uint32_t i = 0; i < kSize; ++i)
            if (entries_[i].load(std::memory_order_relaxed)) entries_[i].store(0, std::memory_order_relaxed);
    }

private:
    std::unique_ptr<std::atomic<std::uint64_t>[]> entries_ = std::make_unique<std::atomic<std::uint64_t>[]>(kSize);
};

} // namespace v3mac::communities
