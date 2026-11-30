// SPDX-License-Identifier: Apache-2.0
// Native strategy module for #1165: enters on RTH hour 0 (09:30) and submits a
// market flatten on RTH hour 5 (14:30) that fills only when the trailing
// session-closed hour 6 (15:30-16:00) seals at strategy_stream_end.
#include <pineforge/native_module.hpp>

namespace {

class Issue1165LiveStreamEndStrategy : public pineforge::NativeStrategyHost {
    void on_native_bar(const pineforge::Bar& bar,
                       const pineforge::NativeDecisionContext& ctx) override {
        if (ctx.coordinate.interval_index == 0) {
            submit_market({pineforge::order_action::Transact{1.0}, "rth-open", "open-0930"});
        } else if (ctx.coordinate.interval_index == 5) {
            submit_market({pineforge::execution::Flatten{}, "rth-close", "close-tail"});
        }
        update_equity_extremes();
        record_equity_point(bar.timestamp);
    }
};

}  // namespace

PINEFORGE_EXPORT_NATIVE_STRATEGY(Issue1165LiveStreamEndStrategy);
