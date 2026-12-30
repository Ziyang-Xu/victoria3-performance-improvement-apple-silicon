#include "../src/gui_pace.hpp"
#include <cstdio>

using namespace v3mac::gui_pace;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("gui_pace_test line %d: %s\n", __LINE__, #x); } } while (0)

int main() {
    CHECK(interval(nullptr) == 200 && interval("") == 200 && interval("x") == 200 && interval("90ms") == 200);
    CHECK(interval("0") == 0 && interval("90") == 90 && interval("-1") == 0 && interval("99999") == 1000);

    int a, b;
    Refresh r;
    Frame f{&a, 10000, false, true, false};
    CHECK(!r.keep(f, 200));  // never refreshed
    r.done(f);
    CHECK(r.keep(f, 200) && !r.keep(f, 0));
    f.now += 199;
    CHECK(r.keep(f, 200));
    f.now += 1;
    CHECK(!r.keep(f, 200));
    f.now -= 201;
    CHECK(!r.keep(f, 200));  // clock went back
    f.now += 2;
    for (bool Frame::* flag : {&Frame::pressed, &Frame::racing}) {
        Frame g = f;
        g.*flag = !(g.*flag);
        CHECK(!r.keep(g, 200));
    }
    CHECK(due(200, true) == 200 && due(200, false) == 100 && due(0, false) == 0);
    Frame g = f;
    g.changed = true;
    CHECK(!r.keep(g, 200));
    g = f;
    g.context = &b;
    CHECK(!r.keep(g, 200));
    if (!failures) std::puts("gui_pace_test: ok");
    return failures != 0;
}
