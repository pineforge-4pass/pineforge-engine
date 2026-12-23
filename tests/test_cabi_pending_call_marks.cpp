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
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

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
        strategy_entry("explicit", true, limit, missing, supplied);
    }
};

struct Reversal final : pineforge::source::PineStrategyHost {
    Reversal() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 300;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
    }

    pf_pending_order_v1_t during{};
    int status = -1;
    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("held", true, missing, missing, 3);
        if (pine_bar_index() != 1) return;
        // Five at 100 cannot open on 300, but the three held units can sell.
        strategy_entry("turn", false, missing, missing, 5);
        status = strategy_pending_order_get(static_cast<pineforge::BacktestEngine*>(this),
                                            0, &during, sizeof during);
    }
};

template<class T>
bool require(const char* what, T actual, T expected) {
    if (actual == expected) return true;
    std::cerr << "NOT COMPARED: " << what << " got " << actual << ", expected " << expected << '\n';
    return false;
}

bool check(const char* what, double actual, double expected) {
    if (actual == expected || (std::isnan(actual) && std::isnan(expected))) return true;
    std::cerr << "FAIL " << what << " got " << actual << ", expected " << expected << '\n';
    return false;
}

struct PriceProbe final : pineforge::source::PineStrategyHost {
    PriceProbe(bool buy, int slip) : buy(buy) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::CASH);
        config.default_qty_value = 1000;
        config.pyramiding = 2;
        config.slippage = slip;
        configure_pine_strategy(config);
    }

    bool buy;
    pf_pending_order_v1_t market{};
    int market_status = -1;
    void on_source_bar(const pineforge::Bar&) override {
        const double level = buy ? 90 : 110;
        // Same limit, same ten units: 900 / 90 or 1100 / 110 versus ten
        // supplied units, for which the signal mark stays 100.
        if (!config_.slippage) {
            strategy_entry("cash", buy, level, missing, buy ? 900 : 1100, {}, {}, 0,
                           static_cast<int>(pineforge::QtyType::CASH));
            strategy_order("units", buy, 10, level);
        }
        // Adding a limit keeps the queue place but replaces the sizing facts.
        strategy_entry("amended", buy);
        market_status = strategy_pending_order_get(static_cast<pineforge::BacktestEngine*>(this),
                                                  config_.slippage ? 0 : 2, &market, sizeof market);
        strategy_entry("amended", buy, level);
    }
};

bool check_prices(bool buy, int slip) {
    PriceProbe strategy(buy, slip);
    pf_strategy_t handle = static_cast<pineforge::BacktestEngine*>(&strategy);
    strategy_set_syminfo_mintick(handle, 1);
    strategy_set_syminfo_metadata(handle, "qty_step", 1);
    const pineforge::Bar bar{100, 100, 100, 100, 1, 60'000};
    strategy.run(&bar, 1);
    if (!require("price probe error", std::string_view(strategy.last_error()), std::string_view{})
        || !require("price probe count", strategy_pending_orders_len(handle), slip ? 1 : 3)) return false;

    const double level = buy ? 90 : 110;
    const auto read = [&](int index, std::string_view id, double units, double price) {
        pf_pending_order_v1_t row{};
        if (!require("price copy", strategy_pending_order_get(handle, index, &row, sizeof row), 0)
            || !require("price id", std::string_view(row.id), id)) return false;
        bool ok = check("working limit", row.limit_price, level);
        ok &= check("working quantity", row.qty, units);
        ok &= check("accepted sizing price", row.sizing_price, price);
        ok &= check("stop price alias", row.default_stop_sizing_price, price);
        if (id == "amended") ok &= check("amended frozen quantity", row.frozen_default_qty, units);
        if (!ok) std::cerr << "FAIL " << id << (buy ? " buy" : " sell") << " slip " << slip << '\n';
        return ok;
    };
    if (!require("market copy", strategy.market_status, 0)
        || !require("market id", std::string_view(strategy.market.id), std::string_view("amended")))
        return false;
    // A tick is 1. With two ticks the market uses 100 + 2 = 102 or 100 - 2 = 98.
    const double market_price = 100 + (buy ? slip : -slip);
    bool ok = check("market price", strategy.market.sizing_price, market_price);
    ok &= check("market price alias", strategy.market.default_stop_sizing_price, market_price);
    ok &= check("market frozen quantity", strategy.market.frozen_default_qty,
                std::floor(1000 / market_price));
    if (!slip) {
        ok &= read(0, "cash", 10, level);
        ok &= read(1, "units", 10, 100);
    }
    // The new limit works floor(1000 / 90) = 11 or floor(1000 / 110) = 9.
    // expectation corrected: 100 or 102 -> 90 and 100 -> 110, because the accepted limit replaces the market.
    // expectation corrected: 10 or 9 -> 11 or 9, because the limit also replaces the frozen size.
    ok &= read(slip ? 0 : 2, "amended", buy ? 11 : 9, level);
    return ok;
}

struct UnitsProbe final : pineforge::source::PineStrategyHost {
    explicit UnitsProbe(bool buy) : buy(buy) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::FIXED);
        config.default_qty_value = 10;
        config.pyramiding = 2;
        config.slippage = 2;
        configure_pine_strategy(config);
    }

    bool buy;
    pf_pending_order_v1_t sized{}, own{};
    int sized_status = -1, own_status = -1;
    void on_source_bar(const pineforge::Bar&) override {
        strategy_entry("default", buy);
        strategy_entry("explicit", buy, missing, missing, 10);
        auto* engine = static_cast<pineforge::BacktestEngine*>(this);
        sized_status = strategy_pending_order_get(engine, 0, &sized, sizeof sized);
        own_status = strategy_pending_order_get(engine, 1, &own, sizeof own);
    }
};

// A size in units shows the call's mark of 100, wherever the units come from.
// Two ticks of slippage, 102 for a buy and 98 for a sell, belong to money sizes.
bool check_units_mark(bool buy) {
    UnitsProbe strategy(buy);
    pf_strategy_t handle = static_cast<pineforge::BacktestEngine*>(&strategy);
    strategy_set_syminfo_mintick(handle, 1);
    strategy_set_syminfo_metadata(handle, "qty_step", 1);
    const pineforge::Bar bar{100, 100, 100, 100, 1, 60'000};
    strategy.run(&bar, 1);
    if (!require("units probe error", std::string_view(strategy.last_error()), std::string_view{})
        || !require("default copy", strategy.sized_status, 0)
        || !require("explicit copy", strategy.own_status, 0)
        || !require("default id", std::string_view(strategy.sized.id), std::string_view("default"))
        || !require("explicit id", std::string_view(strategy.own.id), std::string_view("explicit")))
        return false;
    bool ok = true;
    for (const auto* row : {&strategy.sized, &strategy.own}) {
        ok &= check("units price", row->sizing_price, 100);
        ok &= check("units stop price alias", row->default_stop_sizing_price, 100);
        ok &= check("units working quantity", row->qty, 10);
    }
    return ok;
}

struct RepeatProbe final : pineforge::source::PineStrategyHost {
    explicit RepeatProbe(bool buy) : buy(buy) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::CASH);
        config.default_qty_value = 990;
        config.margin_long = config.margin_short = 100;
        config.pyramiding = 6;
        configure_pine_strategy(config);
    }

    bool buy;
    void on_source_bar(const pineforge::Bar&) override {
        const bool later = pine_bar_index() == 1;
        const double level = buy ? 90 : 110;
        strategy_entry("same", buy, level);
        strategy_entry("changed", buy, later ? (buy ? 80 : 120) : level);
        strategy_entry("explicit", buy, level, missing, later ? (buy ? 11 : 9) : missing);
        // A buy stop and a sell limit both rest above the mark. One at
        // 12000 exceeds the ceiling even though one at the mark fits.
        const double high = later ? 12'000 : 110;
        strategy_entry("refused", buy, buy ? missing : high, buy ? high : missing, 1);
        if (!later) strategy_entry("seed", buy, missing, missing, 1);
    }
};

bool check_repeat(bool buy) {
    RepeatProbe strategy(buy);
    pf_strategy_t handle = static_cast<pineforge::BacktestEngine*>(&strategy);
    strategy_set_syminfo_mintick(handle, 1);
    strategy_set_syminfo_metadata(handle, "qty_step", 1);
    const double mark = buy ? 102 : 98;
    const pineforge::Bar bars[] = {{100, 100, 100, 100, 1, 60'000},
                                    {100, 102, 98, mark, 1, 120'000}};
    strategy.run(bars, 2);
    if (!require("repeat error", std::string_view(strategy.last_error()), std::string_view{})
        || !require("repeat count", strategy_pending_orders_len(handle), 4)
        || !require("seed position", strategy.live_position_size(), buy ? 1.0 : -1.0)) return false;
    bool ok = true;
    int same_count = 0, changed_count = 0, own_count = 0, refused_count = 0;
    for (int i = 0; i < 4; ++i) {
        pf_pending_order_v1_t row{};
        if (!require("repeat copy", strategy_pending_order_get(handle, i, &row, sizeof row), 0))
            return false;
        const std::string_view id(row.id);
        const bool refused = id == "refused";
        const bool changed = id == "changed";
        const bool own = id == "explicit";
        if (!require("known repeat id", refused || changed || own || id == "same", true)) return false;
        ++(refused ? refused_count : changed ? changed_count : own ? own_count : same_count);
        // Seed fills at 100: long 102 - 100 or short 100 - 98 adds two.
        // 990 / 90 = 11, 990 / 110 = 9. The changed limits work
        // floor(990 / 80) = 12 or floor(990 / 120) = 8.
        const double level = changed ? (buy ? 80 : 120) : (buy ? 90 : 110);
        const double units = refused ? 1 : std::floor(990 / level);
        const double price = refused ? 100 : own ? mark : level;
        bool match = check("call bar", row.created_bar, refused ? 0 : 1);
        match &= check("mark", row.sizing_mark, refused ? 100 : mark);
        match &= check("equity", row.sizing_equity, refused ? 10'000 : 10'002);
        match &= check("price", row.sizing_price, price);
        match &= check("stop price alias", row.default_stop_sizing_price, price);
        match &= check("frozen", row.frozen_default_qty, refused || own ? missing : units);
        match &= check("working", row.qty, units);
        match &= check("level", refused && buy ? row.stop_price : row.limit_price, refused ? 110 : level);
        match &= check("carry", row.tv_carry_qty, refused ? 0 : 1);
        const auto side = buy ? pineforge::PositionSide::LONG : pineforge::PositionSide::SHORT;
        match &= check("book side", row.created_position_side, static_cast<int>(
            refused ? pineforge::PositionSide::FLAT : side));
        match &= check("book cycle", row.created_position_cycle_seq, refused ? 0 : strategy.position_cycle_seq());
        if (!match) std::cerr << "FAIL " << id << (buy ? " buy" : " sell") << '\n';
        ok &= match;
    }
    return require("same rows", same_count, 1) && require("changed rows", changed_count, 1)
        && require("explicit rows", own_count, 1) && require("refused rows", refused_count, 1) && ok;
}

bool check_reversal() {
    Reversal strategy;
    pf_strategy_t handle = static_cast<pineforge::BacktestEngine*>(&strategy);
    const pf_bar_t bars[] = {{100, 100, 100, 100, 1, 60'000}, {100, 100, 100, 100, 1, 120'000}};
    if (!require("reversal begin", strategy_stream_begin(handle, bars, 2, "1", "1"), 0)) return false;
    pf_pending_order_v1_t after{};
    const bool copied = require("in-call copy", strategy.status, 0)
        && require("turn count", strategy_pending_orders_len(handle), 1)
        && require("turn copy", strategy_pending_order_get(handle, 0, &after, sizeof after), 0)
        && require("in-call id", std::string_view(strategy.during.id), std::string_view("turn"))
        && require("turn id", std::string_view(after.id), std::string_view("turn"));
    if (!require("reversal end", strategy_stream_end(handle, 0), 0) || !copied) return false;
    bool ok = check("turn bar", after.created_bar, 1);
    ok &= check("carry in sending calculation", strategy.during.tv_carry_qty, 3);
    ok &= check("published carry", after.tv_carry_qty, 3);
    ok &= check("closing leg only", after.affordability_close_only, 1);
    // Only the close of the three held units can be paid (rule 19).
    ok &= check("requested units", after.market_admission_observation_requested_quantity, 5);
    // The call asked for five units even though only three could trade.
    ok &= check("own units at the call", strategy.during.sbmt_own_qty, 5);
    ok &= check("own units after the call", after.pine_frozen_market_instruction_own_units, 5);
    ok &= check("working units", after.qty, 3);
    ok &= check("submitted units", after.sbmt_tx_qty, 3);
    return ok;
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

    // expectation corrected: NaN -> 3024, 43, 8, because 25% of 3024 buys 8 whole units at 43 * 2.
    bool ok = check("default equity", sized.sizing_equity, capital);
    ok &= check("default price", sized.sizing_price, limit);
    ok &= check("default size", sized.frozen_default_qty, 8);
    ok &= check("default qty", sized.qty, 8);
    ok &= check("default mark", sized.sizing_mark, 57);
    ok &= check("default FX", sized.sizing_fx, 1);
    ok &= check("placement quantity", sized.default_stop_placement_qty, 8);
    ok &= check("placement equity", sized.default_stop_placement_equity, capital);
    ok &= check("signal close", sized.default_stop_placement_signal_close, 57);
    ok &= check("placement price", sized.default_stop_sizing_price, limit);
    // Explicit units skip the price division. The snapshot starts at bar 0's close.
    ok &= check("explicit equity", own.sizing_equity, capital);
    ok &= check("explicit price", own.sizing_price, 57);
    ok &= check("explicit has no default size", own.frozen_default_qty, missing);
    ok &= check_reversal();
    ok &= check_prices(true, 0);
    ok &= check_prices(false, 0);
    ok &= check_prices(true, 2);
    ok &= check_prices(false, 2);
    ok &= check_units_mark(true);
    ok &= check_units_mark(false);
    ok &= check_repeat(true);
    ok &= check_repeat(false);
    return ok ? 0 : 1;
}
