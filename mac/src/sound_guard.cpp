#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "sound_guard.hpp"
#include <atomic>
#include <dlfcn.h>

// Ships, battles and building sites on the map start and stop sounds all the time. A sound that is
// stopped fades out first, by the clock of the mixer. If macOS does not run the sound device, as
// when the game was started behind a sleeping display, that clock stands still and no sound ever
// ends: they pile up by the thousand, and the sound thread goes through all of them again and again.
// So nothing on the map gets a new sound until the mixer runs. The game asks again in every picture.
namespace v3mac::sound_guard {
namespace {

using Create = void (*)(void* effect, std::uint64_t context, int flags);
Create native_create;
int (*core_of)(void* studio, void** core);
int (*master_of)(void* core, void** group);
int (*clock_of)(void* group, unsigned long long* samples, unsigned long long* parent);

std::atomic<std::int64_t> due;
std::atomic<bool> stands;
std::atomic<std::uint64_t> declined;

void look(const void* event) {
    if (read<const void*>(event, 0) != at<const void*>(0x106bf95b8)) return;  // SEventInfo
    static MixerClock mixer;  // one thread at a time, the one that moved `due`
    void *core = nullptr, *group = nullptr;
    unsigned long long samples = 0;
    if (core_of(read<void*>(read<const void*>(event, 0x10), 0x348), &core) || master_of(core, &group) || clock_of(group, &samples, nullptr)) return;
    const bool now_stands = mixer.stands(samples, pace::now());
    if (stands.exchange(now_stands, std::memory_order_relaxed) != now_stands)
        log("sound_guard: the sound mixer %s", now_stands ? "stands still" : "runs again");
}

void on_create(void* effect, std::uint64_t context, int flags) {
    const auto* event = read<const void*>(effect, 0);
    if (!event || read<const void*>(effect, 8)) return native_create(effect, context, flags);  // has its sound
    if (auto then = due.load(std::memory_order_relaxed); pace::now() >= then && due.compare_exchange_strong(then, pace::now() + 500)) look(event);
    if (stands.load(std::memory_order_relaxed)) declined.fetch_add(1, std::memory_order_relaxed);
    else native_create(effect, context, flags);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    const auto find = [](const char* name, auto& function) { return (function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(RTLD_DEFAULT, name))) != nullptr; };
    if (!find("FMOD_Studio_System_GetCoreSystem", core_of) || !find("FMOD_System_GetMasterChannelGroup", master_of) || !find("FMOD_ChannelGroup_GetDSPClock", clock_of))
        return log("sound_guard: no sound library");
    static void* target;
    symbols.push_back({"__ZN15NEntityInternal26CEntitySoundEffectInstance6CreateEyi", &target});
    hooks.push_back({&target, reinterpret_cast<void*>(on_create), reinterpret_cast<void**>(&native_create)});
}

void report() { log("sound_guard declined=%llu", declined.load()); }

} // namespace v3mac::sound_guard
