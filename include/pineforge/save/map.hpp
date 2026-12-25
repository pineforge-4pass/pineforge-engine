#pragma once
// For the engine's own use: these names can change with any version.
//
// Maps. A map is saved by its pairs, in the order in which they came in. Where
// they lie in the store of the run is not saved.
#include <pineforge/map.hpp>
#include <pineforge/save/value.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace pineforge::save {

template<class K, class V>
struct MapKind {
    using Map = PineMap<K, V>;
    using Handle = HandleKind<Map>;

    // Hears what a map tells of itself: how many pairs, the pairs, and behind a
    // mark the most pairs it may have, if that is not what the run gives every map.
    struct Listener {
        int numbers = 0;
        std::uint64_t pairs = 0, limit = 0;   // the limit: one more than it may have
        void u(std::uint64_t number) {
            ++numbers;
            if (numbers == 1) pairs = number;
            if (numbers == 3) limit = number + 1;
        }
    };

    static void write(Writer& out, const Map& map) {
        if (!Handle::write_name(out, map)) return;
        // The reader needs the limit ahead of the pairs, so the map is asked twice.
        Listener told;
        map.hash_into(told, [](Listener&, const K&) {}, [](Listener&, const V&) {});
        out.number(told.limit);
        out.number(told.pairs);
        map.hash_into(told, [&out](Listener&, const K& key) { save::write(out, key); },
                      [&out](Listener&, const V& value) { save::write(out, value); });
    }
    static void read(Reader& in, Map& map) {
        if (Handle::read_name(in, map)) return;
        const auto limit = in.number<std::uint64_t>();
        map = limit ? Map::new_(limit - 1, true) : Map::new_();
        Handle::share(in, map);
        const std::size_t count = in.count();
        for (std::size_t i = 0; i < count; ++i) {
            K key = blank<K>();
            save::read(in, key);
            V value = blank<V>();
            save::read(in, value);
            map.put(std::move(key), std::move(value));
        }
        if (static_cast<std::uint64_t>(map.size()) != count)
            throw Refused("the saved state holds a key of a map twice");
    }
};
template<class K, class V>
struct Kind<PineMap<K, V>> : MapKind<K, V> {};

// The maps of a script take texts as keys. These have their lines and their code in
// src/source/save_pine_map.cpp. A map with values of the script's own types adds the line for it.
using MapOfNumbers = PineMap<std::string, double>;
using MapOfInts = PineMap<std::string, int>;
using MapOfTimes = PineMap<std::string, std::int64_t>;
using MapOfFlags = PineMap<std::string, bool>;
using MapOfTexts = PineMap<std::string, std::string>;
PF_SAVED_APART(MapOfNumbers);
PF_SAVED_APART(MapOfInts);
PF_SAVED_APART(MapOfTimes);
PF_SAVED_APART(MapOfFlags);
PF_SAVED_APART(MapOfTexts);

} // namespace pineforge::save
