// Pieces of random length and content must join to one stream that unpacks to the input, with the
// right checksum and about the size of a stream compressed in one go.
#include "../src/save_zip.hpp"
#include <cstdio>
#include <random>
#include <string>
#include <utility>

using namespace v3mac::save_zip;

int main() {
    std::mt19937 rng(3);
    long checks = 0, failures = 0;
    const auto expect = [&](bool ok, const char* what) {
        ++checks;
        if (!ok && ++failures < 10) std::printf("FAILED: %s\n", what);
    };
    const std::size_t sizes[] = {1, 1000, kPiece - 1, kPiece, kPiece + 1, 3 * kPiece, 3 * kPiece + kWindow, 5 * kPiece - 7, 9 * kPiece + 123457};
    for (const std::size_t size : sizes)
        for (const int kind : {0, 1, 2}) {  // like a save, noise, zeros
            std::vector<std::uint8_t> input(size);
            if (kind == 0) for (std::size_t i = 0; i < size; ++i) input[i] = static_cast<std::uint8_t>(i % 7 ? i / 7 % 40 : rng());
            if (kind == 1) for (auto& b : input) b = static_cast<std::uint8_t>(rng());
            const int level = kind == 1 ? 1 : 5;
            std::vector<Piece> pieces(pieces_of(size));
            std::size_t total = 0, raw = 0;
            uLong crc = 0;
            for (std::size_t i = 0; i < pieces.size(); ++i) {
                expect(pack(input.data(), size, i, level, pieces[i]), "a piece is packed");
                total += pieces[i].size;
                raw += pieces[i].raw;
                crc = crc32_combine(crc, pieces[i].crc, static_cast<z_off_t>(pieces[i].raw));
            }
            expect(raw == size, "the pieces cover the input");
            expect(crc == crc32(0, input.data(), static_cast<uInt>(size)), "checksum");
            expect(verify(input.data(), size, pieces), "unpacks to the input");
            uLongf whole = compressBound(size);
            std::vector<std::uint8_t> other(whole);
            compress2(other.data(), &whole, input.data(), size, level);
            expect(total < whole + whole / 50 + 64 * pieces.size(), "no larger than in one go");
            input[rng() % size] ^= 1;
            expect(!verify(input.data(), size, pieces), "a changed byte is noticed");
            input.push_back(0);
            expect(!verify(input.data(), size + 1, pieces), "a missing byte is noticed");
        }

    // Archives written with a hole where the data of one entry belongs, filled in later.
    struct Entry { std::string name; std::vector<std::uint8_t> data; std::uint32_t raw, crc; };
    const auto archive = [](const std::vector<Entry>& entries, std::size_t missing) {
        std::vector<std::uint8_t> out, directory;
        const auto put = [](std::vector<std::uint8_t>& to, std::uint64_t v, int bytes) {
            for (int i = 0; i < bytes; ++i) to.push_back(static_cast<std::uint8_t>(v >> 8 * i));
        };
        std::size_t hole = 0;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            const bool gap = i == missing;
            const std::size_t local = out.size();
            for (auto* to : {&out, &directory}) {
                put(*to, to == &out ? 0x04034b50 : 0x02014b50, 4);
                if (to == &directory) put(*to, 20, 2);
                put(*to, 20, 2), put(*to, 0, 2), put(*to, 8, 2), put(*to, 0x1234, 2), put(*to, 0x5678, 2);
                put(*to, gap ? 0 : e.crc, 4), put(*to, gap ? 0 : e.data.size(), 4), put(*to, e.raw, 4);
                put(*to, e.name.size(), 2), put(*to, 0, 2);
                if (to == &directory) put(*to, 0, 8), put(*to, 0, 2), put(*to, local, 4);
                to->insert(to->end(), e.name.begin(), e.name.end());
            }
            if (gap) hole = out.size();
            else out.insert(out.end(), e.data.begin(), e.data.end());
        }
        const std::size_t start = out.size();
        out.insert(out.end(), directory.begin(), directory.end());
        put(out, 0x06054b50, 4), put(out, 0, 4), put(out, entries.size(), 2), put(out, entries.size(), 2);
        put(out, directory.size(), 4), put(out, start, 4), put(out, 0, 2);
        return std::pair(out, hole);
    };
    for (int round = 0; round < 3000; ++round) {
        std::vector<Entry> entries(1 + rng() % 4);
        for (auto& e : entries) {
            e.name.assign(1 + rng() % 12, 'n');
            e.data.resize(1 + rng() % 300);
            for (auto& b : e.data) b = static_cast<std::uint8_t>(rng());
            e.raw = rng(), e.crc = rng();
        }
        const std::size_t missing = rng() % entries.size();
        const auto whole = archive(entries, entries.size()).first;
        auto [late, hole] = archive(entries, missing);
        const auto& e = entries[missing];
        auto broken = late;
        late.insert(late.begin() + static_cast<long>(hole), e.data.begin(), e.data.end());
        const auto before = late;
        expect(!fill_in(late.data(), late.size(), hole + 1, static_cast<std::uint32_t>(e.data.size()), e.crc) && late == before, "a wrong place is noticed");
        expect(fill_in(late.data(), late.size(), hole, static_cast<std::uint32_t>(e.data.size()), e.crc), "the place is found");
        expect(late == whole, "same archive as written in one go");
        broken.resize(rng() % broken.size());
        const auto cut = broken;
        expect(!fill_in(broken.data(), broken.size(), hole, 0, e.crc) && broken == cut, "a cut archive is noticed");
    }
    std::printf("save_zip_test: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
