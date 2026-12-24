#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A market such as that of corn trades the night of its Monday on Sunday's evening. On a chart of days or
// weeks that the run joins from shorter rows the bar of that Monday opens with this evening and closes with
// Monday's day part, and so its week opens. time, time_close, time("D"), time_close("D") and time_tradingday
// all say so. Recorded on TradingView. It is so whether the hours name their days or not, over history, at
// every tick of it and live. If Monday is off and its evening trades all the same, the bar of this evening
// goes on to Tuesday's close. If the evening is closed, too, Tuesday and its week open with Monday's
// evening. Both are recorded as well.
// On a chart within the day time("D") is that evening on every bar of the Monday. Recorded on TradingView, too.
// Its week opens there as well, and time("D", 0, 1), asked on Tuesday's bars, names the same opening. A chart of
// another market that asks for the bars of this one reads the same openings inside of that request.
// Another symbol goes by the times of the chart bar (docs/pages/mtf.md): with lookahead it shows the last bar
// that has opened as the chart bar opens, and without it the last one that is over by the chart bar's close.
// Three things stay as they are. A market that trades that night on Friday's evening opens its Monday there.
// Where the hours name no days, a Monday without a night opens on the evening of the other weekends
// (docs/pages/native-engine.md). And a Monday with hours of its own opens with them
// (docs/pages/timeframes.md), also if its first row comes later. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
// March 2030. The 4th, the 11th, the 18th and the 25th are Mondays, and the last two of them are off.
constexpr Stamp at(int date, int minutes) {
    return ((native_calendar::native_civil_days(2030, 3, 1) + date - 1) * 1440 + minutes) * minute;
}

struct Market {
    const char* hours;
    bool named;                             // whether they name their days
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
    bool sunday;                            // the evening of Monday's night, else Friday's
};
constexpr Market markets[]{{"1900-0745,0830-1320", false, 1140, 1905, 510, 800, true},
                           {"1900-0745,0830-1320:23456", true, 1140, 1905, 510, 800, true},
                           {"1900-0745U0830-1320", false, 1140, 1905, 510, 800, true},
                           {"1900-0745U0830-1320:23456", true, 1140, 1905, 510, 800, true},
                           {"1500-0500,0845-1345", false, 900, 1740, 525, 825, false},
                           {"1500-0500,0845-1345:23456", true, 900, 1740, 525, 825, false}};

// How the run gets its bars. The last three are runs over history that give a date hours of its own. The 11th
// has the day part alone, or a night from 16:00 on whose first row comes with the usual evening. Or the 9th, a
// Saturday, has the usual hours and no row: the bar behind it opens with Sunday's evening then, too.
enum Way { History, EveryTick, Live, NoNight, EarlyNight, EmptySaturday };
constexpr const char* ways[]{"", ", at every tick", ", live", ", the 11th without a night",
                             ", the 11th from 16:00 on", ", the 9th listed"};
constexpr int sixteen = 960;

bool plays(const Market& market, Way way) {
    // A live run takes no row beside the evening that the hours give a Monday.
    if (way == Live) return !market.named || !market.sunday;
    return way < NoNight || market.sunday;
}

// What a script reads on a bar of the chart.
struct Seen {
    Stamp time, time_close, period, period_close, date;
    double first, rows;  // the price of its first row, and how many it holds
    Stamp ahead, by;     // the bars of another symbol, with and without lookahead
};

// Rows of half an hour. Each one trades at its number, and its volume is 1.
struct Tape {
    std::vector<Bar> rows;
    std::size_t known = 0;   // those of the first week
    std::vector<Seen> bars;  // the chart has to show these
};

Tape tape_of(const Market& market, bool weeks, Way way) {
    Tape tape;
    int held = -1;         // the week or the day of the last bar
    bool goes_on = false;  // the evening before a day off has opened the next day
    for (int date = 4; date <= 29; ++date) {
        const int weekday = (date - 4) % 7;
        if (weekday > 4 || date == 25) continue;  // nothing trades for the 25th
        const auto evening = at(weekday || market.sunday ? date - 1 : date - 3, market.evening);
        // Where the hours name no days the data begin with the day part of the first Monday. The later
        // weekends tell of its evening. The first rows of a live run know of none, so there it has a night.
        const bool night = !(date == 4 && !market.named && way != Live) && !(date == 11 && way == NoNight);
        const auto opens = date == 11 && way == NoNight ? at(11, market.opens)
            : date == 11 && way == EarlyNight ? at(10, sixteen) : evening;
        const int bar = weeks ? (date - 4) / 7 : date;
        if (bar != held && !goes_on) {
            const auto first = static_cast<double>(tape.rows.size() + 1);
            tape.bars.push_back({opens, 0, opens, 0, 0, first, 0, opens / hour * hour, 0});
        }
        held = bar;
        const auto before = tape.rows.size();
        const auto part = [&](Stamp from, int minutes) {
            for (int along = 0; along < minutes; along += 30) {
                const auto price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, from + along * minute});
            }
        };
        if (night) part(evening, market.night_end - market.evening);
        goes_on = date == 18;
        if (!goes_on) part(at(date, market.opens), market.closes - market.opens);
        auto& own = tape.bars.back();
        own.time_close = own.period_close = at(date, market.closes);
        own.date = weeks ? 0 : at(date, 0);
        own.rows += static_cast<double>(tape.rows.size() - before);
        own.by = own.time_close / hour * hour - hour;
        if (date == 8) tape.known = tape.rows.size();
    }
    return tape;
}

bool tell(source::PineStrategyHost& host, const Market& market) {
    host.set_syminfo_type("futures");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(market.hours);
    return host.add_session_holiday(20300318) && host.add_session_holiday(20300325);
}

const std::string round_the_clock = "TEST:CLOCK";

class Script final : public source::PineStrategyHost {
public:
    std::vector<Seen> seen;
    bool taken = true;

    Script(const Market& market, std::string chart, Way way)
        : chart_(std::move(chart)), ticks_(way == EveryTick), asks_(way != EveryTick && way != Live) {
        if (ticks_) {
            source::PineStrategyConfig config{};
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
            configure_pine_strategy(config);
        }
        taken = tell(*this, market);
        std::string own(market.hours);
        own = own.substr(0, own.find(':'));
        if (way == NoNight) taken = taken && add_session_correction(20300311, own.substr(10).c_str());
        if (way == EarlyNight) taken = taken && add_session_correction(20300311, ("1600" + own.substr(4)).c_str());
        if (way == EmptySaturday) taken = taken && add_session_correction(20300309, own.c_str());
        if (!asks_) return;
        std::vector<Bar> bars;
        std::vector<Stamp> ends;
        for (auto opens = at(-5, 0); opens < at(35, 0); opens += hour) {
            bars.push_back({1, 1, 1, 1, 1, opens});
            ends.push_back(opens + hour);
        }
        taken = taken && set_symbol_facts(round_the_clock, "timezone", "UTC")
            && set_symbol_facts(round_the_clock, "session", "24x7")
            && set_symbol_feed(round_the_clock, "60", bars.data(), ends.data(), static_cast<int>(bars.size()));
    }
    bool asks() const { return asks_; }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; asks_ && id < 2; ++id)
            register_security_eval(id, round_the_clock, "60", input_tf_, id == 0, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { shown_[id] = bar.timestamp; }
    void on_source_bar(const Bar& bar) override {
        const auto now = current_bar_.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        // At every tick the same bar comes again, the last time as it closes.
        if (ticks_ && !seen.empty() && seen.back().time == now) seen.pop_back();
        seen.push_back({now, time_close(), pine_time(now, chart_, "", "", script_tf_, zone, hours),
                        pine_time_close(now, chart_, "", "", script_tf_, zone, hours),
                        chart_ == "1D" ? pine_time_tradingday_calendar(now) : 0, bar.open, bar.volume, shown_[0],
                        shown_[1]});
    }

    const std::string chart_;
    const bool ticks_, asks_;
    Stamp shown_[2]{};
};

// A time as the date in March and the clock, such as 10/1900.
std::string when(Stamp time) {
    if (is_na(time)) return "na";
    const auto minutes = (time - at(0, 0)) / minute, of_day = minutes % 1440;
    return std::to_string(minutes / 1440) + '/' + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}
std::string text(const Seen& bar, bool asked) {
    std::string out = when(bar.time) + " to " + when(bar.time_close) + ", time() " + when(bar.period) + " to "
        + when(bar.period_close) + (bar.date ? ", trading date " + when(bar.date) : "") + ", "
        + std::to_string(static_cast<int>(bar.rows)) + " rows from the one at "
        + std::to_string(static_cast<int>(bar.first));
    if (asked) out += ", another symbol " + when(bar.ahead) + " and " + when(bar.by);
    return out;
}

bool check(const Market& market, const std::string& chart, Way way) {
    const auto tape = tape_of(market, chart == "1W", way);
    const auto& rows = tape.rows;
    Script script(market, chart, way);
    bool taken = script.taken;
    if (way == Live) {
        taken = taken && script.stream_begin(rows.data(), static_cast<int>(tape.known), "30", chart);
        for (auto i = tape.known; taken && i < rows.size(); ++i)
            taken = script.stream_advance_time(rows[i].timestamp) && script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(rows.data(), static_cast<int>(rows.size()), "30", chart);
    }
    const auto name = "chart " + chart + ", " + market.hours + ways[way];
    if (!taken || script.last_run_status() != 0 || !script.last_error().empty()
        || script.seen.size() != tape.bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << tape.bars.size() << " bars and no error, got "
                  << script.seen.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // Where the week with that Saturday closes is no question of this test.
    for (std::size_t i = way == EmptySaturday && chart == "1W" ? 1 : 0; i < tape.bars.size(); ++i) {
        const auto want = text(tape.bars[i], script.asks()), got = text(script.seen[i], script.asks());
        if (got == want) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", bar " << i << ": expected " << want << "; got " << got << '\n';
    }
    return ok;
}

// What a bar of a chart within the day says of the day and the week that hold it.
struct Openings {
    Stamp day, day_before, week;
    bool operator==(const Openings& other) const {
        return day == other.day && day_before == other.day_before && week == other.week;
    }
};
std::string text(const Openings& bar) {
    return "the day " + when(bar.day) + ", the one before " + when(bar.day_before) + ", the week " + when(bar.week);
}

const std::string asked_for = "TEST:NIGHT";

// Reads the chart's own bars, or those of a market that the chart asks for.
class Within final : public source::PineStrategyHost {
public:
    std::vector<Openings> seen;

    explicit Within(bool asks) : asks_(asks) {}

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_) register_security_eval(0, asked_for, "30", input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { read(bar.timestamp); }
    void on_source_bar(const Bar&) override {
        if (!asks_) read(current_bar_.timestamp);
    }
    void read(Stamp now) {
        const auto opening = [&](const char* timeframe) {
            return pine_time(now, timeframe, "", "", session_timeframe(), syminfo_.timezone, syminfo_.session);
        };
        seen.push_back({opening("D"), pine_time_offset(now, 0, "D", "", "", 1, false), opening("W")});
    }

    const bool asks_;
};

// The rows of `market` as those of another symbol, beside a chart round the clock. Gives the bars of that chart.
std::vector<Bar> hand_over(Within& script, const Market& market, const std::vector<Bar>& rows) {
    std::vector<Stamp> ends;
    for (const auto& row : rows) ends.push_back(row.timestamp + 30 * minute);
    const auto fact = [&](const char* field, const char* value) {
        return script.set_symbol_facts(asked_for, field, value);
    };
    script.set_syminfo_type("crypto");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("24x7");
    std::vector<Bar> chart;
    if (!fact("type", "futures") || !fact("timezone", "UTC") || !fact("session", market.hours)
        || !fact("session_holidays", "20300318") || !fact("session_holidays", "20300325")
        || !script.set_symbol_feed(asked_for, "30", rows.data(), ends.data(), static_cast<int>(rows.size())))
        return chart;
    for (auto opens = at(1, 0); opens < at(31, 0); opens += 30 * minute) chart.push_back({1, 1, 1, 1, 1, opens});
    return chart;
}

bool check_within(const Market& market, bool asks) {
    const auto days = tape_of(market, false, History), weeks = tape_of(market, true, History);
    const auto& rows = days.rows;
    Within script(asks);
    const auto chart = asks ? hand_over(script, market, rows) : rows;
    const bool taken = asks ? !chart.empty() : tell(script, market);
    if (taken) script.run(chart.data(), static_cast<int>(chart.size()), "30", "30");
    const auto name = std::string(asks ? "asked for on another chart, " : "chart 30, ") + market.hours;
    if (!taken || script.last_run_status() != 0 || !script.last_error().empty() || script.seen.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars and no error, got "
                  << script.seen.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t day = 0, week = 0, wrong = 0;
    std::string first;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const auto opens = [&](const Tape& tape, std::size_t bar) {
            return bar + 1 < tape.bars.size() && tape.bars[bar + 1].first == rows[row].close; };
        day += opens(days, day);
        week += opens(weeks, week);
        const auto& got = script.seen[row];
        // No day of the data lies before the first one.
        const Openings want{days.bars[day].period, day ? days.bars[day - 1].period : got.day_before,
                            weeks.bars[week].period};
        if (got == want) continue;
        if (!wrong++) first = "of " + when(rows[row].timestamp) + ": expected " + text(want) + "; got " + text(got);
    }
    if (wrong) std::cerr << "FAIL " << name << ", " << wrong << " bars, the first is that " << first << '\n';
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const bool asks : {false, true}) ok &= check_within(market, asks);
    for (const auto& market : markets)
        for (const std::string chart : {"1D", "1W"})
            for (const Way way : {History, EveryTick, Live, NoNight, EarlyNight, EmptySaturday})
                if (plays(market, way)) ok &= check(market, chart, way);
    return ok ? 0 : 1;
}
