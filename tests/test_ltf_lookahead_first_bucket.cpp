// Split-feed request.security, finer than the chart, under lookahead_on: the
// calling chart bar reads the value evaluated on its FIRST intrabar bucket and
// holds it for the bar.
//
// On a daily chart, ``request.security(syminfo.tickerid, "15",
// ta.rsi(close, 14)[1], lookahead = barmerge.lookahead_on)`` is served from a
// 1m finer feed. TradingView reads
//
//   * na on the range's first bar: rsi[1] on the day's first 15m bucket has no
//     bucket before it;
//   * on each later bar the 15m RSI of the PREVIOUS day's last bucket -- rsi[1]
//     evaluated on the day's first bucket -- with the 15m series seeded at the
//     range start.
//
// So a plain ``expr`` reads the calling bar's first bucket and ``expr[k]``
// the k-th bucket before it, at the requested cadence. One publication per
// calling bar, the LAST completion, would read right for ``expr[1]`` alone and
// one bucket late for ``expr``. Rule as implemented (calling_open_latches_first):
// every completed bucket is published, and the chart body runs right after the
// calling bar's first bucket -- the slice's remaining finer bars are held back
// and fed after the chart body (release_held_request_rows), so the TA state
// still sees every sub-bar in order before the next chart bar. The
// lookahead_off twin keeps reading the calling bar's LAST bucket at its close.
//
// The same reads pin ta.crossover / ta.crossunder on the first valid bar after
// na: the value's real crossover of 30 fires, and NOTHING else -- neither
// crossover(v, 0) nor crossunder(v, 100) fires where v turns from na to a
// number, nor do their chart-level twins. With a na previous value there is no
// edge.
//
// Data: tests/test_ltf_lookahead_first_bucket_data.hpp, the daily chart and its
// 1m feed from the range start on, so the requested series seeds as
// TradingView's does, and fixtures/ltf_lookahead_first_bucket/readings.hpp, the
// expected values: each previous day's last one as TradingView reads it, the
// others a 15m RSI(14) worked out from the same 1m bars.

#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>

#include "test_ltf_lookahead_first_bucket_data.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace pineforge;

#ifndef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
#error "the first-bucket latch test requires the auxiliary feed V1 probe"
#endif

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n  %s\n",        \
                         __FILE__, __LINE__, #cond, (msg));                   \
            std::abort();                                                     \
        }                                                                     \
    } while (0)

namespace {

bool within(double v, double expected, double tol) {
    return !std::isnan(v) && std::abs(v - expected) <= tol;
}

struct Publication {
    int64_t label = 0;
    double rsi = 0.0;
};

// Mirrors the generated form of the pin's site and its siblings:
//   sec 0: request.security(tickerid, "15", ta.rsi(close, 14)[1], lookahead_on)
//   sec 1: request.security(tickerid, "15", ta.rsi(close, 14),    lookahead_on)
//   sec 2: request.security(tickerid, "15", ta.rsi(close, 14)[2], lookahead_on)
//   sec 3: request.security(tickerid, "15", ta.rsi(close, 14),    lookahead_off)
// One RSI(14) per requested context, compute() on a new history slot and
// recompute() otherwise (security_series_slot_is_new). An offset site reads
// its exposed value from the published history BEFORE pushing the current
// evaluation (the codegen's ``_req = hist[k-1]; if (is_complete) hist.push``);
// a plain site exposes the current evaluation.
class FirstBucketProbe final : public pineforge::source::PineStrategyHost {
public:
    ta::RSI rsi[4]{ta::RSI(14), ta::RSI(14), ta::RSI(14), ta::RSI(14)};
    std::vector<double> hist[4];
    std::vector<Publication> published[4];
    double exposed[4] = {na<double>(), na<double>(), na<double>(), na<double>()};
    int dispatches[4] = {0, 0, 0, 0};

    struct ChartRead {
        int64_t chart_ts = 0;
        double v[4] = {0, 0, 0, 0};
        std::size_t published_count[4] = {0, 0, 0, 0};
        Publication last[4];
    };
    std::vector<ChartRead> reads;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "15", input_tf_, /*lookahead_on=*/true, false);
        register_security_eval(1, "15", input_tf_, /*lookahead_on=*/true, false);
        register_security_eval(2, "15", input_tf_, /*lookahead_on=*/true, false);
        register_security_eval(3, "15", input_tf_, /*lookahead_on=*/false, false);
    }

    void evaluate_security(int sec_id, const Bar& bar,
                           bool is_complete) override {
        const double v = security_series_slot_is_new(sec_id)
                             ? rsi[sec_id].compute(bar.close)
                             : rsi[sec_id].recompute(bar.close);
        ++dispatches[sec_id];
        auto& h = hist[sec_id];
        switch (sec_id) {
            case 0:
                exposed[0] = h.empty() ? na<double>() : h.back();
                break;
            case 2:
                exposed[2] = h.size() < 2 ? na<double>() : h[h.size() - 2];
                break;
            default:
                exposed[sec_id] = v;
                break;
        }
        if (!is_complete) return;
        h.push_back(v);
        published[sec_id].push_back({bar.timestamp, v});
    }

    void on_source_bar(const Bar& bar) override {
        ChartRead r;
        r.chart_ts = bar.timestamp;
        for (int s = 0; s < 4; ++s) {
            r.v[s] = exposed[s];
            r.published_count[s] = published[s].size();
            if (!published[s].empty()) r.last[s] = published[s].back();
        }
        reads.push_back(r);
    }
};

template <std::size_t N>
constexpr int count(const Bar (&)[N]) { return static_cast<int>(N); }

// A 24x7 UTC symbol: native daily bars as the chart, the 1m feed as the
// auxiliary slice.
void run_btc_daily(FirstBucketProbe& probe) {
    using namespace ltf_lookahead_first_bucket_data;
    probe.set_syminfo_timezone("UTC");
    probe.set_syminfo_session("24x7");
    probe.set_syminfo_type("crypto");
    CHECK(probe.set_aux_security_feed(kBtc1mApr, count(kBtc1mApr), "1"),
          "the 1m auxiliary feed installs");
    probe.run(kBtc1dApr, count(kBtc1dApr), "1D", "1D", false, 4,
              MagnifierDistribution::ENDPOINTS);
    CHECK(probe.last_error().empty(), probe.last_error().c_str());
}

// The expected values, one a day: previous_last (to kTape), first_bucket,
// second_last and last_bucket (to kRecon).
#include "fixtures/ltf_lookahead_first_bucket/readings.hpp"

constexpr int kBucketsPerDay = 96;   // 15m buckets in a 24x7 day
constexpr int kMinutesPerDay = 1440;
constexpr int64_t kDayMs = kMinutesPerDay * 60000LL;

// ---- the pin: rsi[1] reads the previous day's last bucket ------------------

void test_offset_one_reads_the_previous_days_last_bucket() {
    FirstBucketProbe probe;
    run_btc_daily(probe);
    CHECK(probe.reads.size() == 5, "five daily bars dispatched");

    // Each the previous day's last 15m bucket, na on the first bar.
    using namespace ltf_lookahead_first_bucket_data;
    for (int d = 0; d < 5; ++d) {
        const auto& r = probe.reads[static_cast<std::size_t>(d)];
        CHECK(r.chart_ts == kBtc1dApr[0].timestamp + d * kDayMs && r.chart_ts % kDayMs == 0, "daily bars are stamped 00:00Z");
        if (d == 0) {
            CHECK(std::isnan(r.v[0]), "rsi[1] is na on the range's first bar (TV: na)");
        } else {
            CHECK(within(r.v[0], previous_last[d], kTape), "rsi[1] = TradingView's value (the previous day's last bucket)");
        }
    }
    // And that value IS the previous day's last bucket, read through the
    // published history at the day's FIRST bucket: at each chart body the
    // lookahead_on evaluators have published exactly the previous days'
    // 96 buckets plus this day's first one.
    for (int d = 0; d < 5; ++d) {
        const auto& r = probe.reads[static_cast<std::size_t>(d)];
        const std::size_t expect = static_cast<std::size_t>(d) * kBucketsPerDay + 1;
        CHECK(r.published_count[0] == expect, "lookahead_on: the body runs after the day's first bucket, every earlier bucket published");
        CHECK(r.published_count[1] == expect, "lookahead_on (plain): same publication count");
        CHECK(r.published_count[2] == expect, "lookahead_on ([2]): same publication count");
        CHECK(r.last[0].label == r.chart_ts, "the latest lookahead_on publication is the day's 00:00 bucket");
        if (d > 0) {
            const auto& h = probe.published[0];
            const Publication& prev_last = h[expect - 2];   // the bucket before the day's first
            CHECK(prev_last.label == r.chart_ts - 15 * 60000, "rsi[1]'s bucket is the previous day's 23:45 bucket");
            CHECK(within(prev_last.rsi, r.v[0], 1e-12), "rsi[1] IS that bucket's RSI");
        }
    }
}

// ---- the plain and [2] shapes: the first bucket, and the one before rsi[1] --

void test_plain_reads_the_first_bucket_and_offset_two_the_bucket_before() {
    FirstBucketProbe probe;
    run_btc_daily(probe);
    // The day's FIRST bucket (00:00-00:14) and the previous day's
    // second-to-last (23:30).
    for (int d = 0; d < 5; ++d) {
        const auto& r = probe.reads[static_cast<std::size_t>(d)];
        if (d == 0) {
            CHECK(std::isnan(r.v[1]), "plain rsi: na on the first bar (one bucket, RSI(14) unseeded)");
            CHECK(std::isnan(r.v[2]), "rsi[2]: na on the first bar");
            continue;
        }
        CHECK(within(r.v[1], first_bucket[d], kRecon), "plain rsi = the day's FIRST 15m bucket's RSI (TV's first intrabar), not the last");
        CHECK(within(r.v[1], r.last[1].rsi, 1e-12), "plain rsi IS the latest publication, the 00:00 bucket");
        CHECK(within(r.v[2], second_last[d], kRecon), "rsi[2] = the previous day's second-to-last bucket (23:30)");
    }
    // Every bucket is published once, in order, for every lookahead_on site
    // -- the requested cadence, not one per calling bar.
    for (int s = 0; s < 3; ++s) {
        CHECK(probe.published[s].size() == 5 * kBucketsPerDay, "480 = every 15m bucket of the five days, each once");
        for (std::size_t i = 1; i < probe.published[s].size(); ++i) {
            CHECK(probe.published[s][i].label == probe.published[s][i - 1].label + 15 * 60000,
                  "published 15m buckets are consecutive (no skip, no re-publication)");
        }
        // lookahead_on evaluates on every sub-bar (partial peeks) -- the
        // deferred remainder of each slice included -- so the TA state saw
        // every minute exactly once.
        CHECK(probe.dispatches[s] == 5 * kMinutesPerDay, "one dispatch per 1m sub-bar (partial peeks + completions)");
    }
}

// ---- the lookahead_off twin is untouched: the calling bar's LAST bucket -----

void test_lookahead_off_twin_still_reads_the_last_bucket() {
    FirstBucketProbe probe;
    run_btc_daily(probe);
    // Each day's last bucket (23:45): the next day's rsi[1].
    for (int d = 0; d < 5; ++d) {
        const auto& r = probe.reads[static_cast<std::size_t>(d)];
        CHECK(within(r.v[3], last_bucket[d], kRecon), "lookahead_off plain rsi = the day's LAST 15m bucket at the close");
        CHECK(r.published_count[3] == static_cast<std::size_t>(d + 1) * kBucketsPerDay,
              "lookahead_off: the whole slice is published before the body");
        CHECK(r.last[3].label == r.chart_ts + 23 * 3600000 + 45 * 60000, "its latest publication is the 23:45 bucket");
        // The lookahead_on rsi[1] of the NEXT day is this very value.
        if (d + 1 < 5) {
            CHECK(within(probe.reads[static_cast<std::size_t>(d + 1)].v[0], r.v[3], 1e-12),
                  "next day's lookahead_on rsi[1] == this day's lookahead_off last bucket");
        }
    }
    CHECK(probe.dispatches[3] == 5 * kBucketsPerDay, "lookahead_off dispatches on completions only");
}

// ---- the cross pin: no first-valid edge --------------------------------------

void test_crossover_has_no_first_valid_edge() {
    FirstBucketProbe probe;
    run_btc_daily(probe);
    // crossover(v, 30) fires only where TradingView's value rises from below 30
    // to above it; crossover(v, 0) and crossunder(v, 100) never fire -- the step
    // from na to the first value is no edge.
    ta::Crossover over30, over0;
    ta::Crossunder under100;
    int crosses = 0;
    for (int d = 0; d < 5; ++d) {
        const double v = probe.reads[static_cast<std::size_t>(d)].v[0];
        const bool cross = d > 1 && previous_last[d - 1] < 30.0 && previous_last[d] > 30.0;
        crosses += cross;
        CHECK(over30.compute(v, 30.0) == cross, "crossover(rsi[1], 30): the real cross only");
        CHECK(!over0.compute(v, 0.0), "crossover(rsi[1], 0) never fires: the first valid bar after na is no edge (TV)");
        CHECK(!under100.compute(v, 100.0), "crossunder(rsi[1], 100) never fires either");
    }
    CHECK(crosses == 1, "one real cross of 30");
    // The chart-level twins: x = bar_index < 2 ? na : close, y = -x.
    ta::Crossover over_x;
    ta::Crossunder under_y;
    using namespace ltf_lookahead_first_bucket_data;
    for (int d = 0; d < 5; ++d) {
        const double x = d < 2 ? na<double>() : kBtc1dApr[d].close;
        const double y = d < 2 ? na<double>() : -kBtc1dApr[d].close;
        CHECK(!over_x.compute(x, 0.0), "crossover(x, 0) never fires on the first valid bar (TV, chart series)");
        CHECK(!under_y.compute(y, 0.0), "crossunder(y, 0) never fires on the first valid bar (TV, chart series)");
    }
}

}  // namespace

int main() {
    test_offset_one_reads_the_previous_days_last_bucket();
    test_plain_reads_the_first_bucket_and_offset_two_the_bucket_before();
    test_lookahead_off_twin_still_reads_the_last_bucket();
    test_crossover_has_no_first_valid_edge();
    std::printf("test_ltf_lookahead_first_bucket: OK\n");
    return 0;
}
