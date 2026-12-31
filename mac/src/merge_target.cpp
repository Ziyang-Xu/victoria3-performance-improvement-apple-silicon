#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// People who change jobs, migrate or are born join a pop of their kind if there is one: the game looks
// through all pops of that type in the state for one with the same workplace. Nearly all are ruled out
// by their workplace, but each of them has to come from memory first, one after the other.
namespace v3mac::merge_target {
namespace {

struct List { const void* const* items; std::int32_t capacity, count; void* allocator; };  // CPdxArray
struct Captures {
    const void* context;  // SModifyPopContext: who moves, and where to
    const std::int32_t* workplace;
    const void** found;
};
using Find = void (*)(void* manager, const void* state, const void* type, const Captures& captures);
using Lists = const List* (*)(void* manager, const void* state);
using Fits = bool (*)(const void* mover, const void* pop, bool, bool, bool, const void* type);
using Given = bool (*)(const void* object);
void *find_at, *lists_at, *fits_at;
Find native;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, looked_at, found_count, checked, mismatched;
Split split;

constexpr std::size_t kWorkplace = 0x44, kCulture = 0x48, kReligion = 0x18;

void ours(void* manager, const void* state, const void* type, const Captures& captures) {
    const auto& by_type = *reinterpret_cast<Lists>(lists_at)(manager, state);
    const auto index = read<std::int32_t>(type, 8);
    if (index >= by_type.count) return;
    const auto& pops = reinterpret_cast<const List*>(by_type.items)[index];
    const auto* const context = captures.context;
    const auto workplace = *captures.workplace, culture = read<std::int32_t>(context, 0x48);
    constexpr std::int32_t kAhead = 24;
    for (std::int32_t i = 0; i < pops.count && i < kAhead; ++i) __builtin_prefetch(static_cast<const char*>(pops.items[i]) + kWorkplace);
    for (std::int32_t i = 0; i < pops.count; ++i) {
        if (i + kAhead < pops.count) __builtin_prefetch(static_cast<const char*>(pops.items[i + kAhead]) + kWorkplace);
        const auto* pop = pops.items[i];
        if (read<std::int32_t>(pop, kWorkplace) != workplace || (culture != -1 && read<std::int32_t>(pop, kCulture) != culture)) continue;
        const auto* religion = read<const void*>(context, 0x50);
        const bool given = read<Given>(read<const void*>(religion, 0), 0x38)(religion);
        if (given && read<const void*>(pop, kReligion) != religion) continue;
        if (!reinterpret_cast<Fits>(fits_at)(read<const void*>(context, 0), pop, false, !given, culture == -1, nullptr)) continue;
        *captures.found = pop;
        if (counting()) looked_at.fetch_add(static_cast<std::uint64_t>(i) + 1, std::memory_order_relaxed), found_count.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (counting()) looked_at.fetch_add(static_cast<std::uint64_t>(pops.count), std::memory_order_relaxed);
}

void on_find(void* manager, const void* state, const void* type, const Captures& captures) {
    if (Split::on()) return split.run(1, [&] { native(manager, state, type, captures); }, [&] { ours(manager, state, type, captures); });
    if (!counting()) return ours(manager, state, type, captures);
    const auto* other = *captures.found;
    ours(manager, state, type, captures);
    const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
    if (!shadow || turn % shadow) return;
    checked.fetch_add(1, std::memory_order_relaxed);
    native(manager, state, type, {captures.context, captures.workplace, &other});
    if (other != *captures.found && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("merge_target MISMATCH: %p, native %p", *captures.found, other);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZN11CPopManager10ForEachPopIZN6CState9ModifyPopER17SModifyPopContextE3$_7EE14EForEachResultRKS1_RK8CPopTypeOT_", &find_at});
    symbols.push_back({"__ZN11CPopManager21AccessStatePopsByTypeERK6CState", &lists_at});
    symbols.push_back({"__ZN4CPop12CanPopsMergeERKS_S1_bbbPK8CPopType", &fits_at});
    hooks.push_back({&find_at, reinterpret_cast<void*>(on_find), reinterpret_cast<void**>(&native)});
}

void report() {
    log("merge_target calls=%llu found=%llu pops looked at=%llu, checked=%llu mismatched=%llu", calls.load(), found_count.load(), looked_at.load(), checked.load(), mismatched.load());
    split.report("merge_target");
}

} // namespace v3mac::merge_target
