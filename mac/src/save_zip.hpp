#pragma once
// Raw deflate in independent pieces that join to one stream, as the game does it, see save_zip.cpp.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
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

} // namespace v3mac::save_zip
