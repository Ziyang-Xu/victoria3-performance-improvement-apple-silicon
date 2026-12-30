#pragma once
#include <arm_neon.h>
#include <cstddef>
#include <cstdint>

namespace v3mac::dead_pop {

// The first place that holds `wanted`, or null.
inline const std::uint64_t* find(const std::uint64_t* list, std::size_t count, std::uint64_t wanted) {
    const uint64x2_t want = vdupq_n_u64(wanted);
    std::size_t i = 0;
    for (; count - i >= 8; i += 8) {
        const uint64x2x4_t v = vld1q_u64_x4(list + i);
        const uint64x2_t any = vorrq_u64(vorrq_u64(vceqq_u64(v.val[0], want), vceqq_u64(v.val[1], want)),
                                         vorrq_u64(vceqq_u64(v.val[2], want), vceqq_u64(v.val[3], want)));
        if (vmaxvq_u32(vreinterpretq_u32_u64(any))) break;
    }
    for (; i < count; ++i)
        if (list[i] == wanted) return list + i;
    return nullptr;
}

} // namespace v3mac::dead_pop
