#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>

namespace {
using namespace pineforge;
constexpr std::int64_t step = 900'000;
constexpr double tick = 0.25;
constexpr double opening_tick = 100.25;

class Script final : public source::PineStrategyHost {
public:
    explicit Script(bool buy) : buy_(buy) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_intraday_filled_orders(3);
        switch (pine_bar_index()) {
        case 0: strategy_entry("first", buy_); break;
        case 2: strategy_close("first"); break;
        case 4: strategy_entry("last", buy_); break;
        }
    }

private:
    bool buy_;
};

bool run(bool buy, double raw_open) {
    std::array<Bar, 8> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto time = step * (1 + static_cast<std::int64_t>(i));
        bars[i] = Bar{100.0, 101.0, 99.0, 100.0, 1.0, time};
    }
    bars[5].open = raw_open;
    Script script(buy);
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    if (!script.last_error().empty() || script.closed_trade_count() != 2) {
        std::fprintf(stderr, "Open %g: expected two trades, got %zu; %s\n", raw_open,
                     script.closed_trade_count(), script.last_error().c_str());
        return false;
    }
    const auto trade = script.get_trade(1);
    const bool ok = trade.entry_id == "last" && trade.is_long == buy
        && trade.entry_time == bars[5].timestamp && trade.exit_time == trade.entry_time
        && trade.entry_price == opening_tick && trade.exit_price == trade.entry_price
        && trade.exit_comment == "Close Position (Max number of filled orders in one day)";
    if (!ok) {
        std::fprintf(stderr, "Open %g (%s): got %g to %g; expected %g both ways\n",
                     raw_open, buy ? "buy" : "sell", trade.entry_price, trade.exit_price,
                     opening_tick);
    }
    return ok;
}
} // namespace

int main() {
    // Not measured on TradingView: the cap close uses the booked entry tick
    // for either side when the raw opening quote is off the tick grid.
    bool ok = run(true, 100.20);
    ok &= run(false, 100.30);
    // A buy that hits the cap at the open closes there:
    // measured on TradingView with owned scripts (2026-12-05).
    ok &= run(true, opening_tick);
    // Not measured on TradingView: the on-tick sell mirrors the buy.
    ok &= run(false, opening_tick);
    return ok ? 0 : 1;
}
