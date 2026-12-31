#pragma once
// Shorter code for the game's smallest and most called functions, written over the start of the old one.
// See lookups.cpp. Everything here works on plain words, so that it can be tested outside the game.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace v3mac::lookups {

using Word = std::uint32_t;

// Instructions that name a place relative to themselves.
constexpr std::int64_t extend(Word value, unsigned bits) { return static_cast<std::int64_t>(static_cast<std::uint64_t>(value) << (64 - bits)) >> (64 - bits); }
constexpr bool is_adrp(Word w) { return (w & 0x9f000000) == 0x90000000; }
constexpr std::uintptr_t page_of(Word adrp, std::uintptr_t at) {
    return (at & ~std::uintptr_t{0xfff}) + static_cast<std::uintptr_t>(extend((adrp >> 5 & 0x7ffff) << 2 | (adrp >> 29 & 3), 21) * 4096);
}
constexpr Word adrp(unsigned to, std::uintptr_t page, std::uintptr_t at) {
    const auto pages = static_cast<Word>(static_cast<std::int64_t>(page - (at & ~std::uintptr_t{0xfff})) >> 12);
    return 0x90000000 | (pages & 3) << 29 | (pages >> 2 & 0x7ffff) << 5 | to;
}
constexpr std::uintptr_t offset_of(Word load) { return (load >> 10 & 0xfff) * 8; }  // of ldr x, [x, #n]
constexpr std::int64_t skip_of(Word w) { return (w & 0x7c000000) == 0x14000000 ? extend(w & 0x3ffffff, 26) : extend(w >> 5 & 0x7ffff, 19); }  // in words

// TPdxRef<T>::Lookup: the object of a number, or the null object. All 71 of them are the same but for
// the places they name. The old code makes room for a message and guards the stack before it has
// looked at anything.
//   25: message about a missing table, null: the null object, then the way out
struct Lookup {
    std::uintptr_t table, null;        // addresses of the pointers to them
    std::array<Word, 25> words;        // to be written over the first ones
};

inline std::optional<Lookup> shorter_lookup(const Word* old, std::uintptr_t at) {
    constexpr Word kOld[25] = {
        0xa9be4ff4, 0xa9017bfd, 0x910043fd, 0xd12543ff, 0, 0, 0xf9400108, 0xf81e83a8, 0, 0, 0xb9400008, 0, 0x92405d0a,
        0xb9402d2b, 0x6b0b015f, 0, 0xf9401129, 0x8b0a1129, 0xf9400520, 0, 0xb9400529, 0x12081d08, 0x6b08013f, 0, 0};
    for (std::size_t i = 0; i < 25; ++i)
        if (kOld[i] && old[i] != kOld[i]) return {};
    const auto load = [](Word w, unsigned to, unsigned from) { return (w & 0xffc003ff) == (0xf9400000 | from << 5 | to); };
    if (!is_adrp(old[4]) || (old[4] & 31) != 8 || !load(old[5], 8, 8) || !is_adrp(old[8]) || (old[8] & 31) != 8 || !load(old[9], 9, 8)) return {};
    if ((old[11] & 0xff00001f) != 0xb4000009 || (old[15] & 0xff00001f) != 0x54000002 || (old[19] & 0xff00001f) != 0xb4000000 || (old[23] & 0xff00001f) != 0x54000001 || old[24] >> 26 != 5) return {};
    const auto null = 15 + skip_of(old[15]);
    if (11 + skip_of(old[11]) != 25 || 19 + skip_of(old[19]) != null || 23 + skip_of(old[23]) != null || 24 + skip_of(old[24]) != null + 2 || null <= 25 || null > 90) return {};
    const auto* const end = old + null;
    if (!is_adrp(end[0]) || (end[0] & 31) != 8 || !load(end[1], 0, 8) || end[2] != 0xf85e83a8) return {};
    const auto place = [&](std::size_t i) { return at + i * 4; };
    const auto table = page_of(old[8], place(8)), guard = page_of(old[4], place(4));
    const auto slow = [](unsigned from) { return (16 - from) << 5; };
    return Lookup{table + offset_of(old[9]), page_of(end[0], place(static_cast<std::size_t>(null))) + offset_of(end[1]), {
        adrp(8, table, place(0)),
        old[9],                                 // ldr x9, [x8, table]
        old[10],                                // ldr w8, [x0]
        0xb4000009 | slow(3),                   // cbz x9
        old[12],                                // and x10, x8, #0xffffff
        old[13],                                // ldr w11, [x9, #0x2c]
        old[14],                                // cmp w10, w11
        0x54000002 | slow(7),                   // b.hs
        0xf940112b,                             // ldr x11, [x9, #0x20]
        0x8b0a116a,                             // add x10, x11, x10, lsl #4
        0xa940014a,                             // ldp x10, x0, [x10]
        0x12081d0c,                             // and w12, w8, #0xff000000
        0xeb4a819f,                             // cmp x12, x10, lsr #32
        0x54000001 | slow(13),                  // b.ne
        0xb4000000 | slow(14),                  // cbz x0
        0xd65f03c0,                             // ret
        old[0], old[1], old[2], old[3],         // slow: what the old code did first
        adrp(10, guard, place(20)),
        (old[5] & ~Word{0x3ff}) | 10 << 5 | 10, // ldr x10, [x10, guard]
        0xf940014a,                             // ldr x10, [x10]
        0xf81e83aa,                             // stur x10, [x29, #-0x18]
        0xb5000009 | static_cast<Word>(null - 24) << 5,  // cbnz x9, null; else go on with the message
    }};
}

// CPop::LookupSizeData and CPop::LookupAcceptanceData: the pop's cell in one column of the table of pops.
// The new code ends with a jump to `slow` for the null pop, and for one that is not in the table.
inline std::vector<Word> with_jump(std::vector<Word> words, const void* to) {
    const auto address = reinterpret_cast<std::uintptr_t>(to);
    words.insert(words.end(), {0x58000050, 0xd61f0200, static_cast<Word>(address), static_cast<Word>(address >> 32)});  // ldr x16, #8; br x16
    return words;
}

struct Column {
    std::uintptr_t storage;  // address of the pointer to the table
    std::uintptr_t null;     // the cell of the null pop; 0: it is not asked for
    std::vector<Word> words;
};

// The part both have in common: x11 is the number of the pop. `i` words come before it.
inline std::vector<Word> find_cell(std::uintptr_t storage, Word column, std::uintptr_t at, std::size_t i) {
    const auto slow = [](unsigned from) { return (17 - from) << 5; };
    return {
        adrp(10, storage & ~std::uintptr_t{0xfff}, at + i * 4),
        0xf940014a | static_cast<Word>((storage & 0xfff) / 8) << 10,  // ldr x10, [x10, storage]
        0x92405d68,                     // and x8, x11, #0xffffff
        0xa9403149,                     // ldp x9, x12, [x10]: a bit for each pop, and how many
        0xeb08019f,                     // cmp x12, x8
        0x54000009 | slow(5),           // b.ls
        0xd343fd08,                     // lsr x8, x8, #3
        0x927d4508,                     // and x8, x8, #0x1ffff8
        0xf8686928,                     // ldr x8, [x9, x8]
        0x9acb2508,                     // lsr x8, x8, x11
        0x36000008 | slow(10),          // tbz w8, #0
        0xd34a5d68,                     // ubfx x8, x11, #10, #14
        0x92402569,                     // and x9, x11, #0x3ff
        0xf940014a | (column & 0x3ffc00), // ldr x10, [x10, column]
        0xf8687948,                     // ldr x8, [x10, x8, lsl #3]
        0x8b091100,                     // add x0, x8, x9, lsl #4
        0xd65f03c0,                     // ret
    };
}

// `valid`: what the null pop answers with no and all others with yes, TPdxReferenceObject<CPop>::IsValid.
inline std::optional<Column> shorter_size(const Word* old, std::uintptr_t at, std::uintptr_t valid, const void* slow) {
    constexpr Word kOld[41] = {
        0xa9be4ff4, 0xa9017bfd, 0x910043fd, 0xaa0003f3, 0xf9400008, 0xf9400908, 0xd63f0100, 0x340003a0, 0xb9400a73, 0, 0, 0x92405e68, 0xf9400689, 0xeb08013f,
        0x540000e9, 0xf9400289, 0xd343fd08, 0x927d4508, 0xf8686928, 0x9ad32508, 0x37000148, 0, 0, 0, 0, 0xd2800001, 0x52800002, 0x52800023, 0x52800004,
        0, 0xd34a5e68, 0x92402669, 0, 0xf8687948, 0x8b091100, 0x14000003, 0, 0, 0xa9417bfd, 0xa8c24ff4, 0xd65f03c0};
    for (std::size_t i = 0; i < 41; ++i)
        if (kOld[i] && old[i] != kOld[i]) return {};
    if (!is_adrp(old[9]) || (old[9] & 31) != 8 || (old[10] & 0xffc003ff) != 0xf9400114 || (old[32] & 0xffc003ff) != 0xf940028a || !is_adrp(old[36]) || (old[36] & 31) || (old[37] & 0xffc003ff) != 0x91000000) return {};
    Column c{page_of(old[9], at + 36) + offset_of(old[10]), page_of(old[36], at + 144) + (old[37] >> 10 & 0xfff), {}};
    const auto to_slow = [](unsigned from) { return (26 - from) << 5; };
    c.words = {
        0xf9400008,                                                      // ldr x8, [x0]
        0xf9400908,                                                      // ldr x8, [x8, #0x10]
        adrp(9, valid & ~std::uintptr_t{0xfff}, at + 8),
        0x91000129 | static_cast<Word>(valid & 0xfff) << 10,             // add x9, x9, valid
        0xeb09011f,                                                      // cmp x8, x9
        0x54000001 | to_slow(5),                                         // b.ne
        0xb940080b,                                                      // ldr w11, [x0, #8]
        0x3100057f,                                                      // cmn w11, #1
        0x54000000 | to_slow(8),                                         // b.eq
    };
    const auto rest = find_cell(c.storage, old[32], at, c.words.size());
    c.words.insert(c.words.end(), rest.begin(), rest.end());
    c.words = with_jump(std::move(c.words), slow);
    return c.words.size() <= 41 ? std::optional{std::move(c)} : std::nullopt;
}

inline std::optional<Column> shorter_acceptance(const Word* old, std::uintptr_t at, const void* slow) {
    constexpr Word kOld[33] = {
        0xa9be4ff4, 0xa9017bfd, 0x910043fd, 0xb9400813, 0, 0, 0x92405e68, 0xf9400689, 0xeb08013f, 0x540000e9, 0xf9400289, 0xd343fd08, 0x927d4508, 0xf8686928,
        0x9ad32508, 0x37000148, 0, 0, 0, 0, 0xd2800001, 0x52800002, 0x52800023, 0x52800004, 0, 0xd34a5e68, 0x92402669, 0, 0xf8687948,
        0x8b091100, 0xa9417bfd, 0xa8c24ff4, 0xd65f03c0};
    for (std::size_t i = 0; i < 33; ++i)
        if (kOld[i] && old[i] != kOld[i]) return {};
    if (!is_adrp(old[4]) || (old[4] & 31) != 8 || (old[5] & 0xffc003ff) != 0xf9400114 || (old[27] & 0xffc003ff) != 0xf940028a) return {};
    Column c{page_of(old[4], at + 16) + offset_of(old[5]), 0, {0xb940080b}};  // ldr w11, [x0, #8]
    const auto rest = find_cell(c.storage, old[27], at, 1);
    c.words.insert(c.words.end(), rest.begin(), rest.end());
    c.words = with_jump(std::move(c.words), slow);
    return c.words.size() <= 33 ? std::optional{std::move(c)} : std::nullopt;
}

// CGoodsPool::Get: a pool has a bit for each good it holds, and only those the game knows are ever set.
// `slow` answers for numbers beyond the first two words of bits, and for the null good.
inline std::optional<std::vector<Word>> shorter_get(const Word* old, const void* slow) {
    constexpr Word kOld[21] = {
        0xa9be4ff4, 0xa9017bfd, 0x910043fd, 0xaa0003f3, 0xb9400834, 0xaa1403e0, 0, 0x34000140, 0x93407e88, 0xd346fd09, 0x8b090e69,
        0xf9401129, 0x9ac82529, 0x36000089, 0xf9400669, 0xf8687920, 0x14000002, 0xd2800000, 0xa9417bfd, 0xa8c24ff4, 0xd65f03c0};
    for (std::size_t i = 0; i < 21; ++i)
        if (kOld[i] ? old[i] != kOld[i] : old[i] >> 26 != 0x25) return {};
    return with_jump({
        0xb9400828,  // ldr w8, [x1, #8]
        0x7102011f,  // cmp w8, #128
        0x54000162,  // b.hs slow
        0x53067d09,  // lsr w9, w8, #6
        0x8b090c09,  // add x9, x0, x9, lsl #3
        0xf9401129,  // ldr x9, [x9, #0x20]
        0x9ac82529,  // lsr x9, x9, x8
        0x36000089,  // tbz w9, #0, none
        0xf9400409,  // ldr x9, [x0, #8]
        0xf8687920,  // ldr x0, [x9, x8, lsl #3]
        0xd65f03c0,  // ret
        0xd2800000,  // none: mov x0, #0
        0xd65f03c0,  // ret
    }, slow);
}

// LogicGetCurrentGameState: three functions call each other to read the pointer to the application.
// `slow` answers, with a message, while there is no game.
struct State {
    std::uintptr_t games;  // address of the number of games there are
    std::vector<Word> words;
};
inline std::optional<State> shorter_state(const Word* old, std::uintptr_t at, std::uintptr_t application, const void* slow) {
    constexpr Word kOld[18] = {0xa9bf7bfd, 0x910003fd, 0, 0, 0x35000148, 0, 0, 0, 0, 0xd2800001, 0x52800002, 0x52800023, 0x52800004, 0, 0, 0xf942d000, 0xa8c17bfd, 0xd65f03c0};
    for (std::size_t i = 0; i < 18; ++i)
        if (kOld[i] && old[i] != kOld[i]) return {};
    if (!is_adrp(old[2]) || (old[2] & 31) != 8 || (old[3] & 0xffc003ff) != 0xb9400108 || old[13] >> 26 != 0x25 || old[14] >> 26 != 0x25) return {};
    const auto page = page_of(old[2], at + 8);
    return State{page + offset_of(old[3]) / 2, with_jump({
        adrp(8, page, at),
        old[3],                  // ldr w8, [x8, games]
        0x34000008 | 5u << 5,    // cbz w8, slow
        adrp(8, application & ~std::uintptr_t{0xfff}, at + 12),
        0xf9400100 | static_cast<Word>((application & 0xfff) / 8) << 10,  // ldr x0, [x8, application]
        old[15],                 // ldr x0, [x0, #0x5a0]
        0xd65f03c0,              // ret
    }, slow)};
}

} // namespace v3mac::lookups
