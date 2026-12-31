#pragma once
#include "runtime.hpp"
#include <vector>

// Each feature lists the symbols it needs and the entries it hooks. Hook::target points at the
// variable that receives the resolved address; main.cpp dereferences it after resolving.
namespace v3mac {
// CJominiSession::IsMultiplayer() of the global session (GameIsMultiplayer, 101ce62a0). Features
// that replace game code run the native code there until two machines have been checked together.
inline bool multiplayer() { return *at<const volatile std::int32_t*>(0x106e1fee8 + 0x3e8) != 0; }
}

namespace v3mac::ship_queue {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::pace {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
void start();
std::int64_t now();  // milliseconds
bool idle();         // nobody has touched the keyboard or mouse for a while
bool recently_pressed();  // a key, a mouse button or the wheel a moment ago; moving the mouse does not count
bool racing();       // the game runs at the highest speed, not paused and not just loaded
std::int64_t until_tick_begins(std::int64_t late);  // milliseconds a picture should still wait that is due by `late`
void sleep_until_tick_ends(std::int64_t rest);  // or for a short while, at most `rest` milliseconds
void simulation_idle();  // called by the simulation when it has nothing left to do; wakes the main thread
int frame_interval();  // milliseconds between two frames while idle
}

namespace v3mac::frame_pace {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::gui_pace {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::goods {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::prestige_cost {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::modifier_add {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::flag_strings {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::named_links {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::need_pack {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::food_info {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::pop_money {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::pop_ahead {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::sol_modifiers {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::pop_strength {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::movement_support {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::merge_order {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::hire_room {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::goods_pool {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::invest {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::invest_parallel {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::order_memo {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
// While countries place their private orders: a number that changes when answers about construction may
// change anywhere, and one that changes when something is queued in the region of a state. 0 otherwise.
std::uint64_t round();
std::uint64_t change_near(const void* state);
std::uint64_t values();  // the same for modifiers, prices and buildings: changes when a building is added or sold
// The following are only for the thread that does the placing.
bool here();           // whether this is that thread, and it is at it
std::uint32_t task();  // a number for this time, never 0
std::uint64_t efficiencies();  // changes when a country works out anew how efficiently it builds
constexpr std::size_t kRegions = 1024;
std::size_t region_of(const void* state);  // below kRegions; different regions may share a number
std::uint64_t changes_in(std::size_t region);
}

namespace v3mac::after_order {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
bool few();  // whether orders are being checked on this thread, and only a few of them
}

namespace v3mac::legitimacy {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::migration_lookup {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::profession_cap {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::goal_turns {  // which goals of the AI have their turn
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::objectives {  // what the AI may aim for in each region
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::communities {  // the community of a culture in a state
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::dependents {  // hands dependents to other people of the state
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::battle_units {  // hands battle_units to other people of the state
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::unit_number {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::merge_support {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::pop_set {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::dead_pop {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::day_lists {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::migration_sort {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::migration_scan {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::movement_predict {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::queue_valid {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::db_access {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::ship_usage {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::yield {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void start();
void report();
}

namespace v3mac::route_memo {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
std::uint64_t thought();  // a new number for each AI goal this thread thinks about, 0 in between
}

namespace v3mac::votes {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::journal_find {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::script_checks {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::pop_orders {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::law_memo {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::migration_table {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::map_pace {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::gui_counts {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::hidden_routes {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::balance {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::load_guard {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::read_ahead {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
void start();
}

namespace v3mac::load_rest {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::sound_guard {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::army_power {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
std::uint64_t batch();  // the same number while one group of units is being moved or raised, 0 otherwise
}

namespace v3mac::naval {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::unit_count {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::unit_supply {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::ship_stats {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::unit_modifier {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::supply_path {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
struct Seas {
    std::uint64_t serial = 0;  // the same as before: every way at sea costs what it did; 0: not known
    const std::int32_t* states = nullptr;  // of the provinces
    std::size_t provinces = 0;
};
Seas seas(const void* manager);
}

namespace v3mac::workforce {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::merge_target {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::lookups {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::goal_split {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::lobbies {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::neighbours {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::model_list {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::migrant_sort {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::home_seas {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}
namespace v3mac::journal_scan {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::sea_distance {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::path_reach {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::state_trades {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::substitution {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::save_test {
extern bool as_shipped;  // tests write some saves the way the game does, to compare
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::token_write {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::save_zip {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::save_join {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::save_later {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::wake {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
void start();
}

namespace v3mac::portrait_test {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}

namespace v3mac::gfx_census {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
void start();
}

namespace v3mac::heap_census {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
void start();
}

namespace v3mac::diag {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}
namespace v3mac::buy_package {
void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks);
void report();
}
