// The database of a level is found only where the game has created it, and the code written over the
// accessors answers for its own resource and passes everything else on.
#include "../src/db_access.hpp"
#include "../src/runtime.cpp"
#include <cstdio>
#include <vector>

namespace v3mac {
const std::uint8_t kGameUuid[16] = {};
}
extern "C" {
extern const std::uint32_t accessor[], same[], other_call[], other_word[];
void first_call(), second_call();
extern const char some_text[], more_text[];
}
#define ACCESSOR(name, call, text, word) \
    ".globl _" #name "\n.p2align 2\n_" #name ":\n bl _" call "\n adrp x0, _" text "@PAGE\n" word "\n" \
    " nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n ret\n"
asm(".const\n.globl _some_text, _more_text\n_some_text: .asciz \"a\"\n.space 40000\n_more_text: .asciz \"b\"\n.text\n.p2align 2\n"
    ".globl _first_call, _second_call\n_first_call: ret\n_second_call: ret\n"
    ACCESSOR(accessor, "first_call", "some_text", "mov x1, #1") ACCESSOR(same, "first_call", "more_text", "mov x1, #1")
    ACCESSOR(other_call, "second_call", "some_text", "mov x1, #1") ACCESSOR(other_word, "first_call", "some_text", "mov x1, #2"));

using namespace v3mac::db_access;

static int failures = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("db_access_test line %d: %s\n", __LINE__, #x); } } while (0)

static const void* asked = nullptr;
static Entry* given = nullptr;
static int answer = 0;
static void* slow(void* resource, Entry* entry) { return asked = resource, given = entry, &answer; }

static void test_code() {
    CHECK(same_code(accessor, accessor, 16) && same_code(accessor, same, 16) && std::memcmp(accessor, same, 64));
    CHECK(!same_code(accessor, other_call, 16) && !same_code(accessor, other_word, 16) && same_code(accessor, other_word, 2));
    static Entry entry;
    int mine = 0, another = 0, place = 0;
    const auto words = short_accessor(&entry, reinterpret_cast<const void*>(slow));
    v3mac::overwrite(accessor, words.data(), words.size());
    CHECK(v3mac::install(nullptr, 0));
    const auto ask = [](void* resource) {
        asked = nullptr;
        return reinterpret_cast<void* (*)(void*)>(reinterpret_cast<std::uintptr_t>(accessor))(resource);
    };
    CHECK(ask(&mine) == &answer && asked == &mine && given == &entry);
    entry.place = &place, entry.resource = &mine;
    CHECK(ask(&mine) == &place && !asked);
    CHECK(ask(&another) == &answer && asked == &another);
    entry.resource = nullptr;
    CHECK(ask(&mine) == &answer && asked == &mine);
}

int main() {
    test_code();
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
