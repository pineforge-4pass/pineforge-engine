#include "native_current_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/metrics_stream.hpp>
#include <cstring>

using namespace r4_test;

namespace {

TradeC canonical_trade(TradeC row) {
    auto* bytes = reinterpret_cast<unsigned char*>(&row);
    std::memset(bytes + offsetof(TradeC, is_long) + sizeof(row.is_long), 0,
                offsetof(TradeC, max_runup) - offsetof(TradeC, is_long) - sizeof(row.is_long));
    std::memset(bytes + offsetof(TradeC, open_at_end) + sizeof(row.open_at_end), 0,
                offsetof(TradeC, entry_commission) - offsetof(TradeC, open_at_end) - sizeof(row.open_at_end));
    return row;
}

class QuoteHost final : public pineforge::source::PineStrategyHost {
public:
    explicit QuoteHost(bool long_side, CommissionType commission = CommissionType::PERCENT)
        : long_side_(long_side) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_value = 2.0;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(commission);
        config.commission_value = 0.1;
        configure_pine_strategy(config);
        set_broker_state_hash_recording(true);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 || bar_index_ == 1) strategy_entry("open", long_side_);
        if (bar_index_ == 2) strategy_close("open", {}, 1.0);
    }

    pf_metrics_t projected_metrics(const ReportC& report, double ending) const {
        using pineforge::metrics::TradeFilter;
        const auto path = equity_extremes();
        const pineforge::metrics::ArrayCurve curve(report.equity_curve, report.equity_curve_len);
        return {
            pineforge::metrics::compute_trade_stats(report.trades, report.trades_len, TradeFilter::ALL, initial_capital_),
            pineforge::metrics::compute_trade_stats(report.trades, report.trades_len, TradeFilter::LONG, initial_capital_),
            pineforge::metrics::compute_trade_stats(report.trades, report.trades_len, TradeFilter::SHORT, initial_capital_),
            // expectation corrected: first open -> first fill, because the terminal quote cannot move the purchase.
            pineforge::metrics::compute_equity_stats(curve, curve.size(),
                initial_capital_, chart_timezone_, first_bar_open_, current_bar_.close,
                bars_in_market_, report.net_profit, curve.size(), &path, &ending, first_fill()),
        };
    }

private:
    bool long_side_;
};

std::vector<Bar> feed() {
    std::vector<Bar> bars;
    for (int index = 0; index <= 60; ++index) {
        const double price = 100.0 + index * 0.125;
        bars.push_back({price, price + 0.25, price - 0.25, price + 0.125,
                        1.0, T + index * 60000LL});
    }
    return bars;
}

void compare(bool long_side, bool stream, bool magnifier = true,
             std::int64_t quote_offset = 0, bool metadata = false,
             CommissionType commission = CommissionType::PERCENT) {
    scenario = stream ? "ended stream" : "batch";
    QuoteHost baseline(long_side, commission), quoted(long_side, commission);
    const auto bars = feed();
    const auto quote_time = bars.back().timestamp + quote_offset;
    CHECK(quoted.set_report_terminal_quote(quote_time, 112.0));
    CHECK(!quoted.set_report_terminal_quote(quote_time, std::numeric_limits<double>::quiet_NaN()));
    CHECK(!quoted.set_report_terminal_quote(-1, 112.0));
    if (metadata) {
        quoted.clear_report_terminal_quote();
        quoted.set_syminfo_metadata("report_terminal_quote_time_ms", static_cast<double>(quote_time));
        quoted.set_syminfo_metadata("report_terminal_quote_close", 112.0);
    }
    for (auto* host : {&baseline, &quoted}) {
        if (stream) {
            CHECK(host->stream_begin(bars.data(), 15, "1", "15"));
            for (std::size_t index = 15; index < bars.size(); ++index)
                CHECK(host->stream_push_bar(bars[index]));
            CHECK(host->stream_end(false));
        } else {
            host->run(bars.data(), static_cast<int>(bars.size()), "1", "15", magnifier);
        }
        CHECK(host->last_error().empty());
    }
    CHECK(baseline.broker_state_hash() == quoted.broker_state_hash());
    CHECK(baseline.trade_count() == quoted.trade_count());
    for (int index = 0; index < baseline.report_trade_count(); ++index) {
        const auto& left = baseline.get_report_trade(index);
        const auto& right = quoted.get_report_trade(index);
        CHECK(left.entry_time == right.entry_time);
        CHECK(left.exit_time == right.exit_time);
        CHECK(left.entry_price == right.entry_price);
        CHECK(left.exit_price == right.exit_price);
        CHECK(left.pnl == right.pnl);
        CHECK(left.commission == right.commission);
        CHECK(left.qty == right.qty);
    }
    ReportC before{}, after{}, again{};
    baseline.fill_report(&before);
    quoted.fill_report(&after);
    const auto hash = quoted.broker_state_hash();
    quoted.fill_report(&again);
    CHECK(hash == quoted.broker_state_hash());
    CHECK(before.trades_len == after.trades_len);
    CHECK(before.broker_state_hash_len == after.broker_state_hash_len);
    CHECK(std::memcmp(before.broker_state_hash, after.broker_state_hash,
                      before.broker_state_hash_len * sizeof(std::uint64_t)) == 0);
    double change = 0.0;
    int marks = 0;
    // Every finished run may give the quote, at its last mark or one chart bar
    // later (docs/report-terminal-quote.md). No TradingView reading yet.
    // expectation corrected: ignored -> presented in a finished stream and in a run
    // without finer bars, because the chart's last price belongs to no kind of run.
    const bool presented = quote_offset == -900000 || quote_offset == 0;
    CHECK(quoted.report_terminal_quote_applied(after) == presented);
    CHECK(!baseline.report_terminal_quote_applied(before));
    for (int index = 0; index < before.trades_len; ++index) {
        auto normalized = canonical_trade(after.trades[index]);
        const auto original = canonical_trade(before.trades[index]);
        const auto repeated = canonical_trade(again.trades[index]);
        CHECK(std::memcmp(&normalized, &repeated, sizeof(TradeC)) == 0);
        if (original.open_at_end && presented) {
            ++marks;
            CHECK(normalized.exit_time == quote_time);
            CHECK(normalized.exit_price == 112.0);
            CHECK(normalized.commission == original.entry_commission);
            change += normalized.pnl - original.pnl;
            normalized.exit_time = original.exit_time;
            normalized.exit_price = original.exit_price;
            normalized.pnl = original.pnl;
            normalized.pnl_pct = original.pnl_pct;
        }
        CHECK(std::memcmp(&original, &normalized, sizeof(TradeC)) == 0);
    }
    CHECK(marks == (presented ? 2 : 0));
    CHECK(presented ? change != 0.0 : change == 0.0);
    double paid_entries = 0.0;
    for (const auto& lot : quoted.native_open_lots(112.0)) paid_entries += lot.entry_commission;
    // Derived from rule 25 (machine play); no TradingView reading
    CHECK(after.net_profit == before.net_profit);
    // Derived from rule 25 (machine play); no TradingView reading
    CHECK(!presented || quoted.raw_net_profit_sum() - paid_entries == after.metrics.all.net_profit);
    CHECK(before.equity_curve_len == after.equity_curve_len);
    for (std::int64_t index = 0; index < before.equity_curve_len; ++index) {
        auto normalized = after.equity_curve[index];
        if (presented && index + 1 == before.equity_curve_len) {
            CHECK(normalized.time_ms == quote_time);
            const auto position = quoted.physical_position();
            // expectation corrected: minute 59 close -> partial sale, because the sale fills at minute 45.
            CHECK(normalized.open_profit == (after.trades[0].exit_price - position.average_price)
                                             * position.signed_units);
            CHECK(normalized.equity == 10000.0 + (quoted.raw_net_profit_sum()
                                                  + (normalized.open_profit - paid_entries)));
            normalized.time_ms = before.equity_curve[index].time_ms;
            normalized.equity = before.equity_curve[index].equity;
            normalized.open_profit = before.equity_curve[index].open_profit;
        }
        CHECK(std::memcmp(&normalized, &before.equity_curve[index], sizeof(normalized)) == 0);
    }
    auto normalized = after;
    normalized.trades = before.trades;
    normalized.equity_curve = before.equity_curve;
    normalized.broker_state_hash = before.broker_state_hash;
    normalized.security_diag = before.security_diag;
    normalized.trace = before.trace;
    normalized.trace_names = before.trace_names;
    // Annualize the minute-59 close, not the sale or the terminal quote.
    const double net_open = before.metrics.equity.open_pl - paid_entries;
    const double ending = presented ? 10000.0 + (baseline.raw_net_profit_sum() + net_open)
                                    : (10000.0 + baseline.raw_net_profit_sum()) + net_open;
    auto expected_metrics = baseline.projected_metrics(after, ending);
    // Source: derived: rules :259, :202, the last close prices the held account independently of curve samples.
    expected_metrics.equity.open_pl = before.metrics.equity.open_pl;
    CHECK(std::memcmp(&after.metrics, &expected_metrics, sizeof(pf_metrics_t)) == 0);
    normalized.metrics = before.metrics;
    CHECK(std::memcmp(&before, &normalized, sizeof(ReportC)) == 0);
    BacktestEngine::free_report(&before);
    BacktestEngine::free_report(&after);
    BacktestEngine::free_report(&again);
}

// Buys one unit at 100 and holds it.
class HeldUnit final : public pineforge::source::PineStrategyHost {
public:
    HeldUnit() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("open", true);
    }
};

struct Quote {
    std::int64_t after_mark;
    double close;
    bool fits;
};

// The last bar closes at 104, so the unit has gained 4 there. A quote that fits
// prices the open trade: 106 - 100 = 6. The chart's own 104 changes nothing.
void any_chart(const char* timeframe, const std::int64_t (&opens)[3],
               const std::vector<Quote>& quotes) {
    scenario = timeframe;
    const std::vector<Bar> bars{{100.0, 100.0, 100.0, 100.0, 1.0, opens[0]},
                                {100.0, 100.0, 100.0, 100.0, 1.0, opens[1]},
                                {100.0, 104.0, 100.0, 104.0, 1.0, opens[2]}};
    for (const auto& quote : quotes) {
        HeldUnit host;
        CHECK(host.set_report_terminal_quote(opens[2] + quote.after_mark, quote.close));
        host.run(bars.data(), static_cast<int>(bars.size()), timeframe, timeframe);
        CHECK(host.last_error().empty());
        ReportC report{};
        host.fill_report(&report);
        CHECK(host.report_terminal_quote_applied(report) == quote.fits);
        const std::int64_t end = opens[2] + (quote.fits ? quote.after_mark : 0);
        const double price = quote.fits ? quote.close : 104.0;
        CHECK(report.trades_len == 1);
        if (report.trades_len == 1) {
            const auto& row = report.trades[0];
            CHECK(row.open_at_end && row.entry_price == 100.0);
            CHECK(row.exit_time == end);
            CHECK(row.exit_price == price);
            CHECK(row.pnl == price - 100.0);
        }
        // The quote dates the last point. The account keeps the run's own close.
        CHECK(report.equity_curve_len == 3);
        if (report.equity_curve_len == 3) {
            const auto& last = report.equity_curve[2];
            CHECK(last.time_ms == end);
            CHECK(last.open_profit == 4.0 && last.equity == 10004.0);
        }
        BacktestEngine::free_report(&report);
    }
}

}

int main() {
    constexpr std::int64_t minute = 60000, day = 86400000;
    for (const auto& [timeframe, step] : {std::pair{"1", minute}, std::pair{"1D", day}})
        any_chart(timeframe, {T, T + step, T + 2 * step},
                  {{0, 106.0, true}, {step, 106.0, true}, {0, 104.0, true},
                   {step - 1, 106.0, false}, {2 * step, 106.0, false}});
    // January, February and March 2025. A month has no fixed length, so only the
    // last mark's own time fits.
    any_chart("1M", {1735689600000, 1738368000000, 1740787200000},
              {{0, 106.0, true}, {-1000, 106.0, false}, {31 * day, 106.0, false}});
    for (bool long_side : {false, true}) {
        compare(long_side, false);
        compare(long_side, true);
        compare(long_side, false, false);
        compare(long_side, false, true, -3600000);
        compare(long_side, false, true, 3600000);
        compare(long_side, false, true, -900000);
        compare(long_side, false, true, -899999);
        compare(long_side, false, true, -900001);
        compare(long_side, false, true, 1);
        compare(long_side, false, true, 0, true);
        compare(long_side, false, true, 0, false, CommissionType::CASH_PER_CONTRACT);
        compare(long_side, false, true, 0, false, CommissionType::CASH_PER_ORDER);
    }
    std::printf("report-only terminal quote: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
