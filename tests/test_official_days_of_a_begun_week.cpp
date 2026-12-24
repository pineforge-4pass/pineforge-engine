#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// A requested week or month without bars of its own is built from the exchange's daily bars: "first
// session's daily open, the daily extremes, last session's daily close, summed volume". It has the time
// of the first of them, "also where the run's own bars begin on a later day of that week or month"
// (docs/pages/native-engine.md, "Inherited TradingView calibration"). So the first day counts, too, where
// the run begins behind it, and where its bars are missing there. A script and a program read the same.
// A script has a week that opened before its first bar where security_range_start_ms lies before it.
// The first day on file can open later than the hours, as one stamped at 18:00 where these are 1700-1700.
// Its week and its month have the exchange's prices all the same.
// The run can have bars from 17:00 on there. Then "a daily bar stamped at 18:00 lasts from 18:00 to 18:00, and
// its date is still that of the hours that hold its stamp" (docs/pages/mtf.md). So the bar of 17:00 behind it
// doesn't move it into the next week or month, and a bar of two days ends with the hours of its second date. That
// of 17:00 on a Sunday belongs to Monday's day, and so to its week: a program's bar opens with it, and a script
// shows the stamp as the time (the same page).
// The run's bars trade at 100 and the daily ones far above, so each value tells where it is from. The
// dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * minute; }

constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }  // from Monday to Friday
Stamp before(Stamp date) {
    do --date;
    while (!trades(date));
    return date;
}

struct Market {
    const char* hours;
    bool night;            // the day opens at 15:00 on the trading date before its own
    bool evening = false;  // it opens at 18:00 on the calendar day before
    bool earlier = false;  // the run has the bar of 17:00 there as well
};
constexpr Market markets[]{{"0900-1700:23456", false}, {"1500-0500,0845-1345:23456", true},
                           {"1700-1700", false, true}, {"1700-1700", false, true, true}};

Stamp opening(const Market& market, Stamp date) {
    if (market.evening) return at(date - 1, 18 * 60);
    return market.night ? at(before(date), 15 * 60) : at(date, 9 * 60);
}

struct Case {
    const char* name;
    Stamp first_official, last_official;  // the days with a daily bar
    Stamp first, last;                    // the days on which the run has bars
    std::vector<Stamp> missing;           // but for these
    std::vector<Stamp> weeks, months;     // the first official day of each one that ends in the run
};

// The daily bar of a date. No two dates have the same prices.
Bar official(const Market& market, Stamp date) {
    const double price = 1000 + 10 * static_cast<double>(date - on(4, 1));
    return {price - 2, price + 3, price - 5, price, 10, opening(market, date)};
}

// The daily bars from `first` to the end of its week or month as one.
Bar joined(const Market& market, const Case& c, Stamp first, bool month) {
    const auto same = [&](Stamp date) {
        return month ? native_calendar::native_civil_date(date).month == native_calendar::native_civil_date(first).month
                     : (date + 3) / 7 == (first + 3) / 7;
    };
    Bar out = official(market, first);
    for (Stamp date = first + 1; date <= c.last_official && same(date); ++date) {
        if (!trades(date)) continue;
        const Bar bar = official(market, date);
        out.high = std::max(out.high, bar.high);
        out.low = std::min(out.low, bar.low);
        out.close = bar.close;
        out.volume += bar.volume;
    }
    return out;
}

constexpr const char* periods[]{"W", "M"};

// The complete bars of each request, in their order.
struct Script final : source::PineStrategyHost {
    std::vector<Bar> complete[2];
    std::vector<std::pair<Stamp, Stamp>> pairs;  // when each bar of two days opens and closes

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < 2; ++i) register_security_eval(i, periods[i], input_tf_, false, false);
        register_security_eval(2, "2D", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (!whole) return;
        if (id < 2) complete[id].push_back(bar);
        else pairs.emplace_back(bar.timestamp, time_close());
    }
    void on_source_bar(const Bar&) override {}
};
struct Program final : NativeStrategyHost {
    std::vector<Bar> complete[2];

    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& context) override {
        if (context.subscription > 0) complete[context.subscription - 1].push_back(bar);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

std::string text(const Bar& bar) {
    std::string out = std::to_string(bar.timestamp);
    for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
        out += ' ' + std::to_string(static_cast<int>(value));
    return out;
}

template <class Host>
bool compare(const std::string& name, Host& host, bool ready, const std::vector<Bar>& rows, const Market& market,
             const Case& c) {
    if (ready) host.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!ready || host.last_run_status() || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run without an error, got '" << host.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (int i = 0; i < 2; ++i) {
        const auto& firsts = i ? c.months : c.weeks;
        const auto& got = host.complete[i];
        for (std::size_t n = 0; n < std::max(firsts.size(), got.size()); ++n) {
            auto bar = n < firsts.size() ? joined(market, c, firsts[n], i == 1) : Bar{};
            // expectation corrected for a program: 18:00 -> 17:00, because the bar of 17:00 on a Sunday belongs to
            // Monday's day (see above).
            const auto in_front = [&](const Bar& row) { return row.timestamp == bar.timestamp - 60 * minute; };
            if (market.earlier && std::is_same_v<Host, Program> && std::any_of(rows.begin(), rows.end(), in_front))
                bar.timestamp -= 60 * minute;
            // When such a first one opens is the target of test_cfd_holiday_week_month_confirm.cpp.
            if (market.evening && n < std::min(firsts.size(), got.size()) && firsts[n] == c.first_official)
                bar.timestamp = got[n].timestamp;
            const auto want = n < firsts.size() ? text(bar) : "none";
            const auto have = n < got.size() ? text(got[n]) : "none";
            if (have == want) continue;
            ok = false;
            std::cerr << "FAIL " << name << ", " << periods[i] << ' ' << n + 1 << ": expected " << want << ", got "
                      << have << '\n';
        }
    }
    return ok;
}

// On hours from 17:00 to 17:00 the first date begins on the evening before. The second one is the next that
// trades. A bar of two days that the run begins in the middle of is left out.
bool pairs_close(const std::string& name, const Script& script) {
    bool ok = script.pairs.size() > 1;
    if (!ok)
        std::cerr << "NOT COMPARED " << name << ", 2D: expected two bars or more, got " << script.pairs.size() << '\n';
    for (std::size_t n = 1; n < script.pairs.size(); ++n) {
        const auto& [open, close] = script.pairs[n];
        auto second = open / (1440 * minute) + 1;
        do ++second;
        while (!trades(second));
        const Stamp want = at(second, 17 * 60);
        if (close == want) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", 2D " << n + 1 << " from " << open << ": expected time_close " << want
                  << ", got " << close << '\n';
    }
    return ok;
}

bool check(const Market& market, const Case& c) {
    std::vector<Bar> days, rows;
    for (Stamp date = c.first_official; date <= c.last_official; ++date)
        if (trades(date)) days.push_back(official(market, date));
    for (Stamp date = c.first; date <= c.last; ++date) {
        if (!trades(date) || std::count(c.missing.begin(), c.missing.end(), date)) continue;
        const auto part = [&](Stamp from, int hours) {
            for (int hour = 0; hour < hours; ++hour)
                rows.push_back({100, 100, 100, 100, 1, from + hour * 60 * minute});
        };
        // In front of the first day on file it would lie on a day that the file doesn't have.
        if (market.earlier && date > c.first_official) part(at(date - 1, 17 * 60), 1);
        part(opening(market, date), market.evening ? 23 : market.night ? 14 : 8);
        if (market.night) part(at(date, 8 * 60 + 45), 5);
    }
    const auto name = std::string(c.name) + ", " + market.hours + (market.earlier ? ", bars from 17:00 on" : "");

    Script script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    script.set_syminfo_type("futures");
    script.set_syminfo_metadata("security_range_start_ms", static_cast<double>(days.front().timestamp));
    const bool taken = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));

    NativeRunSpec spec;
    spec.identity = {"official-days", 1};
    spec.input_tf = spec.script_tf = "60";
    spec.ticker = "MADE";
    spec.tickerid = "TEST:MADE";
    spec.type = "futures";
    spec.currency = spec.basecurrency = "USD";
    spec.timezone = "UTC";
    spec.session = market.hours;
    spec.initial_capital = 10'000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    auto& daily = spec.subscriptions.emplace_back();
    daily.tf = "D";
    daily.authoritative_bars = days;
    for (const char* period : periods) spec.subscriptions.emplace_back().tf = period;
    Program program;
    const bool configured = program.configure_native(spec).status == NativeSetupStatus::Applied;

    bool read = compare("a script, " + name, script, taken, rows, market, c);
    if (market.earlier && c.last - c.first > 20) read &= pairs_close("a script, " + name, script);
    return compare("a program, " + name, program, configured, rows, market, c) && read;
}
}  // namespace

int main() {
    // 1 April is a Monday. The run stops inside a week, so that the week before it has ended for sure.
    const std::vector<Case> cases{
        {"the run begins on a Wednesday", on(4, 1), on(5, 3), on(4, 10), on(5, 2), {},
         {on(4, 8), on(4, 15), on(4, 22)}, {on(4, 1)}},
        {"the last month with daily bars", on(4, 1), on(4, 30), on(4, 10), on(5, 2), {},
         {on(4, 8), on(4, 15), on(4, 22)}, {on(4, 1)}},
        {"the last week with daily bars", on(4, 22), on(4, 26), on(4, 24), on(4, 29), {}, {on(4, 22)}, {}},
        {"a week without its first two days", on(4, 15), on(4, 26), on(4, 15), on(4, 29), {on(4, 22), on(4, 23)},
         {on(4, 15), on(4, 22)}, {}},
    };
    bool ok = true;
    for (const Market& market : markets)
        for (const Case& c : cases) ok &= check(market, c);
    return ok ? 0 : 1;
}
