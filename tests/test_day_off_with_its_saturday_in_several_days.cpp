#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

// A run is told that a Friday is off. The market trades on it all the same, and on the Saturday behind it as well, of
// which nobody has told the run. Trading on a day off counts for the next date that trades, and such a Saturday is one.
// Both are recorded on TradingView, for hours within one date (test_saturday_behind_a_traded_day_off.cpp). With hours
// that go on over midnight the exchange's own daily bars say the same here: that of the Saturday begins with the
// Friday's first row. Several days, "2D" or "3D", hold the dates that "D" has. "With lookahead off, a chart bar sees
// the last period that has ended by the chart bar's end. With lookahead on, it sees the period that holds the chart
// bar's start" (docs/pages/mtf.md). So from the Friday's first row on a request shows the bar of the Saturday, and the
// one before is over with Thursday. If that one went on over the Friday, its close would be a price from a session
// behind it, shown on each of its chart bars.
//
// The Saturday opens a pair of dates here, or it ends one: with a Wednesday off in the week before, the year has one
// date less. The data end with the Saturday, or they go on. The file stamps its bars at midnight by the exchange's
// clock. The dates and the prices are made up: an hour opens at its number and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp in_january(int day) { return native_calendar::native_civil_days(2031, 1, day); }
// The data begin with a Monday. The first three dates of the year lie in front of it.
constexpr int dates_before = 3;
constexpr int first_day = 6, wednesday_off = 8, friday_off = 17, saturday = 18, last_day = 31;
bool on_a_weekend(int day) { return (day - first_day) % 7 > 4; }

struct Market {
    const char *zone, *hours;
    int opens, closes;  // in hours of the date: the opening on the evening before it, and the close
    int behind_utc;
};
constexpr Market markets[]{{"America/New_York", "1700-1700", -7, 17, 5},
                           {"America/Chicago", "1700-1600", -7, 16, 6},
                           {"America/New_York", "1800-1700:23456", -6, 17, 5}};

struct Scene {
    const Market& market;
    bool one_less;  // the Wednesday is off, too
    bool goes_on;
    std::string name() const {
        return std::string(market.hours) + (one_less ? ", the Saturday ends a pair" : ", the Saturday opens a pair")
            + (goes_on ? ", the data go on" : ", the data end with it");
    }
};

// A date that trades, with the numbers of its rows, which begin with 1.
struct Day {
    int day, first, last;
};
struct Data {
    std::vector<Bar> rows, official;
    std::vector<Day> days;
};
Data data_of(const Scene& scene) {
    Data out;
    const auto& market = scene.market;
    const auto at = [&](int day, int hours) { return (in_january(day) * 24 + hours + market.behind_utc) * hour; };
    const auto file = [&](int day, double opens, double closes) {
        out.official.push_back({opens, closes, opens, closes, 1, at(day, 0)});
    };
    int first = 1;
    for (int day = first_day; day <= (scene.goes_on ? last_day : saturday); ++day) {
        if ((on_a_weekend(day) && day != saturday) || (scene.one_less && day == wednesday_off)) continue;
        for (int hours = market.opens; hours < market.closes; ++hours) {
            const auto number = static_cast<double>(out.rows.size() + 1);
            out.rows.push_back({number, number + 0.5, number, number + 0.5, 1, at(day, hours)});
        }
        if (day == friday_off) continue;  // its rows count for the Saturday
        const int last = static_cast<int>(out.rows.size());
        out.days.push_back({day, first, last});
        file(day, first, last + 0.5);
        first = last + 1;
    }
    // The file goes on behind the data.
    const double price = first;
    for (int day = out.days.back().day + 1, more = 0; more < 3; ++day) {
        if (on_a_weekend(day)) continue;
        file(day, price, price);
        ++more;
    }
    return out;
}

struct Request {
    const char* timeframe;
    int days;
    bool ahead;
};
constexpr Request requests[]{{"2D", 2, false}, {"2D", 2, true}, {"3D", 3, false}, {"3D", 3, true}};
constexpr std::size_t count = std::size(requests);

struct Shown {
    double open = 0, close = 0;
    bool operator==(const Shown& other) const { return open == other.open && close == other.close; }
    void take(const Bar& bar, bool shows) {
        if (shows) *this = {bar.open, bar.close};
    }
};

struct Script final : source::PineStrategyHost {
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown shown;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            const auto take = [&](const Bar& bar, bool complete) { shown.take(bar, complete || cursor.lookahead_on); };
            cursor.feed(event, take, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    // What each chart bar shows: the requests in the script's text, then the same ones made while it runs.
    std::vector<std::vector<Shown>> reads;
    std::vector<Shown> chart;  // the chart bars themselves

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    std::vector<Shown> now_ = std::vector<Shown>(2 * count);

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count; ++i)
            register_security_eval(static_cast<int>(i), requests[i].timeframe, input_tf_, requests[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        now_[i].take(bar, complete || requests[i].ahead);
    }
    void on_source_bar(const Bar& bar) override {
        chart.push_back({bar.open, bar.close});
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < count; ++i) {
            const auto& [timeframe, days, ahead] = requests[i];
            const auto handle = service.get_or_create({i + 1, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[count + i] = dynamic_cast<const Made&>(service.published(handle)).shown;
        }
        reads.push_back(now_);
    }
};

// What the chart bar of a row shows. A bar that began before the data shows nothing.
Shown expected(const Request& request, const std::vector<Day>& days, int row) {
    Shown shown;
    for (std::size_t at = 0; at < days.size();) {
        const auto of = [&](std::size_t place) { return (dates_before + static_cast<int>(place)) / request.days; };
        const auto from = at;
        while (at < days.size() && of(at) == of(from)) ++at;
        const int first = days[from].first, last = days[at - 1].last;
        const bool whole = (dates_before + static_cast<int>(at)) % request.days == 0;
        const bool begun_before = (dates_before + static_cast<int>(from)) % request.days != 0;
        if (request.ahead ? first <= row && row <= last : whole && last <= row)
            shown = begun_before ? Shown{} : Shown{static_cast<double>(first), last + 0.5};
    }
    return shown;
}

bool play(Script& script, const Scene& scene, const Data& data, const char* chart, std::size_t bars) {
    if (script.set_native_security_feed("D", data.official.data(), static_cast<int>(data.official.size()))
        && script.add_session_holiday(20310100 + friday_off)
        && (!scene.one_less || script.add_session_holiday(20310100 + wednesday_off)))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", chart);
    if (script.last_error().empty() && script.reads.size() >= bars) return true;
    std::cerr << "NOT COMPARED [" << scene.name() << "] on " << chart << ": expected no error and " << bars
              << " chart bars, got '" << script.last_error() << "' and " << script.reads.size() << '\n';
    return false;
}

// "A request.security of the chart's own symbol and timeframe [...] gives the chart's own bars: over history each chart
// bar reads itself, with lookahead on or off" (docs/pages/mtf.md), wherever the chart cuts them.
bool check_own_bars(const Scene& scene, const char* chart) {
    const auto data = data_of(scene);
    Script script(scene.market);
    if (!play(script, scene, data, chart, 3)) return false;
    bool ok = true;
    for (std::size_t i = 0; i < 2 * count; ++i) {
        const auto& request = requests[i % count];
        if (std::string(request.timeframe) != chart) continue;
        // The first one can have begun before the data, and nothing tells whether the last one goes on.
        for (std::size_t bar = 1; bar + 1 < script.chart.size(); ++bar) {
            const auto want = script.chart[bar], got = script.reads[bar][i];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << scene.name() << "] " << chart << " on " << chart
                      << (request.ahead ? " with lookahead" : "") << (i < count ? "" : ", made while the script runs")
                      << ", chart bar " << bar + 1 << ": expected its own " << want.open << " to " << want.close
                      << ", got " << got.open << " to " << got.close << '\n';
            break;
        }
    }
    return ok;
}

bool check(const Scene& scene) {
    const auto data = data_of(scene);
    Script script(scene.market);
    if (!play(script, scene, data, "60", data.rows.size())) return false;
    bool ok = true;
    for (std::size_t i = 0; i < 2 * count; ++i) {
        const auto& request = requests[i % count];
        // Nothing tells whether the bars with which the data end go on.
        for (std::size_t row = 1; row < data.rows.size(); ++row) {
            const auto want = expected(request, data.days, static_cast<int>(row)), got = script.reads[row - 1][i];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << scene.name() << "] " << request.timeframe
                      << (request.ahead ? " with lookahead" : "") << (i < count ? "" : ", made while the script runs")
                      << ", on the chart bar of row " << row << ": expected " << want.open << " to " << want.close
                      << ", got " << got.open << " to " << got.close << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool one_less : {false, true})
            for (const bool goes_on : {false, true}) {
                ok &= check({market, one_less, goes_on});
                for (const char* const chart : {"2D", "3D"}) ok &= check_own_bars({market, one_less, goes_on}, chart);
            }
    return ok ? 0 : 1;
}
