#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

// The hours of a market name its days and have a night apart from the day: "1900-0745,0830-1320:23456". Read alone,
// they put the night of a Monday on Friday's evening. The market trades it on Sunday's. A finished run sees that in its
// rows. A live run stopped at the first bar behind each weekend, for it missed a bar on Friday's evening.
//
// The bar that opens with that night on Sunday's evening shows where it lies, so none is missing. The live run goes on
// and has what the finished one has: its bars, its requested days and weeks, the openings of its days and weeks and its
// trades, whether a comma or a U joins the night to the day and also where the day has several parts. The day isn't
// over with its night: a chart bar of an hour can run over the break behind it, and it still shows the Friday. Like
// every chart bar it comes with its own last row, not with the first one behind the break. A finished run whose rows
// end there has the Friday on it, too.
//
// The Friday can be a day off that the run lists. The bar in front of that night is Thursday's then.
//
// A bar that is missing inside the night still stops the run, and so does the whole night of a market that trades it on
// Friday's evening. Such a market has no second one on Sunday's. A feed that sends closing prints has one where this
// night closes, too.
//
// The run can list that Monday as a day off. Then the bars of the night are taken as they come. Or it lists the date
// with hours of its own that end the night early. Then no bar is due behind them.
//
// Hours that go round the clock until the weekend, "1700-1700", have no such night. There a print at Friday's close
// opens a chart bar of its own, which ends inside the weekend. A requested bar of two or three days that ends with this
// Friday comes with that chart bar, as in the finished run, and not with Sunday's first one.
//
// The dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 24 * 60 * minute;
constexpr int monday = 20'010;  // 14 October 2024 in days from 1 January 1970
constexpr bool weekday(int day) { return (day + 3) % 7 < 5; }
constexpr Stamp at(int day, int minutes) { return day * whole_day + minutes * minute; }  // by UTC

struct Market {
    const char *hours, *timezone;
    bool on_friday;                        // a Monday's night trades on Friday's evening, else on Sunday's
    int night, night_ends, opens, closes;  // in minutes from 0:00 UTC of the day on which each of the two trades
    const char* listed = "";               // what the run lists for 14 October: "off", or the hours of that date
    bool twice = false;                    // 14 October has a night on both evenings
    bool prints = false;                   // the feed sends a print at each close
    bool friday_off = false;               // 11 October is off, and the run lists it
};
// 19:00 on a Sunday in Chicago is 0:00 UTC on Monday, in summer.
constexpr Market on_sunday{"1900-0745,0830-1320:23456", "America/Chicago", false, 0, 765, 810, 1100};
constexpr Market joined{"1900-0745U0830-1320:23456", "America/Chicago", false, 0, 765, 810, 1100};
constexpr Market several{"1900-0745,0830-1100,1100-1320:23456", "America/Chicago", false, 0, 765, 810, 1100};
constexpr Market on_friday{"1500-0500,0845-1345:23456", "Etc/GMT-8", true, 420, 1260, 45, 345};
// Both closes lie on rows of 15 minutes, so the prints there are rows of their own.
constexpr Market prints{"1900-0745,0830-1315:23456", "America/Chicago", false, 0, 765, 810, 1095, "", false, true};
constexpr Market joined_prints{
    "1900-0745U0830-1315:23456", "America/Chicago", false, 0, 765, 810, 1095, "", false, true};
// Each date trades from 17:00 on the evening before it to 17:00. Only a Friday has a print (ends_with_fridays_print).
constexpr Market round_the_clock{"1700-1700", "UTC", false, -420, 0, 0, 1020, "", false, true};

struct Rows {
    std::vector<pf_bar_t> all;
    std::size_t known = 0;  // so many come before the live run begins, on the Monday a week ahead
};
// Rows of 15 minutes. None from `from` up to `until`.
Rows rows_of(const Market& market, Stamp from, Stamp until) {
    Rows rows;
    int k = 0;
    for (int date = monday - 21; date < monday + 12; ++date) {
        if (!weekday(date) || (market.friday_off && date == monday - 3)) continue;
        if (date == monday - 7) rows.known = rows.all.size();
        const auto trade = [&](int day, int opens, int closes) {
            for (Stamp time = at(day, opens); time < at(day, closes); time += 15 * minute) {
                const double price = ++k;
                if (time < from || until <= time) rows.all.push_back({price, price, price, price, 1, time});
            }
        };
        const int before = weekday(date - 1) ? date - 1 : date - 3, day = market.on_friday ? before : date;
        trade(day, market.night, market.night_ends);
        if (market.prints) trade(day, market.night_ends, market.night_ends + 1);
        if (market.twice && date == monday) trade(date - 1, market.night, market.night_ends);
        trade(date, market.opens, market.closes);
        if (market.prints) trade(date, market.closes, market.closes + 1);
    }
    return rows;
}

struct Read {
    Stamp time;
    double close, day, week;      // the chart bar, and the closes of the day and the week that it requests
    Stamp day_opens, week_opens;  // time("D") and time("W")
    std::size_t row;              // the one that the live run gets just then
};
bool alike(double one, double other) { return one == other || (std::isnan(one) && std::isnan(other)); }
bool alike(const Read& one, const Read& other) {
    return one.time == other.time && one.close == other.close && alike(one.day, other.day)
        && alike(one.week, other.week) && one.day_opens == other.day_opens && one.week_opens == other.week_opens;
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;  // of each chart bar
    // On a chart of two days it requests these in place of the day, or else the `days` that are given.
    Script(const Market& market, const char* chart, const char* days = nullptr)
        : days_(days ? days : std::string(chart) == "2D" ? "2D" : "1D") {
        set_syminfo_timezone(market.timezone);
        set_syminfo_session(market.hours);
        if (market.prints) set_syminfo_metadata("closing_prints", 1);
        const std::string listed = market.listed;
        told = listed.empty() || (listed == "off" ? add_session_holiday(20241014)
                                                  : add_session_correction(20241014, market.listed));
        if (market.friday_off) told = add_session_holiday(20241011);
    }
    bool told = false;
    std::size_t row = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, days_, input_tf_, false, false);
        register_security_eval(1, std::string("1W"), input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[id] = bar.close;
    }
    // Each new requested day gives its orders another side or size.
    void on_source_bar(const Bar& bar) override {
        const auto opens = [&](const char* period) {
            return pine_time(current_bar_.timestamp, period, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
        };
        reads.push_back({bar.timestamp, bar.close, now_[0], now_[1], opens("1D"), opens("1W"), row});
        if (!std::isnan(now_[0]) && now_[0] != seen_) {
            seen_ = now_[0];
            ++changes_;
        }
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        const int step = changes_ % 3;
        strategy_entry(step ? "S" : "L", step == 0, none, none, 1 + step);
    }

    std::string days_;
    double now_[2] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    double seen_ = 0;
    int changes_ = 0;
};

bool same_trades(const Script& one, const Script& other) {
    if (!one.trade_count() || one.trade_count() != other.trade_count()) return false;
    for (std::size_t i = 0; i < one.closed_trade_count(); ++i) {
        const auto a = one.closed_trade(i), b = other.closed_trade(i);
        if (a.entry_time != b.entry_time || a.exit_time != b.exit_time || a.entry_price != b.entry_price
            || a.exit_price != b.exit_price || a.qty != b.qty || a.is_long != b.is_long) return false;
    }
    return true;
}

// The finished run over the rows that open before `until`.
void finish(Script& script, const Rows& rows, const char* chart, Stamp until) {
    std::vector<Bar> bars;
    for (const pf_bar_t& row : rows.all)
        if (row.timestamp < until)
            bars.push_back({row.open, row.high, row.low, row.close, row.volume, row.timestamp});
    script.run(bars.data(), static_cast<int>(bars.size()), "15", chart);
}

// `missing`: the time of the exchange that the run names when it stops, or null if it takes all rows.
bool check(const Market& market, const char* chart, Stamp from = 0, Stamp until = 0, const char* missing = nullptr) {
    const auto rows = rows_of(market, from, until);
    const std::string name = std::string("FAIL [") + market.hours + ", chart \"" + chart + '"'
        + (*market.listed ? std::string(", 14 October ") + market.listed : "")
        + (market.twice ? ", a night on both evenings" : "") + (market.prints ? ", closing prints" : "")
        + (market.friday_off ? ", 11 October off" : "")
        + (missing ? std::string(", to stop with ") + missing : "") + "]: ";

    Script live(market, chart);
    if (!live.told) {
        std::cerr << name << "the run doesn't take the date\n";
        return false;
    }
    const auto handle = static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(&live));
    std::size_t taken = 0;
    if (strategy_stream_begin(handle, rows.all.data(), static_cast<int>(rows.known), "15", chart) == 0)
        for (taken = rows.known; taken < rows.all.size(); ++taken) {
            live.row = taken;
            if (strategy_stream_push_bar(handle, &rows.all[taken]) != 0) break;
        }
    const auto due = missing ? std::find_if(rows.all.begin(), rows.all.end(), [&](const pf_bar_t& row) {
        return row.timestamp >= until;
    }) - rows.all.begin() : static_cast<std::ptrdiff_t>(rows.all.size());
    const char* const told = strategy_get_last_error(handle);
    const std::string why = told ? told : "";
    if (static_cast<std::ptrdiff_t>(taken) != due || (missing && why.find(missing) == why.npos)) {
        std::cerr << name << "took " << taken << " rows, expected " << due << ", of " << rows.all.size() << ". " << why
                  << '\n';
        return false;
    }
    if (missing) return true;
    if (strategy_stream_end(handle, 0) != 0) {
        std::cerr << name << "the end failed: " << strategy_get_last_error(handle) << '\n';
        return false;
    }

    Script finished(market, chart);
    finish(finished, rows, chart, at(monday + 12, 0));
    const auto both = std::min(finished.reads.size(), live.reads.size());
    std::size_t same = 0;
    while (same < both && alike(finished.reads[same], live.reads[same])) ++same;
    const bool all = both && same == finished.reads.size() && same == live.reads.size();
    // The row with which a chart bar comes lies in front of the next chart bar.
    std::size_t late = 0;
    for (std::size_t i = 1; i < same; ++i) late += rows.all[live.reads[i - 1].row].timestamp >= live.reads[i].time;
    if (all && !late && same_trades(finished, live) && finished.last_error().empty()) return true;
    std::cerr << name << finished.reads.size() << " bars of the finished run and " << live.reads.size()
              << " of the live one are alike up to bar " << same << ", with " << finished.trade_count() << " and "
              << live.trade_count() << " trades. " << late << " live bars came behind their last row. "
              << finished.last_error() << '\n';
    return false;
}

bool ends_with_the_night(const Market& market, const char* chart) {
    const auto rows = rows_of(market, 0, 0);
    const auto opens = std::find_if(rows.all.begin(), rows.all.end(), [](const pf_bar_t& row) {
        return row.timestamp >= at(monday, 0);
    });
    const double friday = opens[-1].close;
    Script script(market, chart);
    finish(script, rows, chart, at(monday, market.night_ends));
    const double day = script.reads.empty() ? 0 : script.reads.back().day;
    if (day == friday && script.last_error().empty()) return true;
    std::cerr << "FAIL [" << market.hours << ", chart \"" << chart << "\"]: a finished run that ends with the night"
              << " requests a day that closes at " << day << ", expected Friday's " << friday << ". "
              << script.last_error() << '\n';
    return false;
}

// A live run on a chart of an hour has the requested bars of the finished one at each chart bar, also at the one that
// Friday's print opens. The rows begin on a Monday, a Tuesday or a Wednesday, so some of these bars end there.
bool ends_with_fridays_print(const char* days) {
    const auto& market = round_the_clock;
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << market.hours << ", chart \"60\", a print on Friday]: \"" << days << "\" " << what
                  << '\n';
        return false;
    };
    int ended = 0;
    for (const int first : {monday - 21, monday - 13, monday - 5}) {
        Rows rows;
        for (int date = first; date < monday + 31; ++date) {
            if (!weekday(date)) continue;
            if (date == monday + 2) rows.known = rows.all.size();
            const int print = weekday(date + 1) ? 0 : 15;
            for (Stamp time = at(date, market.night); time < at(date, market.closes + print); time += 15 * minute) {
                const auto price = static_cast<double>(rows.all.size() + 1);
                rows.all.push_back({price, price, price, price, 1, time});
            }
        }
        Script live(market, "60", days), finished(market, "60", days);
        const auto handle = static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(&live));
        bool goes = strategy_stream_begin(handle, rows.all.data(), static_cast<int>(rows.known), "15", "60") == 0;
        for (std::size_t i = rows.known; goes && i < rows.all.size(); ++i)
            goes = strategy_stream_push_bar(handle, &rows.all[i]) == 0;
        if (!goes) return fail(std::string("stops the live run: ") + strategy_get_last_error(handle));
        finish(finished, rows, "60", at(monday + 31, 0));
        if (!finished.last_error().empty()) return fail("stops the finished run: " + finished.last_error());

        const auto both = std::min(finished.reads.size(), live.reads.size());
        if (both * 4 < rows.all.size() - 4) return fail("came on " + std::to_string(both) + " chart bars alone");
        for (std::size_t i = 0; i < both; ++i) {
            const Read &want = finished.reads[i], &is = live.reads[i];
            const int day = static_cast<int>(want.time / whole_day);
            const bool print = want.time == at(day, market.closes) && !weekday(day + 1);
            if (want.time != is.time || !alike(want.day, is.day))
                return fail("closes at " + std::to_string(is.day) + (print ? " with Friday's print" : "") + ", bar "
                            + std::to_string(i) + ", expected " + std::to_string(want.day));
            ended += print && !alike(want.day, finished.reads[i - 1].day);
        }
    }
    return ended || fail("has no bar that ends with a print");
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : {on_sunday, joined, several}) {
        for (const char* const chart : {"15", "60", "2D", "1W"}) ok &= check(market, chart);
        ok &= ends_with_the_night(market, "60");
        for (const char* const chart : {"15", "60"}) {
            // One row is missing at 20:00 on Sunday's evening, or all of them from 22:00 up to the end of the night.
            ok &= check(market, chart, at(monday, 60), at(monday, 75), "2024-10-13 20:00");
            ok &= check(market, chart, at(monday, 180), at(monday, 765), "2024-10-13 22:00");
        }
    }
    for (const char* const chart : {"15", "60"}) {
        ok &= check(on_friday, chart);
        ok &= check(on_friday, chart, at(monday - 3, 420), at(monday - 3, 1260), "2024-10-11 15:00");
        // The same holes on a date that the run lists. The market trades on it all the same.
        auto listed = on_sunday;
        listed.listed = "off";
        ok &= check(listed, chart, at(monday, 60), at(monday, 75));
        listed.listed = "1900-2200,0830-1320";
        ok &= check(listed, chart, at(monday, 180), at(monday, 765));
    }
    auto twice = on_friday, long_weekend = on_sunday;
    twice.twice = long_weekend.friday_off = true;
    ok &= check(twice, "60", at(monday - 1, 420), at(monday - 1, 420), "2024-10-13 15:00");
    ok &= check(long_weekend, "60");
    // The print at the end of the night lies in front of a break, and closing_prints = 1 promises none there. A longer
    // chart bar has ended by then, so the chart is the one of the feed's own bars.
    for (const Market& market : {prints, joined_prints}) ok &= check(market, "15");
    for (const char* const days : {"2D", "3D"}) ok &= ends_with_fridays_print(days);
    return ok ? 0 : 1;
}
