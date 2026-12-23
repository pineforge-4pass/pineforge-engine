#pragma once

#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_native_host.hpp>

#include <cstdint>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#ifndef PINEFORGE_HAS_NATIVE_LOWERING_V1
#error "L4c native-route twins require the v17 native lowering surface"
#endif

// The twins below are read-only test projections over the public pending
// mirror.  They deliberately have no mutation or matching API: commands still
// enter through on_source_bar and NativeExecutionConsumer remains the sole
// execution owner.
namespace pineforge::source {

enum class L4cOrderType { MARKET = 0, ENTRY = 1, EXIT = 2, RAW_ORDER = 3 };

struct L4cLegActivationBounds {
    std::int64_t position_cycle = 0;
    std::int64_t stop_first_bar = 0;
    std::int64_t limit_first_bar = 0;
};

struct L4cLegActivation {
    std::optional<L4cLegActivationBounds> value{};
    const std::optional<L4cLegActivationBounds>& bounds() const noexcept { return value; }
};

struct L4cExitActivationEvidence {
    std::int64_t position_cycle = 0;
    int entry_bar = -1;
    int direction = 0;
    double cursor_price = std::numeric_limits<double>::quiet_NaN();
    double stop_level = std::numeric_limits<double>::quiet_NaN();
    double limit_level = std::numeric_limits<double>::quiet_NaN();
};

struct L4cExitActivation {
    bool hold_stop = false;
    bool hold_limit = false;
    std::optional<L4cExitActivationEvidence> value{};

    bool holds_stop() const noexcept { return hold_stop; }
    bool holds_limit() const noexcept { return hold_limit; }
    const std::optional<L4cExitActivationEvidence>& evidence() const noexcept { return value; }
};

struct L4cPendingOrder {
    std::string id{};
    std::string from_entry{};
    L4cOrderType type = L4cOrderType::MARKET;
    bool is_long = false;
    double limit_price = std::numeric_limits<double>::quiet_NaN();
    double stop_price = std::numeric_limits<double>::quiet_NaN();
    double trail_points = std::numeric_limits<double>::quiet_NaN();
    double trail_price = std::numeric_limits<double>::quiet_NaN();
    double trail_offset = std::numeric_limits<double>::quiet_NaN();
    double profit_ticks = std::numeric_limits<double>::quiet_NaN();
    double loss_ticks = std::numeric_limits<double>::quiet_NaN();
    double qty = std::numeric_limits<double>::quiet_NaN();
    int qty_type = -1;
    double qty_percent = std::numeric_limits<double>::quiet_NaN();
    std::string oca_name{};
    int oca_type = 0;
    int created_bar = -1;
    std::int64_t created_seq = 0;
    std::uint64_t incarnation = 0;
    std::uint64_t replaced_order_incarnation = 0;
    std::uint64_t recreated_after_named_cancelled_entry_incarnation = 0;
    std::uint64_t named_cancel_surviving_exit_incarnation = 0;
    PositionSide created_position_side = PositionSide::FLAT;
    std::int64_t created_position_cycle_seq = 0;
    bool stop_limit_activated = false;
    L4cLegActivation leg_activation{};
    L4cExitActivation pine_exit_activation{};
};

class L4cFixtureHost : public PineStrategyHost {
public:
    PineStrategyConfig& fixture_configuration() noexcept {
        return PineStrategyHost::fixture_configuration();
    }
    const PineStrategyConfig& fixture_configuration() const noexcept {
        return const_cast<L4cFixtureHost*>(this)->fixture_configuration();
    }

    const std::vector<L4cPendingOrder>& l4c_pending_orders() const {
        std::vector<L4cPendingOrder> result;
        const PendingIntentView& view = pending_intent_view();
        const int count = view.size();
        result.reserve(count > 0 ? static_cast<std::size_t>(count) : 0U);
        for (int index = 0; index < count; ++index) {
            pf_pending_order_v1_t row{};
            if (view.copy_v1(index, &row) != 0) continue;
            // The standing view includes orders without a native submission
            // receipt. A zero handle does not mean this row is staged.
            L4cPendingOrder projection;
            projection.id = row.id;
            projection.from_entry = row.from_entry;
            projection.type = row.type == static_cast<int>(L4cOrderType::ENTRY)
                    && !std::isfinite(row.limit_price) && !std::isfinite(row.stop_price)
                    && !std::isfinite(row.trail_points) && !std::isfinite(row.trail_price)
                    && !std::isfinite(row.trail_offset)
                ? L4cOrderType::MARKET : static_cast<L4cOrderType>(row.type);
            projection.is_long = row.is_long != 0U;
            projection.limit_price = row.limit_price;
            projection.stop_price = row.stop_price;
            projection.trail_points = row.trail_points;
            projection.trail_price = row.trail_price;
            projection.trail_offset = row.trail_offset;
            projection.profit_ticks = row.profit_ticks;
            projection.loss_ticks = row.loss_ticks;
            projection.qty = row.qty;
            projection.qty_type = row.qty_type;
            projection.qty_percent = row.qty_percent;
            projection.oca_name = row.oca_name;
            projection.oca_type = row.oca_type;
            projection.created_bar = row.created_bar;
            projection.created_seq = row.created_seq;
            projection.incarnation = row.incarnation;
            projection.replaced_order_incarnation = row.replaced_order_incarnation;
            projection.recreated_after_named_cancelled_entry_incarnation =
                row.recreated_after_named_cancelled_entry_incarnation;
            projection.named_cancel_surviving_exit_incarnation =
                row.named_cancel_surviving_exit_incarnation;
            projection.created_position_side = static_cast<PositionSide>(row.created_position_side);
            projection.created_position_cycle_seq = row.created_position_cycle_seq;
            projection.stop_limit_activated = row.stop_limit_activated != 0U;
            if (row.leg_activation_present != 0U) {
                projection.leg_activation.value = {row.leg_activation_owner_cycle,
                                                   static_cast<int>(row.leg_activation_stop_first_bar),
                                                   static_cast<int>(row.leg_activation_limit_first_bar)};
            }
            projection.pine_exit_activation.hold_stop =
                row.coof_suppress_stop_on_entry_bar != 0U;
            projection.pine_exit_activation.hold_limit =
                row.coof_suppress_limit_on_entry_bar != 0U;
            if (row.pine_exit_activation_present != 0U) {
                projection.pine_exit_activation.value = {
                    row.pine_exit_activation_owner_cycle_at_birth,
                    row.pine_exit_activation_entry_bar_at_birth,
                    row.pine_exit_activation_direction_at_birth,
                    row.pine_exit_activation_cursor_price_at_birth,
                    row.pine_exit_activation_stop_level_at_birth,
                    row.pine_exit_activation_limit_level_at_birth};
            }
            result.push_back(std::move(projection));
        }
        const auto same =[](const L4cPendingOrder& left,
                             const L4cPendingOrder& right) {
            const auto equal_number = [](double lhs, double rhs) {
                return lhs == rhs || (std::isnan(lhs) && std::isnan(rhs));
            };
            return left.id == right.id && left.from_entry == right.from_entry
                && left.type == right.type && left.incarnation == right.incarnation
                && left.replaced_order_incarnation == right.replaced_order_incarnation
                && left.recreated_after_named_cancelled_entry_incarnation
                    == right.recreated_after_named_cancelled_entry_incarnation
                && left.named_cancel_surviving_exit_incarnation
                    == right.named_cancel_surviving_exit_incarnation
                && left.created_seq == right.created_seq
                && left.created_bar == right.created_bar
                && equal_number(left.qty, right.qty)
                && equal_number(left.limit_price, right.limit_price)
                && equal_number(left.stop_price, right.stop_price);
        };
        const bool unchanged = result.size() == pending_cache_.size()
            && std::equal(result.begin(), result.end(), pending_cache_.begin(), same);
        if (!unchanged) pending_cache_ = std::move(result);
        return pending_cache_;
    }

    bool l4c_coof_recalc_active() const noexcept {
        return adapter_.fixture_coof_recalc_active();
    }
    const std::vector<std::uint64_t>& l4c_callsite_close_callsites() const noexcept {
        static const std::vector<std::uint64_t> none;
        return none;
    }
    std::uint64_t& l4c_exit_leg_event_seq() noexcept { return l4c_exit_leg_event_seq_; }

private:
    std::uint64_t l4c_exit_leg_event_seq_ = 0;
    mutable std::vector<L4cPendingOrder> pending_cache_;
};

} // namespace pineforge::source

namespace pineforge {
using source::L4cOrderType;
using source::L4cPendingOrder;
} // namespace pineforge

#define PINEFORGE_L4C_NATIVE_ROUTE_TWIN 1
