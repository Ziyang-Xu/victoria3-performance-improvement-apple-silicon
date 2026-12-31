#include "features.hpp"
#include "memory_file.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <atomic>
#include <cstdlib>

// A binary save consists mostly of two-byte tokens. Before writing one the game takes the read lock
// of the global token table, to read one number: the highest token that may be written as it is. All
// threads writing the save meet at that lock, which costs a third of their time. A single aligned
// load gives the same number without it.
// Every token and number then goes through three virtual calls and a memcpy to end up behind the last
// one in a buffer. While there is room, this puts them there directly.
namespace v3mac::token_write {
namespace {

using Write = void (*)(const void* writer, int token);
using Data = void (*)(void* file, const void* data, std::uint32_t size);
void *write_at, *long_at, *int_at, *unsigned_at, *data_at;
Write native;
Data native_data;
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, checked, mismatched;

int highest() {
    const char* table = *at<const char* const*>(0x106e2b0a0);
    return __atomic_load_n(reinterpret_cast<const int*>(table + 0x58), __ATOMIC_ACQUIRE);
}

struct Recorder {  // stands in for the file, to see what the native function writes
    const void* vtable;
    const void* slots[16];
    std::uint32_t size = 0;
    char bytes[16] = {};
    Recorder() : vtable(slots) { slots[0x58 / 8] = reinterpret_cast<const void*>(&write); }
    static void write(Recorder* self, const void* data, std::uint32_t size) {
        if (self->size + size <= sizeof(self->bytes)) std::memcpy(self->bytes + self->size, data, size);
        self->size += size;
    }
};

// Compares what the native function writes with what is written here.
template<class Value>
void check(void (*original)(const void*, Value), const void* writer, Value value, const char* bytes, std::uint32_t size) {
    const auto turn = calls.fetch_add(1, std::memory_order_relaxed);
    if (!shadow || turn % shadow) return;
    alignas(8) char copy[0x18];
    std::memcpy(copy, writer, sizeof(copy));
    Recorder file;
    const void* pointer = &file;
    std::memcpy(copy + 8, &pointer, 8);
    original(copy, value);
    checked.fetch_add(1, std::memory_order_relaxed);
    if ((file.size != size || std::memcmp(file.bytes, bytes, size)) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("token_write MISMATCH value %lld: %u bytes instead of %u", static_cast<long long>(value), file.size, size);
}

bool binary(const void* writer) { return read<std::uint8_t>(writer, 0x14) == 1 && !save_test::as_shipped; }

void on_write(const void* writer, int token) {
    if (!binary(writer)) return native(writer, token);
    if (static_cast<unsigned>(token) - 0x10 < 3) return;  // white space
    if (highest() < token) return native(writer, token);
    const auto word = static_cast<std::uint16_t>(token);
    if (counting()) check(native, writer, token, reinterpret_cast<const char*>(&word), 2);
    void* file = read<void*>(writer, 8);
    if (!memory_file::add(file, 2, [&](char* to) { std::memcpy(to, &word, 2); })) read<Data>(read<const void*>(file, 0), 0x58)(file, &word, 2);
}

// A number: two bytes for its type, then the number itself.
template<class Value, std::uint16_t kType, auto* kNative>
void on_number(const void* writer, Value value) {
    const auto put = [&](char* to) {
        const std::uint16_t type = kType;
        std::memcpy(to, &type, 2);
        std::memcpy(to + 2, &value, sizeof(Value));
    };
    if (!binary(writer) || !memory_file::add(read<void*>(writer, 8), 2 + sizeof(Value), put)) return (*kNative)(writer, value);
    if (counting()) {
        char bytes[2 + sizeof(Value)];
        put(bytes);
        check(*kNative, writer, value, bytes, sizeof(bytes));
    }
}
void (*native_long)(const void*, long long);
void (*native_int)(const void*, int);
void (*native_unsigned)(const void*, unsigned);

void on_data(void* file, const void* data, std::uint32_t size) {
    if (size > 64 || save_test::as_shipped || !memory_file::add(file, size, [&](char* to) { std::memcpy(to, data, size); }))
        native_data(file, data, size);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZN7CWriter14WriteTokenTypeEi", &write_at});
    symbols.push_back({"__ZN7CWriter5WriteEx", &long_at});
    symbols.push_back({"__ZN7CWriter5WriteEi", &int_at});
    symbols.push_back({"__ZN7CWriter5WriteEj", &unsigned_at});
    symbols.push_back({"__ZN11CMemoryFile9WriteDataEPKvj", &data_at});
    hooks.push_back({&write_at, reinterpret_cast<void*>(on_write), reinterpret_cast<void**>(&native)});
    hooks.push_back({&long_at, reinterpret_cast<void*>(on_number<long long, 0x167, &native_long>), reinterpret_cast<void**>(&native_long)});
    hooks.push_back({&int_at, reinterpret_cast<void*>(on_number<int, 0xc, &native_int>), reinterpret_cast<void**>(&native_int)});
    hooks.push_back({&unsigned_at, reinterpret_cast<void*>(on_number<unsigned, 0x14, &native_unsigned>), reinterpret_cast<void**>(&native_unsigned)});
    hooks.push_back({&data_at, reinterpret_cast<void*>(on_data), reinterpret_cast<void**>(&native_data)});
}

void report() {
    log("token_write direct=%llu checked=%llu mismatched=%llu", calls.load(), checked.load(), mismatched.load());
}

} // namespace v3mac::token_write
