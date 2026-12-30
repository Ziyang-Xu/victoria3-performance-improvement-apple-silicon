#include "after_order.hpp"
#include "features.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <array>
#include <atomic>
#include <cstdlib>
#include <unordered_map>
#include <vector>

// A private investment adds one order to the end of a queue. After that the game does everything about
// the queues of the country again, and the longest ones hold thousands of orders: it files them by
// state, looks twice which of them are paid from abroad, checks each one, adds up the points of
// construction they want, and hands these out.
//
// Here it is remembered for each order what follows from the order alone or from what order_memo
// watches, and only the orders in regions where something changed are given to the game to check.
namespace v3mac::after_order {
namespace {

struct Points { std::int64_t state, investors, sum; };
struct Optional { std::int64_t value; bool given; };
using Enqueue = void* (*)(void* country, const void* owner, const void* type, void* state, int levels, int strategy);
using OfCountry = void (*)(void* country);
using OfQueue = void (*)(void* queue);
using Each = void (*)(const Array* orders, void* context);
using Wanted = Points (*)(const void* country);
using Allocate = std::int64_t (*)(void* queue, std::int64_t points, bool investors);
void *enqueue_at, *pass_at, *index_at, *check_each_at, *foreign_each_at, *wanted_at, *allocate_at;
Enqueue native_enqueue;
OfCountry native_pass;
OfQueue native_index;
Each native_check_each, native_foreign_each;
Wanted native_wanted;
Allocate native_allocate;
const char* (*lookup_state)(const void* ref);
const char* (*lookup_country)(const void* ref);
bool (*owner_valid)(const void* owner);
std::uint32_t (*investor_of)(const void* owner);
Optional (*efficiency_in)(const void* country, std::uint32_t state, const void* group);
std::int64_t (*company_share)(const void* country, const void* owner, const void* type);
std::int64_t (*company_bonus)(const void* country, std::int64_t share, void* text);
bool (*cheat)(int type);

constexpr std::int32_t kWorthwhile = 12;  // orders
constexpr std::size_t kState = 0xb00, kInvestors = 0xb68, kOrders = 0x50;  // the two queues, and the orders of one

std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, passes, orders, checked_again, foreign_seen, foreign_native, indexed_quickly, indexed_natively, valued, checked, mismatched;
Split split;

struct Country {
    std::vector<Known> known[2];
    std::int32_t indexed[2]{};     // orders filed by state so far
    std::uint32_t task = 0;        // in which that was
};
std::unordered_map<const void*, Country> countries;  // only used by the thread that runs the task

thread_local bool native_half = false, appending = false;
thread_local char* passing = nullptr;  // the country whose orders are being checked
std::array<std::uint32_t, order_memo::kRegions> marked;
std::uint32_t mark = 0;
std::int32_t to_check = 0;

bool usable() { return order_memo::here() && !native_half && !multiplayer(); }
bool alive(const void* object) { return read<bool (*)(const void*)>(read<const void*>(object, 0), 0x10)(object); }
Array orders_of(const void* queue) { return read<Array>(queue, kOrders); }
Order at_place(const Array& a, std::int32_t i) { return {a.data + static_cast<std::size_t>(i) * Order::kSize}; }

void differs(const char* what, std::int64_t native, std::int64_t ours) {
    if (mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("after_order MISMATCH %s native=%lld ours=%lld", what, native, ours);
}

Country& country_at(const void* country) {
    static const void* last = nullptr;
    static Country* found = nullptr;
    if (last != country) last = country, found = &countries[country];
    return *found;
}

// What never changes during the task.
void find_out(Known& k, const Order& order, const void* country) {
    k.begin(order);
    k.task = order_memo::task();
    const char* state = lookup_state(order.at);
    k.usable = alive(state);
    if (!k.usable) return;
    k.region = static_cast<std::uint16_t>(order_memo::region_of(state));
    const auto owner = read<std::uint32_t>(state, 0xe68);
    k.abroad = owner != read<std::uint32_t>(country, 0x18);
    if (owner_valid(order.owner())) {
        const auto investor = investor_of(order.owner());
        k.foreign = investor != owner && alive(lookup_country(&investor) + 0x10) && alive(lookup_country(&owner) + 0x10);
    }
}
Known& about(std::vector<Known>& known, std::int32_t i, const Order& order, const void* country) {
    auto& k = known[static_cast<std::size_t>(i)];
    if (k.task != order_memo::task() || !k.is(order)) find_out(k, order, country);
    return k;
}
std::vector<Known>& known_in(Country& c, int which, const Array& a) {
    auto& known = c.known[which];
    if (known.size() < static_cast<std::size_t>(a.count)) known.resize(static_cast<std::size_t>(a.count));
    return known;
}

// Marks the regions in which an order has to be checked again. All orders there are checked then:
// what one order of a state may take depends on those before it.
void find_changes(char* country, Country& c) {
    const auto term = order_memo::round();
    if (!++mark) marked.fill(0), mark = 1;
    for (int which = 0; which < 2; ++which) {
        const auto a = orders_of(country + (which ? kInvestors : kState));
        auto& known = known_in(c, which, a);
        for (std::int32_t i = 0; i < a.count; ++i) {
            const auto order = at_place(a, i);
            const auto& k = about(known, i, order, country);
            if (!k.usable || k.abroad) continue;
            if (k.term != term || k.change != order_memo::changes_in(k.region) || k.progress != order.progress()) marked[k.region] = mark;
        }
    }
    // After its own orders the game checks those of others that build here, with the same limits.
    const auto* ids = read<const std::uint32_t*>(country, 0x2d0);
    for (std::int32_t i = 0, count = read<std::int32_t>(country, 0x2dc); i < count; ++i) {
        const char* entry = find(lookup_country(ids + i) + 0x270, 0x28, 4, 8, read<std::uint32_t>(country, 0x18));
        if (!entry) continue;
        const auto* theirs = read<const char* const*>(entry, 0x10);
        for (std::int32_t n = 0, end = read<std::int32_t>(entry, 0x1c); n < end; ++n) marked[order_memo::region_of(lookup_state(theirs[n]))] = mark;
    }
    to_check = 0;
    for (int which = 0; which < 2; ++which)
        for (std::int32_t i = 0, n = orders_of(country + (which ? kInvestors : kState)).count; i < n; ++i)
            if (const auto& k = c.known[which][static_cast<std::size_t>(i)]; !k.usable || (!k.abroad && marked[k.region] == mark)) ++to_check;
}

std::vector<std::uint8_t> flags(const char* country) {
    std::vector<std::uint8_t> all;
    for (const auto queue : {kState, kInvestors})
        for (std::int32_t i = 0, n = orders_of(country + queue).count; i < n; ++i) all.push_back(at_place(orders_of(country + queue), i).valid());
    return all;
}

void on_pass(void* country) {
    auto* const at = static_cast<char*>(country);
    if (!usable() || orders_of(at + kState).count + orders_of(at + kInvestors).count < kWorthwhile) return native_pass(country);
    auto& c = country_at(country);
    find_changes(at, c);
    const bool compare = shadow && counting();
    const auto before = compare ? flags(at) : std::vector<std::uint8_t>{};
    passing = at;
    native_pass(country);
    passing = nullptr;
    if (!counting()) return;
    passes.fetch_add(1, std::memory_order_relaxed);
    checked_again.fetch_add(static_cast<std::uint64_t>(to_check), std::memory_order_relaxed);
    orders.fetch_add(static_cast<std::uint64_t>(orders_of(at + kState).count + orders_of(at + kInvestors).count), std::memory_order_relaxed);
    // Checking everything now must change nothing, unless something has just changed.
    if (!compare || flags(at) != before) return;
    native_pass(country);
    checked.fetch_add(1, std::memory_order_relaxed);
    const auto after = flags(at);
    for (std::size_t i = 0; i < after.size(); ++i)
        if (after[i] != before[i]) differs("order", after[i], before[i]);
}

void on_check_each(const Array* array, void* context) {
    if (!passing) return native_check_each(array, context);
    const int which = reinterpret_cast<const char*>(array) == passing + kInvestors + kOrders;
    auto& known = country_at(passing).known[which];
    const auto term = order_memo::round();
    for (std::int32_t i = 0; i < array->count; ++i) {
        auto& k = known[static_cast<std::size_t>(i)];
        if (k.usable && (k.abroad || marked[k.region] != mark)) continue;
        const auto order = at_place(*array, i);
        const auto before = order.progress();
        const auto change = k.usable ? order_memo::changes_in(k.region) : 0;
        const Array one{order.at, 1, 1};
        native_check_each(&one, context);
        k.progress = order.progress();
        k.term = k.usable && (before & k.progress & 1) ? term : 0;
        k.change = change;
    }
}

// The same for all orders: which of them somebody from another country pays for.
void on_foreign_each(const Array* array, void* context) {
    if (!usable()) return native_foreign_each(array, context);
    auto* const country = read<char*>(context, 0);
    const auto* const at = reinterpret_cast<const char*>(array);
    if (at != country + kState + kOrders && at != country + kInvestors + kOrders) return native_foreign_each(array, context);
    auto& known = known_in(country_at(country), at == country + kInvestors + kOrders, *array);
    for (std::int32_t i = 0; i < array->count; ++i) {
        const auto order = at_place(*array, i);
        const auto& k = about(known, i, order, country);
        if (k.usable && !k.foreign) {
            if (shadow && counting()) {
                Known fresh;
                find_out(fresh, order, country);
                if (fresh.foreign || !fresh.usable) differs("foreign", fresh.foreign, k.foreign);
            }
            continue;
        }
        const Array one{order.at, 1, 1};
        native_foreign_each(&one, context);
        if (counting()) foreign_native.fetch_add(1, std::memory_order_relaxed);
    }
    if (counting()) foreign_seen.fetch_add(static_cast<std::uint64_t>(array->count), std::memory_order_relaxed);
}

// Files the last order of the queue under its state: the count, and the list of places. False if the
// state has no entry yet.
bool add_last(char* queue, const Array& a) {
    const auto id = at_place(a, a.count - 1).state();
    char* const count = find(queue + 8, 0xc, 0, 4, id);
    char* const entry = find(queue + 0x28, 0x28, 4, 8, id);
    if (!count || !entry) return false;
    auto* const list = read<std::int32_t*>(entry, 0x10);
    const auto size = read<std::int32_t>(entry, 0x1c);
    if (size < 1 || read<std::int32_t>(entry, 0x18) != size) return false;  // the game leaves no room
    void* const allocator = read<void*>(entry, 0x20);
    const void* const table = read<const void*>(allocator, 0);
    auto* const longer = static_cast<std::int32_t*>(read<void* (*)(void*, std::size_t, std::size_t)>(table, 0x10)(allocator, sizeof(std::int32_t) * static_cast<std::size_t>(size + 1), 4));
    std::memcpy(longer, list, sizeof(std::int32_t) * static_cast<std::size_t>(size));
    longer[size] = a.count - 1;
    read<void (*)(void*, void*)>(table, 0x18)(allocator, list);
    const std::int32_t now[] = {size + 1, size + 1};
    std::memcpy(entry + 0x10, &longer, sizeof(longer));
    std::memcpy(entry + 0x18, now, sizeof(now));
    const auto total = read<std::int32_t>(count, 8) + 1;
    std::memcpy(count + 8, &total, sizeof(total));
    return true;
}

std::uint64_t filed(const char* queue) {  // everything in both tables
    std::uint64_t sum = 0;
    const auto add = [&](std::uint64_t v) { sum = (sum ^ v) * 0x9e3779b97f4a7c15u ^ sum >> 29; };
    const auto slots = [](const char* table) { return read<std::int32_t>(table, 0xc) + std::int64_t{1} + read<std::uint8_t>(table, 0x10); };
    const char* slot = read<const char*>(queue, 8);
    for (std::int64_t i = 0, n = slots(queue + 8); i < n; ++i, slot += 0xc)
        if (slot[0]) add(static_cast<std::uint64_t>(i)), add(read<std::uint64_t>(slot, 4));
    slot = read<const char*>(queue, 0x28);
    for (std::int64_t i = 0, n = slots(queue + 0x28); i < n; ++i, slot += 0x28) {
        if (!slot[4]) continue;
        add(static_cast<std::uint64_t>(i)), add(read<std::uint32_t>(slot, 8)), add(read<std::uint64_t>(slot, 0x18));
        for (std::int32_t k = 0; k < read<std::int32_t>(slot, 0x1c); ++k) add(static_cast<std::uint64_t>(read<const std::int32_t*>(slot, 0x10)[k]));
    }
    return sum;
}

// Files everything again. If a table grew meanwhile, its entries lie in another order than they
// would after filing them once more, so the next order is not simply added.
void index_all(char* queue, std::int32_t& indexed) {
    const auto sizes = [&] { return std::array{read<std::int32_t>(queue, 0x14), read<std::int32_t>(queue, 0x34)}; };
    const auto before = sizes();
    native_index(queue);
    if (sizes() != before) indexed = -1;
}

void on_index(void* queue) {
    if (!order_memo::here()) return native_index(queue);
    auto* const at = static_cast<char*>(queue);
    auto* const country = read<const char*>(queue, 0x48);
    auto& c = country_at(country);
    const int which = at == country + kInvestors;
    const auto a = orders_of(queue);
    const auto task = order_memo::task();
    if (c.task != task) c.task = task, c.indexed[0] = c.indexed[1] = -1;
    const bool quick = appending && usable() && c.indexed[which] >= 0 && c.indexed[which] == a.count - 1 && add_last(at, a);
    c.indexed[which] = a.count;
    if (counting()) (quick ? indexed_quickly : indexed_natively).fetch_add(1, std::memory_order_relaxed);
    if (!quick) return index_all(at, c.indexed[which]);
    if (!shadow || !counting()) return;
    const auto ours = filed(at);
    index_all(at, c.indexed[which]);
    checked.fetch_add(1, std::memory_order_relaxed);
    if (const auto native = filed(at); native != ours) differs("index", static_cast<std::int64_t>(native), static_cast<std::int64_t>(ours));
}

std::int64_t efficiency_of(Known& k, const Order& order, const void* country, std::uint64_t values) {
    if (k.values == values) return k.efficiency;
    const auto base = efficiency_in(country, k.state, read<const void*>(k.type, 0x158));
    auto sum = base.given ? base.value : 0;
    if (const auto share = company_share(country, order.owner(), k.type)) sum += company_bonus(country, share, nullptr);
    k.values = values, k.efficiency = sum;
    if (counting()) valued.fetch_add(1, std::memory_order_relaxed);
    return sum;
}

Points wanted_by(const void* country) {
    auto& c = country_at(country);
    const auto values = order_memo::efficiencies();
    const auto most = read<std::int64_t>(country, 0x180);
    const bool free = cheat(0);
    Points sum{};
    for (int which = 0; which < 2; ++which) {
        if (!which && read<std::uint8_t>(country, 0x2231)) continue;  // the state does not build at the moment
        const auto a = orders_of(static_cast<const char*>(country) + (which ? kInvestors : kState));
        auto& known = known_in(c, which, a);
        auto& points = which ? sum.investors : sum.state;
        for (std::int32_t i = 0; i < a.count && !free; ++i) {
            const auto order = at_place(a, i);
            if (order.valid() != 1 || order.left() < 1) continue;
            points += wanted(order.left(), most, efficiency_of(about(known, i, order, country), order, country, values));
        }
    }
    sum.sum = sum.state + sum.investors;
    return sum;
}

Points on_wanted(const void* country) {
    if (!usable()) return native_wanted(country);
    const auto ours = wanted_by(country);
    if (shadow && counting()) {
        const auto native = native_wanted(country);
        checked.fetch_add(1, std::memory_order_relaxed);
        if (native.state != ours.state) differs("wanted by the state", native.state, ours.state);
        if (native.investors != ours.investors) differs("wanted by investors", native.investors, ours.investors);
    }
    return ours;
}

std::int64_t investment_pool(const char* country) {
    auto sum = read<std::int64_t>(country, 0x1b60);
    const char* slot = read<const char*>(country, 0x1b78);
    for (std::int64_t n = read<std::int32_t>(country, 0x1b84) + std::int64_t{1} + read<std::uint8_t>(country, 0x1b88); n > 0; --n, slot += 0x18)
        if (read<std::uint8_t>(slot, 4)) sum += read<std::int64_t>(slot, 0x10);
    return sum;
}

// False: there is an order this was not made for. Otherwise the efficiency is known for all.
bool possible(const char* country, const Array& a, std::vector<Known>& known, std::uint64_t values) {
    for (std::int32_t i = 0; i < a.count; ++i) {
        const auto order = at_place(a, i);
        if (order.valid() != 1) continue;
        auto& k = about(known, i, order, country);
        if (!k.usable || efficiency_of(k, order, country, values) < 0) return false;
    }
    return true;
}

std::int64_t hand_out(const char* country, const Array& a, const std::vector<Known>& known, std::int64_t points, bool investors, bool quiet) {
    const auto most = read<std::int64_t>(country, 0x180), price = read<std::int64_t>(country, 0x178);
    const bool free = cheat(0);
    auto pool = investors ? investment_pool(country) : 0;
    for (std::int32_t i = 0; i < a.count; ++i) {
        const auto order = at_place(a, i);
        if (order.valid() != 1) continue;
        Share given{};
        if (points > 0) {
            given = share(free ? 0 : order.left(), most, points, known[static_cast<std::size_t>(i)].efficiency);
            if (investors) {
                if (const auto rest = pool - fixed::mul(price, given.points); rest >= 0) pool = rest;
                else order.set(0x40, std::uint8_t{0}), given = {};
            }
        }
        const auto before = order.speed();
        order.set(0x28, given);
        points -= given.points;
        if (before || !given.speed || quiet) continue;
        if (auto* const listener = *at<void**>(0x106e20a20)) read<void (*)(void*, int, std::uint32_t, const void*)>(read<const void*>(listener, 0), 0x98)(listener, 0x6080, order.state(), order.type());
    }
    return points;
}

std::int64_t on_allocate(void* queue, std::int64_t points, bool investors) {
    if (!usable()) return native_allocate(queue, points, investors);
    const auto* const country = read<const char*>(queue, 0x48);
    const auto a = orders_of(queue);
    auto& known = known_in(country_at(country), static_cast<const char*>(queue) == country + kInvestors, a);
    if (!possible(country, a, known, order_memo::efficiencies())) return native_allocate(queue, points, investors);
    if (!shadow || !counting()) return hand_out(country, a, known, points, investors, false);
    const auto bytes = static_cast<std::size_t>(a.count) * Order::kSize;
    const std::vector<char> before(a.data, a.data + bytes);
    const auto ours = hand_out(country, a, known, points, investors, true);
    const std::vector<char> after(a.data, a.data + bytes);
    if (bytes) std::memcpy(a.data, before.data(), bytes);
    const auto native = native_allocate(queue, points, investors);
    checked.fetch_add(1, std::memory_order_relaxed);
    if (native != ours) differs("points left", native, ours);
    for (std::int32_t i = 0; i < a.count; ++i)
        if (const auto x = at_place(a, i), y = Order{const_cast<char*>(after.data()) + static_cast<std::size_t>(i) * Order::kSize}; std::memcmp(x.at + 0x28, y.at + 0x28, 0x19)) differs("speed", x.speed(), y.speed());
    return native;
}

void* on_enqueue(void* country, const void* owner, const void* type, void* state, int levels, int strategy) {
    const auto call = [&] { return native_enqueue(country, owner, type, state, levels, strategy); };
    if (!order_memo::here()) return call();
    const bool outer = appending;
    appending = strategy == 1;  // at the end
    void* result = nullptr;
    if (counting()) calls.fetch_add(1, std::memory_order_relaxed);
    if (Split::on())
        split.run(static_cast<std::uint64_t>(orders_of(static_cast<char*>(country) + kInvestors).count), [&] { native_half = true, result = call(), native_half = false; }, [&] { result = call(); });
    else result = call();
    appending = outer;
    return result;
}

} // namespace

bool few() { return passing && to_check < kWorthwhile; }

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
    const auto want = [&](const char* name, auto& out) { symbols.push_back({name, reinterpret_cast<void**>(&out)}); };
    const auto hook = [&](const char* name, void*& target, auto* replacement, auto& native) {
        want(name, target);
        hooks.push_back({&target, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&native)});
    };
    want("__ZNK7TPdxRefI6CStateE6LookupEv", lookup_state);
    want("__ZNK7TPdxRefI8CCountryE6LookupEv", lookup_country);
    want("__ZNK26CBuildingOwnershipIdentity7IsValidEv", owner_valid);
    want("__ZNK26CBuildingOwnershipIdentity14LookupInvestorEv", investor_of);
    want("__ZNK8CCountry38GetCachedConstructionEfficiencyInStateE7TPdxRefI6CStateERK14CBuildingGroup", efficiency_in);
    want("__ZN12_GLOBAL__N_131CalculateCompanyBonusMultiplierERK8CCountryRK26CBuildingOwnershipIdentityPK13CBuildingType", company_share);
    want("__ZN13NCompanyUtils31CalcConstructionEfficiencyBonusERK8CCountry11CFixedPointP7CString", company_bonus);
    want("__ZN7NCheats9IsEnabledE10ECheatType", cheat);
    hook("__ZN8CCountry7EnqueueERK26CBuildingOwnershipIdentityRK13CBuildingTypeR6CStatei18EInsertionStrategy", enqueue_at, on_enqueue, native_enqueue);
    hook("__ZN8CCountry24FirstQueueValidationPassEv", pass_at, on_pass, native_pass);
    hook("__ZN18CConstructionQueue21RecalculateCachedDataEv", index_at, on_index, native_index);
    hook("__ZN20NJominiForEachHelper7ForEachIR9CPdxArrayIN18CConstructionQueue8SElementEiEZZN8CCountry24FirstQueueValidationPassEvENK3$_0clE17EConstructionTypeEUlRS3_E_EE14EForEachResultOT_OT0_", check_each_at, on_check_each, native_check_each);
    hook("__ZN20NJominiForEachHelper7ForEachIR9CPdxArrayIN18CConstructionQueue8SElementEiERZN8CCountry31UpdateForeignInvestmentsLookupsEvE3$_0EE14EForEachResultOT_OT0_", foreign_each_at, on_foreign_each, native_foreign_each);
    hook("__ZNK8CCountry36CalcConstructionPointsWantedByQueuesEv", wanted_at, on_wanted, native_wanted);
    hook("__ZN18CConstructionQueue26AllocateConstructionPointsE11CFixedPointb", allocate_at, on_allocate, native_allocate);
}

void report() {
    log("after_order calls=%llu passes=%llu orders=%llu checked again=%llu, foreign %llu of %llu, filed quickly=%llu natively=%llu, valued=%llu, checked=%llu mismatched=%llu", calls.load(), passes.load(), orders.load(),
        checked_again.load(), foreign_native.load(), foreign_seen.load(), indexed_quickly.load(), indexed_natively.load(), valued.load(), checked.load(), mismatched.load());
    split.report("after_order");
}

} // namespace v3mac::after_order
