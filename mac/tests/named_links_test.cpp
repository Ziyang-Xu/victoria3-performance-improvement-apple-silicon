#include "../src/named_links.hpp"
#include <cstdio>
#include <cstring>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

using v3mac::named_links::Memo;

namespace {
std::atomic<int> failures = 0;
void expect(bool ok, const char* what) {
    if (!ok && ++failures < 20) std::printf("FAILED: %s\n", what);
}
std::uint64_t answer(std::uint64_t key) { return key * 7 + 1; }
Memo<1024> memo, small, shared;
}

int main() {
    std::mt19937_64 random(5);
    std::unordered_map<std::uint64_t, std::uint64_t> all;
    std::size_t lost = 0;
    for (int i = 0; i < 20000; ++i) {
        // Numbers of names with a kind above them, and addresses.
        const auto key = i % 2 ? (random() % 28 + 1) << 32 | random() % 300 : 0x600000000000 + random() % 200 * 0x70;
        const auto left_out = memo.left_out();
        const auto value = random() % 5 ? random() | 1 : 0;  // zero takes it back
        if (random() % 3 == 0 && all.size() < 600) {
            memo.set(key, value);
            if (memo.left_out() == left_out) all[key] = value;
            else ++lost;
        }
        const auto known = all.find(key);
        expect(memo.find(key) == (known == all.end() ? 0 : known->second), "what was set last");
    }
    for (const auto& [key, value] : all) expect(memo.find(key) == value, "nothing is lost");
    expect(memo.size() <= all.size() && memo.size() > 400, "one entry for a key");
    for (std::uint64_t key = 1; key <= 5000; ++key) small.set(key, answer(key));  // far too many
    std::size_t found = 0;
    for (std::uint64_t key = 1; key <= 5000; ++key) {
        const auto value = small.find(key);
        expect(!value || value == answer(key), "a full memo gives the right answer or none");
        found += value != 0;
    }
    expect(found == small.size() && found + small.left_out() == 5000 && found > 900, "a full memo is of use");

    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([t] {
            std::mt19937_64 random(t);
            for (int i = 0; i < 200000; ++i) {
                const auto key = random() % 700 + 1;
                if (const auto value = shared.find(key)) expect(value == answer(key), "a value belongs to its key");
                else shared.set(key, answer(key));
            }
        });
    for (auto& thread : threads) thread.join();
    expect(shared.size() + (shared.left_out() ? 1 : 0) <= 701 && shared.size() > 600, "threads do not add a key twice");
    // The table of a modifier, filled as the game does it: what is closer to its place makes room.
    for (int round = 0; round < 200; ++round) {
        constexpr int kMask = 63, kSlots = kMask + 1 + 40;
        std::vector<std::uint8_t> slots(kSlots * 0x18 + 0x18), modifier(0x30);
        const auto* const at = slots.data();
        const std::uint32_t mask = kMask;
        std::memcpy(modifier.data() + 0x10, &at, 8);
        std::memcpy(modifier.data() + 0x1c, &mask, 4);
        std::unordered_map<std::uint16_t, std::int64_t> amounts;
        for (int i = random() % 50; i > 0; --i) {
            auto number = static_cast<std::uint16_t>(random() % 2000);
            if (amounts.contains(number)) continue;
            auto amount = static_cast<std::int64_t>(random());
            amounts[number] = amount;
            const auto hash = ((0x811c9dc5u ^ (number & 0xff)) * 0x01000193u ^ number >> 8) * 0x01000193u;
            auto* slot = slots.data() + (hash & mask) * 0x18;
            for (std::uint8_t distance = 1;; ++distance, slot += 0x18) {
                if (slot[4] >= distance) continue;
                const auto old = slot[4];
                std::uint16_t n;
                std::int64_t a;
                std::memcpy(&n, slot + 8, 2), std::memcpy(&a, slot + 0x10, 8);
                slot[4] = distance, std::memcpy(slot + 8, &number, 2), std::memcpy(slot + 0x10, &amount, 8);
                if (!old) break;
                distance = old, number = n, amount = a;
            }
        }
        for (std::uint16_t number = 0; number < 2000; ++number) {
            const auto known = amounts.find(number);
            expect(v3mac::named_links::amount_in(modifier.data(), number) == (known == amounts.end() ? 0 : known->second), "the amount of a modifier");
        }
    }
    if (failures) return std::printf("named_links: %d failures\n", failures.load()), 1;
    std::printf("named_links: ok, %zu left out\n", lost);
}
