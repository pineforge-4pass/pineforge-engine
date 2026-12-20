#pragma once

#include "../runner/report.hpp"
#include <pineforge/native_host.hpp>
#include <limits>

namespace pineforge::live {

// Deduct the paid entry shares in book order, never a hypothetical exit fee.
inline double batch_report_equity(const pf_report_t& report, const NativeStrategyHost& host) {
    double paid = 0.0;
    if (report.trades_len && report.trades[report.trades_len - 1].open_at_end) {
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
