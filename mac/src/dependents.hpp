#pragma once
#include "fixed.hpp"

namespace v3mac::dependents {

// How likely somebody is to be chosen: the working people, by the share of their strata. The game rounds
// this down to whole numbers of 32 bits.
inline fixed::I weight(fixed::I share, fixed::I workforce) {
    const auto product = fixed::mul(share, workforce * fixed::kOne);
    const auto whole = product / fixed::kOne - (product < 0 && product % fixed::kOne);
    return static_cast<fixed::I>(static_cast<std::int32_t>(whole)) * fixed::kOne;
}

// How many go to the one chosen.
inline fixed::I portion(fixed::I workforce, fixed::I factor, fixed::I least, fixed::I left) {
    return std::min(std::max(fixed::mul(factor, workforce * fixed::kOne) / fixed::kOne, least / fixed::kOne), left);
}

} // namespace v3mac::dependents
