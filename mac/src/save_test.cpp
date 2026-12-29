#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <cstdlib>
#include <time.h>

// Opt-in, for tests only: V3PERF_TEST_SAVE=N. With -debug_mode, which the measurements need, autosaves
// are plain text. This also writes the save a player gets, binary and zipped, N times before each
// autosave, and logs how long both take. Writing to the disk happens later, on other threads.
namespace v3mac::save_test {
namespace {

struct View { const char* text; std::uint32_t size; bool other; };  // CPdxStringView
using AutoSave = void (*)(void* manager, const View& name, int kept, int type);
using Zip = std::uint64_t (*)(void* archive, void* file, std::uint64_t name, std::uint64_t name_size, int method, int level);
void *save_at, *zip_at;
AutoSave native_save;
Zip native_zip;
constexpr int kPlayed = 3;
int copies = 1;
double zipping = 0;

double now() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

std::uint64_t on_zip(void* archive, void* file, std::uint64_t name, std::uint64_t name_size, int method, int level) {
    const double begin = now();
    const auto result = native_zip(archive, file, name, name_size, method, level);
    zipping += now() - begin;
    return result;
}

void on_save(void* manager, const View& name, int kept, int type) {
    for (int i = 0; i < copies; ++i) {
        const View played{"played", 6, false};
        zipping = 0;
        const double begin = now();
        native_save(manager, played, 1, kPlayed);
        log("save_test binary and zipped: %.3f s, of which zipping %.3f s", now() - begin, zipping);
    }
    const double begin = now();
    native_save(manager, name, kept, type);
    log("save_test type %d: %.3f s", type, now() - begin);
    token_write::report();  // the last regular report comes before the save
    save_zip::report();
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    copies = std::atoi(std::getenv("V3PERF_TEST_SAVE"));
    symbols.push_back({"__ZN26CJominiSaveGameManagerBase10DoAutoSaveERK14CPdxStringViewi15EJominiSaveType", &save_at});
    symbols.push_back({"__ZN14CPdxZipArchive7AddFileEP5CFile14CPdxStringView22ECompressionMethodType21ECompressionLevelType", &zip_at});
    hooks.push_back({&save_at, reinterpret_cast<void*>(on_save), reinterpret_cast<void**>(&native_save)});
    hooks.push_back({&zip_at, reinterpret_cast<void*>(on_zip), reinterpret_cast<void**>(&native_zip)});
}
void report() {}

} // namespace v3mac::save_test
