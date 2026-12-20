#include "waiting_exit_fixture.hpp"

#include <algorithm>

namespace {
using namespace waiting_exit;
enum class Route { Hidden, Visible, Global, ParentBefore, ParentFirst, Reservation };

class Reversal final : public Host {
public:
    Reversal(Route route, int sign) : Host(true), route(route), sign(sign) {}

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        need(bar == callbacks++, "missing or repeated chart bar");
        const char* from = route == Route::Global ? "" : "X";
        if (bar == 0) strategy_entry("X", sign < 0, absent, absent, 10);
        if (bar == 2) {
            need(physical_position().signed_units == -sign * 10, "missing original ten-unit lot");
            if (route == Route::ParentFirst) {
                // Park is itself a named exit of X in this row. The purge
                // selects it before Guard; cancelling it ends Guard inline.
                strategy_exit("Park", "X", 100 - sign * 20, absent, absent, absent, absent, 50);
            }
            strategy_exit("Guard", from, 100 - sign * 4, absent, absent, absent,
                          absent, 100, {}, route == Route::Reservation ? 10 : absent);
        }
        if (bar == 3) {
            if (route != Route::ParentFirst)
                strategy_order("Park", sign > 0, 2, 100 - sign * 10);
            park = working("Park");
            guard = working("Guard");
            pf_pending_order_v1_t row{};
            need(park && guard && projected("Guard", &row) == 1
                 && std::string(row.from_entry) == from && row.limit_price == 100 - sign * 4
                 && row.is_long == (sign > 0),
                 "missing limit on the old position in the adapter projection");
            if (route == Route::Reservation) need(row.qty == 10, "missing sibling reservation");
        }
        if (bar == 4) {
            need(working("Guard") == guard && working("Park") == park,
                 "waiting leg did not reach the reversal");
            strategy_entry("X", sign > 0, absent, absent, 30);
            if (route == Route::ParentBefore) {
                strategy_cancel("Park");
                need(projected("Park") == 0, "expected a cancelled parent");
            }
        }
        if (bar == 6) {
            // A surviving Park trades at 90 (110 into short). The old limit
            // at 96 (104) is not reached until the open of bar 8.
            need(projected("Guard") == 0, "reversal kept the old reservation");
            strategy_order("Available", sign < 0, std::abs(live_position_size()) / 2);
            available = working("Available");
        }
        if (bar == 8) {
            final_position = physical_position().signed_units;
        }
    }

    void check(Checks& checks) const {
        need(last_run_status() == 0 && last_error().empty() && callbacks == 9
             && reversals == 1 && available,
             "incomplete run or missing reversal observation");
        int guard_fills = 0;
        int park_fills = 0, net_fills = 0;
        bool park_fill_at_level = true;
        double net_units = 0;
        const bool cancelled_before = route == Route::ParentBefore;
        const bool parent_ends_leg = cancelled_before || route == Route::ParentFirst;
        for (const auto& row : native_events(0)) {
            if (!row.command) continue;
            if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
                if (fill->request().label == "Guard") ++guard_fills;
                if (fill->handle().incarnation == park) {
                    ++park_fills;
                    park_fill_at_level = park_fill_at_level && fill->interval_index() == 6
                        && fill->resolved_price == 100 - sign * 10
                        && fill->opened_units == sign * 2 && fill->closed_units == 0;
                }
                if (fill->handle().incarnation == available) {
                    checks.equal("net close bar", fill->interval_index(), 7);
                    ++net_fills;
                    net_units += fill->closed_units;
                }
            }
        }
        checks.equal("Park fills", park_fills, parent_ends_leg ? 0 : 1);
        need(parent_ends_leg || (park_fills == 1 && park_fill_at_level),
             "later fill and reservation comparison requires the two-unit parent fill at its level");
        checks.equal("Guard fills", guard_fills, 0);
        const double half = parent_ends_leg ? 15 : 16;  // (30 + 0 or 2) / 2
        checks.equal("net close fills", net_fills, 1);
        checks.equal("units available to the half close", net_units, half);
        checks.equal("final signed units", final_position, sign * half);
    }

private:
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != "X" || fill.closed_units == 0) return;
        ++reversals;
        need(fill.interval_index() == 5 && fill.closed_units == 10 && fill.opened_units == sign * 30
             && fill.cycle_before != fill.cycle_after && fill.closed_trade_count == 1
             && get_trade(static_cast<int>(fill.first_trade_index)).entry_id == "X"
             && physical_position().signed_units == sign * 30, "expected the same-id reversal");
    }

    const Route route;
    const int sign;
    std::uint64_t guard{}, park{}, available{};
    int callbacks = 0, reversals = 0;
    double final_position = absent;
};

// P previously held a long. Its new short limit and bracket are pending
// when X reverses A. Only the side of that pending P determines its fate.
class RestingEntry final : public Host {
public:
    explicit RestingEntry(bool old_side) : Host(false, 2, true), old_side(old_side) {}
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        need(i == callbacks++, "missing or repeated chart bar");
        if (i == 0) strategy_entry("P", true, absent, absent, 2);
        if (i == 1) strategy_close_all();
        if (i == 2) strategy_entry("A", !old_side, absent, absent, 1);
        if (i == 3) {
            strategy_entry("P", false, 110, absent, 1);
            strategy_exit("Guard", "P", 90, 120);
        }
        if (i == 4) {
            parent = working("P");
            pf_pending_order_v1_t row{};
            need(closed_trade_count() == 1 && get_trade(0).entry_id == "P"
                 && parent && get_trade(0).entry_incarnation != parent
                 && physical_position().signed_units == (old_side ? -1 : 1) && projected("Guard", &row) == 1
                 && std::string(row.from_entry) == "P" && row.limit_price == 90
                 && row.stop_price == 120, "missing reused pending parent and bracket");
            // P has orders on both sides in its history. Its short order
            // can wait as a transaction even when Pine sized it at match.
            strategy_order("Park", true, 1, 50);
            need(working("Park") != 0, "missing separate resting order");
            strategy_entry("X", old_side, absent, absent, 1);
        }
    }
    void check(Checks& checks) const {
        need(callbacks == 6 && last_run_status() == 0 && last_error().empty() && reversals == 1,
             "incomplete surviving-entry run");
        int observed = 0;
        for (const auto& row : native_events(0)) {
            if (!row.command) continue;
            if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
                if (fill->ordinal == reversal && fill->request().label == "X") ++observed;
            }
        }
        need(observed == 1, "missing X reversal in retained journal");
        checks.equal("hidden resting parent retained", parent_waiting, true);
        if (!old_side) checks.equal("projected bracket levels", same_levels, true);
    }
private:
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != "X") return;
        need(fill.interval_index() == 4 && fill.closed_units == 1 && fill.opened_units == (old_side ? 1 : -1)
             && fill.closed_trade_count == 1 && get_trade(static_cast<int>(fill.first_trade_index)).entry_id == "A",
             "X did not reverse A");
        ++reversals;
        reversal = fill.ordinal;
        parent_waiting = working("P") == parent;
        pf_pending_order_v1_t row{};
        projected("Guard", &row);
        same_levels = std::string(row.from_entry) == "P" && row.limit_price == 90 && row.stop_price == 120;
    }
    const bool old_side;
    std::uint64_t parent{};
    int callbacks = 0, reversals = 0;
    std::uint64_t reversal = 0;
    bool parent_waiting = false, same_levels = false;
};
} // namespace

int main() {
    using namespace waiting_exit;
    struct Case { const char* name; Route route; int sign; };
    int status = 0;
    for (const Case c : {Case{"hidden named into long", Route::Hidden, 1},
                         Case{"hidden named into short", Route::Hidden, -1},
                         Case{"resting parent cancelled before reversal", Route::ParentBefore, -1},
                         Case{"named parent cancelled first", Route::ParentFirst, 1},
                         Case{"hidden named reservation", Route::Reservation, -1},
                         Case{"visible named", Route::Visible, 1},
                         Case{"hidden global", Route::Global, -1}}) {
        status = std::max(status, compare(c.name, [&](Checks& checks) {
            auto tape = bars<9>();
            const double level = 100 - c.sign * 10;
            for (int i : {6, 7}) tape[i] = {level, level, level, level, 1000, tape[i].timestamp};
            Reversal host(c.route, c.sign);
            host.run(tape.data(), static_cast<int>(tape.size()));
            need(host.last_error().empty(), host.last_error().c_str());
            host.check(checks);
        }));
    }
    for (bool old_side : {false, true}) {
        status = std::max(status, compare(old_side ? "hidden resting entry on closed side"
                                                  : "hidden named surviving entry", [&](Checks& checks) {
            const auto tape = bars<6>();
            RestingEntry host(old_side);
            host.run(tape.data(), static_cast<int>(tape.size()));
            need(host.last_error().empty(), host.last_error().c_str());
            host.check(checks);
        }));
    }
    return status;
}
