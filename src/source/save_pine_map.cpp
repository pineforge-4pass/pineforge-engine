// What saves and loads the maps of a strategy (include/pineforge/save/map.hpp).
#include <pineforge/save/map.hpp>

namespace pineforge::save {

PF_SAVED(MapOfNumbers, storage_);
PF_SAVED(MapOfInts, storage_);
PF_SAVED(MapOfTimes, storage_);
PF_SAVED(MapOfFlags, storage_);
PF_SAVED(MapOfTexts, storage_);

PF_NEVER_SAVED(MapOfNumbers::Storage, "where a map lies; its pairs bring it back");
PF_NEVER_SAVED(MapOfNumbers::EntryRoot, "where a map lies; its pairs bring it back");
PF_NEVER_SAVED(MapOfNumbers::IndexRoot, "where a map lies; its pairs bring it back");
PF_NEVER_SAVED(MapOfNumbers::Located, "a place in a map, gone with the call that looked for it");
PF_NEVER_SAVED(MapOfNumbers::Snapshot, "what a calculation goes back to; no save comes in between");
PF_NEVER_SAVED(detail::MapHeader, "where a map lies; its pairs bring it back");
PF_NEVER_SAVED(detail::MapLinks, "where a map lies; its pairs bring it back");
PF_NEVER_SAVED(detail::MapStringRep, "where a text of a map lies; its pairs bring it back");
using LinesOfAMap = detail::MapReadCache<int, int>;
PF_NEVER_SAVED(LinesOfAMap, "read lines, filled again by reading");
PF_NEVER_SAVED(LinesOfAMap::Entry, "read lines, filled again by reading");
PF_NEVER_SAVED(detail::MapImage, "the keys or values that a call gives out; a script keeps them as a list");
PF_NEVER_SAVED(detail::MapSequence<int>, "the keys or values that a call gives out; a script keeps them as a list");
PF_NEVER_SAVED(detail::MapSequence<int>::const_iterator, "a place in a loop, gone with the loop");
PF_NEVER_SAVED(MapIterationError, "an error that ends the run, and a run that has failed is not saved");

#define PF_MAP_SAVED_HERE(Map, Value) \
    void Kind<Map>::write(Writer& out, const Map& map) { MapKind<std::string, Value>::write(out, map); } \
    void Kind<Map>::read(Reader& in, Map& map) { MapKind<std::string, Value>::read(in, map); } \
    static_assert(has_line<Map>, "the line of this map stands above")

PF_MAP_SAVED_HERE(MapOfNumbers, double);
PF_MAP_SAVED_HERE(MapOfInts, int);
PF_MAP_SAVED_HERE(MapOfTimes, std::int64_t);
PF_MAP_SAVED_HERE(MapOfFlags, bool);
PF_MAP_SAVED_HERE(MapOfTexts, std::string);

} // namespace pineforge::save
