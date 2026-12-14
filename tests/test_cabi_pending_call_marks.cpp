// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <iostream>
#include <limits>
#include <string_view>

namespace {
constexpr double capital = 3024;
constexpr double percent = 25;
constexpr double limit = 43;
constexpr double point_value = 2;
constexpr double step = 1;
constexpr double supplied = 8;

struct Strategy final : pineforge::source::PineStrategyHost {
    Strategy() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = percent;
        config.pyramiding = 2;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("default", true, limit);
        strategy_entry("explicit", true, limit, std::numeric_limits<double>::quiet_NaN(), supplied);
    }
};

template<class T>
bool require(const char* what, T actual, T expected) {
    if (actual == expected) return true;
    std::cerr << "NOT COMPARED: " << what << " got " << actual << ", expected " << expected << '\n';
    return false;
}

bool check_sizing_fields(const pf_pending_order_v1_t& row) {
    if (std::isnan(row.frozen_default_qty) && std::isnan(row.sizing_equity)
        && std::isnan(row.sizing_price)) return true;
    std::cerr << "FAIL " << row.id << ": expected NaN for all three sizing fields, got "
              << "frozen_default_qty=" << row.frozen_default_qty
              << ", sizing_equity=" << row.sizing_equity
              << ", sizing_price=" << row.sizing_price << '\n';
    return false;
}
} // namespace

int main() {
    Strategy strategy;
    pf_strategy_t handle = static_cast<pineforge::BacktestEngine*>(&strategy);
    strategy_set_syminfo_mintick(handle, 1);
    strategy_set_syminfo_pointvalue(handle, point_value);
    strategy_set_syminfo_metadata(handle, "qty_step", step);
    const pf_bar_t bars[] = {{56, 60, 52, 57, 10, 60'000}, {58, 66, 54, 62, 11, 120'000}};
    if (!require("stream begin", strategy_stream_begin(handle, bars, 2, "1", "1"), 0)) {
        std::cerr << strategy_get_last_error(handle) << '\n';
        return 1;
    }

    pf_pending_order_v1_t sized{}, own{};
    const bool copied = require("pending orders", strategy_pending_orders_len(handle), 2)
        && require("first order", strategy_pending_order_get(handle, 0, &sized, sizeof sized), 0)
        && require("second order", strategy_pending_order_get(handle, 1, &own, sizeof own), 0);
    if (!require("stream end", strategy_stream_end(handle, 0), 0) || !copied) return 1;

    if (!require("first id", std::string_view(sized.id), std::string_view("default"))
        || !require("second id", std::string_view(own.id), std::string_view("explicit"))) return 1;

    const bool default_ok = check_sizing_fields(sized);
    const bool explicit_ok = check_sizing_fields(own);
    return default_ok && explicit_ok ? 0 : 1;
}
