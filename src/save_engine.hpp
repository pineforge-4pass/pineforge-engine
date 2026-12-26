#pragma once
// What the engine keeps of a run beside its orders: the position with its lots, the
// trades and their sums, the bars in the making, the clock of the driver and the
// report so far.
//
// What a member is worked out from, or who gives it to a new run, stands beside
// each one that does not come back. "The start" is the start of the run into which
// a state is loaded: it takes the settings and the first bar of the history.
#include "native_execution_consumer.hpp"

#include <pineforge/save/value.hpp>

#include <cstddef>
#include <string>

namespace pineforge::save {

PF_SAVED(Bar, open, high, low, close, volume, timestamp);
// A point of the curve is a type of the C interface.
template<>
struct Kind<pf_equity_point_t> {
    static_assert(sizeof(pf_equity_point_t) == 3 * sizeof(double), "it has these three members");
    static void write(Writer& out, const pf_equity_point_t& point) {
        save::write(out, point.time_ms);
        save::write(out, point.equity);
        save::write(out, point.open_profit);
    }
    static void read(Reader& in, pf_equity_point_t& point) {
        save::read(in, point.time_ms);
        save::read(in, point.equity);
        save::read(in, point.open_profit);
    }
};

PF_SAVED(native_calendar::NativeInterval, open_ms, eligible_open_ms, last_traded_close_ms, next_period_open_ms,
         next_input_open_ms);
PF_SAVED(native_calendar::IntervalStretch, interval, from_ms, through_ms, length_ms, ahead_ms);
PF_SAVED(native_calendar::EarlyDay, first, second, close);
PF_SAVED(NativeCoordinate, ordinal, interval_index, input_interval_index, open_ms, eligible_open_ms,
         last_traded_close_ms, next_period_open_ms, next_input_open_ms, effective_time_ms, source_price_time_ms,
         provenance, path_phase, completion, distribution_point);
PF_SAVED(NativeDriverPoint, coordinate, raw_price, sequence, matching, excursion);
PF_SAVED(NativeDriverStatistics, intrabar_path_enabled, sub_bars_per_script_bar, samples_per_sub_bar,
         sub_bars_processed, sample_ticks_processed);
PF_SAVED(NativeDecisionContext, coordinate, decision_floor_ms, input_interval, script_interval, sub_index, sub_count,
         is_terminal_sub_bar, in_session, opens_session_day, closes_session_day, closes_session_day_open_ended,
         sub_bar_open_ms, script_bar_open_ms, driver_statistics);
PF_SAVED(NativeCurrentPointView, decision, price, quote_kind, quote_origin_ordinal);
PF_SAVED(NativeInputContext, input_interval, script_interval, input_index, completes_script_interval);
PF_SAVED(NativeTickContext, decision, sequence);
PF_SAVED(NativeAccountObservation, ordinal, effective_time_ms, marked_equity, realized_balance, signed_units);

PF_SAVED(PyramidEntry, price, time, qty, entry_id, entry_bar_index, entry_comment, max_runup, max_drawdown,
         skip_entry_bar_high, skip_entry_bar_low, entry_commission_account, entry_incarnation, sampled_max_runup_pct,
         sampled_max_drawdown_pct, closes_before_entry, entry_commission_paid, entry_commission_count,
         entry_commission_booked, uncounted, entry_commission_size);
PF_SAVED_BY_HAND(detail::LotBook, lots_);
PF_SAVED_NONE(detail::LotBook, "prices that a lot has still to look at: whoever saves the lots reads them, and so they look",
              waiting_, step_, is_long_, waits_);
PF_SAVED_NOT(detail::LotBook, seen_, "only spares looks; the first one behind a load starts it anew");
PF_SAVED(Trade, entry_time, exit_time, entry_price, exit_price, qty, pnl, pnl_pct, is_long, entry_bar_index,
         exit_bar_index, entry_id, entry_comment, exit_comment, exit_id, exit_from_bracket, max_runup, max_drawdown,
         commission, entry_incarnation, open_at_end, close_cause, sampled_max_runup_pct, sampled_max_drawdown_pct,
         exit_intent, entry_commission, exit_commission, cumulative_pnl, closes_before_entry);
PF_SAVED(StreamOrderAction, sequence, timestamp_ms, bar_index, is_entry, is_long, quantity, price, order_id, comment,
         entry_incarnation, closed_trade_index);
PF_SAVED(metrics::FirstFill, price, point_value, fx, step, tick, unit);

PF_SAVED(metrics::EquityReturnSummary, count, sum);
PF_SAVED(metrics::EquityFoldSnapshot, point_count, observation_count, bars_in_market, first, last, max_drawdown,
         max_drawdown_pct, max_runup, max_runup_pct, bar_returns, month_returns, point_witness);
PF_SAVED_NOT(metrics::EquityFoldSnapshot, nonfinite_field, "a text of the program; a run with one is not saved");
PF_SAVED(metrics::fold_detail::ReturnSequence, have_point, have_previous_month, current_key, current_month_end,
         previous_month_end);
PF_SAVED(metrics::fold_detail::FirstPrefix, values, returns, peak, trough);
PF_SAVED(metrics::EquityMetricsFold, prefix_, held_, held_key_, held_observation_, held_exposed_, have_held_);

PF_SAVED(report_sequence::SequenceWitness, count, digest);
PF_SAVED(report_sequence::OptionalSequenceSummary, hashes, traces, rows, events);

// How bars are put together follows from the settings. Only the bar in the making
// and the last one that was made come back.
PF_SAVED(TimeframeAggregator, current_bar_, observed_first_ms_, last_completed_bar_, sub_bar_count_,
         current_emitted_complete_);
PF_SAVED_NOT(TimeframeAggregator, mode_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, ratio_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, cal_period_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, target_seconds_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, input_seconds_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, anchor_tz_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, anchor_session_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, calendar_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeAggregator, cell_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeAggregator, periods_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeAggregator, native_stamps_, "from the start: the days of an installed feed");
PF_SAVED_NOT(TimeframeAggregator, native_group_open_, "from the start: the days of an installed feed");
PF_SAVED_NOT(TimeframeAggregator, native_last_bound_, "from the start: the days of an installed feed");
PF_SAVED_NOT(TimeframeAggregator, native_source_, "from the start: the days of an installed feed");
PF_SAVED_NOT(TimeframeAggregator, native_evenings_, "from the start: the days of an installed feed");
PF_SAVED_NOT(TimeframeAggregator, native_late_opens_, "from the start: the days of an installed feed");
PF_SAVED_NOT(TimeframeAggregator, early_close_completes_, "from the start; that of a request comes with the request");
PF_SAVED_NOT(TimeframeAggregator, hours_end_bars_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, row_stamps_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, days_by_own_date_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, days_laid_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, prints_apart_, "from the start");
PF_SAVED_NOT(TimeframeAggregator, days_meet_, "asked again, of the hours");
PF_SAVED_NOT(TimeframeAggregator, own_periods_, "from the start: the bars of an installed feed");
PF_SAVED_NOT(TimeframeAggregator, all_on_file_, "from the start, together with own_periods_");
PF_SAVED_NOT(TimeframeAggregator, cut_days_, "from the start: the days of an installed feed");
PF_SAVED_NOT(TimeframeAggregator, week_count_, "from the start");

template<>
struct Kind<detail::LotBook> : ListKind<detail::LotBook> {};

// The inside of these three is known where their functions stand: engine_orders.cpp,
// native_order.cpp and native_execution_consumer.cpp include the bodies.
template<>
struct Kind<detail::NativeExecutionWindows> {
    static void write(Writer& out, const detail::NativeExecutionWindows& windows);
    static void read(Reader& in, detail::NativeExecutionWindows& windows);
};
template<>
struct Kind<TradeLedger> {
    static void write(Writer& out, const TradeLedger& trades);
    static void read(Reader& in, TradeLedger& trades);
};
template<>
struct Kind<native_order::WorkingRequestCore> {
    static void write(Writer& out, const native_order::WorkingRequestCore& core);
    static void read(Reader& in, native_order::WorkingRequestCore& core);
};

PF_SAVED_BY_HAND(detail::StreamActions, state_, count_);
template<>
struct Kind<detail::StreamActions> {
    static void write(Writer& out, const detail::StreamActions& actions) {
        out.count(actions.size());
        for (std::size_t i = 0; i < actions.size(); ++i) {
            const StreamOrderAction action = actions.at(i);
            save::write(out, action);
        }
    }
    static void read(Reader& in, detail::StreamActions& actions) {
        actions.clear();
        for (std::size_t left = in.count(); left; --left) {
            StreamOrderAction action;
            save::read(in, action);
            actions.push_back(action);
        }
    }
};

// The rows that a report shows for the open lots, as the last calculation left them.
// The bodies stand in engine_report.cpp, where the marks of the lots are known.
PF_SAVED(OpenReportRowSource, present_, was_long_, counted_, interval_index_, mark_price_, mark_time_ms_,
         entry_fees_, account_fx_, count_, pnl_);
PF_SAVED_BY_HAND(OpenReportRowSource, excursions_);
PF_SAVED_NOT(OpenReportRowSource, owner_, "from the start");
PF_SAVED_NOT(OpenReportRowSource, materialized_, "the rows that somebody read last");
PF_SAVED_NOT(OpenReportRowSource, synthetic_, "rows that a caller made; a run makes none");
PF_SAVED_NOT(OpenReportRowSource, view_bytes_, "the memory rule of the run");
void write_open_rows(Writer& out, const OpenReportRowSource& rows);
void read_open_rows(Reader& in, OpenReportRowSource& rows, const std::string& directory);

PF_SAVED(StrategyOutputs::OutputEvent, sequence, output_index, bar_index, bar_open_ms, bar_close_ms, ordinal_in_bar,
         phase, confirmed, value, message_hash64, has_message, message);
PF_SAVED(metrics::EquityExtremes, runup, drawdown, runup_pct, drawdown_pct);
PF_SAVED(StrategyReport::TakenPoints, best, low, peak);
PF_SAVED_NOT(StrategyReport::TakenPoints, waiting, "0: a save takes the points in first");
PF_SAVED_NOT(StrategyReport::TakenPoints, closes, "none: a save takes the closes that wait in first");

// The host has all of these from its parts.
PF_SAVED(NativeStrategyHost, position_side_, position_entry_price_, position_entry_time_, position_qty_,
         position_entry_count_, position_open_bar_, position_cycle_seq_, next_position_cycle_seq_, pyramid_entries_,
         open_entry_fee_total_, account_currency_fx_broker_rate_, current_bar_,
         bar_index_, next_order_incarnation_, trades_, net_profit_sum_, gross_profit_sum_, gross_loss_sum_, taken_,
         bars_in_market_, first_bar_open_, max_contracts_held_all_, max_contracts_held_long_,
         max_contracts_held_short_, summary_equity_fold_, window_low_, window_peak_, last_script_continuation_hash_,
         last_script_continuation_valid_, broker_fill_event_seq_, prev_bar_timestamp_,
         stream_phase_, stream_warmup_mode_, stream_observe_actions_, stream_action_sequence_, stream_order_actions_,
         diag_native_security_substitutions_, diag_native_security_misses_, diag_input_bars_processed_,
         diag_script_bars_processed_, diag_magnifier_sub_bars_processed_, diag_magnifier_sample_ticks_processed_,
         diag_script_tf_ratio_, diag_needs_aggregation_, sequence_witness_, sequence_hash_folded_,
         sequence_hash_folded_leaf_, sequence_row_folded_, output_row_witness_base_, output_event_row_witness_);
PF_SAVED_NONE(NativeStrategyHost, "a view: the number is worked out when somebody reads it", win_trades_count_,
              loss_trades_count_, eventrades_count_, max_equity_, min_equity_, max_drawdown_, max_runup_,
              max_drawdown_pct_, max_runup_pct_);
PF_SAVED_BY_HAND(NativeStrategyHost, equity_curve_, broker_state_hashes_, report_sink_state_, output_series_,
                 output_open_ms_, output_close_ms_, output_events_, output_sequence_, output_row_seq_base_,
                 output_cleared_sequence_, output_ordinals_, output_constants_, output_constant_written_,
                 range_end_trades_, security_eval_states_);
PF_SAVED_BY_HAND(EquityCurve, points_);
PF_SAVED_NOT(EquityCurve, owes_, "none: a save has the points put into the list first");
PF_NEVER_SAVED(StrategyOutputs::RecordedEvents::State, "where the events lie; each comes back by append()");
PF_SAVED_BY_HAND(StrategyOutputs::RecordedEvents, state, count);
PF_SAVED_BY_HAND(StrategyReport::ReportSinkState, selected_released_extremes);
PF_SAVED_NONE(StrategyReport::ReportSinkState, "a run that writes its report into a file is not saved yet", enabled,
              trade_history_streamable, blocks, more, trade_totals_fd, path, run_id, scratch_dir, fd, fd_device,
              fd_inode, fd_identity_valid, active_calls, stream_calls, writer, equity_scratch, equity_tail_stored,
              receipt, summary, equity_prefix, output_base, selected_equity_stream);
PF_SAVED_NOT(NativeStrategyHost, initial_capital_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, commission_type_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, commission_value_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, qty_step_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, account_currency_fx_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, account_currency_fx_timestamps_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, account_currency_fx_rates_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, account_currency_fx_scalar_supplied_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, trade_start_time_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, syminfo_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, supplied_symbol_facts_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, path_order_mode_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, chart_timezone_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, inputs_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, syminfo_metadata_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, broker_state_hash_recording_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, pending_equity_report_mode_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, active_equity_report_mode_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, summary_equity_snapshot_, "worked out for whoever reads a report");
PF_SAVED_NOT(NativeStrategyHost, summary_equity_snapshot_valid_, "worked out for whoever reads a report");
PF_SAVED_NOT(NativeStrategyHost, summary_equity_ratios_ready_, "worked out for whoever reads a report");
PF_SAVED_NOT(NativeStrategyHost, summary_equity_ratios_, "worked out for whoever reads a report");
PF_SAVED_NOT(NativeStrategyHost, metrics_streaming_, "for the report of a run over a history alone");
PF_SAVED_NOT(NativeStrategyHost, lot_excursion_hook_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, bar_time_memo_ts_, "the last answer of the clock, kept to spare a question");
PF_SAVED_NOT(NativeStrategyHost, bar_time_memo_, "the last answer of the clock, kept to spare a question");
PF_SAVED_NOT(NativeStrategyHost, bar_magnifier_enabled_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, magnifier_volume_weighted_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, input_tf_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, script_tf_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, script_tf_seconds_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, security_input_tf_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, native_security_feeds_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, native_security_feeds_changed_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, chart_day_partition_, "worked out of the history and the calendar again");
PF_SAVED_NOT(NativeStrategyHost, daily_stamp_calendar_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, trace_enabled_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, trace_buffer_, "a run with a trace is not saved yet");
PF_SAVED_NOT(NativeStrategyHost, trace_names_, "a run with a trace is not saved yet");
PF_SAVED_NOT(NativeStrategyHost, trace_name_index_, "a run with a trace is not saved yet");
PF_SAVED_NOT(NativeStrategyHost, last_run_status_, "from the start; a run that was stopped is not saved");
PF_SAVED_NOT(NativeStrategyHost, abort_requested_, "from the start; a run that was stopped is not saved");
PF_SAVED_NOT(NativeStrategyHost, last_error_, "from the start; a run that has failed is not saved");
PF_SAVED_NOT(NativeStrategyHost, execution_consumer_slot_, "the driver, which has a part of its own");
PF_SAVED_NOT(NativeStrategyHost, outputs_enabled_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, outputs_slots_, "from the script");
PF_SAVED_NOT(NativeStrategyHost, outputs_count_, "from the script");
PF_SAVED_NOT(NativeStrategyHost, outputs_constants_, "from the script");
PF_SAVED_NOT(NativeStrategyHost, outputs_declared_, "from the script");
PF_SAVED_NOT(NativeStrategyHost, output_run_begun_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, native_quantity_tolerance_, "from the start");
PF_SAVED_NOT(NativeStrategyHost, scratch_table_config_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, scratch_table_run_, "the memory of the run");
PF_SAVED_NOT(NativeStrategyHost, report_mode_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, optional_report_mode_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, max_output_series_, "a setting");
PF_SAVED_NOT(NativeStrategyHost, runtime_contexts_, "the host of the script brings them back, with its other requests");

using Driver = NativeExecutionConsumer;
PF_SAVED(Driver::ScriptBucket, key, interval, agg, has_data, first_open_ms, first_source_time_ms, latest_close_ms,
         script_index, first_index, last_index, sealed, modeled_ohlc);
PF_SAVED(Driver::TickVolume, units, sum, compensation, divisor, decimal_places, exact);
PF_SAVED(Driver::AppendDigest, h, count);
PF_SAVED(Driver::ClosedTradePrefix, base, rows_digest, source_gains, source_losses, pnl);
PF_SAVED(Driver::LateRows, at_closes, at_breaks, held, told_ms);
PF_SAVED_NOT(Driver::LateRows, joins, "from the start");

PF_SAVED(Driver, requests_, next_timeline_ordinal_, decision_floor_ms_, has_floor_, day_labels_, early_days_,
         batch_script_tail_, input_mode_, next_interval_index_, next_script_index_, current_input_open_, last_accepted_input_,
         last_tick_sequence_, has_tick_sequence_, uneven_lots_, script_, subscription_warmup_inputs_,
         auxiliary_appended_, auxiliary_appended_digest_, pumped_last_index_, pumped_last_label_,
         forming_tick_volume_, partial_tick_volume_, forming_, has_forming_, last_price_, has_last_price_, last_print_time_ms_,
         stream_marks_, has_stream_marks_, driver_log_, account_log_, last_driver_ordinal_, last_account_ordinal_,
         driver_mark_count_, input_callback_context_, input_callback_bar_, tick_callback_context_,
         tick_callback_bar_, driver_statistics_, events_acknowledged_, acknowledged_through_, group_receipts_,
         cohort_receipts_, closed_rows_digest_, closed_rows_digested_, closed_rows_final_, closed_row_prefix_,
         closed_trade_prefix_, closed_trade_seal_bar_, precommit_digest_, partial_, partial_has_, calculating_bar_,
         calculating_bar_has_, partial_script_open_ms_,
         point_epoch_, recalc_epoch_, recalc_epoch_count_, recalculations_, recalculations_skipped_, issued_ranges_,
         time_said_, told_ms_, inside_day_, shown_evening_, late_rows_);
PF_SAVED_BY_HAND(Driver, state_, current_frame_, active_bar_views_, orders_, clock_);
PF_SAVED_BY_HAND(Driver::RunClock, input); // of a run that takes the labels of its bars as they stand
PF_SAVED_NONE(Driver::RunClock, "answers of the calendar that are kept to spare a question", script, script_before,
              traded_from_ms, traded_until_ms, asked, spare);
PF_SAVED_BY_HAND(Driver::FrameSlot, own_, frame_);
PF_SAVED_BY_HAND(Driver::CurrentExecutionFrame, point, acceptance_cutoff);
PF_SAVED_NOT(Driver::CurrentExecutionFrame, held, "a run is saved while no frame is held");
PF_SAVED_BY_HAND(Driver::BarViewBinding, chart_labels, chart_only);
PF_SAVED_NONE(Driver::BarViewBinding, "from the start: the series and the days that a host has lent", descriptors,
              slots, trading_days, days_across_bars, lower_path, lower_segment, lower_count);
// The driver's own orders. A run that has one is refused, so only its money and its limits
// have moved.
PF_NEVER_SAVED(NativeOrderLink::Desk, "the machine that it is made from is saved; it adds nothing of the run");
PF_SAVED_BY_HAND(NativeOrderLink, machine_, account_, limits_);
PF_SAVED_NOT(NativeOrderLink, spared_, "only spares a look at the limits, and a load forgets it");
PF_SAVED_NONE(NativeOrderLink, "from the start: the rules of the run", market_, lowers_, smaller_bars_, touch_,
              money_at_call_, market_on_the_way_, way_on_from_distance_, tolerance_, own_, queue_);
PF_SAVED_NONE(NativeOrderLink, "of orders that a program sends; a run with these is refused", lost_, rosters_,
              rosters_of_, rosters_due_, rosters_of_due_, listed_, latest_decision_, activations_);
PF_SAVED_NONE(NativeOrderLink, "where the way over a bar stands for such orders; the next bar begins it anew",
              before_crossed_, last_opening_, arrived_, first_turn_, begun_, back_);
PF_SAVED_NOT(NativeOrderLink, closed_, "nothing between two inputs");
PF_SAVED_NOT(NativeOrderLink, fx_, "the driver gives it anew ahead of each use");
PF_SAVED_NOT(NativeOrderLink, sized_, "only spares counting one size twice");
PF_SAVED_NOT(NativeOrderLink, looks_, "a count of work that tests read");
PF_SAVED_NOT(Driver, run_cache_diagnostics_, "counts of work");
PF_SAVED_NOT(Driver, run_warnings_unavailable_, "the warnings of a run, which a load gives out again");
PF_SAVED_NOT(Driver, list_limits_, "a setting");
PF_SAVED_NOT(Driver, run_failure_, "a run that has failed is not saved");
PF_SAVED_NOT(Driver, setup_failure_pending_, "a run that has failed is not saved");
PF_SAVED_NOT(Driver, script_period_, "counted again over the history");
PF_SAVED_NOT(Driver, left_out_dates_, "from the start");
PF_SAVED_NOT(Driver, downcast_host_, "from the start");
PF_SAVED_NOT(Driver, running_spec_, "from the start");
PF_SAVED_NOT(Driver, running_undetected_, "from the start");
PF_SAVED_NOT(Driver, running_tolerant_labels_, "from the start");
PF_SAVED_NOT(Driver, running_raw_labels_, "from the start");
PF_SAVED_NOT(Driver, fill_asks_, "from the start");
PF_SAVED_NOT(Driver, cache_policy_config_, "a setting");
PF_SAVED_NOT(Driver, cache_policy_run_, "a setting");
PF_SAVED_NOT(Driver, trade_cache_config_, "a setting");
PF_SAVED_NOT(Driver, trade_cache_run_, "a setting");
PF_SAVED_NOT(Driver, attempt_, "a setting, and the files of the report, whose rows the engine's part holds");
PF_SAVED_NOT(Driver, link_config_, "a setting");
PF_SAVED_NOT(Driver, link_run_, "a setting");
PF_SAVED_NOT(Driver, scratch_io_policy_config_, "a setting");
PF_SAVED_NOT(Driver, scratch_io_policy_attempt_, "a setting");
PF_SAVED_NOT(Driver, scratch_io_policy_run_, "a setting");
PF_SAVED_NOT(Driver, cache_policy_preparing_, "nothing between two inputs");
PF_SAVED_NOT(Driver, consumed_high_water_, "from the start");
PF_SAVED_NOT(Driver, rows_current_, "from the start");
PF_SAVED_NOT(Driver, batch_current_, "from the start");
PF_SAVED_NOT(Driver, in_attempt_call_, "nothing between two inputs");
PF_SAVED_NOT(Driver, bound_session_key_, "from the start");
PF_SAVED_NOT(Driver, calendar_, "from the start");
PF_SAVED_NOT(Driver, input_tf_, "from the start");
PF_SAVED_NOT(Driver, script_tf_, "from the start");
PF_SAVED_NOT(Driver, intrabar_tf_, "from the start");
PF_SAVED_NOT(Driver, pairing_, "from the start");
PF_SAVED_NOT(Driver, pending_bar_views_, "a setting of the next run");
PF_SAVED_NOT(Driver, bound_bar_components_, "from the start");
PF_SAVED_NOT(Driver, detached_bar_views_, "from the start");
PF_SAVED_NOT(Driver, staged_fx_curve_, "a setting");
PF_SAVED_NOT(Driver, staged_ingress_fx_, "a setting");
PF_SAVED_NOT(Driver, in_callback_, "nothing between two inputs");
PF_SAVED_NOT(Driver, callback_phase_, "nothing between two inputs");
PF_SAVED_NOT(Driver, preparing_begin_, "nothing between two inputs");
PF_SAVED_NOT(Driver, projection_deferred_, "nothing between two inputs");
PF_SAVED_NOT(Driver, consuming_request_, "nothing between two inputs");
PF_SAVED_NOT(Driver, draining_notifications_, "nothing between two inputs");
PF_SAVED_NOT(Driver, watch_, "nothing between two inputs");
PF_SAVED_NOT(Driver, walk_, "nothing between two inputs");
PF_SAVED_NOT(Driver, published_point_, "nothing between two inputs");
PF_SAVED_NOT(Driver, heard_at_, "nothing between two inputs");
PF_SAVED_NOT(Driver, called_, "nothing between two inputs");
PF_SAVED_NOT(Driver, passed_plain_, "only the bars of a history are asked for it, each behind the one before");
PF_SAVED_NOT(Driver, applied_notifications_, "nothing between two inputs");
PF_SAVED_NOT(Driver, notification_head_, "nothing between two inputs");
PF_SAVED_NOT(Driver, fill_passed_, "nothing between two inputs");
PF_SAVED_NOT(Driver, passed_fill_, "nothing between two inputs");
PF_SAVED_NOT(Driver, processing_input_, "nothing between two inputs");
PF_SAVED_NOT(Driver, subscriptions_, "a program with series of other timeframes is not saved yet");
PF_SAVED_NOT(Driver, subscription_input_bars_, "nothing between two inputs");
PF_SAVED_NOT(Driver, subscription_input_n_, "nothing between two inputs");
PF_SAVED_NOT(Driver, subscription_states_base_, "from the start");
PF_SAVED_NOT(Driver, auxiliary_tf_, "from the start");
PF_SAVED_NOT(Driver, wiring_subscriptions_, "nothing between two inputs");
PF_SAVED_NOT(Driver, in_run_begin_, "nothing between two inputs");
PF_SAVED_NOT(Driver, begin_bars_, "nothing between two inputs");
PF_SAVED_NOT(Driver, begin_n_, "nothing between two inputs");
PF_SAVED_NOT(Driver, begin_is_stream_, "nothing between two inputs");
PF_SAVED_NOT(Driver, run_is_stream_, "from the start");
PF_SAVED_NOT(Driver, hours_alone_, "from the start");
PF_SAVED_NOT(Driver, inside_until_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(Driver, left_out_, "from the start");
PF_SAVED_NOT(Driver, load_bars_, "nothing between two inputs");
PF_SAVED_NOT(Driver, load_n_, "nothing between two inputs");
PF_SAVED_NOT(Driver, dated_unit_, "from the start");
PF_SAVED_NOT(Driver, row_stamps_, "from the start, which reads the whole history of a load");
PF_SAVED_NOT(Driver, closes_in_question_, "from the start, which reads the whole history of a load");
PF_SAVED_NOT(Driver, dated_rows_, "the begin alone reads them, and a load dates its history anew");
PF_SAVED_NOT(Driver, untold_closes_, "from the start, which reads the whole history of a load");
PF_SAVED_NOT(Driver, own_unit_, "from the start");
PF_SAVED_NOT(Driver, own_dates_, "from the start, which reads the whole history of a load");
PF_SAVED_NOT(Driver, own_count_, "from the start, and one in a live run, which has no bars beside its rows");
PF_SAVED_NOT(Driver, own_days_, "from the start");
PF_SAVED_NOT(Driver, own_begin_, "from the start, and none in a live run, which has no bars beside its rows");
PF_SAVED_NOT(Driver, shown_days_, "from the start, and empty in a live run, which has no finer bars");
PF_SAVED_NOT(Driver, request_rows_, "worked out from the history when a request asks");
PF_SAVED_NOT(Driver, kept_rows_, "the begin alone reads them, and a load finds them anew");
PF_SAVED_NOT(Driver, pump_bars_, "nothing between two inputs");
PF_SAVED_NOT(Driver, pump_n_, "nothing between two inputs");
PF_SAVED_NOT(Driver, session_day_memo_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(Driver, calendar_memo_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(Driver, session_points_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(Driver, session_point_next_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(Driver, certified_cycles_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(Driver, certified_cycle_next_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(Driver, certified_cycle_last_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(Driver, report_every_look_, "from the start");
PF_SAVED_NOT(Driver, report_entry_fee_when_paid_, "from the start");
PF_SAVED_NOT(Driver, fills_raise_position_peaks_, "from the start");
PF_SAVED_NOT(Driver, accepted_input_, "nothing between two inputs");
PF_SAVED_NOT(Driver, tz_identity_, "from the start");
PF_SAVED_NOT(Driver, dropped_commands_, "how many rows went away unread, a count for whoever reads the journal");
PF_SAVED_NOT(Driver, dropped_drivers_, "how many rows went away unread, a count for whoever reads the journal");
PF_SAVED_NOT(Driver, dropped_accounts_, "how many rows went away unread, a count for whoever reads the journal");
PF_SAVED_NOT(Driver, risk_day_calendar_, "from the start");
PF_SAVED_NOT(Driver, spec_bar_digests_, "worked out from the settings when somebody asks");
PF_SAVED_NOT(Driver, spec_digest_, "worked out from the settings when somebody asks");
PF_SAVED_NOT(Driver, spec_digest_run_base_, "worked out from the settings when somebody asks");
PF_SAVED_NOT(Driver, closed_trade_report_, "a run that gives its trades away is not saved yet");
PF_SAVED_NOT(Driver, closed_rows_searched_, "only spares a second look through the trades");
PF_SAVED_NOT(Driver, intrabar_samples_, "nothing between two inputs");
PF_SAVED_NOT(Driver, point_guards_, "a setting");
PF_SAVED_NOT(Driver, host_cache_, "only spares a second look");
PF_SAVED_NOT(Driver, host_cache_enabled_, "a setting");
PF_SAVED_NOT(Driver, retire_every_point_, "a setting");
PF_SAVED_NOT(Driver, retention_override_, "a setting");
PF_SAVED_NOT(Driver, precommit_view_, "nothing between two inputs");
PF_SAVED_NOT(Driver, quiet_point_match_, "a setting");
PF_SAVED_NOT(Driver, quiet_points_, "a count of work");
PF_SAVED_NOT(Driver, declared_hooks_, "from the program");
PF_SAVED_NOT(Driver, own_hooks_, "from the program");
PF_SAVED_NOT(Driver, batch_inputs_, "of a run over a history alone");
PF_SAVED_NOT(Driver, ambient_, "nothing between two inputs");
PF_SAVED_NOT(Driver, ambient_covered_, "nothing between two inputs");
PF_SAVED_NOT(Driver, ambient_thread_, "nothing between two inputs");
PF_SAVED_NOT(Driver, runtime_ambient_enabled_, "a setting");
PF_SAVED_NOT(Driver, ambient_installs_, "a count of work");
PF_SAVED_NOT(Driver, settlement_carry_, "a setting");
PF_SAVED_NOT(Driver, carried_settlements_, "a count of work");
PF_SAVED_NOT(Driver, settlement_generation_, "a count of work");
PF_SAVED_NOT(Driver, selected_open_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, presentation_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, presentation_open_trades_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, presentation_open_trades_len_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, presentation_sink_trades_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, presentation_metric_equity_len_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, presentation_ready_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, selected_results_open_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, selected_epoch_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, host_state_, "what the host keeps here comes with the host's part");
PF_SAVED_NOT(Driver, selected_has_window_input_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, selected_first_open_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, selected_last_close_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, host_cleanup_owner_, "from the program");
PF_SAVED_NOT(Driver, input_hooks_, "from the program");
PF_SAVED_NOT(Driver, presentation_sink_equity_written_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, presentation_metric_curve_, "a run over a chosen window is not saved");
PF_SAVED_NOT(Driver, host_results_release_, "from the program");
PF_SAVED_NOT(Driver, cabi_run_results_release_refused_, "the answer to a call from outside");
PF_SAVED_NOT(Driver, scratch_live_order_ids_limit_, "a setting");
PF_SAVED_NOT(Driver, ta_lookback_limit_, "a setting");
PF_SAVED_NOT(Driver, run_live_order_ids_limit_, "a setting");
PF_SAVED_NOT(Driver, stretch_, "nothing between two inputs");

} // namespace pineforge::save
