// A margin call buys back part of a short. The script buys back the rest
// at the close of the same bar, with no commission or slippage.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

constexpr double kCapital = 1000.0;
constexpr int kCloseBar = 2;
constexpr char kCloseComment[] = "Close short";

int passed = 0;
int failed = 0;

#define CHECK(x) do { \
    if (x) { ++passed; } \
    else { ++failed; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } \
} while (0)

Bar bar(int index, double o, double h, double l, double c) {
    return {o, h, l, c, 1.0, (index + 1) * std::int64_t{86'400'000}};
}

class ShortAtFullEquity final : public source::PineStrategyHost {
public:
    ShortAtFullEquity() {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_short = 100.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false);
        if (pine_bar_index() == kCloseBar) strategy_close("S", kCloseComment);
    }
};

void check_script_close() {
    const std::vector<Bar> bars{
        bar(0, 50, 50, 50, 50),
        bar(1, 50, 50, 50, 50),
        bar(2, 49, 54, 48, 51),
        bar(3, 47, 47, 47, 47),
    };
    ShortAtFullEquity book;
    book.run(bars.data(), static_cast<int>(bars.size()));
    const int count = book.trade_count();
    CHECK(book.last_error().empty());
    CHECK(count == 2);
    if (failed != 0) {
        std::printf("NOT COMPARED: expected 2 trades and no error; got %d trades, error '%s'\n",
                    count, book.last_error().c_str());
        return;
    }

    const Trade call = book.get_trade(0);
    const Trade rest = book.get_trade(1);
    const double entered = kCapital / bars.front().close;
    CHECK(!call.is_long && call.exit_comment == "Margin call");
    CHECK(!rest.is_long && rest.exit_comment == kCloseComment);
    CHECK(call.exit_bar_index == kCloseBar && rest.exit_bar_index == kCloseBar);
    CHECK(call.qty > 0 && rest.qty > 0 && call.qty + rest.qty == entered);
    if (failed != 0) {
        std::printf("NOT COMPARED: expected %.0f short units split between Margin call and %s "
                    "on bar %d; got %s %.0f '%s' on %d and %s %.0f '%s' on %d\n",
                    entered, kCloseComment, kCloseBar,
                    call.is_long ? "long" : "short", call.qty, call.exit_comment.c_str(),
                    call.exit_bar_index, rest.is_long ? "long" : "short", rest.qty,
                    rest.exit_comment.c_str(), rest.exit_bar_index);
        return;
    }
    std::printf("Script close: %.17g, expected %.17g\n", rest.exit_price, bars[kCloseBar].close);
    CHECK(rest.exit_price == bars[kCloseBar].close);
}

class ShortForMarginPrice final : public source::PineStrategyHost {
public:
    ShortForMarginPrice(double capital, int slippage, double tick) {
        attach_pine_execution_adapter();
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_short = 100.0;
        config.commission_value = 0.0;
        config.slippage = slippage;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false);
        if (pine_bar_index() == 1) {
            held = signed_position_size();
            level = native_liquidation_price().value_or(0.0);
        }
    }

    double held = 0.0;
    double level = 0.0;
};

struct MarginPrices {
    double tick = 1.0;
    double entry = 50.0;
    double high = 55.0;
    double low = 47.0;
    double close = 49.0;
};

void check_first_margin_call(const char* name, double capital, double open, int slippage,
                             double expected_level, double expected_price,
                             const MarginPrices& prices = {}) {
    const std::vector<Bar> bars{
        bar(0, prices.entry, prices.entry, prices.entry, prices.entry),
        bar(1, prices.entry, prices.entry, prices.entry, prices.entry),
        bar(2, open, prices.high, prices.low, prices.close),
        bar(3, prices.low, prices.low, prices.low, prices.low),
    };
    ShortForMarginPrice book(capital, slippage, prices.tick);
    book.run(bars.data(), static_cast<int>(bars.size()));
    if (!book.last_error().empty() || book.held != -20 || book.level != expected_level
        || book.trade_count() < 1) {
        ++failed;
        std::printf("%s NOT COMPARED: expected -20 units, level %.17g, at least one trade "
                    "and no error; got %.17g units, level %.17g, %d trades, error '%s'\n",
                    name, expected_level, book.held, book.level, book.trade_count(),
                    book.last_error().c_str());
        return;
    }
    const Trade first = book.get_trade(0);
    if (first.is_long || first.exit_bar_index != 2 || first.exit_comment != "Margin call"
        || !(first.qty > 0.0 && first.qty < -book.held)) {
        ++failed;
        std::printf("%s NOT COMPARED: expected a partial short Margin call on bar 2; "
                    "got %s %.17g '%s' on bar %d\n", name, first.is_long ? "long" : "short",
                    first.qty, first.exit_comment.c_str(), first.exit_bar_index);
        return;
    }
    std::printf("%s: first margin call at %.17g, expected %.17g\n",
                name, first.exit_price, expected_price);
    CHECK(first.exit_price == expected_price);
}
} // namespace

int main() {
    check_script_close();
    // Whole units leave some equity unused. The resulting margin level need
    // not be a whole tick, even when all 20 units sold at the same price.
    check_first_margin_call("open below level", 1025, 48, 0, 50.625, 55);
    check_first_margin_call("open above level", 1025, 53, 0, 50.625, 53);

    constexpr MarginPrices fine{1.0 / 4096, 0.5, 0.53125, 0.46875, 0.5};
    constexpr double above = 2049 * fine.tick;
    constexpr double below = 2051 * fine.tick;
    // For 20 units the ten-digit margin requirement is lower than the exact
    // requirement at the first open and higher at the second. Set capital
    // from the desired level: capital = units * (2 * level - entry).
    constexpr double above_bar_level = above - 0x1p-35;
    constexpr double below_bar_level = below + 0x1p-35;
    // TradingView decides a partial short margin call at the open on the
    // margin requirement rounded to ten significant digits. Measured on
    // TradingView with owned scripts (2026-12-04) for one bar pair and one
    // forex symbol, with process_orders_on_close on, margin 100, no
    // pyramiding and no commission.
    check_first_margin_call("open just above level", 20 * (2 * above_bar_level - fine.entry),
                            above, 0, above_bar_level, fine.high, fine);
    check_first_margin_call("high with one tick of slippage", 1025, 48, 1, 50.125, 56);
    check_first_margin_call("open just below level", 20 * (2 * below_bar_level - fine.entry),
                            below, 0, below_bar_level, below, fine);
    std::printf("test_margin_call_short_script_close: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
