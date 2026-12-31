#include "features.hpp"
#include "memory_file.hpp"
#include "parallel.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <vector>

// For a save the game writes its 80 kinds of data into separate buffers on all threads, and then one
// thread copies them into one. All these buffers double in size when they are full, and are then copied
// as a whole; the pops alone are more than half of a save. This asks for the room at once, as much as the
// last save needed, and copies the finished parts together on all threads.
namespace v3mac::save_join {
namespace {

using Part = void (*)(void* state, void* writer, const std::uint64_t* kinds);
using Append = void (*)(void* writer, const void* blob);
using Reserve = void (*)(void* blob, int size);
void *all_at, *part_at, *append_at, *reserve_at;
Part native_all, native_part;
Append native_append;
bool shadow = false;
std::atomic<std::uint64_t> joined, checked, mismatched;

constexpr int kKinds = 80, kSpare = 1 << 16;
constexpr std::int64_t kSlice = 1 << 20;
int last[kKinds];          // size of each kind in the last save
const void* done[kKinds];  // the finished buffers; each kind belongs to one thread
std::atomic<int> collecting;
std::atomic<bool> overlap;  // two at once, which does not happen: then the buffers above are mixed up
std::vector<const void*> parts;  // the finished buffers in order, from when they are copied
std::size_t next = 0;            // the first of them that does not count yet

using memory_file::size_of;
char* target(const void* writer) { return memory_file::target(read<const void*>(writer, 8)); }

void on_all(void* state, void* writer, const std::uint64_t* kinds) {
    overlap = collecting++ || save_test::as_shipped;
    if (!overlap) {
        std::fill(std::begin(done), std::end(done), nullptr);
        parts.clear();
        next = 0;
    }
    native_all(state, writer, kinds);
    --collecting;
}

void on_part(void* state, void* writer, const std::uint64_t* kinds) {
    const int kind = kinds[0] ? __builtin_ctzll(kinds[0]) : kinds[1] ? 64 + __builtin_ctzll(kinds[1]) : kKinds;
    const bool single = __builtin_popcountll(kinds[0]) + __builtin_popcountll(kinds[1]) == 1;
    char* blob = collecting && !overlap && single && kind < kKinds ? target(writer) : nullptr;
    if (!blob || size_of(blob)) return native_part(state, writer, kinds);
    if (last[kind] > kSpare) reinterpret_cast<Reserve>(reserve_at)(blob, last[kind] + last[kind] / 16 + kSpare);
    native_part(state, writer, kinds);
    last[kind] = size_of(blob);
    done[kind] = blob;
}

struct Slice { std::uint8_t* to; const std::uint8_t* from; std::size_t size; };
// Before the first part is added: copies all of them behind the end of the buffer.
void copy_all(void* blob, const void* first) {
    parts.clear();
    next = 0;
    if (overlap) return;
    std::int64_t total = 0;
    for (auto& part : done) {
        if (part) parts.push_back(part), total += size_of(part);
        part = nullptr;
    }
    const int before = size_of(blob);
    if (parts.empty() || parts[0] != first || before + total + kSpare > INT32_MAX) return parts.clear();
    reinterpret_cast<Reserve>(reserve_at)(blob, static_cast<int>(before + total + kSpare));
    auto* to = read<std::uint8_t*>(blob, 0) + before;
    std::vector<Slice> slices;
    for (const void* part : parts) {
        const auto* from = read<const std::uint8_t*>(part, 0);
        for (std::int64_t left = size_of(part); left > 0; left -= kSlice) {
            const auto size = static_cast<std::size_t>(std::min(left, kSlice));
            slices.push_back({to, from, size});
            to += size, from += size;
        }
    }
    parallel::loop(static_cast<int>(slices.size()), parallel::Grain::single, [&](int i) {
        std::memcpy(slices[static_cast<std::size_t>(i)].to, slices[static_cast<std::size_t>(i)].from, slices[static_cast<std::size_t>(i)].size);
    });
}

void on_append(void* writer, const void* part) {
    if (__builtin_return_address(0) != at(0x100e2d2ec)) return native_append(writer, part);  // the loop over all kinds
    char* blob = target(writer);
    if (next == parts.size() && blob) copy_all(blob, part);
    if (!blob || next == parts.size() || parts[next] != part) {
        parts.clear();
        next = 0;
        return native_append(writer, part);
    }
    const int before = size_of(blob), size = size_of(part), after = before + size;
    if (shadow) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (std::memcmp(read<const std::uint8_t*>(blob, 0) + before, read<const void*>(part, 0), static_cast<std::size_t>(size))) {
            mismatched.fetch_add(1, std::memory_order_relaxed);
            log("save_join MISMATCH in part %zu", next);
        }
    }
    memory_file::grow(read<void*>(writer, 8), blob, after);
    ++next;
    joined.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    shadow = std::getenv("V3PERF_SHADOW") != nullptr;
    symbols.push_back({"__ZN10CGameState29WriteGameStateMembersInternalER7CWriterRK11CPdxEnumSetI24EGameStateMemberCategoryLi80EyE", &part_at});
    symbols.push_back({"__ZN10CGameState29WriteGameStateMembersParallelER7CWriterRK11CPdxEnumSetI24EGameStateMemberCategoryLi80EyE", &all_at});
    symbols.push_back({"__ZN7CWriter9WriteBlobERK5CBlob", &append_at});
    symbols.push_back({"__ZN5CBlob7ReserveEi", &reserve_at});
    hooks.push_back({&all_at, reinterpret_cast<void*>(on_all), reinterpret_cast<void**>(&native_all)});
    hooks.push_back({&part_at, reinterpret_cast<void*>(on_part), reinterpret_cast<void**>(&native_part)});
    hooks.push_back({&append_at, reinterpret_cast<void*>(on_append), reinterpret_cast<void**>(&native_append)});
}

void report() {
    log("save_join joined=%llu checked=%llu mismatched=%llu", joined.load(), checked.load(), mismatched.load());
}

} // namespace v3mac::save_join
