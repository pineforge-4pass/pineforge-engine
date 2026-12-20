#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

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
            before_ = signed_position_size();
            while (open_ <= lots && !std::isnan(open_trade_size(open_))) ++open_;
            closed_ = trade_count();
            if (action_ == Action::Match)
                strategy_order("match", !buy_, std::abs(before_));
            else if (action_ == Action::Turn || action_ == Action::SmallEntry)
                strategy_entry("turn", !buy_, market, market, 0.5);
            else
                strategy_order("reduce", !buy_, action_ == Action::SmallOrder ? 0.5 : 2.5);
        }
        if (bar == 4) {
            after_ = signed_position_size();
            if (action_ == Action::Turn) strategy_entry("back", buy_, market, market, 1);
        }
        if (bar == 5) {
            back_ = signed_position_size();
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
        // Derived from the rule, not measured.
        // expectation corrected: sum of tenths -> 100 * step, because the
        // seed's last step and the 99 additions count before conversion.
        const double expected = sign * (many_ ? lots * step_ : 3);
        const int count = many_ ? lots : 1;
        const bool turn = action_ == Action::Turn;
        const int rows = many_ ? 1 + lots + (turn ? 2 : 0) : int(action_ != Action::SmallOrder);
        if (last_run_status() || !last_error().empty() || script_bars_processed() != 7
            || before_ != expected || open_ != count || closed_ != int(many_) || trade_count() != rows) {
            std::fprintf(stderr, "%s %s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/7 "
                         "held %.17g/%.17g lots %d/%d closed %d/%d final trades %d/%d\n",
                         side, name, last_run_status(), last_error().c_str(),
                         static_cast<long long>(script_bars_processed()), before_, expected,
                         open_, count, closed_, int(many_), trade_count(), rows);
            return false;
        }
        const auto trade = [&](int i, const std::string& entry, const char* exit,
                               int bar, double units) {
            const auto t = get_trade(i);
            const double size = t.is_long ? t.qty : -t.qty;
            if (t.entry_id == entry && t.exit_id == exit && t.exit_bar_index == bar
                && size == units && t.entry_price == 100 && t.exit_price == 100) return true;
            std::fprintf(stderr, "%s %s FAIL: trade %d entry %s/%s exit %s/%s bar %d/%d "
                         "units %.17g/%.17g prices %.17g/100 %.17g/100\n", side, name, i,
                         t.entry_id.c_str(), entry.c_str(), t.exit_id.c_str(), exit,
                         t.exit_bar_index, bar, size, units, t.entry_price, t.exit_price);
            return false;
        };
        if (many_) {
            // strategy.close("seed") closed half the seed.
            if (!trade(0, "seed", "Close entry(s) order seed", 3, sign * step_)) return false;
            for (int i = 0; i < lots; ++i) {
                const auto id = i == 0 ? "seed" : std::to_string(i);
                if (!trade(i + 1, id, turn ? "turn" : "match", 4, sign * step_)) return false;
            }
            // Rule 5 of docs/order-machine.md: a closed trade shows the name of its close.
            if (turn && (!trade(lots + 1, "turn", "back", 5, -sign * 0.5)
                         || !trade(lots + 2, "back", "Close entry(s) order back", 6, sign))) return false;
        } else if (rows && !trade(0, "seed", action_ == Action::SmallEntry ? "turn" : "reduce",
                                  4, sign * (3 - left))) {
            return false;
        }
        const double after = sign * left;
        const double back = turn ? sign : after;
        const double final = turn ? 0 : after;
        if (after_ == after && back_ == back && live_position_size() == final) return true;
        std::fprintf(stderr, "%s %s FAIL: after %.17g/%.17g back %.17g/%.17g final %.17g/%.17g\n",
                     side, name, after_, after, back_, back, live_position_size(), final);
        return false;
    }

private:
    Action action_;
    bool buy_, many_;
    double step_;
    int open_ = 0, closed_ = 0;
    double before_ = market, after_ = market, back_ = market;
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
