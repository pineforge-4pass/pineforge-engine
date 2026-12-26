#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Each date opens on the evening of the trading date before it. Behind a Thursday and a Friday off the Monday does so
// on Wednesday's evening, in the week before its own. On a chart of days a script asks for the week or the month, and
// the exchange has only its days on file, or its days and its months. So the run makes the week of these days. That
// Monday belongs to its own week then, and Wednesday, the last day of this one, shows Wednesday's close and not
// Monday's, which nobody knows yet. A Wednesday off on the first of May does the same to the month.
//
// The run is told the days off, or these and the hours of the dates behind them. The months on file carry the date on
// which they open, and that can be one of the month before. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp first_date = on(3, 4), last_date = on(6, 28);
constexpr Stamp days_off[]{on(4, 4), on(4, 5), on(5, 1)};
constexpr const char* hours = "1500-0500,0845-1345";

bool trades(Stamp date) {
    return (date + 3) % 7 < 5 && std::find(std::begin(days_off), std::end(days_off), date) == std::end(days_off);
}
Stamp behind(Stamp date) {
    do ++date;
    while (!trades(date));
    return date;
}
Stamp before(Stamp date) {
    do --date;
    while (!trades(date));
    return date;
}
Stamp period(Stamp date, char unit) {
    return unit == 'W' ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
}

struct Script final : source::PineStrategyHost {
    std::string unit;
    double shown = 0;
    std::vector<double> read;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, unit, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown = bar.close;
    }
    void on_source_bar(const Bar&) override { read.push_back(shown); }
};

bool check(char unit, bool months, bool own_hours) {
    std::vector<Bar> days, on_file;  // the k-th date trades at 100 + k
    std::vector<double> expected;
    double over = 0;  // the close of the last week or month that is over. None is before the first one
    for (Stamp date = first_date; date <= last_date; date = behind(date)) {
        const double price = 100 + static_cast<double>(days.size());
        const Stamp evening = before(date), opens = (evening * 1440 + 15 * 60) * minute;
        const bool begins = days.empty() || period(date, 'M') != period(evening, 'M');
        days.push_back({price, price, price, price, 1, opens});
        if (begins) on_file.push_back({price, price, price, price, 0, evening * 1440 * minute});
        on_file.back().high = on_file.back().close = price;
        on_file.back().volume += 1;
        // The data begin inside March. A month that isn't whole has no close.
        const bool whole = period(date, unit) != period(first_date, unit)
            || period(before(first_date), unit) != period(first_date, unit);
        if (whole && period(behind(date), unit) != period(date, unit)) over = price;
        expected.push_back(over);
    }

    Script script;
    script.unit = std::string("1") + unit;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours);
    bool taken = true;
    for (const int date : {20300404, 20300405, 20300501}) taken = script.add_session_holiday(date) && taken;
    if (own_hours)
        taken = script.add_session_correction(20300408, "1500F5-0500F4,0845-1345")
            && script.add_session_correction(20300502, "1500F2-0500F1,0845-1345") && taken;
    taken = script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())) && taken;
    if (months) taken = script.set_native_security_feed("1M", on_file.data(), static_cast<int>(on_file.size())) && taken;
    if (taken) script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");

    const std::string name = std::string("a request for ") + unit + " beside days" + (months ? " and months" : "")
        + " on file, told the days off" + (own_hours ? " and the hours behind them" : "");
    if (!taken || !script.last_error().empty() || script.read.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << expected.size() << " chart bars and no error, got "
                  << script.read.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (script.read[i] == expected[i] || (!expected[i] && script.read[i] < 100)) continue;
        std::cerr << "FAIL " << name << ", chart bar " << i + 1 << ": expected the close " << expected[i] << ", got "
                  << script.read[i] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    // A month with its own bar on file has nothing to do with the days.
    for (const bool own_hours : {false, true})
        for (const auto& [unit, months] : {std::pair{'W', false}, {'W', true}, {'M', false}})
            ok &= check(unit, months, own_hours);
    return ok ? 0 : 1;
}
