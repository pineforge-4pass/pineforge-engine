// test_finer_request_ema_series_origin -- on a run that starts on its declared
// series origin, a ta.ema inside a request.security finer than the chart warms
// up as TradingView's does, so the first entry waits for it (#1359).
//
// Target (one): the seeding of a requested ta.ema when the request is finer
// than an intraday chart and the run's first chart bar is its declared
// series_origin_ms. Such a requested series starts at the first chart bar (no
// earlier request-feed bar is routed to it), the bar TradingView computes every
// series from, so its ta.ema is na for length - 1 requested bars, then the
// simple average of the first length values, then the recursion. A seed from
// the first requested value instead gives the entry condition a value from the
// first requested bar and moves the first entry one chart bar earlier.
//
// The script each row stands for, on a 15-minute chart with a 1-minute request
// feed, calc_on_order_fills on, lookahead off:
//   bull = request.security(syminfo.tickerid, tf, close > ta.ema(close, 3) and
//                           ta.ema(close, 3) > ta.ema(close, 3)[1])
//   if bull and strategy.position_size == 0
//       strategy.entry("L", strategy.long)
// with tf = "5" in the first row and tf = "15" in the control.
//
// Invented bars, a symbol that trades all day (UTC, type crypto). The run
// declares its first chart bar as series_origin_ms and then
// security_range_start_na_warmup = 0, as the TradingView tape driver does for
// an intraday chart with a request feed. Every minute of 5-minute bar j (j
// counted from the first chart bar) carries 100 + j, so chart bar k opens at
// 100 + 3k. The request feed also holds the day before at 999; no requested
// series may see it.
//
// "5": ta.ema(close, 3) reads na, na, 101, 102, 103, 104, ... so bull is false
// on chart bar 0 and true on chart bar 1: the entry fills on chart bar 2 at
// 106. Seeded from the first value it reads 100, 100.5, 101.25 and bull is
// already true on chart bar 0, filling on chart bar 1 at 103.
// "15" (control, a timeframe the adapter already warms up on such a run): the
// requested closes are 102, 105, 108, 111, ... and ta.ema(close, 3) reads na,
// na, 105, 108, ... so the entry fills on chart bar 4 at 112.
//
// The rows after them take a request feed that starts on the first chart bar,
// with no day before it: nothing in the feed shows trading before that bar.
// "15": the requested series holds the same bars as in the control (the day
// before is never routed to it), and TradingView's ta.ema warms up on it as
// there: the entry fills on chart bar 4 at 112. Seeded from the first value it
// reads 102, 103.5, ... and bull is true on chart bar 1, filling on chart bar 2
// at 106.
// "60", over 20 chart bars: hour h closes at 111 + 12h and ta.ema(close, 3)
// reads na, na, 123, 135, ... so bull is first true when hour 3 completes, on
// chart bar 15, and the entry fills on chart bar 16 at 148. Seeded from the
// first value it reads 111, 117, ... and the entry fills on chart bar 8 at 124.
// "15" with no declared origin: TradingView warms its requested ta.ema up
// here too (measured on TradingView with owned scripts, 2026-12-07: a
// requested ema warms up with no declared origin), so the entry fills on
// chart bar 4 at 112, as in the declared rows.
// TradingView's warm-up of a requested ta.ema from the first bar of its series:
// test_requested_ema_chart_only_range (R3, test_hourly_request_warms_up),
// test_security_range_start_na_warmup, and the measured weekly EMA in the
// comment of security_input_precedes_range_start (src/source/pine_security_eval.cpp).

#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;

#define CHECK(cond, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s (line %d)\n", (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kFirstChartBar = 1'748'822'400'000;  // Mon 2025-06-02 00:00 UTC
constexpr int kChartBars = 8;
constexpr int kHourlyChartBars = 20;  // five hours: enough for a "60" request's warm-up and entry

// One requested evaluator with lookahead off. It carries the bull reading of
// the last completed requested bar to the chart bar and enters once on it.
class FirstEntryHarness : public source::PineStrategyHost {
public:
    explicit FirstEntryHarness(const char* requested_tf) : requested_tf_(requested_tf) {
        auto& cfg = fixture_configuration();
        cfg.calc_on_order_fills = true;
        cfg.initial_capital = 100'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.slippage = 0;
        cfg.commission_value = 0.0;
        initial_capital_ = cfg.initial_capital;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, requested_tf_, input_tf_, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete || bar.timestamp == last_requested_open_) return;
        last_requested_open_ = bar.timestamp;
        const double prior = ema_value_;
        ema_value_ = ema_.compute(bar.close);
        bull_ = !is_na(prior) && !is_na(ema_value_) && bar.close > ema_value_ && ema_value_ > prior;
    }
    void on_source_bar(const Bar&) override {
        if (adapter_.fixture_coof_recalc_active()) return;
        if (position_side_ != PositionSide::FLAT && fill_bar < 0) {
            fill_bar = bar_index_;
            fill_time = open_trade_entry_time(0);
            fill_price = open_trade_entry_price(0);
            fill_id = open_trade_entry_id(0);
            fill_side = open_trade_direction(0);
            fill_position = signed_position_size();
        }
        if (position_side_ == PositionSide::FLAT && !sent_ && bull_) {
            strategy_entry("L", true);
            sent_ = true;
        }
    }
    // The tape driver's declaration for this run shape.
    void declare_origin() {
        set_syminfo_metadata("series_origin_ms", static_cast<double>(kFirstChartBar));
        set_syminfo_metadata("security_range_start_na_warmup", 0.0);
    }

    int fill_bar = -1;
    std::int64_t fill_time = 0;
    double fill_price = na<double>();
    std::string fill_id;
    std::string fill_side;
    double fill_position = 0.0;

private:
    std::string requested_tf_;
    ta::EMA ema_{3};
    double ema_value_ = na<double>();
    std::int64_t last_requested_open_ = -1;
    bool bull_ = false;
    bool sent_ = false;
};

// Minute m from the first chart bar carries 100 + m / 5; the day before, 999,
// unless the feed starts on the first chart bar.
std::vector<Bar> minute_feed(int chart_bars = kChartBars, bool day_before = true) {
    std::vector<Bar> bars;
    const std::int64_t end = kFirstChartBar + chart_bars * 15 * kMinute;
    const std::int64_t start = day_before ? kFirstChartBar - 1440 * kMinute : kFirstChartBar;
    for (std::int64_t t = start; t < end; t += kMinute) {
        const std::int64_t five_minute_bar = (t - kFirstChartBar) / (5 * kMinute);
        const double px = t < kFirstChartBar ? 999.0 : 100.0 + static_cast<double>(five_minute_bar);
        bars.push_back(Bar{px, px, px, px, 1.0, t});
    }
    return bars;
}

// Chart bar k aggregates its 15 minutes: open 100 + 3k, close 100 + 3k + 2.
std::vector<Bar> chart_feed(int chart_bars = kChartBars) {
    std::vector<Bar> bars;
    for (int k = 0; k < chart_bars; ++k) {
        const double open = 100.0 + 3.0 * k;
        bars.push_back(Bar{open, open + 2.0, open, open + 2.0, 15.0, kFirstChartBar + k * 15 * kMinute});
    }
    return bars;
}

// Runs one row; false (with a NOT COMPARED line) when the run itself fails.
// day_before false: the request feed starts on the first chart bar.
// declare false: the run declares no series origin.
bool run_row(FirstEntryHarness& h, const char* row, int chart_bars = kChartBars, bool day_before = true,
             bool declare = true) {
    const auto chart = chart_feed(chart_bars);
    const auto minutes = minute_feed(chart_bars, day_before);
    if (!day_before && minutes.front().timestamp != chart.front().timestamp) {
        std::printf("NOT COMPARED: %s: the request feed starts at %lld, the first chart bar at %lld\n", row,
                    static_cast<long long>(minutes.front().timestamp), static_cast<long long>(chart.front().timestamp));
        ++failures;
        return false;
    }
    const auto s = static_cast<pf_strategy_t>(&h);
    strategy_set_syminfo_timezone(s, "UTC");
    strategy_set_syminfo_session(s, "24x7");
    strategy_set_syminfo_type(s, "crypto");
    if (declare) h.declare_origin();
    if (!h.set_aux_security_feed(minutes.data(), static_cast<int>(minutes.size()), "1")) {
        std::printf("NOT COMPARED: %s: the 1-minute request feed was refused: %s\n", row, h.last_error().c_str());
        ++failures;
        return false;
    }
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    if (!h.last_error().empty()) {
        std::printf("NOT COMPARED: %s: engine error: %s\n", row, h.last_error().c_str());
        ++failures;
        return false;
    }
    return true;
}

void check_fill(const FirstEntryHarness& h, int want_bar, double want_price, const char* row) {
    if (h.fill_bar != want_bar || h.fill_price != want_price) {
        std::printf("FAIL: %s: first fill on chart bar %d at %.17g, want chart bar %d at %g\n", row, h.fill_bar,
                    h.fill_price, want_bar, want_price);
        ++failures;
    }
    CHECK(h.fill_time == kFirstChartBar + want_bar * 15 * kMinute, "the entry fills at the open of its chart bar");
    CHECK(h.fill_id == "L", "the fill is entry L");
    CHECK(h.fill_side == "long", "the fill is long");
    CHECK(h.fill_position == 1.0, "one unit is held after the fill");
}

void finer_request_entry_waits_for_ema_warmup() {
    FirstEntryHarness h("5");
    if (!run_row(h, "5-minute request")) return;
    check_fill(h, 2, 106.0, "5-minute request");
}

void chart_timeframe_request_entry_control() {
    FirstEntryHarness h("15");
    if (!run_row(h, "15-minute request")) return;
    check_fill(h, 4, 112.0, "15-minute request");
}

void chart_timeframe_request_from_origin_waits_for_ema_warmup() {
    const char* row = "15-minute request, feed from the first chart bar";
    FirstEntryHarness h("15");
    if (!run_row(h, row, kChartBars, false)) return;
    check_fill(h, 4, 112.0, row);
}

void coarser_request_from_origin_waits_for_ema_warmup() {
    const char* row = "60-minute request, feed from the first chart bar";
    FirstEntryHarness h("60");
    if (!run_row(h, row, kHourlyChartBars, false)) return;
    check_fill(h, 16, 148.0, row);
}

void undeclared_chart_timeframe_request_warms_up() {
    const char* row = "15-minute request, feed from the first chart bar, no declared origin";
    FirstEntryHarness h("15");
    if (!run_row(h, row, kChartBars, false, false)) return;
    // expectation corrected: chart bar 2 at 106 -> chart bar 4 at 112, because a requested
    // ta.ema warms up with no declared origin (measured on TradingView with owned scripts,
    // 2026-12-07) (#1380).
    check_fill(h, 4, 112.0, row);
}

}  // namespace

int main() {
    finer_request_entry_waits_for_ema_warmup();
    chart_timeframe_request_entry_control();
    chart_timeframe_request_from_origin_waits_for_ema_warmup();
    coarser_request_from_origin_waits_for_ema_warmup();
    undeclared_chart_timeframe_request_warms_up();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_finer_request_ema_series_origin passed.\n");
    return 0;
}
