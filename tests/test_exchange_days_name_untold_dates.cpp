#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Behind a day off the next trading date can open on the evening ahead of it, as in hours with a night in front of the
// day, or where an exchange joins a holiday with that date. A daily bar with the stamp of its opening has the date of
// the day off by the hours then, and nobody has told the run. But the exchange's own days beside a chart of such bars
// (strategy_set_native_security_feed) can name the date, stamped at midnight or where each day ends. Or the bars of the
// chart name it, and the exchange's days have the openings.
//
// Such a day "belongs to the same date, and it takes the stamp that the run's bar of this date has", and "a week and a
// month go by that date" (docs/pages/mtf.md). So each chart bar shows its own official close, and a week and a month
// end with their own last day. A week that ended with Monday's bar had shown a price from the future with lookahead. As
// nothing is open, the run doesn't warn (weekday_without_bars_counted).
//
// The dates and the prices are made up. An official bar opens at the price of its row and closes a quarter above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first = on(2, 3), last = on(4, 23);  // a Monday, and a Wednesday inside a week and a month

struct Market {
    const char *hours, *zone;
    int ahead_of_utc;     // in minutes
    int evening, closes;  // in minutes of a date
    bool joins;           // whether the trading of a day off is joined with the next date, else it has none
};
constexpr Market markets[]{{"1500-0500,0845-1345", "Etc/GMT-8", 480, 900, 825, false},
                           {"1700-0100,0900-1500:23456", "UTC", 0, 1020, 900, false},
                           {"1700-1600", "Etc/GMT+6", -360, 1020, 960, true}};

enum class Stamped { opening, midnight, close };
constexpr const char* stamp_names[]{"their openings", "midnight", "their closes"};

struct Case {
    const Market& market;
    Stamped rows, file;
    std::vector<Stamp> off;
};

bool trades(const Case& run, Stamp date) {
    return weekday(date) < 5 && std::find(run.off.begin(), run.off.end(), date) == run.off.end();
}

// On which evening a date opens: on that of the last date that traded, or, if the exchange joins the days off with it,
// on the one before the first of them. Without a day off that is the one right before the date.
Stamp evening_of(const Case& run, Stamp date) {
    auto evening = date - 1;
    for (auto before = evening; !trades(run, before); --before)
        if (!run.market.joins || weekday(before) < 5) evening = before - 1;
    return evening;
}

struct Ask {
    char unit;
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};
// Those that are known before the run come first.
constexpr Ask asks[]{{'D', false, false}, {'D', true, false}, {'W', false, false}, {'W', true, false},
                     {'M', false, false}, {'M', true, false}, {'D', false, true},  {'D', true, true},
                     {'W', false, true},  {'W', true, true},  {'M', false, true},  {'M', true, true}};
constexpr std::size_t known = 6;
using Shown = std::array<double, std::size(asks)>;

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double close = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) close = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Shown> looks;  // by chart bar: the close that each request shows, 0 before its first one

    explicit Script(const Market& market) {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < known; ++i)
            register_security_eval(static_cast<int>(i), std::string(1, asks[i].unit), input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) now_[at] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t i = known; i < std::size(asks); ++i) {
            const std::string timeframe(1, asks[i].unit);
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asks[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).close;
        }
        looks.push_back(now_);
    }

    Shown now_{};
};

Stamp period_of(char unit, Stamp date) {
    return unit == 'D' ? date : unit == 'W' ? date - weekday(date) : native_calendar::native_civil_date(date).month;
}

double open_of(Stamp date) { return 100 + static_cast<double>(date - first); }  // of a row and of the official bar
double official_close(Stamp date) { return open_of(date) + 0.75; }

// The close that a request shows on the chart bar of `date`: with lookahead that of the period which holds the date,
// else that of the last one that is over.
double expected(const Case& run, const Ask& ask, Stamp date) {
    const auto same = [&](Stamp other) { return period_of(ask.unit, other) == period_of(ask.unit, date); };
    auto end = date;
    for (auto next = date; next <= last; ++next)
        if (same(next) && trades(run, next)) end = next;
    if (!ask.ahead && ask.unit != 'D' && (end != date || end == last)) {
        end = date;
        while (end >= first && (same(end) || !trades(run, end))) --end;
        if (end < first) return 0;
    }
    return official_close(end);
}

std::string text(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return std::to_string(day.day) + '.' + std::to_string(day.month) + '.';
}

bool check(const Case& run) {
    const auto& market = run.market;
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 - market.ahead_of_utc + minutes) * 60'000; };
    std::vector<Bar> rows, file;
    std::vector<Stamp> dates;
    for (auto date = first; date <= last; ++date) {
        if (!trades(run, date)) continue;
        const auto stamp = [&](Stamped how) {
            return how == Stamped::opening ? at(evening_of(run, date), market.evening)
                : at(date, how == Stamped::close ? market.closes : 0);
        };
        const auto open = open_of(date), close = open + 0.5;
        rows.push_back({open, close, open, close, 1, stamp(run.rows)});
        file.push_back({open, official_close(date), open, official_close(date), 1, stamp(run.file)});
        dates.push_back(date);
    }
    auto name = std::string("[") + market.hours + ", rows at " + stamp_names[static_cast<int>(run.rows)]
        + ", the exchange's days at " + stamp_names[static_cast<int>(run.file)] + ", off:";
    for (const auto date : run.off) name += ' ' + text(date);
    name += "] ";
    Script script(market);
    if (script.set_native_security_feed("D", file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " chart bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(asks); ++request) {
        const Ask& ask = asks[request];
        for (std::size_t bar = 0; bar < rows.size(); ++bar) {
            const auto want = expected(run, ask, dates[bar]), got = script.looks[bar][request];
            if (got == want) continue;
            std::cerr << "FAIL " << name << ask.unit << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", first on the chart bar of " << text(dates[bar])
                      << ": expected " << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    if (said.find("weekday_without_bars_counted") != std::string::npos) {
        std::cerr << "FAIL " << name << "expected no warning of a weekday without bars, got " << said << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    // A Friday, a Monday, both of one weekend, a Friday and a Monday with which a month ends, a Wednesday, five days in
    // a row, and none.
    const std::vector<std::vector<Stamp>> days_off{
        {on(3, 14)}, {on(3, 17)}, {on(3, 14), on(3, 17)}, {on(2, 28)}, {on(3, 31)}, {on(3, 12)},
        {on(3, 10), on(3, 11), on(3, 12), on(3, 13), on(3, 14)}, {}};
    constexpr std::pair<Stamped, Stamped> stamps[]{{Stamped::opening, Stamped::midnight},
                                                   {Stamped::opening, Stamped::close},
                                                   {Stamped::midnight, Stamped::opening},
                                                   {Stamped::close, Stamped::opening}};
    bool ok = true;
    for (const auto& market : markets)
        for (const auto& [rows, file] : stamps)
            for (const auto& off : days_off) ok &= check({market, rows, file, off});
    return ok ? 0 : 1;
}
