// The part of a script's host in a run that is saved and loaded whole
// (pineforge/save/run.hpp).
#include "../save_engine.hpp"
#include "save_order_link.hpp"
#include "save_pine_host.hpp"
#include "save_pine_requests.hpp"

namespace pineforge::source {

// The requests that the script makes while it runs. One that it makes later reads all the rows
// that came in, so those of the live run are saved, too. Whoever loads has those of the history.
void PineStrategyHost::save_runtime_requests(save::Writer& out) const {
    const auto& contexts = runtime_contexts();
    const auto history = scheduler_.retained_input().size();
    out.number(request_next_runtime_instance_);
    out.count(contexts.accepted_frontier() - history);
    contexts.each_row(history, [&out](const Bar& row) { save::write(out, row); });
    if (!contexts.save_contexts(out))
        throw save::Refused("the script does not tell what the requests keep that it makes while it runs");
}

void PineStrategyHost::load_runtime_requests(save::Reader& in) {
    auto& contexts = runtime_contexts();
    request_next_runtime_instance_ = in.number<std::uint64_t>();
    contexts.reset(); // the start has played one bar, and with it began requests of its own
    contexts.begin_live();
    for (const Bar& row : rows_at_openings()) contexts.append_live(row);  // the later ones were saved so
    for (std::size_t left = in.count(); left; --left) {
        Bar row{};
        save::read(in, row);
        contexts.append_live(row);
    }
    contexts.load_contexts(in, [this](std::uint64_t request, save::Reader& from) {
        return load_runtime_request(request, from);
    });
}

std::unique_ptr<RuntimeContextEvaluator> PineStrategyHost::load_runtime_request(std::uint64_t, save::Reader&) {
    throw save::Refused("the saved state holds a request that the script does not make");
}

void PineStrategyHost::save_runtime_security_cursor(save::Writer& out, const PineRuntimeSecurityCursor& cursor) const {
    if (cursor.other_)
        throw save::Refused("a request that the script makes while it runs is not saved yet where it reads another "
                            "symbol");
    save::each_member(cursor, [&out](const auto& member) { save::write(out, member); });
    out.number(cursor.aggregator.is_active());
    save::write(out, cursor.aggregator);
    out.number(cursor.aggregator.early_close_completes());
}

PineRuntimeSecurityCursor PineStrategyHost::load_runtime_security_cursor(save::Reader& in) const {
    PineRuntimeSecurityCursor cursor;
    save::each_member(cursor, [&in](auto& member) { save::read(in, member); });
    // A live run has no feed of finer bars, so every request groups the rows that come in.
    bind_runtime_security_cursor(cursor, in.number<bool>() ? &input_tf_ : nullptr);
    save::read(in, cursor.aggregator);
    cursor.aggregator.set_early_close_completes(in.number<bool>());
    return cursor;
}

bool PineStrategyHost::save_host_state(save::Writer& out) const {
    if (request_next_runtime_instance_ != 1 && !runtime_contexts().history_enabled())
        throw save::Refused("the script makes requests while it runs without runtime_contexts().enable_history(), "
                            "and these are not saved");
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
    if (runtime_contexts().history_enabled()) save_runtime_requests(out);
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
    chart_clock_.rows.mark = 0;  // what was kept by the rows of the start is worked out anew
    if (in.number<bool>()) {
        auto* held = detail::timeframe_change_state(*this);
        if (!held) throw save::Refused("the run that the state is loaded into is not under way");
        save::read(in, *held);
        // What time() has counted by the one bar of the start is counted again.
        held->partitions.clear();
        held->used = 0;
        held->answers = {};
        const auto& hours = calendar_hours();
        if (held->openings) {
            held->openings->hours = hours ? &*hours : nullptr;
            held->openings->days = &symbol_calendar_;
            held->openings->dated = detail::with_dates(syminfo_, held->openings->bars_of);
        }
    }
    // This forgets what the start kept of the requests, so it goes first.
    load_request_callers(in);
    request_inputs_.clear();
    if (in.count() != pine_security_states_.size())
        throw save::Refused("the script has another number of requests");
    for (auto& [number, request] : pine_security_states_) save::read(in, request);
    // The start has counted the days of a request over its own one bar, and nothing told it where a bar on file ends.
    const auto trading_days = scoped_trading_days();
    for (auto& state : security_eval_states_) {
        if (!pine_security_state(state.sec_id).lookahead_on) install_late_ends(state.aggregator, state.tf);
        if (!state.aggregator.several_days()) continue;
        state.aggregator.set_native_period_source(nullptr);
        install_trading_periods(state.aggregator, state.tf);
    }
    if (runtime_contexts().history_enabled()) load_runtime_requests(in);
    return true;
}

} // namespace pineforge::source
