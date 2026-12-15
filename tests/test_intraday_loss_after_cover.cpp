#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>

namespace {
using namespace pineforge;

constexpr std::int64_t day = 86'400'000;
constexpr std::int64_t start = 19'723 * day;
constexpr Bar bars[] = {
    {101, 102, 98, 100,    1, start},
    {100, 101, 79,  80,    1, start + day},
    { 80,  88, 74,  86,    1, start + 2 * day},
    { 86,  87, 84,  85.31, 1, start + 3 * day},
    { 87,  89, 84,  85,    1, start + 4 * day},
    { 90, 102, 89, 101,    1, start + 5 * day},
    {101, 102, 99, 101,    1, start + 6 * day},
};

class ShortRisk final : public source::PineStrategyHost {
public:
    explicit ShortRisk(double cap) : cap_(cap) {
        source::PineStrategyConfig config{};
        config.initial_capital = 100'000;
        config.pyramiding = 0;
        config.calc_on_order_fills = true;
        config.process_orders_on_close = false;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.01;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        // Rule 23: use the finished close for the bearish filters.
        const double position = signed_position_size();
        const bool allow_trading = bar.close < 101;
        const bool short_trigger = is_last_tick() && allow_trading && position == 0;
        set_pine_risk_max_intraday_loss(cap_, true);
        if (short_trigger) {
            const auto point = current_execution_point();
            if (pine_bar_index() == 2 && point
                && point->decision.coordinate.path_phase == NativePathPhase::Low)
                reply_close = bar.close;
            strategy_entry("Short", false);
        }
        if (position < 0) {
            strategy_exit("Short Risk", "Short", 76, 115);
            if (is_last_tick() && !allow_trading)
                strategy_close("Short", "Dynamic Exit");
        }
    }

    double reply_close = -1;

private:
    double cap_;
};

bool check(double cap, bool blocked) {
    ShortRisk host(cap);
    host.run(bars, static_cast<int>(std::size(bars)), "1D", "1D", false);
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.trade_count() < 1) {
        std::fprintf(stderr, "NOT COMPARED run at cap %g: expected status 0, no error and >=1 closed "
                     "trade; got %d '%s' and %d\n", cap, host.last_run_status(),
                     host.last_error().c_str(), host.trade_count());
        return false;
    }
    const Trade first = host.get_trade(0);
    if (first.is_long || first.entry_id != "Short" || first.entry_bar_index != 1 || first.entry_price != 100
        || first.qty != 99 || !first.exit_from_bracket || first.exit_id != "Short Risk"
        || first.exit_bar_index != 2 || first.exit_price != 76) {
        std::fprintf(stderr, "NOT COMPARED cover at cap %g: expected short id=Short 99 bar 1@100 -> "
                     "bracket Short Risk bar 2@76; got %s id=%s %g bar %d@%g -> bracket=%d %s bar %d@%g\n",
                     cap, first.is_long ? "long" : "short", first.entry_id.c_str(), first.qty,
                     first.entry_bar_index, first.entry_price, first.exit_from_bracket,
                     first.exit_id.c_str(), first.exit_bar_index, first.exit_price);
        return false;
    }
    if (host.reply_close != bars[2].close) {
        std::fprintf(stderr, "NOT COMPARED calculation at cap %g: expected flat sell call at bar 2 low "
                     "with close %g, got %g (-1 absent)\n", cap, bars[2].close, host.reply_close);
        return false;
    }
    const int count = host.report_trade_count();
    // The cover removes 99 * (100 - 80) of opening profit before its
    // gain posts. The settled balance is above the opening equity.
    // The drop of 1,980 exceeds 1.5% of 101,979.01 but not 2%.
    // Kept at the earlier value: no TradingView reading yet.
    // PROBE: At 1.5%, does the short wait until bar 4 after the cover on bar 2?
    if (blocked && count >= 2) {
        const Trade next = host.get_report_trade(1);
        if (!next.is_long && next.entry_bar_index == 2) {
            std::fprintf(stderr, "FAIL rule 22 cap %g: expected no short on cover bar 2, got %s %g at %g; "
                         "later size NOT COMPARED: expected next entry bar 4, got 2 (trades expected 2, got %d)\n",
                         cap, next.entry_id.c_str(), next.qty, next.entry_price, count);
            return false;
        }
    }
    if (count != 2) {
        std::fprintf(stderr, "NOT COMPARED trade count at cap %g: expected 2 trades including open lots, got %d\n",
                     cap, count);
        return false;
    }
    const Trade next = host.get_report_trade(1);
    const int entry = blocked ? 4 : 2;
    const double price = blocked ? bars[4].open : bars[2].low;
    // Under rule 18 the later call sizes at 85.31, before the gap to 87.
    constexpr double equity = 100'000 + 99 * (100 - 76) - 99 * (100 + 76) * 0.0001;
    const double quote = blocked ? bars[3].close : bars[2].low;
    const double units = std::floor(0.10 * equity / (quote * 1.0001));
    // Rule 18 sizes the short at the call price once its bar is known.
    if (next.is_long || next.entry_id != "Short" || next.entry_bar_index != entry
        || next.entry_price != price || next.qty != units) {
        std::fprintf(stderr, "FAIL next entry at cap %g: expected short id=Short %g bar %d@%g, "
                     "got %s id=%s %g bar %d@%g\n", cap, units, entry, price,
                     next.is_long ? "long" : "short", next.entry_id.c_str(), next.qty,
                     next.entry_bar_index, next.entry_price);
        return false;
    }
    return true;
}
}

int main() {
    if (!check(2.0, false)) return 1;
    return check(1.5, true) ? 0 : 1;
}
