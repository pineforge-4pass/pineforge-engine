// A holiday with trades and the following session make one daily bar,
// but they are still two bars on a chart in minutes. A list of holidays
// or of all trading days tells it, or the chart's own bars beside an
// auxiliary feed. A script and a native program show the same daily bars,
// all at once and live, and trade alike on them. A day off that nobody
// lists has a bar of its own.
// Source of the bars: docs/pages/timeframes.md, "Trading on any other date
// that is off belongs to the next trading date".
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour_ms = 3'600'000;

constexpr Stamp at(int date, int hour) {
    return (native_calendar::native_civil_days(2030, 1, date) * 24 + hour) * hour_ms;
}

// Tuesday, January 8 is a holiday. Its session starts on Monday evening.
const std::vector<Bar> minutes{
    {100, 107, 98, 105, 10, at(6, 17)},
    {110, 125, 108, 119, 12, at(7, 17)},
    {117, 121, 101, 103, 21, at(8, 17)},
    {104, 107, 99, 106, 14, at(9, 17)},
    {108, 114, 107, 111, 11, at(10, 17)},
};
// Wednesday opens with Tuesday's first trade. It takes the high of the
// first session, the low and close of the second and both volumes.
const std::vector<Bar> days{
    minutes[0], {110, 125, 101, 103, 33, at(7, 17)}, minutes[3], minutes[4],
};
const std::vector<Stamp> closes{at(7, 16), at(9, 16), at(10, 16), at(11, 16)};
// Every trading day, also the one behind the last bar.
const std::vector<std::pair<Stamp, Stamp>> trading_days{
    {at(6, 17), at(7, 16)}, {at(7, 17), at(9, 16)}, {at(9, 17), at(10, 16)},
    {at(10, 17), at(11, 16)}, {at(13, 17), at(14, 16)},
};

struct Reading {
    Bar bar, requested;
    Stamp until;
    int index, last;
};

struct Host final : source::PineStrategyHost {
    std::vector<Reading> rows;
    Bar requested{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        // An empty timeframe asks for the chart's bars, not its inputs.
        register_security_eval(0, "", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) requested = bar;
    }

    void on_source_bar(const Bar& bar) override {
        rows.push_back({bar, requested, time_close(), pine_bar_index(), pine_last_bar_index()});
        // An order at Monday's close fills at the next chart bar's opening.
        if (pine_bar_index() == 0) strategy_entry("first", true, na<double>(), na<double>(), 1);
    }
};

bool same(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high
        && a.low == b.low && a.close == b.close && a.volume == b.volume;
}

bool list_holiday(Host& host) { return host.add_session_holiday(20300108); }

bool list_days(Host& host) { return host.set_symbol_calendar(trading_days); }

// The requests then read bars of 12 hours, two in each session.
bool give_own_bars(Host& host) {
    std::vector<Bar> halves;
    for (const auto& bar : minutes) {
        halves.push_back(bar);
        halves.push_back(bar);
        halves.back().timestamp += 12 * hour_ms;
    }
    return host.set_chart_bars(days.data(), static_cast<int>(days.size()))
        && host.set_aux_security_feed(halves.data(), static_cast<int>(halves.size()), "720");
}

bool read(Host& host, const std::vector<Bar>& input, const char* from, const char* chart,
          const std::vector<Bar>& expected, bool (*tell)(Host&) = list_holiday) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("1700-1600");
    if (!host.set_syminfo_string("tickerid", "MADEUP:EVENING") || !tell(host)) {
        std::cerr << "NOT COMPARED: expected the symbol and its days to be accepted, got a refusal\n";
        return false;
    }
    const auto name = std::string(from) + " to " + chart
        + (tell == list_days ? " with all days listed" : tell == give_own_bars ? " with the chart's own bars" : "");
    host.run(input.data(), static_cast<int>(input.size()), from, chart);
    if (host.last_run_status() || !host.last_error().empty() || host.rows.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << expected.size()
                  << " bars without error, got " << host.rows.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& row = host.rows[i];
        if (!same(row.bar, expected[i]) || row.index != static_cast<int>(i)
            || row.last != static_cast<int>(expected.size()) - 1) {
            std::cerr << "FAIL " << name << ": expected bar " << i << " of "
                      << expected.size() << " at " << expected[i].timestamp << ", volume " << expected[i].volume
                      << "; got bar " << row.index << " of " << row.last + 1 << " at " << row.bar.timestamp
                      << ", volume " << row.bar.volume << '\n';
            return false;
        }
        if (!same(row.requested, row.bar)) {
            std::cerr << "FAIL " << name << ": expected the chart request at "
                      << row.bar.timestamp << " with volume " << row.bar.volume << ", got "
                      << row.requested.timestamp << " with volume " << row.requested.volume << '\n';
            return false;
        }
    }
    const auto lots = host.native_open_lots(na<double>());
    const auto& next = expected[1];
    if (lots.size() != 1 || lots[0].entry_time_ms != next.timestamp || lots[0].entry_price != next.open
        || lots[0].entry_bar_index != 1 || lots[0].signed_units != 1 || host.closed_trade_count() != 0) {
        std::cerr << "FAIL " << name << ": expected one unit on bar 1 at "
                  << next.timestamp << " for " << next.open << ", got " << lots.size() << " open lots\n";
        return false;
    }
    return true;
}

// docs/pages/streaming.md on a script that declares `calc_on_every_history_tick`: "On a chart
// of single days it has the bars of every other script, also where trading on a day off counts
// for the next day." Each bar is read at its last calculation.
struct EveryTick final : source::PineStrategyHost {
    std::vector<Bar> bars;

    EveryTick() {
        source::PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar& bar) override {
        if (bars.empty() || bars.back().timestamp != bar.timestamp) bars.push_back(bar);
        bars.back() = bar;
    }
};

bool read_every_tick(const char* name, const char* hours, const std::vector<Bar>& rows,
                     const std::vector<Bar>& expected, bool (*tell)(EveryTick&)) {
    EveryTick host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    const bool told = tell(host);
    if (told) host.run(rows.data(), static_cast<int>(rows.size()), "1440", "1D");
    if (told && host.last_run_status() == 0 && host.last_error().empty() && host.bars.size() == expected.size()
        && std::equal(expected.begin(), expected.end(), host.bars.begin(), same)) return true;
    std::cerr << "FAIL 1440 to 1D at every tick, " << name << ": expected " << expected.size() << " bars, got "
              << host.bars.size() << (told ? "" : ", a refused list") << " and '" << host.last_error() << "'\n";
    return false;
}

// expectation corrected: with a holiday listed, or all days, five bars -> four, because
// docs/pages/timeframes.md gives trading on a listed day off to the next date that trades,
// whatever a script declares.
bool every_tick() {
    // Round the clock Thursday, January 10 is off. The bar that it opens ends the week, and
    // none is missing before Sunday evening.
    auto rows = minutes;
    rows.push_back({112, 118, 109, 115, 13, at(13, 17)});
    const std::vector<Bar> week{minutes[0], minutes[1], minutes[2], {104, 114, 99, 111, 25, at(9, 17)}, rows.back()};
    bool ok = read_every_tick("a holiday", "1700-1600", minutes, days,
                              [](EveryTick& host) { return host.add_session_holiday(20300108); });
    ok &= read_every_tick("all days listed", "1700-1600", minutes, days,
                          [](EveryTick& host) { return host.set_symbol_calendar(trading_days); });
    ok &= read_every_tick("a holiday at the end of a week", "1700-1700:23456", rows, week,
                          [](EveryTick& host) { return host.add_session_holiday(20300110); });
    return ok;
}

// What a run is given, and the daily bars that it has to show.
struct Market {
    const char *name, *hours, *rows_tf;
    int day_off;  // the holiday that the run lists, or 0
    std::vector<std::pair<Stamp, Stamp>> all_days;  // a script can list all its trading days instead
    std::vector<Bar> rows, days;
    std::vector<Stamp> closes;
    std::vector<std::size_t> histories;  // with how many of its rows a live run begins
    bool trades;                         // the other rows come as trades, too
};

// A session has an evening and a day part, and the hours name their days. Wednesday, the 9th
// is a holiday. An hour is a flat bar of volume 1, its price is its number.
Market two_parts() {
    Market market{"hours in two parts", "1700-2200,0200-1600:23456", "60", 20300109, {}, {},
                  {{1, 19, 1, 19, 19, at(7, 17)}, {20, 57, 20, 57, 38, at(8, 17)}, {58, 76, 58, 76, 19, at(10, 17)}},
                  {at(8, 16), at(10, 16), at(11, 16)}, {19, 24, 30, 38}, false};
    const auto add = [&](Stamp from, Stamp until) {
        for (auto time = from; time < until; time += hour_ms) {
            const auto price = static_cast<double>(market.rows.size() + 1);
            market.rows.push_back({price, price, price, price, 1, time});
        }
    };
    for (const int date : {8, 9, 10, 11}) {
        add(at(date - 1, 17), at(date - 1, 22));
        add(at(date, 2), at(date, 16));
    }
    return market;
}

std::string when(Stamp ms) {
    const auto hours = (ms - at(1, 0)) / hour_ms;
    return std::to_string(hours / 24 + 1) + ". " + std::to_string(hours % 24) + ":00";
}

// A daily bar and the interval that its run names for it.
std::string line(const Bar& bar, Stamp open, Stamp close) {
    std::string text = "\n    " + when(bar.timestamp) + ", from " + when(open) + " to " + when(close) + ':';
    for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
        text += ' ' + std::to_string(static_cast<int>(value));
    return text;
}

struct Program final : NativeStrategyHost {
    std::string chart, series;
    void on_native_bar(const Bar& bar, const NativeDecisionContext& now) override {
        if (chart.empty()) (void)submit({native_order::Transact{1}, "first", ""});
        chart += line(bar, now.script_interval.open_ms, now.script_interval.last_traded_close_ms);
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& now) override {
        series += line(bar, now.interval.open_ms, now.interval.last_traded_close_ms);
    }
};

// Everything at once, or live: behind some of the rows with more rows or with trades, or with
// trades behind some of the days.
enum class Way { at_once, rows, trades, trades_behind_days };

NativeRunSpec settings(const Market& market, bool series, const char* input_tf) {
    NativeRunSpec spec;
    spec.identity = {"day-from-minute-bars", 1};
    spec.input_tf = input_tf;
    spec.script_tf = "1D";
    spec.tickerid = "MADEUP:EVENING";
    spec.timezone = "UTC";
    spec.session = market.hours;
    if (market.day_off) spec.session_holidays.push_back(market.day_off);
    spec.initial_capital = 10000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 1;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    if (series) {
        NativeTimeframeSubscription daily;
        daily.tf = "1D";
        spec.subscriptions.push_back(daily);
    }
    return spec;
}

template <class Run>
bool feed(Run& run, const Market& market, Way way, std::size_t history) {
    const auto& rows = market.rows;
    if (way == Way::at_once) {
        run.run(rows.data(), static_cast<int>(rows.size()), market.rows_tf, "1D");
        return run.last_error().empty();
    }
    const bool behind_days = way == Way::trades_behind_days;
    const auto& past = behind_days ? market.days : rows;
    bool ok = run.stream_begin(past.data(), static_cast<int>(history), behind_days ? "1D" : market.rows_tf, "1D");
    std::uint64_t sequence = 0;
    for (auto i = behind_days ? 0 : history; ok && i < rows.size(); ++i) {
        const auto& row = rows[i];
        if (way == Way::rows) {
            ok = run.stream_push_bar(row);
            continue;
        }
        if (behind_days && row.timestamp < market.closes[history - 1]) continue;
        // Its open, high, low and close, an hour apart. A flat row is one trade.
        std::vector<double> prices{row.open};
        if (row.high != row.low) prices.insert(prices.end(), {row.high, row.low, row.close});
        Stamp time = row.timestamp;
        double volume = row.volume - static_cast<double>(prices.size() - 1);
        for (const double price : prices) {
            ok = ok && run.stream_push_tick({time, ++sequence, price, volume});
            time += hour_ms;
            volume = 1;
        }
        // Its end is said, also that of a day off, behind which the chart's bar goes on.
        const Stamp length = std::string(market.rows_tf) == "60" ? hour_ms : 23 * hour_ms;
        if (behind_days) ok = ok && run.stream_advance_time(row.timestamp + length);
    }
    if (way == Way::trades) ok = ok && run.stream_advance_time(market.closes.back());
    return ok && run.stream_end(false) && run.last_error().empty();
}

bool same(const std::string& name, const char* what, const std::string& got, const std::string& want) {
    if (got == want) return true;
    std::cerr << "FAIL " << name << ", " << what << ": expected" << want << "\n  got" << got << '\n';
    return false;
}

// The bar whose opening fills the first bar's order: the second one of the chart. Where the history
// has begun that one already, live trades go on with it, and the first of them fills the order
// (tests/test_issue_1193_ticks_bar_open_followups.cpp, row 4).
const Bar& filling(const Market& market, Way way, std::size_t history) {
    const auto& next = market.days[1];
    if (way != Way::trades) return next;
    const auto& live = market.rows[history];
    return live.timestamp > next.timestamp && live.timestamp < market.closes[1] ? live : next;
}

// The chart's bars, the run's own series of days and the one open lot.
template <class Run>
bool shows(Run& run, const std::string& name, const Market& market, const std::string& chart,
           const std::string* series, const Bar& fills) {
    std::string bars, lots;
    for (std::size_t i = 0; i < market.days.size(); ++i)
        bars += line(market.days[i], market.days[i].timestamp, market.closes[i]);
    const auto lot = [](double units, double price, Stamp time, int index) {
        return ' ' + std::to_string(static_cast<int>(units)) + " at " + std::to_string(static_cast<int>(price)) + " on "
            + when(time) + " in bar " + std::to_string(index);
    };
    for (const auto& open : run.native_open_lots(na<double>()))
        lots += lot(open.signed_units, open.entry_price, open.entry_time_ms, open.entry_bar_index);
    const bool chart_ok = same(name, "the chart", chart, bars);
    const bool series_ok = !series || same(name, "its own series of days", *series, bars);
    return same(name, "the open lot", lots, lot(1, fills.open, fills.timestamp, 1)) && chart_ok && series_ok;
}

bool script_shows(const Market& market, Way way, std::size_t history, const std::string& how, bool all_days) {
    const auto name = std::string(market.name) + ", a script" + (all_days ? " with all days listed" : "") + how;
    Host script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    bool ok = script.set_syminfo_string("tickerid", "MADEUP:EVENING");
    if (all_days) ok = ok && script.set_symbol_calendar(market.all_days);
    else if (market.day_off) ok = ok && script.add_session_holiday(market.day_off);
    if (!ok || !feed(script, market, way, history)) {
        std::cerr << "NOT COMPARED " << name << ": stopped: " << script.last_error() << '\n';
        return false;
    }
    std::string chart, requested;
    for (const auto& row : script.rows) {
        chart += line(row.bar, row.bar.timestamp, row.until);
        requested += line(row.requested, row.requested.timestamp, row.until);
    }
    return shows(script, name, market, chart, &requested, filling(market, way, history));
}

bool program_shows(const Market& market, Way way, std::size_t history, const std::string& how) {
    const auto name = std::string(market.name) + ", a program" + how;
    // A run on trades takes no series.
    const bool series = way == Way::at_once || way == Way::rows;
    const char* input_tf = way == Way::trades_behind_days ? "1D" : market.rows_tf;
    Program program;
    if (program.configure_native(settings(market, series, input_tf)).status != NativeSetupStatus::Applied
        || !feed(program, market, way, history)) {
        std::cerr << "NOT COMPARED " << name << ": stopped: " << program.last_error() << '\n';
        return false;
    }
    return shows(program, name, market, program.chart, series ? &program.series : nullptr,
                 filling(market, way, history));
}

bool all_ways(const Market& market) {
    bool ok = true;
    const auto check = [&](Way way, std::size_t history) {
        const auto how = way == Way::at_once ? std::string(", all at once")
            : ", live behind " + std::to_string(history) + " rows" + (way == Way::trades ? " by trades" : "");
        ok &= script_shows(market, way, history, how, false);
        if (!market.all_days.empty()) ok &= script_shows(market, way, history, how, true);
        ok &= program_shows(market, way, history, how);
    };
    check(Way::at_once, 0);
    for (const auto history : market.histories) {
        check(Way::rows, history);
        if (market.trades) check(Way::trades, history);
    }
    // The first day is history as a daily bar, and trades make the others.
    ok &= script_shows(market, Way::trades_behind_days, 1, ", trades behind a daily bar", false);
    ok &= program_shows(market, Way::trades_behind_days, 1, ", trades behind a daily bar");
    return ok;
}
}  // namespace

int main() {
    Host supplied, separate, joined, listed, own;
    if (!read(supplied, days, "1D", "1D", days)
        || !read(separate, minutes, "1440", "1440", minutes)
        || !read(joined, minutes, "1440", "1D", days)
        || !read(listed, minutes, "1440", "1D", days, list_days)
        || !read(own, minutes, "1440", "1D", days, give_own_bars)) return 1;
    for (std::size_t i = 0; i < days.size(); ++i) {
        if (supplied.rows[i].until != closes[i] || joined.rows[i].until != supplied.rows[i].until
            || listed.rows[i].until != supplied.rows[i].until) {
            std::cerr << "FAIL time_close on day " << i << ": expected " << closes[i] << ", supplied "
                      << supplied.rows[i].until << ", joined " << joined.rows[i].until << ", listed "
                      << listed.rows[i].until << '\n';
            return 1;
        }
    }

    const std::vector<Stamp> each{at(7, 16), at(8, 16), at(9, 16), at(10, 16), at(11, 16)};
    bool ok = all_ways({"a holiday", "1700-1600", "1440", 20300108, trading_days, minutes, days, closes, {1, 2, 3, 4},
                        true});
    ok &= all_ways({"nothing listed", "1700-1600", "1440", 0, {}, minutes, minutes, each, {1, 2, 3, 4}, true});
    ok &= all_ways(two_parts());
    ok &= every_tick();
    return ok ? 0 : 1;
}
