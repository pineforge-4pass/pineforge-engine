// Derived, not measured. Line references are to docs/order-machine.md.
// :250-254, :265, :294-296, :654-656: the first order uses one of two slots
// but neither has filled at the signal. Each costs 28 * 96 = 2688 < 4000.
// :685-687, :844-845: both pass the saved ceiling 4000 / 28 > 100 at bar
// 1's open. :136, :292, :553: two fills open two lots, older then newer.
//
// :587-598, :700-705: a look counts the new holding but not that lot's
// result or fee yet. Both are zero at 100. Equity stays 4000 on either side.
// After older, 28 * 100 = 2800 fits. After newer, 56 * 100 = 5600 first
// leaves a shortfall of 1600. The opening halt sees the same shortfall.
// :708-709, :717-720: at step 1, request 4 * floor(1600 / 100) = 64.
// The halt recounts it and issues one FIFO order for min(64, 56 held) = 56.
// :740-741: zero left, so r(r(4000 / 1) / 0) = +inf >= 100.
// :207-215, :464, :483, :729: round two at that halt trades at the open
// with zero slippage, still on bar 1. :156: 100 / 0.25 = 400 ticks.
// :542-546, :588, :851-852: two closed trades, older 28 then newer 28.
// :96-99, :768-769: both show "Close position order" with comment
// "Margin call"; both stream exits belong to the first order, "Margin call 0".
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr double kTick = 0.25;
constexpr double kMissing = std::numeric_limits<double>::quiet_NaN();

class TwoLotBook final : public source::PineStrategyHost {
public:
    explicit TwoLotBook(bool enter_long) : enter_long_(enter_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 4000;
        config.pyramiding = 2;
        config.close_entries_rule_any = false;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(kTick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("older", enter_long_, kMissing, kMissing, 28);
        strategy_entry("newer", enter_long_, kMissing, kMissing, 28);
    }

private:
    bool enter_long_;
};

double ticks(double price) {
    return std::floor(price / kTick + 0.5);
}

bool check(bool enter_long) {
    const char* side = enter_long ? "long" : "short";
    TwoLotBook book(enter_long);
    const Bar bars[] = {
        {96, 96, 96, 96, 1, 900'000},
        {100, 103, 98, 101, 1, 1'800'000},
        {102, 102, 102, 102, 1, 2'700'000},
    };
    const bool done = book.stream_begin(bars, 1, "15", "15")
        && book.stream_push_bar(bars[1]) && book.stream_push_bar(bars[2]) && book.stream_end();
    if (!done || book.last_run_status() != 0 || !book.last_error().empty()) {
        std::cerr << side << " NOT COMPARED: completed " << done << "/1, status "
                  << book.last_run_status() << "/0, error '" << book.last_error() << "'/''\n";
        return false;
    }
    if (book.closed_trade_count() != 2 || book.stream_order_actions_len() != 4) {
        std::cerr << side << " FAIL: closed trades " << book.closed_trade_count()
                  << "/2, stream actions " << book.stream_order_actions_len()
                  << "/4; row details NOT COMPARED\n";
        return false;
    }

    const char* ids[] = {"older", "newer"};
    for (int i = 0; i < 2; ++i) {
        const auto trade = book.get_trade(i);
        const auto& action = book.stream_order_action_at(i + 2);
        if (action.is_entry || action.closed_trade_index != static_cast<std::size_t>(i)) {
            std::cerr << side << " NOT COMPARED: action " << i + 2 << " entry "
                      << action.is_entry << "/0, trade " << action.closed_trade_index << '/' << i << '\n';
            return false;
        }
        if (trade.is_long != enter_long || trade.entry_id != ids[i] || trade.qty != 28
            || trade.entry_bar_index != 1 || trade.exit_bar_index != 1
            || ticks(trade.entry_price) != 400 || ticks(trade.exit_price) != 400
            || trade.exit_comment != "Margin call" || trade.exit_id != "Close position order"
            || action.order_id != "Margin call 0") {
            std::cerr << side << " FAIL trade " << i << ": long " << trade.is_long << '/' << enter_long
                      << ", id " << trade.entry_id << '/' << ids[i] << ", units " << trade.qty << "/28"
                      << ", bars " << trade.entry_bar_index << "->" << trade.exit_bar_index << " (want 1->1)"
                      << ", ticks " << ticks(trade.entry_price) << "->" << ticks(trade.exit_price)
                      << " (want 400->400), comment '" << trade.exit_comment << "'/'Margin call'"
                      << ", exit '" << trade.exit_id << "'/'Close position order'"
                      << ", order '" << action.order_id << "'/'Margin call 0'\n";
            return false;
        }
    }
    if (book.live_position_size() != 0) {
        std::cerr << side << " FAIL: position " << book.live_position_size() << "/0\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    const bool short_ok = check(false);
    const bool long_ok = check(true);
    return short_ok && long_ok ? 0 : 1;
}
