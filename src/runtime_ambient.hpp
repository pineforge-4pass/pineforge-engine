#pragma once
/*
 * runtime_ambient.hpp -- RUNTIME-PRIVATE header (src/, never installed).
 *
 * The library's per-thread runtime state, kept in one block (the per-pump state cache):
 * the TA bar context (ta::bar_context), the EMA seeding default
 * (ta::ema_na_warmup_flag) and the chart's native day partition
 * (active_native_day_partition). Their accessors keep their signatures and
 * their answers; what moved is where the state lives while a run pumps.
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
};

// The calling thread's state: the block in force, and the thread's own.
// Constant-initialized (no TLS initializer runs), defined in
// ta_extremes_volume.cpp beside ta::bar_context, its most frequent reader.
struct ThreadRuntimeAmbient {
    RuntimeAmbient* installed = nullptr;  // a pump's block, or null: `own`
    RuntimeAmbient own{};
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
    AmbientBarContextScope(RuntimeAmbient* block, long long bar_index, long long origin) noexcept
        : block_(block), prior_(block ? block->bar_context : ta::bar_context()) {
        ta::BarContext& context = block_ ? block_->bar_context : ta::bar_context();
        context.installed = true;
        context.bar_index = bar_index;
        context.origin = origin;
    }
    ~AmbientBarContextScope() {
        (block_ ? block_->bar_context : ta::bar_context()) = prior_;
    }
    AmbientBarContextScope(const AmbientBarContextScope&) = delete;
    AmbientBarContextScope& operator=(const AmbientBarContextScope&) = delete;

private:
    RuntimeAmbient* block_;
    ta::BarContext prior_;
    detail::MapBarContextScope map_context_;
};

// Whether the chart symbol's day starts at a roll before its first trade, as
// a host declares it for the symbol on a handle with set_syminfo_metadata
// under kDayRollMetadataKey: 1 yes, the lead the session string implies (as
// before); 0 no, the day, its D bar and its intraday grid start at the session
// open and the day's last bucket ends at the close; any other value, or none,
// leaves it unset, which keeps the lead. A data feed decides it, not the
// session string: one session string serves feeds of both kinds.
inline constexpr const char* kDayRollMetadataKey = "day_starts_before_first_trade";
inline constexpr signed char kDayRollUnset = -1;
inline constexpr signed char kDayRollNo = 0;
inline constexpr signed char kDayRollYes = 1;

inline const std::string& day_roll_key() {
    static const std::string key(kDayRollMetadataKey);
    return key;
}

inline signed char day_roll_from_metadata(double value) noexcept {
    return value == 0.0 ? kDayRollNo : value == 1.0 ? kDayRollYes : kDayRollUnset;
}

// The calling thread's declared day roll; defined in timeframe.cpp.
extern thread_local signed char tl_day_roll;

// The day stamp's lead (timeframe.cpp, session_day_stamp_offset_minutes) under
// the declared day roll: the session string's `lead`, or none where the host
// declared that the day starts at the first trade. Only a session with a lead
// reads the declared value.
inline int declared_stamp_lead(int lead) noexcept {
    return lead != 0 && tl_day_roll == kDayRollNo ? 0 : lead;
}

// Holds a declared day roll on the calling thread for its lifetime, then the
// value held before. The engine opens one around each public call with its
// handle's value (the metadata value; NaN when none), so everything the call
// computes for the chart symbol reads the same day: the day partition it
// prepares, the requested-timeframe grids, the script's bars. The requested
// context of another symbol opens one with kDayRollUnset, so the chart
// symbol's fact never reaches the clock of the symbol it requests.
class DayRollScope {
public:
    explicit DayRollScope(signed char day_roll) noexcept : prior_(tl_day_roll) {
        tl_day_roll = day_roll;
    }
    explicit DayRollScope(double metadata_value) noexcept
        : DayRollScope(day_roll_from_metadata(metadata_value)) {}
    ~DayRollScope() { tl_day_roll = prior_; }
    DayRollScope(const DayRollScope&) = delete;
    DayRollScope& operator=(const DayRollScope&) = delete;

private:
    signed char prior_;
};

}  // namespace internal
}  // namespace pineforge
