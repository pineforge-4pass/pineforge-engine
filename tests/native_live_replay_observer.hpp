// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/native_host.hpp>
#include "../runner/json.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <variant>

namespace pineforge::live::replay_observer {

inline Json json_real(double value) {
    if (!std::isfinite(value))
        throw std::runtime_error("nonfinite replay fill number");
    if (value == 0.0) value = 0.0;
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << std::setprecision(17) << value;
    return Json::number(text.str());
}

inline Json json_i64(std::int64_t value) {
    return Json::number(std::to_string(value));
}

inline Json json_u64(std::uint64_t value) {
    return Json::number(std::to_string(value));
}

inline Json fill_record(int origin_input_index, std::int64_t timestamp, int bar_index,
                        bool is_entry, bool is_long, double contracts, double price,
                        const std::string& id, const std::string& comment,
                        std::uint64_t entry_incarnation) {
    return Json::object({
        {"origin_input_index", json_i64(origin_input_index)},
        {"timestamp", json_i64(timestamp)},
        {"bar_index", json_i64(bar_index)},
        {"order", Json::object({
            {"id", Json::string(id)},
            {"comment", Json::string(comment)},
            {"action", Json::string((is_entry ? is_long : !is_long) ? "buy" : "sell")},
            {"leg", Json::string(is_entry ? "entry" : "exit")},
            {"contracts", json_real(contracts)},
            {"price", json_real(price)},
            {"reduce_only", Json::boolean(!is_entry)},
            {"entry_incarnation", json_u64(entry_incarnation)},
        })},
    });
}

inline int export_fills(void* state, const char* path) {
    try {
        if (!state || !path) return -1;
        auto* host = dynamic_cast<pineforge::NativeStrategyHost*>(
            static_cast<pineforge::BacktestEngine*>(state));
        if (!host) return -1;
        std::ofstream output(path);
        if (!output) return -1;
        const auto lots = host->native_open_lots(std::numeric_limits<double>::quiet_NaN());
        const std::size_t closed_total = host->closed_trade_count();
        for (const auto& event : host->native_events(0)) {
            if (!event.command) continue;
            const auto* applied =
                std::get_if<pineforge::native_order::ExecutionAppliedEvent>(&*event.command);
            if (!applied) continue;
            const int origin = applied->cursor.point.input_interval_index;
            if (applied->first_trade_index > closed_total ||
                applied->closed_trade_count > closed_total - applied->first_trade_index)
                throw std::runtime_error("closed trade range out of bounds");
            for (std::size_t k = 0; k < applied->closed_trade_count; ++k) {
                const auto trade = host->closed_trade(applied->first_trade_index + k);
                output << fill_record(origin, trade.exit_time, trade.exit_bar_index, false,
                                      trade.is_long, trade.qty, trade.exit_price, trade.exit_id,
                                      trade.exit_comment, trade.entry_incarnation).dump()
                       << '\n';
            }
            if (!applied->opened_lot_incarnation) continue;
            bool found = false;
            for (const auto& lot : lots) {
                if (lot.entry_incarnation != applied->opened_lot_incarnation) continue;
                output << fill_record(origin, lot.entry_time_ms, lot.entry_bar_index, true,
                                      lot.signed_units > 0.0, std::abs(applied->opened_units),
                                      lot.entry_price, lot.entry_label, lot.entry_comment,
                                      lot.entry_incarnation).dump()
                       << '\n';
                found = true;
                break;
            }
            if (found) continue;
            for (std::size_t index = 0; index < closed_total; ++index) {
                const auto trade = host->closed_trade(index);
                if (trade.entry_incarnation != applied->opened_lot_incarnation) continue;
                output << fill_record(origin, trade.entry_time, trade.entry_bar_index, true,
                                      trade.is_long, std::abs(applied->opened_units),
                                      trade.entry_price, trade.entry_id, trade.entry_comment,
                                      trade.entry_incarnation).dump()
                       << '\n';
                found = true;
                break;
            }
            if (!found) throw std::runtime_error("opening lot metadata unavailable");
        }
        return output ? 0 : -1;
    } catch (...) {
        return -1;
    }
}

}  // namespace pineforge::live::replay_observer
