// Pieces of random length and content must join to one stream that unpacks to the input, with the
// right checksum and about the size of a stream compressed in one go.
#include "../src/save_zip.hpp"
#include <cstdio>
#include <random>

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
    std::printf("save_zip_test: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
