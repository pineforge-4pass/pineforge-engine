#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days, weeks and months at midnight in UTC, inside the hours of its market. Monday's first hours
// trade on Sunday evening then, and they are a short day of their own with the date of the Sunday. The run counts it
// for Monday's. "The weeks from which a chart is run can be cut alike and end with the short day of a Sunday. Then they
// open at the price of Monday's, and a request such as "2W" is made of the chart's own weeks. The same holds for
// months" (docs/pages/mtf.md), as for August 2031, which ends on a Sunday. So two weeks or two months have the prices
// of the chart's own bars, with lookahead those of the pair that holds the chart bar, and without it those of the last
// pair that is over, whether the script's text asks for them or the script does while it runs.
//
// Weeks that begin with the short day hold the days that the run counts for them, and so do those of files that are cut
// at the opening and have no short days. There such a request keeps the prices of the exchange's own days. The dates
// and the prices are made up: the days open at 1, 2, 3 and so on. Each closes half a point higher in the chart's bars,
// and three quarters higher in the exchange's days.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

enum Cut { behind_the_short_day, before_the_short_day, at_the_opening };
constexpr const char* cuts[]{" that ends with the short day", " that begins with the short day",
                             " that is cut at the opening"};

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp midnight(Stamp date) { return date * 86'400'000; }

constexpr const char *zone = "America/Chicago", *hours = "1700-1600";
constexpr const char* requests[]{"in the script's text, lookahead", "in the script's text",
                                 "made while it runs, lookahead", "made while it runs"};

// What a compiled script builds for a request that is made while it runs.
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
    std::vector<std::array<double, 4>> looks;  // by chart bar: the close that each request shows

    explicit Script(const char* asked) : asked_(asked) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 3;
        const auto handle = service.get_or_create({place, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).close;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, asked_, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    const std::string asked_;
    std::array<double, 2> known_{};
};

bool check(bool months, Cut cut) {
    std::vector<Bar> days, chart;
    std::vector<int> pairs;  // by chart bar. The last one begins a pair that isn't over
    const Stamp first = months ? on(3, 3) : on(1, 6);  // the first Monday of the year, from which weeks are counted
    const Stamp last = months ? on(11, 30) : cut == behind_the_short_day ? on(4, 6) : on(4, 4);
    // Midnight in UTC lies inside the session of its date, which opens on the evening before.
    const auto stamp = [&](Stamp date) {
        return cut == at_the_opening
            ? session_period_open_ms(midnight(date), zone, hours, CalendarPeriod::DAY) : midnight(date);
    };
    int held = -1;
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) == 5 || (cut == at_the_opening && weekday(date) == 6)) continue;
        const double price = static_cast<double>(days.size() + 1);
        days.push_back({price, price + 0.75, price, price + 0.75, 1, stamp(date)});
        const Stamp counts = cut == before_the_short_day && weekday(date) == 6 ? date + 1 : date;
        const int bar = months ? native_calendar::native_civil_date(counts).month
                               : static_cast<int>((counts - first) / 7);
        if (std::exchange(held, bar) != bar) {
            chart.push_back({price, price, price, price, 1, stamp(months ? on(bar, 1) : first + bar * 7)});
            pairs.push_back(months ? (bar - 1) / 2 : bar / 2);
        }
        chart.back().high = chart.back().close = price + 0.5;
    }
    Script script(months ? "2M" : "2W");
    const std::string timeframe = months ? "1M" : "1W";
    const std::string name = "a chart of " + timeframe + cuts[cut];
    if (script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())))
        script.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    if (!script.last_error().empty() || script.looks.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars without an error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request)
        for (std::size_t bar = 0; bar + 1 < chart.size(); ++bar) {
            const bool ahead = request % 2 == 0;
            // The last chart bar of the pair that shows, or the one behind it.
            std::size_t end = bar + 1;
            while (ahead && pairs[end] == pairs[bar]) ++end;
            while (!ahead && end > 0 && pairs[end] == pairs[end - 1]) --end;
            const double want = end == 0 ? 0 : chart[end - 1].close + (cut == behind_the_short_day ? 0 : 0.25);
            const double got = script.looks[bar][request];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] " << requests[request] << ", chart bar " << bar + 1 << ": expected "
                      << want << ", got " << got << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = check(false, behind_the_short_day);
    ok = check(true, behind_the_short_day) && ok;
    ok = check(false, before_the_short_day) && ok;
    ok = check(false, at_the_opening) && ok;
    return ok ? 0 : 1;
}
