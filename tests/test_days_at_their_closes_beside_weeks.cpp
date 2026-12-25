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

// A chart of weeks or months and the exchange's own days beside it can come from two files: the chart's bars are
// stamped at their openings or at midnight, and each day where it ends. "A file with a bar stamped at Friday's close
// stamps each day where it ends", and a day "counts as the date on which it trades, whether your file stamps it at its
// opening or at its close" (docs/pages/mtf.md). A week opens at the price of its first day, so the chart's own bars
// tell such a file from one that stamps each day at the close before it. Then every request shows what is right: with
// lookahead the day, the two weeks or the month in which the chart bar opens, and without it the last one that has
// ended by the chart bar's end. A week's last day is never the first one of the next week. So it is in weeks without a
// day off of which nobody has told the run anything, and with days off by their dates or by the list of all trading
// days, whether the script's text names the request or the script makes it while it runs.
//
// A single day is shorter than the chart's bars. With lookahead such a request shows "the last bar that isn't stamped
// behind the chart bar's own opening" (the same page). A share opens behind midnight, so there it is the day before.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_monday = on(1, 6);  // from there on two weeks are counted
// A Monday that opens two weeks, the first day of a month, and a Friday that ends another one.
constexpr Stamp off[]{on(2, 17), on(5, 1), on(5, 30)};
enum class Told { nothing, dates, all_days };
constexpr const char* told_names[]{"nothing told", "the days off told by their dates", "all trading days told"};
bool trades(Stamp date, Told told) {
    for (const Stamp one : off)
        if (told != Told::nothing && one == date) return false;
    return weekday(date) < 5;
}

struct Market {
    const char *hours, *zone, *type;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; an evening opens ahead of it
    bool night;         // one apart from the day: it trades behind the last date that did

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date, Told told) const {
        if (!night) return at(date, opens);
        do --date; while (!trades(date, told));
        return at(date + 1, opens);
    }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", "stock", 300, 570, 960, false},
                           {"1700-1600", "Etc/GMT+6", "futures", 360, -420, 960, false},
                           {"1800-1700", "Etc/GMT+5", "futures", 300, -360, 1020, false},
                           {"1700-1700", "Etc/GMT+5", "futures", 300, -420, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", "futures", -480, -540, 825, true}};

// Each of them begins with the first day of all that it asks for and ends with the last one.
struct Chart {
    const char* timeframe;
    Stamp first, last;
    std::array<const char*, 3> asked;
};
constexpr Chart charts[]{{"1W", on(2, 3), on(8, 29), {"1D", "2W", "1M"}},
                         {"1M", on(1, 1), on(6, 30), {"1D", "2M", "3M"}}};

// Tells the bars of a timeframe apart.
Stamp bar_of(const std::string& timeframe, Stamp date) {
    const int count = timeframe[0] - '0';
    if (timeframe[1] == 'D') return date;
    if (timeframe[1] == 'W') return (date - first_monday) / (7 * count);
    return (native_calendar::native_civil_date(date).month - 1) / count;
}

enum class Stamped { opening, midnight, midnight_utc };
constexpr const char* stamped_names[]{"its openings", "midnight", "midnight in UTC"};

// The numbers of a requested bar's first and last day, zero for none.
struct Look {
    double open = 0, close = 0;

    bool operator==(const Look& other) const { return open == other.open && close == other.close; }
};
std::ostream& operator<<(std::ostream& out, const Look& look) { return out << look.open << " to " << look.close; }

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Look look;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) look = {bar.open, bar.close};
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Asks for each timeframe with lookahead, on the even places, and without it: first in its text, then while it runs.
constexpr std::size_t in_text = 6;
struct Script final : source::PineStrategyHost {
    using Looks = std::array<Look, 2 * in_text>;
    std::vector<Looks> looks;  // by chart bar

    Script(const Market& market, const Chart& chart) : asked_(chart.asked.begin(), chart.asked.end()) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        runtime_contexts().enable_history();
    }

private:
    Look made(std::size_t id) {
        const auto& timeframe = asked_[id / 2];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({in_text + id, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, id % 2 == 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).look;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < in_text; ++id)
            register_security_eval(static_cast<int>(id), asked_[id / 2], input_tf_, id % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 0) known_[static_cast<std::size_t>(id)] = {bar.open, bar.close};
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t id = 0; id < in_text; ++id) known_[in_text + id] = made(id);
        looks.push_back(known_);
    }

    const std::vector<std::string> asked_;
    Looks known_{};
};

bool check(const Market& market, const Chart& chart, Stamped stamped, Told told) {
    std::vector<Stamp> dates;
    std::vector<Bar> bars, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<int> last_day;  // of each chart bar, counted from 0
    for (Stamp date = chart.first; date <= chart.last; ++date) {
        if (!trades(date, told)) continue;
        const Stamp opens = market.opening(date, told), closes = market.at(date, market.closes);
        const Stamp stamps[]{opens, market.at(date, 0), date * 86'400'000};
        const double number = static_cast<double>(dates.size() + 1);
        if (dates.empty() || bar_of(chart.timeframe, dates.back()) != bar_of(chart.timeframe, date)) {
            bars.push_back({number, number, number, number, 0, stamps[static_cast<int>(stamped)]});
            last_day.push_back(0);
        }
        bars.back().high = bars.back().close = number;
        bars.back().volume += 1;
        last_day.back() = static_cast<int>(dates.size());
        days.push_back({number, number, number, number, 1, closes});
        list.emplace_back(opens, closes);
        dates.push_back(date);
    }
    const auto name = std::string("[") + market.hours + ", a chart of " + chart.timeframe + " at "
        + stamped_names[static_cast<int>(stamped)] + ", the exchange's days at their closes, "
        + told_names[static_cast<int>(told)] + "] ";
    Script script(market, chart);
    bool taken = told != Told::all_days || script.set_symbol_calendar(list);
    for (const Stamp one : off) {
        const auto civil = native_calendar::native_civil_date(one);
        if (told == Told::dates)
            taken = taken && script.add_session_holiday(
                static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day));
    }
    if (taken && script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())))
        script.run(bars.data(), static_cast<int>(bars.size()), chart.timeframe, chart.timeframe);
    if (!taken || !script.last_error().empty() || script.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << bars.size() << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const int count = static_cast<int>(dates.size());
    for (std::size_t id = 0; id < 2 * in_text; ++id) {
        const std::string timeframe = chart.asked[id % in_text / 2];
        const bool ahead = id % 2 == 0;
        const auto same = [&](int day, int other) {
            return other >= 0 && other < count
                && bar_of(timeframe, dates[static_cast<std::size_t>(day)])
                    == bar_of(timeframe, dates[static_cast<std::size_t>(other)]);
        };
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            // A day of the requested bar: the chart bar's first one, or the last one in it that ends such a bar.
            int first = ahead ? (bar ? last_day[bar - 1] + 1 : 0) : last_day[bar];
            if (ahead && timeframe == "1D"
                && market.opening(dates[static_cast<std::size_t>(first)], told) > bars[bar].timestamp) --first;
            while (!ahead && first >= 0 && same(first, first + 1)) --first;
            int last = first;
            while (first > 0 && same(first, first - 1)) --first;
            while (last >= 0 && same(last, last + 1)) ++last;
            const Look right = first < 0 ? Look{} : Look{first + 1.0, last + 1.0}, &shown = script.looks[bar][id];
            if (shown == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << timeframe << '"' << (ahead ? " with lookahead" : "")
                      << (id < in_text ? "" : ", made while it runs") << ", first on chart bar " << bar + 1 << " of "
                      << bars.size() << ": expected the days " << right << ", got " << shown << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts)
            for (const Stamped stamped : {Stamped::opening, Stamped::midnight, Stamped::midnight_utc})
                for (const Told told : {Told::nothing, Told::dates, Told::all_days}) {
                    // The hours have the night ahead of a day off on another evening than the one on which it traded.
                    if (market.night && told == Told::dates) continue;
                    ok &= check(market, chart, stamped, told);
                }
    return ok ? 0 : 1;
}
