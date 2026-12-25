#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A run lists a date as off, and the market trades on it all the same. That trading counts for the
// next trading date and opens the chart's bar with that date. The bar before it ends with its own
// last date that trades. So it is on every chart of days, weeks or months, over all rows and live,
// for a script and for a C++ strategy, and a request of the chart's own timeframe gives the same
// bar. A day off without trading moves no row, and quiet time there makes no bar. One with hours of
// its own is a trading date of its own week. A list of all trading days tells a script the same: the
// day off isn't on it, and the next day on it begins with that trading. On a chart of the rows
// themselves time() of a week or a month is where that bar opens, and time_close() where the next does.
//
// Recorded on TradingView: the week that a Friday off opens, the end of the week before, and a
// Friday off with hours of its own. The other charts follow the same rule (docs/pages/timeframes.md,
// "Holidays and dates with hours of their own"). The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// Dates of 2001 in days since 1970. 1 January is a Monday.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2001, month, day); }
constexpr Stamp weekday(Stamp date) { return (date - on(1, 1)) % 7; }

// A stretch of trading, in minutes from midnight UTC of its trading date.
using Piece = std::pair<int, int>;

struct Market {
    const char *name, *zone, *hours;
    int step;                   // from row to row, in minutes
    std::vector<Piece> usual;   // the trading of a date
    Piece off;                  // the trading of the day off,
    const char* own;            // and the same as hours of its own
    bool from_friday = false;   // Monday's evening is the one of Friday
};
const std::vector<Market> markets{
    {"days of 24 hours", "America/New_York", "1700-1700:23456", 60, {{-120, 1320}}, {-120, 1020}, "1700-1200"},
    {"day hours", "UTC", "0930-1600", 30, {{570, 960}}, {570, 780}, "0930-1300"},
    {"an evening and a day", "UTC", "1500-0500,0845-1345", 60, {{-540, 300}, {525, 825}}, {-540, 300},
     "1500-0500", true},
    // The evening before the day off has no bar. The next date begins with the day part then.
    {"an evening and a day, a day off without its evening", "UTC", "1500-0500,0845-1345", 60,
     {{-540, 300}, {525, 825}}, {525, 765}, "0845-1245", true},
};

enum Kind { Trades, OwnHours, Rests };
constexpr const char* kinds[]{"the day off trades", "the day off has hours of its own", "the day off rests"};

struct Case {
    const Market& market;
    Kind kind;
    std::string chart;
    bool script;  // else a C++ strategy
    bool all_days = false;  // the script gets the list of all trading days alone

    std::string input() const { return std::to_string(market.step); }
    // It ends a week, a month or a pair of days. A script counts days by the dates that trade, a C++
    // strategy counts all dates.
    Stamp off() const { return chart == "M" ? on(1, 31) : on(1, script && chart == "2D" ? 11 : 12); }
    int listed() const {
        const auto date = native_calendar::native_civil_date(off());
        return static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
    }
};

struct Tape {
    std::vector<Bar> rows, bars;  // of the input, and those that the chart has to show
    std::vector<std::pair<Stamp, Stamp>> days;  // all trading days, two weeks more than the rows have
    std::size_t behind = 0;       // the first row that isn't before the day off
    std::size_t until = 0, whole = 0;  // the rows until its end, and the bars that are over by then
    Stamp end = 0;                // of all trading
};

Tape tape_of(const Case& test) {
    const auto off = test.off();
    std::vector<Stamp> dates;  // the ones that trade
    for (auto date = on(1, 1); date <= (test.chart == "M" ? on(2, 28) : on(1, 26)); ++date)
        if (weekday(date) < 5 && (date != off || test.kind == OwnHours)) dates.push_back(date);
    if (test.script && test.chart == "2D" && dates.size() % 2) dates.pop_back();
    // Which of the chart's bars holds a trading date.
    const auto bar_of = [&](Stamp date) -> Stamp {
        const auto days = date - on(1, 1);
        if (test.chart == "D") return days;
        if (test.chart == "M") return native_calendar::native_civil_date(date).month;
        if (test.chart != "2D") return days / (test.chart == "W" ? 7 : 14);
        return (test.script ? std::lower_bound(dates.begin(), dates.end(), date) - dates.begin() : days) / 2;
    };
    Tape tape;
    const auto last = dates.back();
    Stamp held = -1, listed = -1;
    for (auto date = on(1, 1); date <= last + 14; ++date) {
        if (date == off) tape.behind = tape.rows.size();
        if (weekday(date) > 4 || (date == off && test.kind == Rests)) continue;
        // Without hours of its own the day off counts for the next date that trades.
        const auto counts = date > last ? date : *std::lower_bound(dates.begin(), dates.end(), date);
        const auto bar = bar_of(counts);
        for (const auto& [from, until] : date == off ? std::vector<Piece>{test.market.off} : test.market.usual) {
            const bool friday = test.market.from_friday && from < 0 && weekday(date) == 0;
            const auto midnight = (date - (friday ? 2 : 0)) * 1440 * minute;
            if (counts != listed) tape.days.emplace_back(midnight + from * minute, 0);
            listed = counts;
            tape.days.back().second = midnight + until * minute;
            if (date > last) continue;
            for (auto at = midnight + from * minute; at < midnight + until * minute; at += test.market.step * minute) {
                const auto i = tape.rows.size();
                const double price = 100 + static_cast<double>(i * 37 % 101) / 4;
                tape.rows.push_back({price, price, price, price, static_cast<double>(1 + i % 7), at});
                if (bar != held) tape.bars.push_back(tape.rows.back());
                else {
                    auto& chart = tape.bars.back();
                    chart.high = std::max(chart.high, price);
                    chart.low = std::min(chart.low, price);
                    chart.close = price;
                    chart.volume += tape.rows.back().volume;
                }
                held = bar;
            }
            tape.end = midnight + until * minute;
        }
        if (date != off) continue;
        tape.until = tape.rows.size();
        tape.whole = tape.bars.size() - 1;
    }
    return tape;
}

enum Way { AllRows, EveryTick, LiveRows, LiveTrades };
constexpr const char* ways[]{"all rows at once", "at every tick", "live, by finished rows", "live, by trades"};

// A run's chart bars, and the ones that it requests of the same timeframe.
class Script final : public source::PineStrategyHost {
public:
    std::vector<Bar> seen, requested;

    Script(const Case& test, const Tape& tape, Way way) : chart_(test.chart), requests_(way != EveryTick) {
        if (way == EveryTick) {
            source::PineStrategyConfig config{};
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
            configure_pine_strategy(config);
        }
        set_syminfo_timezone(test.market.zone);
        set_syminfo_session(test.market.hours);
        set_syminfo_type("futures");
        if (test.all_days) {
            (void)set_symbol_calendar(tape.days);
            return;
        }
        (void)add_session_holiday(test.listed());
        if (test.kind == OwnHours) (void)add_session_correction(test.listed(), test.market.own);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (requests_) register_security_eval(0, chart_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) last_ = bar;
    }
    void on_source_bar(const Bar& bar) override {
        // At every tick the same bar comes again, the last time as it closes.
        const bool again = !requests_ && !seen.empty() && seen.back().timestamp == bar.timestamp;
        if (again) seen.pop_back();
        seen.push_back(bar);
        if (requests_) requested.push_back(last_);
    }

    const std::string chart_;
    const bool requests_;
    Bar last_{};
};

class Program final : public NativeStrategyHost {
public:
    std::vector<Bar> seen, requested;

    Program(const Case& test, const Tape&, Way way) {
        NativeRunSpec spec;
        spec.identity = {"traded-day-off", 1};
        spec.input_tf = test.input();
        spec.script_tf = test.chart;
        spec.tickerid = "TEST:TRADED";
        spec.timezone = test.market.zone;
        spec.session = test.market.hours;
        spec.session_holidays.push_back(test.listed());
        if (test.kind == OwnHours) spec.session_corrections.emplace_back(test.listed(), test.market.own);
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        if (way != LiveTrades) {  // a run by trades takes no series
            spec.subscriptions.emplace_back();
            spec.subscriptions.back().tf = test.chart;
        }
        (void)configure_native(spec);
    }

private:
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        seen.push_back(bar);
        seen.back().timestamp = context.script_bar_open_ms;
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& context) override {
        // The interval itself opens with its first date, also with a Sunday.
        requested.push_back(bar);
        requested.back().timestamp = context.interval.eligible_open_ms;
    }
};

bool same(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high && a.low == b.low
        && a.close == b.close && a.volume == b.volume;
}
std::ostream& operator<<(std::ostream& out, const Bar& bar) {
    return out << bar.timestamp << ' ' << bar.open << ' ' << bar.high << ' ' << bar.low << ' ' << bar.close << ' '
               << bar.volume;
}

// Live from row `known` on. A trade stands for a row.
template <class Host>
bool check(const Case& test, const Tape& tape, Way way, std::size_t known) {
    const auto& rows = tape.rows;
    const auto input = test.input();
    Host host(test, tape, way);
    bool taken = true;
    if (way == AllRows || way == EveryTick) {
        host.run(rows.data(), static_cast<int>(rows.size()), input, test.chart);
    } else {
        taken = host.stream_begin(rows.data(), static_cast<int>(known), input, test.chart);
        for (auto i = known; taken && i < rows.size(); ++i) {
            // Only the days off and the short days tell a live run that no row is missing. Else the feed says so.
            if (test.all_days && way == LiveRows) taken = host.stream_advance_time(rows[i].timestamp);
            taken = taken && (way == LiveRows ? host.stream_push_bar(rows[i])
                : host.stream_push_tick({rows[i].timestamp, i, rows[i].close, rows[i].volume}));
        }
        taken = taken && (way == LiveRows || host.stream_advance_time(tape.end)) && host.stream_end(false);
    }
    std::cerr.precision(12);
    const auto name = [&](const char* word) -> std::ostream& {
        return std::cerr << word << ' ' << (test.script ? "script" : "C++ strategy") << ", chart " << test.chart << ", "
                         << test.market.name << ", " << kinds[test.kind] << (test.all_days ? ", all days listed" : "")
                         << ", " << ways[way] << (rows.size() == tape.until ? " until the end of that day" : "")
                         << (way == AllRows || way == EveryTick ? "" : known < tape.behind
                                 ? " from the last row before it on" : " from there on") << ": ";
    };
    // A C++ strategy hears of a requested bar when it is over. For the last one that can be too late.
    auto requested = host.requested;
    if (way == EveryTick || (!test.script && way == LiveTrades)) requested = tape.bars;
    if (!test.script && requested.size() + 1 == tape.bars.size()) requested.push_back(tape.bars.back());
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.seen.size() != tape.bars.size()
        || requested.size() != tape.bars.size()) {
        name("NOT COMPARED") << "expected " << tape.bars.size() << " bars without an error, got " << host.seen.size()
                             << ", requested " << requested.size() << ", '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < tape.bars.size(); ++i) {
        if (same(host.seen[i], tape.bars[i]) && same(requested[i], tape.bars[i])) continue;
        name("FAIL") << "bar " << i << ", expected " << tape.bars[i] << ", got " << host.seen[i] << ", requested "
                     << requested[i] << '\n';
        return false;
    }
    return true;
}

template <class Host>
bool check_all(const Case& test) {
    const auto tape = tape_of(test);
    bool ok = check<Host>(test, tape, AllRows, 0);
    if (test.kind == Trades) {
        auto cut = tape;  // the data end with the day off, and the bar that it opens isn't over
        cut.rows.resize(tape.until);
        cut.bars.resize(tape.whole);
        ok &= check<Host>(test, cut, AllRows, 0);
        // At every tick a run lays out its bars before it has the list. It takes no days that are counted.
        if (test.all_days && test.chart != "2D")
            ok = check<Host>(test, tape, EveryTick, 0) && check<Host>(test, cut, EveryTick, 0) && ok;
    }
    for (const auto known : {tape.behind - 1, tape.behind}) ok &= check<Host>(test, tape, LiveRows, known);
    return check<Host>(test, tape, LiveTrades, tape.behind) && ok;
}

// The rows as a chart of their own, and on each of them time() and time_close() of the longer chart.
class Clock final : public source::PineStrategyHost {
public:
    std::vector<std::pair<Stamp, Stamp>> reads;

    explicit Clock(const Case& test) : timeframe_(test.chart) {
        set_syminfo_timezone(test.market.zone);
        set_syminfo_session(test.market.hours);
        set_syminfo_type("futures");
        (void)add_session_holiday(test.listed());
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        reads.emplace_back(pine_time(bar.timestamp, timeframe_, "", "", session_timeframe(), zone, hours),
                           pine_time_close(bar.timestamp, timeframe_, "", "", session_timeframe(), zone, hours));
    }

    const std::string timeframe_;
};

bool check_clock(const Case& test) {
    const auto tape = tape_of(test);
    const auto &rows = tape.rows, &bars = tape.bars;
    Clock clock(test);
    clock.run(rows.data(), static_cast<int>(rows.size()), test.input(), test.input());
    const auto name = std::string("time() and time_close() of \"") + test.chart + "\", " + test.market.name;
    if (clock.last_run_status() != 0 || !clock.last_error().empty() || clock.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars without an error, got "
                  << clock.reads.size() << ", '" << clock.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0, bar = 0; i < rows.size(); ++i) {
        while (bar + 1 < bars.size() && bars[bar + 1].timestamp <= rows[i].timestamp) ++bar;
        const auto [opens, closes] = clock.reads[i];
        // The rows don't show where the last one ends.
        if (opens == bars[bar].timestamp && (bar + 1 == bars.size() || closes == bars[bar + 1].timestamp)) continue;
        std::cerr << "FAIL " << name << " on row " << i << " of " << rows[i].timestamp << ": expected "
                  << bars[bar].timestamp << " to " << (bar + 1 == bars.size() ? closes : bars[bar + 1].timestamp)
                  << ", got " << opens << " to " << closes << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) {
        for (const char* chart : {"W", "M"}) ok &= check_clock({market, Trades, chart, true});
        for (const auto kind : {Trades, OwnHours, Rests}) {
            // Only the trading of a day off that begins later than usual is a case of its own.
            if (kind != Trades && market.off.first != market.usual.front().first) continue;
            for (const char* chart : {"D", "2D", "W", "2W", "M"}) {
                for (const bool all_days : {false, true})
                    ok &= check_all<Script>({market, kind, chart, true, all_days});
                ok &= check_all<Program>({market, kind, chart, false});
            }
        }
    }
    return ok ? 0 : 1;
}
