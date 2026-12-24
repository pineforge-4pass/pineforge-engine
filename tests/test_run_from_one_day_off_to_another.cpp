#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Hours can have a night ahead of the day, as 1500-0500,0845-1345. "A market can trade the night in front of a day off.
// Then it counts for the next day that trades, and this day opens there" (docs/pages/timeframes.md). A run from the
// exchange's own daily bars, with shorter ones beside them, can begin or end right behind such a day off. By a list of
// all trading days its first and its last bar hold their night and their day part all the same, like each one between
// them: with lookahead off a shorter request ends the bar with the last trades of its day part, and an array has every
// row from the night's opening on. It is the same where the run is told the days off themselves, too. The dates and the
// prices are made up: the rows of half an hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes - 480) * 60'000; }

// The first bar is a Tuesday's behind a Monday off, and the last one a Thursday's behind a Wednesday off.
constexpr Stamp first = on(1, 9), last = on(2, 15), off[]{on(1, 8), on(1, 17), on(2, 14)};
constexpr int night = 28, day_part = 10, rows_of_a_day = night + day_part;  // from 15:00 and from 8:45 on
constexpr int night_opens = 900, day_opens = 525, day_closes = 825;         // in minutes from midnight on

bool trades(Stamp date) {
    return (date + 3) % 7 < 5 && std::find(std::begin(off), std::end(off), date) == std::end(off);
}
Stamp before(Stamp date) {
    do --date;
    while (!trades(date));
    return date;
}

enum Stamped { own_close, own_midnight, utc_midnight };
constexpr const char* stamp_names[]{"their own close", "midnight of the exchange", "midnight in UTC"};
constexpr Stamp stamp_of(Stamped stamped, Stamp date) {
    return stamped == own_close ? at(date, day_closes) : stamped == own_midnight ? at(date, 0) : date * 86'400'000;
}

// The numbers of the first and the last row that a request shows.
struct Shown {
    int from = 0, to = 0;
    bool operator==(const Shown& other) const { return from == other.from && to == other.to; }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<Shown, 2>> looks;  // by chart bar: the last "60" and the array of them

    Script() {
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345");
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false, false);
        register_security_lower_tf_eval(1, "60", input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const Shown rows{static_cast<int>(bar.open), static_cast<int>(bar.close)};
        if (id == 0 && complete) now_[0] = rows;
        if (id != 1) return;
        if (security_lower_tf_sub_bar_index(id) == 0) now_[1].from = rows.from;
        now_[1].to = rows.to;
    }
    void on_source_bar(const Bar&) override { looks.push_back(now_); }

    std::array<Shown, 2> now_{};
};

bool check(Stamped stamped, bool told) {
    std::vector<Bar> days, rows;
    for (Stamp date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        const auto open = static_cast<double>(rows.size() + 1);
        for (int row = 0; row < rows_of_a_day; ++row) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1,
                            row < night ? at(before(date), night_opens + row * 30)
                                        : at(date, day_opens + (row - night) * 30)});
        }
        const auto close = static_cast<double>(rows.size());
        days.push_back({open, close, open, close, 1, stamp_of(stamped, date)});
    }
    // The list has a week more on both sides.
    SessionDates::Values listed;
    for (Stamp date = first - 7; date <= last + 7; ++date)
        if (trades(date)) listed.emplace_back(at(before(date), night_opens), at(date, day_closes));

    Script script;
    const auto name = std::string("days stamped at ") + stamp_names[stamped] + (told ? ", days off told, too" : "");
    bool taken = script.set_symbol_calendar(listed)
        && script.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), "30");
    for (const Stamp date : off) {
        const auto civil = native_calendar::native_civil_date(date);
        if (told) taken = taken && script.add_session_holiday(
            static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day));
    }
    if (taken) script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    if (!taken || !script.last_error().empty() || script.looks.size() != days.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << days.size() << " bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < days.size(); ++bar) {
        const int end = static_cast<int>(bar + 1) * rows_of_a_day;
        const Shown want[]{{end - 1, end}, {end - rows_of_a_day + 1, end}};
        for (const std::size_t request : {std::size_t{0}, std::size_t{1}}) {
            const auto& got = script.looks[bar][request];
            if (got == want[request]) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] " << (request ? "the array of \"60\"" : "\"60\"") << " on bar "
                      << bar + 1 << " of " << days.size() << ": expected the rows " << want[request].from << " to "
                      << want[request].to << ", got " << got.from << " to " << got.to << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Stamped stamped : {own_close, own_midnight, utc_midnight})
        for (const bool told : {false, true}) ok &= check(stamped, told);
    return ok ? 0 : 1;
}
