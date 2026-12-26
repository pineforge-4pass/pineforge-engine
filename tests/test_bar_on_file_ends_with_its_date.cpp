#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

// Hours in several entries open a Monday on its Saturday. The Friday in front of one is a holiday, and nobody has told
// the run. The exchange trades on it for some hours and counts them for that Monday, so its days on file have no bar
// for the Friday. The bar of Thursday ends with Thursday all the same, and so does the month, whose last day that is.
// The bar that opens with the holiday isn't over before the Monday is.
//
// So beside files by date the month is over with its last hour, and not a day before. And on a chart of days that the
// run joins from hours the holiday is a chart bar of its own that doesn't show Monday's close yet. The hours, the dates
// and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "1000-2000:3456|1100F2-1500F2,1100F1-1500F1,1000-2000:2";
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp hour = 3'600'000;
constexpr Stamp from = on(5, 28), until = on(10, 31), holiday = on(8, 1);  // a Wednesday and two Fridays

int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // 0 is a Monday
Stamp period(Stamp date, char unit) {
    return unit == 'D' ? date : unit == 'W' ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
}

// `day` is the date by the hours, which a chart of days goes by. `date` is the one for which the exchange counts it.
struct Row { Bar bar; Stamp day, date; };

// The k-th hour trades at 100 + k.
std::vector<Row> rows() {
    std::vector<Row> all;
    for (Stamp today = from; today <= until; ++today) {
        const int which = weekday(today);
        const bool few = which > 4 || today == holiday;
        const Stamp day = which > 4 ? today + 7 - which : today;
        for (int at = few ? 11 : 10; at < (few ? 15 : 20); ++at) {
            const double price = 100 + static_cast<double>(all.size());
            all.push_back({{price, price, price, price, 1, (today * 24 + at) * hour}, day,
                           today == holiday ? today + 3 : day});
        }
    }
    return all;
}

struct Script final : source::PineStrategyHost {
    std::string asked;
    double shown = 0;
    std::vector<double> read;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown = bar.close;
    }
    void on_source_bar(const Bar&) override { read.push_back(shown); }
};

// `other`: the files come from a seller with other openings than the exchange's, so that no price ties a bar to a row.
bool check(const std::string& chart, char unit, bool by_date, bool other) {
    const auto all = rows();
    std::map<char, std::vector<Bar>> files;
    for (const char which : {'D', 'W', 'M'})
        for (std::size_t i = 0; i < all.size(); ++i) {
            auto& file = files[which];
            const auto& [row, day, date] = all[i];
            if (!i || period(date, which) != period(all[i - 1].date, which)) {
                file.push_back(row);
                if (by_date) file.back().timestamp = (which == 'W' ? date - weekday(date) : date) * 24 * hour;
                if (other) file.back().open -= 0.25, file.back().low -= 0.25;
                file.back().volume = 0;
            }
            file.back().high = file.back().close = row.close;
            file.back().volume += 1;
        }
    std::vector<Bar> hourly;
    std::vector<double> expected;
    double over = 0;  // the close of the last requested bar that is over
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto& [row, day, date] = all[i];
        hourly.push_back(row);
        const bool last = i + 1 == all.size();
        // The prices begin within a month. That one isn't whole and shows nothing.
        if ((last || period(all[i + 1].date, unit) != period(date, unit))
            && (unit == 'D' || period(date, unit) != period(all[0].date, unit))) over = row.close;
        if (chart == "60" || last || all[i + 1].day != day) expected.push_back(over);
    }

    Script script;
    script.asked = std::string("1") + unit;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours);
    bool taken = true;
    for (const auto& [which, file] : files)
        taken = taken && script.set_native_security_feed(std::string("1") + which, file.data(),
                                                         static_cast<int>(file.size()));
    if (taken) script.run(hourly.data(), static_cast<int>(hourly.size()), "60", chart);

    const std::string name = std::string("a request for ") + unit + " on a chart of " + chart + " beside files "
        + (by_date ? "by date" : "at their openings") + (other ? " with other openings" : "");
    if (!taken || !script.last_error().empty() || script.read.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << expected.size() << " chart bars and no error, got "
                  << script.read.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (script.read[i] == expected[i]) continue;
        std::cerr << "FAIL " << name << ", chart bar " << i + 1 << ": expected the close " << expected[i] << ", got "
                  << script.read[i] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool other : {false, true}) {
        ok &= check("60", 'M', true, other);
        ok &= check("1D", 'M', true, other);
        ok &= check("1D", 'D', false, other);
    }
    return ok ? 0 : 1;
}
