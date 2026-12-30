#include "features.hpp"
#include "read_ahead.hpp"
#include "runtime.hpp"
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <unordered_set>

// Starting the game reads some 40,000 files, most of them one after the other on one thread, which waits
// for the disk each time. The files hardly change from one start to the next, so their names are noted,
// and at the next start other threads read them shortly before the game does. macOS keeps the contents in
// memory that is free for the taking, and the game then finds them there. Nothing the game does changes.
namespace v3mac::read_ahead {
namespace {

std::string list_path;
Files files;
// Off; waiting for the game's first data file; noting files until start-up is over; over.
enum class Phase { off, waiting, noting, over };
std::atomic<Phase> phase{Phase::off};
Phase now() { return phase.load(std::memory_order_relaxed); }
// Small files wait in a queue of their own: thousands of them follow the pictures, and each costs a
// separate wait for the disk, though they are little to read.
struct Queue {
    bool small;
    int threads;
    std::int64_t window;  // how far to be ahead of the game, in bytes of all files
    std::atomic<std::size_t> next{0};
};
constexpr std::int64_t kSmall = 256 * 1024;
Queue queues[] = {{true, 4, 3'000'000'000}, {false, 4, 700'000'000}};
std::atomic<std::uint64_t> read_files, read_bytes, late;
std::mutex mutex;
std::unordered_set<std::uint64_t> known;
std::vector<std::string> order;

void* reader(void* mine) {
    auto& queue = *static_cast<Queue*>(mine);
    pthread_setname_np("v3perf-read");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    constexpr std::size_t kPiece = 1 << 20;
    const std::unique_ptr<char[]> buffer(new char[kPiece]);
    for (std::size_t i; (i = queue.next.fetch_add(1, std::memory_order_relaxed)) < files.size();) {
        if ((files[i].bytes <= kSmall) != queue.small) continue;
        auto turn = files.turn(i, queue.window);
        for (int waits = 0; turn == Files::Turn::wait; turn = files.turn(i, queue.window)) {
            if (now() != Phase::noting) return nullptr;
            usleep(++waits < 500 ? 1000 : 50000);
        }
        if (turn == Files::Turn::skip) {
            late.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        const int file = ::open(std::string(files[i].path).c_str(), O_RDONLY | O_CLOEXEC);
        if (file < 0) continue;
        for (std::int64_t left = files[i].bytes; left > 0;) {
            const auto got = ::read(file, buffer.get(), std::min<std::size_t>(kPiece, static_cast<std::size_t>(left)));
            if (got <= 0) break;
            left -= got;
            read_bytes.fetch_add(static_cast<std::uint64_t>(got), std::memory_order_relaxed);
        }
        ::close(file);
        read_files.fetch_add(1, std::memory_order_relaxed);
    }
    return nullptr;
}

void write_list() {
    std::vector<std::string> paths;
    {
        const std::lock_guard lock(mutex);
        paths = order;
    }
    std::string text(Files::kHead);
    for (const auto& path : paths) {
        struct stat info;
        if (stat(path.c_str(), &info) || !S_ISREG(info.st_mode) || !info.st_size) continue;
        text += std::to_string(info.st_size) + '\t' + path + '\n';
    }
    const auto fresh = list_path + '.' + std::to_string(getpid());
    FILE* out = std::fopen(fresh.c_str(), "w");
    const bool fine = out && std::fwrite(text.data(), 1, text.size(), out) == text.size();
    if (!out || std::fclose(out) || !fine || std::rename(fresh.c_str(), list_path.c_str())) {
        unlink(fresh.c_str());
        return log("read_ahead: cannot write %s: %s", list_path.c_str(), std::strerror(errno));
    }
    log("read_ahead: noted %zu files", paths.size());
}

// Writes the list whenever the game has read many new files and then none for a while; a player may stay
// in the menu for some time before loading a save.
void* keeper(void*) {
    pthread_setname_np("v3perf-files");
    std::size_t written = 0, last = 0;
    for (int seconds = 0, quiet = 0; seconds < 600; seconds += 5) {
        sleep(5);
        std::size_t count;
        {
            const std::lock_guard lock(mutex);
            count = order.size();
        }
        quiet = count > last + 20 ? 0 : quiet + 5;
        last = count;
        if (quiet == 10 && count > written + written / 50 + 100) write_list(), written = count;
    }
    phase.store(Phase::over, std::memory_order_relaxed);
    return nullptr;
}

void begin() {
    auto before = Phase::waiting;
    if (!phase.compare_exchange_strong(before, Phase::noting)) return;
    pthread_t thread;
    for (auto& queue : queues)
        for (int i = 0; i < queue.threads && files.size(); ++i)
            if (!pthread_create(&thread, nullptr, reader, &queue)) pthread_detach(thread);
    if (!pthread_create(&thread, nullptr, keeper, nullptr)) pthread_detach(thread);
}

void note(const char* path) {
    const std::string_view name = path;
    // Before that, macOS is still loading the program itself from the same disk.
    if (now() == Phase::waiting && name.find("/common/defines") != name.npos) begin();
    if (now() != Phase::noting) return;
    const auto hash = Files::hash(name);
    files.opened(name, hash);
    if (!wanted(name)) return;
    const std::lock_guard lock(mutex);
    if (known.insert(hash).second) order.emplace_back(name);
}

void look(int file, const char* path, int flags) {
    if (file < 0 || now() == Phase::off || now() == Phase::over || (flags & (O_ACCMODE | O_DIRECTORY)) != O_RDONLY) return;
    const int saved = errno;
    note(path);
    errno = saved;
}

int mode_of(int flags, va_list list) { return flags & O_CREAT ? va_arg(list, int) : 0; }

int on_open(const char* path, int flags, ...) {
    va_list list;
    va_start(list, flags);
    const int file = ::open(path, flags, mode_of(flags, list));
    va_end(list);
    look(file, path, flags);
    return file;
}

extern "C" int open_nocancel(const char*, int, ...) __asm("_open$NOCANCEL");  // fopen uses this one
int on_open_nocancel(const char* path, int flags, ...) {
    va_list list;
    va_start(list, flags);
    const int file = open_nocancel(path, flags, mode_of(flags, list));
    va_end(list);
    look(file, path, flags);
    return file;
}

struct Interpose { const void *replacement, *original; };
[[gnu::used, gnu::section("__DATA,__interpose")]] const Interpose interpose_open = {
    reinterpret_cast<const void*>(on_open), reinterpret_cast<const void*>(::open)};
[[gnu::used, gnu::section("__DATA,__interpose")]] const Interpose interpose_open_nocancel = {
    reinterpret_cast<const void*>(on_open_nocancel), reinterpret_cast<const void*>(open_nocancel)};

} // namespace

void collect(std::vector<Symbol>&, std::vector<Hook>&) {}

void start() {
    if (const char* path = std::getenv("V3PERF_FILES"); path && *path) list_path = path;
    else if (const char* home = std::getenv("HOME")) {
        const std::string folder = std::string(home) + "/Library/Caches/v3perf";
        mkdir(folder.c_str(), 0755);
        list_path = folder + "/startup-files.txt";
    } else return;
    if (FILE* in = std::fopen(list_path.c_str(), "r")) {
        std::string text;
        char piece[65536];
        while (const auto got = std::fread(piece, 1, sizeof(piece), in)) text.append(piece, got);
        std::fclose(in);
        if (!files.read(std::move(text))) log("read_ahead: %s is not usable", list_path.c_str());
    }
    phase.store(Phase::waiting, std::memory_order_release);
}

void report() {
    log("read_ahead listed=%zu megabytes=%lld read=%llu megabytes=%llu late=%llu", files.size(), static_cast<long long>(files.total() / 1'000'000),
        read_files.load(), read_bytes.load() / 1'000'000, late.load());
}

} // namespace v3mac::read_ahead
