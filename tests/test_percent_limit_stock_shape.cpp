// Engine issue 1270: a default percent-of-equity MARKET entry is sized when its call places it,
// on the order bar's close on its nearest tick, taken from the close's own double with no
// decimal tie rule. Every close here is half a tick between two ticks: the ones whose double is
// under that half are sized on the lower tick, the one whose double is over it on the upper
// tick. The cost check at the fill is unchanged.
//
// Each row restates one TradingView entry. The order bar's close, the next open, the equity
// before the order, the tick and the percentage are the measured ones; the bars around them are
// invented. The expected shares and booked price are the ones TradingView booked, never what a
// code path prints. All rows are long, at full margin, without commission or slippage, on a
// tick of 0.01.
//
// With u the spacing of doubles from 8 to 16 (2^-49), each close's double sits under (-) or
// over (+) its decimal half by: 9.905 -9/25 u, 9.985 -8/25 u, 9.075 -10/25 u, 9.275 +5/25 u,
// 9.655 -9/25 u.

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

Bar flat_bar(std::int64_t timestamp, double price) {
    return {price, price, price, price, 1.0, timestamp};
}

class Entry final : public source::PineStrategyHost {
public:
    Entry(const Case& row, bool reversal = false) : row_(row), reversal_(reversal) {
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = row.percent;
        config.margin_long = 100.0;
        config.margin_short = reversal ? 50.0 : 100.0;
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
        if (reversal_) {
            if (index == 0) strategy_entry("short", false, kNaN, kNaN, 991.0);
            if (index == 2) strategy_entry(row_.id, true);
            if (index == 3 && live_position_size() != 0.0) strategy_close_all();
            return;
        }
        if (index == 0) strategy_entry(row_.id, true);
        if (index == 1 && live_position_size() != 0.0) strategy_close_all();
    }

private:
    Case row_;
    bool reversal_;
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

// Against a held short: 991 sold at the bar-1 open 10.08, the long call at the bar-2 close,
// the reversal at the bar-3 open, the close at the bar-4 open.
bool run_reversal(const Case& row) {
    Entry strategy(row, true);
    const Bar bars[] = {
        flat_bar(row.signal_time - 1'800'000, 10.08),
        {10.08, 10.08, 9.94, 9.94, 1.0, row.signal_time - 900'000},
        {9.93, 9.97, 9.90, row.signal_close, 1.0, row.signal_time},
        flat_bar(row.fill_time, row.fill_open),
        flat_bar(row.exit_time, row.exit_open),
    };
    strategy.run(bars, static_cast<int>(sizeof bars / sizeof *bars), "15", "15", false);
    if (!check_status(strategy, row.id)) return false;
    if (strategy.closed_trade_count() != 2) {
        std::fprintf(stderr, "FAIL %s: expected two closed trades, got %zu\n",
                     row.id, strategy.closed_trade_count());
        return false;
    }
    return check_trade(strategy, row, 3);
}
} // namespace

int main() {
    int failures = 0;

    // k1: measured on TradingView with owned scripts (2026-12-05).
    // 90 % of 1000000 = 900000. The close 9.905 is on the lower tick 9.90:
    // floor(900000 / 9.90) = 90909. The upper tick 9.91 would give 90817. The open 9.905 is
    // booked at 9.90.
    failures += !run_flat({"k1", 1'000'000.0, 90.0, 9.905, 9.905, 9.925,
                           1'743'516'000'000, 1'743'516'900'000, 1'743'517'800'000,
                           true, 9.90, 90909.0});
    // k2: measured on TradingView with owned scripts (2026-12-05).
    // 90 % of 1002727.27 = 902454.54. The close 9.985 is on the lower tick 9.98:
    // floor(902454.54 / 9.98) = 90426. The upper tick 9.99 would give 90335.
    failures += !run_flat({"k2", 1'002'727.2699999999, 90.0, 9.985, 9.98, 10.06,
                           1'743'601'500'000, 1'743'602'400'000, 1'743'603'300'000,
                           true, 9.98, 90426.0});
    // k3: measured on TradingView with owned scripts (2026-12-05).
    // 90 % of 1009961.35 = 908965.21. The close 9.075 is on the lower tick 9.07:
    // floor(908965.21 / 9.07) = 100216. The upper tick 9.08 would give 100106.
    failures += !run_flat({"k3", 1'009'961.35, 90.0, 9.075, 9.08, 9.20,
                           1'744'388'100'000, 1'744'389'000'000, 1'744'389'900'000,
                           true, 9.08, 100216.0});
    // k4: measured on TradingView with owned scripts (2026-12-05).
    // 90 % of 1021987.27 = 919788.54. The close 9.275 is on the upper tick 9.28, its double
    // being over the half: floor(919788.54 / 9.28) = 99115. The lower tick 9.27 would give
    // 99222.
    failures += !run_flat({"k4", 1'021'987.27, 90.0, 9.275, 9.28, 9.265,
                           1'744'394'400'000, 1'744'395'300'000, 1'744'396'200'000,
                           true, 9.28, 99115.0});
    // k5: measured on TradingView with owned scripts (2026-12-05).
    // 90 % of 1020996.12 = 918896.51. The close 9.655 is on the lower tick 9.65:
    // floor(918896.51 / 9.65) = 95222. The upper tick 9.66 would give 95123.
    failures += !run_flat({"k5", 1'020'996.1200000001, 90.0, 9.655, 9.66, 9.725,
                           1'744'649'100'000, 1'744'650'000'000, 1'744'650'900'000,
                           true, 9.66, 95222.0});

    // F1: measured on TradingView with owned scripts (2026-09-25).
    // A long call against a short of 991 from 10.08. At the close 9.905, on the lower tick
    // 9.90, the equity is 10000 + 991 x 0.18 = 10178.38 and the size
    // floor(10178.38 / 9.90) = 1028. The upper tick 9.91 would give 1027. The open 9.905 is
    // booked at 9.90, where 1028 cost 10177.20 and fit.
    failures += !run_reversal({"F1", 10'000.0, 100.0, 9.905, 9.905, 9.94,
                               1'743'516'000'000, 1'743'516'900'000, 1'743'517'800'000,
                               true, 9.90, 1028.0});
    // F2: measured on TradingView with owned scripts (2026-12-04).
    // The close 9.985 is on the lower tick 9.98: floor(10010.08 / 9.98) = 1003, which costs
    // 10009.94 at the open 9.98 and fits. The upper tick 9.99 would give 1002.
    failures += !run_flat({"F2", 10'010.08, 100.0, 9.985, 9.98, 10.06,
                           1'743'601'500'000, 1'743'602'400'000, 1'743'603'300'000,
                           true, 9.98, 1003.0});
    // F3: measured on TradingView with owned scripts (2026-12-04): no entry.
    // The close 9.075 is on the lower tick 9.07: floor(10032.88 / 9.07) = 1106, which costs
    // 10042.48 at the open 9.08, more than 10032.88: refused. The upper tick 9.08 would give
    // 1104, which costs 10024.32 and would be entered.
    failures += !run_flat({"F3", 10'032.88, 100.0, 9.075, 9.08, 9.20,
                           1'744'388'100'000, 1'744'389'000'000, 1'744'389'900'000,
                           false, 0.0, 0.0});
    return failures == 0 ? 0 : 1;
}
