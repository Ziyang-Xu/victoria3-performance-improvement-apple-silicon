#include "../src/journal_scan.hpp"
#include <cstdio>
#include <deque>
#include <random>

using namespace v3mac::journal_scan;

namespace {
int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok && ++failures < 20) std::printf("FAILED: %s\n", what);
}
template<class T>
void write(std::vector<char>& to, std::size_t offset, T value) { std::memcpy(to.data() + offset, &value, sizeof(T)); }
}

int main() {
    std::mt19937 random(7);
    std::vector<char> group(0x60);
    write<std::uint8_t>(group, 0x58, 1);  // context of the types that have none of their own
    std::vector<std::vector<char>> types(60, std::vector<char>(0x930));
    for (std::size_t i = 0; i < types.size(); ++i) {
        write<std::int32_t>(types[i], kNumber, static_cast<std::int32_t>(i));
        write<const char*>(types[i], 0x48, group.data());
        write<std::uint8_t>(types[i], 0x51, i % 3 == 0);
        write<std::uint8_t>(types[i], 0x50, i % 6 == 0);
        write<std::int32_t>(types[i], kActivePeriod, i == 7 ? 0 : i == 8 ? -3 : i % 5 == 0 ? 1 : 4);
        write<std::int32_t>(types[i], kPassivePeriod, i == 9 ? 100000 : i == 10 ? -1 : i % 7 == 0 ? 30 : 14);
        write<std::int32_t>(types[i], kTimeout, i % 9 == 0);
    }
    std::deque<std::vector<char>> memory;
    std::vector<char*> unused;
    std::vector<const char*> list, fresh, out, expected;
    const auto fill = [&](char* entry) {
        std::memset(entry, 0, 0x208);
        const char* type = types[random() % types.size()].data();
        const std::uint32_t country = random() % 40 == 0 ? 0xff000000 + random() % 300 : random() % 300;
        std::memcpy(entry + kType, &type, 8), std::memcpy(entry + kCountry, &country, 4);
        entry[kActive] = random() % 20 == 0;
    };
    const auto create = [&] {
        char* entry;
        if (!unused.empty()) entry = unused.back(), unused.pop_back();  // the same address again
        else entry = memory.emplace_back(0x208).data();
        fill(entry);
        list.push_back(entry), fresh.push_back(entry);
    };
    for (int i = 0; i < 5000; ++i) create();
    Book book;
    std::size_t looked = 0;
    for (std::int32_t day = -3; day < 1200; ++day) {
        const auto changes = random() % 4 == 0 ? random() % (random() % 10 == 0 ? 60 : 6) : 0;
        for (unsigned i = 0; i < changes; ++i) {
            if (random() % 2) create();
            else {
                const auto at = random() % 2 ? list.size() - 1 : random() % list.size();
                unused.push_back(const_cast<char*>(list[at])), list.erase(list.begin() + static_cast<std::ptrdiff_t>(at));
            }
        }
        if (random() % 3 == 0) const_cast<char*>(list[random() % list.size()])[kActive] = 0;  // unnoticed
        if (random() % 3 == 0) {
            const char* entry = list[random() % list.size()];
            const_cast<char*>(entry)[kActive] = 1, fresh.push_back(entry);
        }
        looked += book.follow(list.data(), list.size(), fresh);
        fresh.clear();
        book.due(day, out);
        expected.clear();
        for (const char* entry : list) if (due(entry, day)) expected.push_back(entry);
        expect(out == expected, "entries that have their turn");
        book.timeouts(out);
        expected.clear();
        for (const char* entry : list) if (can_time_out(entry)) expected.push_back(entry);
        expect(out == expected, "entries that can time out");
    }
    expect(looked < 5000ull * 6, "most days need no new look");

    Sieve sieve;
    for (const std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{1024}, std::size_t{1025}, list.size()}) {
        sieve.run(list.data(), static_cast<std::int32_t>(count), [](const char* entry) { return entry[kActive] == 1; },
                  [](std::int32_t parts, auto&& work) { for (auto i = parts; i-- > 0;) work(i); });
        expected.clear();
        for (std::size_t i = 0; i < count; ++i) if (list[i][kActive] == 1) expected.push_back(list[i]);
        expect(std::equal(sieve.begin(), sieve.end(), expected.begin(), expected.end()), "sieve keeps the order");
    }
    std::printf("looked %zu\n", looked);
    if (failures) return std::printf("journal_scan: %d failures\n", failures), 1;
    std::puts("journal_scan: ok");
}
