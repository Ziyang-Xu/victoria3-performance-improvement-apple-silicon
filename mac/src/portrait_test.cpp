#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include <cstdlib>

// Opt-in, for tests only: V3PERF_TEST_PORTRAIT=TICK:CHARACTER[,CHARACTER...]. When the interface first
// shows a portrait it sends a command that writes the character's looks to the save. The game brings
// prices and budgets up to date after any command from the player's side, so from then on the economy
// can differ slightly from a run without it, with or without this library. This sends the same
// commands after fixed ticks, one character per tick, to make such runs comparable byte by byte.
namespace v3mac::portrait_test {
namespace {

using Post = void (*)(void* idler);
using Construct = void* (*)(void* command, std::uint32_t character);
struct Owned {  // the game's scoped pointer: returned and passed by address
    void* pointer;
    Owned(const Owned&);
    ~Owned() {}
};
using Send = void (*)(Owned command, int flags, const char* label);
constexpr std::size_t kPosted = 0xd8, kClone = 9;  // hour of the last tick posted; slot in the vtable

void *post_at, *construct_at, *send_at;
Post native;
std::vector<std::uint32_t> characters;
int first = 0;

void on_post(void* idler) {
    static int posted = 0;  // main thread only
    const auto before = read<std::int32_t>(idler, kPosted);
    native(idler);
    if (read<std::int32_t>(idler, kPosted) == before) return;
    const auto at = static_cast<std::size_t>(++posted - first);
    if (posted < first || at >= characters.size()) return;
    alignas(16) char command[0x28];
    reinterpret_cast<Construct>(construct_at)(command, characters[at]);
    const auto clone = (*reinterpret_cast<Owned (***)(void*)>(command))[kClone];
    reinterpret_cast<Send>(send_at)(clone(command), 7, nullptr);
    log("portrait_test sent for %u after tick %d", characters[at], posted);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    char* end = nullptr;
    first = static_cast<int>(std::strtol(std::getenv("V3PERF_TEST_PORTRAIT"), &end, 10));
    while (*end) characters.push_back(static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 10)));
    symbols.push_back({"__ZN17CIngameIdlerLogic27PostPartialDailyTickCommandEv", &post_at});
    symbols.push_back({"__ZN19CGenerateDnaCommandC1E7TPdxRefI10CCharacterE", &construct_at});
    symbols.push_back({"__ZN13NGameCommands4PostE17CPdxScopedPtrImplI18CJominiCommandBaseLb0EE14CSimpleBitMaskI30EJominiSessionPostCommandFlagsEPKc", &send_at});
    hooks.push_back({&post_at, reinterpret_cast<void*>(on_post), reinterpret_cast<void**>(&native)});
}
void report() {}

} // namespace v3mac::portrait_test
