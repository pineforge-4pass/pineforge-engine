#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's bars can be stamped at the last close in front of them. Then Monday's day has Friday's close for its
// stamp, or that of Thursday if the Friday was off, and so has the week or the month that begins with this Monday. If
// nobody has told the run of that Friday, by the hours the day behind Thursday's close is the Friday, and it lies in
// the week or the month that is over. But in such a file each bar ends where the next one is stamped, here on Monday.
//
// So a chart bar whose last day was off shows its own last day, and not the first one of the next bar: "With lookahead
// off, a chart bar sees the last period that has ended by the chart bar's end. With lookahead on, it sees the period
// that holds the chart bar's start" (docs/pages/mtf.md). A request for the chart's own timeframe shows the chart bar
// itself. That goes for days, weeks and months on file beside weeks and months, for a request in the script's text as
// for one that the script makes while it runs, and whether the chart's own bars are stamped at their openings or at
// their closes. It goes for the same bars in a year without such a Friday, too: where the hours leave no close between
// two days, a month's stamp can be its opening, and that of the next one lies ahead of a weekend.
//
// Bars at their own closes have the same stamps around such a Friday, and there each keeps its place. So it does if
// the file settles beside the last price of the chart, and one bar opens nearly where the one before it has opened.
// Round the clock each opening is a close as well, and a week can begin in one month and end in the next one. It keeps
// its stamp. So do days at their openings where the hours leave no close between two of them: if such a file settles,
// and one month opens nearly where its last day before has opened, that one alone says nothing about the file.
//
// The dates and the prices are made up: the days count from 1 on, each trades at its number, and a file can settle a
// little above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(2, 3), last_date = on(6, 27);  // from a Monday to a Friday

enum class Unit { day, week, month };
constexpr const char* timeframes[]{"1D", "1W", "1M"};
Stamp period_of(Stamp date, Unit unit) {
    return unit == Unit::day ? date : unit == Unit::week ? (date - first_date) / 7
                                                         : Stamp{native_calendar::native_civil_date(date).month};
}

struct Market {
    const char *hours, *zone;
    int behind_utc;  // in minutes
    int opens;       // in minutes from midnight of the evening before the date
    int closes;      // in minutes from midnight of the date
    bool friday;     // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 3 : 1), opens); }
};
constexpr Market markets[]{{"1800-1700", "Etc/GMT+5", 300, 1080, 1020, false},
                           {"1700-1700", "Etc/GMT+5", 300, 1020, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 825, true},
                           {"0930-1600", "Etc/GMT+5", 300, 1440 + 570, 960, false}};
constexpr Market round_the_clock{"24x7", "Etc/UTC", 0, 1440, 1440, false};

enum class Stamped { opening, own_close, last_close };
constexpr const char* stamp_names[]{"their openings", "their own closes", "the last closes before them"};

// The Fridays that stay shut: none, one that ends a week or a month, or that of every other week beside a file that
// settles above the last prices of the chart.
enum class Shut { none, one, more };
constexpr const char* shut_names[]{"] ", ", a Friday off] ", ", more Fridays off, settled] "};

// Four ways to ask: in the script's text without lookahead and with it, then made while the script runs.
constexpr std::size_t ways = 4;
constexpr bool looks_ahead(std::size_t way) { return way % 2 == 1; }
struct Look {
    double price = 0;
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
                if (complete || cursor.lookahead_on) now = {bar.close, bar.timestamp};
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
        if (complete || id == 1) now_[static_cast<std::size_t>(id)] = {bar.close, bar.timestamp};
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

bool check(const Market& market, Unit chart, Stamped chart_stamps, Unit asked, Stamped stamped, Shut shut) {
    const bool weekends = &market == &round_the_clock;
    const bool months = chart == Unit::month || asked == Unit::month;
    const Stamp friday = !months ? on(4, 11) : shut == Shut::more ? on(5, 30) : on(2, 28);
    const auto off = [&](Stamp date) {
        const bool every_other_week = shut == Shut::more && period_of(date, Unit::week) % 2 == 1;
        return shut != Shut::none && weekday(date) == 4 && (date == friday || every_other_week);
    };
    std::vector<Bar> rows, file;
    Stamp of_row = -1, of_bar = -1;  // the newest period of each
    Stamp before = first_date - 3;   // the last date that traded, at first a Friday
    double number = 0;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if ((!weekends && weekday(date) > 4) || off(date)) continue;
        ++number;
        // One bar opens nearly where the one before it has opened, and nearer to it than the file settles.
        const bool near = shut == Shut::more && date == friday + 3;
        const double open = near ? file.back().open + 0.01 : number;
        const auto take = [&](std::vector<Bar>& bars, Stamp& held, Unit unit, Stamped kind, double above) {
            const Stamp stamp = kind == Stamped::opening ? market.opening(date)
                : market.at(kind == Stamped::own_close ? date : before, market.closes);
            const Stamp period = period_of(date, unit);
            if (std::exchange(held, period) != period) bars.push_back({open, number, open, number, 1, stamp});
            bars.back().high = bars.back().close = number + above;
            if (kind == Stamped::own_close) bars.back().timestamp = stamp;
        };
        take(rows, of_row, chart, chart_stamps, 0);
        take(file, of_bar, asked, stamped, shut == Shut::more ? 0.02 : 0);
        before = date;
    }
    const std::string timeframe = timeframes[static_cast<int>(chart)], asks = timeframes[static_cast<int>(asked)];
    const std::string name = std::string("[") + market.hours + ", a chart of " + timeframe + " at "
        + stamp_names[static_cast<int>(chart_stamps)] + ", bars of " + asks + " at "
        + stamp_names[static_cast<int>(stamped)] + shut_names[static_cast<int>(shut)];
    Script script(market, asks);
    if (script.set_native_security_feed(asks, file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), timeframe, timeframe);
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " chart bars, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // Nothing tells whether the last chart bar goes on.
    for (std::size_t bar = 1; bar + 1 < rows.size(); ++bar)
        for (std::size_t way = 0; way < ways; ++way) {
            // The bars that settle are asked without lookahead alone.
            if (shut == Shut::more && looks_ahead(way)) continue;
            // Up to the bar on file that holds the chart bar's first day, or up to the last one that is over with it.
            const auto known = std::count_if(file.begin(), file.end(), [&](const Bar& one) {
                return looks_ahead(way) ? one.open <= rows[bar].open : std::floor(one.close) <= rows[bar].close;
            });
            if (known < 2) continue;  // the first bar on file is stamped ahead of the data
            const Bar& want = file[static_cast<std::size_t>(known) - 1];
            const Look& got = script.looks[bar][way];
            const bool same_day = std::floor(got.price) == std::floor(want.close);
            if (same_day && (stamped != Stamped::opening || got.time == want.timestamp)) continue;
            ok = false;
            std::cerr << "FAIL " << name << (looks_ahead(way) ? "with lookahead" : "without it")
                      << (way < 2 ? "" : ", made while it runs") << ", chart bar " << bar + 1 << ": expected "
                      << want.close << " from " << want.timestamp << ", got " << got.price << " from " << got.time
                      << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Unit chart : {Unit::week, Unit::month}) {
        for (const Market& market : markets)
            for (const Stamped stamps : {Stamped::opening, Stamped::own_close}) {
                for (const Unit asked : {Unit::day, Unit::week, Unit::month})
                    for (const Shut shut : {Shut::one, Shut::none})
                        ok &= check(market, chart, stamps, asked, Stamped::last_close, shut);
                ok &= check(market, chart, stamps, Unit::day, Stamped::own_close, Shut::one);
                if (chart == Unit::week) ok &= check(market, chart, stamps, chart, Stamped::own_close, Shut::more);
            }
        for (const Unit asked : {Unit::day, Unit::week, Unit::month})
            ok &= check(round_the_clock, chart, Stamped::opening, asked, Stamped::opening, Shut::none);
    }
    const Market& without_break = markets[1];
    ok &= check(without_break, Unit::month, Stamped::opening, Unit::day, Stamped::opening, Shut::more);
    return ok ? 0 : 1;
}
