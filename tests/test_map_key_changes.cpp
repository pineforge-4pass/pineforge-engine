#include <pineforge/map.hpp>

#include <cassert>
#include <string>
#include <vector>

using Map = pineforge::PineMap<std::string, int>;

static void test_changes_follow_the_map_id() {
    auto map = Map::new_();
    auto held = map;
    const auto start = held.key_version();
    map.put("a", 10);
    assert(held.key_version() == start + 1);
    map.put("a", 20);
    map.remove("missing");
    held.check_key_version(start + 1);
    assert(held.get("a") == 20);

    auto copy = map.copy();
    const auto copied = copy.key_version();
    auto keys = map.keys();
    map.remove("a");
    map.put("a", 30);
    // Even the same keys and size cannot hide a removal and reinsertion.
    assert(held.key_version() == start + 3);
    assert(keys == std::vector<std::string>{"a"});
    copy.check_key_version(copied);
    map = copy;
    map.clear();
    assert(copy.key_version() == copied + 1);
    map.clear();
    copy.check_key_version(copied + 1);
    held.check_key_version(start + 3);
}

static void test_put_all_counts_only_new_keys() {
    auto target = Map::new_();
    target.put("a", 10);
    const auto before = target.key_version();
    auto source = Map::new_();
    source.put("a", 77);
    target.put_all(source);
    target.put_all(target);
    target.check_key_version(before);
    assert(target.get("a") == 77);

    source.put("b", 20);
    source.put("c", 30);
    const auto original = source.key_version();
    target.put_all(source);
    assert(target.key_version() == before + 2);
    source.check_key_version(original);
    target.clear();
    assert(target.key_version() == before + 3);
}

static void test_refused_insertion_leaves_version_alone() {
    auto full = Map::new_(1);
    full.put("a", 10);
    const auto before = full.key_version();
    try {
        full.put("b", 20);
        assert(false);
    } catch (const pineforge::MapCapacityError&) {
        full.check_key_version(before);
    }
}

static void test_stop_on_next_pair() {
    auto map = Map::new_();
    map.put("a", 10);
    map.put("b", 20);
    const auto before = map.key_version();
    map.remove("a");
    try {
        map.check_key_version(before);
        assert(false);
    } catch (const pineforge::MapIterationError& error) {
        // TradingView's map iteration error, without an installed bar.
        assert(std::string(error.code) == "RE10057");
        assert(error.bar_index == -1);
        assert(std::string(error.what()) ==
               "Error before the first bar: Cannot modify a map while iterating over its "
               "key-value pairs with a `for...in` loop. Loop through a `copy()` of the map "
               "or its `keys()` array, or use a `for` or `while` loop instead.");
    }
}

int main() {
    test_changes_follow_the_map_id();
    test_put_all_counts_only_new_keys();
    test_refused_insertion_leaves_version_alone();
    test_stop_on_next_pair();
}
