// Tests for #1142: historical request.security(..., "240", close,
// lookahead = barmerge.lookahead_on) on a 60m chart reads the 240m bucket's
// final close on every historical 60m bar in that bucket, also in the warmup
// of a live run, with gaps on, and on a chart cut from finer bars. A live bar
// reads the value so far, and lookahead_off keeps its own rule.
//
// Site registration mirrors generated code's plain 6-argument form inside
// configure_security_evaluators() (see tests/test_issue694_security_site_projection.cpp:127-138,
// tests/test_ltf_lookahead_calling_open_tapes.cpp:303-309,
// tests/test_security_chart_publication.cpp:106-123, and
// include/pineforge/source/pine_strategy_host.hpp:966-973).

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t kStartMs = 1'704'067'200'000LL;  // 2024-01-01T00:00:00Z
constexpr std::int64_t kQuarterMs = 900'000LL;
constexpr std::int64_t kHourMs = 3'600'000LL;
constexpr int kBuckets = 3;
constexpr int kChildrenPerBucket = 4;  // four 60m bars per 240m bucket

int failures = 0;

bool same(double lhs, double rhs) {
    if (is_na(lhs) && is_na(rhs)) return true;
    if (is_na(lhs) || is_na(rhs)) return false;
    return lhs == rhs;
}

// Three complete 240-minute buckets (00:00..03:00, 04:00..07:00, 08:00..11:00 UTC)
// on a 60-minute chart. Every 60m bar has a distinct close and each 240m bucket
// finishes on a distinct final close: 104.0, 204.0, 304.0.
std::vector<Bar> make_hourly_feed() {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(kBuckets * kChildrenPerBucket));
    for (int bucket = 0; bucket < kBuckets; ++bucket) {
        for (int child = 0; child < kChildrenPerBucket; ++child) {
            const int bar_index = bucket * kChildrenPerBucket + child;
            const double close = static_cast<double>((bucket + 1) * 100 + (child + 1));
            const std::int64_t timestamp =
                kStartMs + static_cast<std::int64_t>(bar_index) * kHourMs;
            bars.push_back(Bar{close - 0.5, close + 1.0, close - 1.0, close, 10.0, timestamp});
        }
    }
    return bars;
}

std::vector<Bar> make_quarter_hour_feed(int count) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const double close = static_cast<double>((i + 1) * 10);
        const std::int64_t timestamp =
            kStartMs + static_cast<std::int64_t>(i) * kQuarterMs;
        bars.push_back(Bar{close - 0.5, close + 1.0, close - 1.0, close, 10.0, timestamp});
    }
    return bars;
}

double expected_bucket_final_close(std::size_t bar_index) {
    const std::size_t bucket = bar_index / static_cast<std::size_t>(kChildrenPerBucket);
    return static_cast<double>((bucket + 1) * 100 + static_cast<std::size_t>(kChildrenPerBucket));
}

struct Dispatch {
    Bar bar;
    bool complete;
};

class Lookahead240Host final : public pineforge::source::PineStrategyHost {
public:
    struct ChartClock {
        std::int64_t stamp, open, close;
        bool changed;
    };
    bool read_times = false;
    std::vector<ChartClock> clock_reads;

    explicit Lookahead240Host(bool lookahead_on = true, bool gaps_on = false,
                              std::string foreign_symbol = {},
                              std::string requested_tf = "240")
        : lookahead_on_(lookahead_on),
          gaps_on_(gaps_on),
          foreign_symbol_(std::move(foreign_symbol)),
          requested_tf_(std::move(requested_tf)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }

    // Plain generated form for:
    //   request.security(syminfo.tickerid, requested_tf_, close, lookahead = ...)
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        series_seen = false;
        if (!foreign_symbol_.empty()) {
            register_security_eval(0, foreign_symbol_, requested_tf_, input_tf_,
                                   lookahead_on_, gaps_on_, false);
        } else {
            register_security_eval(0, requested_tf_, input_tf_, lookahead_on_, gaps_on_, false);
        }
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0) {
            ++unexpected_sec_id_count;
            return;
        }
        dispatches.push_back(Dispatch{bar, is_complete});
        visible_value_ = read_times ? static_cast<double>(bar.timestamp) : bar.close;
    }

    void clear_security(int sec_id) override {
        if (sec_id != 0) {
            ++unexpected_sec_id_count;
            return;
        }
        visible_value_ = na<double>();
    }

    void on_source_bar(const Bar& bar) override {
        chart_reads.push_back(visible_value_);
        if (read_times) {
            const auto& tz = syminfo_.timezone;
            const auto& session = syminfo_.session;
            clock_reads.push_back({bar.timestamp,
                pine_time(bar.timestamp, requested_tf_, "", "", script_tf_, tz, session),
                pine_time_close(bar.timestamp, requested_tf_, "", "", script_tf_, tz, session),
                tf_change(prev_bar_timestamp_, bar.timestamp, requested_tf_, tz, session)});
        }
        if (native_series_bar(0).has_value()) series_seen = true;
    }

    bool kernel_routed() const {
        const auto view = native_state();
        return view.spec != nullptr && !view.spec->subscriptions.empty();
    }

    std::vector<Dispatch> dispatches;
    std::vector<double> chart_reads;
    int unexpected_sec_id_count = 0;
    bool series_seen = false;

private:
    bool lookahead_on_;
    bool gaps_on_;
    std::string foreign_symbol_;
    std::string requested_tf_;
    double visible_value_ = na<double>();
};

void test_fx_240_chart_grid_and_delivery() {
    enum Delivery { na, last, never };
    struct Bucket {
        std::int64_t first, last_bar, open, close;
        int change_on_first;
        Delivery delivery;
        bool seam;  // the first timeframe.change was not compared on this recording
    };
    // measured on TradingView with owned scripts (2026-12-05)
    static constexpr Bucket buckets[] = {
        {1741305600000LL, 1741311900000LL, 1741298400000LL, 1741312800000LL, 0, na, false},  // 2025-03-07T00:00Z .. 2025-03-07T01:45Z (8 bars) time 2025-03-06T22:00Z close 2025-03-07T02:00Z
        {1741312800000LL, 1741326300000LL, 1741312800000LL, 1741327200000LL, 1, last, false},  // 2025-03-07T02:00Z .. 2025-03-07T05:45Z (16 bars) time 2025-03-07T02:00Z close 2025-03-07T06:00Z
        {1741327200000LL, 1741340700000LL, 1741327200000LL, 1741341600000LL, 1, last, false},  // 2025-03-07T06:00Z .. 2025-03-07T09:45Z (16 bars) time 2025-03-07T06:00Z close 2025-03-07T10:00Z
        {1741341600000LL, 1741355100000LL, 1741341600000LL, 1741356000000LL, 1, last, false},  // 2025-03-07T10:00Z .. 2025-03-07T13:45Z (16 bars) time 2025-03-07T10:00Z close 2025-03-07T14:00Z
        {1741356000000LL, 1741369500000LL, 1741356000000LL, 1741370400000LL, 1, last, false},  // 2025-03-07T14:00Z .. 2025-03-07T17:45Z (16 bars) time 2025-03-07T14:00Z close 2025-03-07T18:00Z
        {1741370400000LL, 1741383900000LL, 1741370400000LL, 1741384800000LL, 1, last, false},  // 2025-03-07T18:00Z .. 2025-03-07T21:45Z (16 bars) time 2025-03-07T18:00Z close 2025-03-07T22:00Z
        {1741554000000LL, 1741567500000LL, 1741554000000LL, 1741568400000LL, 1, last, false},  // 2025-03-09T21:00Z .. 2025-03-10T00:45Z (16 bars) time 2025-03-09T21:00Z close 2025-03-10T01:00Z
        {1741568400000LL, 1741581900000LL, 1741568400000LL, 1741582800000LL, 1, last, false},  // 2025-03-10T01:00Z .. 2025-03-10T04:45Z (16 bars) time 2025-03-10T01:00Z close 2025-03-10T05:00Z
        {1741582800000LL, 1741596300000LL, 1741582800000LL, 1741597200000LL, 1, last, false},  // 2025-03-10T05:00Z .. 2025-03-10T08:45Z (16 bars) time 2025-03-10T05:00Z close 2025-03-10T09:00Z
        {1741597200000LL, 1741610700000LL, 1741597200000LL, 1741611600000LL, 1, last, false},  // 2025-03-10T09:00Z .. 2025-03-10T12:45Z (16 bars) time 2025-03-10T09:00Z close 2025-03-10T13:00Z
        {1741611600000LL, 1741625100000LL, 1741611600000LL, 1741626000000LL, 1, last, false},  // 2025-03-10T13:00Z .. 2025-03-10T16:45Z (16 bars) time 2025-03-10T13:00Z close 2025-03-10T17:00Z
        {1741626000000LL, 1741639500000LL, 1741626000000LL, 1741640400000LL, 1, last, false},  // 2025-03-10T17:00Z .. 2025-03-10T20:45Z (16 bars) time 2025-03-10T17:00Z close 2025-03-10T21:00Z
        {1741640400000LL, 1741650300000LL, 1741640400000LL, 1741654800000LL, 1, never, false},  // 2025-03-10T21:00Z .. 2025-03-10T23:45Z (12 bars) time 2025-03-10T21:00Z close 2025-03-11T01:00Z
        {1761868800000LL, 1761871500000LL, 1761858000000LL, 1761872400000LL, 0, last, true},  // 2025-10-31T00:00Z .. 2025-10-31T00:45Z (4 bars) time 2025-10-30T21:00Z close 2025-10-31T01:00Z
        {1761872400000LL, 1761885900000LL, 1761872400000LL, 1761886800000LL, 1, last, false},  // 2025-10-31T01:00Z .. 2025-10-31T04:45Z (16 bars) time 2025-10-31T01:00Z close 2025-10-31T05:00Z
        {1761886800000LL, 1761900300000LL, 1761886800000LL, 1761901200000LL, 1, last, false},  // 2025-10-31T05:00Z .. 2025-10-31T08:45Z (16 bars) time 2025-10-31T05:00Z close 2025-10-31T09:00Z
        {1761901200000LL, 1761914700000LL, 1761901200000LL, 1761915600000LL, 1, last, false},  // 2025-10-31T09:00Z .. 2025-10-31T12:45Z (16 bars) time 2025-10-31T09:00Z close 2025-10-31T13:00Z
        {1761915600000LL, 1761929100000LL, 1761915600000LL, 1761930000000LL, 1, last, false},  // 2025-10-31T13:00Z .. 2025-10-31T16:45Z (16 bars) time 2025-10-31T13:00Z close 2025-10-31T17:00Z
        {1761930000000LL, 1761943500000LL, 1761930000000LL, 1761944400000LL, 1, last, false},  // 2025-10-31T17:00Z .. 2025-10-31T20:45Z (16 bars) time 2025-10-31T17:00Z close 2025-10-31T21:00Z
        {1762120800000LL, 1762134300000LL, 1762120800000LL, 1762135200000LL, 1, last, false},  // 2025-11-02T22:00Z .. 2025-11-03T01:45Z (16 bars) time 2025-11-02T22:00Z close 2025-11-03T02:00Z
        {1762135200000LL, 1762148700000LL, 1762135200000LL, 1762149600000LL, 1, last, false},  // 2025-11-03T02:00Z .. 2025-11-03T05:45Z (16 bars) time 2025-11-03T02:00Z close 2025-11-03T06:00Z
        {1762149600000LL, 1762163100000LL, 1762149600000LL, 1762164000000LL, 1, last, false},  // 2025-11-03T06:00Z .. 2025-11-03T09:45Z (16 bars) time 2025-11-03T06:00Z close 2025-11-03T10:00Z
        {1762164000000LL, 1762177500000LL, 1762164000000LL, 1762178400000LL, 1, last, false},  // 2025-11-03T10:00Z .. 2025-11-03T13:45Z (16 bars) time 2025-11-03T10:00Z close 2025-11-03T14:00Z
        {1762178400000LL, 1762191900000LL, 1762178400000LL, 1762192800000LL, 1, last, false},  // 2025-11-03T14:00Z .. 2025-11-03T17:45Z (16 bars) time 2025-11-03T14:00Z close 2025-11-03T18:00Z
        {1762192800000LL, 1762206300000LL, 1762192800000LL, 1762207200000LL, 1, last, false},  // 2025-11-03T18:00Z .. 2025-11-03T21:45Z (16 bars) time 2025-11-03T18:00Z close 2025-11-03T22:00Z
        {1762207200000LL, 1762213500000LL, 1762207200000LL, 1762221600000LL, 1, never, false},  // 2025-11-03T22:00Z .. 2025-11-03T23:45Z (8 bars) time 2025-11-03T22:00Z close 2025-11-04T02:00Z
    };

    static constexpr const char* fields[] = {"time", "time_close", "timeframe.change", "request.security"};
    int counts[4] = {};
    const auto compare = [&](int field, std::int64_t stamp, std::int64_t got,
                             std::int64_t want, bool equal = true) {
        ++counts[field];
        if ((got == want) == equal) return;
        std::printf("FAIL %s at %lld: expected %s %lld, got %lld\n", fields[field],
                    static_cast<long long>(stamp), equal ? "==" : "!=",
                    static_cast<long long>(want), static_cast<long long>(got));
        ++failures;
    };
    int seam_bars = 0;
    // TradingView's computation began long before either recorded window. A run may
    // first replay input from warm_from (the open of the interval its window starts
    // in) up to its first recorded bar; that warm-up is not compared.
    const auto run = [&](const Bucket* first, const Bucket* end, std::int64_t warm_from) {
        std::vector<Bar> bars;
        for (auto t = warm_from; t < first->first; t += kQuarterMs)
            bars.push_back({1, 1, 1, 1, 1, t});
        const std::size_t warm = bars.size();
        for (auto p = first; p != end; ++p) {
            for (auto t = p->first; t <= p->last_bar; t += kQuarterMs)
                bars.push_back({1, 1, 1, 1, 1, t});
        }
        Lookahead240Host host(false, false);
        host.set_syminfo_type("forex");
        host.set_syminfo_timezone("America/New_York");
        host.set_syminfo_session("1700-1700");
        host.read_times = true;
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        if (!host.last_error().empty() || host.unexpected_sec_id_count != 0 ||
            host.clock_reads.size() != bars.size() || host.chart_reads.size() != bars.size()) {
            std::printf("FAIL FX chart: NOT COMPARED: expected %zu clock and request reads, got "
                        "%zu and %zu; expected 0 unexpected ids, got %d; %s\n",
                        bars.size(), host.clock_reads.size(), host.chart_reads.size(),
                        host.unexpected_sec_id_count, host.last_error().c_str());
            ++failures;
            return false;
        }
        std::size_t i = warm;
        const auto missing = pineforge::na<std::int64_t>();
        auto held = missing;
        bool held_known = false;
        for (auto p = first; p != end; ++p) {
            const auto& row = *p;
            if (i != 0 && bars[i - 1].timestamp + kQuarterMs != row.first) held_known = false;
            for (auto t = row.first; t <= row.last_bar; t += kQuarterMs, ++i) {
                const auto& clock = host.clock_reads[i];
                if (clock.stamp != t) {
                    std::printf("FAIL FX chart: NOT COMPARED: expected timestamp %lld, got %lld\n",
                                static_cast<long long>(t), static_cast<long long>(clock.stamp));
                    ++failures;
                    return false;
                }
                compare(0, t, clock.open, row.open);
                compare(1, t, clock.close, row.close);
                if (t == row.first && row.seam) {
                    std::printf("skipped: test seam: timeframe.change at %lld\n", static_cast<long long>(t));
                    ++seam_bars;
                } else {
                    compare(2, t, clock.changed, t == row.first && row.change_on_first);
                }
                const auto request = is_na(host.chart_reads[i]) ? missing
                    : static_cast<std::int64_t>(host.chart_reads[i]);
                if (row.delivery == na || (row.delivery == last && t == row.last_bar)) {
                    held = row.delivery == na ? missing : row.open;
                    held_known = true;
                }
                if (held_known) compare(3, t, request, held);
                else compare(3, t, request, row.open, false);
            }
        }
        return true;
    };
    const auto october = buckets + 13;
    if (!run(buckets, october, buckets[0].first) ||
        !run(october, buckets + sizeof(buckets) / sizeof(*buckets), october->open)) return;
    for (int field = 0; field < 4; ++field) {
        const int want = field == 2 ? 384 - seam_bars : 384;
        if (seam_bars != 1 || counts[field] != want) {
            std::printf("FAIL %s: NOT COMPARED: expected %d bars and 1 seam bar, got %d and %d\n",
                        fields[field], want, counts[field], seam_bars);
            ++failures;
        }
    }
}

void prime_crypto_utc(Lookahead240Host& host) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_type("crypto");
}

void test_default_reads_final() {
    const char* case_name = "default_reads_final";
    Lookahead240Host host;
    const auto bars = make_hourly_feed();
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");

    int case_failures = 0;
    if (!host.last_error().empty()) {
        std::printf("FAIL: %s run error: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.unexpected_sec_id_count != 0) {
        std::printf("FAIL: %s unexpected sec_id dispatches=%d (line %d)\n",
                    case_name, host.unexpected_sec_id_count, __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.size() != bars.size()) {
        std::printf("FAIL: %s chart bar count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.chart_reads.size() && i < bars.size(); ++i) {
        const double expected = expected_bucket_final_close(i);
        const double observed = host.chart_reads[i];
        if (!same(observed, expected)) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected, observed, __LINE__);
            ++case_failures;
        }
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

// The warmup of a live run is history: its bars read a bucket as a run over
// history on the same bars does. No bar behind the warmup is known, so the
// bucket in progress at its end reads the warmup's own bars alone.
// expectation corrected: 4 dispatches 101,102,103,104 and the same four chart
// reads -> 1 dispatch 104 and 104,104,104,104, because our page
// docs/order-machine.md says of historical requests on a higher timeframe:
// "Lookahead on gives its final value throughout." The two bars behind them are new.
void test_stream_warmup_reads_as_history() {
    const char* case_name = "stream_warmup_reads_as_history";
    Lookahead240Host host;
    const auto bars = make_hourly_feed();
    int case_failures = 0;

    if (!host.stream_begin(bars.data(), 6, "60", "60")) {
        std::printf("FAIL: %s stream_begin failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.dispatches.size() != 2) {
        std::printf("FAIL: %s warmup dispatch count expected=2 observed=%zu (line %d)\n",
                    case_name, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    // The whole first bucket, then the first two bars (201, 202) of the second.
    const double dispatch_expected[] = {104.0, 202.0};
    for (std::size_t i = 0; i < host.dispatches.size() && i < 2; ++i) {
        if (!same(host.dispatches[i].bar.close, dispatch_expected[i])) {
            std::printf("FAIL: %s warmup dispatch %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, dispatch_expected[i], host.dispatches[i].bar.close, __LINE__);
            ++case_failures;
        }
        if (host.dispatches[i].complete != (i == 0)) {
            std::printf("FAIL: %s warmup dispatch %zu complete expected=%d observed=%d (line %d)\n",
                        case_name, i, i == 0 ? 1 : 0, host.dispatches[i].complete ? 1 : 0, __LINE__);
            ++case_failures;
        }
    }
    if (host.chart_reads.size() != 6) {
        std::printf("FAIL: %s warmup chart_reads expected=6 observed=%zu (line %d)\n",
                    case_name, host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    const double warmup_expected[] = {104.0, 104.0, 104.0, 104.0, 202.0, 202.0};
    for (std::size_t i = 0; i < host.chart_reads.size() && i < 6; ++i) {
        if (!same(host.chart_reads[i], warmup_expected[i])) {
            std::printf("FAIL: %s warmup chart bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, warmup_expected[i], host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    if (!host.stream_end()) {
        std::printf("FAIL: %s stream_end failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.unexpected_sec_id_count != 0) {
        std::printf("FAIL: %s unexpected sec_id dispatches=%d (line %d)\n",
                    case_name, host.unexpected_sec_id_count, __LINE__);
        ++case_failures;
    }
    failures += case_failures;
    std::printf("ROW %s %s (dispatches=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.dispatches.size(), case_failures);
}

// A live bar reads its bucket's value so far, never one that lies ahead.
// expectation corrected: 5 and 6 dispatches -> 2 and 3, because the warmup's four
// bars take one dispatch for their whole bucket (test_stream_warmup_reads_as_history).
void test_option_default_stream_realtime_no_future_leak() {
    const char* case_name = "option_default_stream_realtime_no_future_leak";
    Lookahead240Host host;
    const auto bars = make_hourly_feed();
    int case_failures = 0;

    if (!host.stream_begin(bars.data(), 4, "60", "60")) {
        std::printf("FAIL: %s stream_begin failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }

    if (!host.stream_push_tick(TradeTick{bars[4].timestamp, 1, 201.0, 10.0})) {
        std::printf("FAIL: %s first realtime tick failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (!host.stream_advance_time(bars[5].timestamp)) {
        std::printf("FAIL: %s first realtime bar advance failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.dispatches.size() != 2
        || !same(host.dispatches.back().bar.close, 201.0)
        || host.dispatches.back().complete) {
        std::printf("FAIL: %s first realtime dispatch mismatch count=%zu (line %d)\n",
                    case_name, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.empty() || !same(host.chart_reads.back(), 201.0)) {
        std::printf("FAIL: %s first realtime chart read mismatch (line %d)\n",
                    case_name, __LINE__);
        ++case_failures;
    }

    if (!host.stream_push_tick(TradeTick{bars[5].timestamp, 2, 202.0, 10.0})) {
        std::printf("FAIL: %s second realtime tick failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (!host.stream_advance_time(bars[6].timestamp)) {
        std::printf("FAIL: %s second realtime bar advance failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.dispatches.size() != 3
        || !same(host.dispatches.back().bar.close, 202.0)
        || host.dispatches.back().complete) {
        std::printf("FAIL: %s second realtime dispatch mismatch count=%zu (line %d)\n",
                    case_name, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.empty() || !same(host.chart_reads.back(), 202.0)) {
        std::printf("FAIL: %s second realtime chart read mismatch (line %d)\n",
                    case_name, __LINE__);
        ++case_failures;
    }

    if (!host.stream_end()) {
        std::printf("FAIL: %s stream_end failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.unexpected_sec_id_count != 0) {
        std::printf("FAIL: %s unexpected sec_id dispatches=%d (line %d)\n",
                    case_name, host.unexpected_sec_id_count, __LINE__);
        ++case_failures;
    }
    failures += case_failures;
    std::printf("ROW %s %s (dispatches=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.dispatches.size(), case_failures);
}

// Control: lookahead_off reads the previous 240m bucket's close on children
// 1-3 (na before the first bucket completes) and this bucket's close on
// child 4, matching TradingView and unchanged by the lookahead_on default.
void test_lookahead_off_unchanged() {
    const char* case_name = "lookahead_off_unchanged";
    Lookahead240Host host(/*lookahead_on=*/false, /*gaps_on=*/false);
    const auto bars = make_hourly_feed();
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");

    const double expected_chart[] = {
        na<double>(), na<double>(), na<double>(), 104.0,
        104.0,        104.0,        104.0,        204.0,
        204.0,        204.0,        204.0,        304.0,
    };
    const double expected_dispatches[] = {104.0, 204.0, 304.0};

    int case_failures = 0;
    if (!host.last_error().empty()) {
        std::printf("FAIL: %s run error: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.unexpected_sec_id_count != 0) {
        std::printf("FAIL: %s unexpected sec_id dispatches=%d (line %d)\n",
                    case_name, host.unexpected_sec_id_count, __LINE__);
        ++case_failures;
    }
    if (host.dispatches.size() != 3) {
        std::printf("FAIL: %s dispatch count expected=3 observed=%zu (line %d)\n",
                    case_name, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.dispatches.size() && i < 3; ++i) {
        if (!host.dispatches[i].complete
            || !same(host.dispatches[i].bar.close, expected_dispatches[i])) {
            std::printf("FAIL: %s dispatch %zu expected=%.1f(complete) observed=%.1f(%d) (line %d)\n",
                        case_name, i, expected_dispatches[i], host.dispatches[i].bar.close,
                        host.dispatches[i].complete ? 1 : 0, __LINE__);
            ++case_failures;
        }
    }
    if (host.chart_reads.size() != bars.size()) {
        std::printf("FAIL: %s chart bar count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.chart_reads.size() && i < bars.size(); ++i) {
        if (!same(host.chart_reads[i], expected_chart[i])) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected_chart[i], host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

// TradingView not read for this case; this change leaves it as it was.
// Another symbol's rows are merged by merge_foreign_security_sites rather than
// through security_eval_states_, so prepare_historical_security_lookahead_projections
// does not visit it.
void test_boundary_another_symbol_tv_not_read() {
    const char* case_name = "boundary_another_symbol_tv_not_read";
    Lookahead240Host host(/*lookahead_on=*/true, /*gaps_on=*/false, "TEST:OTHER");
    const auto bars = make_hourly_feed();
    const Bar foreign[] = {
        Bar{500.5, 502.0, 500.0, 501.0, 10.0, kStartMs},
        Bar{600.5, 602.0, 600.0, 601.0, 10.0, kStartMs + 4 * kHourMs},
        Bar{700.5, 702.0, 700.0, 701.0, 10.0, kStartMs + 8 * kHourMs},
    };
    const std::int64_t closes[] = {
        kStartMs + 4 * kHourMs,
        kStartMs + 8 * kHourMs,
        kStartMs + 12 * kHourMs,
    };

    int case_failures = 0;
    if (!host.set_symbol_feed("TEST:OTHER", "240", foreign, closes, 3)) {
        std::printf("FAIL: %s set_symbol_feed failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!host.last_error().empty()) {
        std::printf("FAIL: %s run error: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.unexpected_sec_id_count != 0) {
        std::printf("FAIL: %s unexpected sec_id dispatches=%d (line %d)\n",
                    case_name, host.unexpected_sec_id_count, __LINE__);
        ++case_failures;
    }
    if (host.dispatches.size() != 3) {
        std::printf("FAIL: %s dispatch count expected=3 observed=%zu (line %d)\n",
                    case_name, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    const double expected_chart[] = {
        501.0, 501.0, 501.0, 501.0,
        601.0, 601.0, 601.0, 601.0,
        701.0, 701.0, 701.0, 701.0,
    };
    if (host.chart_reads.size() != bars.size()) {
        std::printf("FAIL: %s chart bar count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.chart_reads.size() && i < bars.size(); ++i) {
        if (!same(host.chart_reads[i], expected_chart[i])) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected_chart[i], host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

// With gaps on the final value stands on the bar that opens the bucket, and the
// bucket's other bars read na.
// expectation corrected: 12 dispatches and chart reads of each bar's own close ->
// 3 dispatches and 104,na,na,na,204,na,na,na,304,na,na,na, because gaps only leave
// out the bars that bring no new bucket: docs/order-machine.md gives lookahead on
// one value for the whole bucket, the final one.
void test_gaps_on_reads_final_once() {
    const char* case_name = "gaps_on_reads_final_once";
    Lookahead240Host host(/*lookahead_on=*/true, /*gaps_on=*/true);
    const auto bars = make_hourly_feed();
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");

    int case_failures = 0;
    if (!host.last_error().empty()) {
        std::printf("FAIL: %s run error: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.unexpected_sec_id_count != 0) {
        std::printf("FAIL: %s unexpected sec_id dispatches=%d (line %d)\n",
                    case_name, host.unexpected_sec_id_count, __LINE__);
        ++case_failures;
    }
    if (host.dispatches.size() != kBuckets) {
        std::printf("FAIL: %s dispatch count expected=%d observed=%zu (line %d)\n",
                    case_name, kBuckets, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.size() != bars.size()) {
        std::printf("FAIL: %s chart bar count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.dispatches.size() && i < kBuckets; ++i) {
        const double expected = expected_bucket_final_close(i * kChildrenPerBucket);
        if (!host.dispatches[i].complete || !same(host.dispatches[i].bar.close, expected)) {
            std::printf("FAIL: %s dispatch %zu expected=%.1f(complete) observed=%.1f(%d) (line %d)\n",
                        case_name, i, expected, host.dispatches[i].bar.close,
                        host.dispatches[i].complete ? 1 : 0, __LINE__);
            ++case_failures;
        }
    }
    for (std::size_t i = 0; i < host.chart_reads.size() && i < bars.size(); ++i) {
        const double expected = i % kChildrenPerBucket == 0 ? expected_bucket_final_close(i) : na<double>();
        if (!same(host.chart_reads[i], expected)) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected, host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

// A chart of 120m cut from 60m bars reads the same final close as one whose own
// bars were handed in.
// expectation corrected: 12 dispatches and chart reads 102,104,202,204,302,304 -> 3
// dispatches and 104,104,204,204,304,304, because docs/order-machine.md says of a
// higher timeframe "Lookahead on gives its final value throughout.", whichever
// way the bars came in.
void test_chart_cut_from_finer_bars_reads_final() {
    const char* case_name = "chart_cut_from_finer_bars_reads_final";
    Lookahead240Host host(/*lookahead_on=*/true, /*gaps_on=*/false);
    const auto bars = make_hourly_feed();
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "120");

    const double expected_chart[] = {104.0, 104.0, 204.0, 204.0, 304.0, 304.0};

    int case_failures = 0;
    if (!host.last_error().empty()) {
        std::printf("FAIL: %s run error: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.unexpected_sec_id_count != 0) {
        std::printf("FAIL: %s unexpected sec_id dispatches=%d (line %d)\n",
                    case_name, host.unexpected_sec_id_count, __LINE__);
        ++case_failures;
    }
    if (host.dispatches.size() != kBuckets) {
        std::printf("FAIL: %s dispatch count expected=%d observed=%zu (line %d)\n",
                    case_name, kBuckets, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.size() != 6) {
        std::printf("FAIL: %s chart bar count expected=6 observed=%zu (line %d)\n",
                    case_name, host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.chart_reads.size() && i < 6; ++i) {
        if (!same(host.chart_reads[i], expected_chart[i])) {
            std::printf("FAIL: %s chart bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected_chart[i], host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

void test_default_realtime_tail_projects_history() {
    const char* case_name = "default_realtime_tail_projects_history";
    Lookahead240Host host(/*lookahead_on=*/true, /*gaps_on=*/false, {}, "60");
    const auto bars = make_quarter_hour_feed(6);  // 4 complete + 1 confirmed + 1 forming
    int case_failures = 0;
    if (!host.set_realtime_tail(true, static_cast<int>(bars.size()))) {
        std::printf("FAIL: %s set_realtime_tail failed (line %d)\n", case_name, __LINE__);
        ++case_failures;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty()) {
        std::printf("FAIL: %s run error: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.size() != bars.size()) {
        std::printf("FAIL: %s chart bar count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    // Derived from the rule; the old value had no TradingView reading.
    const std::vector<double> expected{40, 40, 40, 40, 50, 60};
    for (std::size_t i = 0; i < host.chart_reads.size() && i < expected.size(); ++i) {
        if (!same(host.chart_reads[i], expected[i])) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected[i], host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    // Derived from the rule; the old value had no TradingView reading.
    if (host.dispatches.size() != 3) {
        std::printf("FAIL: %s dispatch count expected=3 observed=%zu (line %d)\n",
                    case_name, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

void test_default_suppressed_tail_projects_confirmed_prefix() {
    const char* case_name = "default_suppressed_tail_projects_confirmed_prefix";
    Lookahead240Host host(/*lookahead_on=*/true, /*gaps_on=*/false, {}, "60");
    const auto bars = make_quarter_hour_feed(7);  // 4 complete + 2 confirmed + 1 suppressed
    int case_failures = 0;
    if (!host.set_probe_suppress_tail_logic(true)) {
        std::printf("FAIL: %s set_probe_suppress_tail_logic failed (line %d)\n",
                    case_name, __LINE__);
        ++case_failures;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty()) {
        std::printf("FAIL: %s run error: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.size() != 6) {
        std::printf("FAIL: %s chart bar count expected=6 observed=%zu (line %d)\n",
                    case_name, host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    // Derived from the rule; the old value had no TradingView reading.
    const std::vector<double> expected{40, 40, 40, 40, 60, 60};
    for (std::size_t i = 0; i < host.chart_reads.size() && i < expected.size(); ++i) {
        if (!same(host.chart_reads[i], expected[i])) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected[i], host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    // Derived from the rule; the old value had no TradingView reading.
    if (host.dispatches.size() != 3) {
        std::printf("FAIL: %s dispatch count expected=3 observed=%zu (line %d)\n",
                    case_name, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

// Nothing finer than the 15m chart is there for a "20" request, so each of its
// periods is put together from the chart bars that open in it: 0 and 15 in the
// first, 30 in the second, 45 in the third, 60 and 75 in the fourth. Every chart
// bar reads its period to the end.
// expectation corrected: 10,20,30,40,50,60 -> 20,20,30,40,60,60, because
// docs/order-machine.md says of a higher timeframe "Lookahead on gives its final
// value throughout.", and a period that is no multiple of the chart's is one, too.
void test_straddle_20_on_15_no_native_reads_final() {
    const char* case_name = "straddle_20_on_15_no_native_reads_final";
    const auto bars = make_quarter_hour_feed(6);
    const double expected[] = {20.0, 20.0, 30.0, 40.0, 60.0, 60.0};
    int case_failures = 0;

    Lookahead240Host default_host(/*lookahead_on=*/true, /*gaps_on=*/false, {}, "20");
    default_host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!default_host.last_error().empty()) {
        std::printf("FAIL: %s default run error: %s (line %d)\n",
                    case_name, default_host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (default_host.chart_reads.size() != bars.size()) {
        std::printf("FAIL: %s default chart count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), default_host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < default_host.chart_reads.size() && i < bars.size(); ++i) {
        if (!same(default_host.chart_reads[i], expected[i])) {
            std::printf("FAIL: %s default bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected[i], default_host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }

    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                default_host.chart_reads.size(), case_failures);
}

// A lookahead_on site stays on the adapter's own feed.
void test_lookahead_on_stays_on_the_adapter() {
    const char* case_name = "lookahead_on_stays_on_the_adapter";
    const auto bars = make_hourly_feed();
    int case_failures = 0;

    Lookahead240Host on_host(/*lookahead_on=*/true, /*gaps_on=*/false);
    prime_crypto_utc(on_host);
    on_host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!on_host.last_error().empty()) {
        std::printf("FAIL: %s error: %s (line %d)\n",
                    case_name, on_host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (on_host.kernel_routed() || on_host.series_seen) {
        std::printf("FAIL: %s unexpectedly kernel-routed (line %d)\n", case_name, __LINE__);
        ++case_failures;
    }
    if (on_host.chart_reads.size() != bars.size() || on_host.dispatches.size() != 3) {
        std::printf("FAIL: %s counts bars=%zu dispatches=%zu (line %d)\n",
                    case_name, on_host.chart_reads.size(), on_host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < on_host.chart_reads.size() && i < bars.size(); ++i) {
        if (!same(on_host.chart_reads[i], expected_bucket_final_close(i))) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected_bucket_final_close(i),
                        on_host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }

    failures += case_failures;
    std::printf("ROW %s %s (failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL", case_failures);
}

// A run with only lookahead_off sites has no eligible projection site
// and must kernel-route.
void test_default_lookahead_off_kernel_routes() {
    const char* case_name = "default_lookahead_off_kernel_routes";
    const auto bars = make_hourly_feed();
    Lookahead240Host host(/*lookahead_on=*/false, /*gaps_on=*/false);
    prime_crypto_utc(host);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");

    const double expected_chart[] = {
        na<double>(), na<double>(), na<double>(), 104.0,
        104.0,        104.0,        104.0,        204.0,
        204.0,        204.0,        204.0,        304.0,
    };
    int case_failures = 0;
    if (!host.last_error().empty()) {
        std::printf("FAIL: %s run error: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (!host.kernel_routed()) {
        std::printf("FAIL: %s expected kernel_routed() == true (line %d)\n",
                    case_name, __LINE__);
        ++case_failures;
    }
    if (!host.series_seen) {
        std::printf("FAIL: %s expected native_series_bar(0) seen (line %d)\n",
                    case_name, __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.size() != bars.size()) {
        std::printf("FAIL: %s chart bar count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.chart_reads.size() && i < bars.size(); ++i) {
        if (!same(host.chart_reads[i], expected_chart[i])) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, expected_chart[i], host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, kernel_routed=%d, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), host.kernel_routed() ? 1 : 0, case_failures);
}

}  // namespace

int main() {
    test_default_reads_final();
    test_stream_warmup_reads_as_history();
    test_option_default_stream_realtime_no_future_leak();
    test_lookahead_off_unchanged();
    test_fx_240_chart_grid_and_delivery();
    test_boundary_another_symbol_tv_not_read();
    test_gaps_on_reads_final_once();
    test_chart_cut_from_finer_bars_reads_final();
    test_default_realtime_tail_projects_history();
    test_default_suppressed_tail_projects_confirmed_prefix();
    test_straddle_20_on_15_no_native_reads_final();
    test_lookahead_on_stays_on_the_adapter();
    test_default_lookahead_off_kernel_routes();
    if (failures != 0) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_issue_1142_historical_lookahead_final passed.\n");
    return 0;
}
