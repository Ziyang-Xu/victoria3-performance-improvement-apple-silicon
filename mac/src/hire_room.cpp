#include "features.hpp"
#include "pops.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <vector>

// Employment, once a week: every open job of a state looks at every pop that could take it. A building
// holds only so many pops of a profession, so unless there is room for another one, the newcomer has to
// fit in with a pop of the same profession, culture and religion. The game goes through all pops of the
// building to find out, for every candidate again: seven million comparisons for one large state, and
// the whole step waits for that state. The pops do not change meanwhile, so here the few of the wanted
// profession are listed once for each job.
extern "C" {
void* v3mac_room_exits[3];  // the native loop; may be hired (100235dc8); next candidate (100235ae0)
int v3mac_room_for(const std::uint8_t* job, const std::uint8_t* candidate, const void* profession);

// Inlined in CollectTransfers, so the hook sits where the loop is set up (100235b68). There x21 is the
// job, x24 the candidate and x26 the profession; both ways out load everything else anew.
__attribute__((naked)) void v3mac_room_point() {
    __asm__("mov x0, x21\n"
            "mov x1, x24\n"
            "mov x2, x26\n"
            "bl _v3mac_room_for\n"
            "adrp x17, _v3mac_room_exits@PAGE\n"
            "add x17, x17, _v3mac_room_exits@PAGEOFF\n"
            "ldr x17, [x17, w0, uxtw #3]\n"
            "br x17\n");
}
}

namespace v3mac::hire_room {
namespace {

enum Answer { kNative, kRoom, kNone };

template<class T>
struct Array {  // CPdxArray<T, int>
    T* data;
    std::int32_t capacity, count;
};
using Collect = void (*)(void* jobs, void* candidates, void* transfers, const void* cache);
using Limit = std::int32_t (*)(const void* building);
using CanMerge = bool (*)(const void* pop, const void* newcomer, bool same_type, bool same_religion, bool same_culture, const void* type);
void *collect_at, *point;
Collect native_collect;
Limit limit_of;
CanMerge can_merge;

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
thread_local bool by_game = false;
std::atomic<std::uint64_t> asked, checked, mismatched;
Split split;

struct Worker { const void *pop, *religion; std::uint32_t culture; };
struct Staff {  // the pops of one profession in a building
    const void* profession = nullptr;
    std::int32_t count = 0;
    std::vector<Worker> workers;
};
struct Building {
    std::uint64_t round = 0;
    const void* self = nullptr;
    Array<const std::uint8_t*> pops{};
    std::int32_t limit = 0;
    Staff staff[8];

    const Staff& of(const void* profession) {
        auto& own = staff[read<std::uint32_t>(profession, 8) & 7];
        if (own.profession == profession) return own;
        own.profession = profession;
        own.workers.clear();
        for (int i = 0; i < pops.count; ++i)
            if (const auto* pop = pops.data[i]; read<const void*>(pop, 0x10) == profession)
                own.workers.push_back({pop, read<const void*>(pop, 0x18), read<std::uint32_t>(pop, 0x48)});
        own.count = static_cast<std::int32_t>(own.workers.size());
        return own;
    }
};
thread_local std::uint64_t round_now = 1;
thread_local Building building;

bool room(const void* where, const void* newcomer, const void* profession) {
    const auto& pops = *reinterpret_cast<const Array<const std::uint8_t*>*>(static_cast<const std::uint8_t*>(where) + 0x50);
    if (building.round != round_now || building.self != where || building.pops.data != pops.data || building.pops.count != pops.count) {
        building.round = round_now, building.self = where, building.pops = pops, building.limit = limit_of(where);
        for (auto& staff : building.staff) staff.profession = nullptr;
    }
    const auto& staff = building.of(profession);
    if (staff.count < building.limit) return true;
    const void* religion = read<const void*>(newcomer, 0x18);
    const auto culture = read<std::uint32_t>(newcomer, 0x48);
    for (const auto& worker : staff.workers)  // dead pops do not count, which only the game knows
        if (worker.culture == culture && worker.religion == religion && can_merge(worker.pop, newcomer, true, true, true, profession)) return true;
    return false;
}

bool natively(const void* where, const void* newcomer, const void* profession) {
    const auto& pops = *reinterpret_cast<const Array<const std::uint8_t*>*>(static_cast<const std::uint8_t*>(where) + 0x50);
    int count = 0;
    for (int i = 0; i < pops.count; ++i) {
        count += read<const void*>(pops.data[i], 0x10) == profession;
        if (can_merge(pops.data[i], newcomer, true, true, true, profession)) return true;
    }
    return count < limit_of(where);
}

void on_collect(void* jobs, void* candidates, void* transfers, const void* cache) {
    ++round_now;  // the pops may have changed since the last time
    if (!counting() || !Split::on()) return native_collect(jobs, candidates, transfers, cache);
    split.run(static_cast<std::uint64_t>(read<std::int32_t>(jobs, 12)) * static_cast<std::uint64_t>(read<std::int32_t>(candidates, 12)),
              [&] { by_game = true, native_collect(jobs, candidates, transfers, cache), by_game = false; },
              [&] { native_collect(jobs, candidates, transfers, cache); });
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK9CBuilding29CalculateMaxPopsPerProfessionEv", reinterpret_cast<void**>(&limit_of)});
    symbols.push_back({"__ZN4CPop12CanPopsMergeERKS_S1_bbbPK8CPopType", reinterpret_cast<void**>(&can_merge)});
    symbols.push_back({"__ZN12_GLOBAL__N_116CollectTransfersER9CPdxArrayIPNS_11SEmploymentEiERS0_IPNS_9SEmployeeEiERS0_I17SModifyPopContextiEPK15SModifyPopCache",
                       &collect_at});
    point = at(0x100235b68);
    v3mac_room_exits[kRoom] = at(0x100235dc8);
    v3mac_room_exits[kNone] = at(0x100235ae0);
    hooks.push_back({&collect_at, reinterpret_cast<void*>(on_collect), reinterpret_cast<void**>(&native_collect)});
    hooks.push_back({&point, reinterpret_cast<void*>(v3mac_room_point), &v3mac_room_exits[kNative]});
}

void report() {
    log("hire_room candidates=%llu checked=%llu mismatched=%llu", asked.load(), checked.load(), mismatched.load());
    split.report("hire_room");
}

} // namespace v3mac::hire_room

int v3mac_room_for(const std::uint8_t* job, const std::uint8_t* candidate, const void* profession) {
    using namespace v3mac;
    using namespace v3mac::hire_room;
    if (by_game || multiplayer()) return kNative;
    if (*job & 4) return kRoom;
    const auto* where = read<const std::uint8_t*>(job, 0x30);
    const void* newcomer = read<const void*>(candidate, 0x28);
    const bool result = room(where, newcomer, profession);
    if (counting()) [[unlikely]] {
        asked.fetch_add(1, std::memory_order_relaxed);
        if (shadow && ++turn % shadow == 0) {
            checked.fetch_add(1, std::memory_order_relaxed);
            if (const bool expected = natively(where, newcomer, profession); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
                log("hire_room MISMATCH pop=%u native=%d ours=%d", pops::id(newcomer), expected, result);
        }
    }
    return result ? kRoom : kNone;
}
