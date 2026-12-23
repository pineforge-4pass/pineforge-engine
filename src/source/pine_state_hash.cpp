#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_native_host.hpp>
#include <pineforge/order_machine.hpp>

#include "../broker_state_hash_internal.hpp"
#include "../native_execution_consumer.hpp"
#include "command_scratch_run.hpp"
#include "pine_host_reads.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <type_traits>
#include <variant>
#include <vector>

namespace pineforge::source::detail {
// Immutable after admission. The adapter needs these columns only for the
// continuation fold. Sort offsets once, never a second copy of the keys.
struct StagedValues {
    using Text = order_machine::storage::Text;
    struct Pair { Text key, value; };
    order_machine::storage::Rows<Pair> inputs;
    order_machine::storage::Rows<std::int64_t> timestamps;
    order_machine::storage::Rows<double> rates;
    const std::size_t snapshot_bytes;

    StagedValues(const InputsMap& values, const std::vector<std::int64_t>& times,
                 const std::vector<double>& quotes, const CacheDefaults::LinkWindows& policy,
                 const std::string& directory, ScratchIoPolicy io)
        : inputs(order_machine::storage::make_pool(policy.input_window_bytes, ::pineforge::detail::Store::inputs)),
          timestamps(order_machine::storage::make_pool(policy.fx_window_bytes, ::pineforge::detail::Store::rates)),
          rates(timestamps.pool()), snapshot_bytes(policy.snapshot_window_bytes) {
        auto& pool = *inputs.pool();
        pool.set_scratch(directory, io);
        timestamps.pool()->set_scratch(directory, io);
        inputs.reserve(values.size());
        for (const auto& [key, value] : values)
            inputs.push_back({pool.save(key), pool.save(value)});
        inputs.stable_sort([&](const Pair& lhs, const Pair& rhs) {
            std::array<char, 256> a, b;
            const auto common = std::min(lhs.key.size, rhs.key.size);
            for (std::size_t i = 0; i < common;) {
                const auto n = std::min(common - i, a.size());
                pool.read(lhs.key.offset + i, a.data(), n);
                pool.read(rhs.key.offset + i, b.data(), n);
                if (const int c = std::char_traits<char>::compare(a.data(), b.data(), n))
                    return c < 0;
                i += n;
            }
            return lhs.key.size < rhs.key.size;
        });
        timestamps.reserve(times.size());
        rates.reserve(quotes.size());
        for (auto time : times) timestamps.push_back(time);
        for (auto quote : quotes) rates.push_back(quote);
    }

    void fold(BrokerStateHashSink& f, Text text) const {
        // BrokerStateHashSink::s writes one length followed by the raw bytes.
        f.u(text.size);
        std::array<char, 512> chunk;
        for (std::size_t i = 0; i < text.size;) {
            const auto n = std::min(text.size - i, chunk.size());
            inputs.pool()->read(text.offset + i, chunk.data(), n);
            f.bytes(chunk.data(), n);
            i += n;
        }
    }
};

static void hash_cancellation_tail(BrokerStateHashSink& f, const PineCancellationReceipt& receipt) {
    f.i(receipt.state);
    f.i(receipt.close_claim_release); f.u(receipt.source_incarnation);
    f.i(receipt.source_sequence); f.u(receipt.target_incarnation);
    f.i(receipt.target_owner); f.u(receipt.target_revision);
    f.d(receipt.close_claim_consumed); f.d(receipt.close_claim_retired);
}

void hash_cancellation(BrokerStateHashSink& f, const PineCancellationReceipt& receipt) {
    f.i(static_cast<std::int32_t>(receipt.cause));
    hash_cancellation_tail(f, receipt);
}

// Borrowed for this read only. A null pointer denotes an absent operand,
// including for the common field when this owner has no leg comments.
using ExitCommentFields = std::array<const std::string*, 4>;
ExitCommentFields placement_comment_fields(const CommandScratchRun*, const PlacementSnapshot&);
ExitCommentFields relative_comment_fields(const CommandScratchRun*, const SourceId&, const SourceId&);
ExitCommentFields per_entry_comment_fields(const CommandScratchRun*, const SourceId&, const SourceId&);
} // namespace pineforge::source::detail

namespace pineforge {
namespace {

// The admission journal is source-layer state (the source-runtime extraction): its reflected
// fields fold here, through the source host's extension, exactly as they
// did when this helper lived in the kernel-internal sink header.
void hash_admission_field(BrokerStateHashSink& f, const admission::Field& field) {
    f.s(field.path); f.u(field.value.index());
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, uint64_t>) f.u(value);
        else if constexpr (std::is_same_v<T, int64_t>) f.i(value);
        else if constexpr (std::is_same_v<T, double>) f.d(value);
        else f.s(value);
    }, field.value);
}

void hash_source_series(BrokerStateHashSink& f, const Series<double>& series) {
    f.i(series.size());
    for (int i = 0; i < series.size(); ++i) f.d(series[i]);
}

// A request that reads all of its bars adds no bytes.
void hash_last_bars(BrokerStateHashSink& f, double bar_limit, std::int64_t first_bar_ms) {
    if (bar_limit == 0 && first_bar_ms == std::numeric_limits<std::int64_t>::min()) return;
    f.s("request-last-bars/v1");
    f.d(bar_limit);
    f.i(first_bar_ms);
}

void hash_request_delivery(BrokerStateHashSink& f,
                           const source::PineRequestDelivery& delivery,
                           const char* domain) {
    // Default deliveries add no bytes; the domain distinguishes last from selected.
    if (!delivery.caller_valid && !delivery.eligible && !delivery.actual_complete
        && !delivery.publication_present && !delivery.publication
        && delivery.caller == 0 && delivery.requested_slot == -1
        && !delivery.replay && delivery.replay_caller == 0 && delivery.replay_slot == -1)
        return;
    f.s(domain);
    f.b(delivery.caller_valid);
    f.b(delivery.eligible);
    f.b(delivery.actual_complete);
    f.b(delivery.publication_present);
    f.b(delivery.publication);
    f.u(delivery.caller);
    f.i(delivery.requested_slot);
    f.b(delivery.replay);
    f.u(delivery.replay_caller);
    f.i(delivery.replay_slot);
}

} // namespace

void source::PineRuntimeSecurityCursor::hash_request_state(BrokerStateHashSink& f) const {
    if (request_instance != 0 || caller != 0 || chart_caller != 0 || parent_caller != 0
        || request_selection_enabled || selected_request_available) {
        f.s(kSourceSecurityDomain);
        f.s("pineforge-source-runtime-request/v1");
        f.u(request_instance);
        f.u(caller);
        f.u(chart_caller);
        f.u(parent_caller);
        f.b(request_selection_enabled);
        f.b(selected_request_available);
    }
    // Folded only when set: an unmarked cursor keeps the digest it had.
    if (series_selected_timeframe) f.s("series-selected-timeframe/v1");
    if (next_row != 0) {
        f.s("runtime-request-row/v1");
        f.u(next_row);
    }
    if (gaps_on && lookahead_on && slot_chart != std::numeric_limits<std::int64_t>::min()) {
        f.s("runtime-request-slot-chart/v1");
        f.i(slot_chart);
    }
    hash_last_bars(f, 0, first_bar_ms);
    hash_request_delivery(f, last_request_delivery, "runtime-last-request/v1");
    hash_request_delivery(f, selected_request_delivery, "runtime-selected-request/v1");
    // request_owner_ and request_run_ only reject foreign/stale bindings.
    // Neither the host's address nor its monotonic run generation is state
    // identity. The source instance number is reset with the real run.
}

namespace {

void hash_source_run_identity(BrokerStateHashSink& f,
                              const native_order::RunIdentity& identity) {
    f.s(identity.session_key);
    // The monotonically increasing native generation protects stale handles;
    // it does not change the source-visible state of a fresh run.
    f.u(0);
}
void hash_scratch_digest(BrokerStateHashSink& f,
                         ::pineforge::detail::ScratchStatus status, std::uint64_t digest) {
    if (status != ::pineforge::detail::ScratchStatus::ok)
        throw coded<std::logic_error>(
            status == ::pineforge::detail::ScratchStatus::io_error
                ? RunFailureCode::scratch_io_failed : RunFailureCode::engine_invariant,
            {}, "scratch state digest failed");
    f.u(digest);
}
void hash_scratch_store(BrokerStateHashSink& f,
                        const ::pineforge::detail::CommandScratchStore* store) {
    f.b(store != nullptr);
    if (!store) return;
    // One page of workspace, independent of the record population. The state
    // digest includes order.id, next_handle, record_count and every live row's
    // handle/key/value, without depending on backing or cache placement.
    std::vector<std::byte> page(store->page_size());
    std::uint64_t digest = 0;
    const auto status = store->state_digest({page.data(), page.size()}, digest);
    if (status == ::pineforge::detail::ScratchStatus::io_error)
        ::pineforge::detail::rethrow_carried_scratch_failure(store->carried_failure());
    hash_scratch_digest(f, status, digest);
}
void hash_exit_scratch(BrokerStateHashSink& f,
                       const source::detail::ExitScratchContext* scratch) {
    f.b(scratch != nullptr);
    if (!scratch) return;
    hash_source_run_identity(f, scratch->run);
    f.b(scratch->versions != nullptr);
    f.b(scratch->lots != nullptr); f.b(scratch->working != nullptr);
    hash_scratch_store(f, &scratch->store);
}
void hash_native_handle(BrokerStateHashSink& f, const native_order::RequestHandle& handle) {
    hash_source_run_identity(f, handle.run); f.u(handle.incarnation);
}
void hash_native_handle_vector(BrokerStateHashSink& f,
                               const std::vector<native_order::RequestHandle>& handles) {
    f.u(handles.size());
    for (const auto& handle : handles) hash_native_handle(f, handle);
}
void hash_bound_openings(BrokerStateHashSink&, const native_order::BindOpenings&);
void hash_exit_comments(BrokerStateHashSink& f, const source::detail::ExitCommentFields& fields) {
    if (!fields[0]) return;
    f.s("pine-exit-leg-comments/v1"); f.s(*fields[0]);
    // Profit, loss, trailing in call order. An empty supplied string and
    // an omitted operand can select different text at a later fill.
    for (std::size_t i = 1; i < fields.size(); ++i) {
        f.b(fields[i] != nullptr);
        if (fields[i]) f.s(*fields[i]);
    }
}
void hash_placement(BrokerStateHashSink& f, const source::PlacementSnapshot& value,
                    const source::detail::CommandScratchRun* comments = nullptr, bool fee = true) {
    f.i(static_cast<std::int64_t>(value.family)); f.s(value.source_id); f.s(value.from_entry);
    f.s(value.comment); f.s(value.oca_name); f.i(value.oca_type); f.i(value.qty_type);
    f.d(value.requested_qty); f.d(value.projection_remaining_qty);
    f.d(value.qty_percent); f.d(value.requested_qty_percent); f.b(value.is_long); f.b(value.immediately);
    f.b(value.opening); f.b(value.deferred_cohort);
    // Conditional retirement fact: an untouched placement retains
    // its byte spelling. This receipt decides the filled-limit K1 exception.
    if (value.filled_exit) f.u(0x66696c6c6564ULL);
    f.b(value.reservation_deferred_to_pending_entry);
    // Folded only when set, so a run that never issues a void exit keeps
    // its digest (lane W3B-ENG-GRID).
    if (value.void_issue) f.b(true);
    // Folded only when set, like void_issue (MarginOpeningSwitches::
    // void_flat_global_exit).
    if (value.void_global_issue) f.u(0x766f6964676cULL);
    // Folded only when set, like void_issue: the exit is bound to its entry
    // id, not to lots (ExitBindingRuleSwitches).
    if (value.pending_bound_exit) f.u(0x70656e64ULL);
    // Folded only when set, like void_issue: one entry's bracket of a global
    // exit that covers its position entry by entry (ExitBindingRuleSwitches).
    if (value.per_entry_origin != 0) {
        f.u(0x70657265ULL); f.u(value.per_entry_origin); f.d(value.per_entry_units);
    }
    // Folded only when set, like void_issue (lane W13-ENG-MARGIN-OPP).
    if (value.crosses_zero) f.u(0x7a65726fULL);
    if (!std::isnan(value.follow_up_fill)) f.d(value.follow_up_fill);
    if (value.waypoint_margin_call) f.u(0x77617970ULL);
    f.b(value.fixed_exit_reservation);
    f.b(value.frozen_market_instruction);
    f.d(value.frozen_market_own_units); f.d(value.frozen_market_transaction_units);
    f.b(value.frozen_market_targeted_close); f.b(value.frozen_market_target_was_long);
    f.b(value.direction_gate); f.b(value.affordability_policy_active);
    f.b(value.affordability_close_only);
    f.b(value.rounded_signal_cost_close_only);
    f.b(value.reverse_to); f.b(value.replaced_opening); f.b(value.replacement_predecessor_market);
    f.b(value.terms_priced_reverse);
    f.d(value.frozen_reversal_transaction);
    f.i(value.opening_at_placement); f.u(value.sequential_group); f.u(value.sequential_rank);
    f.b(value.has_full_entry_bracket);
    hash_source_run_identity(f, value.paired_reversal_parent.run);
    f.u(value.paired_reversal_parent.incarnation);
    hash_source_run_identity(f, value.preserved_by_close_all.run);
    f.u(value.preserved_by_close_all.incarnation);
    f.i(value.preserved_close_all_bar);
    hash_source_run_identity(f, value.bracket_origin.run);
    f.u(value.bracket_origin.incarnation);
    // An ordinary placement retains its existing fold.
    if (value.fresh_origin_bypass) f.u(0x66726573686f7267ULL);
    f.u(value.source_sequence);
    f.u(value.command_ordinal); f.u(value.placement_open_epoch);
    f.u(value.command_sequence);
    f.u(value.close_callsite_token); f.u(value.close_batch_calls);
    f.s(value.close_first_id); f.d(value.send_close);
    f.d(value.short_margin_per_price_unit);
    f.d(value.send_close_equity); f.b(value.close_retire_ledger_whole);
    f.d(value.long_margin_per_price_unit);
    f.i(value.placement_script_open_ms);
    f.i(value.placement_sub_open_ms); f.i(value.projection_created_bar);
    f.b(value.projection_created_bar_pinned);
    f.i(value.projection_position_side); f.b(value.projection_after_close);
    // Folded only when set, so a run without a close-first entry keeps its
    // digest.
    if (value.close_first_entry) f.u(0x636c6f7365666972ULL);
    if (value.signal_price_refused) f.u(0x7369677265667573ULL);
    if (value.pooc_old_exit_cancel_flip) f.u(0x706f6f63666c6970ULL);
    f.b(value.projection_over_pyramiding);
    // Folded only when set, so every run without a co-placed #1141 stop keeps
    // its established digest while a stop that carries the fact to a later bar
    // stays distinct in the state hash.
    if (value.coplaced_stop_over_pyramiding) f.u(0x636f706c61636564ULL);
    f.b(value.projection_opposite_market_predecessor);
    f.u(value.projection_predecessor);
    f.u(value.chain_origin_sequence);
    f.u(value.recreated_after_named_cancelled_entry_incarnation);
    f.u(value.named_cancel_surviving_exit_incarnation);
    f.b(value.retained_parent_topology);
    f.b(value.defer_until_post_parent_calculation);
    f.b(value.projection_predecessor_market); f.b(value.projection_predecessor_exit);
    f.b(value.projection_created_during_coof); f.b(value.projection_coof_at_terminal);
    f.b(value.projection_coof_mid_bar); f.d(value.forced_execution_price);
    if (!std::isnan(value.forced_waypoint_print)) {
        f.u(0x7761797074ULL); f.d(value.forced_waypoint_print);
    }
    if (value.coof_open_stop_next_waypoint) f.u(0x6f70656e73746f70ULL);
    if (value.market_cascade_depth) { f.s("market-cascade-depth"); f.u(value.market_cascade_depth); }
    // The zero of a retired field: without it every stored digest would move.
    f.d(0.0);
    f.d(value.projection_default_stop_equity);
    f.d(value.projection_default_stop_signal_close);
    f.d(value.projection_explicit_equity); f.d(value.projection_explicit_signal_close);
    f.d(value.projection_affordability_equity);
    f.d(value.projection_affordability_signal_price);
    f.d(value.projection_affordability_held_qty);
    f.d(value.sizing.equity); f.d(value.sizing.price);
    f.d(value.sizing.fx); f.d(value.sizing.mark); f.d(value.sizing.frozen_units);
    f.b(value.sizing.at_fill);
    // Folded only under a cash commission with a percent-of-equity default
    // quantity (the folded run configuration decides; every mark records it),
    // so every other run keeps its digest (the cash-sizing fee correction).
    if (fee && !std::isnan(value.sizing.strategy_equity)) f.d(value.sizing.strategy_equity);
    if (value.sizing.placement_evaluation) {
        f.s("pine-history-placement/v1"); f.u(value.sizing.placement_evaluation);
        f.b(value.history_cancel_close); f.b(value.history_whole_lot_close);
    }
    f.d(value.exit_levels.limit); f.d(value.exit_levels.stop);
    f.d(value.exit_levels.trail_points); f.d(value.exit_levels.trail_offset);
    f.d(value.exit_levels.trail_price); f.d(value.exit_levels.profit_ticks);
    f.d(value.exit_levels.loss_ticks);
    f.d(value.trail_activation_level); f.d(value.retained_trail_best);
    admission::reflect(value.market_admission, "placement.market_admission",
        [&](const admission::Field& field) { hash_admission_field(f, field); });
    f.i(static_cast<std::int64_t>(value.birth.cause())); f.i(value.birth.bar());
    f.i(value.birth.timestamp()); f.i(static_cast<std::int64_t>(value.birth.cursor().domain()));
    f.i(static_cast<std::int64_t>(value.birth.cursor().position()));
    f.i(value.birth.cursor().index()); f.i(value.birth.cursor().count());
    f.d(value.birth.cursor_price()); f.u(value.birth.first_fill()); f.u(value.birth.last_fill());
    f.u(value.birth.evaluation_ordinal()); f.i(static_cast<std::int64_t>(value.birth_reach));
    f.b(value.leg_activation.bounds().has_value());
    if (value.leg_activation.bounds()) {
        f.i(value.leg_activation.bounds()->position_cycle);
        f.i(value.leg_activation.bounds()->stop_first_bar);
        f.i(value.leg_activation.bounds()->limit_first_bar);
    }
    f.b(value.exit_activation.evidence().has_value());
    if (value.exit_activation.evidence()) {
        const auto& evidence = *value.exit_activation.evidence();
        f.i(evidence.position_cycle); f.i(evidence.entry_bar); f.i(evidence.direction);
        f.d(evidence.cursor_price); f.d(evidence.stop_level); f.d(evidence.limit_level);
        f.b(evidence.limit_continuation.has_value());
        if (evidence.limit_continuation) {
            f.i(static_cast<std::int64_t>(evidence.limit_continuation->cause));
            f.u(evidence.limit_continuation->observed_fill_sequence);
        }
    }
    value.legs.visit(f);
    f.b(value.restored_after_margin);
    f.b(value.reservation_expansion.capture().has_value());
    if (value.reservation_expansion.capture()) {
        const auto& capture = *value.reservation_expansion.capture();
        f.i(capture.position_cycle); f.i(static_cast<std::int64_t>(capture.side));
        f.b(capture.first_later_admission.has_value());
        if (capture.first_later_admission) f.u(*capture.first_later_admission);
    }
    f.b(value.reservation_growth_source.reservation_owner().has_value());
    if (value.reservation_growth_source.reservation_owner())
        f.u(*value.reservation_growth_source.reservation_owner());
    f.u(value.reservation_growth_owner_incarnation);
    f.b(value.stop_limit_activated); f.i(value.coof_cascade_seg_i);
    f.b(value.coof_cascade_inflight_fires); f.b(value.paired_flat_market_candidate);
    f.d(value.paired_flat_market_own_qty); f.d(value.paired_flat_market_signal_close);
    f.d(value.paired_flat_market_signal_equity);
    f.d(value.paired_flat_market_signal_margin_pct);
    f.d(value.paired_flat_market_signal_pointvalue); f.d(value.paired_flat_market_signal_fx);
    f.i(value.paired_flat_market_peer_seq); f.d(value.paired_flat_market_transaction_qty);
    f.i(value.signal_close_mc_bar); f.u(value.signal_close_mc_entry_incarnation);
    f.u(value.signal_close_mc_fill_seq); f.d(value.signal_close_mc_remaining_qty);
    f.b(value.pooc_global_full_exit_dynamic_qty);
    f.b(value.pooc_global_full_exit_tracks_bound_adds);
    f.b(value.pooc_global_full_exit_bound_add);
    f.i(static_cast<std::int32_t>(value.cancellation.cause));
    source::detail::hash_cancellation_tail(f, value.cancellation);
    if (comments) hash_exit_comments(f, source::detail::placement_comment_fields(comments, value));
}

void hash_short_seed_plan(BrokerStateHashSink& f, const source::ShortSeedPlan& value) {
    hash_native_handle(f, value.long_entry); hash_native_handle(f, value.materialize_long);
    hash_native_handle(f, value.final_short); f.s(value.seed_id); f.s(value.long_entry_id);
    f.s(value.final_short_id); f.s(value.materialize_label); f.d(value.seed_qty);
    f.i(value.seed_cycle); f.b(value.active); f.b(value.report_swap_pending);
}

void hash_native_intent(BrokerStateHashSink& f, const native_order::OrderIntent& intent) {
    f.u(intent.index());
    if (const auto* reduce = std::get_if<native_order::Reduce>(&intent)) {
        f.u(reduce->size.index());
        if (const auto* units = std::get_if<native_order::ExplicitUnits>(&reduce->size)) f.d(units->units);
    } else if (const auto* transact = std::get_if<native_order::Transact>(&intent)) {
        f.d(transact->signed_units);
        if (transact->roundoff != 0.0) {
            f.s("quantity remainder");
            f.d(transact->roundoff);
        }
    } else if (const auto* reverse = std::get_if<native_order::ReverseTo>(&intent)) {
        f.d(reverse->signed_units);
    } else if (const auto* sized = std::get_if<native_order::HostSized>(&intent)) {
        f.i(static_cast<std::int64_t>(sized->kind)); f.b(sized->side.has_value());
        if (sized->side) f.i(static_cast<std::int64_t>(*sized->side));
    } else if (const auto* core_sized = std::get_if<native_order::Sized>(&intent)) {
        // A core-sized opening carries its whole quantity in the basis, so the
        // source fingerprint must separate two commands that differ only there.
        f.i(static_cast<std::int64_t>(core_sized->side));
        f.u(core_sized->basis.index());
        if (const auto* cash = std::get_if<native_order::CashValue>(&core_sized->basis)) {
            f.d(cash->cash);
        } else {
            f.d(std::get<native_order::EquityFraction>(core_sized->basis).fraction);
        }
        f.i(static_cast<std::int64_t>(core_sized->time));
        f.i(static_cast<std::int64_t>(core_sized->price));
        f.i(static_cast<std::int64_t>(core_sized->grid_policy));
        f.b(core_sized->reserve_percent_fee);
    }
}

// Saved calls already carry the rates in effect when they were made.
template<class Sink>
void hash_margins(Sink& f, const source::PineStrategyConfig& config,
                  const source::PineStrategyHost* host = nullptr) {
    const auto terms = host ? host->order_configuration(config) : config.with_margins();
    f.d(terms.margin_long);
    f.d(terms.margin_short);
}

// Keep the original amount and unit bytes for an empty or single limit.
// Hash declarations in unit order, independently of when they arrived.
void hash_loss_limit(BrokerStateHashSink& f, const source::PineLossLimit& limit) {
    if (!limit.amounts[0] && !limit.amounts[1]) {
        f.d(0.0); f.b(false);
    }
    for (bool percent : {false, true}) {
        if (const auto& amount = limit.amounts[percent]) {
            f.d(*amount); f.b(percent);
        }
    }
}

// The daily limit of filled orders. The first value and the three bytes after
// the limit belonged to retired fields: without them every stored digest would move.
void hash_fill_limit(BrokerStateHashSink& f, bool limited, bool attached, int limit) {
    f.i(limited || attached ? 0 : 1); f.i(limit);
    f.b(limited); f.b(limited); f.b(limited);
}

void hash_native_request(BrokerStateHashSink& f, const native_order::Request& request) {
    hash_native_intent(f, request.intent);
    f.s(request.label); f.s(request.comment);
    if (request.fill_priority.open || request.fill_priority.path) {
        f.s("fill priority");
        f.u(request.fill_priority.open);
        f.u(request.fill_priority.path);
    }
    f.u(request.trigger.index());
    if (const auto* limit = std::get_if<native_order::Limit>(&request.trigger)) f.d(limit->price);
    else if (const auto* stop = std::get_if<native_order::Stop>(&request.trigger)) f.d(stop->price);
    else if (const auto* stop_limit = std::get_if<native_order::StopLimit>(&request.trigger)) {
        f.d(stop_limit->stop); f.d(stop_limit->limit);
    } else if (const auto* trail = std::get_if<native_order::Trail>(&request.trigger)) {
        f.d(trail->offset); f.b(trail->arm_price.has_value());
        if (trail->arm_price) f.d(*trail->arm_price);
    }
    f.u(request.capacity.index());
    f.u(request.owner.index());
    if (const auto* wait = std::get_if<native_order::WaitForApplied>(&request.owner)) {
        hash_native_handle(f, wait->parent);
    } else if (const auto* opening = std::get_if<native_order::BindOpening>(&request.owner)) {
        hash_native_handle(f, opening->opening); f.i(opening->cycle);
    } else if (const auto* openings = std::get_if<native_order::BindOpenings>(&request.owner)) {
        hash_bound_openings(f, *openings);
    } else if (const auto* cohort = std::get_if<native_order::BindCohort>(&request.owner)) {
        f.u(cohort->cohort.value);
    }
    f.u(request.group.index());
    if (const auto* group = std::get_if<native_order::Member>(&request.group)) {
        f.u(group->group); f.i(group->cohort); f.i(static_cast<std::int64_t>(group->effect));
    }
}
} // namespace

void source::PineExecutionAdapter::stage_values(
        const StagedConfiguration& staged, const InputsMap& inputs,
        const std::vector<std::int64_t>& times, const std::vector<double>& rates,
        const CacheDefaults::LinkWindows& policy, const std::string& directory, ScratchIoPolicy io) {
    auto values = std::make_shared<const detail::StagedValues>(inputs, times, rates, policy, directory, io);
    staged_ = {staged.syminfo, {}, staged.chart_timezone, staged.account_fx, {}, {},
               staged.quantity_grid, staged.instrument_feeds};
    staged_values_ = std::move(values);
    configure_pending(policy);
    refresh_pending_view();
}

std::size_t source::PineExecutionAdapter::snapshot_window_bytes() const noexcept {
    return staged_values_ ? staged_values_->snapshot_bytes : CacheDefaults::LinkWindows{}.snapshot_window_bytes;
}

void source::PineExecutionAdapter::set_staged_configuration(const StagedConfiguration& staged) {
    set_staged_configuration(staged, {});
}

void source::PineExecutionAdapter::set_staged_configuration(
        const StagedConfiguration& staged, const CacheDefaults::LinkWindows& policy) {
    stage_values(staged, staged.inputs, staged.account_fx_effective_from_ms,
                 staged.account_fx_per_quote, policy, {}, {});
}

std::pair<std::size_t, std::size_t> source::PineExecutionAdapter::staged_cache_bytes() const noexcept {
    if (!staged_values_) return {};
    return {staged_values_->inputs.pool()->usage().resident_bytes,
            staged_values_->timestamps.pool()->usage().resident_bytes};
}

void source::PineExecutionAdapter::hash_state(BrokerStateHashSink& f) const {
    f.s(kSourceAdapterDomain);
    hash_exit_scratch(f, exit_scratch_.get());
    f.u(source_sequence_); f.u(command_ordinal_); f.u(broker_open_epoch_);
    if (projection_.adjustment() != 0.0) {
        f.s("order-projection/v1");
        f.d(projection_.adjustment());
    }
    if (projection_.restored_at() != 0 || !projection_.plays().empty()) {
        f.s("order-book/v1");
        f.u(projection_.restored_at());
        f.u(projection_.plays().size());
        for (const auto& play : projection_.plays()) {
            f.u(play.call);
            f.d(play.units.signed_units); f.d(play.units.roundoff);
            f.b(play.close); f.s(play.id);
        }
    }
    if (trade_scratch_run_ && trade_scratch_run_->claims_released_through) {
        f.s("released-claims/v1");
        f.u(trade_scratch_run_->claims_released_through);
    }
    if (trade_scratch_run_ && !trade_scratch_run_->reserved_orders.empty()) {
        f.s("reserved-orders/v1");
        f.u(trade_scratch_run_->reserved_orders.size());
        for (const auto& id : trade_scratch_run_->reserved_orders) f.s(id);
    }
    f.i(last_broker_open_ms_); f.u(source_command_sequence_); f.b(host_ != nullptr);
    if (config_.calc_on_every_history_tick) {
        f.b(history_declared_pooc_); f.b(history_declared_coof_);
        f.s("pine-history-execution/v1"); f.i(static_cast<int>(config_.varip_storage));
        f.u(history_evaluation_);
        // Fold the observed prefix, never the admission scan's future bars.
        if (!history_coverage_.empty()) f.u(history_observations_digest_);
    } else {
        f.b(config_.process_orders_on_close); f.b(config_.calc_on_order_fills);
    }
    f.d(config_.initial_capital); f.i(config_.default_qty_type); f.d(config_.default_qty_value);
    f.i(config_.pyramiding); f.d(config_.commission_value); f.i(config_.commission_type);
    f.i(config_.slippage); hash_margins(f, config_, pine_view_of(host_));
    f.b(config_.close_entries_rule_any); f.b(config_.src_series_active);
    if (config_.backtest_fill_limits_assumption > 0) f.i(config_.backtest_fill_limits_assumption);
    if (config_.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders) {
        f.s("max-unfilled-orders/v1"); f.u(config_.max_unfilled_orders);
    }
    f.s(staged_.syminfo.ticker); f.s(staged_.syminfo.tickerid); f.s(staged_.syminfo.currency);
    f.s(staged_.syminfo.basecurrency); f.s(staged_.syminfo.type); f.s(staged_.syminfo.timezone);
    f.s(staged_.syminfo.session); f.s(staged_.syminfo.volumetype); f.s(staged_.syminfo.description);
    if (staged_.syminfo.session_kind != "regular") f.s(staged_.syminfo.session_kind);
    // The run's own hash holds the listed days, each of them once it counts.
    hash_symbol_metadata(f, staged_.syminfo, false);
    f.d(staged_.syminfo.mintick); f.d(staged_.syminfo.pointvalue); f.d(staged_.syminfo.qty_step); staged_.syminfo.tick_table.hash_into(f);
    f.s(staged_.chart_timezone); f.d(staged_.account_fx);
    f.u(staged_values_ ? staged_values_->timestamps.size() : 0);
    if (staged_values_) for (const auto timestamp : staged_values_->timestamps) f.i(timestamp);
    f.u(staged_values_ ? staged_values_->rates.size() : 0);
    if (staged_values_) for (const auto rate : staged_values_->rates) f.d(rate);
    f.b(staged_.quantity_grid.has_value()); if (staged_.quantity_grid) f.d(*staged_.quantity_grid);
    // The continuation digest already covers the bars of the requested
    // feeds. Only their keys and sizes belong in this fold.
    if (!staged_.instrument_feeds.empty()) {
        f.u(staged_.instrument_feeds.size());
        for (const auto& feed : staged_.instrument_feeds) {
            f.s(feed.instrument);
            f.s(feed.tf);
            f.u(feed.bars);
            f.u(feed.columns);
        }
    }
    f.u(staged_values_ ? staged_values_->inputs.size() : 0);
    if (staged_values_) for (const auto& input : staged_values_->inputs) {
        staged_values_->fold(f, input.key);
        staged_values_->fold(f, input.value);
    }
    const bool fee = default_sizing_reserves_cash_fee();
    const auto* comments = trade_scratch_run_.get();
    f.u(pending_bracket_legs_.size());
    for (const auto& leg : pending_bracket_legs_) {
        hash_native_request(f, leg.request); hash_placement(f, leg.snapshot, comments, fee);
        f.s(leg.replacement_key); f.u(leg.family_key);
    }
    f.u(pending_entries_.size());
    for (const auto& entry : pending_entries_) {
        hash_native_request(f, entry.request); hash_placement(f, entry.snapshot, comments, fee);
        f.s(entry.replacement_key);
        // Folded only when set, so an entry that does not follow a pooc flatten keeps its digest.
        if (entry.follows_pooc_flatten) f.b(entry.follows_pooc_flatten);
        // Folded only when set, so an entry without an intervening close keeps its digest.
        if (entry.intervening_close) f.b(entry.intervening_close);
    }
    f.u(delayed_market_orders_.size());
    for (const auto& order : delayed_market_orders_) {
        hash_native_request(f, order.request); hash_placement(f, order.snapshot, comments, fee);
        f.s(order.replacement_key); f.u(order.release_open_epoch);
        f.b(order.execute_at_open);
    }
    f.u(pending_same_bar_commands_.size());
    for (const auto& command : pending_same_bar_commands_) {
        hash_native_request(f, command.request); hash_placement(f, command.snapshot, comments, fee);
        f.s(command.replacement_key); f.b(command.opening);
        if (command.unbatched_request && command.unbatched_snapshot) {
            f.u(0x756e626174636865ULL);
            hash_native_request(f, *command.unbatched_request);
            hash_placement(f, *command.unbatched_snapshot, comments, fee);
            const auto& context = command.unbatched_context;
            f.d(context.current); f.d(context.limit_price); f.d(context.stop_price);
            f.b(context.default_sized); f.b(context.priced); f.b(context.reverses);
            f.b(context.opposite_opening_pending); f.b(context.pure_stop_entry);
            f.b(context.coof_market_next_open); f.b(context.coof_priced_next_open);
            f.b(context.coof_market_at_second_extreme); f.b(context.paired_all_in_reentry);
        }
    }
    f.u(source_shadow_pending_.size());
    for (const auto& shadow : source_shadow_pending_) {
        hash_placement(f, shadow.snapshot, comments, fee); f.s(shadow.label);
    }
    f.d(pending_same_bar_close_qty_);
    f.u(pending_relative_exits_.size());
    for (const auto& exit : pending_relative_exits_) {
        if (exit.placement_evaluation) {
            f.s("pine-history-relative-exit/v1"); f.u(exit.placement_evaluation);
        }
        f.s(exit.exit_id); f.s(exit.from_entry); f.d(exit.trail_points); f.d(exit.trail_offset);
        f.d(exit.trail_price); f.d(exit.qty_percent); f.s(exit.comment); f.d(exit.qty);
        f.d(exit.requested_qty_percent);
        f.s(exit.oca_name); f.d(exit.profit_ticks); f.d(exit.loss_ticks);
        if (exit.has_priced_limit || exit.has_priced_stop) {
            f.s("relative-exit-prices/v1");
            f.b(exit.has_priced_limit);
            f.b(exit.has_priced_stop);
        }
        // Folded only when set, like PlacementSnapshot::void_global_issue.
        if (exit.void_global) f.u(0x766f6964676cULL);
        if (exit.reservation_sequence != 0) {
            f.s("relative-exit-reservation/v1"); f.u(exit.reservation_sequence);
        }
        if (comments) hash_exit_comments(f, detail::relative_comment_fields(comments, exit.exit_id, exit.from_entry));
    }
    // The anchored-leg integration: folded only while a leg is anchored, so every run that
    // anchors none keeps its established hash.
    if (!anchored_relative_legs_.empty() || anchored_relative_stats_.anchored != 0
        || materializing_parent_.incarnation != 0) {
        f.s("pineforge-source-anchored-legs/v1");
        f.u(anchored_relative_stats_.anchored); f.u(anchored_relative_stats_.adopted);
        f.u(anchored_relative_stats_.withdrawn); f.u(materializing_parent_.incarnation);
        f.i(anchored_cohort_sequence_);
        f.u(anchored_relative_legs_.size());
        for (const auto& leg : anchored_relative_legs_) {
            f.s(leg.exit_id); f.s(leg.from_entry); f.u(static_cast<std::uint64_t>(leg.family));
            f.u(leg.handle.incarnation); f.u(leg.parent.incarnation); f.b(leg.parent_long);
            f.d(leg.operand_ticks); f.d(leg.trail_offset);
            hash_native_request(f, leg.request);
            // hash_native_request predates anchors; an anchored leg's own
            // spelling is folded here.
            if (const auto* anchor = std::get_if<native_order::FromOwnerFill>(
                    &leg.request.anchor)) {
                f.d(anchor->offset); f.b(anchor->ticks);
                f.u(static_cast<std::uint64_t>(anchor->rounding));
            }
            f.b(leg.armed); f.d(leg.installed_level);
        }
    }
    // The named definition also remembers which opening orders its last call covered.
    // Only named exits write that suffix; the global record keeps its original spelling.
    if (!per_entry_exits_.empty()) {
        f.s("pineforge-source-per-entry-exits/v1");
        f.u(per_entry_exits_.size());
        for (const auto& exit : per_entry_exits_) {
            f.s(exit.exit_id); f.i(exit.cycle); f.b(exit.long_side);
            if (!exit.from_entry.empty()) {
                f.s("named-per-entry-exit/v1");
                f.s(exit.from_entry);
                f.u(exit.last_call);
                if (!exit.group().empty()) {
                    f.s("shared-per-entry-exit-group/v1");
                    f.s(exit.group());
                }
            }
            f.d(exit.profit_ticks); f.d(exit.loss_ticks); f.s(exit.comment());
            f.d(exit.requested_qty_percent);
            f.u(exit.children.size());
            for (const auto& child : exit.children) {
                f.u(child.origin); f.d(child.fill_price); f.d(child.units); f.b(child.consumed);
            }
            if (comments) hash_exit_comments(f, detail::per_entry_comment_fields(comments, exit.exit_id, exit.from_entry));
        }
    }
    f.u(pending_coof_requests_.size());
    for (const auto& queued : pending_coof_requests_) {
        hash_native_request(f, queued.request); hash_placement(f, queued.snapshot, comments, fee);
        f.s(queued.replacement_key); f.b(queued.opening); f.u(queued.family_key);
        f.b(queued.next_open);
    }
    f.u(pending_margin_revivals_.size());
    for (const auto& queued : pending_margin_revivals_) {
        hash_placement(f, queued.snapshot, comments, fee); f.i(queued.decline_bar);
    }
    hash_native_handle_vector(f, first_open_newborns_);
    // No decision reads this log. Each receipt enters the digest once.
    f.u(dropped_close_count_); f.u(dropped_close_digest_);
    f.u(open_entry_fees_.size());
    for (const auto& fee : open_entry_fees_) {
        hash_native_handle(f, fee.opening); f.s(fee.source_id); f.d(fee.units);
        f.d(fee.nonpercent_fee);
    }
    // Fold the final prefix once and the current bar's tail in full.
    NativeExecutionConsumer::ClosedTradePrefix trade_prefix{};
    std::int64_t last_cycle = 0;
    double held_units = 0.0;
    if (host_) {
        trade_prefix = NativeExecutionConsumer::bound(*host_).closed_trade_prefix();
        // The existing hash slots encode the last opening (also while flat)
        // and the physical side, independently of notification delivery.
        last_cycle = NativeExecutionConsumer::last_opened_cycle(*host_);
        held_units = host_->BacktestEngine::live_position_size();
    }
    const std::size_t phase_end = trade_prefix.base + trade_exit_phase_.size();
    const auto* phase_consumer = host_ ? &NativeExecutionConsumer::bound(*host_) : nullptr;
    f.u(phase_end);
    if (phase_consumer && phase_consumer->exit_phases_restarted()) {
        // Preserve the sink-off hash's raw reset marker AND its phase bytes.
        // The bounded transform applies the sealed bytes to this incoming
        // hash, rather than substituting a different digest representation.
        f.u(0); f.u(BrokerStateHashSink{}.h);
        f.h = phase_consumer->replay_sealed_exit_phases(f.h);
        for (const auto phase : trade_exit_phase_) f.u(phase);
    } else {
        if (exit_phase_final_ < trade_prefix.base)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                           "hashed exit-phase fold precedes the sealed prefix");
        f.u(exit_phase_final_); f.u(exit_phase_digest_);
        for (std::size_t index = exit_phase_final_; index < phase_end; ++index)
            f.u(trade_exit_phase_.at(index - trade_prefix.base));
    }
    std::vector<std::uint64_t> current_debit_ordinals;
    current_debit_ordinals.reserve(current_debited_applied_ordinals_.size());
    for (const auto ordinal : current_debited_applied_ordinals_) current_debit_ordinals.push_back(ordinal);
    std::sort(current_debit_ordinals.begin(), current_debit_ordinals.end());
    f.u(current_debit_ordinals.size());
    for (const auto ordinal : current_debit_ordinals) f.u(ordinal);
    std::vector<std::uint64_t> intraday_relabel_ordinals;
    intraday_relabel_ordinals.reserve(intraday_loss_relabel_ordinals_.size());
    for (const auto ordinal : intraday_loss_relabel_ordinals_)
        intraday_relabel_ordinals.push_back(ordinal);
    std::sort(intraday_relabel_ordinals.begin(), intraday_relabel_ordinals.end());
    f.u(intraday_relabel_ordinals.size());
    for (const auto ordinal : intraday_relabel_ordinals) f.u(ordinal);
    std::vector<std::uint64_t> shadowed_openings, dated_openings;
    for (const auto& row : opening_exit_facts_) {
        if (row.second.shadowed) shadowed_openings.push_back(row.first);
        if (row.second.applied || row.second.units > 0.0) dated_openings.push_back(row.first);
    }
    std::sort(shadowed_openings.begin(), shadowed_openings.end());
    f.u(shadowed_openings.size());
    for (const auto opening : shadowed_openings) f.u(opening);
    if (!dated_openings.empty()) {
        std::sort(dated_openings.begin(), dated_openings.end());
        f.s("percent-limit-opening-order/v1"); f.u(dated_openings.size());
        for (const auto id : dated_openings) {
            const auto& opening = opening_exit_facts_.at(id);
            f.u(id); f.u(opening.applied); f.d(opening.units);
        }
    }
    // Keep the empty slots for named cancellations and close balances.
    f.u(0); f.u(0);
    // The retired reservation model's two maps and two per-site maps fold as
    // the empty maps they always were outside a multi-call close site.
    f.u(0); f.u(0); f.u(0); f.u(0);
    // No close batch: no sites, no bar, no queue and no reserved units.
    f.u(0); f.i(-1); f.u(0); f.d(0.0); f.d(0.0);
    f.u(last_applied_ordinal_);
    f.i(entry_attempt_bar_); f.u(entry_attempts_on_bar_);
    f.b(materializing_relative_);
    f.i(last_cycle);
    f.i((held_units > 0.0) - (held_units < 0.0));
    f.u(next_sequential_group_);
    f.b(source_batch_mutated_);
    f.b(coof_recalc_active_); f.b(coof_first_open_);
    f.u(coof_market_entry_recalc_incarnation_);
    f.u(coof_market_entry_recalc_fill_seq_); f.u(coof_current_fill_seq_);
    // Live only inside a fill recalculation (NaN otherwise); folded then so
    // the idle digest keeps its prior form.
    if (coof_recalc_active_) f.d(coof_fill_cursor_t_);
    if (coof_recalc_active_ && !std::isnan(coof_fill_target_print_)) {
        f.u(0x7761797466ULL); f.d(coof_fill_target_print_);
    }
    if (coof_recalc_active_) f.b(coof_fill_forced_);
    const auto& coof_coord = coof_context_.coordinate;
    f.u(coof_coord.ordinal); f.i(coof_coord.interval_index); f.i(coof_coord.open_ms);
    f.i(coof_coord.eligible_open_ms); f.i(coof_coord.last_traded_close_ms);
    f.i(coof_coord.next_period_open_ms); f.i(coof_coord.next_input_open_ms);
    f.i(coof_coord.effective_time_ms); f.i(coof_coord.source_price_time_ms);
    f.i(static_cast<std::int64_t>(coof_coord.provenance));
    f.i(static_cast<std::int64_t>(coof_coord.path_phase));
    f.i(static_cast<std::int64_t>(coof_coord.completion)); f.i(coof_context_.decision_floor_ms);
    const auto hash_coof_interval = [&](const native_calendar::NativeInterval& interval) {
        f.i(interval.open_ms); f.i(interval.eligible_open_ms); f.i(interval.last_traded_close_ms);
        f.i(interval.next_period_open_ms); f.i(interval.next_input_open_ms);
    };
    hash_coof_interval(coof_context_.input_interval);
    hash_coof_interval(coof_context_.script_interval);
    f.i(coof_context_.sub_index); f.i(coof_context_.sub_count);
    f.b(coof_context_.is_terminal_sub_bar); f.i(coof_context_.sub_bar_open_ms);
    f.i(coof_context_.script_bar_open_ms);
    f.b(coof_context_.driver_statistics.intrabar_path_enabled);
    f.i(coof_context_.driver_statistics.sub_bars_per_script_bar);
    f.i(coof_context_.driver_statistics.samples_per_sub_bar);
    f.u(coof_context_.driver_statistics.sub_bars_processed);
    f.u(coof_context_.driver_statistics.sample_ticks_processed);
    f.d(coof_script_bar_.open); f.d(coof_script_bar_.high); f.d(coof_script_bar_.low);
    f.d(coof_script_bar_.close); f.d(coof_script_bar_.volume); f.i(coof_script_bar_.timestamp);
    f.b(coof_script_bar_valid_);
    // No decision reads this log. Fold it once per new bar.
    f.u(pooc_close_basis_count_); f.i(pooc_close_basis_last_bar_); f.u(pooc_close_basis_digest_);
    f.d(pooc_open_basis_); f.i(pooc_open_script_bar_); f.i(close_all_pending_script_bar_);
    f.d(last_fx_rate_); f.i(position_open_script_bar_); f.u(position_open_epoch_); f.i(position_open_bar_index_);
    f.u(static_cast<std::uint64_t>(position_open_phase_));
    f.b(position_open_priced_);
    f.i(last_margin_call_script_bar_); f.i(pooc_close_checkpoint_deferred_ms_);
    f.u(last_margin_call_event_ordinal_);
    f.u(last_margin_call_entry_incarnation_); f.i(last_margin_call_position_cycle_);
    f.b(last_margin_call_at_script_close_);
    f.d(last_margin_call_closed_units_); f.d(last_margin_call_remaining_units_);
    f.i(signal_close_mc_event_bar_);
    f.i(signal_close_mc_position_cycle_); f.u(signal_close_mc_entry_incarnation_);
    f.u(signal_close_mc_fill_seq_); f.d(signal_close_mc_before_qty_);
    f.d(signal_close_mc_remaining_qty_); f.i(risk_coof_direct_script_bar_);
    f.u(cap_latest_fill_);
    f.d(policy_script_bar_.open); f.d(policy_script_bar_.high);
    f.d(policy_script_bar_.low); f.d(policy_script_bar_.close);
    f.d(policy_script_bar_.volume); f.i(policy_script_bar_.timestamp);
    f.b(policy_script_bar_valid_);
    // Market-add provenance. It used to ride the
    // generic lot as PyramidEntry::market_pyramid_add; it is adapter state
    // now, so the source extension folds it. Unordered container: sort the
    // keys, exactly like trail_state_at_open_ below.
    std::vector<std::uint64_t> market_add_keys(market_pyramid_adds_.begin(),
                                               market_pyramid_adds_.end());
    std::sort(market_add_keys.begin(), market_add_keys.end());
    f.u(market_add_keys.size());
    for (const auto key : market_add_keys) f.u(key);
    std::vector<std::uint64_t> trail_open_keys;
    trail_open_keys.reserve(trail_state_at_open_.size());
    for (const auto& row : trail_state_at_open_) trail_open_keys.push_back(row.first);
    std::sort(trail_open_keys.begin(), trail_open_keys.end());
    f.u(trail_open_keys.size());
    for (const auto key : trail_open_keys) {
        const auto& state = trail_state_at_open_.at(key);
        f.u(key); f.b(state.activated); f.d(state.best_price);
        f.d(state.current_level); f.u(state.activation_ordinal);
    }
    // The trails re-priced for the bar in flight (carried trail tick reach),
    // empty between bars; folded only while set, so every run without one
    // keeps its digest.
    if (!carried_trail_retunes_.empty()) {
        f.u(carried_trail_retunes_.size());
        for (const auto& [handle, distance] : carried_trail_retunes_) {
            f.u(handle.incarnation); f.d(distance);
        }
    }
    f.b(stream_mode_);
    // Keep the v4 slots: the extra loss key was unset by default, and the
    // equity day and the settlement day now always hold the same key.
    f.i(day_ledger_.current_day); f.i(std::numeric_limits<std::int64_t>::min());
    f.i(day_ledger_.consecutive_loss_days);
    f.i(day_ledger_.current_day); f.d(day_ledger_.intraday_start_equity);
    f.d(day_ledger_.day_open_net);
    // Decision state only under an intraday loss rule (lane W8A-SIGSTATE-1
    // R4); folded only then, so every run without one keeps its digest.
    const auto limits = capture_replay_risk_config();
    if (limits.intraday_loss.active()) f.i(day_ledger_.intraday_start_script_bar);
    f.i(risk_.direction); f.i(limits.max_cons_loss_days);
    hash_loss_limit(f, limits.drawdown);
    hash_loss_limit(f, limits.intraday_loss);
    f.d(limits.max_position_size); f.b(risk_.halted);
    f.d(risk_.observed_peak_equity); f.d(risk_.observed_max_drawdown);
    // The byte of a retired field: without it every stored digest would move.
    f.i(risk_.intraday_block_day); f.b(false);
    // Decision state of the max-drawdown rule, folded only under a drawdown
    // limit, so every run without one keeps its digest.
    if (limits.drawdown.active()) f.d(risk_.fill_peak_equity);
    hash_short_seed_plan(f, short_seed_);
    hash_short_seed_plan(f, pending_short_seed_.plan);
    f.u(pending_short_seed_.expected_open_epoch); f.b(pending_short_seed_.ready);
    hash_native_handle(f, short_seed_long_candidate_);
    f.i(last_bar_dual_entry_path_); f.i(last_bar_dual_entry_script_open_ms_);
    f.b(pending_view_.owner_ != nullptr);
    hash_fill_limit(f, cap.active(), priority.attached(), limits.cap_configuration.limit);
    if (limits.cap_configuration.limit > 0) f.u(0);
    const auto& cap_budget = cap.budget();
    f.b(cap_budget.day().has_value());
    if (cap_budget.day()) f.i(cap_budget.day()->key);
    f.i(cap_budget.charged_slots()); f.b(cap_budget.latched());
    f.b(cap_budget.transfer().has_value());
    if (const auto& transfer = cap_budget.transfer()) {
        f.i(transfer->day.key); f.u(transfer->close_fill);
        f.i(transfer->source_bar); f.u(transfer->inheritor);
    }
    f.b(cap.due_cause().has_value());
    if (const auto& due = cap.due_cause()) {
        f.u(due->action_id); f.i(due->charged_day.key); f.i(due->charged_slots);
        f.i(due->trigger_bar); f.u(due->trigger_order);
    }
    // The second byte is a retired field's, kept for the stored digests.
    f.u(cap.next_action()); f.b(priority.attached()); f.b(true);
    // A retired prefix substitutes for its events, without adding hash bytes.
    fold_admission_events();
    f.u(admission_journal.sequence_frontier());
    f.u(admission_events_folded_); f.u(admission_events_digest_);
}

void source::PineExecutionAdapter::fold_admission_events() const {
    const auto folded = admission_journal.folded_window();
    admission_events_folded_ = folded.count;
    admission_events_digest_ = folded.digest;
    admission_events_last_ = folded.last_sequence;
}

std::uint64_t source::PineExecutionAdapter::fold_dropped_close(
        std::uint64_t digest, const DroppedCloseReceipt& receipt) noexcept {
    BrokerStateHashSink f;
    f.h = digest;
    f.s(receipt.source_id); f.s(receipt.comment); f.d(receipt.qty);
    f.d(receipt.qty_percent); f.b(receipt.immediately); f.u(receipt.callsite_token);
    f.u(receipt.command_ordinal);
    return f.h;
}

std::uint64_t source::PineExecutionAdapter::fold_exit_phase(std::uint64_t digest,
                                                            std::uint8_t phase) noexcept {
    BrokerStateHashSink f;
    f.h = digest;
    f.u(phase);
    return f.h;
}

void source::PineScheduler::fold_consumed_digests() const noexcept {
    // ab9714be test_live_state_hash_recording: a shorter run is a hash prefix
    // of the same longer feed.  Retained future input is provider transport,
    // not broker continuation state, so fold only the consumed source prefix.
    // v3 (the retired-row compaction): the consumed prefix as a running digest, each bar
    // folded once, the first time a read passes it; a prefix run still reads
    // like the full run up to its last bar.
    const std::size_t consumed = std::min(
        retained_n_, static_cast<std::size_t>(std::max(source_bar_count_, 0)));
    const auto extend = [](std::size_t& folded, std::uint64_t& digest, std::size_t upto,
                           const auto& element) {
        if (folded > upto) {
            folded = 0;
            digest = 1469598103934665603ULL;
        }
        for (; folded < upto; ++folded) {
            BrokerStateHashSink g;
            g.h = digest;
            element(g, folded);
            digest = g.h;
        }
    };
    extend(consumed_bars_folded_, consumed_bars_digest_, consumed,
        [&](BrokerStateHashSink& g, std::size_t index) {
            // owned is just the stream's backing for bars, not an additional
            // broker fact: either storage folds the same bar bytes once.
            const auto& bar = retained_.is_stream ? retained_.owned[index] : retained_.bars[index];
            g.d(bar.open); g.d(bar.high); g.d(bar.low); g.d(bar.close); g.d(bar.volume);
            g.i(bar.timestamp);
        });
    const std::size_t completion_prefix = std::min(input_script_size_, consumed);
    // Fold both flags here, before release_batch_input clears the caller span.
    // The independent cursor restarts with both digests for a shorter prefix.
    if (consumed_completes_folded_ > completion_prefix
        || consumed_boundaries_folded_ > completion_prefix) {
        consumed_completes_folded_ = 0;
        consumed_completes_digest_ = 1469598103934665603ULL;
        consumed_boundaries_folded_ = 0;
        consumed_boundaries_digest_ = 1469598103934665603ULL;
        if (consumed_script_cursor_) consumed_script_cursor_->reset();
    }
    extend(consumed_completes_folded_, consumed_completes_digest_, completion_prefix,
        [&](BrokerStateHashSink& g, std::size_t index) {
            const auto flags = consumed_script_cursor_
                ? consumed_script_cursor_->next(retained_.bars[index])
                : ScriptBucketCursor::Flags{};
            g.u(flags.complete);
            BrokerStateHashSink boundary;
            boundary.h = consumed_boundaries_digest_;
            boundary.u(flags.boundary);
            consumed_boundaries_digest_ = boundary.h;
            consumed_boundaries_folded_ = index + 1;
        });
}

void source::PineScheduler::hash_state(BrokerStateHashSink& f) const {
    fold_consumed_digests();
    // retained_n_ survives detachment. Using the now-empty span's size here
    // would rewind all three digests and change every post-run hash (F8).
    const std::size_t consumed = std::min(
        retained_n_, static_cast<std::size_t>(std::max(source_bar_count_, 0)));
    f.s("pineforge-pine-scheduler/v3");
    if (history_mode_) {
        f.s("pine-history-transaction/v1"); f.b(history_checkpoint_valid_);
        f.i(history_bodies_); f.i(history_sub_index_); f.i(history_sample_);
        f.u(history_point_ordinal_);
    }
    f.u(consumed); f.u(consumed_bars_digest_);
    f.s(retained_.input_tf); f.s(retained_.script_tf); f.b(retained_.bar_magnifier);
    f.i(retained_.magnifier_samples); f.i(static_cast<std::int64_t>(retained_.distribution));
    f.b(retained_.volume_weighted); f.i(retained_.volume_weighted_min_samples);
    f.i(retained_.volume_weighted_max_samples); f.b(retained_.is_stream); f.i(retained_.warmup_n);
    f.b(retained_.simple_run);
    f.i(language_.pos_view_freeze_bar_); f.i(static_cast<std::int64_t>(language_.pos_view_frozen_side_));
    f.d(language_.pos_view_frozen_qty_); hash_str_double_map(f, language_.pos_view_frozen_entry_qty_);
    f.b(language_._src_series_active_); hash_source_series(f, language_._src_open_);
    hash_source_series(f, language_._src_high_); hash_source_series(f, language_._src_low_);
    hash_source_series(f, language_._src_close_); hash_source_series(f, language_._src_volume_);
    hash_source_series(f, language_._src_hl2_); hash_source_series(f, language_._src_hlc3_);
    hash_source_series(f, language_._src_ohlc4_); hash_source_series(f, language_._src_hlcc4_);
    f.d(language_.prev_chart_close_); f.d(language_.last_chart_close_); f.i(language_.bar_index_offset_);
    f.b(language_.is_first_tick_); f.b(language_.is_last_tick_); f.b(language_.history_slot_is_new_);
    f.b(language_.coof_checkpoint_contains_current_bar_);
    hash_source_series(f, language_.coof_checkpoint_src_open_);
    hash_source_series(f, language_.coof_checkpoint_src_high_);
    hash_source_series(f, language_.coof_checkpoint_src_low_);
    hash_source_series(f, language_.coof_checkpoint_src_close_);
    hash_source_series(f, language_.coof_checkpoint_src_volume_);
    hash_source_series(f, language_.coof_checkpoint_src_hl2_);
    hash_source_series(f, language_.coof_checkpoint_src_hlc3_);
    hash_source_series(f, language_.coof_checkpoint_src_ohlc4_);
    hash_source_series(f, language_.coof_checkpoint_src_hlcc4_);
    f.d(language_.coof_checkpoint_prev_chart_close_); f.d(language_.coof_checkpoint_last_chart_close_);
    f.i(current_script_open_ms_);
    f.d(current_script_bar_.open); f.d(current_script_bar_.high); f.d(current_script_bar_.low);
    f.d(current_script_bar_.close); f.d(current_script_bar_.volume); f.i(current_script_bar_.timestamp);
    f.b(current_script_bar_valid_); f.b(saw_open_fill_); f.i(open_point_fills_); f.i(source_bar_count_);
    if (chart_origin_ms_ != 0) {
        f.s("pine-chart-origin/v1"); f.i(chart_origin_ms_); f.i(chart_prefix_bars_);
    }
    if (chart_first_bar_ != 0) {
        f.s("pine-chart-first-bar/v1"); f.i(chart_first_bar_); f.i(chart_prefix_bars_);
    }
    f.b(expected_source_bars_ >= source_bar_count_);
    f.u(applied_cursor_); f.i(coof_callback_script_open_);
    f.i(last_published_script_open_ms_);
    f.i(prior_input_script_open_ms_);
    f.i(awaiting_legacy_script_open_ms_);
    f.i(last_stream_input_open_ms_);
    const std::size_t completion_prefix = std::min(input_script_size_, consumed);
    f.u(completion_prefix); f.u(consumed_completes_digest_);
    const std::size_t boundary_prefix = std::min(input_script_size_, consumed);
    f.u(boundary_prefix); f.u(consumed_boundaries_digest_);
    f.b(uses_aux_security_feed_);
    if (retained_.is_stream) f.b(input_is_observed_ticks_);
    if (retained_.is_stream) {
        f.u(confirmed_input_next_);
        f.u(confirmed_input_count_);
        for (const auto& bar : confirmed_input_bars_) {
            f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close); f.d(bar.volume);
            f.i(bar.timestamp);
        }
        f.u(confirmed_open_input_next_);
        f.u(confirmed_open_input_count_);
        for (const auto& bar : confirmed_open_input_bars_) {
            f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close); f.d(bar.volume);
            f.i(bar.timestamp);
        }
    }
    f.d(deferred_boundary_input_.bar.open); f.d(deferred_boundary_input_.bar.high);
    f.d(deferred_boundary_input_.bar.low); f.d(deferred_boundary_input_.bar.close);
    f.d(deferred_boundary_input_.bar.volume); f.i(deferred_boundary_input_.bar.timestamp);
    f.i(deferred_boundary_input_.next_input_ms);
    f.i(deferred_boundary_input_.prior_script_open_ms);
    f.b(deferred_boundary_input_.calling_bar_complete);
    // The byte of a retired field: without it every stored digest would move.
    f.b(false);
    f.b(deferred_boundary_input_.active);
    // Folded only when set, so unused request state keeps its prior digest.
    if (deferred_boundary_input_.input_caller != 0
        || deferred_boundary_input_.release_after_body != 0
        || deferred_boundary_input_.chart_caller != 0) {
        f.s("deferred-boundary-request/v1");
        f.u(deferred_boundary_input_.input_caller);
        f.u(deferred_boundary_input_.release_after_body);
        f.u(deferred_boundary_input_.chart_caller);
    }
}

namespace {

// The selected window's pre-roll capture (src/source/pine_intent_state.hpp), in
// its own domain and folded only while a selected run parks the state, so every
// run without one keeps the hash it had. Each payload folds its own argument
// fields in declaration order; the configuration and point folds follow the ones
// the adapter and the kernel already use.
constexpr char kSourceIntentDomain[] = "pineforge-source-intent/v1";

// Record the byte representation of BrokerStateHashSink's five primitive
// operations. Flush at statement boundaries; large strings go straight to
// the same backing, without an owning decode or a per-statement directory.
struct IntentSink {
    source::detail::MemlinkRows<std::uint8_t>& out;
    std::array<std::uint8_t, 1024> buffer;
    std::size_t used = 0;
    explicit IntentSink(source::detail::MemlinkRows<std::uint8_t>& bytes) : out(bytes) {}
    void flush() {
        out.append(buffer.data(), used);
        used = 0;
    }
    void bytes(const void* p, std::size_t n) {
        if (!n) return;
        if (n > buffer.size() - used) flush();
        if (n > buffer.size()) {
            out.append(static_cast<const std::uint8_t*>(p), n);
            return;
        }
        std::memcpy(buffer.data() + used, p, n);
        used += n;
    }
    void d(double v) {
        if (v == 0.0) v = 0.0;
        if (v != v) v = std::numeric_limits<double>::quiet_NaN();
        bytes(&v, sizeof v);
    }
    void i(std::int64_t v) { bytes(&v, sizeof v); }
    void u(std::uint64_t v) { bytes(&v, sizeof v); }
    void b(bool v) { const unsigned char c = v ? 1 : 0; bytes(&c, 1); }
    void s(std::string_view v) { u(v.size()); bytes(v.data(), v.size()); }
};

template<class Sink>
void hash_intent_config(Sink& f, const source::PineStrategyConfig& config) {
    f.b(config.process_orders_on_close); f.b(config.calc_on_order_fills);
    f.d(config.initial_capital); f.i(config.default_qty_type); f.d(config.default_qty_value);
    f.i(config.pyramiding); f.d(config.commission_value); f.i(config.commission_type);
    f.i(config.slippage); hash_margins(f, config);
    f.b(config.close_entries_rule_any); f.b(config.src_series_active);
    if (config.backtest_fill_limits_assumption > 0) f.i(config.backtest_fill_limits_assumption);
    if (config.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders) {
        f.s("max-unfilled-orders/v1"); f.u(config.max_unfilled_orders);
    }
}

// The saved declarations and cap configuration, without running balances.
void hash_intent_risk(BrokerStateHashSink& f, const source::PineReplayRiskConfig& risk, bool attached) {
    f.i(risk.direction); f.i(risk.max_cons_loss_days);
    hash_loss_limit(f, risk.drawdown);
    hash_loss_limit(f, risk.intraday_loss);
    f.d(risk.max_position_size);
    const int limit = risk.cap_configuration.limit;
    hash_fill_limit(f, limit > 0, attached, limit); f.u(0);
}

template<class Sink>
void hash_intent_interval(Sink& f, const native_calendar::NativeInterval& interval) {
    f.i(interval.open_ms); f.i(interval.eligible_open_ms); f.i(interval.last_traded_close_ms);
    f.i(interval.next_period_open_ms); f.i(interval.next_input_open_ms);
}

// A retained point, every value field in declaration order. The four session-day
// facts are presentation to the kernel's own digests, but the replay reads the
// retained point back, so the retained value folds whole.
template<class Sink>
void hash_intent_point(Sink& f, const NativeCurrentPointView& point) {
    const NativeCoordinate& c = point.decision.coordinate;
    f.u(c.ordinal); f.i(c.interval_index); f.i(c.input_interval_index); f.i(c.open_ms);
    f.i(c.eligible_open_ms); f.i(c.last_traded_close_ms); f.i(c.next_period_open_ms);
    f.i(c.next_input_open_ms); f.i(c.effective_time_ms); f.i(c.source_price_time_ms);
    f.u(static_cast<std::uint64_t>(c.provenance)); f.u(static_cast<std::uint64_t>(c.path_phase));
    f.u(static_cast<std::uint64_t>(c.completion));
    f.i(point.decision.decision_floor_ms);
    hash_intent_interval(f, point.decision.input_interval);
    hash_intent_interval(f, point.decision.script_interval);
    f.i(point.decision.sub_index); f.i(point.decision.sub_count);
    f.b(point.decision.is_terminal_sub_bar);
    f.b(point.decision.in_session); f.b(point.decision.opens_session_day);
    f.b(point.decision.closes_session_day); f.b(point.decision.closes_session_day_open_ended);
    f.i(point.decision.sub_bar_open_ms); f.i(point.decision.script_bar_open_ms);
    const NativeDriverStatistics& statistics = point.decision.driver_statistics;
    f.b(statistics.intrabar_path_enabled); f.i(statistics.sub_bars_per_script_bar);
    f.i(statistics.samples_per_sub_bar); f.u(statistics.sub_bars_processed);
    f.u(statistics.sample_ticks_processed);
    f.d(point.price); f.u(static_cast<std::uint64_t>(point.quote_kind));
    f.u(point.quote_origin_ordinal);
}

template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentEntry& v) {
    f.s(v.id); f.b(v.is_long); f.d(v.limit_price); f.d(v.stop_price); f.d(v.qty);
    f.s(v.comment); f.s(v.oca_name); f.i(v.oca_type); f.i(v.qty_type);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentClose& v) {
    f.s(v.id); f.s(v.comment); f.d(v.qty); f.d(v.qty_percent); f.b(v.immediately);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentCloseToken& v) {
    f.s(v.id); f.s(v.comment); f.d(v.qty); f.d(v.qty_percent); f.b(v.immediately);
    f.u(v.callsite_token);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentCloseAll& v) {
    f.s(v.comment); f.b(v.immediately);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentExit& v) {
    f.s(v.id); f.s(v.from_entry); f.d(v.limit_price); f.d(v.stop_price);
    f.d(v.trail_points); f.d(v.trail_offset); f.d(v.trail_price); f.d(v.qty_percent);
    f.s(v.comment); f.d(v.qty); f.s(v.oca_name); f.d(v.profit_ticks); f.d(v.loss_ticks);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentExitCancelBracket& v) {
    f.s(v.exit_id); f.s(v.from_entry); f.s(v.comment);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentCancel& v) {
    f.s(v.id);
}
template<class Sink>
void hash_intent_payload(Sink&, const source::detail::IntentCancelAll&) {}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentOrder& v) {
    f.s(v.id); f.b(v.is_long); f.d(v.qty); f.d(v.limit_price); f.d(v.stop_price);
    f.s(v.oca_name); f.i(v.oca_type);
    // An order without a comment hashes as it did before the comment existed.
    if (!v.comment.empty()) f.s(v.comment);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskDirection& v) {
    f.i(v.direction);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxConsLossDays& v) {
    f.i(v.value);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxDrawdown& v) {
    f.d(v.value); f.b(v.percent);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxIntradayLoss& v) {
    f.d(v.value); f.b(v.percent);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxIntradayFilledOrders& v) {
    f.i(v.limit);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxPositionSize& v) {
    f.d(v.value);
}

void hash_selected_intents(BrokerStateHashSink& f, const source::detail::PineIntentState& state,
                           bool attached) {
    f.s(kSourceIntentDomain);
    // The native run follows the source identity normalization of a handle's run
    // (hash_source_run_identity): it protects a stale state and is not a
    // source-visible fact, so it is never a per-run nonce. The owner, the kind
    // tag, the bracket flag and the replay pointer are addresses or transient and
    // are not folded.
    f.u(0);
    f.b(state.has_evaluation); f.b(state.replayed); f.i(state.label_ms);
    hash_intent_config(f, state.start_config); hash_intent_config(f, state.end_config);
    hash_intent_risk(f, state.start_risk, attached); hash_intent_risk(f, state.end_risk, attached);
    hash_intent_point(f, state.terminal_point);
    f.u(state.rows.size());
    state.rows.replay(f);
}

} // namespace

void source::detail::PineIntentRows::push_back(const PineIntentRow& row) {
    const auto start = bytes_.size();
    try {
        IntentSink f(bytes_);
        f.u(row.payload.index());
        std::visit([&f](const auto& payload) { hash_intent_payload(f, payload); }, row.payload);
        hash_intent_config(f, row.config);
        hash_intent_point(f, row.point);
        f.flush();
        ++count_;
    } catch (...) {
        bytes_.truncate(start);
        throw;
    }
}

void source::detail::PineIntentRows::replay(BrokerStateHashSink& sink) const {
    std::array<std::uint8_t, 4096> block;
    for (std::size_t first = 0; first < bytes_.size();) {
        const auto count = std::min(block.size(), bytes_.size() - first);
        bytes_.read(first, block.data(), count);
        sink.bytes(block.data(), count);
        first += count;
    }
}

void source::fold_setting(BrokerStateHashSink& f, const PineStrategyConfig& config) {
    hash_intent_config(f, config);
    f.b(config.calc_on_every_history_tick);
    f.i(static_cast<int>(config.varip_storage));
}

void source::fold_setting(BrokerStateHashSink& f, const StrategyOverrides& value) {
    f.d(value.initial_capital); f.d(value.commission_value); f.d(value.default_qty_value);
    f.i(value.pyramiding); f.i(value.slippage); f.i(value.commission_type);
    f.i(value.default_qty_type); f.i(value.process_orders_on_close);
    f.i(value.calc_on_order_fills); f.i(value.close_entries_rule);
    if (value.max_unfilled_orders >= 0) {
        f.s("max-unfilled-orders-override/v1"); f.i(value.max_unfilled_orders);
    }
    if (value.backtest_fill_limits_assumption >= 0) {
        f.s("fill-limits-override/v1"); f.i(value.backtest_fill_limits_assumption);
    }
}

void source::detail::fold_setting(BrokerStateHashSink& f, const PineIntentPayload& row) {
    f.u(row.index());
    std::visit([&f](const auto& payload) { hash_intent_payload(f, payload); }, row);
}

void source::PineStrategyHost::hash_host_extension(BrokerStateHashSink& f) const {
    f.s(kSourceAdapterDomain);
    if (const auto* held = detail::held_host_run(*this)) {
        if (held->initial_limits) {
            f.s("host-limits/v1");
            hash_intent_risk(f, *held->initial_limits, adapter_.priority.attached());
        }
        if (!held->next.empty()) {
            f.s("next-settings/v1");
            f.u(held->next.size());
            for (const auto& edit : held->next) edit(&f);
        }
    }
    if (!trade_scratch_)
        NativeExecutionConsumer::bound(*this).rethrow_released_command_scratch_failure(
            NativeExecutionConsumer::CommandScratchBinding::Trade);
    const auto released = NativeExecutionConsumer::bound(*this).released_command_scratch(
        NativeExecutionConsumer::CommandScratchBinding::Trade);
    if (!trade_scratch_ && released) {
        // Preserve the live store's exact presence/digest bytes after its
        // run-owned backing is released. This is no additional hash field.
        f.b(true);
        hash_scratch_digest(f, released->status, released->digest);
    } else {
        hash_scratch_store(f, trade_scratch_);
    }
    f.b(config_.process_orders_on_close); f.b(config_.calc_on_order_fills);
    if (config_.calc_on_every_history_tick) {
        f.s("pine-history-declaration/v1"); f.i(static_cast<int>(config_.varip_storage));
    }
    f.d(config_.initial_capital); f.i(config_.default_qty_type); f.d(config_.default_qty_value);
    f.i(config_.pyramiding); f.d(config_.commission_value); f.i(config_.commission_type);
    f.i(config_.slippage); hash_margins(f, config_, this);
    f.b(config_.close_entries_rule_any); f.b(config_.src_series_active);
    if (config_.backtest_fill_limits_assumption > 0) f.i(config_.backtest_fill_limits_assumption);
    if (config_.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders) {
        f.s("max-unfilled-orders/v1"); f.u(config_.max_unfilled_orders);
    }
    fold_setting(f, override_);
    f.i(source_bar_index_); f.u(source_callback_count_);
    f.b(source_configuration_.configured); f.b(source_prepare_failed_);
    if (source_configuration_.history_ticks_set_aside) f.s("history-ticks-set-aside/v1");
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // The auxiliary feed and its chart ranges never change during a run; the
    // first hash after they were set takes their digest (aux_security_digest:
    // aux_security_bars_, aux_security_input_tf_, aux_security_chart_begin_,
    // aux_security_chart_end_).
    f.u(aux_security_bars_.size()); f.s(aux_security_input_tf_);
    f.u(aux_security_chart_begin_.size()); f.u(aux_security_chart_end_.size());
    f.u(aux_security_digest());
    // The second feed, only when installed: a run without it keeps its hash.
    if (aux_security_finer_feed_) {
        f.s("aux-finer-feed/v1");
        f.u(aux_security_finer_feed_digest());
        f.b(aux_security_finer_feeding_);
    }
#endif
    if (!pine_security_states_.empty() || !foreign_security_sites_.empty()
        || request_next_runtime_instance_ != 1) {
        f.s("request-data-window/v1");
        f.i(security_data_start_ms_);
    }
    // Per-site request.security semantics, in sec_id order. Folded under
    // their own domain and only when a site is registered, so a run without
    // request.security keeps the hash it had.
    if (!pine_security_states_.empty()) {
        f.s(kSourceSecurityDomain);
        f.u(pine_security_states_.size());
        for (const auto& [sec_id, pine] : pine_security_states_) {
            f.i(sec_id);
            f.b(pine.lookahead_on);
            f.b(pine.gaps_on);
            if (pine.slot_before_chart != -1) {
                f.s("security-slot-before-chart/v1");
                f.i(pine.slot_before_chart);
            }
            if (pine.series_selected_timeframe) f.s("series-selected-timeframe/v1");
            hash_last_bars(f, pine.bar_limit, pine.first_bar_ms);
            if (pine.native_gap_chart_open) {
                f.s("native-gap-chart/v1");
                f.b(pine.native_gap_chart_open.has_value());
                f.i(*pine.native_gap_chart_open);
            }
            if (pine.next_row != 0) {
                f.s("security-request-row/v1");
                f.u(pine.next_row);
            }
            // The zero of a retired field: without it every stored digest would move.
            f.i(0);
            f.b(pine.calling_close_completes_partial);
            // Folded only when set: every other site keeps the digest it had.
            if (pine.no_loaded_bars) f.b(pine.no_loaded_bars);
            if (pine.finer_feed_served) f.s("security-finer-feed/v1");
            if (pine.chart_tf_resolved) f.s("security-chart-timeframe/v1");
            f.b(pine.heikinashi);
            f.d(pine.ha_prev_open);
            f.d(pine.ha_prev_close);
            f.b(pine.ha_seeded);
            // The projection in hand, not the ones read ahead: later buckets
            // are a function of input the run has not consumed yet, and a
            // prefix run must hash like the full run up to its last bar.
            f.b(!pine.historical_projections.empty());
            if (!pine.historical_projections.empty()) {
                f.u(pine.historical_projection_cursor);
                f.b(pine.historical_projection_dispatched);
                // Ended buckets are dropped, so the one in hand is the first
                // one held. The cursor still counts from the run's first.
                const auto& projection = pine.historical_projections.front();
                f.d(projection.bar.open); f.d(projection.bar.high);
                f.d(projection.bar.low); f.d(projection.bar.close);
                f.d(projection.bar.volume); f.i(projection.bar.timestamp);
                f.i(projection.first_child_ms);
                f.b(projection.is_complete);
            }
            f.b(pine.lower_tf_requested);
            f.b(false);  // Retired: bars made up from a coarser one.
            f.i(pine.lower_tf_ratio);
            f.i(pine.lower_tf_seconds);
            f.b(pine.lower_tf_array_requested);
            f.i(pine.lower_tf_sub_bar_index);
            f.b(pine.lower_tf_use_input);
            f.i(pine.lower_tf_input_aggregation_ratio);
            f.u(pine.lower_tf_input_buffer.size());
            for (const Bar& bar : pine.lower_tf_input_buffer) {
                f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close);
                f.d(bar.volume); f.i(bar.timestamp);
            }
            f.b(pine.calling_open_latches_first);
            f.b(pine.first_bucket_published);
            f.i(pine.slice_open_label);
            f.i(pine.last_published_label);
            f.u(pine.deferred_aux.size());
            for (const auto& held : pine.deferred_aux) {
                f.d(held.bar.open); f.d(held.bar.high); f.d(held.bar.low);
                f.d(held.bar.close); f.d(held.bar.volume); f.i(held.bar.timestamp);
                f.i(held.next_input_ms.value_or(0));
                f.b(held.calling_bar_complete);
                if (held.input_caller != 0 || held.release_after_body != 0
                    || held.chart_caller != 0) {
                    f.s("deferred-aux-request/v1");
                    f.u(held.input_caller);
                    f.u(held.release_after_body);
                    f.u(held.chart_caller);
                }
            }
            hash_request_delivery(f, pine.last_request_delivery, "security-last-request/v1");
        }
    }
    if (!request_caller_ids_.empty() || !request_chart_callers_.empty()
        || request_next_runtime_instance_ != 1) {
        f.s(kSourceSecurityDomain);
        f.s("pineforge-source-request-callers/v2");
        f.u(request_next_caller_);
        f.u(request_next_runtime_instance_);
        request_caller_ids_.hash(f);
        const auto& prefix = request_chart_prefix_;
        const auto& bars = request_caller_ids_.bars();
        f.u((bars ? bars->retired_charts() : 0) + prefix.count + request_chart_callers_.size());
        if (bars) bars->apply_charts(f);
        prefix.walk([&](const auto* rows, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i) hash_chart_caller(f, rows[i]);
            return true;
        });
        for (const auto& row : request_chart_callers_) hash_chart_caller(f, row);
    }
    // The rates of pairs of currencies decide the script's conversions. Only
    // when handed in, so a host without them keeps the hash it had.
    if (!currency_pairs_.empty()) {
        f.s("currency_pairs");
        f.u(currency_pairs_.size());
        for (const auto& pair : currency_pairs_) {
            f.s(pair.from);
            f.s(pair.to);
            f.u(pair.digest);
        }
        f.b(account_rates_from_pairs_);
    }
    // The chart's pro_name decides how a bare ticker request reads
    // (chart_reads_bare_ticker), so it is run state. The symbol-data digest
    // below holds it too, but that digest folds only when request data is
    // present; this fold does not wait for it. Only when set, so a host that
    // never sets it keeps the hash it had.
    if (!chart_pro_name_.empty()) {
        f.s("chart_pro_name");
        f.s(chart_pro_name_);
    }
    // The script can trade by the chart's texts. Only when set, as above.
    if (!chart_texts_.empty()) {
        f.s("chart_texts");
        f.u(chart_texts_.size());
        for (const auto& [name, text] : chart_texts_) {
            f.s(name);
            f.s(text);
        }
    }
    // The chart's own bars, only when installed: a run without them keeps its hash.
    if (!chart_bars_.empty()) {
        f.s("chart-bars/v1");
        f.u(chart_bars_.digest());
    }
    // Lane XSYM-D: the request sites of other symbols -- registration and
    // per-run cursors -- and the request data the run was handed (the feeds'
    // keys and sizes, the facts and the recorded series, through the digest
    // the setters keep; the feeds' bars are the projected spec's instrument
    // feeds, which the continuation digest folds). Under their own domain and
    // only when present, so every run without them keeps the hash it had.
    const auto feed_count = symbol_feeds_lent_ ? symbol_feed_views_.size() : symbol_feeds_.size();
    if (!foreign_security_sites_.empty() || feed_count != 0
        || !symbol_facts_.empty() || !recorded_series_.empty()) {
        f.s(kSourceSymbolDataDomain);
        f.u(feed_count);
        f.u(symbol_facts_.size());
        f.u(recorded_series_.size());
        f.u(symbol_data_digest_);
        f.u(foreign_security_sites_.size());
        for (const auto& [sec_id, site] : foreign_security_sites_) {
            f.i(sec_id);
            f.s(site.symbol);
            f.s(site.requested_tf);
            f.b(site.lookahead);
            f.b(site.gaps);
            f.b(site.ignore_invalid);
            if (site.series_selected_timeframe) f.s("series-selected-timeframe/v1");
            hash_last_bars(f, site.bar_limit, site.first_bar_ms);
            if (site.kind == ForeignSecuritySite::Kind::IntrabarArray) f.s("array-request/v1");
            f.s(site.tf);
            f.b(site.invalid);
            f.u(site.feed);
            f.i(site.delivered);
            f.i(site.column_row);
            f.i(site.eval.feed_count);
            f.i(site.close_ms);
        }
    }
    // The selected window's pre-roll capture, only while a selected run parks it
    // (selected_intents allocates nothing and is null for every other run).
    if (const source::detail::PineIntentState* const intents = detail::selected_intents(*this))
        hash_selected_intents(f, *intents, adapter_.priority.attached());
    adapter_.hash_state(f); scheduler_.hash_state(f);
    const auto& feed = NativeExecutionConsumer::bound(*this);
    if (!feed.running_calculations() && feed.has_stream_marks())
        f.s("pine-marked-chart/v1");
    link_.hash_state(f);
}

namespace {
void hash_bound_openings(BrokerStateHashSink& f, const native_order::BindOpenings& binding) {
    if (const auto* external = binding.external_openings.get()) {
        const auto count = external->count();
        f.u(count);
        for (std::uint64_t i = 0; i < count; ++i) {
            native_order::RequestHandle handle;
            const auto status = external->opening_at(i, handle);
            if (status != detail::ScratchStatus::ok)
                throw coded<std::logic_error>(
                    status == detail::ScratchStatus::io_error
                        ? RunFailureCode::scratch_io_failed : RunFailureCode::engine_invariant,
                    {}, "could not read a bound opening for the adapter state hash");
            hash_native_handle(f, handle);
        }
    } else {
        hash_native_handle_vector(f, binding.openings);
    }
    f.i(binding.cycle);
}
} // namespace

} // namespace pineforge
