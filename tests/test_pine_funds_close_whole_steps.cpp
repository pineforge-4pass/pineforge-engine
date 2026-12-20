// Derived from the rule, not measured: an entry drops the unaffordable
// opening and closes the steps held. A plain order has only its own size;
// if the resulting position costs too much, none of the order trades.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

constexpr double step = 0.1;
constexpr int lots = 100;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
enum class Turn { Entry, Order };

class Book final : public source::PineStrategyHost {
public:
    Book(bool start_long, Turn turn) : start_long_(start_long), turn_(turn) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 200;
        config.margin_long = config.margin_short = 100;
        config.pyramiding = lots;
        config.commission_value = 0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 1) strategy_entry("first", start_long_, market, market, 2 * step);
        if (bar == 2) strategy_close("first", "half", market, 50);
        if (bar == 3) {
            // The half left on the first lot and each addition hold one step.
            for (int i = 1; i < lots; ++i)
                strategy_entry(std::to_string(i), start_long_, market, market, step);
        }
        if (bar != 4) return;
        held = signed_position_size();
        closed = trade_count();
        // Even after subtracting the held units, the order would open
        // far more than the account can buy at the constant mark.
        if (turn_ == Turn::Entry) strategy_entry("turn", !start_long_, market, market, 100);
        else strategy_order("turn", !start_long_, 100);
    }

    bool check_lots(const char* name) const {
        const bool entry = turn_ == Turn::Entry;
        const double units = start_long_ ? step : -step;
        for (int i = 0; i < lots; ++i) {
            const auto id = i == 0 ? "first" : std::to_string(i);
            const int bar = i == 0 ? 2 : 4;
            if (entry) {
                const auto t = get_trade(i + 1);
                if (t.entry_id == id && t.entry_bar_index == bar && t.is_long == start_long_
                    && t.qty == step && t.exit_id == "turn" && t.exit_bar_index == 5
                    && t.entry_price == 10 && t.exit_price == 10) continue;
                std::fprintf(stderr, "%s FAIL: trade %d entry %s/%s bar %d/%d units %.17g/%.17g "
                             "exit %s/turn bar %d/5 prices %.17g/10 %.17g/10\n", name, i + 1,
                             t.entry_id.c_str(), id.c_str(), t.entry_bar_index, bar,
                             t.is_long ? t.qty : -t.qty, units, t.exit_id.c_str(),
                             t.exit_bar_index, t.entry_price, t.exit_price);
            } else {
                if (open_trade_entry_id(i) == id && open_trade_entry_bar_index(i) == bar
                    && open_trade_size(i) == units && open_trade_entry_price(i) == 10) continue;
                std::fprintf(stderr, "%s FAIL: open %d entry %s/%s bar %d/%d units %.17g/%.17g "
                             "price %.17g/10\n", name, i, open_trade_entry_id(i).c_str(),
                             id.c_str(), open_trade_entry_bar_index(i), bar, open_trade_size(i),
                             units, open_trade_entry_price(i));
            }
            return false;
        }
        const int open = entry ? 0 : lots;
        if (std::isnan(open_trade_size(open))) return true;
        std::fprintf(stderr, "%s FAIL: extra open lot %d units %.17g/na\n",
                     name, open, open_trade_size(open));
        return false;
    }

    double held = market;
    int closed = 0;

private:
    bool start_long_;
    Turn turn_;
};

bool check(const char* name, bool start_long, Turn turn) {
    constexpr int count = 6;
    Bar bars[count];
    for (int i = 0; i < count; ++i)
        bars[i] = {10, 10, 10, 10, 1, (i + 1) * 60'000};
    Book book(start_long, turn);
    book.run(bars, count, "1", "1");

    const double expected = (start_long ? lots : -lots) * step;
    const int rows = turn == Turn::Entry ? 1 + lots : 1;
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != count || book.closed != 1
        || book.held != expected || book.trade_count() != rows) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/%d "
                     "closed %d/1 held %.17g/%.17g final trades %d/%d\n",
                     name, book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), count,
                     book.closed, book.held, expected, book.trade_count(), rows);
        return false;
    }

    const auto half = book.get_trade(0);
    if (half.entry_id != "first" || half.exit_id != "Close entry(s) order first" || half.qty != step
        || half.is_long != start_long || half.entry_bar_index != 2 || half.exit_bar_index != 3
        || half.entry_price != 10 || half.exit_price != 10) {
        std::fprintf(stderr, "%s NOT COMPARED: entry %s/first exit %s/Close entry(s) order first "
                     "units %.17g/%.17g bars %d/2 %d/3 prices %.17g/10 %.17g/10\n", name,
                     half.entry_id.c_str(), half.exit_id.c_str(), half.is_long ? half.qty : -half.qty,
                     start_long ? step : -step, half.entry_bar_index, half.exit_bar_index,
                     half.entry_price, half.exit_price);
        return false;
    }
    // The entry's own 100 units cost 1000. The order's net 90 cost 900.
    // expectation corrected: 0 -> the held position for a plain order,
    // because only the entry has a separate closing part.
    const double left = turn == Turn::Entry ? 0 : expected;
    if (book.live_position_size() != left) {
        std::fprintf(stderr, "%s FAIL: position %.17g/%.17g\n", name, book.live_position_size(), left);
        return false;
    }
    return book.check_lots(name);
}
} // namespace

int main() {
    bool ok = check("long to sell entry", true, Turn::Entry);
    ok &= check("short to buy entry", false, Turn::Entry);
    ok &= check("long to sell order", true, Turn::Order);
    ok &= check("short to buy order", false, Turn::Order);
    return ok ? 0 : 1;
}
