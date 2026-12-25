#pragma once

// Selected-window capture: the source layer's record of the last pre-roll
// evaluation, parked with the consumer for one run. A selected run feeds the
// bars before the window's start T through the script body with the book
// inactive. The nine command doors and six risk setters record their calls
// for the state hash of a paused run. Risk settings apply live. The calls
// expire at the next open without placing orders.
//
// The state is the consumer's mandatory NativeHostState slot, never the
// optional NativeHostCache: it is allocated outside the kernel, keyed by owner
// and run, and an allocation failure surfaces where it is adopted. Nothing here
// grows a class (no installed member, no vtable) and there is no process-global
// table. A run that is not selected never reaches any of it: every entry checks
// NativeExecutionConsumer::selected_window_admitted first, with a descriptor on
// the stack, so OFF allocates nothing and folds nothing.
// Not installed API.

#include "../native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/source/memlink_b.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>

namespace pineforge::source::detail {

// The nine command doors of PineStrategyHost (pine_strategy_commands.cpp), one
// payload each, over the door's own argument types. Text is borrowed only
// during push_back, which owns the encoded bytes. The strategy_close overloads are
// distinct alternatives: only the second carries the callsite token.
struct IntentEntry {
    std::string_view id;
    bool is_long;
    double limit_price;
    double stop_price;
    double qty;
    std::string_view comment;
    std::string_view oca_name;
    int oca_type;
    int qty_type;
};
struct IntentClose {
    std::string_view id;
    std::string_view comment;
    double qty;
    double qty_percent;
    bool immediately;
};
struct IntentCloseToken {
    std::string_view id;
    std::string_view comment;
    double qty;
    double qty_percent;
    bool immediately;
    std::uint64_t callsite_token;
};
struct IntentCloseAll {
    std::string_view comment;
    bool immediately;
};
struct IntentExit {
    std::string_view id;
    std::string_view from_entry;
    double limit_price;
    double stop_price;
    double trail_points;
    double trail_offset;
    double trail_price;
    double qty_percent;
    std::string_view comment;
    double qty;
    std::string_view oca_name;
    double profit_ticks;
    double loss_ticks;
    std::optional<std::string_view> comment_profit{};
    std::optional<std::string_view> comment_loss{};
    std::optional<std::string_view> comment_trailing{};
};
struct IntentExitCancelBracket {
    std::string_view exit_id;
    std::string_view from_entry;
    std::string_view comment;
    double qty_percent;
    double qty;
};
struct IntentCancel {
    std::string_view id;
};
struct IntentCancelAll {};
struct IntentOrder {
    std::string_view id;
    bool is_long;
    double qty;
    double limit_price;
    double stop_price;
    std::string_view oca_name;
    int oca_type;
    std::string_view comment;
};

// The six risk setter statements of PineStrategyHost (set_pine_risk_*), over
// their own argument types. Kept as ordered rows beside the commands because
// the generated order of statements is arbitrary and the percent flags are
// sticky in the setters.
struct IntentRiskDirection {
    int direction;
};
struct IntentRiskMaxConsLossDays {
    int value;
};
struct IntentRiskMaxDrawdown {
    double value;
    bool percent;
};
struct IntentRiskMaxIntradayLoss {
    double value;
    bool percent;
};
struct IntentRiskMaxIntradayFilledOrders {
    int limit;
};
struct IntentRiskMaxPositionSize {
    double value;
};

// The variant index is the row's tag and is folded into the hash.
using PineIntentPayload = std::variant<
    IntentEntry, IntentClose, IntentCloseToken, IntentCloseAll, IntentExit,
    IntentExitCancelBracket, IntentCancel, IntentCancelAll, IntentOrder,
    IntentRiskDirection, IntentRiskMaxConsLossDays, IntentRiskMaxDrawdown,
    IntentRiskMaxIntradayLoss, IntentRiskMaxIntradayFilledOrders,
    IntentRiskMaxPositionSize>;

// One captured call: what the script passed, the configuration the host held
// at the call, and the live point the call ran at. Used synchronously.
struct PineIntentRow {
    PineIntentPayload payload;
    PineStrategyConfig config;
    NativeCurrentPointView point;
};

// The paused-run fold is the only reader. Keep its exact input, not a hash
// of each statement: the starting hash is not known at capture time.
class PineIntentRows {
public:
    explicit PineIntentRows(const CacheDefaults::LinkWindows& policy)
        : bytes_(policy.intent_window_bytes, ::pineforge::detail::Store::intent) {}
    void configure(const std::string& directory, const ScratchIoPolicy& io) {
        bytes_.configure(directory, io);
    }
    void push_back(const PineIntentRow& row);
    void replay(BrokerStateHashSink& sink) const;
    void clear() noexcept { bytes_.truncate(0); count_ = 0; }
    std::size_t size() const noexcept { return count_; }
    std::size_t resident_bytes() const noexcept { return bytes_.resident_bytes(); }
private:
    MemlinkRows<std::uint8_t> bytes_;
    std::size_t count_ = 0;
};

// The state's kind tag (identity only, never read for its value).
inline const char kPineIntentStateKind = 0;

// The last pre-roll evaluation of the selected run `run` served by `owner`.
// Written only while `capturing`, which spans exactly one evaluation of a bar
// labelled before T. `rows` is that evaluation's alone: every pre-roll
// evaluation resets it, even a script that calls nothing, and a suppressed
// pre-roll tail resets it to an empty last-present evaluation.
struct PineIntentState : NativeHostState {
    PineIntentState(const NativeStrategyHost* owner_host, std::uint64_t native_run,
                    const std::string& directory)
        : NativeHostState(&kPineIntentStateKind), owner(owner_host), run(native_run),
          rows(NativeExecutionConsumer::bound(*owner_host).link_windows()) {
        rows.configure(directory, owner_host->scratch_io_policy_for_run());
    }

    const NativeStrategyHost* owner = nullptr;
    std::uint64_t run = 0;
    bool has_evaluation = false;
    bool capturing = false;
    bool replayed = false; // Part of the state hash; earlier calls never run again.
    std::int64_t label_ms = 0;
    PineStrategyConfig start_config{};
    PineStrategyConfig end_config{};
    PineReplayRiskConfig start_risk{};
    PineReplayRiskConfig end_risk{};
    NativeCurrentPointView terminal_point{};
    PineIntentRows rows;
    // Not part of the capture. The consumer has one host-state slot and a
    // selected run's capture holds it, so the other state the Pine layer parks
    // for a run is kept here: timeframe.change's N-day partitions
    // (TimeframeChangeState, pine_host_reads.hpp). Null until a call asks for
    // one. Like the slot's own occupant it is dropped with this state at the
    // next run's begin, and it is not hashed.
    std::unique_ptr<NativeHostState> timeframe_change;
};

// A selected pre-roll call the capture cannot take is the engine's fault, never
// the script's: it fails the run.
[[noreturn]] inline void intent_outside_bracket() {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                  "selected pre-roll command outside its capture bracket");
}
[[noreturn]] inline void intent_without_point() {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                  "selected pre-roll capture without a live callback point");
}
[[noreturn]] inline void intent_without_state() {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                  "selected pre-roll evaluation without its intent state");
}
[[noreturn]] inline void intent_without_spec() {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                  "selected run begin without a running spec for its intent state");
}

// Each row records the consumer's live point while the callback is active. No quiet bar moves
// what is read here and below, so none of it is a question to the run.
inline const NativeCurrentPointView* intent_live_point(const NativeStrategyHost& host) noexcept {
    return NativeExecutionConsumer::Unmoved(host).current_point();
}

// The intent state of the selected run `host` serves, or null: the run is not
// selected (OFF, or no consumer yet), is not running, parks no state, or parks
// one of another kind, owner or native run. A mismatch is never reused.
// Allocates nothing, so a const or hash read may ask.
inline PineIntentState* selected_intents(const NativeStrategyHost& host) noexcept {
    pf_selected_window_config_v1 window{};
    if (!NativeExecutionConsumer::selected_window_admitted(host, &window)) return nullptr;
    const NativeExecutionConsumer::Unmoved run(host);
    if (!run.running()) return nullptr;
    NativeHostState* const parked = run.host_state();
    if (parked == nullptr || parked->kind() != &kPineIntentStateKind) return nullptr;
    PineIntentState* const state = static_cast<PineIntentState*>(parked);
    const NativeRunSpec* const spec = run.state_spec();
    if (spec == nullptr || state->owner != &host || state->run != spec->identity.run_number)
        return nullptr;
    return state;
}

// Parks the state of a selected run, from on_native_run_begin: after the
// consumer's final pre-host reset, so it belongs to this run alone. Does nothing
// for a run that is not selected. The state is allocated before it is adopted
// (the adoption cannot fail), so an allocation failure propagates out of the
// begin hook and nothing is dropped silently.
inline void adopt_selected_intents(NativeStrategyHost& host, const std::string& directory) {
    pf_selected_window_config_v1 window{};
    if (!NativeExecutionConsumer::selected_window_admitted(host, &window)) return;
    NativeExecutionConsumer& consumer = NativeExecutionConsumer::bound(host);
    const NativeRunSpec* const spec = consumer.state_spec();
    if (spec == nullptr) intent_without_spec();
    consumer.adopt_host_state(
        std::make_unique<PineIntentState>(&host, spec->identity.run_number, directory));
}

// One command door's pre-roll capture. False: the call is not a selected
// pre-roll call (OFF, or a label inside the window), no payload was built, and
// the door runs exactly as it did. True: the payload built by `make_payload`,
// this call's configuration and the live point were appended, and the door
// returns before its legacy trading-window gate and before the adapter. A
// selected pre-roll call outside a capture bracket, with no state or no live
// point, fails as engine_invariant.
template <class MakePayload>
bool capture_pre_roll_command(const PineStrategyHost& host, std::int64_t label_ms,
                              const PineStrategyConfig& config, MakePayload&& make_payload) {
    pf_selected_window_config_v1 window{};
    if (!NativeExecutionConsumer::selected_window_admitted(host, &window)
        || label_ms >= window.start_ms) {
        return false;
    }
    PineIntentState* const state = selected_intents(host);
    if (state == nullptr || !state->capturing) intent_outside_bracket();
    const NativeCurrentPointView* const point = intent_live_point(host);
    if (point == nullptr) intent_without_point();
    state->rows.push_back(PineIntentRow{make_payload(), host.order_configuration(config), *point});
    return true;
}

// One risk setter statement's capture: a row while a pre-roll evaluation
// captures, nothing otherwise. The setter applies live either way.
template <class Payload>
void capture_risk_row(const PineStrategyHost& host, const PineStrategyConfig& config,
                      Payload&& payload) {
    PineIntentState* const state = selected_intents(host);
    if (state == nullptr || !state->capturing) return;
    const NativeCurrentPointView* const point = intent_live_point(host);
    if (point == nullptr) intent_without_point();
    state->rows.push_back(PineIntentRow{std::forward<Payload>(payload),
                                        host.order_configuration(config), *point});
}

// The recording target of a source evaluation labelled `label_ms`: the intent
// state and the live point it runs at. Both are null when the evaluation is not
// a selected pre-roll one (OFF, or a label inside the window). A selected
// pre-roll evaluation without its state or its point fails as engine_invariant.
struct PreRollEvaluation {
    PineIntentState* state = nullptr;
    const NativeCurrentPointView* point = nullptr;
};
inline PreRollEvaluation selected_pre_roll_evaluation(const NativeStrategyHost& host,
                                                      std::int64_t label_ms) {
    PreRollEvaluation found;
    pf_selected_window_config_v1 window{};
    if (!NativeExecutionConsumer::selected_window_admitted(host, &window)
        || label_ms >= window.start_ms) {
        return found;
    }
    found.state = selected_intents(host);
    if (found.state == nullptr) intent_without_state();
    found.point = intent_live_point(host);
    if (found.point == nullptr) intent_without_point();
    return found;
}

// Resets the buffer to one evaluation labelled `label_ms` that holds no rows:
// the bracket is closed, the configuration and risk configuration are the
// current ones at both ends, and the terminal point is the live one. A pre-roll
// evaluation opens its bracket on top of this; a suppressed tail leaves it as
// the empty last-present evaluation, so no earlier bar's signal outlives it.
inline void reset_intent_evaluation(PineIntentState& state, std::int64_t label_ms,
                                    const PineStrategyConfig& config,
                                    const PineReplayRiskConfig& risk,
                                    const NativeCurrentPointView& point) noexcept {
    state.rows.clear();
    state.has_evaluation = true;
    state.capturing = false;
    state.label_ms = label_ms;
    state.start_config = config;
    state.end_config = config;
    state.start_risk = risk;
    state.end_risk = risk;
    state.terminal_point = point;
}

// Closes a capture bracket when its evaluation's scope ends, normally or by
// exception. Only a flag is written, so the destructor cannot throw.
class IntentCaptureScope {
public:
    IntentCaptureScope(const NativeStrategyHost& host, bool opened) noexcept
        : host_(&host), opened_(opened) {}
    IntentCaptureScope(const IntentCaptureScope&) = delete;
    IntentCaptureScope& operator=(const IntentCaptureScope&) = delete;
    ~IntentCaptureScope() {
        if (!opened_) return;
        if (PineIntentState* const state = selected_intents(*host_)) state->capturing = false;
    }

private:
    const NativeStrategyHost* host_;
    bool opened_;
};

}  // namespace pineforge::source::detail
