// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_host.hpp>

#include <cmath>
#include <iostream>
#include <optional>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

struct MarkHost final : NativeStrategyHost {
    explicit MarkHost(double size) : size(size) {}
    double size;
    int bars = 0;
    NativePhysicalPosition opened;
    std::optional<double> level;
    std::vector<no::MarginCallEvent> notices;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bars++ != 0) return;
        if (size > 0) submit({no::Transact{size}, "bid", "", no::Limit{72}});
        else submit({no::Transact{size}, "break", "", no::Stop{72}});
    }

    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        if (fill.opened_units) {
            opened = physical_position();
            level = native_liquidation_price();
        }
    }

    void on_native_margin_call(const no::MarginCallEvent& event) override {
        notices.push_back(event);
    }
};

bool check(const char* name, double size, double share, double fee,
           std::optional<double> level, double called, std::optional<double> level_left) {
    NativeRunSpec spec;
    spec.identity = {name, 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:MARK";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 864;
    spec.point_value = spec.account_fx = spec.price_tick = 1;
    spec.quantity_grid = 1;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = fee;
    // A call leaves its fee out here. With it the short would be called whole, and nothing
    // of it would be left to have a level.
    spec.margin = NativeMarginModel{0.25, 0.25, share, share, 4, false};

    // The nearer high comes first. Both orders cross 72 on the way
    // down. Opening costs 12 * 72 / 4 = 216 before fees. The account
    // looks behind the entry, at the low and at the close.
    const Bar bars[] = {{76, 76, 76, 76, 1, 0}, {76, 78, 56, 60, 1, 60000}};
    MarkHost host(size);
    if (host.configure_native(spec).status == NativeSetupStatus::Applied)
        host.run(bars, 2);
    if (host.native_state().kind != NativeLifecycleKind::Completed
        || host.opened.signed_units != size || host.opened.average_price != 72) {
        std::cerr << "NOT COMPARED " << name << ": expected completed with " << size
                  << " at 72, got " << host.opened.signed_units << " at "
                  << host.opened.average_price << ' ' << host.last_error() << '\n';
        return false;
    }
    if (host.level != level || host.native_liquidation_price() != level_left) {
        std::cerr << "FAIL " << name << ": liquidation price at entry or after the low\n";
        return false;
    }
    if (host.notices.size() != (called ? 1u : 0u)) {
        std::cerr << "NOT COMPARED " << name << ": expected " << (called ? 1 : 0)
                  << " calls, got " << host.notices.size() << '\n';
        return false;
    }
    if (called) {
        const auto& call = host.notices.front();
        // The event tells what the sale leaves (native_order.hpp, MarginCallEvent).
        // expectation corrected: equity 864 - 144 -> 864 - 2 * 144, the sale has a fee of its
        // own. Required 12 * 72 -> 4 * 72, what the 4 left need.
        if (call.units != called || call.fill_price != 72 || call.equity != 864 - 2 * fee
            || call.required != (std::abs(size) - called) * 72 * share
            || call.liquidation_price != level_left) {
            std::cerr << "FAIL " << name << ": expected a call of " << called
                      << " at 72, got " << call.units << " at " << call.fill_price << '\n';
            return false;
        }
    }
    const double left = size - std::copysign(called, size);
    const auto lots = host.native_open_lots(60);
    if (lots.size() != (left ? 1u : 0u)
        || (!lots.empty() && (lots.front().signed_units != left
                              || lots.front().entry_price != 72))) {
        std::cerr << "FAIL " << name << ": expected " << left << " left at 72\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Equity = 12p - fee, requirement = 12p: parallel lines give no
    // level. At 56 the fee is missing, and it is missing at every other price
    // as well, whatever is sold. Source: docs/pages/native-engine.md: "A long with
    // a maintenance of 1 is never called." 1.16.0 doesn't call it either.
    // expectation corrected: 10, 12 and 10 sold -> no call, three times.
    bool ok = check("parallel", 12, 1, 144, std::nullopt, 0, std::nullopt);
    ok &= check("limited", 12, 1, 300, std::nullopt, 0, std::nullopt);
    // One last bit below 1. Same page: "A maintenance within `1e-12` of 1 counts as 1".
    // 1.16.0 doesn't call it either.
    ok &= check("adjacent", 12, std::nextafter(1.0, 0.0), 144, std::nullopt, 0, std::nullopt);
    // Half: 12p - 144 = 6p at 24.
    ok &= check("half", 12, 0.5, 144, 24, 0, 24);
    // Short: 864 - 144 + 12(72 - p) = 12p at 66. So behind the entry at 72 the account
    // has 720 and needs 864: 4 * 144 / 72 = 8 are bought back there. That pays the fee
    // once more, and the four left reach 576 + 4(72 - p) = 4p at 108.
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the price at
    // which the account's look finds the shortage: an open, a corner of the way, a close,
    // a tick, the price of a fill."
    // expectation corrected: no call and 66 to the end -> 8 at 72 and then 108, because
    // the account no longer waits for the low to look.
    ok &= check("opposed", -12, 1, 144, 66, 8, 108);
    return ok ? 0 : 1;
}
