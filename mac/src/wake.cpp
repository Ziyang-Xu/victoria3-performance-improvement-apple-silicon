#include "features.hpp"
#include "pace.hpp"
#include "runtime.hpp"
#include <atomic>
#include <chrono>
#include <pthread.h>
#include <thread>
#include <time.h>

// With no command to execute, the simulation thread sleeps for a millisecond and looks again (five
// milliseconds after a tenth of a second without any). The next tick is such a command, posted by the
// main thread, so it always finds the simulation asleep. Here a new command ends the sleep, and going
// to sleep tells the main thread that the last tick is finished.
namespace v3mac::wake {
namespace {

using Sleep = std::chrono::nanoseconds;
void sleep_for(const Sleep& time) { std::this_thread::sleep_for(time); }

using Post = bool (*)(void* dispatcher, void* command, bool lock);
Post target, native;
std::atomic<bool> active;
pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t arrived = PTHREAD_COND_INITIALIZER;
bool posted = false;  // guarded by the mutex; also true if the command came before the sleep
std::atomic<std::uint64_t> sleeps, woken, slept_ns;

bool on_post(void* dispatcher, void* command, bool lock) {
    const bool result = native(dispatcher, command, lock);
    pthread_mutex_lock(&mutex);
    posted = true;
    pthread_cond_signal(&arrived);
    pthread_mutex_unlock(&mutex);
    return result;
}

void on_sleep(const Sleep& time) {
    // Only the sleep at the end of CJominiSession::InternalUpdateNetworkThreaded.
    if (__builtin_return_address(0) != at<void*>(0x10429fb38) || !active.load(std::memory_order_relaxed) || multiplayer())
        return sleep_for(time);
    pace::simulation_idle();
    const auto start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const timespec limit{time.count() / 1'000'000'000, static_cast<long>(time.count() % 1'000'000'000)};
    pthread_mutex_lock(&mutex);
    if (!posted) pthread_cond_timedwait_relative_np(&arrived, &mutex, &limit);
    const bool early = posted;
    posted = false;
    pthread_mutex_unlock(&mutex);
    if (!counting()) return;
    sleeps.fetch_add(1, std::memory_order_relaxed);
    woken.fetch_add(early, std::memory_order_relaxed);
    slept_ns.fetch_add(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start, std::memory_order_relaxed);
}

// dyld points every image's std::this_thread::sleep_for here, except this library's own calls.
[[gnu::used, gnu::section("__DATA,__interpose")]] const struct { const void *replacement, *original; } interpose = {
    reinterpret_cast<const void*>(on_sleep), reinterpret_cast<const void*>(static_cast<void (*)(const Sleep&)>(std::this_thread::sleep_for))};

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    symbols.push_back({"__ZN24CJominiCommandDispatcher18AddOutgoingCommandEP18CJominiCommandBaseb", reinterpret_cast<void**>(&target)});
    hooks.push_back({&target, reinterpret_cast<void*>(on_post), reinterpret_cast<void**>(&native)});
}
void start() { active.store(true, std::memory_order_relaxed); }

void report() {
    log("wake sleeps=%llu ended_by_command=%llu seconds=%.3f", sleeps.load(), woken.load(), slept_ns.load() / 1e9);
}

} // namespace v3mac::wake
