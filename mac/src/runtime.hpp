#pragma once
// Injection runtime for the native arm64 build of Victoria 3 on macOS.
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace v3mac {

// LC_UUID of the arm64 slice of the Steam build this port was verified against (1.15.3).
extern const std::uint8_t kGameUuid[16];

struct Image {
    const std::uint8_t* header = nullptr;
    std::intptr_t slide = 0;
    std::uintptr_t text_begin = 0, text_end = 0;  // runtime addresses
};

const Image& image();
inline std::intptr_t known_slide = 0;  // image().slide once image() has run, which happens before the game's threads exist
bool uuid_matches();

// Absolute link-time address (as printed by nm / disasm.py) to runtime address.
template<class T = void*>
T at(std::uintptr_t link_address) {
    const std::intptr_t slide = known_slide;
    return reinterpret_cast<T>(link_address + (slide ? slide : image().slide));
}

struct Symbol {
    const char* mangled;  // with the leading underscore, as stored in the symbol table
    void** out;
};
// Resolves every symbol in one pass over the table. The same name may be requested more than
// once. False if any is missing.
bool resolve(const std::vector<Symbol>& wanted);

struct Hook {
    void* target;
    void* replacement;
    void** original;  // receives a trampoline to the native function
};
// Has the next `install` write these words over the game's code, unless one of its hooks is there.
void overwrite(const void* target, const std::uint32_t* words, std::size_t count);
// Installs all hooks or none. Call only while the process is single threaded.
bool install(const Hook* hooks, std::size_t count);

// Moves the first four instructions of a function into a trampoline. Returns the number of
// 32-bit words written, or 0 if an instruction cannot be relocated safely.
std::size_t relocate(const std::uint32_t* code, std::uintptr_t pc, std::uint32_t* out, std::size_t capacity);

void log(const char* format, ...) __attribute__((format(printf, 1, 2)));
// Counters on paths shared by all workers cost more than the work saved, so they only run with
// V3PERF_SHADOW or V3PERF_SPLIT, and not while a call is being timed.
extern bool counters;
extern thread_local bool timing;
void decide_counting();
inline bool counting() { return counters && !timing; }
// Whether an environment variable with a comma separated list, or "all", names `name`.
bool listed(const char* variable, std::string_view name, bool unset);

} // namespace v3mac
