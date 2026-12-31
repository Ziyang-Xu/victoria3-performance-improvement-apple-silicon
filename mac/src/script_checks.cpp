#include "features.hpp"
#include "named_links.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <atomic>
#include <cstdlib>
#include <iterator>
#include <mutex>

// Before the game evaluates a condition of a script, or follows a link such as "owner", it checks
// every time that the object has the right type and that the condition may be asked now. The type is
// a property of the class: here it is asked once for each class. `owner` accepts 19 types, and the
// game wrote down all 19 for every question.
namespace v3mac::script_checks {
namespace {

using VTable = const std::uint8_t*;
using Function = std::uintptr_t;
struct Mask {
    std::uint64_t low, high;
    bool operator==(const Mask&) const = default;
    explicit operator bool() const { return (low | high) != 0; }
    bool has(std::uint16_t type) const {  // types count from 1
        const unsigned bit = type - 1u;
        return (bit < 64 ? low >> bit : high >> (bit & 63)) & 1;
    }
};
struct Scope {  // CScopeObjectReference: the type is in the low 16 bits, the others are never set
    std::uint64_t type, value;
    bool operator==(const Scope& other) const { return static_cast<std::uint16_t>(type) == static_cast<std::uint16_t>(other.type) && value == other.value; }
};

VTable vtable(const void* object) { return read<VTable>(object, 0); }
Function method(VTable table, std::size_t offset) { return read<Function>(table, offset); }
template<class Result, class... Args>
Result call(Function function, Args... args) { return reinterpret_cast<Result (*)(Args...)>(function)(args...); }

enum How : std::uint8_t { kKnown, kFirstLink, kAsk };
constexpr std::uint8_t kAskSource = 0xff;

struct alignas(32) Facts {  // of a class
    std::atomic<VTable> of{nullptr};
    Mask mask{};
    How how{};
    std::uint8_t source{};  // of a trigger
    std::uint8_t named{};   // of a link, see named_links
};
static_assert(sizeof(Facts) == 32);

constexpr std::size_t kClasses = 4096;
Facts of_triggers[kClasses], of_links[kClasses];
std::mutex adding;

void* default_mask;  // CJominiTrigger::GetSupportedScopeMask: the one type of GetSupportedScope
void* context_mask;  // CJominiContextTrigger::GetSupportedScopeMask: that of the first link
void* listed_masks[13];  // functions that build a constant from a list of types

// The function loads constants and returns.
bool is_constant(Function function) {
    const auto* code = reinterpret_cast<const std::uint32_t*>(function);
    for (int i = 0; i < 8; ++i) {
        if (code[i] == 0xd65f03c0) return i > 0;  // ret
        const bool move = (code[i] & 0x1f800000) == 0x12800000;
        const bool immediate = (code[i] & 0x7f8003e0) == 0x320003e0;  // orr with the zero register
        if (!(move || immediate) || (code[i] & 0x1f) > 1) return false;
    }
    return false;
}
bool is_listed(Function function) {
    for (void* listed : listed_masks)
        if (reinterpret_cast<Function>(listed) == function) return true;
    return is_constant(function);
}

Mask of_type(std::uint16_t type) {
    Mask mask{};
    if (type) (type <= 64 ? mask.low : mask.high) = std::uint64_t{1} << ((type - 1) & 63);
    return mask;
}

void learn_trigger(Facts& facts, VTable table, const void* object) {
    const auto mask = method(table, 0x58), scope = method(table, 0x50), source = method(table, 0x88);
    facts.how = kAsk;
    if (mask == reinterpret_cast<Function>(default_mask)) {
        if (is_constant(scope)) facts.how = kKnown, facts.mask = of_type(call<std::uint16_t>(scope, object));
    } else if (mask == reinterpret_cast<Function>(context_mask)) {
        facts.how = kFirstLink;
    } else if (is_listed(mask)) {
        facts.how = kKnown, facts.mask = call<Mask>(mask, object);
    }
    facts.source = is_constant(source) ? call<std::uint8_t>(source, object, std::uint32_t{0}) : kAskSource;
}
void learn_link(Facts& facts, VTable table, const void* object) {
    const auto mask = method(table, 0x38);
    facts.how = is_listed(mask) ? kKnown : kAsk;
    if (facts.how == kKnown) facts.mask = call<Mask>(mask, object);
    facts.named = named_links::kind_of(method(table, 0x30));
}

const Facts unknown{nullptr, {}, kAsk, kAskSource};

template<auto learn>
const Facts& facts_of(Facts (&all)[kClasses], const void* object) {
    const auto table = vtable(object);
    const auto first = static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(table) * 0x9e3779b97f4a7c15 >> 52);
    static_assert(kClasses == 1 << (64 - 52));
    for (std::size_t i = 0; i < 8; ++i) {
        auto& facts = all[(first + i) % kClasses];
        if (const auto of = facts.of.load(std::memory_order_acquire); of == table) [[likely]] return facts;
        else if (of) continue;
        const std::lock_guard lock(adding);
        if (const auto of = facts.of.load(std::memory_order_relaxed); of == table) return facts;
        else if (of) continue;
        learn(facts, table, object);
        facts.of.store(table, std::memory_order_release);
        return facts;
    }
    return unknown;
}

Mask of_link(const Facts& facts, const void* link) { return facts.how == kKnown ? facts.mask : call<Mask>(method(vtable(link), 0x38), link); }
Mask of_link(const void* link) { return of_link(facts_of<learn_link>(of_links, link), link); }
Mask of_trigger(const Facts& facts, const void* trigger) {
    if (facts.how == kKnown) [[likely]] return facts.mask;
    if (facts.how == kFirstLink) return read<std::int32_t>(trigger, 0x7c) ? of_link(read<const void*>(read<const void*>(trigger, 0x70), 0)) : Mask{};
    return call<Mask>(method(vtable(trigger), 0x58), trigger);
}

const std::uint8_t* thread_local_at(std::uintptr_t descriptor) {
    auto* d = at<const std::uint8_t* (**)(void*)>(descriptor);
    return (*d)(d);
}
// What conditions may be asked now: 1 about the state of the game, 2 about what differs between players.
bool may_ask(std::uint8_t source) {
    if (source & 1 && !(*at<const std::uint8_t*>(0x106c4d7b8) & 1)) return false;  // then it is up to the thread, which is rare
    return !(source & ~1) || (source == 2 && *thread_local_at(0x106d15d50));
}

// Whether the object is still there. False as well if the types are not known yet.
bool exists(std::uint16_t type, const Scope* scope) {
    if (!type) return true;
    if (!(__atomic_load_n(at<const std::uint8_t*>(0x106d5f648), __ATOMIC_ACQUIRE) & 1)) return false;
    const auto* types = *at<const std::uint8_t* const*>(0x106d5f6e0);
    return call<bool>(read<Function>(types, type * std::size_t{0x50} + 0x10), scope);
}
bool observed() {  // by the script profiler or debugger
    return *at<const std::uint8_t*>(0x106c654c8) || (*at<const std::uint8_t*>(0x106c654d0) & 1 && *at<const void* const*>(0x106c6d4e0));
}

struct Scopes { const Scope* current; std::uint64_t others[3]; };  // SJominiScriptScopes
using Evaluate = bool (*)(const void* trigger, const Scopes* scopes, bool silent);
Evaluate native_evaluate;

struct Target { const std::uint8_t* links; std::int32_t capacity, count; };  // CJominiEventTarget
struct Context { const Scope* current; std::uint64_t others[3]; const void* link; std::uint64_t location; bool quiet; };
using Follow = Scope (*)(const Target* target, const Scopes* scopes, const std::uint64_t* location, int settings, int but_last);
Follow native_follow;

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> conditions, left, targets, checked, mismatched;
Split split;

bool evaluate(const void* trigger, const Scopes* scopes, bool silent) {
    const auto& facts = facts_of<learn_trigger>(of_triggers, trigger);
    const auto* scope = scopes->current;
    const auto type = static_cast<std::uint16_t>(scope->type);
    const auto mask = of_trigger(facts, trigger);
    // Whatever is wrong, the game reports it.
    if ((facts.source && !may_ask(facts.source)) || (mask && !(type && mask.has(type))) || !exists(type, scope) || observed()) [[unlikely]]
        return native_evaluate(trigger, scopes, silent);
    return call<bool>(method(vtable(trigger), 0xc8), trigger, scopes);
}

Scope follow(const Target* target, const Scopes* scopes, const std::uint64_t* location, int settings, int but_last) {
    if (!target->count) return {};
    Scope current = *scopes->current;
    const auto place = read<std::uint64_t>(target, 0x70);
    for (int i = 0, n = target->count - but_last; i < n; ++i) {
        const auto* link = target->links + i * std::ptrdiff_t{16};
        const auto* behavior = read<const void*>(link, 0);
        const auto type = static_cast<std::uint16_t>(current.type);
        const auto& facts = facts_of<learn_link>(of_links, behavior);
        if (const auto mask = of_link(facts, behavior); mask && type && !mask.has(type)) return native_follow(target, scopes, location, settings, but_last);
        if (named_links::Found named; facts.named && named_links::find(facts.named, link, {current.type, current.value}, named)) {
            current = {named.type, named.value};
        } else {
            Context context{&current, {scopes->others[0], scopes->others[1], scopes->others[2]}, link, place ? place : *location, !settings};
            const auto next = call<Scope>(method(vtable(behavior), 0x30), behavior, &context);
            if (facts.named) named_links::learn(facts.named, link, &context, {next.type, next.value});
            current = next;
        }
        const auto found = static_cast<std::uint16_t>(current.type);
        if (!found && !settings) return {};
        if (!found || (settings == 2 && !exists(found, &current))) return native_follow(target, scopes, location, settings, but_last);
    }
    return current;
}

// Conditions contain conditions. Only the outermost one is timed, and only one answer at a time is
// checked, or the work would double at every level.
thread_local enum { kOutside, kNative, kOurs } inside = kOutside;

template<class Answer, class Native, class Ours>
Answer timed(Native&& native, Ours&& ours) {
    if (inside == kNative) return native();
    if (inside == kOurs) return ours();
    Answer answer;
    split.run(1, [&] { inside = kNative, answer = native(); }, [&] { inside = kOurs, answer = ours(); });
    inside = kOutside;
    return answer;
}

void check_mask(const char* what, const void* object, const Mask& ours, const Mask& native) {
    checked.fetch_add(1, std::memory_order_relaxed);
    if (!(ours == native) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
        log("script_checks MISMATCH %s class=%p native=%llx/%llx ours=%llx/%llx", what, vtable(object), native.low, native.high, ours.low, ours.high);
}

bool on_evaluate(const void* trigger, const Scopes* scopes, bool silent) {
    if (!counters) [[likely]] return evaluate(trigger, scopes, silent);
    if (Split::on()) return timed<bool>([&] { return native_evaluate(trigger, scopes, silent); }, [&] { return evaluate(trigger, scopes, silent); });
    if (const auto n = conditions.fetch_add(1, std::memory_order_relaxed); shadow && n % shadow == 0) {
        const auto& facts = facts_of<learn_trigger>(of_triggers, trigger);
        check_mask("condition", trigger, of_trigger(facts, trigger), call<Mask>(method(vtable(trigger), 0x58), trigger));
        const auto source = call<std::uint8_t>(method(vtable(trigger), 0x88), trigger, static_cast<std::uint32_t>(scopes->current->type & 0xffff));
        if (source != facts.source && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("script_checks MISMATCH source class=%p native=%u ours=%u", vtable(trigger), source, facts.source);
        if (facts.source && !may_ask(facts.source)) left.fetch_add(1, std::memory_order_relaxed);
    }
    return evaluate(trigger, scopes, silent);
}

Scope on_follow(const Target* target, const Scopes* scopes, const std::uint64_t* location, int settings, int but_last) {
    const auto native = [&] { return native_follow(target, scopes, location, settings, but_last); };
    const auto ours = [&] { return follow(target, scopes, location, settings, but_last); };
    if (!counters) [[likely]] return ours();
    if (Split::on()) return timed<Scope>(native, ours);
    const auto answer = ours();
    if (const auto n = targets.fetch_add(1, std::memory_order_relaxed); shadow && n % shadow == 0 && inside == kOutside) {
        inside = kNative;
        const auto expected = native();
        inside = kOutside;
        checked.fetch_add(1, std::memory_order_relaxed);
        if (!(expected == answer) && mismatched.fetch_add(1, std::memory_order_relaxed) < 20)
            log("script_checks MISMATCH target native=%llx/%llx ours=%llx/%llx", expected.type, expected.value, answer.type, answer.value);
    }
    return answer;
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    symbols.push_back({"__ZNK14CJominiTrigger21GetSupportedScopeMaskEv", &default_mask});
    symbols.push_back({"__ZNK21CJominiContextTrigger21GetSupportedScopeMaskEv", &context_mask});
    static const char* const listed[] = {
        "__ZNK12_GLOBAL__N_111CMarketLink12GetInputMaskEv", "__ZNK12_GLOBAL__N_120CStrategicRegionLink12GetInputMaskEv",
        "__ZNK12_GLOBAL__N_113CReligionLink12GetInputMaskEv", "__ZNK12_GLOBAL__N_118CModifierValueLink12GetInputMaskEv",
        "__ZNK9CTypeLink12GetInputMaskEv", "__ZNK17CFirstCountryLink12GetInputMaskEv", "__ZNK18CSecondCountryLink12GetInputMaskEv",
        "__ZNK10CColorLink12GetInputMaskEv", "__ZNK10COwnerLink12GetInputMaskEv", "__ZNK10CFrontLink12GetInputMaskEv",
        "__ZNK17CCheckAreaTrigger21GetSupportedScopeMaskEv", "__ZNK29CAnyInScriptedListTriggerBaseI22CScopeStateListBuilderLb1EE21GetSupportedScopeMaskEv",
        "__ZNK29CAnyInScriptedListTriggerBaseI22CCombatUnitListBuilderLb1EE21GetSupportedScopeMaskEv"};
    static_assert(std::size(listed) == std::size(listed_masks));
    for (std::size_t i = 0; i < std::size(listed); ++i) symbols.push_back({listed[i], &listed_masks[i]});
    static void *evaluate_at, *follow_at;
    symbols.push_back({"__ZNK14CJominiTrigger16EvaluateInternalERK19SJominiScriptScopesb", &evaluate_at});
    symbols.push_back({"__ZNK18CJominiEventTarget8GetScopeERK19SJominiScriptScopesRK13SFileLocationNS_17EGetScopeSettingsEi", &follow_at});
    hooks.push_back({&evaluate_at, reinterpret_cast<void*>(on_evaluate), reinterpret_cast<void**>(&native_evaluate)});
    hooks.push_back({&follow_at, reinterpret_cast<void*>(on_follow), reinterpret_cast<void**>(&native_follow)});
}

void report() {
    log("script_checks conditions=%llu targets=%llu checked=%llu not_now=%llu mismatched=%llu", conditions.load(), targets.load(), checked.load(), left.load(), mismatched.load());
    split.report("script_checks");
}

} // namespace v3mac::script_checks
