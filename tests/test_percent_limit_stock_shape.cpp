// Engine issue 1270: a default percent-of-equity MARKET entry is sized when its call places it,
// on the order bar's close on its nearest tick, taken from the close's own double with no
// decimal tie rule. Every close here is half a tick between two ticks: the ones whose double is
// under that half are sized on the lower tick, the one whose double is over it on the upper
// tick. The cost is checked at the fill.
//
// The prices are made up. All rows are long, at full margin, without commission or slippage, on a
// tick of 0.01.
//
// With u the spacing of doubles from 8 to 16 (2^-49), each close's double sits under (-) or
// over (+) its decimal half by: 9.065 -7/25 u, 9.145 -6/25 u, 9.235 -8/25 u, 9.245 -11/25 u,
// 9.005 +11/25 u.

#include <cmath>
#include <cinttypes>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t bar_ms = 900'000;

struct Case {
    const char* id;
    double capital;
    double percent;
    double signal_close;
    double fill_open;
    double exit_open;
    std::int64_t signal_time;
    std::int64_t fill_time;
    std::int64_t exit_time;
    bool has_trade;
    double booked_price;
    double qty;
};

// The short that a call turns: its size, and open, high, low and close of the three bars up to
// the call.
struct Held {
    double units;
    double bars[3][4];
};

Bar flat_bar(std::int64_t timestamp, double price) {
    return {price, price, price, price, 1.0, timestamp};
}

class Entry final : public source::PineStrategyHost {
public:
    Entry(const Case& row, double held = 0.0) : row_(row), held_(held) {
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = row.percent;
        config.margin_long = 100.0;
        config.margin_short = held > 0.0 ? 50.0 : 100.0;
        config.pyramiding = 1;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (held_ > 0.0) {
            if (index == 0) strategy_entry("short", false, kNaN, kNaN, held_);
            if (index == 2) strategy_entry(row_.id, true);
            if (index == 3 && live_position_size() != 0.0) strategy_close_all();
            return;
        }
        if (index == 0) strategy_entry(row_.id, true);
        if (index == 1 && live_position_size() != 0.0) strategy_close_all();
    }

private:
    Case row_;
    double held_;
};

bool check_status(const Entry& strategy, const char* id) {
    if (strategy.last_run_status() == 0 && strategy.last_error().empty()) return true;
    std::fprintf(stderr, "NOT COMPARED %s: status=%d error='%s'\n", id,
                 strategy.last_run_status(), strategy.last_error().c_str());
    return false;
}

bool check_trade(const Entry& strategy, const Case& row, int entry_bar) {
    for (std::size_t i = 0; i < strategy.closed_trade_count(); ++i) {
        const Trade trade = strategy.get_trade(static_cast<int>(i));
        if (trade.entry_id != row.id) continue;
        const bool same = trade.is_long && trade.entry_bar_index == entry_bar
            && trade.entry_time == row.fill_time
            && std::abs(trade.entry_price - row.booked_price) < 1e-9
            && trade.qty == row.qty;
        if (!same) {
            std::fprintf(stderr,
                         "FAIL %s: expected bar %d at %" PRId64 ", %.17g x %.17g; "
                         "got bar %d at %" PRId64 ", %.17g x %.17g\n",
                         row.id, entry_bar, row.fill_time, row.booked_price, row.qty,
                         trade.entry_bar_index, trade.entry_time, trade.entry_price, trade.qty);
        }
        return same;
    }
    std::fprintf(stderr, "FAIL %s: expected an entry row, closed trades=%zu\n",
                 row.id, strategy.closed_trade_count());
    return false;
}

// From flat: the call at bar 0, the fill at the bar-1 open, the close at the bar-2 open.
bool run_flat(const Case& row) {
    Entry strategy(row);
    const Bar bars[] = {
        flat_bar(row.signal_time, row.signal_close),
        flat_bar(row.fill_time, row.fill_open),
        flat_bar(row.exit_time, row.exit_open),
    };
    strategy.run(bars, static_cast<int>(sizeof bars / sizeof *bars), "15", "15", false);
    if (!check_status(strategy, row.id)) return false;
    if (!row.has_trade) {
        const bool same = strategy.closed_trade_count() == 0
            && strategy.live_position_size() == 0.0;
        if (!same)
            std::fprintf(stderr, "FAIL %s: expected no entry, closed trades=%zu position=%.17g\n",
                         row.id, strategy.closed_trade_count(), strategy.live_position_size());
        return same;
    }
    if (strategy.closed_trade_count() != 1) {
        std::fprintf(stderr, "FAIL %s: expected one closed trade, got %zu\n",
                     row.id, strategy.closed_trade_count());
        return false;
    }
    return check_trade(strategy, row, 1);
}

// Against a held short: sold at the bar-1 open, the long call at the bar-2 close, the reversal
// at the bar-3 open, the close at the bar-4 open.
bool run_reversal(const Case& row, const Held& held) {
    Entry strategy(row, held.units);
    std::vector<Bar> bars;
    for (int i = 0; i < 3; ++i) {
        const auto& price = held.bars[i];
        bars.push_back({price[0], price[1], price[2], price[3], 1.0, row.signal_time + (i - 2) * bar_ms});
    }
    bars.push_back(flat_bar(row.fill_time, row.fill_open));
    bars.push_back(flat_bar(row.exit_time, row.exit_open));
    strategy.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    if (!check_status(strategy, row.id)) return false;
    if (strategy.closed_trade_count() != 2) {
        std::fprintf(stderr, "FAIL %s: expected two closed trades, got %zu\n",
                     row.id, strategy.closed_trade_count());
        return false;
    }
    return check_trade(strategy, row, 3);
}

constexpr std::int64_t signal_at = 1'704'067'200'000;
constexpr std::int64_t fill_at = signal_at + bar_ms;
constexpr std::int64_t exit_at = fill_at + bar_ms;

// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are made up.
constexpr Case from_flat[] = {
    // 90 % of 1000000 = 900000. The close 9.065 is on the lower tick 9.06:
    // floor(900000 / 9.06) = 99337. The upper tick 9.07 would give 99228. The open 9.065 is
    // booked at 9.06.
    {"k1", 1'000'000.0, 90.0, 9.065, 9.065, 9.12, signal_at, fill_at, exit_at, true, 9.06, 99337.0},
    // The close 9.145 is on the lower tick 9.14: floor(900000 / 9.14) = 98468. The upper tick
    // 9.15 would give 98360.
    {"k2", 1'000'000.0, 90.0, 9.145, 9.14, 9.20, signal_at, fill_at, exit_at, true, 9.14, 98468.0},
    // The close 9.235 is on the lower tick 9.23: floor(900000 / 9.23) = 97508. The upper tick
    // 9.24, where the next bar opens, would give 97402.
    {"k3", 1'000'000.0, 90.0, 9.235, 9.24, 9.30, signal_at, fill_at, exit_at, true, 9.24, 97508.0},
    // The close 9.005 is on the upper tick 9.01, its double being over the half:
    // floor(900000 / 9.01) = 99889. The lower tick 9.00 would give 100000.
    {"k4", 1'000'000.0, 90.0, 9.005, 9.01, 8.95, signal_at, fill_at, exit_at, true, 9.01, 99889.0},
    // The close 9.245 is on the lower tick 9.24: floor(900000 / 9.24) = 97402. The upper tick
    // 9.25, where the next bar opens, would give 97297.
    {"k5", 1'000'000.0, 90.0, 9.245, 9.25, 9.30, signal_at, fill_at, exit_at, true, 9.25, 97402.0},
    // All of 10000. The close 9.145 is on the lower tick 9.14: floor(10000 / 9.14) = 1094, which
    // costs 9999.16 at the open 9.14 and fits. The upper tick 9.15 would give 1092.
    {"F2", 10'000.0, 100.0, 9.145, 9.14, 9.20, signal_at, fill_at, exit_at, true, 9.14, 1094.0},
    // The close 9.235 is on the lower tick 9.23: floor(10000 / 9.23) = 1083, which costs 10006.92
    // at the open 9.24, more than 10000: refused. The upper tick 9.24 would give 1082, which
    // costs 9997.68 and would be entered.
    {"F3", 10'000.0, 100.0, 9.235, 9.24, 9.30, signal_at, fill_at, exit_at, false, 0.0, 0.0},
};

// A long call against a short of 1000 from 9.25. At the close 9.065, on the lower tick 9.06, the
// equity is 10000 + 1000 x 0.19 = 10190 and the size floor(10190 / 9.06) = 1124. The upper tick
// 9.07 would give 10180 and 1122. The open 9.065 is booked at 9.06, where 1124 cost 10183.44 and
// fit.
constexpr Case turn{"F1", 10'000.0, 100.0, 9.065, 9.065, 9.10, signal_at, fill_at, exit_at, true, 9.06, 1124.0};
constexpr Held short_of_1000{
    1000.0, {{9.25, 9.25, 9.25, 9.25}, {9.25, 9.25, 9.10, 9.10}, {9.10, 9.12, 9.05, 9.065}}};

#if __has_include("fixtures/percent_limit_stock_shape/rows.hpp")
#include "fixtures/percent_limit_stock_shape/rows.hpp"
#define PF_MORE_ROWS 1
#else
#define PF_MORE_ROWS 0
#endif
} // namespace

int main() {
    int failures = 0;
    for (const Case& row : from_flat) failures += !run_flat(row);
    failures += !run_reversal(turn, short_of_1000);
#if PF_MORE_ROWS
    for (const Case& row : more_from_flat) failures += !run_flat(row);
    failures += !run_reversal(more_turn, more_held);
#endif
    return failures == 0 ? 0 : 1;
}
