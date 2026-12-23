// One point per script bar. A script's is the account after the last lot, or
// the close if none. A program's is the account at the close, where an entry's
// charge still waits for its own close.
#include "metrics_streaming_stop_fixture.hpp"
#include "report_modes_fix_fixture.hpp"
#include <pineforge/report_sink_writer.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <algorithm>
#include <cmath>
#include <type_traits>

namespace {
using namespace pineforge;
namespace fixture = metrics_streaming_test;
constexpr std::int64_t start = 1704067200000LL, minute = 60000;
using Bars = std::vector<Bar>;

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

struct Orders {
    double buy = 1, sell = 0;
    bool slipped = false, recalculate = false;
    double fee = 0;
};

struct Script final : source::PineStrategyHost {
    Orders orders;
    int calls = 0;

    explicit Script(Orders plan) : orders(plan) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.calc_on_order_fills = plan.recalculate;
        config.process_orders_on_close = plan.slipped;
        config.slippage = plan.slipped ? 2 : 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = plan.fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        ++calls;
        if (orders.slipped) {
            if (pine_bar_index() == 1) strategy_order("market", true, 1);
        } else if (pine_bar_index() == 0) {
            strategy_order("buy", true, orders.buy, 95);
            if (orders.sell) strategy_order("sell", false, orders.sell, 105);
        }
    }
};

struct Native final : NativeStrategyHost {
    Orders orders;
    int calls = 0;

    explicit Native(Orders plan, const Bars* pieces = nullptr) : orders(plan) {
        configure_run(1, pieces);
    }
    void configure_run(std::uint64_t number, const Bars* pieces = nullptr) {
        const auto& plan = orders;
        NativeRunSpec spec;
        spec.identity = {"last-lot", number};
        spec.input_tf = spec.script_tf = pieces ? "3" : "1";
        if (pieces) {
            IntrabarPath::lower_tf lower;
            lower.bars = *pieces;
            lower.tf = "1";
            spec.intrabar.value = lower;
        }
        spec.tickerid = "TEST:LOTS";
        spec.timezone = spec.chart_timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1000;
        spec.point_value = spec.price_tick = spec.account_fx = 1;
        spec.fee_kind = NativeFeeKind::CashPerUnit;
        spec.fee_value = plan.fee;
        if (!pieces) spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        spec.report_open_position_at_end = true;
        if (plan.recalculate) spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
        if (plan.slipped) {
            spec.close_execution = NativeCloseExecution::AfterCalculation;
            spec.slippage_ticks = 2;
        }
        require(configure_native(spec).status == NativeSetupStatus::Applied, "native setup");
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        using namespace native_order;
        ++calls;
        const auto send = [&](const Request& request) {
            require(submit(request).status == SubmitStatus::Accepted, "native submit");
        };
        if (orders.slipped) {
            if (context.coordinate.interval_index == 1) send({Transact{1}, "market", ""});
        } else if (calls == 1) {
            send({Transact{orders.buy}, "buy", "", Limit{95}});
            if (orders.sell) send({Transact{-orders.sell}, "sell", "", Limit{105}});
        }
    }
};

struct Report {
    ReportC value{};
    ~Report() { BacktestEngine::free_report(&value); }
};

using Curve = std::vector<pf_equity_point_t>;
const Bar seed{100, 100, 100, 100, 1, start};
// Low first. Both prices are crossed before the close at 101.
const Bar crossing{100, 110, 94, 101, 1, start + minute};
const pf_equity_point_t flat{start, 1000, 0};

void check_curve(const ReportC& report, const Curve& expected) {
    require(report.equity_curve && report.equity_curve_len == std::int64_t(expected.size()),
            "one point per script bar");
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& got = report.equity_curve[i];
        require(got.time_ms == expected[i].time_ms, "script bar open");
        require(got.equity == expected[i].equity, "equity of the point");
        require(got.open_profit == expected[i].open_profit, "gross profit of the point");
    }
}

// `realized` is the script's balance, less the charge of an entry still open.
void both(Orders orders, const Bars& bars, const Curve& last_lot, const Curve& closes,
          double realized, double open, bool aggregate = false) {
    Script script(orders);
    Native native(orders, aggregate ? &bars : nullptr);
    const auto n = static_cast<int>(bars.size());
    script.run(bars.data(), n, "1", aggregate ? "3" : "1", aggregate);
    if (aggregate) {
        // The whole OHLC alone would reach the high first.
        const Bar chart[]{seed, {100, 110, 85, 106, 3, start + 3 * minute}};
        native.run(chart, 2);
    } else {
        native.run(bars.data(), n);
    }
    for (BacktestEngine* host : {static_cast<BacktestEngine*>(&script),
                                 static_cast<BacktestEngine*>(&native)}) {
        require(host->last_error().empty(), "run");
        const bool program = host == &native;
        Report report;
        host->fill_report(&report.value);
        check_curve(report.value, program ? closes : last_lot);
        const auto& e = report.value.metrics.equity;
        // expectation corrected: a program's net profit counts the end row, its
        // open profit less the exit's charge, because that row counts like a
        // closed trade.
        const double net = program ? realized + open - orders.fee : realized;
        require(report.value.net_profit == net && e.open_pl == open, "end account");
        if (orders.recalculate)
            require(script.calls > n && native.calls > n, "fill calculations");
        if (orders.slipped || orders.fee) {
            require(report.value.trades_len == 1, "one terminal row");
            const auto& row = report.value.trades[0];
            require(row.open_at_end && row.entry_price == (orders.slipped ? 103 : 95)
                    && row.exit_price == 101 && row.pnl == open - 2 * orders.fee,
                    "terminal row uses the unslipped close and both charges");
            // The account at the close: 1000 + 6, less the charge a script has paid.
            const double ending = orders.slipped ? 998 : program ? 1006 : 1005;
            const double annual = (ending / 1000 - 1) * (365.25 * 1440) * 100;
            require(std::abs(e.cagr - annual) < 1e-8, "closing equity");
            // The program's closes are 1000 and 1006: nothing drops.
            if (orders.fee && program)
                require(e.max_equity_drawdown == 0 && std::isnan(e.calmar),
                        "no drop at the closes");
            else if (orders.fee)
                require(e.max_equity_drawdown_pct > 0
                        && std::abs(e.calmar - e.cagr / e.max_equity_drawdown_pct) < 1e-8,
                        "Calmar uses the closing account");
            // Each native run needs a fresh number under the same session key.
            if (program) native.configure_run(2);
            host->run(&seed, 1, "1", "1");
            Report reused;
            host->fill_report(&reused.value);
            require(host->last_error().empty() && reused.value.net_profit == 0
                    && reused.value.metrics.equity.open_pl == 0, "fresh account on reuse");
            check_curve(reused.value, {flat});
        }
    }
}

void prepare_stream(BacktestEngine& host, const Curve& points) {
    using namespace metrics;
    auto cfg = fixture::config();
    cfg.metrics_needed = kMetricsNeedAllV1 & ~(kMetricsNeedReturnsV1 | kMetricsNeedCurveV1);
    cfg.curve_available = 0;
    require(host.set_metrics_streaming_v1(StreamingSharpeV1::On, cfg.metrics_needed)
            == MetricsStreamingStatusV1::Ok, "stream configuration");
    MetricsPlainDeclarationV1 declaration;
    declaration.builtin_presenter = declaration.builtin_marks = declaration.builtin_scheduler = 1;
    MetricsPlainInputsV1 inputs;
    inputs.declaration = &declaration;
    inputs.module_contract_bound = inputs.historical_batch = inputs.equal_resolved_timeframes = 1;
    inputs.intrabar_none = inputs.builtin_host_marks = inputs.feed_tolerant_passthrough = 1;
    inputs.final_admitted_view_bound = 1;
    const auto plan = fixture::plan(fixture::source(points));
    MetricsExtentReceiptV1 receipt;
    require(host.admit_metrics_plain_v1(inputs, plan, &receipt) == MetricsStreamingStatusV1::Ok
            && receipt.plain_subset, "stream admission");
    require(host.prepare_metrics_streaming_v1(cfg, plan) == MetricsStreamingStatusV1::Ok,
            "stream preparation");
}

template<class Host>
void check_sink(const Bar* bars, const ReportC& reference) {
    // Three points and one trade fit in a single pipe buffer.
    int ends[2];
    require(::pipe(ends) == 0, "sink pipe");
    Host host(Orders{});
    const pf_report_sink_fd_v1 fd{sizeof fd, 1, ends[1], "last-lot"};
    require(host.set_report_sink_fd_v1(&fd) == 0, "sink setup");
    // Pine's whole-array presenter supports the ordinary sink, while a
    // native host can also request the STREAMED envelope.
    if constexpr (std::is_same_v<Host, Native>)
        require(host.set_report_mode_v1(ReportMode::STREAMED) == PF_REPORT_MODE_ACCEPTED,
                "streamed mode");
    host.run(bars, 3, "1", "1");
    require(host.last_error().empty(), "sink run");
    report_modes_fix::Envelope result;
    if constexpr (std::is_same_v<Host, Native>) {
        require(host.fill_report_envelope_v1(&result.value) == PF_REPORT_MODE_ACCEPTED
                && result.value.metadata.complete, "sink envelope");
    } else {
        host.fill_report(&result.value.report);
    }
    const auto receipt = report_modes_fix::receipt(host);
    require(receipt.complete && receipt.count_e == 3, "streamed points");
    require(std::memcmp(&reference.metrics, &result.value.report.metrics,
                        sizeof reference.metrics) == 0, "sink metrics");
    ::close(ends[1]);
    std::string bytes;
    char buffer[4096];
    for (;;) {
        const auto n = ::read(ends[0], buffer, sizeof buffer);
        require(n >= 0, "read sink");
        if (!n) break;
        bytes.append(buffer, static_cast<std::size_t>(n));
    }
    ::close(ends[0]);
    for (int i = 0; i < 3; ++i) {
        const auto& p = reference.equity_curve[i];
        const auto row = "[\"E\"," + std::to_string(p.time_ms) + ","
            + report_sink::f64(p.equity) + "," + report_sink::f64(p.open_profit) + "]";
        require(bytes.find(row) != std::string::npos, "streamed point");
    }
}

template<class Host>
void shapes() {
    using namespace metrics;
    constexpr auto feb = start + 31 * fixture::day, mar = start + 60 * fixture::day;
    const Bar bars[]{seed, {100, 200, 94, 195, 1, feb}, {85, 85, 85, 85, 1, mar}};
    // One unit bought at 95. The script samples the fill, the program the
    // close at 195.
    constexpr bool program = std::is_same_v<Host, Native>;
    const pf_equity_point_t middle = program ? pf_equity_point_t{feb, 1100, 100}
                                             : pf_equity_point_t{feb, 1000, 0};
    const Curve points{flat, middle, {mar, 990, -10}};
    Host full(Orders{}), summary(Orders{}), stream(Orders{});
    require(summary.set_equity_report_mode(ReportMode::SUMMARY_ONLY) == 0, "summary mode");
    prepare_stream(stream, points);
    for (Host* host : {&full, &summary, &stream}) {
        host->run(bars, 3, "1", "1");
        require(host->last_error().empty() && host->equity_logical_point_count() == 3,
                "three calendar observations");
    }
    Report reference, pending, folded, streamed;
    full.fill_report(&reference.value);
    check_curve(reference.value, points);
    check_sink<Host>(bars, reference.value);
    summary.fill_report(&pending.value);
    const auto* first = summary.equity_summary_snapshot();
    require(first && first->month_returns.count == 2 && first->bars_in_market == 2,
            "monthly fold");
    EquityMetricsSecondPass second(*first);
    for (const auto& point : points)
        second.fold(point, equity_month_key(point.time_ms, "UTC"), true, point.time_ms != start);
    require(summary.install_equity_ratio_result(second.finish()), "summary point witness");
    summary.fill_report(&folded.value);
    stream.fill_report(&streamed.value);
    MetricsExtentReceiptV1 receipt;
    require(stream.metrics_extent_receipt_v1(&receipt) == MetricsStreamingStatusV1::Ok
            && receipt.route == MetricsRatioRouteV1::Streaming, "streamed ratios");
    const auto& e = reference.value.metrics.equity;
    // The script's returns are 0 and -1%, the program's 10% and -10%.
    const double first_return = program ? .1 : 0, second_return = program ? -.1 : -.01;
    const auto check = [&](double sharpe, double sortino, double frequency) {
        const double rf = .02 / frequency;
        const double excess = ((first_return + second_return) / 2 - rf) * std::sqrt(frequency);
        const double spread = std::abs(first_return - second_return) / std::sqrt(2.0);
        const double one = std::min(first_return - rf, 0.0);
        const double two = std::min(second_return - rf, 0.0);
        const double down = std::sqrt((one * one + two * two) / 2);
        require(std::abs(sharpe - excess / spread) < 1e-10, "Sharpe");
        require(std::abs(sortino - excess / down) < 1e-10, "Sortino");
    };
    check(e.sharpe_monthly, e.sortino_monthly, 12);
    check(e.sharpe_bar, e.sortino_bar, 2 * 365.25 / 60);
    for (const auto* result : {&folded.value, &streamed.value}) {
        require(!result->equity_curve && !result->equity_curve_len, "omitted curve");
        require(std::memcmp(&e, &result->metrics.equity, sizeof e) == 0, "same equity metrics");
    }
}
} // namespace

int main() {
    const auto t = start + minute;
    const Bars bars{seed, crossing};
    // In each row the first curve is the script's and the second the program's.
    // expectation corrected: the program's points move from the last lot to
    // the bar's close, because that is where a program's account is measured.
    // Flat after the sale: both valuations give 1000 + (105 - 95).
    both({1, 1}, bars, {flat, {t, 1010, 0}}, {flat, {t, 1010, 0}}, 10, 0);
    // Entry at 95, then no fill: 1000/0 at the fill and 1006/6 at the close,
    // 1008/8 at the next close on both hosts.
    both({}, {seed, crossing, {101, 104, 100, 103, 1, t + minute}},
         {flat, {t, 1000, 0}, {t + minute, 1008, 8}},
         {flat, {t, 1006, 6}, {t + minute, 1008, 8}}, 0, 8);
    // One sold and one left: 1020/10 at the fill and 1016/6 at the close.
    both({2, 1}, bars, {flat, {t, 1020, 10}}, {flat, {t, 1016, 6}}, 10, 6);
    // Turn short at 105: 1010/0 at the fill and 1014/4 at the close.
    both({1, 2}, bars, {flat, {t, 1010, 0}}, {flat, {t, 1014, 4}}, 10, 4);
    // Slipped last-bar entry at 103: 1000/0 at the fill and 998/-2 at the close.
    both({1, 0, true}, bars, {flat, {t, 1000, 0}}, {flat, {t, 998, -2}}, 0, -2);
    // A fill recalculation adds no point.
    both({1, 0, false, true}, bars, {flat, {t, 1000, 0}}, {flat, {t, 1006, 6}}, 0, 6);
    // Buy on piece one, sell on piece two, no fill on three: 1020/10 at the
    // sale and 1021/11 at the close.
    both({2, 1}, {seed, {100, 100, 100, 100, 1, t}, {100, 100, 100, 100, 1, t + minute},
                  {100, 101, 85, 99, 1, t + 2 * minute}, {99, 110, 99, 108, 1, t + 3 * minute},
                  {108, 109, 104, 106, 1, t + 4 * minute}},
         {flat, {t + 2 * minute, 1020, 10}}, {flat, {t + 2 * minute, 1021, 11}}, 10, 11, true);
    shapes<Script>();
    shapes<Native>();
    // Final entry with a fee: the script has paid it, the program books it with
    // the close. The quoted row earns 4 on both hosts.
    both({1, 0, false, false, 1}, bars, {flat, {t, 999, 0}}, {flat, {t, 1006, 6}}, -1, 6);
}
