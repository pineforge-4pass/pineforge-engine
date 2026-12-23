#include <pineforge/native_host.hpp>

#include <cstdint>
#include <iostream>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

constexpr double stop = 32;

struct Host final : NativeStrategyHost {
    int fills = 0, replies = 0, closes = 0, at_stop = 0;
    std::uint64_t receipt = 0;
    bool crossing = false, same_fill = false;
    NativePathPhase phase = NativePathPhase::None;
    double price = 0, runup = -1, close = 0;

    void on_native_run_begin() override {
        (void)submit({no::Transact{1}, "entry", "", no::Stop{stop}});
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        ++fills;
        receipt = fill.ordinal;
        // The way from 30 to 34 passes 32: 0 < (32 - 30) / (34 - 30) < 1.
        crossing = fill.resolved_price == stop && fill.cursor.t > 0 && fill.cursor.t < 1;
    }

    void on_native_recalculate(const Bar&, const NativeDecisionContext& context,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        const auto point = current_execution_point();
        if (point && point->price == stop) ++at_stop;
        if (reason == NativeCalculationReason::BarClose) {
            ++closes;
            if (point) close = point->price;
        }
        if (reason != NativeCalculationReason::OrderFill) return;
        ++replies;
        same_fill = cause && cause->ordinal == receipt;
        phase = context.coordinate.path_phase;
        if (point) price = point->price;
        // Mark at entry so only a completed look can supply positive run-up.
        const auto lots = native_open_lots(stop);
        if (!lots.empty()) runup = lots.front().favorable_excursion;
    }
};
} // namespace

int main() {
    NativeRunSpec spec;
    spec.identity = {"fill at its price", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "synthetic";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10'000;
    spec.price_tick = spec.point_value = spec.account_fx = 1;
    spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
    const Bar bar{31, 34, 30, 33, 1, 60'000};
    Host host;
    const bool ready = host.configure_native(spec).status == NativeSetupStatus::Applied;
    if (ready) host.run(&bar, 1);
    const bool done = host.native_state().kind == NativeLifecycleKind::Completed;
    // One buy stop is crossed once on the rise from 30 to 34.
    if (!ready || !done || !host.last_error().empty() || host.fills != 1 || !host.crossing) {
        std::cerr << "FAIL NOT COMPARED: setup " << ready << "/1 completed " << done
                  << "/1 error '" << host.last_error() << "'/'' fills " << host.fills
                  << "/1 between halts " << host.crossing << "/1\n";
        return 1;
    }
    // One fill gives one calculation of its own, and the bar one at its close.
    const bool once = host.same_fill && host.replies == 1 && host.closes == 1;
    const bool at_close = host.close == 33;
    // native_run_spec.hpp: "EachFill: once behind each fill, right after its
    // on_native_applied, at that fill's price". 31 - 30 < 34 - 31,
    // so the low comes first and the stop trades on the way to the high.
    // expectation corrected: calculations at 32: 0 -> 1, its price 34 -> 32,
    // because the calculation no longer waits for the high.
    const bool at_fill = host.at_stop == 1 && host.phase == NativePathPhase::High && host.price == stop;
    // native_host.hpp, on_native_applied: "At a halt the account's look comes first."
    // expectation corrected: run-up 34 - 32 = 2 -> 32 - 32 = 0, because the look
    // at the high is still ahead.
    const bool before_look = host.runup == 0;
    if (once && at_close && at_fill && before_look) return 0;
    std::cerr << "FAIL same receipt " << host.same_fill << "/1 replies " << host.replies
              << "/1 closes " << host.closes << "/1 close " << host.close << "/33 at stop " << host.at_stop
              << "/1 on the way to the high " << (host.phase == NativePathPhase::High) << "/1 price "
              << host.price << "/32 run-up " << host.runup << "/0\n";
    return 1;
}
