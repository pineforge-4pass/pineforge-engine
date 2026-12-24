/*
 * engine_stream.cpp — continuous historical warmup -> realtime trade stream
 */

#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"

#include <pineforge/query_refusal.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

namespace pineforge {

void BacktestEngine::stream_observe_entry(const PyramidEntry& pe) {
    if (stream_action_sequence_ == std::numeric_limits<uint64_t>::max()) {
        throw std::runtime_error("stream action sequence overflow");
    }
    StreamOrderAction action;
    action.sequence = ++stream_action_sequence_;
    action.timestamp_ms = pe.time;
    action.bar_index = pe.entry_bar_index;
    action.is_entry = true;
    action.is_long = position_side_ == PositionSide::LONG;
    action.quantity = pe.qty;
    action.price = pe.price;
    action.order_id = pe.entry_id;
    action.comment = pe.entry_comment;
    action.entry_incarnation = pe.entry_incarnation;
    source_stream_entry_comment(pe, action.comment);
    stream_order_actions_.push_back(std::move(action));
}

void BacktestEngine::stream_observe_exit(size_t trade_index, const std::string& order_id) {
    if (stream_action_sequence_ == std::numeric_limits<uint64_t>::max()) {
        throw std::runtime_error("stream action sequence overflow");
    }
    const Trade trade = trades_.numeric_at(trade_index);
    StreamOrderAction action;
    action.sequence = ++stream_action_sequence_;
    action.timestamp_ms = trade.exit_time;
    action.bar_index = trade.exit_bar_index;
    action.is_entry = false;
    action.is_long = trade.is_long;
    action.quantity = trade.qty;
    action.price = trade.exit_price;
    action.order_id = order_id;
    action.entry_incarnation = trade.entry_incarnation;
    action.closed_trade_index = trade_index;
    stream_order_actions_.push_back(std::move(action));
}

void BacktestEngine::stream_refresh_action_metadata(size_t first_action, size_t) {
    // Entry observation already took the final lot's displayed comment.
    // Exit comments come from the trade; the order id stays with the fill.
    for (size_t i = first_action; i < stream_order_actions_.size(); ++i) {
        if (auto trade = stream_order_actions_.exit_trade(i))
            stream_order_actions_.comment(i,presented_closed_trade(*trade).exit_comment);
    }
}

uint64_t BacktestEngine::stream_state_hash() const {
    // Versioned observable-state fingerprint. Not a native-object snapshot and
    // deliberately excludes the consumable action queue. Recovery replays the
    // same externally supplied input sequence into the same strategy/config/
    // version and checks every step. This does not predict live executions.
    // A sealed selected window refuses the read before anything is folded
    // (see broker_state_hash(), which this token also folds).
    if (NativeExecutionConsumer::selected_query_closed(*this)) {
        throw SelectedWindowQueryAfterSeal();
    }
    uint64_t hash = 1469598103934665603ULL;
    auto bytes = [&hash](const void* data, size_t count) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < count; ++i) { hash ^= p[i]; hash *= 1099511628211ULL; }
    };
    auto integer = [&bytes](uint64_t value) { bytes(&value, sizeof(value)); };
    auto real = [&bytes](double value) {
        if (value == 0.0) value = 0.0;
        if (std::isnan(value)) value = std::numeric_limits<double>::quiet_NaN();
        bytes(&value, sizeof(value));
    };
    auto bar_hash = [&integer, &real](const Bar& bar) {
        integer(static_cast<uint64_t>(bar.timestamp));
        real(bar.open); real(bar.high); real(bar.low); real(bar.close); real(bar.volume);
    };
    integer(20); integer(broker_state_hash());
    integer(static_cast<uint64_t>(stream_phase_));
    // The execution consumer keeps where the input stands and the script bar in
    // the making, and the broker state folds both. Their words here are always
    // zero; without them every stored fingerprint would move.
    const auto zeros = [&integer](int words) { while (words-- > 0) integer(0); };
    zeros(19);
    integer(stream_action_sequence_);
    integer(static_cast<uint64_t>(diag_input_bars_processed_));
    integer(static_cast<uint64_t>(diag_script_bars_processed_));
    integer(static_cast<uint64_t>(prev_bar_timestamp_));
    bar_hash(current_bar_); zeros(7);
    integer(security_eval_states_.size());
    for (const auto& state : security_eval_states_) {
        integer(state.feed_count); integer(state.eval_complete_count);
        integer(state.eval_partial_count); bar_hash(state.current_bar);
        bar_hash(state.aggregator.current());
        integer(state.aggregator.has_pending_partial());
    }
    // The requests that a program makes while it runs, with all that they keep. Without them
    // nobody would see that one came back wrong in a run that was loaded.
    if (runtime_contexts().history_enabled()) {
        std::optional<uint64_t> requests;
        NativeExecutionConsumer::bound(*this).within_run(const_cast<BacktestEngine&>(*this),
            [&] { requests = runtime_contexts().state_number(); });
        if (requests) integer(*requests);
    }
    return hash;
}

}  // namespace pineforge
