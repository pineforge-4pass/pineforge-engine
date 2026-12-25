#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A chart can have the exchange's own daily bars, and one of them can be that of a date which the hours leave
// out, such as a Saturday that trades to make up for a day off. With a night ahead of the day, as in
// 1500-0500,0845-1345, it lies where the hours have Monday's bar in every other week: stamped at its opening it
// says Friday's evening. Nobody tells the run of the date, but the time of the next bar does, since that one
// opens before Monday is over. "So each of the two closes on its own date" (docs/pages/mtf.md), by
// time_close and by time_close("D"). The bar behind it begins a day with the next evening, by time("D") and by
// timeframe.change("D"), which is "true exactly where time(tf) shows a new opening" (the same page). "But the date
// is still Monday's" (the same page), and time_tradingday says so on the Saturday's bar.
// Another symbol goes by the chart's bar, as recorded on TradingView: without lookahead by its close, with
// lookahead by its opening, and an array holds the bars that close inside it. So the Saturday's bar shows no
// price of Monday.
// Every other Monday opens on Friday's evening and closes on its own date. So does the Saturday's bar where the
// file ends with it: nothing tells of the date there, and the hours decide.
// The Monday behind it can be off, and the next bar is Tuesday's. "If Monday is off, a stamp at midnight tells it
// by its date" (the same page).
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, whole_day = 24 * hour;
// April 2030. The 1st is a Monday, and the 13th is the Saturday that trades.
constexpr Stamp april(int date) { return native_calendar::native_civil_days(2030, 4, 1) + date - 1; }
constexpr Stamp first = april(1), saturday = april(13), last = april(26);
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // 0 is a Monday
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }

struct Market {
    const char* hours;
    int evening, closes;  // in minutes of the date on which the night opens, and of the day's own date
};
constexpr Market markets[]{{"1500-0500,0845-1345", 900, 825}, {"1500-0500,0845-1345:23456", 900, 825},
                           {"1700-0100,0900-1500", 1020, 900}, {"1700-0100,0900-1500:23456", 1020, 900}};

enum class Stamped { at_the_opening, at_midnight, at_midnight_utc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};

// What a script reads on a bar of the chart.
struct Seen {
    Stamp time, time_close;
    Stamp opens, closes;           // time("D") and time_close("D")
    bool begins;                   // timeframe.change("D")
    Stamp ahead, over, day_ahead;  // of another symbol: an hour with lookahead and without, a day with it
    Stamp inside;                  // how many of its hours close inside the bar
    Stamp date;                    // time_tradingday, in days
};

struct Tape {
    std::vector<Bar> bars;
    std::vector<Seen> want;
};

Tape tape_of(const Market& market, Stamped stamped, Stamp until, bool monday_off) {
    Tape tape;
    Stamp before = first - 3;  // the trading date before
    for (Stamp date = first; date <= until; ++date) {
        if (weekday(date) > 4 && date != saturday) continue;
        if (monday_off && date == saturday + 2) {
            before = date;  // nobody has told the run, so Tuesday opens as on every other one
            continue;
        }
        const Stamp opens = local(before, market.evening);
        const Stamp stamp = stamped == Stamped::at_the_opening ? opens
            : stamped == Stamped::at_midnight ? local(date, 0) : date * whole_day;
        // expectation corrected: the Saturday's own date -> Monday's, because TradingView gives such a Saturday to
        // Monday, recorded around eight of them (test_saturday_behind_a_night.cpp).
        const Stamp counts_for = date == saturday && !monday_off ? date + 2 : date;
        const Stamp closes = local(date == until ? counts_for : date, market.closes);
        const Stamp hours_over = closes / hour * hour;  // the last full hour of UTC by then
        const double price = 100 + static_cast<double>(tape.bars.size());
        tape.bars.push_back({price, price, price, price, 1, stamp});
        // expectation corrected in the hour with lookahead and in the count of the hours inside: from the stamp on ->
        // from the opening on, because it goes "with lookahead by its opening" (above), and a bar "stamped at midnight
        // carries only a date" (docs/pages/timeframes.md). By midnight that date has traded for hours.
        tape.want.push_back({stamp, closes, opens, closes, !tape.want.empty(), opens, hours_over - hour,
                             opens / whole_day * whole_day, (hours_over - opens) / hour, counts_for});
        before = date;
    }
    return tape;
}

// It trades round the clock.
const std::string another = "TEST:CLOCK";

class Script final : public source::PineStrategyHost {
public:
    std::vector<Seen> seen;
    bool taken = true;

    explicit Script(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session(hours);
        taken = set_symbol_facts(another, "timezone", "UTC") && set_symbol_facts(another, "session", "24x7")
            && feed("60", hour) && feed("1D", whole_day);
    }

private:
    enum Request { hour_ahead, hour_over, day_ahead, hours_inside };

    bool feed(const char* timeframe, Stamp length) {
        std::vector<Bar> bars;
        std::vector<Stamp> ends;
        for (Stamp opens = (first - 7) * whole_day; opens < (last + 7) * whole_day; opens += length) {
            bars.push_back({1, 1, 1, 1, 1, opens});
            ends.push_back(opens + length);
        }
        return set_symbol_feed(another, timeframe, bars.data(), ends.data(), static_cast<int>(bars.size()));
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(hour_ahead, another, "60", input_tf_, true, false, false);
        register_security_eval(hour_over, another, "60", input_tf_, false, false, false);
        register_security_eval(day_ahead, another, "1D", input_tf_, true, false, false);
        register_security_lower_tf_eval(hours_inside, another, "60", input_tf_);
    }
    void clear_security(int id) override {
        if (id == hours_inside) inside_ = 0;
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id != hours_inside) {
            shown_[id] = bar.timestamp;
        } else if (complete) {
            if (security_lower_tf_sub_bar_index(id) == 0) inside_ = 0;
            ++inside_;
        }
    }
    void on_source_bar(const Bar&) override {
        const auto now = current_bar_.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        seen.push_back({now, time_close(), pine_time(now, "D", "", "", script_tf_, zone, hours),
                        pine_time_close(now, "D", "", "", script_tf_, zone, hours),
                        !seen.empty() && tf_change(seen.back().time, now, "D", zone, hours),
                        shown_[hour_ahead], shown_[hour_over], shown_[day_ahead], inside_,
                        pine_time_tradingday_calendar(now) / whole_day});
    }

    Stamp shown_[3]{}, inside_ = 0;
};

// A time as the date in April and the clock of the market, such as 13/1345.
std::string when(Stamp time) {
    if (is_na(time)) return "na";
    const auto minutes = (time - local(april(0), 0)) / minute, of_day = minutes % 1440;
    return std::to_string(minutes / 1440) + '/' + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}
std::string text(const Seen& bar) {
    return when(bar.time) + " to " + when(bar.time_close) + ", its day " + when(bar.opens) + " to "
        + when(bar.closes) + (bar.begins ? ", begins it" : ", goes on with it") + "; of another symbol the hour "
        + when(bar.ahead) + " with lookahead, " + when(bar.over) + " without, the day " + when(bar.day_ahead)
        + ", " + std::to_string(bar.inside) + " hours inside; trading date " + std::to_string(bar.date - april(0));
}

bool check(const Market& market, Stamped stamped, Stamp until, bool monday_off = false) {
    const auto tape = tape_of(market, stamped, until, monday_off);
    Script script(market.hours);
    if (script.taken) script.run(tape.bars.data(), static_cast<int>(tape.bars.size()), "1D", "1D");
    const auto name = std::string(market.hours) + ", " + stamp_names[static_cast<int>(stamped)]
        + (until == saturday ? ", the Saturday last" : monday_off ? ", Monday off" : "");
    if (!script.taken || script.last_run_status() != 0 || !script.last_error().empty()
        || script.seen.size() != tape.want.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << tape.want.size() << " bars and no error, got "
                  << script.seen.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < tape.want.size(); ++i) {
        const auto want = text(tape.want[i]), got = text(script.seen[i]);
        if (got == want) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", bar " << i << ": expected " << want << "; got " << got << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) {
        for (const Stamped stamped : {Stamped::at_the_opening, Stamped::at_midnight, Stamped::at_midnight_utc})
            for (const Stamp until : {last, saturday}) ok = check(market, stamped, until) && ok;
        for (const Stamped stamped : {Stamped::at_midnight, Stamped::at_midnight_utc})
            ok = check(market, stamped, last, true) && ok;
    }
    return ok ? 0 : 1;
}
