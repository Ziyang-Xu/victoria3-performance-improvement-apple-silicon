// The database of a level is found only where the game has created it.
#include "../src/db_access.hpp"
#include <cstdio>
#include <vector>

using namespace v3mac::db_access;

static int failures = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("db_access_test line %d: %s\n", __LINE__, #x); } } while (0)

int main() {
    std::vector<char> resource(kFirstLevel + kLevels * kLevel + kLevel, '\xff');  // set flags beyond both ends
    for (int mask = 0; mask < 1 << kLevels; mask += 37) {
        for (int i = 0; i < kLevels; ++i)  // only bit 0 counts, as in the game
            resource[kFirstLevel + static_cast<std::size_t>(i) * kLevel + 8] = static_cast<char>((mask >> i & 1) | 0xf0);
        for (int level = -3; level < kLevels + 3; ++level) {
            void* place = existing(resource.data(), level);
            const bool created = level >= 0 && level < kLevels && mask >> level & 1;
            CHECK(place == (created ? resource.data() + 0x50 + 16 * level : nullptr));
        }
    }
    CHECK(!existing(resource.data(), INT32_MIN) && !existing(resource.data(), INT32_MAX));

    std::vector<char> database(0xf38);
    int a, b, c;
    const void* list[] = {&a, &b, &c};
    const void* data = list;
    const std::int32_t count = 3;
    std::memcpy(&database[0xb0], &data, 8);
    std::memcpy(&database[0xbc], &count, 4);
    const Goods goods{database.data()};
    CHECK(goods.usable() && goods.count() == 3 && goods[0] == &a && goods[2] == &c);
    database[0xf30] = 1;  // being changed: the game reports it
    CHECK(!goods.usable() && !Goods{nullptr}.usable());
    std::printf("db_access_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
