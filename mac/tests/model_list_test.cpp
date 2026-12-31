// Tests model_list.hpp against the loop of the game: the same models in the same order.
#include "../src/model_list.hpp"
#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

using namespace v3mac::model_list;

int main() {
    std::mt19937 random(7);
    long checks = 0, failures = 0;
    for (int round = 0; round < 20000; ++round) {
        const int size = static_cast<int>(random() % 70);
        std::vector<const void*> models;
        for (int i = 0; i < size; ++i) models.push_back(reinterpret_cast<const void*>(0x100000000ull * (random() % 3) + 0x1000u + static_cast<unsigned>(i) * 0x10u));
        std::shuffle(models.begin(), models.end(), random);
        const void* const wanted = size && random() % 4 ? models[random() % models.size()] : reinterpret_cast<const void*>(0x99ull);

        auto expected = models;  // as in the game
        auto *first = expected.data(), *last = first + size;
        while (first != last)
            if (*first == wanted) *first = *--last; else ++first;
        const auto left = static_cast<std::int32_t>(first - expected.data());

        List list{models.data(), size, size};
        const bool found = remove(list, wanted);
        ++checks;
        if (found != (left < size) || list.count != left || !std::equal(models.begin(), models.begin() + left, expected.begin())) ++failures;
    }
    std::printf("model_list: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
