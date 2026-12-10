// Maps whose values are object handles. The value type is the form the code
// generator emits for a user-defined object: one 32-bit object ID into an
// arena that the generated code owns, -1 meaning na, with an is_na overload
// beside it. The handle also carries the nested map_reference_value type that
// declares it a reference (include/pineforge/map.hpp), so a map checkpoint
// keeps which object each key refers to, while the arena checkpoints the
// objects themselves, each once.
//
// Red on the base: before the map took reference values into its checkpoint,
// this file does not compile. The map's Snapshot accepts primitive values
// only (its static assertion fails for this value type), and snapshot() and
// restore() are not declared for it. That compile failure is this test's
// red; the file is written as it must be after the change.
//
// Each row prints "<row>: <what it compared>". A failed comparison prints
// "FAIL <row>: <what differed>" and the test exits 1.
#include <pineforge/map.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace {

// The handle the code generator emits for one user-defined type, with the
// declaration that makes it a map reference value.
struct Level {
    std::int32_t __pf_id = -1;
    using map_reference_value = void;
};

inline bool is_na(const Level& value) { return value.__pf_id < 0; }

// The objects behind the handles, as the generated arena holds them: one
// record per object, addressed by its ID. Its checkpoint copies each record
// once, so a field written after the checkpoint comes back and an object made
// after it is gone.
struct Record {
    double price = 0.0;
    std::int64_t touches = 0;
};

struct Arena {
    std::vector<Record> records;

    Level make(double price) {
        records.push_back(Record{price, 0});
        return Level{static_cast<std::int32_t>(records.size() - 1)};
    }
    Record& at(Level handle) {
        return records.at(static_cast<std::size_t>(handle.__pf_id));
    }
    std::size_t size() const { return records.size(); }
    std::vector<Record> snapshot() const { return records; }
    void restore(const std::vector<Record>& saved) { records = saved; }
};

using LevelMap = pineforge::PineMap<std::string, Level>;

// What the generated checkpoint keeps for this state: the map's own snapshot
// (std::nullopt for an na map, as the generated checkpoint holds it) and the
// arena's records.
struct ScriptState {
    std::optional<LevelMap::Snapshot> levels;
    std::vector<Record> objects;
};

int failures = 0;

void expect(bool condition, const char* row, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s: %s\n", row, what);
        ++failures;
    }
}

void row_put_get_remove_copy() {
    const char* row = "put_get_remove_copy";
    std::printf("%s: put of a new key returns na; get returns the object ID put; "
                "put over a key returns the object it held; remove returns the "
                "removed object and drops the key; copy() holds the same object "
                "IDs in a separate map\n",
                row);
    Arena arena;
    const Level first = arena.make(1.5);
    const Level second = arena.make(2.5);
    auto map = LevelMap::new_();

    expect(is_na(map.put("a", first)), row, "put of a new key did not return na");
    expect(map.get("a").__pf_id == first.__pf_id, row,
           "get(a) is not the object put under a");
    expect(map.put("a", second).__pf_id == first.__pf_id, row,
           "put over a did not return the object a held");
    expect(map.get("a").__pf_id == second.__pf_id, row,
           "get(a) is not the object put last under a");
    map.put("b", first);
    expect(map.remove("a").__pf_id == second.__pf_id, row,
           "remove(a) did not return the object a held");
    expect(!map.contains("a") && map.size() == 1, row, "remove(a) left a in the map");
    expect(is_na(map.remove("a")), row, "remove of a missing key did not return na");
    expect(is_na(map.get("a")), row, "get of a missing key did not return na");

    auto copied = map.copy();
    expect(copied.get("b").__pf_id == first.__pf_id, row,
           "the copy does not hold the object b refers to");
    arena.at(copied.get("b")).price = 9.5;
    expect(arena.at(map.get("b")).price == 9.5, row,
           "a field written through the copy is not read through the original");
    copied.remove("b");
    expect(map.contains("b") && !copied.contains("b"), row,
           "a removal from the copy changed the original map");
    expect(arena.size() == 2, row, "put, remove or copy made or dropped an object");
}

void row_shared_object_alias() {
    const char* row = "shared_object_alias";
    std::printf("%s: two keys put with one object hold the same object ID, and a "
                "field written through one key is read through the other\n",
                row);
    Arena arena;
    const Level shared = arena.make(10.0);
    auto map = LevelMap::new_();
    map.put("a", shared);
    map.put("b", shared);

    expect(map.get("a").__pf_id == map.get("b").__pf_id, row,
           "a and b do not hold the same object ID");
    arena.at(map.get("a")).price = 11.0;
    arena.at(map.get("a")).touches += 1;
    expect(arena.at(map.get("b")).price == 11.0, row,
           "a price written through a is not read through b");
    expect(arena.at(map.get("b")).touches == 1, row,
           "a count written through a is not read through b");
    expect(arena.size() == 1, row, "one object under two keys became two objects");
}

void row_checkpoint_rollback() {
    const char* row = "checkpoint_rollback";
    std::printf("%s: a checkpoint, then a key re-pointed, an entry removed, an entry "
                "added and a shared object's field written; the rollback restores the "
                "keys, which object each key refers to and every field as of the "
                "checkpoint, with a and b still one object\n",
                row);
    Arena arena;
    const Level x = arena.make(10.0);
    const Level y = arena.make(20.0);
    const Level z = arena.make(30.0);
    auto map = LevelMap::new_();
    map.put("a", x);
    map.put("b", x);
    map.put("c", y);
    map.put("d", z);

    // The bar's committed state, taken as the generated checkpoint takes it.
    ScriptState committed{map.snapshot(), arena.snapshot()};
    const std::size_t objects_at_checkpoint = arena.size();

    // The bar is calculated again and changes the state.
    map.put("c", x);                       // c re-pointed from y to x
    map.remove("d");                       // an entry removed
    map.put("e", arena.make(40.0));        // an entry added, with a new object
    arena.at(map.get("b")).price = 99.0;   // the shared object written through b
    arena.at(y).touches = 7;               // an object no key refers to any more
    expect(arena.at(map.get("a")).price == 99.0 && arena.at(map.get("c")).price == 99.0,
           row, "before the rollback, a and c do not read the write through b");

    // The rollback restores the committed state.
    map.restore(*committed.levels);
    arena.restore(committed.objects);

    expect((map.keys() == std::vector<std::string>{"a", "b", "c", "d"}), row,
           "the keys are not those of the checkpoint in their insertion order");
    expect(!map.contains("e") && map.size() == 4, row,
           "the entry added after the checkpoint is still in the map");
    expect(map.get("a").__pf_id == x.__pf_id && map.get("b").__pf_id == x.__pf_id, row,
           "a and b do not refer to the object they held at the checkpoint");
    expect(map.get("c").__pf_id == y.__pf_id, row,
           "c does not refer to the object it held at the checkpoint");
    expect(map.get("d").__pf_id == z.__pf_id, row,
           "d does not refer to the object it held at the checkpoint");
    expect(arena.at(map.get("a")).price == 10.0 && arena.at(map.get("b")).price == 10.0,
           row, "the shared object's field is not its value at the checkpoint");
    expect(arena.at(map.get("c")).price == 20.0 && arena.at(map.get("c")).touches == 0,
           row, "the fields of c's object are not their values at the checkpoint");
    expect(arena.at(map.get("d")).price == 30.0, row,
           "the field of d's object is not its value at the checkpoint");
    expect(arena.size() == objects_at_checkpoint, row,
           "the rollback left another number of objects than the checkpoint held");

    // a and b are still one object: a write through a is read through b.
    arena.at(map.get("a")).touches = 3;
    expect(map.get("a").__pf_id == map.get("b").__pf_id &&
               arena.at(map.get("b")).touches == 3,
           row, "after the rollback a and b are no longer one object");
}

} // namespace

int main() {
    row_put_get_remove_copy();
    row_shared_object_alias();
    row_checkpoint_rollback();
    if (failures != 0) {
        std::fprintf(stderr, "test_map_object_handles: %d comparison(s) failed\n", failures);
        return 1;
    }
    return 0;
}
