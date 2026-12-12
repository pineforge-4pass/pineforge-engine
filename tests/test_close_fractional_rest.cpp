// An order for 332.83 units against a position of 332.64 closes it and opens
// 0.19 on the other side. The plain difference of the two numbers is
// 0.18999999999999773, which is no whole number of quantity steps. Whatever
// closes that lot next must still close all of it: strategy.close_all,
// strategy.close of its entry, or an exit. Programs recorded on TradingView in
// December 2026 end flat after close_all in this position. The sizes are
// theirs; the close by id and the exit are derived from the same rule.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double price = 1000;
constexpr double first_units = 332.64, crossing_units = 332.83, rest_units = 0.19;
constexpr int bars = 5;
enum class Closer { CloseAll, CloseById, Exit };

class Rest final : public source::PineStrategyHost {
public:
    Rest(Closer closer, bool rest_is_long, bool at_close) : closer_(closer), rest_is_long_(rest_is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.process_orders_on_close = at_close;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.01);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_order("A", !rest_is_long_, first_units);
            break;
        case 1:
            strategy_order("B", rest_is_long_, crossing_units);
            break;
        case 2: {
            const auto lots = native_open_lots(price);
            rest_is_open = lots.size() == 1 && lots[0].entry_label == "B"
                && std::abs(lots[0].signed_units - (rest_is_long_ ? rest_units : -rest_units)) < 1e-9;
            close();
            break;
        }
        default:
            break;
        }
    }

    bool rest_is_open = false;

private:
    void close() {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        switch (closer_) {
        case Closer::CloseAll: strategy_close_all(); break;
        case Closer::CloseById: strategy_close("B"); break;
        // The price has already passed this limit, so the exit fills at once.
        case Closer::Exit: strategy_exit("X", "B", rest_is_long_ ? price / 2 : price * 2, none); break;
        }
    }

    Closer closer_;
    bool rest_is_long_;
};

bool check(Closer closer, bool rest_is_long, bool at_close) {
    const std::string name = std::string(closer == Closer::CloseAll ? "close_all"
                                         : closer == Closer::CloseById ? "close by id" : "exit")
        + (rest_is_long ? ", long" : ", short") + (at_close ? ", fills at the close" : ", fills at the open");
    std::vector<Bar> feed;
    for (int i = 1; i <= bars; ++i) feed.push_back({price, price, price, price, 1, 60'000LL * i});
    Rest rest(closer, rest_is_long, at_close);
    rest.run(feed.data(), bars, "1", "1");
    if (rest.last_run_status() != 0 || !rest.last_error().empty()
        || rest.script_bars_processed() != bars || !rest.rest_is_open) {
        std::printf("NOT COMPARED %s: status %d, error '%s', the rest of 0.19 is open %d/1\n", name.c_str(),
                    rest.last_run_status(), rest.last_error().c_str(), int(rest.rest_is_open));
        return false;
    }
    double closed = 0;
    for (int i = 0; i < rest.trade_count(); ++i) {
        const Trade trade = rest.get_trade(i);
        if (trade.entry_id == "B") closed += trade.qty;
    }
    if (rest.live_position_size() != 0 || rest.trade_count() != 2 || std::abs(closed - rest_units) > 1e-9) {
        std::printf("FAIL %s: expected 2 trades, 0.19 units of B closed and no position, got %d, %.17g and %.17g\n",
                    name.c_str(), rest.trade_count(), closed, rest.live_position_size());
        return false;
    }
    std::printf("PASS %s\n", name.c_str());
    return true;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto closer : {Closer::CloseAll, Closer::CloseById, Closer::Exit})
        for (const bool rest_is_long : {true, false})
            for (const bool at_close : {false, true}) ok = check(closer, rest_is_long, at_close) && ok;
    return ok ? 0 : 1;
}
