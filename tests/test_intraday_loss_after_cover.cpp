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

bool check(double cap, int expected_count) {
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
    if (count != expected_count) {
        std::fprintf(stderr, "NOT COMPARED trade count at cap %g: expected %d trades including open lots, got %d\n",
                     cap, expected_count, count);
        return false;
    }
    const Trade next = host.get_report_trade(1);
    // expectation corrected: bar 4 at 87 -> bar 2 at 74 at 1.5%, because
    // the cover leaves no position when the opening profit leaves the book.
    const int entry = 2;
    const double price = bars[entry].low;
    constexpr double equity = 100'000 + 99 * (100 - 76) - 99 * (100 + 76) * 0.0001;
    const double units = std::floor(0.10 * equity / (price * 1.0001));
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
    if (!check(2.0, 2)) return 1;
    // expectation corrected: 2 -> 3, because the admitted short loses
    // 138 * (88 - 74) at the high. Only the tighter limit closes it,
    // leaving the next session free to enter again.
    return check(1.5, 3) ? 0 : 1;
}
