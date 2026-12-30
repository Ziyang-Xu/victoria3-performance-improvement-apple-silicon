#pragma once
#include <cstdint>
#include <cstdlib>

namespace v3mac::goal_turns {

// Every how many ticks a goal has its turn. Two numbers: which of them holds depends on the country, and
// finding that out is what takes time.
struct Turns { int often, seldom; };

// Whether the turn can have come at all.
inline bool possible(std::int32_t sum, Turns t) { return sum % t.often == 0 || sum % t.seldom == 0; }

} // namespace v3mac::goal_turns
