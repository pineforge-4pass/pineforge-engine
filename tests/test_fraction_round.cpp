#include <pineforge/bar.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
constexpr double step = 0.0001;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr const char* ids[] = {"B", "A", "C"};
using Sizes = std::array<double, 3>;

class RepeatedClose final : public source::PineStrategyHost {
public:
    explicit RepeatedClose(Sizes lots) : lots_(lots) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.pyramiding = 3;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "XEX:ABC1!");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar < 3) {
            strategy_entry(ids[bar], true, omitted, omitted, lots_[bar]);
        } else if (bar == 4) {
            // One site owns one order. Changing its size puts it behind
            // close_all, which will take all three lots at the next open.
            const auto close = [&](const char* id, const char* comment) {
                strategy_close(id, comment, omitted, omitted, false, 1);
            };
            close("B", "first");
            close("C", "larger");
            strategy_close_all();
            close("B", "last");
        } else if (bar == 5) {
            strategy_close_all();
        }
    }

private:
    Sizes lots_;
};

bool play(const char* name, Sizes lots) {
    RepeatedClose host(lots);
    Bar bars[7];
    for (int i = 0; i < 7; ++i)
        bars[i] = {100, 100, 100, 100, 1000, 60'000LL * (i + 1)};
    host.run(bars, 7, "1", "1");
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.script_bars_processed() != 7) {
        std::cerr << "NOT COMPARED " << name << ": expected status 0 and 7 bars, got "
                  << host.last_run_status() << " and " << host.script_bars_processed()
                  << " bars: " << host.last_error() << '\n';
        return false;
    }
    if (host.trade_count() != 4) {
        std::cerr << "FAIL " << name << ": expected three longs and one short, got "
                  << host.trade_count() << " trades\n";
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        const auto trade = host.get_trade(i);
        const bool seed = i < 3;
        const double expected = seed ? lots[i] : lots[0];
        if (trade.is_long != seed || trade.exit_id != "__close__"
            || (seed ? trade.entry_id != ids[i] : trade.entry_comment != "last")
            || !order_action::on_quantity_grid(trade.qty, step)
            || order_action::held_step_count(trade.qty, step)
                != order_action::held_step_count(expected, step)) {
            std::cerr << "FAIL " << name << ": expected " << (seed ? ids[i] : "last")
                      << " closed by close_all for " << expected << ", got "
                      << trade.entry_id << ' ' << trade.entry_comment << " closed by "
                      << trade.exit_id << " for " << trade.qty << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    const bool whole = play("whole", {1, 8, 5});
    // Derived, not measured: the recorded program with fractional sizes (order machine 3.3).
    // There is no explicit call quantity to shift off the grid in this program.
    const Sizes fractional{110.8813, 887.0504, 554.4065};
    const bool on_grid = play("step", fractional);
    const bool off_grid = play("off", fractional);
    return whole && on_grid && off_grid ? 0 : 1;
}
