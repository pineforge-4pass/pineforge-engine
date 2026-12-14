// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 4;
constexpr Bar bars[] = {
    {100, 104, 96, 100, 1,  60000},
    {100, 104, 96, 100, 1, 120000},
    {108, 116, 96, 104, 1, 180000},
    {104, 108, 96, 100, 1, 240000},
    { 92, 112, 84,  96, 1, 300000},
};

struct Script final : source::PineStrategyHost {
    Script(bool buy, bool waiting, bool paired, bool profit, double distance, double percent)
        : buy(buy), waiting(waiting), paired(paired), profit(profit), distance(distance),
          percent(percent), call_bar(waiting ? 1 : 3) {
        attach_pine_execution_adapter();
        configure_pine_strategy({});
        set_syminfo_string("tickerid", "XEX:ABC1!");
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 1) strategy_entry("E", buy, absent, absent, 1);
        if (pine_bar_index() == call_bar) {
            // A waiting sibling counts from the entry; an open one from this close.
            const double step = buy ? tick : -tick;
            const double sibling = paired && waiting ? 1 : absent;
            const double limit = paired && !waiting && !profit ? bar.close + step : absent;
            const double stop = paired && !waiting && profit ? bar.close - step : absent;
            held = live_position_size();
            strategy_exit("X", "E", limit, stop, absent, absent, absent, percent, {}, absent, {},
                          profit ? distance : sibling, profit ? sibling : distance);
            returned = true;
        }
        if (pine_bar_index() == call_bar + 1) strategy_cancel_all();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back(fill);
    }

    bool buy, waiting, paired, profit;
    double distance, percent;
    int call_bar;
    double held = absent;
    bool returned = false;
    std::vector<native_order::ExecutionAppliedEvent> fills;
};

bool check(bool buy, bool waiting, bool paired, bool profit, double distance, double percent = 100) {
    Script s(buy, waiting, paired, profit, distance, percent);
    const int next = s.call_bar + 1;
    s.run(bars, next + 1, "1", "1", false);
    const auto& fills = s.fills;
    const double position = waiting ? 0 : buy ? 1 : -1;
    const auto fail = [&](const char* reason) {
        std::cerr << (profit ? "profit " : "loss ") << distance << " share " << percent
                  << " waiting " << waiting << " paired " << paired << " buy " << buy
                  << ": " << reason << ", held " << s.held << '/' << position
                  << ", error '" << s.last_error() << "' " << run_failure_args_of(s)
                  << ", fills " << fills.size();
        for (const auto& f : fills)
            std::cerr << ' ' << f.request().label << " bar " << f.interval_index()
                      << " at " << f.resolved_price << " closed " << f.closed_units;
        std::cerr << '\n';
        return false;
    };
    if (s.held != position) return fail("NOT COMPARED: wrong position at exit call");
    if (percent < 0) {
        // recording.md (d): the open long stops at the call with no exit.
        if (!s.returned && s.native_state().kind == NativeLifecycleKind::Failed
            && std::string(run_failure_code_of(s)) == "pine_invalid_argument"
            && std::string(run_failure_args_of(s)).find("RE10025") != std::string::npos
            && s.last_error().find("qty_percent") != std::string::npos
            && fills.size() == 1 && fills.front().request().label == "E"
            && s.pending_order_count() == 0)
            return true;
        return fail("FAIL: expected RE10025 at strategy.exit and only the entry");
    }
    if (!s.returned || s.last_run_status() != 0 || !s.last_error().empty())
        return fail("FAIL: expected a successful exit call and run");
    if (fills.empty() || fills.front().request().label != "E" || std::abs(fills.front().opened_units) != 1)
        return fail("NOT COMPARED: expected one unit of E first");
    // recording.md (b): no stop fill; only a reachable sibling limit may trade.
    if (!profit && !paired) return fills.size() == 1 || fail("FAIL: expected E alone");
    if (fills.size() != 2 || fills.back().request().label != "X")
        return fail("FAIL: expected E followed by X");
    const auto& x = fills.back();
    if (!profit)
        return std::holds_alternative<native_order::Limit>(x.request().trigger)
            || fail("FAIL: expected the sibling limit");
    // recording.md (a): a waiting E fills first at the same open as X.
    const auto& e = fills.front();
    if (waiting && (e.interval_index() != next || e.cursor.point.path_phase != NativePathPhase::Open
                    || e.resolved_price != bars[next].open))
        return fail("FAIL: expected E at the next open");
    // recording.md (a): X closes the whole unit at market, even beside a stop.
    return (std::holds_alternative<native_order::Market>(x.request().trigger)
            && x.interval_index() == next && x.cursor.point.path_phase == NativePathPhase::Open
            && x.resolved_price == bars[next].open && x.closed_units == 1)
        || fail("FAIL: expected X at market for one unit at the next open");
}
} // namespace

int main() {
    constexpr double edge = std::numeric_limits<double>::max() / tick;
    constexpr double gap = std::min(0.00005, (tick - 1) / 2);
    constexpr double above = edge * (1 + gap);
    bool ok = true;
    for (double distance : {above, -above})
        for (bool buy : {true, false})
            for (bool waiting : {true, false})
                for (bool paired : {false, true}) {
                    ok &= check(buy, waiting, paired, true, distance);  // recording.md (a)
                    ok &= check(buy, waiting, paired, false, distance); // recording.md (b)
                }
    for (double percent : {-50., -100., -150.})
        ok &= check(true, false, false, true, 1, percent); // recording.md (d)
    return ok ? 0 : 1;
}
