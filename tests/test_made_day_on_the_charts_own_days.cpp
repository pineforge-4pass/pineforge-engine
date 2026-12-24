#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart that is run from its own daily bars, beside the exchange's daily bars. "On a chart that is run from daily
// bars it belongs to the same date" (docs/pages/mtf.md): so a request for "D" that the script makes while it runs shows
// on each chart bar the exchange's bar of this very day, with lookahead and without it, and never the one of the day
// before. Both files are stamped at midnight of the date, which carries only a date and lies ahead of the hours, or
// both at the opening. The exchange can lack the last days: there the request shows the chart's own bar. The dates and
// the prices are made up. The k-th day trades at k, and the exchange's bar of it at 1000 + k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

struct Market {
    const char *hours, *type;
    int opens;  // in minutes from the midnight of a day's own date
    const char* zone = "UTC";
};
constexpr Market markets[]{{"0930-1600", "stock", 570}, {"1800-1700", "futures", -360}, {"0400-2000", "stock", 240}};
constexpr int days = 30, lacks = 5;  // six weeks, and the exchange's file has all but the last five days

// A minute of a date, in UTC. Date 0 is Monday, 7 January 2030.
constexpr Stamp on(int date, int minutes) {
    return ((native_calendar::native_civil_days(2030, 1, 7) + date) * 1440 + minutes) * 60'000;
}
// The weekdays from date 0 on.
constexpr int weekday(int day) { return day / 5 * 7 + day % 5; }

struct Shown {
    double open = 0, close = 0;
};

struct Script final : source::PineStrategyHost {
    std::vector<Shown> plain, ahead;  // the bar that each request shows on each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown now;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) { now = {bar.open, bar.close}; }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(const Market& market) {
        set_syminfo_type(market.type);
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    Shown made(bool lookahead) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({lookahead ? 1u : 2u, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("D", lookahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).now;
    }
    void on_source_bar(const Bar&) override {
        plain.push_back(made(false));
        ahead.push_back(made(true));
    }
};

// The stamps are those of both files, one for each day, and `list` are all trading days, if the run is told them. The
// exchange's file can begin some days `earlier` than the chart.
bool check(const Market& market, const std::string& what, const std::vector<Stamp>& stamps,
           const SessionDates& list = {}, std::size_t earlier = 0) {
    std::vector<Bar> chart, official;
    for (std::size_t day = 0; day < stamps.size(); ++day) {
        const double own = static_cast<double>(day + 1), exchange = 1000 + own;
        if (day >= earlier) chart.push_back({own, own, own, own, 1, stamps[day]});
        if (day + lacks < stamps.size())
            official.push_back({exchange, exchange, exchange, exchange, 1, stamps[day]});
    }
    Script script(market);
    const bool taken = (list.empty() || script.set_symbol_calendar(list))
        && script.set_native_security_feed("D", official.data(), static_cast<int>(official.size()));
    if (taken) script.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    const auto name = std::string(market.hours) + ", " + what;
    if (!taken || !script.last_error().empty() || script.plain.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars and no error, got "
                  << script.plain.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const bool lookahead : {false, true})
        for (std::size_t bar = 0; bar < chart.size(); ++bar) {
            const auto day = bar + earlier;
            const double want = day < official.size() ? official[day].close : chart[bar].close;
            const Shown got = (lookahead ? script.ahead : script.plain)[bar];
            if (got.open == want && got.close == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"D\" " << (lookahead ? "with" : "without") << " lookahead on day "
                      << day + 1 << ": expected the open and the close " << want << ", got " << got.open << " and "
                      << got.close << '\n';
            break;
        }
    return ok;
}

// Hours with a night in front of the day "put the night of a Monday on Friday's evening" (docs/pages/timeframes.md). So
// by the hours a Monday lasts from there on, and the stamp of another day can lie in it, too. That day has a bar of its
// own in both files all the same.
bool two_stamps_in_one_day() {
    bool ok = true;
    // West of UTC midnight in UTC lies ahead of the evening's opening, for a Tuesday at 18:00 on Monday.
    std::vector<Stamp> midnights;
    for (int day = 0; day < days; ++day) midnights.push_back(on(weekday(day), 0));
    const Market chicago{"1900-0745,0830-1320:23456", "futures", 0, "America/Chicago"};
    ok &= check(chicago, "both files stamped at midnight in UTC", midnights);
    ok &= check(chicago, "both files stamped at midnight in UTC, the chart from Tuesday on", midnights, {}, 1);

    // The Saturday, date 5, trades, and Friday's evening is its own. Monday's night lies on Sunday's evening then.
    std::vector<Stamp> with_saturday;
    SessionDates list;
    for (int date = 0, before = -3; date < 28; ++date) {
        if (date % 7 > 4 && date != 5) continue;
        with_saturday.push_back(on(date, 0));
        list.emplace_back(on(date == 7 ? 6 : before, 1020), on(date, 900));
        before = date;
    }
    for (const char* const hours : {"1700-0100,0900-1500", "1700-0100,0900-1500:23456"}) {
        const std::string saturday = "a listed Saturday, both files stamped at midnight";
        ok &= check({hours, "futures", 0}, saturday, with_saturday, list);
        ok &= check({hours, "futures", 0}, saturday + ", the chart from Monday on", with_saturday, list, 6);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool midnight : {true, false}) {
            std::vector<Stamp> stamps;
            for (int day = 0; day < days; ++day) stamps.push_back(on(weekday(day), midnight ? 0 : market.opens));
            const std::string where = midnight ? "midnight" : "the opening";
            ok &= check(market, "both files stamped at " + where, stamps);
        }
    ok &= two_stamps_in_one_day();
    return ok ? 0 : 1;
}
