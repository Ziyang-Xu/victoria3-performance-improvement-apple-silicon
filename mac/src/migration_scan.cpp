#include "features.hpp"
#include "migration_lookup.hpp"
#include "migration_scan.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// The walk is inlined in the middle of a 5 KB lambda (100c4d308), so the hook sits on the head of
// the loop. There x21 is the current entry, x25 the end of the list and x26 the culture; the native
// code runs `bl CPop::IsSlave` next, so no caller-saved register is live.
extern "C" {
void* v3mac_scan_exits[3];  // the native loop head; past the tests (100c4e094); next target (100c4dd70)
v3mac::migration_scan::Entry* v3mac_scan_next(v3mac::migration_scan::Entry* at, v3mac::migration_scan::Entry* end, const void* culture);

__attribute__((naked)) void v3mac_scan_point() {
    __asm__("mov x0, x21\n"
            "mov x1, x25\n"
            "mov x2, x26\n"
            "bl _v3mac_scan_next\n"
            "adrp x17, _v3mac_scan_exits@PAGE\n"
            "add x17, x17, _v3mac_scan_exits@PAGEOFF\n"
            "cbz x0, 1f\n"
            "cmp x0, x25\n"
            "b.eq 2f\n"
            "mov x21, x0\n"
            "ldr x17, [x17, #8]\n"
            "br x17\n"
            "1: ldr x17, [x17]\n"
            "br x17\n"
            "2: ldr x17, [x17, #16]\n"
            "br x17\n");
}
}

namespace v3mac::migration_scan {
namespace {

using Test = bool (*)(const void*);
using StateById = const void* (*)(const std::uint32_t* id);
using ModifierType = std::uint16_t (*)(const void* pop_type, int kind);
using Desire = std::int32_t (*)(const void* pop);
using Distribute = void (*)(void*, void*, void*, void*, void*, void*, void*, void*);
using PerCountry = std::uint64_t (*)(void*, void*);
Test is_slave;
StateById state_by_id;
ModifierType modifier_type;
Desire desire;
Distribute distribute_target, distribute;
void* walk_target;
PerCountry country_target, country;

std::uint64_t shadow = 0;  // compare every Nth step with the native tests; 0 = never
thread_local std::uint64_t turn = 0;
thread_local bool by_game = false;
thread_local Candidates candidates;
std::atomic<std::uint64_t> steps, tests, checked, mismatched;
Split split;

// CState+0x17e8 -> robin-hood map, 2-byte key at +8 and value at +0x10 of 24-byte slots.
std::int64_t modifier(const void* state, std::uint16_t kind) {
    constexpr std::size_t kStride = 0x18;
    const auto table = read<migration_lookup::Table>(read<const void*>(state, 0x17e8), 0x10);
    const std::uint32_t hash = ((0x811c9dc5u ^ (kind & 0xffu)) * 0x01000193u ^ kind >> 8) * 0x01000193u;
    const auto* slot = table.slots + std::size_t{hash & static_cast<std::uint32_t>(table.mask)} * kStride;
    const auto* end = table.slots + (static_cast<std::size_t>(table.mask) + table.max_distance + 1) * kStride;
    for (std::uint8_t distance = 1; slot[4] >= distance; ++distance, slot += kStride)
        if (read<std::uint16_t>(slot, 8) == kind && slot != end) return read<std::int64_t>(slot, 0x10);
    return *at<const std::int64_t*>(0x105e45d78);
}

bool suits(const void* pop, std::uint32_t culture) {
    if (read<std::uint32_t>(pop, 0x48) != culture || is_slave(pop)) return false;
    const auto id = read<std::uint32_t>(pop, 0x40);
    return modifier(state_by_id(&id), modifier_type(read<const void*>(pop, 0x10), 0x12)) <= 0 && desire(pop) >= 0;
}

void on_distribute(void* a, void* b, void* c, void* d, void* e, void* f, void* g, void* h) {
    candidates.forget();  // runs once per culture, right before the walks
    distribute(a, b, c, d, e, f, g, h);
}

std::uint64_t on_country(void* callback, void* argument) {  // only hooked with V3PERF_SPLIT
    std::uint64_t result = 0;
    split.run(1, [&] { by_game = true; result = country(callback, argument); by_game = false; },
              [&] { result = country(callback, argument); });
    return result;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    const char* every = std::getenv("V3PERF_SHADOW");
    shadow = every ? std::strtoull(every, nullptr, 10) : 0;
    const auto need = [&](const char* name, auto& function) { symbols.push_back({name, reinterpret_cast<void**>(&function)}); };
    need("__ZNK4CPop7IsSlaveEv", is_slave);
    need("__ZNK7TPdxRefI6CStateE6LookupEv", state_by_id);
    need("__ZNK8CPopType15GetModifierTypeE16EPopTypeModifier", modifier_type);
    need("__ZNK4CPop19CalcMigrationDesireEv", desire);
    need("__ZN12_GLOBAL__N_134CTickTask_ProcessEconomicMigration25CalcMigrationDistributionERK8CCultureRK6CStatexRK9CPdxArrayIPS4_i"
         "ERK16CPdxUnorderedMapI7TPdxRefI8CCountryESC_ISD_IS1_Ei8SPdxHashISG_vENSt3__18equal_toISG_EEESH_ISF_vENSK_ISF_EEERx"
         "RS7_INS_12_GLOBAL__N_116SMigrationAmountEiE", distribute_target);
    walk_target = at(0x100c4df90);
    v3mac_scan_exits[1] = at(0x100c4e094);
    v3mac_scan_exits[2] = at(0x100c4dd70);
    hooks.push_back({&distribute_target, reinterpret_cast<void*>(on_distribute), reinterpret_cast<void**>(&distribute)});
    hooks.push_back({&walk_target, reinterpret_cast<void*>(v3mac_scan_point), &v3mac_scan_exits[0]});
    if (!Split::on()) return;
    country_target = at<PerCountry>(0x100c4d308);
    hooks.push_back({&country_target, reinterpret_cast<void*>(on_country), reinterpret_cast<void**>(&country)});
}

void report() {
    log("migration_scan steps=%llu tests=%llu checked=%llu mismatched=%llu", steps.load(), tests.load(), checked.load(), mismatched.load());
    split.report("migration_scan");
}

} // namespace v3mac::migration_scan

v3mac::migration_scan::Entry* v3mac_scan_next(v3mac::migration_scan::Entry* at, v3mac::migration_scan::Entry* end, const void* culture) {
    using namespace v3mac;
    using namespace v3mac::migration_scan;
    if (by_game || multiplayer()) return nullptr;
    const auto id = read<std::uint32_t>(culture, 8);
    if (!counting()) return candidates.next(at, end, [id](const void* pop) { return suits(pop, id); });
    std::uint64_t tested = 0;
    Entry* const next = candidates.next(at, end, [&](const void* pop) { ++tested; return suits(pop, id); });
    steps.fetch_add(1, std::memory_order_relaxed);
    tests.fetch_add(tested, std::memory_order_relaxed);
    if (shadow && ++turn % shadow == 0) {
        Entry* native = at;
        while (native != end && !(native->left >= 1 && suits(native->pop, id))) ++native;
        checked.fetch_add(1, std::memory_order_relaxed);
        if (native != next && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("migration_scan MISMATCH at=%td native=%td ours=%td", end - at, end - native, end - next);
    }
    return next;
}
