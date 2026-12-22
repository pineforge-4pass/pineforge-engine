#include "l4c_native_route_guard.hpp"
#include "../src/source/order_link_run.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"

#include <pineforge/compat/pine/exit_activation.hpp>
#include <pineforge/pending_order_mirror.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// The public v2 prefix from 14abc365:include/pineforge/pending_order_mirror.hpp.
// Declare it and check it from one list, independent of the live header.
namespace frozen_v2 {
using Text = char[64];

#define PF_V2_TEXT(F, name) \
    F(Text, name) \
    F(uint8_t, name##_truncated) \
    F(uint64_t, name##_hash64)

#define PF_V2_ORDER(F) \
    F(uint32_t, struct_version) \
    F(uint32_t, size) \
    PF_V2_TEXT(F, id) \
    PF_V2_TEXT(F, from_entry) \
    F(int32_t, type) \
    F(uint8_t, is_long) \
    F(double, limit_price) \
    F(double, stop_price) \
    F(double, trail_points) \
    F(double, trail_price) \
    F(double, trail_offset) \
    F(double, profit_ticks) \
    F(double, loss_ticks) \
    F(double, qty) \
    F(int32_t, qty_type) \
    F(double, qty_percent) \
    PF_V2_TEXT(F, oca_name) \
    F(int32_t, oca_type) \
    F(int32_t, created_bar) \
    F(int64_t, created_seq) \
    F(uint64_t, incarnation) \
    F(uint8_t, created_by_same_id_replacement) \
    F(uint64_t, replaced_default_market_incarnation) \
    F(uint8_t, declined_by_replaced_short_market) \
    F(uint64_t, replaced_exit_order_incarnation) \
    F(uint64_t, recreated_after_named_cancelled_entry_incarnation) \
    F(uint64_t, named_cancel_surviving_exit_incarnation) \
    F(uint8_t, stop_limit_activated) \
    F(uint8_t, coof_suppress_stop_on_entry_bar) \
    F(uint8_t, coof_suppress_limit_on_entry_bar) \
    F(uint8_t, created_during_coof_recalc) \
    F(uint8_t, coof_born_at_close_recalc) \
    F(uint8_t, coof_born_mid_bar) \
    F(int32_t, coof_cascade_seg_i) \
    F(uint8_t, coof_cascade_inflight_fires) \
    F(int32_t, created_position_side) \
    F(int64_t, created_position_cycle_seq) \
    F(uint8_t, created_after_position_close_in_bar) \
    F(uint8_t, over_pyramiding_cap_at_placement) \
    F(int32_t, same_id_stop_deferred_close_all_bar) \
    F(uint64_t, same_id_stop_deferred_close_all_incarnation) \
    F(uint8_t, reverses_same_bar_market_from_flat) \
    F(uint8_t, paired_flat_market_candidate) \
    F(double, paired_flat_market_own_qty) \
    F(double, paired_flat_market_signal_close) \
    F(double, paired_flat_market_signal_equity) \
    F(double, paired_flat_market_signal_margin_pct) \
    F(double, paired_flat_market_signal_pointvalue) \
    F(double, paired_flat_market_signal_fx) \
    F(int64_t, paired_flat_market_peer_seq) \
    F(double, paired_flat_market_transaction_qty) \
    F(uint8_t, default_flat_market_gross_candidate) \
    F(double, tv_carry_qty) \
    F(double, frozen_default_qty) \
    F(double, default_stop_placement_qty) \
    F(double, default_stop_placement_equity) \
    F(double, default_stop_placement_signal_close) \
    F(double, default_stop_sizing_price) \
    F(double, sizing_equity) \
    F(double, sizing_price) \
    F(double, sizing_fx) \
    F(double, sizing_mark)

#define PF_V2_PLACEMENT(F) \
    F(uint8_t, opening_affordability_exemption_candidate) \
    F(uint8_t, explicit_flat_admission_candidate) \
    F(double, explicit_placement_equity) \
    F(double, explicit_slipped_signal_close) \
    F(double, affordability_placement_equity) \
    F(double, affordability_signal_price) \
    F(double, affordability_held_qty) \
    F(uint8_t, affordability_close_only) \
    F(uint8_t, rounded_signal_cost_close_only) \
    F(int32_t, signal_close_mc_bar) \
    F(uint64_t, signal_close_mc_entry_incarnation) \
    F(uint64_t, signal_close_mc_fill_seq) \
    F(double, signal_close_mc_remaining_qty) \
    PF_V2_TEXT(F, comment) \
    F(uint8_t, requested_partial) \
    F(uint8_t, full_percent_exit_request) \
    F(uint8_t, pooc_global_full_exit_dynamic_qty) \
    F(uint8_t, pooc_global_full_exit_tracks_bound_adds) \
    F(uint8_t, pooc_global_full_exit_bound_add) \
    F(uint8_t, created_while_in_position) \
    F(uint8_t, sbmt_member) \
    F(double, sbmt_own_qty) \
    F(double, sbmt_tx_qty) \
    F(uint8_t, sbmt_kept_over_cap) \
    F(double, sbmt_close_qty) \
    F(uint8_t, sbmt_close_buy) \
    F(uint8_t, suppress_as_declined_reversal_close) \
    F(uint8_t, dormant_bracket) \
    F(uint8_t, dormant_reissue_pending) \
    F(double, dormant_original_stop_price) \
    F(int32_t, dormant_hold_bar) \
    F(int32_t, dormant_reversal_kill_bar) \
    F(double, dormant_trail_best) \
    F(double, dormant_trail_best_start) \
    F(uint8_t, dormant_trail_leg_dead) \
    F(double, suppressed_close_consumed_ledger_qty) \
    F(double, suppressed_close_retired_ledger_qty) \
    F(int32_t, short_seed_collision_role) \
    F(uint64_t, replaced_order_incarnation) \
    F(int64_t, birth_timestamp) \
    F(int32_t, birth_cause) \
    F(int32_t, birth_bar) \
    F(int32_t, birth_cursor_domain) \
    F(int32_t, birth_cursor_position) \
    F(int32_t, birth_cursor_index) \
    F(int32_t, birth_cursor_count) \
    F(double, birth_cursor_price) \
    F(uint64_t, birth_first_fill) \
    F(uint64_t, birth_last_fill) \
    F(uint64_t, birth_evaluation_ordinal) \
    F(int32_t, pine_birth_reach) \
    F(uint64_t, quantity_intent_kind) \
    F(double, quantity_intent_units) \
    F(double, quantity_intent_numerator) \
    F(double, quantity_intent_denominator) \
    F(uint8_t, quantity_reservation_present) \
    F(double, quantity_reservation_units) \
    F(double, quantity_reservation_basis_units)

#define PF_V2_ACTIVATION(F) \
    F(int64_t, leg_activation_owner_cycle) \
    F(uint8_t, leg_activation_present) \
    F(int64_t, leg_activation_stop_first_bar) \
    F(int64_t, leg_activation_limit_first_bar) \
    F(int64_t, pine_exit_activation_owner_cycle_at_birth) \
    F(uint8_t, pine_exit_activation_present) \
    F(int32_t, pine_exit_activation_entry_bar_at_birth) \
    F(int32_t, pine_exit_activation_direction_at_birth) \
    F(double, pine_exit_activation_cursor_price_at_birth) \
    F(double, pine_exit_activation_stop_level_at_birth) \
    F(double, pine_exit_activation_limit_level_at_birth) \
    F(uint8_t, pine_exit_activation_limit_continuation_present) \
    F(int32_t, pine_exit_activation_limit_continuation_cause) \
    F(uint64_t, pine_exit_activation_limit_continuation_fill) \
    F(int64_t, reservation_expansion_position_cycle) \
    F(uint8_t, reservation_expansion_present) \
    F(int32_t, reservation_expansion_side) \
    F(uint8_t, reservation_expansion_first_later_admission_present) \
    F(uint64_t, reservation_expansion_first_later_admission) \
    F(uint8_t, reservation_growth_source_present) \
    F(uint64_t, reservation_growth_source_reservation_owner) \
    F(uint64_t, pine_frozen_market_instruction_kind) \
    F(double, pine_frozen_market_instruction_own_units) \
    F(double, pine_frozen_market_instruction_transaction_units) \
    PF_V2_TEXT(F, pine_frozen_market_instruction_target_id)

#define PF_V2_DEFINITION(F, prefix) \
    F(uint64_t, prefix##_incarnation) \
    F(uint64_t, prefix##_revision) \
    F(uint8_t, prefix##_value_present) \
    F(double, prefix##_limit_price) \
    F(double, prefix##_stop_price) \
    F(double, prefix##_trail_points) \
    F(double, prefix##_trail_price) \
    F(double, prefix##_trail_offset) \
    F(double, prefix##_profit_ticks) \
    F(double, prefix##_loss_ticks)

#define PF_V2_EVENT(F, prefix) \
    F(uint64_t, prefix##_event) \
    F(int64_t, prefix##_bar) \
    F(uint32_t, prefix##_domain) \
    F(uint32_t, prefix##_phase)

#define PF_V2_RETIREMENT(F, n) \
    F(uint64_t, legs_generation##n) \
    F(uint8_t, legs_retirement##n##_present) \
    F(uint64_t, legs_retirement##n##_generation) \
    PF_V2_EVENT(F, legs_retirement##n##_cause)

#define PF_V2_ITEMS(F, prefix) \
    F(uint32_t, prefix##_count) \
    F(uint32_t, prefix##_item0) \
    F(uint32_t, prefix##_item1) \
    F(uint32_t, prefix##_item2)

#define PF_V2_REQUEST(F, prefix) \
    PF_V2_EVENT(F, prefix##_requested) \
    F(uint64_t, prefix##_target_incarnation) \
    F(int64_t, prefix##_target_owner) \
    F(uint64_t, prefix##_revision)

#define PF_V2_WINDOW(F, prefix) \
    F(uint8_t, prefix##_present) \
    PF_V2_EVENT(F, prefix##_excluded) \
    F(double, prefix##_best) \
    F(double, prefix##_prefix)

#define PF_V2_LEGS(F) \
    F(uint64_t, legs_target_incarnation) \
    F(int64_t, legs_target_owner) \
    F(uint64_t, legs_revision) \
    PF_V2_DEFINITION(F, legs_definition) \
    PF_V2_RETIREMENT(F, 0) \
    PF_V2_RETIREMENT(F, 1) \
    PF_V2_RETIREMENT(F, 2) \
    F(uint8_t, legs_suspension_present) \
    PF_V2_EVENT(F, legs_suspension_cause) \
    PF_V2_ITEMS(F, legs_suspension_legs) \
    F(uint8_t, legs_suspension_hold_present) \
    PF_V2_REQUEST(F, legs_suspension_hold) \
    F(uint8_t, legs_suspension_revival_definition_present) \
    PF_V2_DEFINITION(F, legs_suspension_revival_definition) \
    F(uint8_t, legs_suspension_replacement_present) \
    F(uint64_t, legs_suspension_replacement_queue_predecessor) \
    PF_V2_DEFINITION(F, legs_suspension_replacement_revival_definition) \
    PF_V2_REQUEST(F, legs_suspension_replacement_release) \
    PF_V2_WINDOW(F, legs_suspension_window) \
    F(uint8_t, legs_last_present) \
    F(uint64_t, legs_last_target_incarnation) \
    F(int64_t, legs_last_target_owner) \
    F(uint64_t, legs_last_expected_revision) \
    PF_V2_EVENT(F, legs_last_cause) \
    F(uint32_t, legs_last_operation) \
    F(int64_t, legs_last_bind_owner) \
    PF_V2_ITEMS(F, legs_last_suspend_legs) \
    F(uint8_t, legs_last_suspend_hold_present) \
    PF_V2_REQUEST(F, legs_last_suspend_hold) \
    PF_V2_WINDOW(F, legs_last_suspend_window) \
    PF_V2_ITEMS(F, legs_last_suspend_retire) \
    F(uint64_t, legs_last_stage_queue_predecessor) \
    PF_V2_DEFINITION(F, legs_last_stage_revival_definition) \
    PF_V2_REQUEST(F, legs_last_stage_release) \
    PF_V2_ITEMS(F, legs_last_restore_legs) \
    PF_V2_EVENT(F, legs_last_complete_completed) \
    F(uint8_t, legs_last_complete_requested_present) \
    PF_V2_REQUEST(F, legs_last_complete_requested) \
    F(double, legs_last_observe_high) \
    F(double, legs_last_observe_low) \
    F(int32_t, legs_last_observe_direction) \
    F(uint32_t, legs_last_observe_fold) \
    PF_V2_ITEMS(F, legs_last_cancel_legs)

#define PF_V2_ADMISSION(F) \
    F(uint64_t, market_admission_observation_present) \
    F(uint64_t, market_admission_observation_command) \
    F(int64_t, market_admission_observation_kind) \
    F(int64_t, market_admission_observation_birth_cause) \
    F(int64_t, market_admission_observation_birth_bar) \
    F(int64_t, market_admission_observation_birth_timestamp) \
    F(int64_t, market_admission_observation_birth_cursor_domain) \
    F(int64_t, market_admission_observation_birth_cursor_position) \
    F(int64_t, market_admission_observation_birth_cursor_index) \
    F(int64_t, market_admission_observation_birth_cursor_count) \
    F(double, market_admission_observation_birth_cursor_price) \
    F(uint64_t, market_admission_observation_birth_first_fill) \
    F(uint64_t, market_admission_observation_birth_last_fill) \
    F(uint64_t, market_admission_observation_birth_evaluation_ordinal) \
    PF_V2_TEXT(F, market_admission_observation_id) \
    F(double, market_admission_observation_requested_quantity) \
    F(int64_t, market_admission_observation_quantity_type) \
    F(uint64_t, market_admission_observation_buy) \
    F(double, market_admission_observation_prices_limit) \
    F(double, market_admission_observation_prices_stop) \
    PF_V2_TEXT(F, market_admission_observation_oca_name) \
    F(int64_t, market_admission_observation_oca_type) \
    F(uint64_t, market_admission_observation_configuration_process_on_close) \
    F(uint64_t, market_admission_observation_configuration_calc_on_fills) \
    F(uint64_t, market_admission_observation_configuration_magnifier) \
    F(uint64_t, market_admission_observation_configuration_fill_recalculation) \
    F(uint64_t, market_admission_observation_configuration_scheduler) \
    F(int64_t, market_admission_observation_configuration_slippage) \
    F(int64_t, market_admission_observation_configuration_pyramiding) \
    F(int64_t, market_admission_observation_configuration_default_quantity_type) \
    F(double, market_admission_observation_configuration_default_quantity_value) \
    F(double, market_admission_observation_configuration_long_margin) \
    F(double, market_admission_observation_configuration_short_margin) \
    F(double, market_admission_observation_configuration_commission_value) \
    F(int64_t, market_admission_observation_configuration_commission_type) \
    F(double, market_admission_observation_configuration_pointvalue) \
    F(double, market_admission_observation_configuration_fx) \
    F(double, market_admission_observation_configuration_quantity_step) \
    F(double, market_admission_observation_configuration_mintick) \
    F(int64_t, market_admission_observation_configuration_risk_direction) \
    F(int64_t, market_admission_observation_configuration_loss_days_limit) \
    F(double, market_admission_observation_configuration_drawdown_limit) \
    F(double, market_admission_observation_configuration_intraday_loss_limit) \
    F(double, market_admission_observation_configuration_position_limit) \
    F(uint64_t, market_admission_observation_configuration_fill_cap_active) \
    F(uint64_t, market_admission_observation_configuration_risk_halted) \
    F(int64_t, market_admission_observation_bar) \
    F(int64_t, market_admission_observation_placement_side) \
    F(int64_t, market_admission_observation_placement_cycle) \
    F(double, market_admission_observation_prior_close_quantity) \
    F(double, market_admission_observation_held_quantity) \
    F(int64_t, market_admission_observation_held_entries) \
    F(double, market_admission_observation_realized_equity) \
    F(double, market_admission_observation_placement_equity) \
    F(double, market_admission_observation_signal_close) \
    F(double, market_admission_observation_quantized_fixed_quantity) \
    F(uint64_t, market_admission_observation_original_sizing_present) \
    F(double, market_admission_observation_original_sizing_quantity) \
    F(double, market_admission_observation_original_sizing_equity) \
    F(double, market_admission_observation_original_sizing_price) \
    F(double, market_admission_observation_original_sizing_mark) \
    F(double, market_admission_observation_original_sizing_fx) \
    F(double, market_admission_observation_explicit_equity) \
    F(double, market_admission_observation_explicit_price)

#define PF_V2_FIELDS(F) \
    PF_V2_ORDER(F) \
    PF_V2_PLACEMENT(F) \
    PF_V2_ACTIVATION(F) \
    PF_V2_LEGS(F) \
    PF_V2_ADMISSION(F) \
    F(uint64_t, market_admission_review_present) \
    F(uint64_t, market_admission_review_sequence) \
    F(int64_t, market_admission_review_checkpoint) \
    F(int64_t, market_admission_review_bar) \
    F(uint64_t, market_admission_sizing_revision_present) \
    F(uint64_t, market_admission_sizing_revision_sequence) \
    F(uint64_t, market_admission_sizing_revision_cause_fill) \
    F(int64_t, market_admission_sizing_revision_bar) \
    F(uint64_t, market_admission_review_target_command) \
    F(uint64_t, market_admission_sizing_revision_target_command) \
    F(int32_t, cancellation_cause) \
    F(int32_t, cancellation_state) \
    F(int32_t, cancellation_close_claim_release) \
    F(uint64_t, cancellation_source_incarnation) \
    F(int64_t, cancellation_source_sequence) \
    F(uint64_t, cancellation_target_incarnation) \
    F(int64_t, cancellation_target_owner) \
    F(uint64_t, cancellation_target_revision) \
    F(double, cancellation_close_claim_consumed) \
    F(double, cancellation_close_claim_retired)

#define PF_V2_DECLARE(type, name) type name;
struct PendingOrderPrefix {
    PF_V2_FIELDS(PF_V2_DECLARE)
};
#undef PF_V2_DECLARE

#define PF_V2_COUNT(type, name) + 1
static_assert(0 PF_V2_FIELDS(PF_V2_COUNT) == 406, "include every v2 field");
#undef PF_V2_COUNT

#define PF_V2_FIELD(type, name) \
    static_assert(offsetof(pf_pending_order_v1_t, name) == offsetof(PendingOrderPrefix, name) \
                  && sizeof(pf_pending_order_v1_t::name) == sizeof(PendingOrderPrefix::name), \
                  "preserve the v2 offset and size of " #name);
PF_V2_FIELDS(PF_V2_FIELD)
#undef PF_V2_FIELD
static_assert(sizeof(pf_pending_order_v1_t) >= sizeof(PendingOrderPrefix), "append after the v2 layout");

#undef PF_V2_FIELDS
#undef PF_V2_ADMISSION
#undef PF_V2_LEGS
#undef PF_V2_WINDOW
#undef PF_V2_REQUEST
#undef PF_V2_ITEMS
#undef PF_V2_RETIREMENT
#undef PF_V2_EVENT
#undef PF_V2_DEFINITION
#undef PF_V2_ACTIVATION
#undef PF_V2_PLACEMENT
#undef PF_V2_ORDER
#undef PF_V2_TEXT
} // namespace frozen_v2

using namespace pineforge;
using namespace pineforge::compat::pine;

namespace pineforge::source {
struct OrderLinkTest {
    static const auto& run(const OrderLink& link) { return *link.run_; }
};
}

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)
constexpr double na = std::numeric_limits<double>::quiet_NaN();

void activation_bounds_contract() {
    ExitLegActivation activation;
    CHECK(!activation.bounds().has_value());
    CHECK(activation.stop_ready(1, 0));
    CHECK(activation.limit_ready(1, 0));
    activation.bind({7, 3, 5});
    CHECK(activation.bounds().has_value());
    CHECK(activation.bounds()->position_cycle == 7
          && activation.bounds()->stop_first_bar == 3
          && activation.bounds()->limit_first_bar == 5);
    CHECK(!activation.stop_ready(7, 2) && activation.stop_ready(7, 3)
          && activation.stop_ready(7, 6));
    CHECK(!activation.stop_ready(8, 6));
    CHECK(!activation.limit_ready(7, 4) && activation.limit_ready(7, 5)
          && activation.limit_ready(7, 8));
    CHECK(!activation.limit_ready(8, 8));
    activation.unbind();
    CHECK(!activation.bounds().has_value());
    CHECK(activation.stop_ready(99, 0));
    CHECK(activation.limit_ready(99, 0));
    CHECK(activation.stop_ready(1, 0) && activation.limit_ready(1, 0));
    bool rejected = false;
    try { activation.bind({0, 1, 1}); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    rejected = false;
    try { activation.bind({1, -1, 1}); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    rejected = false;
    try { activation.bind({1, 1, -1}); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
}

class Route final : public pineforge::source::PineStrategyHost {
public:
    explicit Route(bool long_side) : long_side_(long_side) {
        initial_capital_ = 100000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1;
        margin_long_ = margin_short_ = 0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", long_side_, na, na, 1);
        if (bar_index_ == 1) {
            strategy_exit("X", "E", na, long_side_ ? 95 : 105);
            pending = l4c_pending_orders();
        }
    }
    bool long_side_;
    std::vector<pineforge::source::L4cPendingOrder> pending;
};

void public_projection_contract() {
    for (const bool long_side : {false, true}) {
        Route route(long_side);
        const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                            {100,106,94,100,1,120000}};
        route.run(bars, 3);
        CHECK(route.last_error().empty());
        CHECK(route.pending.size() == 1);
        if (route.pending.size() == 1) {
            const auto& pending = route.pending.front();
            CHECK(pending.id == "X");
            CHECK(pending.from_entry == "E");
            CHECK(!pending.leg_activation.bounds().has_value());
            CHECK(pending.stop_price == (long_side ? 95 : 105));
            CHECK(pending.type == pineforge::source::L4cOrderType::EXIT);
        }
        CHECK(route.trade_count() == 1);
        if (route.trade_count() == 1) CHECK(route.get_trade(0).exit_id == "X");
    }
}

const pineforge::source::L4cPendingOrder* find_exit(
        const std::vector<pineforge::source::L4cPendingOrder>& orders) {
    for (const auto& order : orders)
        if (order.id == "X") return &order;
    return nullptr;
}

// The mirror has no activation receipt. Match the working stop to the
// first lot's native opening, even after a partial close or a second add.
class BracketHost : public pineforge::source::PineStrategyHost {
protected:
    const auto& book() const { return source::OrderLinkTest::run(link_).machine; }

    const order_machine::Exit* first_exit() const {
        if (book().lots().empty()) return nullptr;
        for (const auto& exit : book().lots().front().exits)
            if (exit.terms.key == "X" && exit.scope.id == "A") return &exit;
        return nullptr;
    }

    void check_bound(std::int64_t cycle, int first_bar) const {
        const auto* x = first_exit();
        CHECK(x && x->number && !x->asleep && x->made > 0);
        const auto lots = native_open_lots(na);
        CHECK(x && !lots.empty() && lots.front().entry_label == "A"
              && source::OrderLinkTest::run(link_).openings.at(book().lots().front().number).number
                     == lots.front().entry_incarnation);
        CHECK(!lots.empty() && lots.front().cycle == cycle && cycle > 0);
        CHECK(!lots.empty() && lots.front().entry_bar_index == first_bar);
        CHECK(x && x->work.size() == 2 && x->work[1].kind == order_machine::Price::Stop
              && x->work[1].place && x->work[1].steps == x->made && x->work[1].level == 90);
    }
};

class RetainedExit final : public BracketHost {
public:
    RetainedExit() {
        initial_capital_ = 100000;
        commission_value_ = 0;
        margin_long_ = margin_short_ = 0;
        pyramiding_ = 10;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_exit("X", "A", 120, 90);
            // With no A the call is nothing. Once A is pending the exit
            // waits for its opening, still without a lot (rules :105).
            CHECK(!find_exit(l4c_pending_orders()) && book().cover().empty());
            strategy_order("A", true, 1);
            strategy_exit("X", "A", 120, 90);
            const auto* x = find_exit(l4c_pending_orders());
            CHECK(x && !x->leg_activation.bounds());
            CHECK(book().cover().size() == 1 && book().cover().front().waiting && !first_exit());
        }
        if (bar_index_ == 1) {
            check_bound(position_cycle_seq(), bar_index_);
        }
    }
};

class BracketBook final : public BracketHost {
public:
    BracketBook() {
        initial_capital_ = 100000;
        commission_value_ = 0;
        margin_long_ = margin_short_ = 0;
        pyramiding_ = 10;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_order("A", true, 1);
        if (bar_index_ == 1) {
            strategy_exit("X", "A", 120, 90);
            cycle_ = position_cycle_seq();
            check_bound(cycle_, 1);
            const auto* x = find_exit(l4c_pending_orders());
            CHECK(x && !x->pine_exit_activation.evidence());
            strategy_order("A", true, 1);
        }
        if (bar_index_ == 2) {
            CHECK(physical_position().signed_units == 2 && position_cycle_seq() == cycle_);
            strategy_close("A", "", 0.5);
        }
        if (bar_index_ == 3) {
            CHECK(physical_position().signed_units == 1.5 && position_cycle_seq() == cycle_);
            const auto* old = first_exit();
            CHECK(old && old->cover && old->number && old->work.size() == 2);
            const auto before = old ? old->cover : 0;
            const auto reservation = old ? old->number : 0;
            const auto stop = old && old->work.size() == 2 ? old->work[1].place : 0;
            CHECK(book().cover().size() == 1 && book().cover().front().number == before);
            strategy_exit("X", "A", 120, 90);
            // A new call replaces the one cover. Its identical stop keeps
            // the old lot reservation and queue place (rules :121-122).
            const auto* x = first_exit();
            CHECK(x && x->cover != before && book().cover().size() == 1
                  && book().cover().front().number == x->cover && x->number == reservation);
            CHECK(x && x->work.size() == 2 && x->work[1].place == stop);
            check_bound(cycle_, 1);
            strategy_cancel("X");
            CHECK(!first_exit() && book().cover().empty());
            strategy_exit("X", "A", 120, 90);
            x = first_exit();
            CHECK(x && x->number != reservation && x->work.size() == 2 && x->work[1].place != stop);
        }
    }
private:
    std::int64_t cycle_ = 0;
};

// Ported from tests/test_exit_leg_activation.cpp:309.
void native_values_and_connected_constraints() {
    ExitLegActivation activation;
    activation.bind({7, 3, 5});
    bool refused = false;
    try { activation.bind({0, 1, 1}); } catch (const std::invalid_argument&) { refused = true; }
    CHECK(refused && activation.bounds().has_value() && activation.bounds()->position_cycle == 7);
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                        {100,100,100,100,1,120000}, {100,100,100,100,1,180000}};
    RetainedExit retained;
    retained.run(bars, 2);
    CHECK(retained.last_error().empty());
    BracketBook book;
    book.run(bars, 4);
    CHECK(book.last_error().empty());
}

// Ported from tests/test_exit_leg_activation.cpp:347.
void original_policy_evidence_survives_new_owner_side() {
    bool invalid = false;
    try { (void)PineExitActivationPolicy({1, 1, 0, 100, 110, na, std::nullopt}); }
    catch (const std::invalid_argument&) { invalid = true; }
    CHECK(invalid);
    PineExitActivationPolicy policy({1, 1, 1, 100, 110, na, std::nullopt});
    // expectation corrected: held -> ready, because the round collects
    // all reached stops, including a stop past its level (rules :150).
    CHECK(!policy.holds_stop() && !policy.holds_limit());
    CHECK(policy.evidence()->position_cycle == 1 && policy.evidence()->stop_level == 110);
    PineExitActivationPolicy recross({1, 1, 1, 110, na, 105,
        compat::pine::LimitContinuation{compat::pine::LimitContinuationCause::FirstHighRecross, 9}});
    CHECK(!recross.holds_limit());
    PineExitActivationPolicy later({1, 1, 1, 110, na, 105,
        compat::pine::LimitContinuation{compat::pine::LimitContinuationCause::LaterSameOpen, 9}});
    CHECK(!later.holds_limit());
}
} // namespace

int main() {
    activation_bounds_contract();
    public_projection_contract();
    native_values_and_connected_constraints();
    original_policy_evidence_survives_new_owner_side();
    std::printf("exit leg activation: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
