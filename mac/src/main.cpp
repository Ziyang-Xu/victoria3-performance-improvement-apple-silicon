#include "features.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <string>
#include <unistd.h>

namespace v3mac {

// arm64 slice of Steam 1.15.3 (build 27028128)
const std::uint8_t kGameUuid[16] = {0x4C, 0xCF, 0x8C, 0xCB, 0x47, 0x65, 0x33, 0x0C,
                                    0xA3, 0x04, 0x46, 0x36, 0x88, 0x8A, 0x65, 0x58};
namespace {

struct Feature {
    const char* name;
    void (*collect)(std::vector<Symbol>&, std::vector<Hook>&);
    void (*report)();
    void (*start)() = nullptr;     // called once the hooks are in place
    const char* opt_in = nullptr;  // for tests: on if this variable is set, whatever V3PERF_OFF says
    bool on = false;
};
Feature features[] = {
    {"ship_queue", ship_queue::collect, ship_queue::report},
    {"goods", goods::collect, goods::report},
    {"prestige_cost", prestige_cost::collect, prestige_cost::report},
    {"sol_modifiers", sol_modifiers::collect, sol_modifiers::report},
    {"pop_strength", pop_strength::collect, pop_strength::report},
    {"votes", votes::collect, votes::report},
    {"movement_support", movement_support::collect, movement_support::report},
    {"merge_order", merge_order::collect, merge_order::report},
    {"hire_room", hire_room::collect, hire_room::report},
    {"goods_pool", goods_pool::collect, goods_pool::report},
    {"journal_find", journal_find::collect, journal_find::report},  // before invest, which keeps its answers
    {"invest", invest::collect, invest::report},
    {"invest_parallel", invest_parallel::collect, invest_parallel::report},
    {"order_memo", order_memo::collect, order_memo::report},  // before queue_valid, which looks at who calls
    {"legitimacy", legitimacy::collect, legitimacy::report},
    {"migration_lookup", migration_lookup::collect, migration_lookup::report},
    {"profession_cap", profession_cap::collect, profession_cap::report},
    {"unit_number", unit_number::collect, unit_number::report},
    {"goal_turns", goal_turns::collect, goal_turns::report},
    {"objectives", objectives::collect, objectives::report},
    {"dependents", dependents::collect, dependents::report},
    {"battle_units", battle_units::collect, battle_units::report},
    {"communities", communities::collect, communities::report},
    {"pop_set", pop_set::collect, pop_set::report},
    {"merge_support", merge_support::collect, merge_support::report},
    {"dead_pop", dead_pop::collect, dead_pop::report},
    {"day_lists", day_lists::collect, day_lists::report},
    {"migration_sort", migration_sort::collect, migration_sort::report},
    {"migration_table", migration_table::collect, migration_table::report},  // migration_scan hooks the same function and must run first
    {"migration_scan", migration_scan::collect, migration_scan::report},
    {"movement_predict", movement_predict::collect, movement_predict::report},
    {"queue_valid", queue_valid::collect, queue_valid::report},
    {"after_order", after_order::collect, after_order::report},  // tells queue_valid how much there is to do
    {"db_access", db_access::collect, db_access::report},
    {"ship_usage", ship_usage::collect, ship_usage::report},
    {"supply_path", supply_path::collect, supply_path::report},  // path_reach looks first
    {"merge_target", merge_target::collect, merge_target::report},
    {"workforce", workforce::collect, workforce::report},
    {"migrant_sort", migrant_sort::collect, migrant_sort::report},
    {"model_list", model_list::collect, model_list::report},
    {"home_seas", home_seas::collect, home_seas::report},
    {"journal_scan", journal_scan::collect, journal_scan::report},
    {"buy_package", buy_package::collect, buy_package::report},
    {"need_pack", need_pack::collect, need_pack::report},
    {"food_info", food_info::collect, food_info::report},
    {"pop_ahead", pop_ahead::collect, pop_ahead::report},
    {"pop_money", pop_money::collect, pop_money::report},
    {"sea_distance", sea_distance::collect, sea_distance::report},  // asks supply_path whether the network has changed
    {"neighbours", neighbours::collect, neighbours::report},  // watches provinces too, after supply_path
    {"goal_split", goal_split::collect, goal_split::report},
    {"lobbies", lobbies::collect, lobbies::report},
    {"lookups", lookups::collect, lookups::report},
    {"path_reach", path_reach::collect, path_reach::report},
    {"route_memo", route_memo::collect, route_memo::report},
    {"pop_orders", pop_orders::collect, pop_orders::report},
    {"named_links", named_links::collect, named_links::report},
    {"script_checks", script_checks::collect, script_checks::report},
    {"law_memo", law_memo::collect, law_memo::report},  // needs route_memo for its thought()
    {"unit_supply", unit_supply::collect, unit_supply::report},
    {"unit_modifier", unit_modifier::collect, unit_modifier::report},
    {"ship_stats", ship_stats::collect, ship_stats::report},
    {"modifier_add", modifier_add::collect, modifier_add::report},
    {"flag_strings", flag_strings::collect, flag_strings::report},
    {"naval", naval::collect, naval::report},
    {"army_power", army_power::collect, army_power::report},
    {"unit_count", unit_count::collect, unit_count::report},
    {"state_trades", state_trades::collect, state_trades::report},
    {"substitution", substitution::collect, substitution::report},
    {"token_write", token_write::collect, token_write::report},
    {"save_join", save_join::collect, save_join::report},
    {"save_zip", save_zip::collect, save_zip::report},
    {"save_later", save_later::collect, save_later::report},  // needs to see a file before save_zip does
    {"balance", balance::collect, balance::report},
    {"load_guard", load_guard::collect, load_guard::report},
    {"read_ahead", read_ahead::collect, read_ahead::report, read_ahead::start},
    {"load_rest", load_rest::collect, load_rest::report},
    {"sound_guard", sound_guard::collect, sound_guard::report},
    {"pace", pace::collect, pace::report, pace::start},
    {"frame_pace", frame_pace::collect, frame_pace::report},  // these two need pace for its idle()
    {"gui_pace", gui_pace::collect, gui_pace::report},
    {"map_pace", map_pace::collect, map_pace::report},
    {"gui_counts", gui_counts::collect, gui_counts::report},
    {"hidden_routes", hidden_routes::collect, hidden_routes::report},
    {"yield", yield::collect, yield::report, yield::start},
    {"wake", wake::collect, wake::report, wake::start},
    {"portrait_test", portrait_test::collect, portrait_test::report, nullptr, "V3PERF_TEST_PORTRAIT"},
    {"save_test", save_test::collect, save_test::report, nullptr, "V3PERF_TEST_SAVE"},
    {"gfx_census", gfx_census::collect, gfx_census::report, gfx_census::start, "V3PERF_GFX_MEMORY"},
    {"heap_census", heap_census::collect, heap_census::report, heap_census::start, "V3PERF_HEAP"},
    {"diag", diag::collect, diag::report, nullptr, "V3PERF_DIAG"},
};

void* reporter(void*) {
    pthread_setname_np("v3perf-report");
    for (;;) {
        sleep(10);
        for (const auto& f : features)
            if (f.on && (counters || f.opt_in)) f.report();
    }
}

__attribute__((constructor)) void start() {
    char path[4096];
    std::uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size)) return;
    const char* name = std::strrchr(path, '/');
    if (std::strcmp(name ? name + 1 : path, "victoria3")) return;  // inherited by a child process
    if (!uuid_matches()) return log("inactive reason=game_build_mismatch");
    std::vector<Symbol> symbols;
    std::vector<Hook> hooks;
    std::string names;
    decide_counting();  // before the loop below edits the environment
    const char* every = std::getenv("V3PERF_SHADOW");
    const std::string shadow = every ? every : "";
    for (auto& f : features) {
        if (!(f.on = f.opt_in ? std::getenv(f.opt_in) != nullptr : !listed("V3PERF_OFF", f.name, false))) continue;
        const bool checks = !shadow.empty() && listed("V3PERF_SHADOW_ONLY", f.name, true);
        if (checks) setenv("V3PERF_SHADOW", shadow.c_str(), 1);
        else unsetenv("V3PERF_SHADOW");
        f.collect(symbols, hooks);
        names += names.empty() ? "" : ",";
        names += f.name;
    }
    if (names.empty()) return log("inactive reason=all_features_off");
    if (!resolve(symbols)) return log("inactive reason=missing_symbols");
    for (auto& h : hooks) h.target = *static_cast<void**>(h.target);
    if (!install(hooks.data(), hooks.size())) return log("inactive reason=hook_failed");
    log("active features=%s hooks=%zu", names.c_str(), hooks.size());
    for (const auto& f : features)
        if (f.on && f.start) f.start();
    if (!counters && std::none_of(std::begin(features), std::end(features), [](const Feature& f) { return f.on && f.opt_in; })) return;
    pthread_t thread;
    if (!pthread_create(&thread, nullptr, reporter, nullptr)) pthread_detach(thread);
}

} // namespace
} // namespace v3mac
