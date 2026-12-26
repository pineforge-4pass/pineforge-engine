#pragma once
/*
 * runtime_ambient.hpp -- RUNTIME-PRIVATE header (src/, never installed).
 *
 * The library's per-thread runtime state, kept in one block (the per-pump state cache):
 * the TA bar context (ta::bar_context), the EMA seeding default (ta::ema_na_warmup_flag),
 * the chart's native day partition (active_native_day_partition), the bar that a full map
 * names and the bounds of lists (detail::list_limits). Their accessors keep their signatures
 * and their answers; what moved is where the state lives while a run pumps.
 *
 * A host sets these around each calculation it runs -- the Pine host around
 * every script bar it publishes -- and each of those writes used to be a
 * thread-local access, which a strategy module loaded with dlopen pays as a
 * TLS-descriptor call: nine a bar for the three scopes the Pine host opens.
 * Now the thread holds one pointer to the block in force: its own, or the
 * block of the consumer whose pump is running on it
 * (NativeExecutionConsumer::pump_ambient). A host that holds that block
 * writes it as plain memory. Every reader still finds the block through the
 * thread's pointer, so it reads exactly the values it read before, and each
 * thread keeps its own state: one handle per thread, and any number of
 * handles taking turns on one thread.
 *
 * An installed block is a window onto the thread's state. Installing it
 * copies the values in force into it; removing it copies what it holds back
 * into the block it covered and makes that block current again. So code that
 * writes through the accessors inside a pump leaves the thread exactly as it
 * would have without the window, and pumps nest (another engine's, run from a
 * callback, covers this one until it returns).
 */

#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>
#include <pineforge/map_capacity.hpp>

namespace pineforge {
namespace internal {

struct RuntimeAmbient {
    const NativeDayPartition* day_partition = nullptr;
    bool ema_na_warmup = false;
    ta::BarContext bar_context{};
    detail::MapBarContext map_bar{};
    const detail::ListLimits* run_limits = nullptr;  // while a call of a run is on
    detail::ListLimits caller_limits{};              // between the calls

    // Answers what was in force. A host that is called has been made, so its
    // defaults no longer stand beside the caller's choices.
    const detail::ListLimits* exchange_limits(const detail::ListLimits* run) noexcept {
        if (!run_limits)
            caller_limits.array.usual = caller_limits.matrix.usual = caller_limits.map.usual = 0;
        const auto* const before = run_limits;
        run_limits = run;
        return before;
    }
};

// The calling thread's state: the block in force, and the thread's own.
// Constant-initialized (no TLS initializer runs), defined in
// ta_extremes_volume.cpp beside ta::bar_context, its most frequent reader.
struct ThreadRuntimeAmbient {
    RuntimeAmbient* installed = nullptr;  // a pump's block, or null: `own`
    RuntimeAmbient own{};
    // ta::previous_bar_close. No block carries it: the bar scopes set it and
    // put it back themselves.
    double previous_close = std::numeric_limits<double>::quiet_NaN();
};
extern thread_local ThreadRuntimeAmbient tl_runtime_ambient;

// The block in force on the calling thread.
inline RuntimeAmbient& runtime_ambient() noexcept {
    ThreadRuntimeAmbient& thread = tl_runtime_ambient;
    return thread.installed ? *thread.installed : thread.own;
}

// Makes `block` the calling thread's block in force, holding the values that
// were in force; answers the block it now covers (null: the thread's own).
RuntimeAmbient* install_runtime_ambient(RuntimeAmbient& block) noexcept;
// Copies what `block` holds into the block it covered and makes that one
// current again. `covered` is install_runtime_ambient's answer.
void uninstall_runtime_ambient(RuntimeAmbient& block, RuntimeAmbient* covered) noexcept;

// The partition active_native_day_partition answers once `partition` is set:
// set_active_native_day_partition keeps no empty one.
inline const NativeDayPartition* active_day_partition_value(
        const NativeDayPartition* partition) noexcept {
    return partition != nullptr && !partition->stamps.empty() ? partition : nullptr;
}

// The three scopes a host opens around a calculation, written on a pump's
// block when it has one (NativeExecutionConsumer::pump_ambient) and through
// the accessors otherwise -- the second path is NativeDayPartitionScope, the
// raised ta::ema_na_warmup_flag() and ta::BarContextScope exactly, access for
// access. Either way the field holds the scope's value until the scope ends
// and then the value it held before.
class AmbientDayPartitionScope {
public:
    AmbientDayPartitionScope(RuntimeAmbient* block, const NativeDayPartition* partition) noexcept
        : block_(block),
          prior_(block ? block->day_partition : set_active_native_day_partition(partition)) {
        if (block_) block_->day_partition = active_day_partition_value(partition);
    }
    ~AmbientDayPartitionScope() {
        if (block_) block_->day_partition = prior_;
        else set_active_native_day_partition(prior_);
    }
    AmbientDayPartitionScope(const AmbientDayPartitionScope&) = delete;
    AmbientDayPartitionScope& operator=(const AmbientDayPartitionScope&) = delete;

private:
    RuntimeAmbient* block_;
    const NativeDayPartition* prior_;
};

class AmbientEmaSeedingScope {
public:
    // A request can ask for a warmup without overriding the enclosing
    // calculation's choice. Explicit settings use the constructor below.
    static AmbientEmaSeedingScope raise(RuntimeAmbient* block, bool requested) noexcept {
        return AmbientEmaSeedingScope(
            block, requested || (block ? block->ema_na_warmup : ta::ema_na_warmup_flag()));
    }

    AmbientEmaSeedingScope(RuntimeAmbient* block, bool na_warmup) noexcept
        : block_(block), prior_(block ? block->ema_na_warmup : ta::ema_na_warmup_flag()) {
        (block_ ? block_->ema_na_warmup : ta::ema_na_warmup_flag()) = na_warmup;
    }
    ~AmbientEmaSeedingScope() {
        (block_ ? block_->ema_na_warmup : ta::ema_na_warmup_flag()) = prior_;
    }
    AmbientEmaSeedingScope(const AmbientEmaSeedingScope&) = delete;
    AmbientEmaSeedingScope& operator=(const AmbientEmaSeedingScope&) = delete;

private:
    RuntimeAmbient* block_;
    bool prior_;
};

class AmbientBarContextScope {
public:
    AmbientBarContextScope(RuntimeAmbient* block, long long bar_index, long long origin,
                           double previous_close = na<double>()) noexcept
        : block_(block), prior_(in_force().bar_context), prior_map_(in_force().map_bar),
          close_(tl_runtime_ambient.previous_close), prior_close_(close_) {
        RuntimeAmbient& ambient = in_force();
        ambient.bar_context.installed = true;
        ambient.bar_context.bar_index = bar_index;
        ambient.bar_context.origin = origin;
        ambient.map_bar.use_ambient_context = true;  // a full map names this bar
        close_ = previous_close;
    }
    ~AmbientBarContextScope() {
        RuntimeAmbient& ambient = in_force();
        ambient.map_bar = prior_map_;
        ambient.bar_context = prior_;
        close_ = prior_close_;
    }
    AmbientBarContextScope(const AmbientBarContextScope&) = delete;
    AmbientBarContextScope& operator=(const AmbientBarContextScope&) = delete;

private:
    RuntimeAmbient& in_force() const noexcept { return block_ ? *block_ : runtime_ambient(); }

    RuntimeAmbient* block_;
    ta::BarContext prior_;
    detail::MapBarContext prior_map_;
    double& close_;       // the thread's, looked up once a scope
    double prior_close_;
};

}  // namespace internal

inline namespace engine_script_run_v23 { class NativeStrategyHost; }

namespace internal {

// The bar a request's expression is reading, whichever symbol was requested.
// The expression can run another engine, so a reader checks that `engine` is
// its own.
struct RequestedBar {
    const NativeStrategyHost& engine;
    int sec_id;                             // -1: a request made while the script runs
    const std::string& timeframe;           // as registered; empty is the chart's
    const TimeframeAggregator& aggregator;  // cuts the request's bars from its rows
    std::int64_t index;                     // in the request's own series, from 0
    std::int64_t open_ms;
    // Its end, where the hours in force are not those of its symbol, else na.
    std::int64_t end_ms = na<std::int64_t>();
};

// The calling thread's requested bar, null outside every request; defined in
// timeframe.cpp.
extern thread_local const RequestedBar* tl_requested_bar;

// Names the requested bar on the calling thread for its lifetime, then the
// one named before.
class RequestedBarScope {
public:
    explicit RequestedBarScope(const RequestedBar& bar) noexcept
        : bar_(bar), prior_(tl_requested_bar) {
        tl_requested_bar = &bar_;
    }
    template<class State>
    RequestedBarScope(const NativeStrategyHost& engine, const State& state, std::int64_t index,
                      std::int64_t open_ms) noexcept
        : RequestedBarScope(RequestedBar{engine, state.sec_id, state.tf, state.aggregator,
                                         index, open_ms}) {}
    ~RequestedBarScope() { tl_requested_bar = prior_; }
    RequestedBarScope(const RequestedBarScope&) = delete;
    RequestedBarScope& operator=(const RequestedBarScope&) = delete;

private:
    RequestedBar bar_;
    const RequestedBar* prior_;
};

// Whether a calculation asks for the date or the clock of its bar. A host that wants to know puts the bar's stamp
// here, and local_hour() and its sisters (session_time.hpp) note a question about it. Defined in session_time.cpp.
struct ClockQuestion {
    std::int64_t stamp = std::numeric_limits<std::int64_t>::min();  // no bar's: nobody wants to know
    bool asked = false;
};

extern thread_local ClockQuestion tl_clock_question;

}  // namespace internal
}  // namespace pineforge
