/*
 * The size of a limit order is fixed at the call, on its limit rounded to the
 * tick. The size read back at the call is the size that fills: long and short,
 * limit and stop-limit entries, a share of equity and a cash amount.
 *
 * docs/order-machine.md: "For a limit use the better of here and its level
 * without slippage." "For a stop use the farther of here and its level." "Use
 * the specified cash, including its fraction, or the percentage of equity at
 * the call." "Keep the same size through the fill."
 * include/pineforge/native_run_spec.hpp: "a buy limit rounds down and a sell
 * limit up, a stop the other way."
 *
 * Every bar and price here is invented.
 */

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Prints {
    double open, high, low, close;
};

// Opens past the limit, so a resting buy or sell limit fills at the open.
constexpr Prints below{9.25, 9.50, 9.00, 9.25};
constexpr Prints above{10.75, 11.00, 10.50, 10.75};
// Reaches the stop and stays clear of the limit.
constexpr Prints reaches_buy_stop{10.25, 10.75, 10.00, 10.50};
constexpr Prints reaches_sell_stop{9.75, 10.00, 9.25, 9.50};

struct Row {
    const char* name;
    bool buy;
    bool cash;                     // 10000 of cash, else 40 % of equity
    double stop, limit;            // as the script gives them
    double read_stop, read_limit;  // on the tick, as read back at the call
    double units;
    Prints first, second;          // the two bars after the call
    int fill_bar;
    double fill_price;
};

// Capital 30000, tick 0.25, quantity step 1, no fee, no slippage. The call is
// made on a bar that closes at 10.00. 40 % of equity is 12000.
//
// Buy: the limit 9.60 rounds down to 9.50. floor(12000 / 9.50) = 1263 and
// floor(10000 / 9.50) = 1052. The limit as written would give 1250 and 1041,
// the open 9.25 would give 1297 and 1081.
// Sell: the limit 10.40 rounds up to 10.50. floor(12000 / 10.50) = 1142 and
// floor(10000 / 10.50) = 952. The limit as written would give 1153 and 961,
// the open 10.75 would give 1116 and 930.
//
// In the stop-limit rows the buy limit lies below its stop and the sell limit
// above it, so each is sized on its limit. Sizing on the stop would give 1142
// and 952 for the buy (the stop 10.40 rounds up to 10.50), and 1263 and 1052
// for the sell (the stop 9.60 rounds down to 9.50). A limit that lies past its
// stop is sized on the stop; test_percent_size_fixed_at_call.cpp has that row.
constexpr Row rows[]{
    {"buy limit, equity", true, false, none, 9.60, none, 9.50, 1263,
     below, below, 1, 9.25},
    {"buy limit, cash", true, true, none, 9.60, none, 9.50, 1052,
     below, below, 1, 9.25},
    {"sell limit, equity", false, false, none, 10.40, none, 10.50, 1142,
     above, above, 1, 10.75},
    {"sell limit, cash", false, true, none, 10.40, none, 10.50, 952,
     above, above, 1, 10.75},
    {"buy stop-limit, equity", true, false, 10.40, 9.60, 10.50, 9.50, 1263,
     reaches_buy_stop, below, 2, 9.25},
    {"buy stop-limit, cash", true, true, 10.40, 9.60, 10.50, 9.50, 1052,
     reaches_buy_stop, below, 2, 9.25},
    {"sell stop-limit, equity", false, false, 9.60, 10.40, 9.50, 10.50, 1142,
     reaches_sell_stop, above, 2, 10.75},
    {"sell stop-limit, cash", false, true, 9.60, 10.40, 9.50, 10.50, 952,
     reaches_sell_stop, above, 2, 10.75},
};

// Calls the entry once at bar 0, reads the waiting order back in the same
// calculation and closes at the close of bar 3.
class Entry final : public source::PineStrategyHost {
public:
    explicit Entry(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.initial_capital = 30'000.0;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(
            row.cash ? QtyType::CASH : QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = row.cash ? 10'000.0 : 40.0;
        config.margin_long = config.margin_short = 100.0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 3) strategy_close_all();
        if (index != 0) return;
        strategy_entry("E", row_.buy, row_.limit, row_.stop);
        read = pending_order_count() == 1
            && pending_intent_view().copy_v1(0, &order) == 0;
    }

    bool read = false;
    pf_pending_order_v1_t order{};

private:
    const Row& row_;
};

Bar bar(int index, const Prints& p) {
    constexpr std::int64_t start = 1'262'304'000'000LL;  // an invented UTC midnight
    return {p.open, p.high, p.low, p.close, 1000.0, start + 60'000LL * index};
}

bool check(const Row& row) {
    const double last = row.second.close;
    const Prints flat{last, last, last, last};
    const std::vector<Bar> bars{bar(0, {10.00, 10.00, 10.00, 10.00}), bar(1, row.first),
                                bar(2, row.second), bar(3, flat), bar(4, flat)};
    Entry entry(row);
    entry.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    if (entry.last_run_status() != 0 || !entry.last_error().empty()) {
        std::printf("FAIL %s: the run did not complete: status %d error '%s'\n",
                    row.name, entry.last_run_status(), entry.last_error().c_str());
        return false;
    }

    const bool stop_ok = std::isnan(row.read_stop) ? std::isnan(entry.order.stop_price)
                                                   : entry.order.stop_price == row.read_stop;
    const bool at_call = entry.read && (entry.order.is_long != 0) == row.buy
        && entry.order.limit_price == row.read_limit && stop_ok
        && entry.order.qty == row.units;
    if (!at_call) {
        std::printf("FAIL %s at the call: read %d limit %.17g/%.17g stop %.17g/%.17g "
                    "units %.17g/%.17g\n", row.name, entry.read ? 1 : 0,
                    entry.order.limit_price, row.read_limit, entry.order.stop_price,
                    row.read_stop, entry.order.qty, row.units);
    }

    if (entry.closed_trade_count() != 1 || entry.live_position_size() != 0.0) {
        std::printf("FAIL %s: %zu trades, position %.17g; one closed trade expected\n",
                    row.name, static_cast<std::size_t>(entry.closed_trade_count()),
                    entry.live_position_size());
        return false;
    }
    const Trade trade = entry.get_trade(0);
    const bool filled = trade.is_long == row.buy && trade.entry_bar_index == row.fill_bar
        && trade.entry_price == row.fill_price && trade.qty == row.units;
    std::printf("%s %s: long %d bar %d/%d price %.17g/%.17g units %.17g/%.17g\n",
                at_call && filled ? "PASS" : "FAIL", row.name, trade.is_long ? 1 : 0,
                trade.entry_bar_index, row.fill_bar, trade.entry_price, row.fill_price,
                trade.qty, row.units);
    return at_call && filled;
}

}  // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
