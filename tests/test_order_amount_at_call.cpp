#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

class NamedClose final : public Host {
public:
    explicit NamedClose(bool stop) : Host(Amount::UntypedUnits), stop(stop) {
        // Keep the stop live when the close is called, even before the bar ends.
        fixture_configuration().calc_on_order_fills = true;
    }
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("held", true, missing, missing, 3);
        if (last_bar != 2) return;
        strategy_entry("sell", false, missing, stop ? 80 : missing, 2);
        strategy_close("held", "", missing, missing, false, 17);
        adapter_.visit_fixture_pending([&](const auto& row) {
            if (row.family == source::PineOrderFamily::Close) ++closes;
            if (row.id == "sell") ++entries;
            return true;
        });
    }
    const bool stop;
    int closes = 0, entries = 0;
};

bool named_close(bool stop) {
    // Equity 20,000, tick 0.25, point value 2. Hold 3 at 100. A sell stop
    // at 80 for 2 leaves 3 to close at 102; a market sell of 5 leaves none.
    NamedClose h(stop);
    const bool done = h.completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 102)});
    const auto* held = h.only_fill("held");
    const auto* fill = h.only_fill(stop ? "Close entry(s) order strategy.close_16" : "sell");
    const bool ok = done && held && held->opened == 3 && h.entries == 1
        && h.closes == (stop ? 1 : 0) && h.fills.size() == 2
        && fill && fill->bar == 3 && fill->price == 102 && fill->closed == 3
        && fill->opened == (stop ? 0 : -2) && h.live_position_size() == fill->opened;
    return report(ok ? "PASS" : "FAIL", stop ? "named close after stop"
                                             : "no close after market turn", h.amount);
}

class PartialClose final : public Host {
public:
    PartialClose() : Host(Amount::DefaultEquity, false, 1) {}
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("held", false, missing, missing, 6);
        if (last_bar != 1) return;
        strategy_entry("buy", true);
        strategy_entry("held", false);
        strategy_close("held", "", missing, 75, false, 23);
        adapter_.visit_fixture_pending([&](const auto& row) {
            if (row.family == source::PineOrderFamily::Close) placed = row.units;
            return true;
        });
    }
    double placed = missing;
};

bool partial_close() {
    // Equity 20,000, tick and step 0.25, price 100, point value 2. From -6
    // the two 4.25% entries move to +4.25 then -4.25. The 4.5 claim is capped.
    PartialClose h;
    const bool ok = h.completed({flat(0, 100), flat(1, 100), flat(2, 100)})
        && h.placed == 4.25;
    return report(ok ? "PASS" : "FAIL", "partial close limited by the projected side", h.amount);
}

class WholeClose final : public Host {
public:
    explicit WholeClose(bool all) : Host(Amount::DefaultEquity), all(all) {
        fixture_configuration().default_qty_value = 100;
    }
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("held", true, missing, missing, 3);
        if (last_bar != 1) return;
        strategy_entry("sell", false, missing, 80);
        if (all) strategy_close_all();
        else strategy_close("");
    }
    const bool all;
};

bool whole_close(bool all) {
    // Equity 20,000, tick and step 0.25, point value 2. Hold 3 at 100.
    // The 100% sell stop at 80 (125 own units) stays out of reach at 102.
    WholeClose h(all);
    const bool done = h.completed({flat(0, 100), flat(1, 100), flat(2, 102)});
    // rules :87. expectation corrected: __pine_close_all -> Close position order,
    // the name of a close of all lots.
    // expectation corrected for an empty name: Close position order -> strategy.close_0,
    // because docs/order-machine.md gives an order the id "`Close entry(s) order
    // strategy.close_<k>` for a close", and only close_all is a close of all lots.
    const auto* close = h.only_fill(all ? "Close position order"
                                        : "Close entry(s) order strategy.close_0");
    const bool ok = done && h.fills.size() == 2 && close && close->bar == 2
        && close->price == 102 && close->closed == 3 && !close->opened
        && h.live_position_size() == 0 && h.pending_order_count() == 1;
    return report(ok ? "PASS" : "FAIL", all ? "close all beside resting stop"
                                            : "empty close beside resting stop", h.amount);
}
} // namespace

int main() {
    bool ok = named_close(true);
    ok &= named_close(false);
    ok &= partial_close();
    ok &= whole_close(false);
    ok &= whole_close(true);
    return ok ? 0 : 1;
}
