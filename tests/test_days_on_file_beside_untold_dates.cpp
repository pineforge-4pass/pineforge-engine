#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A chart of days can be run from bars that are stamped at their opening or at midnight, while the exchange's own days
// are stamped at their close. The opening prices say which bars belong together then: "if most bars of the exchange
// open at the price of another bar of the run, each takes the stamp of that one" (docs/pages/mtf.md). So does the bar
// of a date that nobody has told the run. Where a night lies in front of each day, the evening before a day off opens
// the next day that trades, and the hours put the row that is stamped there on the day off. A Saturday that trades
// counts for Monday by the hours, and its row has Monday's date. Each day still shows its own official close, and a
// week and a month end with their own last day: nothing shows the close of a later one. The dates and the prices are
// made up. An official bar opens at the price of its row and closes a quarter above the row's close.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp first = on(2, 3), last = on(4, 23);  // a Monday and a Wednesday
constexpr int evening = 1020, closes = 900;          // in minutes of the date on which a night opens and a day closes

enum Untold { a_day_off, a_saturday };
constexpr const char* names[]{"a Monday off behind the month's last day", "a Saturday that trades"};

bool trades(Untold untold, Stamp date) {
    if (untold == a_day_off && date == on(3, 3)) return false;
    return (date + 3) % 7 < 5 || (untold == a_saturday && date == on(3, 15));
}

// The number of the day, the week or the month that holds a date.
Stamp period_of(char unit, Stamp date) {
    return unit == 'D' ? date : unit == 'W' ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
}

double open_of(Stamp date) { return 100 + static_cast<double>(date - first); }  // of a row, and of the official bar
constexpr double official = 0.5;                                               // so far closes such a bar above it

// The close that a request for `asked` shows on the chart bar of `date`: with lookahead that of the period which holds
// it, else that of the last one that is over. The data end within a week and a month.
double expected(Untold untold, char asked, bool ahead, Stamp date) {
    const auto same = [&](Stamp a, Stamp b) { return period_of(asked, a) == period_of(asked, b); };
    auto end = date;
    for (auto next = date; next <= last; ++next)
        if (trades(untold, next) && same(next, date)) end = next;
    if (!ahead && asked != 'D' && (end != date || end == last)) {
        end = date;
        while (end >= first && (!trades(untold, end) || same(end, date))) --end;
        if (end < first) return 0;
    }
    return open_of(end) + official;
}

constexpr char units[]{'D', 'W', 'M'};

struct Chart final : source::PineStrategyHost {
    std::array<double, 2 * std::size(units)> now{};  // each unit without lookahead and with it
    std::vector<decltype(now)> shown;                // by chart bar

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t n = 0; n < now.size(); ++n)
            register_security_eval(static_cast<int>(n), std::string(1, units[n / 2]), input_tf_, n % 2 != 0, false);
    }
    void evaluate_security(int n, const Bar& bar, bool complete) override {
        if (complete || n % 2 != 0) now[static_cast<std::size_t>(n)] = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(now); }
};

bool check(const char* hours, Untold untold, bool at_midnight) {
    std::vector<Bar> rows, file;
    std::vector<Stamp> dates;
    Stamp before = first - 3;  // the last date that trades
    for (Stamp date = first; date <= last; ++date) {
        if (!trades(untold, date)) continue;
        const double open = open_of(date);
        const Stamp opens = at_midnight ? date * 1440 : before * 1440 + evening;
        rows.push_back({open, open + 0.25, open, open + 0.25, 1, opens * minute});
        file.push_back({open, open + official, open, open + official, 1, (date * 1440 + closes) * minute});
        dates.push_back(date);
        before = date;
    }
    Chart script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours);
    script.set_syminfo_type("futures");
    const auto name = std::string(hours) + ", rows stamped at " + (at_midnight ? "midnight" : "the opening") + ", "
        + names[untold];
    const bool taken = script.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!taken || !script.last_error().empty() || script.shown.size() != dates.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << dates.size() << " chart bars and no error, got "
                  << script.shown.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t n = 0; n < script.now.size(); ++n) {
        const char asked = units[n / 2];
        const bool ahead = n % 2 != 0;
        // Whether such a Saturday ends its week or begins the next one isn't asked here.
        if (untold == a_saturday && asked == 'W') continue;
        for (std::size_t i = 0; i < dates.size(); ++i) {
            const auto want = expected(untold, asked, ahead, dates[i]), got = script.shown[i][n];
            if (got == want) continue;
            std::cerr << "FAIL " << name << ": " << asked << (ahead ? " with lookahead" : "") << " on chart bar "
                      << i + 1 << " of " << dates.size() << ", expected " << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* const hours : {"1700-0100,0900-1500", "1700-0100,0900-1500:23456"})
        for (const auto untold : {a_day_off, a_saturday})
            for (const bool at_midnight : {false, true}) ok &= check(hours, untold, at_midnight);
    return ok ? 0 : 1;
}
