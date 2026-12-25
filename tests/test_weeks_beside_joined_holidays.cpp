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

// "An exchange that joins a holiday with the next trading date, as many do for futures, has one bar for both, and the
// holiday's trading belongs to that date" (docs/pages/timeframes.md). Here Monday, 31 March 2031, is such a holiday.
// It trades up to noon, its rows lie in Tuesday's daily bar, and nobody has told the run. The file stamps its days at
// midnight, so the stamps don't show it either.
//
// A chart of weeks that the run joins from rows of an hour has that Monday in the week in which it lies. So the week
// before ends with its Friday, on every kind of hours, and time_close says so on its chart bar. Each Friday trades up
// to the close, and no row is missing. So that is where the last row of each of these bars ends.
//
// Tuesday is the first of April, and so the holiday counts for April, and March is over with that Friday. A request
// without lookahead shows the last day, week and month that is over with the chart bar: "No request shows a price from
// behind the chart bar's end" (docs/pages/mtf.md). A chart of months ends between the holiday and its Tuesday, and so
// the day of both isn't over there. With lookahead a request shows "the last bar that isn't stamped behind the chart
// bar's own opening" (the same page). The day, the week and the month that hold the holiday open with it.
//
// The daily bar of a Friday lasts on file up to the next one. With the Monday in it the Friday counted for the new
// week, and the old one closed on Thursday. The k-th row trades at k. The holiday and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// Date 0 is a Monday, and the data begin with a whole month. They end on Friday, 4 July, behind a whole quarter.
constexpr Stamp first_date = native_calendar::native_civil_days(2031, 2, 3);
constexpr int holiday = 56, last_date = 151;
constexpr Stamp at(int date, int time) { return ((first_date + date) * 24 + time) * hour; }

// The script gets no chart bar in which the data end.
struct Chart {
    const char* timeframe;
    std::size_t bars;
};
constexpr Chart charts[]{{"1W", 22}, {"2W", 11}, {"1M", 5}, {"3M", 2}};

struct Market {
    const char* hours;
    // In hours. Where a date opens on an evening before it, the first two count from that one. Without a break it goes
    // on where it pauses.
    int opens, pauses, goes_on, closes;
    int evening, monday;  // so many days ahead of its date a day opens, and a Monday
};
constexpr Market markets[]{{"0900-1600", 9, 12, 12, 16, 0, 0},         {"1700-1600", 17, 24, 0, 16, 1, 1},
                           {"1700-1700", 17, 24, 0, 17, 1, 1},         {"1700-0100,0900-1500", 17, 25, 9, 15, 1, 3},
                           {"1500-0500,0800-1300", 15, 29, 8, 13, 1, 3}};

constexpr std::array<const char*, 3> units{"D", "W", "M"};
using Shown = std::array<double, 4 * units.size()>;  // in the text without lookahead and with it, then made in the run

struct Look {
    Stamp time, close;
    std::size_t last_row;
    Shown shown;
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    const bool ahead;
    double price = 0;

    Made(source::PineRuntimeSecurityCursor made, bool lookahead) : cursor(std::move(made)), ahead(lookahead) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete || ahead) price = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;  // by the chart bar

    explicit Script(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    Shown now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < 2 * units.size(); ++i)
            register_security_eval(static_cast<int>(i), units[i % units.size()], input_tf_, i >= units.size(), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || place >= units.size()) now_[place] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < 2 * units.size(); ++i) {
            const std::string unit = units[i % units.size()];
            const bool ahead = i >= units.size();
            const auto handle = service.get_or_create({i + 1, unit, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(unit, ahead, false, false), ahead);
            });
            service.advance(handle, runtime_security_frontier());
            now_[2 * units.size() + i] = dynamic_cast<const Made&>(service.published(handle)).price;
        }
        looks.push_back({bar.timestamp, time_close(), static_cast<std::size_t>(bar.close), now_});
    }
};

std::string text(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto hours = (ms - at(-70, 0)) / hour;
    return "date " + std::to_string(hours / 24 - 70) + ' ' + std::to_string(hours % 24) + ":00";
}

// The exchange's bars of one timeframe, each by its first and its last row, counted from 1 on.
using Periods = std::vector<std::pair<std::size_t, std::size_t>>;

bool check(const Market& market, const Chart& chart) {
    std::vector<Bar> rows, days;
    std::array<Periods, units.size()> periods;
    std::array<int, units.size()> before{-1, -1, -1};
    std::size_t begins = 0;  // the first row of the holiday
    for (int date = 0; date <= last_date; ++date) {
        if (date % 7 > 4) continue;
        const int opens = date - (date % 7 == 0 ? market.monday : market.evening);
        std::size_t first = rows.size() + 1;
        const auto trade = [&](Stamp from, Stamp until) {
            for (; from < until; from += hour) {
                const auto k = static_cast<double>(rows.size() + 1);
                rows.push_back({k, k, k, k, 1, from});
            }
        };
        trade(at(opens, market.opens), at(opens, market.pauses));
        trade(at(date, market.goes_on), at(date, date == holiday ? 12 : market.closes));
        if (date == holiday) {
            begins = first;
            continue;
        }
        if (date == holiday + 1) first = begins;
        const std::size_t last = rows.size();
        const auto open = static_cast<double>(first), close = static_cast<double>(last);
        days.push_back({open, close, open, close, close - open + 1, at(date, 0)});
        const auto month = static_cast<int>(native_calendar::native_civil_date(first_date + date).month);
        const std::array<int, units.size()> its{date, date / 7, month};
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            if (its[unit] != std::exchange(before[unit], its[unit])) periods[unit].emplace_back(first, last);
            periods[unit].back().second = last;
        }
    }
    Script script(market.hours);
    const bool taken = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart.timeframe);
    const auto name = std::string("[") + market.hours + ", a chart of " + chart.timeframe + "] ";
    const auto& looks = script.looks;
    if (!taken || !script.last_error().empty() || looks.size() != chart.bars) {
        std::cerr << "NOT COMPARED " << name << looks.size() << " chart bars, expected " << chart.bars << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const bool of_weeks = std::string(chart.timeframe) == "1W";
    for (std::size_t at_bar = 0; at_bar < looks.size(); ++at_bar) {
        const Look& look = looks[at_bar];
        const std::size_t opened_with = at_bar ? looks[at_bar - 1].last_row + 1 : 1;
        const auto say = [&](const std::string& what, const std::string& right, const std::string& got) {
            ok = false;
            std::cerr << "FAIL " << name << what << " on the chart bar of " << text(look.time) << " with rows "
                      << opened_with << " to " << look.last_row << ": expected " << right << ", got " << got << '\n';
        };
        const auto ends = rows[look.last_row - 1].timestamp + hour;
        if (of_weeks && look.close != ends) say("time_close", text(ends), text(look.close));
        for (std::size_t request = 0; request < look.shown.size(); ++request) {
            const std::size_t unit = request % units.size();
            const bool ahead = request / units.size() % 2 != 0;
            // The chart's own timeframe reads the chart itself. The data can begin inside a chart bar. And nothing
            // comes behind the last row that would tell which bars are over with it.
            if (std::string("1") + units[unit] == chart.timeframe
                || (ahead ? look.time < rows.front().timestamp : look.last_row == rows.size())) continue;
            double right = 0;
            for (const auto& [first, last] : periods[unit])
                if (ahead ? first <= opened_with : last <= look.last_row) right = static_cast<double>(last);
            if (look.shown[request] == right) continue;
            say(std::string("\"") + units[unit] + '"' + (ahead ? " with lookahead" : "")
                    + (request < 2 * units.size() ? "" : ", made while it runs"),
                std::to_string(static_cast<int>(right)), std::to_string(static_cast<int>(look.shown[request])));
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts) ok &= check(market, chart);
    return ok ? 0 : 1;
}
