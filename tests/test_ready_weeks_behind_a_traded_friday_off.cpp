#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Hours in several entries open a Monday on its Saturday. The Friday in front of one is a holiday, and nobody has told
// the run. The exchange trades on it for some hours and counts them for that Monday, so the Monday's day, its week and
// its month begin with the Friday. By the hours the Friday lies in the week and in the month before.
//
// On a chart whose weeks or months come ready-made a request shows nothing of the next one all the same:
// - The chart can be stamped by dates and the files at openings. A bar on file that opens with the Friday isn't over
//   with it, and the week or the month that ends in front of it doesn't show it.
// - The week that opens with the Friday goes on up to the next one. If nobody trades on the weekend in between, that
//   one opens on its Monday, and files by dates have this Monday from its Saturday on.
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "1000-2000:3456|1100F2-1500F2,1100F1-1500F1,1000-2000:2";
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp hour = 3'600'000;
constexpr Stamp from = on(5, 31), until = on(11, 28);  // from the Saturday that opens June
constexpr Stamp holiday = on(8, 29), quiet = on(9, 6);  // the last Friday in August, and the Saturday behind its Monday

int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // 0 is a Monday
Stamp period(Stamp date, char unit) {
    return unit == 'D' ? date : unit == 'W' ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
}

struct Row { Bar bar; Stamp date; };  // of the date for which the exchange counts it

// The k-th hour trades at 100 + k.
std::vector<Row> rows() {
    std::vector<Row> all;
    for (Stamp today = from; today <= until; ++today) {
        if (today == quiet || today == quiet + 1) continue;
        const int which = weekday(today);
        const bool few = which > 4 || today == holiday;
        for (int at = few ? 11 : 10; at < (few ? 15 : 20); ++at) {
            const double price = 100 + static_cast<double>(all.size());
            all.push_back({{price, price, price, price, 1, (today * 24 + at) * hour},
                           today == holiday ? today + 3 : which > 4 ? today + 7 - which : today});
        }
    }
    return all;
}

// The exchange's bars of that length, moved by `apart` as those of another seller. `ends` gets the last row of each.
std::vector<Bar> bars(const std::vector<Row>& all, char unit, bool by_date, double apart,
                      std::vector<std::size_t>* ends = nullptr) {
    std::vector<Bar> made;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto& [row, date] = all[i];
        if (!i || period(date, unit) != period(all[i - 1].date, unit)) {
            made.push_back(row);
            made.back().open += apart;
            made.back().low += apart;
            made.back().volume = 0;
            if (by_date) made.back().timestamp = (unit == 'W' ? date - weekday(date) : date) * 24 * hour;
            if (ends) ends->push_back(i);
        }
        made.back().high = made.back().close = row.close + apart;
        made.back().volume += 1;
        if (ends) ends->back() = i;
    }
    return made;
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

// The chart has the stamps that the files don't have.
bool check(char chart, char unit, bool files_by_date, double apart) {
    const auto all = rows();
    std::vector<std::size_t> ends;
    const auto ready = bars(all, chart, !files_by_date, 0, &ends);
    Script script;
    script.asked = std::string("1") + unit;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours);
    bool taken = true;
    for (const char which : {'D', 'W', 'M'}) {
        const auto file = bars(all, which, files_by_date, apart);
        taken = taken && script.set_native_security_feed(std::string("1") + which, file.data(),
                                                         static_cast<int>(file.size()));
    }
    const auto timeframe = std::string("1") + chart;
    if (taken) script.run(ready.data(), static_cast<int>(ready.size()), timeframe, timeframe);

    const std::string name = std::string("a request for ") + unit + " on a ready chart of " + chart
        + (files_by_date ? " at its openings beside files by date" : " by date beside files at their openings")
        + (apart != 0 ? " with other prices" : "");
    if (!taken || !script.last_error().empty() || script.read.size() != ready.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << ready.size() << " chart bars and no error, got "
                  << script.read.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    double over = 0;  // the close of the last requested bar that is over with the chart bar
    std::size_t row = 0;
    for (std::size_t i = 0; i < ready.size(); ++i) {
        for (; row <= ends[i]; ++row)
            if (row + 1 == all.size() || period(all[row + 1].date, unit) != period(all[row].date, unit))
                over = all[row].bar.close + apart;
        if (script.read[i] == over) continue;
        std::cerr << "FAIL " << name << ", chart bar " << i + 1 << ": expected the close " << over << ", got "
                  << script.read[i] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const double apart : {0.0, 0.25}) {
        for (const char unit : {'D', 'W'}) {
            ok &= check('W', unit, true, apart);
            ok &= check('W', unit, false, apart);
        }
        for (const char unit : {'D', 'W', 'M'}) ok &= check('M', unit, false, apart);
    }
    return ok ? 0 : 1;
}
