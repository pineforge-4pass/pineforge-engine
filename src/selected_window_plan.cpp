// The selected primary planner (include/pineforge/selected_window_plan.hpp
// holds the contract). This file states how the two passes mirror the native
// consumer.
//
// Pass 1 walks the rows once. Per row it checks order and range, resolves the
// row's input and script intervals with the native memo (one calendar, one
// pairing, no per-row calendar or engine), and replays the consumer's script
// bucket (BucketWalk) to count the groups that open before T, the window
// callbacks a batch run will execute, and whether a pre-T group is still
// pending at the end. Pass 2 runs only when some pre-roll groups are trimmed
// away while others are kept: it replays the same walk, from a fresh memo and
// so the same answers, up to the first row of the first kept group. Auxiliary
// storage is a fixed set of scalars, the last row's two intervals, the parsed
// calendar and the memo's bounded tables; no row or bar is copied or kept.
//
// The retained count (count_selected_retained_primary) is pass 1 alone over rows
// the caller has already retained: the same clock admission (admit_clock) and
// the same row walk (walk_rows), with no F, no pre-roll request and no
// trimming. Its answer is the groups that opened before
// T plus the window groups the walk sealed, so for the rows a plan keeps it is
// that plan's fed_script_bars.

#include <pineforge/selected_window_plan.hpp>

#include <pineforge/native_calendar.hpp>

#include "native_calendar_memo.hpp"
#include "native_selected_epoch.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace pineforge {
inline namespace selected_window_plan_v1 {
namespace {

namespace nc = native_calendar;

constexpr std::int64_t kI53Max = (std::int64_t{1} << 53) - 1;

bool in_i53(std::int64_t value) noexcept { return value >= -kI53Max && value <= kI53Max; }

SelectedPrimaryPlan refusal(SelectedPlanStatus status, const char* option, int bound = -1,
                            std::int64_t value_ms = 0, std::int64_t previous_boundary_ms = 0,
                            std::int64_t next_boundary_ms = 0) {
    SelectedPrimaryPlan plan;
    plan.status = status;
    plan.option = option;
    plan.bound = bound;
    plan.value_ms = value_ms;
    plan.previous_boundary_ms = previous_boundary_ms;
    plan.next_boundary_ms = next_boundary_ms;
    return plan;
}

// The one calendar/input/script pairing the rows are grouped under.
struct Clock {
    nc::SessionCalendar calendar;
    nc::Timeframe input_tf;
    nc::Timeframe script_tf;
    bool passthrough = false;
    bool tolerant = true;
};

// The native session, timezone and timeframe grammar and the pairing. Both
// entries' requests (SelectedPlanRequest and SelectedRetainedRequest) carry the
// same six members this reads. Returns a refusal, or nothing with `clock`
// filled in. std::bad_alloc propagates; any other exception is contained as a
// named status, never a guessed value.
template <class Request>
std::optional<SelectedPrimaryPlan> admit_clock(const Request& request, Clock& clock) {
    // The adapter's spec builder: a missing or empty syminfo timezone is UTC, a
    // missing or empty session is 24x7. The session string is shared by the
    // alignment and the aggregation clock.
    const auto zone_name = request.engine_timezone.empty()
        ? std::string_view("UTC") : std::string_view(request.engine_timezone);
    const auto session_text = request.session.empty()
        ? std::string_view("24x7") : std::string_view(request.session);
    try {
        if (!nc::timezone_accepted(zone_name)) {
            return refusal(SelectedPlanStatus::CalendarUnsupported, "engine_timezone");
        }
        std::optional<nc::SessionCalendar> calendar = nc::parse_session(session_text, zone_name);
        if (!calendar) return refusal(SelectedPlanStatus::CalendarUnsupported, "session");
        if (request.restart_periods_each_year) calendar = calendar->restarting_periods_each_year();
        std::optional<nc::Timeframe> input_tf = nc::parse_timeframe(request.input_tf);
        if (!input_tf) return refusal(SelectedPlanStatus::RequestInvalid, "input_tf");
        std::optional<nc::Timeframe> script_tf = nc::parse_timeframe(request.script_tf);
        if (!script_tf) return refusal(SelectedPlanStatus::InternalError, "script_tf");
        const nc::TimeframeCompatibility pairing = nc::compatibility(*input_tf, *script_tf);
        const bool passthrough = pairing.pairing == nc::TimeframePairing::Passthrough;
        // A fixed input that does not divide the chart builds it too when the run
        // walks sub-bars. The run knows that and refuses the pair otherwise.
        if (!passthrough && !nc::pairing_aggregates(pairing)
            && !nc::can_straddle(*input_tf, *script_tf)) {
            return refusal(SelectedPlanStatus::CalendarUnsupported, "timeframes");
        }
        clock.calendar = std::move(*calendar);
        clock.input_tf = std::move(*input_tf);
        clock.script_tf = std::move(*script_tf);
        clock.passthrough = passthrough;
        clock.tolerant = request.feed_tolerant;
        return std::nullopt;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return refusal(SelectedPlanStatus::CalendarUnsupported, "calendar");
    }
}

// The consumer's timestamp_partition: no duration is known, every boundary is
// the row's own timestamp.
nc::NativeInterval raw_partition(std::int64_t timestamp) noexcept {
    return nc::NativeInterval{timestamp, timestamp, timestamp, timestamp, timestamp};
}

// The consumer's grouping for one row: input_interval_at(timestamp), then
// script_interval_at at that input interval's open. FeedTolerant on a
// Passthrough pairing is the raw partition for both; otherwise a failed lookup
// falls back to the same raw partition under FeedTolerant and is a failure
// without it.
bool resolve_row(const Clock& clock, nc::SessionDayMemo& memo, std::int64_t timestamp,
                 nc::NativeInterval& input, nc::NativeInterval& script) {
    if (clock.tolerant && clock.passthrough) {
        input = raw_partition(timestamp);
        script = raw_partition(input.open_ms);
        return true;
    }
    std::optional<nc::NativeInterval> held =
        nc::interval_containing(clock.calendar, clock.input_tf, timestamp, memo);
    if (!held && clock.tolerant) held = raw_partition(timestamp);
    if (!held) return false;
    input = *held;
    held = nc::chart_for_input(clock.calendar, clock.script_tf, clock.input_tf, input.open_ms, memo);
    if (!held && clock.tolerant) held = raw_partition(input.open_ms);
    if (!held) return false;
    script = *held;
    return true;
}

// The script period that holds T, as in_partial_start_period reads it.
std::optional<nc::NativeInterval> start_period_at(const Clock& clock, nc::SessionDayMemo& memo,
                                                  std::int64_t start_ms) {
    return nc::start_period_inputs(
        nc::interval_containing(clock.calendar, clock.script_tf, start_ms, memo), clock.calendar,
        clock.script_tf, clock.input_tf, clock.tolerant && clock.passthrough, start_ms, memo);
}

// The consumer's script bucket, replayed without its OHLC aggregate: the same
// has-data / key / interval / last-accepted-input state that contribute_input,
// seal_stale_script, seal_script and pump_batch's closing rule read, so the
// groups it opens and the callbacks it seals are the ones a batch run
// delivers. A group's key (what a later row is compared with) and label (what
// the sealed bar is published under) are separate even though both are the
// script interval's open_ms here. Classify a group by its published open,
// even when the first available input is later.
class BucketWalk {
public:
    explicit BucketWalk(std::int64_t start_ms) noexcept : start_ms_(start_ms) {}

    // Return whether this input opened a new group.
    bool feed(const nc::NativeInterval& input, const nc::NativeInterval& script) noexcept {
        const std::int64_t script_key = script.open_ms;
        // seal_stale_script: the first input of a later group seals a pending
        // one (LazyComplete) before it contributes.
        if (open_ && key_ != script_key) seal();
        const bool opened = !open_;
        if (opened) {
            open_ = true;
            before_ = script.open_ms < start_ms_;
            key_ = script_key;
            label_ = script.open_ms;
            script_ = script;
            if (before_) {
                if (opened_before_ == 0) {
                    first_key_ = key_;
                    first_label_ = label_;
                }
                ++opened_before_;
                last_before_label_ = label_;
            }
            opened_key_ = key_;
            opened_label_ = label_;
        }
        input_ = input;
        // contribute_input: an input that reaches the script interval's next
        // period open seals the group (Confirmed).
        if (input.next_period_open_ms >= script_.next_period_open_ms) seal();
        return opened;
    }

    // pump_batch's closing rule (final_script_session_closed): the final input,
    // the row at `at`, reaches the pending group's last traded close, or it is
    // the print at the close. Any other pending group is never sealed.
    void finish(const Clock& clock, std::int64_t at, nc::SessionDayMemo& memo) {
        if (open_ && nc::trading_ends_with(clock.calendar, script_, input_, at, memo)) seal();
    }

    std::uint64_t opened_before() const noexcept { return opened_before_; }
    std::uint64_t sealed_window() const noexcept { return sealed_window_; }
    bool pending_before() const noexcept { return open_ && before_; }
    std::int64_t first_key() const noexcept { return first_key_; }
    std::int64_t first_label() const noexcept { return first_label_; }
    std::int64_t last_before_label() const noexcept { return last_before_label_; }
    std::int64_t opened_key() const noexcept { return opened_key_; }
    std::int64_t opened_label() const noexcept { return opened_label_; }

private:
    void seal() noexcept {
        if (!before_) ++sealed_window_;
        open_ = false;
    }

    std::int64_t start_ms_;
    bool open_ = false;    // the consumer's script_.has_data && !script_.sealed
    bool before_ = false;  // the pending group's label precedes T
    std::int64_t key_ = 0;
    std::int64_t label_ = 0;
    nc::NativeInterval script_{};
    nc::NativeInterval input_{};  // last_accepted_input_
    std::uint64_t opened_before_ = 0;
    std::uint64_t sealed_window_ = 0;
    std::int64_t first_key_ = 0;
    std::int64_t first_label_ = 0;
    std::int64_t last_before_label_ = 0;
    std::int64_t opened_key_ = 0;
    std::int64_t opened_label_ = 0;
};

// Pass 1, the one row walk the planner and the retained count share: each row's
// order and range, its input and script intervals, and the consumer's script
// bucket (BucketWalk). `floor_ms` is the planner's F (a row below it is
// refused); the retained count has none. Returns a refusal, or nothing with the
// walk finished (pump_batch's closing rule applied) and `first_window_row` the
// index of the first non-omitted row at or after T, or `count` when there is none.
std::optional<SelectedPrimaryPlan> walk_rows(const Bar* rows, std::size_t count,
                                             const Clock& clock, nc::SessionDayMemo& memo,
                                             BucketWalk& walk, std::optional<std::int64_t> floor_ms,
                                             std::int64_t start_ms, std::int64_t end_ms,
                                             std::size_t& first_window_row) {
    using Status = SelectedPlanStatus;
    first_window_row = count;  // count: no row at or after T
    const auto start_period = start_period_at(clock, memo, start_ms);
    std::int64_t last_fed_ms = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::int64_t at = rows[i].timestamp;
        if (i != 0 && !(at > rows[i - 1].timestamp)) {
            return refusal(Status::RowsUnordered, "rows", -1, at, rows[i - 1].timestamp);
        }
        if (floor_ms && at < *floor_ms) {
            return refusal(Status::FeedRangeInvalid, "rows", 2, at, *floor_ms, end_ms);
        }
        if (nc::in_partial_start_period(start_period, start_ms, at)) continue;
        nc::NativeInterval input;
        nc::NativeInterval script;
        if (!resolve_row(clock, memo, at, input, script)) {
            return refusal(Status::CalendarUnsupported, "rows", -1, at);
        }
        // The bar that opens last before the end is whole, so its rows can lie
        // at or after the end.
        if (at >= end_ms && script.open_ms >= end_ms) {
            return refusal(Status::FeedRangeInvalid, "rows", 1, at, floor_ms.value_or(0), end_ms);
        }
        walk.feed(input, script);
        last_fed_ms = at;
        if (first_window_row == count && at >= start_ms) first_window_row = i;
    }
    walk.finish(clock, last_fed_ms, memo);
    return std::nullopt;
}

SelectedPrimaryPlan plan_rows(const Bar* rows, std::size_t count, const SelectedPlanRequest& request,
                              const Clock& clock) {
    using Status = SelectedPlanStatus;
    const std::int64_t start_ms = request.start_ms;
    const std::int64_t end_ms = request.end_ms;
    const std::int64_t fed_start_ms = request.fed_start_ms;

    // Pass 1. The memo starts fresh so pass 2 asks the same questions in the
    // same order and gets the same answers.
    nc::SessionDayMemo memo;
    BucketWalk walk(start_ms);
    std::size_t first_window_row = count;  // count: no row at or after T
    if (std::optional<SelectedPrimaryPlan> refused = walk_rows(
            rows, count, clock, memo, walk, fed_start_ms, start_ms, end_ms, first_window_row)) {
        return std::move(*refused);
    }

    const std::uint64_t available = walk.opened_before();
    const std::uint64_t used = std::min<std::uint64_t>(request.preroll_bars, available);
    const std::uint64_t trimmed = available - used;
    const std::uint64_t window_script = walk.sealed_window();
    const auto start_period = start_period_at(clock, memo, start_ms);

    // The first kept row: the first row of the first kept pre-T group, or with
    // no kept group the first row at or after T (trim_start is then T itself).
    std::size_t trim_index = first_window_row;
    std::int64_t trim_key = start_ms;
    std::int64_t trim_label = 0;
    if (used != 0 && trimmed == 0) {
        trim_index = 0;
        trim_key = walk.first_key();
        trim_label = walk.first_label();
    } else if (used != 0) {
        memo.reset();
        BucketWalk again(start_ms);
        bool found = false;
        for (std::size_t i = 0; i < count && !found; ++i) {
            const std::int64_t at = rows[i].timestamp;
            if (nc::in_partial_start_period(start_period, start_ms, at)) continue;
            nc::NativeInterval input;
            nc::NativeInterval script;
            if (!resolve_row(clock, memo, at, input, script)) {
                return refusal(Status::InternalError, "rows", -1, at);
            }
            if (again.feed(input, script) && script.open_ms < start_ms
                && again.opened_before() == trimmed + 1) {
                found = true;
                trim_index = i;
                trim_key = again.opened_key();
                trim_label = again.opened_label();
            }
        }
        if (!found) return refusal(Status::InternalError, "rows");
    }

    SelectedPrimaryPlan plan;
    plan.status = Status::Ok;
    plan.supplied_input_bars = count;
    plan.supplied_script_bars = available + window_script;
    plan.available_script_bars = available;
    plan.used_script_bars = used;
    plan.trimmed_script_bars = trimmed;
    plan.trim_index = trim_index;
    plan.fed_script_bars = used + window_script;
    // trim_index is a physical offset. The cut period between the retained
    // preroll and the window remains in the array but is never consumed.
    plan.preroll_input_bars = first_window_row - trim_index;
    while (plan.preroll_input_bars != 0 && nc::in_partial_start_period(
               start_period, start_ms, rows[trim_index + plan.preroll_input_bars - 1].timestamp))
        --plan.preroll_input_bars;
    plan.window_input_bars = count - first_window_row;
    plan.fed_input_bars = plan.preroll_input_bars + plan.window_input_bars;
    plan.window_script_bars = window_script;
    plan.trim_start_ms = used != 0 ? trim_key : start_ms;
    if (used != 0) {
        plan.preroll_first_bar_ms = trim_label;
        plan.preroll_last_bar_ms = walk.last_before_label();
    }
    if (count != 0) {
        plan.supplied_first_data_ms = rows[0].timestamp;
        plan.supplied_last_data_ms = rows[count - 1].timestamp;
    }
    if (trim_index < count) {
        plan.fed_first_data_ms = rows[trim_index].timestamp;
        plan.fed_last_data_ms = rows[(plan.window_input_bars ? count
                                     : trim_index + plan.preroll_input_bars) - 1].timestamp;
    }
    if (first_window_row < count) {
        plan.window_first_data_ms = rows[first_window_row].timestamp;
        plan.window_last_data_ms = rows[count - 1].timestamp;
    }
    plan.shortfall = available < request.preroll_bars;
    // A pre-T group nothing seals is completed once at T from its own retained
    // aggregate: only when it is a kept group.
    plan.complete_pending_preroll_at_horizon = used != 0 && walk.pending_before();
    return plan;
}

SelectedRetainedCount retained_refusal(SelectedPlanStatus status, const char* option) {
    return {status, option};
}

// Keep the planner's own boundary values when returning a count refusal.
SelectedRetainedCount retained_refusal(const SelectedPrimaryPlan& refused_plan) {
    SelectedRetainedCount refused;
    refused.status = refused_plan.status;
    refused.option = refused_plan.option;
    refused.bound = refused_plan.bound;
    refused.value_ms = refused_plan.value_ms;
    refused.previous_boundary_ms = refused_plan.previous_boundary_ms;
    refused.next_boundary_ms = refused_plan.next_boundary_ms;
    return refused;
}

// Both counts classify T in the shared walk. Only a bounded feed checks E.
SelectedRetainedCount count_rows(const Bar* rows, std::size_t count,
                                 const SelectedRetainedRequest& request, const Clock& clock,
                                 bool unbounded_end) {
    nc::SessionDayMemo memo;
    const std::int64_t end_ms =
        unbounded_end ? std::numeric_limits<std::int64_t>::max() : request.end_ms;
    BucketWalk walk(request.start_ms);
    std::size_t first_window_row = count;
    if (std::optional<SelectedPrimaryPlan> refused =
            walk_rows(rows, count, clock, memo, walk, std::nullopt, request.start_ms,
                      end_ms, first_window_row)) {
        return retained_refusal(*refused);
    }

    SelectedRetainedCount counted;
    counted.status = SelectedPlanStatus::Ok;
    counted.script_bars = walk.opened_before() + walk.sealed_window();
    return counted;
}

}  // namespace

SelectedPrimaryPlan plan_selected_primary(const Bar* rows, std::size_t count,
                                         const SelectedPlanRequest& request) {
    using Status = SelectedPlanStatus;
    const std::int64_t start_ms = request.start_ms;
    const std::int64_t end_ms = request.end_ms;
    const std::int64_t fed_start_ms = request.fed_start_ms;

    if (!nc::parse_timeframe(request.script_tf)) return refusal(Status::RequestInvalid, "script_tf");
    if (request.input_tf.empty()) return refusal(Status::RequestInvalid, "input_tf");
    if (!in_i53(start_ms)) return refusal(Status::RequestInvalid, "start_ms", 0, start_ms);
    if (!in_i53(end_ms)) return refusal(Status::RequestInvalid, "end_ms", 1, end_ms);
    if (!in_i53(fed_start_ms)) {
        return refusal(Status::RequestInvalid, "fed_start_ms", 2, fed_start_ms);
    }
    if (!(start_ms < end_ms)) {
        return refusal(Status::RequestInvalid, "end_ms", 1, end_ms, start_ms);
    }
    if (!(fed_start_ms <= start_ms)) {
        return refusal(Status::RequestInvalid, "fed_start_ms", 2, fed_start_ms, 0, start_ms);
    }
    if ((rows == nullptr && count != 0)
        || static_cast<std::uint64_t>(count) > static_cast<std::uint64_t>(kI53Max)) {
        return refusal(Status::RequestInvalid, "rows");
    }

    Clock clock;
    if (std::optional<SelectedPrimaryPlan> refused = admit_clock(request, clock)) {
        return std::move(*refused);
    }
    try {
        return plan_rows(rows, count, request, clock);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return refusal(Status::InternalError, "calendar");
    }
}

namespace {

// Share request and clock admission between the retained count and batch execution.
SelectedRetainedCount count_retained(const Bar* rows, std::size_t count,
                                     const SelectedRetainedRequest& request, bool unbounded_end) {
    using Status = SelectedPlanStatus;

    if (!nc::parse_timeframe(request.script_tf)) {
        return retained_refusal(Status::RequestInvalid, "script_tf");
    }
    if (request.input_tf.empty()) return retained_refusal(Status::RequestInvalid, "input_tf");
    if (!in_i53(request.start_ms)) return retained_refusal(Status::RequestInvalid, "start_ms");
    if (!unbounded_end) {
        if (!in_i53(request.end_ms)) return retained_refusal(Status::RequestInvalid, "end_ms");
        if (!(request.start_ms < request.end_ms)) {
            return retained_refusal(Status::RequestInvalid, "end_ms");
        }
    }
    if ((rows == nullptr && count != 0)
        || static_cast<std::uint64_t>(count) > static_cast<std::uint64_t>(kI53Max)) {
        return retained_refusal(Status::RequestInvalid, "rows");
    }

    Clock clock;
    if (std::optional<SelectedPrimaryPlan> refused = admit_clock(request, clock)) {
        return retained_refusal(*refused);
    }
    try {
        return count_rows(rows, count, request, clock, unbounded_end);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return retained_refusal(Status::InternalError, "calendar");
    }
}

}  // namespace

SelectedRetainedCount count_selected_retained_primary(const Bar* rows, std::size_t count,
                                                      const SelectedRetainedRequest& request) {
    return count_retained(rows, count, request, /*unbounded_end=*/false);
}

SelectedRetainedCount count_selected_batch(const Bar* rows, std::size_t count,
                                            const SelectedRetainedRequest& request) {
    return count_retained(rows, count, request, /*unbounded_end=*/true);
}

}  // inline namespace selected_window_plan_v1
}  // namespace pineforge
