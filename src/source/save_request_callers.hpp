#pragma once
// The numbers that a run with requests gives to its inputs, to the bars of its chart and
// to the calculations of its requests. Later numbers go on from them, and a bar that is
// calculated again gets the one it had. A run keeps only those that it can ask for again,
// so all that it has comes back.
//
// pine_strategy_host.cpp includes this at its end, the only place that knows how the
// numbers are kept.
#include <pineforge/save/value.hpp>

namespace pineforge::save {

using source::PineStrategyHost;
PF_SAVED(PineStrategyHost::RequestChartCaller, open_ms, caller, interval_index, input_interval_index, close_ms);
PF_SAVED(PineStrategyHost::RequestCallerKey, kind, first, second, third, occurrence);
PF_SAVED(PineStrategyHost::RequestCallerIds::Row, key, caller);
PF_SAVED(PineStrategyHost::RequestCallerIds, rows_);
PF_SAVED_NOT(PineStrategyHost::RequestCallerIds, generation_, "for a borrowed row, and none is out between two inputs");
PF_SAVED_NOT(PineStrategyHost::RequestCallerIds, last_, "where a search begins");

// The last two openings that each request has been given. The flags of its session ask for them.
PF_SAVED(PineStrategyHost::RequestedSession::Neighbours, current, before);
PF_SAVED_BY_HAND(PineStrategyHost::RequestedSession, delivered);
PF_SAVED_NOT(PineStrategyHost::RequestedSession, calendar, "from the settings");
PF_SAVED_NOT(PineStrategyHost::RequestedSession, regular, "from the settings");
PF_SAVED_NONE(PineStrategyHost::RequestedSession, "the last answers, kept to spare a question", frame, seconds, memo,
              missing, next_missing, words, site, at, flags, days_meet);
PF_SAVED_NONE(PineStrategyHost::RequestedSession, "of another symbol, and a live run reads no bar of one", openings,
              rows);
PF_NEVER_SAVED(PineStrategyHost::RequestedSession::MissingBar, "an answer that is kept to spare a question");

} // namespace pineforge::save

namespace pineforge {

// First the numbers, then the last openings.
void source::PineStrategyHost::save_request_callers(save::Writer& out) const {
    save::write(out, request_next_caller_);
    save::write(out, request_caller_ids_);
    save::write(out, request_chart_callers_);
    const auto& session = chart_clock_.request;
    save::write(out, session ? session->delivered : decltype(session->delivered)());
}

void source::PineStrategyHost::load_request_callers(save::Reader& in) {
    reset_request_delivery_state();
    save::read(in, request_next_caller_);
    save::read(in, request_caller_ids_);
    save::read(in, request_chart_callers_);

    // What the start has kept there goes, its answers about the one bar that it had, too.
    chart_clock_.request = std::make_shared<RequestedSession>(syminfo_);
    save::read(in, chart_clock_.request->delivered);
}

} // namespace pineforge
