#pragma once

#include "../runner/report.hpp"
#include <pineforge/native_host.hpp>
#include <limits>

namespace pineforge::live {

// Measured at its closing calculations, a run shows its last point. A run
// measured at every look shows the account at the latest price: where an
// entry's fee counts when it is paid, deduct the paid shares in book order,
// never a hypothetical exit fee. A script's net profit has these fees among
// its losses already (docs/order-machine.md, Equity).
inline double batch_report_equity(const pf_report_t& report, const NativeStrategyHost& host) {
    const auto* run = host.native_state().spec;
    if (!run || !run->report_every_look)
        return report.equity_curve_len ? report.equity_curve[report.equity_curve_len - 1].equity : 0.0;
    if (run->report_policy == NativeReportPolicy::KernelRecordedAtHostMarks)
        return (run->initial_capital + report.net_profit) + report.metrics.equity.open_pl;
    double paid = 0.0;
    if (!run->report_entry_fee_when_paid) {
        // It waits for the close it belongs to.
    } else if (report.trades_len && report.trades[report.trades_len - 1].open_at_end) {
        for (int i = 0; i < report.trades_len; ++i)
            if (report.trades[i].open_at_end) paid += report.trades[i].entry_commission;
    } else {
        for (const auto& lot : host.native_open_lots(std::numeric_limits<double>::quiet_NaN()))
            paid += lot.entry_commission;
    }
    return host.live_current_equity() + (report.metrics.equity.open_pl - paid);
}

// Test-only contract document from a complete batch ABI report. This route
// does not consume live patches or use the production cumulative fold.
inline Json native_report_document(const pf_report_t& report, const std::string& deployment,
                                   std::uint64_t cursor, std::uint64_t state_hash, double equity) {
    auto fields = native_report_json(report);
    Json closed;
    closed.kind = Json::Kind::Array;
    for (std::int64_t index = 0; index < report.trades_len; ++index)
        if (!report.trades[index].open_at_end)
            closed.items.push_back(report_trade(report.trades[index]));
    return Json::object({
        {"schema_version", Json::string("pineforge-native-report/v1")},
        {"deployment", Json::string(deployment)},
        {"input_cursor", report_number(cursor)},
        {"state_hash", Json::string(std::to_string(state_hash))},
        {"equity", report.equity_curve_len ? report_number(equity) : Json{}},
        {"open_profit", report.equity_curve_len ? report_number(report.metrics.equity.open_pl) : Json{}},
        {"report", std::move(fields)},
        {"closed_trades", std::move(closed)}});
}

}
