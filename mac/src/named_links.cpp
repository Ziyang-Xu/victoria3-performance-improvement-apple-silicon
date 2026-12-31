#include "named_links.hpp"
#include "db_access.hpp"
#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <cstdlib>
#include <cstring>
#include <iterator>

// Each time a script says law_type:law_serfdom, the game gets the text for the number of the name,
// hashes it and looks it up in the database of laws. The same for the name of a modifier, for the tag
// of a country, and for the parameters of a scripted trigger. What it finds is always the same.
// script_checks, which follows the links, asks here first.
namespace v3mac::named_links {
namespace {

#define OBJECT_LINK(database) "__ZNK12_GLOBAL__N_119CDatabaseObjectLinkI" database "E8GetScopeERN19CJominiLinkBehavior16CGetScopeContextE"
constexpr const char* kFixed[] = {  // their answer only depends on a database
    OBJECT_LINK("14CGoodsDatabase"), OBJECT_LINK("16CLawTypeDatabase"), OBJECT_LINK("16CPopTypeDatabase"), OBJECT_LINK("17CIdeologyDataBase"),
    OBJECT_LINK("17CReligionDataBase"), OBJECT_LINK("17CShipTypeDatabase"), OBJECT_LINK("18CShipGroupDatabase"), OBJECT_LINK("20CCompanyTypeDatabase"),
    OBJECT_LINK("22CAmendmentTypeDatabase"), OBJECT_LINK("22CBuildingGroupDatabase"), OBJECT_LINK("23CCombatUnitTypeDatabase"),
    OBJECT_LINK("23CDiplomaticPlayDatabase"), OBJECT_LINK("25CStraitDefinitionDatabase"), OBJECT_LINK("25CStrategicRegionsDatabase"),
    OBJECT_LINK("26CCountryDefinitionDatabase"), OBJECT_LINK("26CInterestGroupTypeDatabase"), OBJECT_LINK("26CPowerBlocIdentityDatabase"),
    OBJECT_LINK("27CInterestGroupTraitDataBase"), OBJECT_LINK("27CMobilizationOptionDatabase"), OBJECT_LINK("27CPoliticalLobbyTypeDatabase"),
    OBJECT_LINK("27CPowerBlocPrincipleDatabase"), OBJECT_LINK("29CHarvestConditionTypeDatabase"), OBJECT_LINK("30CPoliticalMovementTypeDatabase"),
    OBJECT_LINK("31CDiplomaticCatalystTypeDatabase"), OBJECT_LINK("32CAIRegionalObjectiveTypeDatabase"), OBJECT_LINK("32CPowerBlocPrincipleGroupDatabase"),
    OBJECT_LINK("36CAIStrategicRegionStanceTypeDatabase"), "__ZNK12_GLOBAL__N_114CRankValueLink8GetScopeERN19CJominiLinkBehavior16CGetScopeContextE",
    "__ZNK17CBuildingTypeLink8GetScopeERN19CJominiLinkBehavior16CGetScopeContextE"};
#undef OBJECT_LINK
constexpr std::size_t kDefinition = 14;                      // of these: a country, whether it exists or not
constexpr std::uint8_t kCountry = std::size(kFixed) + 1;     // kinds count from 1; this one has a memo of its own
constexpr std::uint8_t kModifier = kCountry + 1;             // an amount, from the object the script is at
constexpr std::uint16_t kCountryScope = 5;
constexpr std::size_t kFlag = 8, kContext = 0x38, kQuiet = 0x30;
constexpr std::size_t kCountries = 0xa8, kCountCountries = 0xb4;  // of the manager: by definition

void *fixed[std::size(kFixed)], *country_at, *modifier_at;
bool on = false;
Memo<8192> names;                                  // by kind and number: 1 + what it is
std::atomic<std::uint16_t> types[kCountry + 1];    // the type of scope of each kind
Memo<4096> modifiers;                              // by number: the definition
Memo<65536> scripted;                              // by trigger: what it stands for

void* (*game_state)();
const void* (*country_manager)(void* game);
using Definition = const void* (*)(const void* link);
void* definition_at;
Definition native_definition;
using Scripted = bool (*)(const void* trigger, const void* scopes);
using End = void (*)(void* trigger);
void *scripted_at, *evaluate_at, *end_at[2];
Scripted native_scripted;
End native_end[2];
void (*enter)(void* self, std::uint64_t location);  // tells the game where in the scripts this thread is
void (*leave)(void* self);
const void* (*find_scripted)(const void* map, const void* parameters);

std::uint64_t shadow = 0;
thread_local std::uint64_t turn = 0;
std::atomic<std::uint64_t> links, unknown, amounts, definitions, triggers, checked, mismatched;
Split split_definitions, split_triggers;

bool stopped() { return db_access::databases_change.load(std::memory_order_relaxed); }
std::uint64_t key_of(std::uint8_t kind, const void* link) { return std::uint64_t{kind} << 32 | read<std::uint32_t>(link, kFlag); }
bool valid(const void* object) { return read<bool (*)(const void*)>(read<const void*>(object, 0), 0x38)(object); }

const void* definition(const void* link) {
    const auto number = read<std::uint32_t>(link, kFlag);
    if (!number || stopped()) return native_definition(link);
    if (const auto known = modifiers.find(number)) [[likely]] return reinterpret_cast<const void*>(known);
    const auto* const result = native_definition(link);
    if (valid(result)) modifiers.set(number, reinterpret_cast<std::uintptr_t>(result));
    return result;
}

// The objects whose modifiers scripts ask for most, by the type of scope. The others are left to the game.
struct Holder {
    std::uint16_t type;
    const char* lookup;
    std::size_t node, modifier;  // where the modifier is, in the object or, if `node` is not zero, in what is there
    const void* (*find)(const std::uint32_t* id);
} holders[] = {
    {0x4c, "__ZNK7TPdxRefI6CStateE6LookupEv", 0, 0x17e8, nullptr},   {0x05, "__ZNK7TPdxRefI8CCountryE6LookupEv", 0, 0x9b0, nullptr},
    {0x08, "__ZNK7TPdxRefI9CBuildingE6LookupEv", 0x260, 0x30, nullptr}, {0x0b, "__ZNK7TPdxRefI10CCharacterE6LookupEv", 0xb8, 0x30, nullptr},
    {0x2c, "__ZNK7TPdxRefI14CInterestGroupE6LookupEv", 0x190, 0x30, nullptr}};

// The game also counts itself among the users of the modifier while it looks, a number that all threads
// write to. As the modifier may be replaced before it gets there too, that is no protection.
bool amount(const void* link, const Found& from, Found& found) {
    const auto known = modifiers.find(read<std::uint32_t>(link, kFlag));
    if (!known) return false;
    const auto type = static_cast<std::uint16_t>(from.type);
    for (const auto& holder : holders) {
        if (holder.type != type) continue;
        const auto id = static_cast<std::uint32_t>(from.value);
        const auto* object = holder.find(&id);
        if (holder.node) object = read<const void*>(object, holder.node);
        const auto* const modifier = read<const void*>(object, holder.modifier);
        if (!modifier) return false;
        const auto* const definition = reinterpret_cast<const void*>(known);
        const auto value = amount_in(modifier, read<std::uint16_t>(definition, 8));
        const bool yes_or_no = read<std::uint8_t>(definition, 0x70) & 4;
        found = yes_or_no ? Found{2, value > 0} : Found{1, static_cast<std::uint64_t>(value)};
        return true;
    }
    return false;
}

const void* on_definition(const void* link) {
    if (!counting()) [[likely]] return definition(link);
    definitions.fetch_add(1, std::memory_order_relaxed);
    const void* result = nullptr;
    if (Split::on()) {
        split_definitions.run(1, [&] { result = native_definition(link); }, [&] { result = definition(link); });
        return result;
    }
    result = definition(link);
    if (shadow && ++turn % shadow == 0) {
        checked.fetch_add(1, std::memory_order_relaxed);
        if (const auto* const expected = native_definition(link); expected != result && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("named_links MISMATCH modifier %p, native %p", result, expected);
    }
    return result;
}

// The trigger that stands in for this one: its template with these parameters. Null if there is none.
const void* look_up(const void* trigger) {
    const auto* const entry = find_scripted(read<const std::uint8_t*>(trigger, 0x28) + 0x88, static_cast<const std::uint8_t*>(trigger) + 0x48);
    return read<std::uint8_t>(entry, 4) == 0xff ? nullptr : read<const void*>(entry, 0x20);
}
bool on_scripted(const void* trigger, const void* scopes) {
    if (stopped()) return native_scripted(trigger, scopes);
    const auto key = reinterpret_cast<std::uintptr_t>(trigger);
    const auto* inner = reinterpret_cast<const void*>(scripted.find(key));
    if (!inner) [[unlikely]] {
        inner = look_up(trigger);
        if (!inner) return native_scripted(trigger, scopes);
        scripted.set(key, reinterpret_cast<std::uintptr_t>(inner));
    }
    if (counting()) [[unlikely]] {
        triggers.fetch_add(1, std::memory_order_relaxed);
        if (Split::on()) {
            const void* found;
            split_triggers.both(1, [&] { found = look_up(trigger); __asm__ volatile("" : : "r"(found)); }, [&] { found = reinterpret_cast<const void*>(scripted.find(key)); __asm__ volatile("" : : "r"(found)); });
        }
        if (shadow && ++turn % shadow == 0) {
            checked.fetch_add(1, std::memory_order_relaxed);
            if (look_up(trigger) != inner && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("named_links MISMATCH scripted trigger %p", trigger);
        }
    }
    char location;
    enter(&location, read<std::uint64_t>(trigger, 0x10));
    const bool result = reinterpret_cast<bool (*)(const void*, const void*, bool)>(evaluate_at)(inner, scopes, false);
    leave(&location);
    return result == (read<std::uint8_t>(trigger, 0x60) != 0);
}
template<int I>
void on_end(void* trigger) {
    if (const auto key = reinterpret_cast<std::uintptr_t>(trigger); scripted.find(key)) scripted.set(key, 0);
    native_end[I](trigger);
}

} // namespace

std::uint8_t kind_of(std::uintptr_t function) {
    if (!on) return 0;
    if (function == reinterpret_cast<std::uintptr_t>(country_at)) return kCountry;
    if (function == reinterpret_cast<std::uintptr_t>(modifier_at)) return kModifier;
    for (std::size_t i = 0; i < std::size(fixed); ++i)
        if (function == reinterpret_cast<std::uintptr_t>(fixed[i])) return static_cast<std::uint8_t>(i + 1);
    return 0;
}

bool find(std::uint8_t kind, const void* link, const Found& from, Found& found) {
    if (kind == kModifier) {
        if (counting()) [[unlikely]] amounts.fetch_add(1, std::memory_order_relaxed);
        return !stopped() && amount(link, from, found);
    }
    const auto known = names.find(key_of(kind, link));
    if (counting()) [[unlikely]] {
        links.fetch_add(1, std::memory_order_relaxed);
        if (!known) unknown.fetch_add(1, std::memory_order_relaxed);
    }
    if (!known || stopped()) [[unlikely]] return false;
    if (kind != kCountry) {
        found = {types[kind].load(std::memory_order_relaxed), known - 1};
        return true;
    }
    const auto* const manager = country_manager(game_state());
    const auto index = static_cast<std::int32_t>(known - 1);
    if (index >= read<std::int32_t>(manager, kCountCountries)) return false;
    const auto* const country = read<const std::uint8_t* const*>(manager, kCountries)[index];
    const auto* const part = country + 0x10;
    const bool exists = read<bool (*)(const void*)>(read<const void*>(part, 0), 0x10)(part);
    found = exists ? Found{kCountryScope, read<std::uint32_t>(country, 0x18)} : Found{};
    return true;
}

void learn(std::uint8_t kind, const void* link, const void* context, const Found& found) {
    if (kind == kModifier) return;  // on_definition does
    const auto keep = [&](const Found& what) {
        if (static_cast<std::uint16_t>(what.type) && what.value < 0xffffffff) names.set(key_of(kind, link), what.value + 1);
    };
    if (kind != kCountry) {
        types[kind].store(static_cast<std::uint16_t>(found.type), std::memory_order_relaxed);
        return keep(found);
    }
    // The country may not exist, but its definition does.
    alignas(8) std::uint8_t quiet[kContext];
    std::memcpy(quiet, context, sizeof quiet);
    quiet[kQuiet] = 1;
    keep(reinterpret_cast<Found (*)(const void*, const void*)>(fixed[kDefinition])(nullptr, quiet));
}

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    for (std::size_t i = 0; i < std::size(kFixed); ++i) want(kFixed[i], fixed[i]);
    want("__ZNK12_GLOBAL__N_115CCountryTagLink8GetScopeERN19CJominiLinkBehavior16CGetScopeContextE", country_at);
    want("__ZNK12_GLOBAL__N_118CModifierValueLink8GetScopeERN19CJominiLinkBehavior16CGetScopeContextE", modifier_at);
    for (auto& holder : holders) want(holder.lookup, holder.find);
    want("__Z24LogicGetCurrentGameStatev", game_state);
    want("__ZN10CGameState20AccessCountryManagerEv", country_manager);
    want("__ZN12_GLOBAL__N_118CModifierValueLink21GetModifierDefinitionERKN18CJominiEventTarget5CLinkE", definition_at);
    want("__ZNK22CJominiScriptedTrigger15EvaluateDerivedERK19SJominiScriptScopes", scripted_at);
    want("__ZNK14CJominiTrigger16EvaluateInternalERK19SJominiScriptScopesb", evaluate_at);
    want("__ZN22CJominiScriptedTriggerD0Ev", end_at[0]);
    want("__ZN22CJominiScriptedTriggerD1Ev", end_at[1]);
    want("__ZN19NJominiScriptSystem27CScopedThreadScriptLocationC2E13SFileLocation", enter);
    want("__ZN19NJominiScriptSystem27CScopedThreadScriptLocationD2Ev", leave);
    // The function has no name of its own; EvaluateDerived calls it here (10418e038).
    const auto* const call = at<const std::uint32_t*>(0x10418e038);
    find_scripted = reinterpret_cast<decltype(find_scripted)>(reinterpret_cast<std::intptr_t>(call) + (static_cast<std::int32_t>(*call << 6) >> 4));
    hooks.push_back({&definition_at, reinterpret_cast<void*>(on_definition), reinterpret_cast<void**>(&native_definition)});
    hooks.push_back({&scripted_at, reinterpret_cast<void*>(on_scripted), reinterpret_cast<void**>(&native_scripted)});
    hooks.push_back({&end_at[0], reinterpret_cast<void*>(on_end<0>), reinterpret_cast<void**>(&native_end[0])});
    hooks.push_back({&end_at[1], reinterpret_cast<void*>(on_end<1>), reinterpret_cast<void**>(&native_end[1])});
    on = true;
}

void report() {
    log("named_links links=%llu unknown=%llu names=%zu amounts=%llu modifiers=%llu names=%zu triggers=%llu names=%zu left_out=%zu checked=%llu mismatched=%llu", links.load(), unknown.load(),
        names.size(), amounts.load(), definitions.load(), modifiers.size(), triggers.load(), scripted.size(), names.left_out() + modifiers.left_out() + scripted.left_out(), checked.load(), mismatched.load());
    split_definitions.report("named_links_modifiers");
    split_triggers.report("named_links_triggers");
}

} // namespace v3mac::named_links
