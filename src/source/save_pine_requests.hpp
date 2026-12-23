#pragma once
// What the host of a script keeps of each request that the script makes of the chart's
// own symbol. The engine's part of a request is in save_requests.hpp.
#include "save_pine_host.hpp"

#include <vector>

namespace pineforge::save {

using source::DeferredAuxBar;
using source::HistoricalSecurityProjection;
using source::PineRequestDelivery;
using source::PineSecurityEvalState;

PF_SAVED(PineRequestDelivery, caller_valid, eligible, actual_complete, publication, publication_present, caller,
         requested_slot, replay, replay_caller, replay_slot);
PF_SAVED(DeferredAuxBar, bar, next_input_ms, calling_bar_complete, input_caller, release_after_body, chart_caller);
PF_SAVED(HistoricalSecurityProjection, bar, first_child_ms, is_complete);
PF_NEVER_SAVED(source::PeriodsInHand<HistoricalSecurityProjection>, "where the history is read on; its periods are saved");

PF_SAVED(PineSecurityEvalState, slot_before_chart, first_bar_ms, native_gap_chart_open, next_row, ha_prev_open,
         ha_prev_close, ha_seeded, historical_projection_cursor, historical_projection_dispatched,
         lower_tf_sub_bar_index, lower_tf_input_buffer, first_bucket_published, slice_open_label,
         last_published_label, deferred_aux, last_request_delivery);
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

} // namespace pineforge::save
