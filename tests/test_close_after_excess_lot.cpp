// A close keeps the units it was given at its call. When another order has
// taken part of the position first, the rest of the close opens a lot on the
// other side. An order without an entry id closes the oldest lot first, so it
// takes that lot, and a later strategy.close of the entry beside it still
// closes all of the entry's units. TradingView records this with margin calls
// that take the small lot. The quantities here are derived from that rule.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double price = 100;
constexpr int bars = 7;

class Book final : public source::PineStrategyHost {
public:
    Book(bool is_long, bool at_close) : is_long_(is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        config.pyramiding = 5;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.process_orders_on_close = at_close;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            enter("A", is_long_, 5);
            break;
        case 1:
            // The cancel puts the three units of "X" back into the book that
            // sizes the close, so both orders work: three units and five.
            strategy_order("X", !is_long_, 3);
            strategy_order("Y", is_long_, 1, is_long_ ? price - 50 : price + 50);
            strategy_cancel("Y");
            strategy_close("A");
            break;
        case 2: {
            const auto lots = native_open_lots(price);
            // The excess opens a lot under the order label, not the target entry.
            // q1e's lot id; main's form is __close__A; no TradingView reading
            excess_lot = lots.size() == 1 && lots[0].entry_label == "Close entry(s) order strategy.close_0"
                && lots[0].signed_units == (is_long_ ? -3 : 3);
            enter("B", !is_long_, 4);
            break;
        }
        case 3:
            strategy_order("W", is_long_, 3);
            break;
        case 4: {
            const auto lots = native_open_lots(price);
            entry_lot = lots.size() == 1 && lots[0].entry_label == "B"
                && lots[0].signed_units == (is_long_ ? -4 : 4);
            strategy_close("B");
            break;
        }
        default:
            break;
        }
    }

    bool excess_lot = false, entry_lot = false;

private:
    void enter(const char* id, bool is_long, double units) {
        strategy_entry(id, is_long, omitted_, omitted_, units);
    }

    static constexpr double omitted_ = std::numeric_limits<double>::quiet_NaN();
    bool is_long_;
};

bool check(bool is_long, bool at_close) {
    const std::string name = std::string(is_long ? "long" : "short")
        + (at_close ? ", fills at the close" : ", fills at the open");
    std::vector<Bar> feed;
    for (int i = 1; i <= bars; ++i) feed.push_back({price, price, price, price, 1, 60'000LL * i});
    Book book(is_long, at_close);
    book.run(feed.data(), bars, "1", "1");
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != bars || !book.excess_lot || !book.entry_lot) {
        std::printf("NOT COMPARED %s: status %d, error '%s', lot of the close %d/1, lot of the entry %d/1\n",
                    name.c_str(), book.last_run_status(), book.last_error().c_str(),
                    int(book.excess_lot), int(book.entry_lot));
        return false;
    }
    double closed = 0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.entry_id == "B" && trade.exit_id == "__close__B") closed += trade.qty;
    }
    if (closed != 4 || book.live_position_size() != 0) {
        std::printf("FAIL %s: expected the close of B to take 4 and leave 0, got %g and %g\n",
                    name.c_str(), closed, book.live_position_size());
        return false;
    }
    std::printf("PASS %s\n", name.c_str());
    return true;
}
} // namespace

int main() {
    bool ok = true;
    for (const bool is_long : {true, false})
        for (const bool at_close : {false, true}) ok = check(is_long, at_close) && ok;
    return ok ? 0 : 1;
}
