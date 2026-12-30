#pragma once
#include "runtime.hpp"
#include <cstdint>

// The game's own parallel loop. Work started here runs on its worker threads and may start from
// inside another parallel loop: a thread that waits executes other tasks meanwhile.
namespace v3mac::parallel {

enum class Grain : int { even = 0, third = 1, single = 2 };  // one part per thread, three, or every index alone

using Body = void (*)(void* context, const std::int32_t* range);  // range[0] up to, not including, range[1]

void collect(std::vector<Symbol>& symbols);  // several features may ask for it
void loop(int count, Grain grain, void* context, Body body);

template<class Work>
void loop(int count, Grain grain, Work&& work) {  // work(index)
    using Target = std::remove_reference_t<Work>;
    loop(count, grain, &work, [](void* context, const std::int32_t* range) {
        for (auto i = range[0]; i < range[1]; ++i) (*static_cast<Target*>(context))(i);
    });
}

} // namespace v3mac::parallel
