#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;

// A power of two makes the round trip from money to units and back exact.
constexpr double price = 64;

class Book final : public source::PineStrategyHost {
public:
    Book(double capital, std::string_view signals) : signals_(signals) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(1);
    }

    Book(double capital, std::string_view signals, double qty_step) : Book(capital, signals) {
        set_syminfo_metadata("qty_step", qty_step);
    }

    void on_source_bar(const Bar&) override {
        const auto i = static_cast<std::size_t>(pine_bar_index());
        if (i < signals_.size()) {
            const bool buy = signals_[i] == 'L';
            strategy_entry(buy ? "L" : "S", buy);
        }
    }

    bool check(const char* row, double units) {
        const int count = static_cast<int>(signals_.size());
        std::vector<Bar> bars;
        for (int i = 0; i <= count; ++i)
            bars.push_back({price, price, price, price, 1, (i + 1) * std::int64_t{900'000}});
        run(bars.data(), count + 1, "15", "15", false);
        if (last_run_status() != 0 || !last_error().empty() || script_bars_processed() != count + 1) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/%d\n",
                         row, last_run_status(), last_error().c_str(),
                         static_cast<long long>(script_bars_processed()), count + 1);
            return false;
        }
        if (report_trade_count() != count || trade_count() != count - 1) {
            std::fprintf(stderr, "%s FAIL: expected %d trades (%d closed), got %d (%d closed); "
                         "trade details NOT COMPARED\n", row, count, count - 1,
                         report_trade_count(), trade_count());
            return false;
        }
        for (int i = 0; i < count; ++i) {
            const Trade trade = get_report_trade(i);
            const bool buy = signals_[i] == 'L';
            if (trade.is_long != buy || trade.qty != units || trade.entry_bar_index != i + 1
                || trade.open_at_end != (i == count - 1)) {
                std::fprintf(stderr, "%s FAIL: trade %d expected %c %.17g on bar %d open=%d, "
                             "got %c %.17g on bar %d open=%d\n", row, i, signals_[i], units,
                             i + 1, int(i == count - 1), trade.is_long ? 'L' : 'S',
                             trade.qty, trade.entry_bar_index, int(trade.open_at_end));
                return false;
            }
        }
        return true;
    }

private:
    std::string_view signals_;
};

bool check_lot(const char* row, double capital, double units) {
    Book book(capital, "L");
    book.set_syminfo_metadata("qty_step", 0.001);
    return book.check(row, units);
}
} // namespace

int main() {
    constexpr double a = 100000.000061, b = 120016.000072, c = 160008.000089;

    // R1. With a declared step of 0.0001, both sides open as many
    // whole steps as the equity buys at 64.
    // derived from recorded rules 18c
    bool ok = Book(a, "L", 0.0001).check("R1 buy A", 1562.5);
    // derived from recorded rules 18c
    ok &= Book(b, "L", 0.0001).check("R1 buy B", 1875.25);
    // derived from recorded rules 18c
    ok &= Book(c, "L", 0.0001).check("R1 buy C", 2500.125);
    // derived from recorded rules 18c
    ok &= Book(a, "S", 0.0001).check("R1 sell A", 1562.5);

    // R2. Derived, not measured. Flat prices keep equity constant. Every
    // turn must open the full opposite side, including the last signal.
    // derived from recorded rules 18c
    ok &= Book(a, "LSLSL", 0.0001).check("R2 turns", 1562.5);

    // R3. The unrounded equity with a declared lot step stands on a
    // TradingView recording. Each size floors to the lot below it.
    ok &= check_lot("R3 buy A", a, 1562.5);
    ok &= check_lot("R3 buy B", b, 1875.25);
    ok &= check_lot("R3 buy C", c, 2500.125);

    // R4. Without a lot step, equity already at ten digits still fits.
    ok &= Book(100000, "L").check("R4 equal", 100000 / price);
    return ok ? 0 : 1;
}
