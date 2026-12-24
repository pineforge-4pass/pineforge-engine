#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Some markets open at 19:00, and in one half of the year that is midnight in UTC: Chicago's grains in summer, others
// in New York in winter. The exchange's daily bars are stamped at their openings, on the evening before the date. So
// half of a year's stamps look like those of a file whose bars carry only their dates, and all of them stand for their
// own openings. Recorded on TradingView for one of these grains since 2013: the bar of a Monday opens on Sunday at
// 19:00, in summer and in winter, and no bar opens on a Friday's evening.
//
// A chart of weeks or months that the run joins from these bars shows the opening of its first day: in winter, in
// summer, over both changes of the clock, and behind a Monday off of which the run is told. Told by nobody, the chart
// "opens each bar on its first weekday, also if no bar came on it" (docs/pages/timeframes.md). Another symbol goes by
// that moment: with lookahead it shows its last bar "that opened by the chart bar's open" (docs/pages/mtf.md).
//
// That goes for the exchange's own text of the grains, 1900-0745,0830-1320, too. Its hours alone put the night of a
// Monday on Friday's evening, but "if the market trades it on Sunday's evening instead, the bars show it: ... the
// exchange's own daily bars by their stamps". And for a Monday without a bar "the market's other Mondays tell on which
// evening it trades" (docs/pages/timeframes.md). A chosen range holds the bars that open in it, for its plan as for the
// run: one that begins on a Saturday has the week behind it, whether that week's Monday is off or not.
//
// A live run takes the exchange's daily bars, or trades, and gives each week the time that it has in the run over all
// of these days: one "whose history has none of" those Mondays "takes the first one that comes". The week inside which
// the data begin has none ahead of it, so both runs open it where the hours do (docs/pages/timeframes.md).
//
// Another market does trade the night of a Monday on Friday's evening. Recorded on TradingView
// (tests/fixtures/time_tradingday_tv): the day of Monday, 5 October 2026, opened on Friday, the 2nd, at 15:00. Weeks
// and months open there, too, whether the daily bars are stamped at their openings or carry only their dates.
//
// The other way round a chart that trades around the clock shows such a day with lookahead from its opening on, and
// never before it.
//
// The dates are those of 2025. The clock changes on Sunday, 9 March, and on Sunday, 2 November. The two Mondays off are
// 17 February and 1 September. The prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, whole_day = 24 * hour;
// A date is a day of the year. Day 0 is Wednesday, 1 January 2025.
constexpr Stamp new_year = 20'089 * whole_day;
constexpr int first = 33, last = 331;                // Monday, 3 February, and Friday, 28 November
constexpr int summer_from = 67, summer_until = 305;  // the Sundays on which the clock changes
constexpr int off[]{47, 243};
constexpr int months[]{0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365};

constexpr int weekday(int date) { return (date + 2) % 7; }  // 0 is a Monday
bool trades(int date) { return weekday(date) < 5 && std::find(std::begin(off), std::end(off), date) == std::end(off); }
int month_of(int date) {
    return static_cast<int>(std::upper_bound(std::begin(months), std::end(months), date) - std::begin(months)) - 1;
}

struct Market {
    const char *zone, *hours;
    int behind_utc;       // so many minutes in winter, and an hour less in summer
    int evening, monday;  // when its days open on the evening before, and a Monday's, from midnight before Sunday on
    int closes;           // the times are in minutes of the exchange's clock
    bool changes = true;  // whether this clock goes forward in summer

    Stamp at(int date, int minutes) const {  // behind two in the morning
        const bool summer = changes && summer_from <= date && date < summer_until;
        return new_year + date * whole_day + (minutes + behind_utc - (summer ? 60 : 0)) * minute;
    }
    Stamp opening(int date) const { return at(date - 1, weekday(date) == 0 ? monday : evening); }
    Stamp close(int date) const { return at(date, closes); }
    std::string name() const { return std::string(hours) + " in " + zone; }
    // A time as the exchange's clock shows it, such as Su 3-9 19:00.
    std::string when(Stamp time) const {
        const bool summer = changes && at(summer_from, 180) <= time && time < at(summer_until, 120);
        const auto minutes = (time - new_year) / minute - behind_utc + (summer ? 60 : 0);
        const int date = static_cast<int>(minutes / 1440), of_day = static_cast<int>(minutes % 1440);
        constexpr const char* names[]{"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
        const auto two = [](int number) { return std::to_string(100 + number).substr(1); };
        return std::string(names[weekday(date)]) + ' ' + std::to_string(month_of(date) + 1) + '-'
            + std::to_string(date - months[month_of(date)] + 1) + ' ' + two(of_day / 60) + ':' + two(of_day % 60);
    }
};
// The first three are as TradingView gives them for a symbol, the other two as the exchange writes them.
constexpr Market markets[]{{"America/Chicago", "1900-1320", 360, 1140, 1140, 800},
                           {"America/New_York", "1900-1730", 300, 1140, 1140, 1050},
                           {"America/New_York", "1900-1900:3456|1700F-1900:2", 300, 1140, 1020, 1140},
                           {"America/Chicago", "1900-0745,0830-1320", 360, 1140, 1140, 800},
                           {"America/Chicago", "1900-0745,0830-1320:23456", 360, 1140, 1140, 800}};
constexpr Market on_friday{"Asia/Taipei", "1500-0500,0845-1345", -480, 900, 900 - 2 * 1440, 825, false};

// The bars of one symbol: hours around the clock, or a market's days, which have their date for a price.
struct Feed {
    std::vector<Bar> bars;
    std::vector<Stamp> closes;
};
Feed around_the_clock() {
    Feed feed;
    for (Stamp at = new_year + (first - 14) * whole_day; at < new_year + (last + 7) * whole_day; at += hour) {
        feed.bars.push_back({1, 1, 1, 1, 1, at});
        feed.closes.push_back(at + hour);
    }
    return feed;
}
Feed days_of(const Market& market) {
    Feed feed;
    for (int date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        const double price = date;
        feed.bars.push_back({price, price, price, price, 1, market.opening(date)});
        feed.closes.push_back(market.close(date));
    }
    return feed;
}

struct Read {
    Stamp time, shown;  // of the chart bar, and what the request shows
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;

    // `asked` is the timeframe of the other symbol's request, if there is one.
    Script(const char* zone, const char* hours, const char* type, const char* asked = "") : asked_(asked) {
        set_syminfo_type(type);
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
    }
    bool give_other(const char* zone, const char* hours, const Feed& feed) {
        return set_symbol_facts("TEST:B", "timezone", zone) && set_symbol_facts("TEST:B", "session", hours)
            && set_symbol_feed("TEST:B", asked_, feed.bars.data(), feed.closes.data(),
                               static_cast<int>(feed.bars.size()));
    }
    void play(const Feed& rows, const std::string& input, const std::string& chart) {
        run(rows.bars.data(), static_cast<int>(rows.bars.size()), input, chart);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!asked_.empty()) register_security_eval(0, std::string("TEST:B"), asked_, input_tf_, true, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        shown_ = asked_ == "1D" ? static_cast<Stamp>(bar.close) : bar.timestamp;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, shown_}); }

    const std::string asked_;
    Stamp shown_ = 0;
};

// The bars that show something else: how many, and the first ones of them.
struct Wrong {
    std::string words;
    int count = 0;

    void add(const std::string& expected, const std::string& got) {
        if (++count <= 6) words += "\n    expected " + expected + ", got " + got;
    }
    bool none(const std::string& name, std::size_t bars) const {
        if (count) std::cerr << "FAIL " << name << ": " << count << " of " << bars << " bars" << words << '\n';
        return count == 0;
    }
};

bool compared(const Script& script, bool taken, const std::string& name, std::size_t bars) {
    if (taken && script.last_error().empty() && script.reads.size() == bars) return true;
    std::cerr << "NOT COMPARED " << name << ": expected " << bars << " chart bars without an error, got "
              << script.reads.size() << " and '" << script.last_error() << "'\n";
    return false;
}

// A chart that the run joins from the market's daily bars. `dates`: they are stamped at midnight in UTC.
bool joined(const Market& market, const std::string& chart, bool told, bool dates = false) {
    std::vector<int> begins;  // the first date of each chart bar. A Monday off counts as long as nobody tells the run
    for (int date = first, held = -1; date <= last; ++date) {
        const int bar = chart == "1W" ? (date + 2) / 7 : month_of(date);
        if (!(told ? trades(date) : weekday(date) < 5) || bar == held) continue;
        begins.push_back(date);
        held = bar;
    }
    Script script(market.zone, market.hours, "futures", "60");
    bool taken = script.give_other("UTC", "24x7", around_the_clock());
    if (told) taken = script.add_session_holiday(20250217) && script.add_session_holiday(20250901) && taken;
    auto days = days_of(market);
    if (dates) for (auto& bar : days.bars) bar.timestamp = new_year + static_cast<Stamp>(bar.close) * whole_day;
    if (taken) script.play(days, "1D", chart);
    const auto name = market.name() + ", a chart of " + chart + " from its daily bars" + (dates ? " at midnight" : "")
        + ", two Mondays off " + (told ? "told" : "not told");
    if (!compared(script, taken, name, begins.size())) return false;
    Wrong time, shown;
    for (std::size_t bar = 0; bar < begins.size(); ++bar) {
        const auto opens = market.opening(begins[bar]);
        const auto& read = script.reads[bar];
        if (read.time != opens) time.add(market.when(opens), market.when(read.time));
        if (read.shown != opens) shown.add(market.when(opens), market.when(read.shown));
    }
    const bool right = time.none(name + ", time", begins.size());
    return shown.none(name + ", another symbol's hour with lookahead", begins.size()) && right;
}

// Weeks over a range that begins on the Saturday ahead of the first Monday off, of which nobody tells the run.
bool ranged(const Market& market) {
    const auto days = days_of(market);
    const Stamp start = new_year + (off[0] - 2) * whole_day + 12 * hour, end = new_year + (last + 7) * whole_day;
    std::uint64_t ahead = 0, inside = 0;
    for (int monday = first; monday <= last; monday += 7) ++(market.opening(monday) < start ? ahead : inside);

    const auto plan = plan_selected_primary(days.bars.data(), days.bars.size(),
                                            {start, end, days.bars.front().timestamp, 10, "1D", "1W", "UTC",
                                             market.zone, market.hours});
    Script script(market.zone, market.hours, "futures");
    BacktestEngine& engine = script;
    const pf_selected_window_config_v1 window{sizeof(pf_selected_window_config_v1), 1, start, end};
    const bool set = strategy_set_selected_window_v1(&engine, &window) == 0;
    if (set) script.play(days, "1D", "1W");
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    const bool counted = strategy_selected_window_counts_v1(&engine, &counts) == 0;

    const auto name = market.name() + ", weeks from the Saturday ahead of a Monday off that is not told";
    if (!set || !counted || !script.last_error().empty() || plan.status != SelectedPlanStatus::Ok) {
        std::cerr << "NOT COMPARED " << name << ": the plan names '" << plan.option << "', and the run says '"
                  << script.last_error() << "'\n";
        return false;
    }
    if (plan.available_script_bars == ahead && plan.window_script_bars == inside
        && counts.preroll_script_bars == ahead && counts.window_script_bars == inside) return true;
    std::cerr << "FAIL " << name << ": expected " << ahead << " weeks ahead of the range and " << inside
              << " in it, the plan has " << plan.available_script_bars << " and " << plan.window_script_bars
              << ", the run " << counts.preroll_script_bars << " and " << counts.window_script_bars << '\n';
    return false;
}

// Weeks in a live run, from Wednesday, 5 February, to Friday, 28 February. Nobody tells it of the Monday off. Behind
// the `known` first days each one comes as its bar, and the run is told when it is Saturday's noon and when the Monday
// off is over. Or it comes as two trades, one in its night and one shortly before its close.
bool live(const Market& market, int known, bool by_trades) {
    constexpr int from = 35, until = 58;
    const auto year = days_of(market);
    Feed days;
    for (std::size_t day = 0; day < year.bars.size(); ++day) {
        if (year.bars[day].close < from || year.bars[day].close > until) continue;
        days.bars.push_back(year.bars[day]);
        days.closes.push_back(year.closes[day]);
    }
    Script whole(market.zone, market.hours, "futures"), script(market.zone, market.hours, "futures");
    whole.play(days, "1D", "1W");
    bool taken = script.stream_begin(days.bars.data(), known, "1D", "1W");
    std::uint64_t number = 0;
    for (auto day = static_cast<std::size_t>(known); taken && day < days.bars.size(); ++day) {
        const auto& bar = days.bars[day];
        if (by_trades) {
            taken = script.stream_push_tick({bar.timestamp + 5'000, ++number, bar.open, 1})
                && script.stream_push_tick({days.closes[day] - minute, ++number, bar.open, 1});
            continue;
        }
        const int date = static_cast<int>(bar.close);
        const Stamp passed = weekday(date) == 0 ? market.at(date - 2, 720) : market.close(date - 1);
        if (days.closes[day - 1] < passed && passed < bar.timestamp) taken = script.stream_advance_time(passed);
        taken = taken && script.stream_push_bar(bar);
    }
    if (by_trades) taken = taken && script.stream_advance_time(market.at(until + 2, 1200));
    taken = taken && script.stream_end(false);

    constexpr std::size_t weeks = 4;
    const auto name = market.name() + ", weeks live behind " + std::to_string(known) + " of its days, by "
        + (by_trades ? "trades" : "bars");
    if (!compared(whole, true, name + ", the run over all of them", weeks) || !compared(script, taken, name, weeks))
        return false;
    Wrong time;
    for (std::size_t week = 0; week < weeks; ++week) {
        const auto opens = week ? market.opening(first + 7 * static_cast<int>(week)) : whole.reads[0].time;
        for (const auto* const run : {&whole, &script}) {
            const auto got = run->reads[week].time;
            if (got != opens) time.add(market.when(opens), market.when(got) + (run == &whole ? " at once" : " live"));
        }
    }
    return time.none(name, 2 * weeks);
}

// Two weeks made of weekly bars, which the exchange stamps at their Monday's opening: all at once, and live behind the
// first four. The first pair can have its first week ahead of the data.
bool pairs_of_weeks(const Market& market) {
    std::vector<Bar> weeks;
    for (int monday = 61; monday <= 145; monday += 7) weeks.push_back({1, 1, 1, 1, 1, market.opening(monday)});
    Script whole(market.zone, market.hours, "futures"), script(market.zone, market.hours, "futures");
    whole.run(weeks.data(), static_cast<int>(weeks.size()), "1W", "2W");
    bool taken = script.stream_begin(weeks.data(), 4, "1W", "2W");
    for (std::size_t week = 4; taken && week < weeks.size(); ++week) taken = script.stream_push_bar(weeks[week]);
    taken = taken && script.stream_end(false);

    const auto name = market.name() + ", two weeks from its weekly bars";
    const auto bars = std::min(whole.reads.size(), script.reads.size());  // the last pair can lack its second week
    if (!taken || bars < 6) {
        std::cerr << "NOT COMPARED " << name << ": at once " << whole.reads.size() << " chart bars and '"
                  << whole.last_error() << "', live " << script.reads.size() << " and '" << script.last_error()
                  << "'\n";
        return false;
    }
    Wrong time;
    for (std::size_t bar = 0; bar < bars; ++bar) {
        const auto opens = whole.reads[bar].time, got = script.reads[bar].time;
        if (got != opens) time.add(market.when(opens), market.when(got) + " live");
        const bool a_week = std::any_of(weeks.begin(), weeks.end(), [&](const Bar& week) {
            return week.timestamp == opens;
        });
        if (bar && !a_week) time.add("the opening of a week", market.when(opens) + " at once");
    }
    return time.none(name, bars);
}

// The market's days beside a chart of hours around the clock.
bool requested(const Market& market) {
    const auto days = days_of(market), rows = around_the_clock();
    Script script("UTC", "24x7", "crypto", "1D");
    const bool taken = script.give_other(market.zone, market.hours, days);
    if (taken) script.play(rows, "60", "60");
    const auto name = market.name() + ", its day with lookahead on a chart of hours around the clock";
    if (!compared(script, taken, name, rows.bars.size())) return false;
    const auto text = [&](Stamp date) {
        return date ? "the day from " + market.when(market.opening(static_cast<int>(date))) : std::string("none");
    };
    Wrong shown;
    Stamp opened = 0;
    std::size_t day = 0;
    for (std::size_t bar = 0; bar < rows.bars.size(); ++bar) {
        const auto at = rows.bars[bar].timestamp;
        for (; day < days.bars.size() && days.bars[day].timestamp <= at; ++day)
            opened = static_cast<Stamp>(days.bars[day].close);
        const auto got = script.reads[bar].shown;
        if (got != opened) shown.add(text(opened) + " at " + market.when(at), text(got));
    }
    return shown.none(name, rows.bars.size());
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) {
        ok = requested(market) && ok;
        for (const char* chart : {"1W", "1M"})
            for (const bool told : {false, true}) ok = joined(market, chart, told) && ok;
    }
    for (const char* chart : {"1W", "1M"})
        for (const bool told : {false, true})
            for (const bool dates : {false, true}) ok = joined(on_friday, chart, told, dates) && ok;
    for (const auto* market : {&markets[3], &markets[4], &on_friday}) {
        ok = ranged(*market) && ok;
        ok = pairs_of_weeks(*market) && ok;
        for (const int known : {1, 4})
            for (const bool by_trades : {false, true}) ok = live(*market, known, by_trades) && ok;
    }
    return ok ? 0 : 1;
}
