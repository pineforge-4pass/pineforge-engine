// The part of a script's host in a run that is saved and loaded whole
// (pineforge/save/run.hpp).
#include "../save_engine.hpp"
#include "save_order_link.hpp"
#include "save_pine_host.hpp"
#include "save_pine_requests.hpp"

namespace pineforge::source {

bool PineStrategyHost::save_host_state(save::Writer& out) const {
    if (request_next_runtime_instance_ != 1 || runtime_contexts().history_enabled())
        throw save::Refused("a run with a request inside another one, or with requests that change their symbol "
                            "or timeframe, is not saved yet");
    if (scheduler_uses_aux_security_feed())
        throw save::Refused("a run with a feed of finer bars is not saved yet");
    if (save::sends_orders(link_)) throw save::Refused("a program with orders of its own is not saved yet");
    if (source_prepare_failed_ || foreign_context_)
        throw save::Refused("a run is saved between two inputs, and here one is under way");
    save::write(out, scheduler_);
    save::each_member(*this, [&out](const auto& member) { save::write(out, member); });
    const auto* held = detail::held_host_run(*this);
    out.number(held != nullptr);
    if (held) save::write(out, *held);
    save_request_callers(out);
    out.count(pine_security_states_.size());
    for (const auto& [number, request] : pine_security_states_) save::write(out, request);
    return true;
}

bool PineStrategyHost::load_host_state(save::Reader& in, const Bar* history, int n) {
    save::Kind<PineScheduler>::read(in, scheduler_, history, n);
    // The start has counted the dates of the chart over its own one bar. They are counted again
    // over the history, as when the saved run began: without what its live bars have shown, which
    // comes in below, and before the days of the chart are prepared.
    if (auto* start = detail::held_host_run(*this)) start->openings.reset();
    chart_day_partition_ = NativeDayPartition{};
    scheduler_.count_history_again(*this);
    prepare_chart_days(scheduler_.retained_input());
    save::each_member(*this, [&in](auto& member) { save::read(in, member); });
    if (in.number<bool>()) {
        auto* held = detail::timeframe_change_state(*this);
        if (!held) throw save::Refused("the run that the state is loaded into is not under way");
        save::read(in, *held);
        // What time() has counted by the one bar of the start is counted again.
        held->partitions.clear();
        held->used = 0;
        held->answers = {};
        const auto& hours = calendar_hours();
        if (held->openings) held->openings->hours = hours ? &*hours : nullptr;
    }
    // This forgets what the start kept of the requests, so it goes first.
    load_request_callers(in);
    request_inputs_.clear();
    if (in.count() != pine_security_states_.size())
        throw save::Refused("the script has another number of requests");
    for (auto& [number, request] : pine_security_states_) save::read(in, request);
    // The start has counted the days of a request over its own one bar.
    const auto trading_days = scoped_trading_days();
    for (auto& state : security_eval_states_) {
        if (!state.aggregator.several_days()) continue;
        state.aggregator.set_native_period_source(nullptr);
        install_trading_periods(state.aggregator, state.tf);
    }
    return true;
}

} // namespace pineforge::source
