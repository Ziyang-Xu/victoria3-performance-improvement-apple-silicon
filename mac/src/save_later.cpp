#include "features.hpp"
#include "memory_file.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "save_zip.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <dispatch/dispatch.h>
#include <string>
#include <time.h>
#include <unistd.h>

// An autosave stops the simulation while the game state is collected and then compressed. The file is
// written by a task in the background, and whoever saves next waits for that task first. The compressed
// data only matters for its own place in the file, for the size and checksum the archive stores with it,
// and for the hash in the header. So this lets the game write the file without the data, and the same
// background task compresses, puts the missing parts in and then writes to the disk.
namespace v3mac::save_later {
namespace {

using save_zip::Piece;
using Deflate = std::uint64_t (*)(void* from, void* to, std::uint32_t& crc, int level, int threads);
using Save = void (*)(void* manager, const void* name, int type, bool cloud);
using IronmanSave = void (*)(void* manager, std::uint64_t date);
using Seal = void (*)(void* file, char* header, int at, int meta, const std::string* version);
using Write = void (*)(void* manager, const void* name, const void* info);
using Destroy = void (*)(void* manager);
using MakeFile = void (*)(void* file, void* blob, int type, int mode, bool own);
using DropFile = void (*)(void* file);
using Reserve = void (*)(void* blob, int size);
using Release = void (*)(void* allocator, void* data);

void *deflate_at, *save_at, *ironman_at, *seal_at, *disk_at, *destroy_at, *make_at, *drop_at, *reserve_at;
Deflate native_deflate;
Save native_save;
IronmanSave native_ironman;
Seal native_seal;
Write native_disk;
Destroy native_destroy;

constexpr int kSmall = 1 << 22, kAppend = 2;
constexpr std::size_t kWorkers = 4;
bool shadow = false;
std::atomic<std::uint64_t> later, checked, mismatched, failed, nanoseconds;

// What is left to do for the save that was collected last. The session thread fills it in; from the
// moment the game starts its task it belongs to that task, and nobody saves before the task is done.
struct Job {
    void* blob = nullptr;  // the file so far; null: nothing to do
    std::uint8_t* data = nullptr;
    void* allocator = nullptr;
    int size = 0, level = 0;
    std::size_t archive = 0, hole = 0;  // positions in the file
    int type = 0, at = 0, meta = 0;  // for the header
    std::string version;

    void drop() {
        if (data) read<Release>(read<const void*>(allocator, 0), 0x18)(allocator, data);
        *this = {};
    }
} job;
// On the session thread only: the output of the manager while it makes an autosave.
void* saving = nullptr;
bool ironman = false, unsealed = false;
std::atomic<bool> busy;  // the task is compressing or writing

std::uint64_t on_deflate(void* from, void* to, std::uint32_t& crc, int level, int threads) {
    if (saving && !job.blob && level >= 1 && level <= 9 && read<const void*>(from, 0) == memory_file::vtable() &&
        read<const void*>(to, 0) == at(0x106a8b0c8 + 16)) {  // a part of another file
        auto* blob = read<std::uint8_t*>(from, 0x30);
        const void* file = read<const void*>(to, 0x30);
        const int start = read<std::int32_t>(to, 0x38);
        if (blob && read<std::int32_t>(blob, 0xc) >= kSmall && !read<std::int32_t>(from, 0x44) && file && start >= 0 &&
            read<const void*>(file, 0) == memory_file::vtable() && read<void*>(file, 0x30) == saving) {
            job.blob = saving;
            job.data = read<std::uint8_t*>(blob, 0);
            job.size = read<std::int32_t>(blob, 0xc);
            job.allocator = read<void*>(blob, 0x10);
            job.level = level;
            job.archive = static_cast<std::size_t>(start);
            unsealed = true;
            job.hole = static_cast<std::size_t>(read<std::int32_t>(saving, 0xc));
            // The archive still asks for the size. Without data and capacity nothing is freed.
            std::memset(blob, 0, 12);
            std::memcpy(static_cast<char*>(from) + 0x44, &job.size, 4);  // read to the end
            crc = 0;
            return 0;
        }
    }
    return native_deflate(from, to, crc, level, threads);
}

// Writes the sizes and the hash of everything into the header: only possible when the file is complete.
void on_seal(void* file, char* header, int at, int meta, const std::string* version) {
    if (!unsealed || read<void*>(file, 0x30) != job.blob) return native_seal(file, header, at, meta, version);
    job.type = read<std::int32_t>(file, 0x10);
    job.at = at;
    job.meta = meta;
    job.version = *version;
    unsealed = false;
}

// Compresses on a few threads that give way to the simulation. The caller sleeps meanwhile. It must not
// lend them its own priority, so it waits for a semaphore instead of the work itself.
bool compress(std::vector<Piece>& pieces) {
    struct Work {
        std::vector<Piece>& pieces;
        std::atomic<std::size_t> next;
        std::atomic<bool> failed;
        dispatch_group_t group;
    } work{pieces, 0, false, dispatch_group_create()};
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    const auto queue = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
    for (std::size_t i = 0; i < std::min(kWorkers, pieces.size()); ++i)
        dispatch_group_async_f(work.group, queue, &work, [](void* context) {
            auto& w = *static_cast<Work*>(context);
            for (std::size_t k; (k = w.next.fetch_add(1, std::memory_order_relaxed)) < w.pieces.size() && !w.failed;)
                if (!save_zip::pack(job.data, static_cast<std::size_t>(job.size), k, job.level, w.pieces[k])) w.failed = true;
        });
    dispatch_group_notify_f(work.group, queue, done, [](void* context) { dispatch_semaphore_signal(static_cast<dispatch_semaphore_t>(context)); });
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    dispatch_release(work.group);
    dispatch_release(done);
    return !work.failed;
}

bool finish() {
    const auto begin = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    std::vector<Piece> pieces(save_zip::pieces_of(static_cast<std::size_t>(job.size)));
    for (int attempt = 0; !compress(pieces); ++attempt) {  // out of memory
        if (attempt == 20) return false;
        usleep(250000);
    }
    if (shadow) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (!save_zip::verify(job.data, static_cast<std::size_t>(job.size), pieces)) {
            mismatched.fetch_add(1, std::memory_order_relaxed);
            log("save_later MISMATCH in %d bytes", job.size);
        }
    }
    std::size_t size = 0;
    uLong crc = 0;
    for (const auto& piece : pieces) {
        size += piece.size;
        crc = crc32_combine(crc, piece.crc, static_cast<z_off_t>(piece.raw));
    }
    const auto before = static_cast<std::size_t>(read<std::int32_t>(job.blob, 0xc));
    reinterpret_cast<Reserve>(reserve_at)(job.blob, static_cast<int>(before + size));
    auto* file = read<std::uint8_t*>(job.blob, 0);
    std::memmove(file + job.hole + size, file + job.hole, before - job.hole);
    auto* place = file + job.hole;
    for (const auto& piece : pieces) {
        std::memcpy(place, piece.data.get(), piece.size);
        place += piece.size;
    }
    const int whole = static_cast<int>(before + size);
    std::memcpy(static_cast<char*>(job.blob) + 0xc, &whole, 4);
    if (!save_zip::fill_in(file + job.archive, before + size - job.archive, job.hole - job.archive, static_cast<std::uint32_t>(size),
                           static_cast<std::uint32_t>(crc)))
        return false;

    alignas(16) char stream[0x100], header[32] = {};
    reinterpret_cast<MakeFile>(make_at)(stream, job.blob, job.type, kAppend, false);
    native_seal(stream, header, job.at, job.meta, &job.version);
    reinterpret_cast<DropFile>(drop_at)(stream);
    later.fetch_add(1, std::memory_order_relaxed);
    nanoseconds.fetch_add(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - begin, std::memory_order_relaxed);
    return true;
}

void on_disk(void* manager, const void* name, const void* info) {
    if (!job.blob || job.blob != static_cast<char*>(manager) + 0x10) return native_disk(manager, name, info);
    busy = true;
    const bool complete = finish();
    job.drop();
    if (complete) {
        native_disk(manager, name, info);
    } else {  // the older autosaves are still there; a broken one would be worse than none
        failed.fetch_add(1, std::memory_order_relaxed);
        log("save_later FAILED, this autosave is not written");
        std::memset(static_cast<char*>(manager) + 0x1c, 0, 4);
    }
    busy = false;
}

void on_save(void* manager, const void* name, int type, bool cloud) {
    const bool autosave = __builtin_return_address(0) == at(0x1042bb24c);  // in DoAutoSave
    if ((autosave || ironman) && !cloud && !save_test::as_shipped && !multiplayer()) saving = static_cast<char*>(manager) + 0x10;
    struct Leave {
        ~Leave() {
            saving = nullptr;
            if (unsealed) job.drop();  // the game gave up in between
            unsealed = false;
        }
    } leave;
    native_save(manager, name, type, cloud);
}

// Also called when the game quits, which then waits for the save: let that one be quick.
void on_ironman(void* manager, std::uint64_t date) {
    ironman = __builtin_return_address(0) != at(0x103dc11c0);  // in DoSaveAndWait
    native_ironman(manager, date);
    ironman = false;
}

void on_destroy(void* manager) {
    while (busy) usleep(1000);
    native_destroy(manager);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    shadow = std::getenv("V3PERF_SHADOW") != nullptr;
    symbols.push_back({"__ZN12NPdxWriteZip22WriteDeflateCompressedEP5CFileS1_Rj21ECompressionLevelTypei", &deflate_at});
    symbols.push_back({"__ZN26CJominiSaveGameManagerBase13SaveGameStateERK14CPdxStringView15EJominiSaveTypeb", &save_at});
    symbols.push_back({"__ZN21CJominiIronmanManager6DoSaveE21CJominiHistoricalDate", &ironman_at});
    symbols.push_back({"__ZN38unity_9afc211e77d687b4c68ec0329e09c90e32JominiAddMetaSizeAndHashToHeaderER5CFileRNSt3__15arrayIcLm25EEEii7CString", &seal_at});
    symbols.push_back({"__ZN26CJominiSaveGameManagerBase19WriteSaveToDiskTaskERK14CPdxStringViewRK19SMostRecentSaveInfo", &disk_at});
    symbols.push_back({"__ZN26CJominiSaveGameManagerBaseD2Ev", &destroy_at});
    symbols.push_back({"__ZN11CMemoryFileC1EP5CBlob9EFileType9EFileModeb", &make_at});
    symbols.push_back({"__ZN11CMemoryFileD1Ev", &drop_at});
    symbols.push_back({"__ZN5CBlob7ReserveEi", &reserve_at});
    hooks.push_back({&deflate_at, reinterpret_cast<void*>(on_deflate), reinterpret_cast<void**>(&native_deflate)});
    hooks.push_back({&save_at, reinterpret_cast<void*>(on_save), reinterpret_cast<void**>(&native_save)});
    hooks.push_back({&ironman_at, reinterpret_cast<void*>(on_ironman), reinterpret_cast<void**>(&native_ironman)});
    hooks.push_back({&seal_at, reinterpret_cast<void*>(on_seal), reinterpret_cast<void**>(&native_seal)});
    hooks.push_back({&disk_at, reinterpret_cast<void*>(on_disk), reinterpret_cast<void**>(&native_disk)});
    hooks.push_back({&destroy_at, reinterpret_cast<void*>(on_destroy), reinterpret_cast<void**>(&native_destroy)});
}

void report() {
    log("save_later later=%llu seconds=%.2f checked=%llu mismatched=%llu failed=%llu", later.load(), nanoseconds.load() / 1e9, checked.load(),
        mismatched.load(), failed.load());
}

} // namespace v3mac::save_later
