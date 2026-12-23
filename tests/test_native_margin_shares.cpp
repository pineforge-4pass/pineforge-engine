#include <pineforge/native_host.hpp>

#include <cstdio>
#include <optional>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

struct Host final : NativeStrategyHost {
    int bars = 0;
    double opened = 0;
    std::vector<no::MarginCallEvent> calls;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bars++ == 0) submit({no::Transact{20.0}, "entry", ""});
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        opened += fill.opened_units;
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        calls.push_back(event);
    }
};

bool check(const char* name, double initial, std::optional<double> maintenance, bool scalar) {
    NativeRunSpec spec;
    spec.identity = {name, 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:MARGIN";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.quantity_grid = 1;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    if (scalar) {
        spec.initial_margin_fraction = initial;
    } else {
        NativeMarginModel model;
        model.initial_long = initial;
        model.initial_short = 1;
        model.maintenance_long = maintenance;
        spec.margin = model;
    }

    // The entry fills at 100. A 60% look needs 1200 immediately. With
    // no maintenance, even the later fall to 80 (equity 600) must not
    // turn a 50% opening share into a maintenance requirement of 800.
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000},
        {100, 100, 100, 100, 1, 120000}, {80, 80, 80, 80, 1, 180000},
        {80, 80, 80, 80, 1, 240000},
    };
    Host host;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "%s: configuration failed: %s\n", name, host.last_error().c_str());
        return false;
    }
    host.run(bars, 5);
    if (host.native_state().kind != NativeLifecycleKind::Completed || host.opened != 20) {
        std::fprintf(stderr, "%s: expected 20 opened, got %g: %s\n",
                     name, host.opened, host.last_error().c_str());
        return false;
    }
    if (!maintenance) {
        if (host.calls.empty() && host.physical_position().signed_units == 20) return true;
        std::fprintf(stderr, "%s: an opening share alone must leave all 20 units open\n", name);
        return false;
    }
    // The shortage of 200 at 60 a unit sells 3 of the 20.
    // expectation corrected: required 1200 -> 17 * 60, because the event tells what the
    // sale leaves (native_order.hpp, MarginCallEvent).
    if (!host.calls.empty()) {
        const auto& first = host.calls.front();
        if (first.id == "Margin call 0" && first.equity == 1000 && first.required == 1020
            && first.units == 3 && first.fill_price == 100 && first.ticket != 0
            && first.bar_time_ms >= 60000 && first.bar_time_ms < 180000) return true;
    }
    std::fprintf(stderr, "%s: expected Margin call 0 of 3 at 100, equity 1000, required 1020\n", name);
    return false;
}
} // namespace

int main() {
    bool ok = check("F9g", 0, 0.60, false);
    ok &= check("F9h", 0.50, std::nullopt, false);
    ok &= check("F8w-model", 0.50, 0.60, false);
    ok &= check("F8w-scalar", 0.50, std::nullopt, true);
    return ok ? 0 : 1;
}
