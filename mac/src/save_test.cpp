#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <cstdlib>
#include <time.h>

// Opt-in, for tests only: V3PERF_TEST_SAVE=N. With -debug_mode, which the measurements need, autosaves
// are plain text. After each of them this also writes N saves as a player gets them, binary and zipped
// (V3PERF_TEST_SAVE_TYPE=5: as for the cloud), and logs how long the game stands still. The last one is
// made as in play, "played.v3"; of the others every second one is written the game's way, apart from
// the compression, as "whole.v3". Both must be the same byte for byte.
namespace v3mac::save_test {
namespace {

struct View { const char* text; std::uint32_t size; bool other; };  // CPdxStringView
using AutoSave = void (*)(void* manager, const View& name, int kept, int type);
using Zip = std::uint64_t (*)(void* archive, void* file, std::uint64_t name, std::uint64_t name_size, int method, int level);
void *save_at, *zip_at;
AutoSave native_save;
Zip native_zip;
int copies = 1, kind = 3;
double zipping = 0;

double now() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

std::uint64_t on_zip(void* archive, void* file, std::uint64_t name, std::uint64_t name_size, int method, int level) {
    const double begin = now();
    const auto result = native_zip(archive, file, name, name_size, method, level);
    zipping += now() - begin;
    return result;
}

void wait(void* manager) {  // for the background task of the last save
    void* task = read<void*>(manager, 8);
    if (task) read<void (*)(void*)>(read<const void*>(task, 0), 0x18)(task);
}

void on_save(void* manager, const View& name, int kept, int type) {
    double begin = now();
    native_save(manager, name, kept, type);
    log("save_test type %d: %.3f s", type, now() - begin);
    for (int i = copies; i-- > 0;) {
        wait(manager);
        as_shipped = i % 2;
        zipping = 0;
        begin = now();
        native_save(manager, i % 2 ? View{"whole", 5, false} : View{"played", 6, false}, 3, kind);
        const double end = now();
        if (i) wait(manager);
        log("save_test %s: %.3f s, of which zipping %.3f s; written after %.3f s more", i % 2 ? "whole" : "played", end - begin, zipping, now() - end);
    }
    as_shipped = false;
    token_write::report();  // the last regular report comes before the save
    save_join::report();
    save_zip::report();
    save_later::report();
}

} // namespace

bool as_shipped = false;

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    copies = std::atoi(std::getenv("V3PERF_TEST_SAVE"));
    if (const char* other = std::getenv("V3PERF_TEST_SAVE_TYPE")) kind = std::atoi(other);
    symbols.push_back({"__ZN26CJominiSaveGameManagerBase10DoAutoSaveERK14CPdxStringViewi15EJominiSaveType", &save_at});
    symbols.push_back({"__ZN14CPdxZipArchive7AddFileEP5CFile14CPdxStringView22ECompressionMethodType21ECompressionLevelType", &zip_at});
    hooks.push_back({&save_at, reinterpret_cast<void*>(on_save), reinterpret_cast<void**>(&native_save)});
    hooks.push_back({&zip_at, reinterpret_cast<void*>(on_zip), reinterpret_cast<void**>(&native_zip)});
}
void report() {}

} // namespace v3mac::save_test
