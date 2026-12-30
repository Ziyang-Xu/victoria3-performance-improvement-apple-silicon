#include "dead_pop.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>

// A pop that merged into another is taken out of the lists of its country and its culture. The game
// looks for it there one pointer at a time, and a large country has tens of thousands of pops. Here its
// place is remembered. Cultures have shorter lists that keep their order; those are searched.
// Only the two search loops inside CPopManager::AddDeadObject are replaced; the rest stays as it is.
using namespace v3mac;

namespace {

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> searches, looked, checked, mismatched;
Split split;
dead_pop::Spots spots;

void* country_loop;  // links of the patch, unused: the loops are never entered again
void* culture_loop;

const std::uint64_t* find_in(bool country, const std::uint64_t* list, std::uint64_t count, std::uint64_t pop) {
    std::uint64_t entries = count;
    if (country && Split::on()) {
        const std::uint64_t *plain, *found;
        split.both(count, [&] { plain = dead_pop::find(list, count, pop); }, [&] { found = spots.find(list, count, pop, entries); });
        return found == plain ? found : plain;
    }
    const auto* found = country ? spots.find(list, count, pop, entries) : dead_pop::find(list, count, pop);
    if (counting()) {
        const auto turn = searches.fetch_add(1, std::memory_order_relaxed);
        looked.fetch_add(entries, std::memory_order_relaxed);
        if (shadow && turn % shadow == 0) {
            const std::uint64_t* expected = nullptr;
            for (std::uint64_t i = 0; i < count && !expected; ++i)
                if (list[i] == pop) expected = list + i;
            checked.fetch_add(1, std::memory_order_relaxed);
            if (expected != found && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("dead_pop MISMATCH in a list of %llu", count);
        }
    }
    return found;
}

} // namespace

extern "C" {
__attribute__((used)) const void *v3perf_country_found, *v3perf_country_missing, *v3perf_culture_found, *v3perf_culture_missing;

__attribute__((used)) const std::uint64_t* v3perf_find_in_country(const std::uint64_t* list, std::uint64_t count, std::uint64_t pop) {
    return find_in(true, list, count, pop);
}
__attribute__((used)) const std::uint64_t* v3perf_find_in_culture(const std::uint64_t* list, std::uint64_t count, std::uint64_t pop) {
    return find_in(false, list, count, pop);
}

void v3perf_country_scan();
void v3perf_culture_scan();
}

// Country, from 100a44850: x10 list, x9 count, x19 pop, x8 stays; x11 is where it was found.
// Culture, from 100a448e0: [x20] list, w8 count, x19 pop; x0 is where, x2 the bytes behind it.
asm(R"(
.text
.p2align 2
_v3perf_country_scan:
  sub sp, sp, #32
  stp x8, x9, [sp]
  str x10, [sp, #16]
  mov x0, x10
  mov x1, x9
  mov x2, x19
  bl _v3perf_find_in_country
  mov x11, x0
  ldp x8, x9, [sp]
  ldr x10, [sp, #16]
  add sp, sp, #32
  cbz x11, 1f
  adrp x16, _v3perf_country_found@PAGE
  ldr x16, [x16, _v3perf_country_found@PAGEOFF]
  br x16
1:
  adrp x16, _v3perf_country_missing@PAGE
  ldr x16, [x16, _v3perf_country_missing@PAGEOFF]
  br x16
.p2align 2
_v3perf_culture_scan:
  sub sp, sp, #16
  str x8, [sp]
  ldr x0, [x20]
  mov w1, w8
  mov x2, x19
  bl _v3perf_find_in_culture
  ldr x8, [sp]
  add sp, sp, #16
  cbz x0, 2f
  ldr x9, [x20]
  add x9, x9, w8, uxtw #3
  sub x2, x9, x0
  sub x2, x2, #8
  adrp x16, _v3perf_culture_found@PAGE
  ldr x16, [x16, _v3perf_culture_found@PAGEOFF]
  br x16
2:
  adrp x16, _v3perf_culture_missing@PAGE
  ldr x16, [x16, _v3perf_culture_missing@PAGEOFF]
  br x16
)");

namespace v3mac::dead_pop {

void collect(std::vector<Symbol>&, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void *country = at<void*>(0x100a44850), *culture = at<void*>(0x100a448e0);
    v3perf_country_found = at<const void*>(0x100a44874);
    v3perf_country_missing = at<const void*>(0x100a44888);
    v3perf_culture_found = at<const void*>(0x100a4490c);
    v3perf_culture_missing = at<const void*>(0x100a44924);
    hooks.push_back({&country, reinterpret_cast<void*>(v3perf_country_scan), &country_loop});
    hooks.push_back({&culture, reinterpret_cast<void*>(v3perf_culture_scan), &culture_loop});
}

void report() {
    log("dead_pop searches=%llu entries=%llu checked=%llu mismatched=%llu", searches.load(), looked.load(), checked.load(), mismatched.load());
    split.report("dead_pop");
}

} // namespace v3mac::dead_pop
