// Verifies that every field of PlacementSnapshot round-trips through both
// exit-payload codecs (PAYLOAD_MEMBERS in src/source/exit_payload_codec.inc
// and payload_fields in src/source/exit_scratch_versions_production.cpp) with
// an identical single-snapshot hash_placement fold, and pins
// sizeof(PlacementSnapshot) so struct additions update both codecs and this
// test's field list.
#include <pineforge/detail/scratch_backing.hpp>
#include <pineforge/source/exit_payload_readback.hpp>
#include <pineforge/source/exit_scratch.hpp>
#include <pineforge/source/pine_adapter.hpp>

#include "../src/source/exit_scratch_versions_production.hpp"
// Same static-archive interposition used by tests/test_adapter_reversal_storage.cpp
// and tests/test_reversal_exit_owner_gate.cpp so pineforge::hash_placement can
// fold one PlacementSnapshot directly without the adapter-wide hash.
#include "../src/source/pine_state_hash.cpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#if defined(__linux__) && defined(__x86_64__) && defined(__GLIBCXX__)
// expectation corrected: 2040 -> 2048, because #1223 adds sizing.placement_evaluation, history_cancel_close and history_whole_lot_close.
// expectation corrected: 2048 -> 2056, because the placement retains the exit's requested percent.
// expectation corrected: 2056 -> 2064, because the placement retains its send price in account currency.
static_assert(
    sizeof(pineforge::source::PlacementSnapshot) == 2064,
    "PlacementSnapshot size changed: add the new field to PAYLOAD_MEMBERS in "
    "src/source/exit_payload_codec.inc, payload_fields in "
    "src/source/exit_scratch_versions_production.cpp, and this test's field list");
#endif

namespace {
using namespace pineforge;
namespace pd = pineforge::detail;
namespace sd = source::detail;
namespace no = native_order;
namespace legs = exit_legs;
using Status = pd::ScratchStatus;
using Snapshot = source::PlacementSnapshot;

constexpr std::size_t kPageBytes = 512;
constexpr std::size_t kArenaBytes = 2048 * kPageBytes;

std::uint64_t hash_one_placement(const Snapshot& value) {
    BrokerStateHashSink sink;
    pineforge::hash_placement(sink, value);
    return sink.h;
}

template<class Tag, auto Member> struct MemberAccess {
    friend auto member_ptr(Tag) { return Member; }
};
#define PF_TEST_MEMBER(Tag, Owner, Name) \
    struct Tag { friend auto member_ptr(Tag); }; \
    template struct MemberAccess<Tag, &Owner::Name>
PF_TEST_MEMBER(LifecycleDef, legs::Lifecycle, definition_);
PF_TEST_MEMBER(LifecycleTgt, legs::Lifecycle, target_);
PF_TEST_MEMBER(LifecycleRev, legs::Lifecycle, revision_);
PF_TEST_MEMBER(LifecycleGens, legs::Lifecycle, generations_);
PF_TEST_MEMBER(LifecycleRet, legs::Lifecycle, retired_);
PF_TEST_MEMBER(LifecycleSusp, legs::Lifecycle, suspension_);
PF_TEST_MEMBER(LifecycleLast, legs::Lifecycle, last_);
PF_TEST_MEMBER(DefInc, legs::Definition, incarnation_);
PF_TEST_MEMBER(DefRev, legs::Definition, revision_);
PF_TEST_MEMBER(DefVal, legs::Definition, value_);
PF_TEST_MEMBER(ExpCap, ReservationExpansion, capture_);
PF_TEST_MEMBER(GrowOwn, ReservationGrowthSource, reservation_owner_);
#undef PF_TEST_MEMBER

template<class T, class Tag> decltype(auto) field_ref(T& obj, Tag tag) {
    return (obj.*member_ptr(tag));
}

struct LogicalDecodeState {
    std::vector<std::string> missing;
    std::vector<std::string> errors;
};

void record_status(LogicalDecodeState& st, std::string_view path, Status s) {
    if (s == Status::not_found) {
        st.missing.emplace_back(path);
    } else if (s != Status::ok) {
        st.errors.push_back(std::string(path) + " status="
                            + std::to_string(static_cast<unsigned>(s)));
    }
}

bool read_bytes_string(const pd::ScratchByteSource& src, std::string& out,
                       LogicalDecodeState& st, std::string_view path) {
    const std::uint64_t n = src.size();
    std::string buf(static_cast<std::size_t>(n), '\0');
    if (n != 0) {
        const auto s = src.read(0, {reinterpret_cast<std::byte*>(buf.data()), buf.size()});
        if (s != Status::ok) {
            record_status(st, path, s);
            return false;
        }
    }
    out = std::move(buf);
    return true;
}

void read_string(const pd::PayloadReadback& view, std::string_view name,
                 std::string& out, LogicalDecodeState& st) {
    pd::PayloadField f;
    const auto s = view.find(name, f);
    if (s != Status::ok) { record_status(st, name, s); return; }
    if (f.type != pd::PayloadType::text) {
        st.errors.push_back(std::string(name) + " expected text");
        return;
    }
    read_bytes_string(f.bytes, out, st, name);
}

void read_bool(const pd::PayloadReadback& view, std::string_view name,
               bool& out, LogicalDecodeState& st) {
    pd::PayloadField f;
    auto s = view.find(name, f);
    if (s == Status::ok) s = f.boolean_value(out);
    if (s != Status::ok) record_status(st, name, s);
}

void read_double(const pd::PayloadReadback& view, std::string_view name,
                 double& out, LogicalDecodeState& st) {
    pd::PayloadField f;
    auto s = view.find(name, f);
    if (s == Status::ok) s = f.real_value(out);
    if (s != Status::ok) record_status(st, name, s);
}

template<class Int>
bool read_int(const pd::PayloadReadback& view, std::string_view name,
              Int& out, LogicalDecodeState& st) {
    pd::PayloadField f;
    auto s = view.find(name, f);
    if (s != Status::ok) { record_status(st, name, s); return false; }
    if constexpr (std::is_signed_v<Int>) {
        std::int64_t v = 0;
        s = f.signed_value(v);
        if (s != Status::ok) { record_status(st, name, s); return false; }
        out = static_cast<Int>(v);
    } else {
        std::uint64_t v = 0;
        s = f.unsigned_value(v);
        if (s != Status::ok) { record_status(st, name, s); return false; }
        out = static_cast<Int>(v);
    }
    return true;
}

template<class Enum>
void read_enum(const pd::PayloadReadback& view, std::string_view name,
               Enum& out, LogicalDecodeState& st) {
    std::underlying_type_t<Enum> raw{};
    if (read_int(view, name, raw, st)) out = static_cast<Enum>(raw);
}

source::PineSizingSnapshot make_non_default_sizing() {
    source::PineSizingSnapshot s;
    s.equity = 10000.5;
    s.price = 101.25;
    s.fx = 1.25;
    s.mark = 102.5;
    s.frozen_units = 7.5;
    s.at_fill = true;
    s.strategy_equity = 9950.25;
    s.placement_evaluation = 317;
    return s;
}

source::PineExitLevels make_non_default_exit_levels() {
    source::PineExitLevels lv;
    lv.limit = 115.25;
    lv.stop = 95.75;
    lv.trail_points = 4.5;
    lv.trail_offset = 1.25;
    lv.trail_price = 108.5;
    lv.profit_ticks = 20.0;
    lv.loss_ticks = 10.0;
    return lv;
}

MarketAdmissionDraft make_non_default_market_admission() {
    auto obs = std::make_shared<admission::CommandObservation>();
    obs->command = 900;
    obs->kind = admission::CommandKind::Raw;
    obs->birth = OrderBirth::chart_evaluation(10, 1704067200000LL);
    obs->id = "adm-order-id";
    obs->requested_quantity = 5.5;
    obs->quantity_type = 2;
    obs->buy = true;
    obs->prices.limit = 104.5;
    obs->prices.stop = 96.5;
    obs->oca_name = "adm-oca";
    obs->oca_type = 1;
    obs->configuration.process_on_close = true;
    obs->configuration.calc_on_fills = true;
    obs->configuration.magnifier = true;
    obs->configuration.fill_recalculation = true;
    obs->configuration.scheduler = true;
    obs->configuration.slippage = 2;
    obs->configuration.pyramiding = 3;
    obs->configuration.default_quantity_type = 1;
    obs->configuration.default_quantity_value = 25.0;
    obs->configuration.long_margin = 50.0;
    obs->configuration.short_margin = 40.0;
    obs->configuration.commission_value = 0.25;
    obs->configuration.commission_type = 1;
    obs->configuration.pointvalue = 2.0;
    obs->configuration.fx = 1.5;
    obs->configuration.quantity_step = 0.25;
    obs->configuration.mintick = 0.125;
    obs->configuration.risk_direction = 1;
    obs->configuration.loss_days_limit = 5;
    obs->configuration.drawdown_limit = 1500.0;
    obs->configuration.intraday_loss_limit = 500.0;
    obs->configuration.position_limit = 100.0;
    obs->configuration.fill_cap_active = true;
    obs->configuration.risk_halted = true;
    obs->bar = 10;
    obs->placement_side = 1;
    obs->placement_cycle = 5;
    obs->prior_close_quantity = 2.5;
    obs->held_quantity = 3.25;
    obs->held_entries = 2;
    obs->realized_equity = 10123.5;
    obs->placement_equity = 10234.25;
    obs->signal_close = 103.75;
    obs->quantized_fixed_quantity = 5.25;
    obs->original_sizing = admission::SizingObservation{5.25, 10200.0, 103.5, 103.75, 1.5};
    obs->explicit_equity = 10300.5;
    obs->explicit_price = 104.25;

    MarketAdmissionDraft draft;
    draft.bind(obs);
    draft.reviewed({901, admission::Checkpoint::ExplicitPair, 10, 900});
    draft.sizing_revised({902, 77, 11, 900});
    return draft;
}

ExitLegActivation make_non_default_leg_activation() {
    ExitLegActivation act;
    act.bind({5, 12, 13});
    return act;
}

compat::pine::ExitActivationPolicy make_non_default_exit_activation() {
    compat::pine::ExitPlacementEvidence ev;
    ev.position_cycle = 5;
    ev.entry_bar = 12;
    ev.direction = -1;
    ev.cursor_price = 103.5;
    ev.stop_level = 106.25;
    ev.limit_level = 99.75;
    ev.limit_continuation = compat::pine::LimitContinuation{
        compat::pine::LimitContinuationCause::FirstHighRecross, 27};
    return compat::pine::ExitActivationPolicy(ev);
}

legs::Lifecycle make_non_default_legs() {
    legs::Lifecycle lc;
    lc.attach(55, 7);
    lc.set_prices({112.5, 92.25, 3.5, 104.25, 1.75, 18.0, 9.0});
    const legs::Frame f1{10, 4, legs::Domain::Magnifier, legs::Phase::Observation};
    const legs::Frame f2{20, 5, legs::Domain::RawTicks, legs::Phase::AfterMargin};
    const legs::ObservationWindow win{f1, 107.25, 106.5};
    const legs::Barrier hold_req{f1, {}, 0};
    if (lc.apply(lc.target(),
                 {lc.target(), lc.revision(), f1,
                  legs::Suspend{{legs::Leg::Limit, legs::Leg::Trail},
                                hold_req, win, {legs::Leg::Stop}}})
            != legs::Result::Applied) {
        throw std::runtime_error("lifecycle suspend fixture failed");
    }
    if (lc.apply(lc.target(),
                 {lc.target(), lc.revision(), f2,
                  legs::Observe{109.75, 98.5, 1, legs::Fold::Continue}})
            != legs::Result::Applied) {
        throw std::runtime_error("lifecycle observe fixture failed");
    }
    return lc;
}

ReservationExpansion make_non_default_reservation_expansion() {
    ReservationExpansion exp;
    exp.capture(70, 5, PositionSide::SHORT, 4.0);
    exp.close_population(88);
    return exp;
}

ReservationGrowthSource make_non_default_reservation_growth_source() {
    ReservationGrowthSource src;
    src.assign_capture(70, 71);
    return src;
}

source::PineCancellationReceipt make_non_default_cancellation() {
    source::PineCancellationReceipt c;
    c.cause = source::PineCancellationCause::Explicit;
    c.state = 2;
    c.close_claim_release = 3;
    c.source_incarnation = 401;
    c.source_sequence = 402;
    c.target_incarnation = 403;
    c.target_owner = 404;
    c.target_revision = 405;
    c.close_claim_consumed = 2.25;
    c.close_claim_retired = 1.75;
    return c;
}
Snapshot build_non_default_placement() {
    Snapshot p;
    p.family = source::PineOrderFamily::ExitLimit;
    p.source_id = "src-id";
    p.from_entry = "from-entry";
    p.comment = "comment-text";
    p.oca_name = "oca-group";
    p.oca_type = 2;
    p.qty_type = 1;
    p.requested_qty = 11.25;
    p.projection_remaining_qty = 12.5;
    p.qty_percent = 37.5;
    p.requested_qty_percent = 62.5;
    p.is_long = false;
    p.immediately = true;
    p.opening = true;
    p.filled_exit = true;
    p.deferred_cohort = true;
    p.reservation_deferred_to_pending_entry = true;
    p.void_issue = true;
    p.void_global_issue = true;
    p.pending_bound_exit = true;
    p.closing_loss_reentry = true;
    p.per_entry_origin = 201;
    p.per_entry_units = 14.5;
    p.crosses_zero = true;
    p.follow_up_fill = 15.25;
    p.waypoint_margin_call = true;
    p.fixed_exit_reservation = true;
    p.frozen_market_instruction = true;
    p.frozen_market_own_units = 16.5;
    p.frozen_market_transaction_units = 17.75;
    p.frozen_market_targeted_close = true;
    p.frozen_market_target_was_long = true;
    p.direction_gate = true;
    p.affordability_policy_active = true;
    p.affordability_close_only = true;
    p.rounded_signal_cost_close_only = true;
    p.affordability_keep_mc_close_surplus = true;
    p.reverse_to = true;
    p.replaced_opening = true;
    p.replacement_predecessor_market = true;
    p.terms_priced_reverse = true;
    p.frozen_reversal_transaction = 18.25;
    p.capture_cycle(0, 9);
    p.sequential_group = 301;
    p.sequential_rank = 4;
    p.has_full_entry_bracket = true;
    p.paired_reversal_parent = no::RequestHandle{{"sess-paired", 3}, 101};
    p.preserved_by_close_all = no::RequestHandle{{"sess-close-all", 4}, 102};
    p.preserved_close_all_bar = 17;
    p.bracket_origin = no::RequestHandle{{"sess-bracket", 5}, 103};
    p.fresh_origin_bypass = true;
    p.source_sequence = 302;
    p.command_ordinal = 303;
    p.placement_open_epoch = 304;
    p.command_sequence = 305;
    p.close_callsite_token = 306;
    p.close_batch_calls = 7;
    p.close_first_id = "close-first-id";
    p.send_close = 19.5;
    p.short_margin_per_price_unit = 0.625;
    p.send_close_equity = 20.25;
    p.close_retire_ledger_whole = true;
    p.long_margin_per_price_unit = 21.75;
    p.placement_script_open_ms = 1704067200000LL;
    p.placement_sub_open_ms = 1704067260000LL;
    p.projection_created_bar = 29;
    p.projection_created_bar_pinned = true;
    p.projection_position_side = static_cast<std::int32_t>(PositionSide::SHORT);
    p.projection_after_close = true;
    p.pooc_old_exit_cancel_flip = true;
    p.close_first_entry = true;
    p.signal_price_refused = true;
    p.projection_over_pyramiding = true;
    p.projection_opposite_market_predecessor = true;
    p.projection_predecessor = 307;
    p.chain_origin_sequence = 308;
    p.recreated_after_named_cancelled_entry_incarnation = 309;
    p.named_cancel_surviving_exit_incarnation = 310;
    p.retained_parent_topology = true;
    p.defer_until_post_parent_calculation = true;
    p.projection_predecessor_market = true;
    p.projection_predecessor_exit = true;
    p.projection_created_during_coof = true;
    p.projection_coof_at_terminal = true;
    p.projection_coof_mid_bar = true;
    p.forced_execution_price = 22.5;
    p.forced_waypoint_print = 23.25;
    p.coof_open_stop_next_waypoint = true;
    p.projection_tv_carry_qty = 24.5;
    p.projection_default_stop_equity = 25000.25;
    p.projection_default_stop_signal_close = 25.75;
    p.projection_explicit_equity = 26000.5;
    p.projection_explicit_signal_close = 26.25;
    p.projection_affordability_equity = 27000.75;
    p.projection_affordability_signal_price = 27.5;
    p.projection_affordability_held_qty = 28.25;
    p.sizing = make_non_default_sizing();
    p.send_account_price = 109.75;
    p.exit_levels = make_non_default_exit_levels();
    p.trail_activation_level = 109.25;
    p.retained_trail_best = 111.75;
    p.market_admission = make_non_default_market_admission();
    p.birth = OrderBirth::fill_evaluation(
        12, 1704067260000LL,
        BirthCursor::point(BirthCursorDomain::HistoricalPath, 2, 4),
        103.25, 11, 14, 2);
    p.birth_reach = compat::pine::HistoricalBirthReach::ExtremeWaypoints;
    p.leg_activation = make_non_default_leg_activation();
    p.exit_activation = make_non_default_exit_activation();
    p.legs = make_non_default_legs();
    p.restored_after_margin = true;
    p.reservation_expansion = make_non_default_reservation_expansion();
    p.reservation_growth_source = make_non_default_reservation_growth_source();
    p.reservation_growth_owner_incarnation = 311;
    p.stop_limit_activated = true;
    p.coof_cascade_seg_i = 3;
    p.coof_cascade_inflight_fires = true;
    p.paired_flat_market_candidate = true;
    p.paired_flat_market_own_qty = 31.25;
    p.paired_flat_market_signal_close = 32.5;
    p.paired_flat_market_signal_equity = 33000.25;
    p.paired_flat_market_signal_margin_pct = 50.0;
    p.paired_flat_market_signal_pointvalue = 2.5;
    p.paired_flat_market_signal_fx = 1.125;
    p.paired_flat_market_peer_seq = 312;
    p.paired_flat_market_transaction_qty = 34.75;
    p.signal_close_mc_bar = 41;
    p.signal_close_mc_entry_incarnation = 313;
    p.signal_close_mc_fill_seq = 314;
    p.signal_close_mc_remaining_qty = 35.5;
    p.pooc_global_full_exit_dynamic_qty = true;
    p.pooc_global_full_exit_tracks_bound_adds = true;
    p.pooc_global_full_exit_bound_add = true;
    p.cancellation = make_non_default_cancellation();
    p.history_cancel_close = true;
    p.history_whole_lot_close = true;
    return p;
}
bool open_sub(const pd::PayloadReadback& view, std::string_view name,
              pd::PayloadReadback& sub, LogicalDecodeState& st) {
    const auto s = view.subobject(name, sub);
    if (s != Status::ok) { record_status(st, name, s); return false; }
    return true;
}

void decode_request_handle(const pd::PayloadReadback& parent, std::string_view name,
                           no::RequestHandle& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub, run_sub, key_sub;
    if (!open_sub(parent, name, sub, st)) return;
    if (open_sub(sub, "run", run_sub, st)) {
        if (open_sub(run_sub, "session_key", key_sub, st)) {
            std::string key_bytes;
            read_string(key_sub, "bytes", key_bytes, st);
            out.run.session_key = key_bytes;
        }
        read_int(run_sub, "run_number", out.run.run_number, st);
    }
    read_int(sub, "incarnation", out.incarnation, st);
}

void decode_sizing(const pd::PayloadReadback& parent, std::string_view name,
                   source::PineSizingSnapshot& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub;
    if (!open_sub(parent, name, sub, st)) return;
    read_double(sub, "equity", out.equity, st);
    read_double(sub, "price", out.price, st);
    read_double(sub, "fx", out.fx, st);
    read_double(sub, "mark", out.mark, st);
    read_double(sub, "frozen_units", out.frozen_units, st);
    read_bool(sub, "at_fill", out.at_fill, st);
    read_double(sub, "strategy_equity", out.strategy_equity, st);
    read_int(sub, "placement_evaluation", out.placement_evaluation, st);
}

void decode_exit_levels(const pd::PayloadReadback& parent, std::string_view name,
                        source::PineExitLevels& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub;
    if (!open_sub(parent, name, sub, st)) return;
    read_double(sub, "limit", out.limit, st);
    read_double(sub, "stop", out.stop, st);
    read_double(sub, "trail_points", out.trail_points, st);
    read_double(sub, "trail_offset", out.trail_offset, st);
    read_double(sub, "trail_price", out.trail_price, st);
    read_double(sub, "profit_ticks", out.profit_ticks, st);
    read_double(sub, "loss_ticks", out.loss_ticks, st);
}

void decode_order_birth(const pd::PayloadReadback& parent, std::string_view name,
                        OrderBirth& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub;
    if (!open_sub(parent, name, sub, st)) return;
    OrderBirthCause cause = OrderBirthCause::Unattributed;
    int bar = -1;
    std::int64_t timestamp = 0;
    BirthCursorDomain domain = BirthCursorDomain::None;
    BirthCursorPosition position = BirthCursorPosition::None;
    int index = -1;
    int count = 0;
    double cursor_price = std::numeric_limits<double>::quiet_NaN();
    std::uint64_t first_fill = 0, last_fill = 0, eval_ord = 0;
    read_enum(sub, "cause", cause, st);
    read_int(sub, "bar", bar, st);
    read_int(sub, "timestamp", timestamp, st);
    read_enum(sub, "cursor_domain", domain, st);
    read_enum(sub, "cursor_position", position, st);
    read_int(sub, "cursor_index", index, st);
    read_int(sub, "cursor_count", count, st);
    read_double(sub, "cursor_price", cursor_price, st);
    read_int(sub, "first_fill", first_fill, st);
    read_int(sub, "last_fill", last_fill, st);
    read_int(sub, "evaluation_ordinal", eval_ord, st);
    switch (cause) {
    case OrderBirthCause::Unattributed: out = {}; break;
    case OrderBirthCause::DirectCommand: out = OrderBirth::direct_command(bar, timestamp); break;
    case OrderBirthCause::ChartEvaluation: out = OrderBirth::chart_evaluation(bar, timestamp); break;
    case OrderBirthCause::FillEvaluation: {
        BirthCursor cursor;
        if (position == BirthCursorPosition::Point) cursor = BirthCursor::point(domain, index, count);
        else if (position == BirthCursorPosition::Segment) cursor = BirthCursor::segment(domain, index, count);
        out = OrderBirth::fill_evaluation(bar, timestamp, cursor, cursor_price, first_fill, last_fill, eval_ord);
        break;
    }
    }
}

void decode_admission_configuration(const pd::PayloadReadback& parent,
                                    admission::Configuration& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub;
    if (!open_sub(parent, "configuration", sub, st)) return;
    read_bool(sub, "process_on_close", out.process_on_close, st);
    read_bool(sub, "calc_on_fills", out.calc_on_fills, st);
    read_bool(sub, "magnifier", out.magnifier, st);
    read_bool(sub, "fill_recalculation", out.fill_recalculation, st);
    read_bool(sub, "scheduler", out.scheduler, st);
    read_int(sub, "slippage", out.slippage, st);
    read_int(sub, "pyramiding", out.pyramiding, st);
    read_int(sub, "default_quantity_type", out.default_quantity_type, st);
    read_double(sub, "default_quantity_value", out.default_quantity_value, st);
    read_double(sub, "long_margin", out.long_margin, st);
    read_double(sub, "short_margin", out.short_margin, st);
    read_double(sub, "commission_value", out.commission_value, st);
    read_int(sub, "commission_type", out.commission_type, st);
    read_double(sub, "pointvalue", out.pointvalue, st);
    read_double(sub, "fx", out.fx, st);
    read_double(sub, "quantity_step", out.quantity_step, st);
    read_double(sub, "mintick", out.mintick, st);
    read_int(sub, "risk_direction", out.risk_direction, st);
    read_int(sub, "loss_days_limit", out.loss_days_limit, st);
    read_double(sub, "drawdown_limit", out.drawdown_limit, st);
    read_double(sub, "intraday_loss_limit", out.intraday_loss_limit, st);
    read_double(sub, "position_limit", out.position_limit, st);
    read_bool(sub, "fill_cap_active", out.fill_cap_active, st);
    read_bool(sub, "risk_halted", out.risk_halted, st);
}
void decode_command_observation(const pd::PayloadReadback& sub,
                                admission::CommandObservation& out, LogicalDecodeState& st) {
    read_int(sub, "command", out.command, st);
    read_enum(sub, "kind", out.kind, st);
    decode_order_birth(sub, "birth", out.birth, st);
    read_string(sub, "id", out.id, st);
    read_double(sub, "requested_quantity", out.requested_quantity, st);
    read_int(sub, "quantity_type", out.quantity_type, st);
    read_bool(sub, "buy", out.buy, st);
    pd::PayloadReadback prices_sub;
    if (open_sub(sub, "prices", prices_sub, st)) {
        read_double(prices_sub, "limit", out.prices.limit, st);
        read_double(prices_sub, "stop", out.prices.stop, st);
    }
    read_string(sub, "oca_name", out.oca_name, st);
    read_int(sub, "oca_type", out.oca_type, st);
    decode_admission_configuration(sub, out.configuration, st);
    read_int(sub, "bar", out.bar, st);
    read_int(sub, "placement_side", out.placement_side, st);
    read_int(sub, "placement_cycle", out.placement_cycle, st);
    read_double(sub, "prior_close_quantity", out.prior_close_quantity, st);
    read_double(sub, "held_quantity", out.held_quantity, st);
    read_int(sub, "held_entries", out.held_entries, st);
    read_double(sub, "realized_equity", out.realized_equity, st);
    read_double(sub, "placement_equity", out.placement_equity, st);
    read_double(sub, "signal_close", out.signal_close, st);
    read_double(sub, "quantized_fixed_quantity", out.quantized_fixed_quantity, st);
    pd::PayloadReadback orig_sub, orig_val;
    if (open_sub(sub, "original_sizing", orig_sub, st)) {
        bool present = false;
        read_bool(orig_sub, "present", present, st);
        if (present && open_sub(orig_sub, "value", orig_val, st)) {
            admission::SizingObservation s;
            read_double(orig_val, "quantity", s.quantity, st);
            read_double(orig_val, "equity", s.equity, st);
            read_double(orig_val, "price", s.price, st);
            read_double(orig_val, "mark", s.mark, st);
            read_double(orig_val, "fx", s.fx, st);
            out.original_sizing = s;
        }
    }
    read_double(sub, "explicit_equity", out.explicit_equity, st);
    read_double(sub, "explicit_price", out.explicit_price, st);
}

void decode_market_admission(const pd::PayloadReadback& parent, std::string_view name,
                             MarketAdmissionDraft& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub;
    if (!open_sub(parent, name, sub, st)) return;
    bool obs_present = false;
    read_bool(sub, "observation_present", obs_present, st);
    if (obs_present) {
        pd::PayloadReadback obs_sub;
        if (open_sub(sub, "observation", obs_sub, st)) {
            auto obs = std::make_shared<admission::CommandObservation>();
            decode_command_observation(obs_sub, *obs, st);
            out.bind(std::move(obs));
        }
    }
    pd::PayloadReadback rev_sub, rev_val;
    if (open_sub(sub, "review", rev_sub, st)) {
        bool present = false;
        read_bool(rev_sub, "present", present, st);
        if (present && open_sub(rev_sub, "value", rev_val, st)) {
            admission::ReviewReceipt r;
            read_int(rev_val, "sequence", r.sequence, st);
            read_enum(rev_val, "checkpoint", r.checkpoint, st);
            read_int(rev_val, "bar", r.bar, st);
            read_int(rev_val, "target_command", r.target_command, st);
            out.reviewed(r);
        }
    }
    pd::PayloadReadback sz_sub, sz_val;
    if (open_sub(sub, "sizing_revision", sz_sub, st)) {
        bool present = false;
        read_bool(sz_sub, "present", present, st);
        if (present && open_sub(sz_sub, "value", sz_val, st)) {
            admission::SizingRevision r;
            read_int(sz_val, "sequence", r.sequence, st);
            read_int(sz_val, "cause_fill", r.cause_fill, st);
            read_int(sz_val, "bar", r.bar, st);
            read_int(sz_val, "target_command", r.target_command, st);
            out.sizing_revised(r);
        }
    }
}

void decode_leg_activation(const pd::PayloadReadback& parent, std::string_view name,
                           ExitLegActivation& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub, bounds_sub, val_sub;
    if (!open_sub(parent, name, sub, st)) return;
    if (!open_sub(sub, "bounds", bounds_sub, st)) return;
    bool present = false;
    read_bool(bounds_sub, "present", present, st);
    if (present && open_sub(bounds_sub, "value", val_sub, st)) {
        ExitLegActivationBounds b{};
        read_int(val_sub, "position_cycle", b.position_cycle, st);
        read_int(val_sub, "stop_first_bar", b.stop_first_bar, st);
        read_int(val_sub, "limit_first_bar", b.limit_first_bar, st);
        out.bind(b);
    }
}

void decode_exit_activation(const pd::PayloadReadback& parent, std::string_view name,
                            compat::pine::ExitActivationPolicy& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub, ev_sub, val_sub, cont_sub, cont_val;
    if (!open_sub(parent, name, sub, st)) return;
    if (!open_sub(sub, "evidence", ev_sub, st)) return;
    bool present = false;
    read_bool(ev_sub, "present", present, st);
    if (present && open_sub(ev_sub, "value", val_sub, st)) {
        compat::pine::ExitPlacementEvidence ev;
        read_int(val_sub, "position_cycle", ev.position_cycle, st);
        read_int(val_sub, "entry_bar", ev.entry_bar, st);
        read_int(val_sub, "direction", ev.direction, st);
        read_double(val_sub, "cursor_price", ev.cursor_price, st);
        read_double(val_sub, "stop_level", ev.stop_level, st);
        read_double(val_sub, "limit_level", ev.limit_level, st);
        if (open_sub(val_sub, "limit_continuation", cont_sub, st)) {
            bool cont_present = false;
            read_bool(cont_sub, "present", cont_present, st);
            if (cont_present && open_sub(cont_sub, "value", cont_val, st)) {
                compat::pine::LimitContinuation c;
                read_enum(cont_val, "cause", c.cause, st);
                read_int(cont_val, "observed_fill_sequence", c.observed_fill_sequence, st);
                ev.limit_continuation = c;
            }
        }
        out = compat::pine::ExitActivationPolicy(ev);
    }
}
struct LifecycleStream {
    const pd::PayloadReadback& view;
    LogicalDecodeState& st;
    std::uint64_t pos = 0;
    std::uint64_t count = 0;

    bool next_field(pd::PayloadField& f) {
        if (pos >= count) { st.errors.push_back("legs stream ended early"); return false; }
        const auto s = view.field(pos++, f);
        if (s != Status::ok) { record_status(st, "legs.field", s); return false; }
        return true;
    }
    std::uint64_t u() {
        pd::PayloadField f; std::uint64_t v = 0;
        if (next_field(f)) {
            const auto s = f.unsigned_value(v);
            if (s != Status::ok) record_status(st, "legs.u", s);
        }
        return v;
    }
    std::int64_t i() {
        pd::PayloadField f; std::int64_t v = 0;
        if (next_field(f)) {
            const auto s = f.signed_value(v);
            if (s != Status::ok) record_status(st, "legs.i", s);
        }
        return v;
    }
    bool b() {
        pd::PayloadField f; bool v = false;
        if (next_field(f)) {
            const auto s = f.boolean_value(v);
            if (s != Status::ok) record_status(st, "legs.b", s);
        }
        return v;
    }
    double d(bool raw_bits = false) {
        double v = 0.0;
        if (raw_bits) {
            const std::uint64_t bits = u();
            std::memcpy(&v, &bits, sizeof(v));
        } else {
            pd::PayloadField f;
            if (next_field(f)) {
                const auto s = f.real_value(v);
                if (s != Status::ok) record_status(st, "legs.d", s);
            }
        }
        return v;
    }
    legs::Frame frame() {
        legs::Frame fr;
        fr.event = u();
        fr.bar = i();
        fr.domain = static_cast<legs::Domain>(u());
        fr.phase = static_cast<legs::Phase>(u());
        return fr;
    }
    legs::Prices prices(bool raw_bits = false) {
        legs::Prices p;
        p.limit_price = d(raw_bits);
        p.stop_price = d(raw_bits);
        p.trail_points = d(raw_bits);
        p.trail_price = d(raw_bits);
        p.trail_offset = d(raw_bits);
        p.profit_ticks = d(raw_bits);
        p.loss_ticks = d(raw_bits);
        return p;
    }
    legs::Definition definition(bool raw_bits = false) {
        legs::Definition def;
        field_ref(def, DefInc{}) = u();
        field_ref(def, DefRev{}) = u();
        const bool has_val = b();
        const legs::Prices pr = prices(raw_bits);
        if (has_val) field_ref(def, DefVal{}) = std::make_shared<const legs::Prices>(pr);
        return def;
    }
    std::vector<legs::Leg> leg_vec() {
        const auto n = u();
        std::vector<legs::Leg> out;
        out.reserve(static_cast<std::size_t>(n));
        for (std::uint64_t k = 0; k != n; ++k) out.push_back(static_cast<legs::Leg>(u()));
        return out;
    }
    legs::Barrier barrier_value() {
        legs::Barrier bar;
        bar.requested = frame();
        bar.target.incarnation = u();
        bar.target.owner = i();
        bar.revision = u();
        return bar;
    }
    std::optional<legs::Barrier> barrier() {
        if (!b()) return std::nullopt;
        return barrier_value();
    }
    std::optional<legs::ObservationWindow> window(bool raw_bits = false) {
        if (!b()) return std::nullopt;
        legs::ObservationWindow w;
        w.excluded = frame();
        w.best = d(raw_bits);
        w.prefix = d(raw_bits);
        return w;
    }
    legs::Replacement replacement(bool raw_bits = false) {
        legs::Replacement r;
        r.queue_predecessor = u();
        r.revival_definition = definition(raw_bits);
        r.release = barrier_value();
        return r;
    }
};

void decode_legs(const pd::PayloadReadback& parent, std::string_view name,
                 legs::Lifecycle& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub;
    if (!open_sub(parent, name, sub, st)) return;
    std::uint64_t count = 0;
    const auto s = sub.field_count(count);
    if (s != Status::ok) { record_status(st, "legs.count", s); return; }
    LifecycleStream in{sub, st, 0, count};
    field_ref(out, LifecycleTgt{}).incarnation = in.u();
    field_ref(out, LifecycleTgt{}).owner = in.i();
    field_ref(out, LifecycleRev{}) = in.u();
    field_ref(out, LifecycleDef{}) = in.definition();
    for (auto& g : field_ref(out, LifecycleGens{})) g = in.u();
    for (auto& r : field_ref(out, LifecycleRet{})) {
        if (in.b()) {
            const auto gen = in.u();
            r = legs::Retirement{gen, in.frame()};
        } else {
            r.reset();
        }
    }
    if (in.b()) {
        legs::Suspension susp;
        susp.cause = in.frame();
        susp.legs = in.leg_vec();
        susp.hold = in.barrier();
        if (in.b()) susp.revival_definition = in.definition();
        if (in.b()) susp.replacement = in.replacement();
        susp.window = in.window();
        field_ref(out, LifecycleSusp{}) = std::move(susp);
    }
    if (in.b()) {
        legs::Action act{};
        act.target.incarnation = in.u();
        act.target.owner = in.i();
        act.expected_revision = in.u();
        act.cause = in.frame();
        switch (in.u()) {
        case 0: act.operation = legs::BindOwner{in.i()}; break;
        case 1: {
            legs::Suspend op;
            op.legs = in.leg_vec();
            op.hold = in.barrier();
            op.window = in.window(true);
            op.retire = in.leg_vec();
            act.operation = std::move(op);
            break;
        }
        case 2: act.operation = legs::StageReplacement{in.replacement(true)}; break;
        case 3: act.operation = legs::CancelDeferredActivation{}; break;
        case 4: act.operation = legs::Restore{in.leg_vec()}; break;
        case 5: {
            const auto completed = in.frame();
            act.operation = legs::CompleteBarrier{completed, in.barrier()};
            break;
        }
        case 6: {
            const double hi = in.d(true);
            const double lo = in.d(true);
            const int dir = static_cast<int>(in.i());
            const auto fold = static_cast<legs::Fold>(in.u());
            act.operation = legs::Observe{hi, lo, dir, fold};
            break;
        }
        case 7: act.operation = legs::Cancel{in.leg_vec()}; break;
        default: st.errors.push_back("legs unknown action operation index"); break;
        }
        field_ref(out, LifecycleLast{}) = std::move(act);
    }
    if (in.pos != in.count) st.errors.push_back("legs stream trailing fields");
}

void decode_reservation_expansion(const pd::PayloadReadback& parent, std::string_view name,
                                  ReservationExpansion& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub, cap_sub, val_sub, adm_sub;
    if (!open_sub(parent, name, sub, st)) return;
    if (!open_sub(sub, "capture", cap_sub, st)) return;
    bool present = false;
    read_bool(cap_sub, "present", present, st);
    if (present && open_sub(cap_sub, "value", val_sub, st)) {
        ReservationExpansionCapture c{};
        read_int(val_sub, "position_cycle", c.position_cycle, st);
        read_enum(val_sub, "side", c.side, st);
        if (open_sub(val_sub, "first_later_admission", adm_sub, st)) {
            bool adm_present = false;
            read_bool(adm_sub, "present", adm_present, st);
            if (adm_present) {
                std::uint64_t adm = 0;
                read_int(adm_sub, "value", adm, st);
                c.first_later_admission = adm;
            }
        }
        field_ref(out, ExpCap{}) = c;
    }
}

void decode_reservation_growth_source(const pd::PayloadReadback& parent, std::string_view name,
                                      ReservationGrowthSource& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub, own_sub;
    if (!open_sub(parent, name, sub, st)) return;
    if (!open_sub(sub, "reservation_owner", own_sub, st)) return;
    bool present = false;
    read_bool(own_sub, "present", present, st);
    if (present) {
        std::uint64_t owner = 0;
        read_int(own_sub, "value", owner, st);
        field_ref(out, GrowOwn{}) = owner;
    }
}

void decode_cancellation(const pd::PayloadReadback& parent, std::string_view name,
                         source::PineCancellationReceipt& out, LogicalDecodeState& st) {
    pd::PayloadReadback sub;
    if (!open_sub(parent, name, sub, st)) return;
    read_enum(sub, "cause", out.cause, st);
    read_int(sub, "state", out.state, st);
    read_int(sub, "close_claim_release", out.close_claim_release, st);
    read_int(sub, "source_incarnation", out.source_incarnation, st);
    read_int(sub, "source_sequence", out.source_sequence, st);
    read_int(sub, "target_incarnation", out.target_incarnation, st);
    read_int(sub, "target_owner", out.target_owner, st);
    read_int(sub, "target_revision", out.target_revision, st);
    read_double(sub, "close_claim_consumed", out.close_claim_consumed, st);
    read_double(sub, "close_claim_retired", out.close_claim_retired, st);
}
void decode_logical_placement(const source::PlacementReadback& view,
                              Snapshot& out, LogicalDecodeState& st) {
    read_enum(view, "family", out.family, st);
    read_string(view, "source_id", out.source_id, st);
    read_string(view, "from_entry", out.from_entry, st);
    read_string(view, "comment", out.comment, st);
    read_string(view, "oca_name", out.oca_name, st);
    read_int(view, "oca_type", out.oca_type, st);
    read_int(view, "qty_type", out.qty_type, st);
    read_double(view, "requested_qty", out.requested_qty, st);
    read_double(view, "projection_remaining_qty", out.projection_remaining_qty, st);
    read_double(view, "qty_percent", out.qty_percent, st);
    pd::PayloadField requested;
    const auto status = view.find("requested_qty_percent", requested);
    if (status == Status::not_found)
        out.requested_qty_percent = std::numeric_limits<double>::quiet_NaN();
    else
        record_status(st, "requested_qty_percent",
                      status == Status::ok ? requested.real_value(out.requested_qty_percent) : status);
    read_bool(view, "is_long", out.is_long, st);
    read_bool(view, "immediately", out.immediately, st);
    read_bool(view, "opening", out.opening, st);
    read_bool(view, "filled_exit", out.filled_exit, st);
    read_bool(view, "deferred_cohort", out.deferred_cohort, st);
    read_bool(view, "reservation_deferred_to_pending_entry", out.reservation_deferred_to_pending_entry, st);
    read_bool(view, "void_issue", out.void_issue, st);
    read_bool(view, "void_global_issue", out.void_global_issue, st);
    read_bool(view, "pending_bound_exit", out.pending_bound_exit, st);
    read_bool(view, "closing_loss_reentry", out.closing_loss_reentry, st);
    read_int(view, "per_entry_origin", out.per_entry_origin, st);
    read_double(view, "per_entry_units", out.per_entry_units, st);
    read_bool(view, "crosses_zero", out.crosses_zero, st);
    read_double(view, "follow_up_fill", out.follow_up_fill, st);
    read_bool(view, "waypoint_margin_call", out.waypoint_margin_call, st);
    read_bool(view, "fixed_exit_reservation", out.fixed_exit_reservation, st);
    read_bool(view, "frozen_market_instruction", out.frozen_market_instruction, st);
    read_double(view, "frozen_market_own_units", out.frozen_market_own_units, st);
    read_double(view, "frozen_market_transaction_units", out.frozen_market_transaction_units, st);
    read_bool(view, "frozen_market_targeted_close", out.frozen_market_targeted_close, st);
    read_bool(view, "frozen_market_target_was_long", out.frozen_market_target_was_long, st);
    read_bool(view, "direction_gate", out.direction_gate, st);
    read_bool(view, "affordability_policy_active", out.affordability_policy_active, st);
    read_bool(view, "affordability_close_only", out.affordability_close_only, st);
    read_bool(view, "rounded_signal_cost_close_only", out.rounded_signal_cost_close_only, st);
    read_bool(view, "affordability_keep_mc_close_surplus", out.affordability_keep_mc_close_surplus, st);
    read_bool(view, "reverse_to", out.reverse_to, st);
    read_bool(view, "replaced_opening", out.replaced_opening, st);
    read_bool(view, "replacement_predecessor_market", out.replacement_predecessor_market, st);
    read_bool(view, "terms_priced_reverse", out.terms_priced_reverse, st);
    read_double(view, "frozen_reversal_transaction", out.frozen_reversal_transaction, st);
    read_int(view, "placement_cycle", out.opening_at_placement, st);
    pd::PayloadField opening;
    if (view.find("opening_at_placement", opening) == Status::ok)
        read_int(view, "opening_at_placement", out.opening_at_placement, st);
    read_int(view, "sequential_group", out.sequential_group, st);
    read_int(view, "sequential_rank", out.sequential_rank, st);
    read_bool(view, "has_full_entry_bracket", out.has_full_entry_bracket, st);
    decode_request_handle(view, "paired_reversal_parent", out.paired_reversal_parent, st);
    decode_request_handle(view, "preserved_by_close_all", out.preserved_by_close_all, st);
    read_int(view, "preserved_close_all_bar", out.preserved_close_all_bar, st);
    decode_request_handle(view, "bracket_origin", out.bracket_origin, st);
    read_bool(view, "fresh_origin_bypass", out.fresh_origin_bypass, st);
    read_int(view, "source_sequence", out.source_sequence, st);
    read_int(view, "command_ordinal", out.command_ordinal, st);
    read_int(view, "placement_open_epoch", out.placement_open_epoch, st);
    read_int(view, "command_sequence", out.command_sequence, st);
    read_int(view, "close_callsite_token", out.close_callsite_token, st);
    read_int(view, "close_batch_calls", out.close_batch_calls, st);
    read_string(view, "close_first_id", out.close_first_id, st);
    read_double(view, "send_close", out.send_close, st);
    read_double(view, "short_margin_per_price_unit", out.short_margin_per_price_unit, st);
    read_double(view, "send_close_equity", out.send_close_equity, st);
    read_bool(view, "close_retire_ledger_whole", out.close_retire_ledger_whole, st);
    read_double(view, "long_margin_per_price_unit", out.long_margin_per_price_unit, st);
    read_int(view, "placement_script_open_ms", out.placement_script_open_ms, st);
    read_int(view, "placement_sub_open_ms", out.placement_sub_open_ms, st);
    read_int(view, "projection_created_bar", out.projection_created_bar, st);
    read_bool(view, "projection_created_bar_pinned", out.projection_created_bar_pinned, st);
    read_int(view, "projection_position_side", out.projection_position_side, st);
    read_bool(view, "projection_after_close", out.projection_after_close, st);
    read_bool(view, "pooc_old_exit_cancel_flip", out.pooc_old_exit_cancel_flip, st);
    read_bool(view, "close_first_entry", out.close_first_entry, st);
    read_bool(view, "signal_price_refused", out.signal_price_refused, st);
    read_bool(view, "projection_over_pyramiding", out.projection_over_pyramiding, st);
    read_bool(view, "projection_opposite_market_predecessor", out.projection_opposite_market_predecessor, st);
    read_int(view, "projection_predecessor", out.projection_predecessor, st);
    read_int(view, "chain_origin_sequence", out.chain_origin_sequence, st);
    read_int(view, "recreated_after_named_cancelled_entry_incarnation", out.recreated_after_named_cancelled_entry_incarnation, st);
    read_int(view, "named_cancel_surviving_exit_incarnation", out.named_cancel_surviving_exit_incarnation, st);
    read_bool(view, "retained_parent_topology", out.retained_parent_topology, st);
    read_bool(view, "defer_until_post_parent_calculation", out.defer_until_post_parent_calculation, st);
    read_bool(view, "projection_predecessor_market", out.projection_predecessor_market, st);
    read_bool(view, "projection_predecessor_exit", out.projection_predecessor_exit, st);
    read_bool(view, "projection_created_during_coof", out.projection_created_during_coof, st);
    read_bool(view, "projection_coof_at_terminal", out.projection_coof_at_terminal, st);
    read_bool(view, "projection_coof_mid_bar", out.projection_coof_mid_bar, st);
    read_double(view, "forced_execution_price", out.forced_execution_price, st);
    read_double(view, "forced_waypoint_print", out.forced_waypoint_print, st);
    read_bool(view, "coof_open_stop_next_waypoint", out.coof_open_stop_next_waypoint, st);
    read_double(view, "projection_tv_carry_qty", out.projection_tv_carry_qty, st);
    read_double(view, "projection_default_stop_equity", out.projection_default_stop_equity, st);
    read_double(view, "projection_default_stop_signal_close", out.projection_default_stop_signal_close, st);
    read_double(view, "projection_explicit_equity", out.projection_explicit_equity, st);
    read_double(view, "projection_explicit_signal_close", out.projection_explicit_signal_close, st);
    read_double(view, "projection_affordability_equity", out.projection_affordability_equity, st);
    read_double(view, "projection_affordability_signal_price", out.projection_affordability_signal_price, st);
    read_double(view, "projection_affordability_held_qty", out.projection_affordability_held_qty, st);
    decode_sizing(view, "sizing", out.sizing, st);
    read_double(view, "send_account_price", out.send_account_price, st);
    decode_exit_levels(view, "exit_levels", out.exit_levels, st);
    read_double(view, "trail_activation_level", out.trail_activation_level, st);
    read_double(view, "retained_trail_best", out.retained_trail_best, st);
    decode_market_admission(view, "market_admission", out.market_admission, st);
    decode_order_birth(view, "birth", out.birth, st);
    read_enum(view, "birth_reach", out.birth_reach, st);
    decode_leg_activation(view, "leg_activation", out.leg_activation, st);
    decode_exit_activation(view, "exit_activation", out.exit_activation, st);
    decode_legs(view, "legs", out.legs, st);
    read_bool(view, "restored_after_margin", out.restored_after_margin, st);
    decode_reservation_expansion(view, "reservation_expansion", out.reservation_expansion, st);
    decode_reservation_growth_source(view, "reservation_growth_source", out.reservation_growth_source, st);
    read_int(view, "reservation_growth_owner_incarnation", out.reservation_growth_owner_incarnation, st);
    read_bool(view, "stop_limit_activated", out.stop_limit_activated, st);
    read_int(view, "coof_cascade_seg_i", out.coof_cascade_seg_i, st);
    read_bool(view, "coof_cascade_inflight_fires", out.coof_cascade_inflight_fires, st);
    read_bool(view, "paired_flat_market_candidate", out.paired_flat_market_candidate, st);
    read_double(view, "paired_flat_market_own_qty", out.paired_flat_market_own_qty, st);
    read_double(view, "paired_flat_market_signal_close", out.paired_flat_market_signal_close, st);
    read_double(view, "paired_flat_market_signal_equity", out.paired_flat_market_signal_equity, st);
    read_double(view, "paired_flat_market_signal_margin_pct", out.paired_flat_market_signal_margin_pct, st);
    read_double(view, "paired_flat_market_signal_pointvalue", out.paired_flat_market_signal_pointvalue, st);
    read_double(view, "paired_flat_market_signal_fx", out.paired_flat_market_signal_fx, st);
    read_int(view, "paired_flat_market_peer_seq", out.paired_flat_market_peer_seq, st);
    read_double(view, "paired_flat_market_transaction_qty", out.paired_flat_market_transaction_qty, st);
    read_int(view, "signal_close_mc_bar", out.signal_close_mc_bar, st);
    read_int(view, "signal_close_mc_entry_incarnation", out.signal_close_mc_entry_incarnation, st);
    read_int(view, "signal_close_mc_fill_seq", out.signal_close_mc_fill_seq, st);
    read_double(view, "signal_close_mc_remaining_qty", out.signal_close_mc_remaining_qty, st);
    read_bool(view, "pooc_global_full_exit_dynamic_qty", out.pooc_global_full_exit_dynamic_qty, st);
    read_bool(view, "pooc_global_full_exit_tracks_bound_adds", out.pooc_global_full_exit_tracks_bound_adds, st);
    read_bool(view, "pooc_global_full_exit_bound_add", out.pooc_global_full_exit_bound_add, st);
    decode_cancellation(view, "cancellation", out.cancellation, st);
    read_bool(view, "history_cancel_close", out.history_cancel_close, st);
    read_bool(view, "history_whole_lot_close", out.history_whole_lot_close, st);
}
bool verify_logical_decode(const char* label, const source::PlacementReadback& view,
                           std::uint64_t expected_hash) {
    Snapshot decoded;
    LogicalDecodeState st;
    decode_logical_placement(view, decoded, st);
    const std::uint64_t actual_hash = hash_one_placement(decoded);
    bool ok = st.errors.empty() && st.missing.empty() && actual_hash == expected_hash;
    if (!ok) {
        std::printf("FAIL %s: expected_hash=%llu actual_hash=%llu missing=%zu errors=%zu\n",
                    label,
                    static_cast<unsigned long long>(expected_hash),
                    static_cast<unsigned long long>(actual_hash),
                    st.missing.size(), st.errors.size());
        for (const auto& name : st.missing)
            std::printf("  missing field: %s\n", name.c_str());
        for (const auto& err : st.errors)
            std::printf("  decode error: %s\n", err.c_str());
    }
    return ok;
}

no::Request amount_request() {
    no::Request request{no::Transact::sum(-1.0, -0.1), "coverage-req", ""};
    request.fill_priority = {2, 7};
    return request;
}

bool same_amount_request(const no::Request& restored, const no::Request& original) {
    const auto* amount = std::get_if<no::Transact>(&restored.intent);
    const auto& submitted = std::get<no::Transact>(original.intent);
    return amount && amount->signed_units == submitted.signed_units
        && amount->roundoff == submitted.roundoff && amount->roundoff != 0.0
        && restored.fill_priority.open == original.fill_priority.open
        && restored.fill_priority.path == original.fill_priority.path;
}

int run_logical_codec_check(const Snapshot& original, std::uint64_t expected_hash) {
    std::vector<std::byte> arena(kArenaBytes);
    pd::FixedMemoryScratchBacking backing({arena.data(), arena.size()}, kPageBytes);
    pd::CommandScratchStore store(
        {2, kPageBytes, 1, 1, sd::exit_payload_key_order(),
         pd::ScratchOpenMode::create_empty}, &backing);
    if (store.status() != Status::ok) {
        std::fprintf(stderr, "NOT COMPARED logical-codec: payload store open failed\n");
        return 2;
    }
    sd::ExitScratchContext context{store, {"placement-payload-coverage", 1}};

    pd::ScratchHandle placement_ver = 0;
    if (sd::freeze_placement(context, 1, original, placement_ver) != Status::ok
        || placement_ver == 0) {
        std::fprintf(stderr, "NOT COMPARED logical-codec: freeze_placement failed\n");
        return 2;
    }
    bool ok = verify_logical_decode(
        "logical-codec/placement",
        source::PlacementReadback(store, placement_ver),
        expected_hash);

    const auto request = amount_request();
    const std::string key = "coverage-key";
    pd::ScratchHandle pending_ver = 0;
    if (sd::freeze_pending(context, 1, request, original,
                           sd::exit_scratch_text(key), pending_ver) != Status::ok
        || pending_ver == 0) {
        std::fprintf(stderr, "NOT COMPARED logical-codec: freeze_pending failed\n");
        return 2;
    }
    source::PlacementReadback pending_view;
    if (source::PendingReadback(store, pending_ver).placement(pending_view) != Status::ok) {
        std::printf("FAIL logical-codec/pending: PendingReadback::placement failed\n");
        ok = false;
    } else {
        ok &= verify_logical_decode("logical-codec/pending", pending_view, expected_hash);
    }
    no::RequestReadback req_view;
    pd::PayloadReadback intent_view, amount_view, priority_view;
    LogicalDecodeState state;
    no::Transact amount{};
    no::Request decoded;
    if (source::PendingReadback(store, pending_ver).request(req_view) == Status::ok
        && open_sub(req_view, "intent", intent_view, state)
        && open_sub(intent_view, "value", amount_view, state)
        && open_sub(req_view, "fill_priority", priority_view, state)) {
        read_double(amount_view, "signed_units", amount.signed_units, state);
        read_double(amount_view, "roundoff", amount.roundoff, state);
        read_int(priority_view, "open", decoded.fill_priority.open, state);
        read_int(priority_view, "path", decoded.fill_priority.path, state);
        decoded.intent = amount;
    }
    ok &= state.missing.empty() && state.errors.empty() && same_amount_request(decoded, request);

    if (sd::release_payload_scope(context, 1) != Status::ok || store.record_count() != 0) {
        std::printf("FAIL logical-codec: scope release left %llu records\n",
                    static_cast<unsigned long long>(store.record_count()));
        ok = false;
    }
    std::printf("%s logical-codec: hash_placement=%llu\n",
                ok ? "PASS" : "FAIL",
                static_cast<unsigned long long>(expected_hash));
    return ok ? 0 : 1;
}

int run_production_codec_check(const Snapshot& original, std::uint64_t expected_hash) {
    std::vector<std::byte> arena(kArenaBytes);
    pd::FixedMemoryScratchBacking backing({arena.data(), arena.size()}, kPageBytes);
    sd::ExitScratchOrderStats order;
    pd::CommandScratchStore store(
        {2, kPageBytes, 1, 1, sd::exit_scratch_key_order(&order),
         pd::ScratchOpenMode::create_empty}, &backing);
    if (store.status() != Status::ok) {
        std::fprintf(stderr, "NOT COMPARED production-codec: version store open failed\n");
        return 2;
    }
    sd::ExitScratchVersionsProduction versions(store);
    const sd::ExitScratchVersions& reader = versions;

    bool ok = true;
    const auto placement_ver = versions.placement(1, original);
    const Snapshot decoded = reader.placement(placement_ver);
    const std::uint64_t actual_hash = hash_one_placement(decoded);
    if (actual_hash != expected_hash) {
        std::printf("FAIL production-codec/placement: expected_hash=%llu actual_hash=%llu\n",
                    static_cast<unsigned long long>(expected_hash),
                    static_cast<unsigned long long>(actual_hash));
        ok = false;
    }

    const auto request = amount_request();
    const std::string key = "coverage-key";
    const auto pending_ver = versions.pending(1, request, original, key);
    no::Request restored_req;
    Snapshot decoded_pending;
    std::string restored_key;
    reader.pending(pending_ver, restored_req, decoded_pending, restored_key);
    const std::uint64_t pending_hash = hash_one_placement(decoded_pending);
    if (pending_hash != expected_hash || !same_amount_request(restored_req, request)
        || restored_req.label != request.label
        || restored_key != key) {
        std::printf("FAIL production-codec/pending: expected_hash=%llu actual_hash=%llu\n",
                    static_cast<unsigned long long>(expected_hash),
                    static_cast<unsigned long long>(pending_hash));
        ok = false;
    }

    versions.release_scope(1);
    versions.check_teardown_failure();
    if (store.record_count() != 0) {
        std::printf("FAIL production-codec: scope release left %llu records\n",
                    static_cast<unsigned long long>(store.record_count()));
        ok = false;
    }
    std::printf("%s production-codec: hash_placement=%llu\n",
                ok ? "PASS" : "FAIL",
                static_cast<unsigned long long>(expected_hash));
    return ok ? 0 : 1;
}
} // namespace

int main() {
    try {
        const Snapshot original = build_non_default_placement();
        const std::uint64_t expected_hash = hash_one_placement(original);
        const std::uint64_t default_hash = hash_one_placement(Snapshot{});
        if (expected_hash == default_hash) {
            std::fprintf(stderr, "NOT COMPARED setup: non-default hash matched default hash\n");
            return 2;
        }
        const int logical_rc = run_logical_codec_check(original, expected_hash);
        const int production_rc = run_production_codec_check(original, expected_hash);
        return std::max(logical_rc, production_rc);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL test_placement_payload_coverage: %s\n", error.what());
        return 1;
    }
}
