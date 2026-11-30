// SPDX-License-Identifier: Apache-2.0
// Pure-kernel native strategy exercising market entries, pyramiding, limit/stop
// reductions, reversal, limit add, stop-limit reduction and flatten under
// --native-config without any Pine source-layer dependency.
#include <pineforge/native_module.hpp>
#include "native_live_replay_observer.hpp"

namespace {

namespace no = pineforge::native_order;

class ReplayNativeStrategy : public pineforge::NativeStrategyHost {
    int bars_ = 0;

    void on_native_run_begin() override { bars_ = 0; }

    void on_native_bar(const pineforge::Bar& bar,
                       const pineforge::NativeDecisionContext&) override {
        ++bars_;
        const int phase = bars_ % 12;
        if (phase == 1) {
            (void)submit_market({no::Transact{2.0}, "nat-L1", "open-long"});
        } else if (phase == 2) {
            (void)submit_market({no::Transact{1.0}, "nat-L2", "add-long"});
            no::Request tp{no::Reduce{no::ExplicitUnits{1.0}}, "nat-tp", "limit-tp"};
            tp.trigger = no::Limit{bar.close + 2.0};
            (void)submit(tp);
            no::Request sl{no::Reduce{no::ExplicitUnits{1.0}}, "nat-sl", "stop-sl"};
            sl.trigger = no::Stop{bar.close - 2.0};
            (void)submit(sl);
        } else if (phase == 5) {
            (void)submit_market({no::Transact{-4.0}, "nat-S1", "rev-short"});
        } else if (phase == 7) {
            no::Request add_short{no::Transact{-1.0}, "nat-S2", "lim-short"};
            add_short.trigger = no::Limit{bar.close + 0.5};
            (void)submit(add_short);
        } else if (phase == 8) {
            no::Request cover{no::Reduce{no::ExplicitUnits{1.0}}, "nat-stplim",
                              "stop-limit-cover"};
            cover.trigger = no::StopLimit{bar.close + 1.0, bar.close + 1.5};
            (void)submit(cover);
        } else if (phase == 10) {
            (void)cancel_all();
            if (physical_position().signed_units != 0.0) {
                (void)submit_market({pineforge::execution::Flatten{}, "nat-flat", "flatten-all"});
            }
        }
        update_equity_extremes();
        record_equity_point(bar.timestamp);
    }
};

}  // namespace

PINEFORGE_EXPORT_NATIVE_STRATEGY(ReplayNativeStrategy);

extern "C" {

PF_API int pf_replay_retain_events(void* state) {
    // strategy_configure_native_v1 already retains NativeEventRetention::Full.
    return state ? 0 : -1;
}

PF_API int pf_replay_export_fills(void* state, const char* path) {
    return pineforge::live::replay_observer::export_fills(state, path);
}

}  // extern "C"
