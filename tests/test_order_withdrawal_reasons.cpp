// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <variant>

namespace {
using namespace pineforge;
namespace no = native_order;

struct Orders final : source::PineStrategyHost {
    Orders() {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    double held = 0;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            no::Request parent{no::Transact{1}, "parent"};
            parent.trigger = no::Limit{90};
            const auto placed = submit(parent);
            if (!placed.handle) return;
            no::Request child{no::Reduce{no::ExplicitUnits{1}}, "child"};
            child.owner = no::WaitForApplied{*placed.handle};
            submit(child);
            cancel(*placed.handle);
            strategy_order("held", true, 1);
            return;
        }
        held = live_position_size();
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_order("peer", true, 1, 90, none, "pair", 1);
        strategy_order("target", true, 1, 91, none, "pair", 1);
        strategy_cancel("target");
        strategy_order("bulk", true, 1, 92);
        strategy_cancel_all();
        strategy_order("Close position order", false, 1, 110);
        strategy_close_all();
    }
};
}

int main() {
    Orders host;
    const Bar bars[] = {{100, 100, 100, 100, 10, 60000}, {100, 100, 100, 100, 10, 120000}};
    host.run(bars, 2, "1", "1");
    if (!host.last_error().empty() || host.held != 1) {
        std::cerr << "NOT COMPARED: error '" << host.last_error() << "'/'', held " << host.held << "/1\n";
        return 1;
    }
    const auto events = host.native_order_events(0);
    const auto check = [&](const char* label, no::CancelReason expected) {
        const no::AcceptedEvent* birth = nullptr;
        const no::CancelledEvent* end = nullptr;
        int accepts = 0, cancels = 0;
        for (const auto& row : events) {
            if (!row.command) continue;
            if (const auto* a = std::get_if<no::AcceptedEvent>(&*row.command); a && a->request().label == label) {
                birth = a;
                ++accepts;
            }
            if (const auto* c = std::get_if<no::CancelledEvent>(&*row.command); c && c->request().label == label) {
                end = c;
                ++cancels;
            }
        }
        if (accepts != 1 || cancels != 1) {
            std::cerr << "NOT COMPARED: " << label << " accepts " << accepts << "/1, cancels "
                      << cancels << "/1\n";
            return false;
        }
        if (birth->handle() != end->handle() || birth->ordinal >= end->ordinal) {
            std::cerr << "NOT COMPARED: " << label << " expected matching handles in order, accepted "
                      << birth->handle().incarnation << " at " << birth->ordinal << ", cancelled "
                      << end->handle().incarnation << " at " << end->ordinal << '\n';
            return false;
        }
        if (end->reason == expected) return true;
        std::cerr << "FAIL: " << label << " reason " << int(end->reason) << '/' << int(expected) << '\n';
        return false;
    };
    // Rule 8: only target was named; peer leaves solely through the cancel group.
    bool ok = check("peer", no::CancelReason::Group);
    ok &= check("target", no::CancelReason::User);
    // Rule 8: cancel_all explicitly selects every remaining order, here just bulk.
    ok &= check("bulk", no::CancelReason::User);
    // Rules 5d and 7: FIFO sells the one held unit under the limit's id.
    // The host's close replaces the ungrouped limit before it can trade.
    ok &= check("Close position order", no::CancelReason::User);
    // Only the parent was cancelled. Its waiting child can no longer arm.
    ok &= check("child", no::CancelReason::OwnerGone);
    return ok ? 0 : 1;
}
