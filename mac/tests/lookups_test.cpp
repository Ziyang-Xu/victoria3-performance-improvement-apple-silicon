// Writes the shorter lookups over copies of the game's old code in this very program, then asks both.
#include "../src/lookups.hpp"
#include "../src/runtime.cpp"
#include <cstdio>
#include <random>

namespace v3mac {
const std::uint8_t kGameUuid[16] = {};
}
using namespace v3mac::lookups;

extern "C" {
extern const Word old_lookup[], old_lookup_kept[], old_size[], old_size_kept[], old_cell[], old_cell_kept[], old_get[], old_get_kept[], old_state[], old_state_kept[];
extern const char* application;
extern int games;
const void* app() { return application; }
const void *table_of_objects, *table_of_pops, *null_object;
int messages, slow_calls;
void message() { ++messages; }
bool pop_valid(const void* pop);
char null_cell[16];
bool good_valid(int index) { return index >= 0 && index < 200; }
}

#define LOOKUP(name) \
    ".globl _" #name "\n.p2align 2\n_" #name ":\n" \
    " stp x20, x19, [sp, #-0x20]!\n stp x29, x30, [sp, #0x10]\n add x29, sp, #0x10\n sub sp, sp, #0x950\n" \
    " adrp x8, ___stack_chk_guard@GOTPAGE\n ldr x8, [x8, ___stack_chk_guard@GOTPAGEOFF]\n ldr x8, [x8]\n stur x8, [x29, #-0x18]\n" \
    " adrp x8, _table_of_objects@PAGE\n ldr x9, [x8, _table_of_objects@PAGEOFF]\n ldr w8, [x0]\n cbz x9, 1f\n" \
    " and x10, x8, #0xffffff\n ldr w11, [x9, #0x2c]\n cmp w10, w11\n b.hs 2f\n ldr x9, [x9, #0x20]\n add x9, x9, x10, lsl #4\n" \
    " ldr x0, [x9, #8]\n cbz x0, 2f\n ldr w9, [x9, #4]\n and w8, w8, #0xff000000\n cmp w9, w8\n b.ne 2f\n b 3f\n" \
    "1: cmn w8, #1\n b.eq 2f\n bl _message\n" \
    "2: adrp x8, _null_object@PAGE\n ldr x0, [x8, _null_object@PAGEOFF]\n" \
    "3: ldur x8, [x29, #-0x18]\n adrp x9, ___stack_chk_guard@GOTPAGE\n ldr x9, [x9, ___stack_chk_guard@GOTPAGEOFF]\n ldr x9, [x9]\n" \
    " cmp x9, x8\n b.ne 4f\n add sp, sp, #0x950\n ldp x29, x30, [sp, #0x10]\n ldp x20, x19, [sp], #0x20\n ret\n4: brk #0\n"
#define REST \
    " adrp x8, _table_of_pops@PAGE\n ldr x20, [x8, _table_of_pops@PAGEOFF]\n and x8, x19, #0xffffff\n ldr x9, [x20, #8]\n cmp x9, x8\n" \
    " b.ls 1f\n ldr x9, [x20]\n lsr x8, x8, #3\n and x8, x8, #0x1ffff8\n ldr x8, [x9, x8]\n lsr x8, x8, x19\n tbnz w8, #0, 2f\n" \
    "1: adrp x0, _null_cell@PAGE\n add x0, x0, _null_cell@PAGEOFF\n adrp x5, _null_cell@PAGE\n add x5, x5, _null_cell@PAGEOFF\n" \
    " mov x1, #0\n mov w2, #0\n mov w3, #1\n mov w4, #0\n bl _message\n" \
    "2: ubfx x8, x19, #10, #14\n and x9, x19, #0x3ff\n"
#define SIZE(name) \
    ".globl _" #name "\n.p2align 2\n_" #name ":\n" \
    " stp x20, x19, [sp, #-0x20]!\n stp x29, x30, [sp, #0x10]\n add x29, sp, #0x10\n mov x19, x0\n ldr x8, [x0]\n ldr x8, [x8, #0x10]\n blr x8\n cbz w0, 3f\n" \
    " ldr w19, [x19, #8]\n" REST " ldr x10, [x20, #0xd8]\n ldr x8, [x10, x8, lsl #3]\n add x0, x8, x9, lsl #4\n b 4f\n" \
    "3: adrp x0, _null_cell@PAGE\n add x0, x0, _null_cell@PAGEOFF\n4: ldp x29, x30, [sp, #0x10]\n ldp x20, x19, [sp], #0x20\n ret\n"
#define CELL(name) \
    ".globl _" #name "\n.p2align 2\n_" #name ":\n" \
    " stp x20, x19, [sp, #-0x20]!\n stp x29, x30, [sp, #0x10]\n add x29, sp, #0x10\n ldr w19, [x0, #8]\n" REST \
    " ldr x10, [x20, #0x108]\n ldr x8, [x10, x8, lsl #3]\n add x0, x8, x9, lsl #4\n ldp x29, x30, [sp, #0x10]\n ldp x20, x19, [sp], #0x20\n ret\n"
#define GET(name) \
    ".globl _" #name "\n.p2align 2\n_" #name ":\n" \
    " stp x20, x19, [sp, #-0x20]!\n stp x29, x30, [sp, #0x10]\n add x29, sp, #0x10\n mov x19, x0\n ldr w20, [x1, #8]\n mov x0, x20\n bl _good_valid\n cbz w0, 1f\n" \
    " sxtw x8, w20\n lsr x9, x8, #6\n add x9, x19, x9, lsl #3\n ldr x9, [x9, #0x20]\n lsr x9, x9, x8\n tbz w9, #0, 1f\n ldr x9, [x19, #8]\n" \
    " ldr x0, [x9, x8, lsl #3]\n b 2f\n1: mov x0, #0\n2: ldp x29, x30, [sp, #0x10]\n ldp x20, x19, [sp], #0x20\n ret\n"
#define STATE(name) \
    ".globl _" #name "\n.p2align 2\n_" #name ":\n" \
    " stp x29, x30, [sp, #-0x10]!\n mov x29, sp\n adrp x8, _games@PAGE\n ldr w8, [x8, _games@PAGEOFF]\n cbnz w8, 1f\n" \
    " adrp x0, _null_cell@PAGE\n add x0, x0, _null_cell@PAGEOFF\n adrp x5, _null_cell@PAGE\n add x5, x5, _null_cell@PAGEOFF\n" \
    " mov x1, #0\n mov w2, #0\n mov w3, #1\n mov w4, #0\n bl _message\n" \
    "1: bl _app\n ldr x0, [x0, #0x5a0]\n ldp x29, x30, [sp], #0x10\n ret\n"
asm(GET(old_get) GET(old_get_kept) STATE(old_state) STATE(old_state_kept));
const char* application;
int games = 0;
asm(".text\n.globl _pop_valid\n.p2align 2\n_pop_valid:\n ldr w8, [x0, #8]\n cmn w8, #1\n cset w0, ne\n ret\n"
    LOOKUP(old_lookup) LOOKUP(old_lookup_kept) SIZE(old_size) SIZE(old_size_kept) CELL(old_cell) CELL(old_cell_kept));

namespace {
long failures = 0, checks = 0;
void check(bool good, const char* what, int line) {
    ++checks;
    if (!good && failures++ < 10) std::printf("lookups_test:%d: %s\n", line, what);
}
#define CHECK(x) check(x, #x, __LINE__)

using Find = const void* (*)(const void*);
template<class T> Find as_call(const T* code) { return reinterpret_cast<Find>(reinterpret_cast<std::uintptr_t>(code)); }
const void* slow(const void* pop) { return ++slow_calls, as_call(old_size_kept)(pop); }
const void* slow_cell(const void* pop) { return ++slow_calls, as_call(old_cell_kept)(pop); }
bool never(const void*) { return false; }

struct Entry { std::uint32_t unused, turn; const void* object; };
struct Objects { char other[0x20]; const Entry* entries; std::int32_t capacity, count; };
struct Pop { const void* const* methods; std::uint32_t number, more; };
struct Pops { const std::uint64_t* bits; std::uint64_t count; char other[0xd8 - 16]; char* const* sizes; char between[0x108 - 0xe0]; char* const* cells; };
}

int main() {
    const auto place = [](const Word* code) { return reinterpret_cast<std::uintptr_t>(code); };
    const auto find = shorter_lookup(old_lookup, place(old_lookup));
    const auto size = shorter_size(old_size, place(old_size), reinterpret_cast<std::uintptr_t>(&pop_valid), reinterpret_cast<const void*>(slow));
    const auto cell = shorter_acceptance(old_cell, place(old_cell), reinterpret_cast<const void*>(slow_cell));
    CHECK(find && size && cell);
    if (failures) return 1;
    CHECK(find->table == reinterpret_cast<std::uintptr_t>(&table_of_objects) && find->null == reinterpret_cast<std::uintptr_t>(&null_object));
    CHECK(size->storage == reinterpret_cast<std::uintptr_t>(&table_of_pops) && size->null == reinterpret_cast<std::uintptr_t>(null_cell) && cell->storage == size->storage);

    // Any other word anywhere and the code is left alone.
    for (std::size_t i = 0; i < 25; ++i)
        for (const Word flip : {1u, 1u << 16, 1u << 31}) {
            std::vector<Word> other(old_lookup, old_lookup + 100);
            other[i] ^= flip;
            const auto changed = shorter_lookup(other.data(), place(old_lookup));
            CHECK(!changed || ((i == 4 || i == 5 || i == 8 || i == 9) && (changed->table != find->table || changed->words != find->words)));
        }
    for (std::size_t i = 0; i < 41; ++i) {
        std::vector<Word> other(old_size, old_size + 41);
        other[i] ^= 1;
        CHECK(!shorter_size(other.data(), place(old_size), 0x1000, nullptr) || (i >= 21 && i <= 24) || i == 29);  // of the message
    }

    v3mac::overwrite(old_lookup, find->words.data(), find->words.size());
    v3mac::overwrite(old_size, size->words.data(), size->words.size());
    v3mac::overwrite(old_cell, cell->words.data(), cell->words.size());
    CHECK(v3mac::install(nullptr, 0));
    CHECK(!std::memcmp(old_lookup, find->words.data(), 100) && std::memcmp(old_lookup_kept, find->words.data(), 100));

    std::mt19937 random(7);
    static int objects[3000], nothing;
    null_object = &nothing;
    std::vector<Entry> entries(3000);
    for (std::size_t i = 0; i < entries.size(); ++i) entries[i] = {static_cast<std::uint32_t>(random()), (random() % 256) << 24, random() % 5 ? &objects[i] : nullptr};
    const Objects table{{}, entries.data(), 4000, 3000};
    for (const bool there : {false, true}) {
        table_of_objects = there ? &table : nullptr;
        for (int turn = 0; turn < 200000; ++turn) {
            const auto i = random() % 3300;
            const auto near = i < 3000 && random() % 4 ? entries[i].turn : (random() % 256) << 24;
            const std::uint32_t number = random() % 50 ? i | near : random() % 2 ? ~0u : static_cast<std::uint32_t>(random());
            const int before = messages;
            const void* ours = as_call(old_lookup)(&number);
            const int said = messages - before;
            const void* right = as_call(old_lookup_kept)(&number);
            CHECK(ours == right && said == messages - before - said);
        }
    }
    CHECK(messages > 1000);

    constexpr std::size_t kPops = 70000;
    std::vector<std::uint64_t> bits(kPops / 64 + 1);
    for (auto& word : bits) word = static_cast<std::uint64_t>(random()) << 32 | random() | random();
    std::vector<std::vector<char>> chunks(2 * (kPops / 1024 + 200), std::vector<char>(16));  // only addresses are asked for
    std::vector<char*> sizes, cells;
    for (std::size_t i = 0; i < chunks.size(); i += 2) sizes.push_back(chunks[i].data()), cells.push_back(chunks[i + 1].data());
    Pops pops{};
    pops.bits = bits.data(), pops.count = kPops, pops.sizes = sizes.data(), pops.cells = cells.data();
    table_of_pops = &pops;
    const void* const methods[] = {nullptr, nullptr, reinterpret_cast<const void*>(&pop_valid)};
    const void* const others[] = {nullptr, nullptr, reinterpret_cast<const void*>(&never)};
    for (int turn = 0; turn < 300000; ++turn) {
        const auto number = random() % 40 ? static_cast<std::uint32_t>(random() % (kPops + 2000)) | (random() % 256) << 24 : ~0u;
        const Pop pop{random() % 30 ? methods : others, number, 0};
        const auto both = [&](const Word* changed, const Word* kept) {
            const int before = messages;
            const void* ours = as_call(changed)(&pop);
            const int said = messages - before;
            const void* right = as_call(kept)(&pop);
            CHECK(ours == right && said == messages - before - said);
        };
        both(old_size, old_size_kept);
        if (number != ~0u) both(old_cell, old_cell_kept);
    }
    CHECK(slow_calls > 1000);

    struct Pool { void* unused; const std::int64_t* amounts; char other[16]; std::uint64_t bits[4]; };
    struct Good { char other[8]; std::int32_t index; };
    using Get = std::int64_t (*)(const void*, const void*);
    const auto get = shorter_get(old_get, reinterpret_cast<const void*>(old_get_kept));
    CHECK(get && !shorter_get(old_get + 1, nullptr));
    v3mac::overwrite(old_get, get->data(), get->size());
    CHECK(v3mac::install(nullptr, 0));
    std::vector<std::int64_t> amounts(256);
    for (auto& amount : amounts) amount = static_cast<std::int64_t>(random()) - (1 << 30);
    for (int turn = 0; turn < 100000; ++turn) {
        const Pool pool{nullptr, amounts.data(), {}, {random(), static_cast<std::uint64_t>(random()) << 32, random(), ~0ull}};
        const Good good{{}, static_cast<std::int32_t>(random() % 260) - 5};
        CHECK(reinterpret_cast<Get>(reinterpret_cast<std::uintptr_t>(old_get))(&pool, &good) == reinterpret_cast<Get>(reinterpret_cast<std::uintptr_t>(old_get_kept))(&pool, &good));
    }

    std::vector<char> program(0x600);
    const void* const game = &pops;
    std::memcpy(&program[0x5a0], &game, 8);
    application = program.data();
    using State = const void* (*)();
    const auto state = shorter_state(old_state, place(old_state), reinterpret_cast<std::uintptr_t>(&application), reinterpret_cast<const void*>(old_state_kept));
    CHECK(state && state->games == reinterpret_cast<std::uintptr_t>(&games) && state->words.size() <= 18);
    v3mac::overwrite(old_state, state->words.data(), state->words.size());
    CHECK(v3mac::install(nullptr, 0));
    for (games = 0; games < 3; ++games) {
        const int before = messages;
        CHECK(reinterpret_cast<State>(place(old_state))() == game && messages - before == (games == 0));
    }
    std::printf("lookups_test: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
