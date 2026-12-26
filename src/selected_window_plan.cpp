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
// calendar and the memo's bounded tables. Rows of days or longer that the run
// joins are read as the run reads them (read_rows), from a copy where a stamp
// moves; no other row or bar is copied or kept.
//
// The retained count (count_selected_retained_primary) is pass 1 alone over rows
// the caller has already retained: the same clock admission (admit_clock) and
// the same row walk (walk_rows), with no F, no pre-roll request and no
// trimming. Its answer is the groups that opened before
// T plus the window groups the walk sealed, so for the rows a plan keeps it is
// that plan's fed_script_bars.
//
// With the market's own days (SelectedPlanDays) the walk also ends the last
// window group where those days end it. A chart whose bars the trading dates
// count is planned over exactly the rows that the run gets (plan_listed).

#include <pineforge/selected_window_plan.hpp>

#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>

#include "native_calendar_memo.hpp"
#include "native_selected_epoch.hpp"
#include "timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
    const SymInfo* symbol = nullptr;         // its days off and short days, or null
    const SessionDates* trading_days = nullptr;  // the list of all of them, or null
    const SelectedPlanDays* days = nullptr;  // null without the market's own days
    // The bars of a chart that the trading dates count, and the first row of the
    // run: a bar that opens before it is no chart bar.
    std::shared_ptr<TimeframeAggregator::PeriodSource> periods;
    std::int64_t first_ms = std::numeric_limits<std::int64_t>::min();
    nc::EarlyDays early;  // the chart's bars that open or end with a listed day off
    std::optional<std::int64_t> evening;  // a row that shows on which one a Monday opens (nc::shown_evening)
    // The caller's rows, and the same ones as the run reads them (read_rows).
    const Bar* supplied = nullptr;
    const Bar* read = nullptr;
    // The caller's own stamp of a row that is read.
    std::int64_t stamp(const Bar& row) const { return supplied[&row - read].timestamp; }
    // Where every row is a chart bar: those that the run joins to the bar before them
    // (native_calendar::rows_behind_close), by their places. They are inputs, but no chart bars.
    std::vector<std::size_t> joined;
    bool joins(const Bar& row) const {
        return std::binary_search(joined.begin(), joined.end(), static_cast<std::size_t>(&row - read));
    }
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
        std::optional<nc::SessionCalendar> calendar =
            nc::parse_session(session_text, zone_name, nc::as_written);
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

// The rows as the run reads them (NativeExecutionConsumer::date_rows). Where it joins them, one of days or
// longer has the opening of the session that its stamp stands for. Where each is a chart bar, one within
// the day that opens behind a close has the opening of the bar that it belongs to. `clock.read` points at
// them. Gives the copy, which the caller keeps, or nothing where every row has that stamp already.
std::vector<Bar> read_rows(Clock& clock, const Bar* rows, std::size_t count) {
    clock.supplied = clock.read = rows;
    if (clock.tolerant && clock.passthrough && clock.input_tf.is_fixed()) {
        SymInfo market;
        if (clock.symbol) market = *clock.symbol;
        market.timezone = clock.calendar.timezone();
        market.session = clock.calendar.literal();
        const auto behind = nc::rows_behind_close(rows, count, clock.input_tf, market);
        if (!behind) return {};
        std::vector<Bar> read(rows, rows + count);
        for (const auto& [place, open] : behind->places) {
            if (place && rows[place - 1].timestamp >= open) clock.joined.push_back(place);
            read[place].timestamp = open;
        }
        clock.read = read.data();
        return read;
    }
    if (!clock.tolerant || clock.passthrough || clock.input_tf.is_fixed()) return {};
    const auto unit = calendar_period_for(clock.input_tf.literal());
    const auto &tz = clock.calendar.timezone(), &session = clock.calendar.literal();
    const auto stamps = [&] {
        const internal::TradingCalendarScope lists(nullptr, clock.trading_days, clock.symbol);
        return internal::joined_row_stamps(rows, count, unit, tz, session, clock.trading_days);
    }();
    const internal::TradingCalendarScope dates(nullptr, nullptr, clock.symbol);
    auto dated = internal::dated_rows(rows, count, unit, tz, session, clock.trading_days, stamps,
                                      nc::counts_days(clock.script_tf));
    if (!dated.empty()) clock.read = dated.data();
    return dated;
}

// The rows of a request with hours_alone (NativeExecutionConsumer::date_rows). Gives them, which the
// caller keeps, and points `clock.read` at them. Nothing where they are all of the rows. Rows out of
// order stay together: the walk refuses them by name.
std::optional<std::vector<Bar>> rows_that_count(Clock& clock, const Bar* rows, std::size_t count) {
    if (!clock.tolerant || clock.passthrough || !clock.input_tf.is_fixed() || !clock.script_tf.is_calendar()
        || std::adjacent_find(rows, rows + count, [](const Bar& one, const Bar& next) {
               return next.timestamp <= one.timestamp;
           }) != rows + count) return std::nullopt;
    const tz_util::ZoneRestoreScope zone_scope;  // keeps the calendar's answers for all of the rows
    SymInfo usual;
    usual.timezone = clock.calendar.timezone();
    usual.session = clock.calendar.literal();
    const SymInfo& symbol = clock.symbol ? *clock.symbol : usual;
    static const SessionDates none;
    const SessionDates& trading_days = clock.days ? clock.days->trading_days : none;
    const auto stay = internal::rows_in_hours(rows, count, internal::tf_to_clock_seconds(clock.input_tf.literal()),
                                              symbol, trading_days, clock.calendar, /*closing_prints=*/false);
    if (!stay) return std::nullopt;
    std::optional<std::vector<Bar>> kept(std::in_place, stay->count);
    stay->copy(rows, kept->data());
    clock.supplied = clock.read = kept->data();
    return kept;
}

// The consumer's timestamp_partition: no duration is known, every boundary is
// the row's own timestamp.
nc::NativeInterval raw_partition(std::int64_t timestamp) noexcept {
    return nc::NativeInterval{timestamp, timestamp, timestamp, timestamp, timestamp};
}

// The bar of a chart that the trading dates count, as the consumer's
// script_interval_at reads it: no raw partition stands in for a missing one.
std::optional<nc::NativeInterval> counted_bar(const Clock& clock, nc::SessionDayMemo& memo,
                                              std::int64_t timestamp) {
    nc::PeriodBounds bounds;
    if (!clock.periods->period_bounds(timestamp, bounds.open_ms, bounds.next_open_ms))
        return std::nullopt;
    return nc::interval_containing(clock.calendar, clock.script_tf, clock.input_tf, timestamp, bounds, memo);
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
    const auto at = nc::named_opening(clock.calendar, clock.input_tf, timestamp, memo);
    std::optional<nc::NativeInterval> held;
    if (clock.passthrough)
        held = nc::early_day(clock.calendar, clock.script_tf, clock.input_tf, clock.early, at, memo);
    else if (nc::weeks_or_months(clock.script_tf))
        held = nc::row_beside_left_out(clock.calendar, clock.input_tf, clock.early, clock.trading_days, at, memo);
    if (!held) held = nc::interval_containing(clock.calendar, clock.input_tf, at, memo);
    if (!held && clock.tolerant) held = raw_partition(timestamp);
    if (!held) return false;
    input = *held;
    if (clock.periods) {
        nc::PeriodBounds bar;
        if (!clock.input_tf.is_fixed())
            input = nc::opened_with_row(clock.calendar, clock.input_tf, input, timestamp, clock.trading_days, memo);
        else if (clock.periods->period_bounds(timestamp, bar.open_ms, bar.next_open_ms) && bar.open_ms <= timestamp)
            input = nc::opened_with_bar(input, bar.open_ms);
        held = counted_bar(clock, memo, input.open_ms);
    } else {
        const auto bar = nc::opens_inside_inputs(clock.input_tf, clock.script_tf) ? nc::early_day(
            clock.calendar, clock.script_tf, clock.input_tf, clock.early, timestamp, memo) : std::nullopt;
        if (bar && bar->open_ms <= timestamp) input = nc::opened_with_bar(input, bar->open_ms);
        held = nc::early_day(clock.calendar, clock.script_tf, clock.input_tf, clock.early, input.open_ms, memo);
        if (!held) held = nc::chart_for_input(
            clock.calendar, clock.script_tf, clock.input_tf, input.open_ms, memo);
        if (!held && clock.tolerant) held = raw_partition(input.open_ms);
    }
    if (!held) return false;
    script = *held;
    return true;
}

// Tell a fresh memo the dates with hours of their own, as the run's memos know them.
void learn_own_hours(const Clock& clock, nc::SessionDayMemo& memo) {
    if (clock.symbol) memo.own_hours(clock.calendar, clock.symbol->session_corrections);
}

// Look in these rows for trading on a day off, as the run does at its begin, and for a night that
// counts for a later day. The rows show such a night also without the market's own days.
void learn_early_days(Clock& clock, const Bar* rows, std::size_t count) {
    SymInfo hours;
    hours.timezone = clock.calendar.timezone();
    hours.session = clock.calendar.literal();
    nc::SessionDayMemo memo;
    learn_own_hours(clock, memo);
    const SymInfo& told = clock.symbol ? *clock.symbol : hours;
    internal::EarlyOpenings shown;
    if (!clock.trading_days || clock.trading_days->empty())
        internal::TradingCalendarScope::name_shown_dates(told, rows, count, shown, true);
    clock.early = nc::early_days(clock.calendar, shown.dated ? *shown.dated : told, clock.input_tf,
                                 clock.script_tf, rows, count, memo, clock.trading_days, true);
    if (clock.tolerant && nc::shows_evening(clock.calendar, clock.input_tf, clock.script_tf))
        clock.evening = nc::shown_evening(clock.calendar, clock.input_tf, rows, count, memo);
}

// Where both evenings of a weekend are open, the rows of one weekend also speak for another, as for the run's
// labels (first_day_labels). With the market's own days plan_listed_rows has these evenings in force.
struct Weekends {
    SymInfo hours;
    internal::EarlyOpenings shown;
    std::optional<internal::TradingCalendarScope> in_force;

    Weekends(const Clock& clock, const Bar* rows, std::size_t count) {
        if (!clock.tolerant || !clock.input_tf.is_fixed() || !nc::opens_both_evenings(clock.calendar)
            || !nc::shows_evening(clock.calendar, clock.input_tf, clock.script_tf)) return;
        hours.timezone = clock.calendar.timezone();
        hours.session = clock.calendar.literal();
        shown.evenings = true;
        internal::TradingCalendarScope::find_early_openings(hours, rows, count, shown);
        in_force.emplace(nullptr, nullptr, &hours, &shown);
    }
};

// The time that a chart bar shows, by the first of its rows, as the consumer
// labels it (first_day_labels). The evening that its rows show is for the run of a script.
std::int64_t bar_label(const Clock& clock, nc::SessionDayMemo& memo, const nc::NativeInterval& bar,
                       std::int64_t first_row_ms) {
    const bool evenings = clock.tolerant
        && nc::shows_evening(clock.calendar, clock.input_tf, clock.script_tf, clock.trading_days);
    const bool several_days = nc::joins_days(clock.input_tf, clock.script_tf);
    if (clock.periods || !(several_days || evenings)) return bar.open_ms;
    const auto first = nc::named_opening(clock.calendar, clock.input_tf, first_row_ms, memo);
    const auto open = several_days
        ? nc::first_day_open(clock.calendar, clock.symbol, bar, first, clock.trading_days) : bar.open_ms;
    if (!evenings) return open;
    const auto shown = nc::evening_by_row(clock.calendar, clock.input_tf, open, first, memo);
    return nc::evening_by_other_rows(clock.calendar, shown, first, clock.evening, memo);
}

// Whether `bar`, which shows the time `opens`, is without trading: the market lists that
// day as off, or its hours leave the day out. A row on the day shows trading.
bool without_trading(const Clock& clock, const nc::NativeInterval& bar, std::int64_t opens,
                     bool has_row) {
    using Days = internal::TradingCalendarScope;
    const auto& tz = clock.calendar.timezone();
    const auto& session = clock.calendar.literal();
    const auto day = clock.days ? Days::corrected_day(opens, tz, session) : std::nullopt;
    // A day that only opens late is no day off.
    if (day) return day->carried && Days::day_off(opens, tz, session);
    return !has_row && bar.last_traded_close_ms <= bar.eligible_open_ms;
}

// The chart openings before and behind `at`, by the plan's own clock. A bar opens at
// the time that it shows, and none of days, weeks or months opens on a day without
// trading. Nothing where a bar opens at `at` itself, and where the openings are not known.
std::optional<std::pair<std::int64_t, std::int64_t>> openings_around(
        const Clock& clock, nc::SessionDayMemo& memo, const Bar* rows, std::size_t count,
        std::int64_t at) {
    const auto& tf = clock.script_tf;
    const auto first_row = [&](std::int64_t from) {
        return std::lower_bound(rows, rows + count, from,
            [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
    };
    // A row that is a chart bar of its own opens at its own time.
    const bool own_bars = clock.tolerant && clock.passthrough;
    if (own_bars) {
        const Bar* const row = first_row(at);
        if (row != rows + count && row->timestamp == at) return std::nullopt;
    }
    // The trading dates count this chart's bars, but nobody has counted them.
    if (clock.days && clock.days->chart_bars && !clock.periods) return std::nullopt;

    const auto period_at = [&](std::int64_t ms) {
        if (clock.periods) return counted_bar(clock, memo, ms);
        const auto early = nc::early_day(clock.calendar, tf, clock.input_tf, clock.early, ms, memo);
        return early ? early : nc::interval_containing(clock.calendar, tf, ms, memo);
    };
    const auto held = period_at(at);
    if (!held) return std::nullopt;
    if (tf.is_fixed()) {
        if (held->open_ms == at) return std::nullopt;
        return std::make_pair(held->open_ms, held->next_period_open_ms);
    }

    const bool several_days = tf.unit() != nc::TimeframeUnit::Day || tf.count() > 1;
    const auto opens = [&](const nc::NativeInterval& bar) {
        const Bar* const row = first_row(bar.open_ms);
        const auto first = row == rows + count ? bar.next_period_open_ms : row->timestamp;
        // The chart's own weeks and months come with the opening of their first trading day.
        return own_bars && several_days
            ? nc::first_day_open(clock.calendar, clock.symbol, bar, first, clock.trading_days)
            : bar_label(clock, memo, bar, first);
    };
    const auto no_bar = [&](const nc::NativeInterval& bar) {
        const Bar* const row = first_row(bar.open_ms);
        return without_trading(clock, bar, opens(bar),
                               row != rows + count && row->timestamp < bar.next_period_open_ms);
    };
    auto before = held;
    while (opens(*before) > at || no_bar(*before)) {
        const auto earlier = period_at(before->open_ms - 1);
        if (!earlier || earlier->open_ms >= before->open_ms) return std::nullopt;
        before = earlier;
    }
    if (opens(*before) == at) return std::nullopt;
    auto behind = held;
    while (opens(*behind) < at || no_bar(*behind)) {
        auto later = period_at(behind->next_period_open_ms);
        // Days off without trading can lie between two weeks or months. They count for the first.
        if (later && later->open_ms == behind->open_ms)
            later = nc::interval_containing(clock.calendar, tf, behind->next_period_open_ms, memo);
        if (later && later->open_ms == behind->open_ms) later = period_at(later->next_period_open_ms);
        if (!later || later->open_ms <= behind->open_ms) return std::nullopt;
        behind = later;
    }
    return std::make_pair(opens(*before), opens(*behind));
}

// The consumer's script bucket, replayed without its OHLC aggregate: the same
// has-data / key / interval / last-accepted-input state that contribute_input,
// seal_stale_script, seal_script and pump_batch's closing rule read, so the
// groups it opens and the callbacks it seals are the ones a batch run
// delivers. A group's key (what a later row is compared with) is the script
// interval's open_ms, its label (what the sealed bar is published under) is
// bar_label. Classify a group by its published open,
// even when the first available input is later. One that opens before
// `first_ms` takes its inputs but is no chart bar.
class BucketWalk {
public:
    explicit BucketWalk(std::int64_t start_ms,
                        std::int64_t first_ms = std::numeric_limits<std::int64_t>::min()) noexcept
        : start_ms_(start_ms), first_ms_(first_ms) {}

    // Return whether this input opened a new group. `at` is the input's row and `next` the
    // row behind it, if there is one.
    bool feed(const nc::NativeInterval& input, const nc::NativeInterval& script,
              const Clock& clock, nc::SessionDayMemo& memo, std::int64_t at, const Bar* next) {
        const std::int64_t script_key = script.open_ms;
        // seal_stale_script: the first input of a later group seals a pending
        // one (LazyComplete) before it contributes.
        if (open_ && key_ != script_key) seal();
        const bool opened = !open_;
        if (opened) {
            open_ = true;
            label_ = bar_label(clock, memo, script, at);
            counts_ = label_ >= first_ms_;
            before_ = counts_ && label_ < start_ms_;
            key_ = script_key;
            script_ = script;
            if (before_) {
                if (opened_before_ == 0) {
                    first_key_ = key_;
                    first_label_ = label_;
                }
                ++opened_before_;
                last_before_label_ = label_;
            } else if (!first_window_label_) {
                first_window_label_ = label_;
            }
            opened_key_ = key_;
            opened_label_ = label_;
        }
        input_ = input;
        // contribute_input: an input that reaches the script interval's next
        // period open seals the group (Confirmed), unless the next row still
        // belongs to it.
        if (input.next_period_open_ms >= script_.next_period_open_ms
            && !continues(clock, memo, at, next))
            seal();
        return opened;
    }

    // pump_batch's closing rule (final_script_session_closed): the final input,
    // the row at `at`, reaches the pending group's last traded close, or it is
    // the print at the close, or the market's own days leave no trading behind
    // it. The row ends where it ends itself, not where its slot does. Any other
    // pending group is never sealed.
    void finish(const Clock& clock, std::int64_t at, nc::SessionDayMemo& memo) {
        if (!open_) return;
        input_ = nc::ended_with_row(input_, at, clock.input_tf, clock.calendar, clock.symbol, clock.trading_days, memo);
        if (trading_ends(clock, at, memo) || ends_by_own_days(clock)) seal();
    }

    std::uint64_t opened_before() const noexcept { return opened_before_; }
    std::uint64_t sealed_window() const noexcept { return sealed_window_; }
    bool pending_before() const noexcept { return open_ && before_; }
    std::int64_t first_key() const noexcept { return first_key_; }
    std::int64_t first_label() const noexcept { return first_label_; }
    std::int64_t last_before_label() const noexcept { return last_before_label_; }
    std::optional<std::int64_t> first_window_label() const noexcept { return first_window_label_; }
    std::int64_t opened_key() const noexcept { return opened_key_; }
    std::int64_t opened_label() const noexcept { return opened_label_; }

private:
    void seal() noexcept {
        if (counts_ && !before_) ++sealed_window_;
        open_ = false;
    }

    // The consumer's script_trading_ends.
    bool trading_ends(const Clock& clock, std::int64_t at, nc::SessionDayMemo& memo) const {
        const auto script = clock.periods
            ? nc::without_shut_evening(clock.calendar, clock.script_tf, clock.input_tf, script_, memo) : script_;
        return clock.symbol
            ? nc::trading_ends_with(clock.calendar, *clock.symbol, script, input_, at, memo)
            : nc::trading_ends_with(clock.calendar, script, input_, at, memo);
    }

    // A session, or a date's own hours, can end inside a chart bar. As consume_confirmed_input
    // does, keep the bar's own end and wait for the last row that shares its open. So does a row
    // of a day that lasts up to the end of the bar by the hours without being its last one.
    bool continues(const Clock& clock, nc::SessionDayMemo& memo, std::int64_t stamp,
                   const Bar* next) const {
        if (!next || clock.passthrough) return false;
        if (clock.input_tf.is_calendar()) {
            nc::NativeInterval row, script;
            return resolve_row(clock, memo, next->timestamp, row, script) && script.open_ms == key_;
        }
        if (clock.periods || !clock.script_tf.is_fixed()
            || !(clock.calendar.has_grid_marks() || memo.has_own_hours())
            || script_.next_input_open_ms <= script_.next_period_open_ms
            || next->timestamp <= stamp || next->timestamp >= script_.next_input_open_ms)
            return false;
        const auto owner = nc::chart_for_input(clock.calendar, clock.script_tf, clock.input_tf,
                                               next->timestamp, memo);
        return owner && owner->open_ms == key_;
    }

    // A group before T is completed at T, whatever its hours are.
    bool ends_by_own_days(const Clock& clock) const {
        if (!clock.days || before_) return false;
        const auto& symbol = clock.days->symbol;
        return nc::ends_by_listed_days(clock.days->trading_days, symbol.timezone, symbol.session,
                                       clock.script_tf.literal(), script_, input_);
    }

    std::int64_t start_ms_;
    std::int64_t first_ms_;
    bool open_ = false;    // the consumer's script_.has_data && !script_.sealed
    bool counts_ = false;  // the pending group is a chart bar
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
    std::optional<std::int64_t> first_window_label_;
    std::int64_t opened_key_ = 0;
    std::int64_t opened_label_ = 0;
};

// Pass 1, the one row walk the planner and the retained count share: each row's
// order and range, its input and script intervals, and the consumer's script
// bucket (BucketWalk). `floor_ms` is the planner's F (a row below it is
// refused); the retained count has none. Returns a refusal, or nothing with the
// walk finished (pump_batch's closing rule applied) and `first_window_row` the
// first row of the first group that opens at or after T, or `count` when there is none.
std::optional<SelectedPrimaryPlan> walk_rows(const Bar* rows, std::size_t count,
                                             const Clock& clock, nc::SessionDayMemo& memo,
                                             BucketWalk& walk, std::optional<std::int64_t> floor_ms,
                                             std::int64_t start_ms, std::int64_t end_ms,
                                             std::size_t& first_window_row) {
    using Status = SelectedPlanStatus;
    first_window_row = count;  // count: no group opens at or after T
    std::int64_t last_fed_ms = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::int64_t at = rows[i].timestamp;
        // The caller's own stamps have to be in order and in the range.
        const std::int64_t stamp = clock.stamp(rows[i]);
        if (i != 0 && !(stamp > clock.stamp(rows[i - 1]))) {
            return refusal(Status::RowsUnordered, "rows", -1, stamp, clock.stamp(rows[i - 1]));
        }
        if (floor_ms && stamp < *floor_ms) {
            return refusal(Status::FeedRangeInvalid, "rows", 2, stamp, *floor_ms, end_ms);
        }
        if (clock.joins(rows[i])) continue;
        nc::NativeInterval input;
        nc::NativeInterval script;
        if (!resolve_row(clock, memo, at, input, script)) {
            return refusal(Status::CalendarUnsupported, "rows", -1, stamp);
        }
        walk.feed(input, script, clock, memo, at, i + 1 < count ? &rows[i + 1] : nullptr);
        // The bar that opens last before the end is whole, so its rows can lie
        // at or after the end.
        if (stamp >= end_ms && walk.opened_label() >= end_ms) {
            return refusal(Status::FeedRangeInvalid, "rows", 1, stamp, floor_ms.value_or(0), end_ms);
        }
        last_fed_ms = at;
        if (first_window_row == count && walk.opened_label() >= start_ms) first_window_row = i;
    }
    walk.finish(clock, last_fed_ms, memo);
    return std::nullopt;
}

// `first_open` gets the open of the bar that the first kept row belongs to.
SelectedPrimaryPlan plan_rows(const Bar* rows, std::size_t count, const SelectedPlanRequest& request,
                              const Clock& clock, std::int64_t* first_open = nullptr) {
    using Status = SelectedPlanStatus;
    const std::int64_t start_ms = request.start_ms;
    const std::int64_t end_ms = request.end_ms;
    const std::int64_t fed_start_ms = request.fed_start_ms;

    // Pass 1. The memo starts fresh so pass 2 asks the same questions in the
    // same order and gets the same answers.
    nc::SessionDayMemo memo;
    learn_own_hours(clock, memo);
    BucketWalk walk(start_ms, clock.first_ms);
    std::size_t first_window_row = count;  // count: no group opens at or after T
    if (std::optional<SelectedPrimaryPlan> refused = walk_rows(
            rows, count, clock, memo, walk, fed_start_ms, start_ms, end_ms, first_window_row)) {
        return std::move(*refused);
    }

    const std::uint64_t available = walk.opened_before();
    const std::uint64_t used = std::min<std::uint64_t>(request.preroll_bars, available);
    const std::uint64_t trimmed = available - used;
    const std::uint64_t window_script = walk.sealed_window();

    // The first kept row: the first row of the first kept pre-T group, or with
    // no kept group that of the first group at or after T (trim_start is then T itself).
    // Where the trading dates count the bars, the first row decides which of
    // them there are: it stays unless a group is trimmed away.
    std::size_t trim_index = first_window_row;
    std::int64_t trim_key = start_ms;
    std::int64_t trim_label = 0;
    if (trimmed == 0 && (used != 0 || clock.periods)) {
        trim_index = 0;
        trim_key = walk.first_key();
        trim_label = walk.first_label();
    } else if (used != 0) {
        memo.reset();
        learn_own_hours(clock, memo);
        BucketWalk again(start_ms, clock.first_ms);
        bool found = false;
        for (std::size_t i = 0; i < count && !found; ++i) {
            if (clock.joins(rows[i])) continue;
            const std::int64_t at = rows[i].timestamp;
            nc::NativeInterval input;
            nc::NativeInterval script;
            if (!resolve_row(clock, memo, at, input, script)) {
                return refusal(Status::InternalError, "rows", -1, at);
            }
            if (again.feed(input, script, clock, memo, at, i + 1 < count ? &rows[i + 1] : nullptr)
                && again.opened_label() < start_ms && again.opened_before() == trimmed + 1) {
                found = true;
                trim_index = i;
                trim_key = again.opened_key();
                trim_label = again.opened_label();
            }
        }
        if (!found) return refusal(Status::InternalError, "rows");
    }
    if (first_open) *first_open = used != 0 ? trim_key : walk.first_window_label().value_or(start_ms);

    SelectedPrimaryPlan plan;
    plan.status = Status::Ok;
    plan.supplied_input_bars = count;
    plan.supplied_script_bars = available + window_script;
    plan.available_script_bars = available;
    plan.used_script_bars = used;
    plan.trimmed_script_bars = trimmed;
    plan.trim_index = trim_index;
    plan.fed_script_bars = used + window_script;
    // The run counts an input by its own time (count_selected_input): a group
    // that T cuts can have rows on both sides.
    const auto first_window_input = static_cast<std::size_t>(
        std::lower_bound(rows + trim_index, rows + count, start_ms,
                         [](const Bar& row, std::int64_t at) { return row.timestamp < at; })
        - rows);
    plan.fed_input_bars = count - trim_index;
    plan.preroll_input_bars = first_window_input - trim_index;
    plan.window_input_bars = count - first_window_input;
    plan.window_script_bars = window_script;
    plan.trim_start_ms = used != 0 ? trim_key : start_ms;
    if (used != 0) {
        plan.preroll_first_bar_ms = trim_label;
        plan.preroll_last_bar_ms = walk.last_before_label();
    }
    if (count != 0) {
        plan.supplied_first_data_ms = clock.stamp(rows[0]);
        plan.supplied_last_data_ms = clock.stamp(rows[count - 1]);
    }
    if (trim_index < count) {
        plan.fed_first_data_ms = clock.stamp(rows[trim_index]);
        plan.fed_last_data_ms = clock.stamp(rows[count - 1]);
    }
    if (first_window_input < count) {
        plan.window_first_data_ms = clock.stamp(rows[first_window_input]);
        plan.window_last_data_ms = clock.stamp(rows[count - 1]);
    }
    plan.shortfall = available < request.preroll_bars;
    // A pre-T group nothing seals is completed once at T from its own retained
    // aggregate: only when it is a kept group.
    plan.complete_pending_preroll_at_horizon = used != 0 && walk.pending_before();
    // The end first, then the fed start: one that is no chart opening is named with
    // the two around it.
    const std::pair<int, std::int64_t> bounds[] = {{1, end_ms}, {2, fed_start_ms}};
    for (const auto& [bound, at] : bounds) {
        const auto around = openings_around(clock, memo, rows, count, at);
        if (!around) continue;
        plan.bound = bound;
        plan.value_ms = at;
        plan.previous_boundary_ms = around->first;
        plan.next_boundary_ms = around->second;
        break;
    }
    return plan;
}

// The plan over exactly these rows, with the market's own days in force as they
// are in the run over them: the rows also show which listed days off were traded.
SelectedPrimaryPlan plan_listed_rows(const Bar* rows, std::size_t count,
                                     const SelectedPlanRequest& request, Clock& clock,
                                     std::int64_t* first_open = nullptr) {
    const auto& days = *clock.days;
    internal::EarlyOpenings openings;
    openings.hours = &clock.calendar;
    openings.days = &days.trading_days;
    openings.unit = calendar_period_for(request.input_tf);
    openings.width_ms = nc::fixed_bucket_ms(clock.input_tf);
    openings.evenings = nc::opens_both_evenings(clock.calendar)
        && internal::tf_is_shorter_than_day(request.input_tf);
    internal::TradingCalendarScope::name_shown_dates(days.symbol, rows, count, openings);
    const SymInfo& symbol = openings.dated ? *openings.dated : days.symbol;
    internal::TradingCalendarScope::find_early_openings(symbol, rows, count, openings);
    const internal::TradingCalendarScope in_force(nullptr, &days.trading_days, &symbol, &openings);
    learn_early_days(clock, rows, count);
    // Rows out of order are refused by the walk, which names them.
    if (days.chart_bars
        && std::adjacent_find(rows, rows + count, [](const Bar& one, const Bar& next) {
               return next.timestamp <= one.timestamp;
           }) == rows + count) {
        clock.periods = days.chart_bars(rows, count);
        if (count != 0) {
            if (!clock.periods)
                return refusal(SelectedPlanStatus::CalendarUnsupported, "rows", -1, clock.stamp(rows[0]));
            clock.first_ms = rows[0].timestamp;
        }
    }
    return plan_rows(rows, count, request, clock, first_open);
}

SelectedPrimaryPlan plan_listed(const Bar* rows, std::size_t count, const SelectedPlanRequest& request,
                                Clock& clock) {
    using Status = SelectedPlanStatus;
    const tz_util::ZoneRestoreScope zone_scope;  // keeps the calendar's answers for the whole plan
    std::int64_t first_open = 0;
    const SelectedPrimaryPlan whole = plan_listed_rows(rows, count, request, clock, &first_open);
    if (!clock.periods || whole.status != Status::Ok || whole.trimmed_script_bars == 0
        || whole.trim_index == count) return whole;

    // The run has no bar that opens before its first row, and where the rows
    // tell the trading dates, another first row can move every bar behind it.
    // So plan each start over the rows that the run would get, from the latest
    // one back. The bars before T grow by one at a time, except where a bar has
    // its only row at its open and the next one has none there: then no start
    // gives the number asked for, and the plan names the row.
    auto first = static_cast<std::size_t>(whole.trim_index);
    if (first_open < rows[first].timestamp) --first;
    nc::SessionDayMemo memo;
    learn_own_hours(clock, memo);
    for (;;) {
        SelectedPrimaryPlan kept = plan_listed_rows(rows + first, count - first, request, clock);
        if (kept.status != Status::Ok) return kept;
        if (kept.available_script_bars == whole.used_script_bars) {
            kept.supplied_input_bars = whole.supplied_input_bars;
            kept.supplied_script_bars = whole.available_script_bars + kept.window_script_bars;
            kept.available_script_bars = whole.available_script_bars;
            kept.trimmed_script_bars = whole.trimmed_script_bars;
            kept.trim_index = first;
            kept.supplied_first_data_ms = whole.supplied_first_data_ms;
            kept.shortfall = whole.shortfall;
            if (kept.bound == -1 && whole.bound == 2) {
                // The fed start lies before the rows that the run gets.
                kept.bound = whole.bound;
                kept.value_ms = whole.value_ms;
                kept.previous_boundary_ms = whole.previous_boundary_ms;
                kept.next_boundary_ms = whole.next_boundary_ms;
            }
            return kept;
        }
        if (kept.available_script_bars > whole.used_script_bars || first == 0) break;
        // The next start back is the first row of this date, then the last one
        // of the date before.
        const auto date = nc::session_day_ordinal(clock.calendar, rows[first].timestamp, memo);
        auto begins = first;
        while (date && begins != 0
               && nc::session_day_ordinal(clock.calendar, rows[begins - 1].timestamp, memo) == date) --begins;
        first = begins != first ? begins : first - 1;
    }
    return refusal(Status::CalendarUnsupported, "rows", -1, clock.stamp(rows[whole.trim_index]));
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
    learn_own_hours(clock, memo);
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

// A plan over `kept`, the rows that count, in the numbers of all the rows that the caller hands over: these
// are places in its own list. The times of the range stay those of rows that count.
SelectedPrimaryPlan over_all_rows(SelectedPrimaryPlan plan, const Bar* rows, std::size_t count,
                                  const std::vector<Bar>& kept, std::int64_t start_ms) {
    if (plan.status != SelectedPlanStatus::Ok) return plan;
    const auto place = [&](std::int64_t at) {
        return static_cast<std::size_t>(std::lower_bound(rows, rows + count, at,
            [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; }) - rows);
    };
    // What isn't trimmed begins with the caller's first row.
    const std::size_t first = plan.trim_index == 0 ? std::size_t{0}
        : plan.trim_index < kept.size() ? place(kept[plan.trim_index].timestamp) : count;
    const std::size_t window = std::max(first, place(start_ms));
    plan.supplied_input_bars = count;
    plan.trim_index = first;
    plan.fed_input_bars = count - first;
    plan.preroll_input_bars = window - first;
    plan.window_input_bars = count - window;
    if (count != 0) {
        plan.supplied_first_data_ms = rows[0].timestamp;
        plan.supplied_last_data_ms = rows[count - 1].timestamp;
    }
    if (first < count) {
        plan.fed_first_data_ms = rows[first].timestamp;
        plan.fed_last_data_ms = rows[count - 1].timestamp;
    }
    return plan;
}

SelectedPrimaryPlan plan_primary(const Bar* rows, std::size_t count, const SelectedPlanRequest& request,
                                 const SelectedPlanDays* days) {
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
    clock.days = days;
    if (days) {
        clock.symbol = &days->symbol;
        clock.trading_days = &days->trading_days;
    }
    try {
        if (const auto kept = request.hours_alone ? rows_that_count(clock, rows, count) : std::nullopt) {
            auto plan = days ? plan_listed(clock.read, kept->size(), request, clock)
                             : plan_rows(clock.read, kept->size(), request, clock);
            return over_all_rows(std::move(plan), rows, count, *kept, start_ms);
        }
        const auto dated = read_rows(clock, rows, count);
        if (days) return plan_listed(clock.read, count, request, clock);
        learn_early_days(clock, clock.read, count);
        const Weekends evenings(clock, clock.read, count);
        return plan_rows(clock.read, count, request, clock);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return refusal(Status::InternalError, "calendar");
    }
}

}  // namespace

SelectedPrimaryPlan plan_selected_primary(const Bar* rows, std::size_t count,
                                         const SelectedPlanRequest& request) {
    return plan_primary(rows, count, request, nullptr);
}

SelectedPrimaryPlan plan_selected_primary_with_days(const Bar* rows, std::size_t count,
                                                    const SelectedPlanRequest& request,
                                                    const SelectedPlanDays& days) {
    return plan_primary(rows, count, request, &days);
}

namespace {

// Share request and clock admission between the retained count and batch execution.
SelectedRetainedCount count_retained(const Bar* rows, std::size_t count,
                                     const SelectedRetainedRequest& request, bool unbounded_end,
                                     const SymInfo* symbol, const SessionDates* trading_days = nullptr) {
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
    clock.symbol = symbol;
    clock.trading_days = trading_days;
    try {
        const auto dated = read_rows(clock, rows, count);
        learn_early_days(clock, clock.read, count);
        return count_rows(clock.read, count, request, clock, unbounded_end);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return retained_refusal(Status::InternalError, "calendar");
    }
}

}  // namespace

SelectedRetainedCount count_selected_retained_primary(const Bar* rows, std::size_t count,
                                                      const SelectedRetainedRequest& request) {
    return count_retained(rows, count, request, /*unbounded_end=*/false, nullptr);
}

SelectedRetainedCount count_selected_batch(const Bar* rows, std::size_t count,
                                            const SelectedRetainedRequest& request,
                                            const SymInfo* symbol, const SessionDates* trading_days) {
    return count_retained(rows, count, request, /*unbounded_end=*/true, symbol, trading_days);
}

}  // inline namespace selected_window_plan_v1
}  // namespace pineforge
