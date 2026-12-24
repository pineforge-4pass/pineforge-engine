#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of the exchange's own weeks has one row for each of them, so most days on file have no row beside them. That
// doesn't make a month of the first days of one that still goes on. "With lookahead off, a chart bar sees the last
// period that has ended by the chart bar's end" (docs/pages/mtf.md). So a month that begins on a Wednesday isn't over
// with the week behind it, and the chart shows the month before.
//
// The run can be told all trading days. The daily bars are stamped at midnight here, by the exchange's clock or by UTC,
// and the weeks at their openings or at their closes. Then the row of a week lies in a day of that list and the stamps
// of the days in none, and a month has one opening by the list and another one by the file. It is one month all the
// same, as in a run that is told nothing: for a request that is written in the script and for one that the script makes
// while it runs.
//
// The dates and the prices are made up. A day trades at its number, and the exchange's bar closes half a point higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// From a Monday to a Friday. Every weekday trades. October begins on a Wednesday and January on a Thursday, December on
// a Monday, and October ends with a week.
constexpr Stamp first_date = native_calendar::native_civil_days(2031, 9, 1);
constexpr Stamp last_date = native_calendar::native_civil_days(2032, 1, 30);
constexpr int week_day(Stamp date) { return static_cast<int>((date - first_date) % 7); }
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }

constexpr const char *zone = "Etc/GMT+5", *hours = "0930-1600";
constexpr int opens = 570, closes = 960;  // in minutes from the exchange's midnight, which is at 05:00 in UTC
constexpr Stamp by_clock(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * 60'000; }

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar month{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) month = bar; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<Bar, Bar>> months;  // by the week: the one written in the script and the one made

    Script() {
        set_syminfo_type("stock");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    Bar written_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "M", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) written_ = bar;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "M", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("M", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        months.emplace_back(written_, dynamic_cast<Made&>(service.published(handle)).month);
    }
};

struct Days {
    int first = 0, last = 0;  // their numbers, none for the first weeks
};

bool check(bool weeks_at_closes, bool days_by_utc, bool told) {
    std::vector<Bar> weeks, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Days> wanted;  // by the week: the last month that is over with it
    Days running{1, 0}, over;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (week_day(date) > 4) continue;
        const int number = ++running.last;
        const double price = number;
        days.push_back({price, price + 0.5, price, price + 0.5, 1, by_clock(date, days_by_utc ? -300 : 0)});
        list.emplace_back(by_clock(date, opens), by_clock(date, closes));
        if (week_day(date) == 0) weeks.push_back({price, price, price, price, 1, by_clock(date, opens)});
        if (month_of(date + (week_day(date) == 4 ? 3 : 1)) != month_of(date)) {
            over = running;
            running.first = number + 1;
        }
        if (week_day(date) != 4) continue;
        weeks.back().high = weeks.back().close = price;
        if (weeks_at_closes) weeks.back().timestamp = by_clock(date, closes);
        wanted.push_back(over);
    }
    const auto name = std::string("[weeks stamped at their ") + (weeks_at_closes ? "closes" : "openings")
        + ", days at midnight" + (days_by_utc ? " by UTC" : "") + ", " + (told ? "all trading days" : "nothing")
        + " told] ";
    Script script;
    const bool taken = script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()))
        && (!told || script.set_symbol_calendar(list));
    if (taken) script.run(weeks.data(), static_cast<int>(weeks.size()), "1W", "1W");
    if (!taken || !script.last_error().empty() || script.months.size() != weeks.size()) {
        std::cerr << "NOT COMPARED " << name << script.months.size() << " weeks, '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t week = 0; week < weeks.size(); ++week) {
        const auto& want = wanted[week];
        for (const bool made : {false, true}) {
            const Bar& got = made ? script.months[week].second : script.months[week].first;
            if (got.open == want.first && got.close == (want.last ? want.last + 0.5 : 0)) continue;
            std::cerr << "FAIL " << name << "\"M\" " << (made ? "made while the script runs" : "written in the script")
                      << ", with the week of the days " << weeks[week].open << " to " << weeks[week].close
                      << ": expected the days " << want.first << " to " << want.last << ", got " << got.open << " to "
                      << got.close << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool weeks_at_closes : {false, true})
        for (const bool days_by_utc : {false, true})
            for (const bool told : {false, true}) ok &= check(weeks_at_closes, days_by_utc, told);
    return ok ? 0 : 1;
}
