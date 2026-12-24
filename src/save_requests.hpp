#pragma once
// What the engine keeps of the requests that a script makes of the chart's own symbol:
// the bar in the making of each one and how many bars it has seen. What a request asks
// for comes from the script when a run starts.
#include "save_engine.hpp"

namespace pineforge::save {

PF_SAVED(FixedPeriodClock, cursor_ms, observed, observed_count);

PF_SAVED(StrategyRequests::SecurityEvalState, aggregator, current_bar, current_sub_bar_count, feed_count,
         eval_complete_count, eval_partial_count, ta_bar_index, latest_close, previous_close, fixed_clock);
PF_SAVED_NOT(StrategyRequests::SecurityEvalState, sec_id, "from the start");
PF_SAVED_NOT(StrategyRequests::SecurityEvalState, tf, "from the start");
PF_SAVED_NOT(StrategyRequests::SecurityEvalState, evaluator_input_tf, "from the start");
PF_SAVED_NOT(StrategyRequests::SecurityEvalState, native_feed_index, "a live run has no feed of requested bars");
PF_SAVED_NOT(StrategyRequests::SecurityEvalState, native_bars_by_label, "a live run has no feed of requested bars");

template<class Requests>
void write_requests(Writer& out, const Requests& requests) {
    out.count(requests.size());
    for (const auto& request : requests) {
        save::write(out, request);
        // With a list of trading days this changes from bar to bar.
        out.number(request.aggregator.early_close_completes());
    }
}
template<class Requests>
void read_requests(Reader& in, Requests& requests) {
    if (in.count() != requests.size()) throw Refused("the script has another number of requests");
    for (auto& request : requests) {
        save::read(in, request);
        request.aggregator.set_early_close_completes(in.number<bool>());
    }
}

} // namespace pineforge::save
