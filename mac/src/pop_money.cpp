#include "features.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// What a pop earns or spends is the sum of some of the 13 entries of its weekly budget. The game has one
// function both for the sum and for the text that lists the entries, and prepares for the text each time.
namespace v3mac::pop_money {
namespace {

using Money = std::int64_t (*)(const void* pop, std::uint16_t entries, void* text);
void* target;
Money native;
std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> calls, checked, mismatched;
Split split;

constexpr int kEntries = 13;

std::int64_t sum(const std::uint8_t* budget, std::uint32_t entries) {
    std::int64_t result = 0;
    for (auto left = entries & ((1u << kEntries) - 1); left; left &= left - 1)
        result = fixed::wrap_add(result, read<std::int64_t>(budget, static_cast<std::size_t>(__builtin_ctz(left)) * 8));
    return result;
}

std::int64_t on_money(const void* pop, std::uint16_t entries, void* text) {
    const auto id = pops::id(pop);
    const auto columns = pops::Columns::current();
    if (text || !columns.has(id)) [[unlikely]] return native(pop, entries, text);
    if (!counting()) [[likely]] return sum(columns.cell(0x48, 0x68, id), entries);
    calls.fetch_add(1, std::memory_order_relaxed);
    std::int64_t result;
    const auto ours = [&] { result = sum(columns.cell(0x48, 0x68, id), entries); };
    if (Split::on()) {
        split.run(1, [&] { result = native(pop, entries, nullptr); }, ours);
        return result;
    }
    ours();
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto expected = native(pop, entries, nullptr); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("pop_money MISMATCH native=%lld ours=%lld", expected, result);
    }
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* value = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(value, nullptr, 10);
    symbols.push_back({"__ZNK4CPop20GetFilteredMoneyImplEtP7CString", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_money), reinterpret_cast<void**>(&native)});
}

void report() {
    log("pop_money calls=%llu checked=%llu mismatched=%llu", calls.load(), checked.load(), mismatched.load());
    split.report("pop_money");
}

} // namespace v3mac::pop_money
