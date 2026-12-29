// Random construction queues in the game's layout: the kept counts must equal a fresh count after
// every change of a flag, and an index that disagrees with the orders must be refused.
#include "../src/queue_valid.hpp"
#include <cstdio>
#include <random>

using namespace v3mac::queue_valid;

namespace {

std::mt19937 rng(7);
int pick(int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); }
template<class T> void put(char* at, std::size_t offset, T value) { std::memcpy(at + offset, &value, sizeof(value)); }

struct Fake {
    static constexpr int kMask = 63, kExtra = 6;
    std::vector<char> self, orders, entries;
    std::vector<std::vector<std::int32_t>> lists;
    int size, states;

    Fake(int size, int states, bool index) : self(0x68), orders(static_cast<std::size_t>(size) * Order::kSize + 1),
        entries(static_cast<std::size_t>(kMask + kExtra + 1) * Queue::kIndexEntry), lists(static_cast<std::size_t>(states)), size(size), states(states) {
        for (int i = 0; i < size; ++i) {
            const int state = pick(states);
            put(order(i), 0, id(state));
            put(order(i), 8, type(pick(5)));
            put(order(i), 0x40, static_cast<std::uint8_t>(pick(2)));
            put(order(i), 0x41, static_cast<std::uint8_t>(0xff));
            lists[static_cast<std::size_t>(state)].push_back(i);
        }
        if (index)
            for (int s = 0, slot = 0; s < states; ++s, slot += 1 + pick(3)) {
                const auto& list = lists[static_cast<std::size_t>(s)];
                if (list.empty()) continue;
                char* entry = entries.data() + static_cast<std::size_t>(slot) * Queue::kIndexEntry;
                put(entry, 4, static_cast<std::uint8_t>(1 + pick(4)));
                put(entry, 8, id(s));
                put(entry, 0x10, list.data());
                put(entry, 0x1c, static_cast<std::int32_t>(list.size()));
            }
        put(self.data(), 0x28, entries.data());
        put(self.data(), 0x34, kMask);
        put(self.data(), 0x38, static_cast<std::uint8_t>(kExtra));
        put(self.data(), 0x50, orders.data());
        put(self.data(), 0x5c, size);
    }
    static std::uint32_t id(int state) { return 0x3000000u + static_cast<std::uint32_t>(state) * 1024u; }
    static const void* type(int n) { return reinterpret_cast<const void*>(std::uintptr_t{0x600000} + static_cast<std::uintptr_t>(n) * 0x500); }
    char* order(int i) { return orders.data() + static_cast<std::size_t>(i) * Order::kSize; }
    Queue queue() const { return {self.data()}; }
    int count(int state, int t) const {
        int n = 0;
        for (int i = 0; i < size; ++i)
            if (const Order o = queue()[static_cast<std::size_t>(i)]; o.state() == id(state) && o.type() == type(t)) n += o.valid();
        return n;
    }
};

long checks = 0, failures = 0;
void expect(bool ok) { ++checks, failures += !ok; }

} // namespace

int main() {
    std::vector<bool> seen;
    Counts counts, all;  // reused, as in the game
    for (int round = 0; round < 3000; ++round) {
        const int states = 1 + pick(20);
        Fake a(pick(round % 10 ? 40 : 400), states, true), b(pick(30), states, false);
        expect(a.queue().index_matches(seen));
        expect(b.queue().index_matches(seen));  // no index at all: the game looks at every order
        counts.begin(static_cast<std::size_t>(a.size));
        counts.add(a.queue());
        all.begin(static_cast<std::size_t>(a.size + b.size));
        all.add(a.queue());
        all.add(b.queue());
        for (int i = 0; i < a.size; ++i) {
            const Order order = a.queue()[static_cast<std::size_t>(i)];
            const bool valid = pick(2);
            expect(a.queue().contains(order.at) && !b.queue().contains(order.at));
            const int delta = int{valid} - int{order.valid()};
            if (delta) counts.add(order.state(), order.type(), delta), all.add(order.state(), order.type(), delta);
            put(a.order(i), 0x40, static_cast<std::uint8_t>(valid));
            const int s = pick(states + 1), t = pick(6);  // also pairs that do not occur
            expect(counts.of(Fake::id(s), Fake::type(t)) == a.count(s, t));
            expect(all.of(Fake::id(s), Fake::type(t)) == a.count(s, t) + b.count(s, t));
        }
        if (a.size < 2) continue;
        std::size_t s = 0;
        while (a.lists[s].empty()) ++s;
        const auto kept = a.lists[s][0];
        a.lists[s][0] = a.size;  // beyond the end
        expect(!a.queue().index_matches(seen));
        a.lists[s][0] = -1;
        expect(!a.queue().index_matches(seen));
        if (a.lists[s].size() > 1) {
            a.lists[s][0] = a.lists[s][1];  // twice
            expect(!a.queue().index_matches(seen));
        }
        a.lists[s][0] = kept;
        put(a.order(kept), 0, Fake::id(states + 1));  // moved to another state
        expect(!a.queue().index_matches(seen));
        put(a.order(kept), 0, Fake::id(static_cast<int>(s)));
        put(a.self.data(), 0x5c, a.size - 1);  // an order without an entry, or an entry without an order
        const Queue shorter = a.queue();
        expect(!shorter.index_matches(seen));
    }
    std::printf("queue_valid_test: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
