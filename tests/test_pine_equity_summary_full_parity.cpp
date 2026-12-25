// F-12: the separate equity control remains accepted with FULL presentation.
#include "report_terminal_quote_fix_fixture.hpp"
#include "../src/live_report.hpp"

using namespace report_modes_fix;

namespace {
// Derived from the basis of the recorded reading of an open position at the end of the list; synthetic values.
class FeeHost final : public source::PineStrategyHost {
public:
    double last_net = 0.0;

    explicit FeeHost(double fee = 2.0, double second_qty = 2.0) : second_qty_(second_qty) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = fee;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const double missing = std::numeric_limits<double>::quiet_NaN();
        if (bar_index_ == 0) strategy_entry("first", true);
        if (bar_index_ == 2) strategy_close("first");
        if (bar_index_ == 4) strategy_entry("second", true, missing, missing, second_qty_);
        if (bar_index_ == 6) strategy_close("second", {}, 1.0);
        last_net = net_profit();
    }

private:
    double second_qty_;
};

void closed_trade_with_paid_open_entry() {
    std::vector<Bar> bars;
    for (double price : {100., 100., 100., 108., 108., 100., 104.}) {
        const auto time = start_ms + static_cast<std::int64_t>(bars.size()) * minute_ms;
        bars.push_back({price, price, price, price, 1.0, time});
    }
    struct Totals {
        int trades;
        double net, paid;
        double entry_fee; // of the open unit, where it counts by itself
    };
    const auto check = [](const auto& host, const Totals& want) {
        Report report;
        host.fill_report(&report.value);
        const auto& r = report.value;
        require(host.last_error().empty() && r.trades_len == 2 && !r.trades[0].open_at_end
                    && r.trades[0].pnl == 6 && r.trades[1].open_at_end,
                "expected a 108 - 100 - 1 - 1 close and an open unit");
        // Source: derived: rules :259, :202, (104 - 100) * 1 = 4 gross; net already includes the entry fee.
        require(r.net_profit == want.net && r.metrics.equity.open_pl == 4,
                "report must charge the open entry once and leave the mark fee-free");
        // Source: derived: rules-o :253 (6e), lines 24-27,36,44-48; expectation corrected: 0 -> 4, because the mark uses the chart close.
        require(r.equity_curve_len == 7 && r.equity_curve[6].open_profit == (104.0 - 100.0) * 1.0
                    // Source: derived: rules-o :253 (6e), lines 15,36,44-48; expectation corrected: 10005 -> 10009, because the mark uses the chart close.
                    && r.equity_curve[6].equity
                        == 10000.0 + (108.0 - 100.0 - 2.0) + (104.0 - 100.0) - want.entry_fee,
                "the final point must include the open gain and an entry fee that counts by itself");
        for (const auto* s : {&r.metrics.all, &r.metrics.longs}) {
            require(s->num_trades == want.trades && s->num_wins == want.trades && s->num_losses == 0
                        && s->net_profit == want.net && s->avg_trade == want.net / want.trades
                        && s->commission_paid == want.paid && s->gross_loss == want.entry_fee,
                    "expected wins alone, less an entry fee that counts by itself");
        }
    };
    FeeHost pine(1, 1);
    pine.run(bars.data(), 7, "1", "1", false);
    check(pine, {1, 5, 3, 1});
    Host native;
    native.close_first = true;
    native.hold_lots = 1;
    auto config = spec();
    config.fee_kind = NativeFeeKind::CashPerUnit;
    config.fee_value = 1;
    require(native.configure_native(config).status == NativeSetupStatus::Applied,
            "native fee setup failed");
    native.run(bars.data(), 7);
    // expectation corrected: one trade, 5 net, 3 of fees, 10009 at the end -> two, 8, 4 and 10010,
    // because a program's totals count an open row like a closed trade, with an estimated exit fee
    // (docs/pages/metrics.md), as in 1.16.0. The second row has 104 - 100 - 1 - 1.
    check(native, {2, 8, 4, 0});

    for (const auto mode : {ReportMode::SUMMARY_ONLY, ReportMode::STREAMED}) {
        Host compact;
        compact.close_first = true;
        compact.hold_lots = 1;
        require(compact.configure_native(config).status == NativeSetupStatus::Applied,
                "native fee setup failed");
        if (mode == ReportMode::STREAMED) install_sink(compact, sink_path("paid-entry"));
        require(compact.set_report_mode_v1(mode) == PF_REPORT_MODE_ACCEPTED,
                "report mode refused");
        compact.run(bars.data(), 7);
        Envelope result;
        require(compact.fill_report_envelope_v1(&result.value) == PF_REPORT_MODE_ACCEPTED
                    && result.value.metadata.complete && result.value.report.total_trades == 2,
                "expected a completed report with one sale and one mark");
        // expectation corrected: 3 -> 4, because the same totals count the mark's estimated exit fee.
        require(result.value.report.metrics.all.commission_paid == 4
                    && result.value.report.metrics.longs.commission_paid == 4,
                "expected both fees of the sale and both of the mark");
    }
}

void report_net_profit_basis() {
    std::vector<Bar> bars;
    for (double price : {100., 100., 92., 120., 120., 100., 100., 110.}) {
        const auto time = start_ms + static_cast<std::int64_t>(bars.size()) * minute_ms;
        bars.push_back({price, price, price, price, 1.0, time});
    }
    const auto batch = [&](FeeHost& host, int count, Report& report) {
        host.run(bars.data(), count, "1", "1", false);
        require(host.last_run_status() == 0 && host.last_error().empty(), "fee run failed");
        host.fill_report(&report.value);
    };

    // First close: (120 - 100) - 2 entry - 2 exit = 16. Flat carries no fee.
    FeeHost flat;
    Report closed;
    batch(flat, 4, closed);
    require(closed.value.trades_len == 1 && !closed.value.trades[0].open_at_end
                && flat.last_net == 16 && closed.value.net_profit == 16,
            "flat report charged an entry twice");

    // The second lot paid 2 units * 2 = 4. Report and script owe 16 - 4 = 12.
    FeeHost open;
    Report array;
    batch(open, 6, array);
    const auto& result = array.value;
    require(result.trades_len == 2 && result.trades[0].pnl == 16
                && result.trades[1].open_at_end && open.raw_net_profit_sum() == 16,
            "expected one gain and one open lot");
    require(open.last_net == 12 && result.net_profit == open.last_net,
            "report omitted the open lot's paid entry fee");
    // expectation corrected: 8 -> 12, because the -8 mark includes a hypothetical exit.
    // expectation corrected: 10008 -> 10012, because a mark is not a sale (rules 17 and 25).
    // expectation corrected: 8 -> 10, because the first dip to 92 includes the paid entry fee of 2.
    // expectation corrected: 1.5 -> 1.2, because recovery divides the report net of 12 by 10.
    constexpr double recovery = 12.0 / 10.0;
    require(result.trades[1].commission == 4 && result.trades[1].pnl == -8
                && result.metrics.all.commission_paid == 8 && result.metrics.all.net_profit == 12
                && result.equity_curve_len == 6 && result.equity_curve[5].equity == 10012
                && result.metrics.equity.max_equity_drawdown == 10
                && result.metrics.equity.recovery_factor == recovery,
            "expected recovery on report net and equity after paid fees");

    FeeHost sink;
    install_sink(sink, sink_path("entry-fee"));
    Report streamed;
    batch(sink, 6, streamed);
    require(receipt(sink).complete && streamed.value.net_profit == result.net_profit
                && streamed.value.metrics.all.net_profit == 12
                && streamed.value.metrics.all.avg_trade == 12
                && streamed.value.metrics.all.commission_paid == 8
                && streamed.value.metrics.all.gross_loss == 4
                && streamed.value.metrics.equity.recovery_factor == recovery,
            "sink lost the open entry fee");

    FeeHost live;
    require(live.stream_begin(bars.data(), 4, "1", "1"), "stream begin failed");
    LiveReportAccumulator reader;
    require(reader.update(live, 0).scalars.net_profit == 16, "flat live total differs");
    require(live.stream_push_bar(bars[4]) && live.stream_push_bar(bars[5]), "stream input failed");
    const auto patch = reader.update(live, 2, true);
    require(reader.work().fallback_report_reads == 0 && patch.scalars.net_profit == result.net_profit
                && patch.scalars.metrics.all.net_profit == 12
                && patch.scalars.metrics.all.commission_paid == 8
                && patch.scalars.metrics.all.num_trades == 1
                && patch.scalars.metrics.equity.recovery_factor == recovery,
            "live update lost the open entry fee");
    require(live.stream_end(false), "stream end failed");

    // Sell one at 110: C = 16 + (110 - 100) - 2 - 2 = 22.
    // One of two units remains, so E = 4 / 2 = 2 and net = 22 - 2 = 20.
    FeeHost partial;
    Report reduced;
    batch(partial, 8, reduced);
    require(partial.raw_net_profit_sum() == 22 && partial.last_net == 20
                && reduced.value.net_profit == partial.last_net
                && reduced.value.metrics.all.net_profit == 20
                && reduced.value.metrics.all.num_trades == 2
                && reduced.value.metrics.all.avg_trade == 10
                && reduced.value.metrics.all.commission_paid == 10
                && reduced.value.metrics.all.gross_loss == 2,
            "partial close did not leave just the remaining entry fee");

    // expectation corrected: 14 -> 12, because a program's totals count the open unit like a closed
    // trade: 16 for the sale, and 100 - 100 - 2 - 2 for the unit.
    Host native;
    native.close_first = true;
    native.hold_lots = 1;
    auto config = spec();
    config.fee_kind = NativeFeeKind::CashPerUnit;
    config.fee_value = 2;
    require(native.configure_native(config).status == NativeSetupStatus::Applied,
            "native fee setup failed");
    native.run(bars.data(), 6);
    Report plain;
    native.fill_report(&plain.value);
    require(native.last_error().empty() && native.open_lots() == 1
                && plain.value.net_profit == 12, "native report omitted a fee of the open unit");
}

void require_same_row(const TradeC& actual, const TradeC& expected) {
    require(actual.entry_time == expected.entry_time && actual.exit_time == expected.exit_time
                && actual.is_long == expected.is_long
                && actual.entry_bar_index == expected.entry_bar_index
                && actual.exit_bar_index == expected.exit_bar_index
                && actual.open_at_end == expected.open_at_end,
            "equity-summary FULL changed trade coordinates");
    const double actual_values[]{actual.entry_price, actual.exit_price, actual.pnl,
        actual.pnl_pct, actual.max_runup, actual.max_drawdown, actual.qty, actual.commission};
    const double expected_values[]{expected.entry_price, expected.exit_price, expected.pnl,
        expected.pnl_pct, expected.max_runup, expected.max_drawdown, expected.qty, expected.commission};
    require(std::memcmp(actual_values, expected_values, sizeof actual_values) == 0,
            "equity-summary FULL changed trade value bits");
}
}

int main() {
    return test_main("test_pine_equity_summary_full_parity", [] {
        closed_trade_with_paid_open_entry();
        report_net_profit_basis();
        const auto bars = quote_tape();
        for (bool long_side : {false, true}) {
            QuoteHost full(long_side), candidate(long_side);
            require(candidate.set_report_mode_v1(ReportMode::FULL) == PF_REPORT_MODE_ACCEPTED,
                    "Pine FULL refused");
            require(candidate.set_equity_report_mode(ReportMode::SUMMARY_ONLY) == 0,
                    "Pine equity summary refused");
            run_quote(full, bars);
            run_quote(candidate, bars);
            Report oracle;
            full.fill_report(&oracle.value);
            require_quote_rows(full, oracle.value);
            require(candidate.equity_report_mode() == ReportMode::SUMMARY_ONLY,
                    "fixture restored equity recording to FULL");
            for (int read = 0; read < 2; ++read) {
                Report actual;
                candidate.fill_report(&actual.value);
                require(same_bits(actual.value.net_profit, oracle.value.net_profit),
                        "Pine equity-summary FULL net-profit bits differ");
                require(actual.value.total_trades == oracle.value.total_trades
                            && actual.value.trades_len == oracle.value.trades_len,
                        "Pine equity-summary FULL lost trade rows");
                int terminal_rows = 0;
                for (int i = 0; i < actual.value.trades_len; ++i) {
                    const auto& row = actual.value.trades[i];
                    require_same_row(row, oracle.value.trades[i]);
                    if (row.open_at_end) {
                        ++terminal_rows;
                        require(row.exit_time == bars.back().timestamp && row.exit_price == 112.0,
                                "Pine equity-summary FULL lost the terminal quote");
                    }
                }
                require(terminal_rows == 2, "fixture lacks two terminal quote rows");
                require(actual.value.equity_curve == nullptr && actual.value.equity_curve_len == 0
                            && candidate.equity_logical_point_count() == oracle.value.equity_curve_len,
                        "Pine equity summary did not retain its logical-only curve");
                const auto* snapshot = candidate.equity_summary_snapshot();
                const auto& last = oracle.value.equity_curve[oracle.value.equity_curve_len - 1];
                require(snapshot && std::memcmp(&snapshot->last, &last, sizeof last) == 0,
                        "Pine equity-summary presented terminal point differs from FULL");
            }
        }
    });
}
