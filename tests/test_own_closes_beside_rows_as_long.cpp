#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's file can have the weeks or the months of the chart itself. The chart's bars are stamped at their
// openings, and those on file "where it ends, Friday's day or its week on Friday at 17:00. Where the prices of the
// run's own bars show it, the bar is that of the day, the week or the month that ends there" (docs/pages/mtf.md). Each
// bar of such a file closes with the chart bar whose end its stamp is, or a little beside it, as with a settlement. In
// a file that is stamped at its openings, too, each opens with the chart bar that has its stamp.
//
// So a request for the chart's own timeframe shows on each chart bar the exchange's prices of that very week or month,
// with lookahead and without it, in the script's text and made while it runs. That goes for hours that leave a break
// between two days, for hours that leave none, where the end of a month can be the opening of the next one, with a
// night apart from the day and round the clock, and whether the last days of some of them are off or not.
//
// The dates and the prices are made up: the days count from 1 on, each trades at its number, and the file settles a
// little above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(2, 3), last_date = on(6, 27);  // from a Monday to a Friday

struct Market {
    const char *hours, *zone;
    int behind_utc;  // in minutes
    int opens;       // in minutes from midnight of the evening before the date
    int closes;      // in minutes from midnight of the date
    bool friday;     // whether a Monday opens on Friday's evening instead of Sunday's
    bool weekends;

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 3 : 1), opens); }
};
constexpr Market markets[]{{"1800-1700", "Etc/GMT+5", 300, 1080, 1020, false, false},
                           {"1700-1700", "Etc/GMT+5", 300, 1020, 1020, false, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 825, true, false},
                           {"0930-1600", "Etc/GMT+5", 300, 1440 + 570, 960, false, false},
                           {"24x7", "Etc/UTC", 0, 1440, 1440, false, true}};

// Four ways to ask: in the script's text without lookahead and with it, then made while the script runs.
constexpr std::size_t ways = 4;
constexpr bool looks_ahead(std::size_t way) { return way % 2 == 1; }
struct Look {
    double open = 0, close = 0;
    Stamp time = 0;
};
using Looks = std::array<Look, ways>;

struct Script final : source::PineStrategyHost {
    const std::string asks;
    std::vector<Looks> looks;  // by chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Look now;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) now = {bar.open, bar.close, bar.timestamp};
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Market& market, std::string timeframe) : asks(std::move(timeframe)) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {0, 1}) register_security_eval(id, asks, input_tf_, id == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) now_[static_cast<std::size_t>(id)] = {bar.open, bar.close, bar.timestamp};
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (const std::size_t way : {2, 3}) {
            const auto handle = service.get_or_create({way, asks, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(asks, looks_ahead(way), false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[way] = dynamic_cast<const Made&>(service.published(handle)).now;
        }
        looks.push_back(now_);
    }

    Looks now_{};
};

// The file can begin ten bars before the chart.
bool check(const Market& market, bool months, bool at_closes, bool days_off, bool earlier) {
    const auto period_of = [months](Stamp date) {
        const auto civil = native_calendar::native_civil_date(date);
        return months ? Stamp{civil.year * 12 + civil.month} : (date - first_date + 70) / 7;
    };
    // The Friday of every other week, or each that ends a month.
    const auto off = [&](Stamp date) {
        return days_off && weekday(date) == 4
            && (months ? period_of(date + 3) != period_of(date) : period_of(date) % 2 == 1);
    };
    const Stamp from = !earlier ? first_date : months ? native_calendar::native_civil_days(2030, 4, 1)
                                                      : first_date - 70;
    std::vector<Bar> rows, file;
    Stamp held = -1;        // the period of the newest bar
    std::size_t ahead = 0;  // so many bars on file lie in front of the chart
    double number = 0;
    for (Stamp date = from; date <= last_date; ++date) {
        if ((!market.weekends && weekday(date) > 4) || off(date)) continue;
        ++number;
        const auto opens = market.opening(date);
        const bool begins = std::exchange(held, period_of(date)) != period_of(date);
        const bool charted = period_of(date) >= period_of(first_date);
        if (begins && !charted) ++ahead;
        for (auto* const bars : {&rows, &file}) {
            if (bars == &rows && !charted) continue;
            if (begins) bars->push_back({number, number, number, number, 1, opens});
            bars->back().high = bars->back().close = number + (bars == &file ? 0.02 : 0);
        }
        if (at_closes) file.back().timestamp = market.at(date, market.closes);
    }
    const std::string timeframe = months ? "1M" : "1W";
    const std::string name = std::string("[") + market.hours + ", the file's " + timeframe + " at their own "
        + (at_closes ? "closes" : "openings") + (earlier ? ", from ten bars before the chart on" : "")
        + (days_off ? ", Fridays off] " : "] ");
    Script script(market, timeframe);
    if (script.set_native_security_feed(timeframe, file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), timeframe, timeframe);
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " chart bars, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // Nothing tells whether the last chart bar goes on.
    for (std::size_t bar = 0; bar + 1 < rows.size(); ++bar)
        for (std::size_t way = 0; way < ways; ++way) {
            const Look& got = script.looks[bar][way];
            const Bar& want = file[ahead + bar];
            if (got.open == want.open && got.close == want.close && got.time == rows[bar].timestamp) continue;
            ok = false;
            std::cerr << "FAIL " << name << (looks_ahead(way) ? "with lookahead" : "without it")
                      << (way < 2 ? "" : ", made while it runs") << ", chart bar " << bar + 1 << ": expected "
                      << want.open << " to " << want.close << " from " << rows[bar].timestamp << ", got " << got.open
                      << " to " << got.close << " from " << got.time << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool months : {false, true})
            for (const bool at_closes : {true, false})
                for (const bool days_off : {false, true})
                    for (const bool earlier : {false, true}) ok &= check(market, months, at_closes, days_off, earlier);
    return ok ? 0 : 1;
}
