/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * native_c_api.h — versioned C-level native host API (the versioned C host API).
 *
 * A host that is not written in C++ drives the kernel through this header:
 * it hands the runtime a callback table, runs a batch of bars, and submits,
 * replaces, cancels or executes order requests from inside those callbacks.
 * It drives the same kernel as <pineforge/native_host.hpp>'s NativeStrategyHost;
 * the C++ it does not spell in 1.0 is docs/pages/native-engine.md's boundary table.
 *
 * SCOPE
 * ─────
 * ✓ Create / free a native host backed by a C callback table
 * ✓ Run a batch of OHLCV bars and fill a pf_report_t
 * ✓ submit / replace / cancel / cancel_all / cancel_where / execute_current
 * ✓ Read the physical position, the live working book, the open lots (the
 *   book lot by lot, marked at a price — strategy.opentrades.* for a C host)
 *   and the event history
 * ✓ Read, at every decision point, the script interval and the session day
 *   of its open and of the next input — the facts session-day flags are
 *   derived from
 * ✓ Read the run's lifecycle state and its typed failure
 * ✓ Read a margin call's equity, requirement and positions by its event ordinal
 * ✓ Read a closed row's own identifiers — its entry and exit ticket, its exit
 *   comment and its close cause — with the pineforge.h accessors, which take
 *   any handle this header produces
 * ✓ Arm a WAIT_FOR_APPLIED child after its owner's print, or bind a closing
 *   child to the whole book
 * ✓ Ask the kernel what a SIZED request would resolve to, before submitting
 * ✓ Extend the run specification with the fields pf_native_run_spec_v1 predates
 * ✓ Declare an auxiliary finer feed — up front, or from `on_run_begin` —
 *   build a series from it, and append its later bars to a realtime stream,
 *   each refusal named by the kernel's own typed answer
 * ✓ Declare, from `on_applied`, where a lot's opening fill sat on its entry
 *   bar, for a host that owns its lots' excursions
 *
 * ✗ Streaming has no new symbols: strategy_stream_begin / _push_bar /
 *   _push_tick / _advance_time / _end / _fill_report take any handle this
 *   header produces, unchanged.
 * ✓ Answer the kernel's policy hooks: a candidate's settlement price and
 *   opening shape (on_execution_terms), close size (on_close_units),
 *   settlement admission (on_precommit), where
 *   an anchored leg is armed (on_anchored_level), and the host's own state
 *   folded into the broker-state hash (on_hash_extension). The per-bar hash
 *   rows need no new symbol: `report_policy` =
 *   PF_NATIVE_REPORT_KERNEL_RECORDED with
 *   strategy_set_broker_state_hash_recording fills
 *   pf_report_t::broker_state_hash, one row per script bar.
 *
 * COVERAGE
 * ────────
 * Every public member of NativeStrategyHost, and either its C spelling or the
 * reason it has none. scripts/check_native_c_api_surface.py proves this list is
 * exactly that class's public surface: a member added there without a row here,
 * or a row here naming a member that no longer exists, fails CI.
 *
 *   [C]  on_bar                            strategy_native_run_v1 / the strategy_stream_* ingress
 *   [--] prepare_native_begin              borrows the codegen ingress (InputsMap, SymInfo, the opaque
 *                                          overrides) that no C host supplies; a C run is declared up front
 *                                          with strategy_configure_native_ext_v1
 *   [C]  on_native_run_begin               pf_native_callbacks_v1::on_run_begin
 *   [C]  on_native_input                   pf_native_callbacks_v1::on_input
 *   [C]  on_native_tick                    pf_native_callbacks_v1::on_tick
 *   [C]  on_native_timeframe_bar           pf_native_callbacks_v1::on_timeframe_bar; its
 *                                          NativeTimeframeBarContext::interval is read inside
 *                                          that callback with strategy_native_timeframe_bar_interval_v1
 *   [C]  on_native_bar_open                pf_native_callbacks_v1::on_bar_open
 *   [C]  on_native_bar                     pf_native_callbacks_v1::on_bar
 *   [C]  on_native_recalculate             pf_native_callbacks_v1::on_recalculate
 *   [C]  on_native_sub_bar                 pf_native_callbacks_v1::on_sub_bar
 *   [C]  on_native_applied                 pf_native_callbacks_v1::on_applied
 *   [C]  on_native_margin_call             pf_native_callbacks_v1::on_margin_call -- the call's whole
 *                                          MarginCallEvent is strategy_native_margin_call_v1, by the
 *                                          ordinal the hook is handed
 *   [C]  resolve_execution_terms           pf_native_callbacks_v1::on_execution_terms (the price,
 *                                          the opening shape and the grid policy) and
 *                                          pf_native_callbacks_v1::on_close_units (close size)
 *   [C]  validate_execution_precommit      pf_native_callbacks_v1::on_precommit
 *   [C]  resolve_anchored_level            pf_native_callbacks_v1::on_anchored_level
 *   [C]  owns_lot_excursions               pf_native_callbacks_v1::on_lot_excursion -- installing it IS
 *                                          declaring ownership
 *   [C]  closed_lot_excursion              pf_native_callbacks_v1::on_lot_excursion
 *   [C]  declare_native_bar_open_hook      pf_native_callbacks_v1::on_bar_open -- a table without it
 *                                          declares none, once, when the host is created
 *   [C]  declare_native_tick_hook          pf_native_callbacks_v1::on_tick -- NULL declares none
 *   [C]  declare_native_precommit_hook     pf_native_callbacks_v1::on_precommit -- NULL declares none
 *   [C]  current_partial_bar               strategy_native_partial_bar_v1
 *   [C]  native_recalculation_count        strategy_native_recalculations_v1
 *   [C]  native_recalculations_skipped     strategy_native_recalculations_v1
 *   [C]  current_execution_point           pf_native_decision_v1::price / ::quote_kind, on every callback;
 *                                          its script interval and session days are the decision's
 *                                          session tail
 *   [C]  trail_state                       strategy_native_trail_state_v1
 *   [--] inspect_current_execution         not yet available from C: C has no non-mutating call,
 *                                          and strategy_native_execute_current_v1 applies the command, so
 *                                          it is no preview; the preview's refusal, readiness, account
 *                                          projection and closed-row P&L have no size-prefixed POD yet
 *   [--] visit_current_execution_profits   C++ borrowed-profit form of inspect_current_execution,
 *                                          which is not yet available from C
 *   [C]  execute_current                   strategy_native_execute_current_v1
 *   [--] activate_current_stop_limit       C++ only: the stop of one waiting stop-limit is met at the
 *                                          price the callback sees, where that price has reached it,
 *                                          and the order is its limit from then on; a C host's
 *                                          stop-limit meets its stop at the next price that reaches
 *                                          it, and
 *                                          strategy_native_execute_current_v1 takes a market request only
 *   [C]  mark_native_report_point          strategy_native_mark_report_point_v1
 *   [C]  native_series_bar                 strategy_native_series_bar_v1
 *   [C]  declare_timeframe_subscriptions   strategy_native_declare_subscriptions_v1 -- a row is
 *                                          pf_native_subscription_v1, whose `lookahead` / `gaps` bools are
 *                                          pf_native_lookahead_e / pf_native_gaps_e words
 *   [C]  declare_timeframe_subscriptions_result  strategy_native_declare_subscriptions_ext_v1 -- the
 *                                          same call, its NativeRunSpecValidation written to `error` /
 *                                          `field` (pf_native_spec_error_e / pf_native_spec_field_e), plus
 *                                          a series source per row
 *   [C]  declare_auxiliary_feed            strategy_native_declare_auxiliary_feed_v1 -- a NULL `tf`
 *                                          withdraws the staged feed
 *   [C]  declare_auxiliary_feed_result      strategy_native_declare_auxiliary_feed_v1, whose `error` /
 *                                          `field` out-parameters are the typed answer
 *   [C]  append_auxiliary_bars             strategy_native_append_auxiliary_bars_v1
 *   [C]  append_auxiliary_bars_result      strategy_native_append_auxiliary_bars_ext_v1 --
 *                                          NativeAuxiliaryAppendError (pf_native_append_error_e) and the
 *                                          bar of the call it stopped on
 *   [C]  configure_native                  strategy_configure_native_v1 / strategy_configure_native_ext_v1 /
 *                                          strategy_configure_native_ext_result_v1 -- the last writes
 *                                          NativeRunSpecError / NativeRunSpecField out-parameters;
 *                                          the two specs' enum-valued words are pf_native_fee_kind_e,
 *                                          pf_native_close_execution_e, pf_native_open_directions_e,
 *                                          pf_native_report_policy_e, pf_native_price_grid_e,
 *                                          pf_native_grid_rounding_e, pf_native_calc_trigger_e,
 *                                          pf_native_open_bar_view_e and pf_native_event_retention_e
 *                                          words, report_options holds pf_native_report_option_e bits
 *                                          and order_rules pf_native_order_rule_e bits
 *   [--] configure_native_shared           C++ shared ownership of the run spec; C configures by value
 *                                          through strategy_configure_native_v1
 *   [C]  configure_native_fx_curve         strategy_configure_native_fx_curve_v1 (pineforge.h)
 *   [C]  configure_native_fx_pairs         strategy_configure_native_fx_curve_v1 (pineforge.h)
 *   [C]  native_state                      strategy_native_state_v1
 *   [C]  submit                            strategy_native_submit_v1 -- a WAIT_FOR_APPLIED child's
 *                                          first_match / scope are pf_native_request_v1::arm_first_match /
 *                                          arm_scope
 *   [C]  replace                           strategy_native_replace_v1, or strategy_native_replace_ext_v1
 *                                          for the ReplaceResult::reason the first one drops
 *   [C]  reprice                           strategy_native_reprice_v1
 *   [--] submit_market                     a C++ convenience that REFUSES non-market extras instead of dropping
 *                                          them; the same request is strategy_native_submit_v1 with
 *                                          PF_NATIVE_TRIGGER_MARKET and a zero-filled struct
 *   [--] replace_market                    the same convenience for a replace; see submit_market
 *   [C]  cancel                            strategy_native_cancel_v1
 *   [C]  native_working_requests           strategy_native_working_len_v1 / strategy_native_working_get_v1;
 *                                          a Trail's arm_price presence is
 *                                          pf_native_working_v1::trail_has_arm_price, the anchor and
 *                                          owner relation are pf_native_working_v1::anchor .. arm_scope
 *   [--] visit_native_working_requests     C++ callback traversal with ScratchStatus; C reads indexed working rows
 *   [--] native_visit_working_requests     C++ callback traversal; C reads indexed working rows
 *   [--] native_working_request            C++ handle lookup; C finds the handle among indexed working rows
 *   [C]  native_open_lots                  strategy_native_open_lot_count_v1 / strategy_native_open_lot_get_v1
 *   [--] visit_native_open_lots            C++ borrowed-row traversal with ScratchStatus; C reads indexed open lots
 *   [--] native_visit_open_lots            C++ borrowed-row traversal; C reads indexed open lots
 *   [--] visit_native_open_lot_values      C++ scalar callback traversal; C reads indexed open-lot values
 *   [C]  cancel_all                        strategy_native_cancel_all_v1
 *   [C]  cancel_where                      strategy_native_cancel_where_v1
 *   [C]  cohort_open                       strategy_native_cohort_open_v1
 *   [C]  cohort_add                        strategy_native_cohort_add_v1
 *   [C]  cohort_remove                     strategy_native_cohort_remove_v1
 *   [C]  physical_position                 strategy_native_position_v1
 *   [C]  native_marked_equity              strategy_native_marked_equity_v1
 *   [C]  native_liquidation_price          strategy_native_liquidation_price_v1
 *   [--] native_aggregates_input_bars      its one reader is the Pine host, which re-dates a closed row
 *                                          onto the aggregated script bar TradingView reports; a C host
 *                                          reads the rows the kernel books as they are, and names both
 *                                          timeframes in its own spec
 *   [C]  native_risk_state                 strategy_native_risk_state_v1
 *   [C]  native_events                     strategy_native_events_v1
 *   [--] native_visit_events               C++ callback traversal; C reads events through strategy_native_events_v1
 *   [--] native_order_events               C has no order reader in call order
 *   [--] native_order_event_window_start   C has no order reader window
 *   [--] native_acknowledge_order_events   C has no separate order acknowledgement
 *   [C]  native_acknowledge_events         strategy_native_acknowledge_events_v1
 *   [C]  native_event_window_start         strategy_native_event_window_v1
 *   [C]  native_events_dropped             strategy_native_events_dropped_v1
 *   [C]  native_decision_floor             pf_native_state_v1::decision_floor_ms
 *   [C]  native_consumed_high_water        pf_native_state_v1::consumed_high_water
 *   [C]  native_continuation_hash          strategy_native_continuation_hash_v1
 *   [--] native_order_fill_digest          a C++ verification digest for replay-equality checks; the C
 *                                          surface keeps its existing state hashes
 *   [--] native_closed_rows_amended        a C host reads the closed rows and never writes one -- the kernel
 *                                          books them -- so it has no amendment to name
 *   [C]  native_sized_units                strategy_native_sized_units_v1 -- a PF_NATIVE_INTENT_SIZED
 *                                          pf_native_request_v1 is the Sized basis; its sizing block is
 *                                          read, nothing is submitted
 *
 * Three asymmetries this list does not reach, recorded here because a C host
 * will look for them; the 1.0 C boundary table lists every other one.
 *
 * pf_native_working_v1 has two trigger numbers, p1 and p2 -- plus, in its own
 * additive tail, trail_has_arm_price, which tells an absent arm from an arm at
 * 0.0 -- while a trail now has three numbers: offset, arm price and
 * pf_native_request_v1::trail_best_seed. The readback keeps the first two and
 * the presence flag; it does NOT carry the seed. The seed is a SUBMISSION
 * input -- a floor on where the ride starts, consumed once at the arm -- and
 * what a host wants back afterwards is the ride itself, which
 * strategy_native_trail_state_v1 already answers as best_price and
 * current_level. Another readout tail would cost every caller that sends the
 * current sizeof a recompile, for a number the caller wrote.
 * Executed by the trail-seed and arm-presence scenarios of
 * tests/test_native_c_api.c.
 *
 * pf_trade_t carries no exit ticket. That POD is the codegen
 * ABI's, runtime-allocated and iterated with the caller's own sizeof, so a
 * tail costs a PF_ABI_VERSION bump for every existing consumer — and it needs
 * none. strategy_closed_trade_entry_id / _exit_id / _exit_comment /
 * _close_cause (pineforge.h) index exactly the rows of pf_report_t::trades,
 * are implemented in the kernel archive, and take any handle, so a C host
 * reads back the account's numbered margin call, or the label it gave that
 * (pf_native_run_spec_ext_v1::margin_liquidation_label), without a new symbol.
 * Executed by the fx-roll scenario of tests/test_native_c_api.c.
 *
 * pf_native_decision_v1 carries three of NativeDecisionContext's four
 * session-day facts (in_session, opens_session_day, closes_session_day, in
 * the base layout's former tail padding, so a table of every published length
 * is handed them) and not the fourth, closes_session_day_open_ended. That one
 * differs from closes_session_day on a batch's final bar alone, for a host
 * that recomputes a batch whose last input is still forming; a C host's live
 * edge is the strategy_stream_* ingress, whose bars already read the calendar
 * there, and that padding holds exactly the three facts and their presence
 * byte. Executed by the session-day scenario of tests/test_native_c_api.c.
 *
 * BASE-CLASS SEAMS
 * ────────────────
 * The rows at the top of this block census what NativeStrategyHost offers a host. Of the engine's own members, one that
 * a host calls or overrides is opted in one by one: engine.hpp or native_host.hpp marks it `@host-seam`, and
 * scripts/check_native_c_api_surface.py proves this list is exactly the marked set, each with a C spelling or a reason.
 * A new one takes the marker and a row.
 *
 *   [C]  declare_opened_lot_entry_bar_mask strategy_native_declare_opened_lot_entry_bar_mask_v1 -- legal
 *                                          inside on_applied alone; executed by the entry-bar mask
 *                                          scenario of tests/test_native_c_api.c
 *   [C]  hash_host_extension               pf_native_callbacks_v1::on_hash_extension -- the host folds a
 *                                          64-bit digest of its own state after the kernel's bytes
 *   [--] hash_source_extension             the deprecated spelling of hash_host_extension, kept for C++ subclasses
 *                                          written against it; a C host has only the current one, on_hash_extension
 *   [--] declare_outputs                   C++ only in outputs v1: the record's slots, outputs and run constants, once
 *   [--] output_run_begin                  C++ only in outputs v1: the boundary of each run; C reads strategy_outputs_*
 *   [--] output_bar                        C++ only in outputs v1: one row per bar the host publishes, keyed by its open
 *   [--] output_value                      C++ only in outputs v1: one double in a slot of the open row
 *   [--] output_event                      C++ only in outputs v1: an event of the open row, with an optional message
 *   [--] output_constant                   C++ only in outputs v1: one value per declared index per run
 *
 * HARDENING RULES
 * ───────────────
 *  - Every struct is tagged and size-prefixed: `struct_size` is the exact
 *    sizeof of the version the caller compiled against, `version` is that
 *    layout's version constant. A mismatch is refused with PF_NATIVE_E_STRUCT
 *    and mutates nothing. The exception is a deliberately additive tail: a
 *    struct that grew one publishes every earlier layout's length as a
 *    `*_SIZE` constant and the runtime accepts each — pf_native_request_v1,
 *    pf_native_run_spec_ext_v1 and pf_native_callbacks_v1 as inputs,
 *    pf_native_working_v1 and pf_native_margin_call_v1 as readouts. A readout is written only as far as
 *    the length its caller sent. A struct the runtime PRESENTS to a callback
 *    (pf_native_decision_v1) is presented at the layout the caller's
 *    callback table was published with, and its `struct_size` says so.
 *  - Every enum-valued field is translated by an exhaustive switch. A value
 *    outside its enumeration is refused with PF_NATIVE_E_TAG; a value this
 *    version deliberately cannot represent is refused with
 *    PF_NATIVE_E_UNSUPPORTED. No C value is ever cast onto a C++ variant.
 *  - C callbacks must not unwind. A callback that returns non-zero latches
 *    NativeFailureCode::CallbackException (PF_NATIVE_FAILURE_CALLBACK) and the
 *    run ends Failed; the code is readable with strategy_native_state_v1.
 *  - Commands follow the kernel's existing legality rule: inside a callback,
 *    or between realtime inputs. A command issued anywhere else returns
 *    PF_NATIVE_E_STATE and changes nothing.
 *
 * STABILITY
 * ─────────
 * Same guarantee as <pineforge/pineforge.h>: within a major version the
 * layouts below are append-only and the signatures never change. A field is
 * appended one of two ways. A deliberately additive tail (HARDENING RULES
 * above) keeps the version constant: the struct publishes every earlier
 * layout's length as a `*_SIZE` constant and the runtime accepts each, so a
 * caller compiled against an earlier layout keeps working unchanged, and a
 * readout is written only as far as the length that caller sent. Any other
 * layout change is a new revision that raises the version constant; there
 * the size prefix keeps an old caller refused rather than silently misread.
 */

#ifndef PINEFORGE_NATIVE_C_API_H
#define PINEFORGE_NATIVE_C_API_H

#include <stdint.h>
#include <stddef.h>

/* pf_strategy_t, pf_bar_t, pf_report_t, PF_API. pineforge.h includes this
 * header back at its end; both guards make either include order work. */
#include <pineforge/pineforge.h>

/** Feature probe for the C-level native host API.
 *  When defined, #strategy_native_host_create_v1 is available. */
#define PINEFORGE_HAS_NATIVE_C_API_V1 1

/** Monotonic version of this header's native-C layouts. Every versioned
 *  struct below carries it in its `version` field. */
#define PF_NATIVE_API_VERSION 2

#ifdef __cplusplus
extern "C" {
#endif

/** @defgroup pf_native_c_status Status codes
 *  @brief Every `int`-returning symbol here answers 0 or one of these.
 *
 *  Negative values are errors. A C-layer validation refusal does not mutate
 *  native run state; a kernel-origin refusal can latch Failed, as the
 *  configure-reuse and reentrant-append contracts below specify.
 *  Non-negative values are outcomes: 0 is success everywhere, and
 *  #strategy_native_execute_current_v1 additionally answers the positive
 *  #pf_native_execute_outcome_t codes.
 *  @{ */
#define PF_NATIVE_OK                 0   /**< Success. */
#define PF_NATIVE_E_HANDLE          -1   /**< NULL handle, or not a C-callback native host. */
#define PF_NATIVE_E_STRUCT          -2   /**< `struct_size` / `version` mismatch. */
#define PF_NATIVE_E_TAG             -3   /**< An enum field outside its enumeration. */
#define PF_NATIVE_E_ARGUMENT        -4   /**< NULL output, negative count, out-of-range index. */
#define PF_NATIVE_E_STATE           -5   /**< Illegal here: the command legality rule, or the
                                       *   kernel's own lifecycle, refused it. */
#define PF_NATIVE_E_REJECTED        -6   /**< The kernel rejected the request (reason written out). */
#define PF_NATIVE_E_UNSUPPORTED     -7   /**< A tag or callback this API version cannot support. */
#define PF_NATIVE_E_EXCEPTION       -8   /**< A C++ exception was contained at the boundary. */
#define PF_NATIVE_E_NOT_WORKING     -9   /**< A nonzero target incarnation is not live, whether it was retired or never issued. */
#define PF_NATIVE_E_INVALID_TARGET -10   /**< Malformed target: incarnation 0. C commands pair an incarnation with this handle's current run identity, so they cannot pass a foreign run identity. */
#define PF_NATIVE_E_RUN_FAILED     -11   /**< The run did not reach Completed; read the state. */
#define PF_NATIVE_E_REFUSED        -12   /**< execute_current refused; see pf_native_refusal_e. */
/** Non-negative outcome: the kernel HAS no answer here and the output was
 *  left at its documented empty. It is not an error — the C++ spelling of
 *  each accessor that returns it is a `std::optional`, whose empty is a
 *  legitimate answer (no path walk, an unarmed trail, a series that has not
 *  delivered, a run with no margin model). Only the accessors whose own
 *  documentation names it can return it; #strategy_native_execute_current_v1
 *  never does, its positive codes being #pf_native_execute_outcome_t. */
#define PF_NATIVE_ABSENT             1
/** @} */

/** `NativeFailureCode::CallbackException` — the code latched when a C callback
 *  returns non-zero. The historical spelling of
 *  #PF_NATIVE_FAILURE_CALLBACK_EXCEPTION, kept for the callers written
 *  against it; pinned by a static_assert. */
#define PF_NATIVE_FAILURE_CALLBACK 5

/** @defgroup pf_native_c_enums Translated enumerations
 *  @brief Every value below is the exact integer of the C++ alternative it
 *  names, pinned by static_asserts in src/native_c_host.cpp.
 *  @{ */

/** Order intent — the alternative index of `native_order::OrderIntent`. */
typedef enum pf_native_intent_e {
    PF_NATIVE_INTENT_FLATTEN    = 0, /**< Close the whole book. */
    PF_NATIVE_INTENT_REDUCE     = 1, /**< Reduce; see #pf_native_reduction_t. */
    PF_NATIVE_INTENT_TRANSACT   = 2, /**< `intent_value` signed units. */
    PF_NATIVE_INTENT_REVERSE_TO = 3, /**< `intent_value` target signed exposure. */
    /** Close a BIND_COHORT roster or wait for an opening with WAIT_FOR_APPLIED
     *  and BOOK scope. The latter requires the request's arm tail. Size comes
     *  from #pf_native_callbacks_v1::on_close_units at the match. */
    PF_NATIVE_INTENT_HOST_SIZED = 4,
    PF_NATIVE_INTENT_SIZED      = 5  /**< Kernel-sized opening. */
} pf_native_intent_t;

/** Reduction size — the alternative index of `native_order::ReductionSize`. */
typedef enum pf_native_reduction_e {
    PF_NATIVE_REDUCE_EXPLICIT_UNITS = 0, /**< `intent_value` units. */
    PF_NATIVE_REDUCE_OWNER_OPENED   = 1, /**< Exactly what the owner opened. */
    PF_NATIVE_REDUCE_SCOPE_FRACTION = 2  /**< `intent_value` fraction in (0, 1]. */
} pf_native_reduction_t;

/** Scope claim of a fractional reduce. */
typedef enum pf_native_scope_claim_e {
    PF_NATIVE_SCOPE_GROSS            = 0,
    PF_NATIVE_SCOPE_NET_OF_SIBLINGS  = 1
} pf_native_scope_claim_t;

/** Side of a kernel-sized opening. */
typedef enum pf_native_side_e {
    PF_NATIVE_SIDE_LONG  = 0,
    PF_NATIVE_SIDE_SHORT = 1
} pf_native_side_t;

/** Sizing basis — the alternative index of `native_order::SizeBasis`. */
typedef enum pf_native_size_basis_e {
    PF_NATIVE_SIZE_BASIS_CASH            = 0, /**< `intent_value` account-currency cash. */
    PF_NATIVE_SIZE_BASIS_EQUITY_FRACTION = 1  /**< `intent_value` fraction of marked equity. */
} pf_native_size_basis_t;

/** When a SIZED request converts to units. AT_MATCH (default) uses the
 *  match's account rate. AT_ACCEPTANCE converts and checks the units at submit
 *  or replace using the call's rate. Both mark the equity at the sizing price,
 *  and the fill asks for the money. A size below one step is taken at the
 *  call and ends at the fill as TERMS_UNRESOLVED. */
typedef enum pf_native_size_time_e {
    PF_NATIVE_SIZE_AT_MATCH      = 0,
    PF_NATIVE_SIZE_AT_ACCEPTANCE = 1
} pf_native_size_time_t;

/** Whether resolved sizing snaps onto the run's quantity grid. */
typedef enum pf_native_grid_policy_e {
    PF_NATIVE_GRID_SNAP           = 0,
    PF_NATIVE_GRID_EXPLICIT_UNITS = 1
} pf_native_grid_policy_t;

/** Trigger — the alternative index of `native_order::Trigger`. */
typedef enum pf_native_trigger_e {
    PF_NATIVE_TRIGGER_MARKET     = 0, /**< p1, p2 ignored. */
    PF_NATIVE_TRIGGER_LIMIT      = 1, /**< p1 = price; `fill_through` lets the fill pass the limit. */
    PF_NATIVE_TRIGGER_STOP       = 2, /**< p1 = price. */
    PF_NATIVE_TRIGGER_STOP_LIMIT = 3, /**< p1 = stop, p2 = limit. */
    PF_NATIVE_TRIGGER_TRAIL      = 4  /**< Only closes; a TRANSACT at most what is held on the other
                                       *   side. p1 = offset, 0 or more; p2 = arm price when `trail_has_arm_price`;
                                       *   `trail_best_seed` when `trail_has_best_seed`. */
} pf_native_trigger_t;

/** Where a trigger price comes from — `native_order::TriggerAnchor`.
 *  FROM_OWNER_FILL stores fill + signed offset after the anchor's rounding, unless
 *  the host supplies a price. Matching works with the stored price as with ABSOLUTE. */
typedef enum pf_native_anchor_e {
    PF_NATIVE_ANCHOR_ABSOLUTE        = 0, /**< The level written in the trigger. */
    PF_NATIVE_ANCHOR_FROM_OWNER_FILL = 1  /**< owner fill + `anchor_offset` (signed). */
} pf_native_anchor_t;

/** Anchor rounding — `native_order::NativeAnchorRounding`: the level is
 *  rounded once, when the leg is armed, and matching reads that same level.
 *  RAW permits a zero tick; the other two need `price_tick > 0` at acceptance. */
typedef enum pf_native_anchor_rounding_e {
    PF_NATIVE_ANCHOR_ROUNDING_RAW         = 0, /**< fill + offset exactly. */
    PF_NATIVE_ANCHOR_ROUNDING_HALF_UP     = 1, /**< Nearest tick, ties away from zero. */
    PF_NATIVE_ANCHOR_ROUNDING_DIRECTIONAL = 2  /**< The tick that the price reaches later. */
} pf_native_anchor_rounding_t;

/** Whether a WAIT_FOR_APPLIED child is a working order before its arm —
 *  `native_order::NativeArmVisibility`. PENDING_UNTIL_ARMED keeps it
 *  out of #strategy_native_working_len_v1 / #strategy_native_working_get_v1
 *  until its ArmedEvent; it stays a live request the whole time (replace,
 *  cancel, cancel_all still address it, and it never matches before the arm
 *  under either value). */
typedef enum pf_native_arm_visibility_e {
    PF_NATIVE_ARM_VISIBILITY_WORKING             = 0,
    PF_NATIVE_ARM_VISIBILITY_PENDING_UNTIL_ARMED = 1
} pf_native_arm_visibility_t;

/** Whether an armed WAIT_FOR_APPLIED child may trade on its owner's own fill
 *  print — `native_order::NativeArmFirstMatch`. AT_ARM_PRINT (the default) lets
 *  a reached level match there. With AFTER_ARM_PRINT a child sees only the way
 *  behind the price at which its entry trades; on the rest of that way each of
 *  its levels is met only where the price comes to exactly that level, from
 *  either side. From the next corner, opening or print on it is an order like any
 *  other. A trail without a start begins at its entry's price under both words.
 *  A market order has no level. */
typedef enum pf_native_arm_first_match_e {
    PF_NATIVE_ARM_FIRST_MATCH_AT_ARM_PRINT    = 0,
    PF_NATIVE_ARM_FIRST_MATCH_AFTER_ARM_PRINT = 1
} pf_native_arm_first_match_t;

/** What an armed CLOSING child (REDUCE, FLATTEN, a host-sized close) closes —
 *  `native_order::NativeArmScope`. OWNER_LOT (the default) is the lot its
 *  owner's fill opened, and nothing a later add brings. BOOK binds it, at the
 *  arm, to the whole position that fill left, so a protective leg placed with
 *  its entry covers later adds. Openings are independent orders submitted
 *  from on_applied, without an arm scope. */
typedef enum pf_native_arm_scope_e {
    PF_NATIVE_ARM_SCOPE_OWNER_LOT = 0,
    PF_NATIVE_ARM_SCOPE_BOOK      = 1
} pf_native_arm_scope_t;

/** Capacity — the alternative index of `native_order::Capacity`. */
typedef enum pf_native_capacity_e {
    PF_NATIVE_CAPACITY_IMMEDIATE = 0  /**< Whole remaining at one point. */
} pf_native_capacity_t;

/** Owner — the alternative index of `native_order::Owner`. */
typedef enum pf_native_owner_e {
    PF_NATIVE_OWNER_INDEPENDENT      = 0, /**< No owner. */
    PF_NATIVE_OWNER_WAIT_FOR_APPLIED = 1, /**< One parent in `owner_incarnations`. */
    PF_NATIVE_OWNER_BIND_OPENING     = 2, /**< One opening + `owner_cycle`. */
    PF_NATIVE_OWNER_BIND_OPENINGS    = 3, /**< `owner_n` openings + `owner_cycle`. */
    /** Bind a #PF_NATIVE_INTENT_HOST_SIZED close to the live openings in `cohort`. */
    PF_NATIVE_OWNER_BIND_COHORT      = 4
} pf_native_owner_t;

/** Group — the alternative index of `native_order::Group`. */
typedef enum pf_native_group_e {
    PF_NATIVE_GROUP_NONE   = 0,
    PF_NATIVE_GROUP_MEMBER = 1 /**< `group_id`, `group_cohort`, `group_effect`. A market order too. */
} pf_native_group_t;

/** What a filled group member does to its siblings, whatever effect they name. */
typedef enum pf_native_group_effect_e {
    PF_NATIVE_GROUP_CANCEL = 0,
    PF_NATIVE_GROUP_REDUCE = 1 /**< Deduct the fill's units from every sibling on either side. A close of everything stays. */
} pf_native_group_effect_t;

/** Which identity text #strategy_native_cancel_where_v1 compares.
 *
 *  Both are the free text the request carried: `comment` is the established
 *  selector, `label` is where a host that names its orders puts its own id,
 *  so LABEL is the one call that withdraws every live request issued under
 *  one such id. Neither is indexed; both walk the live book once. */
typedef enum pf_native_request_field_e {
    PF_NATIVE_FIELD_COMMENT = 0,
    PF_NATIVE_FIELD_LABEL   = 1
} pf_native_request_field_t;

/** Price rule of an immediate execution. */
typedef enum pf_native_price_rule_e {
    PF_NATIVE_PRICE_AS_PRESENTED = 0, /**< The callback's quote as presented. */
    PF_NATIVE_PRICE_NEAREST_TICK = 1  /**< That quote on the instrument's nearest tick. */
} pf_native_price_rule_t;

/** Outcome of #strategy_native_execute_current_v1 (non-negative returns). */
typedef enum pf_native_execute_outcome_e {
    PF_NATIVE_EXECUTED_APPLIED        = 0, /**< An execution was applied. */
    PF_NATIVE_EXECUTED_NO_EFFECT      = 1, /**< Legal, nothing to execute. */
    PF_NATIVE_EXECUTED_MATCH_REJECTED = 2, /**< Terms/admission rejected it. */
    PF_NATIVE_EXECUTED_CANCELLED      = 3  /**< The request was cancelled instead. */
} pf_native_execute_outcome_t;

/** Why execute_current refused. Written to `*refusal`, if supplied, when
 *  #strategy_native_execute_current_v1 answers PF_NATIVE_E_REFUSED. Mirrors
 *  `NativeCurrentRefusal`. */
typedef enum pf_native_refusal_e {
    PF_NATIVE_REFUSAL_NO_EXECUTION_CONTEXT   = 0,
    PF_NATIVE_REFUSAL_REENTRANT              = 1,
    PF_NATIVE_REFUSAL_INVALID_HANDLE         = 2,
    PF_NATIVE_REFUSAL_NOT_WORKING            = 3,
    PF_NATIVE_REFUSAL_NOT_ACCEPTED_IN_CALLBACK = 4,
    PF_NATIVE_REFUSAL_UNSUPPORTED_REQUEST    = 5,
    PF_NATIVE_REFUSAL_UNREADY_OWNER          = 6,
    PF_NATIVE_REFUSAL_INVALID_SELECTION      = 7,
    PF_NATIVE_REFUSAL_CONFIGURATION_MISMATCH = 8
} pf_native_refusal_t;

/** Lifecycle of the native run — mirrors `NativeLifecycleKind`. */
typedef enum pf_native_lifecycle_e {
    PF_NATIVE_LIFECYCLE_UNCONFIGURED = 0,
    PF_NATIVE_LIFECYCLE_READY        = 1,
    PF_NATIVE_LIFECYCLE_RUNNING      = 2,
    PF_NATIVE_LIFECYCLE_COMPLETED    = 3,
    PF_NATIVE_LIFECYCLE_FAILED       = 4
} pf_native_lifecycle_t;

/** Event tag of #pf_native_event_v1.
 *
 *  1..18 are the first eighteen alternatives of `native_order::CommandEvent`,
 *  in variant order plus one; 19 and 20 are the driver-point and account
 *  observations `native_events()` also carries. 21 is `NativeRiskEvent`,
 *  the nineteenth CommandEvent alternative: it was added after this header
 *  froze, so it keeps a tag of its own past the two observations rather than
 *  taking 19 and renumbering them. A reader compiled before it skips it by
 *  tag, exactly as it must skip any tag it does not know.
 *
 *  One kind named in the design is NOT represented and never appears here: a
 *  completed higher-timeframe bucket, delivered only through
 *  `on_timeframe_bar` and never recorded in the event history. */
typedef enum pf_native_event_kind_e {
    PF_NATIVE_EVENT_ACCEPTED            = 1,
    PF_NATIVE_EVENT_REJECTED            = 2,
    PF_NATIVE_EVENT_REPLACED            = 3,
    PF_NATIVE_EVENT_REPLACE_REJECTED    = 4,
    PF_NATIVE_EVENT_CANCELLED           = 5,
    PF_NATIVE_EVENT_NOT_WORKING         = 6,
    PF_NATIVE_EVENT_INVALID_HANDLE      = 7,
    PF_NATIVE_EVENT_NO_EFFECT           = 8,
    PF_NATIVE_EVENT_MATCH_REJECTED      = 9,
    PF_NATIVE_EVENT_APPLIED             = 10,
    PF_NATIVE_EVENT_CLOSE_BOUND         = 11,
    PF_NATIVE_EVENT_ACTIVATED           = 12,
    PF_NATIVE_EVENT_RESERVATION_REDUCED = 13,
    PF_NATIVE_EVENT_DEFERRED_GROUP      = 14,
    PF_NATIVE_EVENT_QUANTITY_BOUND      = 15,
    PF_NATIVE_EVENT_ARMED               = 16,
    PF_NATIVE_EVENT_TERMS_RESOLVED      = 17,
    PF_NATIVE_EVENT_MARGIN_CALL         = 18,
    PF_NATIVE_EVENT_DRIVER_POINT        = 19,
    PF_NATIVE_EVENT_ACCOUNT             = 20,
    PF_NATIVE_EVENT_RISK                = 21
} pf_native_event_kind_t;

/** Which generic risk limit a #PF_NATIVE_EVENT_RISK event reports — the
 *  `reason` field of #pf_native_event_v1, mirroring
 *  `native_order::RiskLimitKind`. */
typedef enum pf_native_risk_limit_e {
    PF_NATIVE_RISK_MAX_DRAWDOWN              = 0,
    PF_NATIVE_RISK_MAX_INTRADAY_LOSS         = 1,
    PF_NATIVE_RISK_MAX_CONSECUTIVE_LOSS_DAYS = 2,
    PF_NATIVE_RISK_MAX_FILLS_PER_DAY         = 3
} pf_native_risk_limit_t;

/** Which day a risk limit's "day" is — `NativeRiskDay`. SESSION is the run's
 *  own session calendar (an overnight session is one day); CALENDAR_TIMEZONE
 *  is the civil date in the spec's scheduling timezone. */
typedef enum pf_native_risk_day_e {
    PF_NATIVE_RISK_DAY_SESSION           = 0,
    PF_NATIVE_RISK_DAY_CALENDAR_TIMEZONE = 1
} pf_native_risk_day_t;

/** What a breach does — `NativeRiskAction`. BLOCK_OPENINGS refuses every opening
 *  while the block lasts and leaves the live book alone; FLATTEN_AND_BLOCK also
 *  closes the whole position, at once and at the price of the breach, or at its
 *  turn with #PF_NATIVE_ORDER_RULE_ACCOUNT_CLOSES_WAIT. */
typedef enum pf_native_risk_action_e {
    PF_NATIVE_RISK_BLOCK_OPENINGS    = 0,
    PF_NATIVE_RISK_FLATTEN_AND_BLOCK = 1
} pf_native_risk_action_t;

/** Remaining projection of a live request — `native_order::RemainingProjection`. */
typedef enum pf_native_remaining_e {
    PF_NATIVE_REMAINING_UNBOUND     = 0,
    PF_NATIVE_REMAINING_FLATTEN_ALL = 1,
    PF_NATIVE_REMAINING_UNITS       = 2, /**< `remaining_units` is meaningful. */
    PF_NATIVE_REMAINING_DEFERRED    = 3,
    PF_NATIVE_REMAINING_NO_TARGET   = 4
} pf_native_remaining_t;

/** Trigger state of a live request — `native_order::TriggerState`. */
typedef enum pf_native_trigger_state_e {
    PF_NATIVE_TRIGGER_STATE_MARKET_READY      = 0,
    PF_NATIVE_TRIGGER_STATE_LIMIT_READY       = 1,
    PF_NATIVE_TRIGGER_STATE_STOP_IDLE         = 2,
    PF_NATIVE_TRIGGER_STATE_STOP_ACTIVE       = 3,
    PF_NATIVE_TRIGGER_STATE_STOP_LIMIT_PENDING = 4,
    PF_NATIVE_TRIGGER_STATE_STOP_LIMIT_LIVE   = 5,
    PF_NATIVE_TRIGGER_STATE_TRAIL_WAIT_ARM    = 6,
    PF_NATIVE_TRIGGER_STATE_TRAIL_TRACK       = 7,
    PF_NATIVE_TRIGGER_STATE_TRAIL_ACTIVE      = 8
} pf_native_trigger_state_t;

/** What one execution costs — `NativeFeeKind`, the `fee_kind` word of
 *  #pf_native_run_spec_v1, charged at its `fee_value`. */
typedef enum pf_native_fee_kind_e {
    PF_NATIVE_FEE_PERCENT            = 0, /**< `fee_value` percent of |units| × price ×
                                           *   point value × account FX (the default). */
    PF_NATIVE_FEE_CASH_PER_UNIT      = 1, /**< `fee_value` account currency per unit. */
    PF_NATIVE_FEE_CASH_PER_EXECUTION = 2  /**< `fee_value` account currency per execution. */
} pf_native_fee_kind_t;

/** When a request born at a script calculation may first match —
 *  `NativeCloseExecution`, the `close_execution` word of
 *  #pf_native_run_spec_v1. */
typedef enum pf_native_close_execution_e {
    PF_NATIVE_CLOSE_EXECUTION_NEXT_ELIGIBLE_POINT = 0, /**< A later eligible point — the
                                                        *   next modeled opening, an
                                                        *   observed print or a carried
                                                        *   open — never the bar's
                                                        *   presented prices (the
                                                        *   default). */
    PF_NATIVE_CLOSE_EXECUTION_AFTER_CALCULATION   = 1  /**< Also a modeled close point
                                                        *   right after that
                                                        *   calculation. */
} pf_native_close_execution_t;

/** Which opening directions the run admits — `NativeOpenDirections`, the
 *  `allowed_open_directions` word of #pf_native_run_spec_v1; BOTH is
 *  LONG | SHORT. A refused opening is a match rejection of the whole
 *  transaction, and a pure reduction stays legal under NONE. Zero is NOT the
 *  kernel's default here, unlike every other word these enumerations type: a
 *  zero-filled spec admits no opening at all. */
typedef enum pf_native_open_directions_e {
    PF_NATIVE_OPEN_DIRECTIONS_NONE  = 0,
    PF_NATIVE_OPEN_DIRECTIONS_LONG  = 1,
    PF_NATIVE_OPEN_DIRECTIONS_SHORT = 2,
    PF_NATIVE_OPEN_DIRECTIONS_BOTH  = 3  /**< The kernel's default. */
} pf_native_open_directions_t;

/** Who records the per-script-bar report series — `NativeReportPolicy`, the
 *  `report_policy` word of #pf_native_run_spec_ext_v1. */
typedef enum pf_native_report_policy_e {
    PF_NATIVE_REPORT_HOST_RECORDED   = 0, /**< The host's; the kernel appends no point
                                           *   (the default). */
    PF_NATIVE_REPORT_KERNEL_RECORDED = 1, /**< One equity point per script calculation;
                                           *   `report_open_position_at_end` applies. */
    PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS = 2 /**< The kernel's too, but only
                                           *   where the host calls
                                           *   #strategy_native_mark_report_point_v1. */
} pf_native_report_policy_t;

/** What a run's report measures and charges, in every report policy: the bits
 *  of the `report_options` word of #pf_native_run_spec_ext_v1. Each is a bool
 *  of the C++ run spec, whose comments carry an example with numbers. */
typedef enum pf_native_report_option_e {
    PF_NATIVE_REPORT_EVERY_LOOK          = 1u << 0, /**< `report_every_look`: the equity is
                                                     *   measured at every price the run looks
                                                     *   at and behind every fill as well,
                                                     *   not at the closes alone. */
    PF_NATIVE_REPORT_ENTRY_FEE_WHEN_PAID = 1u << 1  /**< `report_entry_fee_when_paid`: an
                                                     *   entry's fee counts from the moment
                                                     *   it is paid, not with the close it
                                                     *   belongs to. */
} pf_native_report_option_t;

/** How a run treats its orders, its margin calls and its risk limits where
 *  brokers do it differently: the bits of the `order_rules` word of
 *  #pf_native_run_spec_ext_v1, which combine. Each is the bool of its name in the
 *  C++ `NativeOrderRules`, whose comments also say what a run does without it. */
typedef enum pf_native_order_rule_e {
    /** The way of a bar doesn't see a stop or a limit at exactly 0 that is the
     *  nearest one of its kind. */
    PF_NATIVE_ORDER_RULE_ZERO_LEVEL_UNSEEN = 1u << 0,
    /** A level past every signed 64-bit count of ticks wraps round. */
    PF_NATIVE_ORDER_RULE_LEVELS_WRAP = 1u << 1,
    /** A limit has no slippage. */
    PF_NATIVE_ORDER_RULE_LIMIT_WITHOUT_SLIPPAGE = 1u << 2,
    /** A limit needs its extra ticks at the opening of a bar, too. */
    PF_NATIVE_ORDER_RULE_LIMIT_DISTANCE_AT_OPENING = 1u << 3,
    /** A limit needs its extra ticks also in a run with smaller bars or a made
     *  path. */
    PF_NATIVE_ORDER_RULE_LIMIT_DISTANCE_WITH_SMALLER_BARS = 1u << 4,
    /** A limit with extra ticks trades at its own price where a stretch of the
     *  way begins, or its stop is met, at exactly the price it waits for. */
    PF_NATIVE_ORDER_RULE_LIMIT_LEVEL_AT_START = 1u << 5,
    /** A trail counts the price at which it is sent, for its start and for its
     *  best price. Sent with its entry, it counts the one at which its lot is booked. */
    PF_NATIVE_ORDER_RULE_TRAIL_COUNTS_CALL = 1u << 6,
    /** A trail whose start is 0 runs from its call on, with 0 as its best price
     *  so far. */
    PF_NATIVE_ORDER_RULE_ZERO_START_IS_NONE = 1u << 7,
    /** The stop of a trail is an order of its own, which comes into being where the
     *  trail starts, and anew at each tick that it moves to. A price at the stop trades
     *  it, also at the trail's best price, and it goes behind the stops of its batch
     *  that stood on that tick before. On its tick it keeps its place. If an opening or a
     *  corner has just moved the stop to itself, it trades where the way goes on, and if a
     *  print has, behind the account's look there. Between two prints a stop that lies at
     *  the trail's start is met and trades at the second one. The best price is the price
     *  itself, also between two ticks. */
    PF_NATIVE_ORDER_RULE_TRAIL_MEETS_AT_BEST = 1u << 8,
    /** In a group whose members lose units, a fill lowers those on its own side
     *  and ends those on the other. */
    PF_NATIVE_ORDER_RULE_GROUP_ENDS_OTHER_SIDE = 1u << 9,
    /** Where one side alone has a margin, an order that would leave units open on
     *  the other side is refused while the equity is above 0. A close never is. */
    PF_NATIVE_ORDER_RULE_FREE_SIDE_SHUT = 1u << 10,
    /** The account looks for a margin call after each lot that a fill closes. If what
     *  it sends waits (the next bit), it looks, too, where the way of a bar, or the
     *  one from a print to the next, first comes to the start of a trail. */
    PF_NATIVE_ORDER_RULE_LOOKS_AFTER_EACH_LOT = 1u << 11,
    /** What the account sends of its own, a margin call or the close of a risk limit,
     *  waits for its turn, behind the orders that wait when it is sent, or among
     *  those of the newest one's batch if that order names one. It keeps its units,
     *  and what isn't held any more at its turn opens the other side. A margin call
     *  has a highest price then. */
    PF_NATIVE_ORDER_RULE_ACCOUNT_CLOSES_WAIT = 1u << 12,
    /** A margin call comes also where no price ends the money. */
    PF_NATIVE_ORDER_RULE_MARGIN_CALL_WITHOUT_LEVEL = 1u << 13,
    /** A margin call sells at least one whole unit, or everything where a step
     *  is larger. What is missing counts from the rounded need, to the last bit. */
    PF_NATIVE_ORDER_RULE_MARGIN_CALL_WHOLE_UNIT = 1u << 14,
    /** The loss of a day in money counts only on a day that began with an equity
     *  above 0. */
    PF_NATIVE_ORDER_RULE_DAY_LOSS_NEEDS_EQUITY = 1u << 15,
    /** While a risk limit stops the run, no later call gets units, a margin call
     *  included. An exit at a price stands all the same, also one whose entry fills
     *  there or that was there when the limit's close is made: it gets its units and a
     *  new place at the first look at its lot behind the limit, and until then its group
     *  leaves it alone. A call for an exit of that lot brings one, a cancel, also one
     *  that finds nothing, a better price of a trail on it, and a fill that takes units
     *  from it. One that has its units keeps them: its price can be moved, and a replace
     *  of it is refused. */
    PF_NATIVE_ORDER_RULE_RISK_LIMITS_STOP_CALLS = 1u << 16,
    /** The money of an order that is no close and whose size its call knows (units, a
     *  target, or a size frozen there) is asked at the call, without its fee, for the
     *  position that it leaves, at the price there and at its own level. What the money
     *  doesn't carry is refused (#PF_NATIVE_REJECT_PLACEMENT_ADMISSION) and doesn't
     *  stand. Any other order keeps the highest price up to which the equity carries it
     *  at the rate of its call. Above that one its fill is refused
     *  (#PF_NATIVE_MATCH_REJECT_INITIAL_MARGIN), `on_precommit` isn't asked, and a
     *  cancel group ends with the order. */
    PF_NATIVE_ORDER_RULE_MONEY_AT_CALL = 1u << 17,
    /** The limit of a stop-limit needs its extra ticks too, once its stop is met. */
    PF_NATIVE_ORDER_RULE_LIMIT_DISTANCE_BEHIND_STOP = 1u << 18,
    /** The loss of a day is asked at every price at which the account looks, and its
     *  first equity is the one behind the orders of the day's opening. */
    PF_NATIVE_ORDER_RULE_DAY_LOSS_AT_EACH_PRICE = 1u << 19,
    /** The drawdown is asked behind each order that has closed units, and nowhere
     *  else. Its highest equity is the highest of these moments alone, beside the
     *  first one of the run. */
    PF_NATIVE_ORDER_RULE_DRAWDOWN_BEHIND_CLOSES = 1u << 20,
    /** A day is lost if the account is worth less at its last price than at that of
     *  the day before, open lots included. */
    PF_NATIVE_ORDER_RULE_LOSS_DAYS_COUNT_OPEN = 1u << 21,
    /** A market order that is sent on the way of a bar trades where the way
     *  stands. */
    PF_NATIVE_ORDER_RULE_MARKET_TRADES_ON_THE_WAY = 1u << 22,
    /** Orders trade at a chart bar's own open and close also where its smaller
     *  bars or samples begin or end at another price. */
    PF_NATIVE_ORDER_RULE_CHART_OPEN_AND_CLOSE_TRADE = 1u << 23,
    /** With #PF_NATIVE_CLOSE_EXECUTION_AFTER_CALCULATION every order has a turn
     *  behind the closing calculation, not a market order alone. */
    PF_NATIVE_ORDER_RULE_PRICED_ORDERS_ON_CLOSE = 1u << 24,
    /** Behind the fill of a limit with extra ticks the way of a bar goes on from the
     *  price at which the limit has got them, for what the fill brings. */
    PF_NATIVE_ORDER_RULE_WAY_ON_FROM_DISTANCE = 1u << 25,
    /** The way from one price of a bar to the next is one step: the program hears of
     *  all its fills where it ends, calculates there, and the account looks there. */
    PF_NATIVE_ORDER_RULE_FILLS_TOLD_AT_NEXT_PRICE = 1u << 26
} pf_native_order_rule_t;

/** A generic instrument price grid — `NativePriceGrid`, the `price_grid` word of
 *  #pf_native_run_spec_ext_v1. NONE rounds nothing; the tick only counts slippage
 *  and distances. The other two need `price_tick > 0`: a fill takes its tick before its
 *  slippage, and the last also counts resting levels and the prints that reach them in ticks. */
typedef enum pf_native_price_grid_e {
    PF_NATIVE_PRICE_GRID_NONE                        = 0, /**< Default; no price is rounded. */
    PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS              = 1, /**< Each fill, before slippage. */
    PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS_AND_TRIGGERS = 2  /**< Resting levels and trail bests too. */
} pf_native_price_grid_t;

/** `NativeGridRounding`, the `grid_rounding` word of #pf_native_run_spec_ext_v1,
 *  read beside `price_grid`: the tick a price takes. A resting level between two
 *  ticks takes the one that DIRECTIONAL names under either value. */
typedef enum pf_native_grid_rounding_e {
    PF_NATIVE_GRID_ROUNDING_HALF_UP     = 0, /**< The nearest tick, ties away from zero. */
    PF_NATIVE_GRID_ROUNDING_DIRECTIONAL = 1  /**< Toward the region the order needs: a buy limit
                                              *   down and a sell limit up, a stop the other way,
                                              *   a market fill to its adverse side. */
} pf_native_grid_rounding_t;

/** What a run calculates on — `NativeCalculationTrigger`, the `calculation`
 *  word of #pf_native_run_spec_ext_v1. A BIT MASK: the EACH_ values combine,
 *  and the closing calculation of a bar belongs to every set.
 *  `max_recalculations_per_point` bounds the calculations of the fills.
 *  EVERY_MODELED_POINT is a set already and takes no other bit: write
 *  EACH_FILL | EACH_POINT and add to that. Any other word is PF_NATIVE_E_TAG. */
typedef enum pf_native_calc_trigger_e {
    PF_NATIVE_CALC_TRIGGER_BAR_CLOSE            = 0, /**< Once per bar, at its close
                                                      *   (the default). */
    PF_NATIVE_CALC_TRIGGER_BAR_CLOSE_AND_FILLS  = 1, /**< The same as EACH_FILL. */
    PF_NATIVE_CALC_TRIGGER_EVERY_MODELED_POINT  = 2, /**< EACH_FILL | EACH_POINT. */
    PF_NATIVE_CALC_TRIGGER_EACH_FILL            = 1, /**< Behind each fill, right after its
                                                      *   `on_applied` and before the next
                                                      *   order is taken, wherever it lies. */
    PF_NATIVE_CALC_TRIGGER_EACH_STOP_WITH_FILLS = 4, /**< Once at each stop of the way that
                                                      *   had fills, for all of them. Where
                                                      *   the bar closes, the closing
                                                      *   calculation is the one. */
    PF_NATIVE_CALC_TRIGGER_EACH_POINT           = 8, /**< At each point of the way and at
                                                      *   each observed print. */
    PF_NATIVE_CALC_TRIGGER_EACH_POINT_BEFORE_CLOSE = 16 /**< The same, but at the price where
                                                      *   the bar closes the closing
                                                      *   calculation is the only one. */
} pf_native_calc_trigger_t;

/** What #pf_native_callbacks_v1::on_bar_open is handed — `NativeOpenBarView`,
 *  the `open_bar_view` word of #pf_native_run_spec_ext_v1. Neither value
 *  changes a match, a fill or any other callback. */
typedef enum pf_native_open_bar_view_e {
    PF_NATIVE_OPEN_BAR_VIEW_COMPLETE  = 0, /**< The whole script bar (the default). */
    PF_NATIVE_OPEN_BAR_VIEW_OPEN_ONLY = 1  /**< Its lookahead masked: H = L = C = open,
                                            *   volume 0. */
} pf_native_open_bar_view_t;

/** Which extension blocks of #pf_native_run_spec_ext_v1 are meaningful. */
typedef enum pf_native_spec_ext_mask_e {
    PF_NATIVE_SPEC_EXT_REPORT        = 1u << 0,
    PF_NATIVE_SPEC_EXT_PRICE_GRID    = 1u << 1,
    PF_NATIVE_SPEC_EXT_CALCULATION   = 1u << 2,
    PF_NATIVE_SPEC_EXT_OPEN_BAR_VIEW = 1u << 3,
    PF_NATIVE_SPEC_EXT_MARGIN        = 1u << 4,
    PF_NATIVE_SPEC_EXT_SUBSCRIPTIONS = 1u << 5,
    /** The generic risk limits. Only a caller whose
     *  pf_native_run_spec_ext_v1 carries the risk tail may set this bit; a
     *  caller sending the base layout is refused with PF_NATIVE_E_STRUCT. */
    PF_NATIVE_SPEC_EXT_RISK          = 1u << 6,
    /** The retained intrabar execution path. Needs the policy tail. */
    PF_NATIVE_SPEC_EXT_INTRABAR      = 1u << 7,
    /** The four feed-shape and presentation policies: slot labels, feed
     *  tolerance, the forced path order and abort reporting. Needs the policy
     *  tail. */
    PF_NATIVE_SPEC_EXT_FEED_POLICY   = 1u << 8,
    /** The auxiliary finer feed. Only a caller whose
     *  pf_native_run_spec_ext_v1 carries the auxiliary tail may set this bit;
     *  a caller sending any earlier layout is refused with
     *  PF_NATIVE_E_STRUCT. */
    PF_NATIVE_SPEC_EXT_AUXILIARY_FEED = 1u << 9,
    /** What the run keeps of its event record (`event_retention`). Only a
     *  caller whose pf_native_run_spec_ext_v1 carries the retention tail may
     *  set this bit; a caller sending any earlier layout is refused with
     *  PF_NATIVE_E_STRUCT. Without it the run keeps
     *  #PF_NATIVE_EVENT_RETENTION_FULL. */
    PF_NATIVE_SPEC_EXT_EVENT_RETENTION = 1u << 10,
    /** The settlement's quantity tolerance (`quantity_tolerance`). Only a
     *  caller whose pf_native_run_spec_ext_v1 carries the tolerance tail may
     *  set this bit; a caller sending any earlier layout is refused with
     *  PF_NATIVE_E_STRUCT. Without it the settlement stays exact. */
    PF_NATIVE_SPEC_EXT_QUANTITY_TOLERANCE = 1u << 11,
    /** The unfilled order cap (`max_unfilled_orders`). Only a caller whose
     *  pf_native_run_spec_ext_v1 carries the cap tail may set this bit; a
     *  caller sending any earlier layout is refused with PF_NATIVE_E_STRUCT.
     *  Without it the run keeps the default of 100000. */
    PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS = 1u << 12,
    /** Whether an interval without a print is a bar (`quiet_interval_bars`).
     *  It stands in the cap's tail; a caller sending any earlier layout is
     *  refused with PF_NATIVE_E_STRUCT. Without it such an interval is one. */
    PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS = 1u << 13,
    /** What the report measures (`report_options`). It stands in the cap's
     *  tail too; a caller sending any earlier layout is refused with
     *  PF_NATIVE_E_STRUCT. Without it both options are off. */
    PF_NATIVE_SPEC_EXT_REPORT_OPTIONS = 1u << 14,
    /** Which moment's account rate counts (`account_fx_at_bar_open`). It
     *  stands in the cap's tail too; a caller sending any earlier layout is
     *  refused with PF_NATIVE_E_STRUCT. Without it each price takes the rate
     *  of its own moment. */
    PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN = 1u << 15,
    /** Whether the account rounds money to ten significant digits
     *  (`ten_digit_money`), and what a size reads as. It stands in the cap's
     *  tail too; a caller sending any earlier layout is refused with
     *  PF_NATIVE_E_STRUCT. Without it no money is rounded, and a size is the
     *  double next to its decimal. */
    PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY = 1u << 16,
    /** Whether a margin call also covers what it costs itself
     *  (`margin_call_covers_cost`). It is read only together with
     *  #PF_NATIVE_SPEC_EXT_MARGIN. It stands in the cap's tail too; a caller
     *  sending any earlier layout is refused with PF_NATIVE_E_STRUCT. Without
     *  it a call does. */
    PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST = 1u << 17,
    /** How the run treats its orders, its margin calls and its risk limits
     *  where brokers do it differently (`order_rules`). It stands in the cap's
     *  tail too; a caller sending any earlier layout is refused with
     *  PF_NATIVE_E_STRUCT. Without it every rule is off. */
    PF_NATIVE_SPEC_EXT_ORDER_RULES = 1u << 18
} pf_native_spec_ext_mask_t;

/** What a run keeps of its event record — `NativeRunSpec::event_retention`,
 *  the `event_retention` word of #pf_native_run_spec_ext_v1, read under
 *  #PF_NATIVE_SPEC_EXT_EVENT_RETENTION.
 *
 *  WINDOW keeps the command journal only until the host has read it: a host
 *  that polls #strategy_native_events_v1 acknowledges what it has read
 *  (#strategy_native_acknowledge_events_v1) and the kernel drops the
 *  acknowledged events at the next script-bar boundary, while a host that
 *  never acknowledges is served by its callbacks alone and its window closes
 *  at every script-bar end. No driver point and no account row is kept.
 *  COMMANDS keeps the whole command journal and every account row, and no
 *  driver point. FULL keeps everything, O(run) in memory.
 *
 *  A C host that does not set the bit -- every caller of
 *  #strategy_configure_native_v1, and every caller of an earlier
 *  pf_native_run_spec_ext_v1 layout -- runs under FULL, the record its
 *  layout was published with, so reading a whole run's events after it has
 *  ended keeps working unchanged. The C++ default is WINDOW. */
typedef enum pf_native_event_retention_e {
    PF_NATIVE_EVENT_RETENTION_WINDOW   = 0, /**< The unread journal only. */
    PF_NATIVE_EVENT_RETENTION_FULL     = 1, /**< Journal, driver points, account rows. */
    PF_NATIVE_EVENT_RETENTION_COMMANDS = 2  /**< Journal and account rows. */
} pf_native_event_retention_t;

/** The bars a declared series is built from — `NativeSeriesSource`. */
typedef enum pf_native_series_source_e {
    PF_NATIVE_SERIES_SOURCE_INPUT          = 0, /**< The accepted input (the default). */
    PF_NATIVE_SERIES_SOURCE_AUXILIARY_FEED = 1  /**< The run's auxiliary finer feed. */
} pf_native_series_source_t;

/** When a declared series delivers a completed bucket —
 *  `NativeTimeframeSubscription::lookahead`, the `lookahead` word of
 *  #pf_native_subscription_v1. AT_FIRST_INPUT resolves the historical input
 *  ahead; a stream's live inputs have nothing ahead to resolve, so under
 *  either value they deliver each bucket at its completion. */
typedef enum pf_native_lookahead_e {
    PF_NATIVE_LOOKAHEAD_AT_COMPLETION  = 0, /**< On the input that completes the
                                             *   bucket (the default). */
    PF_NATIVE_LOOKAHEAD_AT_FIRST_INPUT = 1  /**< The bucket's final values, on its
                                             *   first contributing input. */
} pf_native_lookahead_t;

/** What a declared series holds on an accepted input that delivers no bucket
 *  of it — `NativeTimeframeSubscription::gaps`, the `gaps` word of
 *  #pf_native_subscription_v1. Neither value changes which buckets complete,
 *  when they are delivered or what they contain. */
typedef enum pf_native_gaps_e {
    PF_NATIVE_GAPS_HOLD  = 0, /**< The last delivered bucket, until the next
                               *   delivery replaces it (the default). */
    PF_NATIVE_GAPS_CLEAR = 1  /**< Nothing: #strategy_native_series_bar_v1
                               *   answers #PF_NATIVE_ABSENT on that input. */
} pf_native_gaps_t;

/** RESOLVED uses the match price for AT_MATCH and the price of the moment for
 *  AT_ACCEPTANCE. SIGNAL is the price of the moment moved by the run's
 *  slippage on the request's own side, then set on the run's price grid if it
 *  has one. SIGNAL_ON_TICK starts on the nearest tick and moves by whole
 *  ticks. Both keep the price of the call for either time. The price the
 *  order waits for plays no part. */
typedef enum pf_native_size_price_e {
    PF_NATIVE_SIZE_PRICE_RESOLVED       = 0,
    PF_NATIVE_SIZE_PRICE_SIGNAL         = 1,
    PF_NATIVE_SIZE_PRICE_SIGNAL_ON_TICK = 2
} pf_native_size_price_t;

/** WHICH measurement of the bound scope a fractional reduce takes its
 *  fraction of — `native_order::ScopeBasis`. AT_MATCH reads the scope as it
 *  stands at the matching candidate. AT_ACCEPTANCE freezes the scope SIZE
 *  when the request is accepted, so two 50 % siblings on one 10-unit lot both
 *  claim 5 under GROSS even after the first has executed. */
typedef enum pf_native_scope_basis_e {
    PF_NATIVE_SCOPE_BASIS_AT_MATCH      = 0,
    PF_NATIVE_SCOPE_BASIS_AT_ACCEPTANCE = 1
} pf_native_scope_basis_t;

/** Which intrabar execution path the run retains — the alternative of
 *  `IntrabarPath`. NONE is the whole default surface. LOWER_TF retains the
 *  caller's own finer bars (and is the one mode that delivers
 *  #pf_native_callbacks_v1::on_sub_bar). SYNTHESIZED samples each script
 *  bar's own OHLC path through the generic sampler and retains no feed. */
typedef enum pf_native_intrabar_kind_e {
    PF_NATIVE_INTRABAR_NONE        = 0,
    PF_NATIVE_INTRABAR_LOWER_TF    = 1,
    PF_NATIVE_INTRABAR_SYNTHESIZED = 2
} pf_native_intrabar_kind_t;

/** Whether matching stays continuous between generated samples —
 *  `IntrabarPath::SampleEligibility`. LOWER_TF only; a synthesized path's
 *  point-only eligibility is inherent to that mode. */
typedef enum pf_native_sample_eligibility_e {
    PF_NATIVE_SAMPLE_CONTINUOUS_SEGMENTS   = 0,
    PF_NATIVE_SAMPLE_DISTRIBUTION_SAMPLES  = 1
} pf_native_sample_eligibility_t;

/** Whether a confirmed bar must name a canonical input slot —
 *  `NativeSlotLabelPolicy`. A feed-shape policy, not a source-language one;
 *  the two modes never share a continuation. */
typedef enum pf_native_slot_label_e {
    PF_NATIVE_SLOT_LABEL_CANONICAL     = 0,
    PF_NATIVE_SLOT_LABEL_FEED_TOLERANT = 1
} pf_native_slot_label_t;

/** Opt-in admission exceptions for a tolerated input-feed shape —
 *  `NativeFeedTolerance`. A BIT MASK, not an enumerator: the values combine,
 *  and any bit outside this set is PF_NATIVE_E_TAG. */
typedef enum pf_native_feed_tolerance_e {
    PF_NATIVE_FEED_TOLERANCE_NONE               = 0,
    /** Any finite price in batch, warmup and live bars, in the smaller bars, the
     *  finer feed and ticks, and NaN as the volume of a bar or tick: the feed has
     *  none for it. */
    PF_NATIVE_FEED_TOLERANCE_BATCH_STRUCTURAL   = 1u << 0,
    /** On its own, permits zero during warmup except at the final close. */
    PF_NATIVE_FEED_TOLERANCE_WARMUP_NONNEGATIVE = 1u << 1
} pf_native_feed_tolerance_t;

/** Generic ordering for a modeled OHLC path — `NativePathOrder`. AUTO keeps
 *  the open-proximity rule; the forced modes make the first excursion
 *  explicit for replay and live hosts. */
typedef enum pf_native_path_order_e {
    PF_NATIVE_PATH_ORDER_AUTO       = 0,
    PF_NATIVE_PATH_ORDER_HIGH_FIRST = 1,
    PF_NATIVE_PATH_ORDER_LOW_FIRST  = 2
} pf_native_path_order_t;

/** How a cooperative abort is presented — `NativeAbortReporting`. */
typedef enum pf_native_abort_reporting_e {
    PF_NATIVE_ABORT_ERROR = 0,
    PF_NATIVE_ABORT_QUIET = 1
} pf_native_abort_reporting_t;

/** Why the kernel is asking the host to calculate — `NativeCalculationReason`,
 *  the `reason` argument of #pf_native_callbacks_v1::on_recalculate.
 *  SUB_BAR is reserved and never delivered there: a lower-timeframe sub-bar
 *  has its own hook, #pf_native_callbacks_v1::on_sub_bar. */
typedef enum pf_native_calc_reason_e {
    PF_NATIVE_CALC_BAR_CLOSE  = 0, /**< The script bar's own calculation; `cause` NULL. */
    PF_NATIVE_CALC_ORDER_FILL = 1, /**< Behind a fill, or once for the fills of a stop;
                                    *   `cause` is that fill, or the last. */
    PF_NATIVE_CALC_TICK       = 2, /**< At a modeled point or print; `cause` NULL. */
    PF_NATIVE_CALC_SUB_BAR    = 3  /**< Reserved; see on_sub_bar. */
} pf_native_calc_reason_t;

/** What an ANSWERING callback's return value means.
 *
 *  The answering hooks of #pf_native_callbacks_v1 do not report success:
 *  their return value selects WHOSE answer the kernel uses, so every value is
 *  in contract and an answering hook can never fail the run. A host that
 *  needs to abort does it from an observation callback, which keeps the
 *  "non-zero ends the run Failed" rule exactly where it already was. */
typedef enum pf_native_answer_e {
    PF_NATIVE_ANSWER_DEFAULT  = 0, /**< Keep the kernel's own; the output is ignored. */
    PF_NATIVE_ANSWER_PROVIDED = 1  /**< Use the output. Any non-zero value means this. */
} pf_native_answer_t;

/** Where an opened lot's own fill sits on its entry bar's modeled path —
 *  `OpenedLotFillPoint`, the one fact
 *  #strategy_native_declare_opened_lot_entry_bar_mask_v1 carries. ON_PATH is
 *  a fill at a price the path reaches: the kernel derives which end of the
 *  bar, if either, the path had already reached before it. AFTER_PATH is a
 *  fill at the bar's closing point, after the whole path: both ends precede
 *  it. */
typedef enum pf_native_opened_lot_fill_point_e {
    PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH    = 0,
    PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH = 1
} pf_native_opened_lot_fill_point_t;
/* ── The readout words ─────────────────────────────────────────────
 * Every enumeration below names a word the runtime WRITES for a C host: a
 * field of a struct it fills or presents, an event's reason, a callback
 * argument or an out-parameter. The fields stay the integer words they were
 * published as, so no layout moves; each value is written by an exhaustive
 * translation of its kernel enumeration, and a kernel value no enumeration
 * here names cannot build (src/native_c_host.cpp). */
/** Where a point's price came from — `NativePriceProvenance`: the
 *  `provenance` word of #pf_native_decision_v1 and #pf_native_event_v1. */
typedef enum pf_native_price_provenance_e {
    PF_NATIVE_PROVENANCE_CONFIRMED               = 0, /**< A confirmed input bar's own label,
                                                       *   or a point on its modeled path. */
    PF_NATIVE_PROVENANCE_OBSERVED_PRINT          = 1, /**< A realtime print. */
    PF_NATIVE_PROVENANCE_MODELED_OHLC_OPEN       = 2, /**< A modeled path's opening point. */
    PF_NATIVE_PROVENANCE_MODELED_OHLC_CLOSE      = 3, /**< A modeled path's closing point. */
    PF_NATIVE_PROVENANCE_CARRIED_OPEN            = 4, /**< A quiet tradable interval's carried
                                                       *   last price. */
    PF_NATIVE_PROVENANCE_AFTER_CALCULATION_CLOSE = 5, /**< The close point right after a
                                                       *   calculation. */
    PF_NATIVE_PROVENANCE_PARTIAL_FINALIZED       = 6, /**< A partially finalized observed slot. */
    PF_NATIVE_PROVENANCE_CALCULATION             = 7, /**< The script calculation point itself. */
    PF_NATIVE_PROVENANCE_CURRENT_EXECUTION       = 8  /**< A synchronous
                                                       *   #strategy_native_execute_current_v1. */
} pf_native_price_provenance_t;

/** Which leg of a modeled OHLC walk a point sits on — `NativePathPhase`: the
 *  `path_phase` word of #pf_native_decision_v1 and #pf_native_event_v1.
 *  NONE is a discrete point (a
 *  calculation, an observed print); the other four are the waypoints, in the
 *  order the run's path order resolves. */
typedef enum pf_native_path_phase_e {
    PF_NATIVE_PATH_PHASE_NONE  = 0,
    PF_NATIVE_PATH_PHASE_OPEN  = 1,
    PF_NATIVE_PATH_PHASE_HIGH  = 2,
    PF_NATIVE_PATH_PHASE_LOW   = 3,
    PF_NATIVE_PATH_PHASE_CLOSE = 4
} pf_native_path_phase_t;

/** How a script interval or a higher-timeframe bucket was closed —
 *  `NativeCompletionKind`: #pf_native_decision_v1::completion and the
 *  `completion` argument of #pf_native_callbacks_v1::on_timeframe_bar. */
typedef enum pf_native_completion_kind_e {
    PF_NATIVE_COMPLETION_KIND_CONFIRMED         = 0, /**< Its own last contributing bar reached its close,
                                                      *   clipped or not (a sliver: the bar that covers it). */
    PF_NATIVE_COMPLETION_KIND_LAZY_COMPLETE     = 1, /**< A later input revealed the close; for a script interval
                                                      *   also the time told to a live run on bars, or an opted-in batch horizon. */
    PF_NATIVE_COMPLETION_KIND_SESSION_SHORTENED = 2, /**< The session close clipped it. */
    PF_NATIVE_COMPLETION_KIND_PARTIAL_FINALIZED = 3  /**< A stream end finalized a forming
                                                      *   observed slot. */
} pf_native_completion_kind_t;

/** Which quote #pf_native_decision_v1::price is — `NativeCurrentQuoteKind`:
 *  the callback's own market decision point, or the execution it is anchored
 *  to (inside `on_applied`). */
typedef enum pf_native_quote_kind_e {
    PF_NATIVE_QUOTE_MARKET_DECISION  = 0,
    PF_NATIVE_QUOTE_EXECUTION_ANCHOR = 1
} pf_native_quote_kind_t;

/** Why an applied execution finished its request —
 *  `native_order::AppliedTerminalReason`: #pf_native_applied_v1::terminal_reason
 *  and the `reason` of a terminal #PF_NATIVE_EVENT_APPLIED row. */
typedef enum pf_native_terminal_reason_e {
    PF_NATIVE_TERMINAL_WORKING_UNITS_SATISFIED = 0,
    PF_NATIVE_TERMINAL_FLATTENED               = 1,
    PF_NATIVE_TERMINAL_TARGET_EXHAUSTED        = 2
} pf_native_terminal_reason_t;

/** Why the kernel refused a request — `native_order::RequestRejectReason`:
 *  the `reject` out-parameter of #strategy_native_submit_v1 and
 *  #strategy_native_replace_ext_v1, and the `reason` of a
 *  #PF_NATIVE_EVENT_REJECTED or #PF_NATIVE_EVENT_REPLACE_REJECTED row. */
typedef enum pf_native_reject_reason_e {
    PF_NATIVE_REJECT_INVALID_QUANTITY       = 0,
    PF_NATIVE_REJECT_OFF_GRID               = 1,
    PF_NATIVE_REJECT_INVALID_TRIGGER        = 2,
    PF_NATIVE_REJECT_INVALID_CAPACITY       = 3, /* Declared; no call answers it. */
    PF_NATIVE_REJECT_INVALID_OWNER          = 4,
    PF_NATIVE_REJECT_INVALID_QUANTITY_BASIS = 5,
    PF_NATIVE_REJECT_INVALID_GROUP          = 6,
    PF_NATIVE_REJECT_PLACEMENT_ADMISSION    = 7  /**< The quantity frozen at acceptance failed opening admission,
                                                  *   the money asked at the call falls short
                                                  *   (#PF_NATIVE_ORDER_RULE_MONEY_AT_CALL),
                                                  *   or a risk limit gives no call units while it stops the run
                                                  *   (#PF_NATIVE_ORDER_RULE_RISK_LIMITS_STOP_CALLS). */
} pf_native_reject_reason_t;

/** Why a live request left the book unfilled — `native_order::CancelReason`:
 *  the `reason` of a #PF_NATIVE_EVENT_CANCELLED row. */
typedef enum pf_native_cancel_reason_e {
    PF_NATIVE_CANCEL_USER                 = 0, /**< The host's own cancel. */
    PF_NATIVE_CANCEL_GROUP                = 1, /**< A group sibling's fill withdrew it, or its refusal above
                                                *   its highest price (#PF_NATIVE_ORDER_RULE_MONEY_AT_CALL). */
    PF_NATIVE_CANCEL_OWNER_GONE           = 2, /**< Its owner left the book first. */
    PF_NATIVE_CANCEL_UNSUPPORTED_RELATION = 3, /**< Its owner's fill gave it no lot, or a level that is no finite number. */
    PF_NATIVE_CANCEL_SUPERSEDED           = 4  /**< Never given: an order of the account is
                                                *   no request before it trades. Kept so
                                                *   that the numbers stay. */
} pf_native_cancel_reason_t;

/** Why a matching candidate was refused — `native_order::MatchRejectReason`:
 *  the `reason` of a #PF_NATIVE_EVENT_MATCH_REJECTED row. */
typedef enum pf_native_match_reject_e {
    PF_NATIVE_MATCH_REJECT_NONPOSITIVE_PRICE     = 0,
    PF_NATIVE_MATCH_REJECT_OPENING_DIRECTION     = 1, /**< `allowed_open_directions`. */
    PF_NATIVE_MATCH_REJECT_MAX_ABS_UNITS         = 2,
    PF_NATIVE_MATCH_REJECT_MAX_OPEN_LOTS         = 3, /**< The fill would exceed the open lot limit. */
    PF_NATIVE_MATCH_REJECT_INITIAL_MARGIN        = 4,
    PF_NATIVE_MATCH_REJECT_TERMS_UNRESOLVED      = 5,
    PF_NATIVE_MATCH_REJECT_INVALID_TERMS         = 6,
    PF_NATIVE_MATCH_REJECT_NO_OPPOSITE_EXPOSURE  = 7,
    PF_NATIVE_MATCH_REJECT_HOST_PRECOMMIT        = 8,
    PF_NATIVE_MATCH_REJECT_RISK_LIMIT            = 9, /**< An opening refused while a risk
                                                       *   limit blocks. */
    PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY = 10 /**< A quantity the settlement
                                                          *   cannot book exactly on
                                                          *   this book: the request
                                                          *   ends, nothing moves and
                                                          *   the run goes on. */
} pf_native_match_reject_t;

/** Which trigger a price reached — `native_order::ActivationKind`: the
 *  `reason` of a #PF_NATIVE_EVENT_ACTIVATED row. */
typedef enum pf_native_activation_e {
    PF_NATIVE_ACTIVATION_STOP          = 0,
    PF_NATIVE_ACTIVATION_STOP_LIMIT    = 1,
    PF_NATIVE_ACTIVATION_TRAIL_ARM     = 2,
    PF_NATIVE_ACTIVATION_TRAIL_TRIGGER = 3
} pf_native_activation_t;

/** Who issued a live request — `native_order::RequestOrigin`:
 *  #pf_native_working_v1::origin. */
typedef enum pf_native_origin_e {
    PF_NATIVE_ORIGIN_HOST               = 0,
    PF_NATIVE_ORIGIN_KERNEL_LIQUIDATION = 1, /**< The run's margin model. */
    PF_NATIVE_ORIGIN_KERNEL_RISK        = 2  /**< The run's risk limits. */
} pf_native_origin_t;

/** A run's durable first failure — `NativeFailureCode`:
 *  #pf_native_state_v1::failure_code. #PF_NATIVE_FAILURE_CALLBACK is the
 *  historical spelling of #PF_NATIVE_FAILURE_CALLBACK_EXCEPTION. */
typedef enum pf_native_failure_code_e {
    PF_NATIVE_FAILURE_NONE                  = 0,
    PF_NATIVE_FAILURE_INVALID_SPECIFICATION = 1,  /**< A spec refused at configure. */
    PF_NATIVE_FAILURE_CONTRACT              = 2,  /**< A lifecycle misuse. */
    PF_NATIVE_FAILURE_PREFLIGHT             = 3,  /**< A bar array the driver refused. */
    PF_NATIVE_FAILURE_UNSUPPORTED_SOURCE    = 4,
    PF_NATIVE_FAILURE_CALLBACK_EXCEPTION    = 5,  /**< A callback returned non-zero. */
    PF_NATIVE_FAILURE_SETTLEMENT_FAILURE    = 6,
    PF_NATIVE_FAILURE_ALLOCATION            = 7,
    PF_NATIVE_FAILURE_COUNTER_EXHAUSTED     = 8,
    PF_NATIVE_FAILURE_ABORTED               = 9,  /**< A cooperative abort. */
    PF_NATIVE_FAILURE_PROJECTION_MISMATCH   = 10,
    PF_NATIVE_FAILURE_CALENDAR              = 11,
    PF_NATIVE_FAILURE_UNEXPECTED            = 12
} pf_native_failure_code_t;

/** Which operation was in flight when the failure latched —
 *  `NativeFailureOperation`: #pf_native_state_v1::failure_operation. */
typedef enum pf_native_failure_operation_e {
    PF_NATIVE_OPERATION_NONE       = 0,
    PF_NATIVE_OPERATION_CONFIGURE  = 1,
    PF_NATIVE_OPERATION_BEGIN      = 2,
    PF_NATIVE_OPERATION_COMMAND    = 3,
    PF_NATIVE_OPERATION_INPUT      = 4,
    PF_NATIVE_OPERATION_CALLBACK   = 5,
    PF_NATIVE_OPERATION_SETTLEMENT = 6,
    PF_NATIVE_OPERATION_MUTATION   = 7,
    PF_NATIVE_OPERATION_STREAM     = 8
} pf_native_failure_operation_t;

/** Which driving a Running run is in — `NativeRunPhase`:
 *  #pf_native_state_v1::phase. */
typedef enum pf_native_run_phase_e {
    PF_NATIVE_PHASE_BATCH    = 0,
    PF_NATIVE_PHASE_WARMUP   = 1, /**< A stream's warmup replay. */
    PF_NATIVE_PHASE_REALTIME = 2  /**< A stream's realtime leg. */
} pf_native_run_phase_t;

/** How a Completed run ended — `NativeCompletion`:
 *  #pf_native_state_v1::completion. */
typedef enum pf_native_completion_e {
    PF_NATIVE_COMPLETION_BATCH_COMPLETE = 0,
    PF_NATIVE_COMPLETION_STREAM_ENDED   = 1
} pf_native_completion_t;
/* ── The typed refusal words of a declaration and an append ──────── */
/** Why a declaration was refused — `NativeRunSpecError`, the kernel's own
 *  validation word: the `error` out-parameter of
 *  #strategy_native_declare_subscriptions_ext_v1,
 *  #strategy_native_declare_auxiliary_feed_v1 and
 *  #strategy_configure_native_ext_result_v1. Read beside the
 *  #pf_native_spec_field_t the same call writes. Every value the run spec's
 *  validation can answer is named, the ones a begin-time declaration cannot
 *  reach included, so one enumeration reads every setup refusal. */
typedef enum pf_native_spec_error_e {
    PF_NATIVE_SPEC_ERROR_NONE                                   = 0, /**< Applied. */
    PF_NATIVE_SPEC_ERROR_EMPTY_REQUIRED_STRING                  = 1,
    PF_NATIVE_SPEC_ERROR_EMBEDDED_NUL                           = 2,
    PF_NATIVE_SPEC_ERROR_INVALID_UTF8                           = 3,
    PF_NATIVE_SPEC_ERROR_ZERO_RUN_NUMBER                        = 4,
    PF_NATIVE_SPEC_ERROR_INVALID_TIMEFRAME                      = 5,
    PF_NATIVE_SPEC_ERROR_INCOMPATIBLE_TIMEFRAMES                = 6,
    PF_NATIVE_SPEC_ERROR_UNRESOLVED_TIMEZONE                    = 7,
    PF_NATIVE_SPEC_ERROR_INVALID_SESSION                        = 8,
    PF_NATIVE_SPEC_ERROR_NOT_FINITE_POSITIVE                    = 9,
    PF_NATIVE_SPEC_ERROR_SLIPPAGE_OUT_OF_RANGE                  = 10,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_FEE_KIND                       = 11,
    PF_NATIVE_SPEC_ERROR_NOT_FINITE_NONNEGATIVE                 = 12,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_CLOSE_EXECUTION                = 13,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_ABORT_REPORTING                = 14,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_OPEN_DIRECTIONS                = 15,
    PF_NATIVE_SPEC_ERROR_ZERO_LOT_LIMIT                         = 16,
    PF_NATIVE_SPEC_ERROR_ALLOCATION_FAILURE                     = 17, /**< Staging threw. */
    PF_NATIVE_SPEC_ERROR_CALENDAR_FAILURE                       = 18, /**< No calendar resolved it. */
    PF_NATIVE_SPEC_ERROR_INVALID_INTRABAR_PATH                  = 19,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_INTRABAR_SAMPLE_ELIGIBILITY    = 20,
    PF_NATIVE_SPEC_ERROR_INVALID_UNDETECTED_TIMEFRAME           = 21,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_SLOT_LABEL_POLICY              = 22,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_FEED_TOLERANCE                 = 23, /**< `feed_tolerance`: the
                                                                       *   kernel's
                                                                       *   `legacy_tolerance`. */
    PF_NATIVE_SPEC_ERROR_UNKNOWN_PATH_ORDER                     = 24,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_REPORT_POLICY                  = 25,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_PRICE_GRID                     = 26,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_GRID_ROUNDING                  = 27,
    PF_NATIVE_SPEC_ERROR_GRID_REQUIRES_PRICE_TICK               = 28,
    PF_NATIVE_SPEC_ERROR_INVALID_SUBSCRIPTION_TIMEFRAME         = 29,
    PF_NATIVE_SPEC_ERROR_SUBSCRIPTION_FINER_THAN_INPUT          = 30,
    PF_NATIVE_SPEC_ERROR_DUPLICATE_SUBSCRIPTION_TIMEFRAME       = 31,
    PF_NATIVE_SPEC_ERROR_UNORDERED_SUBSCRIPTION_BARS            = 32,
    PF_NATIVE_SPEC_ERROR_SUBSCRIPTION_WITHOUT_TIMEFRAME         = 33,
    PF_NATIVE_SPEC_ERROR_MARGIN_MODEL_CONFLICT                  = 34,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_LIQUIDATION_SIZING             = 35,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_LIQUIDATION_CHECK              = 36,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_MARGIN_EQUITY_BASIS            = 37,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_LIQUIDATION_LEVEL_BASE         = 38,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_CALCULATION_TRIGGER            = 39,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_OPEN_BAR_VIEW                  = 40,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_RISK_DAY                       = 41,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_RISK_ACTION                    = 42,
    PF_NATIVE_SPEC_ERROR_ZERO_RISK_LIMIT                        = 43,
    PF_NATIVE_SPEC_ERROR_MARGIN_SIDE_UNDECLARED                 = 44,
    PF_NATIVE_SPEC_ERROR_INVALID_AUXILIARY_FEED_TIMEFRAME       = 45,
    PF_NATIVE_SPEC_ERROR_AUXILIARY_FEED_NOT_FINER_THAN_INPUT    = 46,
    PF_NATIVE_SPEC_ERROR_UNORDERED_AUXILIARY_FEED_BARS          = 47,
    PF_NATIVE_SPEC_ERROR_INVALID_AUXILIARY_FEED_BAR             = 48,
    PF_NATIVE_SPEC_ERROR_AUXILIARY_FEED_WITHOUT_TIMEFRAME       = 49,
    PF_NATIVE_SPEC_ERROR_UNKNOWN_SERIES_SOURCE                  = 50,
    PF_NATIVE_SPEC_ERROR_SUBSCRIPTION_WITHOUT_AUXILIARY_FEED    = 51,
    PF_NATIVE_SPEC_ERROR_SUBSCRIPTION_FINER_THAN_AUXILIARY_FEED = 52,
    PF_NATIVE_SPEC_ERROR_WRONG_PHASE                            = 53, /**< The CALL was refused
                                                                       *   before any field was
                                                                       *   judged: not in the
                                                                       *   phase it is legal
                                                                       *   in. Read with
                                                                       *   FIELD_NONE. */
    PF_NATIVE_SPEC_ERROR_UNKNOWN_EVENT_RETENTION                = 54, /**< An `event_retention`
                                                                       *   word outside
                                                                       *   #pf_native_event_retention_t. */
    PF_NATIVE_SPEC_ERROR_ABORTED_HOST_NO_REUSABLE_RUN_SPEC      = 55, /**< An aborted host had
                                                                       *   no reusable spec.
                                                                       *   Defensive: a
                                                                       *   cooperative abort
                                                                       *   latches only while a
                                                                       *   run holds its spec,
                                                                       *   and the Failed state
                                                                       *   keeps it, so no
                                                                       *   public call reaches
                                                                       *   this word. */
    PF_NATIVE_SPEC_ERROR_SESSION_KEY_CHANGED_ON_REUSE           = 56, /**< A reused host's
                                                                       *   session key changed. */
    PF_NATIVE_SPEC_ERROR_RUN_NUMBER_NOT_ABOVE_CONSUMED_HIGH_WATER = 57, /**< A reused host's
                                                                          *   run number did not
                                                                          *   exceed its high-water. */
    /* 58-66: the instrument-feed refusals of a C++ spec (NativeRunSpec::
     * instrument_feeds). A C run spec has no instrument feed, so no C call
     * answers them; they are named so the translation stays exhaustive. */
    PF_NATIVE_SPEC_ERROR_INVALID_INSTRUMENT_FEED_TIMEFRAME      = 58,
    PF_NATIVE_SPEC_ERROR_DUPLICATE_INSTRUMENT_FEED              = 59,
    PF_NATIVE_SPEC_ERROR_UNORDERED_INSTRUMENT_FEED_BARS         = 60,
    PF_NATIVE_SPEC_ERROR_INVALID_INSTRUMENT_FEED_BAR            = 61,
    PF_NATIVE_SPEC_ERROR_INVALID_INSTRUMENT_FEED_CLOSE          = 62,
    PF_NATIVE_SPEC_ERROR_INVALID_INSTRUMENT_FEED_COLUMN         = 63,
    PF_NATIVE_SPEC_ERROR_SUBSCRIPTION_WITHOUT_INSTRUMENT_FEED   = 64,
    PF_NATIVE_SPEC_ERROR_INSTRUMENT_SUBSCRIPTION_BARS           = 65,
    PF_NATIVE_SPEC_ERROR_INSTRUMENT_ON_NON_INSTRUMENT_SERIES    = 66
} pf_native_spec_error_t;

/** Where a declaration was refused — `NativeRunSpecField`, the first field
 *  the kernel's validation found: the `field` out-parameter of
 *  #strategy_native_declare_subscriptions_ext_v1,
 *  #strategy_native_declare_auxiliary_feed_v1 and
 *  #strategy_configure_native_ext_result_v1. */
typedef enum pf_native_spec_field_e {
    PF_NATIVE_SPEC_FIELD_NONE                        = 0, /**< Not about one field. */
    PF_NATIVE_SPEC_FIELD_SESSION_KEY                 = 1,
    PF_NATIVE_SPEC_FIELD_RUN_NUMBER                  = 2,
    PF_NATIVE_SPEC_FIELD_INPUT_TIMEFRAME             = 3,
    PF_NATIVE_SPEC_FIELD_SCRIPT_TIMEFRAME            = 4,
    PF_NATIVE_SPEC_FIELD_TICKER                      = 5,
    PF_NATIVE_SPEC_FIELD_TICKER_ID                   = 6,
    PF_NATIVE_SPEC_FIELD_TYPE                        = 7,
    PF_NATIVE_SPEC_FIELD_CURRENCY                    = 8,
    PF_NATIVE_SPEC_FIELD_BASE_CURRENCY               = 9,
    PF_NATIVE_SPEC_FIELD_DESCRIPTION                 = 10,
    PF_NATIVE_SPEC_FIELD_VOLUME_TYPE                 = 11,
    PF_NATIVE_SPEC_FIELD_TIMEZONE                    = 12,
    PF_NATIVE_SPEC_FIELD_SESSION                     = 13,
    PF_NATIVE_SPEC_FIELD_CHART_TIMEZONE              = 14,
    PF_NATIVE_SPEC_FIELD_INITIAL_CAPITAL             = 15,
    PF_NATIVE_SPEC_FIELD_POINT_VALUE                 = 16,
    PF_NATIVE_SPEC_FIELD_ACCOUNT_FX                  = 17,
    PF_NATIVE_SPEC_FIELD_PRICE_TICK                  = 18,
    PF_NATIVE_SPEC_FIELD_SLIPPAGE_TICKS              = 19,
    PF_NATIVE_SPEC_FIELD_FEE_KIND                    = 20,
    PF_NATIVE_SPEC_FIELD_FEE_VALUE                   = 21,
    PF_NATIVE_SPEC_FIELD_QUANTITY_GRID               = 22,
    PF_NATIVE_SPEC_FIELD_CLOSE_EXECUTION             = 23,
    PF_NATIVE_SPEC_FIELD_ABORT_REPORTING             = 24,
    PF_NATIVE_SPEC_FIELD_MAX_ABS_UNITS               = 25,
    PF_NATIVE_SPEC_FIELD_MAX_OPEN_LOTS               = 26,
    PF_NATIVE_SPEC_FIELD_ALLOWED_OPEN_DIRECTIONS     = 27,
    PF_NATIVE_SPEC_FIELD_INITIAL_MARGIN_FRACTION     = 28,
    PF_NATIVE_SPEC_FIELD_INTRABAR_TIMEFRAME          = 29,
    PF_NATIVE_SPEC_FIELD_INTRABAR_SAMPLES            = 30,
    PF_NATIVE_SPEC_FIELD_INTRABAR_DISTRIBUTION       = 31,
    PF_NATIVE_SPEC_FIELD_INTRABAR_VOLUME_SAMPLES     = 32,
    PF_NATIVE_SPEC_FIELD_INTRABAR_SAMPLE_ELIGIBILITY = 33,
    PF_NATIVE_SPEC_FIELD_TIMEFRAME_UNDETECTED        = 34,
    PF_NATIVE_SPEC_FIELD_SLOT_LABEL_POLICY           = 35,
    PF_NATIVE_SPEC_FIELD_FEED_TOLERANCE              = 36, /**< `feed_tolerance`: the kernel's
                                                            *   `legacy_tolerance`. */
    PF_NATIVE_SPEC_FIELD_PATH_ORDER                  = 37,
    PF_NATIVE_SPEC_FIELD_REPORT_POLICY               = 38,
    PF_NATIVE_SPEC_FIELD_PRICE_GRID                  = 39,
    PF_NATIVE_SPEC_FIELD_GRID_ROUNDING               = 40,
    PF_NATIVE_SPEC_FIELD_SUBSCRIPTION_TIMEFRAME      = 41,
    PF_NATIVE_SPEC_FIELD_SUBSCRIPTION_BARS           = 42,
    PF_NATIVE_SPEC_FIELD_MARGIN_MODEL                = 43,
    PF_NATIVE_SPEC_FIELD_MARGIN_INITIAL              = 44,
    PF_NATIVE_SPEC_FIELD_MARGIN_MAINTENANCE          = 45,
    PF_NATIVE_SPEC_FIELD_MARGIN_SIZING               = 46,
    PF_NATIVE_SPEC_FIELD_MARGIN_CALL_MULTIPLE        = 47,
    PF_NATIVE_SPEC_FIELD_MARGIN_MIN_UNITS            = 48,
    PF_NATIVE_SPEC_FIELD_MARGIN_CHECK                = 49,
    PF_NATIVE_SPEC_FIELD_MARGIN_EQUITY_BASIS         = 50,
    PF_NATIVE_SPEC_FIELD_MARGIN_LEVEL_BASE           = 51,
    PF_NATIVE_SPEC_FIELD_CALCULATION                 = 52,
    PF_NATIVE_SPEC_FIELD_OPEN_BAR_VIEW               = 53,
    PF_NATIVE_SPEC_FIELD_RISK_LIMITS                 = 54,
    PF_NATIVE_SPEC_FIELD_RISK_DRAWDOWN               = 55,
    PF_NATIVE_SPEC_FIELD_RISK_INTRADAY_LOSS          = 56,
    PF_NATIVE_SPEC_FIELD_RISK_LOSS_DAYS              = 57,
    PF_NATIVE_SPEC_FIELD_RISK_FILLS_PER_DAY          = 58,
    PF_NATIVE_SPEC_FIELD_RISK_DAY_BASIS              = 59,
    PF_NATIVE_SPEC_FIELD_RISK_ACTION                 = 60,
    PF_NATIVE_SPEC_FIELD_AUXILIARY_FEED_TIMEFRAME    = 61,
    PF_NATIVE_SPEC_FIELD_AUXILIARY_FEED_BARS         = 62,
    PF_NATIVE_SPEC_FIELD_SUBSCRIPTION_SOURCE         = 63,
    PF_NATIVE_SPEC_FIELD_EVENT_RETENTION             = 64,
    PF_NATIVE_SPEC_FIELD_QUANTITY_TOLERANCE          = 65,
    /* 66-71: the instrument-feed fields of a C++ spec; see 58-66 above. */
    PF_NATIVE_SPEC_FIELD_INSTRUMENT_FEED_INSTRUMENT  = 66,
    PF_NATIVE_SPEC_FIELD_INSTRUMENT_FEED_TIMEFRAME   = 67,
    PF_NATIVE_SPEC_FIELD_INSTRUMENT_FEED_BARS        = 68,
    PF_NATIVE_SPEC_FIELD_INSTRUMENT_FEED_CLOSE       = 69,
    PF_NATIVE_SPEC_FIELD_INSTRUMENT_FEED_COLUMNS     = 70,
    PF_NATIVE_SPEC_FIELD_SUBSCRIPTION_INSTRUMENT     = 71,
    PF_NATIVE_SPEC_FIELD_COUNTRY                     = 72,
    PF_NATIVE_SPEC_FIELD_SESSION_CORRECTIONS         = 73,
    PF_NATIVE_SPEC_FIELD_SESSION_HOLIDAYS            = 74
} pf_native_spec_field_t;

/** Why an append was refused — `NativeAuxiliaryAppendError`: the `error`
 *  out-parameter of #strategy_native_append_auxiliary_bars_ext_v1. None of
 *  them fails the host but REENTRANT, which latches the contract failure
 *  every reentrant stream input is, and ALLOCATION_FAILURE. */
typedef enum pf_native_append_error_e {
    PF_NATIVE_APPEND_ERROR_NONE                          = 0, /**< Applied. */
    PF_NATIVE_APPEND_ERROR_HOST_FAILED                   = 1, /**< The host had already
                                                               *   failed. */
    PF_NATIVE_APPEND_ERROR_REENTRANT                     = 2, /**< From inside a callback or
                                                               *   an in-flight input. */
    PF_NATIVE_APPEND_ERROR_NOT_REALTIME                  = 3, /**< Not on a stream's
                                                               *   realtime leg. */
    PF_NATIVE_APPEND_ERROR_NO_AUXILIARY_FEED             = 4, /**< The run declared no
                                                               *   feed. */
    PF_NATIVE_APPEND_ERROR_INVALID_BAR_ARRAY             = 5, /**< A NULL array with a
                                                               *   non-zero count. */
    PF_NATIVE_APPEND_ERROR_INVALID_BAR                   = 6, /**< `index` has invalid
                                                               *   OHLCV. */
    PF_NATIVE_APPEND_ERROR_UNORDERED_BARS                = 7, /**< `index` is not strictly
                                                               *   after its predecessor
                                                               *   (the feed's last bar
                                                               *   for index 0). */
    PF_NATIVE_APPEND_ERROR_INPUT_PERIOD_ALREADY_ACCEPTED = 8, /**< The first bar opened
                                                               *   inside an input period
                                                               *   already accepted. */
    PF_NATIVE_APPEND_ERROR_ALLOCATION_FAILURE            = 9  /**< Growing the feed threw;
                                                               *   this fails the host. */
} pf_native_append_error_t;
/* ── The policy hooks' words ───────────────────────────────────── */
/** How an opening settles against an opposite book —
 *  `native_order::OpeningShape`, #pf_native_terms_v1::shape. Only an OPENING
 *  may name a shape other than TRANSACT: a kernel-sized one
 *  (#PF_NATIVE_INTENT_SIZED) that the answer is about; the kernel refuses any
 *  other with #PF_NATIVE_MATCH_REJECT_INVALID_TERMS. */
typedef enum pf_native_opening_shape_e {
    PF_NATIVE_OPENING_SHAPE_TRANSACT       = 0, /**< Net against the book (the default). */
    PF_NATIVE_OPENING_SHAPE_REVERSE_TO     = 1, /**< Close the opposite book, then open the
                                                 *   units. */
    PF_NATIVE_OPENING_SHAPE_CLOSE_OPPOSITE = 2  /**< Close the opposite book and open the
                                                 *   remainder. */
} pf_native_opening_shape_t;

/** Which price a matching candidate is at — `native_order::NativeCandidatePriceKind`,
 *  #pf_native_terms_view_v1::price_kind. */
typedef enum pf_native_candidate_price_e {
    PF_NATIVE_CANDIDATE_PRICE_POINT_PRICE   = 0, /**< The driver point's own price. */
    PF_NATIVE_CANDIDATE_PRICE_TRIGGER_LEVEL = 1, /**< A resting level the path crossed. */
    PF_NATIVE_CANDIDATE_PRICE_CURRENT_QUOTE = 2  /**< A current execution's quote. */
} pf_native_candidate_price_t;

/** Which kind of driver point a candidate matched at —
 *  `native_order::DriverEligibilityClass`,
 *  #pf_native_terms_view_v1::driver_class. */
typedef enum pf_native_driver_class_e {
    PF_NATIVE_DRIVER_CLASS_OBSERVED_PRINT                    = 0,
    PF_NATIVE_DRIVER_CLASS_CARRIED_OPEN                      = 1,
    PF_NATIVE_DRIVER_CLASS_TICK_AFTER_CALCULATION            = 2,
    PF_NATIVE_DRIVER_CLASS_CONFIRMED_OPEN                    = 3,
    PF_NATIVE_DRIVER_CLASS_CONFIRMED_EXCURSION               = 4,
    PF_NATIVE_DRIVER_CLASS_CONFIRMED_AFTER_CALCULATION_CLOSE = 5,
    PF_NATIVE_DRIVER_CLASS_CURRENT_EXECUTION                 = 6
} pf_native_driver_class_t;

/** The settlement shape an execution is about to take — the alternative of
 *  `native_order::ExecutionPlan`, #pf_native_precommit_view_v1::plan. */
typedef enum pf_native_plan_e {
    PF_NATIVE_PLAN_FLATTEN    = 0, /**< Close the whole book; `plan_units` 0. */
    PF_NATIVE_PLAN_REDUCE     = 1, /**< Close `plan_units` units. */
    PF_NATIVE_PLAN_TRANSACT   = 2, /**< Trade `plan_units` signed units. */
    PF_NATIVE_PLAN_REVERSE_TO = 3  /**< Reach `plan_units` signed exposure. */
} pf_native_plan_t;

/** Admission before settlement. */
typedef enum pf_native_precommit_verdict_e {
    PF_NATIVE_PRECOMMIT_ADMIT                  = 0, /**< Use the kernel's margin check. */
    PF_NATIVE_PRECOMMIT_REFUSE                 = 1, /**< Reject without a fill. */
    PF_NATIVE_PRECOMMIT_ADMIT_WITH_HOST_MARGIN = 2  /**< The host checked opening margin. */
} pf_native_precommit_verdict_t;

/** Which trigger of an anchored leg the owner's fill supplies —
 *  `NativeAnchoredTrigger`, #pf_native_anchored_level_view_v1::trigger. */
typedef enum pf_native_anchored_trigger_e {
    PF_NATIVE_ANCHORED_TRIGGER_LIMIT     = 0,
    PF_NATIVE_ANCHORED_TRIGGER_STOP      = 1,
    PF_NATIVE_ANCHORED_TRIGGER_TRAIL_ARM = 2
} pf_native_anchored_trigger_t;

/** @} */ /* end of pf_native_c_enums */

/** @defgroup pf_native_c_types Transport types
 *  @{ */

/** Where the kernel is, presented to every callback.
 *
 *  A read-only snapshot of `NativeDecisionContext` plus the current quote:
 *  `price` is `current_execution_point()`'s price (the bar's own close at its
 *  close calculation) and NaN only where that answers nullopt.
 *
 *  It has TWO published layouts. A callback table sent at
 *  #PF_NATIVE_CALLBACKS_V1_POLICY_SIZE or the current `sizeof` receives the
 *  whole struct and its session tail. A table sent at an earlier published
 *  length receives `struct_size` = #PF_NATIVE_DECISION_V1_BASE_SIZE — the
 *  sizeof that earlier caller's header compiled — and nothing past it is
 *  filled. A caller reads a field only below the presented `struct_size`.
 *
 *  The four session-day bytes after `quote_kind` (the kernel session-day integration) sit in what
 *  was the base layout's tail padding: its size and every offset before them
 *  are the ones a caller compiled against the first layout reads, so that
 *  caller keeps working unchanged, and a table of either length is handed
 *  them. `session_facts` is 1 when the runtime wrote the three after it, and
 *  0 from a runtime that predates them. Each is 0 or 1, and every callback of
 *  one script bar carries the same values:
 *   - `in_session`: the script bar's label is in session on the run's own
 *     calendar (`session` / `timezone`);
 *   - `opens_session_day`: in session, and the bar before it is not, or is
 *     on another session day;
 *   - `closes_session_day`: in session, and the bar after it is not, or is on
 *     another session day.
 *  The session day is the run calendar's: it rolls at the first window's
 *  start, so an overnight session is one day across local midnight, and the
 *  night before a weekend ends one. The bar before / after is the one held --
 *  the batch input or stream warmup, live the last bar that came -- and
 *  otherwise the calendar's slot one script width away; a run's first bar opens
 *  its day and a batch's final bar closes it. A D/W/M bar holds whole days: all
 *  three are 1. The C++ context's fourth fact, `closes_session_day_open_ended`,
 *  has no byte here: it differs only on a batch's final bar, for a host that
 *  recomputes a batch whose last input is still forming, and a C host's live
 *  edge is a stream, whose `closes_session_day` already reads the calendar.
 *
 *  The session tail is the script interval under delivery and the session
 *  day of its open (on a 1D script, of its first in-session instant when
 *  that is later) and of the NEXT input's open, on the run's own calendar
 *  (its `session` and `timezone`): the calendar facts under the session-day
 *  bytes above, for a host that applies a rule of its own. On the calendar
 *  alone, a script bar is the last of its trading date when
 *  `next_input_session_day_ordinal` differs from `session_day_ordinal`, and
 *  the first when the bar before it was the last. */
typedef struct pf_native_decision_v1 {
    uint32_t struct_size;        /**< sizeof(pf_native_decision_v1). */
    uint32_t version;            /**< PF_NATIVE_API_VERSION. */
    uint64_t ordinal;            /**< Matching-point ordinal. */
    int32_t  interval_index;     /**< Script interval index. */
    int32_t  sub_index;          /**< Sub-bar index inside the script bar. */
    int32_t  sub_count;          /**< Sub-bars in this script bar (1 when unmagnified). */
    int32_t  is_terminal_sub_bar; /**< 1 on the script bar's last sub-bar. */
    int64_t  effective_time_ms;  /**< The point's effective decision time. */
    int64_t  script_bar_open_ms; /**< Open of the script bar under delivery. */
    int64_t  sub_bar_open_ms;    /**< Open of the sub-bar under delivery. */
    int64_t  decision_floor_ms;  /**< Lower bound a new request may be matched at. */
    double   price;              /**< Current quote, NaN outside an execution point. */
    uint8_t  provenance;         /**< #pf_native_price_provenance_t. */
    uint8_t  path_phase;         /**< #pf_native_path_phase_t. */
    uint8_t  completion;         /**< #pf_native_completion_kind_t. */
    uint8_t  quote_kind;         /**< #pf_native_quote_kind_t; 0 when price is NaN. */
    uint8_t  session_facts;      /**< 1 when the three bytes below are written. */
    uint8_t  in_session;         /**< The script bar is in session. */
    uint8_t  opens_session_day;  /**< It opens its session day. */
    uint8_t  closes_session_day; /**< It closes its session day. */

    /* ── The additive session tail (the C policy-hook integration). Presented to a callback
     * table with the policy-hook tail or its successor; see above. ── */
    int64_t  script_interval_open_ms;             /**< Where the script interval begins, by the hours. */
    int64_t  script_interval_eligible_open_ms;    /**< Its first in-session instant. */
    int64_t  script_interval_last_traded_close_ms; /**< Its exclusive end of trading. */
    int64_t  script_interval_next_period_open_ms; /**< Where the next interval begins,
                                                   *   also one without trading. */
    int64_t  script_interval_next_input_open_ms;  /**< The next actual eligible input
                                                   *   open at or after that close:
                                                   *   closed time skipped. */
    int64_t  session_day_ordinal;                 /**< The session day of
                                                   *   `script_interval_open_ms` -- on a
                                                   *   1D script, of
                                                   *   `script_interval_eligible_open_ms`
                                                   *   when that is later (a D bar a
                                                   *   daily stamp dates before its
                                                   *   session opens): days since
                                                   *   1970-01-01 of its trading date. */
    int64_t  next_input_session_day_ordinal;      /**< The session day of
                                                   *   `script_interval_next_input_open_ms`. */
    uint8_t  has_script_interval;                 /**< 1 when the point has a script
                                                   *   interval; the seven fields above
                                                   *   are 0 otherwise. */
    uint8_t  has_session_day;                     /**< 1 when the calendar keyed
                                                   *   `session_day_ordinal`. */
    uint8_t  has_next_input_session_day;          /**< 1 when it keyed
                                                   *   `next_input_session_day_ordinal`. */
    uint8_t  reserved0[5];                        /**< Always 0. */
} pf_native_decision_v1;

/** Byte length of #pf_native_decision_v1 as it was first published,
 *  before the session tail was appended — the `struct_size` a callback table
 *  shorter than #PF_NATIVE_CALLBACKS_V1_POLICY_SIZE is presented. It is the
 *  offset of the first appended field, which is that layout's sizeof on every
 *  target (it ended in
 *  padding the tail's first 8-byte field begins after). */
#define PF_NATIVE_DECISION_V1_BASE_SIZE \
    ((uint32_t)offsetof(pf_native_decision_v1, script_interval_open_ms))

/** The calendar interval of the bucket delivered to
 *  #pf_native_callbacks_v1::on_timeframe_bar. The query that fills this POD is
 *  valid only while that callback is running; outside it the runtime answers
 *  #PF_NATIVE_E_STATE. A zero interval is a valid kernel answer when the
 *  bucket had no calendar lookup. */
typedef struct pf_native_timeframe_interval_v1 {
    uint32_t struct_size; /**< sizeof(pf_native_timeframe_interval_v1). */
    uint32_t version;     /**< PF_NATIVE_API_VERSION. */
    int64_t  open_ms;
    int64_t  eligible_open_ms;
    int64_t  last_traded_close_ms;
    int64_t  next_period_open_ms;
    int64_t  next_input_open_ms;
} pf_native_timeframe_interval_v1;

/** One applied execution, presented to `on_applied`. */
typedef struct pf_native_applied_v1 {
    uint32_t struct_size;   /**< sizeof(pf_native_applied_v1). */
    uint32_t version;       /**< PF_NATIVE_API_VERSION. */
    uint64_t ordinal;       /**< Event ordinal. */
    uint64_t incarnation;   /**< The request that executed. */
    uint64_t opened_lot_incarnation; /**< The lot this fill opened, 0 when none. */
    double   raw_price;     /**< The path price the match was found at. */
    double   resolved_price; /**< The booked price after terms and slippage. The account's
                                  own orders ask the host's terms like any other: a margin
                                  call, and the close at the breach of a limit. */
    double   closed_units;  /**< Units closed by this fill. */
    double   opened_units;  /**< Units opened by this fill; signed: negative when the fill opens a short. */
    double   filled_working; /**< Working units this fill consumed. */
    double   ticket;        /**< `current_ticket` at the fill. */
    int64_t  cycle_before;  /**< Position cycle before the fill. */
    int64_t  cycle_after;   /**< Position cycle after the fill. */
    uint8_t  terminal;      /**< 1 when the request is finished. */
    uint8_t  terminal_reason;     /**< #pf_native_terminal_reason_t, valid when
                                   *   `has_terminal_reason`. */
    uint8_t  has_terminal_reason; /**< 1 when `terminal_reason` is meaningful. */
    uint8_t  reserved0;
} pf_native_applied_v1;

/** One recorded event, read back by #strategy_native_events_v1.
 *
 *  `kind` tags the union: every field below is documented per kind and is
 *  zero where that kind has no such fact. `reason` is read by the kind's own
 *  enumeration, and is 0 for a kind that names none.
 *   - ACCEPTED / ARMED: `incarnation`.
 *   - REJECTED: `reason` is a #pf_native_reject_reason_t.
 *   - REPLACE_REJECTED: `incarnation` is the target, `reason` a
 *     #pf_native_reject_reason_t.
 *   - REPLACED: `incarnation` is the predecessor, `successor` the new handle.
 *   - CANCELLED: `reason` is a #pf_native_cancel_reason_t.
 *   - NOT_WORKING / INVALID_HANDLE: `incarnation` is the target.
 *   - NO_EFFECT: `incarnation`, cursor fields.
 *   - MATCH_REJECTED: `reason` is a #pf_native_match_reject_t, cursor fields.
 *   - APPLIED: every price/unit/cycle field, `terminal`, cursor fields; when
 *     `terminal` is 1, `reason` is the #pf_native_terminal_reason_t that
 *     finished the request. A fill's event names the leg on which it was
 *     booked. A reply to the open, the high or the low trades first at the
 *     start of the next leg and names that leg. After the second extreme that
 *     is #PF_NATIVE_PATH_PHASE_CLOSE, with the bar's closing time.
 *   - CLOSE_BOUND: `reason` is the #pf_native_side_t of the book the close
 *     bound to, `cycle_after` its cycle, cursor fields.
 *   - RESERVATION_REDUCED / DEFERRED_GROUP: `incarnation` is the recipient,
 *     `reason` its #pf_native_group_effect_t, `closed_units` the deduction
 *     (applied, or deferred); 0 when it was absorbed -- too small to move the
 *     recipient's remaining units, or its pending total, in binary64, which
 *     stay as they were (the absorbed-deduction rule). Only standing orders
 *     receive adjustments; a child waiting for its parent receives none.
 *   - QUANTITY_BOUND: `incarnation`, `opened_units` = all units the parent
 *     opened, with no deduction for earlier group fills.
 *   - TERMS_RESOLVED: `raw_price`, `resolved_price` (= `price`), cursor fields.
 *   - MARGIN_CALL: `incarnation`, cursor fields, `price` and `resolved_price`
 *     = fill price, `closed_units` = liquidated units, `reason` = the
 *     #pf_native_side_t of the position it cut, `opened_units` = the signed
 *     position after it, `raw_price` = the price at which the money ends then,
 *     0 when there is none. The call's equity, requirement and the position
 *     before it are #strategy_native_margin_call_v1's.
 *   - ACTIVATED: `reason` is a #pf_native_activation_t, `price` the reached
 *     price.
 *   - DRIVER_POINT: cursor fields and `raw_price`.
 *   - ACCOUNT: `price` = marked equity, `raw_price` = realized balance,
 *     `opened_units` = signed position units.
 *   - RISK: `reason` is a #pf_native_risk_limit_t, `price` = the observed
 *     value that reached the limit, `raw_price` = the limit it was measured
 *     against (account currency for the two loss limits — a percent limit is
 *     already resolved against its basis equity — days or fills for the two
 *     counts), `cycle_before` = the risk day the breach happened on, on the
 *     spec's own day basis, `successor` = the cursor's matching-point
 *     ordinal, cursor fields set. The event names no request: it is an
 *     account fact, so `incarnation` stays 0. */
typedef struct pf_native_event_v1 {
    uint32_t struct_size;       /**< sizeof(pf_native_event_v1). */
    uint32_t version;           /**< PF_NATIVE_API_VERSION. */
    uint32_t kind;              /**< #pf_native_event_kind_t. */
    uint32_t reason;            /**< Per-kind reason enumerator, 0 when none. */
    uint64_t ordinal;           /**< Event ordinal, non-decreasing: a fill and its account row share one. */
    uint64_t incarnation;       /**< Subject request, 0 when the kind has none. */
    uint64_t successor;         /**< REPLACED: the new handle. RISK: the cursor's
                                 *   matching-point ordinal. 0 otherwise. */
    double   raw_price;
    double   resolved_price;
    double   price;
    double   closed_units;
    double   opened_units;
    int64_t  cycle_before;
    int64_t  cycle_after;
    int64_t  effective_time_ms; /**< Cursor effective time, 0 when the kind has no cursor. */
    int32_t  interval_index;    /**< Cursor interval index. */
    uint8_t  provenance;        /**< Cursor #pf_native_price_provenance_t. */
    uint8_t  path_phase;        /**< Cursor #pf_native_path_phase_t. */
    uint8_t  terminal;          /**< APPLIED only. */
    uint8_t  reserved0[3];
} pf_native_event_v1;

/** One live request, copied out by #strategy_native_working_get_v1.
 *
 *  `label` and `comment` borrow the snapshot taken by the most recent
 *  #strategy_native_working_len_v1 call on this handle. They stay valid until
 *  the next call to that function, or until the host is freed; copy them if
 *  the host keeps them longer.
 *
 *  This readout has THREE published layouts and the runtime fills any: the
 *  base layout as first published (#PF_NATIVE_WORKING_V1_BASE_SIZE),
 *  that plus `trail_has_arm_price` (#PF_NATIVE_WORKING_V1_ARM_SIZE), and the
 *  current one, which appends the anchor and the owner relation. A caller
 *  compiled against an earlier layout keeps working unchanged: its row is
 *  written up to its own length and never past it. Any other `struct_size`
 *  is PF_NATIVE_E_STRUCT.
 *
 *  The relation tail is the request's own anchor and owner as the kernel
 *  holds them now: an anchored leg reads FROM_OWNER_FILL, its rounding and
 *  its offset (a tick-spelled one already resolved to price units at
 *  acceptance) until its owner fills. After the fill it reads ABSOLUTE.
 *  `p1` for a limit or stop and `p2` for a trail start show the stored price:
 *  fill + offset after the anchor's rounding, or the host's answer as supplied.
 *  The owner relation names the owner handle, how many
 *  there are and the bound cycle, and a WAIT_FOR_APPLIED child's visibility,
 *  first-match rule and scope.
 *
 *  `trail_has_arm_price` is the request's own flag read back, so a TRAIL with
 *  no arm price and one armed at 0.0 are two different rows even though both
 *  read `p2` = 0. An anchored trail (#PF_NATIVE_ANCHOR_FROM_OWNER_FILL) reads
 *  back the spelling it was submitted with until its owner fills; the arm
 *  then installs the level, and from there it reads 1 with that level in
 *  `p2`. A tick-spelled offset needs no such flag: acceptance resolves it
 *  into `p1` as a price distance. */
typedef struct pf_native_working_v1 {
    uint32_t struct_size;     /**< sizeof(pf_native_working_v1). */
    uint32_t version;         /**< PF_NATIVE_API_VERSION. */
    uint64_t incarnation;     /**< The request's handle. */
    uint32_t intent;          /**< #pf_native_intent_t as accepted. */
    uint32_t trigger;         /**< #pf_native_trigger_t as accepted. */
    uint32_t owner;           /**< #pf_native_owner_t as accepted. */
    uint32_t capacity;        /**< #pf_native_capacity_t as accepted. */
    uint32_t group_kind;      /**< #pf_native_group_t as accepted. */
    uint32_t group_effect;    /**< #pf_native_group_effect_t, 0 when no group. */
    uint32_t remaining_kind;  /**< #pf_native_remaining_t. */
    uint32_t trigger_state;   /**< #pf_native_trigger_state_t. */
    uint32_t origin;          /**< #pf_native_origin_t. */
    uint32_t reserved0;
    double   intent_value;    /**< The intent's own scalar, 0 when it has none. */
    double   p1;              /**< Stored limit / stop price or trail offset. */
    double   p2;              /**< Stored stop-limit limit or trail arm price
                               *   when `trail_has_arm_price`. */
    double   remaining_units; /**< Valid when `remaining_kind` is UNITS. */
    uint64_t group_id;
    int64_t  group_cohort;
    uint64_t acceptance_ordinal;      /**< Birth: the accepting event. */
    int64_t  decision_time_lower_bound; /**< Birth: earliest matchable time. */
    const char* label;        /**< Borrowed; see the struct note. */
    const char* comment;      /**< Borrowed; see the struct note. */

    /* ── The additive arm-presence tail. Written only when `struct_size` is
     * the current sizeof; a caller sending the base layout is filled up to
     * `comment` above and never past it. ── */
    uint32_t trail_has_arm_price; /**< TRAIL: 1 when `p2` is the arm price, 0 when
                                   *   the trail carries none. 0 for every other
                                   *   trigger. */
    uint32_t reserved1;           /**< Always 0. */

    /* ── The additive relation tail (the C policy-hook integration). Written only when
     * `struct_size` is the current sizeof; see the struct note. ── */
    uint32_t anchor;              /**< #pf_native_anchor_t as the request stands. */
    uint32_t anchor_rounding;     /**< #pf_native_anchor_rounding_t, FROM_OWNER_FILL only. */
    double   anchor_offset;       /**< FROM_OWNER_FILL: the signed offset, price units. */
    uint64_t owner_handle;        /**< WAIT_FOR_APPLIED: the parent; BIND_OPENING: the
                                   *   opening; BIND_OPENINGS: the first of them as
                                   *   the kernel ordered the list; BIND_COHORT: the
                                   *   cohort; 0 for INDEPENDENT. */
    int64_t  owner_cycle;         /**< BIND_OPENING / BIND_OPENINGS: the bound cycle. */
    uint32_t owner_n;             /**< How many owner handles the relation names. */
    uint32_t visibility;          /**< #pf_native_arm_visibility_t, WAIT_FOR_APPLIED only. */
    uint32_t arm_first_match;     /**< #pf_native_arm_first_match_t, WAIT_FOR_APPLIED only. */
    uint32_t arm_scope;           /**< #pf_native_arm_scope_t, WAIT_FOR_APPLIED only. */
} pf_native_working_v1;

/** Byte length of #pf_native_working_v1 as it was first published,
 *  before the arm-presence tail was appended. It is the offset of the first
 *  appended field, so it stays correct on every target this header builds
 *  for — it is not a literal. #strategy_native_working_get_v1 accepts this
 *  length as well as the current `sizeof`, and writes no byte past the
 *  length it was handed, which is what makes a readout's tail additive
 *  rather than a layout break. */
#define PF_NATIVE_WORKING_V1_BASE_SIZE \
    ((uint32_t)offsetof(pf_native_working_v1, trail_has_arm_price))

/** Byte length of #pf_native_working_v1 with the arm-presence tail but
 *  without the relation tail — the second of its three published layouts,
 *  and the `sizeof` every caller compiled before that tail existed sends.
 *  The offset of the first relation field, for the same reason
 *  #PF_NATIVE_WORKING_V1_BASE_SIZE is an offset. */
#define PF_NATIVE_WORKING_V1_ARM_SIZE \
    ((uint32_t)offsetof(pf_native_working_v1, anchor))

/** One open physical lot, copied out by #strategy_native_open_lot_get_v1 —
 *  the C spelling of `NativeOpenLot`: the book that
 *  #strategy_native_position_v1 aggregates, lot by lot, marked at the price
 *  #strategy_native_open_lot_count_v1 was given. Every field is what the
 *  kernel already holds for the lot; reading it moves nothing.
 *
 *  `unrealized_pnl` is the lot's own term of the marked equity: the move from
 *  `entry_price` to `mark`, in account currency, less `entry_commission`.
 *  The two excursions are the largest moves for and against the lot the
 *  kernel has sampled along the delivered path, in account currency, gross
 *  of fees, with `mark` folded in. A NaN `mark` keeps every booking fact,
 *  leaves `unrealized_pnl` NaN and folds nothing into the excursions.
 *
 *  `entry_label` and `entry_comment` borrow the snapshot taken by the most
 *  recent #strategy_native_open_lot_count_v1 call on this handle. They stay
 *  valid until the next call to that function, or until the host is freed;
 *  copy them if the host keeps them longer. */
typedef struct pf_native_open_lot_v1 {
    uint32_t struct_size;        /**< sizeof(pf_native_open_lot_v1). */
    uint32_t version;            /**< PF_NATIVE_API_VERSION. */
    uint64_t ordinal;            /**< Position in the book, oldest first. */
    uint64_t entry_incarnation;  /**< The request whose fill opened the lot; never
                                  *   reused; 0 only for a legacy synthetic lot. */
    int64_t  cycle;              /**< The position cycle the lot belongs to — the
                                  *   `owner_cycle` a BIND_OPENING(S) request names. */
    uint32_t side;               /**< #pf_native_side_t. */
    int32_t  entry_bar_index;    /**< Script-bar index of the opening fill. */
    int64_t  entry_time_ms;      /**< Effective time of the opening fill. */
    double   entry_price;        /**< Booked entry price. */
    double   signed_units;       /**< Remaining units: > 0 long, < 0 short. */
    double   entry_commission;   /**< Entry fee still on the lot, account currency;
                                  *   a partial realization takes its share with it. */
    double   mark;               /**< The price the three fields below were marked at. */
    double   unrealized_pnl;     /**< Fee-net move to `mark`, account currency; NaN for a NaN mark. */
    double   favorable_excursion; /**< Largest move for the lot so far, account currency, >= 0. */
    double   adverse_excursion;  /**< Largest move against the lot so far, account currency, >= 0. */
    const char* entry_label;     /**< Borrowed; see the struct note. */
    const char* entry_comment;   /**< Borrowed; see the struct note. */
} pf_native_open_lot_v1;

/** The run's lifecycle and its typed failure. */
typedef struct pf_native_state_v1 {
    uint32_t struct_size;      /**< sizeof(pf_native_state_v1). */
    uint32_t version;          /**< PF_NATIVE_API_VERSION. */
    uint32_t lifecycle;        /**< #pf_native_lifecycle_t. */
    uint32_t failure_code;     /**< #pf_native_failure_code_t;
                                *   PF_NATIVE_FAILURE_CALLBACK_EXCEPTION for a callback
                                *   that returned non-zero. */
    uint32_t failure_operation; /**< #pf_native_failure_operation_t. */
    uint32_t failure_discriminator; /**< The kernel's own word beside the code, as C++
                                     *   `NativeFailure::discriminator` holds it: the
                                     *   request core's `native_order::CoreFailure` for a
                                     *   refused preparation (CONTRACT or
                                     *   SETTLEMENT_FAILURE; 7 is
                                     *   `UnrepresentableReservation`), its `InstallError`
                                     *   for a refused install (CONTRACT), the settlement's
                                     *   `execution::Status` for a failed inspection or
                                     *   commit (SETTLEMENT_FAILURE), a staged FX curve's
                                     *   `NativeFxCurveError` (INVALID_SPECIFICATION); 0
                                     *   when the failure carries none, as every completed
                                     *   run does. */
    uint64_t failure_ordinal;  /**< The point the failure was latched at, 0 when absent. */
    uint64_t consumed_high_water;
    int64_t  decision_floor_ms;
    uint32_t phase;            /**< #pf_native_run_phase_t while Running. */
    uint32_t completion;       /**< #pf_native_completion_t once Completed. */
} pf_native_state_v1;

/** The trail projection of #strategy_native_trail_state_v1 — the C spelling of
 *  `NativeTrailState`. Before the arm is reached, and there until its own turn, `activated`
 *  is 0 and every other field is 0; once armed, `best_price` is the best price since its
 *  start, the one at which the program stands included (on its tick only with
 *  QUANTIZE_FILLS_AND_TRIGGERS), `current_level` the working stop, `activation_ordinal` its TrailArm event. */
typedef struct pf_native_trail_state_v1 {
    uint32_t struct_size;        /**< sizeof(pf_native_trail_state_v1). */
    uint32_t version;            /**< PF_NATIVE_API_VERSION. */
    uint32_t activated;          /**< 0/1: the arm price has been reached. */
    uint32_t reserved0;
    double   best_price;         /**< Running best; 0 before the arm. */
    double   current_level;      /**< The stop the best is riding; 0 before the arm, NaN while it waits for a parent that opens nothing. */
    uint64_t activation_ordinal; /**< The TrailArm event; 0 before the arm. */
} pf_native_trail_state_v1;

/** Match facts borrowed by #pf_native_callbacks_v1::on_close_units.
 *  `scope_exposure_units` is the eligible quantity in the roster or book;
 *  `position_units` is the signed position across the whole book. */
typedef struct pf_native_close_view_v1 {
    uint32_t struct_size;
    uint32_t version;
    uint64_t incarnation;
    double   scope_exposure_units;
    double   default_resolved_price;
    double   position_units;
    uint64_t cursor_ordinal;
    int64_t  cursor_effective_time_ms;
    uint32_t is_buy;
    uint32_t reserved0;
} pf_native_close_view_v1;

/** One closing lot's booking facts — `ClosedLotExcursionFacts` (RULING A48).
 *  Handed to #pf_native_callbacks_v1::on_lot_excursion, whose two outputs are
 *  the favorable and adverse magnitudes the closing row then carries. Facts
 *  in, magnitudes out: nothing about the host's price model crosses the
 *  boundary in either direction. The two entry-bar masks are what
 *  #strategy_native_declare_opened_lot_entry_bar_mask_v1 derived for the lot,
 *  and 0 for a lot nobody declared. The additive tail's entry_commission is
 *  the entry-fee share already carried by this closing slice. */
typedef struct pf_native_lot_excursion_v1 {
    uint32_t struct_size;      /**< sizeof(pf_native_lot_excursion_v1). */
    uint32_t version;          /**< PF_NATIVE_API_VERSION. */
    uint64_t entry_incarnation; /**< The lot's opening request. */
    int64_t  entry_time_ms;
    double   entry_price;
    double   lot_qty;          /**< The whole lot. */
    double   closed_qty;       /**< What this fill closes of it. */
    double   fill_price;
    double   carried_favorable; /**< What the lot carried in, for a partial close. */
    double   carried_adverse;
    int32_t  entry_bar_index;
    int32_t  exit_bar_index;
    uint8_t  is_long;
    uint8_t  entry_bar_high_masked; /**< The entry bar's high is not this trade's. */
    uint8_t  entry_bar_low_masked;  /**< The entry bar's low is not this trade's. */
    uint8_t  reserved0;
    double   entry_commission; /**< This closing slice's share of the entry fee,
                                *   in account currency. Present in the additive
                                *   tail of the current layout. */
} pf_native_lot_excursion_v1;

/** Byte length of the first published #pf_native_lot_excursion_v1 layout,
 *  before #pf_native_lot_excursion_v1::entry_commission was appended. A
 *  callback table from that layout receives this length in @c struct_size. */
#define PF_NATIVE_LOT_EXCURSION_V1_BASE_SIZE \
    ((uint32_t)offsetof(pf_native_lot_excursion_v1, entry_commission))

/** The facts of one matching candidate, handed to
 *  #pf_native_callbacks_v1::on_execution_terms — the price half of
 *  `NativeExecutionTermsFacts`. Every field is what the kernel measured at
 *  this candidate; `default_resolved_price` is the price it would settle at
 *  (slippage and the grid applied), i.e. what the host answers DEFAULT to. */
typedef struct pf_native_terms_view_v1 {
    uint32_t struct_size;             /**< sizeof(pf_native_terms_view_v1). */
    uint32_t version;                 /**< PF_NATIVE_API_VERSION. */
    uint64_t incarnation;             /**< The request being resolved. */
    uint32_t intent;                  /**< #pf_native_intent_t of that request. */
    uint32_t trigger;                 /**< #pf_native_trigger_t of that request. */
    uint32_t trigger_state;           /**< #pf_native_trigger_state_t. */
    uint32_t remaining_kind;          /**< #pf_native_remaining_t. */
    double   remaining_units;         /**< Valid when `remaining_kind` is UNITS. */
    uint32_t driver_class;            /**< #pf_native_driver_class_t. */
    uint32_t price_kind;              /**< #pf_native_candidate_price_t. */
    uint32_t quote_kind;              /**< #pf_native_quote_kind_t. */
    uint32_t price_rule;              /**< #pf_native_price_rule_t. */
    uint32_t is_buy;                  /**< 0/1: the side this candidate trades on. */
    uint32_t shared_cursor_collision; /**< 0/1: a rounded quote shared with another level. */
    double   raw_price;               /**< The path price the match was found at. */
    double   trigger_level;           /**< The level crossed, when `has_trigger_level`. */
    uint32_t has_trigger_level;       /**< 0/1. */
    uint32_t reserved0;               /**< Always 0. */
    double   default_resolved_price;  /**< The kernel's own settlement price. */
    double   scope_exposure_units;    /**< What the bound scope holds here. */
    double   position_units;          /**< The whole physical book, signed. */
    double   position_average_price;
    uint64_t position_lot_count;
    double   opposite_book_units;
    double   pending_group_deduction;
    int64_t  fx_effective_time_ms;    /**< The moment whose account rate counts, Unix ms:
                                       *   the cursor's, or its chart bar's opening
                                       *   under `account_fx_at_bar_open`. */
    double   active_fx;               /**< The account rate in force there. */
    uint64_t cursor_ordinal;
    int64_t  cursor_effective_time_ms;
    double   cursor_t;
    int32_t  cursor_interval_index;
    uint8_t  cursor_provenance;       /**< #pf_native_price_provenance_t. */
    uint8_t  cursor_path_phase;       /**< #pf_native_path_phase_t. */
    uint8_t  reserved1[2];            /**< Always 0. */
} pf_native_terms_view_v1;

/** The price half of the terms #pf_native_callbacks_v1::on_execution_terms
 *  answers — settlement price, opening shape and grid policy.
 *  The runtime fills it with the kernel's default (`default_resolved_price`,
 *  TRANSACT, SNAP) before the call. */
typedef struct pf_native_terms_v1 {
    uint32_t struct_size;    /**< sizeof(pf_native_terms_v1). */
    uint32_t version;        /**< PF_NATIVE_API_VERSION. */
    double   resolved_price; /**< The price to settle at. */
    uint32_t shape;          /**< #pf_native_opening_shape_t. */
    uint32_t grid_policy;    /**< #pf_native_grid_policy_t. */
} pf_native_terms_v1;

/** The proposed fill and the projected account before settlement. Opening units
 *  are signed and exclude units that close the other side. The view and its
 *  `closed_row_pnl` array are borrowed only during `on_precommit`. */
typedef struct pf_native_precommit_view_v1 {
    uint32_t struct_size;
    uint32_t version;
    uint64_t incarnation;
    uint32_t intent;
    uint32_t plan;
    double   plan_units;
    double   raw_price;
    double   resolved_price;
    double   inspected_closed_units;
    double   inspected_opened_units;
    double   inspected_current_ticket;
    uint32_t current;
    uint32_t would_open;
    uint32_t incoming_short;
    uint32_t reserved0; /**< Always 0. */
    double   resulting_abs_units;
    uint64_t resulting_lot_count;
    double   resulting_abs_notional;
    double   realized_balance;
    double   remaining_entry_cost;
    double   marked_equity;
    int64_t  cycle_after;
    double   signed_units_after;
    const double* closed_row_pnl;
    uint64_t closed_row_count;
    uint64_t cursor_ordinal;
    int64_t  cursor_effective_time_ms;
    double   cursor_t;
    int32_t  cursor_interval_index;
    uint8_t  cursor_provenance;
    uint8_t  cursor_path_phase;
    uint8_t  reserved1[2];
} pf_native_precommit_view_v1;

/** One anchored leg's materialization, handed to
 *  #pf_native_callbacks_v1::on_anchored_level exactly once, before its armed
 *  event — `NativeAnchoredLevelView`. `kernel_level` is what answering DEFAULT
 *  stores: fill + offset, rounded as the anchor says, so the plain sum for RAW.
 *  Matching works with the stored level as with a price in the request. */
typedef struct pf_native_anchored_level_view_v1 {
    uint32_t struct_size;             /**< sizeof(pf_native_anchored_level_view_v1). */
    uint32_t version;                 /**< PF_NATIVE_API_VERSION. */
    uint64_t owner;                   /**< The request whose fill arms the leg. */
    uint64_t owner_applied_ordinal;   /**< That fill's applied execution. */
    uint64_t owner_lot_incarnation;   /**< The lot it opened. */
    double   owner_fill_price;        /**< Its resolved price. */
    uint64_t leg;                     /**< The anchored request. */
    uint32_t leg_side;                /**< #pf_native_side_t the leg trades on. */
    uint32_t trigger;                 /**< #pf_native_anchored_trigger_t. */
    double   offset;                  /**< The anchor's offset, price units. */
    double   price_tick;              /**< The run's tick, 0 when none. */
    double   kernel_level;            /**< Level stored if the host answers DEFAULT. */
    uint64_t owner_cursor_ordinal;
    int64_t  owner_cursor_effective_time_ms;
    double   owner_cursor_t;
    int32_t  owner_cursor_interval_index;
    uint8_t  owner_cursor_provenance; /**< #pf_native_price_provenance_t. */
    uint8_t  owner_cursor_path_phase; /**< #pf_native_path_phase_t. */
    uint8_t  reserved0[2];            /**< Always 0. */
} pf_native_anchored_level_view_v1;

/** The run's generic risk ledger — the C spelling of `NativeRiskState`.
 *
 *  Every field is its zero for a run that declares no risk block, exactly as
 *  the C++ value is. `blocked` is whether openings are refused right now and
 *  `reason` names the limit that did it (valid only when `has_reason`);
 *  `day_ordinal` is the risk day the ledger is on, on the spec's own day
 *  basis, and is meaningful only when `has_day`. Observation only: reading it
 *  moves nothing. */
typedef struct pf_native_risk_state_v1 {
    uint32_t struct_size;   /**< sizeof(pf_native_risk_state_v1). */
    uint32_t version;       /**< PF_NATIVE_API_VERSION. */
    uint32_t blocked;       /**< 0/1: openings are refused right now. */
    uint32_t has_reason;    /**< 0/1: `reason` is meaningful. */
    uint32_t reason;        /**< #pf_native_risk_limit_t that blocked. */
    uint32_t has_day;       /**< 0/1: the ledger has reached a day. */
    uint32_t consecutive_loss_days; /**< Days that closed with a realized loss. */
    uint32_t reserved0;
    int64_t  day_ordinal;   /**< The risk day, on the spec's day basis. */
    uint64_t fills_today;   /**< Applied fills counted in that day. */
    double   peak_equity;      /**< Running peak of the marked equity. */
    double   day_open_equity;  /**< Equity the current day opened at. */
} pf_native_risk_state_v1;

/** One liquidation of the account's own that filled, whole — the C spelling of
 *  `native_order::MarginCallEvent`, copied out by
 *  #strategy_native_margin_call_v1.
 *
 *  It carries the margin facts of that fill, so a host reconstructs the
 *  outcome without recomputing the account: `mark` is the booked resolved
 *  price, `equity` and `required` are the marked equity and the maintenance
 *  requirement of the SURVIVING book at that price, `liquidation_price` is
 *  the level re-solved for what is left, and `position_before` /
 *  `position_after` are the signed book on either side of the reduction.
 *  `applied_ordinal` names the #PF_NATIVE_EVENT_APPLIED row that booked it;
 *  the cursor is the point it filled at. The #PF_NATIVE_EVENT_MARGIN_CALL row
 *  of the same `ordinal` carries a subset of these facts.
 *
 *  The last three fields came later: a caller with the old size,
 *  #PF_NATIVE_MARGIN_CALL_V1_BASE_SIZE, gets the old fields. */
typedef struct pf_native_margin_call_v1 {
    uint32_t struct_size;       /**< sizeof(pf_native_margin_call_v1), or the old size. */
    uint32_t version;           /**< PF_NATIVE_API_VERSION. */
    uint64_t ordinal;           /**< The call's event ordinal. */
    uint64_t incarnation;       /**< The kernel's liquidation request. */
    uint64_t applied_ordinal;   /**< The applied execution that booked it. */
    uint32_t side;              /**< #pf_native_side_t of the liquidated position. */
    uint32_t reserved0;         /**< Always 0. */
    double   mark;              /**< The booked resolved price. */
    double   equity;            /**< Marked equity of the surviving book at `mark`. */
    double   required;          /**< Maintenance requirement of the surviving book at `mark`. */
    double   liquidation_price; /**< The level re-solved for what is left, 0 when there is none. */
    double   units;             /**< Units liquidated. */
    double   position_before;   /**< Signed book before the reduction. */
    double   position_after;    /**< Signed book after it. */
    uint64_t cursor_ordinal;
    int64_t  cursor_effective_time_ms;
    double   cursor_t;
    int32_t  cursor_interval_index;
    uint8_t  cursor_provenance; /**< #pf_native_price_provenance_t. */
    uint8_t  cursor_path_phase; /**< #pf_native_path_phase_t. */
    uint8_t  reserved1[2];      /**< Always 0. */
    uint64_t number;            /**< Which call of the run this is, counted from 0: the number in its
                                 *   name "Margin call <n>", also where the program sets a label. */
    int64_t  bar_time_ms;       /**< Opening time of the bar in which it traded. */
    uint64_t ticket;            /**< The order's key. */
} pf_native_margin_call_v1;

/** The size of #pf_native_margin_call_v1 up to `reserved1`, as a program built
 *  before `number` was added passes it. */
#define PF_NATIVE_MARGIN_CALL_V1_BASE_SIZE \
    ((uint32_t)offsetof(pf_native_margin_call_v1, number))

/** One order request. Translated field by field into `native_order::Request`;
 *  it is never cast. Zero-initialise it, set `struct_size` and `version`, then
 *  set only the fields the chosen `intent` and `trigger` document.
 *  Left at zero, SIZED sizes at the match and reserves no fee.
 *  Set `size_time = PF_NATIVE_SIZE_AT_ACCEPTANCE` to size at submit or replace,
 *  and `reserve_percent_fee = 1` to keep a percent fee back from the money.
 *
 *  This struct has SIX published layouts and the runtime accepts any of
 *  them: the base layout as first published
 *  (#PF_NATIVE_REQUEST_V1_BASE_SIZE), that layout plus the anchored-leg
 *  tail (#PF_NATIVE_REQUEST_V1_ANCHOR_SIZE), that plus the sizing detail
 *  `size_price`, `reduce_basis` (#PF_NATIVE_REQUEST_V1_SIZING_SIZE), that
 *  plus the trail seed (`trail_best_seed`, `trail_has_best_seed`;
 *  #PF_NATIVE_REQUEST_V1_SEED_SIZE), that plus the arm relation
 *  (`arm_first_match`, `arm_scope`; #PF_NATIVE_REQUEST_V1_ARM_SIZE), and the
 *  current one, which appends `batch`. A caller compiled against
 *  an earlier layout keeps working unchanged and simply gets the later tails'
 *  defaults (RAW, WORKING, RESOLVED, SCOPE_BASIS_AT_MATCH, no seed, AT_ARM_PRINT,
 *  OWNER_LOT, a batch of its own). Any other `struct_size` is
 *  PF_NATIVE_E_STRUCT. Every tail is append-only: nothing above it moved. */
typedef struct pf_native_request_v1 {
    uint32_t struct_size;     /**< sizeof(pf_native_request_v1). */
    uint32_t version;         /**< PF_NATIVE_API_VERSION. */

    /* Intent */
    uint32_t intent;              /**< #pf_native_intent_t. */
    uint32_t reduce_size;         /**< #pf_native_reduction_t, REDUCE only. */
    uint32_t reduce_claim;        /**< #pf_native_scope_claim_t, SCOPE_FRACTION only. */
    uint32_t side;                /**< #pf_native_side_t, SIZED only. */
    uint32_t size_basis;          /**< #pf_native_size_basis_t, SIZED only. */
    uint32_t size_time;           /**< #pf_native_size_time_t, SIZED only. 0 = at the match. */
    uint32_t grid_policy;         /**< #pf_native_grid_policy_t, SIZED only. */
    uint32_t reserve_percent_fee; /**< 0/1, SIZED only. 1 = keep a percent fee back from the money. */
    double   intent_value;        /**< The intent's own scalar; see #pf_native_intent_t. */

    /* Trigger */
    uint32_t trigger;             /**< #pf_native_trigger_t. */
    uint32_t anchor;              /**< #pf_native_anchor_t. */
    double   p1;                  /**< Limit/stop price (any finite number), or trail offset (not below 0). */
    double   p2;                  /**< Stop-limit limit, or trail arm price: any finite number. */
    double   anchor_offset;       /**< FROM_OWNER_FILL: signed offset. */
    uint8_t  fill_through;        /**< LIMIT only: remove the price cap and the required penetration. */
    uint8_t  trail_offset_in_ticks;  /**< TRAIL: p1 is a tick count, not a distance. */
    uint8_t  trail_has_arm_price;    /**< TRAIL: p2 is the arm price. */
    uint8_t  anchor_offset_in_ticks; /**< FROM_OWNER_FILL: the offset is a tick count. */

    /* Capacity */
    uint32_t capacity;            /**< #pf_native_capacity_t. */

    /* Owner */
    uint32_t owner;               /**< #pf_native_owner_t. */
    uint32_t owner_n;             /**< Length of `owner_incarnations`. */
    const uint64_t* owner_incarnations; /**< Borrowed for the call only. */
    int64_t  owner_cycle;         /**< BIND_OPENING / BIND_OPENINGS. */
    uint64_t cohort;              /**< BIND_COHORT. */

    /* Group */
    uint32_t group_kind;          /**< #pf_native_group_t. A market order is a member too. */
    uint32_t group_effect;        /**< #pf_native_group_effect_t. */
    uint64_t group_id;            /**< MEMBER only. */
    int64_t  group_cohort;        /**< MEMBER only. */

    /* Identity. Both borrowed for the call only; the kernel copies them.
     * NULL is the empty string. */
    const char* label;
    const char* comment;

    /* ── The additive anchored-leg tail. Read only when `struct_size`
     * is the current sizeof; a caller sending the base layout stops at
     * `comment` above and gets every default (RAW, WORKING). ── */
    uint32_t anchor_rounding;     /**< #pf_native_anchor_rounding_t, FROM_OWNER_FILL only. */
    uint32_t visibility;          /**< #pf_native_arm_visibility_t, WAIT_FOR_APPLIED only. */

    /* ── The additive sizing-detail tail. Read only when `struct_size`
     * is the current sizeof; a caller sending either earlier layout stops
     * above and gets RESOLVED for `size_price` and AT_MATCH for `reduce_basis`. ── */
    uint32_t size_price;          /**< #pf_native_size_price_t, SIZED only. */
    uint32_t reduce_basis;        /**< #pf_native_scope_basis_t, SCOPE_FRACTION only. */

    /* ── The additive trail-seed tail (E14). Read only when `struct_size`
     * is the current sizeof; a caller sending any earlier layout stops above
     * and gets no seed, which is what every trail accepted before this tail
     * already rode. ── */
    double   trail_best_seed;     /**< TRAIL: where the running best starts —
                                   *   a floor on it, the favourable one of
                                   *   this level and the arm's own print.
                                   *   Absolute (an anchor moves the arm
                                   *   threshold, not this), any finite
                                   *   number, else PF_NATIVE_E_REJECTED.
                                   *   It is a submission input: the working
                                   *   readback carries the live best, not the
                                   *   seed — see the asymmetry note above. */
    uint8_t  trail_has_best_seed; /**< TRAIL: `trail_best_seed` is set. */
    uint8_t  reserved2[7];        /**< Must be 0. The seed layout's own padding,
                                   *   named so the tail below starts where
                                   *   that layout's sizeof ended. */
    /* ── The additive arm-relation tail (the C policy-hook integration). A
     * caller sending any earlier layout stops above and keeps both defaults
     * (AT_ARM_PRINT, OWNER_LOT), which is what every child accepted before
     * this tail already armed as.
     * A non-default value is legal under WAIT_FOR_APPLIED alone. ── */
    uint32_t arm_first_match;     /**< #pf_native_arm_first_match_t. */
    uint32_t arm_scope;           /**< #pf_native_arm_scope_t. */

    /* ── The additive batch tail. A caller sending any earlier layout stops
     * above, and each of its orders is a batch of its own. ── */
    uint64_t batch;               /**< Orders with the same number are one batch: they
                                   *   have their turn together, the lowest number
                                   *   first. 0: a batch of its own, with the number
                                   *   of its call. A later order joins it by naming
                                   *   that number, the `ordinal` of its
                                   *   #PF_NATIVE_EVENT_ACCEPTED or
                                   *   #PF_NATIVE_EVENT_REPLACED event. */
} pf_native_request_v1;

/** Byte length of #pf_native_request_v1 as it was first published,
 *  before the anchored-leg tail was appended. It is the offset of the first
 *  appended field, so it stays correct on every target this header builds
 *  for — it is not a literal. The runtime accepts this length as well as the
 *  current `sizeof`, which is what makes the tail additive rather than a
 *  layout break. */
#define PF_NATIVE_REQUEST_V1_BASE_SIZE \
    ((uint32_t)offsetof(pf_native_request_v1, anchor_rounding))

/** Byte length of #pf_native_request_v1 with the anchored-leg tail but
 *  without the sizing-detail tail — the second of its six published
 *  layouts. Defined as the offset of the first field appended after it, for
 *  the same reason #PF_NATIVE_REQUEST_V1_BASE_SIZE is. */
#define PF_NATIVE_REQUEST_V1_ANCHOR_SIZE \
    ((uint32_t)offsetof(pf_native_request_v1, size_price))

/** Byte length of #pf_native_request_v1 with the sizing-detail tail but
 *  without the trail seed — the third of its six published layouts, and
 *  the `sizeof` every caller compiled before that seed existed sends.
 *  Defined as the offset of the first field appended after it, for the same
 *  reason #PF_NATIVE_REQUEST_V1_BASE_SIZE is. */
#define PF_NATIVE_REQUEST_V1_SIZING_SIZE \
    ((uint32_t)offsetof(pf_native_request_v1, trail_best_seed))

/** Byte length of #pf_native_request_v1 with E14's trail seed but without
 *  the arm-relation tail — the fourth of its six published layouts, and the
 *  `sizeof` every caller compiled before that tail existed sends. The seed
 *  layout ended in padding after `trail_has_best_seed`; `reserved2` names
 *  exactly that padding, so the offset of the first arm field IS that sizeof
 *  on every target. */
#define PF_NATIVE_REQUEST_V1_SEED_SIZE \
    ((uint32_t)offsetof(pf_native_request_v1, arm_first_match))

/** Byte length of #pf_native_request_v1 with the arm-relation tail but without
 *  `batch` — the fifth of its six published layouts, an offset for the same
 *  reason #PF_NATIVE_REQUEST_V1_BASE_SIZE is. */
#define PF_NATIVE_REQUEST_V1_ARM_SIZE \
    ((uint32_t)offsetof(pf_native_request_v1, batch))

/** One declared higher-timeframe series of #pf_native_run_spec_ext_v1.
 *
 *  A row is a series INSTANCE, not a period: several rows may carry the same
 *  `tf`, each delivered under its own index (the `subscription` argument of
 *  #pf_native_callbacks_v1::on_timeframe_bar). Same-period rows may not carry
 *  DIFFERENT `authoritative_bars`.
 *
 *  `gaps` occupies the word this struct published as `reserved0`, which every
 *  layout required to be zero — so a caller that zero-fills the struct keeps
 *  PF_NATIVE_GAPS_HOLD, and the struct's size and field offsets are unchanged.
 *  A value outside either word's enumeration is PF_NATIVE_E_TAG. */
typedef struct pf_native_subscription_v1 {
    uint32_t struct_size;   /**< sizeof(pf_native_subscription_v1). */
    uint32_t lookahead;     /**< #pf_native_lookahead_t. */
    const char* tf;         /**< Non-NULL timeframe literal. */
    const pf_bar_t* authoritative_bars; /**< Optional exchange bars; copied. */
    int32_t authoritative_n;            /**< Length of `authoritative_bars`. */
    uint32_t gaps;          /**< #pf_native_gaps_t. */
} pf_native_subscription_v1;

/** The run-specification fields #pf_native_run_spec_v1 predates.
 *
 *  It is a companion to #pf_native_run_spec_v1, not a second configure step:
 *  the kernel configures a host exactly once, so both halves are handed to
 *  #strategy_configure_native_ext_v1 together and that call replaces
 *  #strategy_configure_native_v1 for a host that needs these fields.
 *  `present_mask` selects the blocks that are meaningful; an absent block
 *  keeps the kernel's own default, so an all-zero mask configures exactly
 *  what #strategy_configure_native_v1 would have.
 *
 *  Every field of NativeRunSpec that #pf_native_run_spec_v1 does not set travels
 *  here, except `identity`, which the base spec owns, and the fields that C can't
 *  set: "The 1.0 C boundary" in docs/pages/native-engine.md names each of them.
 *
 *  This struct has SEVEN published layouts and the runtime accepts any of
 *  them: the base layout as first published
 *  (#PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE); that layout plus the `risk_*`
 *  tail (#PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE); that one plus the intrabar
 *  path, the four feed-shape and presentation policies and the two names of a
 *  margin call (#PF_NATIVE_RUN_SPEC_EXT_V1_POLICY_SIZE); that one plus the
 *  `auxiliary_*` tail (#PF_NATIVE_RUN_SPEC_EXT_V1_AUXILIARY_SIZE); that one
 *  plus the `event_retention` tail
 *  (#PF_NATIVE_RUN_SPEC_EXT_V1_RETENTION_SIZE); that one plus the
 *  `quantity_tolerance` tail (#PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE); and
 *  the current one, which appends the tail of `max_unfilled_orders`,
 *  `quiet_interval_bars`, `report_options`, `account_fx_at_bar_open`,
 *  `ten_digit_money`, `margin_call_covers_cost` and `order_rules` after them.
 *  A caller compiled against an earlier layout keeps working unchanged and
 *  simply cannot set the mask bits its struct has no fields for
 *  (#PF_NATIVE_SPEC_EXT_RISK, #PF_NATIVE_SPEC_EXT_INTRABAR,
 *  #PF_NATIVE_SPEC_EXT_FEED_POLICY, #PF_NATIVE_SPEC_EXT_AUXILIARY_FEED,
 *  #PF_NATIVE_SPEC_EXT_EVENT_RETENTION,
 *  #PF_NATIVE_SPEC_EXT_QUANTITY_TOLERANCE,
 *  #PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS,
 *  #PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS,
 *  #PF_NATIVE_SPEC_EXT_REPORT_OPTIONS,
 *  #PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN,
 *  #PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY,
 *  #PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST,
 *  #PF_NATIVE_SPEC_EXT_ORDER_RULES): doing so is PF_NATIVE_E_STRUCT.
 *  Any other `struct_size` is PF_NATIVE_E_STRUCT too. Every tail is
 *  append-only: nothing above them moved. */
typedef struct pf_native_run_spec_ext_v1 {
    uint32_t struct_size;    /**< sizeof(pf_native_run_spec_ext_v1). */
    uint32_t version;        /**< PF_NATIVE_API_VERSION. */
    uint32_t present_mask;   /**< #pf_native_spec_ext_mask_t bits. */

    uint32_t report_policy;               /**< #pf_native_report_policy_t. */
    uint32_t report_open_position_at_end; /**< 0/1; #PF_NATIVE_REPORT_KERNEL_RECORDED only. */

    uint32_t price_grid;      /**< #pf_native_price_grid_t. */
    uint32_t grid_rounding;   /**< #pf_native_grid_rounding_t. */

    uint32_t calculation;                  /**< #pf_native_calc_trigger_t bits. */
    uint32_t max_recalculations_per_point;  /**< Fill-cascade bound; 0 is legal. */

    uint32_t open_bar_view;   /**< #pf_native_open_bar_view_t. */

    uint32_t margin_has_maintenance_long;
    uint32_t margin_has_maintenance_short;
    double   margin_initial_long;   /**< 0 disables the opening requirement;
                                     *   that side must declare maintenance,
                                     *   and one of 0 leaves it no margin. */
    double   margin_initial_short;  /**< 0 = maintenance-only; see above. */
    double   margin_maintenance_long;
    double   margin_maintenance_short;
    double   margin_call_multiple; /**< Positive. Set to 1.0 for the C++ default. */

    const pf_native_subscription_v1* subscriptions; /**< Borrowed for the call. */
    uint32_t subscriptions_n;
    uint32_t reserved0;

    /* ── The additive risk tail. Read only when `present_mask` carries
     * PF_NATIVE_SPEC_EXT_RISK; a caller sending the base layout stops at
     * `reserved0` above. Each limit is opt-in through its own `has_` flag,
     * and a block whose four flags are all 0 is a declared-but-empty block —
     * which is exactly what the C++ `NativeRiskLimits{}` is. ── */
    uint32_t risk_has_max_drawdown;          /**< 0/1. */
    uint32_t risk_max_drawdown_percent;      /**< 0/1: the value is a percent of the
                                              *   running equity peak, out of 100. */
    double   risk_max_drawdown;              /**< Threshold; account currency unless percent. */
    uint32_t risk_has_max_intraday_loss;     /**< 0/1. */
    uint32_t risk_max_intraday_loss_percent; /**< 0/1: percent of the day's opening equity. */
    double   risk_max_intraday_loss;         /**< Threshold; account currency unless percent. */
    uint32_t risk_has_max_consecutive_loss_days; /**< 0/1. */
    uint32_t risk_max_consecutive_loss_days;     /**< Days, when the flag is 1. */
    uint32_t risk_has_max_fills_per_day;     /**< 0/1. */
    uint32_t risk_max_fills_per_day;         /**< Applied fills, when the flag is 1. */
    uint32_t risk_day_basis;                 /**< #pf_native_risk_day_t. */
    uint32_t risk_action;                    /**< #pf_native_risk_action_t. */

    /* ── The additive intrabar / policy tail. Read only when
     * `struct_size` is the current sizeof; a caller sending either earlier
     * layout stops at `risk_action` above and keeps every kernel default.
     * The two blocks below have mask bits of their own. The two names at the
     * end belong to the block of PF_NATIVE_SPEC_EXT_MARGIN. ── */
    uint32_t intrabar_kind;          /**< #pf_native_intrabar_kind_t. */
    int32_t  intrabar_samples;       /**< Per SYNTHESIZED bar. For LOWER_TF, this and the next four change no fill. */
    uint32_t intrabar_distribution;  /**< #pf_magnifier_distribution_t. */
    uint32_t intrabar_volume_weighted;             /**< 0/1. */
    int32_t  intrabar_volume_weighted_min_samples;
    int32_t  intrabar_volume_weighted_max_samples;
    uint32_t intrabar_sample_eligibility; /**< #pf_native_sample_eligibility_t, LOWER_TF only. */
    int32_t  intrabar_n;             /**< Length of `intrabar_bars`; LOWER_TF only. */
    const char* intrabar_tf;         /**< The finer timeframe; LOWER_TF only, non-NULL. */
    const pf_bar_t* intrabar_bars;   /**< The finer feed; borrowed for the call, copied. */

    uint32_t slot_label_policy;   /**< #pf_native_slot_label_t. FEED_TOLERANT keeps
                                   *   the caller's own labels, and a
                                   *   #PF_NATIVE_INTRABAR_LOWER_TF path then
                                   *   delivers no sub-bar: its bars are not
                                   *   keyed to canonical input slots. */
    uint32_t feed_tolerance;      /**< #pf_native_feed_tolerance_t bits. */
    uint32_t path_order;          /**< #pf_native_path_order_t. */
    uint32_t abort_reporting;     /**< #pf_native_abort_reporting_t. */

    const char* margin_liquidation_label;   /**< Label of a margin call's order. NULL or "":
                                             *   "Margin call <n>". */
    const char* margin_liquidation_comment; /**< Its comment. NULL or "": "Margin call". */

    /* ── The additive auxiliary-feed tail. Read only when `present_mask`
     * carries PF_NATIVE_SPEC_EXT_AUXILIARY_FEED; a caller sending an earlier
     * layout stops at `margin_liquidation_comment`, `risk_action` or
     * `reserved0` above. The feed is the
     * run's own symbol at a timeframe strictly finer than the input, routed
     * by time into the series that name it (`NativeAuxiliaryFeed`). ── */
    const char*     auxiliary_tf;   /**< Non-NULL feed timeframe literal. */
    const pf_bar_t* auxiliary_bars; /**< Strictly increasing bars; copied. May be
                                     *   NULL when `auxiliary_n` is 0. */
    int32_t         auxiliary_n;    /**< Length of `auxiliary_bars`. */
    uint32_t        reserved1;      /**< Must be 0. */
    /** Optional, borrowed for the call: `subscriptions_n` entries of
     *  #pf_native_series_source_t, one per row of `subscriptions`. NULL means
     *  every series is built from the input. Meaningful only together with
     *  PF_NATIVE_SPEC_EXT_SUBSCRIPTIONS. */
    const uint32_t* subscription_sources;

    /* ── The additive event-retention tail (V19-B). Read only when
     * `present_mask` carries PF_NATIVE_SPEC_EXT_EVENT_RETENTION; a caller
     * sending an earlier layout stops at `subscription_sources` or above and
     * runs under PF_NATIVE_EVENT_RETENTION_FULL. ── */
    uint32_t event_retention;  /**< #pf_native_event_retention_t. */
    uint32_t reserved2;        /**< Must be 0. */

    /* ── The additive quantity-tolerance tail (K-ULP4). Read only when
     * `present_mask` carries PF_NATIVE_SPEC_EXT_QUANTITY_TOLERANCE; a caller
     * sending an earlier layout stops at `reserved2` or above and keeps the
     * exact settlement, in which a quantity it cannot book exactly is that
     * request's #PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY. ── */
    double   quantity_tolerance; /**< Units, finite and positive:
                                  *   `NativeRunSpec::quantity_tolerance`, two
                                  *   quantities within it of each other are
                                  *   one quantity to the settlement. */
    /* ── The additive tail of the unfilled order cap, the quiet intervals, the
     * report's options, the moment of the account rate, the rounding of money,
     * the cost of a margin call and the order rules. Each is read only under its
     * own bit of `present_mask`,
     * PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS,
     * PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS,
     * PF_NATIVE_SPEC_EXT_REPORT_OPTIONS,
     * PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN,
     * PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY,
     * PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST and
     * PF_NATIVE_SPEC_EXT_ORDER_RULES; a caller sending an earlier layout stops at
     * `quantity_tolerance` or above, runs under the default cap of 100000, gets a
     * bar for a quiet interval, has both options off, has each price take the
     * rate of its own moment, has no money rounded, has its margin calls cover
     * their cost and has every rule off. ── */
    uint64_t max_unfilled_orders; /**< The most unfilled orders the book may
                                   *   hold at once. Children waiting for a
                                   *   parent to fill do not count. */
    uint32_t quiet_interval_bars; /**< 0/1. 1: in a run fed by prints, an
                                   *   interval in trading hours without one is
                                   *   a bar at the last price, with volume
                                   *   zero. 0: it is no bar, and the next
                                   *   print opens the next one. */
    uint32_t report_options;      /**< #pf_native_report_option_t bits. */
    uint32_t account_fx_at_bar_open; /**< 0/1. Where the account rate changes
                                      *   in time, 0: each price takes the one
                                      *   in force at its own moment, a bar's
                                      *   close that of the next opening. 1: a
                                      *   chart bar keeps the rate of its
                                      *   opening to its end. */
    uint32_t ten_digit_money;     /**< 0/1: `NativeRunSpec::ten_digit_money`. 1:
                                   *   the account rounds money to ten
                                   *   significant digits, never coarser than
                                   *   one unit of the currency, sees each
                                   *   print on its nearest tick, a size is its
                                   *   count of 1e-8 units times 1e-8, and a
                                   *   fill with slippage on a price grid is a
                                   *   whole count of ticks times the tick. 0:
                                   *   no money is rounded, each print counts
                                   *   as it is, a size is the double next to
                                   *   its decimal, and slippage is added to
                                   *   the price of the tick. */
    uint32_t margin_call_covers_cost; /**< 0/1:
                                       *   `NativeMarginModel::margin_call_covers_cost`.
                                       *   1: a margin call also sells for its own
                                       *   fee and for what its price loses by
                                       *   slippage, by the price grid or by the
                                       *   answer of `on_execution_terms`. 0: it
                                       *   leaves them out. */
    uint32_t order_rules;         /**< #pf_native_order_rule_t bits:
                                   *   `NativeRunSpec::order_rules`. */
} pf_native_run_spec_ext_v1;

/** Byte length of #pf_native_run_spec_ext_v1 as first published, before the
 *  `risk_*` tail was appended. It is the offset of the first appended field, not
 *  a literal, so it stays correct on every target; so are the lengths below. The
 *  runtime accepts each of them as well as the current `sizeof`, which is what
 *  makes a tail additive rather than a layout break. */
#define PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE \
    ((uint32_t)offsetof(pf_native_run_spec_ext_v1, risk_has_max_drawdown))

/** Byte length of #pf_native_run_spec_ext_v1 with the risk tail but without
 *  the intrabar / policy tail — the second of its seven published layouts. */
#define PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE \
    ((uint32_t)offsetof(pf_native_run_spec_ext_v1, intrabar_kind))

/** Byte length of #pf_native_run_spec_ext_v1 with the intrabar / policy tail
 *  but without the `auxiliary_*` tail — the third of its seven published layouts. */
#define PF_NATIVE_RUN_SPEC_EXT_V1_POLICY_SIZE \
    ((uint32_t)offsetof(pf_native_run_spec_ext_v1, auxiliary_tf))

/** Byte length of #pf_native_run_spec_ext_v1 with the `auxiliary_*` tail but
 *  before the `event_retention` tail was appended — the fourth of its seven
 *  published layouts. */
#define PF_NATIVE_RUN_SPEC_EXT_V1_AUXILIARY_SIZE \
    ((uint32_t)offsetof(pf_native_run_spec_ext_v1, event_retention))

/** Byte length of #pf_native_run_spec_ext_v1 with the `event_retention` tail
 *  but before the `quantity_tolerance` tail was appended — the fifth of its
 *  seven published layouts. */
#define PF_NATIVE_RUN_SPEC_EXT_V1_RETENTION_SIZE \
    ((uint32_t)offsetof(pf_native_run_spec_ext_v1, quantity_tolerance))

/** Byte length of #pf_native_run_spec_ext_v1 with the `quantity_tolerance`
 *  tail but before the tail of `max_unfilled_orders` was appended — the sixth of
 *  its seven published layouts. */
#define PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE \
    ((uint32_t)offsetof(pf_native_run_spec_ext_v1, max_unfilled_orders))

/** The C host's strategy logic.
 *
 *  Every entry may be NULL, which is exactly the C++ default: the kernel does
 *  nothing for that hook. `user` is handed back unchanged to every callback.
 *  A callback must never let an exception, a longjmp or any other non-local
 *  exit escape.
 *
 *  An OBSERVATION callback — everything down to and including `on_sub_bar` —
 *  returns 0 to continue; any other value ends the run Failed
 *  with PF_NATIVE_FAILURE_CALLBACK. An ANSWERING callback — every hook from
 *  `on_lot_excursion` on — returns a #pf_native_answer_t selecting
 *  WHOSE answer the kernel uses; every value is in contract, so an answering
 *  hook can never fail the run. That split is deliberate: the answering hooks
 *  are consulted from kernel paths that are not inside the callback guard, so
 *  a failure raised there could not be latched without unwinding through
 *  them. A host that must abort does it from an observation callback.
 *
 *  Commands follow the C++ host's callback guard: they are legal in every
 *  callback while the kernel is Running, including `on_timeframe_bar` and
 *  `on_margin_call`. The kernel may still reject a particular request or
 *  current-execution action for its own reason. The answering hooks must
 *  only answer their question; they run on paths without the callback guard.
 *  #strategy_native_declare_opened_lot_entry_bar_mask_v1 is legal inside
 *  `on_applied` alone.
 *
 *  `on_bar` is also the recalculation hook: with any event of
 *  #pf_native_calc_trigger_t beside the bar's close the kernel calls it again
 *  after a fill, at a stop with fills or at a modeled point, which is exactly
 *  what the C++ `on_native_recalculate` default does. */
typedef struct pf_native_callbacks_v1 {
    uint32_t struct_size;  /**< sizeof(pf_native_callbacks_v1). */
    uint32_t version;      /**< PF_NATIVE_API_VERSION. */
    void*    user;         /**< Opaque; handed back unchanged. */
    int (*on_run_begin)(void* user);
    int (*on_input)(void* user, const pf_bar_t* bar, int32_t input_index,
                    int32_t completes_script_interval);
    int (*on_bar_open)(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at);
    int (*on_bar)(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at);
    int (*on_tick)(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at);
    /** Once per fill, before the next order is taken. A market order sent here waits for
     *  the next opening or the round after a closing calculation, or with
     *  #PF_NATIVE_SPEC_OPTIONAL_EXACT_WAYPOINT_EXECUTION for the next of the bar's four
     *  prices, or trades where the bar's way stands with
     *  #PF_NATIVE_ORDER_RULE_MARKET_TRADES_ON_THE_WAY. Another that is sent at an
     *  opening or at a corner of the bar's way has its first turn where the next stretch
     *  begins, at the same price. Sent inside a stretch it is met on the rest of it at
     *  exactly its level, or from the next corner on; on ticks it waits for the next print.
     *  With #PF_NATIVE_ORDER_RULE_FILLS_TOLD_AT_NEXT_PRICE the fills on the way of a bar
     *  come at the bar's next price, all of them behind the last. */
    int (*on_applied)(void* user, const pf_native_applied_v1* applied,
                      const pf_native_decision_v1* at);
    /** One completed bucket of a declared series. `completion` is a
     *  #pf_native_completion_kind_t: CONFIRMED when the bucket's own last
     *  contributing bar closed it (for a bucket no bar falls in, the bar that
     *  covers it), LAZY_COMPLETE when a later input revealed the close. */
    int (*on_timeframe_bar)(void* user, const pf_bar_t* bar, uint32_t subscription,
                            uint32_t completion, int64_t delivered_at_ms);
    /** A liquidation fill, right after its own `on_applied`, and booked already: this notice
     *  cannot change it. #strategy_native_margin_call_v1 reads it whole by its `ordinal`. */
    int (*on_margin_call)(void* user, const pf_native_event_v1* margin_call);

    /* The base layout ends at on_margin_call. Omitted hooks use defaults. */
    /** EVERY calculation of the run, including the script bar's own close —
     *  `on_native_recalculate`. `reason` is a #pf_native_calc_reason_t and
     *  `cause` is the applied execution of an ORDER_FILL recalculation, valid
     *  only for that call and NULL otherwise. `bar` is the COMPLETE script
     *  bar even mid-path; #strategy_native_partial_bar_v1 is the
     *  lookahead-free bar so far. Commands are legal here.
     *
     *  Installing it REPLACES `on_bar` for every calculation, exactly as
     *  overriding `on_native_recalculate` replaces the C++ default forwarding:
     *  a host that wants both calls `on_bar` itself from here. Leaving it
     *  NULL keeps the established contract, where the kernel forwards every
     *  calculation to `on_bar`. Observation callback: non-zero ends the run. */
    int (*on_recalculate)(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at,
                          uint32_t reason, const pf_native_applied_v1* cause);

    /** One completed lower-timeframe sub-bar of a run that retains a lower
     *  feed — `on_native_sub_bar`. Delivered
     *  after that sub-bar's whole matching path and before the next one's;
     *  never called for a run with no retained lower feed. The decision point
     *  is the sub-bar's last modeled point, so commands and
     *  #strategy_native_execute_current_v1 are legal.
     *  Observation callback: non-zero ends the run. */
    int (*on_sub_bar)(void* user, const pf_bar_t* sub, const pf_native_decision_v1* at);

    /** The favorable and adverse magnitudes of one closing lot —
     *  `closed_lot_excursion`. Installing it at all is
     *  `owns_lot_excursions() == true`: the consumer then stops sampling
     *  excursion at matched trigger prices for the WHOLE run and every
     *  closing row takes both magnitudes from here. ANSWERING callback:
     *  return #PF_NATIVE_ANSWER_DEFAULT to answer the kernel's own zero
     *  magnitudes — which, ownership having been declared, is what a declined
     *  lot gets — or any other value to use @p favorable and @p adverse. */
    int (*on_lot_excursion)(void* user, const pf_native_lot_excursion_v1* facts,
                            double* favorable, double* adverse);

    /** Current full table only. After price resolution, supply the quantity
     *  for a #PF_NATIVE_INTENT_HOST_SIZED close in @p units. NULL or
     *  #PF_NATIVE_ANSWER_DEFAULT leaves the size unresolved. */
    int (*on_close_units)(void* user, const pf_native_close_view_v1* view, double* units);

    /* The policy callbacks below are present in the policy and full tables.
     * Shorter tables use the kernel's defaults. */
    /** The price half of `resolve_execution_terms`, consulted at EVERY
     *  matching candidate once installed. ANSWERING callback: return
     *  #PF_NATIVE_ANSWER_DEFAULT to keep the kernel's terms, any other value
     *  to settle at @p out's price, shape and grid policy. @p out arrives
     *  holding the kernel's own. A shape or grid word outside its enumeration
     *  is the kernel's #PF_NATIVE_MATCH_REJECT_INVALID_TERMS, as is a shape
     *  other than TRANSACT on anything but an opening. A margin call asks once,
     *  before its units are fixed: @p view has those that it would sell at the
     *  kernel's price. */
    int (*on_execution_terms)(void* user, const pf_native_terms_view_v1* view,
                              pf_native_terms_v1* out);

    /** Current full table only. Asked once for each execution ready to settle,
     *  before the run's own limits and the money, never at the call that sends an order
     *  or above its highest price (#PF_NATIVE_ORDER_RULE_MONEY_AT_CALL).
     *  Return #PF_NATIVE_ANSWER_DEFAULT for normal admission or provide a
     *  #pf_native_precommit_verdict_t in @p verdict. An unknown verdict
     *  refuses the execution. NULL keeps the kernel's admission. */
    int (*on_precommit)(void* user, const pf_native_precommit_view_v1* view,
                        uint32_t* verdict);

    /** Where an anchored leg is armed — `resolve_anchored_level`. ANSWERING
     *  callback: return #PF_NATIVE_ANSWER_DEFAULT to store fill + offset after
     *  the anchor's rounding, any other value to store @p level as supplied.
     *  A leg whose level is no finite number ends alone, and the run goes on. */
    int (*on_anchored_level)(void* user, const pf_native_anchored_level_view_v1* view,
                             double* level);

    /** The host's own durable state, folded into the broker-state hash —
     *  `hash_host_extension`. Called once per hash (every per-bar row, the
     *  final and the stream hash) after the kernel's own bytes. ANSWERING
     *  callback: return #PF_NATIVE_ANSWER_DEFAULT to fold nothing more, any
     *  other value to fold a domain tag and @p digest, a 64-bit digest of
     *  whatever the host's next decision depends on. It must be a pure
     *  function of that state. The continuation hash is the kernel's alone
     *  and does not move. */
    int (*on_hash_extension)(void* user, uint64_t* digest);

    /* Tables through this marker receive entry_commission in lot facts. */
    uint64_t reserved1;
    /* Only the full length including this marker publishes live close and
     * precommit slots. Both layout markers must be zero. */
    uint64_t reserved2;
} pf_native_callbacks_v1;

/** Byte length of the callback table through the margin notice.
 *  #strategy_native_host_create_v1 accepts it, #PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE,
 *  #PF_NATIVE_CALLBACKS_V1_POLICY_SIZE, #PF_NATIVE_CALLBACKS_V1_LOT_FACTS_SIZE
 *  and the current `sizeof`: that is what
 *  makes each tail additive rather than a layout break. */
#define PF_NATIVE_CALLBACKS_V1_BASE_SIZE \
    ((uint32_t)offsetof(pf_native_callbacks_v1, on_recalculate))

/** Byte length of the published hook table, before the policy hooks. */
#define PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE \
    ((uint32_t)offsetof(pf_native_callbacks_v1, on_execution_terms))

/** Byte length of the F4 policy-hook layout, before the reserved marker that
 *  publishes the current lot-excursion facts layout. */
#define PF_NATIVE_CALLBACKS_V1_POLICY_SIZE \
    ((uint32_t)offsetof(pf_native_callbacks_v1, reserved1))

/** Full table length before the settlement callbacks were restored. */
#define PF_NATIVE_CALLBACKS_V1_LOT_FACTS_SIZE \
    ((uint32_t)offsetof(pf_native_callbacks_v1, reserved2))

/** @} */ /* end of pf_native_c_types */

/** @defgroup pf_native_c_api Entry points
 *  @{ */

/** This header's layout version. Mirrors #strategy_stream_api_version. */
PF_API int strategy_native_api_version(void);

#define PINEFORGE_HAS_NATIVE_CALLBACK_VALIDATION_V1 1

/** Check the callback table using the validation performed at creation.
 *  If supplied, @p message receives a static string on failure or NULL
 *  on success. Only slots inside the published length are inspected. */
static inline int pf_native_validate_callbacks_v1(const pf_native_callbacks_v1* callbacks,
                                                   const char** message) {
    if (message) *message = NULL;
    if (!callbacks) {
        if (message) *message = "Missing native callback table";
        return PF_NATIVE_E_ARGUMENT;
    }
    const uint32_t size = callbacks->struct_size;
    if ((size != sizeof(pf_native_callbacks_v1)
         && size != PF_NATIVE_CALLBACKS_V1_LOT_FACTS_SIZE
         && size != PF_NATIVE_CALLBACKS_V1_POLICY_SIZE
         && size != PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE
         && size != PF_NATIVE_CALLBACKS_V1_BASE_SIZE)
        || callbacks->version != PF_NATIVE_API_VERSION) {
        if (message) *message = "Invalid native callback table size or version";
        return PF_NATIVE_E_STRUCT;
    }
    if (size < sizeof(pf_native_callbacks_v1)) {
        if (size >= PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE && callbacks->on_close_units) {
            if (message) *message = "on_close_units requires the current full callback table";
            return PF_NATIVE_E_UNSUPPORTED;
        }
        if (size >= PF_NATIVE_CALLBACKS_V1_POLICY_SIZE && callbacks->on_precommit) {
            if (message) *message = "on_precommit requires the current full callback table";
            return PF_NATIVE_E_UNSUPPORTED;
        }
    }
    if (size >= PF_NATIVE_CALLBACKS_V1_LOT_FACTS_SIZE && callbacks->reserved1 != 0u) {
        if (message) *message = "Native callback table reserved1 must be zero";
        return PF_NATIVE_E_STRUCT;
    }
    if (size == sizeof(pf_native_callbacks_v1) && callbacks->reserved2 != 0u) {
        if (message) *message = "Native callback table reserved2 must be zero";
        return PF_NATIVE_E_STRUCT;
    }
    return PF_NATIVE_OK;
}

/** Allocate a native host that forwards every kernel callback to @p callbacks.
 *
 *  The table is copied; the caller's struct need not outlive the call. The
 *  returned handle is a `pf_strategy_t` the existing runtime symbols accept:
 *  #strategy_configure_native_v1, the whole `strategy_stream_*` family and the
 *  read-only accessors all take it unchanged.
 *
 *  @return The handle, or NULL for an invalid table or allocation failure.
 *  A non-NULL `on_close_units` or `on_precommit` in an earlier table that
 *  reserved that slot fails with `errno` set to `ENOTSUP`. A table whose
 *  `struct_size` or `version` this header does not define (a table built
 *  against a 1.x header, for one) fails with `errno` set to `EPROTO`.
 *  Call #pf_native_validate_callbacks_v1 on the table for the status
 *  (#PF_NATIVE_E_UNSUPPORTED) and a message naming the slot. Release a handle
 *  with #strategy_native_host_free — never
 *  #strategy_free, which does not own this allocation. */
PF_API pf_strategy_t strategy_native_host_create_v1(const pf_native_callbacks_v1* callbacks);

/** Release a handle from #strategy_native_host_create_v1. NULL is a no-op;
 *  a handle this API did not create is refused without freeing anything. */
PF_API void strategy_native_host_free(pf_strategy_t s);

/** Run @p n bars as one batch and fill @p out.
 *
 *  The specification must already be Ready (#strategy_configure_native_v1). @p out may be NULL to skip
 *  reporting; otherwise its arrays are heap-allocated and released by #strategy_native_report_free_v1.
 *
 *  A report belongs to THIS attempt or is empty, and a refused attempt never
 *  answers PF_NATIVE_OK. A call the host refuses without beginning (a handle
 *  that is not Ready: Unconfigured, already Completed or Failed; a refused bar
 *  array or run option) leaves the lifecycle, the run identity and the rows
 *  the handle retains exactly as they were, answers PF_NATIVE_E_RUN_FAILED and
 *  leaves @p out as the empty report (every array NULL, every count 0),
 *  overwritten and never freed, so it is safe whether or not the caller
 *  initialised it and #strategy_native_report_free_v1 on it is a no-op; the
 *  reason is in #strategy_get_last_error, #strategy_get_last_error_code and
 *  #strategy_last_run_status (1). A run that began and failed also answers PF_NATIVE_E_RUN_FAILED
 *  and leaves the handle Failed. It publishes partial rows unless `report_sink_failed` is latched:
 *  every later read gives the empty report (every array NULL, every count 0), even when the sink
 *  failed at finish time after run success. Status, code, arguments and message stay in the
 *  run-failure latch. A Completed handle runs again only after #strategy_configure_native_v1 (or
 *  #strategy_configure_native_ext_result_v1) succeeds with its session key and a higher run number;
 *  a run without that configure is refused with `native run requires configure_native before each run`.
 *  Pre-engine PF_NATIVE_E_HANDLE and PF_NATIVE_E_ARGUMENT refusals leave @p out untouched. Every run
 *  entrypoint uses the engine's report reader: a batch refused over a live stream reads empty, and
 *  #strategy_stream_fill_report keeps the stream's rows, subject to the same sink-failure gate.
 *  @return PF_NATIVE_OK when this call's run reached Completed; PF_NATIVE_E_RUN_FAILED otherwise
 *  (read #strategy_native_state_v1 for a Failed code, #strategy_get_last_error for a refusal). */
PF_API int strategy_native_run_v1(pf_strategy_t s, const pf_bar_t* bars, int n,
                                  pf_report_t* out);

/** Free the heap arrays inside a report filled by #strategy_native_run_v1.
 *
 *  The unprefixed #report_free is a per-strategy export the transpiler emits,
 *  so it is absent from a runtime a C host links on its own: this is that
 *  host's release path. Idempotent; NULL is a no-op. The `pf_report_t` struct
 *  itself stays caller-owned. */
PF_API void strategy_native_report_free_v1(pf_report_t* report);

/** Submit @p request.
 *
 *  Legal from inside a native callback; the request joins the working book
 *  and is matched by the consumer from the next execution point on. The
 *  handle it answers with is the request's identity for the rest of the run:
 *  replace, cancel and every event carry it.
 *
 *  @param s            The host this run is driving, from #strategy_create.
 *  @param request      Borrowed for the call only; the kernel copies what it
 *                      keeps.
 *  @param incarnation  Optional; receives the accepted request's handle.
 *  @param reject       Optional; receives a #pf_native_reject_reason_t on
 *                      rejection.
 *  @return PF_NATIVE_OK when accepted, PF_NATIVE_E_REJECTED on rejection, which doesn't fail the
 *  run, PF_NATIVE_E_STATE when commands are not legal here. #PF_NATIVE_TRIGGER_TRAIL on an opening
 *  other than #PF_NATIVE_INTENT_TRANSACT, or with a p1 below 0, is refused with
 *  #PF_NATIVE_REJECT_INVALID_TRIGGER; #strategy_get_last_error says why until the callback returns.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_submit_v1(pf_strategy_t s, const pf_native_request_v1* request,
                                     uint64_t* incarnation, uint32_t* reject);

/** Replace the live request @p incarnation with @p request.
 *
 *  Amendment, not cancel-and-resubmit: the predecessor leaves the book and
 *  the successor takes its place in one step, and the REPLACED event names
 *  both. A target that is no longer working is PF_NATIVE_E_NOT_WORKING.
 *
 *  @param s           The host this run is driving, from #strategy_create.
 *  @param incarnation The live request to amend, as #strategy_native_submit_v1
 *                     handed it back.
 *  @param request     Borrowed for the call only.
 *  @param successor   Optional; receives the successor's handle.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_REJECTED, PF_NATIVE_E_NOT_WORKING,
 *  PF_NATIVE_E_INVALID_TARGET, or PF_NATIVE_E_STATE.
 *
 *  PF_NATIVE_E_REJECTED is where this signature stops: it has nowhere to put
 *  the RequestRejectReason that #strategy_native_submit_v1 writes to its
 *  `reject`, so use #strategy_native_replace_ext_v1 when the reason matters.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_replace_v1(pf_strategy_t s, uint64_t incarnation,
                                      const pf_native_request_v1* request,
                                      uint64_t* successor);

/** Replace the live request @p incarnation, reporting a rejection's reason.
 *
 *  The same call as #strategy_native_replace_v1 — same legality, same
 *  amendment, same verdicts, same successor — with the `reject`
 *  out-parameter #strategy_native_submit_v1 has always had. That asymmetry
 *  was the whole gap: a C++ replace answers ReplaceResult::reason and the C
 *  submit writes it out, while the C replace dropped it, so a C host learned
 *  "rejected" and no more. (#strategy_native_cancel_v1 needs no such
 *  spelling: its status IS its reason.)
 *
 *  It is an additional symbol rather than a wider signature because this
 *  header's STABILITY rule is that a signature never changes within a major
 *  version — the same reason #strategy_configure_native_ext_v1 exists beside
 *  #strategy_configure_native_v1. Use either; #strategy_native_replace_v1
 *  stays exactly what it was and is this call with @p reject NULL.
 *
 *  @param s           The host this run is driving, from #strategy_create.
 *  @param incarnation The live request to amend.
 *  @param request     Borrowed for the call only.
 *  @param successor   Optional; receives the successor's handle. Untouched
 *                     unless the replace is accepted.
 *  @param reject      Optional; receives a #pf_native_reject_reason_t, and only
 *                     on PF_NATIVE_E_REJECTED. Untouched otherwise — including
 *                     for NOT_WORKING and INVALID_TARGET, which are the
 *                     target's verdict and not the request's.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_REJECTED, PF_NATIVE_E_NOT_WORKING,
 *  PF_NATIVE_E_INVALID_TARGET, or PF_NATIVE_E_STATE.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_replace_ext_v1(pf_strategy_t s, uint64_t incarnation,
                                          const pf_native_request_v1* request,
                                          uint64_t* successor, uint32_t* reject);

/** Give the live limit or stop @p incarnation another price and nothing else.
 *
 *  The C spelling of `NativeStrategyHost::reprice`. The request keeps its
 *  handle, so no successor comes back and the REPLACED event names it twice. It
 *  keeps its lots, its group, what is left of it and the requests that wait for
 *  it, and it ranks as the newest request, where 1.16.0's replace put it. The
 *  stop of an entry that has traded can be moved too; a replace is refused there.
 *
 *  @param s           The host this run is driving, from #strategy_create.
 *  @param incarnation The live request, as #strategy_native_submit_v1 handed it
 *                     back.
 *  @param price       Any finite number, taken as written, below zero too.
 *  @param reject      Optional; receives #PF_NATIVE_REJECT_INVALID_TRIGGER, and
 *                     only on PF_NATIVE_E_REJECTED: the price is no finite
 *                     number, or the request has no price of its own (a market
 *                     order, a stop-limit, a trail, or a child whose level hangs
 *                     on a fill that has not come yet). It works on as it was.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_REJECTED, PF_NATIVE_E_NOT_WORKING,
 *  PF_NATIVE_E_INVALID_TARGET, or PF_NATIVE_E_STATE.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_reprice_v1(pf_strategy_t s, uint64_t incarnation,
                                      double price, uint32_t* reject);

/** Cancel one live request.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_NOT_WORKING, PF_NATIVE_E_INVALID_TARGET
 *  or PF_NATIVE_E_STATE. */
PF_API int strategy_native_cancel_v1(pf_strategy_t s, uint64_t incarnation);

/** Cancel every live request, dependants included.
 *  @return The number cancelled (>= 0), or PF_NATIVE_E_STATE. */
PF_API int strategy_native_cancel_all_v1(pf_strategy_t s);

/** Cancel the live requests whose @p field equals @p text.
 *
 *  The C spelling of `NativeStrategyHost::cancel_where`. With
 *  #PF_NATIVE_FIELD_LABEL it is the one call that withdraws every live request
 *  a host issued under one of its own order ids; with #PF_NATIVE_FIELD_COMMENT
 *  it is the established comment predicate. A dependant of a cancelled owner
 *  still leaves the book, but it is counted only when its own field matched.
 *  A cancel or a replace names one order: the other members of its group keep
 *  working. Text that matches nothing is not a command.
 *
 *  @param s      The host this run is driving, from #strategy_create.
 *  @param text   Borrowed for the call only; "" matches the requests that
 *                carry no such text. NULL is PF_NATIVE_E_ARGUMENT, not "".
 *  @param field  #pf_native_request_field_t.
 *  @return The number cancelled (>= 0), PF_NATIVE_E_TAG for a field outside
 *  the enumeration, PF_NATIVE_E_ARGUMENT for a NULL @p text, or another
 *  negative status.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_cancel_where_v1(pf_strategy_t s, const char* text,
                                           uint32_t field);

/** Execute one live request at the current execution point.
 *
 *  Legal only inside a callback the kernel has opened an execution point for
 *  (`on_bar`, `on_bar_open`, `on_tick`, `on_applied`, `on_recalculate`);
 *  anywhere else the answer is PF_NATIVE_E_STATE. The request is filled at
 *  this cursor rather than waiting for the consumer's own matching pass.
 *
 *  @param s           The host this run is driving, from #strategy_create.
 *  @param incarnation The live request to execute, as
 *                     #strategy_native_submit_v1 handed it back. A handle
 *                     that is not in the working book is
 *                     PF_NATIVE_E_INVALID_TARGET.
 *  @param price_rule  #pf_native_price_rule_t.
 *  @param refusal     Optional; receives a #pf_native_refusal_t when the
 *                     return is PF_NATIVE_E_REFUSED.
 *  @return A non-negative #pf_native_execute_outcome_t, or a negative status.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_execute_current_v1(pf_strategy_t s, uint64_t incarnation,
                                              uint32_t price_rule, uint32_t* refusal);

/** Read the physical position. Every output is optional.
 *  @return PF_NATIVE_OK, or a negative status. */
PF_API int strategy_native_position_v1(pf_strategy_t s, double* signed_units,
                                       double* average_price, uint64_t* lots);

/** Snapshot the live working book and return its length.
 *
 *  The snapshot is retained on the handle: #strategy_native_working_get_v1
 *  reads from it, so a row already copied out is not invalidated by a later
 *  command. The next call to this function replaces the snapshot.
 *  @return The row count (>= 0), or a negative status. */
PF_API int strategy_native_working_len_v1(pf_strategy_t s);

/** Copy row @p index of the most recent working snapshot into @p out.
 *
 *  @p out is an in/out size prefix: set `out->struct_size` to
 *  `sizeof(pf_native_working_v1)` before the call. Everything else is filled.
 *  A caller built against an earlier layout sends
 *  #PF_NATIVE_WORKING_V1_BASE_SIZE or #PF_NATIVE_WORKING_V1_ARM_SIZE and is
 *  filled exactly that far.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_ARGUMENT for an out-of-range index,
 *  PF_NATIVE_E_STRUCT for a mis-sized row, or another negative status. */
PF_API int strategy_native_working_get_v1(pf_strategy_t s, int index,
                                          pf_native_working_v1* out);

/** Snapshot the open lots marked at @p mark and return their count.
 *
 *  The C spelling of `NativeStrategyHost::native_open_lots(mark)`.
 *  The snapshot is retained on the handle:
 *  #strategy_native_open_lot_get_v1 reads from it, so a row already copied
 *  out is not invalidated by a later command; the next call to this function
 *  replaces it. Observation only — it moves no fill, no hash and no row — and
 *  legal wherever #strategy_native_position_v1 is. A NaN @p mark keeps every
 *  booking fact and leaves `unrealized_pnl` NaN.
 *  @return The row count (>= 0), or a negative status. */
PF_API int strategy_native_open_lot_count_v1(pf_strategy_t s, double mark);

/** Copy row @p index of the most recent open-lot snapshot into @p out.
 *
 *  @p out is an in/out size prefix: set `out->struct_size` to
 *  `sizeof(pf_native_open_lot_v1)` before the call. Everything else is filled.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_ARGUMENT for an out-of-range index,
 *  PF_NATIVE_E_STRUCT for a mis-sized row, or another negative status. */
PF_API int strategy_native_open_lot_get_v1(pf_strategy_t s, int index,
                                           pf_native_open_lot_v1* out);

/** Copy up to @p cap events with an ordinal strictly greater than
 *  @p after_ordinal into @p out, in the kernel's own recording order.
 *
 *  Ordinals are non-decreasing rather than strictly increasing: an applied
 *  execution and the account observation it produced carry the same one. A
 *  page therefore never ends in the middle of such a group (for @p cap >= 2),
 *  so a poller advances by the last returned `ordinal` without losing or
 *  repeating a row. The rows are what the run's event retention keeps
 *  (#pf_native_event_retention_t): under FULL and COMMANDS the history is
 *  append-only, so the same @p after_ordinal always yields the same rows;
 *  under WINDOW a read answers what the window still holds, and one from
 *  below its start (#strategy_native_event_window_v1) starts there.
 *  After #strategy_release_run_results_v1, returns PF_NATIVE_E_STATE and
 *  records `engine_invariant` unless a run failure is already latched.
 *  @return The number written (>= 0), or a negative status. */
PF_API int strategy_native_events_v1(pf_strategy_t s, uint64_t after_ordinal,
                                     pf_native_event_v1* out, int cap);

/** The host has read every event through @p through_ordinal —
 *  `native_acknowledge_events()`.
 *
 *  Under the Window event retention the kernel drops the acknowledged command
 *  events at the next script-bar boundary and keeps every event above the
 *  acknowledgement; the first call also marks the host as one that polls, so
 *  a polling host calls it from `on_run_begin` (0 is legal). A later, smaller
 *  acknowledgement never lowers an earlier one, one above the event high
 *  water acknowledges the high water, and outside a running run the call
 *  records nothing. The Full and Commands retentions keep the whole journal
 *  whatever is acknowledged.
 *  @return PF_NATIVE_OK, or a negative status for a bad handle. */
PF_API int strategy_native_acknowledge_events_v1(pf_strategy_t s, uint64_t through_ordinal);

/** Mark one point of the report, now — `mark_native_report_point()`.
 *
 *  Only under #PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS, from inside a
 *  callback of the running run. The kernel appends one equity point at the
 *  close of the bar the host is at, dated @p report_time_ms, and takes the
 *  run's drawdown and run-up there. It books no cash, places no order and
 *  adds no row to `pf_report_t::broker_state_hash`.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_STATE under any other policy or outside a
 *  running run, where nothing changes, or another negative status. */
PF_API int strategy_native_mark_report_point_v1(pf_strategy_t s, int64_t report_time_ms);

/** The oldest ordinal a read can still return — `native_event_window_start()`
 *  — written to @p out_first_ordinal: every command event at or above it is
 *  retained, and #strategy_native_events_v1 with an `after_ordinal` below it
 *  starts there. 1 while nothing was dropped.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_ARGUMENT for a NULL @p out_first_ordinal,
 *  or another negative status. */
PF_API int strategy_native_event_window_v1(pf_strategy_t s, uint64_t* out_first_ordinal);

/** How many events of @p kind the window let go before the host read them —
 *  `native_events_dropped()` — written to @p out_count: the explicit signal of
 *  a poller that fell behind. @p kind is #PF_NATIVE_EVENT_DRIVER_POINT,
 *  #PF_NATIVE_EVENT_ACCOUNT, or any command kind (every command kind answers
 *  the one command count). #PF_NATIVE_EVENT_RISK is a command kind: the
 *  kernel records a risk event as a command event (`NativeRiskEvent`, the
 *  last alternative of `native_order::CommandEvent`), so it answers the
 *  command count too. Commands count when the window retired them
 *  before the host acknowledged anything; driver points and account rows
 *  count whenever the retention does not keep them (WINDOW keeps neither,
 *  COMMANDS keeps account rows). 0 for every kind under FULL. Reset at each
 *  run begin.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_ARGUMENT for a NULL @p out_count,
 *  PF_NATIVE_E_TAG for a @p kind outside #pf_native_event_kind_t, or another
 *  negative status. */
PF_API int strategy_native_events_dropped_v1(pf_strategy_t s, uint32_t kind,
                                             uint64_t* out_count);

/** Read the run's lifecycle and typed failure into @p out.
 *
 *  @p out is an in/out size prefix: set `out->struct_size` to
 *  `sizeof(pf_native_state_v1)` before the call. */
PF_API int strategy_native_state_v1(pf_strategy_t s, pf_native_state_v1* out);

/** Declare this run's higher-timeframe series from inside `on_run_begin` —
 *  `declare_timeframe_subscriptions()`.
 *
 *  The list REPLACES the `subscriptions` staged by
 *  #strategy_configure_native_ext_v1; the kernel registers from the staged
 *  spec after the callback returns, so the run's continuation identity folds
 *  what actually ran. @p n may be 0 (with @p rows NULL), which declares no
 *  series at all.
 *  @return PF_NATIVE_OK when the list was staged. Each row is read first:
 *  PF_NATIVE_E_STRUCT for its `struct_size`, PF_NATIVE_E_ARGUMENT for a NULL
 *  `tf` or bad authoritative bars (and for a negative @p n or NULL @p rows),
 *  PF_NATIVE_E_TAG for a `lookahead` / `gaps` word outside its enumeration;
 *  then PF_NATIVE_E_STATE anywhere but inside `on_run_begin` and for a list this
 *  run's input timeframe would refuse — the same validation
 *  #strategy_configure_native_ext_v1 applies. A refusal stages nothing.
 *  #strategy_native_declare_subscriptions_ext_v1 also names which validation
 *  refused the list. */
PF_API int strategy_native_declare_subscriptions_v1(pf_strategy_t s,
                                                    const pf_native_subscription_v1* rows,
                                                    int n);

/** The same declaration, answered by name — `declare_timeframe_subscriptions_result()`.
 *
 *  The same call as #strategy_native_declare_subscriptions_v1 — same
 *  legality, same staging, same statuses — with the refusal's words written
 *  out, and with a series source per row, so a series declared here may be
 *  built from the auxiliary feed #strategy_native_declare_auxiliary_feed_v1
 *  staged. #strategy_native_declare_subscriptions_v1 stays exactly what it
 *  was: this call with @p sources, @p error and @p field NULL.
 *
 *  @param s        The host this run is driving.
 *  @param rows     @p n rows, borrowed for the call; NULL when @p n is 0.
 *  @param n        Row count (0 declares no series at all).
 *  @param sources  Optional: @p n #pf_native_series_source_t words, one per
 *                  row. NULL builds every series from the input.
 *  @param error    Optional; receives a #pf_native_spec_error_t whenever the
 *                  kernel judged the call: #PF_NATIVE_SPEC_ERROR_NONE when
 *                  staged, #PF_NATIVE_SPEC_ERROR_WRONG_PHASE outside
 *                  `on_run_begin`, else the first error the list's
 *                  validation found — the validation
 *                  #strategy_configure_native_ext_v1 applies.
 *  @param field    Optional; receives the #pf_native_spec_field_t beside it.
 *  @return PF_NATIVE_OK when the list was staged; PF_NATIVE_E_STATE for every
 *  refusal the kernel names in @p error, in which case nothing is staged;
 *  PF_NATIVE_E_ARGUMENT / E_STRUCT / E_TAG for a row the C layer refuses
 *  before the kernel sees the list, leaving @p error and @p field untouched.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_declare_subscriptions_ext_v1(pf_strategy_t s,
                                                        const pf_native_subscription_v1* rows,
                                                        int n, const uint32_t* sources,
                                                        uint32_t* error, uint32_t* field);

/** Declare, replace or withdraw this run's auxiliary finer feed from inside
 *  `on_run_begin` — `declare_auxiliary_feed_result()`.
 *
 *  The feed REPLACES the one staged by #strategy_configure_native_ext_v1's
 *  auxiliary tail, and the kernel registers from the staged spec after the
 *  callback returns. It is judged together with the series staged at that
 *  moment, so a host that declares both here declares the feed first and its
 *  feed-built series second (#strategy_native_declare_subscriptions_ext_v1).
 *
 *  @param s      The host this run is driving.
 *  @param tf     The feed's timeframe literal, or NULL to withdraw the staged
 *                feed (with @p n 0 and @p bars NULL).
 *  @param bars   @p n strictly increasing bars, copied; NULL when @p n is 0.
 *  @param n      Bar count.
 *  @param error  Optional; receives a #pf_native_spec_error_t whenever the
 *                kernel judged the call (#PF_NATIVE_SPEC_ERROR_NONE when
 *                staged, #PF_NATIVE_SPEC_ERROR_WRONG_PHASE outside
 *                `on_run_begin`).
 *  @param field  Optional; receives the #pf_native_spec_field_t beside it.
 *  @return PF_NATIVE_OK when the feed was staged or withdrawn;
 *  PF_NATIVE_E_STATE for every refusal the kernel names in @p error — a feed
 *  the input timeframe refuses, or a withdrawal that would strand a staged
 *  feed-built series — changing nothing; PF_NATIVE_E_ARGUMENT for a negative
 *  @p n, NULL @p bars with @p n > 0, or a withdrawal carrying bars, leaving
 *  @p error and @p field untouched.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_declare_auxiliary_feed_v1(pf_strategy_t s, const char* tf,
                                                     const pf_bar_t* bars, int32_t n,
                                                     uint32_t* error, uint32_t* field);

/** The bar so far — `current_partial_bar()`.
 *
 *  Open of the script bar's first modeled point, running high/low, close at
 *  the last path point the walk has consumed: the cursor itself at a discrete
 *  point (the open of the bar or of a sub-bar, a distribution sample, an
 *  observed print). For a fill inside a segment, `on_applied` and ORDER_FILL read
 *  a bar that still ends at the segment's origin: it never runs ahead of the
 *  cursor and does not hold the fill price. Volume is the activity consumed so far.
 *  Valid in the bar-open, applied, tick, sub-bar and recalculation callbacks.
 *  @return PF_NATIVE_OK when @p out was written, #PF_NATIVE_ABSENT outside a
 *  path walk — including in the bar's own close calculation, where the
 *  callback already holds the complete bar — leaving @p out untouched. */
PF_API int strategy_native_partial_bar_v1(pf_strategy_t s, pf_bar_t* out);

/** How many recalculations the kernel drove, and how many it suppressed
 *  because a point had spent its `max_recalculations_per_point` budget —
 *  `native_recalculation_count()` / `native_recalculations_skipped()`.
 *  Either pointer may be NULL. Observation only. */
PF_API int strategy_native_recalculations_v1(pf_strategy_t s, uint64_t* driven,
                                             uint64_t* skipped);

/** The trail projection of one live request — `trail_state()`.
 *
 *  @p incarnation names a request this run issued.
 *  @return PF_NATIVE_OK when @p out was written, #PF_NATIVE_ABSENT when the
 *  handle is not a live Trail request (unknown, finished, or another
 *  trigger), leaving @p out untouched. */
PF_API int strategy_native_trail_state_v1(pf_strategy_t s, uint64_t incarnation,
                                          pf_native_trail_state_v1* out);

/** The latest completed bucket of a declared subscription —
 *  `native_series_bar()`. @p subscription is the row's index in the
 *  `subscriptions` array #strategy_configure_native_ext_v1 was given (or the
 *  list #strategy_native_declare_subscriptions_v1 installed). Legal inside
 *  every callback, `on_timeframe_bar` included.
 *  @return PF_NATIVE_OK when @p out was written, #PF_NATIVE_ABSENT before the
 *  series' first delivery, for an unknown index, and on every input bar a
 *  #PF_NATIVE_GAPS_CLEAR series publishes nothing on — the empty that stands
 *  for na. */
PF_API int strategy_native_series_bar_v1(pf_strategy_t s, uint32_t subscription,
                                         pf_bar_t* out);

/** Read the delivered bucket's own calendar interval from inside
 *  #pf_native_callbacks_v1::on_timeframe_bar. The returned fields are exactly
 *  the C++ NativeTimeframeBarContext::interval; no interval is inferred from the
 *  delivered bar or its delivery timestamp. @p out is size-prefixed.
 *  @return PF_NATIVE_OK inside that callback, PF_NATIVE_E_STATE elsewhere,
 *  or PF_NATIVE_E_STRUCT / PF_NATIVE_E_ARGUMENT for an invalid output. */
PF_API int strategy_native_timeframe_bar_interval_v1(
    pf_strategy_t s, pf_native_timeframe_interval_v1* out);

/** The account's marked equity at @p mark — `native_marked_equity()`. */
PF_API int strategy_native_marked_equity_v1(pf_strategy_t s, double mark, double* out);

/** The price at which the marked equity falls below the run's maintenance
 *  requirement for the live position's side — `native_liquidation_price()`.
 *  @return PF_NATIVE_OK when @p out was written, #PF_NATIVE_ABSENT when the
 *  run declares no margin model, the side has no maintenance fraction, the
 *  book is flat, or no finite price solves the breach (a long at full
 *  maintenance); @p out is then written NaN. */
PF_API int strategy_native_liquidation_price_v1(pf_strategy_t s, double* out);

/** The units a kernel-sized request resolves to under this run's spec, as a
 *  pure query — `native_sized_units()`.
 *
 *  @p sized is a #PF_NATIVE_INTENT_SIZED request, read for its sizing block
 *  alone (side, basis and its value, reserve, grid policy): units =
 *  cash / (price * point_value * fx), the cash being the basis value or the
 *  fraction of @p equity, less a percent fee if `reserve_percent_fee` is 1,
 *  then cut by the grid policy. It is the very function the kernel
 *  sizes with, at acceptance and at the candidate, so a host that gates a
 *  command on its quantity reads the number here before it submits.
 *  Observation only: it moves and freezes nothing.
 *
 *  @param s       The host whose run spec sizes the request.
 *  @param sized   The #PF_NATIVE_INTENT_SIZED request to size, borrowed for
 *                 the call.
 *  @param price   The sizing price.
 *  @param equity  The marked equity an EQUITY_FRACTION basis is a share of.
 *  @param fx      The account rate the conversion divides by.
 *  @param units   Receives the units; NaN with #PF_NATIVE_ABSENT.
 *  @return PF_NATIVE_OK, #PF_NATIVE_ABSENT when the run is not configured or
 *  the basis is unresolvable there (non-positive money or denominator, a
 *  below-one-step quotient under a snapping grid), PF_NATIVE_E_ARGUMENT for a
 *  request that is not SIZED or a NULL pointer, or the request's own
 *  PF_NATIVE_E_STRUCT / PF_NATIVE_E_TAG.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_sized_units_v1(pf_strategy_t s, const pf_native_request_v1* sized,
                                          double price, double equity, double fx,
                                          double* units);

/** The run's generic risk ledger — `native_risk_state()`. Every field is its
 *  zero for a run that declares no risk block. */
PF_API int strategy_native_risk_state_v1(pf_strategy_t s, pf_native_risk_state_v1* out);

/** The whole economics of one margin call — what a C++ host's
 *  `on_native_margin_call` receives as `MarginCallEvent`.
 *
 *  @p ordinal is the call's event ordinal: the `ordinal` of the
 *  #pf_native_event_v1 #pf_native_callbacks_v1::on_margin_call is handed, or
 *  of a #PF_NATIVE_EVENT_MARGIN_CALL row #strategy_native_events_v1 returns.
 *  Legal inside `on_margin_call` and anywhere the event history is;
 *  observation only. After results are released, a history read refuses
 *  as in #strategy_native_events_v1.
 *
 *  @p out is an in/out size prefix: set `out->struct_size` to
 *  `sizeof(pf_native_margin_call_v1)` before the call. A caller with the old
 *  size, #PF_NATIVE_MARGIN_CALL_V1_BASE_SIZE, gets the old fields and nothing
 *  behind them is written.
 *  @return PF_NATIVE_OK when @p out was written, #PF_NATIVE_ABSENT when no
 *  margin call of this run has that ordinal (@p out untouched),
 *  PF_NATIVE_E_STRUCT for a mis-sized row, or another negative status.
 *
 *  Exercised by the fx-roll scenario of `tests/test_native_c_api.c`. */
PF_API int strategy_native_margin_call_v1(pf_strategy_t s, uint64_t ordinal,
                                          pf_native_margin_call_v1* out);

/** The run's continuation identity — `native_continuation_hash()`. Two runs
 *  driven the same way that folded the same declarations and the same inputs
 *  answer the same value; a batch and a stream over identical bars booking
 *  identical trades do NOT, because the driving mode is part of a
 *  continuation. It is the C spelling of the hash a stream resumes against,
 *  and the same reason the per-bar broker-state hash is per driving mode
 *  (`pineforge.h`, `strategy_set_broker_state_hash_recording`). */
PF_API int strategy_native_continuation_hash_v1(pf_strategy_t s, uint64_t* out);

/** Open a cohort roster for PF_NATIVE_OWNER_BIND_COHORT. */
PF_API int strategy_native_cohort_open_v1(pf_strategy_t s, uint64_t* cohort);

/** Enrol a live request into a cohort roster. */
PF_API int strategy_native_cohort_add_v1(pf_strategy_t s, uint64_t cohort,
                                         uint64_t incarnation);

/** Remove a request from a cohort roster. */
PF_API int strategy_native_cohort_remove_v1(pf_strategy_t s, uint64_t cohort,
                                            uint64_t incarnation);

/** Configure a native run from the v1 specification plus the extension.
 *
 *  Use this INSTEAD of #strategy_configure_native_v1, not after it: the
 *  kernel configures a host exactly once and refuses (and fails) a second
 *  attempt, so this call takes both halves and applies them together.
 *  @p base is the same #pf_native_run_spec_v1 the other entry point takes.
 *
 *  Refuses without mutation — the handle stays usable — for an
 *  already-configured handle, a mis-sized struct, an unknown enumerator, or a
 *  specification the kernel's own validation rejects, which answers
 *  PF_NATIVE_E_ARGUMENT: the call validates the whole specification before it
 *  configures, so a rejected one leaves the handle Unconfigured.
 *  @return PF_NATIVE_OK, or a negative status. */
PF_API int strategy_configure_native_ext_v1(pf_strategy_t s,
                                            const pf_native_run_spec_v1* base,
                                            const pf_native_run_spec_ext_v1* ext);

/** The typed spelling of #strategy_configure_native_ext_v1: the same inputs,
 *  plus @p error / @p field, which receive the kernel's
 *  #pf_native_spec_error_t / #pf_native_spec_field_t pair once the call's
 *  phase or its specification has been judged.
 *
 *  Whether either out-parameter is non-NULL decides which handles it accepts:
 *  - both NULL: it is exactly #strategy_configure_native_ext_v1. Only an
 *    Unconfigured handle is configured; every other phase answers
 *    #PF_NATIVE_E_STATE without mutation.
 *  - either non-NULL: it also configures the next run of a Completed handle,
 *    or of one Failed by a cooperative abort (#PF_NATIVE_FAILURE_ABORTED), as
 *    #strategy_configure_native_v1 reuses a host. A Ready or Running handle,
 *    and a handle Failed by anything but an abort, answer #PF_NATIVE_E_STATE
 *    with #PF_NATIVE_SPEC_ERROR_WRONG_PHASE / #PF_NATIVE_SPEC_FIELD_NONE,
 *    without mutation. A call from a C hook frame is refused the same way,
 *    including `on_hash_extension` during a hash read of a Completed host.
 *
 *  On an accepted handle the specification is validated before the kernel
 *  sees it: a refused value answers #PF_NATIVE_E_ARGUMENT with its pair and
 *  leaves the handle as it was. A reuse whose session key is not the one the
 *  handle's runs are bound to, or whose run number does not exceed the highest
 *  one the handle has run, answers #PF_NATIVE_E_ARGUMENT with
 *  #PF_NATIVE_SPEC_ERROR_SESSION_KEY_CHANGED_ON_REUSE /
 *  #PF_NATIVE_SPEC_FIELD_SESSION_KEY or
 *  #PF_NATIVE_SPEC_ERROR_RUN_NUMBER_NOT_ABOVE_CONSUMED_HIGH_WATER /
 *  #PF_NATIVE_SPEC_FIELD_RUN_NUMBER. That refusal latches a Completed handle
 *  Failed with #PF_NATIVE_FAILURE_CONTRACT, which no configure call accepts
 *  again; an aborted handle keeps its abort and may be configured again.
 *  #PF_NATIVE_OK writes NONE / NONE and leaves the handle Ready.
 *
 *  C-layer shape refusals leave both out-parameters untouched: a NULL handle
 *  (#PF_NATIVE_E_HANDLE); NULL @p base, @p ext, or required string member;
 *  a negative auxiliary count or a NULL subscription timeframe
 *  (#PF_NATIVE_E_ARGUMENT); a mis-sized struct (#PF_NATIVE_E_STRUCT); or an
 *  unknown enumerator on an accepted handle (#PF_NATIVE_E_TAG).
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_configure_native_ext_result_v1(
    pf_strategy_t s, const pf_native_run_spec_v1* base,
    const pf_native_run_spec_ext_v1* ext, uint32_t* error, uint32_t* field);

/** Append later bars to the run's declared auxiliary feed on a realtime
 *  stream (`NativeStrategyHost::append_auxiliary_bars`).
 *
 *  Legal between stream inputs, after #strategy_stream_begin, on a host whose
 *  specification declared PF_NATIVE_SPEC_EXT_AUXILIARY_FEED. The bars are
 *  copied, join the feed behind every bar it holds, and ride on the next
 *  pushed bar whose period they opened before — the routing a batch of the
 *  same bars applies. @p n of 0 is accepted and appends nothing.
 *
 *  Refused without mutation, the handle staying usable, for bars that are out
 *  of order or not after the feed's last bar, a bar with invalid OHLCV, a bar
 *  that opened inside an input period already accepted, a host that declared
 *  no feed, and a run that is not realtime: PF_NATIVE_E_STATE, the reason
 *  readable with #strategy_get_last_error and, by name, from
 *  #strategy_native_append_auxiliary_bars_ext_v1. A call from inside a callback fails the
 *  run, as every reentrant stream input does.
 *  @return PF_NATIVE_OK, or a negative status. */
PF_API int strategy_native_append_auxiliary_bars_v1(pf_strategy_t s, const pf_bar_t* bars,
                                                    int32_t n);

/** The same append, answered by name — `append_auxiliary_bars_result()`.
 *
 *  The same call as #strategy_native_append_auxiliary_bars_v1 — same
 *  legality, same appended bars, same statuses, the same latched contract
 *  failure for a call from inside a callback — with the refusal written out.
 *  #strategy_native_append_auxiliary_bars_v1 stays this call with both
 *  out-parameters NULL.
 *
 *  @param s      The host this run is driving.
 *  @param bars   @p n bars, strictly increasing and after the feed's last
 *                bar, copied; NULL when @p n is 0.
 *  @param n      Bar count; 0 appends nothing.
 *  @param error  Optional; receives a #pf_native_append_error_t whenever the
 *                kernel judged the call (#PF_NATIVE_APPEND_ERROR_NONE when
 *                appended).
 *  @param index  Optional; receives the bar OF THIS CALL the refusal stopped
 *                on, 0 for a refusal that is not about one bar and for an
 *                applied append.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_STATE for every refusal the kernel names
 *  in @p error, or PF_NATIVE_E_ARGUMENT for a negative @p n or NULL @p bars
 *  with @p n > 0, which the C layer refuses itself, leaving both
 *  out-parameters untouched.
 *
 *  Exercised by `tests/test_native_c_api.c`. */
PF_API int strategy_native_append_auxiliary_bars_ext_v1(pf_strategy_t s, const pf_bar_t* bars,
                                                        int32_t n, uint32_t* error,
                                                        int32_t* index);

/** Declare where the fill that opened a lot sits on its entry bar —
 *  `declare_opened_lot_entry_bar_mask()`, the entry-side half of the
 *  excursion capability #pf_native_callbacks_v1::on_lot_excursion owns
 *  (RULING A48).
 *
 *  The host says only WHERE its fill sat. The kernel walks @p entry_bar's
 *  modeled path in the run's own leg order, the one its matcher walks —
 *  #pf_native_run_spec_ext_v1::path_order when HIGH_FIRST or LOW_FIRST, and
 *  under AUTO the high first when |high - open| < |open - low|, the low first
 *  otherwise — finds where a price is first touched on it, and sets the
 *  two entry-bar masks of every open lot booked under @p entry_incarnation:
 *  the ends of the bar the path had already reached before that lot's own
 *  price. They come back on the lot's closing facts,
 *  #pf_native_lot_excursion_v1::entry_bar_high_masked and
 *  `entry_bar_low_masked`. A fill the path never reaches leaves the lot as
 *  it was, and so does an incarnation that booked no open lot. The masks are
 *  durable lot state, folded into the broker-state hash.
 *
 *  Legal inside `on_applied` alone — the frame in which a host learns that a
 *  fill opened a lot (#pf_native_applied_v1::opened_lot_incarnation) — and
 *  refused with PF_NATIVE_E_STATE everywhere else, changing nothing.
 *
 *  @param s                  The host this run is driving, from #strategy_create.
 *  @param entry_incarnation  The request whose fill opened the lot.
 *  @param entry_bar          The whole bar the fill sat on; borrowed.
 *  @param fill_point         #pf_native_opened_lot_fill_point_t.
 *  @return PF_NATIVE_OK, PF_NATIVE_E_ARGUMENT for a NULL @p entry_bar,
 *  PF_NATIVE_E_TAG for a fill point outside the enumeration,
 *  PF_NATIVE_E_STATE outside `on_applied`, or another negative status. */
PF_API int strategy_native_declare_opened_lot_entry_bar_mask_v1(pf_strategy_t s,
                                                                uint64_t entry_incarnation,
                                                                const pf_bar_t* entry_bar,
                                                                uint32_t fill_point);

/** @} */ /* end of pf_native_c_api */

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* PINEFORGE_NATIVE_C_API_H */
