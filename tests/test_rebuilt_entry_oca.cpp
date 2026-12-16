#include "entry_amount_fixture.hpp"

#include <iostream>

namespace {
using namespace entry_amount;
enum class Route { EmptyClose, CloseAll, CountedClose, ReachedStop };

class Probe final : public Host {
public:
    explicit Probe(Route r)
        : Host(Amount::Cash, r == Route::CountedClose || r == Route::ReachedStop), route(r) {}
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (route == Route::CountedClose) set_pine_risk_max_intraday_filled_orders(20);
        if (last_bar == 0) strategy_entry("seed", true, missing, missing, 1);
        if (last_bar == 1) {
            held = physical_position().signed_units;
            const bool priced = route == Route::ReachedStop;
            strategy_entry("turn", false, missing, priced ? 80 : missing, 825, "", "alternatives", 1,
                           type(Amount::Cash));
            strategy_entry("sibling", true, 60, missing, 1, "", "alternatives", 1);
            paired = pending_order_count();
            if (route == Route::CloseAll || priced) strategy_close_all();
            else strategy_close("");
        }
        if (last_bar == 2) resting = pending_order_count();
    }

    const Route route;
    double held = missing;
    int paired = -1, resting = -1;
};

bool check(Route r, const char* label) {
    Probe p(r);
    const bool priced = r == Route::ReachedStop;
    const bool at_close = r == Route::CountedClose || priced;
    // Reach the sibling's price after the turn. A market order is in
    // no group; only the stop can have cancelled this buy (rule 14).
    const bool done = p.completed({flat(0, 80), flat(1, 80), flat(2, 80), flat(3, 60)});
    const auto* seed = p.only_fill("seed");
    const auto* close = p.only_fill(r == Route::CloseAll || priced ? "__close__" : "__pine_close_all");
    const auto* turn = p.only_fill("turn");
    if (!done || p.held != 1 || p.paired != 2 || !seed || !turn) {
        std::cerr << label << ": completed " << done << "/1, held " << p.held
                  << "/1, pending " << p.paired << "/2, seed " << bool(seed)
                  << "/1, turn " << bool(turn) << "/1\n";
        return report("NOT COMPARED", label, p.amount);
    }

    const auto* sibling = p.only_fill("sibling");
    // The market turn takes the held unit. A reached stop trades at the same
    // closing print as the full close, behind it, and opens the whole
    // transaction fixed at placement. It's the order of the call; the engine
    // no longer replaces it (derived, not measured: trades don't show it).
    const bool route_ok = priced
        ? close && seed->ordinal < close->ordinal && close->ordinal < turn->ordinal
            && close->bar == 1 && close->closed == 1 && close->opened == 0
            && !sibling
        : !close && sibling && sibling->bar == 3 && sibling->price == 60
            && sibling->closed == 5 && sibling->opened == 1;
    // Derived from rules 4, 6 and 14, not measured: the market turn
    // projects -5 so the sibling buys six. The stop projects nothing.
    const bool ok = route_ok && p.fills.size() == 3 && p.pending_order_count() == 0
        && p.resting == !priced && seed->bar == (at_close ? 0 : 1) && seed->opened == 1
        && turn->bar == (at_close ? 1 : 2) && turn->ordinal > seed->ordinal && turn->price == 80
        && turn->opened == (priced ? -6 : -5) && turn->closed == (priced ? 0 : 1)
        && p.live_position_size() == (priced ? -6 : 1);
    if (!ok)
        std::cerr << label << ": sibling working " << p.resting << '/' << !priced
                  << ", turn " << turn->closed << ',' << turn->opened << '/'
                  << (priced ? "0,-6" : "1,-5") << '\n';
    return report(ok ? "PASS" : "FAIL", label, p.amount);
}
} // namespace

int main() {
    bool ok = check(Route::EmptyClose, "market turn leaves the limit beside an empty close");
    ok &= check(Route::CloseAll, "market turn leaves the limit beside close_all");
    ok &= check(Route::CountedClose, "market turn leaves the limit beside a counted close");
    ok &= check(Route::ReachedStop, "reached stop cancels the limit after close_all");
    return ok ? 0 : 1;
}
