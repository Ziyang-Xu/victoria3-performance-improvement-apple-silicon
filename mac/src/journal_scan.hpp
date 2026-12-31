#pragma once
#include "read.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace v3mac::journal_scan {

// CJournalEntryType and CJournalEntry, as far as the daily loops look at them.
constexpr std::size_t kNumber = 0x8, kActivePeriod = 0x920, kPassivePeriod = 0x924, kTimeout = 0x908;
constexpr std::size_t kId = 0x8, kType = 0x18, kCountry = 0x20, kVariables = 0x90, kActive = 0x200;

inline std::uint8_t context(const void* type) {
    return read<std::uint8_t>(type, 0x51) == 1 ? read<std::uint8_t>(type, 0x50) : read<std::uint8_t>(read<const void*>(type, 0x48), 0x58);
}

// Each entry has its turn every so many days, spread by its type and its country.
inline bool due(const void* entry, std::int32_t day) {
    const void* type = read<const void*>(entry, kType);
    auto turn = static_cast<std::uint32_t>(read<std::int32_t>(type, kNumber) + static_cast<std::int64_t>(day));
    if (context(type) == 1) turn += read<std::uint32_t>(entry, kCountry);
    const auto period = read<std::int32_t>(type, read<std::uint8_t>(entry, kActive) ? kActivePeriod : kPassivePeriod);
    const auto signed_turn = static_cast<std::int32_t>(turn);
    if (period == 0) return signed_turn == 0;  // as the processor divides
    return period == -1 || signed_turn % period == 0;
}

inline bool can_time_out(const void* entry) {
    return read<std::uint8_t>(entry, kActive) == 1 && read<std::int32_t>(read<const void*>(entry, kType), kTimeout) != 0;
}

inline bool has_variables(const void* entry) {
    return read<const void*>(entry, kVariables + 0x8) || read<const void*>(entry, kVariables + 0x10);
}

// Those of a list that fit, in the same order. `loop(parts, work)` runs work(0) to work(parts - 1), in
// parallel if it can.
class Sieve {
    static constexpr std::int32_t kPart = 1024;
    std::vector<const char*> room_;
    std::vector<std::int32_t> found_;
    std::int32_t count_ = 0;

public:
    template<class Fits, class Loop>
    void run(const char* const* list, std::int32_t count, Fits&& fits, Loop&& loop) {
        const auto parts = (count + kPart - 1) / kPart;
        if (room_.size() < static_cast<std::size_t>(count)) room_.resize(static_cast<std::size_t>(count) + kPart);
        if (found_.size() < static_cast<std::size_t>(parts)) found_.resize(static_cast<std::size_t>(parts));
        const char** room = room_.data();
        std::int32_t* found = found_.data();
        loop(parts, [&](std::int32_t part) {
            const auto begin = part * kPart, end = std::min(count, begin + kPart);
            auto to = begin;
            for (auto i = begin; i < end; ++i)
                if (fits(list[i])) room[to++] = list[i];
            found[part] = to - begin;
        });
        count_ = 0;
        for (std::int32_t part = 0; part < parts; ++part) {
            std::copy_n(room + part * kPart, found[part], room + count_);
            count_ += found[part];
        }
    }
    const char* const* begin() const { return room_.data(); }
    const char* const* end() const { return room_.data() + count_; }
    std::int32_t size() const { return count_; }
};

// What never changes about the entries of a list, close together: which day each has its turn. Whether
// one is awake is only a hint; it can fall asleep unnoticed, but not wake up (`fresh`).
class Book {
    static constexpr std::uint8_t kAwake = 1, kTimes = 2, kOdd = 4;
    static constexpr std::size_t kMostKinds = 16, kFewFresh = 3, kMostFresh = 4096;
    struct Row { std::uint16_t active, passive; std::uint8_t kind, flags; };  // turn modulo the two periods
    struct Kind { std::int32_t active, passive; };
    std::vector<const char*> seen_;
    std::vector<Row> rows_, rest_;
    std::vector<Kind> kinds_;
    std::vector<std::size_t> stale_;  // places in seen_, in order

    static bool usable(std::int32_t period) { return period > 0 && period < 0x10000; }

    Row look(const char* entry) {
        const void* type = read<const void*>(entry, kType);
        Row row{};
        if (read<std::uint8_t>(entry, kActive)) row.flags |= kAwake;
        if (read<std::int32_t>(type, kTimeout)) row.flags |= kTimes;
        const Kind kind{read<std::int32_t>(type, kActivePeriod), read<std::int32_t>(type, kPassivePeriod)};
        auto turn = static_cast<std::int64_t>(read<std::int32_t>(type, kNumber));
        if (context(type) == 1) turn += read<std::uint32_t>(entry, kCountry);
        std::size_t place = 0;
        while (place < kinds_.size() && (kinds_[place].active != kind.active || kinds_[place].passive != kind.passive)) ++place;
        if (!usable(kind.active) || !usable(kind.passive) || turn < 0 || turn > 0x3fffffff || place == kMostKinds) {
            row.flags |= kOdd;  // always looked at
            return row;
        }
        if (place == kinds_.size()) kinds_.push_back(kind);
        row.kind = static_cast<std::uint8_t>(place);
        row.active = static_cast<std::uint16_t>(turn % kind.active), row.passive = static_cast<std::uint16_t>(turn % kind.passive);
        return row;
    }

    static std::size_t alike(const char* const* a, const char* const* b, std::size_t length) {
        constexpr std::size_t kBlock = 256;
        std::size_t same = 0;
        while (same + kBlock <= length && !std::memcmp(a + same, b + same, kBlock * sizeof(*a))) same += kBlock;
        while (same < length && a[same] == b[same]) ++same;
        return same;
    }
    // Which rows may stand for an entry in `fresh`; one too many does no harm.
    void mark(const std::vector<const char*>& fresh) {
        stale_.clear();
        if (fresh.size() <= kFewFresh) {
            for (const char* entry : fresh)
                if (const auto hit = std::find(seen_.begin(), seen_.end(), entry); hit != seen_.end()) stale_.push_back(static_cast<std::size_t>(hit - seen_.begin()));
            std::sort(stale_.begin(), stale_.end());
            return;
        }
        std::vector<std::uint64_t> bits(1024);
        const auto bit = [](const char* entry) { return reinterpret_cast<std::uintptr_t>(entry) * 0x9e3779b97f4a7c15u >> 48; };
        for (const char* entry : fresh) bits[bit(entry) >> 6] |= std::uint64_t{1} << (bit(entry) & 63);
        for (std::size_t i = 0; i < seen_.size(); ++i)
            if (bits[bit(seen_[i]) >> 6] >> (bit(seen_[i]) & 63) & 1) stale_.push_back(i);
    }

public:
    // `fresh`: entries created or woken since the last time. The game adds entries at the end and keeps
    // the order when it removes some, so whole stretches move together. Returns how many were looked at.
    std::size_t follow(const char* const* list, std::size_t count, const std::vector<const char*>& fresh) {
        std::size_t looked = 0;
        const bool afresh = fresh.size() > kMostFresh;
        if (afresh) seen_.clear(), stale_.clear();
        else mark(fresh);
        auto next = stale_.begin();
        const auto renew = [&](Row* rows, std::size_t from, std::size_t length, std::size_t to) {  // the stale ones of a stretch
            while (next != stale_.end() && *next < from) ++next;  // removed
            for (; next != stale_.end() && *next < from + length; ++next, ++looked) rows[*next - from] = look(list[to + *next - from]);
        };
        const auto same = alike(seen_.data(), list, std::min(count, seen_.size()));
        renew(rows_.data(), 0, same, 0);
        if (same == count && count == seen_.size()) return looked;

        rest_.clear();
        auto old = same;
        for (std::size_t i = same, misses = 0; i < count;) {
            if (old < seen_.size() && misses < 8) {
                const auto hit = std::find(seen_.begin() + static_cast<std::ptrdiff_t>(old), seen_.end(), list[i]);
                if (hit != seen_.end()) {
                    old = static_cast<std::size_t>(hit - seen_.begin());
                    const auto length = alike(seen_.data() + old, list + i, std::min(count - i, seen_.size() - old));
                    rest_.insert(rest_.end(), rows_.begin() + static_cast<std::ptrdiff_t>(old), rows_.begin() + static_cast<std::ptrdiff_t>(old + length));
                    renew(rest_.data() + rest_.size() - length, old, length, i);
                    old += length, i += length;
                    continue;
                }
                ++misses;
            }
            rest_.push_back(look(list[i++])), ++looked;
        }
        rows_.resize(same);
        rows_.insert(rows_.end(), rest_.begin(), rest_.end());
        seen_.assign(list, list + count);
        return looked;
    }
    void due(std::int32_t day, std::vector<const char*>& out) const {
        out.clear();
        std::uint16_t active[kMostKinds] = {}, passive[kMostKinds] = {};
        const bool early = day < 0 || day > 0x3fffffff;
        for (std::size_t k = 0; k < kinds_.size(); ++k)
            active[k] = static_cast<std::uint16_t>((kinds_[k].active - day % kinds_[k].active) % kinds_[k].active),
            passive[k] = static_cast<std::uint16_t>((kinds_[k].passive - day % kinds_[k].passive) % kinds_[k].passive);
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto& row = rows_[i];
            const bool turn = (row.passive == passive[row.kind]) | ((row.flags & kAwake) && row.active == active[row.kind]);
            if ((turn | (row.flags & kOdd) | early) && journal_scan::due(seen_[i], day)) out.push_back(seen_[i]);
        }
    }
    void timeouts(std::vector<const char*>& out) const {
        out.clear();
        for (std::size_t i = 0; i < rows_.size(); ++i)
            if ((rows_[i].flags & (kAwake | kTimes)) == (kAwake | kTimes) && can_time_out(seen_[i])) out.push_back(seen_[i]);
    }
};

} // namespace v3mac::journal_scan
