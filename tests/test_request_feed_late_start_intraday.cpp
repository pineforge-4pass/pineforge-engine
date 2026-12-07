// test_request_feed_late_start_intraday -- on an intraday chart, a request
// feed that starts after the first chart bar does not hide the chart's
// earlier bars from a request of the chart's own timeframe.
//
// Target (one): the bars a request is evaluated on, for the chart bars that
// lie before the request feed's first bar.
//
// On a run with a request feed attached, the adapter feeds every request from
// that feed, chart bar by chart bar: each chart bar hands its requests the
// feed bars inside it. A chart bar that lies before the feed's first bar has
// none. For a request of the chart's own timeframe nothing is missing there:
// its input is the chart bar itself, which the run holds. On a daily chart
// the adapter already reads it (test_requested_ema_late_request_feed); row R1
// pins the same on an intraday chart. The other rows say where the rule ends.
//
// The scripts the rows stand for, on a 15-minute chart with a 5-minute
// request feed:
//   c = request.security(syminfo.tickerid, tf, close)
//   e = request.security(syminfo.tickerid, tf, ta.ema(close, 3))
// with tf = "15" (the chart's), "5" (finer) or "60" (coarser).
//
// Invented bars, 24x7, UTC, type crypto, 15-minute chart bars from Mon
// 2025-06-02 00:00. A chart bar the feed covers has its three 5-minute bars,
// which walk open -> high, high -> low, low -> close with a half, a quarter
// and a quarter of its volume, so they add up to the chart bar exactly.
//
// Flat tape: six chart bars, each at one price: 64, 96, 32, 80, 48, 112.
// Shaped tape: eight chart bars, two whole hours:
//        open  high  low  close  volume
//   1     100   130   95    110      10
//   2     110   115   70     90      20
//   3      90   105   85    100      30
//   4     100   120   92    118      40
//   5     118   125  112    120      50
//   6     120   140  116    135      60
//   7     135   138  101    104      70
//   8     104   109   99    106      80
// The first hour is bars 1 to 4: 100, 130, 70, 118, volume 100. The second
// is bars 5 to 8: 118, 140, 99, 106, volume 260.
//
// The row that states the rule:
//   R1  flat tape, request "15", the feed covers chart bars 4 to 6.
//       Expected: six requested bars, one per chart bar, each opening and
//       closing with its chart bar; (64+96+32)/3 seeds the third requested
//       bar and alpha = 0.5 thereafter: na, na, 64, 72, 60, 86.
// Other feed shapes and requested timeframes:
//   C4  R1 with a feed that covers all six chart bars: the same six requested
//       bars and the same EMA. No chart bar lies before the feed.
//   C5  R1 with request "5", finer than the chart: nine requested bars, the
//       nine feed bars, none before the feed's first bar. A chart bar is
//       never the input of a finer request.
//   C6  R1's chart with a feed that covers chart bars 1, 2, 4, 5 and 6 and
//       has no bar for chart bar 3. The chart supplies the third close, 32,
//       so the request has the same six bars and EMA values as R1.
//   C8  shaped chart, request "60", coarser than the chart, a 5-minute feed
//       that covers chart bars 5 to 8: two requested bars. The first hour is
//       built from chart bars 1 to 4, the second from the feed's bars. A
//       request coarser than the chart, with lookahead off, takes every chart
//       bar before the feed's first bar into its bucket, whatever the feed's
//       timeframe: the 60, 240 and D rows below show it on a 5-second feed,
//       the last rows on a 1-minute and a 1-second feed, each beside a full
//       feed of the same timeframe as its control. TradingView builds a
//       coarser request from its own history, which reaches back to the
//       chart's first bar; the feed's timeframe plays no part there.
//
// The rows whose expectation was corrected for #1380 are instances of the
// requested ta.ema warm-up measured on TradingView with owned scripts
// (2026-12-07): na until the length-th requested close, then their mean (see
// test_finer_request_ema_series_origin).

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;

#define CHECK(cond, row, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s: %s (line %d)\n", (row), (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

constexpr std::int64_t kSecond = 1'000;
constexpr std::int64_t kMinute = 60 * kSecond;
constexpr std::int64_t kFeedBar = 5 * kMinute;
constexpr std::int64_t kChartBar = 15 * kMinute;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;

// Unix ms of a UTC civil date at 00:00 (days_from_civil).
std::int64_t utc_day_ms(int y, int m, int d) {
    y -= (m <= 2);
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2) / 5
        + static_cast<unsigned>(d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097L + static_cast<long>(doe) - 719468L;
    return static_cast<std::int64_t>(days) * kDay;
}

bool same_value(double a, double b) {
    if (is_na(a) || is_na(b)) return is_na(a) && is_na(b);
    return a == b;
}

// One request, registered at run time as a generated strategy registers it.
// It keeps every completed requested bar once, with ta.ema(close, 3) on it.
class RequestHost : public pineforge::source::PineStrategyHost {
public:
    explicit RequestHost(const char* requested_tf, bool lookahead_on = false)
        : requested_tf_(requested_tf), lookahead_on_(lookahead_on) {}

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, requested_tf_, input_tf_, lookahead_on_, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!bars.empty() && bars.back().timestamp == bar.timestamp) return;
        bars.push_back(bar);
        emas.push_back(ema_.compute(bar.close));
    }
    void on_source_bar(const Bar&) override {}

    std::vector<Bar> bars;
    std::vector<double> emas;

private:
    std::string requested_tf_;
    bool lookahead_on_;
    ta::EMA ema_{3};
};

struct ChartRow {
    double open, high, low, close, volume;
};

std::int64_t first_bar_ms() { return utc_day_ms(2025, 6, 2); }

std::vector<Bar> chart_of(const std::vector<ChartRow>& rows) {
    std::vector<Bar> chart;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        chart.push_back(Bar{rows[i].open, rows[i].high, rows[i].low, rows[i].close,
                            rows[i].volume,
                            first_bar_ms() + static_cast<std::int64_t>(i) * kChartBar});
    }
    return chart;
}

std::vector<Bar> flat_chart() {
    std::vector<ChartRow> rows;
    for (const double px : {64.0, 96.0, 32.0, 80.0, 48.0, 112.0}) {
        rows.push_back(ChartRow{px, px, px, px, 4.0});
    }
    return chart_of(rows);
}

std::vector<Bar> shaped_chart() {
    return chart_of({
        {100.0, 130.0, 95.0, 110.0, 10.0},
        {110.0, 115.0, 70.0, 90.0, 20.0},
        {90.0, 105.0, 85.0, 100.0, 30.0},
        {100.0, 120.0, 92.0, 118.0, 40.0},
        {118.0, 125.0, 112.0, 120.0, 50.0},
        {120.0, 140.0, 116.0, 135.0, 60.0},
        {135.0, 138.0, 101.0, 104.0, 70.0},
        {104.0, 109.0, 99.0, 106.0, 80.0},
    });
}

// The three 5-minute bars of one chart bar: open -> high, high -> low,
// low -> close. Every volume is a multiple of one half, so sums are exact.
void add_feed_bars(std::vector<Bar>& feed, const Bar& c) {
    feed.push_back(Bar{c.open, c.high, c.open, c.high, c.volume / 2, c.timestamp});
    feed.push_back(Bar{c.high, c.high, c.low, c.low, c.volume / 4, c.timestamp + kFeedBar});
    feed.push_back(Bar{c.low, c.close, c.low, c.close, c.volume / 4,
                       c.timestamp + 2 * kFeedBar});
}

// The request feed over chart bars [from, to), 0-based.
std::vector<Bar> feed_over(const std::vector<Bar>& chart, std::size_t from, std::size_t to) {
    std::vector<Bar> feed;
    for (std::size_t i = from; i < to && i < chart.size(); ++i) add_feed_bars(feed, chart[i]);
    return feed;
}

void run_request(const char* row, RequestHost& h, const std::vector<Bar>& chart,
                 const std::vector<Bar>& feed, const char* feed_tf = "5") {
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), "UTC");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), "24x7");
    strategy_set_syminfo_type(static_cast<pf_strategy_t>(&h), "crypto");
    CHECK(strategy_set_aux_security_feed(
              static_cast<pf_strategy_t>(&h),
              reinterpret_cast<const pf_bar_t*>(feed.data()),
              static_cast<int>(feed.size()), feed_tf) == 0,
          row, "the request feed is attached");
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
          MagnifierDistribution::ENDPOINTS);
    CHECK(h.last_error().empty(), row, "the run succeeds");
    if (!h.last_error().empty()) std::printf("   engine error: %s\n", h.last_error().c_str());
    std::printf("row=%s requested_bars=%zu\n", row, h.bars.size());
}

long long minutes_in(std::int64_t ms) {
    return static_cast<long long>((ms - first_bar_ms()) / kMinute);
}

// Requested bars by open time and close, and ta.ema(close, 3) on them.
void expect_closes(const char* row, const RequestHost& h, const char* count_tag,
                   const std::vector<std::int64_t>& want_open,
                   const std::vector<double>& want_close,
                   const std::vector<double>& want_ema) {
    CHECK(h.bars.size() == want_open.size(), row, count_tag);
    for (std::size_t i = 0; i < want_open.size() && i < h.bars.size(); ++i) {
        if (h.bars[i].timestamp != want_open[i] || !same_value(h.bars[i].close, want_close[i])) {
            std::printf("FAIL: %s: requested bar %zu opens at minute %lld and closes at %g, "
                        "want minute %lld and %g\n",
                        row, i + 1, minutes_in(h.bars[i].timestamp), h.bars[i].close,
                        minutes_in(want_open[i]), want_close[i]);
            ++failures;
        }
        if (i < want_ema.size() && !same_value(h.emas[i], want_ema[i])) {
            std::printf("FAIL: %s: requested bar %zu: ta.ema(close, 3) reads %g, want %g\n",
                        row, i + 1, h.emas[i], want_ema[i]);
            ++failures;
        }
    }
}

void expect_number(const char* row, const char* bar, const char* field, double got,
                   double want) {
    if (same_value(got, want)) return;
    std::printf("FAIL: %s: %s: %s reads %g, want %g\n", row, bar, field, got, want);
    ++failures;
}

// One requested bar, price fields first: the open says which bar it began with.
void expect_bar(const char* row, const char* bar, const Bar& got, const Bar& want) {
    expect_number(row, bar, "open", got.open, want.open);
    expect_number(row, bar, "high", got.high, want.high);
    expect_number(row, bar, "low", got.low, want.low);
    expect_number(row, bar, "close", got.close, want.close);
    expect_number(row, bar, "volume", got.volume, want.volume);
    if (got.timestamp != want.timestamp) {
        std::printf("FAIL: %s: %s: opens at minute %lld, want minute %lld\n", row, bar,
                    minutes_in(got.timestamp), minutes_in(want.timestamp));
        ++failures;
    }
}

void finish(const char* row, int before) {
    std::printf("%s: %s\n", row, failures == before ? "ok" : "FAIL");
}

std::vector<std::int64_t> opens_of(const std::vector<Bar>& bars) {
    std::vector<std::int64_t> opens;
    for (const Bar& bar : bars) opens.push_back(bar.timestamp);
    return opens;
}

std::vector<double> closes_of(const std::vector<Bar>& bars) {
    std::vector<double> closes;
    for (const Bar& bar : bars) closes.push_back(bar.close);
    return closes;
}

// R1: the chart's own timeframe.
void row_chart_timeframe() {
    const char* row = "R1 chart timeframe";
    const int before = failures;
    const std::vector<Bar> chart = flat_chart();
    const std::vector<Bar> feed = feed_over(chart, 3, 6);
    CHECK(feed.front().timestamp == chart[3].timestamp, row,
          "the request feed starts with the fourth chart bar");
    RequestHost h("15");
    run_request(row, h, chart, feed);
    // expectation corrected: 64,80,56,68,58,85 -> na,na,64,72,60,86, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    expect_closes(row, h, "one requested bar per chart bar", opens_of(chart), closes_of(chart),
                  {na<double>(), na<double>(), 64.0, 72.0, 60.0, 86.0});
    finish(row, before);
}

// C4: no chart bar lies before the request feed.
void row_feed_covers_every_chart_bar() {
    const char* row = "C4 feed covers every chart bar";
    const int before = failures;
    const std::vector<Bar> chart = flat_chart();
    const std::vector<Bar> feed = feed_over(chart, 0, chart.size());
    RequestHost h("15");
    run_request(row, h, chart, feed);
    // expectation corrected: 64,80,56,68,58,85 -> na,na,64,72,60,86, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    expect_closes(row, h, "one requested bar per chart bar", opens_of(chart), closes_of(chart),
                  {na<double>(), na<double>(), 64.0, 72.0, 60.0, 86.0});
    finish(row, before);
}

// C5: a request finer than the chart reads the feed's bars and no other.
void row_finer_request() {
    const char* row = "C5 finer request";
    const int before = failures;
    const std::vector<Bar> chart = flat_chart();
    const std::vector<Bar> feed = feed_over(chart, 3, 6);
    RequestHost h("5");
    run_request(row, h, chart, feed);
    expect_closes(row, h, "one requested bar per request-feed bar", opens_of(feed),
                  closes_of(feed), {});
    for (const Bar& bar : h.bars) {
        CHECK(bar.timestamp >= feed.front().timestamp, row,
              "no requested bar opens before the request feed's first bar");
    }
    finish(row, before);
}

// C6: a chart bar without feed bars, after the feed has started.
void row_chart_bar_without_feed_bars() {
    const char* row = "C6 chart bar without feed bars";
    const int before = failures;
    const std::vector<Bar> chart = flat_chart();
    std::vector<Bar> feed = feed_over(chart, 0, 2);
    const std::vector<Bar> rest = feed_over(chart, 3, 6);
    for (const Bar& bar : rest) feed.push_back(bar);
    CHECK(feed.front().timestamp == chart.front().timestamp, row,
          "the request feed starts with the first chart bar");
    RequestHost h("15");
    run_request(row, h, chart, feed);
    // expectation corrected: 5 bars -> 6 bars, because the chart supplies the third close.
    // expectation corrected: 64,80,56,68,58,85 -> na,na,64,72,60,86, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    expect_closes(row, h, "one requested bar per chart bar", opens_of(chart), closes_of(chart),
                  {na<double>(), na<double>(), 64.0, 72.0, 60.0, 86.0});
    finish(row, before);
}

// C8: a request coarser than the chart, on a 5-minute feed that starts late.
void row_coarser_request() {
    const char* row = "C8 coarser request";
    const int before = failures;
    const std::vector<Bar> chart = shaped_chart();
    const std::vector<Bar> feed = feed_over(chart, 4, chart.size());
    CHECK(feed.front().timestamp == chart[4].timestamp, row,
          "the request feed starts with the fifth chart bar");
    RequestHost h("60");
    run_request(row, h, chart, feed);
    // expectation corrected: one requested bar (the second hour) -> two (the first hour from
    // chart bars 1 to 4, then the second hour), because a coarser request takes the chart bars
    // before a late feed into its bucket whatever the feed's timeframe.
    CHECK(h.bars.size() == 2, row, "two requested hour bars, the first from the chart bars");
    const Bar first_hour{100.0, 130.0, 70.0, 118.0, 100.0, first_bar_ms()};
    const Bar second_hour{118.0, 140.0, 99.0, 106.0, 260.0, first_bar_ms() + kHour};
    if (h.bars.size() == 2) {
        expect_bar(row, "the first hour bar", h.bars[0], first_hour);
        expect_bar(row, "the second hour bar", h.bars[1], second_hour);
    }
    finish(row, before);
}

// TradingView capture 2026-12-03: a coarser request starts with the bucket
// containing the first chart bar, even when the 5-second feed starts later.
struct CoarserTape {
    const char* tf;
    std::size_t width;  // 15-minute chart bars per requested bucket
    std::vector<Bar> chart;
    RequestHost full;

    CoarserTape(const char* requested_tf, std::size_t bucket_width)
        : tf(requested_tf), width(bucket_width), full(tf) {
        std::vector<ChartRow> rows;
        for (double open : {100.0, 120.0}) {
            rows.push_back({open, open + 12, open - 4, open + 4, 180});
            for (std::size_t i = 1; i + 1 < width; ++i)
                rows.push_back({open + 4, open + 6, open - 3, open + 4, 180});
            rows.push_back({open + 4, open + 8, open - 9, open + 8, 180});
        }
        chart = chart_of(rows);
    }
};

std::vector<Bar> five_second_feed(const std::vector<Bar>& chart, std::size_t from) {
    constexpr std::int64_t step = 5'000;
    constexpr auto count = kChartBar / step;
    std::vector<Bar> feed;
    feed.reserve((chart.size() - from) * count);
    for (std::size_t i = from; i < chart.size(); ++i) {
        Bar first = chart[i];
        first.volume /= count;
        feed.push_back(first);
        // The remaining bars stay at the close; all 180 volumes add to the chart volume.
        for (auto dt = step; dt < kChartBar; dt += step)
            feed.push_back({first.close, first.close, first.close, first.close,
                            first.volume, first.timestamp + dt});
    }
    return feed;
}

void expect_buckets(const char* row, const RequestHost& h, const std::vector<Bar>& want,
                    const std::vector<double>& want_ema) {
    CHECK(h.bars.size() == want.size(), row, "requested bucket count");
    if (h.bars.size() != want.size()) {
        std::printf("NOT COMPARED: %s: bucket values: got %zu bars, expected %zu\n",
                    row, h.bars.size(), want.size());
        return;
    }
    for (std::size_t i = 0; i < want.size(); ++i) {
        const char* bucket = i == 0 ? "first bucket" : "second bucket";
        if (h.bars[i].timestamp != want[i].timestamp) {
            std::printf("NOT COMPARED: %s: %s opens at minute %lld, expected %lld\n",
                        row, bucket, minutes_in(h.bars[i].timestamp), minutes_in(want[i].timestamp));
            ++failures;
            continue;
        }
        expect_bar(row, bucket, h.bars[i], want[i]);
        expect_number(row, bucket, "EMA(3)", h.emas[i], want_ema[i]);
    }
}

void run_coarser_full_feed(const char* row, RequestHost& full, const CoarserTape& tape) {
    run_request(row, full, tape.chart, five_second_feed(tape.chart, 0), "5S");
    const double volume = 180.0 * tape.width;
    const auto start = first_bar_ms();
    const auto span = static_cast<std::int64_t>(tape.width) * kChartBar;
    // expectation corrected: 108,118 -> na,na, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    expect_buckets(row, full, {{100, 112, 91, 108, volume, start},
                               {120, 132, 111, 128, volume, start + span}}, {na<double>(), na<double>()});
}

bool row_coarser_full_feed(const char* row, CoarserTape& tape) {
    const int before = failures;
    run_coarser_full_feed(row, tape.full, tape);
    finish(row, before);
    return failures == before;
}

void row_coarser_late_feed(const char* row, const CoarserTape& tape, std::size_t from) {
    const int before = failures;
    RequestHost late(tape.tf);
    run_request(row, late, tape.chart, five_second_feed(tape.chart, from), "5S");
    expect_buckets(row, late, tape.full.bars, tape.full.emas);
    finish(row, before);
}

void row_coarser_lookahead_on(const CoarserTape& hour) {
    const char* row = "60 lookahead_on starts at second hour";
    const int before = failures;
    RequestHost full(hour.tf, true);
    run_coarser_full_feed(row, full, hour);
    if (failures == before) {
        RequestHost late(hour.tf, true);
        run_request(row, late, hour.chart, five_second_feed(hour.chart, hour.width), "5S");
        // Only the control's second hour has feed input; one close cannot seed EMA(3).
        // expectation corrected: 128 -> na, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
        expect_buckets(row, late, {full.bars[1]}, {na<double>()});
    } else {
        std::printf("NOT COMPARED: %s: full-feed control failed (%d checks, expected 0)\n",
                    row, failures - before);
    }
    finish(row, before);
}

// The chart's bars as a request feed of another timeframe, `step` ms per bar,
// from chart bar `from` on. Each chart bar's first feed bar carries its open,
// high, low and close, and the rest stay at the close. Every volume is a
// multiple of one eighth, so a chart bar's feed bars add up to its volume
// exactly at any step.
std::vector<Bar> feed_at_step(const std::vector<Bar>& chart, std::size_t from,
                              std::int64_t step) {
    const std::int64_t count = kChartBar / step;
    constexpr double rest = 0.125;
    std::vector<Bar> feed;
    feed.reserve((chart.size() - from) * static_cast<std::size_t>(count));
    for (std::size_t i = from; i < chart.size(); ++i) {
        Bar first = chart[i];
        first.volume -= rest * static_cast<double>(count - 1);
        feed.push_back(first);
        for (auto dt = step; dt < kChartBar; dt += step)
            feed.push_back({first.close, first.close, first.close, first.close, rest,
                            first.timestamp + dt});
    }
    return feed;
}

// A coarser request on a feed of another timeframe, from chart bar `from` on.
// From the first chart bar (from = 0, the control) no chart bar lies before the
// feed. From a later one, the chart bars before the feed go into the requested
// bucket. Either way the requested buckets are those of the full 5-second feed.
void row_coarser_feed_at(const char* row, const char* tf, const std::vector<Bar>& chart,
                         const RequestHost& five_second, const char* feed_tf,
                         std::int64_t step, std::size_t from) {
    const int before = failures;
    RequestHost h(tf);
    run_request(row, h, chart, feed_at_step(chart, from, step), feed_tf);
    expect_buckets(row, h, five_second.bars, five_second.emas);
    finish(row, before);
}

}  // namespace

int main() {
    row_chart_timeframe();
    row_feed_covers_every_chart_bar();
    row_finer_request();
    row_chart_bar_without_feed_bars();
    row_coarser_request();
    CoarserTape hour("60", 4), four_hours("240", 16), day("D", 96);
    if (!row_coarser_full_feed("60 full feed", hour)
        || !row_coarser_full_feed("240 full feed", four_hours)
        || !row_coarser_full_feed("D full feed", day)) {
        std::printf("NOT COMPARED: late-feed rows require green full-feed controls\n");
        return 1;
    }
    row_coarser_late_feed("60 starts inside second hour", hour, 5);
    row_coarser_late_feed("60 starts at second hour", hour, 4);
    row_coarser_late_feed("240 starts inside second four hours", four_hours, 17);
    row_coarser_late_feed("240 starts at second four hours", four_hours, 16);
    row_coarser_late_feed("D starts inside second day", day, 97);
    row_coarser_late_feed("D starts at second day", day, 96);
    row_coarser_lookahead_on(hour);
    row_coarser_feed_at("60 full 1-minute feed", hour.tf, hour.chart, hour.full, "1",
                        kMinute, 0);
    row_coarser_feed_at("60 1-minute feed starts inside second hour", hour.tf, hour.chart,
                        hour.full, "1", kMinute, 5);
    row_coarser_feed_at("D full 1-minute feed", day.tf, day.chart, day.full, "1", kMinute, 0);
    row_coarser_feed_at("D 1-minute feed starts inside second day", day.tf, day.chart,
                        day.full, "1", kMinute, 97);
    row_coarser_feed_at("60 full 1-second feed", hour.tf, hour.chart, hour.full, "1S",
                        kSecond, 0);
    row_coarser_feed_at("60 1-second feed starts inside second hour", hour.tf, hour.chart,
                        hour.full, "1S", kSecond, 5);
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_request_feed_late_start_intraday passed.\n");
    return 0;
}
