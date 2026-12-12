#include <pineforge/bar.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <variant>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr int lots = 100;
enum class Action { Turn, Match, SmallEntry, SmallOrder, PartialOrder };

class Book final : public source::PineStrategyHost {
public:
    Book(Action action, bool buy)
        : action_(action), buy_(buy), many_(action == Action::Turn || action == Action::Match),
          step_(many_ ? 0.1 : 1.0) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = lots;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", step_);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("seed", buy_, market, market, many_ ? 2 * step_ : 3);
        if (many_ && bar == 1) {
            for (int i = 1; i < lots; ++i)
                strategy_entry(std::to_string(i), buy_, market, market, step_);
        }
        if (many_ && bar == 2) strategy_close("seed", "", market, 50, false, 1);
        if (bar == 3) {
            before_ = physical_position();
            closed_ = trade_count();
            if (action_ == Action::Match)
                strategy_order("match", !buy_, std::abs(before_.signed_units));
            else if (action_ == Action::Turn || action_ == Action::SmallEntry)
                strategy_entry("turn", !buy_, market, market, 0.5);
            else
                strategy_order("reduce", !buy_, action_ == Action::SmallOrder ? 0.5 : 2.5);
        }
        if (bar == 4) {
            after_ = live_position_size();
            if (action_ == Action::Turn) strategy_entry("back", buy_, market, market, 1);
        }
        if (bar == 5) {
            back_ = live_position_size();
            if (action_ == Action::Turn) strategy_close("back");
        }
    }

    bool check(const char* name, double left) {
        Bar bars[7]{};
        for (int i = 0; i < 7; ++i)
            bars[i] = Bar{100, 100, 100, 100, 1, (i + 1) * 60'000LL};
        run(bars, 7, "1", "1");
        const char* side = buy_ ? "long" : "short";
        const double sign = buy_ ? 1 : -1;
        const auto events = native_events(0);
        if (last_run_status() || !last_error().empty() || script_bars_processed() != 7
            || events.empty()) {
            std::fprintf(stderr, "%s %s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/7 "
                         "events %zu/>0\n", side, name, last_run_status(), last_error().c_str(),
                         static_cast<long long>(script_bars_processed()), events.size());
            return false;
        }
        double sum = 0;
        for (int i = 0; i < lots; ++i) sum += step_;
        const double expected = sign * (many_ ? sum : 3);
        const std::size_t count = many_ ? lots : 1;
        const bool on_grid = order_action::on_quantity_grid(before_.signed_units, step_);
        const bool raw_turn_on_grid = order_action::on_quantity_grid(
            std::abs(before_.signed_units) + 0.5, step_);
        if (before_.signed_units != expected || before_.lot_count != count || closed_ != int(many_)
            || on_grid != !many_ || (action_ == Action::Turn && raw_turn_on_grid)) {
            std::fprintf(stderr, "%s %s NOT COMPARED: held %.17g/%.17g lots %zu/%zu closed %d/%d "
                         "on grid %d/%d raw turn on grid %d/0\n", side, name,
                         before_.signed_units, expected, before_.lot_count, count, closed_,
                         int(many_), int(on_grid), int(!many_), int(raw_turn_on_grid));
            return false;
        }
        int off_grid = 0;
        for (const auto& row : events) {
            if (!row.command) continue;
            const auto* rejected = std::get_if<no::RejectedEvent>(&*row.command);
            if (rejected && rejected->reason == no::RequestRejectReason::OffGrid) ++off_grid;
        }
        const double after = sign * left;
        const double back = action_ == Action::Turn ? sign : after;
        const double final = action_ == Action::Turn ? 0 : after;
        if (after_ == after && back_ == back && live_position_size() == final && !off_grid)
            return true;
        std::fprintf(stderr, "%s %s FAIL: after %.17g/%.17g back %.17g/%.17g final %.17g/%.17g "
                     "OffGrid %d/0\n", side, name, after_, after, back_, back,
                     live_position_size(), final, off_grid);
        return false;
    }

private:
    Action action_;
    bool buy_, many_;
    double step_;
    NativePhysicalPosition before_{};
    int closed_ = 0;
    double after_ = market, back_ = market;
};
} // namespace

int main() {
    bool ok = true;
    for (bool buy : {false, true}) {
        // Derived, not measured: after half the seed leaves, the remaining
        // hundred tenths close as whole steps. Each turn opens only its own
        // size; an order matching the held total leaves nothing open.
        ok &= Book(Action::Turn, buy).check("turn, turn back, close", -0.5);
        ok &= Book(Action::Match, buy).check("match held total", 0);
        // TradingView recorded: an entry below one step still closes the
        // opposite book. An order takes only its own size rounded down.
        ok &= Book(Action::SmallEntry, buy).check("entry below one step", 0);
        ok &= Book(Action::SmallOrder, buy).check("order below one step", 3);
        ok &= Book(Action::PartialOrder, buy).check("order for two and a half", 1);
    }
    return ok ? 0 : 1;
}
