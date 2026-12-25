#include <pineforge/native_calendar.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A live run can hear of a day off or of a short day only when its bars stay away.
// With that day on its list it has to go on as the run that it was. So a listed day
// is in the hash of the state from the first bar of a later trading day on, and not
// before. The digest of the settings alone names every listed day at once. The dates
// and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// January 2001 in UTC: the 8th and the 15th are Mondays. The market trades from 10:00
// to 16:00, Monday to Friday.
constexpr Stamp hour = 3'600'000;
constexpr Stamp at(int date, int open) {
    return (native_calendar::native_civil_days(2001, 1, date) * 24 + open) * hour;
}

struct Listed {
    const char* name;
    int date;
    const char* hours;  // its own ones, or none for a day off
    Stamp counts;       // the first bar whose hash holds it, or 0
};

const Listed days[] = {
    {"a day off after the last bar", 16, nullptr, 0},
    {"a short day, up to its own last bar", 15, "1000-1200", 0},
    {"a day off before the last bar's day", 13, nullptr, at(15, 10)},
    {"a day with hours of its own before the last bar's day", 12, "1000-1600", at(15, 10)},
};

// Friday can open at 08:00 by its own hours, in the run with the day and in the one without it.
// The usual hours say which day a bar counts for here, so Thursday lasts until 10:00.
const Listed before_early_friday{"a day before one that opens early", 11, "1000-1600", at(12, 10)};

class Chart final : public source::PineStrategyHost {
    void on_source_bar(const Bar&) override {
        // In and out, so that the state moves with every bar.
        if (live_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }
};

// Thursday the 11th is history. Friday and two bars of Monday arrive live.
constexpr std::size_t history = 6;
std::vector<Bar> tape(bool early_friday) {
    std::vector<Bar> bars;
    for (const int date : {11, 12, 15})
        for (int open = early_friday && date == 12 ? 8 : 10; open < (date == 15 ? 12 : 16); ++open) {
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price + 2, price - 1, price + 1, 10, at(date, open)});
        }
    return bars;
}

// The hash after the history's last bar and after every live bar.
std::vector<std::uint64_t> hashes(const std::vector<Bar>& bars, const std::string& country, const Listed* day) {
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("1000-1600");
    if (!country.empty()) chart.set_syminfo_string("country", country);
    if (bars[history].timestamp == at(12, 8)) chart.add_session_correction(20010112, "0800-1600");
    if (day && day->hours) chart.add_session_correction(20010100 + day->date, day->hours);
    else if (day) chart.add_session_holiday(20010100 + day->date);
    std::vector<std::uint64_t> all;
    bool taken = chart.stream_begin(bars.data(), static_cast<int>(history), "60", "60");
    if (taken) all.push_back(chart.stream_state_hash());
    for (auto i = history; taken && i < bars.size(); ++i) {
        taken = chart.stream_push_bar(bars[i]);
        if (taken) all.push_back(chart.stream_state_hash());
    }
    if (!taken) {
        std::cerr << "FAIL " << (day ? day->name : "nothing listed") << ": expected every bar to be taken, got '"
                  << chart.last_error() << "'\n";
        all.clear();
    }
    return all;
}

bool check(const std::vector<Bar>& bars, const std::string& country, const Listed& day,
           const std::vector<std::uint64_t>& plain) {
    const auto listed = hashes(bars, country, &day);
    if (plain.empty() || listed.empty()) return false;
    for (std::size_t i = 0; i < plain.size(); ++i) {
        const auto time = bars[history - 1 + i].timestamp;
        const bool counts = day.counts && time >= day.counts;
        if ((listed[i] != plain[i]) == counts) continue;
        std::cerr << "FAIL " << day.name << (country.empty() ? "" : ", with a country") << ", bar of " << time
                  << ": expected " << (counts ? "another" : "the same") << " hash as without the day, got "
                  << listed[i] << " beside " << plain[i] << '\n';
        return false;
    }
    return true;
}

bool settings_name_every_day() {
    NativeRunSpec none, off, shorter;
    off.session_holidays = {20010116};
    shorter.session_corrections = {{20010116, "1000-1200"}};
    const auto plain = native_run_spec_digest(none);
    if (native_run_spec_digest(off) != plain && native_run_spec_digest(shorter) != plain
        && native_run_spec_digest(off) != native_run_spec_digest(shorter)) return true;
    std::cerr << "FAIL digest of the settings: expected another one for a day off and for a short day\n";
    return false;
}
}  // namespace

int main() {
    const auto bars = tape(false), early = tape(true);
    bool ok = settings_name_every_day();
    for (const std::string country : {"", "US"}) {
        const auto plain = hashes(bars, country, nullptr);
        for (const auto& day : days) ok &= check(bars, country, day, plain);
        ok &= check(early, country, before_early_friday, hashes(early, country, nullptr));
    }
    return ok ? 0 : 1;
}
