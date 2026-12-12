#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct Row {
    bool is_long;
    bool recalculate;
    Bar next;
    double stop;
    double limit;
    double exit_price;
};

struct Fill {
    std::string label;
    std::uint64_t ordinal;
    int bar;
    NativePathPhase phase;
    double price;
    double opened;
    double closed;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Row& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = row.recalculate;
        config.initial_capital = 10'000;
        config.margin_long = config.margin_short = 100;
        config.commission_value = config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        initial = live_position_size();
        strategy_entry("Entry", row_.is_long, omitted, omitted, 1);
        strategy_exit("Guard", "", row_.limit, row_.stop);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back({event.request().label, event.ordinal, event.interval_index(),
                         event.cursor.point.path_phase, event.resolved_price,
                         event.opened_units, event.closed_units});
    }

    int last_bar = -1;
    double initial = omitted;
    std::vector<Fill> fills;

private:
    const Row& row_;
};

int check(const Row& row) {
    const Bar bars[] = {{64, 65, 63, 64, 10, 900'000}, row.next};
    Host host(row);
    host.run(bars, 2, "15", "15");
    const char* side = row.is_long ? "long" : "short";
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.last_bar != 1 || host.initial != 0) {
        std::cerr << side << " recalculate=" << row.recalculate << " open=" << row.next.open
                  << " NOT COMPARED: expected status=0 error='' last bar=1 initial=0; got status="
                  << host.last_run_status() << " error='" << host.last_error()
                  << "' last bar=" << host.last_bar << " initial=" << host.initial << '\n';
        return 2;
    }
    const auto& fills = host.fills;
    const auto trades = host.closed_trade_count();
    if (fills.size() != 2 || trades != 1) {
        std::cerr << side << " recalculate=" << row.recalculate << " open=" << row.next.open
                  << " FAIL: expected 2 fills and 1 closed trade; got " << fills.size()
                  << " fills and " << trades << " closed trades, position=" << host.live_position_size()
                  << "; prices NOT COMPARED (counts differ)\n";
        return 1;
    }

    const auto& entry = fills[0];
    const auto& exit = fills[1];
    const auto trade = host.closed_trade(0);
    const bool at_open = row.exit_price == row.next.open;
    const bool matches = entry.label == "Entry" && entry.bar == 1
        && entry.phase == NativePathPhase::Open && entry.price == row.next.open
        && entry.opened == (row.is_long ? 1 : -1) && entry.closed == 0
        && exit.label == "Guard" && exit.ordinal > entry.ordinal && exit.bar == entry.bar
        && (exit.phase == NativePathPhase::Open) == at_open && exit.price == row.exit_price
        && exit.closed == 1 && exit.opened == 0 && host.live_position_size() == 0
        && trade.entry_id == entry.label && trade.exit_id == exit.label && trade.is_long == row.is_long
        && trade.entry_bar_index == entry.bar && trade.exit_bar_index == trade.entry_bar_index
        && trade.entry_price == entry.price && trade.exit_price == exit.price && trade.qty == 1;
    if (matches) return 0;
    std::cerr << side << " recalculate=" << row.recalculate << " FAIL: expected bar 1 Entry at open "
              << row.next.open << " then Guard at " << row.exit_price << " and flat; got";
    for (const auto& fill : fills)
        std::cerr << ' ' << fill.label << " bar=" << fill.bar << " phase=" << int(fill.phase)
                  << " price=" << fill.price << " opened=" << fill.opened << " closed=" << fill.closed;
    std::cerr << " trade=" << trade.entry_id << '@' << trade.entry_bar_index << ':' << trade.entry_price
              << " -> " << trade.exit_id << '@' << trade.exit_bar_index << ':' << trade.exit_price
              << " position=" << host.live_position_size() << '\n';
    return 1;
}
} // namespace

int main() {
    constexpr Bar down{64, 66, 59, 63, 10, 1'800'000};
    constexpr Bar up{64, 69, 62, 65, 10, 1'800'000};
    constexpr Bar gap{70, 72, 68, 69, 10, 1'800'000};
    const Row rows[] = {
        {true, false, down, 61, 74, 61}, // Measured on TradingView (2026-12-12): the stop exit closes the trade in the entry's own bar.
        {false, false, up, 67, 54, 67}, // Measured on TradingView (2026-12-12): the stop exit closes the trade in the entry's own bar.
        {true, true, down, 61, 74, 61}, // Measured on TradingView (2026-12-12): the stop exit closes the trade in the entry's own bar.
        {false, true, up, 67, 54, 67}, // Measured on TradingView (2026-12-12): the stop exit closes the trade in the entry's own bar.
        {false, false, gap, 67, 54, 70}, // Measured on TradingView (2026-12-12): an order born at a fill fills right after the fill that made it.
    };
    int result = 0;
    for (const auto& row : rows) result = std::max(result, check(row));
    return result;
}
