#pragma once
// What the host of a script keeps beside its orders: the bars as the language sees
// them, the clock of the calculations, the risk rules and the last answers for the
// report. "The start" is the start of the run into which a state is loaded.
#include "../save_ta_lines.hpp"
#include "pine_host_reads.hpp"

#include <pineforge/save/value.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <utility>

namespace pineforge::save {

using source::PineExecutionAdapter;
using source::PineLanguageState;
using source::PineScheduler;
using source::PineStrategyHost;

PF_SAVED(source::PineLossLimit, amounts);
PF_SAVED(source::PineRiskState, direction, max_cons_loss_days, drawdown, intraday_loss, max_intraday_filled_orders,
         max_position_size);

PF_SAVED(PineLanguageState, _src_series_active_, _src_open_, _src_high_, _src_low_, _src_close_, _src_volume_,
         _src_hl2_, _src_hlc3_, _src_ohlc4_, _src_hlcc4_, prev_chart_close_, last_chart_close_, bar_index_offset_,
         is_first_tick_, is_last_tick_, history_slot_is_new_, coof_checkpoint_contains_current_bar_,
         coof_checkpoint_src_open_, coof_checkpoint_src_high_, coof_checkpoint_src_low_, coof_checkpoint_src_close_,
         coof_checkpoint_src_volume_, coof_checkpoint_src_hl2_, coof_checkpoint_src_hlc3_, coof_checkpoint_src_ohlc4_,
         coof_checkpoint_src_hlcc4_, coof_checkpoint_prev_chart_close_, coof_checkpoint_last_chart_close_);

PF_SAVED(PineScheduler, language_, history_mode_, history_checkpoint_valid_, history_bodies_, history_point_ordinal_,
         current_script_open_ms_, current_script_bar_, current_script_bar_valid_, chart_origin_ms_, chart_prefix_bars_,
         chart_first_bar_, source_bar_count_, expected_source_bars_, coof_callback_script_open_,
         last_published_script_open_ms_, prior_input_script_open_ms_, awaiting_legacy_script_open_ms_,
         last_stream_input_open_ms_, input_script_size_, uses_aux_security_feed_, input_is_observed_ticks_,
         consumed_bars_folded_, consumed_bars_digest_, consumed_completes_digest_, consumed_boundaries_folded_,
         consumed_boundaries_digest_);
PF_NEVER_SAVED(PineScheduler::InputView, "a view of the history, which whoever loads has");
PF_SAVED_BY_HAND(PineScheduler::RetainedBegin, bars, owned);
PF_SAVED_NONE(PineScheduler::RetainedBegin, "from the start", input_tf, script_tf, bar_magnifier, is_stream, simple_run);
PF_NEVER_SAVED(ScriptBucketCursor, "it walks over the history once more");
PF_SAVED_BY_HAND(PineScheduler, retained_, retained_n_, consumed_completes_folded_, consumed_script_cursor_);
PF_SAVED_NOT(PineScheduler, input_script_cursor, "answers about the history alone, which has been played");
PF_SAVED_NOT(PineScheduler, row_so_far, "nothing between two inputs");

PF_SAVED(PineExecutionAdapter, history_observations_digest_, coof_recalc_active_, risk_, last_bar_dual_entry_path_);
PF_SAVED_NOT(PineExecutionAdapter, host_, "from the script");
PF_SAVED_NOT(PineExecutionAdapter, history_coverage_, "for whoever asks how the history was walked");
PF_SAVED_NOT(PineExecutionAdapter, config_, "from the script");
PF_SAVED_NOT(PineExecutionAdapter, staged_, "the settings");
PF_SAVED_NOT(PineExecutionAdapter, run_counter_, "from the start");
PF_SAVED_NOT(PineExecutionAdapter, stream_mode_, "from the start");
PF_SAVED_NOT(PineExecutionAdapter, pending_view_, "a view of the orders");
PF_SAVED_NOT(PineExecutionAdapter, pine_view_host_, "a view of the script");
PF_SAVED_NOT(PineExecutionAdapter, pine_view_, "a view of the script");
PF_SAVED_NOT(PineExecutionAdapter, staged_values_, "the settings");

PF_SAVED(PineStrategyHost::SessionFlags, market, early, late, first, last, first_regular, last_regular, begins);
PF_SAVED(PineStrategyHost::ChartFlags, bar, before, unread, flags);
PF_SAVED(PineStrategyHost::ChartClock, warned_outside_hours, read_last_bar, asked_for_date, picked_days,
         asked_days, unnamed_day, unnamed_goes_on, asked_months, moved_row, rows);
PF_SAVED_BY_HAND(PineStrategyHost::ChartClock, request); // with the callers of the requests
PF_SAVED_NONE(PineStrategyHost::ChartClock, "answers of the calendar that are kept to spare a question", symbol, words,
              late_rows, no_openings, no_early_close, trades_on, days_meet);
PF_SAVED_NONE(PineStrategyHost::ChartClock, "worked out from the chart's timeframe", frame, period);
PF_SAVED_NONE(PineStrategyHost::ChartClock, "worked out from the daily bars", open_days, own_bars_asked);
PF_SAVED_NONE(PineStrategyHost::ChartClock, "from the start: a live run has no finer feed", from_nights, feed_days,
              feed_stamps);
PF_SAVED_NONE(PineStrategyHost::ChartClock, "a live run reads no bar of another symbol", shut_at_night);
PF_SAVED_NONE(PineStrategyHost::ChartClock, "from the start, where the run opens its files", files);

PF_SAVED_BY_HAND(PineStrategyHost::RequestSites<source::PineSecurityEvalState>, rows_);
PF_SAVED_NOT(PineStrategyHost::RequestSites<source::PineSecurityEvalState>, places_, "from the start: where a row lies");

PF_SAVED_BASE(PineStrategyHost, NativeStrategyHost);
PF_SAVED(PineStrategyHost, adapter_, link_, source_bar_index_, source_last_bar_index_, source_callback_count_,
         last_bar_time_, last_bar_index_, barstate_islast_,
         historical_security_lookahead_projection_active_, report_quote_time_ms_, report_quote_close_, chart_flags_,
         chart_clock_);
PF_SAVED_BY_HAND(PineStrategyHost, scheduler_, pine_security_states_, request_caller_ids_, request_chart_callers_,
                 request_next_caller_, request_next_runtime_instance_);
PF_SAVED_NOT(PineStrategyHost, config_, "from the script and the settings");
PF_SAVED_NOT(PineStrategyHost, override_, "a setting");
PF_SAVED_NOT(PineStrategyHost, is_last_tick_, "a view of the language's own");
PF_SAVED_NOT(PineStrategyHost, history_ticks_set_aside_, "from the script and the start");
PF_SAVED_NOT(PineStrategyHost, source_prepare_failed_, "a run that has failed is not saved");
PF_SAVED_NOT(PineStrategyHost, aux_security_bars_, "a setting");
PF_SAVED_NOT(PineStrategyHost, aux_security_input_tf_, "a setting");
PF_SAVED_NOT(PineStrategyHost, aux_security_chart_begin_, "from the start");
PF_SAVED_NOT(PineStrategyHost, aux_security_chart_end_, "from the start");
PF_SAVED_NOT(PineStrategyHost, aux_security_digest_, "from the settings");
PF_SAVED_NOT(PineStrategyHost, aux_security_finer_feed_, "a setting");
PF_SAVED_NOT(PineStrategyHost, aux_security_finer_feeding_, "nothing between two inputs");
PF_SAVED_NOT(PineStrategyHost, request_inputs_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(PineStrategyHost, slice_calendar_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(PineStrategyHost, symbol_feeds_, "a setting");
PF_SAVED_NOT(PineStrategyHost, symbol_feeds_lent_, "from the start");
PF_SAVED_NOT(PineStrategyHost, symbol_facts_, "a setting");
PF_SAVED_NOT(PineStrategyHost, recorded_series_, "a setting");
PF_SAVED_NOT(PineStrategyHost, symbol_data_digest_, "from the settings");
PF_SAVED_NOT(PineStrategyHost, foreign_security_sites_, "from the start: a live run reads no bar of another symbol");
PF_SAVED_NOT(PineStrategyHost, request_active_caller_, "nothing between two inputs");
PF_SAVED_NOT(PineStrategyHost, request_active_chart_caller_, "nothing between two inputs");
PF_SAVED_NOT(PineStrategyHost, request_delivery_stack_, "nothing between two inputs");
PF_SAVED_NOT(PineStrategyHost, series_accounting_, "the memory of the run");
PF_SAVED_NOT(PineStrategyHost, lent_names_, "from the start");
PF_SAVED_NOT(PineStrategyHost, chart_pro_name_, "a setting");
PF_SAVED_NOT(PineStrategyHost, symbol_feed_views_, "from the start");
PF_SAVED_NOT(PineStrategyHost, foreign_context_, "nothing between two inputs");
PF_SAVED_NOT(PineStrategyHost, realtime_tail_, "a setting");
PF_SAVED_NOT(PineStrategyHost, realtime_tail_horizon_bars_, "a setting");
PF_SAVED_NOT(PineStrategyHost, probe_suppress_tail_logic_, "a setting");
PF_SAVED_NOT(PineStrategyHost, session_ismarket_, "a view of the flags of the bar");
PF_SAVED_NOT(PineStrategyHost, session_isfirstbar_, "a view of the flags of the bar");
PF_SAVED_NOT(PineStrategyHost, session_islastbar_, "a view of the flags of the bar");
PF_SAVED_NOT(PineStrategyHost, session_isfirstbar_regular_, "a view of the flags of the bar");
PF_SAVED_NOT(PineStrategyHost, session_islastbar_regular_, "a view of the flags of the bar");
PF_SAVED_NOT(PineStrategyHost, session_flag_calendar_, "from the start");
PF_SAVED_NOT(PineStrategyHost, given_chart_bars_, "a setting");
PF_SAVED_NOT(PineStrategyHost, chart_bars_, "from the start, and none in a live run");
PF_SAVED_NOT(PineStrategyHost, chart_texts_, "a setting");
PF_SAVED_NOT(PineStrategyHost, ended_row_, "a live run reads no bar of another symbol");
PF_SAVED_NOT(PineStrategyHost, rows_of_dates_, "a live run reads no bar of another symbol");
PF_SAVED_NOT(PineStrategyHost, without_bar_, "a live run has no daily file");
PF_SAVED_NOT(PineStrategyHost, currency_pairs_, "a setting");
PF_SAVED_NOT(PineStrategyHost, account_rates_from_pairs_, "from the start");
PF_SAVED_NOT(PineStrategyHost, unused_rates_, "a setting");
PF_SAVED_NOT(PineStrategyHost, symbol_calendar_, "a setting");
PF_SAVED_NOT(PineStrategyHost, symbol_calendar_opens_, "a setting");
PF_SAVED_NOT(PineStrategyHost, symbol_calendar_closes_, "a setting");
PF_SAVED_NOT(PineStrategyHost, symbol_calendar_days_, "a setting");
PF_SAVED_NOT(PineStrategyHost, security_range_start_ms_, "a setting");
PF_SAVED_NOT(PineStrategyHost, security_data_start_ms_, "worked out from the settings and the first bar of the history");
PF_SAVED_NOT(PineStrategyHost, source_pending_view_cache_, "a view of the orders");
PF_SAVED_NOT(PineStrategyHost, array_elements_limit_, "a setting");

PF_SAVED(SessionPeriod, open, close);
using source::detail::TimeframeChangeState;
PF_SAVED(TimeframeChangeState::TextPeriod, series, chart, timeframe, session, zone, period, shown);
PF_SAVED(internal::EarlyOpenings, holidays, unit, width_ms, evenings, weekends, last_weekend, bars_of, own_periods,
         count, last_row, last_period);
PF_SAVED_NOT(internal::EarlyOpenings, dated, "worked out from the settings and bars_of");
PF_SAVED_NOT(internal::EarlyOpenings, hours, "from the settings");
PF_SAVED_NOT(internal::EarlyOpenings, days, "from the settings");
PF_SAVED_NOT(internal::EarlyOpenings, days_on_file, "from the start, where the run opens its files");
PF_SAVED_NOT(internal::EarlyOpenings, answers, "answers of the calendar that are kept to spare a question");
PF_SAVED(internal::RowsOfRun::Stretch, first, second, last);
PF_SAVED(internal::RowsOfRun, live, until, alone);
PF_SAVED_NONE(internal::RowsOfRun, "a view of the history, which whoever loads has", history, count, width_ms, prints,
              nights, beside, looked_at);
PF_SAVED_NOT(internal::RowsOfRun, mark, "a number of its own in each run");
// The trading days that only the live bars have shown. Whoever counts days asks for them.
PF_SAVED(source::multi_day_detail::HeldDay, ordinal, value);
PF_SAVED(source::multi_day_detail::LiveDays, extra_);
PF_SAVED(source::multi_day_detail::SessionReader, origin_, next_origin_);
PF_SAVED(TimeframeChangeState::LiveCloses, newest, close, until, day_before, first, outside, prints,
         mondays_on_friday);
PF_SAVED_NOT(TimeframeChangeState::LiveCloses, same_from, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState::LiveCloses, same_until, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState::LiveCloses, ahead_until, "answers of the calendar that are kept to spare a question");
PF_SAVED(TimeframeChangeState, live_reader, live_days, text_periods, next_text_period, openings, live_closes,
         newest_row, pending_clamp);
PF_SAVED_NOT(TimeframeChangeState, kind_, "from the start: what kind of state this is");
PF_SAVED_NOT(TimeframeChangeState, owner, "from the start");
PF_SAVED_NOT(TimeframeChangeState, run, "from the start");
PF_SAVED_NOT(TimeframeChangeState, budget, "a setting");
PF_SAVED_NOT(TimeframeChangeState, used, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState, lease, "the memory of the run");
PF_SAVED_NOT(TimeframeChangeState, reads, "a count of work");
PF_SAVED_NOT(TimeframeChangeState, partitions, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState, answers, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState, next_answer, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState, read_openings, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState, next_read_opening, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState, outer_bars, "a live run keeps none");
PF_SAVED_NOT(TimeframeChangeState, next_outer_bar, "a live run keeps none");
PF_SAVED_NOT(TimeframeChangeState, stepped, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState, next_stepped, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(TimeframeChangeState, window_times, "a live run keeps none");
PF_SAVED_NOT(TimeframeChangeState, next_window_time, "a live run keeps none");
PF_SAVED_NOT(TimeframeChangeState, in_window_time, "only while a script asks for a time");
PF_SAVED_NOT(TimeframeChangeState, dated_bar, "a live run keeps none");
PF_SAVED_NOT(TimeframeChangeState, chart_rows, "a live run has no chart bars handed in and no second feed");
PF_SAVED_NOT(TimeframeChangeState, chart_openings, "with them");
PF_SAVED_NOT(TimeframeChangeState, knows_chart_rows, "with them");
PF_SAVED_NOT(TimeframeChangeState, rows_ahead, "a live run has no second feed");
PF_SAVED_NOT(TimeframeChangeState, every_tick, "from the script");
PF_SAVED_NOT(TimeframeChangeState, next, "settings of the next run");

PF_SAVED_BY_HAND(SessionDates, plain_, extent_, used_, rows_ahead_);  // the last one is found anew by the run's begin
template<>
struct Kind<SessionDates> {
    static void write(Writer& out, const SessionDates& dates) {
        out.count(dates.size());
        for (const auto& day : dates) save::write(out, day);
    }
    static void read(Reader& in, SessionDates& dates) {
        SessionDates::Values days;
        for (std::size_t left = in.count(); left; --left) {
            SessionDates::value_type day;
            save::read(in, day);
            days.push_back(day);
        }
        dates = SessionDates(std::move(days));
    }
};

// The history that a stream keeps is not in the file: whoever loads has it. What has
// been counted over it is written down whole before a save, so that it doesn't hang
// on whether somebody has asked for the check number.
template<>
struct Kind<PineScheduler> {
    static void write(Writer& out, const PineScheduler& scheduler) {
        BrokerStateHashSink counted;
        scheduler.hash_state(counted);
        const auto [retained, bars, folded, cursor] = tie_by_hand(scheduler);
        out.number(static_cast<std::uint64_t>(bars));
        out.number(static_cast<std::uint64_t>(folded));
        each_member(scheduler, [&out](const auto& member) { save::write(out, member); });
    }
    static void read(Reader& in, PineScheduler& scheduler, const Bar* history, int n) {
        const auto [retained, bars, folded, cursor] = tie_by_hand(scheduler);
        bars = static_cast<std::size_t>(in.number<std::uint64_t>());
        folded = static_cast<std::size_t>(in.number<std::uint64_t>());
        if (bars != static_cast<std::size_t>(n) || folded > bars)
            throw Refused("the saved run began with a history of " + std::to_string(bars) + " bars, and this one has "
                          + std::to_string(n));
        retained.owned.assign(history, history + n);
        retained.bars = PineScheduler::InputView(retained.owned.data(), retained.owned.size());
        each_member(scheduler, [&in](auto& member) { save::read(in, member); });
        // Behind this comes PineScheduler::count_history_again, for the walks over the history.
    }
};

} // namespace pineforge::save
