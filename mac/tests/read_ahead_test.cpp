#include "../src/read_ahead.hpp"
#include <cstdio>
#include <random>

using v3mac::read_ahead::Files;
using v3mac::read_ahead::wanted;

int main() {
    std::uint64_t checks = 0, failures = 0;
    const auto expect = [&](bool ok, const char* what) {
        ++checks;
        if (!ok) ++failures, std::printf("failed: %s\n", what);
    };
    const std::string game = "/Users/someone/Library/Application Support/Steam/steamapps/common/Victoria 3/game/";
    expect(wanted(game + "gfx/a.dds"), "game file");
    expect(wanted("/Users/someone/Library/Application Support/Steam/steamapps/workshop/content/529340/1/common/a.txt"), "mod file");
    expect(!wanted(game + "sound/banks/a.bank"), "sound bank");
    expect(!wanted("/Users/someone/Documents/Paradox Interactive/Victoria 3/save games/a.v3"), "save");
    expect(!wanted("/System/Library/Fonts/a.ttf"), "system file");
    expect(!wanted("game/gfx/a.dds") && !wanted("") && !wanted(game + "a\nb.txt"), "unusable names");

    std::mt19937_64 random(7);
    for (int round = 0; round < 200; ++round) {
        const auto count = 1 + random() % 2000;
        std::string text(Files::kHead);
        std::vector<std::string> paths;
        std::vector<std::int64_t> sizes;
        for (std::size_t i = 0; i < count; ++i) {
            paths.push_back(game + std::to_string(random() % 1000) + '/' + std::to_string(i) + (random() % 2 ? ".dds" : " x.txt"));
            sizes.push_back(static_cast<std::int64_t>(random() % 5'000'000 + 1));
            text += std::to_string(sizes.back()) + '\t' + paths.back() + '\n';
            if (random() % 50 == 0) text += random() % 2 ? "nonsense\n" : "12a\t" + game + "b.dds\n";
        }
        if (round % 3 == 0) text += "17\t" + game + "cut off";
        Files files;
        expect(files.read(text) && files.size() == count, "list read");
        std::int64_t sum = 0;
        for (std::size_t i = 0; i < files.size() && i < count; ++i) {
            expect(files[i].path == paths[i] && files[i].bytes == sizes[i] && files[i].before == sum, "file as written");
            sum += sizes[i];
        }
        expect(files.total() == sum, "total");
        const std::int64_t window = 20'000'000;
        std::size_t seen = 0;
        for (int step = 0; step < 200; ++step) {
            const auto i = random() % count;
            const std::string path = random() % 10 ? paths[i] : game + "unknown";
            files.opened(path, Files::hash(path));
            if (path == paths[i]) seen = std::max<std::size_t>(seen, i);
            const auto j = random() % count;
            const auto turn = files.turn(j, window);
            const auto right = j + 64 < seen ? Files::Turn::skip
                             : j <= seen     ? Files::Turn::take
                             : files[j].before - files[seen].before > window ? Files::Turn::wait : Files::Turn::take;
            expect(turn == right, "turn");
        }
    }
    Files files;
    expect(!files.read("") && !files.read("something else\n1\t/a/b\n") && !files.read(std::string(Files::kHead)), "unusable lists");
    files.opened("/a/b", Files::hash("/a/b"));
    std::printf("read_ahead_test: %llu checks, %llu failures\n", static_cast<unsigned long long>(checks), static_cast<unsigned long long>(failures));
    return failures != 0;
}
