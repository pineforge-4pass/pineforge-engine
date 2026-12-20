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
    double price = 0, runup = 0, close = 0;

    void on_native_run_begin() override {
        (void)submit({no::Transact{1}, "entry", "", no::Stop{stop}});
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        ++fills;
        receipt = fill.ordinal;
        // Source: derived: rule 1:144-146 and ruling:18, 30 < 32 < 34, so 0 < (32 - 30) / (34 - 30) < 1.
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
    spec.identity = {"fill at next halt", 1};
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
    // Source: derived: rule 1:144-146, one buy stop crossed once on the rise from 30 to 34.
    if (!ready || !done || !host.last_error().empty() || host.fills != 1 || !host.crossing) {
        std::cerr << "FAIL NOT COMPARED: setup " << ready << "/1 completed " << done
                  << "/1 error '" << host.last_error() << "'/'' fills " << host.fills
                  << "/1 between halts " << host.crossing << "/1\n";
        return 1;
    }
    // Source: derived: rule 3:227-230 and ruling:18, one receipt gives one reply plus one close.
    const bool once = host.same_fill && host.replies == 1 && host.closes == 1;
    // Source: derived: rule 1:144-146 and rule 3:227, the closing calculation is at 34 - 1 = 33.
    const bool at_close = host.close == 33;
    // Source: derived: ruling:8-14, 32 lies inside (30, 34), giving zero calculations there.
    const bool waits = host.at_stop == 0;
    // Source: derived: rule 1:144-146, 31 - 30 < 34 - 31, so the low comes first and 34 is next.
    const bool at_high = host.phase == NativePathPhase::High && host.price == 34;
    // Source: derived: rule 2:210-214 and ruling:13-14, the round and look precede the reply: (34 - 32) * 1 = 2.
    const bool looked = host.runup == 2;
    if (once && at_close && waits && at_high && looked) return 0;
    std::cerr << "FAIL same receipt " << host.same_fill << "/1 replies " << host.replies
              << "/1 closes " << host.closes << "/1 close " << host.close << "/33 at stop " << host.at_stop
              << "/0 at high " << at_high << "/1 price " << host.price
              << "/34 run-up " << host.runup << "/2\n";
    return 1;
}
