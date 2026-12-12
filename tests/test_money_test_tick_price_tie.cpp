#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

class Entry final : public Host {
public:
    Entry(bool buy, double price) : Host(Amount::Fixed, false, 1, 100), buy_(buy) {
        source::StrategyOverrides settings;
        settings.initial_capital = price;
        set_strategy_override(settings);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.00001);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        strategy_entry("entry", buy_, missing, missing, 1);
        // A refusal at the next open must not hide admission at the call.
        pending_at_call = pending_order_count();
    }

    int pending_at_call = -1;

private:
    const bool buy_;
};

bool check(bool buy, double price, double expected_position) {
    Entry book(buy, price);
    const char* side = buy ? "long" : "short";
    const bool done = book.completed({flat(0, price), flat(1, price)});
    if (!done || book.pending_at_call < 0 || book.initial_capital() != price) {
        std::fprintf(stderr, "%s %.5f NOT COMPARED: completed %d/1 error '%s'/'' "
                     "pending at call %d/observed capital %.17g/%.17g\n", side, price,
                     int(done), book.last_error().c_str(), book.pending_at_call,
                     book.initial_capital(), price);
        return false;
    }

    const int orders = expected_position != 0;
    if (book.pending_at_call != orders || book.fills.size() != static_cast<std::size_t>(orders)
        || book.pending_order_count() != 0 || book.trade_count() != 0
        || book.live_position_size() != expected_position) {
        std::fprintf(stderr, "%s %.5f FAIL: pending at call %d/%d fills %zu/%d "
                     "pending after open %d/0 closed trades %d/0 position %g/%g; "
                     "fill details NOT COMPARED\n", side, price, book.pending_at_call, orders,
                     book.fills.size(), orders, book.pending_order_count(), book.trade_count(),
                     book.live_position_size(), expected_position);
        return false;
    }
    if (orders == 0) return true;
    const auto& fill = book.fills.front();
    if (fill.bar == 1 && fill.phase == NativePathPhase::Open && fill.price == price
        && fill.opened == expected_position && fill.closed == 0) return true;
    std::fprintf(stderr, "%s %.5f FAIL: bar %d/1 at open %d/1 price %.17g/%.17g "
                 "opened %g/%g closed %g/0\n", side, price, fill.bar,
                 int(fill.phase == NativePathPhase::Open), fill.price, price,
                 fill.opened, expected_position, fill.closed);
    return false;
}
} // namespace

int main() {
    // Recorded on TradingView: at an exact tie the price is ticks times the tick size;
    // the numbers are derived from that rule, not measured.
    // Both rounded costs fit. Only the first tick product exceeds the budget.
    bool ok = check(true, 1.00002, 0);  // 100002 * 0.00001 = 1.0000200000000001
    ok &= check(true, 1.00003, 1);      // 100003 * 0.00001 = 1.00003

    // Derived, not measured: the mirror.
    ok &= check(false, 1.00002, 0);
    ok &= check(false, 1.00003, -1);
    return ok ? 0 : 1;
}
