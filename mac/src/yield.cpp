#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <mach/mach.h>
#include <mach/thread_switch.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>

// The main thread and the simulation thread wait for parallel tasks in a loop of sched_yield. On
// macOS that call drops the caller to the lowest priority for up to 10 ms whenever another thread
// wants the same core, so a wait that should take microseconds takes a time slice or two. The main
// thread holds the world lock meanwhile. thread_switch gives the core to a thread of the same
// priority and leaves the caller's priority alone. Only the length of a wait changes.
namespace v3mac::yield {
namespace {

constexpr std::uint64_t kStall = 1'000'000, kTurn = 250'000'000;  // nanoseconds
std::atomic<bool> active;
struct alignas(128) Side { std::atomic<std::uint64_t> calls, ns, stalls, stalled_ns, worst; };
Side sides[2][2];  // main thread or another one; native or ours

// The main thread usually waits for something longer than a few turns. Then it sleeps in between, and leaves its
// core and its share of the power to the threads it waits for.
constexpr std::uint64_t kInARow = 20'000, kPatience = 32;
constexpr timespec kNap{0, 50'000};

int give_way() {
    static std::uint64_t last = 0, turns = 0;  // main thread only
    const bool main = pthread_main_np();
    if (main) turns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - last < kInARow ? turns + 1 : 0;
    if (main && turns >= kPatience) nanosleep(&kNap, nullptr);
    else thread_switch(MACH_PORT_NULL, SWITCH_OPTION_NONE, 0);
    if (main) last = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    return 0;
}

int measured() {
    const auto start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const bool ours = !Split::on() || start / kTurn % 2;
    const int result = ours ? give_way() : sched_yield();
    const auto ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start;
    auto& side = sides[!pthread_main_np()][ours];
    side.calls.fetch_add(1, std::memory_order_relaxed);
    side.ns.fetch_add(ns, std::memory_order_relaxed);
    if (ns >= kStall) {
        side.stalls.fetch_add(1, std::memory_order_relaxed);
        side.stalled_ns.fetch_add(ns, std::memory_order_relaxed);
        auto worst = side.worst.load(std::memory_order_relaxed);
        while (ns > worst && !side.worst.compare_exchange_weak(worst, ns, std::memory_order_relaxed)) {}
    }
    return result;
}

int on_yield() {
    if (!active.load(std::memory_order_relaxed) || multiplayer()) return sched_yield();
    return counting() ? measured() : give_way();
}

// dyld points every image's sched_yield here, except this library's own calls.
[[gnu::used, gnu::section("__DATA,__interpose")]] const struct { const void *replacement, *original; } interpose = {
    reinterpret_cast<const void*>(on_yield), reinterpret_cast<const void*>(sched_yield)};

} // namespace

void collect(std::vector<Symbol>&, std::vector<Hook>&) {}
void start() { active.store(true, std::memory_order_relaxed); }

void report() {
    for (int other = 0; other < 2; ++other)
        for (int ours = 0; ours < 2; ++ours) {
            const auto& s = sides[other][ours];
            if (const auto calls = s.calls.load())
                log("yield %s %s calls=%llu seconds=%.3f over_1ms=%llu taking=%.3f worst_ms=%.1f", other ? "other" : "main",
                    ours ? "ours" : "native", calls, s.ns.load() / 1e9, s.stalls.load(), s.stalled_ns.load() / 1e9, s.worst.load() / 1e6);
        }
}

} // namespace v3mac::yield
