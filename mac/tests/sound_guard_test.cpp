#include "../src/sound_guard.hpp"
#include <cstdio>

using v3mac::sound_guard::MixerClock;

static int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("sound_guard_test line %d: %s\n", __LINE__, #x); } } while (0)

int main() {
    MixerClock mixer;
    CHECK(!mixer.stands(0, 100000) && !mixer.stands(0, 102999) && mixer.stands(0, 103000) && mixer.stands(0, 200000));
    CHECK(!mixer.stands(512, 200500) && !mixer.stands(1024, 300000));   // it runs, however rarely one looks
    CHECK(!mixer.stands(1024, 300500) && !mixer.stands(2048, 301000));  // two looks at the same block
    CHECK(!mixer.stands(2048, 303999) && mixer.stands(2048, 304000) && !mixer.stands(0, 305000));
    std::printf("sound_guard_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
