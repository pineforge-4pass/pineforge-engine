#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A week and a month close with their last day that trades. With 2000-0400,0900-1500:23456 a Monday opens on Friday's
// evening. Behind days off it can have hours of its own, such as 2000F5-0400F4,0900-1500: it opens on the Wednesday
// then, and so the Thursday and the Friday between are off, although nobody has told the run of them. The week in front
// of it, and a month that ends with it, close on that Wednesday, and not on a day that has no time left. If the chart
// has a bar for that week or that month, no request shows a price of the Monday in it.
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "2000-0400,0900-1500:23456";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int wednesday = 86, monday = 91, last_day = 199;                 // 28 March and 2 April

bool trades(int day) { return day % 7 < 5 && (day <= wednesday || day >= monday); }

const std::vector<std::string> units{"1D", "1W", "1M"};
int period_of(std::size_t unit, int day) {
    return unit == 0 ? day : unit == 1 ? day / 7 : native_calendar::native_civil_date(january + day).month;
}
double price_of(std::size_t unit, int period) { return 10'000.0 * static_cast<double>(unit) + period + 1; }

struct Period {
    int first, last;  // its days that trade
    Bar bar;
};
// All bars of one length, each stamped where its first day opens: on the evening of the last day in front of that.
std::vector<Period> bars_of(std::size_t unit) {
    std::vector<Period> bars;
    int before = -3;
    for (int day = 0; day <= last_day; ++day) {
        if (!trades(day)) continue;
        if (bars.empty() || period_of(unit, bars.back().first) != period_of(unit, day)) {
            const auto price = price_of(unit, period_of(unit, day));
            bars.push_back({day, day, {price, price, price, price, 1, ((january + before) * 1440 + 1200) * minute}});
        }
        bars.back().last = before = day;
    }
    return bars;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<double>> shown;  // by the requests on each chart bar
    std::vector<Stamp> closes;               // when its week and its month close

    Script() : known_(units.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        add_session_correction(20350402, "2000F5-0400F4,0900-1500");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t unit = 0; unit < units.size(); ++unit)
            register_security_eval(static_cast<int>(unit), units[unit], input_tf_, false, false);
    }
    void evaluate_security(int unit, const Bar& bar, bool complete) override {
        if (complete) known_[static_cast<std::size_t>(unit)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        shown.push_back(known_);
        for (const std::string unit : {"W", "M"})
            closes.push_back(pine_time_close(current_bar_.timestamp, unit, "", "", script_tf_, syminfo_.timezone,
                                             syminfo_.session));
    }

private:
    std::vector<double> known_;
};

bool check(std::size_t chart) {
    const auto rows = bars_of(chart);
    std::vector<Bar> bars;
    for (const Period& row : rows) bars.push_back(row.bar);
    Script script;
    bool taken = true;
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        if (unit == chart) continue;
        std::vector<Bar> file;
        for (const Period& one : bars_of(unit)) file.push_back(one.bar);
        taken = script.set_native_security_feed(units[unit], file.data(), static_cast<int>(file.size())) && taken;
    }
    script.run(bars.data(), static_cast<int>(bars.size()), units[chart], units[chart]);
    if (!taken || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "FAIL [chart " << units[chart] << "]: " << script.shown.size() << " chart bars of " << rows.size()
                  << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto fail = [&](std::size_t bar) -> std::ostream& {
        ok = false;
        return std::cerr << "FAIL [chart " << units[chart] << "] on the bar up to day " << rows[bar].last << ": ";
    };
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        // What is over with the last row depends on the ones that aren't there.
        for (std::size_t i = 0; unit != chart && i + 1 < rows.size(); ++i) {
            const int its = period_of(unit, rows[i].last), over = its - (its == period_of(unit, rows[i + 1].first));
            const auto want = price_of(unit, over);
            if (over < period_of(unit, 0) || script.shown[i][unit] == want) continue;
            fail(i) << units[unit] << " shows " << script.shown[i][unit] << ", expected " << want << '\n';
            break;
        }
        // Each bar of a chart of days lies in one week and in one month.
        for (std::size_t i = 0; chart == 0 && unit > 0 && i < rows.size(); ++i) {
            int last = rows[i].last;
            for (int day = last + 1; period_of(unit, day) == period_of(unit, rows[i].last); ++day)
                if (trades(day)) last = day;
            const auto want = ((january + last) * 1440 + 900) * minute, got = script.closes[2 * i + unit - 1];
            if (got == want) continue;
            fail(i) << units[unit] << " closes " << (got - want) / minute << " minutes behind day " << last << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (std::size_t chart = 0; chart < units.size(); ++chart) ok &= check(chart);
    return ok ? 0 : 1;
}
