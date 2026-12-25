#pragma once
// What the host of a script keeps of each request that the script makes of the chart's
// own symbol. The engine's part of a request is in save_requests.hpp.
#include "save_pine_host.hpp"

#include <vector>

namespace pineforge::save {

using source::DeferredAuxBar;
using source::HistoricalSecurityProjection;
using source::PineRequestDelivery;
using source::PineRuntimeSecurityCursor;
using source::PineSecurityEvalState;

PF_SAVED(PineRequestDelivery, caller_valid, eligible, actual_complete, publication, publication_present, caller,
         requested_slot, replay, replay_caller, replay_slot);
PF_SAVED(DeferredAuxBar, bar, next_input_ms, calling_bar_complete, input_caller, chart_caller);
PF_SAVED(HistoricalSecurityProjection, bar, first_child_ms, is_complete);
PF_NEVER_SAVED(source::PeriodsInHand<HistoricalSecurityProjection>, "where the history is read on; its periods are saved");

PF_SAVED(PineSecurityEvalState, slot_before_chart, first_bar_ms, native_gap_chart_open, next_row, ha_prev_open,
         ha_prev_close, ha_seeded, historical_projection_cursor, historical_projection_dispatched,
         lower_tf_sub_bar_index, lower_tf_input_buffer, first_bucket_published, slice_open_label,
         chart_row_ms, last_published_label, deferred_aux, last_request_delivery);
PF_SAVED_BY_HAND(PineSecurityEvalState, historical_projections);
PF_SAVED_NOT(PineSecurityEvalState, lookahead_on, "from the script");
PF_SAVED_NOT(PineSecurityEvalState, gaps_on, "from the script");
PF_SAVED_NOT(PineSecurityEvalState, series_selected_timeframe, "from the script");
PF_SAVED_NOT(PineSecurityEvalState, bar_limit, "from the script");
PF_SAVED_NOT(PineSecurityEvalState, heikinashi, "from the script");
PF_SAVED_NOT(PineSecurityEvalState, lower_tf_array_requested, "from the script");
PF_SAVED_NOT(PineSecurityEvalState, calling_close_completes_partial, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, no_loaded_bars, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, finer_feed_served, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, lower_tf_requested, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, lower_tf_ratio, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, lower_tf_seconds, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, lower_tf_use_input, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, lower_tf_input_aggregation_ratio, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, calling_open_latches_first, "from the start");
PF_SAVED_NOT(PineSecurityEvalState, chart_tf_resolved, "from the start");

// The history of a live run reads a longer period to its end, so the periods in hand are
// still there until the first live bar drops them. The check number holds them as well.
// Where the history would be read on is not written down: it has been played.
template<>
struct Kind<PineSecurityEvalState> {
    using Periods = std::vector<HistoricalSecurityProjection>;
    static void write(Writer& out, const PineSecurityEvalState& request) {
        each_member(request, [&out](const auto& member) { save::write(out, member); });
        const Periods& in_hand = request.historical_projections;
        save::write(out, in_hand);
    }
    static void read(Reader& in, PineSecurityEvalState& request) {
        each_member(request, [&in](auto& member) { save::read(in, member); });
        Periods& in_hand = request.historical_projections;
        save::read(in, in_hand);
    }
};

// A request that the script makes while it runs. PineStrategyHost::load_runtime_security_cursor
// makes its cursor anew.
PF_SAVED(PineRuntimeSecurityCursor, timeframe, chart_timeframe, lookahead_on, gaps_on, lower_array, heikinashi,
         ha_seeded, no_loaded_bars, series_selected_timeframe, ha_open, ha_close, latest_close, previous_close,
         slot_new, sub_bar_index, requested_index, slot_open, chart_open, slot_chart, prior_input, next_row,
         first_bar_ms, caller, chart_caller, parent_caller, request_instance, request_selection_enabled,
         selected_request_available, last_request_delivery, selected_request_delivery, warned_site_, rows_outlast_);
PF_SAVED_BY_HAND(PineRuntimeSecurityCursor, aggregator);
PF_SAVED_NOT(PineRuntimeSecurityCursor, timezone, "a setting");
PF_SAVED_NOT(PineRuntimeSecurityCursor, session, "a setting");
PF_SAVED_NOT(PineRuntimeSecurityCursor, request_owner_, "the script that the state is loaded into");
PF_SAVED_NOT(PineRuntimeSecurityCursor, request_run_, "from the start");
PF_SAVED_NOT(PineRuntimeSecurityCursor, calendar_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(PineRuntimeSecurityCursor, requested_, "worked out from the timeframe");
PF_SAVED_NOT(PineRuntimeSecurityCursor, seconds_, "worked out from the timeframe");
PF_SAVED_NOT(PineRuntimeSecurityCursor, period_, "worked out from the timeframe");
PF_SAVED_NOT(PineRuntimeSecurityCursor, chart_seconds_, "worked out from the chart's timeframe");
PF_SAVED_NOT(PineRuntimeSecurityCursor, periods_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(PineRuntimeSecurityCursor, chart_, "answers of the calendar that are kept to spare a question");
PF_SAVED_NOT(PineRuntimeSecurityCursor, longer_, "asked for once more at the first row");
PF_SAVED_NOT(PineRuntimeSecurityCursor, reads_periods_, "asked for once more at the first row");
PF_SAVED_NOT(PineRuntimeSecurityCursor, finer_, "asked for once more at the first row");
PF_SAVED_NOT(PineRuntimeSecurityCursor, first_bar_, "found again from the rows of the chart bar");
PF_SAVED_NOT(PineRuntimeSecurityCursor, finer_rows_, "a live run has no feed of finer bars");
PF_SAVED_NOT(PineRuntimeSecurityCursor, other_, "a live run reads no bar of another symbol");

} // namespace pineforge::save
