// Engine #1165: stream-only kernel paths must give the same orders, fills and
// reported values as replay. Source-free: runs in both kernel-only and full builds.
#include <pineforge/bar.hpp>
#include <pineforge/metrics_stream.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/report_sink.h>
#include <pineforge/run_failure.hpp>
#include <pineforge/runtime_context.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
using namespace pineforge;
using namespace pineforge::metrics;
using native_order::AcceptedEvent;
using native_order::CancelledEvent;
using native_order::ExecutionAppliedEvent;
using native_order::Request;

int checks = 0;
int failures = 0;
const char* current_row = "init";

#define CHECK(expr)                                                            \
    do {                                                                       \
        ++checks;                                                              \
        if (!(expr)) {                                                         \
            ++failures;                                                        \
            std::fprintf(stderr, "FAIL [%s] %s:%d %s\n", current_row,          \
                         __FILE__, __LINE__, #expr);                           \
        }                                                                      \
    } while (false)

std::uint64_t f64_bits(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

bool same_f64(double a, double b) {
    if (std::isnan(a) && std::isnan(b)) return true;
    return f64_bits(a) == f64_bits(b);
}

std::int64_t utc_ms(int y, int m, int d, int h = 0, int mi = 0) {
    y -= (m <= 2);
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2u) / 5u
                         + static_cast<unsigned>(d) - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const long days = era * 146097L + static_cast<long>(doe) - 719468L;
    return (static_cast<std::int64_t>(days) * 86400 + h * 3600 + mi * 60) * 1000;
}

NativeRunSpec base_spec(const char* session_key, const char* input_tf,
                        const char* script_tf, const char* session = "24x7") {
    NativeRunSpec spec;
    spec.identity = {session_key, 1};
    spec.input_tf = input_tf;
    spec.script_tf = script_tf;
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "stock";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.description = "issue-1165 stream kernel path fixture";
    spec.volumetype = "base";
    spec.timezone = "UTC";
    spec.session = session;
    spec.chart_timezone = "UTC";
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 0.05;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.report_open_position_at_end = true;
    spec.event_retention = NativeEventRetention::Full;
    return spec;
}

void compare_trade_stats(const pf_trade_stats_t& expected, const pf_trade_stats_t& actual) {
    CHECK(expected.num_trades == actual.num_trades);
    CHECK(expected.num_wins == actual.num_wins);
    CHECK(expected.num_losses == actual.num_losses);
    CHECK(expected.num_even == actual.num_even);
    CHECK(expected.max_consecutive_wins == actual.max_consecutive_wins);
    CHECK(expected.max_consecutive_losses == actual.max_consecutive_losses);
#define CMP_TS(field) CHECK(same_f64(expected.field, actual.field))
    CMP_TS(percent_profitable); CMP_TS(net_profit); CMP_TS(net_profit_pct);
    CMP_TS(gross_profit); CMP_TS(gross_profit_pct); CMP_TS(gross_loss); CMP_TS(gross_loss_pct);
    CMP_TS(profit_factor); CMP_TS(avg_trade); CMP_TS(avg_trade_pct);
    CMP_TS(avg_win); CMP_TS(avg_win_pct); CMP_TS(avg_loss); CMP_TS(avg_loss_pct);
    CMP_TS(ratio_avg_win_avg_loss); CMP_TS(largest_win); CMP_TS(largest_win_pct);
    CMP_TS(largest_loss); CMP_TS(largest_loss_pct); CMP_TS(commission_paid);
    CMP_TS(expectancy); CMP_TS(avg_bars_in_trade);
    CMP_TS(avg_bars_in_wins); CMP_TS(avg_bars_in_losses);
#undef CMP_TS
}

void compare_equity_stats(const pf_equity_stats_t& expected, const pf_equity_stats_t& actual) {
#define CMP_EQ(field) CHECK(same_f64(expected.field, actual.field))
    CMP_EQ(max_equity_drawdown); CMP_EQ(max_equity_drawdown_pct);
    CMP_EQ(max_equity_runup); CMP_EQ(max_equity_runup_pct);
    CMP_EQ(buy_hold_return); CMP_EQ(buy_hold_return_pct);
    CMP_EQ(sharpe_monthly); CMP_EQ(sortino_monthly);
    CMP_EQ(sharpe_bar); CMP_EQ(sortino_bar);
    CMP_EQ(cagr); CMP_EQ(calmar); CMP_EQ(recovery_factor);
    CMP_EQ(time_in_market_pct); CMP_EQ(open_pl);
#undef CMP_EQ
}

struct OrderRecord {
    std::uint64_t incarnation = 0;
    std::string label;
    std::string comment;
    std::size_t intent_index = 0;
    std::size_t trigger_index = 0;
};

struct FillRecord {
    std::uint64_t incarnation = 0;
    std::string label;
    std::int64_t effective_time_ms = 0;
    int interval_index = 0;
    double raw_price = 0.0;
    double resolved_price = 0.0;
    double opened_units = 0.0;
    double closed_units = 0.0;
    double filled_working = 0.0;
    std::uint64_t opened_lot_incarnation = 0;
    std::size_t closed_trade_count = 0;
};

void collect_orders_and_fills(const NativeStrategyHost& host,
                              std::vector<OrderRecord>& orders,
                              std::vector<FillRecord>& fills) {
    orders.clear();
    fills.clear();
    for (const auto& event : host.native_events(0)) {
        if (!event.command) continue;
        if (const auto* acc = std::get_if<AcceptedEvent>(&*event.command)) {
            orders.push_back({acc->handle().incarnation, acc->request().label,
                              acc->request().comment, acc->request().intent.index(),
                              acc->request().trigger.index()});
        } else if (const auto* app = std::get_if<ExecutionAppliedEvent>(&*event.command)) {
            fills.push_back({app->handle().incarnation, app->request().label,
                             app->effective_time_ms(), app->interval_index(),
                             app->raw_price, app->resolved_price,
                             app->opened_units, app->closed_units, app->filled_working,
                             app->opened_lot_incarnation, app->closed_trade_count});
        }
    }
}

void compare_orders_and_fills(const NativeStrategyHost& expected,
                              const NativeStrategyHost& actual) {
    std::vector<OrderRecord> exp_orders, act_orders;
    std::vector<FillRecord> exp_fills, act_fills;
    collect_orders_and_fills(expected, exp_orders, exp_fills);
    collect_orders_and_fills(actual, act_orders, act_fills);
    CHECK(exp_orders.size() == act_orders.size());
    for (std::size_t i = 0; i < exp_orders.size() && i < act_orders.size(); ++i) {
        CHECK(exp_orders[i].incarnation == act_orders[i].incarnation);
        CHECK(exp_orders[i].label == act_orders[i].label);
        CHECK(exp_orders[i].comment == act_orders[i].comment);
        CHECK(exp_orders[i].intent_index == act_orders[i].intent_index);
        CHECK(exp_orders[i].trigger_index == act_orders[i].trigger_index);
    }
    CHECK(exp_fills.size() == act_fills.size());
    for (std::size_t i = 0; i < exp_fills.size() && i < act_fills.size(); ++i) {
        CHECK(exp_fills[i].incarnation == act_fills[i].incarnation);
        CHECK(exp_fills[i].label == act_fills[i].label);
        CHECK(exp_fills[i].effective_time_ms == act_fills[i].effective_time_ms);
        CHECK(exp_fills[i].interval_index == act_fills[i].interval_index);
        CHECK(same_f64(exp_fills[i].raw_price, act_fills[i].raw_price));
        CHECK(same_f64(exp_fills[i].resolved_price, act_fills[i].resolved_price));
        CHECK(same_f64(exp_fills[i].opened_units, act_fills[i].opened_units));
        CHECK(same_f64(exp_fills[i].closed_units, act_fills[i].closed_units));
        CHECK(same_f64(exp_fills[i].filled_working, act_fills[i].filled_working));
        CHECK(exp_fills[i].opened_lot_incarnation == act_fills[i].opened_lot_incarnation);
        CHECK(exp_fills[i].closed_trade_count == act_fills[i].closed_trade_count);
    }
    const auto exp_working = expected.native_working_requests();
    const auto act_working = actual.native_working_requests();
    CHECK(exp_working.size() == act_working.size());
    for (std::size_t i = 0; i < exp_working.size() && i < act_working.size(); ++i) {
        CHECK(exp_working[i].definition && act_working[i].definition);
        if (exp_working[i].definition && act_working[i].definition) {
            CHECK(exp_working[i].definition->handle.incarnation
                  == act_working[i].definition->handle.incarnation);
            CHECK(exp_working[i].definition->request.label
                  == act_working[i].definition->request.label);
        }
    }
}

void compare_reports(const ReportC& expected, const ReportC& actual,
                     bool compare_curves = true) {
    CHECK(expected.input_bars_processed == actual.input_bars_processed);
    CHECK(expected.script_bars_processed == actual.script_bars_processed);
    CHECK(expected.total_trades == actual.total_trades);
    CHECK(same_f64(expected.net_profit, actual.net_profit));
    CHECK(expected.trades_len == actual.trades_len);
    for (int i = 0; i < expected.trades_len && i < actual.trades_len; ++i) {
        const auto& e = expected.trades[i];
        const auto& a = actual.trades[i];
        CHECK(e.entry_time == a.entry_time && e.exit_time == a.exit_time);
        CHECK(e.entry_bar_index == a.entry_bar_index && e.exit_bar_index == a.exit_bar_index);
        CHECK(e.is_long == a.is_long && e.open_at_end == a.open_at_end);
        CHECK(same_f64(e.entry_price, a.entry_price) && same_f64(e.exit_price, a.exit_price));
        CHECK(same_f64(e.qty, a.qty) && same_f64(e.pnl, a.pnl));
        CHECK(same_f64(e.pnl_pct, a.pnl_pct) && same_f64(e.commission, a.commission));
        CHECK(same_f64(e.max_runup, a.max_runup) && same_f64(e.max_drawdown, a.max_drawdown));
    }
    if (compare_curves) {
        CHECK(expected.equity_curve_len == actual.equity_curve_len);
        for (std::int64_t i = 0;
             i < expected.equity_curve_len && i < actual.equity_curve_len; ++i) {
            CHECK(expected.equity_curve[i].time_ms == actual.equity_curve[i].time_ms);
            CHECK(same_f64(expected.equity_curve[i].equity, actual.equity_curve[i].equity));
            CHECK(same_f64(expected.equity_curve[i].open_profit,
                           actual.equity_curve[i].open_profit));
        }
    }
    compare_trade_stats(expected.metrics.all, actual.metrics.all);
    compare_trade_stats(expected.metrics.longs, actual.metrics.longs);
    compare_trade_stats(expected.metrics.shorts, actual.metrics.shorts);
    compare_equity_stats(expected.metrics.equity, actual.metrics.equity);
}

// ---------------------------------------------------------------------------
// Row (a): trailing session-closed buckets must seal on stream_end(false)
// identically to batch, while mid-interval incomplete buckets stay unsealed.
// ---------------------------------------------------------------------------
class TrailingBucketHost final : public NativeStrategyHost {
public:
    std::vector<Bar> script_bars;
    int close_on_bar = 12;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& ctx) override {
        script_bars.push_back(bar);
        const int idx = ctx.coordinate.interval_index;
        if (idx == 0) {
            CHECK(submit_market(Request{order_action::Transact{2.0}, "open-a", "entry"}).status
                  == native_order::SubmitStatus::Accepted);
        } else if (idx == 5) {
            CHECK(submit_market(Request{native_order::Reduce{native_order::ExplicitUnits{1.0}},
                                        "part-a", "trim"}).status
                  == native_order::SubmitStatus::Accepted);
        } else if (idx == close_on_bar) {
            CHECK(submit_market(Request{execution::Flatten{}, "close-a", "tail-fill"}).status
                  == native_order::SubmitStatus::Accepted);
        }
    }
};

void row_a_trailing_session_closed_bucket() {
    current_row = "row_a_trailing_session_closed_bucket";
    // Two RTH sessions (Mon 2025-06-02 and Tue 2025-06-03, 09:30..16:00 UTC)
    // on 15m -> 60m: each session has 26 15m bars -> 7 hourly bars, where the
    // 7th bar (15:30-16:00) is clipped by session close.
    std::vector<Bar> bars;
    constexpr std::int64_t k15m = 15 * 60000LL;
    for (int day : {2, 3}) {
        const std::int64_t open = utc_ms(2025, 6, day, 9, 30);
        for (int i = 0; i < 26; ++i) {
            const double px = 100.0 + day * 2.0 + i * 0.25;
            bars.push_back({px, px + 0.6, px - 0.4, px + 0.15, 10.0 + i, open + i * k15m});
        }
    }
    const auto spec = base_spec("issue-1165-a-60", "15", "60", "0930-1600:23456");
    TrailingBucketHost batch, stream;
    CHECK(batch.configure_native(spec).status == NativeSetupStatus::Applied);
    CHECK(stream.configure_native(spec).status == NativeSetupStatus::Applied);

    batch.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(batch.last_error().empty());
    CHECK(batch.script_bars.size() == 14);

    const int split = 20;
    CHECK(stream.stream_begin(bars.data(), split, "", ""));
    for (std::size_t i = static_cast<std::size_t>(split); i < bars.size(); ++i) {
        CHECK(stream.stream_push_bar(bars[i]));
    }
    CHECK(stream.stream_end(false));
    CHECK(stream.last_error().empty());
    CHECK(stream.script_bars.size() == batch.script_bars.size());
    compare_orders_and_fills(batch, stream);
    CHECK(batch.native_order_fill_digest() == stream.native_order_fill_digest());
    ReportC batch_rep{}, stream_rep{};
    batch.fill_report(&batch_rep);
    stream.fill_report(&stream_rep);
    compare_reports(batch_rep, stream_rep);
    BacktestEngine::free_report(&batch_rep);
    BacktestEngine::free_report(&stream_rep);

    // Negative control: a mid-interval incomplete bucket (1 -> 5, 24x7, 8 bars)
    // stays unsealed in both batch and stream_end(false).
    std::vector<Bar> partial_bars;
    for (int i = 0; i < 8; ++i) {
        const double px = 50.0 + i;
        partial_bars.push_back({px, px + 0.5, px - 0.5, px, 5.0, utc_ms(2025, 6, 2, 0, i)});
    }
    const auto partial_spec = base_spec("issue-1165-a-mid", "1", "5", "24x7");
    TrailingBucketHost partial_batch, partial_stream;
    partial_batch.close_on_bar = partial_stream.close_on_bar = 99;
    CHECK(partial_batch.configure_native(partial_spec).status == NativeSetupStatus::Applied);
    CHECK(partial_stream.configure_native(partial_spec).status == NativeSetupStatus::Applied);
    partial_batch.run(partial_bars.data(), static_cast<int>(partial_bars.size()));
    CHECK(partial_stream.stream_begin(partial_bars.data(), 5, "", ""));
    for (int i = 5; i < 8; ++i) CHECK(partial_stream.stream_push_bar(partial_bars[i]));
    CHECK(partial_stream.stream_end(false));
    CHECK(partial_batch.script_bars.size() == 1);
    CHECK(partial_stream.script_bars.size() == 1);
    CHECK(partial_batch.native_order_fill_digest() == partial_stream.native_order_fill_digest());
}

// ---------------------------------------------------------------------------
// Row (b): bar history in live buffer (resident and disk-spilled) vs batch
// lease. Compares evaluator outputs, orders, fills, digest and reports.
// ---------------------------------------------------------------------------
struct RollingCloseEvaluator final : RuntimeContextEvaluator {
    double sum = 0.0;
    std::uint64_t seen = 0;
    void consume(RuntimeContextService&, RuntimeContextHandle,
                 const RuntimeContextEvent& event) override {
        CHECK(event.index == seen);
        CHECK(event.frontier == seen + 1);
        sum += event.bar.close;
        ++seen;
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    void observe_owned_storage(OwnedStorage& out) const noexcept override {
        out.metadata(sizeof(*this));
    }
};

class HistoryBufferHost final : public NativeStrategyHost {
public:
    std::vector<double> rolling_means;
    std::vector<std::uint64_t> frontiers;

    void on_native_run_begin() override {
        runtime_contexts().enable_history();
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create(
            {1165, "rolling-close", {}},
            [] { return std::make_unique<RollingCloseEvaluator>(); });
        const auto frontier = service.accepted_frontier();
        service.advance(handle, frontier);
        const auto& eval = dynamic_cast<const RollingCloseEvaluator&>(service.published(handle));
        const double mean = eval.seen > 0 ? eval.sum / static_cast<double>(eval.seen) : bar.close;
        rolling_means.push_back(mean);
        frontiers.push_back(frontier);
        const double pos = physical_position().signed_units;
        if (pos == 0.0 && bar.close > mean) {
            CHECK(submit_market(Request{order_action::Transact{1.0}, "hist-long", "above-mean"}).status
                  == native_order::SubmitStatus::Accepted);
        } else if (pos > 0.0 && bar.close < mean) {
            CHECK(submit_market(Request{execution::Flatten{}, "hist-exit", "below-mean"}).status
                  == native_order::SubmitStatus::Accepted);
        }
    }
};

void row_b_live_history_buffer_vs_batch_lease() {
    current_row = "row_b_live_history_buffer_vs_batch_lease";
    std::vector<Bar> bars;
    const std::int64_t start = utc_ms(2025, 4, 1, 0, 0);
    for (int i = 0; i < 60; ++i) {
        const double wave = 100.0 + 6.0 * std::sin(static_cast<double>(i) * 0.35);
        bars.push_back({wave, wave + 1.0, wave - 1.0, wave + 0.25 * std::cos(static_cast<double>(i)),
                        20.0 + i, start + i * 60000LL});
    }
    for (const char* script_tf : {"1", "5"}) {
        const auto spec = base_spec("issue-1165-b", "1", script_tf, "24x7");
        HistoryBufferHost batch;
        CHECK(batch.configure_native(spec).status == NativeSetupStatus::Applied);
        batch.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(batch.last_error().empty());
        CHECK(!batch.rolling_means.empty());
        ReportC batch_rep{};
        batch.fill_report(&batch_rep);
        CHECK(batch_rep.total_trades > 0);

        // Compare both resident live buffer and disk-spilled live buffer (threshold
        // of 2 bars forces spill across warmup->realtime after warmup vector dies).
        for (const std::size_t resident_bytes : {std::size_t{64u * 1024u * 1024u},
                                                 std::size_t{2u * sizeof(Bar)}}) {
            HistoryBufferHost stream;
            stream.runtime_contexts().configure({resident_bytes, std::nullopt, "."});
            CHECK(stream.configure_native(spec).status == NativeSetupStatus::Applied);
            const int split = 15;
            {
                std::vector<Bar> ephemeral_warmup(bars.begin(), bars.begin() + split);
                CHECK(stream.stream_begin(ephemeral_warmup.data(), split, "", ""));
            }
            for (std::size_t i = static_cast<std::size_t>(split); i < bars.size(); ++i) {
                CHECK(stream.stream_push_bar(bars[i]));
            }
            CHECK(stream.stream_end(false));
            CHECK(stream.last_error().empty());
            CHECK(stream.rolling_means.size() == batch.rolling_means.size());
            CHECK(stream.frontiers == batch.frontiers);
            for (std::size_t i = 0;
                 i < batch.rolling_means.size() && i < stream.rolling_means.size(); ++i) {
                CHECK(same_f64(batch.rolling_means[i], stream.rolling_means[i]));
            }
            compare_orders_and_fills(batch, stream);
            CHECK(batch.native_order_fill_digest() == stream.native_order_fill_digest());
            ReportC stream_rep{};
            stream.fill_report(&stream_rep);
            compare_reports(batch_rep, stream_rep);
            BacktestEngine::free_report(&stream_rep);
        }
        BacktestEngine::free_report(&batch_rep);
    }
}

// ---------------------------------------------------------------------------
// Row (c): streaming metrics LiveSnapshot fallback vs batch Streaming route.
// ---------------------------------------------------------------------------
class MultiMonthHost final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        const int idx = ctx.coordinate.interval_index;
        const int cycle = idx % 10;
        if (cycle == 1) {
            CHECK(submit_market(Request{order_action::Transact{2.0}, "mm-long", "open-l"}).status
                  == native_order::SubmitStatus::Accepted);
        } else if (cycle == 4) {
            CHECK(submit_market(Request{native_order::Reduce{native_order::ExplicitUnits{1.0}},
                                        "mm-trim", "part-l"}).status
                  == native_order::SubmitStatus::Accepted);
        } else if (cycle == 6) {
            CHECK(submit_market(Request{order_action::Transact{-3.0}, "mm-short", "rev-s"}).status
                  == native_order::SubmitStatus::Accepted);
        } else if (cycle == 9) {
            CHECK(submit_market(Request{execution::Flatten{}, "mm-flat", "close-s"}).status
                  == native_order::SubmitStatus::Accepted);
        }
    }
};

void arm_streaming_metrics(NativeStrategyHost& host, const NativeRunSpec& spec,
                           const std::vector<Bar>& bars, bool no_curve) {
    const MetricsNeedMaskV1 scalar_needs =
        kMetricsNeedAllV1 & ~(kMetricsNeedReturnsV1 | kMetricsNeedCurveV1);
    CHECK(host.set_metrics_streaming_v1(StreamingSharpeV1::On, scalar_needs)
          == MetricsStreamingStatusV1::Ok);
    MetricsPlainDeclarationV1 decl;
    decl.builtin_presenter = 1;
    decl.builtin_marks = 1;
    decl.builtin_scheduler = 1;
    MetricsExtentPlanV1 plan;
    plan.present = 1;
    plan.extent.empty = bars.empty() ? 1u : 0u;
    plan.extent.count = static_cast<std::int64_t>(bars.size());
    if (!bars.empty()) {
        plan.extent.first_time_ms = bars.front().timestamp;
        plan.extent.last_time_ms = bars.back().timestamp;
    }
    plan.attempt = 1;
    plan.input_generation = 116501ULL;
    plan.admitted_view = 116502ULL;
    plan.spec_identity = native_run_spec_digest(spec);

    MetricsPlainInputsV1 inputs;
    inputs.declaration = &decl;
    inputs.module_contract_bound = 1;
    inputs.historical_batch = 1;
    inputs.equal_resolved_timeframes = 1;
    inputs.intrabar_none = 1;
    inputs.builtin_host_marks = 1;
    inputs.feed_tolerant_passthrough = 1;
    inputs.final_admitted_view_bound = 1;

    MetricsExtentReceiptV1 admit_receipt;
    CHECK(host.admit_metrics_plain_v1(inputs, plan, &admit_receipt) == MetricsStreamingStatusV1::Ok);
    CHECK(admit_receipt.plain_subset == 1u);

    MetricsStreamingConfigV1 cfg;
    cfg.streaming_sharpe = StreamingSharpeV1::On;
    cfg.metrics_needed = scalar_needs;
    cfg.attempt = plan.attempt;
    cfg.input_generation = plan.input_generation;
    cfg.admitted_view = plan.admitted_view;
    cfg.spec_identity = plan.spec_identity;
    cfg.deterministic_replay = 1;
    cfg.curve_available = no_curve ? 0u : 1u;
    CHECK(host.prepare_metrics_streaming_v1(cfg, plan) == MetricsStreamingStatusV1::Ok);
}

void row_c_streaming_metrics_live_snapshot() {
    current_row = "row_c_streaming_metrics_live_snapshot";
    // 140 daily bars spanning ~4.6 months (Jan..May 2025) so monthly and bar
    // Sharpe/Sortino, CAGR, Calmar and recovery factor are all finite.
    std::vector<Bar> bars;
    const std::int64_t start = utc_ms(2025, 1, 1, 0, 0);
    for (int i = 0; i < 140; ++i) {
        const double open = 100.0 + 0.18 * i + 5.0 * std::sin(static_cast<double>(i) * 0.27);
        const double close = 100.0 + 0.18 * (i + 1) + 5.0 * std::sin(static_cast<double>(i + 1) * 0.27);
        bars.push_back({open, std::max(open, close) + 1.5, std::min(open, close) - 1.5,
                        close, 100.0 + i, start + i * 86400000LL});
    }
    auto spec = base_spec("issue-1165-c", "1D", "1D", "24x7");
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;

    MultiMonthHost batch_streaming, batch_full, stream;
    CHECK(batch_streaming.configure_native(spec).status == NativeSetupStatus::Applied);
    CHECK(batch_full.configure_native(spec).status == NativeSetupStatus::Applied);
    CHECK(stream.configure_native(spec).status == NativeSetupStatus::Applied);

    arm_streaming_metrics(batch_streaming, spec, bars, true);
    arm_streaming_metrics(stream, spec, bars, true);

    batch_streaming.run(bars.data(), static_cast<int>(bars.size()));
    batch_full.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(batch_streaming.last_error().empty() && batch_full.last_error().empty());

    const int split = 35;
    CHECK(stream.stream_begin(bars.data(), split, "", ""));
    for (std::size_t i = static_cast<std::size_t>(split); i < bars.size(); ++i) {
        CHECK(stream.stream_push_bar(bars[i]));
    }
    CHECK(stream.stream_end(false));
    CHECK(stream.last_error().empty());

    ReportC rep_streaming{}, rep_full{}, rep_stream{};
    batch_streaming.fill_report(&rep_streaming);
    batch_full.fill_report(&rep_full);
    stream.fill_report(&rep_stream);

    MetricsExtentReceiptV1 batch_receipt{}, stream_receipt{};
    CHECK(batch_streaming.metrics_extent_receipt_v1(&batch_receipt) == MetricsStreamingStatusV1::Ok);
    CHECK(stream.metrics_extent_receipt_v1(&stream_receipt) == MetricsStreamingStatusV1::Ok);
    CHECK(batch_receipt.route == MetricsRatioRouteV1::Streaming);
    CHECK(stream_receipt.route == MetricsRatioRouteV1::LegacyActualCurve);
    CHECK(stream_receipt.route_reason == MetricsRouteReasonV1::LiveSnapshot);

    CHECK(std::isfinite(rep_stream.metrics.equity.sharpe_monthly));
    CHECK(std::isfinite(rep_stream.metrics.equity.sortino_monthly));
    CHECK(std::isfinite(rep_stream.metrics.equity.sharpe_bar));
    CHECK(std::isfinite(rep_stream.metrics.equity.sortino_bar));
    CHECK(std::isfinite(rep_stream.metrics.equity.cagr));

    compare_orders_and_fills(batch_full, stream);
    CHECK(batch_full.native_order_fill_digest() == stream.native_order_fill_digest());
    CHECK(batch_streaming.native_order_fill_digest() == stream.native_order_fill_digest());
    compare_reports(rep_streaming, rep_stream, false);
    compare_reports(rep_full, rep_stream, true);

    BacktestEngine::free_report(&rep_streaming);
    BacktestEngine::free_report(&rep_full);
    BacktestEngine::free_report(&rep_stream);
}

// ---------------------------------------------------------------------------
// Row (d): phase-independent order-and-fill digest matches between stream and
// batch/replay, while existing phase-folding hashes keep folding the phase.
// ---------------------------------------------------------------------------
class DigestHost final : public NativeStrategyHost {
public:
    bool perturb = false;
    std::optional<native_order::RequestHandle> resting_limit;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& ctx) override {
        const int idx = ctx.coordinate.interval_index;
        if (idx == 0) {
            CHECK(submit_market(Request{order_action::Transact{2.0}, "d-entry", "m1"}).status
                  == native_order::SubmitStatus::Accepted);
        } else if (idx == 2) {
            Request limit_req{native_order::Reduce{native_order::ExplicitUnits{1.0}},
                              "d-limit", "l1"};
            limit_req.trigger = native_order::Limit{bar.close + (perturb ? 0.25 : 2.0)};
            const auto res = submit(limit_req);
            CHECK(res.status == native_order::SubmitStatus::Accepted);
            resting_limit = res.handle;
        } else if (idx == 5 && resting_limit) {
            (void)cancel(*resting_limit);
            resting_limit.reset();
        } else if (idx == 7) {
            CHECK(submit_market(Request{native_order::Reduce{native_order::ExplicitUnits{1.0}},
                                        "d-part", "p1"}).status
                  == native_order::SubmitStatus::Accepted);
        } else if (idx == 10) {
            Request stop_req{order_action::Transact{-2.0}, "d-stop", "s1"};
            stop_req.trigger = native_order::Stop{bar.low - 5.0};
            CHECK(submit(stop_req).status == native_order::SubmitStatus::Accepted);
        }
    }
};

void row_d_phase_independent_order_fill_digest() {
    current_row = "row_d_phase_independent_order_fill_digest";
    std::vector<Bar> bars;
    const std::int64_t start = utc_ms(2025, 5, 1, 0, 0);
    for (int i = 0; i < 16; ++i) {
        const double px = 100.0 + (i % 5) * 0.8 + i * 0.1;
        bars.push_back({px, px + 1.2, px - 1.1, px + 0.3, 50.0 + i, start + i * 60000LL});
    }
    const auto spec = base_spec("issue-1165-d", "1", "1", "24x7");

    DigestHost batch;
    CHECK(batch.configure_native(spec).status == NativeSetupStatus::Applied);
    batch.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(batch.last_error().empty());

    const std::uint64_t batch_digest = batch.native_order_fill_digest();
    CHECK(batch_digest == batch.order_fill_digest());
    CHECK(batch_digest != 0);

    ReportC batch_rep{};
    batch.fill_report(&batch_rep);

    for (const int split : {3, 9}) {
        DigestHost stream;
        CHECK(stream.configure_native(spec).status == NativeSetupStatus::Applied);
        CHECK(stream.stream_begin(bars.data(), split, "", ""));
        for (std::size_t i = static_cast<std::size_t>(split); i < bars.size(); ++i) {
            CHECK(stream.stream_push_bar(bars[i]));
        }
        // Still Realtime: phase-folding hashes must differ from completed batch,
        // while the phase-independent order-and-fill digest must already match.
        CHECK(stream.native_continuation_hash() != batch.native_continuation_hash());
        CHECK(stream.broker_state_hash() != batch.broker_state_hash());
        CHECK(stream.stream_state_hash() != batch.stream_state_hash());
        CHECK(stream.native_order_fill_digest() == batch_digest);

        CHECK(stream.stream_end(false));
        CHECK(stream.last_error().empty());
        // StreamEnded vs BatchComplete: phase-folding hashes stay distinct;
        // order-and-fill digest stays identical.
        CHECK(stream.native_continuation_hash() != batch.native_continuation_hash());
        CHECK(stream.broker_state_hash() != batch.broker_state_hash());
        CHECK(stream.stream_state_hash() != batch.stream_state_hash());
        CHECK(stream.native_order_fill_digest() == batch_digest);
        CHECK(stream.order_fill_digest() == batch_digest);

        compare_orders_and_fills(batch, stream);
        ReportC stream_rep{};
        stream.fill_report(&stream_rep);
        compare_reports(batch_rep, stream_rep);
        BacktestEngine::free_report(&stream_rep);
    }

    // Sensitivity control: changing one limit price changes the digest.
    DigestHost perturbed;
    perturbed.perturb = true;
    CHECK(perturbed.configure_native(spec).status == NativeSetupStatus::Applied);
    perturbed.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(perturbed.last_error().empty());
    CHECK(perturbed.native_order_fill_digest() != batch_digest);

    BacktestEngine::free_report(&batch_rep);
}

// ---------------------------------------------------------------------------
// Documented stream-start refusals stay refused.
// ---------------------------------------------------------------------------
class BareHost final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

void row_stream_start_refusals() {
    current_row = "row_stream_start_refusals";
    const Bar warmup{100.0, 101.0, 99.0, 100.5, 10.0, utc_ms(2025, 6, 2, 0, 0)};

    // 1. Report sink refused at stream_begin.
    {
        BareHost host;
        CHECK(host.configure_native(base_spec("refuse-sink", "1", "1")).status
              == NativeSetupStatus::Applied);
        const std::string sink_path = "issue-1165-refused-sink-"
            + std::to_string(static_cast<long long>(::getpid())) + ".pfsink";
        pf_report_sink_v1 sink{};
        sink.struct_size = sizeof(sink);
        sink.version = 1;
        sink.path = sink_path.c_str();
        sink.run_id = "issue-1165";
        CHECK(strategy_set_report_sink_v1(static_cast<pf_strategy_t>(&host), &sink) == 0);
        CHECK(!host.stream_begin(&warmup, 1, "", ""));
        CHECK(host.last_error().find("report sink does not support streaming") != std::string::npos);
        CHECK(std::string(strategy_get_last_error_code(static_cast<pf_strategy_t>(&host)))
              == "run_mode_unsupported");
        CHECK(strategy_set_report_sink_v1(static_cast<pf_strategy_t>(&host), nullptr) == 0);
        std::error_code ignored;
        std::filesystem::remove(sink_path, ignored);
    }

    // 2. Timestamped FX series refused at stream_begin.
    {
        BareHost host;
        CHECK(host.configure_native(base_spec("refuse-fx", "1", "1")).status
              == NativeSetupStatus::Applied);
        const std::int64_t ts = warmup.timestamp;
        const double rate = 1.25;
        CHECK(host.set_account_currency_fx_series(&ts, &rate, 1));
        CHECK(!host.stream_begin(&warmup, 1, "", ""));
        CHECK(host.last_error().find("timestamped account-currency FX is not supported by streaming")
              != std::string::npos);
        CHECK(std::string(strategy_get_last_error_code(static_cast<pf_strategy_t>(&host)))
              == "run_mode_unsupported");
    }

    // 3. Foreign-instrument feeds refused at stream_begin.
    {
        BareHost host;
        auto spec = base_spec("refuse-inst", "1", "1");
        NativeInstrumentFeed foreign;
        foreign.instrument = "TEST:OTHER";
        foreign.tf = "1";
        foreign.bars.push_back(warmup);
        foreign.close_ms.push_back(warmup.timestamp + 60000LL);
        spec.instrument_feeds.push_back(foreign);
        CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
        CHECK(!host.stream_begin(&warmup, 1, "", ""));
        CHECK(host.last_error().find("native instrument feeds are not supported by streaming")
              != std::string::npos);
        CHECK(std::string(strategy_get_last_error_code(static_cast<pf_strategy_t>(&host)))
              == "run_mode_unsupported");
    }

    // 4. Monthly input goes on from month to month; a missing one is a gap.
    // expectation corrected: refused -> begun, because a stream takes every
    // timeframe that a run over history takes.
    {
        BareHost host;
        const auto monthly = [](int month) {
            return Bar{100.0, 102.0, 98.0, 101.0, 100.0, utc_ms(2025, month, 1)};
        };
        const Bar january = monthly(1);
        CHECK(host.configure_native(base_spec("monthly", "1M", "1M")).status
              == NativeSetupStatus::Applied);
        CHECK(host.stream_begin(&january, 1, "", ""));
        CHECK(host.last_error().empty());
        CHECK(host.stream_push_bar(monthly(2)));
        CHECK(!host.stream_push_bar(monthly(4)));
        CHECK(host.last_error().find("in-session gap: the first missing bar opens at 2025-03-01 00:00")
              != std::string::npos);
        CHECK(host.stream_push_bar(monthly(3)));
    }
}

}  // namespace

int main() {
    row_a_trailing_session_closed_bucket();
    row_b_live_history_buffer_vs_batch_lease();
    row_c_streaming_metrics_live_snapshot();
    row_d_phase_independent_order_fill_digest();
    row_stream_start_refusals();
    std::printf("test_issue_1165_stream_kernel_paths: %d checks, %d failures\n",
                checks, failures);
    return failures == 0 ? 0 : 1;
}
