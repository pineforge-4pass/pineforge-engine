#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The bars of a chart of weeks or months can come ready-made. With 2000F-1900:3456|2000F3-2359F3,0700-1900:2 each day
// opens on the evening before its date, a Monday on Friday's evening, and behind days off on the evening in front of
// them. If nobody has told the run that the last days of a week are off, the hours let its bar last up to the Friday,
// and the Monday has opened by then. But the next bar says by its stamp where it opens, and there the one before is
// over. So no request shows a price of that Monday in it. By the hours the next bar would end with that Friday, too,
// a day behind its opening. It goes on up to the one behind it, and at its end a request shows its own last day.
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "2000F-1900:3456|2000F3-2359F3,0700-1900:2";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int last_day = 199;

// Off are a Friday in the middle of a month, and a Thursday with the Friday behind it, the last two weekdays of March.
bool trades(int day) { return day % 7 < 5 && day != 46 && day != 87 && day != 88; }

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

    Script() : known_(units.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t unit = 0; unit < units.size(); ++unit)
            register_security_eval(static_cast<int>(unit), units[unit], input_tf_, false, false);
    }
    void evaluate_security(int unit, const Bar& bar, bool complete) override {
        if (complete) known_[static_cast<std::size_t>(unit)] = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(known_); }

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
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        if (unit == chart) continue;
        // What is over with the last row depends on the ones that aren't there.
        for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
            const int its = period_of(unit, rows[i].last), over = its - (its == period_of(unit, rows[i + 1].first));
            const auto want = price_of(unit, over);
            if (over < period_of(unit, 0) || script.shown[i][unit] == want) continue;
            std::cerr << "FAIL [chart " << units[chart] << "] " << units[unit] << " on the bar that ends with day "
                      << rows[i].last << ": expected " << want << ", got " << script.shown[i][unit] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    const bool weeks = check(1), months = check(2);
    return weeks && months ? 0 : 1;
}
