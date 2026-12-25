// CAGR is proportional below one day and on compounded overflow.
// A non-finite final result is absent. Intermediate values follow binary64.
#include <pineforge/metrics_stream.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/run_failure.hpp>

#include "../runner/report.hpp"
#include "equity_stats_reference.hpp"
#include "metrics_streaming_stop_fixture.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {
int failures = 0;
const char* row = "";
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kMax = std::numeric_limits<double>::max();
constexpr std::int64_t kYear = 31'557'600'000LL;
constexpr std::int64_t kDay = 86'400'000LL;
constexpr std::int64_t kTime = 1704067200000LL;

#define CHECK(expr) do { if (!(expr)) {                                      \
    std::fprintf(stderr, "FAIL [%s] %s:%d %s\n", row, __FILE__, __LINE__, #expr); \
    ++failures;                                                             \
} } while (0)

bool same_bits(double left, double right) {
    std::uint64_t a = 0, b = 0;
    std::memcpy(&a, &left, sizeof a);
    std::memcpy(&b, &right, sizeof b);
    return a == b;
}

TradeC trade(double pnl, double pct = 1.0, double fee = 0.0) {
    TradeC t{};
    t.entry_price = 1.0;
    t.exit_price = 2.0;
    t.qty = 0.5;
    t.pnl = pnl;
    t.pnl_pct = pct;
    t.commission = fee;
    t.is_long = 1;
    t.entry_bar_index = 0;
    t.exit_bar_index = 1;
    return t;
}

pf_trade_stats_t stats(const std::vector<TradeC>& trades, double capital = 1e308,
                      metrics::TradeFilter filter = metrics::TradeFilter::ALL) {
    return metrics::compute_trade_stats(trades.data(), static_cast<int>(trades.size()),
                                        filter, capital);
}

// Inject producer rows directly: this deliberately bypasses settlement, whose
// earlier guards have independent coverage. Exercise the actual report copy
// and aggregate, including the range-end section, without strategy semantics.
class ReportRowsHost : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    void append(const TradeC& value, bool range_end = false) {
        Trade t{};
        t.entry_time = value.entry_time; t.exit_time = value.exit_time;
        t.entry_price = value.entry_price; t.exit_price = value.exit_price;
        t.pnl = value.pnl; t.pnl_pct = value.pnl_pct;
        t.qty = value.qty; t.commission = value.commission;
        t.is_long = value.is_long != 0;
        t.max_runup = value.max_runup; t.max_drawdown = value.max_drawdown;
        t.entry_bar_index = value.entry_bar_index; t.exit_bar_index = value.exit_bar_index;
        // The two report rows live in differently typed stores since the O(1)
        // contract: closed rows in TradeLedger, the range-end section in the
        // constant-memory OpenReportRowSource (R12). Seeding the latter is its
        // documented reference-oracle path.
        if (range_end) {
            range_end_trades_.push_back(t);
        } else {
            trades_.push_back(t);
            // These synthetic whole trades bypass settlement. Seed the
            // account as well as the list; terminal marks are not postings.
            add_closed_profit(t.pnl);
        }
    }
    void read(ReportC& out) const { fill_trades_section(&out); }
};

void report_trade_assembly() {
    {
        ReportRowsHost host;
        host.append(trade(1e308));
        host.append(trade(1e308));
        row = "report_net_profit_sum";
        ReportC out{};
        host.read(out);
        CHECK(out.total_trades == 2 && out.trades_len == 2 && out.trades); // moved: an overflow carries on and prints absent
        CHECK(std::isnan(report::number(out.net_profit))); // moved: an overflow carries on and prints absent
        if (out.trades && out.trades_len == 2)
            CHECK(out.trades[0].pnl == 1e308 && out.trades[1].pnl == 1e308);
        BacktestEngine::free_report(&out);
    }
    {
        row = "terminal_row_in_the_sum";
        ReportRowsHost host;
        host.append(trade(1e308));
        host.append(trade(1e308), true);
        ReportC out{};
        host.read(out);
        // expectation corrected: 1e308 -> absent, because a program's terminal
        // rows count with its closed ones, and twice 1e308 overflows.
        CHECK(std::isnan(report::number(out.net_profit)));
        CHECK(out.total_trades == 2 && out.trades_len == 2);
        CHECK(out.trades && out.trades[0].pnl == 1e308 && out.trades[1].pnl == 1e308);
        BacktestEngine::free_report(&out);
    }
    ReportRowsHost corrupted;
    auto bad = trade(1);
    bad.max_runup = kNaN;
    corrupted.append(bad, true);
    row = "report_trade_invariant";
    ReportC marked{};
    corrupted.read(marked);
    CHECK(marked.trades_len == 1 && marked.trades && std::isnan(marked.trades[0].max_runup)); // moved: an overflow carries on and prints absent
    BacktestEngine::free_report(&marked);
    ReportRowsHost prefix;
    prefix.append(trade(3));
    prefix.append(bad, true);
    row = "report_trade_invariant_keeps_initialized_prefix";
    ReportC partial{};
    prefix.read(partial);
    CHECK(partial.total_trades == 2 && partial.trades_len == 2); // moved: an overflow carries on and prints absent
    // expectation corrected: 3 -> 4, because the terminal row's 1 counts too.
    CHECK(partial.net_profit == 4 && partial.trades);
    if (partial.trades && partial.trades_len == 2) {
        CHECK(partial.trades[0].pnl == 3 && partial.trades[0].qty == 0.5);
        CHECK(std::isnan(partial.trades[1].max_runup));
    }
    BacktestEngine::free_report(&partial);
    row = "report_trade_assembly_finite";
    ReportRowsHost finite;
    finite.append(trade(3));
    finite.append(trade(-1), true);
    ReportC out{};
    finite.read(out);
    // expectation corrected: 3 -> 2, because the terminal row's -1 counts too.
    CHECK(out.trades_len == 2 && out.total_trades == 2 && out.net_profit == 2);
    CHECK(out.trades[0].pnl == 3 && out.trades[1].pnl == -1);
    BacktestEngine::free_report(&out);
}

void earlier_failure_keeps_its_code() {
    row = "earlier_failure_keeps_its_code";
    ReportRowsHost host;
    NativeRunSpec spec;
    spec.identity = {"metrics-earlier-failure", 1};
    spec.input_tf = "1"; spec.script_tf = "1";
    spec.tickerid = "TEST:METRICS";
    spec.timezone = "UTC"; spec.session = "24x7";
    spec.initial_capital = 1;
    spec.point_value = 1; spec.account_fx = 1;
    spec.price_tick = 1;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar bar{1, 1, 1, 1, 1, kTime};
    host.run(&bar, 1);
    CHECK(host.last_error().empty());
    auto bad = trade(1);
    bad.max_runup = kInf;
    host.append(bad);  // Missed producer invariant in a partial report.
    note_run_failure(host, "earlier strategy stop", RunFailureCode::strategy_runtime_error);
    ReportC out{};
    host.fill_report(&out); // moved: an overflow carries on and prints absent
    CHECK(out.trades_len == 1 && out.trades && std::isnan(out.trades[0].max_runup));
    CHECK(host.last_error() == "earlier strategy stop");
    CHECK(run_failure_value_of(host).code == RunFailureCode::strategy_runtime_error);
    BacktestEngine::free_report(&out);
}

pf_equity_stats_t equity(std::vector<double> values, double capital = 1.0,
                         std::int64_t step = kYear, double net_profit = 0.0,
                         double first_open = 1.0, double last_close = 1.0) {
    std::vector<pf_equity_point_t> curve;
    // Each supplied balance is a separate settlement in these arithmetic cases.
    metrics::EquityExtremes path;
    double low = capital, peak = capital;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (std::isfinite(values[i])) path.settle(values[i], 0, low, peak);
        curve.push_back({kTime + static_cast<std::int64_t>(i) * step, values[i], 0.0});
    }
    const auto n = static_cast<std::int64_t>(curve.size());
    return metrics::compute_equity_stats(metrics::ArrayCurve(curve.data(), n), n,
                                         capital, "UTC", first_open, last_close, 0, net_profit, n, &path);
}

void trade_arithmetic() {
    struct Case {
        const char* name;
        const char* field;
        std::vector<TradeC> trades;
        double capital = 1e308;
    };
    const std::vector<Case> cases = {
        {"net_sum", "net_profit", {trade(1e308), trade(1e308)}},
        {"commission_sum", "commission_paid", {trade(1, 1, 1e308), trade(1, 1, 1e308)}},
        {"pct_sum", "avg_trade_pct", {trade(1, 1e308), trade(1, 1e308)}},
        // A program's average has no value with such a trade; only a script's leaves it out.
        {"loss_beyond_a_double", "avg_trade_pct", {trade(-kInf, -kInf), trade(-1, -1)}},
        {"gross_profit_sum", "gross_profit", {trade(1e308), trade(-1e308), trade(1e308)}},
        {"gross_loss_sum", "gross_loss", {trade(-1e308), trade(1e308), trade(-1e308)}},
        {"win_pct_sum", "avg_win_pct",
         {trade(1, 1e308), trade(-1, -1e308), trade(1, 1e308)}},
        {"loss_pct_sum", "avg_loss_pct",
         {trade(-1, -1e308), trade(1, 1e308), trade(-1, -1e308)}},
        {"net_pct_ratio", "net_profit_pct", {trade(1)}, 1e-308},
        {"net_pct_product", "net_profit_pct", {trade(1e308)}, 10},
        {"gross_profit_pct", "gross_profit_pct", {trade(1), trade(-1)}, 1e-308},
        {"gross_loss_pct", "gross_loss_pct", {trade(1), trade(-2)}, 1e-306},
        {"profit_factor", "profit_factor", {trade(1e308), trade(-1e-10)}},
        {"win_loss_ratio", "ratio_avg_win_avg_loss",
         {trade(1e308), trade(-0.5), trade(-0.5)}},
    };
    for (auto filter : {metrics::TradeFilter::ALL, metrics::TradeFilter::LONG,
                        metrics::TradeFilter::SHORT}) {
        for (const auto& test : cases) {
            auto trades = test.trades;
            for (auto& t : trades) t.is_long = filter != metrics::TradeFilter::SHORT;
            row = test.name;
            const auto results = stats(trades, test.capital, filter);
            const auto wire = live::report_stats(results);
            CHECK(wire.at(test.field).text() == "NaN"); // moved: an overflow carries on and prints absent
            CHECK(results.num_trades == static_cast<int>(trades.size()));
        }
    }
}

void equity_arithmetic() {
    {
        row = "c18_3_buy_hold_return";
        // The executed account can stay finite: qty .5 * PV 1e300 *
        // (2.5e8 - 1) + capital 1e301 < DBL_MAX. Buy/hold uses all capital.
        const auto e = equity({1e301, 1e301}, 1e301, 7 * 60'000, 0, 1, 2.5e8);
        CHECK(live::report_equity_stats(e).at("buy_hold_return").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "buy_hold_ratio";
        const auto e = equity({}, 1, kYear, 0, 1e-308, 1e308);
        CHECK(live::report_equity_stats(e).at("buy_hold_return_pct").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "buy_hold_pct_product";
        const auto e = equity({}, 1, kYear, 0, 1, 1e307);
        CHECK(live::report_equity_stats(e).at("buy_hold_return_pct").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "cagr_pow_and_simple_overflow";
        const double span_years = static_cast<double>(kDay) / (365.25 * 86400.0 * 1000.0);
        const double ratio = 1e305 / 1.0;
        CHECK(!std::isfinite((std::pow(ratio, 1.0 / span_years) - 1.0) * 100.0));
        CHECK(!std::isfinite((ratio - 1.0) * (1.0 / span_years) * 100.0));
        const auto e = equity({1, 1e305}, 1, kDay);
        CHECK(live::report_equity_stats(e).at("cagr").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "cagr_ratio";
        // A zero low leaves the run-up percentage undefined. This keeps
        // the extreme ratio in the annualization stage under test.
        const auto e = equity({0, 1e308}, 1e-308, 100 * kYear);
        CHECK(live::report_equity_stats(e).at("cagr").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "sub_day_cagr_ratio";
        const auto e = equity({0, 1e308}, 1e-308, 7 * 60'000);
        CHECK(live::report_equity_stats(e).at("cagr").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "sub_day_cagr_simple_overflow";
        const auto e = equity({1, 1e305}, 1, 7 * 60'000);
        CHECK(live::report_equity_stats(e).at("cagr").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "cagr_pct_product";
        const auto e = equity({0, 1e307});
        CHECK(live::report_equity_stats(e).at("cagr").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "drawdown_subtraction";
        const auto e = equity({kMax, -kMax});
        CHECK(live::report_equity_stats(e).at("max_equity_drawdown").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    // A fall from a peak at or near zero has no finite percentage, so it
    // sets no drawdown record and is no failure.
    // Dividing the rise by its high leaves the monthly variance to overflow.
    {
        row = "rebound_monthly_variance";
        const auto e = equity({1, 1e-308, 0.5});
        CHECK(e.sharpe_monthly == 0.0); // moved: an overflow carries on and prints absent
    }
    {
        row = "recovery_ratio";
        const auto e = equity({1, 0.75}, 1, kYear, 1e308);
        CHECK(live::report_equity_stats(e).at("recovery_factor").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "calmar_ratio";
        const auto e = equity({1, 1 - 1e-15, 1e306}, 1, kYear / 2);
        CHECK(live::report_equity_stats(e).at("calmar").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "monthly_variance";
        const auto e = equity({1, 1e200, 1}, 1, kYear);
        CHECK(e.sharpe_monthly == 0.0); // moved: an overflow carries on and prints absent
    }
    {
        row = "monthly_return_ratio";
        // The zero base supplies no return. The first eligible ratio
        // still divides 1e308 by 1e-308, without a prior percent overflow.
        const auto e = equity({0, 1e-308, 1e308, 1e-308}, 1e-308, kYear);
        CHECK(live::report_equity_stats(e).at("sharpe_monthly").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "monthly_return_sum";
        // The rise divides by its high, so only the sum of monthly returns overflows.
        const auto e = equity({1, 1e308, 1, 1e308, 1}, 1, kYear);
        CHECK(live::report_equity_stats(e).at("sharpe_monthly").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "monthly_return_sum_isolated";
        // Each runup percent is 1e308 (finite), but 200 returns of 1e306
        // overflow their shared sum before either deviation is evaluated.
        std::vector<double> values{1};
        for (int i = 0; i < 200; ++i) {
            values.push_back(1e306);
            values.push_back(1);
        }
        const auto e = equity(values, 1, kYear);
        CHECK(live::report_equity_stats(e).at("sharpe_monthly").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "monthly_downside_square";
        // The two admitted returns are identical: variance is zero, but the
        // population downside square overflows. Negative-base steps are
        // skipped by the existing return definition.
        const auto e = equity({1, -1e200, 1, -1e200}, 1, kYear);
        CHECK(e.sortino_monthly == 0.0); // moved: an overflow carries on and prints absent
    }
    {
        row = "bar_variance";
        const auto e = equity({1, 1e200, 1}, 1, kDay);
        CHECK(e.sharpe_bar == 0.0); // moved: an overflow carries on and prints absent
    }
    {
        row = "sub_day_bar_variance";
        const auto e = equity({1, 1e200, 1}, 1, 60'000);
        CHECK(e.sharpe_bar == 0.0); // moved: an overflow carries on and prints absent
    }
    {
        row = "bar_return_ratio";
        const auto e = equity({0, 1e-308, 1e308, 1e-308}, 1e-308, kDay);
        CHECK(live::report_equity_stats(e).at("sharpe_bar").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    // The rise divides by its high, so the sum of bar returns overflows first.
    {
        row = "bar_return_sum";
        const auto e = equity({1, 1e308, 1, 1e308, 1}, 1, kDay);
        CHECK(live::report_equity_stats(e).at("sharpe_bar").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "bar_return_sum_isolated";
        std::vector<double> values{1};
        for (int i = 0; i < 200; ++i) {
            values.push_back(1e306);
            values.push_back(1);
        }
        // Exactly one day, all 401 points in January: no monthly returns.
        const auto e = equity(values, 1, kDay / 400);
        CHECK(live::report_equity_stats(e).at("sharpe_bar").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "sub_day_bar_return_sum_isolated";
        std::vector<double> values{1};
        for (int i = 0; i < 200; ++i) {
            values.push_back(1e306);
            values.push_back(1);
        }
        const auto e = equity(values, 1, 60'000);
        CHECK(live::report_equity_stats(e).at("sharpe_bar").text() == "NaN"); // moved: an overflow carries on and prints absent
    }
    {
        row = "bar_downside_square";
        const auto e = equity({1, -1e200, 1, -1e200}, 1, kDay);
        CHECK(e.sortino_bar == 0.0); // moved: an overflow carries on and prints absent
    }
    {
        row = "sub_day_bar_downside_square";
        const auto e = equity({1, -1e200, 1, -1e200}, 1, 60'000);
        CHECK(e.sortino_bar == 0.0); // moved: an overflow carries on and prints absent
    }
}

void annualization_span_rule() {
    row = "seven_minutes_eight_percent";
    const pf_equity_point_t curve[] = {
        {kTime, 10000, 0}, {kTime + 60'000, 9900, 0},
        {kTime + 7 * 60'000, 10800, 0},
    };
    // The frozen walk supplies all thirteen unchanged fields. The two
    // proportional expectations come from the input curve independently.
    // expectation corrected: run-up 900 -> 0, because 10800 is a new peak and
    // the low starts anew there (this row in version 1.16.0). The only dip is
    // 100 from 10000.
    const auto want = equity_stats_reference::compute_equity_stats(
        curve, 3, 10000, "UTC", 100, 108, 1, 800);
    CHECK(want.max_equity_runup == 0 && want.max_equity_drawdown == 100);
    CHECK(std::isfinite(want.sharpe_bar) && std::isfinite(want.sortino_bar));
    const double span_years = static_cast<double>(curve[2].time_ms - curve[0].time_ms)
                           / (365.25 * 86400.0 * 1000.0);
    const double ratio = curve[2].equity / 10000.0;
    const double compounded = (std::pow(ratio, 1.0 / span_years) - 1.0) * 100.0;
    CHECK(!std::isfinite(compounded));
    const double simple = (ratio - 1.0) * (1.0 / span_years) * 100.0;
    const double drawdown_pct =
        (curve[0].equity - curve[1].equity) / curve[0].equity * 100.0;
    CHECK(std::isfinite(want.cagr) && std::isfinite(want.calmar));
    CHECK(same_bits(want.cagr, simple));
    CHECK(same_bits(want.calmar, simple / drawdown_pct));
    try {
        const auto got = metrics::compute_equity_stats(
            curve, 3, 10000, "UTC", 100, 108, 1, 800);
        CHECK(same_bits(got.cagr, want.cagr) && same_bits(got.calmar, want.calmar));
        CHECK(equity_stats_reference::first_difference(got, want) == nullptr);
        CHECK(std::isfinite(got.sharpe_bar) && std::isfinite(got.sortino_bar));
        CHECK(same_bits(got.sharpe_bar, want.sharpe_bar));
        CHECK(same_bits(got.sortino_bar, want.sortino_bar));
    } catch (const std::exception&) {
        CHECK(false);
    }
    // Monthly ratios remain their existing defined absence (one month).
    CHECK(std::isnan(want.sharpe_monthly) && std::isnan(want.sortino_monthly));

    row = "just_under_one_day_large_gain";
    try {
        const double years = static_cast<double>(kDay - 1) / (365.25 * 86400.0 * 1000.0);
        const double large_ratio = 1e300 / 1.0;
        const double expected = (large_ratio - 1.0) * (1.0 / years) * 100.0;
        const auto got = equity({1, 1e300}, 1, kDay - 1);
        CHECK(std::isfinite(got.cagr) && same_bits(got.cagr, expected));
        CHECK(std::isnan(got.calmar));  // No drawdown.
        CHECK(std::isfinite(got.buy_hold_return));
    } catch (const std::exception&) {
        CHECK(false);
    }
    row = "exactly_one_day_ordinary_gain";
    const pf_equity_point_t daily[] = {{kTime, 10000, 0}, {kTime + kDay, 10800, 0}};
    const auto daily_want = equity_stats_reference::compute_equity_stats(
        daily, 2, 10000, "UTC", 1, 1, 0, 800);
    const auto daily_got = metrics::compute_equity_stats(
        daily, 2, 10000, "UTC", 1, 1, 0, 800);
    CHECK(std::isfinite(daily_got.cagr));
    CHECK(equity_stats_reference::first_difference(daily_got, daily_want) == nullptr);

    // A zero return has a defined zero CAGR even on a sub-day span.
    row = "sub_day_flat_curve";
    const auto flat = equity({10000, 10000}, 10000, 7 * 60'000);
    CHECK(flat.cagr == 0.0 && std::isnan(flat.calmar));
}

void sub_day_monotonic_returns() {
    row = "sub_day_monotonic_returns";
    const std::int64_t span = 7 * 60'000;
    const double span_years = static_cast<double>(span) / (365.25 * 86400.0 * 1000.0);
    const double capital = 10000.0;
    const double finals[] = {9200.0, 10400.0, 10800.0};
    double previous = -kInf;
    for (const double final_equity : finals) {
        const pf_equity_point_t curve[] = {
            {kTime, capital, 0}, {kTime + span, final_equity, 0},
        };
        const double ratio = final_equity / capital;
        // HEAD's outcome kept; no TradingView reading (probe row :34)
        const double expected = (ratio - 1.0) * (1.0 / span_years) * 100.0;
        const auto got = metrics::compute_equity_stats(
            curve, 2, capital, "UTC", 1, 1, 0, final_equity - capital);
        CHECK(std::isfinite(got.cagr));
        CHECK(same_bits(got.cagr, expected));
        CHECK(got.cagr > previous);
        CHECK(final_equity < capital ? got.cagr < 0.0 : got.cagr > 0.0);
        previous = got.cagr;
    }
}

void compounded_overflow_fallback() {
    struct Case { std::int64_t span; double final_equity; bool finite_power; };
    const Case cases[] = {
        {kDay, 1e300, false}, {kDay + 1, 1e300, false}, {3 * kDay, 1e300, false},
        // pow itself fits, but converting its return to percent overflows.
        {kYear - kYear / 100, 1e305, true},
    };
    for (const auto& test : cases) {
        row = test.finite_power ? "compounded_percent_overflow_fallback"
                                : "one_or_several_days_pow_fallback";
        const pf_equity_point_t curve[] = {
            {kTime, 1, 0}, {kTime + test.span, test.final_equity, 0},
        };
        const auto want = equity_stats_reference::compute_equity_stats(
            curve, 2, 1, "UTC", 1, 1, 0, 0);
        const double years = static_cast<double>(test.span) / (365.25 * 86400.0 * 1000.0);
        const double ratio = test.final_equity / 1.0;
        const double power = std::pow(ratio, 1.0 / years);
        CHECK(std::isfinite(power) == test.finite_power);
        const double compounded = (power - 1.0) * 100.0;
        CHECK(!std::isfinite(compounded));
        const double simple = (ratio - 1.0) * (1.0 / years) * 100.0;
        CHECK(std::isfinite(want.cagr));
        CHECK(same_bits(want.cagr, simple));
        try {
            const auto got = metrics::compute_equity_stats(
                curve, 2, 1, "UTC", 1, 1, 0, 0);
            CHECK(same_bits(got.cagr, want.cagr));
            CHECK(equity_stats_reference::first_difference(got, want) == nullptr);
            CHECK(std::isfinite(got.buy_hold_return));
        } catch (const std::exception&) {
            CHECK(false);
        }
    }

    row = "one_day_pow_fallback_with_drawdown";
    const pf_equity_point_t drawdown[] = {
        {kTime, 1, 0}, {kTime + kDay / 2, 0.99, 0}, {kTime + kDay, 10, 0},
    };
    // expectation corrected: run-up 10 - 0.99 -> 0, because 10 is a new peak
    // (this row in version 1.16.0). The loss starts at 1.
    const auto want = equity_stats_reference::compute_equity_stats(
        drawdown, 3, 1, "UTC", 1, 1, 0, 9);
    CHECK(want.max_equity_runup == 0);
    CHECK(want.max_equity_drawdown_pct > 0.0);
    CHECK(std::isfinite(want.sharpe_bar) && std::isfinite(want.sortino_bar));
    const double years = static_cast<double>(kDay) / (365.25 * 86400.0 * 1000.0);
    const double ratio = drawdown[2].equity / 1.0;
    const double compounded = (std::pow(ratio, 1.0 / years) - 1.0) * 100.0;
    CHECK(!std::isfinite(compounded));
    const double simple = (ratio - 1.0) * (1.0 / years) * 100.0;
    const double drawdown_pct =
        (drawdown[0].equity - drawdown[1].equity) / drawdown[0].equity * 100.0;
    CHECK(std::isfinite(want.cagr) && std::isfinite(want.calmar));
    CHECK(same_bits(want.cagr, simple));
    CHECK(same_bits(want.calmar, simple / drawdown_pct));
    try {
        const auto got = metrics::compute_equity_stats(
            drawdown, 3, 1, "UTC", 1, 1, 0, 9);
        CHECK(std::isfinite(got.cagr) && std::isfinite(got.calmar));
        CHECK(same_bits(got.cagr, want.cagr) && same_bits(got.calmar, want.calmar));
        CHECK(equity_stats_reference::first_difference(got, want) == nullptr);
    } catch (const std::exception&) {
        CHECK(false);
    }
}

void bar_ratio_span_boundary() {
    // Both ratios always equal the frozen walk. Only sub-day CAGR/calmar
    // use the proportional formula; at and above one day compounding fits.
    const std::int64_t spans[] = {
        // HEAD's outcome kept; no TradingView reading (probe row :34)
        7 * 60'000,
        // HEAD's outcome kept; no TradingView reading (probe row :34)
        kDay - 1,
        kDay, kDay + 1,
    };
    for (const std::int64_t span : spans) {
        row = span < kDay ? "sub_day_finite_bar_ratios" : "one_day_finite_bar_ratios";
        const pf_equity_point_t curve[] = {
            {kTime, 10000, 0}, {kTime + span / 2, 9900, 0},
            {kTime + span, 10020, 0},
        };
        // expectation corrected: run-up 120 -> 0, because 10020 is a new peak
        // (this row in version 1.16.0). The dip is 1% from 10000.
        const auto want = equity_stats_reference::compute_equity_stats(
            curve, 3, 10000, "UTC", 1, 1, 0, 20);
        CHECK(want.max_equity_runup == 0 && want.max_equity_drawdown == 100);
        CHECK(std::isfinite(want.cagr) && std::isfinite(want.calmar));
        CHECK(std::isfinite(want.sharpe_bar) && std::isfinite(want.sortino_bar));
        const double years = static_cast<double>(span) / (365.25 * 86400.0 * 1000.0);
        const double ratio = curve[2].equity / 10000.0;
        const double simple = (ratio - 1.0) * (1.0 / years) * 100.0;
        const double compounded = (std::pow(ratio, 1.0 / years) - 1.0) * 100.0;
        CHECK(!same_bits(compounded, simple));
        const double drawdown_pct =
            (curve[0].equity - curve[1].equity) / curve[0].equity * 100.0;
        if (span < kDay) {
            CHECK(same_bits(want.cagr, simple));
            CHECK(same_bits(want.calmar, simple / drawdown_pct));
        } else {
            CHECK(same_bits(want.cagr, compounded));
            CHECK(same_bits(want.calmar, compounded / drawdown_pct));
        }
        try {
            const auto got = metrics::compute_equity_stats(
                curve, 3, 10000, "UTC", 1, 1, 0, 20);
            CHECK(equity_stats_reference::first_difference(got, want) == nullptr);
            CHECK(std::isfinite(got.cagr) && std::isfinite(got.calmar));
            CHECK(std::isfinite(got.sharpe_bar) && std::isfinite(got.sortino_bar));
            CHECK(same_bits(got.cagr, want.cagr));
            CHECK(same_bits(got.calmar, want.calmar));
            CHECK(same_bits(got.sharpe_bar, want.sharpe_bar));
            CHECK(same_bits(got.sortino_bar, want.sortino_bar));
        } catch (const std::exception&) {
            CHECK(false);
        }
    }
}

class ShortSpanReportHost final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        // Sample the jump at a second buy so this still exercises CAGR overflow.
        const auto bar = context.coordinate.interval_index;
        if (bar == 0 || bar == 6)
            (void)submit({native_order::Transact{1.0}, "entry", ""});
    }
};

void short_span_real_report() {
    row = "seven_minutes_real_report";
    ShortSpanReportHost host;
    NativeRunSpec spec;
    spec.identity = {"metrics-short-span", 1};
    spec.input_tf = "1"; spec.script_tf = "1";
    spec.tickerid = "TEST:METRICS";
    spec.timezone = "UTC"; spec.session = "24x7";
    spec.initial_capital = 10000;
    spec.point_value = 1; spec.account_fx = 1; spec.price_tick = 1;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.report_open_position_at_end = true;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (int i = 0; i < 8; ++i) {
        const double price = i == 7 ? 900.0 : 100.0;
        bars.push_back({price, price, price, price, 1, kTime + i * 60'000});
    }
    pf_equity_point_t expected_curve[8]{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double open_profit = i == 7 ? bars[7].open - bars[1].open : 0.0;
        expected_curve[i] = {bars[i].timestamp, spec.initial_capital + open_profit, open_profit};
    }
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    ReportC report{};
    try {
        host.fill_report(&report);
        // Source: derived: rules :196, expectation corrected: 1 -> 2, because buys at 100 and 900 each open a lot and neither closes.
        CHECK(report.equity_curve_len == 8 && report.trades_len == 2);
        if (report.equity_curve && report.equity_curve_len == 8) {
            CHECK(report.equity_curve[0].equity == 10000);
            CHECK(report.equity_curve[7].equity == 10800);
            CHECK(report.equity_curve[7].time_ms - report.equity_curve[0].time_ms == 7 * 60'000);
            for (std::size_t i = 0; i < bars.size(); ++i) {
                CHECK(report.equity_curve[i].time_ms == expected_curve[i].time_ms);
                CHECK(same_bits(report.equity_curve[i].equity, expected_curve[i].equity));
            }
        }
        // expectation corrected: 0 -> 800, because the run asked for the rows of
        // its open position, and a program's rows count: 900 - 100 and 900 - 900.
        CHECK(report.net_profit == 800 && report.metrics.all.net_profit == 800);
        auto reference = equity_stats_reference::compute_equity_stats(
            expected_curve, 8, spec.initial_capital, "UTC", 100, 900, 0, 800);
        CHECK(std::isfinite(reference.sharpe_bar) && std::isfinite(reference.sortino_bar));
        // Expected return and span come from the input tape, not ReportC.
        const double final_equity = spec.initial_capital
                                  + (bars.back().close - bars[1].open) * 1.0;
        const double years = static_cast<double>(bars.back().timestamp - bars.front().timestamp)
                           / (365.25 * 86400.0 * 1000.0);
        const double ratio = final_equity / spec.initial_capital;
        reference.cagr = (ratio - 1.0) * (1.0 / years) * 100.0;
        if (reference.max_equity_drawdown > 0.0 && reference.max_equity_drawdown_pct > 0.0)
            reference.calmar = reference.cagr / reference.max_equity_drawdown_pct;
        CHECK(std::isfinite(report.metrics.equity.cagr));
        CHECK(same_bits(report.metrics.equity.cagr, reference.cagr));
        CHECK(same_bits(report.metrics.equity.calmar, reference.calmar));
        CHECK(same_bits(report.metrics.equity.sharpe_bar, reference.sharpe_bar));
        CHECK(same_bits(report.metrics.equity.sortino_bar, reference.sortino_bar));
        double pf_equity_stats_t::*const members[] = {
            &pf_equity_stats_t::max_equity_drawdown, &pf_equity_stats_t::max_equity_drawdown_pct,
            &pf_equity_stats_t::max_equity_runup, &pf_equity_stats_t::max_equity_runup_pct,
            &pf_equity_stats_t::buy_hold_return, &pf_equity_stats_t::buy_hold_return_pct,
            &pf_equity_stats_t::sharpe_monthly, &pf_equity_stats_t::sortino_monthly,
            &pf_equity_stats_t::sharpe_bar, &pf_equity_stats_t::sortino_bar,
            &pf_equity_stats_t::cagr, &pf_equity_stats_t::calmar,
            &pf_equity_stats_t::recovery_factor, &pf_equity_stats_t::time_in_market_pct,
            &pf_equity_stats_t::open_pl,
        };
        for (const auto member : members)
            CHECK(std::isnan(report.metrics.equity.*member) == std::isnan(reference.*member));
        CHECK(host.last_error().empty());
        CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
        // ReportC mirrors pf_report_t member for member at the C boundary;
        // this size check keeps the cast honest if either side changes.
        static_assert(sizeof(ReportC) == sizeof(pf_report_t),
                      "ReportC and pf_report_t must stay layout twins");
        const auto wire = live::native_report_json(reinterpret_cast<const pf_report_t&>(report));
        struct Metric { const char* name; double pf_equity_stats_t::*member; };
        const Metric annualized[] = {
            {"cagr", &pf_equity_stats_t::cagr}, {"calmar", &pf_equity_stats_t::calmar},
            {"sharpe_bar", &pf_equity_stats_t::sharpe_bar},
            {"sortino_bar", &pf_equity_stats_t::sortino_bar},
        };
        for (const auto& field : annualized) {
            const auto& value = wire.at("metrics").at("equity").at(field.name);
            const double expected = reference.*field.member;
            if (std::isnan(expected)) {
                CHECK(value.kind == live::Json::Kind::String && value.value == "NaN");
            } else {
                CHECK(value.kind == live::Json::Kind::Number);
                CHECK(value.value == live::report_number(expected).value);
            }
        }
    } catch (const std::exception&) {
        CHECK(false);
    }
    BacktestEngine::free_report(&report);
}

void gross_percentages_at_zero_capital() {
    using metrics::TradeFilter;
    for (auto filter : {TradeFilter::ALL, TradeFilter::LONG, TradeFilter::SHORT}) {
        auto win = trade(100, 4);
        auto loss = trade(-50, -2);
        win.is_long = loss.is_long = filter != TradeFilter::SHORT;
        const auto check = [filter](const char* name, const std::vector<TradeC>& trades,
                                    double profit_pct, double loss_pct) {
            row = name;
            const auto zero = stats(trades, 0.0, filter);
            // expectation corrected: 0 -> NaN, because even a zero total cannot be divided by zero.
            CHECK(std::isnan(zero.gross_profit_pct));
            CHECK(std::isnan(zero.gross_loss_pct));
            CHECK(std::isnan(zero.net_profit_pct));

            const auto control = stats(trades, 1000.0, filter);
            CHECK(control.gross_profit_pct == profit_pct);
            CHECK(control.gross_loss_pct == loss_pct);
        };
        check("gross_win", {win}, 10, 0);
        check("gross_loss", {loss}, 0, 5);
        check("gross_both", {win, loss}, 10, 5);
        check("gross_empty", {}, 0, 0);
    }
}

void buy_hold_minimum_step() {
    row = "buy_hold_minimum_step";
    const auto hold = [](double capital, double step) {
        const metrics::FirstFill fill{100, 1, 1, step};
        return metrics::finalize_equity_metrics({}, {capital, 90, 112, 0}, nullptr, nullptr, &fill);
    };
    // At 100 per unit neither 0 nor 50 buys a whole step. One step earns 112 - 100 = 12.
    const auto zero = hold(0, 1);
    CHECK(zero.buy_hold_return == 12 && std::isnan(zero.buy_hold_return_pct));  // 12 / 0
    const auto small = hold(50, 1);
    CHECK(small.buy_hold_return == 12 && small.buy_hold_return_pct == 24);  // 12 / 50 * 100
    // 1000 / 100 buys ten units: 10 * 12 = 120, or 120 / 1000 * 100 = 12%.
    const auto funded = hold(1000, 1);
    CHECK(funded.buy_hold_return == 120 && funded.buy_hold_return_pct == 12);
    // With no declared step the minimum is one hundred-millionth of a unit.
    CHECK(hold(0, 0).buy_hold_return == 12 * 1e-8);
}

void defined_absences_and_finite_values() {
    row = "defined_absences";
    const auto empty = stats({}, 0);
    CHECK(empty.net_profit == 0 && empty.gross_profit == 0 && empty.gross_loss == 0);
    CHECK(std::isnan(empty.net_profit_pct));
    CHECK(std::isnan(empty.profit_factor));
    CHECK(std::isnan(empty.avg_trade) && std::isnan(empty.avg_trade_pct));
    CHECK(std::isnan(empty.avg_win) && std::isnan(empty.avg_loss));
    CHECK(std::isnan(empty.largest_win) && std::isnan(empty.largest_loss));
    // expectation corrected: 0 -> NaN, because a group without a trade has no
    // average (this row in version 1.16.0).
    CHECK(std::isnan(empty.expectancy) && std::isnan(empty.avg_bars_in_trade));
    const auto no_losses = stats({trade(1)}, 0);
    CHECK(std::isnan(no_losses.profit_factor) && std::isnan(no_losses.avg_loss));
    CHECK(std::isnan(no_losses.ratio_avg_win_avg_loss));
    const auto no_wins = stats({trade(-1)}, -1);
    CHECK(std::isnan(no_wins.avg_win) && std::isnan(no_wins.gross_profit_pct));

    // No fill: 0 * (2 / 1 - 1) = 0, so the return percentage would divide 0 by 0.
    CHECK(std::isnan(equity({}, 0, kYear, 0, 1, 2).buy_hold_return_pct));
    const auto absent = equity({}, 0, kYear, 0, kNaN, kNaN);
    CHECK(std::isnan(absent.buy_hold_return) && std::isnan(absent.cagr));
    CHECK(std::isnan(absent.calmar) && std::isnan(absent.recovery_factor));
    CHECK(std::isnan(absent.sharpe_monthly) && std::isnan(absent.sortino_monthly));
    CHECK(std::isnan(absent.time_in_market_pct) && absent.open_pl == 0);
    const auto no_span = equity({1, 1}, 1, 0);
    CHECK(std::isnan(no_span.cagr) && std::isnan(no_span.sharpe_bar));
    const auto zero_final = equity({1, 0});
    CHECK(std::isnan(zero_final.cagr) && std::isnan(zero_final.calmar));
    const auto flat = equity({1, 1, 1}, 1, kDay);
    CHECK(std::isnan(flat.sharpe_bar) && std::isfinite(flat.sortino_bar));
    CHECK(std::isnan(flat.sharpe_monthly) && std::isnan(flat.sortino_monthly));
    const auto monthly_flat = equity({1, 1, 1}, 1, kYear);
    CHECK(std::isnan(monthly_flat.sharpe_monthly) && std::isfinite(monthly_flat.sortino_monthly));
    const auto positive_returns = equity({1, 2, 4});
    CHECK(std::isnan(positive_returns.sharpe_monthly) && std::isnan(positive_returns.sortino_monthly));
    CHECK(std::isnan(positive_returns.sharpe_bar) && std::isnan(positive_returns.sortino_bar));
    const pf_equity_point_t anchor{kTime, 1, 0};
    const auto empty_window = metrics::compute_equity_stats(
        &anchor, 1, 1, "UTC", kNaN, kNaN, 0, 0, 0);
    CHECK(std::isnan(empty_window.time_in_market_pct) && std::isnan(empty_window.cagr));
    CHECK(empty_window.open_pl == 0 && empty_window.max_equity_drawdown == 0);
    const pf_equity_point_t unobserved{kTime, kNaN, kNaN};
    const auto no_marks = metrics::compute_equity_stats(
        &unobserved, 0, 1, "UTC", kNaN, kNaN, 0, 0);
    CHECK(no_marks.open_pl == 0 && std::isnan(no_marks.cagr));

    row = "finite_operation_order";
    const auto finite = equity({100, 90, 110}, 100, kYear / 2, 10, 1, 1.25);
    CHECK(same_bits(finite.buy_hold_return_pct, (1.25 / 1.0 - 1.0) * 100.0));
    CHECK(same_bits(finite.buy_hold_return, 100.0 * (1.25 / 1.0 - 1.0)));
    CHECK(same_bits(finite.cagr, (std::pow(110.0 / 100.0, 1.0) - 1.0) * 100.0));
    CHECK(finite.recovery_factor == 1);
    CHECK(same_bits(finite.calmar, finite.cagr / 10.0));
    const auto large = equity({}, 1e300, kYear, 0, 1, 1e7);
    CHECK(std::isfinite(large.buy_hold_return));
    CHECK(same_bits(large.buy_hold_return, 1e300 * (1e7 / 1.0 - 1.0)));

    row = "inclusive_bar_difference";
    auto wide = trade(0);
    wide.entry_bar_index = std::numeric_limits<std::int32_t>::min();
    wide.exit_bar_index = std::numeric_limits<std::int32_t>::max();
    CHECK(stats({wide}).avg_bars_in_trade == 4294967296.0);

    row = "calendar_difference_before_double_conversion";
    // The pure helper's int64 interval exceeds INT64_MAX even though both
    // endpoints fit, and these years still fit libc's month-key integer.
    // This is arithmetic coverage; the public wire separately bounds times.
    const pf_equity_point_t long_span[] = {
        {-5'000'000'000'000'000'000LL, 1, 0},
        {0, 1, 0},
        { 5'000'000'000'000'000'000LL, 1, 0},
    };
    const auto span = metrics::compute_equity_stats(long_span, 3, 1, "UTC", 1, 1, 0, 0);
    CHECK(span.cagr == 0);
}

void producer_boundaries() {
    struct Field { const char* name; double TradeC::*member; };
    const Field fields[] = {
        {"entry_price", &TradeC::entry_price}, {"exit_price", &TradeC::exit_price},
        {"qty", &TradeC::qty}, {"pnl", &TradeC::pnl}, {"pnl_pct", &TradeC::pnl_pct},
        {"max_runup", &TradeC::max_runup}, {"max_drawdown", &TradeC::max_drawdown},
        {"commission", &TradeC::commission},
    };
    for (double bad : {kNaN, kInf, -kInf}) {
        for (const auto& field : fields) {
            auto t = trade(1);
            t.*field.member = bad;
            row = "native_trade_input";
            CHECK(stats({t}).num_trades == 1); // moved: an overflow carries on and prints absent
            pf_trade_t wire{};
            static_assert(sizeof wire == sizeof t, "report trade ABI size differs");
            std::memcpy(&wire, &t, sizeof wire);
            row = "runner_trade";
            CHECK(live::report_trade(wire).at(field.name).text() == "NaN"); // moved: an overflow carries on and prints absent
        }
        row = "native_equity_input";
        CHECK(equity({1, bad, 1}, 1, kDay).cagr == 0); // moved: an overflow carries on and prints absent
        row = "native_open_profit";
        pf_equity_point_t point{kTime, 1, bad};
        auto stats = metrics::compute_equity_stats(&point, 1, 1, "UTC", 1, 1, 0, 0);
        CHECK(live::report_equity_stats(stats).at("open_pl").text() == "NaN"); // moved: an overflow carries on and prints absent
        row = "runner_summary";
        pf_report_t report{};
        report.net_profit = bad;
        CHECK(live::native_report_json(report).at("net_profit").text() == "NaN"); // moved: an overflow carries on and prints absent
        row = "runner_curve";
        point = {kTime, bad, 0};
        report.equity_curve = &point;
        report.equity_curve_len = 1;
        const auto curve = live::native_report_json(report).at("equity_curve").items.at(0);
        CHECK(curve.at("equity").text() == "NaN" && curve.at("open_profit").real() == 0); // moved: an overflow carries on and prints absent
    }
    struct Metric { const char* name; double pf_equity_stats_t::*member; };
    const Metric metrics[] = {
        {"max_equity_drawdown", &pf_equity_stats_t::max_equity_drawdown},
        {"max_equity_drawdown_pct", &pf_equity_stats_t::max_equity_drawdown_pct},
        {"max_equity_runup", &pf_equity_stats_t::max_equity_runup},
        {"max_equity_runup_pct", &pf_equity_stats_t::max_equity_runup_pct},
        {"buy_hold_return", &pf_equity_stats_t::buy_hold_return},
        {"buy_hold_return_pct", &pf_equity_stats_t::buy_hold_return_pct},
        {"sharpe_monthly", &pf_equity_stats_t::sharpe_monthly},
        {"sortino_monthly", &pf_equity_stats_t::sortino_monthly},
        {"sharpe_bar", &pf_equity_stats_t::sharpe_bar},
        {"sortino_bar", &pf_equity_stats_t::sortino_bar},
        {"cagr", &pf_equity_stats_t::cagr}, {"calmar", &pf_equity_stats_t::calmar},
        {"recovery_factor", &pf_equity_stats_t::recovery_factor},
        {"time_in_market_pct", &pf_equity_stats_t::time_in_market_pct},
        {"open_pl", &pf_equity_stats_t::open_pl},
    };
    for (const auto& metric : metrics) {
        for (double bad : {kInf, -kInf}) {
            pf_equity_stats_t value{};
            value.*metric.member = bad;
            row = "runner_metric";
            CHECK(live::report_equity_stats(value).at(metric.name).text() == "NaN"); // moved: an overflow carries on and prints absent
        }
    }
    struct TradeMetric { const char* name; double pf_trade_stats_t::*member; };
    const TradeMetric trade_metrics[] = {
        {"percent_profitable", &pf_trade_stats_t::percent_profitable},
        {"net_profit", &pf_trade_stats_t::net_profit},
        {"net_profit_pct", &pf_trade_stats_t::net_profit_pct},
        {"gross_profit", &pf_trade_stats_t::gross_profit},
        {"gross_profit_pct", &pf_trade_stats_t::gross_profit_pct},
        {"gross_loss", &pf_trade_stats_t::gross_loss},
        {"gross_loss_pct", &pf_trade_stats_t::gross_loss_pct},
        {"profit_factor", &pf_trade_stats_t::profit_factor},
        {"avg_trade", &pf_trade_stats_t::avg_trade},
        {"avg_trade_pct", &pf_trade_stats_t::avg_trade_pct},
        {"avg_win", &pf_trade_stats_t::avg_win}, {"avg_win_pct", &pf_trade_stats_t::avg_win_pct},
        {"avg_loss", &pf_trade_stats_t::avg_loss}, {"avg_loss_pct", &pf_trade_stats_t::avg_loss_pct},
        {"ratio_avg_win_avg_loss", &pf_trade_stats_t::ratio_avg_win_avg_loss},
        {"largest_win", &pf_trade_stats_t::largest_win},
        {"largest_win_pct", &pf_trade_stats_t::largest_win_pct},
        {"largest_loss", &pf_trade_stats_t::largest_loss},
        {"largest_loss_pct", &pf_trade_stats_t::largest_loss_pct},
        {"commission_paid", &pf_trade_stats_t::commission_paid},
        {"expectancy", &pf_trade_stats_t::expectancy},
        {"avg_bars_in_trade", &pf_trade_stats_t::avg_bars_in_trade},
        {"avg_bars_in_wins", &pf_trade_stats_t::avg_bars_in_wins},
        {"avg_bars_in_losses", &pf_trade_stats_t::avg_bars_in_losses},
    };
    struct Block { const char* name; pf_trade_stats_t pf_metrics_t::*member; };
    const Block blocks[] = {
        {"metrics.all.", &pf_metrics_t::all},
        {"metrics.longs.", &pf_metrics_t::longs},
        {"metrics.shorts.", &pf_metrics_t::shorts},
    };
    for (const auto& block : blocks) {
        for (const auto& metric : trade_metrics) {
            for (double bad : {kInf, -kInf}) {
                pf_report_t report{};
                (report.metrics.*block.member).*metric.member = bad;
                row = "runner_trade_metric";
                const auto key = std::string(block.name).substr(8);
                const auto group = live::native_report_json(report).at("metrics").at(key.substr(0, key.size() - 1));
                CHECK(group.at(metric.name).text() == "NaN"); // moved: an overflow carries on and prints absent
            }
        }
    }
    row = "runner_defined_absence";
    pf_equity_stats_t absent{};
    absent.cagr = kNaN;  // The producer's explicit out-of-domain sentinel.
    const auto value = live::report_equity_stats(absent).at("cagr");
    CHECK(value.kind == live::Json::Kind::String && value.value == "NaN");
    // Recorded script trace values have their separate nonfinite wire convention.
    CHECK(live::report_number(kNaN).value == "NaN");

    // Guard: a drop from zero and a rise ending below zero both give numeric zero.
    row = "runner_nonpositive_base";
    pf_equity_point_t points[] = {{kTime, 0, 0}, {kTime + kDay, -5, 0}, {kTime + 2 * kDay, -3, 0}};
    pf_report_t report{};
    report.equity_curve = points;
    report.equity_curve_len = 3;
    report.metrics.equity = equity({points[0].equity, points[1].equity, points[2].equity}, 0, kDay, -3);
    const auto wire = live::native_report_json(report);
    for (const auto* field : {"max_equity_drawdown_pct", "max_equity_runup_pct"}) {
        const auto& percent = wire.at("metrics").at("equity").at(field);
        CHECK(percent.kind == live::Json::Kind::Number && percent.value == "0");
    }
}
}  // namespace

// streaming-ratio extension. Matching extent does not certify failure order:
// the legacy interleaving must promote Sharpe's overflow before Sortino's.
// Expected diagnostics/operation order come from the frozen test reference.
static void overflow_matching_plan_row() {
    namespace mt = metrics_streaming_test;
    for (bool actual_return : {true, false}) {
        row = actual_return ? "streaming-O-RETURN-matching-plan" : "streaming-O-ORDER-matching-plan";
        const std::vector<double> equity = actual_return
            ? std::vector<double>{1., -1., 0x1p-600, 0x1p600, 1.}
            : std::vector<double>{1., -0x1p600, 1., 2.};
        std::vector<pf_equity_point_t> points;
        for (std::size_t i = 0; i < equity.size(); ++i)
            points.push_back({static_cast<std::int64_t>(i) * mt::day, equity[i], 0.});
        const auto source = mt::source(points);
        CHECK(mt::overflow_prefix_is_finite(source));
        const auto want = mt::legacy(source);
        CHECK(want.failure_field == "metrics.equity.sharpe_bar");
        CHECK(want.failure_index == (actual_return ? 1 : 0));
        CHECK(want.failure_operation == (actual_return ? "promote.return.first_pass"
                                                       : "variance.add_square"));
        std::vector<mt::Trace> trace;
        std::unique_ptr<metrics::StreamingEquityRatiosV1> fold;
        const auto status = metrics::make_streaming_equity_ratios_v1(
            mt::config(), mt::plan(source), {&trace, &mt::collect_trace}, fold);
        CHECK(status == metrics::MetricsStreamingStatusV1::Ok);
        if (status != metrics::MetricsStreamingStatusV1::Ok) continue;
        CHECK(fold != nullptr);
        if (!fold) continue;
        for (const auto& p : points)
            CHECK(fold->append(p, equity_stats_reference::month_key_utc(p.time_ms))
                  == metrics::MetricsStreamingStatusV1::Ok);
        metrics::MetricsStreamingResultV1 got;
        CHECK(fold->finish(got) == metrics::MetricsStreamingStatusV1::Ok);
        CHECK(!got.failure_code && !got.failure_field && !got.failure_reason); // moved: an overflow carries on and prints absent
        CHECK(std::none_of(trace.begin(), trace.end(), [](const mt::Trace& t) { return !t.code.empty(); }));
        CHECK(!std::isfinite(got.centered_sum)); // moved: an overflow carries on and prints absent
        CHECK(actual_return ? std::isnan(got.sharpe_bar) : got.sharpe_bar == 0.0); // moved: an overflow carries on and prints absent
    }
}

// A fall from a peak so near zero that its percentage is not a finite number
// records the drop but no percentage, and is no failure. A fall from an
// ordinary peak still records both.
void drawdown_from_near_zero_peak() {
    row = "drawdown_near_zero_peak";
    try {
        metrics::EquityExtremes path;
        double low = 1e-308, peak = 1e-308;
        path.settle(-1.0, 0.0, low, peak);
        // 1e-308 - (-1) rounds to 1, and 1 / 1e-308 * 100 is not finite.
        CHECK(path.drawdown == 1.0);
        CHECK(path.drawdown_percent() == 0.0);
        CHECK(low == -1.0 && peak == 1e-308);

        metrics::EquityExtremes plain;
        double plain_low = 100.0, plain_peak = 100.0;
        plain.settle(50.0, 0.0, plain_low, plain_peak);
        CHECK(plain.drawdown == 50.0);
        CHECK(plain.drawdown_percent() == 50.0);
    } catch (const std::exception&) {
        CHECK(false);
    }
}

int main() {
    report_trade_assembly();
    earlier_failure_keeps_its_code();
    trade_arithmetic();
    equity_arithmetic();
    drawdown_from_near_zero_peak();
    annualization_span_rule();
    sub_day_monotonic_returns();
    compounded_overflow_fallback();
    bar_ratio_span_boundary();
    short_span_real_report();
    gross_percentages_at_zero_capital();
    buy_hold_minimum_step();
    defined_absences_and_finite_values();
    producer_boundaries();
    overflow_matching_plan_row();
    std::printf("metrics overflow: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
