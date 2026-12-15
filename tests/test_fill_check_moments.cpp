#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

struct Fill {
    std::string label;
    int bar;
    double price, opened, closed;
    std::uint64_t ordinal;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(void (*send)(Book&)) : send_(send) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100;
        config.margin_long = config.margin_short = 100;
        config.pyramiding = 2;
        config.commission_value = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_margin_call_enabled(true);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) send_(*this);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back({event.request().label, event.interval_index(), event.resolved_price,
                         event.opened_units, event.closed_units, event.ordinal});
    }

    void on_native_margin_call(const native_order::MarginCallEvent& call) override {
        notices.push_back({fills.size(), call});
    }

    bool play(const char* row, double open) {
        const Bar bars[] = {{10, 10, 10, 10, 1, 60'000}, {open, 13, 9, 10, 1, 120'000}};
        run(bars, 2, "1", "1");
        if (!last_run_status() && last_error().empty() && script_bars_processed() == 2)
            return true;
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/2\n",
                     row, last_run_status(), last_error().c_str(),
                     static_cast<long long>(script_bars_processed()));
        return false;
    }

    bool expect(const char* row, bool ok, int trades, double position) {
        if (ok && trade_count() == trades && live_position_size() == position) return true;
        std::fprintf(stderr, "%s FAIL: closed trades %d/%d position %g/%g\n",
                     row, trade_count(), trades, live_position_size(), position);
        for (const auto& f : fills)
            std::fprintf(stderr, "%s: %s bar %d price %g opened %g closed %g\n",
                         row, f.label.c_str(), f.bar, f.price, f.opened, f.closed);
        return false;
    }

    std::vector<Fill> fills;
    std::vector<std::pair<std::size_t, native_order::MarginCallEvent>> notices;

private:
    void (*send_)(Book&);
};

void bid(Book& b) { b.strategy_entry("bid", true, 11, na, 10); }

// The limit waits through the gap. Its booking price still exceeds 10.
bool waiting_bid() {
    Book b(bid);
    if (!b.play("W", 12)) return false;
    return b.expect("W", b.fills.empty() && b.notices.empty() && !b.pending_order_count(), 0, 0);
}

// Measured on TradingView (2026-12-12): when the open reaches the same buy limit above budget, nothing fills.
bool opening_bid() {
    Book b(bid);
    return b.play("O", 11) && b.expect("O", b.fills.empty(), 0, 0);
}

// Measured on TradingView (2026-12-12): a sell limit fits at the close but costs too much at its level; the price reaches it and the book stays flat.
bool resting_offer() {
    Book b([](Book& book) { book.strategy_entry("offer", false, 11, na, 10); });
    return b.play("L", 10) && b.expect("L", true, 0, 0);
}

// Measured on TradingView (2026-12-12): two market buys fit separately, fill in full at one price and trigger a margin call on the fill bar.
bool market_pair() {
    Book b([](Book& book) {
        book.strategy_entry("first", true, na, na, 6);
        book.strategy_entry("second", true, na, na, 5);
    });
    if (!b.play("F", 10)) return false;
    const auto& f = b.fills;
    return b.expect("F", f.size() == 3
        && f[0].label == "first" && f[0].bar == 1 && f[0].price == 10 && f[0].opened == 6
        && f[1].label == "second" && f[1].bar == 1 && f[1].price == 10 && f[1].opened == 5
        && f[2].label == "__margin_call__" && f[2].bar == 1 && f[2].closed == 4
        && b.notices.size() == 1 && b.notices[0].first == 3
        && b.notices[0].second.applied.ordinal == f[2].ordinal
        && b.notices[0].second.position_before == 11 && b.notices[0].second.position_after == 7
        && b.notices[0].second.units == 4, 1, 7);
}
} // namespace

int main() {
    bool ok = waiting_bid();
    ok &= opening_bid();
    ok &= resting_offer();
    ok &= market_pair();
    return ok ? 0 : 1;
}
