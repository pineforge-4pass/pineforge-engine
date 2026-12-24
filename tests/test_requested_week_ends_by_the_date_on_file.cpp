#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Behind days off a day can open on the evening ahead of them. If nobody told the run of these, a stamp at that
// opening has the date of the first of them, while one at midnight or at the close names the day itself." So beside a
// chart of days stamped at their openings the exchange's own days can name such a date, "and a week and a month go by
// that date" (docs/pages/mtf.md). One that begins with this day has its opening for `time`, and time() of the bar's
// own timeframe says the same. It ends with its own last trading day for time_close and time_tradingday, because
// "inside a request every word of the time and of the session speaks of the requested bar" (the same page). By that
// evening alone the hours gave it the times of the week or the month before.
//
// A weekday off that nobody told counts for the end of its own week and month: these have the last trading day "that
// the hours and the run's lists give" (the same page). The dates and the prices are made up. Each date has its number
// for a price, so the close of a requested bar tells the last date in it.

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

struct Case {
    const Market& market;
    bool at_midnight;  // whether the exchange's days are stamped there, else where each one ends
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
constexpr Ask asks[]{{'W', false, false}, {'W', true, false}, {'M', false, false}, {'M', true, false},
                     {'W', false, true},  {'W', true, true},  {'M', false, true},  {'M', true, true}};
constexpr std::size_t known = 4;

// What the script reads in a requested bar.
struct Read {
    Stamp last_date;  // of its rows, by the price
    Stamp time, own_time, close, trading_day;
};

using Take = std::function<void(source::PineRuntimeSecurityCursor&, const Bar&, bool)>;

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Take take;

    Made(source::PineRuntimeSecurityCursor made, Take reads) : cursor(std::move(made)), take(std::move(reads)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { take(cursor, bar, complete); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::array<std::vector<Read>, std::size(asks)> reads;

    explicit Script(const Market& market) : market_(market) {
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
        read(static_cast<std::size_t>(id), bar, complete);
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t i = known; i < std::size(asks); ++i) {
            const std::string timeframe(1, asks[i].unit);
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asks[i].ahead, false, false),
                    [this, i](source::PineRuntimeSecurityCursor& cursor, const Bar& bar, bool complete) {
                        const source::PineRuntimeSecurityScope scope(*this, cursor);
                        read(i, bar, complete);
                    });
            });
            service.advance(handle, runtime_security_frontier());
        }
    }
    void read(std::size_t request, const Bar& bar, bool complete) {
        if (!complete && !asks[request].ahead) return;
        const std::string timeframe(1, asks[request].unit);
        reads[request].push_back({first + static_cast<Stamp>(bar.close) - 1, bar.timestamp,
                                  pine_time(bar.timestamp, timeframe, "", "", timeframe, market_.zone, market_.hours),
                                  time_close(), pine_time_tradingday_calendar(bar.timestamp)});
    }

    const Market& market_;
};

// The last date that the hours name in the week or the month of this one.
Stamp end_of(char unit, Stamp date) {
    if (unit == 'W') return date - weekday(date) + 4;
    const auto month_of = [](Stamp day) { return native_calendar::native_civil_date(day).month; };
    auto end = date;
    for (auto next = date; month_of(next) == month_of(date); ++next)
        if (weekday(next) < 5) end = next;
    return end;
}

std::string text(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return std::to_string(day.day) + '.' + std::to_string(day.month) + '.';
}

bool check(const Case& run) {
    const auto& market = run.market;
    constexpr Stamp minute = 60'000, whole_day = 1440;
    const auto at = [&](Stamp date, int minutes) {
        return (date * whole_day - market.ahead_of_utc + minutes) * minute;
    };
    const auto clock = [&](Stamp ms) {
        if (is_na(ms)) return std::string("na");
        const auto minutes = ms / minute + market.ahead_of_utc, hour = minutes % whole_day / 60;
        const auto rest = minutes % 60;
        return text(minutes / whole_day) + ' ' + std::to_string(hour) + (rest < 10 ? ":0" : ":") + std::to_string(rest);
    };
    std::vector<Bar> rows, file;
    for (auto date = first; date <= last; ++date) {
        if (!trades(run, date)) continue;
        const auto price = static_cast<double>(date - first + 1);
        rows.push_back({price, price, price, price, 1, at(evening_of(run, date), market.evening)});
        file.push_back(rows.back());
        file.back().timestamp = at(date, run.at_midnight ? 0 : market.closes);
    }
    auto name = std::string("[") + market.hours + ", the exchange's days at "
        + (run.at_midnight ? "midnight" : "their closes") + ", off:";
    for (const auto date : run.off) name += ' ' + text(date);
    name += "] ";
    Script script(market);
    if (script.set_native_security_feed("D", file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    bool ok = true;
    for (std::size_t request = 0; request < std::size(asks); ++request) {
        const Ask& ask = asks[request];
        const auto& reads = script.reads[request];
        const auto asked = name + ask.unit + (ask.ahead ? " with lookahead" : "")
            + (ask.made ? ", made while it runs" : "");
        if (!script.last_error().empty() || reads.size() < (ask.unit == 'W' ? 10u : 2u)) {
            std::cerr << "NOT COMPARED " << asked << ": " << reads.size() << " bars, '" << script.last_error() << "'\n";
            return false;
        }
        for (const Read& got : reads) {
            const auto end = end_of(ask.unit, got.last_date), close = at(end, market.closes);
            if (got.own_time == got.time && got.close == close && got.trading_day == end * whole_day * minute) continue;
            std::cerr << "FAIL " << asked << ", the bar up to " << text(got.last_date) << ": expected its own time "
                      << clock(got.time) << ", the close " << clock(close) << " and the trading day " << text(end)
                      << ", got " << clock(got.own_time) << ", " << clock(got.close) << " and "
                      << text(got.trading_day / minute / whole_day) << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    // A Friday, a Monday, both of one weekend, a Friday and a Monday with which a month ends, a Wednesday, a whole
    // week, and none.
    const std::vector<std::vector<Stamp>> days_off{
        {on(3, 14)}, {on(3, 17)}, {on(3, 14), on(3, 17)}, {on(2, 28)}, {on(3, 31)}, {on(3, 12)},
        {on(3, 10), on(3, 11), on(3, 12), on(3, 13), on(3, 14)}, {}};
    bool ok = true;
    for (const auto& market : markets)
        for (const bool at_midnight : {true, false})
            for (const auto& off : days_off) ok &= check({market, at_midnight, off});
    return ok ? 0 : 1;
}
