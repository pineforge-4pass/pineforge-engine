#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A holiday's trading and the next day make one bar of a daily chart. A run that calculates at
// every tick of its history plays that bar like any other, and its report has one row for it
// that covers the smaller bars of both days. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp at(int date, int hours) {
    return (native_calendar::native_civil_days(2030, 1, date) * 24 + hours) * hour;
}

// A trading day goes from 17:00 to 16:00 and has 23 rows. The first one, Monday the 7th, opens
// on Sunday. Tuesday is a holiday with trades.
std::vector<Bar> hours_of_four_days() {
    std::vector<Bar> rows;
    for (int day = 0; day < 4; ++day)
        for (int row = 0; row < 23; ++row) {
            const double open = 100 + static_cast<double>(rows.size());
            rows.push_back({open, open + 2, open - 1, open + 1, 1, at(6 + day, 17 + row)});
        }
    return rows;
}

struct Row {
    Stamp opens, ends;
    int smaller;  // bars, with the magnifier
};
const std::vector<Row> want{{at(6, 17), at(7, 16), 23}, {at(7, 17), at(9, 16), 46}, {at(9, 17), at(10, 16), 23}};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Stamp> opens;

    Script() {
        source::PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-1600");
    }

private:
    void on_source_bar(const Bar& bar) override {
        if (opens.empty() || opens.back() != bar.timestamp) opens.push_back(bar.timestamp);
    }
};

bool check(bool all_days, bool magnified) {
    const auto name = std::string(all_days ? "all days are listed" : "the holiday is listed")
        + (magnified ? ", with the bar magnifier" : "");
    const auto rows = hours_of_four_days();
    Script script;
    const bool told = all_days
        ? script.set_symbol_calendar({{at(6, 17), at(7, 16)}, {at(7, 17), at(9, 16)}, {at(9, 17), at(10, 16)},
                                      {at(10, 17), at(11, 16)}})
        : script.add_session_holiday(20300108);
    script.run(rows.data(), static_cast<int>(rows.size()), "60", "1D", magnified);
    const auto& table = script.history_tick_coverage();
    if (!told || !script.last_error().empty() || script.opens.size() != want.size() || table.size() != want.size()) {
        std::cerr << "FAIL " << name << ": expected " << want.size() << " chart bars and as many rows, got "
                  << script.opens.size() << " and " << table.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < want.size(); ++i) {
        const auto row = table[i];
        const int smaller = magnified ? want[i].smaller : 0;
        if (script.opens[i] == want[i].opens && row.chart_open_ms == want[i].opens && row.chart_end_ms == want[i].ends
            && row.required_slots == smaller && row.actual_slots == smaller) continue;
        std::cerr << "FAIL " << name << ", bar " << i << ": expected " << want[i].opens << " to " << want[i].ends
                  << " with " << smaller << " smaller bars, got a bar at " << script.opens[i] << " and a row from "
                  << row.chart_open_ms.value_or(-1) << " to " << row.chart_end_ms.value_or(-1) << " with "
                  << row.actual_slots << " of " << row.required_slots << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool all_days : {false, true})
        for (const bool magnified : {false, true}) ok &= check(all_days, magnified);
    return ok ? 0 : 1;
}
