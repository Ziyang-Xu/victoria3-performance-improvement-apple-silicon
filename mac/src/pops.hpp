#pragma once
#include "fixed.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <cstddef>
#include <cstdint>

// The numbers of the pops are kept in columns, in chunks of 1024 pops, and found by the pop's id.
namespace v3mac::pops {

inline std::uint32_t id(const void* pop) { return read<std::uint32_t>(pop, 8); }
inline bool valid(const void* pop) { return id(pop) != 0xffffffff; }

struct Columns {
    const std::uint8_t* self;
    static Columns current() { return {*at<const std::uint8_t* const*>(0x106c66d90)}; }

    // Asking for a pop that is not there makes the game report an error.
    bool has(std::uint32_t pop) const {
        const std::uint32_t slot = pop & 0xffffff;
        return slot < read<std::uint64_t>(self, 8) && read<const std::uint64_t*>(self, 0)[slot >> 6] >> (slot & 63) & 1;
    }
    const std::uint8_t* cell(std::size_t column, std::size_t size, std::uint32_t pop) const {
        return read<const std::uint8_t* const*>(self, column)[pop >> 10 & 0x3fff] + (pop & 0x3ff) * size;
    }

    struct Size { std::int64_t workers, dependents; };
    Size size(std::uint32_t pop) const { return read<Size>(cell(0xd8, 16, pop), 0); }
    std::int64_t strength(std::uint32_t pop) const { return read<std::int64_t>(cell(0xf0, 8, pop), 0); }
    const void* status(std::uint32_t pop) const { return read<const void*>(cell(0x108, 16, pop), 8); }
    const void* social_class(std::uint32_t pop) const { return read<const void*>(cell(0x120, 8, pop), 0); }
    // How many support each type of interest group.
    const std::int64_t* supporters(std::uint32_t pop) const { return read<const std::int64_t*>(cell(0x78, 0x68, pop), 0); }
};

// CPopType: slaves, among others, have no say.
inline bool without_politics(const void* pop_type) { return read<std::uint8_t>(pop_type, 0x30) & 2; }

} // namespace v3mac::pops
