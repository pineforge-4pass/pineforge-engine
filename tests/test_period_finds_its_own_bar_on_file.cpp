#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A week or a month that is over shows the prices of its own bar on file, also where the hours open it ahead of that
// bar. With 1000-1800:3456|1100F2-1500F2,1100F1-1500F1,1000-1800:2 a Monday opens on the Saturday before at 11:00.
//
// A Friday off can trade for that Monday, from 11:00 on as well. If it is the first of the month, the file's bar of the
// month begins with it at 11:00, and the hours would open it at 10:00. And nobody has to trade on the weekend: then the
// file's week and month begin on the Monday itself. In none of these cases the bar in front is meant, whether the days
// are on file, too, or not.
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "1000-1800:3456|1100F2-1500F2,1100F1-1500F1,1000-1800:2";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int last_day = 199;
constexpr int begins_april = 91, begins_june = 151;  // a Monday and a Friday

struct Scene {
    const char* name;
    int off;    // a Friday off that trades for the Monday, or none
    bool told;  // whether the run knows of it
    int quiet;  // a Monday on whose weekend nobody trades, or none
    bool days;  // whether the days are on file, too
};
constexpr Scene scenes[]{
    {"a month that begins with a day off that was told", begins_june, true, -1, false},
    {"a month that begins with a day off that was told, days on file", begins_june, true, -1, true},
    {"a month that begins with a day off that nobody told, days on file", begins_june, false, -1, true},
    {"nobody trades on the weekend", -1, false, begins_april, false},
    {"nobody trades on the weekend, days on file", -1, false, begins_april, true},
};

struct Row {
    Bar bar;
    int day;  // for which it trades
};

Bar bar_at(int on, int time, double price) {
    return {price, price, price, price, 1, ((january + on) * 1440 + time) * minute};
}

std::vector<Row> hourly(const Scene& scene) {
    std::vector<Row> rows;
    const auto add = [&](int day, int on, int from, int until) {
        for (int hour = from; hour < until; ++hour)
            rows.push_back({bar_at(on, hour * 60, static_cast<double>(rows.size() + 1)), day});
    };
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4 || day == scene.off) continue;  // Monday is 0
        if (day % 7 == 0 && day != scene.quiet)
            for (int on = day - 3; on < day; ++on)
                if (on == scene.off || on >= day - 2) add(day, on, 11, 15);
        add(day, day, 10, 18);
    }
    return rows;
}

const std::vector<std::string> asked{"1W", "1M"};
int period_of(std::size_t unit, int day) {
    return unit == 2 ? day : unit ? native_calendar::native_civil_date(january + day).month : day / 7;
}
double price_of(std::size_t unit, int period) { return 10'000.0 * static_cast<double>(unit + 1) + period; }

// The weeks, the months or, as the third unit, the days, each stamped where it opens.
std::vector<Bar> file_of(const std::vector<Row>& rows, std::size_t unit) {
    std::vector<Bar> file;
    int before = -1;
    for (const Row& row : rows) {
        const int period = period_of(unit, row.day);
        if (period == before) continue;
        before = period;
        file.push_back(row.bar);
        file.back().open = file.back().high = file.back().low = file.back().close = price_of(unit, period);
    }
    return file;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<double>> shown;  // by the requests on each chart bar

    explicit Script(const Scene& scene) : known_(asked.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        const auto date = native_calendar::native_civil_date(january + scene.off);
        if (scene.told) add_session_holiday(static_cast<std::int32_t>(date.year * 10000 + date.month * 100 + date.day));
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t unit = 0; unit < asked.size(); ++unit)
            register_security_eval(static_cast<int>(unit), asked[unit], input_tf_, false, false);
    }
    void evaluate_security(int unit, const Bar& bar, bool complete) override {
        if (complete) known_[static_cast<std::size_t>(unit)] = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(known_); }

private:
    std::vector<double> known_;
};

bool check(const Scene& scene) {
    const auto rows = hourly(scene);
    std::vector<Bar> bars;
    for (const Row& row : rows) bars.push_back(row.bar);
    Script script(scene);
    bool taken = true;
    for (std::size_t unit = 0; unit < (scene.days ? 3 : asked.size()); ++unit) {
        const auto file = file_of(rows, unit);
        const auto tf = unit < asked.size() ? asked[unit] : std::string("1D");
        taken = script.set_native_security_feed(tf, file.data(), static_cast<int>(file.size())) && taken;
    }
    script.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!taken || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "FAIL [" << scene.name << "]: " << script.shown.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t unit = 0; unit < asked.size(); ++unit) {
        // What is over with the last row depends on the ones that aren't there.
        for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
            const int its = period_of(unit, rows[i].day), over = its - (its == period_of(unit, rows[i + 1].day));
            const auto want = price_of(unit, over);
            if (over < period_of(unit, 0) || script.shown[i][unit] == want) continue;
            std::cerr << "FAIL [" << scene.name << "] " << asked[unit] << " on chart bar " << i + 1 << " of day "
                      << rows[i].day << ": expected " << want << ", got " << script.shown[i][unit] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) ok &= check(scene);
    return ok ? 0 : 1;
}
