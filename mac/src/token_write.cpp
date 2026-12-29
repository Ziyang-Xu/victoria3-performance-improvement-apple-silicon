#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>

// A binary save consists mostly of two-byte tokens. Before writing one the game takes the read lock
// of the global token table, to read one number: the highest token that may be written as it is. All
// threads writing the save meet at that lock, which costs a third of their time. A single aligned
// load gives the same number without it.
namespace v3mac::token_write {
namespace {

using Write = void (*)(const void* writer, int token);
using Data = void (*)(void* file, const void* data, std::uint32_t size);
void* write_at;
Write native;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, checked, mismatched;

int highest() {
    const char* table = *at<const char* const*>(0x106e2b0a0);
    return __atomic_load_n(reinterpret_cast<const int*>(table + 0x58), __ATOMIC_ACQUIRE);
}

struct Recorder {  // stands in for the file, to see what the native function writes
    const void* vtable;
    const void* slots[16];
    std::uint32_t size = 0, bytes = 0;
    Recorder() : vtable(slots) { slots[0x58 / 8] = reinterpret_cast<const void*>(&write); }
    static void write(Recorder* self, const void* data, std::uint32_t size) {
        if (size <= 2) std::memcpy(&self->bytes, data, size);
        self->size += size;
    }
};

void check(const void* writer, int token) {
    alignas(8) char copy[0x18];
    std::memcpy(copy, writer, sizeof(copy));
    Recorder file;
    const void* pointer = &file;
    std::memcpy(copy + 8, &pointer, 8);
    native(copy, token);
    checked.fetch_add(1, std::memory_order_relaxed);
    if ((file.size != 2 || file.bytes != static_cast<std::uint16_t>(token)) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("token_write MISMATCH token %d: %u bytes, %#x", token, file.size, file.bytes);
}

void on_write(const void* writer, int token) {
    if (read<std::uint8_t>(writer, 0x14) != 1) return native(writer, token);  // plain text
    if (static_cast<unsigned>(token) - 0x10 < 3) return;  // white space
    if (highest() < token) return native(writer, token);
    if (counting()) {
        const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
        if (shadow && turn % shadow == 0) check(writer, token);
    }
    void* file = read<void*>(writer, 8);
    read<Data>(read<const void*>(file, 0), 0x58)(file, &token, 2);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZN7CWriter14WriteTokenTypeEi", &write_at});
    hooks.push_back({&write_at, reinterpret_cast<void*>(on_write), reinterpret_cast<void**>(&native)});
}

void report() {
    log("token_write direct=%llu checked=%llu mismatched=%llu", calls.load(), checked.load(), mismatched.load());
}

} // namespace v3mac::token_write
