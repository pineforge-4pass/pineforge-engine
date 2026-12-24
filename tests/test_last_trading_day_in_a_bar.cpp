#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// In a bar of several days, of a week or of a month, the chart's own or a requested one,
// time_tradingday is the last trading day of that bar, at 0:00 UTC of its date. Recorded on
// TradingView in requests of "2D", "W" and "M" and on each bar of a weekly chart, and its page on time
// says so of every timeframe above a day. So a Friday that is off gives the Thursday before it, and a
// month whose last day is off the day before that one. It is the same in a request that is known
// before the run, in one that the script makes while it runs and in one of another symbol, with
// lookahead and without, over history and live, where a week or a month that isn't over yet has the
// last day that the hours and the lists give it. The chart and a request of its own timeframe say the
// same. The dates, the hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
const std::string other = "TEST:OTHER";

// Dates of 2030 in days since 1970. 1 January is a Tuesday.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp first = on(1, 7), live_from = on(1, 23), last = on(3, 8);  // the chart: Monday to Friday
constexpr Stamp friday_off = on(1, 18), month_end_off = on(2, 28);

// The times are in UTC, in minutes from midnight of the trading date.
struct Hours {
    const char* text;
    int opens, closes;
    bool every_day;  // no date is off
};
constexpr Hours by_day{"0930-1600", 570, 960, false};
constexpr Hours overnight{"1700-1600", -420, 960, false};  // Monday opens on Sunday evening
constexpr Hours always{"24x7", 0, 1440, true};

Stamp opening(const Hours& hours, Stamp date) { return (date * 1440 + hours.opens) * minute; }
Stamp ending(const Hours& hours, Stamp date) { return (date * 1440 + hours.closes) * minute; }

// The trading dates from 1 January on, and beyond the chart's end.
std::vector<Stamp> dates_of(const Hours& hours) {
    std::vector<Stamp> dates;
    for (auto date = on(1, 1); date <= on(4, 12); ++date)
        if (hours.every_day || ((date + 3) % 7 < 5 && date != friday_off && date != month_end_off))
            dates.push_back(date);
    return dates;
}

constexpr const char* timeframes[]{"2D", "W", "M"};

// The number of the bar that holds the trading date at `place`. Several days count from 1 January.
Stamp period(const std::string& timeframe, const std::vector<Stamp>& dates, std::size_t place) {
    if (timeframe.back() == 'D') return static_cast<Stamp>(place) / (timeframe[0] - '0');
    if (timeframe == "W") return (dates[place] + 3) / 7;
    return native_calendar::native_civil_date(dates[place]).month;
}

// The places of the first and of the last trading date in that bar.
std::pair<std::size_t, std::size_t> ends_of(const std::string& timeframe, const std::vector<Stamp>& dates,
                                            std::size_t place) {
    const auto same = [&](std::size_t next) {
        return period(timeframe, dates, next) == period(timeframe, dates, place);
    };
    auto from = place, to = place;
    while (from > 0 && same(from - 1)) --from;
    while (to + 1 < dates.size() && same(to + 1)) ++to;
    return {from, to};
}

enum class Told { days_off, all_days };
enum class Made { before, during, of_another };
constexpr const char* made_names[]{"", ", made during the run", ", of another symbol"};

struct Ask {
    std::string timeframe;
    bool ahead;  // lookahead
    Made made;
};

struct Chart final : source::PineStrategyHost {
    const std::vector<Ask>& asks;
    std::vector<Stamp> shown;  // time_tradingday in the bar that each request gave last, 0 before it
    std::vector<std::pair<Stamp, std::vector<Stamp>>> reads;  // with the chart bar's time

    explicit Chart(const std::vector<Ask>& list) : asks(list), shown(list.size()), cursors_(list.size()) {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const auto& ask = asks[i];
            const int id = static_cast<int>(i);
            if (ask.made == Made::before) register_security_eval(id, ask.timeframe, input_tf_, ask.ahead, false);
            if (ask.made == Made::of_another)
                register_security_eval(id, other, ask.timeframe, input_tf_, ask.ahead, false, false);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        take(static_cast<std::size_t>(id), bar, complete);
    }
    void on_source_bar(const Bar& bar) override {
        const auto index = static_cast<std::uint64_t>(reads.size());
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (asks[i].made != Made::during) continue;
            auto& cursor = cursors_[i];
            if (!cursor)
                cursor.emplace(make_runtime_security_cursor(asks[i].timeframe, asks[i].ahead, false, false, false));
            cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool complete) {
                source::PineRuntimeSecurityScope scope(*this, *cursor);
                take(i, requested, complete);
            }, [] {});
        }
        reads.emplace_back(bar.timestamp, shown);
    }

private:
    std::vector<std::optional<source::PineRuntimeSecurityCursor>> cursors_;

    void take(std::size_t i, const Bar& bar, bool complete) {
        if (complete || asks[i].ahead) shown[i] = pine_time_tradingday_calendar(bar.timestamp);
    }
};

std::string date_text(Stamp ms) {
    if (!ms) return "none";
    const auto date = native_calendar::native_civil_date(ms / (1440 * minute));
    return std::to_string(date.year) + '-' + std::to_string(date.month) + '-' + std::to_string(date.day)
        + (ms % (1440 * minute) ? " and some time" : "");
}

int number(Stamp day) {
    const auto date = native_calendar::native_civil_date(day);
    return static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
}

// What the run knows of the days, for the chart's symbol and for the other one.
bool tell(source::PineStrategyHost& chart, const Hours& hours, Told told, const std::vector<Stamp>& dates) {
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(hours.text);
    // The data begin in December, so January's first days count.
    chart.set_syminfo_metadata("security_range_start_ms", static_cast<double>(on(1, 1) - 31) * 1440 * minute);
    bool taken = chart.set_syminfo_string("tickerid", "TEST:OWN") && chart.set_symbol_facts(other, "timezone", "UTC")
        && chart.set_symbol_facts(other, "session", hours.text);
    if (hours.every_day) return taken;
    if (told == Told::days_off) {
        for (const auto day : {friday_off, month_end_off})
            taken = taken && chart.add_session_holiday(number(day))
                && chart.set_symbol_facts(other, "session_holidays", std::to_string(number(day)));
        return taken;
    }
    SessionDates days;
    std::string text;
    for (const auto date : dates) {
        days.emplace_back(opening(hours, date), ending(hours, date));
        text += (text.empty() ? "" : "\n") + std::to_string(opening(hours, date)) + ','
            + std::to_string(ending(hours, date));
    }
    return taken && chart.set_symbol_calendar(std::move(days))
        && chart.set_symbol_facts(other, "session_calendar", text);
}

bool check(const Hours& hours, Told told, const std::string& timeframe, bool live) {
    const auto dates = dates_of(hours);
    // An hourly chart has the first and the last hour of each day.
    struct ChartBar {
        std::size_t place;  // of its trading date
        bool ends;          // that date
    };
    std::vector<Bar> bars;
    std::vector<ChartBar> held;
    std::size_t known = 0;
    for (std::size_t place = 0; place < dates.size(); ++place) {
        const auto date = dates[place];
        if (date < first || date > last) continue;
        if (date < live_from) known = bars.size() + (timeframe == "D" ? 1 : 2);
        std::vector<Stamp> opens{opening(hours, date)};
        if (timeframe != "D") opens.push_back(opens[0] + (hours.closes - hours.opens - 1) / 60 * 60 * minute);
        for (const auto at : opens) {
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, at});
            held.push_back({place, at == opens.back()});
        }
    }

    std::vector<Ask> asks;
    for (const char* asked : timeframes)
        for (const bool ahead : {false, true}) {
            asks.push_back({asked, ahead, Made::before});
            asks.push_back({asked, ahead, Made::during});
            if (!live) asks.push_back({asked, ahead, Made::of_another});  // a live run takes no other symbol
        }
    Chart chart(asks);
    bool played = tell(chart, hours, told, dates);
    for (const char* asked : timeframes) {
        if (live) break;
        std::vector<Bar> feed;
        std::vector<Stamp> ends;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto [from, to] = ends_of(asked, dates, held[i].place);
            const auto opens = opening(hours, dates[from]);
            if (feed.empty() || feed.back().timestamp != opens) {
                feed.push_back({10, 10, 10, 10, 1, opens});
                ends.push_back(ending(hours, dates[to]));
            }
        }
        played = played
            && chart.set_symbol_feed(other, asked, feed.data(), ends.data(), static_cast<int>(feed.size()));
    }
    if (live) {
        played = played && chart.stream_begin(bars.data(), static_cast<int>(known), timeframe, timeframe);
        for (auto i = known; played && i < bars.size(); ++i)
            played = chart.stream_advance_time(bars[i].timestamp) && chart.stream_push_bar(bars[i]);
        played = played && chart.stream_end(false);
    } else if (played) {
        chart.run(bars.data(), static_cast<int>(bars.size()), timeframe, timeframe);
    }
    const std::string name = std::string(hours.text)
        + (hours.every_day ? "" : told == Told::days_off ? ", days off listed" : ", all trading days listed")
        + ", a chart of " + timeframe + (live ? ", live" : "");
    if (!played || chart.last_run_status() || !chart.last_error().empty() || chart.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " chart bars without an error, got "
                  << chart.reads.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const auto& ask = asks[request];
        std::size_t wrong = 0;
        std::string line;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            auto [from, to] = ends_of(ask.timeframe, dates, held[i].place);
            // With lookahead it is the bar that holds this chart bar, else the last one that is over.
            const bool over = ask.ahead || (held[i].place == to && held[i].ends);
            const bool before = !over && from > 0 && dates[from - 1] >= first;
            const Stamp want = (over ? dates[to] : before ? dates[from - 1] : 0) * 1440 * minute;
            const auto got = chart.reads[i].second[request];
            if (got == want || wrong++) continue;
            line = "first on the chart bar of " + date_text(dates[held[i].place] * 1440 * minute) + ": expected "
                + date_text(want) + ", got " + date_text(got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", \"" << ask.timeframe << '"' << (ask.ahead ? ", lookahead" : "")
                  << made_names[static_cast<int>(ask.made)] << ": " << wrong << " of " << bars.size()
                  << " chart bars, " << line << '\n';
    }
    return ok;
}

// time_tradingday on each bar of a chart, and there in a request of the chart's own timeframe.
struct Charted final : source::PineStrategyHost {
    const std::string& timeframe;
    std::vector<std::pair<Stamp, Stamp>> reads;

    explicit Charted(const std::string& own) : timeframe(own) {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        asked_ = pine_time_tradingday_calendar(bar.timestamp);
    }
    void on_source_bar(const Bar&) override {
        reads.emplace_back(pine_time_tradingday_calendar(current_bar_.timestamp), asked_);
    }

private:
    Stamp asked_ = 0;
};

// The bars of such a chart are the market's own, or the run joins them from a row for each trading day.
enum class Fed { own, own_live, joined, joined_live };
constexpr const char* fed_names[]{"", ", live", ", joined from daily rows", ", joined from daily rows, live"};

bool check_chart(const Hours& hours, Told told, const std::string& timeframe, Fed fed) {
    const bool joined = fed == Fed::joined || fed == Fed::joined_live;
    const auto dates = dates_of(hours);
    std::vector<Bar> rows;
    std::vector<Stamp> wanted;  // for each bar of the chart
    std::size_t known = 0;
    for (std::size_t place = 0; place < dates.size() && dates[place] <= last; ++place) {
        const auto [from, to] = ends_of(timeframe, dates, place);
        // The data begin with a whole bar.
        if (rows.empty() && (place != from || (timeframe != "M" && dates[place] < first))) continue;
        if (joined || place == from) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, opening(hours, dates[place])});
            if (dates[place] < live_from) known = rows.size();
        }
        // A joined bar that isn't over at the end of the rows isn't calculated.
        if (place == (joined ? to : from)) wanted.push_back(dates[to] * 1440 * minute);
    }
    Charted chart(timeframe);
    const std::string input = joined ? "D" : timeframe;
    bool played = tell(chart, hours, told, dates);
    if (fed == Fed::own_live || fed == Fed::joined_live) {
        played = played && chart.stream_begin(rows.data(), static_cast<int>(known), input, timeframe);
        for (auto i = known; played && i < rows.size(); ++i)
            played = (!joined || chart.stream_advance_time(rows[i].timestamp)) && chart.stream_push_bar(rows[i]);
        played = played && chart.stream_end(false);
    } else if (played) {
        chart.run(rows.data(), static_cast<int>(rows.size()), input, timeframe);
    }
    const std::string name = std::string(hours.text)
        + (hours.every_day ? "" : told == Told::days_off ? ", days off listed" : ", all trading days listed")
        + ", on a chart of " + timeframe + fed_names[static_cast<int>(fed)];
    if (!played || chart.last_run_status() || !chart.last_error().empty() || chart.reads.size() != wanted.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << wanted.size() << " chart bars without an error, got "
                  << chart.reads.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto compare = [&](const char* where, Stamp std::pair<Stamp, Stamp>::*read) {
        std::size_t wrong = 0, bar = 0;
        for (std::size_t i = 0; i < wanted.size(); ++i)
            if (chart.reads[i].*read != wanted[i] && !wrong++) bar = i;
        if (!wrong) return;
        ok = false;
        std::cerr << "FAIL " << name << ", " << where << ": " << wrong << " of " << wanted.size()
                  << " chart bars, first on bar " << bar + 1 << ": expected " << date_text(wanted[bar]) << ", got "
                  << date_text(chart.reads[bar].*read) << '\n';
    };
    compare("the chart's bar", &std::pair<Stamp, Stamp>::first);
    compare("a request of its timeframe", &std::pair<Stamp, Stamp>::second);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Hours& hours : {by_day, overnight, always})
        for (const Told told : {Told::days_off, Told::all_days}) {
            if (hours.every_day && told == Told::all_days) continue;  // nothing to tell
            for (const char* chart : {"60", "D"})
                for (const bool live : {false, true}) ok &= check(hours, told, chart, live);
            for (const std::string chart : {"2D", "3D", "W", "M"})
                for (const Fed fed : {Fed::own, Fed::own_live, Fed::joined, Fed::joined_live}) {
                    // A live run takes no own bars of several days over a weekend. Which week or month it waits for,
                    // the hours and the days off say.
                    if (fed == Fed::own_live && (chart.back() == 'D' || told == Told::all_days)) continue;
                    ok &= check_chart(hours, told, chart, fed);
                }
        }
    return ok ? 0 : 1;
}
