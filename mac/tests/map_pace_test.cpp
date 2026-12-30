#include "../src/map_pace.hpp"
#include <cstdio>

using namespace v3mac::map_pace;

static int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("map_pace_test line %d: %s\n", __LINE__, #x); } } while (0)

int main() {
    int a, b;
    Picture p{&a, 10000, true, false, {}};
    auto after = [&](std::int64_t time, auto change) {  // a renewed picture, then this one
        Rest rest;
        CHECK(!rest.keep(p, 200));
        Picture q = p;
        q.now += time;
        change(q);
        return rest.keep(q, 200);
    };
    CHECK(after(1, [](Picture&) {}) && after(199, [](Picture&) {}));
    CHECK(!after(200, [](Picture&) {}) && !after(-1, [](Picture&) {}));
    CHECK(!after(50, [&](Picture& q) { q.map = &b; }));
    CHECK(!after(50, [](Picture& q) { q.racing = false; }));
    CHECK(!after(50, [](Picture& q) { q.pressed = true; }));
    for (std::size_t i = 0; i < sizeof(View); ++i) CHECK(!after(50, [&](Picture& q) { q.view.bytes[i] = 1; }));

    Rest rest;  // a rest does not start over with the pictures that are kept, and ends when the camera moves
    CHECK(!rest.keep(p, 200));
    int renewed = 0;
    for (int i = 0; i < 100; ++i) p.now += 50, renewed += !rest.keep(p, 200);
    CHECK(renewed == 25);
    for (int i = 0; i < 100; ++i) {
        p.now += 50, ++p.view.bytes[8];
        CHECK(!rest.keep(p, 200));
    }
    p.now += 50;
    CHECK(rest.keep(p, 200) && !rest.keep(p, 0));

    for (const int rate : {10, 30, 60}) for (const bool idle : {true, false}) {  // no time gets lost, and steps have a limit
        Steps steps;
        double sum = 0;
        int taken = 0;
        for (int i = 0; i < rate * 10; ++i) {
            const double step = steps.take(1. / rate, true, idle);
            sum += step, taken += step != 0;
            CHECK(step < .2 + 1. / rate);
        }
        CHECK(sum > 9.8 && sum < 10.001 && taken <= (idle ? 67 : 112));
    }
    Steps steps;
    CHECK(steps.take(.03, false, true) == .03 && steps.take(.03, true, true) == 0 && steps.take(.03, false, true) == .06);
    CHECK(steps.take(0, false, true) == 0 && steps.take(0, true, true) == 0);
    std::printf("map_pace_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
