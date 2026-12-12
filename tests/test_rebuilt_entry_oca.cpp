#include "entry_amount_fixture.hpp"

#include <iostream>

namespace {
using namespace entry_amount;
enum class Route { EmptyClose, CloseAll, CountedClose, ReachedStop };

class Probe final : public Host {
public:
    explicit Probe(Route r)
        : Host(Amount::Cash, r == Route::CountedClose || r == Route::ReachedStop), route(r) {
        fixture_retain_all_events();
    }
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
            for (const auto& w : native_working_requests()) {
                const auto& req = w.definition->request;
                const auto* group = std::get_if<no::Member>(&req.group);
                if (req.label == "turn") {
                    original = w.definition->handle;
                    if (priced && std::holds_alternative<no::Stop>(req.trigger)
                        && group && group->effect == no::GroupEffect::Cancel)
                        stop_group = *group;
                    plain_market = std::holds_alternative<no::Market>(req.trigger) && !group;
                }
                if (req.label == "sibling" && std::holds_alternative<no::Limit>(req.trigger)
                    && group && group->effect == no::GroupEffect::Cancel) {
                    sibling = w.definition->handle;
                    sibling_group = *group;
                }
            }
            if (route == Route::CloseAll || priced) strategy_close_all();
            else strategy_close("");
        }
        if (last_bar == 3)
            sibling_working = native_working_request(sibling).has_value();
    }

    const Route route;
    double held = missing;
    no::RequestHandle original{}, sibling{};
    no::Member stop_group{}, sibling_group{};
    bool plain_market = false, sibling_working = false;
};

bool check(Route r, const char* label) {
    Probe p(r);
    const bool priced = r == Route::ReachedStop;
    const bool at_close = r == Route::CountedClose || priced;
    const bool done = p.completed({flat(0, 80), flat(1, 80), flat(2, 80), flat(3, 80)});
    const auto* seed = p.only_fill("seed");
    const auto* close = p.only_fill(r == Route::CloseAll || priced ? "__close__" : "__pine_close_all");
    const auto* turn = p.only_fill("turn");
    if (!done || p.held != 1 || !p.original.incarnation || !p.sibling.incarnation || !seed || !turn
        || p.fills.size() != (priced ? 3U : 2U)) {
        std::cerr << label << ": completed " << done << "/1, held " << p.held
                  << "/1, handles " << p.original.incarnation << ',' << p.sibling.incarnation
                  << "/both present, seed " << bool(seed) << "/1, turn " << bool(turn)
                  << "/1, fills " << p.fills.size() << '/' << (priced ? 3 : 2) << '\n';
        return report("NOT COMPARED", label, p.amount);
    }

    bool retired_original = false, rebuilt = false;
    int sibling_cancels = 0;
    for (const auto& event : p.native_events(0)) {
        if (!event.command) continue;
        if (const auto* replaced = std::get_if<no::ReplacedEvent>(&*event.command)) {
            const auto& request = replaced->successor_request();
            const auto* member = std::get_if<no::Member>(&request.group);
            if (replaced->predecessor() == p.original && !replaced->kept_handle()
                && replaced->successor().incarnation == turn->incarnation
                && replaced->ordinal < turn->ordinal && std::holds_alternative<no::Market>(request.trigger)
                && member && member->effect == no::GroupEffect::Cancel
                && member->group == p.stop_group.group && member->group == p.sibling_group.group
                && member->cohort != p.sibling_group.cohort)
                rebuilt = true;
        }
        const auto* cancel = std::get_if<no::CancelledEvent>(&*event.command);
        if (!cancel) continue;
        if (cancel->handle() == p.original && cancel->ordinal < turn->ordinal)
            retired_original = true;
        if (cancel->handle() == p.sibling && cancel->reason == no::CancelReason::Group
            && cancel->cause && cancel->cause->run == p.original.run
            && cancel->cause->ordinal == turn->ordinal && cancel->ordinal > turn->ordinal)
            ++sibling_cancels;
    }
    // The market turn takes the held unit. A reached stop trades at the same
    // closing print as the full close, behind it, and opens the whole
    // transaction fixed at placement. It's the order of the call; the engine
    // no longer replaces it (derived, not measured: trades don't show it).
    const bool route_ok = priced
        ? close && seed->ordinal < close->ordinal && close->ordinal < turn->ordinal
            && close->bar == 1 && close->closed == 1 && close->opened == 0
            && !rebuilt && turn->incarnation == p.original.incarnation
            && p.stop_group.cohort != p.sibling_group.cohort
        : !close && p.plain_market && turn->incarnation == p.original.incarnation;
    // expectation corrected: one cancellation -> none for a market call,
    // because only the priced call joins the group.
    const bool ok = route_ok && !retired_original && sibling_cancels == (priced ? 1 : 0)
        && p.sibling_working == !priced && seed->bar == (at_close ? 0 : 1) && seed->opened == 1
        && turn->bar == (at_close ? 1 : 2) && turn->ordinal > seed->ordinal && turn->price == 80
        && turn->opened == (priced ? -6 : -5) && turn->closed == (priced ? 0 : 1)
        && p.live_position_size() == turn->opened;
    if (!ok)
        std::cerr << label << ": rebuilt " << rebuilt << "/0, order of the call "
                  << (turn->incarnation == p.original.incarnation) << "/1, group cancellations " << sibling_cancels << '/' << priced
                  << ", sibling working " << p.sibling_working << '/' << !priced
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
