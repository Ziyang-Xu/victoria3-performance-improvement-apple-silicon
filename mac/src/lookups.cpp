#include "lookups.hpp"
#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <vector>

// The most called functions of the game are also its smallest: they lead from the number
// of a country, state, building … to its object. They are too short for a hook, whose jumps cost as
// much as they do. So shorter code is written over the old one; it fits in the same place. What rarely
// happens (a number that is no longer valid) still runs through the rest of the old function.
namespace v3mac::lookups {
namespace {

// TPdxRef<T>::Lookup for all T. Checked word by word before it is replaced.
constexpr std::uint32_t kLookups[] = {
    0x12638, 0x17f00, 0x1ab78, 0x1d730, 0x5f6f4, 0x60328, 0x60474, 0x8f740, 0x8f88c, 0x239158, 0x23c13c, 0x247178, 0x24770c, 0x24ae70, 0x24d060,
    0x257998, 0x2589b0, 0x25b134, 0x25d1ec, 0x26b3d4, 0x26fb38, 0x271158, 0x271b40, 0x2782d4, 0x2b6f6c, 0x2cc8a0, 0x2d8888, 0x2e1ab4, 0x2f9f14, 0x2fa05c,
    0x34f78c, 0x361c4c, 0x3626e4, 0x3642b4, 0x36b4a4, 0x37a2d4, 0x37fa84, 0x39901c, 0x3aeebc, 0x3fe11c, 0x410d38, 0x430ba4, 0x44af60, 0x47aae0, 0x485e80,
    0x4a7f74, 0x4c84cc, 0x4f7f48, 0x518c44, 0x51c8bc, 0x52ce08, 0x55b884, 0x5b90e0, 0x60d878, 0x660b00, 0x66a4ec, 0x778518, 0x7a20c0, 0x902cb4, 0x905c4c,
    0x91bcac, 0xa1ab60, 0xac136c, 0xb17b08, 0xbdbd58, 0xdaf6ac, 0x1af2698, 0x1c2d900, 0x1cdf080, 0x1d50e1c, 0x30c7ac0,
};
constexpr std::uintptr_t kText = 0x100000000, kSize = 0x100a15b00, kAcceptance = 0x100a266f0, kValid = 0x100a5e3f0, kPopLookup = 0x1004a7f74, kAssert = 0x1052a3348, kState = 0x100e1d244, kApplication = 0x106e20d28;

using Valid = bool (*)(const void* object);
using Assert = void (*)(const char* what, const char* text, unsigned line, bool, bool, bool* seen);
using Find = const void* (*)(const std::int32_t* number);
using Cell = const void* (*)(const void* pop);

struct Shortened { Find find; const void *table, *null; };
std::vector<Shortened> shortened;
Column size, acceptance;
bool size_shortened = false, acceptance_shortened = false, state_shortened = false;
std::uint64_t shadow = 0, checked = 0, mismatched = 0;

const void* cell(const Column& column, std::size_t offset, const void* pop) {
    const auto number = read<std::uint32_t>(pop, 8), index = number & 0xffffff;
    const void* const table = *reinterpret_cast<const void* const*>(column.storage);
    if (read<std::uint64_t>(table, 8) <= index || !(read<const std::uint64_t*>(table, 0)[index >> 6] >> (number & 63) & 1))
        at<Assert>(kAssert)(at<const char*>(0x105c11ee1), nullptr, 0, true, false, at<bool*>(0x106c65f28));
    return read<const char* const*>(table, offset)[index >> 10] + std::size_t{16} * (number & 0x3ff);
}
const void* any_size(const void* pop) {
    if (!read<Valid>(read<const void*>(pop, 0), 0x10)(pop)) return reinterpret_cast<const void*>(size.null);
    return cell(size, 0xd8, pop);
}
using Game = const void* (*)();
const void* any_state() {
    at<Assert>(kAssert)(at<const char*>(0x105c29e72), nullptr, 0, true, false, at<bool*>(0x106c71c12));
    return read<const void*>(*at<const void* const*>(kApplication), 0x5a0);
}
const void* any_acceptance(const void* pop) { return cell(acceptance, 0x108, pop); }

} // namespace

void collect(std::vector<Symbol>&, std::vector<Hook>&) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    for (const auto offset : kLookups) {
        const auto* code = at<const Word*>(kText + offset);
        const auto found = shorter_lookup(code, reinterpret_cast<std::uintptr_t>(code));
        if (!found) continue;
        overwrite(code, found->words.data(), found->words.size());
        shortened.push_back({at<Find>(kText + offset), reinterpret_cast<const void*>(found->table), reinterpret_cast<const void*>(found->null)});
    }
    const auto* code = at<const Word*>(kSize);
    if (auto found = shorter_size(code, reinterpret_cast<std::uintptr_t>(code), at<std::uintptr_t>(kValid), reinterpret_cast<const void*>(any_size))) {
        size = std::move(*found), size_shortened = true;
        overwrite(code, size.words.data(), size.words.size());
    }
    code = at<const Word*>(kAcceptance);
    if (auto found = shorter_acceptance(code, reinterpret_cast<std::uintptr_t>(code), reinterpret_cast<const void*>(any_acceptance))) {
        acceptance = std::move(*found), acceptance_shortened = true;
        overwrite(code, acceptance.words.data(), acceptance.words.size());
    }
    code = at<const Word*>(kState);
    if (const auto found = shorter_state(code, reinterpret_cast<std::uintptr_t>(code), at<std::uintptr_t>(kApplication), reinterpret_cast<const void*>(any_state))) {
        state_shortened = true;
        overwrite(code, found->words.data(), found->words.size());
    }
    log("lookups shortened: %zu of %zu, sizes %d, acceptance %d, game %d", shortened.size(), std::size(kLookups), size_shortened, acceptance_shortened, state_shortened);
}

// With checks on: asks the new code for every number there is, and for some that are out of date, and
// compares with the tables. The game goes on meanwhile, so a difference only counts if it stays.
void report() {
    if (shadow) {
        for (const auto& s : shortened) {
            const void* const table = read<const void*>(s.table, 0);
            if (!table) continue;
            const auto count = std::min(read<std::int32_t>(table, 0x2c), 20000);
            for (std::int32_t i = 0; i <= count; ++i)
                for (const std::int32_t stale : {0, 1 << 24}) {
                    const auto* entry = read<const char*>(table, 0x20) + std::size_t{16} * static_cast<std::size_t>(i);
                    const auto number = i < count ? i | ((read<std::int32_t>(entry, 4) ^ stale) & ~0xffffff) : -1;
                    const auto right = [&] {  // as the old code has it
                        const bool good = i < count && read<const void*>(entry, 8) && read<std::int32_t>(entry, 4) == (number & ~0xffffff);
                        return good ? read<const void*>(entry, 8) : read<const void*>(s.null, 0);
                    };
                    bool good = false;
                    for (int turn = 0; turn < 3 && !good; ++turn) good = s.find(&number) == right();
                    ++checked;
                    if (!good && mismatched++ < 20) log("lookups MISMATCH: table %p, number %#x", table, static_cast<unsigned>(number));
                }
        }
        // Of the pops: their cells, from the same tables.
        for (const auto& s : shortened) {
            if (reinterpret_cast<std::uintptr_t>(s.find) != at<std::uintptr_t>(kPopLookup)) continue;
            const void* const table = read<const void*>(s.table, 0);
            const auto count = table ? std::min(read<std::int32_t>(table, 0x2c), 200000) : 0;
            const auto check = [&](const void* pop, const char* what, bool on, Cell ours, Cell right) {
                if (!on) return;
                ++checked;
                if (ours(pop) != right(pop) && ours(pop) != right(pop) && mismatched++ < 20) log("lookups MISMATCH: %s of pop %u", what, read<std::uint32_t>(pop, 8));
            };
            for (std::int32_t i = 0; i < count; i += 16) {
                const auto* pop = read<const void*>(read<const char*>(table, 0x20) + std::size_t{16} * static_cast<std::size_t>(i), 8);
                if (!pop) continue;
                check(pop, "size", size_shortened, at<Cell>(kSize), any_size);
                check(pop, "acceptance", acceptance_shortened, at<Cell>(kAcceptance), any_acceptance);
            }
            ++checked;
            if (at<Game>(kState)() != read<const void*>(*at<const void* const*>(kApplication), 0x5a0) && mismatched++ < 20) log("lookups MISMATCH: game");
            check(read<const void*>(s.null, 0), "size", size_shortened, at<Cell>(kSize), any_size);
        }
    }
    log("lookups shortened: %zu, checked=%llu mismatched=%llu", shortened.size(), checked, mismatched);
}

} // namespace v3mac::lookups
