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

    void on_margin_call(const no::MarginCallEvent& event) override {
        notices.push_back(event);
    }
};

bool check(const char* name, double size, double share, double fee,
           std::optional<double> level, double sale) {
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
    spec.margin = NativeMarginModel{0.25, 0.25, share, share, 4};

    // The nearer high comes first. Both orders cross 72 on the way
    // down. Opening costs 12 * 72 / 4 = 216 before fees. The first
    // look sees 864 before the ticket; the next pause is the low.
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
    if (host.level != level || host.native_liquidation_price() != level) {
        std::cerr << "FAIL " << name << ": liquidation price at entry or after the low\n";
        return false;
    }
    if (host.notices.size() != (sale ? 1u : 0u)) {
        std::cerr << "NOT COMPARED " << name << ": expected " << (sale ? 1 : 0)
                  << " calls, got " << host.notices.size() << '\n';
        return false;
    }
    if (sale) {
        const auto& call = host.notices.front();
        if (call.units != sale || call.fill_price != 56 || call.equity != 672 - fee
            || !(std::abs(call.required - 672) <= 1e-10)) {
            std::cerr << "FAIL " << name << ": expected sale of " << sale
                      << " at 56, got " << call.units << " at " << call.fill_price << '\n';
            return false;
        }
    }
    const auto lots = host.native_open_lots(60);
    if (lots.size() != (size == sale ? 0u : 1u)
        || (!lots.empty() && (lots.front().signed_units != size - sale
                              || lots.front().entry_price != 72))) {
        std::cerr << "FAIL " << name << ": expected " << size - sale << " left at 72\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Rules 17 and 21: equity = 12p - fee, requirement = 12p.
    // Parallel lines give no level. At 56, 672 - 528 = 144 missing:
    // sell 4 * floor(144 / 56) = 8, leaving 4. Multiplying first
    // would sell 10. A fee of 300 asks for 4 * 5 = 20, capped at 12.
    bool ok = check("parallel", 12, 1, 144, std::nullopt, 8);
    ok &= check("limited", 12, 1, 300, std::nullopt, 12);
    // One step below one still rounds to full cost at the low.
    ok &= check("adjacent", 12, std::nextafter(1.0, 0.0), 144, std::nullopt, 8);
    // Half: 12p - 144 = 6p at 24. Short: 864 - 144 + 12(72 - p)
    // = 12p at 66. After the entry fee the only pauses are 56 and 60.
    ok &= check("half", 12, 0.5, 144, 24, 0);
    ok &= check("opposed", -12, 1, 144, 66, 0);
    return ok ? 0 : 1;
}
