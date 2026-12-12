#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

class Book final : public source::PineStrategyHost {
public:
    Book(int slip, void (*orders)(Book&, int), int pyramiding = 1) : orders_(orders) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100;
        config.margin_long = config.margin_short = 100;
        config.slippage = slip;
        config.pyramiding = pyramiding;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_margin_call_enabled(true);
    }

    void on_source_bar(const Bar&) override {
        orders_(*this, pine_bar_index());
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        ++fills;
        label = fill.request().label;
        bar = fill.interval_index();
        price = fill.resolved_price;
        opened = fill.opened_units;
    }

    bool play(const char* row) {
        const Bar bars[] = {{10, 10, 10, 10, 1, 60'000},
                            {10, 10, 10, 10, 1, 120'000},
                            {10, 10, 8, 10, 1, 180'000}};
        run(bars, 3, "1", "1");
        if (last_run_status() == 0 && last_error().empty() && script_bars_processed() == 3)
            return true;
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/3\n",
                     row, last_run_status(), last_error().c_str(),
                     static_cast<long long>(script_bars_processed()));
        return false;
    }

    int waiting = -1, fills = 0, bar = -1;
    double price = na, opened = na;
    std::string label;

private:
    void (*orders_)(Book&, int);
};

// Derived, not measured: a resting buy limit fits at its own price and fills whole even though adding slippage would put it over budget.
bool unslipped_limit() {
    Book book(2, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("bid", true, 9, na, 10);
        if (i == 1) b.waiting = b.pending_order_count();
    });
    if (!book.play("P")) return false;
    if (book.waiting == 1 && book.fills == 1 && book.label == "bid" && book.bar == 2
        && book.price == 9 && book.opened == 10 && book.live_position_size() == 10)
        return true;
    std::fprintf(stderr, "P FAIL: waiting %d/1 fills %d/1 label '%s'/bid bar %d/2 "
                 "price %g/9 opened %g/10 position %g/10\n", book.waiting, book.fills,
                 book.label.c_str(), book.bar, book.price, book.opened, book.live_position_size());
    return false;
}

// Measured on TradingView (2026-12-12): a refused sell limit replaces a resting sell stop with the same id, so the later stop touch opens nothing.
bool refused_replacement() {
    Book book(0, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("E", false, na, 9, 1);
        if (i == 1) {
            b.waiting = b.pending_order_count();
            b.strategy_entry("E", false, 10, na, 11);
        }
    });
    if (!book.play("E")) return false;
    if (book.waiting != 1) {
        std::fprintf(stderr, "E NOT COMPARED: waiting stops %d/1\n", book.waiting);
        return false;
    }
    if (book.fills == 0 && book.trade_count() == 0 && book.live_position_size() == 0)
        return true;
    std::fprintf(stderr, "E FAIL: fills %d/0 trades %d/0 position %g/0\n",
                 book.fills, book.trade_count(), book.live_position_size());
    return false;
}

// Measured on TradingView (2026-12-12): an addition is refused when it does not fit together with the units already held.
bool refused_addition(bool is_long) {
    static bool side;
    side = is_long;
    Book book(0, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("lot", side, na, na, 8);
        if (i == 1) b.strategy_entry("add", side, side ? 9 : 10, na, 5);
    }, 2);
    const char* row = is_long ? "A long" : "A short";
    if (!book.play(row)) return false;
    const double lot = is_long ? 8 : -8;
    if (book.fills == 1 && book.label == "lot" && book.live_position_size() == lot
        && book.trade_count() == 0)
        return true;
    std::fprintf(stderr, "%s FAIL: fills %d/1 label '%s'/lot position %g/%g trades %d/0\n", row,
                 book.fills, book.label.c_str(), book.live_position_size(), lot, book.trade_count());
    return false;
}
} // namespace

int main() {
    bool ok = unslipped_limit();
    ok &= refused_replacement();
    ok &= refused_addition(true);
    ok &= refused_addition(false);
    return ok ? 0 : 1;
}
