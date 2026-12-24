#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Time = std::int64_t;
using Bars = std::vector<Bar>;
constexpr Time minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr Time april = 1'743'465'600'000; // Tuesday at midnight UTC
const double missing = na<double>();
int failures = 0;

Bar candle(Time open, double price) {
    return {price, price + 2, price - 1, price + 1, 1, open};
}

void expect(const std::string& row, const char* field, double got, double want) {
    if (got == want || (is_na(got) && is_na(want))) return;
    std::cerr << "FAIL " << row << ": " << field << " got " << got << ", expected " << want << '\n';
    ++failures;
}

struct Reader : source::PineStrategyHost {
    Reader() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "FABLE:PEBBLE");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    bool installed(const std::string& row, bool ok) {
        if (ok) return true;
        std::cerr << "NOT COMPARED " << row << ": expected feed accepted, got '"
                  << last_error() << "'\n";
        ++failures;
        return false;
    }
    bool read(const std::string& row, const Bars& chart, const char* tf) {
        run(chart.data(), static_cast<int>(chart.size()), tf, tf);
        if (!last_error().empty() || chart.empty() || stamps.size() != chart.size()) {
            std::cerr << "NOT COMPARED " << row << ": expected " << chart.size()
                      << " chart bars and no error, got " << stamps.size() << ", '"
                      << last_error() << "'\n";
            ++failures;
            return false;
        }
        for (std::size_t i = 0; i < stamps.size(); ++i) {
            if (stamps[i] == chart[i].timestamp) continue;
            std::cerr << "NOT COMPARED " << row << ": expected chart open " << chart[i].timestamp
                      << ", got " << stamps[i] << '\n';
            ++failures;
            return false;
        }
        return true;
    }
    std::vector<Time> stamps;
};

struct Hours final : Reader {
    struct Point {
        int count = 0;
        Time first = -1, label = -1;
        double ema = missing, sma = missing;
        int elements = 0;
        Time previous = -1;
    } current;
    Time last_array_open = -1;
    ta::EMA ema{200};
    ta::SMA sma{200};
    std::vector<Point> points;
    void configure_security_evaluators() override {
        register_security_eval(0, "60", input_tf_, false, false);
        register_security_eval(1, "D", input_tf_, false, false);
        register_security_lower_tf_eval(2, "60", input_tf_);
    }
    void evaluate_security(int id, const Bar& b, bool complete) override {
        if (id == 2) {
            if (complete) {
                if (security_lower_tf_sub_bar_index(id) == 0) {
                    current.previous = last_array_open;
                    current.elements = 0;
                }
                ++current.elements;
            }
            if (current_request_delivery(id).actual_complete) last_array_open = b.timestamp;
            return;
        }
        if (!complete) return;
        if (id == 1) {
            current.label = b.timestamp;
            return;
        }
        if (current.count++ == 0) current.first = b.timestamp;
        current.ema = ema.compute(b.close);
        current.sma = sma.compute(b.close);
    }
    void on_source_bar(const Bar& b) override {
        stamps.push_back(b.timestamp);
        points.push_back(current);
    }
};

// Measured on TradingView (2026-12-12): the first daily label sits an hour
// before the first trade. The first close includes 21 earlier hours and 23 new ones.
void hours_before_chart(bool long_history) {
    const std::string row = long_history ? "older requested history" : "hours before first label";
    Hours h;
    h.set_syminfo_timezone("Etc/GMT+4");
    h.set_syminfo_session("1700-1700");
    const Time start = long_history ? april - 730 * day : april;
    if (long_history) h.set_syminfo_metadata("security_range_start_ms", start + 22 * hour);
    Bars chart, feed{candle(start - 2 * hour, 2000)};
    for (int i = 0; i < 8; ++i) chart.push_back(candle(april + i * day + 21 * hour, 50 + i));
    for (Time t = start; t < april + 8 * day + 21 * hour; t += hour)
        if (t % day != 21 * hour) feed.push_back(candle(t, 30));
    if (!h.installed(row, h.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), "60"))
        || !h.read(row, chart, "D")) return;
    const auto& first = h.points.front();
    expect(row, "first hour", first.first, start);
    expect(row, "hours at first close", first.count, 44 + (long_history ? 730 * 23 : 0));
    expect(row, "hours in the first array", first.elements, 23);
    expect(row, "previous hour at the first element", first.previous, april + 20 * hour);
    expect("daily label before the first trade", "first daily open", first.label, chart.front().timestamp);
    // Measured on TradingView (2026-12-12): both 200-hour averages
    // first appear on day eight, or at bar zero with a longer range.
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const double want = long_history || i >= 7 ? 31 : missing;
        expect(row, "200-hour EMA", h.points[i].ema, want);
        expect(row, "200-hour SMA", h.points[i].sma, want);
    }
}

struct Other final : Reader {
    static constexpr char symbol[] = "FABLE:DRIFT";
    struct Value { Time open, end; double close, extra; int index, element; };
    std::array<std::vector<Value>, 2> received;
    void configure_security_evaluators() override {
        register_security_eval(0, symbol, "12", input_tf_, false, false, false);
        register_security_lower_tf_eval(1, symbol, "12", input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool publish) override {
        received[id].push_back({bar.timestamp, time_close(), bar.close,
            security_column_value(id, "depth"), pine_bar_index(),
            id && publish ? security_lower_tf_sub_bar_index(id) : -1});
    }
    void on_source_bar(const Bar& b) override {
        stamps.push_back(b.timestamp);
        for (int id : {0, 1}) held[id] = security_column_value(id, "depth");
    }
    double held[2] = {missing, missing};
};

// Derived, not measured. Excluded feed rows occupy neither requested
// history nor array elements. Columns retain their physical row numbers.
void other_symbol(Time start) {
    const auto row = "other symbol from " + std::to_string(start);
    const int first = start >= april + day ? 10 : 0;
    constexpr Time step = 12 * minute;
    const Bars chart{candle(april, 30), candle(april + 5 * step, 31)};
    Bars feed;
    std::vector<Time> ends;
    std::vector<double> column;
    for (int i = -1; i < 6; ++i) {
        feed.push_back(candle(april + i * step, 70 + i));
        ends.push_back(feed.back().timestamp + step);
        column.push_back(16 - i);
    }
    Other h;
    if (start) h.set_syminfo_metadata("security_range_start_ms", start);
    if (!h.installed(row, h.set_symbol_feed(Other::symbol, "12", feed.data(), ends.data(), 7))
        || !h.installed(row, h.set_symbol_feed_column(Other::symbol, "12", "depth", column.data(), 7))
        || !h.read(row, chart, "60")) return;
    for (int id : {0, 1}) {
        const auto& values = h.received[id];
        expect(row, "last admitted column", h.held[id], first > 5 ? missing : column[6]);
        expect(row, id ? "array inputs" : "scalar inputs", values.size(), first > 5 ? 0 : 6 - first);
        for (int i = first; i <= 5 && i - first < static_cast<int>(values.size()); ++i) {
            const auto& v = values[i - first];
            expect(row, "open", v.open, feed[i + 1].timestamp);
            expect(row, "time_close", v.end, ends[i + 1]);
            expect(row, "close", v.close, feed[i + 1].close);
            expect(row, "column", v.extra, column[i + 1]);
            expect(row, "requested index", v.index, i - first);
            if (id) expect(row, "array index", v.element, i == 5 ? 0 : i - first);
        }
    }
}

struct Periods : Reader {
    explicit Periods(const char* tf) : requested(tf) {}
    const char* requested;
    struct History {
        std::array<double, 3> close{missing, missing, missing};
        int count = 0;
        Time first = -1;
    };
    std::array<History, 2> current;
    std::vector<std::array<History, 2>> points;
    void configure_security_evaluators() override {
        register_security_eval(0, requested, input_tf_, false, false);
        register_security_eval(1, requested, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& b, bool) override {
        auto& h = current[id];
        if (h.count++ == 0) h.first = b.timestamp;
        h.close = {b.close, h.close[0], h.close[1]};
    }
    void on_source_bar(const Bar& b) override {
        stamps.push_back(b.timestamp);
        points.push_back(current);
    }
};

// Measured on TradingView (2026-12-12): Tuesday starts a month,
// but the week that began the day before contributes no history.
void midnight_open() {
    Bars chart;
    for (Time t = april; t < april + 31 * day; t += 15 * minute)
        chart.push_back(candle(t, 10 + chart.size()));
    for (bool weekly : {false, true}) {
        Periods h(weekly ? "W" : "M");
        const std::string row = weekly ? "week across midnight" : "month at midnight";
        if (!h.read(row, chart, "15")) continue;
        const int begin = weekly ? 6 * 96 : 0;
        const int end = (weekly ? 13 : 30) * 96 - 1;
        for (int ahead : {0, 1}) {
            const int at = ahead ? begin : end;
            if (at) expect(row, "prior close", h.points[at - 1][ahead].close[0], missing);
            const auto& first = h.points[at][ahead];
            expect(row, "close", first.close[0], chart[end].close);
            expect(row, "close[1]", first.close[1], missing);
        }
    }
}

void daily_period_start() {
    // Monday 1 February 2021 is day 0. Day d closes at 101 + d.
    // The first two weeks end on days 6 and 13 (107 and 114). February
    // ends on day 27 (128); March runs from day 28 to day 58 (159).
    constexpr Time monday = native_calendar::native_civil_days(2021, 2, 1) * day;
    enum class Finer { None, FromChart, TwoWeeksEarlier };
    const auto check = [&](const char* tf, int start, Finer finer, int first, int last,
                           bool monday_off = false) {
        const auto row = std::string(tf) + (start ? " from Tuesday" : " from Monday")
            + (monday_off ? ", Monday off" : "")
            + (finer == Finer::None ? ", chart only" : finer == Finer::FromChart
                ? ", 30 minutes from chart start" : ", 30 minutes from two weeks before");
        Periods h(tf);
        if (monday_off && !h.add_session_holiday(20210201)) {
            std::cerr << "NOT COMPARED " << row << ": expected Monday's holiday to be accepted, got a refusal\n";
            ++failures;
            return;
        }
        Bars chart, feed;
        for (int d = finer == Finer::TwoWeeksEarlier ? start - 14 : start; d <= last + 1; ++d) {
            const Time open = monday + d * day;
            if (d >= start) chart.push_back(candle(open, 100 + d));
            if (finer != Finer::None)
                for (Time t = open; t < open + day; t += 30 * minute)
                    feed.push_back(candle(t, 100 + d));
        }
        if (finer != Finer::None && !h.installed(row, h.set_aux_security_feed(
                feed.data(), static_cast<int>(feed.size()), "30"))) return;
        if (!h.read(row, chart, "D")) return;
        for (int ahead : {0, 1}) {
            const auto name = row + (ahead ? ", lookahead on" : ", lookahead off");
            const int at = (ahead ? first : last) - start;
            for (int i = 0; i < at; ++i)
                expect(name + ", bar " + std::to_string(i), "close", h.points[i][ahead].close[0], missing);
            const auto& shown = h.points[at][ahead];
            expect(name, "first close", shown.close[0], 101 + last);
            expect(name, "previous close", shown.close[1], missing);
        }
    };

    // Tuesday misses Monday, so wait for 8 February or 1 March.
    for (auto finer : {Finer::FromChart, Finer::None, Finer::TwoWeeksEarlier}) {
        check("W", 1, finer, 7, 13);
        check("M", 1, finer, 28, 58);
    }
    for (auto finer : {Finer::FromChart, Finer::None}) {
        check("W", 1, finer, 1, 6, true);  // Tuesday opens the week when Monday is off.
        check("W", 0, finer, 0, 6);
        check("M", 0, finer, 0, 27);
    }
}

// Measured on TradingView (2026-12-12): the first trading date of
// the year sets the eight-day grid, independent of the chart start.
void eight_days() {
    const Time year = april - 90 * day;
    for (int start : {2, 5}) {
        Bars chart;
        for (int d = start; d < 32; ++d) chart.push_back(candle(year + d * day, 50 + d));
        Periods h("8D");
        const auto row = "eight days from offset " + std::to_string(start);
        if (!h.read(row, chart, "D")) continue;
        for (int d = start; d < 32; ++d) {
            const auto& p = h.points[d - start];
            const int group = d / 8;
            const int completed = (d + 1) / 8;
            expect(row, "off close", p[0].close[0], completed < 2 ? missing : 50 + 8 * completed);
            expect(row, "on close", p[1].close[0], group < 1 ? missing : 58 + 8 * group);
            expect(row, "on close[1]", p[1].close[1], group < 2 ? missing : 50 + 8 * group);
        }
    }
}

// Measured on TradingView (2026-12-12): Monday was closed, and the first
// trade came on the second Tuesday. It follows from that trade that a request
// one week back includes the week whose first session was Tuesday.
void holiday_open() {
    const std::string row = "holiday at the start of the week";
    struct WeeklySignal final : Periods {
        WeeklySignal() : Periods("W") {}
        void on_source_bar(const Bar& bar) override {
            Periods::on_source_bar(bar);
            const double previous = current[0].close[1];
            if (!sent && !is_na(previous) && bar.close - previous >= 11) {
                strategy_entry("Long", true, na<double>(), na<double>(), 1);
                sent = true;
            }
            if (entry < 0 && live_position_size() > 0) entry = open_trade_entry_time(0);
        }
        bool sent = false;
        Time entry = -1;
    } h;
    h.set_syminfo_session("0900-1000:23456");
    h.set_syminfo_metadata("security_range_start_ms", april + 9 * hour);
    // Friday's last minute and Tuesday's first bracket the Monday off.
    Bars chart, feed{candle(april - 4 * day + 10 * hour - minute, 46)};
    for (int d = 0; d <= 14; ++d) {
        if ((d + 1) % 7 >= 5) continue;
        const Time open = april + d * day + 9 * hour;
        for (int j = 0; j < 4; ++j) chart.push_back(candle(open + j * 15 * minute, 50 + d));
        for (int j = 0; j < 60; ++j) feed.push_back(candle(open + j * minute, 50 + d));
    }
    if (!h.installed(row, h.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), "1"))
        || !h.read(row, chart, "15")) return;
    expect(row, "first week", h.points[15][0].close[0], 54);
    expect(row, "next week close[1]", h.points[16][1].close[1], 54);
    expect(row, "second Tuesday close[1]", h.points.back()[0].close[1], 54);
    expect(row, "first entry", h.entry, april + 14 * day + 9 * hour);
}

// Only an earlier weekly bar makes Tuesday's label evidence of a Monday off.
// A finer feed starting on Tuesday leaves that question to the weekly bars.
void holiday_official_week(bool previous, bool finer) {
    const auto row = std::string(previous ? "weekly bars from last week" : "weekly bars from Tuesday")
        + (finer ? ", finer bars from Tuesday" : "");
    Periods h("W");
    h.set_syminfo_session("0900-1000:23456");
    Bars chart;
    for (int d = 0; d <= 14; ++d) {
        if ((d + 1) % 7 >= 5) continue;
        for (int j = 0; j < 4; ++j)
            chart.push_back(candle(april + d * day + 9 * hour + j * 15 * minute, 50 + d));
    }
    const Bars weeks{candle(april - 8 * day + 9 * hour, 60), candle(april + 9 * hour, 70),
                     candle(april + 6 * day + 9 * hour, 80), candle(april + 13 * day + 9 * hour, 90)};
    Bars minutes;
    if (finer) {
        for (const auto& bar : chart)
            for (int i = 0; i < 15; ++i)
                minutes.push_back(candle(bar.timestamp + i * minute, bar.open));
        if (!h.installed(row, h.set_aux_security_feed(minutes.data(), static_cast<int>(minutes.size()), "1")))
            return;
    }
    const int skip = previous ? 0 : 1;
    if (!h.installed(row, h.set_native_security_feed("W", weeks.data() + skip,
                                                     static_cast<int>(weeks.size()) - skip))
        || !h.read(row, chart, "15")) return;
    // Four days of four bars end at index 15. The next five end at 35.
    // The weekly candles close one above their opens of 70 and 80.
    const double first = previous ? 71 : missing;
    expect(row, "first week", h.points[15][0].close[0], first);
    expect(row, "nothing before it", h.points[15][0].close[1], missing);
    expect(row, "next week close[1]", h.points[16][1].close[1], first);
    expect(row, "next week", h.points[35][0].close[0], 81);
    expect(row, "second Tuesday close[1]", h.points.back()[0].close[1], first);
}

// Measured on TradingView (2026-12-12): the monthly series starts
// in April or May according to the stated start. Read through December
// so a count taken at the December 15 bar cannot use the end of the run.
void months(bool daily, bool break_label) {
    const auto row = std::string(daily ? "daily" : "quarters")
        + (break_label ? " break label" : " opening label");
    Periods h("M");
    if (break_label) h.set_syminfo_timezone("Etc/GMT+4");
    h.set_syminfo_session(break_label ? "1700-1700:23456" : "2200-2100:23456");
    const bool omit_april = daily && break_label;
    const Time start = omit_april ? april : april - day;
    h.set_syminfo_metadata("security_range_start_ms", start + 22 * hour);
    Bars chart;
    std::vector<std::size_t> opens;
    std::vector<double> closes;
    std::size_t december_read = 0;
    const auto origin = native_calendar::native_civil_days(2025, 4, 1);
    int month = 0;
    for (int d = -1; d <= 274; ++d) {
        const auto date = native_calendar::native_civil_date(origin + d);
        if ((d + 1) % 7 >= 5 || d == 17) continue;
        const Time session = april + d * day - 2 * hour;
        const Time stamp = session - (break_label ? hour : 0);
        if (session + 23 * hour <= start || (daily && stamp < start)) continue;
        if (date.month != month && d >= 0 && (!omit_april || date.month > 4)) {
            opens.push_back(chart.size());
            month = date.month;
            closes.push_back(0);
        }
        if (date.month == 12 && date.day == 15) december_read = chart.size();
        if (daily) {
            chart.push_back(candle(stamp, 500 + d));
        } else {
            for (Time t = session; t < session + 23 * hour; t += 15 * minute)
                if (t >= start) chart.push_back(candle(t, 500 + chart.size()));
        }
        if (month) closes.back() = chart.back().close;
    }
    if (opens.size() != (omit_april ? 8u : 9u) || !december_read) {
        std::cerr << "NOT COMPARED " << row << ": expected " << (omit_april ? 8 : 9)
                  << " months and December 15, got " << opens.size() << " and bar "
                  << december_read << '\n';
        ++failures;
        return;
    }
    if (!h.read(row, chart, daily ? "D" : "15")) return;
    for (int ahead : {0, 1}) {
        const auto at = [&](int i) { return ahead ? opens[i] : opens[i + 1] - 1; };
        const auto& first = h.points[at(0)][ahead];
        expect(row, "first monthly open", first.first,
               (omit_april ? april + 30 * day : april) - (break_label ? 3 : 2) * hour);
        for (int i = 0; i < 3; ++i) {
            const auto bar = at(i);
            const std::size_t off[] = {41, 62, 85}, on[] = {20, 42, 63};
            const auto recorded = omit_april ? (ahead ? on[i] : off[i])
                : i != 0 ? bar : daily ? (ahead ? 0u : 20u) : (ahead ? 84u : 2015u);
            if (bar != recorded) {
                std::cerr << "NOT COMPARED " << row << ": expected publication slot "
                          << recorded << ", fixture gives " << bar << '\n';
                ++failures;
                return;
            }
            if (bar) expect(row, "history before delivery", h.points[bar - 1][ahead].close[i], missing);
            expect(row, "first monthly close at offset", h.points[bar][ahead].close[i], closes[0]);
        }
        expect(row, "months at December 15", h.points[december_read][ahead].count,
               (omit_april ? 7 : 8) + ahead);
    }
}

struct Installed final : Reader {
    std::array<std::vector<double>, 4> closes;
    void configure_security_evaluators() override {
        register_security_eval(0, "2", input_tf_, false, false);
        register_security_eval(1, "30S", input_tf_, false, false);
        register_security_eval(2, "12", input_tf_, false, false);
        register_security_eval(3, "D", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& b, bool complete) override {
        if (complete) closes[id].push_back(b.close);
    }
    void on_source_bar(const Bar& b) override { stamps.push_back(b.timestamp); }
};

void installed_feeds(bool empty) {
    const std::string row = empty ? "all installed rows excluded" : "installed feed starts";
    Installed h;
    h.set_syminfo_metadata("security_range_start_ms", empty ? april + day : april);
    Bars chart, aux, finer;
    for (int i = -1; i < 120; ++i) chart.push_back(candle(april + i * 12 * minute, 5 + i));
    for (int i = -6; i < 720; ++i) aux.push_back(candle(april + i * 2 * minute, 20 + i));
    for (int i = -24; i < 2880; ++i) finer.push_back(candle(april + i * minute / 2, 40 + i));
    const Bars daily{candle(april - day, 4000), candle(april, 3000)};
    if (!h.installed(row, h.set_aux_security_feed(aux.data(), static_cast<int>(aux.size()), "2"))
        || !h.installed(row, h.set_aux_security_finer_feed(finer.data(), static_cast<int>(finer.size()), "30S"))
        || !h.installed(row, h.set_native_security_feed("12", chart.data(), static_cast<int>(chart.size())))
        || !h.installed(row, h.set_native_security_feed("D", daily.data(), 2))
        || !h.read(row, chart, "12")) return;
    const int counts[] = {720, 2880, 120, 1};
    const double first[] = {21, 41, 6, 3001};
    for (int i = 0; i < 4; ++i) {
        expect(row, "retained closes", h.closes[i].size(), empty ? 0 : counts[i]);
        if (!empty && !h.closes[i].empty()) expect(row, "first price", h.closes[i][0], first[i]);
    }
}

void per_bar_timeframe(bool second_feed) {
    struct Selected final : Reader {
        struct Site {
            ta::EMA ema{3};
            double value = missing;
        } sites[4];
        struct Read { double selected, fixed; };
        std::vector<Read> reads;
        void configure_security_evaluators() override {
            // One request with two possible periods, then its two literal counterparts.
            register_security_eval(0, "1", input_tf_, false);
            mark_security_series_selected(0);
            register_security_eval(1, "2", input_tf_, false);
            mark_security_series_selected(1);
            register_security_eval(2, "1", input_tf_, false);
            register_security_eval(3, "2", input_tf_, false);
        }
        void evaluate_security(int id, const Bar& b, bool complete) override {
            if (complete) sites[id].value = sites[id].ema.compute(b.close);
        }
        void on_source_bar(const Bar& b) override {
            const auto choice = stamps.size() % 2;
            reads.push_back({sites[choice].value, sites[choice + 2].value});
            stamps.push_back(b.timestamp);
        }
    } h;
    const std::string row = second_feed ? "per-bar period, two feeds" : "per-bar period, one feed";
    // Price rises by one every 30 seconds for four 6-minute chart bars.
    const auto feed = [](int steps) {
        Bars bars;
        for (int i = 0; i < 48; i += steps) {
            const double open = 100 + i, close = open + steps;
            bars.push_back({open, close, open, close, double(steps), april + i * minute / 2});
        }
        return bars;
    };
    const auto chart = feed(12), aux = feed(4), finer = feed(1);
    if (!h.installed(row, h.set_aux_security_feed(aux.data(), static_cast<int>(aux.size()), "2"))
        || (second_feed && !h.installed(row, h.set_aux_security_finer_feed(
                finer.data(), static_cast<int>(finer.size()), "30S")))
        || !h.read(row, chart, "6")) return;

    // EMA(3) seeds at (102+104+106)/3 = 104 for 1m and (104+108+112)/3 = 108
    // for 2m. Each next close averages with the prior EMA (alpha 1/2), so
    // the EMA stays one step behind: 112-2, 124-4, 136-2, 148-4. Without
    // 30s bars there are no 1m closes; the 2m history still advances.
    const double wanted[] = {second_feed ? 110 : missing, 120, second_feed ? 134 : missing, 144};
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto at = row + ", chart bar " + std::to_string(i);
        expect(at, "fixed EMA", h.reads[i].fixed, wanted[i]);
        expect(at, "selected EMA vs fixed", h.reads[i].selected, h.reads[i].fixed);
    }
}

void auxiliary_feed_gap(bool finer_gap) {
    struct Gap final : Reader {
        explicit Gap(bool use_finer) : finer(use_finer) {}
        bool finer;
        struct Read {
            double scalar[3] = {missing, missing, missing};
            std::vector<double> closes;
        } current;
        std::vector<Read> reads;
        void configure_security_evaluators() override {
            const char* tf = finer ? "1" : "2";
            register_security_eval(0, tf, input_tf_, false, true);
            register_security_eval(1, tf, input_tf_, false, false);
            register_security_eval(2, finer ? "2" : "1", input_tf_, false, true);
            register_security_lower_tf_eval(3, tf, input_tf_);
        }
        void evaluate_security(int id, const Bar& b, bool publish) override {
            if (!publish) return;
            if (id == 3) {
                if (security_lower_tf_sub_bar_index(id) == 0) current.closes.clear();
                current.closes.push_back(b.close);
            } else current.scalar[id] = b.close;
        }
        void clear_security(int id) override {
            if (id == 3) current.closes.clear();
            else current.scalar[id] = missing;
        }
        void on_source_bar(const Bar& b) override {
            stamps.push_back(b.timestamp);
            reads.push_back(current);
        }
    } h(finer_gap);
    const std::string row = finer_gap ? "second feed gap" : "first feed gap";
    Bars chart, aux, finer;
    for (int i = 0; i < 12; ++i) {
        const Time t = april + i * minute;
        const bool hole = i >= 4 && i < 8;
        if (i % 4 == 0) chart.push_back(candle(t, 10));
        if (i % 2 == 0 && (finer_gap || !hole)) aux.push_back(candle(t, 20 + i));
        if (!finer_gap || !hole) finer.push_back(candle(t, 40 + i));
    }
    if (!h.installed(row, h.set_aux_security_feed(aux.data(), static_cast<int>(aux.size()), "2"))
        || !h.installed(row, h.set_aux_security_finer_feed(finer.data(), static_cast<int>(finer.size()), "1"))
        || !h.read(row, chart, "4")) return;
    // [0,4): four 1m bars end at 40+3+1, or two 2m bars at 20+2+1.
    const double last = finer_gap ? 44 : 23;
    expect(row, "before gap", h.reads[0].scalar[0], last);
    expect(row, "array before gap", h.reads[0].closes.size(), finer_gap ? 4 : 2);
    // [4,8): no close to publish or append. Only gaps_off carries the last close.
    expect(row, "gaps_on", h.reads[1].scalar[0], missing);
    expect(row, "gaps_off", h.reads[1].scalar[1], last);
    expect(row, "array in gap", h.reads[1].closes.size(), 0);
    // The other feed still closes at 20+6+1 or 40+7+1. Both resume
    // [8,12) with the same offsets as [0,4), eight minutes later.
    expect(row, "other feed gaps_on", h.reads[1].scalar[2], finer_gap ? 27 : 48);
    expect(row, "after gap", h.reads[2].scalar[0], last + 8);
    expect(row, "array after gap", h.reads[2].closes.size(), finer_gap ? 4 : 2);
}

// The chart starts on Thursday. Supplying a full weekly feed must
// neither admit the preceding Monday nor lose it when it is in range.
void installed_week(bool include_monday) {
    const std::string row = include_monday ? "weekly feed from Monday" : "weekly feed from Thursday";
    constexpr Time monday = april - day;
    Periods h("W");
    if (include_monday) h.set_syminfo_metadata("security_range_start_ms", monday);
    Bars chart, weeks;
    for (int d = 3; d < 15; ++d) chart.push_back(candle(monday + d * day, 10 + d));
    for (int w = 0; w < 3; ++w) weeks.push_back(candle(monday + w * 7 * day, 70 + w));
    if (!h.installed(row, h.set_native_security_feed("W", weeks.data(), 3))
        || !h.read(row, chart, "D")) return;
    expect(row, "first partial week", h.points[3][0].close[0], include_monday ? 71 : missing);
    expect(row, "first weekly lookahead", h.points[0][1].close[0], include_monday ? 71 : missing);
    expect(row, "next week", h.points[10][0].close[0], 72);
    expect(row, "next week close[1]", h.points[10][0].close[1], include_monday ? 71 : missing);
}

// A feed can start after the chart bar opens. Its last close still
// belongs to that bar. Lookahead on reads at the open, before any
// later arrivals, and the array starts with the first supplied bar.
void lower_feed_start(const char* tf, Time step, Time start) {
    struct Lower final : Reader {
        explicit Lower(const char* tf) : requested(tf) {}
        const char* requested;
        struct Read {
            double off = missing, on = missing;
            std::vector<double> closes;
        } current;
        std::vector<Read> reads;
        void configure_security_evaluators() override {
            register_security_eval(0, requested, input_tf_, false, false);
            register_security_eval(1, requested, input_tf_, true, false);
            register_security_lower_tf_eval(2, requested, input_tf_);
        }
        void evaluate_security(int id, const Bar& b, bool publish) override {
            if (!publish) return;
            if (id == 0) current.off = b.close;
            if (id == 1) current.on = b.close;
            if (id == 2) {
                if (security_lower_tf_sub_bar_index(id) == 0) current.closes.clear();
                current.closes.push_back(b.close);
            }
        }
        void on_source_bar(const Bar& b) override {
            stamps.push_back(b.timestamp);
            reads.push_back(current);
        }
    } h(tf);
    const auto row = std::string(tf) + " feed starting at " + std::to_string(start);
    constexpr Time width = 15 * minute;
    Bars chart, feed;
    for (Time t = 0; t < 4 * width; t += width) chart.push_back(candle(april + t, 50));
    for (Time t = start; t < 4 * width; t += step)
        feed.push_back(candle(april + t, 100 + t / step));
    if (!h.installed(row, h.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), tf))
        || !h.read(row, chart, "15")) return;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto at = row + ", chart bar " + std::to_string(i);
        const auto& got = h.reads[i];
        const Time open = chart[i].timestamp;
        std::vector<double> expected;
        for (const auto& b : feed)
            if (open <= b.timestamp && b.timestamp < open + width) expected.push_back(b.close);
        expect(at, "lookahead off", got.off, expected.empty() ? missing : expected.back());
        expect(at, "lookahead on", got.on, open < feed.front().timestamp ? missing : expected.front());
        expect(at, "array size", got.closes.size(), expected.size());
        for (std::size_t j = 0; j < expected.size() && j < got.closes.size(); ++j)
            expect(at, "array close", got.closes[j], expected[j]);
    }
}

// A short input group before the chart must not consume the first
// children of the next full group. Only the bars that end in the chart's
// one bar publish, also one that begins before it.
// expectation corrected: 5 five-minute bars, the first at 00:05 -> 6, the first
// at 00:00, because a requested bar counts however many input bars it has
// (docs/pages/mtf.md, "Length of the array"), and TradingView dates it by the
// grid, not by its first trade (feed_reset_current in src/timeframe.cpp).
void grouped_intrabar_history(const char* tf, int groups, int shown, Time first_shown) {
    struct Arrays final : Reader {
        explicit Arrays(const char* asked) : requested(asked) {}
        const char* requested;
        std::vector<Time> history, visible;
        void configure_security_evaluators() override {
            register_security_lower_tf_eval(0, requested, input_tf_);
        }
        void evaluate_security(int id, const Bar& bar, bool publish) override {
            if (current_request_delivery(id).actual_complete) history.push_back(bar.timestamp);
            if (publish) visible.push_back(bar.timestamp);
        }
        void on_source_bar(const Bar& b) override { stamps.push_back(b.timestamp); }
    } h(tf);
    const auto row = std::string("grouped intrabar history of ") + tf;
    const Bars chart{candle(april + 15 * minute, 12)};
    Bars feed;
    for (int i = 2; i < 30; ++i) feed.push_back(candle(april + i * minute, 20 + i));
    if (!h.installed(row, h.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), "1"))
        || !h.read(row, chart, "15")) return;
    expect(row, "complete groups", h.history.size(), groups);
    expect(row, "visible groups", h.visible.size(), shown);
    if (!h.history.empty()) expect(row, "first complete group", h.history.front(), april);
    if (!h.visible.empty()) expect(row, "first array group", h.visible.front(), first_shown);
}

// A complete requested hour before the chart belongs to history. The
// hour containing the first chart bar must still publish just once.
void prior_official_hours() {
    const std::string row = "official closes before the chart";
    Periods h("60");
    Bars chart, hours;
    for (int i = 9; i < 12; ++i) chart.push_back(candle(april + i * 15 * minute, 20 + i));
    for (int i = -1; i < 3; ++i) hours.push_back(candle(april + i * hour, 80 + i));
    if (!h.installed(row, h.set_native_security_feed("60", hours.data(), 4))
        || !h.read(row, chart, "15")) return;
    for (const auto& series : h.points.back()) {
        expect(row, "requested hours", series.count, 3);
        expect(row, "first hour", series.first, april);
        expect(row, "close", series.close[0], 83);
        expect(row, "close[1]", series.close[1], 82);
        expect(row, "close[2]", series.close[2], 81);
    }
}

// The chart origin keeps its exact hour. For requests it supplies a
// UTC date unless security_range_start_ms gives one.
void stated_start(bool stated) {
    const std::string row = stated ? "series origin and request start" : "series origin alone";
    Periods h("60");
    h.set_syminfo_metadata("series_origin_ms", april - 3 * hour);
    if (stated) h.set_syminfo_metadata("security_range_start_ms", april + 18 * hour);
    Bars chart;
    for (int i = -12; i < 4; ++i)
        chart.push_back(candle(april + i * 15 * minute, 30 + i));
    if (!h.read(row, chart, "15")) return;
    for (const auto& series : h.points.back()) {
        expect(row, "first hour", series.first, stated ? april : april - 3 * hour);
        expect(row, "requested hours", series.count, stated ? 1 : 4);
        expect(row, "last hour", series.close[0], 34);
    }
}
// The native hour feed starts before the chart. Only the final hour
// of the previous date is absent.
void native_hours() {
    const std::string row = "native hours around the first chart open";
    struct NativeHours final : Reader {
        std::array<std::vector<Time>, 2> times;
        void configure_security_evaluators() override {
            register_security_eval(0, "60", input_tf_, false);
            register_security_eval(1, "60", input_tf_, true);
        }
        void evaluate_security(int id, const Bar& bar, bool complete) override {
            if (complete) times[id].push_back(bar.timestamp);
        }
        void on_source_bar(const Bar& bar) override { stamps.push_back(bar.timestamp); }
    } h;
    const Bars chart{candle(april + 4 * hour, 11), candle(april + 8 * hour, 12)};
    Bars feed;
    for (int i = -1; i < 9; ++i) feed.push_back(candle(april + i * hour, 15 + i));
    if (!h.installed(row, h.set_native_security_feed("60", feed.data(), static_cast<int>(feed.size())))
        || !h.read(row, chart, "240")) return;
    for (const auto& times : h.times) {
        expect(row, "number of hours", times.size(), 9);
        for (std::size_t i = 0; i < times.size(); ++i)
            expect(row, "hour open", times[i], april + static_cast<Time>(i) * hour);
    }
}

}  // namespace

int main() {
    hours_before_chart(false);
    hours_before_chart(true);
    for (bool daily : {true, false})
        for (bool lead : {true, false}) months(daily, lead);
    midnight_open();
    daily_period_start();
    eight_days();
    holiday_open();
    for (bool previous : {true, false})
        for (bool finer : {false, true}) holiday_official_week(previous, finer);
    other_symbol(0);
    other_symbol(april + 18 * hour);
    other_symbol(april + day);
    native_hours();
    for (Time start : {35 * minute, 30 * minute, 5 * minute}) {
        lower_feed_start("5S", 5'000, start);
        lower_feed_start("5", 5 * minute, start);
    }
    // The chart bar goes from minute 15 to 30. Sevens end at 7 and 14, then at 21 and 28.
    grouped_intrabar_history("5", 6, 3, april + 15 * minute);
    grouped_intrabar_history("7", 4, 2, april + 14 * minute);
    prior_official_hours();
    stated_start(false);
    stated_start(true);
    installed_feeds(false);
    installed_feeds(true);
    per_bar_timeframe(false);
    per_bar_timeframe(true);
    auxiliary_feed_gap(true);
    auxiliary_feed_gap(false);
    installed_week(false);
    installed_week(true);
    return failures != 0;
}
