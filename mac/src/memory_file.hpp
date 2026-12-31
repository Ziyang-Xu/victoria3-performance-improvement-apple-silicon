#pragma once
#include "read.hpp"
#include "runtime.hpp"

// CMemoryFile and the CBlob it writes to. A save is collected in such files.
namespace v3mac::memory_file {

inline const void* vtable() { return at(0x106c35ab8 + 16); }
inline std::int32_t size_of(const void* blob) { return read<std::int32_t>(blob, 0xc); }

// The buffer, if this is a file in memory that is being written at its end. Otherwise null.
inline char* target(const void* file) {
    if (!file || read<const void*>(file, 0) != vtable() || !read<std::int32_t>(file, 0x14)) return nullptr;
    char* blob = read<char*>(file, 0x30);
    return blob && read<std::int32_t>(file, 0x44) == size_of(blob) ? blob : nullptr;
}

// Counts bytes that are already in place behind the end.
inline void grow(void* file, char* blob, std::int32_t size) {
    std::memcpy(blob + 0xc, &size, 4);
    std::memcpy(static_cast<char*>(file) + 0x44, &size, 4);
}

// Adds a few bytes as CMemoryFile::WriteData does. False: something out of the ordinary, or the buffer
// is full; nothing is changed.
template<class Copy>
inline bool add(void* file, std::uint32_t bytes, Copy&& copy) {
    char* blob = target(file);
    if (!blob) return false;
    const std::int32_t size = size_of(blob);
    if (static_cast<std::uint32_t>(read<std::int32_t>(blob, 8) - size) < bytes) return false;
    copy(read<char*>(blob, 0) + size);
    grow(file, blob, size + static_cast<std::int32_t>(bytes));
    return true;
}

} // namespace v3mac::memory_file
