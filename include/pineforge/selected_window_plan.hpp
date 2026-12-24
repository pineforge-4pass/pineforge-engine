#pragma once

#include <pineforge/bar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

// The selected primary planner: from the supplied primary rows and one
// selected-window request, which rows a selected run keeps and what the native
// consumer will execute over them. Pure and read-only: it constructs no
// strategy or engine, runs no host callback, hashes nothing, opens no feed or
// artifact, and reads only the rows' timestamps. The caller owns the row array;
// the result owns its values. An allocation failure (std::bad_alloc)
// propagates; any other exception of the native calendar becomes a status,
// never a guessed value.
//
// Grouping is the consumer's own (NativeExecutionConsumer for a batch run): the
// input interval at the row's timestamp, then the script interval at that input
// interval's open, both from native_calendar and its session-day memo. A fixed
// input that does not divide the chart goes to the interval it last trades in. A
// group's key is the script interval's open_ms, and so is its label, the time
// that the chart bar shows. Only a bar of several days joined from smaller rows
// shows its first day that trades, by the hours and the market's own days.
// A FeedTolerant run that joins rows of days or longer reads each one at the opening
// of the session that its stamp stands for: at midnight it carries only a date. T,
// the groups and the counts read it there, too. The order of the rows, E and F are
// checked on the stamps as supplied, and the data times of the plan are these.
// A FeedTolerant request on a Passthrough pairing
// groups on each row's own timestamp; otherwise a failed interval lookup falls
// back to that raw partition under FeedTolerant and is a refusal without it. The
// groups a run executes follow the consumer's three seal rules: an input that
// reaches the script interval's next_period_open, the first input of a later
// group, and, at the end of the batch, a final input that reaches the script
// interval's last_traded_close or is the print at the close, a group of its own.
// A bar that a session cuts short keeps the rows that still share its open.
// The market's own days (SelectedPlanDays) can end the last group before its
// usual hours do. A final window group none of them seals is never executed and
// is not counted.
//
// Admission order: the script timeframe, any the native grammar reads,
// and an explicit input timeframe; T/E/F as signed 53-bit
// integers with T < E and F <= T; the row array; the native
// session, timezone and timeframe grammar and the pairing;
// the rows, which must increase strictly from F on.
// engine_timezone, the market's zone, dates the bars. chart_timezone is the zone
// a script's clock times are shown in and decides nothing here. preroll_bars is
// any number: the rows before T say how many of them there are.
// T, E and F can lie inside a chart period. A period belongs to the window in
// which it opens, by its label.
// When T falls inside a chart period, the window begins with the next one, and
// the cut period is the last pre-roll group.
// The period that opens last before E is whole too, so its rows can lie at or
// after E. A row there that opens a later period is refused.
// T itself stays the report anchor.
//
// With status Ok the plan names an E, or else an F, at which no chart bar opens:
// bound 1 or 2, value_ms = that time, previous_boundary_ms and next_boundary_ms = the
// chart openings before and behind it. T is never named. With E and F at openings
// bound is -1 and the three are zero. The openings are those of the plan's own bars:
// by the hours, the market's own days and the count of weeks and months in each year,
// at the times that the bars show. An intraday chart's go on in even steps outside the
// hours. They need no rows. Only a chart whose bars the trading dates count has them
// from the rows, and from the scheduled dates where there are none.
//
// On a refusal only status, option, bound, value_ms, previous_boundary_ms and
// next_boundary_ms are set; every count is zero. `option` names the faulty
// request member:
//   RequestInvalid       script_tf, input_tf, start_ms, end_ms, fed_start_ms,
//                        rows. A bound
//                        carries bound 0/1/2 and value_ms; end_ms <= start_ms
//                        carries previous_boundary_ms = T, fed_start_ms > T
//                        carries next_boundary_ms = T.
//   CalendarUnsupported  engine_timezone
//                        (grammar), session (grammar), calendar (a native
//                        calendar exception), timeframes (a pairing the
//                        consumer does not group), rows (no input
//                        or script interval holds a row, or no first row
//                        gives the pre-roll asked for on a chart whose bars
//                        the trading dates count; value_ms = the row's
//                        timestamp).
//   BoundaryUnaligned    kept for its number. No plan answers it, because a
//                        bound can lie anywhere.
//   FeedRangeInvalid     rows; bound 2 below F, bound 1 at or after E in a
//                        period that opens there too, value_ms =
//                        the row's timestamp, previous_boundary_ms = F,
//                        next_boundary_ms = E.
//   RowsUnordered        rows; value_ms = the row's timestamp,
//                        previous_boundary_ms = the row before it.
//   InternalError        a native exception outside the admission step, or a
//                        state the plan's own two passes disagree on.
//
// The plan is a prediction, not a count: the actual executed counts are the
// consumer's observed counters, which must later equal it. A pending PRE-T
// group that nothing seals is completed once at the accepted T from its own
// retained aggregate (the consumer integration, a separate change, must do that
// without synthetic prices, orders or fills and before capture);
// complete_pending_preroll_at_horizon says it is needed. An OFF run never
// uses this planner.

namespace pineforge {
inline namespace selected_window_plan_v1 {

enum class SelectedPlanStatus { Ok, RequestInvalid, CalendarUnsupported,
    BoundaryUnaligned, FeedRangeInvalid, RowsUnordered, InternalError };
struct SelectedPlanRequest {
    std::int64_t start_ms, end_ms, fed_start_ms;
    std::uint32_t preroll_bars;
    std::string input_tf, script_tf, chart_timezone, engine_timezone, session;
    bool feed_tolerant = true;
    bool restart_periods_each_year = false;  // As in the run's NativeRunSpec.
    // As in the run of a script: a FeedTolerant chart of days, weeks or months that is joined from
    // shorter rows holds those inside the hours alone, or all of them where the symbol's session_kind
    // is "extended" or its hours put a night in front of the day. The numbers and data times of
    // supplied and fed rows still take in every row that the caller hands over, and so do the counts
    // of rows before and from T on.
    bool hours_alone = false;
};
struct SelectedPrimaryPlan {
    SelectedPlanStatus status = SelectedPlanStatus::InternalError;
    std::string option;
    int bound = -1; // 0=T, 1=E, 2=F, -1=no boundary detail
    std::int64_t value_ms = 0, previous_boundary_ms = 0, next_boundary_ms = 0;
    std::uint64_t supplied_input_bars = 0, supplied_script_bars = 0;
    std::uint64_t available_script_bars = 0, used_script_bars = 0;
    // trim_index is an offset in the supplied rows. Feed the suffix at
    // that offset. Input rows count by their own time against T.
    std::uint64_t trimmed_script_bars = 0, trim_index = 0;
    std::uint64_t fed_input_bars = 0, fed_script_bars = 0;
    std::uint64_t preroll_input_bars = 0, window_input_bars = 0, window_script_bars = 0;
    std::int64_t trim_start_ms = 0;
    std::optional<std::int64_t> preroll_first_bar_ms, preroll_last_bar_ms;
    std::optional<std::int64_t> supplied_first_data_ms, supplied_last_data_ms;
    std::optional<std::int64_t> fed_first_data_ms, fed_last_data_ms;
    std::optional<std::int64_t> window_first_data_ms, window_last_data_ms;
    bool shortfall = false;
    bool complete_pending_preroll_at_horizon = false;
};
SelectedPrimaryPlan plan_selected_primary(const Bar* rows, std::size_t count,
                                         const SelectedPlanRequest& request);

// The market's own days, as the run gets them. With them the plan ends the last
// bar where they leave no trading in it, as the run does. The caller keeps all
// of it during the call.
struct SelectedPlanDays {
    // Its zone and hours are the request's, written out where those are empty
    // (UTC, 24x7). It carries the days off and the hours of single dates.
    const SymInfo& symbol;
    const SessionDates& trading_days;  // every one in order, or none
    // The bars of a chart that the trading dates count, such as one of three
    // days from daily bars, made from the rows that a run gets. With none it
    // answers the scheduled bars or null. Empty for every other chart.
    std::function<std::shared_ptr<TimeframeAggregator::PeriodSource>(const Bar* rows, std::size_t count)>
        chart_bars;
};
SelectedPrimaryPlan plan_selected_primary_with_days(const Bar* rows, std::size_t count,
                                                    const SelectedPlanRequest& request,
                                                    const SelectedPlanDays& days);

// The bounded retained primary count over rows the caller has already
// retained (any pre-roll trimming happened before them). It is
// plan_selected_primary's fed_script_bars for a feed that plan would not trim
// further, taken from the same clock admission and consumer
// bucket walk (no second calendar), with no F and no pre-roll
// request: a native caller's retained prehistory is its own. Every group
// that opens before T is counted (each is executed, a last pending one by the
// completion at the accepted T) together with every window group the consumer's
// seal rules execute; an unsealed window tail adds none. Pure and read-only like
// the planner: it constructs no strategy or consumer and reads only timestamps.
//
// Admission order: the script timeframe, as the planner reads it,
// and an explicit input timeframe; T and E as signed 53-bit integers with
// T < E; the row array; the native session,
// timezone and timeframe grammar and the pairing, exactly as the planner
// admits them; then the rows (strictly increasing, one at or after E only in
// a period that opens before E). A refusal keeps the planner's status, option
// and bound values and leaves script_bars zero. No boundary snaps. As in the
// planner, std::bad_alloc
// propagates and other native calendar exceptions become a status.
struct SelectedRetainedRequest {
    std::int64_t start_ms, end_ms;
    std::string input_tf, script_tf, chart_timezone, engine_timezone, session;
    bool feed_tolerant = true;
    bool restart_periods_each_year = false;  // As in the run's NativeRunSpec.
};
struct SelectedRetainedCount {
    SelectedPlanStatus status = SelectedPlanStatus::InternalError;
    std::string option;
    std::uint64_t script_bars = 0;
    int bound = -1; // Same index as SelectedPrimaryPlan; -1 means no bound.
    std::int64_t value_ms = 0, previous_boundary_ms = 0, next_boundary_ms = 0;
};
SelectedRetainedCount count_selected_retained_primary(const Bar* rows, std::size_t count,
                                                      const SelectedRetainedRequest& request);

}  // inline namespace selected_window_plan_v1
}  // namespace pineforge
