#include "features.hpp"
#include "lookups.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>
#include <cstring>

// CGoodsPool::Get validates the goods index against the goods database, which costs several
// thread-local transaction lookups per call. The pool's own bit is only ever set after that same
// check, and native returns 0 when it is clear, so the bit alone decides.
namespace v3mac::goods {
namespace {

constexpr std::uintptr_t kGet = 0x100e42504, kValid = 0x100e409f8;
using Get = std::int64_t (*)(const void*, const void*);
Get native;
std::uint64_t shadow;
std::atomic<std::uint64_t> checked, mismatched;
thread_local std::uint64_t turn;

std::int64_t get(const void* pool, const void* good) {
    const auto index = read<std::uint32_t>(good, 8);
    if (index >= 128 || multiplayer()) return native(pool, good);  // also negative: the null good
    const auto bits = read<std::uint64_t>(pool, 0x20 + index / 64 * 8);
    return bits >> (index & 63) & 1 ? read<const std::int64_t*>(pool, 8)[index] : 0;
}

std::int64_t checked_get(const void* pool, const void* good) {
    const auto value = get(pool, good);
    if (++turn % shadow) return value;
    checked.fetch_add(1, std::memory_order_relaxed);
    if (const auto expected = native(pool, good); expected != value && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("goods MISMATCH index=%u native=%lld ours=%lld", read<std::uint32_t>(good, 8), expected, value);
    return value;
}

// What the game does, for the few that the short code passes on.
std::int64_t any(const void* pool, const void* good) {
    const auto index = read<std::int32_t>(good, 8);
    if (!at<bool (*)(std::int32_t)>(kValid)(index)) return 0;
    const auto bits = read<std::uint64_t>(pool, 0x20 + static_cast<std::size_t>(index) / 64 * 8);
    return bits >> (index & 63) & 1 ? read<const std::int64_t*>(pool, 8)[index] : 0;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    static void* target;
    const char* every = std::getenv("V3PERF_SHADOW");
    shadow = every ? std::strtoull(every, nullptr, 10) : 0;
    // Too short to be worth a hook, so the new code goes over the old one. Checks need both.
    if (const auto* code = at<const std::uint32_t*>(kGet); !shadow) {
        if (const auto words = lookups::shorter_get(code, reinterpret_cast<const void*>(any))) return overwrite(code, words->data(), words->size());
    }
    symbols.push_back({"__ZNK10CGoodsPool3GetERK6CGoods", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(shadow ? checked_get : get), reinterpret_cast<void**>(&native)});
}

void report() {
    if (shadow) log("goods checked=%llu mismatched=%llu", checked.load(), mismatched.load());
}

} // namespace v3mac::goods
