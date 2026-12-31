// Tests sea_distance.hpp: a result put back is the table it was taken from, slot by slot.
#include "../src/sea_distance.hpp"
#include <cstdio>
#include <memory>
#include <random>

using namespace v3mac::sea_distance;

namespace {

long checks = 0, failures = 0;
void check(bool good, const char* what) {
    ++checks;
    if (!good && ++failures < 20) std::printf("FAIL %s\n", what);
}

struct Owned : Table {
    std::vector<Slot> own;
    void size(int bits) {
        count = 0, mask = (1 << bits) - 1, farthest = static_cast<std::uint8_t>(bits + 2);
        own.assign(static_cast<std::size_t>(places()) + 1, Slot{});
        own.back().probe = 0xff;
        slots = own.data();
    }
    // Robin Hood insertion as in the game; false if the table would have to grow.
    bool insert(Slot s) {
        s.probe = 1;
        for (auto i = s.hash & static_cast<std::uint32_t>(mask); s.probe <= farthest; ++i, ++s.probe) {
            if (slots[i].probe >= s.probe) continue;
            std::swap(slots[i], s);
            if (!s.probe) return ++count, true;
        }
        return false;
    }
};

bool alike(const Table& a, const Table& b) {
    if (a.count != b.count || a.mask != b.mask) return false;
    for (std::int32_t i = 0; i < a.places(); ++i) {
        const auto &x = a.slots[i], &y = b.slots[i];
        if (x.probe != y.probe || (x.probe && (x.hash != y.hash || x.province != y.province || x.source != y.source || x.cost != y.cost || x.length != y.length || x.borders != y.borders))) return false;
    }
    return true;
}

} // namespace

int main() {
    std::mt19937_64 random(5);
    const auto grow = [](Table& t, std::int32_t bits) { static_cast<Owned&>(t).size(bits); };
    for (int round = 0; round < 2000; ++round) {
        Owned table{};
        const int bits = 3 + static_cast<int>(random() % 9);
        table.size(bits);
        const auto wanted = random() % (std::uint64_t{1} << bits);
        std::vector<bool> used(65536);
        for (std::uint64_t i = 0; i < wanted; ++i) {
            const auto province = static_cast<std::uint16_t>(random());
            if (used[province]) continue;
            used[province] = true;
            if (!table.insert({province, 0, province, static_cast<std::int32_t>(random() % 200), static_cast<std::int64_t>(random()), static_cast<std::int64_t>(random()), static_cast<std::int32_t>(random() % 256)})) break;
        }
        if (table.count == 0) continue;
        Result result;
        check(result.take(table), "take");
        check(result.size() == static_cast<std::size_t>(table.count), "size");
        Owned fresh{}, used_before{}, large{};
        fresh.size(0), used_before.size(bits), large.size(bits + 1);
        check(result.put(fresh, grow) && alike(table, fresh), "put into a small table");
        check(result.put(used_before, grow) && alike(table, used_before), "put into one of the same size");
        check(!result.put(large, grow) && large.count == 0, "a larger one is left alone");
        check(same(table, fresh), "same");
        for (auto& s : fresh.own)
            if (s.probe && s.probe != 0xff) { ++s.length; break; }
        check(!same(table, fresh), "not the same");
        fresh = table;
        fresh.slots = table.slots;
        const auto kept = table.own;
        for (auto& s : table.own)
            if (s.probe && s.probe != 0xff) { s.borders = 256; break; }
        check(!result.take(table), "too much for the short form");
        table.own = kept;
        table.slots = table.own.data();
    }
    std::printf("sea_distance_test: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
