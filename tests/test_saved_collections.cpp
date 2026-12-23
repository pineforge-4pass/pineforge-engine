// Maps and matrices come back with all that is in them, and two names of one map
// are two names of one map again.
#include "saved_and_played_on.hpp"

#include <pineforge/save/map.hpp>
#include <pineforge/save/matrix.hpp>
#include <pineforge/save/window.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace saved_test {

// An object of a script is a number into the store of its type.
struct Object {
    using map_reference_value = void;
    std::int32_t number = -1;
};
inline bool is_na(const Object& object) { return object.number < 0; }

using MapOfObjects = pineforge::PineMap<std::string, Object>;

// The variables of a script: some of them name the same map or matrix.
struct Script {
    pineforge::save::MapOfNumbers first, second, other;
    std::vector<pineforge::save::MapOfNumbers> list;
    pineforge::NumericMatrix cells, same_cells;
    pineforge::Series<Object> history{3};
    MapOfObjects none;
};

} // namespace saved_test

namespace pineforge::save {

PF_SAVED(saved_test::Object, number);
PF_SAVED(saved_test::MapOfObjects, storage_);
PF_SAVED(GenericMatrix<saved_test::Object>, storage_);
PF_SAVED(Series<saved_test::Object>, buf);
PF_SAVED(saved_test::Script, first, second, other, list, cells, same_cells, history, none);

} // namespace pineforge::save

namespace {

using namespace saved_test;
namespace save = pineforge::save;

// Pairs come and go in the map and in the one that was loaded from it.
template<class Map, class Make>
void map_of(const std::string& what, Make make) {
    const auto change = [&make](Map& map, int from) {
        for (int i = from; i < from + 200; ++i) map.put("key " + std::to_string(i * 7 % 300), make(i));
        for (int i = from; i < from + 200; i += 3) map.remove("key " + std::to_string(i));
        map.put(std::string(100, 'k'), make(from));
    };
    Map map = Map::new_(), loaded = Map::new_();
    loaded.put("old", make(1));
    load(bytes_of(map), loaded);
    expect(!loaded.is_na() && loaded.size() == 0, "an empty map of " + what);
    for (const int from : {0, 50, 220}) {
        change(map, from);
        load(bytes_of(map), loaded);
        expect(bytes_of(loaded) == bytes_of(map) && loaded.size() == map.size() && loaded.size() > 100,
               "a map of " + what);
        expect(bytes_of(loaded.get("key 101")) == bytes_of(map.get("key 101")), "a pair of a map of " + what);
        change(loaded, from + 100);
        change(map, from + 100);
        expect(bytes_of(loaded) == bytes_of(map), "a map of " + what + " that goes on");
    }
    load(bytes_of(Map()), loaded);
    expect(loaded.is_na(), "no map of " + what);
}

void maps() {
    map_of<save::MapOfNumbers>("numbers", [](int i) { return i % 5 ? i / 8.0 : pineforge::na<double>(); });
    map_of<save::MapOfInts>("whole numbers", [](int i) { return i % 5 ? -i : pineforge::na<int>(); });
    map_of<save::MapOfTimes>("times", [](int i) { return std::int64_t{1700000000000} + i; });
    map_of<save::MapOfFlags>("yes and no", [](int i) { return i % 3 == 0; });
    map_of<save::MapOfTexts>("texts", [](int i) { return std::string(static_cast<std::size_t>(i % 90), 'x'); });
    map_of<MapOfObjects>("objects", [](int i) { return Object{i % 5 - 1}; });

    auto small = save::MapOfInts::new_(2), loaded = save::MapOfInts::new_();
    small.put("a", 1);
    small.put("b", 2);
    load(bytes_of(small), loaded);
    loaded.put("b", 3);
    bool full = false;
    try {
        loaded.put("c", 4);
    } catch (const pineforge::MapCapacityError&) {
        full = true;
    }
    expect(full && loaded.size() == 2, "the most pairs that a map may have");

    save::Writer twice;
    twice.number(std::uint64_t{1});
    twice.number(std::uint64_t{0});
    twice.count(2);
    for (int i = 0; i < 2; ++i) {
        twice.text("a");
        twice.number(i);
    }
    expect(refuses(twice.bytes(), loaded), "a key that comes twice");
}

template<class Matrix, class Make>
void matrix_of(const std::string& what, Make make) {
    const std::vector<std::pair<int, int>> shapes{{3, 4}, {1, 1}, {0, 0}, {0, 3}, {3, 0}, {40, 50}};
    for (const auto& [rows, columns] : shapes) {
        const auto at = "a matrix of " + what + ", " + std::to_string(rows) + " by " + std::to_string(columns);
        auto matrix = Matrix::new_(rows, columns, make(1)), loaded = Matrix::new_(2, 2, make(2));
        for (int i = 0; i < rows * columns; i += 2) matrix.set(i / columns, i % columns, make(i));
        load(bytes_of(matrix), loaded);
        expect(loaded.rows() == rows && loaded.columns() == columns && bytes_of(loaded) == bytes_of(matrix), at);
        std::vector<decltype(make(1))> row;
        for (int i = 0; i < columns; ++i) row.push_back(make(i));
        loaded.add_row(rows, row);
        matrix.add_row(rows, row);
        expect(bytes_of(loaded) == bytes_of(matrix), at + ", that goes on");
    }
    auto none = Matrix::new_(1, 1, make(1));
    load(bytes_of(Matrix()), none);
    expect(none.is_na(), "no matrix of " + what);
}

void matrices() {
    using pineforge::GenericMatrix;
    const auto number = [](int i) { return i % 5 ? i / 8.0 : pineforge::na<double>(); };
    matrix_of<pineforge::NumericMatrix>("numbers", number);
    matrix_of<GenericMatrix<double>>("numbers in the other form", number);
    matrix_of<GenericMatrix<int>>("whole numbers", [](int i) { return -i; });
    matrix_of<GenericMatrix<std::int64_t>>("times", [](int i) { return std::int64_t{1700000000000} + i; });
    matrix_of<GenericMatrix<bool>>("yes and no", [](int i) { return i % 3 == 0; });
    matrix_of<GenericMatrix<std::string>>("texts", [](int i) {
        return std::string(static_cast<std::size_t>(i % 90), 'x');
    });
    matrix_of<GenericMatrix<Object>>("objects", [](int i) { return Object{i % 5 - 1}; });

    for (const int rows : {-1, 2, std::numeric_limits<int>::max()}) {
        save::Writer large;
        large.number(std::uint64_t{1});
        large.number(rows);
        large.number(rows);
        large.number(1.5);
        auto matrix = pineforge::NumericMatrix::new_(1, 1);
        expect(refuses(large.bytes(), matrix), "more cells of a matrix than there are");
    }
}

void names() {
    Script script, loaded;
    script.first = script.second = save::MapOfNumbers::new_();
    script.other = script.first.copy();
    script.list = {script.other, save::MapOfNumbers(), script.first};
    script.cells = script.same_cells = pineforge::NumericMatrix::new_(2, 2, 1.5);
    for (int i = 0; i < 5; ++i) script.history.push(Object{i});
    script.first.put("a", 1);
    load(bytes_of(script), loaded);
    expect(bytes_of(loaded) == bytes_of(script), "variables that share");

    loaded.second.put("b", 2);
    loaded.other.put("c", 3);
    loaded.same_cells.set(1, 1, 7);
    expect(loaded.first.get("b") == 2 && loaded.list[2].get("b") == 2 && !loaded.first.contains("c"),
           "two names of one map");
    expect(loaded.list[0].get("c") == 3 && !loaded.list[0].contains("b") && loaded.list[1].is_na(),
           "a copy of the map");
    expect(loaded.cells.get(1, 1) == 7 && loaded.cells.get(0, 0) == 1.5, "two names of one matrix");
    expect(script.first.size() == 1 && script.cells.get(1, 1) == 1.5, "the saved variables stay as they are");
    expect(loaded.history[0].number == 4 && loaded.history[2].number == 2 && loaded.none.is_na(),
           "a history of objects");
}

} // namespace

int main() {
    maps();
    matrices();
    names();
    std::printf("%d failures\n", failures);
    return failures != 0;
}
