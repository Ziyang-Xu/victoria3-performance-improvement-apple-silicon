#include "save_zip.hpp"
#include "features.hpp"
#include "memory_file.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>
#include <dispatch/dispatch.h>

// The game compresses a save in pieces of 1 MB on its four worker threads, but one of those does
// nothing but look every millisecond whether a piece can be written. Meanwhile the simulation waits.
// This compresses the same pieces with the same settings on all cores.
namespace v3mac::save_zip {
namespace {

using Deflate = std::uint64_t (*)(void* from, void* to, std::uint32_t& crc, int level, int threads);
using Write = void (*)(void* file, const void* data, std::uint32_t size);
void* deflate_at;
Deflate native;
bool shadow = false;
std::atomic<std::uint64_t> packed, checked, mismatched;

std::uint64_t on_deflate(void* from, void* to, std::uint32_t& crc, int level, int threads) {
    // Only files in memory, which saves are; anything small is not worth it.
    if (read<const void*>(from, 0) != memory_file::vtable()) return native(from, to, crc, level, threads);
    const void* blob = read<const void*>(from, 0x30);
    const auto* input = blob ? read<const std::uint8_t*>(blob, 0) : read<const std::uint8_t*>(from, 0x38);
    const int size = blob ? read<std::int32_t>(blob, 0xc) : read<std::int32_t>(from, 0x40);
    if (read<std::int32_t>(from, 0x44) || size < 1 << 22 || level < 1 || level > 9) return native(from, to, crc, level, threads);

    struct Work {
        const std::uint8_t* input;
        std::size_t size;
        int level;
        std::vector<Piece> pieces;
        std::atomic<bool> failed;
    } work{input, static_cast<std::size_t>(size), level, std::vector<Piece>(pieces_of(static_cast<std::size_t>(size))), false};
    dispatch_apply_f(work.pieces.size(), dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), &work, [](void* context, std::size_t i) {
        auto& w = *static_cast<Work*>(context);
        if (!w.failed && !pack(w.input, w.size, i, w.level, w.pieces[i])) w.failed = true;
    });
    if (work.failed) {  // out of memory; nothing has been written yet
        log("save_zip failed, left to the game");
        return native(from, to, crc, level, threads);
    }
    if (shadow) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (!verify(input, work.size, work.pieces)) {
            mismatched.fetch_add(1, std::memory_order_relaxed);
            log("save_zip MISMATCH in %d bytes, left to the game", size);
            return native(from, to, crc, level, threads);
        }
    }
    const auto write = read<Write>(read<const void*>(to, 0), 0x58);
    std::uint32_t total = 0;
    for (const auto& piece : work.pieces) {
        write(to, piece.data.get(), static_cast<std::uint32_t>(piece.size));
        total += static_cast<std::uint32_t>(piece.size);
        crc = static_cast<std::uint32_t>(crc32_combine(crc, piece.crc, static_cast<z_off_t>(piece.raw)));
    }
    std::memcpy(static_cast<char*>(from) + 0x44, &size, sizeof(size));  // read to the end
    packed.fetch_add(1, std::memory_order_relaxed);
    return total;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    shadow = std::getenv("V3PERF_SHADOW") != nullptr;
    symbols.push_back({"__ZN12NPdxWriteZip22WriteDeflateCompressedEP5CFileS1_Rj21ECompressionLevelTypei", &deflate_at});
    hooks.push_back({&deflate_at, reinterpret_cast<void*>(on_deflate), reinterpret_cast<void**>(&native)});
}

void report() {
    log("save_zip packed=%llu checked=%llu mismatched=%llu", packed.load(), checked.load(), mismatched.load());
}

} // namespace v3mac::save_zip
