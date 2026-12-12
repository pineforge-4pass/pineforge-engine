#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Strategy = source::PineStrategyHost;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

void whole(Strategy& host, double limit) {
    host.strategy_exit("X", "H", limit, kNaN);
}

void half(Strategy& host, double limit) {
    host.strategy_exit("X", "H", limit, kNaN, kNaN, kNaN, kNaN, 50);
}

void entry(Strategy& host, bool buy, double stop) {
    host.strategy_entry("R", buy, kNaN, stop, 2);
}

void order(Strategy& host, bool buy, double stop) {
    host.strategy_order("R", buy, 2, kNaN, stop);
}

struct Close {
    const char* id;
    double units;
};

struct Row {
    const char* name;
    double held;
    void (*place_exit)(Strategy&, double);
    double limit;
    void (*place_stop)(Strategy&, bool, double);
    double stop;
    std::vector<Close> closes;
    double position;
};

const Row rows[] = {
    // Measured on TradingView (2026-12-12): equity 10000000 and tick 0.01 are synthetic.
    // Close/open 100.00; H +3, X whole at 99.90, R sell entry 2 at 100.10.
    {"tw_es_l", 3, whole, 99.90, entry, 100.10, {{"R", 3}}, -2},
    // Measured on TradingView (2026-12-12): equity 10000000 and tick 0.01 are synthetic.
    // Close/open 100.00; H -3, X whole at 100.10, R buy entry 2 at 99.90.
    {"tw_es_s", -3, whole, 100.10, entry, 99.90, {{"R", 3}}, 2},
    // Measured on TradingView (2026-12-12): equity 10000000 and tick 0.01 are synthetic.
    // Close/open 100.00; H +3, X 50% (1.5) at 99.90, R sell entry 2 at 100.10.
    {"tp_es_l", 3, half, 99.90, entry, 100.10, {{"R", 3}}, -2},
    // Measured on TradingView (2026-12-12): equity 10000000 and tick 0.01 are synthetic.
    // Close/open 100.00; H -3, X 50% (1.5) at 100.10, R buy entry 2 at 99.90.
    {"tp_es_s", -3, half, 100.10, entry, 99.90, {{"R", 3}}, 2},

    // Measured on TradingView (2026-12-12): equity 10000000 and tick 0.01 are synthetic.
    // Close/open 100.00; H +3, X whole at 99.90, R sell order 2 at 100.10.
    {"tw_os_l", 3, whole, 99.90, order, 100.10, {{"R", 2}, {"X", 1}}, 0},
    // Measured on TradingView (2026-12-12): equity 10000000 and tick 0.01 are synthetic.
    // Close/open 100.00; H -3, X whole at 100.10, R buy order 2 at 99.90.
    {"tw_os_s", -3, whole, 100.10, order, 99.90, {{"R", 2}, {"X", 1}}, 0},
    // Measured on TradingView (2026-12-12): equity 10000000 and tick 0.01 are synthetic.
    // Close/open 100.00; H +3, X 50% (1.5) at 99.90, R sell order 2 at 100.10.
    {"tp_os_l", 3, half, 99.90, order, 100.10, {{"R", 2}, {"X", 1}}, 0},
    // Measured on TradingView (2026-12-12): equity 10000000 and tick 0.01 are synthetic.
    // Close/open 100.00; H -3, X 50% (1.5) at 100.10, R buy order 2 at 99.90.
    {"tp_os_s", -3, half, 100.10, order, 99.90, {{"R", 2}, {"X", 1}}, 0},
};

struct Fill {
    std::string id;
    int bar;
    NativePathPhase phase;
    double closed;
    double opened;
};

class Host final : public Strategy {
public:
    explicit Host(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        config.close_entries_rule_any = false;
        config.pyramiding = 3;
        config.initial_capital = 10000000;
        config.commission_value = 0;
        config.slippage = 0;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("H", row_.held > 0, kNaN, kNaN, std::abs(row_.held));
        if (last_bar != 2) return;
        held = live_position_size();
        row_.place_exit(*this, row_.limit);
        row_.place_stop(*this, row_.held < 0, row_.stop);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.request().label, fill.interval_index(), fill.cursor.point.path_phase,
                         fill.closed_units, fill.opened_units});
    }

    int last_bar = -1;
    double held = kNaN;
    std::vector<Fill> fills;

private:
    const Row& row_;
};

void print_fills(const Host& host) {
    std::cerr << " fills=" << host.fills.size();
    for (const auto& fill : host.fills)
        std::cerr << ' ' << fill.id << " bar=" << fill.bar << " phase=" << int(fill.phase)
                  << " closed=" << fill.closed << " opened=" << fill.opened;
    std::cerr << '\n';
}

int check(const Row& row) {
    // Both levels are already through at the next open, with no gap from the close.
    const Bar bars[] = {{100, 101, 99, 100, 10, 60000},
                        {100, 101, 99, 100, 10, 120000},
                        {100, 101, 99, 100, 10, 180000},
                        {100, 101, 99, 100, 10, 240000}};
    Host host(row);
    host.run(bars, 4, "1", "1");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.last_bar != 3
        || host.held != row.held || host.fills.empty() || host.fills.front().id != "H"
        || host.fills.front().bar != 1 || host.fills.front().phase != NativePathPhase::Open
        || host.fills.front().opened != row.held) {
        std::cerr << "NOT COMPARED " << row.name << ": expected status=0 error='' last bar=3"
                  << " H at bar 1 open, held=" << row.held << "; actual status="
                  << host.last_run_status() << " error='" << host.last_error() << "' last bar="
                  << host.last_bar << " held=" << host.held;
        print_fills(host);
        return 2;
    }

    // One applied fill per expected close after H. This also excludes any X
    // fill after a reversal, even one that would produce no closed trade.
    bool matches = host.closed_trade_count() == row.closes.size()
        && host.fills.size() == 1 + row.closes.size()
        && host.live_position_size() == row.position && host.fills[1].opened == row.position;
    for (std::size_t i = 0; matches && i < row.closes.size(); ++i) {
        const auto& expected = row.closes[i];
        const auto& fill = host.fills[i + 1];
        const auto trade = host.closed_trade(i);
        matches = fill.bar == 3 && fill.phase == NativePathPhase::Open
            && fill.id == expected.id && fill.closed == expected.units
            && trade.entry_id == "H" && trade.is_long == (row.held > 0)
            && trade.exit_id == expected.id && trade.qty == expected.units;
    }
    if (matches) {
        std::cout << "PASS " << row.name << '\n';
        return 0;
    }
    std::cerr << "FAIL " << row.name << ": expected bar 3 open, long=" << (row.held > 0);
    for (const auto& close : row.closes) std::cerr << " H->" << close.id << ':' << close.units;
    std::cerr << " position=" << row.position << "; actual";
    for (std::size_t i = 0; i < host.closed_trade_count(); ++i) {
        const auto trade = host.closed_trade(i);
        std::cerr << " long=" << trade.is_long << ' ' << trade.entry_id << "->"
                  << trade.exit_id << ':' << trade.qty;
    }
    std::cerr << " position=" << host.live_position_size();
    print_fills(host);
    return 1;
}
} // namespace

int main() {
    int result = 0;
    for (const auto& row : rows) result = std::max(result, check(row));
    return result;
}
