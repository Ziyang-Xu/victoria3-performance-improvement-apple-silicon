#pragma once
#include <arm_neon.h>
#include <cstdint>

namespace v3mac::model_list {

struct List { const void** items; std::int32_t capacity, count; };  // CPdxArray

// Position of `wanted`, looking from the end; -1 if it is not there. New models are at the end.
inline std::int32_t find(const void* const* items, std::int32_t count, const void* wanted) {
    const auto want = vdupq_n_u64(reinterpret_cast<std::uint64_t>(wanted));
    while (count >= 8) {
        const auto four = vld1q_u64_x4(reinterpret_cast<const std::uint64_t*>(items + count - 8));
        const auto low = vorrq_u64(vceqq_u64(four.val[0], want), vceqq_u64(four.val[1], want));
        const auto high = vorrq_u64(vceqq_u64(four.val[2], want), vceqq_u64(four.val[3], want));
        if (vmaxvq_u32(vreinterpretq_u32_u64(vorrq_u64(low, high)))) break;
        count -= 8;
    }
    while (count > 0)
        if (items[--count] == wanted) return count;
    return -1;
}

// The last one takes the place of the one removed. False if it was not there. No model is listed twice.
inline bool remove(List& list, const void* wanted) {
    const auto at = find(list.items, list.count, wanted);
    if (at < 0) return false;
    list.items[at] = list.items[--list.count];
    return true;
}

} // namespace v3mac::model_list
