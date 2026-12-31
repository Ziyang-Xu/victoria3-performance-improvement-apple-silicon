#pragma once
// Raw deflate in independent pieces that join to one stream, as the game does it, see save_zip.cpp.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include <zlib.h>

namespace v3mac::save_zip {

constexpr std::size_t kPiece = 1 << 20, kWindow = 1 << 15;  // the game's sizes

struct Free { void operator()(std::uint8_t* p) const { std::free(p); } };
struct Piece {
    std::unique_ptr<std::uint8_t, Free> data;
    std::size_t size = 0, raw = 0;
    std::uint32_t crc = 0;
};

inline std::size_t pieces_of(std::size_t size) { return std::max<std::size_t>(1, (size + kPiece - 1) / kPiece); }

// Compresses piece `index` of the input. All but the last end on a byte boundary; each may refer
// back to the 32 KB before it.
inline bool pack(const std::uint8_t* input, std::size_t size, std::size_t index, int level, Piece& out) {
    const std::size_t begin = index * kPiece;
    const bool last = index + 1 == pieces_of(size);
    out.raw = std::min(kPiece, size - begin);
    z_stream z{};
    if (deflateInit2(&z, level, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    bool ok = !index || deflateSetDictionary(&z, input + begin - kWindow, kWindow) == Z_OK;
    const std::size_t room = deflateBound(&z, out.raw) + 64;
    out.data.reset(static_cast<std::uint8_t*>(std::malloc(room)));
    if ((ok = ok && out.data)) {
        z.next_in = const_cast<std::uint8_t*>(input + begin);
        z.avail_in = static_cast<uInt>(out.raw);
        z.next_out = out.data.get();
        z.avail_out = static_cast<uInt>(room);
        const int status = deflate(&z, last ? Z_FINISH : Z_SYNC_FLUSH);
        ok = status == (last ? Z_STREAM_END : Z_OK) && !z.avail_in && z.avail_out;
        out.size = z.total_out;
        out.crc = static_cast<std::uint32_t>(crc32(0, input + begin, static_cast<uInt>(out.raw)));
        if (ok)  // give the unused part back
            if (void* smaller = std::realloc(out.data.get(), out.size)) {
                static_cast<void>(out.data.release());
                out.data.reset(static_cast<std::uint8_t*>(smaller));
            }
    }
    deflateEnd(&z);
    return ok;
}

// Unpacks the joined pieces and compares them with the input.
inline bool verify(const std::uint8_t* input, std::size_t size, const std::vector<Piece>& pieces) {
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK) return false;
    std::vector<std::uint8_t> block(1 << 18);
    std::size_t at = 0;
    int status = Z_OK;
    bool ok = true;
    for (const auto& piece : pieces) {
        z.next_in = piece.data.get();
        z.avail_in = static_cast<uInt>(piece.size);
        do {
            z.next_out = block.data();
            z.avail_out = static_cast<uInt>(block.size());
            status = inflate(&z, Z_NO_FLUSH);
            const std::size_t got = block.size() - z.avail_out;
            ok = ok && (status == Z_OK || status == Z_STREAM_END || status == Z_BUF_ERROR) && at + got <= size &&
                 std::equal(block.data(), block.data() + got, input + at);
            at += got;
        } while (ok && status != Z_STREAM_END && !z.avail_out);
    }
    inflateEnd(&z);
    return ok && at == size && status == Z_STREAM_END;
}

// Puts the size and checksum of an entry into an archive that was written while its data was still
// missing. `hole` is where that data starts; it has since been inserted, so everything behind it lies
// `size` bytes further than the archive says. False: this is not such an archive, nothing is changed.
inline bool fill_in(std::uint8_t* archive, std::size_t length, std::size_t hole, std::uint32_t size, std::uint32_t crc) {
    const auto word = [&](std::size_t at) { std::uint32_t v; std::memcpy(&v, archive + at, 4); return v; };
    const auto half = [&](std::size_t at) { std::uint16_t v; std::memcpy(&v, archive + at, 2); return std::size_t{v}; };
    const auto put = [&](std::size_t at, std::uint32_t v) { std::memcpy(archive + at, &v, 4); };
    constexpr std::size_t kLocal = 30, kEntry = 46, kEnd = 22;
    if (length < kEnd + kLocal || length > INT32_MAX || word(length - kEnd) != 0x06054b50) return false;
    const std::size_t end = length - kEnd, count = half(end + 10);
    const std::size_t directory = std::size_t{word(end + 16)} + size;
    std::size_t mine = 0;  // the entry whose data belongs into the hole
    for (const bool change : {false, true}) {
        std::size_t at = directory;
        for (std::size_t i = 0; i < count; ++i) {
            if (at + kEntry > end || word(at) != 0x02014b50) return false;
            const std::size_t local = word(at + 42);
            if (change) {
                if (at == mine) {
                    put(at + 16, crc), put(at + 20, size);
                    put(local + 14, crc), put(local + 18, size);
                } else if (local >= hole) {
                    put(at + 42, static_cast<std::uint32_t>(local + size));
                }
            } else if (local < hole) {
                if (local + kLocal > hole || word(local) != 0x04034b50) return false;
                if (local + kLocal + half(local + 26) + half(local + 28) == hole) {
                    if (mine || word(at + 20) || word(local + 18)) return false;
                    mine = at;
                }
            }
            at += kEntry + half(at + 28) + half(at + 30) + half(at + 32);
        }
        if (at != end || !mine) return false;
    }
    put(end + 16, static_cast<std::uint32_t>(directory));
    return true;
}

} // namespace v3mac::save_zip
