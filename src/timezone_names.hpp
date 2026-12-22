#pragma once

#include <algorithm>
#include <iterator>
#include <string_view>

namespace pineforge::tz_util {

struct ZoneName {
    std::string_view brief, full;
};

// The English names of a time zone. A zone that keeps no daylight saving time
// has the same names twice.
struct ZoneNames {
    std::string_view zone;
    ZoneName standard, daylight;
};

// In the order of their bytes, for the binary search.
inline constexpr ZoneNames zone_name_table[] = {
    {"America/New_York", {"EST", "Eastern Standard Time"}, {"EDT", "Eastern Daylight Time"}},
    {"Asia/Kolkata", {"IST", "India Standard Time"}, {"IST", "India Standard Time"}},
    {"Etc/UTC", {"UTC", "Coordinated Universal Time"}, {"UTC", "Coordinated Universal Time"}},
};

// Null for a zone that has no name of its own, such as an offset from UTC.
inline const ZoneNames* zone_names(std::string_view zone) {
    const auto end = std::end(zone_name_table);
    const auto found = std::lower_bound(std::begin(zone_name_table), end, zone,
        [](const ZoneNames& row, std::string_view wanted) { return row.zone < wanted; });
    return found != end && found->zone == zone ? found : nullptr;
}

} // namespace pineforge::tz_util
