#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// Scripts name countries, cultures and laws by number, and the game looks up the name for every
// condition it evaluates. It takes a lock for it that all threads share, although a name never
// moves or goes away once it has its number. So every name is only asked for once.
namespace v3mac::flag_strings {
namespace {

using Name = const void* (*)(const void* handler, std::uint32_t flag);
void* target;
Name native;

constexpr std::size_t kHandlers = 4, kNames = 32768;  // the game has three handlers
struct Known {
    std::atomic<const void*> handler;
    std::atomic<const void*> names[kNames];
} known[kHandlers];

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> calls, asked, checked, mismatched;
Split split;

Known* of(const void* handler) {
    for (auto& k : known) {
        const void* owner = k.handler.load(std::memory_order_acquire);
        if (owner == handler || (!owner && k.handler.compare_exchange_strong(owner, handler)) || owner == handler) return &k;
    }
    return nullptr;
}

const void* ours(const void* handler, std::uint32_t flag) {
    const std::uint32_t index = flag & 0xffffff;
    Known* k = index < kNames ? of(handler) : nullptr;
    if (!k) return native(handler, flag);
    if (const void* name = k->names[index].load(std::memory_order_acquire)) return name;
    if (counting()) asked.fetch_add(1, std::memory_order_relaxed);
    const void* name = native(handler, flag);
    // A number without a name yet gets the empty one, which must not be kept.
    if (name != at<const void*>(0x106d6a908)) k->names[index].store(name, std::memory_order_release);
    return name;
}

const void* on_name(const void* handler, std::uint32_t flag) {
    if (!counting()) [[likely]] return ours(handler, flag);
    calls.fetch_add(1, std::memory_order_relaxed);
    const void* result;
    if (Split::on()) {
        split.run(1, [&] { result = native(handler, flag); }, [&] { result = ours(handler, flag); });
        return result;
    }
    result = ours(handler, flag);
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (native(handler, flag) != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("flag_strings MISMATCH flag=%x", flag);
    }
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK15PdxIntegerFlags12CFlagHandler13GetFlagStringENS_5CFlagE", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_name), reinterpret_cast<void**>(&native)});
}

void report() {
    log("flag_strings calls=%llu asked=%llu checked=%llu mismatched=%llu", calls.load(), asked.load(), checked.load(), mismatched.load());
    split.report("flag_strings");
}

} // namespace v3mac::flag_strings
