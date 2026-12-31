// Tests pop_crowd.hpp: several lists that change, against going through all of them.
#include "../src/pop_crowd.hpp"
#include <cstdio>
#include <memory>
#include <random>

int main() {
    using namespace v3mac;
    struct Pop { std::uint64_t unused; std::uint32_t number, more[3]; const void* faith; char other[40]; std::uint32_t culture; };
    static_assert(offsetof(Pop, culture) == PopColumn::kCulture && offsetof(Pop, faith) == PopColumn::kFaith);
    std::mt19937 random(11);
    const auto below = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
    constexpr std::int32_t kLists = 5;
    long checks = 0, failures = 0, kept = 0, words = 0;
    for (int round = 0; round < 200; ++round) {
        std::vector<std::unique_ptr<Pop>> all;
        std::vector<Pop*> lists[kLists];
        PopColumn columns[kLists];
        PopCrowd crowd;
        bool begun[kLists] = {};
        for (int step = 0; step < 400; ++step) {
            const auto changed = below(6);
            for (std::size_t n = changed; n; --n) {
                const auto which = below(kLists);
                auto& list = lists[which];
                if (below(5) < 3 || list.empty()) {
                    all.push_back(std::make_unique<Pop>(Pop{0, static_cast<std::uint32_t>(all.size()), {}, reinterpret_cast<const void*>(8 + 8 * below(3)), {}, static_cast<std::uint32_t>(below(40)) * 0x1000007}));
                    columns[which].joins(), list.push_back(all.back().get());
                } else list.erase(list.begin() + static_cast<std::ptrdiff_t>(below(list.size())));
            }
            for (int i = 0; i < kLists; ++i) columns[i].match({reinterpret_cast<char* const*>(lists[i].data()), 0, static_cast<std::int32_t>(lists[i].size()), nullptr});
            for (int i = 0; i < kLists; ++i) begun[i] = begun[i] || !lists[i].empty();
            if (changed) crowd.forget();
            kept += crowd.valid();
            if (!crowd.valid()) crowd.make(kLists, [&](std::int32_t i) { return begun[i] ? &columns[i] : nullptr; });
            if (below(8) == 0) {  // a word changed in a column shows after forget()
                auto& column = columns[below(kLists)];
                for (std::size_t i = 0; i < column.size(); ++i) column.words()[i] = column.numbers()[i] + 1ull;
                crowd.forget(), crowd.make(kLists, [&](std::int32_t i) { return begun[i] ? &columns[i] : nullptr; });
                std::size_t filled = 0, expected = 0;
                for (const auto& c : columns) for (std::size_t i = 0; i < c.size(); ++i) expected += c.words()[i] != 0;
                for (std::size_t i = 0; i < crowd.size(); ++i) filled += crowd.members()[i].word != 0;
                ++checks, failures += filled != expected;
            }
            for (std::uint32_t c = 0; c < 41; ++c) {
                std::vector<const Pop*> expected;
                for (const auto& list : lists) for (const auto* pop : list) if (pop->culture == c * 0x1000007) expected.push_back(pop);
                const auto group = crowd.find(c * 0x1000007);
                bool right = group.end - group.begin == expected.size();
                for (std::size_t i = 0; right && i < expected.size(); ++i) {
                    auto& member = crowd.members()[group.begin + i];
                    right = member.pop == reinterpret_cast<const char*>(expected[i]) && member.number == expected[i]->number && member.faith == expected[i]->faith &&
                        (!member.word || member.word == member.number + 1ull);
                    words += member.word != 0;
                    if (below(4) == 0) member.word = columns[member.origin >> 24].words()[member.origin & 0xffffff] = member.number + 1ull;
                }
                ++checks, failures += !right;
            }
        }
    }
    static PopMarks marks;
    marks.set(0xffffffff), marks.set(70), marks.set(70), marks.clear(71);
    failures += !marks.has(0xffffff) || !marks.has(70) || marks.has(71) || marks.has(6);
    marks.clear(70);
    failures += marks.has(70);
    std::printf("pop_crowd_test: %ld checks, %ld blocks kept, %ld words kept, %ld failures\n", checks, kept, words, failures);
    return failures || !kept || !words;
}
