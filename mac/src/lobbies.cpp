#include "features.hpp"
#include "parallel.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <vector>

// Every political lobby has to meet the conditions of its type, which are scripts. The game asks them
// one lobby after the other on the simulation thread, and nearly always all is well. Here the answers
// for the next lobbies are calculated on all threads. When one does fail, scripts run that may change
// anything, so the answers left are forgotten and calculated anew.
namespace v3mac::lobbies {
namespace {

using Validate = void (*)(void* manager);
using Failed = const void* (*)(const void* type, const void* scope);  // the first condition that is not met
Validate native_validate;
Failed native_failed;
void (*end_scope)(void* scope);
void* scope_at;

constexpr std::size_t kLobbies = 0x60, kCount = 0x6c;                          // of the manager
constexpr std::size_t kMembers = 0x2c, kFrom = 0x18, kTo = 0x1c, kType = 0x38;  // of a lobby
constexpr std::size_t kKind = 0x30;                                            // of a type
constexpr std::size_t kSeed = 0x10;                                            // of a scope
constexpr std::ptrdiff_t kFirstSeed = 0x14 - 0xc8;  // from the scope, a local variable of ValidateLobbies, to another one
constexpr std::int32_t kAhead = 128, kPiece = 4;    // lobbies

struct alignas(16) Scope { char bytes[0x180]; };  // the game's has 0x138
// Returns a large object: its address goes in x8, as for any function that returns one.
Scope scope_of(const void* lobby) { return reinterpret_cast<Scope (*)(const void*)>(scope_at)(lobby); }

struct Answer { const void *type, *failed; std::uint32_t seed; };
struct Pass {
    const void* manager;
    std::int32_t at = 0;       // the lobby after the last one asked about
    std::uint32_t asked = 0;   // so many times
    std::size_t next = 0;      // answer
    std::vector<const void*> lobbies;
    std::vector<Answer> answers;
};
thread_local Pass* pass;  // of the thread that goes through the lobbies

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> passes, rounds, used, calculated, failures, strange, checked, mismatched;
Split split;

void add(std::atomic<std::uint64_t>& count, std::uint64_t n = 1) { if (counting()) count.fetch_add(n, std::memory_order_relaxed); }

// Lobbies the game removes without asking the scripts: empty ones, and those about a country that is
// the lobby's own when it should be another one, or the other way round.
bool asks(const void* lobby) {
    if (!read<std::int32_t>(lobby, kMembers)) return false;
    const auto kind = read<std::uint32_t>(read<const void*>(lobby, kType), kKind);
    const bool same = read<std::uint32_t>(lobby, kFrom) == read<std::uint32_t>(lobby, kTo);
    return kind == 0 ? same : kind > 3 || !same;
}

// Every lobby has its own random numbers, so that the order does not matter.
std::uint32_t seed_of(std::uint32_t first, std::uint32_t turn) {
    auto x = (first + turn) * 0xb5297a4du - first + 0x5ea6ba9fu;
    x ^= x >> 8;
    x += 0x68e31da4u;
    x ^= x << 8;
    x *= 0x1b56c4e9u;
    x ^= x >> 8;
    x *= 0x92d68ca2u;
    return (x & 0x7ffffffeu) ^ x >> 8;
}

void calculate(Pass& p, std::uint32_t first) {
    p.lobbies.clear();
    p.next = 0;
    const auto* const list = read<const void* const*>(p.manager, kLobbies);
    const auto count = read<std::int32_t>(p.manager, kCount);
    for (auto i = p.at; i < count && p.lobbies.size() < static_cast<std::size_t>(kAhead); ++i) if (asks(list[i])) p.lobbies.push_back(list[i]);
    const auto n = p.lobbies.size();
    p.answers.assign(n, {});
    const auto turn = p.asked;
    auto* const mine = pass;
    pass = nullptr;  // while it waits, this thread may do other work
    parallel::loop(static_cast<int>((n + kPiece - 1) / kPiece), parallel::Grain::single, [&](int piece) {
        const auto from = static_cast<std::size_t>(piece) * kPiece;
        for (auto i = from; i < std::min(n, from + kPiece); ++i) {
            auto scope = scope_of(p.lobbies[i]);
            const auto seed = seed_of(first, turn + static_cast<std::uint32_t>(i));
            std::memcpy(scope.bytes + kSeed, &seed, sizeof seed);
            const auto* const type = read<const void*>(p.lobbies[i], kType);
            p.answers[i] = {type, native_failed(type, &scope), seed};
            end_scope(&scope);
        }
    });
    pass = mine;
    add(rounds);
    add(calculated, n);
}

const void* on_failed(const void* type, const void* scope) {
    auto* const p = pass;
    if (!p) return native_failed(type, scope);
    if (p->next >= p->answers.size()) calculate(*p, read<std::uint32_t>(scope, static_cast<std::size_t>(kFirstSeed)));
    const void* failed;
    if (p->next < p->answers.size() && p->answers[p->next].type == type && p->answers[p->next].seed == read<std::uint32_t>(scope, kSeed)) {
        failed = p->answers[p->next].failed;
        // Move on to the lobby behind this one.
        const auto* const list = read<const void* const*>(p->manager, kLobbies);
        while (list[p->at] != p->lobbies[p->next]) ++p->at;
        ++p->at, ++p->next, ++p->asked;
        add(used);
        if (shadow) {
            add(checked);
            const auto* const theirs = native_failed(type, scope);
            if (theirs != failed && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("lobbies MISMATCH: %p, native %p", failed, theirs);
        }
    } else {  // not the lobby expected: leave the rest to the game
        add(strange);
        pass = nullptr;
        return native_failed(type, scope);
    }
    if (read<int (*)(const void*)>(read<const void*>(failed, 0), 0x10)(failed)) {
        add(failures);
        p->answers.clear();
    }
    return failed;
}

void ours(void* manager) {
    static std::vector<const void*> lobbies;  // simulation thread only
    static std::vector<Answer> answers;
    Pass own{manager, 0, 0, 0, std::move(lobbies), std::move(answers)};
    own.answers.clear();
    add(passes);
    pass = &own;
    native_validate(manager);
    pass = nullptr;
    lobbies = std::move(own.lobbies);
    answers = std::move(own.answers);
}

void on_validate(void* manager) {
    if (pass || multiplayer()) return native_validate(manager);
    if (Split::on()) return split.run(static_cast<std::uint64_t>(read<std::int32_t>(manager, kCount)), [&] { native_validate(manager); }, [&] { ours(manager); });
    ours(manager);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    static void *validate_at, *failed_at;
    parallel::collect(symbols);
    symbols.push_back({"__ZN22CPoliticalLobbyManager15ValidateLobbiesEv", &validate_at});
    symbols.push_back({"__ZNK19CPoliticalLobbyType25GetFirstFailedRequirementERK15CJominiTopScope", &failed_at});
    symbols.push_back({"__ZNK15CPoliticalLobby10SetupScopeEv", &scope_at});
    symbols.push_back({"__ZN15CJominiTopScopeD1Ev", reinterpret_cast<void**>(&end_scope)});
    hooks.push_back({&validate_at, reinterpret_cast<void*>(on_validate), reinterpret_cast<void**>(&native_validate)});
    hooks.push_back({&failed_at, reinterpret_cast<void*>(on_failed), reinterpret_cast<void**>(&native_failed)});
}

void report() {
    log("lobbies passes=%llu rounds=%llu calculated=%llu used=%llu failed=%llu strange=%llu, checked=%llu mismatched=%llu", passes.load(), rounds.load(), calculated.load(), used.load(), failures.load(), strange.load(), checked.load(), mismatched.load());
    split.report("lobbies");
}

} // namespace v3mac::lobbies
