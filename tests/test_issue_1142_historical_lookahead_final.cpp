// Tests for #1142: historical request.security(..., "240", close,
// lookahead = barmerge.lookahead_on) on a 60m chart reads the 240m bucket's
// final close by default on every historical 60m bar in that bucket, while
// explicit opt-out (value 0), stream warmup / realtime continuation,
// lookahead_off, and excluded boundary shapes keep their established behaviour.
//
// Site registration mirrors generated code's plain 6-argument form inside
// configure_security_evaluators() (see tests/test_issue694_security_site_projection.cpp:127-138,
// tests/test_ltf_lookahead_calling_open_tapes.cpp:303-309,
// tests/test_security_chart_publication.cpp:106-123, and
// include/pineforge/source/pine_strategy_host.hpp:966-973).

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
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
    explicit Lookahead240Host(bool lookahead_on = true, bool gaps_on = false,
                              std::string foreign_symbol = {})
        : lookahead_on_(lookahead_on),
          gaps_on_(gaps_on),
          foreign_symbol_(std::move(foreign_symbol)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }

    // Plain generated form for:
    //   request.security(syminfo.tickerid, "240", close, lookahead = ...)
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!foreign_symbol_.empty()) {
            register_security_eval(0, foreign_symbol_, "240", input_tf_,
                                   lookahead_on_, gaps_on_, false);
        } else {
            register_security_eval(0, "240", input_tf_, lookahead_on_, gaps_on_, false);
        }
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0) {
            ++unexpected_sec_id_count;
            return;
        }
        dispatches.push_back(Dispatch{bar, is_complete});
        visible_close_ = bar.close;
    }

    void clear_security(int sec_id) override {
        if (sec_id != 0) {
            ++unexpected_sec_id_count;
            return;
        }
        visible_close_ = na<double>();
    }

    void on_source_bar(const Bar&) override {
        chart_reads.push_back(visible_close_);
    }

    std::vector<Dispatch> dispatches;
    std::vector<double> chart_reads;
    int unexpected_sec_id_count = 0;

private:
    bool lookahead_on_;
    bool gaps_on_;
    std::string foreign_symbol_;
    double visible_close_ = na<double>();
};

void run_and_assert_final_closes(const char* case_name, bool set_projection_option) {
    Lookahead240Host host;
    if (set_projection_option) {
        host.set_syminfo_metadata("historical_security_lookahead_projection", 1.0);
    }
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

void test_default_reads_final() {
    run_and_assert_final_closes("default_reads_final", /*set_projection_option=*/false);
}

void test_control_projection_option_reads_bucket_final_close() {
    run_and_assert_final_closes("control_projection_option_1", /*set_projection_option=*/true);
}

void test_control_projection_option_0_reads_progressive() {
    const char* case_name = "control_projection_option_0";
    Lookahead240Host host;
    host.set_syminfo_metadata("historical_security_lookahead_projection", 0.0);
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
        if (!same(host.chart_reads[i], bars[i].close)) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, bars[i].close, host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

// Stream warmup and realtime continuation ignore the historical lookahead
// projection selector so future bars never leak into a live continuation
// (include/pineforge/source/pine_strategy_host.hpp:1669-1673,
// src/source/pine_scheduler.cpp:51-54; drive form from
// tests/test_historical_security_lookahead_projection.cpp:326-366).
void test_option_default_no_future_leak() {
    const char* case_name = "option_default_no_future_leak";
    Lookahead240Host host;
    const auto bars = make_hourly_feed();
    int case_failures = 0;

    if (!host.stream_begin(bars.data(), 4, "60", "60")) {
        std::printf("FAIL: %s stream_begin failed: %s (line %d)\n",
                    case_name, host.last_error().c_str(), __LINE__);
        ++case_failures;
    }
    if (host.dispatches.size() != 4) {
        std::printf("FAIL: %s warmup dispatch count expected=4 observed=%zu (line %d)\n",
                    case_name, host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    const double warmup_expected[] = {101.0, 102.0, 103.0, 104.0};
    for (std::size_t i = 0; i < host.dispatches.size() && i < 4; ++i) {
        if (!same(host.dispatches[i].bar.close, warmup_expected[i])) {
            std::printf("FAIL: %s warmup dispatch %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, warmup_expected[i], host.dispatches[i].bar.close, __LINE__);
            ++case_failures;
        }
        if (host.dispatches[i].complete != (i == 3)) {
            std::printf("FAIL: %s warmup dispatch %zu complete expected=%d observed=%d (line %d)\n",
                        case_name, i, i == 3 ? 1 : 0, host.dispatches[i].complete ? 1 : 0, __LINE__);
            ++case_failures;
        }
    }
    if (host.chart_reads.size() != 4) {
        std::printf("FAIL: %s warmup chart_reads expected=4 observed=%zu (line %d)\n",
                    case_name, host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.chart_reads.size() && i < 4; ++i) {
        if (!same(host.chart_reads[i], warmup_expected[i])) {
            std::printf("FAIL: %s warmup chart bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, warmup_expected[i], host.chart_reads[i], __LINE__);
            ++case_failures;
        }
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
    if (host.dispatches.size() != 5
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
    if (host.dispatches.size() != 6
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
// Another symbol is routed through the kernel's InstrumentFeed series rather
// than security_eval_states_, so prepare_historical_security_lookahead_projections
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

// TradingView not read for this case; this change leaves it as it was.
// gaps_on is excluded by the eligibility gate at src/source/pine_scheduler.cpp:65
// (!pine.gaps_on), so the site stays progressive.
void test_boundary_gaps_on_tv_not_read() {
    const char* case_name = "boundary_gaps_on_tv_not_read";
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
    if (host.dispatches.size() != bars.size()) {
        std::printf("FAIL: %s dispatch count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    if (host.chart_reads.size() != bars.size()) {
        std::printf("FAIL: %s chart bar count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.chart_reads.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.dispatches.size() && i < bars.size(); ++i) {
        if (!same(host.dispatches[i].bar.close, bars[i].close)) {
            std::printf("FAIL: %s dispatch %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, bars[i].close, host.dispatches[i].bar.close, __LINE__);
            ++case_failures;
        }
        const bool expect_complete = (i + 1) % static_cast<std::size_t>(kChildrenPerBucket) == 0;
        if (host.dispatches[i].complete != expect_complete) {
            std::printf("FAIL: %s dispatch %zu complete expected=%d observed=%d (line %d)\n",
                        case_name, i, expect_complete ? 1 : 0,
                        host.dispatches[i].complete ? 1 : 0, __LINE__);
            ++case_failures;
        }
    }
    for (std::size_t i = 0; i < host.chart_reads.size() && i < bars.size(); ++i) {
        if (!same(host.chart_reads[i], bars[i].close)) {
            std::printf("FAIL: %s bar %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, bars[i].close, host.chart_reads[i], __LINE__);
            ++case_failures;
        }
    }
    failures += case_failures;
    std::printf("ROW %s %s (bars=%zu, failures=%d)\n",
                case_name, case_failures == 0 ? "PASS" : "FAIL",
                host.chart_reads.size(), case_failures);
}

// TradingView not read for this case; this change leaves it as it was.
// input_tf != script_tf is excluded at src/source/pine_scheduler.cpp:51
// (effective_input_tf != script_tf_), so 60m inputs aggregated to a 120m chart
// keep progressive 240m security dispatches.
void test_boundary_input_tf_ne_script_tf_tv_not_read() {
    const char* case_name = "boundary_input_tf_ne_script_tf_tv_not_read";
    Lookahead240Host host(/*lookahead_on=*/true, /*gaps_on=*/false);
    const auto bars = make_hourly_feed();
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "120");

    const double expected_chart[] = {102.0, 104.0, 202.0, 204.0, 302.0, 304.0};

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
    if (host.dispatches.size() != bars.size()) {
        std::printf("FAIL: %s dispatch count expected=%zu observed=%zu (line %d)\n",
                    case_name, bars.size(), host.dispatches.size(), __LINE__);
        ++case_failures;
    }
    for (std::size_t i = 0; i < host.dispatches.size() && i < bars.size(); ++i) {
        if (!same(host.dispatches[i].bar.close, bars[i].close)) {
            std::printf("FAIL: %s dispatch %zu expected=%.1f observed=%.1f (line %d)\n",
                        case_name, i, bars[i].close, host.dispatches[i].bar.close, __LINE__);
            ++case_failures;
        }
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

}  // namespace

int main() {
    test_default_reads_final();
    test_control_projection_option_reads_bucket_final_close();
    test_control_projection_option_0_reads_progressive();
    test_option_default_no_future_leak();
    test_lookahead_off_unchanged();
    test_boundary_another_symbol_tv_not_read();
    test_boundary_gaps_on_tv_not_read();
    test_boundary_input_tf_ne_script_tf_tv_not_read();
    if (failures != 0) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_issue_1142_historical_lookahead_final passed.\n");
    return 0;
}
