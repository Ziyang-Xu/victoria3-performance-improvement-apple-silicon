// Tests pop_set.hpp against a line-by-line transcription of the native removal (100a17cc8).
#include "../src/pop_set.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace v3mac::pop_set;

namespace {

long checks = 0, failures = 0;
Places places;

struct Table {
    std::vector<Bucket> buckets;
    std::int32_t mask, max_distance, used = 0, count = 0;
    std::vector<std::uint32_t> ids;

    Table(int bits, int max) : buckets((std::size_t{1} << bits) + static_cast<std::size_t>(max) + 1), mask((1 << bits) - 1), max_distance(max) {
        for (auto& b : buckets) b = {0, {0, 0, 0}, 0xdddddddd};  // stale ids stay behind in the game too
        buckets.back().distance = 0xff;
    }
    Set view() { return {buckets.data(), used, mask, ids.data(), count}; }

    // Robin Hood insertion; false if the table would have to grow.
    bool insert(std::uint32_t id) {
        const auto before = buckets;
        std::size_t i = hash(id) & static_cast<std::uint32_t>(mask);
        for (int distance = 1; distance <= max_distance; ++distance, ++i) {
            auto& b = buckets[i];
            if (b.distance >= distance) continue;
            const int held = b.distance;
            const auto evicted = b.id;
            b.distance = static_cast<std::uint8_t>(distance);
            b.id = id;
            if (!held) {
                ++used;
                return true;
            }
            distance = held;
            id = evicted;
        }
        buckets = before;
        return false;
    }
    void append(std::uint32_t id) {
        ids.push_back(id);
        ++count;
    }
};

void native(Table& t, std::uint32_t id) {
    auto probe = [&]() -> Bucket* {
        Bucket* end = &t.buckets[static_cast<std::size_t>(t.mask + t.max_distance + 1)];
        Bucket* b = &t.buckets[hash(id) & static_cast<std::uint32_t>(t.mask)];
        if (!b->distance) return end;
        if (b->id == id) return b;
        for (unsigned d = 2;; ++d) {
            ++b;
            if (b->distance < static_cast<std::uint8_t>(d)) return end;
            if (b->id == id) return b;
        }
    };
    if (probe()->distance == 0xff) return;
    std::uint32_t* p = t.ids.data();
    std::uint32_t* end = p + t.count;
    while (p != end) {
        if (*p != id) ++p;
        else *p = *--end;
    }
    const auto left = static_cast<std::int32_t>(end - t.ids.data());
    if (t.count > left) t.count = left;
    Bucket* b = probe();
    if (b->distance == 0xff) return;
    while (b[1].distance >= 2) {
        b->distance = b[1].distance - 1;
        b->id = b[1].id;
        ++b;
    }
    b->distance = 0;
    --t.used;
}

void compare(Table& ours, Table& theirs, std::uint32_t id) {
    const bool present = remove(ours.view(), id, places, &ours);
    const auto used = theirs.used;
    native(theirs, id);
    ++checks;
    if (present != (theirs.used != used) || ours.used != theirs.used || ours.count != theirs.count || ours.ids != theirs.ids ||
        !std::equal(ours.buckets.begin(), ours.buckets.end(), theirs.buckets.begin(), [](const Bucket& a, const Bucket& b) { return a.distance == b.distance && a.id == b.id; }))
        if (++failures < 10) std::printf("FAIL id=%u count=%d/%d\n", id, ours.count, theirs.count);
}

} // namespace

int main() {
    std::mt19937 random(1);
    // Every array length around the 16 element blocks, removing from every position.
    for (std::uint32_t n = 0; n <= 70; ++n)
        for (std::uint32_t at = 0; at <= n; ++at) {  // at == n: absent
            Table a(8, 12);
            for (std::uint32_t i = 0; i < n; ++i)
                if (a.insert(1000 + i)) a.append(1000 + i);
            Table b = a;
            compare(a, b, 1000 + at);
        }
    // Mixed use at several loads, with ids whose high bytes and low bits repeat.
    for (int round = 0; round < 400; ++round) {
        Table a(4 + round % 9, 12);
        const std::uint32_t range = 1 + random() % (3u << (4 + round % 9)), high = random() << 24;
        std::vector<std::uint32_t> members;
        for (int step = 0; step < 3000; ++step) {
            const std::uint32_t id = high + random() % range;
            const bool member = std::find(members.begin(), members.end(), id) != members.end();
            if (random() % 2 && !member && a.used * 10 < a.mask * 8) {
                if (!a.insert(id)) continue;
                a.append(id);
                members.push_back(id);
                continue;
            }
            Table b = a;
            compare(a, b, id);
            std::erase(members, id);
            a.ids.resize(static_cast<std::size_t>(a.count));
            if (static_cast<std::size_t>(a.used) != members.size() || a.ids.size() != members.size()) ++failures;
        }
    }
    // An id in the table but not in the array.
    for (int round = 0; round < 2000; ++round) {
        Table a(6, 12);
        a.insert(7);
        for (std::uint32_t n = random() % 60, i = 0; i < n; ++i) a.append(10 + i);
        Table b = a;
        compare(a, b, 7);
    }
    // Large sets. If every addition is told, no removal but the first few has to scan.
    for (int round = 0; round < 3; ++round) {
        Table a(13, 24);
        std::vector<std::uint32_t> members;
        std::uint32_t next = 1;
        const auto scans = places.scans.load();
        for (int step = 0; step < 30000; ++step) {
            if ((random() % 100 < 52 || members.size() < 100) && a.used * 10 < a.mask * 7) {
                const auto id = next++ | random() << 24;
                a.ids.reserve(20000);
                const Addition addition(a.view(), id);
                if (!a.insert(id)) continue;
                a.append(id);
                addition.finish(a.view());
                members.push_back(id);
                continue;
            }
            const auto k = random() % members.size();
            Table b = a;
            compare(a, b, members[k]);
            members[k] = members.back();
            members.pop_back();
            a.ids.resize(static_cast<std::size_t>(a.count));
        }
        if (const auto n = places.scans.load() - scans) ++failures, std::printf("FAIL %llu scans\n", static_cast<unsigned long long>(n));
    }
    // With changes the buckets do not hear about: another order, and additions they were not told of.
    for (int round = 0; round < 6; ++round) {
        Table a(13, 24);
        std::vector<std::uint32_t> members;
        std::uint32_t next = 1;
        for (int step = 0; step < 30000; ++step) {
            if ((random() % 100 < 52 || members.size() < 100) && a.used * 10 < a.mask * 7) {
                const auto id = next++ | random() << 24;
                a.ids.reserve(20000);
                const Addition addition(a.view(), id);
                if (!a.insert(id)) continue;
                a.append(id);
                if (random() % 4) addition.finish(a.view());
                members.push_back(id);
                continue;
            }
            if (random() % 5000 == 0) std::shuffle(a.ids.begin(), a.ids.end(), random);
            const auto k = random() % members.size();
            Table b = a;
            compare(a, b, members[k]);
            members[k] = members.back();
            members.pop_back();
            a.ids.resize(static_cast<std::size_t>(a.count));
            if (a.ids.size() != members.size()) ++failures;
        }
    }
    std::printf("pop_set_test: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
