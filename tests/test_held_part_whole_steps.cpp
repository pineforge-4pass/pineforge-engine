// Derived from the rule, not measured: the cut leaves one step on first.
// The other lots hold 10,000 + 16 * 10 steps.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double step = .0001;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr int lots = 18;
enum class Close { Named, Ledger, All };

class Book final : public source::PineStrategyHost {
public:
    explicit Book(Close close) : close_(close) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = lots;
        config.process_orders_on_close = close == Close::Ledger;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        // The ledger counts in machine units without a declared lot size.
        if (close != Close::Ledger) set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("first", true, market, market, 1.0001);
        if (bar == 1) strategy_entry("other", true, market, market, 1);
        if (bar >= 2 && bar < lots) strategy_entry("add", true, market, market, .001);
        if (bar == lots) strategy_order("cut", false, 1);
        if (bar == lots + 1) {
            before_ = signed_position_size();
            first_ = open_trade_size(0);
            open_ = static_cast<int>(physical_position().lot_count);
            if (close_ == Close::All) {
                strategy_close_all();
                return;
            }
            // Both the first id and the projected book allow one step.
            // The reduction fills first, leaving that step on the last add.
            strategy_order("reduce", false, 1.016);
            const double wish = close_ == Close::Named ? 2 * step : market;
            strategy_close("first", "", wish, market, false, 1);
        }
    }

    bool check(const char* name, int steps) {
        constexpr int count = lots + 3;
        Bar bars[count];
        for (int i = 0; i < count; ++i)
            bars[i] = {10, 10, 10, 10, 1, (i + 1) * 60'000LL};
        run(bars, count, "1", "1");
        const bool all = close_ == Close::All;
        const auto units = [](int parts) {
            return parts * 10'000 * order_action::quantity_unit;
        };
        const int rows = 1 + lots + (all ? 0 : 1);
        if (last_run_status() || !last_error().empty() || script_bars_processed() != count
            || open_ != lots || first_ != units(1) || before_ != units(10161) || trade_count() != rows) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/%d "
                         "lots %d/%d first %.17g/%.17g held %.17g/%.17g trades %d/%d\n",
                         name, last_run_status(), last_error().c_str(),
                         static_cast<long long>(script_bars_processed()), count, open_, lots,
                         first_, units(1), before_, units(10161), trade_count(), rows);
            return false;
        }
        const int delay = close_ == Close::Ledger ? 0 : 1;
        const int last = lots + 1 + delay;
        // strategy.close_all or strategy.close("first") took the remaining steps.
        const char* label = all ? "Close position order" : "Close entry(s) order first";
        int closed = 0;
        const auto row = [&](int i, const char* entry, int from, const char* exit, int to, int taken) {
            const auto t = get_trade(i);
            if (t.is_long && t.entry_id == entry && t.entry_bar_index == from
                && t.exit_id == exit && t.exit_bar_index == to && t.qty == units(taken)
                && t.entry_price == 10 && t.exit_price == 10) {
                // Count the verified steps of the close, excluding cut and reduce.
                if (t.exit_id == label) closed += taken;
                return true;
            }
            std::fprintf(stderr, "%s FAIL: trade %d long %d/1 entry %s/%s bar %d/%d "
                         "exit %s/%s bar %d/%d units %.17g/%.17g prices %.17g/10 %.17g/10\n",
                         name, i, int(t.is_long), t.entry_id.c_str(), entry, t.entry_bar_index,
                         from, t.exit_id.c_str(), exit, t.exit_bar_index, to, t.qty, units(taken),
                         t.entry_price, t.exit_price);
            return false;
        };
        if (!row(0, "first", delay, "cut", lots + delay, 10000)) return false;
        for (int i = 0; i < lots; ++i) {
            const char* id = i == 0 ? "first" : i == 1 ? "other" : "add";
            const int held = i == 0 ? 1 : i == 1 ? 10000 : 10;
            const int taken = !all && i == lots - 1 ? held - 1 : held;
            if (!row(i + 1, id, i + delay, all ? label : "reduce", last, taken))
                return false;
        }
        if (!all && !row(lots + 1, "add", lots - 1 + delay, label, last, 1)) return false;
        const int left = static_cast<int>(physical_position().lot_count);
        if (closed != steps || live_position_size() != 0 || left != 0) {
            std::fprintf(stderr, "%s FAIL: close steps %d/%d held %.17g/0 open lots %d/0\n",
                         name, closed, steps, live_position_size(), left);
            return false;
        }
        return true;
    }

private:
    Close close_;
    int open_ = 0;
    double before_ = market, first_ = market;
};
} // namespace

int main() {
    bool ok = Book(Close::Named).check("close the cut id's last step", 1);
    ok &= Book(Close::Ledger).check("close the cut id's ledger at the close", 1);
    ok &= Book(Close::All).check("close all lots left by the cut", 10161);
    return ok ? 0 : 1;
}
