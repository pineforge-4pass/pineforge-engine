// SPDX-License-Identifier: Apache-2.0
// Pure-kernel native strategy exercising market entries, pyramiding, limit/stop
// reductions, reversal, limit add, stop-limit reduction and flatten under
// --native-config without any Pine source-layer dependency.
#include <pineforge/native_module.hpp>
#include "native_live_replay_observer.hpp"

#include <limits>
#include <optional>
#include <string>

namespace {

namespace no = pineforge::native_order;

// Any finite number is a price. A limit at infinity is refused.
constexpr double kNoPrice = std::numeric_limits<double>::infinity();

class ReplayNativeStrategy : public pineforge::NativeStrategyHost {
    int bars_ = 0;
    bool lifecycle_mode_ = false;
    std::optional<no::RequestHandle> lc_limit_;
    std::optional<no::RequestHandle> lc_cancel_target_;

    void on_native_run_begin() override {
        bars_ = 0;
        lc_limit_.reset();
        lc_cancel_target_.reset();
        const auto st = native_state();
        lifecycle_mode_ =
            (st.spec != nullptr &&
             st.spec->identity.session_key.string().rfind("replay-oe-lifecycle-", 0) == 0);
    }

    void on_native_applied(const no::ExecutionAppliedEvent& ev,
                           const pineforge::NativeDecisionContext&) override {
        if (!lifecycle_mode_ || !ev.definition ||
            ev.definition->request.label != "lc-parent" || !lc_cancel_target_) {
            return;
        }
        no::Request bad_sub{no::Transact{1.0}, "lc-sub-rej", "submit-reject-at-fill"};
        bad_sub.trigger = no::Limit{kNoPrice};
        (void)submit(bad_sub);

        no::Request bad_rep{no::Transact{1.0}, "lc-rep-rej", "replace-reject-at-fill"};
        bad_rep.trigger = no::Limit{kNoPrice};
        (void)replace(*lc_cancel_target_, bad_rep);

        (void)cancel(*lc_cancel_target_);
        lc_cancel_target_.reset();
    }

    void run_lifecycle_bar(const pineforge::Bar&) {
        const int phase = bars_ % 12;
        if (phase == 1) {
            (void)submit_market({no::Flatten{}, "lc-noop", "flatten-while-flat"});
            const auto ent = submit_market({no::Transact{2.0}, "lc-parent", "anchored-parent"});
            if (ent.handle) {
                const std::uint64_t group_id = static_cast<std::uint64_t>(bars_) + 100u;
                no::Request tp{no::Reduce{no::OwnerOpenedUnits{}}, "lc-anc-tp", "anchored-tp"};
                tp.trigger = no::Limit{0.0};
                tp.owner = no::WaitForApplied{
                    *ent.handle, no::NativeArmVisibility::PendingUntilArmed,
                    no::NativeArmFirstMatch::AfterArmPrint, no::NativeArmScope::OwnerLot};
                tp.group = no::Member{group_id, 1, no::GroupEffect::Cancel};
                tp.anchor = no::FromOwnerFill{20.0, true, no::NativeAnchorRounding::Directional};
                (void)submit(tp);

                no::Request sl{no::Reduce{no::OwnerOpenedUnits{}}, "lc-anc-sl", "anchored-sl"};
                sl.trigger = no::Stop{0.0};
                sl.owner = no::WaitForApplied{
                    *ent.handle, no::NativeArmVisibility::PendingUntilArmed,
                    no::NativeArmFirstMatch::AfterArmPrint, no::NativeArmScope::OwnerLot};
                sl.group = no::Member{group_id, 2, no::GroupEffect::Cancel};
                sl.anchor = no::FromOwnerFill{-20.0, true, no::NativeAnchorRounding::Directional};
                (void)submit(sl);
            }
            no::Request resting{no::Transact{1.0}, "lc-rep-lim", "resting-limit"};
            resting.trigger = no::Limit{50.0};
            lc_limit_ = submit(resting).handle;

            no::Request target{no::Transact{1.0}, "lc-app-target", "fill-point-target"};
            target.trigger = no::Limit{45.0};
            lc_cancel_target_ = submit(target).handle;
        } else if (phase == 3) {
            if (lc_limit_) {
                no::Request rep_req{no::Transact{1.0}, "lc-rep-lim", "replaced-limit"};
                rep_req.trigger = no::Limit{52.0};
                const auto rep = replace(*lc_limit_, rep_req);
                if (rep.successor) lc_limit_ = rep.successor;
            }
        } else if (phase == 4) {
            (void)submit_market({no::Transact{10.0}, "lc-cap-rej", "exceeds-max-units"});
        } else if (phase == 6) {
            (void)submit_market({no::Transact{-3.0}, "lc-rev-short", "reverse-short"});
        } else if (phase == 9) {
            (void)cancel_all();
            lc_limit_.reset();
            lc_cancel_target_.reset();
            if (physical_position().signed_units != 0.0) {
                (void)submit_market({no::Flatten{}, "lc-flat", "flatten-all"});
            }
        }
    }

    void on_native_bar(const pineforge::Bar& bar,
                       const pineforge::NativeDecisionContext&) override {
        ++bars_;
        if (lifecycle_mode_) {
            run_lifecycle_bar(bar);
        } else {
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

PF_API int pf_replay_step_snapshot(void* state, std::uint64_t* last_ordinal,
                                   std::int64_t* step_bar, std::int64_t* decision_floor) {
    return pineforge::live::replay_observer::step_snapshot(state, last_ordinal, step_bar,
                                                           decision_floor);
}

PF_API int pf_replay_export_order_events(
        void* state, const char* path,
        const pineforge::live::replay_observer::OrderEventStep* steps,
        std::size_t step_count, int use_steps) {
    return pineforge::live::replay_observer::export_order_events(
        state, path, steps, step_count, use_steps != 0);
}

}  // extern "C"
