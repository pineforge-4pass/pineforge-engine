#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A list of all trading days can open a day later than usual, and the exchange's own daily bar of it can carry another
// stamp: the usual opening, the listed one, or that of the regular hours, which can come first if the rows before it
// are missing. "Bars installed for this timeframe with strategy_set_native_security_feed go first" (docs/pages/mtf.md),
// so a request for "D" that is made while the script runs has the prices of that bar, as one in the script's text has
// them: on a chart of days, and on one of two days that opens with this day.
//
// The rows are of half an hour, from 6 to 18 o'clock, and the exchange's bars hold those from 9 to 15. The k-th row
// trades at k. Date 3 opens at half past eight by the list. Where date 2 does so, too, date 3 still has its own bar and
// not that of the day before. The dates, the hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr double exchange_volume = 1000;  // no bar of the run's rows has as much
constexpr int late_date = 3, late_opening = 510;
constexpr int opening = 360, regular_opening = 540, regular_close = 900, close = 1080;

// A minute of a date. Date 0 is a Monday, 6 January 2031.
constexpr Stamp at(int date, int minutes) {
    return ((native_calendar::native_civil_days(2031, 1, 6) + date) * 1440 + minutes) * 60'000;
}

// The first and the last row of a bar, and a star for the exchange's prices.
std::string rows_of(const Bar& bar) {
    return std::to_string(static_cast<int>(bar.open)) + '-' + std::to_string(static_cast<int>(bar.close))
        + (bar.volume >= exchange_volume ? "*" : "");
}

struct Script final : source::PineStrategyHost {
    struct Read {
        std::string ahead, plain;  // with lookahead and without it
    };
    std::vector<Read> reads;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        std::string shown = "nothing";

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) { shown = rows_of(bar); }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0600-1800:23456");
        runtime_contexts().enable_history();
    }

private:
    std::string made(bool ahead) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({ahead ? 1u : 2u, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("D", ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).shown;
    }
    void on_source_bar(const Bar&) override {
        const auto ahead = made(true);
        reads.push_back({ahead, made(false)});
    }
};

// `first_row`: that of the late date, in minutes. `stamp`: that of the exchange's bar for this date. The other bars are
// stamped at their opening, and beside a stamp at the regular opening they have that one, too. `two`: whether the date
// before it is as late.
bool check(int days_in_a_bar, int first_row, int stamp, bool two = false) {
    std::vector<Bar> rows, days;
    SessionDates list;
    for (int date = 0; date < 26; ++date) {
        if (date % 7 > 4) continue;
        const bool late = date == late_date || (two && date == late_date - 1);
        list.emplace_back(at(date, late ? late_opening : opening), at(date, close));
        if (date > 11) continue;
        double first = 0, last = 0;
        for (int minutes = late ? first_row : opening; minutes < close; minutes += 30) {
            const auto k = static_cast<double>(rows.size() + 1);
            if (minutes == regular_opening) first = k;
            if (minutes == regular_close - 30) last = k;
            rows.push_back({k, k, k, k, 1, at(date, minutes)});
        }
        const bool own_stamp = late || stamp == regular_opening;
        days.push_back({first, last, first, last, exchange_volume, at(date, own_stamp ? stamp : opening)});
    }
    Script script;
    const bool ready = script.set_syminfo_string("session_kind", "extended")
        && script.set_syminfo_string("extended_hours", "0600-1800:23456") && script.set_symbol_calendar(list)
        && script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    const std::string chart = std::to_string(days_in_a_bar) + "D";
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "30", chart);
    const auto clock = [](int minutes) { return std::to_string(minutes / 60) + (minutes % 60 ? ":30" : ":00"); };
    const std::string name = "chart " + chart + ", first row at " + clock(first_row)
        + ", the exchange's bar stamped at " + clock(stamp) + (two ? ", behind another late date" : "");
    // Two days are counted from 1 January. So the chart bars hold the dates 1 and 2, then 3 and 4, and so on.
    const std::size_t place = days_in_a_bar == 1 ? late_date : 1, last_of_it = days_in_a_bar == 1 ? late_date : 4;
    if (!ready || !script.last_error().empty() || script.reads.size() <= place) {
        std::cerr << "NOT COMPARED [" << name << "]: expected more than " << place
                  << " chart bars without an error, got " << script.reads.size() << ", '" << script.last_error()
                  << "'\n";
        return false;
    }
    const auto& read = script.reads[place];
    const std::string ahead = rows_of(days[late_date]), plain = rows_of(days[last_of_it]);
    if (read.ahead == ahead && read.plain == plain) return true;
    std::cerr << "FAIL [" << name << "], the chart bar that opens with the late date: expected the rows " << ahead
              << " with lookahead and " << plain << " without it, got " << read.ahead << " and " << read.plain << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int first_row : {late_opening, regular_opening}) {
        for (const int stamp : {opening, late_opening, regular_opening}) ok &= check(1, first_row, stamp);
        // On a chart of two days one that is stamped behind the chart bar's opening isn't shown with lookahead yet.
        for (const int stamp : {opening, late_opening}) ok &= check(2, first_row, stamp);
    }
    ok &= check(1, regular_opening, regular_opening, true);
    return ok ? 0 : 1;
}
