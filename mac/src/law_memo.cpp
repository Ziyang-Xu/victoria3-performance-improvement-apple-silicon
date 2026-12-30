#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>
#include <memory>

// When the AI thinks about treaties it asks, for every law there is, whether the other country could
// be bound to it. The script answers by going through all laws of that country, and it checks whether
// a law could be enacted before it checks whether it is the law in question: the same hundred
// answers, a hundred times over. They hold as long as the AI goal is thinking.
namespace v3mac::law_memo {
namespace {

// Raises `severity` to that of the worst obstacle; `errors` collects texts for the interface.
using Check = void (*)(const void* type, const void* law, const void* besides, std::uint32_t& severity, void* errors, std::uint32_t government);
Check native_check;

struct Slot {
    std::uint64_t thought;
    const void *type, *law;
    std::uint32_t government, severity;
};
constexpr std::size_t kSlots = 4096;
thread_local std::unique_ptr<Slot[]> slots;

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, repeats, checked, mismatched;

void on_check(const void* type, const void* law, const void* besides, std::uint32_t& severity, void* errors, std::uint32_t government) {
    const auto thought = route_memo::thought();
    if (!thought || errors || severity || read<std::int32_t>(besides, 0xc)) return native_check(type, law, besides, severity, errors, government);
    if (!slots) slots.reset(new Slot[kSlots]());
    const auto hash = (reinterpret_cast<std::uint64_t>(type) ^ reinterpret_cast<std::uint64_t>(law) * 0x9e3779b97f4a7c15 ^ government) * 0xd6e8feb86659fd93;
    auto& slot = slots[hash >> 52];
    static_assert(kSlots == 1 << (64 - 52));
    if (counting()) calls.fetch_add(1, std::memory_order_relaxed);
    if (slot.thought == thought && slot.type == type && slot.law == law && slot.government == government) {
        severity = slot.severity;
        if (!counting()) return;
        if (const auto n = repeats.fetch_add(1, std::memory_order_relaxed); shadow && n % shadow == 0) {
            std::uint32_t expected = 0;
            native_check(type, law, besides, expected, nullptr, government);
            checked.fetch_add(1, std::memory_order_relaxed);
            if (expected != severity && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("law_memo MISMATCH native=%u ours=%u", expected, severity);
        }
        return;
    }
    native_check(type, law, besides, severity, nullptr, government);
    slot = {thought, type, law, government, severity};
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void* target;
    symbols.push_back({"__ZNK8CLawType8CanEnactERK11CCountryLawRK9CPdxArrayIPKS_iERjP11CErrorTable21EEnactGovernmentCheck", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_check), reinterpret_cast<void**>(&native_check)});
}

void report() {
    log("law_memo calls=%llu repeats=%llu checked=%llu mismatched=%llu", calls.load(), repeats.load(), checked.load(), mismatched.load());
}

} // namespace v3mac::law_memo
