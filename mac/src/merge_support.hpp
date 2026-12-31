#pragma once
// The arithmetic of CPop::MergePopsUpdateIGAndMovementSupport (100a3e1b4): how many supporters go along
// when some people of one pop join another. Free of game dependencies.
#include "fixed.hpp"
#include <algorithm>

namespace v3mac::merge_support {

using fixed::I;
struct Size { I workers, dependents; };

// Dependents count by the share that takes part in politics (100a30810).
inline I participants(Size size, I ratio) {
    const auto dependents = fixed::rounded(fixed::mul(ratio, size.dependents * fixed::kOne));
    return size.workers + (dependents < 0 ? 0 : std::min(dependents, size.dependents));
}

// The share of the pop that goes. The pop must not be empty.
inline I share(Size moved, Size whole) { return fixed::div(moved.workers + moved.dependents, whole.workers + whole.dependents); }
inline I part(I share, I people) { return fixed::rounded(fixed::mul(share, people * fixed::kOne)); }

// Nobody among those who go takes part in politics: the game leaves everything as it is. It compares with
// the negative product (its reciprocal of 100000 is d60e94ee392e1ef7).
inline bool nobody(Size moved, I ratio) { return moved.workers * fixed::kOne == -fixed::mul(ratio, moved.dependents * fixed::kOne); }

// Neither less than none nor more than take part.
inline I limited(I people, I most) { return people < 0 ? 0 : std::min(people, most); }

} // namespace v3mac::merge_support
