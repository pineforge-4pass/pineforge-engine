#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

struct Fill {
    std::string label;
    double price, closed, opened;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(bool close_first) : close_first_(close_first) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = close_first ? 106 : 113;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 1;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_margin_call_enabled(false); // Observe admission before any liquidation.
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("held", true, na, na, 2);
        if (pine_bar_index() != 1) return;
        held = signed_position_size();
        if (close_first_) strategy_close_all();
        strategy_order("sell", false, 10);
        if (!close_first_) strategy_close_all();
        pending = pending_order_count();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_index() == 2)
            fills.push_back({fill.request().label, fill.resolved_price,
                             fill.closed_units, fill.opened_units});
    }

    double held = na;
    int pending = -1;
    std::vector<Fill> fills;

private:
    bool close_first_;
};

bool check(bool close_first) {
    // Both sales open 10 - 2 units against the send book, costing 8 * 14.
    // Sell first: 113 - 1 = 112; the later close sees no long units.
    // Close first: 106 - 1 covers 10 * 10 at submit, but 112 exceeds 105.
    // The earlier close cannot credit the sale with its gain.
    const Bar bars[] = {
        {10, 10, 10, 10, 1, 60'000},
        {10, 10, 10, 10, 1, 120'000},
        {14, 14, 14, 14, 1, 180'000},
    };
    Book book(close_first);
    book.run(bars, 3, "1", "1");
    const char* row = close_first ? "close first" : "sell first";
    const int count = close_first ? 2 : 1;
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != 3 || book.held != 2 || book.pending != count) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/3 "
                     "held %g/2 pending %d/%d\n", row, book.last_run_status(),
                     book.last_error().c_str(), static_cast<long long>(book.script_bars_processed()),
                     book.held, book.pending, count);
        return false;
    }
    // Derived, not measured: the sale uses the balance it had at the call.
    // expectation corrected: 2 -> 1, because the sale cannot spend the earlier gain.
    if (book.fills.size() != 1 || book.live_position_size() != (close_first ? 0 : -8)) {
        std::fprintf(stderr, "%s FAIL: fills %zu/1 position %g/%d; details NOT COMPARED\n",
                     row, book.fills.size(), book.live_position_size(), close_first ? 0 : -8);
        return false;
    }
    const auto expect = [&](const Fill& fill, const char* label, double closed, double opened) {
        if (fill.label == label && fill.price == 14 && fill.closed == closed
            && fill.opened == opened) return true;
        std::fprintf(stderr, "%s FAIL: fill %s/%s price %g/14 closed %g/%g opened %g/%g\n",
                     row, fill.label.c_str(), label, fill.price, fill.closed, closed,
                     fill.opened, opened);
        return false;
    };
    return close_first ? expect(book.fills.front(), "__close__", 2, 0)
                       : expect(book.fills.front(), "sell", 2, -8);
}
} // namespace

int main() {
    // Derived, not measured: each sale pays for the units beyond the held lot.
    bool ok = check(false);
    ok &= check(true);
    return ok ? 0 : 1;
}
