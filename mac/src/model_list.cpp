#include "model_list.hpp"
#include "features.hpp"
#include "read.hpp"
#include "runtime.hpp"
#include "split.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <vector>

// The map keeps a list of all models on it, tens of thousands. When one is taken away or put onto
// another one, as every gun is onto its ship, the game reads the whole list to find it, one entry at a
// time and to the very end. Models listed once need no search beyond the first hit; it is faster from
// the end, where the new ones are, and several entries at a time.
namespace v3mac::model_list {
namespace {

using Remove = void (*)(void* world, void* model);
Remove native;
void (*leave_tree)(void* tree, void* model, std::uint8_t which);
std::uint64_t shadow = 0;
std::atomic<std::uint64_t> calls, listed, checked, mismatched;
Split split;

constexpr std::size_t kLists[] = {0xb0, 0xc8, 0xe0}, kTree = 0x10;  // all models, and two kinds of them
constexpr std::uint8_t kBothTrees = 3;

List& list(void* world, std::size_t offset) { return *reinterpret_cast<List*>(static_cast<char*>(world) + offset); }

void take_out(List& all, List& second, List& third, const void* model) {
    if (remove(all, model)) remove(second, model), remove(third, model);
}

void ours(void* world, void* model) {
    take_out(list(world, kLists[0]), list(world, kLists[1]), list(world, kLists[2]), model);
    leave_tree(static_cast<char*>(world) + kTree, model, kBothTrees);
}

void check(void* world, void* model) {
    std::vector<const void*> copies[3];
    List lists[3];
    for (int i = 0; i < 3; ++i) {
        const auto& now = list(world, kLists[i]);
        copies[i].assign(now.items, now.items + now.count);
        lists[i] = {copies[i].data(), now.count, now.count};
    }
    take_out(lists[0], lists[1], lists[2], model);
    native(world, model);
    bool same = true;
    for (int i = 0; i < 3; ++i) {
        const auto& now = list(world, kLists[i]);
        same &= now.count == lists[i].count && std::equal(now.items, now.items + now.count, lists[i].items);
    }
    checked.fetch_add(1, std::memory_order_relaxed);
    if (!same && mismatched.fetch_add(1, std::memory_order_relaxed) < 20) log("model_list MISMATCH: %d models", lists[0].count);
}

void on_remove(void* world, void* model) {
    const auto call = calls.fetch_add(1, std::memory_order_relaxed);
    if (counting()) listed.fetch_add(static_cast<std::uint64_t>(list(world, kLists[0]).count), std::memory_order_relaxed);
    if (shadow && call % shadow == 0) return check(world, model);
    if (Split::on()) return split.run(1, [&] { native(world, model); }, [&] { ours(world, model); });
    ours(world, model);
}

} // namespace

void collect(std::vector<Symbol>& symbols, std::vector<Hook>& hooks) {
    static void* remove_at;
    symbols.push_back({"__ZN15NEntityInternal12CEntityWorld22RemoveTopLevelInstanceEPNS_15CEntityInstanceE", &remove_at});
    symbols.push_back({"__ZN15NEntityInternal15CEntityQuadTree6RemoveEPNS_15CEntityInstanceE14CSimpleBitMaskINS0_11DatasetTypeEE", reinterpret_cast<void**>(&leave_tree)});
    hooks.push_back({&remove_at, reinterpret_cast<void*>(on_remove), reinterpret_cast<void**>(&native)});
    if (const char* text = std::getenv("V3PERF_SHADOW")) shadow = std::strtoull(text, nullptr, 10);
}

void report() {
    log("model_list calls=%llu models listed=%llu, checked=%llu mismatched=%llu", calls.load(), listed.load(), checked.load(), mismatched.load());
    split.report("model_list");
}

} // namespace v3mac::model_list
