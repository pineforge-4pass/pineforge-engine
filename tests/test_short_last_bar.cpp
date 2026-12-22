#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The last bar of a day is shorter than the others where the chart's period does
// not divide the day. It is over when the next day begins, and an order placed on
// it counts from the next bar's open, as behind any other bar. Every bar has a
// price of its own, so a fill's price names its bar. Dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp second = 1000, minute = 60 * second, hour = 60 * minute;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

// 2001 in UTC, the time as hhmmss.
constexpr Stamp at(int month, int date, int time) {
    return native_calendar::native_civil_days(2001, month, date) * 24 * hour
        + time / 10000 * hour + time / 100 % 100 * minute + time % 100 * second;
}

struct Row {
    const char* name;
    const char* hours;
    const char* zone;
    SessionHolidays off;     // listed days off
    SessionCorrections own;  // dates with hours of their own
    const char* period;
    const char* finer;       // bars that the chart's can be made of
    Stamp width, step;       // how long both are
    // A full bar and the day's short last one, then the next trading day's first three.
    std::vector<Stamp> opens;
    // Where trading in the short bar ends, and where its place in the day does: at
    // the next day's beginning, or behind a close at the place's full width.
    Stamp last_trade, end;
};

const std::vector<Row> rows{
    {"7 minutes", "24x7", "UTC", {}, {}, "7", "1", 7 * minute, minute,
     {at(1, 9, 234800), at(1, 9, 235500), at(1, 10, 0), at(1, 10, 700), at(1, 10, 1400)},
     at(1, 10, 0), at(1, 10, 0)},
    {"5 hours", "24x7", "UTC", {}, {}, "300", "60", 5 * hour, hour,
     {at(1, 9, 150000), at(1, 9, 200000), at(1, 10, 0), at(1, 10, 50000), at(1, 10, 100000)},
     at(1, 10, 0), at(1, 10, 0)},
    {"7 seconds", "24x7", "UTC", {}, {}, "7S", "1S", 7 * second, second,
     {at(1, 9, 235947), at(1, 9, 235954), at(1, 10, 0), at(1, 10, 7), at(1, 10, 14)},
     at(1, 10, 0), at(1, 10, 0)},
    // Sunday, 1 April 2001, has 23 hours in New York. It ends at 04:00 UTC.
    {"4 hours, a day of 23 hours", "24x7", "America/New_York", {}, {}, "240", "60", 4 * hour, hour,
     {at(4, 1, 210000), at(4, 2, 10000), at(4, 2, 40000), at(4, 2, 80000), at(4, 2, 120000)},
     at(4, 2, 40000), at(4, 2, 40000)},
    {"7 minutes, a day off behind the short bar", "24x7", "UTC", {20010110}, {}, "7", "1", 7 * minute, minute,
     {at(1, 9, 234800), at(1, 9, 235500), at(1, 11, 0), at(1, 11, 700), at(1, 11, 1400)},
     at(1, 10, 0), at(1, 10, 0)},
    {"5 hours, closed for the day's last hour", "0000-2300", "UTC", {}, {}, "300", "60", 5 * hour, hour,
     {at(1, 9, 150000), at(1, 9, 200000), at(1, 10, 0), at(1, 10, 50000), at(1, 10, 100000)},
     at(1, 9, 230000), at(1, 10, 0)},
    {"45 minutes, closed at night", "0930-1600", "UTC", {}, {}, "45", "15", 45 * minute, 15 * minute,
     {at(1, 9, 144500), at(1, 9, 153000), at(1, 10, 93000), at(1, 10, 101500), at(1, 10, 110000)},
     at(1, 9, 160000), at(1, 9, 161500)},
    {"45 minutes, a day that closes early", "0930-1600", "UTC", {}, {{20010109, "0930-1300"}}, "45", "15",
     45 * minute, 15 * minute,
     {at(1, 9, 114500), at(1, 9, 123000), at(1, 10, 93000), at(1, 10, 101500), at(1, 10, 110000)},
     at(1, 9, 130000), at(1, 9, 131500)},
};

double open_of(int bar) { return 100.0 + bar; }

std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    for (int i = 0; i < 5; ++i)
        bars.push_back({open_of(i), open_of(i) + 0.5, open_of(i) - 0.5, open_of(i) + 0.25, 1, row.opens[i]});
    return bars;
}

Stamp last_trade_of(const Row& row, int bar) { return bar == 1 ? row.last_trade : row.opens[bar] + row.width; }

std::vector<Bar> finer_bars_of(const Row& row) {
    std::vector<Bar> bars;
    int i = 0;
    for (auto bar : bars_of(row)) {
        for (const auto end = last_trade_of(row, i++); bar.timestamp < end; bar.timestamp += row.step) {
            bars.push_back(bar);
            bar.open = bar.high = bar.low = bar.close;
        }
    }
    return bars;
}

// One unit, long or short. The order on the short bar opens it or closes it, at the
// market or with a stop inside the next bar.
struct Plan {
    bool is_long, closes, stop;
};

struct Order {
    bool buys;
    double stop;
};

std::optional<Order> order_on(int bar, const Plan& plan) {
    const int opening = plan.closes ? 0 : 1, closing = plan.closes ? 1 : 3;
    if (bar != opening && bar != closing) return std::nullopt;
    const bool buys = plan.is_long == (bar == opening);
    return Order{buys, bar == 1 && plan.stop ? open_of(2) + (buys ? 0.25 : -0.25) : none};
}

NativeRunSpec spec_of(const Row& row, const char* input, const char* period) {
    NativeRunSpec spec;
    spec.identity = {"short-last-bar", 1};
    spec.input_tf = input;
    spec.script_tf = period;
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "crypto";
    spec.currency = "USD";
    spec.timezone = row.zone;
    spec.session = row.hours;
    spec.session_holidays = row.off;
    spec.session_corrections = row.own;
    spec.initial_capital = 10000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    return spec;
}

class Native final : public NativeStrategyHost {
public:
    static constexpr const char* name = "a C++ strategy";
    int bars = 0;

    Native(const Row& row, const Plan& plan, const char* input) : plan_(plan) {
        (void)configure_native(spec_of(row, input, row.period));
    }

private:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto order = order_on(bars++, plan_);
        if (!order) return;
        native_order::Request request{native_order::Transact{order->buys ? 1.0 : -1.0}, "order", ""};
        if (order->stop == order->stop) request.trigger = native_order::Stop{order->stop};
        (void)submit(request);
    }
    const Plan plan_;
};

void set_hours(source::PineStrategyHost& script, const Row& row) {
    script.set_syminfo_timezone(row.zone);
    script.set_syminfo_session(row.hours);
    for (const auto date : row.off) script.add_session_holiday(date);
    for (const auto& [date, hours] : row.own) script.add_session_correction(date, hours.c_str());
}

class Pine final : public source::PineStrategyHost {
public:
    static constexpr const char* name = "a converted script";
    int bars = 0;

    Pine(const Row& row, const Plan& plan, const char*) : plan_(plan) { set_hours(*this, row); }

private:
    void on_source_bar(const Bar&) override {
        if (const auto order = order_on(bars++, plan_)) strategy_order("order", order->buys, 1, none, order->stop);
    }
    const Plan plan_;
};

enum Way { History, Finer, Clock, Trades };
constexpr const char* way_names[]{"over history", "over history of finer bars",
                                  "live on trades, the clock ends the short bar",
                                  "live on trades, the next trade ends the short bar"};

// A bar as trades within its first second. One of them is exactly at each stop.
template <class Host>
bool trade(Host& host, const Bar& bar, std::uint64_t& number) {
    auto time = bar.timestamp;
    for (const double move : {0.0, 0.25, 0.5, 0.25, 0.0, -0.25, -0.5, 0.25}) {
        if (!host.stream_push_tick({time, ++number, bar.open + move, 1})) return false;
        time += 100;
    }
    return true;
}

template <class Host>
bool play(Host& host, const Row& row, Way way) {
    const auto bars = way == Finer ? finer_bars_of(row) : bars_of(row);
    if (way == History || way == Finer) {
        host.run(bars.data(), static_cast<int>(bars.size()), way == Finer ? row.finer : row.period, row.period);
        return host.last_run_status() == 0;
    }
    std::uint64_t number = 0;
    if (!host.stream_begin(bars.data(), 1, row.period, row.period)) return false;
    for (int i = 1; i < 5; ++i) {
        if (!trade(host, bars[i], number)) return false;
        if (i != 1 || way != Clock) continue;
        if (!host.stream_advance_time(row.end)) return false;
        if (host.bars == 2) continue;
        std::cerr << row.name << ", " << Host::name << ": the clock has not ended the short bar\n";
        return false;
    }
    return host.stream_end(false);
}

template <class Host>
bool check(const Row& row, const Plan& plan, Way way) {
    Host host(row, plan, way == Finer ? row.finer : row.period);
    const bool played = play(host, row, way);
    const bool buys = plan.is_long != plan.closes;
    const double fill = open_of(2) + (!plan.stop ? 0 : buys ? 0.25 : -0.25);
    const double entry = plan.closes ? open_of(1) : fill, exit = plan.closes ? fill : open_of(4);
    if (played && host.trade_count() == 1) {
        const auto& got = host.get_trade(0);
        const auto time = plan.closes ? got.exit_time : got.entry_time;
        if (got.entry_price == entry && got.exit_price == exit && time >= row.opens[2] && time < row.opens[3])
            return true;
    }
    std::cerr << "FAIL " << row.name << ", " << Host::name << ", " << way_names[way] << ", "
              << (plan.is_long ? "long" : "short") << (plan.closes ? ", closed" : ", opened")
              << (plan.stop ? " with a stop" : " at the market") << ": expected one trade, in at " << entry
              << " and out at " << exit << "; got " << host.trade_count();
    for (int i = 0; i < host.trade_count(); ++i)
        std::cerr << ", in at " << host.get_trade(i).entry_price << " and out at " << host.get_trade(i).exit_price;
    std::cerr << " '" << host.last_error() << "'\n";
    return false;
}

// A series of the chart's period beside a chart of the finer bars: each of its bars,
// and the chart's bar on which it is ready.
using Series = std::vector<std::pair<Stamp, Stamp>>;

class Declared final : public NativeStrategyHost {
public:
    static constexpr const char* name = "a declared series";
    Series series;

    explicit Declared(const Row& row) {
        auto spec = spec_of(row, row.finer, row.finer);
        spec.subscriptions.emplace_back().tf = row.period;
        (void)configure_native(spec);
    }

private:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& context) override {
        series.emplace_back(bar.timestamp, context.delivered_at_ms);
    }
};

class Requested final : public source::PineStrategyHost {
public:
    static constexpr const char* name = "a requested series";
    Series series;

    explicit Requested(const Row& row) : period_(row.period) { set_hours(*this, row); }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, period_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) ready_.push_back(bar.timestamp);
    }
    void on_source_bar(const Bar& bar) override {
        for (const auto open : ready_) series.emplace_back(open, bar.timestamp);
        ready_.clear();
    }
    const std::string period_;
    std::vector<Stamp> ready_;
};

// Every bar of the series is ready on its own last input bar, the short one, too.
template <class Host>
bool check_series(const Row& row) {
    Host host(row);
    const auto bars = finer_bars_of(row);
    host.run(bars.data(), static_cast<int>(bars.size()), row.finer, row.finer);
    Series wanted;
    for (int i = 0; i < 5; ++i) wanted.emplace_back(row.opens[i], last_trade_of(row, i) - row.step);
    if (host.last_run_status() == 0 && host.series == wanted) return true;
    std::cerr << "FAIL " << row.name << ", " << Host::name << ": expected each bar on its last input bar; got";
    for (const auto& [open, last] : host.series)
        std::cerr << ' ' << (open - row.opens[1]) / second << " on " << (last - row.opens[1]) / second << ',';
    std::cerr << " in seconds from the short bar's open '" << host.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        for (const auto way : {History, Finer, Clock, Trades})
            for (const bool is_long : {true, false})
                for (const bool closes : {false, true})
                    for (const bool stop : {false, true}) {
                        ok &= check<Native>(row, {is_long, closes, stop}, way);
                        ok &= check<Pine>(row, {is_long, closes, stop}, way);
                    }
        if (std::string(row.zone) != "UTC") continue;  // its series counts by the wall clock
        ok &= check_series<Declared>(row);
        ok &= check_series<Requested>(row);
    }
    return ok ? 0 : 1;
}
