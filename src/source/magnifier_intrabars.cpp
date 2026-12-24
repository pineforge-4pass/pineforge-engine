// TradingView's bar-magnifier intrabars (the TradingView intrabar import): the table
// that picks the intrabar timeframe for a chart, and the lower-timeframe path
// the Pine adapter hands the kernel's intrabar path for a magnified run.
#include <pineforge/source/magnifier_intrabars.hpp>

#include <pineforge/detail/native_rows.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>

#include "../native_calendar_memo.hpp"
#include "../canonical_json.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <iterator>
#include <limits>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <utility>

namespace pineforge::source {

namespace {

namespace cal = native_calendar;

constexpr std::int64_t kSecondMs = 1000;
constexpr std::int64_t kMinuteMs = 60 * kSecondMs;

// A fixed timeframe's duration, or 0 for a calendar one.
std::int64_t fixed_ms(const cal::Timeframe& tf) noexcept {
    switch (tf.unit()) {
    case cal::TimeframeUnit::Second: return tf.count() * kSecondMs;
    case cal::TimeframeUnit::Minute: return tf.count() * kMinuteMs;
    default: return 0;
    }
}

// Both path builders group finer input bars and use supplied intrabars directly.
bool aggregates_input(std::int64_t input_ms, std::int64_t slot_ms) noexcept {
    return input_ms > 0 && (slot_ms == 0 || input_ms < slot_ms);
}

// Use the supplied bar's own clock when the feed is not finer than a slot.
const cal::Timeframe& path_clock(const cal::Timeframe& input, const cal::Timeframe& slot) {
    return aggregates_input(fixed_ms(input), fixed_ms(slot)) ? slot : input;
}

// An input that trades across a slot boundary belongs to the slot on its right.
// `cell` is the input at the boundary.
std::int64_t input_cut(const cal::SessionCalendar& calendar, const cal::Timeframe& input,
                       std::optional<cal::NativeInterval> cell, std::int64_t boundary,
                       cal::SessionDayMemo& memo) {
    // One that opens before a date's own close trades up to it, whatever came behind.
    if (cell && cell->eligible_open_ms < boundary && memo.has_own_hours())
        cell = cal::interval_containing(calendar, input, cell->eligible_open_ms, memo);
    return cell && cell->last_traded_close_ms > boundary ? cell->eligible_open_ms : boundary;
}
std::int64_t input_cut(const cal::SessionCalendar& calendar, const cal::Timeframe& input,
                       std::int64_t boundary, cal::SessionDayMemo& memo) {
    return input_cut(calendar, input, cal::interval_containing(calendar, input, boundary, memo), boundary, memo);
}

// The intervals of one timeframe, asked in order. The calendar's answer holds
// for the ones that follow without a break too, so most take an addition.
struct Intervals {
    cal::IntervalStretch held;

    std::optional<cal::NativeInterval> containing(const cal::SessionCalendar& calendar,
                                                  const cal::Timeframe& tf, std::int64_t t,
                                                  cal::SessionDayMemo& memo) {
        if (!held.holds(t)) {
            const auto found = cal::interval_stretch(calendar, tf, tf, t, memo);
            if (!found) return std::nullopt;
            held = *found;
        }
        return held.at(t);
    }
};

// Consecutive input opens up to the next cut belong to the same lower slot, and
// those up to a cut of its own to the same chart bar.
struct InputOwners {
    Intervals inputs, slots, charts;
    std::optional<cal::NativeInterval> chart, slot, owner;
    std::int64_t next_slot_input = 0, next_chart_input = 0;

    bool locate(const cal::SessionCalendar& calendar, const cal::Timeframe& input_tf,
                const cal::Timeframe& lower_tf, const cal::Timeframe& chart_tf,
                std::int64_t t, cal::SessionDayMemo& memo) {
        if (!slot || t >= next_slot_input) {
            const auto cell = inputs.containing(calendar, input_tf, t, memo);
            if (!cell || cell->last_traded_close_ms <= cell->eligible_open_ms) return false;
            // A smaller bar belongs to the one that holds its last traded instant.
            slot = slots.containing(calendar, path_clock(input_tf, lower_tf),
                                    cell->last_traded_close_ms - 1, memo);
            if (!slot || slot->last_traded_close_ms <= slot->open_ms) return false;
            const auto close = slot->last_traded_close_ms;
            owner = charts.containing(calendar, chart_tf, close - 1, memo);
            if (!owner) return false;
            next_slot_input = input_cut(calendar, input_tf, inputs.containing(calendar, input_tf, close, memo),
                                        close, memo);
        }
        if (!chart || t >= next_chart_input) {
            chart = cal::chart_for_input(calendar, chart_tf, input_tf, t, memo);
            if (!chart) return false;
            next_chart_input = cal::lower_cut(calendar, chart_tf, input_tf, chart->next_period_open_ms, memo);
        }
        return true;
    }

    std::int64_t slot_key(const cal::Timeframe& input, const cal::Timeframe& lower,
                          std::int64_t t) const {
        return aggregates_input(fixed_ms(input), fixed_ms(lower)) ? slot->open_ms : t;
    }
};

std::string clock_name(std::int64_t ms) {
    if (ms <= 0) return "unavailable";
    return ms % kMinuteMs == 0 ? std::to_string(ms / kMinuteMs) + "m"
                               : std::to_string(ms / kSecondMs) + "s";
}

// Fixed clocks have a duration. A calendar clock names a period instead.
std::string clock_name(const cal::Timeframe& tf) {
    if (tf.is_fixed()) return clock_name(fixed_ms(tf));
    const char unit = tf.unit() == cal::TimeframeUnit::Day ? 'D'
        : tf.unit() == cal::TimeframeUnit::Week ? 'W' : 'M';
    return std::to_string(tf.count()) + unit;
}

// A chart's hours. Its run counts several weeks or months anew in each year.
std::optional<cal::SessionCalendar> chart_hours(const std::string& session, const std::string& timezone) {
    auto hours = cal::parse_session(session, timezone, cal::as_written);
    if (hours) hours = hours->restarting_periods_each_year();
    return hours;
}

// The default week dates periods without a bar. A bar at hand that it leaves
// out still trades when the hours, on any day, hold it. Named days exclude it.
std::optional<cal::SessionCalendar> any_day_hours(const std::optional<cal::SessionCalendar>& usual) {
    if (!usual || !usual->every_schedule([](const auto& hours) { return !hours.declared_days(); }))
        return std::nullopt;
    return usual->without_day_mask();
}

// Hours with a night in front of the day that name their days put the night of a Monday on Friday's evening. A market
// can trade it on Sunday's, and its bars are in the chart bar of that Monday. For the time of such a bar, which lies
// outside the hours: the end of that Monday. Up to there the same hours on any day (cal::hours_on_any_day) say where
// each bar lies. Nothing for a time that has no hours of its date behind it: neither on a date that these leave out,
// such as a Sunday that trades by day, nor behind the close of a date that has hours of its own.
std::optional<std::int64_t> night_by_clock(const cal::SessionCalendar& calendar, std::int64_t t,
                                           cal::SessionDayMemo& memo) {
    if (cal::in_session(calendar, t, memo) || !cal::in_session_by_clock(calendar, t, memo)) return std::nullopt;
    const auto usual = cal::session_day_at(calendar, t, memo);
    if (!usual || usual->spans.empty() || t >= usual->spans.front().first) return std::nullopt;
    const auto clock = cal::hours_on_any_day(calendar, memo);
    const auto day = cal::session_day_at(clock.calendar, t, clock.memo);
    return day && day->ordinal == usual->ordinal ? std::optional(day->next_origin_ms) : std::nullopt;
}

}  // namespace

std::string tradingview_intrabar_timeframe(std::string_view chart_tf) {
    const auto chart = cal::parse_timeframe(chart_tf);
    if (!chart || !chart->valid()) return {};
    std::int64_t seconds = 0;
    switch (chart->unit()) {
    case cal::TimeframeUnit::Second: seconds = chart->count(); break;
    case cal::TimeframeUnit::Minute: seconds = std::int64_t{chart->count()} * 60; break;
    case cal::TimeframeUnit::Day: seconds = std::int64_t{chart->count()} * 86400; break;
    case cal::TimeframeUnit::Week:
    case cal::TimeframeUnit::Month:
        return "1D";
    }
    constexpr std::int64_t kMinute = 60;
    constexpr std::int64_t kDay = 1440 * kMinute;
    if (seconds < 15) return "1S";
    if (seconds < 30) return "2S";
    if (seconds < kMinute) return "5S";
    if (seconds < 5 * kMinute) return "10S";
    if (seconds < 10 * kMinute) return "30S";
    if (seconds < 15 * kMinute) return "1";
    if (seconds < 30 * kMinute) return "2";
    if (seconds < 60 * kMinute) return "5";
    if (seconds < 240 * kMinute) return "10";
    // A chart counted in minutes stays on this row, even at 1440 of them.
    if (seconds < kDay || chart->unit() == cal::TimeframeUnit::Minute) return "30";
    if (seconds < 3 * kDay) return "60";
    // Charts counted in days keep four-hour bars even at a week or longer.
    if (seconds < 7 * kDay || chart->unit() == cal::TimeframeUnit::Day) return "240";
    return "1D";
}

std::vector<HistoryTickCoverage> history_tick_window(
        const Bar* input, int n, const std::string& input_tf, const std::string& script_tf,
        const std::string& session, const std::string& timezone, bool magnified) {
    return history_tick_window(input, n, input_tf, script_tf, session, timezone, magnified, nullptr);
}

std::vector<HistoryTickCoverage> history_tick_window(
        const Bar* input, int n, const std::string& input_tf, const std::string& script_tf,
        const std::string& session, const std::string& timezone, bool magnified,
        const ChartLookup& lookup) {
    std::vector<HistoryTickCoverage> rows;
    visit_history_tick_window(input, n, input_tf, script_tf, session, timezone, magnified, lookup, {},
                              [&](HistoryTickCoverage& row) { rows.push_back(std::move(row)); });
    return rows;
}

void visit_history_tick_window(
        const Bar* input, int n, const std::string& input_tf, const std::string& script_tf,
        const std::string& session, const std::string& timezone, bool magnified,
        const ChartLookup& lookup, const std::vector<Bar>& chart_only,
        const std::function<void(HistoryTickCoverage&)>& write,
        const SessionCorrections& own_hours, const SessionHolidays& days_off, bool nights,
        const SessionDates* trading_days) {
    // Equal boundary quotes share their history observation.
    constexpr int points_per_bar = 4;
    HistoryTickCoverage prototype;
    prototype.session = session;
    prototype.timezone = timezone;
    const auto usual = chart_hours(session, timezone);
    const auto any_day = any_day_hours(usual);
    const auto chart = cal::parse_timeframe(script_tf), source = cal::parse_timeframe(input_tf);
    const auto lower = cal::parse_timeframe(tradingview_intrabar_timeframe(script_tf));
    const auto source_ms = source ? fixed_ms(*source) : 0;
    const auto chart_ms = chart ? fixed_ms(*chart) : 0;
    const auto lower_ms = lower ? fixed_ms(*lower) : 0;
    // Use the consumer's pairing for the bars that supply the walk:
    // a whole chart bar or each smaller bar under the magnifier.
    const auto& piece = magnified ? lower : chart;
    const auto group = source && piece ? cal::compatibility(*source, *piece).group_factor : 0;
    const bool supplied = group == 1;
    const bool chart_input = !magnified && supplied;
    const bool calendar_chart = chart_input && source->is_calendar();
    const auto grid_ms = lower_ms > 0 ? std::gcd(chart_ms, lower_ms) : lower_ms;
    prototype.required_input_clock = piece && (!magnified || piece->is_calendar())
        ? clock_name(*piece) : clock_name(grid_ms);
    prototype.actual_input_clock = source ? clock_name(*source) : "unavailable";
    prototype.lower_clock = magnified && lower ? clock_name(*lower) : "none";
    if (!usual || !chart || !source || (source_ms <= 0 && !supplied)
        || (magnified && !lower)) {
        prototype.reason = "history tick input or calendar interval unavailable";
        return write(prototype);
    }
    if (!input || n <= 0) {
        prototype.reason = "empty history tick input";
        prototype.actual_input_clock = "unavailable";
        return write(prototype);
    }
    for (int i = 1; i < n; ++i) {
        if (input[i].timestamp <= input[i - 1].timestamp) {
            prototype.reason = "history tick input is not strictly ordered";
            return write(prototype);
        }
    }
    auto at = [&](std::int64_t t) {
        return std::lower_bound(input, input + n, t,
            [](const Bar& bar, std::int64_t stamp) { return bar.timestamp < stamp; });
    };
    auto missing = [](HistoryTickCoverage& row, std::int64_t begin, std::int64_t end) {
        if (!row.missing_from_ms) { row.missing_from_ms = begin; row.missing_to_ms = end; }
        else if (row.missing_to_ms == begin) row.missing_to_ms = end;
    };
    // The row being built. The next one writes it out.
    std::optional<HistoryTickCoverage> current;
    const auto add = [&](const HistoryTickCoverage& next) -> HistoryTickCoverage& {
        if (current) write(*current);
        return current.emplace(next);
    };
    cal::SessionDayMemo usual_memo, any_day_memo, beside_memo;
    usual_memo.own_hours(*usual, own_hours);
    if (any_day) any_day_memo.own_hours(*any_day, own_hours);
    beside_memo.own_hours(*usual, own_hours, true);
    const bool beside = beside_memo.has_own_hours();
    // The hours and the run's lists.
    SymInfo listed;
    listed.timezone = usual->timezone();
    listed.session = usual->literal();
    listed.session_corrections = own_hours;
    listed.session_holidays = days_off;
    // The chart's bars that open with trading on a day off or end with one, as the run finds them.
    auto early_days = cal::early_days(*usual, listed, *source, *chart, input, static_cast<std::size_t>(n),
                                      usual_memo, nullptr, nights);
    if (trading_days) cal::end_with_left_out_days(*usual, *source, *chart, *trading_days, early_days, usual_memo);
    // The chart bar of the input bar that opens at t, if these hours trade then.
    const auto chart_bar = [&](const cal::SessionCalendar& hours, std::int64_t t, cal::SessionDayMemo& days) {
        auto b = cal::early_day(hours, *chart, *source, early_days, t, days);
        if (!b) b = cal::chart_for_input(hours, *chart, *source, t, days);
        // A day, a week or a month closes with a date's own hours. A bar beside them makes it longer.
        std::pair<std::int64_t, std::int64_t> window{t, t + 1};
        if (b && b->last_traded_close_ms <= t && &days == &beside_memo
            && cal::in_session(hours, t, days, &window)) b->last_traded_close_ms = window.second;
        if (b && (b->last_traded_close_ms <= t || b->next_period_open_ms <= t)) b.reset();
        return b;
    };
    // Whether trading ends at t. One more bar there is a closing print.
    const auto closes_at = [](const cal::SessionCalendar& hours, std::int64_t t, cal::SessionDayMemo& days) {
        return t > std::numeric_limits<std::int64_t>::min() && cal::in_session(hours, t - 1, days)
            && !cal::in_session(hours, t, days);
    };
    // The chart bar that holds a closing print at t, as the driver has it. The print can have that
    // bar for itself. It covers one millisecond.
    const auto print_bar = [&](const cal::SessionCalendar& hours, std::int64_t t, cal::SessionDayMemo& days) {
        auto b = closes_at(hours, t, days) ? cal::chart_for_input(hours, *chart, *source, t, days) : std::nullopt;
        if (b) b->last_traded_close_ms = t + 1;
        return b;
    };
    // The weekday mask controls which bars trade, not where the declared
    // legs open. Include the other leg even at a masked week's edge.
    std::optional<cal::NativeSessionDay> day;
    auto leg_clock = lower_ms;
    const Bar* first = input;
    auto next_chart = chart_only.begin();
    while (first != input + n || next_chart != chart_only.end()) {
        const bool uncovered = next_chart != chart_only.end()
            && (first == input + n || next_chart->timestamp < first->timestamp);
        // The usual hours. Where only the default week leaves the bar out, the same hours on any
        // day, and for a bar that came beside a date's own hours the usual ones on that date.
        const auto opens = uncovered ? next_chart->timestamp : first->timestamp;
        const auto* calendar = &*usual;
        auto* days = &usual_memo;
        // The path has smaller bars in a Monday's night on Sunday's evening, too.
        if (magnified && chart->is_fixed() && night_by_clock(*usual, opens, usual_memo)) {
            const auto clock = cal::hours_on_any_day(*usual, usual_memo);
            calendar = &clock.calendar;
            days = &clock.memo;
        }
        auto b = chart_bar(*calendar, opens, *days);
        const auto otherwise = [&](const auto& find, const cal::SessionCalendar& hours, cal::SessionDayMemo& other) {
            if (b) return;
            b = find(hours, opens, other);
            if (b) { calendar = &hours; days = &other; }
        };
        if (any_day) otherwise(chart_bar, *any_day, any_day_memo);
        if (beside) otherwise(chart_bar, *usual, beside_memo);
        if (!calendar_chart) {
            otherwise(print_bar, *usual, usual_memo);
            if (any_day) otherwise(print_bar, *any_day, any_day_memo);
            if (beside) otherwise(print_bar, *usual, beside_memo);
        }
        // Count the same four halts the driver visits on an uncovered bar.
        if (uncovered) {
            const auto open = next_chart++->timestamp;
            const auto span = cal::interval_containing(*calendar, *chart, open, *days);
            auto& row = add(prototype);
            row.chart_open_ms = row.available_from_ms = open;
            row.chart_end_ms = row.available_to_ms = span ? span->last_traded_close_ms : open;
            row.required_input_clock = row.actual_input_clock = clock_name(*chart);
            row.required_slots = row.actual_slots = 0;
            row.required_points = row.actual_points = points_per_bar;
            row.path_kind = "chart OHLC only";
            continue;
        }
        // An early or a late bar lies in no hours. The run's chart has it all the same, in the cell
        // that it has on the clock, and the magnifier has no smaller bar there.
        const bool beside_hours = !b && chart->is_fixed();
        if (beside_hours) {
            b = cal::chart_for_input(*usual, *chart, *source, opens, usual_memo);
            if (b && b->next_period_open_ms <= opens) b.reset();
            if (b) b->last_traded_close_ms = b->next_period_open_ms;
        }
        if (!b) {
            auto& row = add(prototype);
            const auto open = first->timestamp;
            row.available_from_ms = open;
            if (calendar_chart && open < std::numeric_limits<std::int64_t>::max()) {
                // TradingView runs such charts (#1426). With no next bar, cover one millisecond.
                row.chart_open_ms = open;
                ++first;
                const auto end = first == input + n ? open + 1 : first->timestamp;
                row.chart_end_ms = row.available_to_ms = end;
                row.required_slots = row.actual_slots = 0;
                row.required_points = row.actual_points = points_per_bar;
                row.path_kind = "chart OHLC only";
                continue;
            }
            row.reason = "history tick chart interval unavailable";
            break;
        }
        const Bar* next = at(cal::lower_cut(*calendar, *chart, *source, b->next_period_open_ms, *days));
        if (beside && !chart_input && calendar == &*usual) {
            // A date's own close ends its last chart bar. Bars that came behind it go on with this
            // bar as far as its cell reaches. A day, a week or a month holds them anyway.
            const Bar* late = chart->is_calendar() ? next - 1 : next;
            const auto more = late == input + n ? std::nullopt : chart_bar(*usual, late->timestamp, beside_memo);
            if (more && more->open_ms == b->open_ms) {
                days = &beside_memo;
                b->last_traded_close_ms = std::max(b->last_traded_close_ms, more->last_traded_close_ms);
                b->next_period_open_ms = more->next_period_open_ms;
                next = at(cal::lower_cut(*calendar, *chart, *source, b->next_period_open_ms, *days));
            }
        }
        // A break can end a chart bar, whose closing print still belongs to it.
        if (!chart_input && next != input + n && next->timestamp == b->last_traded_close_ms) {
            const auto print = print_bar(*calendar, next->timestamp, *days);
            if (print && print->open_ms == b->open_ms) ++next;
        }
        auto& memo = *days;
        const auto begin = b->eligible_open_ms, end = b->last_traded_close_ms;
        auto required_ms = lower_ms;
        if (magnified && lower_ms > 0) {
            if (!day || !day->holds(begin)) {
                const auto& active = cal::schedule_at(*calendar, begin);
                day = active.declared_days() ? cal::session_day_at(active.without_day_mask(), begin)
                                             : cal::session_day_at(*calendar, begin, memo);
                leg_clock = grid_ms;
                if (day) {
                    for (const auto& leg : day->spans)
                        leg_clock = std::gcd(leg_clock, leg.first % lower_ms);
                }
            }
            // Calendar bars run between nominal opens. Fixed bars keep their
            // declared width even when a session close clips the last bar.
            required_ms = chart_ms > 0 ? leg_clock
                : std::gcd(b->next_period_open_ms - b->open_ms, leg_clock);
            prototype.required_input_clock = clock_name(required_ms);
        }
        auto& row = add(prototype);
        const Bar* chart_first = first;
        auto row_end = end;
        if (chart_input) {
            // One input bar per row: it ends where the next input bar inside its
            // interval starts, else at the interval's last traded close.
            next = first + 1;
            if (next != input + n && next->timestamp < b->next_period_open_ms)
                row_end = next->timestamp;
        }
        row.chart_open_ms = chart_input ? first->timestamp : b->open_ms;
        const auto recorded = lookup ? lookup(*row.chart_open_ms) : std::nullopt;
        if (recorded) row.chart_open_ms = recorded->timestamp;
        row.chart_end_ms = row_end;
        row.available_from_ms = first->timestamp;
        const auto last = (next - 1)->timestamp;
        // An aggregate ends with its last contributor. For a calendar
        // input that is the traded close, not a fixed number of hours.
        if (calendar_chart) {
            row.available_to_ms = row_end;
        } else if (source->is_calendar()) {
            const auto final = cal::interval_containing(*calendar, *source, last, memo);
            if (final) row.available_to_ms = std::min(row_end, final->last_traded_close_ms);
        } else {
            row.available_to_ms = last + std::min(source_ms, row_end - last);
        }
        first = next;
        if (!magnified || beside_hours) {
            // The inputs that are there make the chart bar, as in a run that calculates once a bar.
            // A feed in the magnifier's own timeframe is walked as it is, also beside the hours.
            const int walked = magnified && supplied ? static_cast<int>(next - chart_first) : 0;
            row.required_slots = row.actual_slots = walked;
            row.required_points = row.actual_points = points_per_bar * std::max(walked, 1);
            row.path_kind = walked ? "retained lower" : "chart OHLC only";
            continue;
        }
        auto slot = cal::interval_containing(*calendar, *lower, begin, memo);
        if (!slot || (lower_ms <= 0 && !supplied)) {
            row.reason = "missing lower-timeframe feed";
            continue;
        }
        const auto first_slot_open = input_cut(*calendar, *source, slot->eligible_open_ms, memo);
        row.phase = first_slot_open < begin ? "starts with straddler" : "aligned open";
        // The common grid describes the clocks. A supplied or finer feed
        // need not tile the chart bar to provide its occupied slots.
        const bool usable_feed = supplied || source_ms < lower_ms;
        row.required_slots = row.actual_slots = 0;
        row.required_points = row.actual_points = 0;
        const double chart_open = recorded ? recorded->open : chart_first->open;
        const double chart_close = recorded ? recorded->close : (next - 1)->close;
        const Bar* last_owned = nullptr;
        while (slot && slot->eligible_open_ms < end) {
            // A slot that a date's own close ends goes on with the bars behind it, as the path has it.
            if (days == &beside_memo && slot->last_traded_close_ms < end) {
                const auto more = cal::interval_containing(*calendar, *lower, slot->last_traded_close_ms, memo);
                if (more && more->open_ms == slot->open_ms) slot = more;
            }
            const auto lo = slot->eligible_open_ms, hi = slot->last_traded_close_ms;
            if (hi <= lo) break;
            auto owner = cal::early_day(*calendar, *chart, *source, early_days, hi - 1, memo);
            if (!owner) owner = cal::lower_owner(*calendar, *chart, *slot, memo);
            if (!owner) break;
            if (owner->open_ms != b->open_ms) break;
            if (!usable_feed) {
                ++row.required_slots;
                row.required_points += points_per_bar;
            } else {
                const auto from = input_cut(*calendar, *source, lo, memo);
                const auto to = input_cut(*calendar, *source, hi, memo);
                const Bar* start = at(from);
                const Bar* stop = at(to);
                // An empty slot has no print, whether bars are supplied or grouped.
                // The path builder passes supplied bars through individually.
                // Only finer contributors form one aggregate for this slot.
                for (const Bar* part = start; part < stop;) {
                    const Bar* past = aggregates_input(source_ms, lower_ms) ? stop : part + 1;
                    ++row.required_slots;
                    // A crossing may contain only the earlier trade. The
                    // chart itself opens at its first trade after the edge.
                    if (start < chart_first) row.available_from_ms = start->timestamp;
                    const int points = points_per_bar
                        + (row.required_slots == 1 && chart_open != part->open);
                    row.required_points += points;
                    // Only a fixed clock has a grid in milliseconds.
                    if (std::all_of(part, past, [&](const Bar& bar) {
                            return !source_ms || (bar.timestamp - from) % source_ms == 0;
                        })) {
                        ++row.actual_slots;
                        row.actual_points += points;
                        last_owned = past - 1;
                    }
                    part = past;
                }
            }
            if (hi >= end) break;
            slot = cal::interval_containing(*calendar, *lower, slot->next_input_open_ms, memo);
        }
        // No slot of the hours holds a closing print. The path has it among bars that it passes
        // through, up to the end of the chart bar, and leaves it out where it groups finer ones. A
        // chart bar without any slot walks its own four prices.
        if (usable_feed && closes_at(*calendar, last, memo)) {
            if (supplied && last < b->next_period_open_ms && !cal::can_straddle(*source, *chart)) {
                last_owned = next - 1;
                ++row.required_slots;
                ++row.actual_slots;
                const int points = points_per_bar + (row.required_slots == 1 && chart_open != last_owned->open);
                row.required_points += points;
                row.actual_points += points;
            } else if (!row.required_slots) {
                row.required_points = row.actual_points = points_per_bar;
                row.path_kind = "chart OHLC only";
                continue;
            }
        }
        if (last_owned && last_owned->close != chart_close) {
            ++row.required_points;
            ++row.actual_points;
        }
        if (!usable_feed) {
            row.path_kind = source_ms == chart_ms ? "chart OHLC only" : "unavailable";
            row.actual_points = source_ms == chart_ms ? points_per_bar : -1;
            row.reason = "missing lower-timeframe feed";
            missing(row, begin, end);
            continue;
        }
        if (row.actual_points != row.required_points || row.actual_slots != row.required_slots)
            row.reason = "incomplete lower-timeframe feed";
        row.path_kind = row.actual_slots == row.required_slots ? "retained lower" : "partial lower";
    }
    if (current) write(*current);
}

std::string history_tick_coverage_json(const std::vector<HistoryTickCoverage>& rows) {
    std::string out = "[";
    for (const auto& r : rows) {
        if (out.size() != 1) out += ',';
        out += '{';
        const auto integer = [&](const char* name, std::optional<std::int64_t> value) {
            out += '"'; out += name; out += "\":";
            out += value ? std::to_string(*value) : "null";
            out += ',';
        };
        const auto count = [&](const char* name, int value) {
            integer(name, value < 0 ? std::nullopt : std::optional<std::int64_t>(value));
        };
        const auto word = [&](const char* name, const std::string& value) {
            out += '"'; out += name; out += "\":";
            internal::canonical_json::append_json_string(out, value);
            out += ',';
        };
        integer("chart_open_ms", r.chart_open_ms); integer("chart_end_ms", r.chart_end_ms);
        integer("available_from_ms", r.available_from_ms); integer("available_to_ms", r.available_to_ms);
        integer("missing_from_ms", r.missing_from_ms); integer("missing_to_ms", r.missing_to_ms);
        word("session", r.session); word("timezone", r.timezone);
        word("required_input_clock", r.required_input_clock); word("actual_input_clock", r.actual_input_clock);
        word("lower_clock", r.lower_clock); word("path_kind", r.path_kind);
        word("phase", r.phase); word("reason", r.reason);
        count("required_slots", r.required_slots); count("actual_slots", r.actual_slots);
        count("required_points", r.required_points); count("actual_points", r.actual_points);
        integer("bodies", r.bodies);
        out += "\"observations\":[";
        for (const auto& p : r.observations) {
            if (out.back() != '[') out += ',';
            out += '['; out += std::to_string(p.ordinal); out += ',';
            if (!internal::canonical_json::append_json_number(out, p.quote)) out += "null";
            out += ']';
        }
        out += "]}";
    }
    out += ']';
    return out;
}

void visit_history_tick_coverage_json(const HistoryTickRows& rows,
                                      const std::function<void(std::string_view)>& write) {
    write("[");
    for (std::size_t i = 0; i < rows.size(); ++i) {
        // The array of this row alone, without its brackets.
        const auto single = history_tick_coverage_json({rows.at(i)});
        if (i != 0) write(",");
        write(std::string_view(single).substr(1, single.size() - 2));
    }
    write("]");
}

std::string history_tick_refusal_json(const HistoryTickCoverage& row, std::size_t rows) {
    auto text = history_tick_coverage_json({row});
    // Before the brace of the only row and the bracket of the array.
    text.insert(text.size() - 2, ",\"coverage_rows\":" + std::to_string(rows));
    return text;
}

namespace {

constexpr std::optional<std::int64_t> HistoryTickCoverage::*kRowTimes[] = {
    &HistoryTickCoverage::chart_open_ms, &HistoryTickCoverage::chart_end_ms,
    &HistoryTickCoverage::available_from_ms, &HistoryTickCoverage::available_to_ms,
    &HistoryTickCoverage::missing_from_ms, &HistoryTickCoverage::missing_to_ms};
constexpr int HistoryTickCoverage::*kRowCounts[] = {
    &HistoryTickCoverage::required_slots, &HistoryTickCoverage::actual_slots,
    &HistoryTickCoverage::required_points, &HistoryTickCoverage::actual_points};
constexpr std::string HistoryTickCoverage::*kRowWords[] = {
    &HistoryTickCoverage::session, &HistoryTickCoverage::timezone,
    &HistoryTickCoverage::required_input_clock, &HistoryTickCoverage::actual_input_clock,
    &HistoryTickCoverage::lower_clock, &HistoryTickCoverage::path_kind,
    &HistoryTickCoverage::phase, &HistoryTickCoverage::reason};

}  // namespace

struct HistoryTickRows::State {
    // A row on scratch. `present` has a bit for each time and one for `bodies`.
    struct Row {
        std::int64_t times[std::size(kRowTimes)];
        std::uint64_t first_observation;
        std::uint64_t present;
        std::int32_t counts[std::size(kRowCounts)];
        std::int32_t bodies;
        std::uint32_t observations;
        std::uint32_t words[std::size(kRowWords)];
    };
    static constexpr std::size_t bodies_bit = std::size(kRowTimes);
    static constexpr auto share = ::pineforge::detail::Store::diagnostics;

    ::pineforge::detail::NativeRows<Row> rows;
    ::pineforge::detail::NativeRows<HistoryTickCoverage::Observation> observations;
    // Each text once: rows repeat the hours, the clocks and a few fixed words.
    std::vector<std::string> words;
    std::optional<std::size_t> opened;
    HistoryTickCoverage open_row;

    State(std::size_t bytes, const std::string& directory, const ScratchIoPolicy& io)
        : rows(bytes / 2, directory, io, nullptr, share),
          observations(bytes / 2, directory, io, nullptr, share) {}

    std::uint32_t number(const std::string& text) {
        const auto found = std::find(words.begin(), words.end(), text);
        const auto index = found - words.begin();
        if (found == words.end()) words.push_back(text);
        return static_cast<std::uint32_t>(index);
    }

    Row pack(const HistoryTickCoverage& from) {
        Row row{};
        for (std::size_t i = 0; i < std::size(kRowTimes); ++i) {
            const auto& time = from.*kRowTimes[i];
            row.times[i] = time.value_or(0);
            row.present |= std::uint64_t{time.has_value()} << i;
        }
        for (std::size_t i = 0; i < std::size(kRowCounts); ++i) row.counts[i] = from.*kRowCounts[i];
        for (std::size_t i = 0; i < std::size(kRowWords); ++i) row.words[i] = number(from.*kRowWords[i]);
        row.bodies = from.bodies.value_or(0);
        row.present |= std::uint64_t{from.bodies.has_value()} << bodies_bit;
        row.first_observation = observations.size();
        row.observations = static_cast<std::uint32_t>(from.observations.size());
        for (const auto& observation : from.observations) observations.push_back(observation);
        return row;
    }

    HistoryTickCoverage unpack(const Row& row) const {
        HistoryTickCoverage out;
        for (std::size_t i = 0; i < std::size(kRowTimes); ++i)
            if ((row.present >> i) & 1) out.*kRowTimes[i] = row.times[i];
        for (std::size_t i = 0; i < std::size(kRowCounts); ++i) out.*kRowCounts[i] = row.counts[i];
        for (std::size_t i = 0; i < std::size(kRowWords); ++i) out.*kRowWords[i] = words[row.words[i]];
        if ((row.present >> bodies_bit) & 1) out.bodies = row.bodies;
        out.observations.reserve(row.observations);
        for (std::uint32_t i = 0; i < row.observations; ++i)
            out.observations.push_back(observations[row.first_observation + i]);
        return out;
    }
};

HistoryTickRows::HistoryTickRows(std::size_t bytes, const std::string& directory,
                                 const ScratchIoPolicy& io)
    : state_(std::make_shared<State>(bytes, directory, io)) {}

HistoryTickCoverage HistoryTickRows::at(std::size_t index) const {
    if (!state_)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "history tick coverage holds no rows");
    return state_->opened == index ? state_->open_row : state_->unpack(state_->rows[index]);
}

void HistoryTickRows::push_back(const HistoryTickCoverage& row) {
    state_->rows.push_back(state_->pack(row));
    ++count_;
}

void HistoryTickRows::pop_back() {
    state_->rows.shrink(--count_);
    if (state_->opened == count_) state_->opened.reset();
}

void HistoryTickRows::join(const std::function<std::int64_t(std::int64_t)>& opening) {
    if (!count_) return;
    const auto read = [&](std::size_t index) {
        auto row = at(index);
        row.chart_open_ms = opening(row.available_from_ms.value());
        return row;
    };
    std::size_t kept = 0;
    auto bar = read(0);
    for (std::size_t i = 1; i < count_; ++i) {
        auto row = read(i);
        if (row.chart_open_ms != bar.chart_open_ms) {
            state_->rows.set(kept++, state_->pack(bar));
            bar = std::move(row);
            continue;
        }
        bar.chart_end_ms = row.chart_end_ms;
        bar.available_to_ms = row.available_to_ms;
        // Without smaller bars the chart bar is walked on its own four prices.
        if (!row.required_slots) continue;
        bar.required_slots += row.required_slots;
        bar.actual_slots += row.actual_slots;
        bar.required_points += row.required_points;
        bar.actual_points += row.actual_points;
    }
    state_->rows.set(kept++, state_->pack(bar));
    state_->rows.shrink(kept);
    state_->opened.reset();
    count_ = kept;
}

HistoryTickCoverage& HistoryTickRows::open(std::size_t index) {
    if (!state_ || state_->opened != index) {
        auto next = at(index);
        if (state_->opened) state_->rows.set(*state_->opened, state_->pack(state_->open_row));
        state_->open_row = std::move(next);
        state_->opened = index;
    }
    return state_->open_row;
}

HistoryTickRows::BarBytes HistoryTickRows::most_for_a_bar(std::size_t session_chars,
                                                          std::size_t timezone_chars) {
    // An input bar that is a whole chart bar, with the longest words and numbers
    // of a run that was admitted: no row of it has a reason or a missing time.
    // The script calculates at the bar's four prices, and once more at a chart
    // open and at a chart close of their own. A second input bar in the same
    // chart bar adds four prices and no row, so it takes less.
    constexpr int points = 6;
    // The ordinal goes on through the whole run, whose bars have an int number.
    constexpr HistoryTickCoverage::Observation widest{
        std::uint64_t{points} * std::numeric_limits<int>::max(), -std::numeric_limits<double>::min()};
    HistoryTickCoverage row;
    row.chart_open_ms = row.chart_end_ms = row.available_from_ms = row.available_to_ms =
        std::numeric_limits<std::int64_t>::min();
    row.required_input_clock = row.actual_input_clock = row.lower_clock = "unavailable";
    row.path_kind = "chart OHLC only";
    row.phase = "starts with straddler";
    row.required_slots = row.actual_slots = 1;
    row.required_points = row.actual_points = points;
    row.bodies = points;
    row.observations = {widest, widest, widest, widest, widest, widest};
    // The comma before the next row takes the place of one of the brackets.
    return {history_tick_coverage_json({row}).size() - 1 + session_chars + timezone_chars,
            sizeof(State::Row) + points * sizeof(widest)};
}

std::vector<Bar> tradingview_magnifier_bars(const Bar* bars, int n,
                                            const std::string& input_tf,
                                            const std::string& script_tf,
                                            const std::string& session,
                                            const std::string& timezone) {
    // The materialized and borrowed paths use the same slot owners and stamps.
    const auto source = make_magnifier_path_source(bars, n, input_tf, script_tf, session, timezone);
    std::vector<Bar> path;
    path.reserve(source->count());
    source->for_each([](void* context, const Bar& bar) noexcept {
        static_cast<std::vector<Bar>*>(context)->push_back(bar);
        return true;
    }, &path);
    return path;
}

namespace {

[[noreturn]] void path_invariant(const char* message) {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {}, message);
}

std::int64_t after_stamp(std::int64_t stamp) {
    if (stamp == std::numeric_limits<std::int64_t>::max())
        throw coded<std::overflow_error>(RunFailureCode::run_options_rejected,
                                         {{"option", "intrabar_path"}},
                                         "magnifier timestamp exhausted");
    return stamp + 1;
}

// All durable fields below are derived cursor/storage state. Identity is the
// count-first fold of the complete logical path, taken eagerly at configure;
// notes, cursor positions and buffer addresses introduce no broker state.
class MagnifierPathSource final : public NativeLowerPathSource {
    const Bar* input_;
    int n_;
    ChartLookup lookup_;
    std::optional<cal::Timeframe> input_tf_, chart_tf_, slot_tf_;
    std::optional<cal::SessionCalendar> calendar_, any_day_;
    const SessionCorrections own_hours_;
    std::size_t count_ = 0;

    // What an input bar is to the path.
    enum class Part : unsigned {
        joins,       // adds to the path bar of the one before
        opens,       // begins a path bar at its own time
        opens_late,  // begins one at the time of the next input bar
        listed,      // begins one at another time, or is left out
        none,        // there is no further input bar
    };
    // Input bars left out. Where there are none of them (`until` is `from`),
    // one that begins a path bar at `stamp`.
    struct Listed {
        int from, until;
        std::int64_t stamp;
    };
    // The calendar is asked once, at construction. Every walk reads here what it
    // said: two bits an input bar, and a list for the few that need more.
    struct Parts {
        static constexpr std::size_t in_word = 32;
        std::vector<std::uint64_t> words;
        std::vector<Listed> listed;
        std::size_t path_bars = 0;

        explicit Parts(int n) : words(static_cast<std::size_t>(n) / in_word + 1) {}
        Part at(int bar) const {
            const auto i = static_cast<std::size_t>(bar);
            return static_cast<Part>((words[i / in_word] >> (i % in_word * 2)) & 3);
        }
        void set(int bar, Part part) {
            const auto i = static_cast<std::size_t>(bar);
            words[i / in_word] |= static_cast<std::uint64_t>(part) << (i % in_word * 2);
        }
        void leave_out(int from, int until) {
            set(from, Part::listed);
            listed.push_back({from, until, 0});
        }
    };
    std::optional<Parts> parts_;  // none: the whole input stands for itself

    struct Row {
        std::int64_t chart, slot, owner;
        int index;
    };
    // The input bars that have a place in the calendar, in order.
    struct Rows {
        const MagnifierPathSource* source;
        int at = 0;
        bool failed = false;
        cal::SessionDayMemo memo, any_day_memo, beside_memo;
        InputOwners owners, any_day_owners, beside_owners, clock_owners;
        // Up to here a date goes by the clock, because its night has come on the evening before it (night_by_clock).
        std::int64_t clock_until = std::numeric_limits<std::int64_t>::min();

        explicit Rows(const MagnifierPathSource* value) : source(value) {
            memo.own_hours(*source->calendar_, source->own_hours_);
            if (source->any_day_) any_day_memo.own_hours(*source->any_day_, source->own_hours_);
            beside_memo.own_hours(*source->calendar_, source->own_hours_, true);
        }
        bool next(Row& row) {
            while (at < source->n_) {
                const int index = at++;
                const auto t = source->input_[index].timestamp;
                const auto place = [&](const cal::SessionCalendar& hours, InputOwners& found,
                                       cal::SessionDayMemo& days) {
                    if (!found.locate(hours, *source->input_tf_, *source->slot_tf_, *source->chart_tf_, t, days))
                        return false;
                    row = {found.chart->open_ms, found.slot_key(*source->input_tf_, *source->slot_tf_, t),
                           found.owner->open_ms, index};
                    return true;
                };
                const auto place_by_clock = [&] {
                    const auto hours = cal::hours_on_any_day(*source->calendar_, memo);
                    return place(hours.calendar, clock_owners, hours.memo);
                };
                if (t < clock_until && place_by_clock()) return true;
                if (place(*source->calendar_, owners, memo)
                    || (source->any_day_ && place(*source->any_day_, any_day_owners, any_day_memo))) return true;
                // A bar that came beside a date's own hours is walked with its chart bar.
                if (beside_memo.has_own_hours() && place(*source->calendar_, beside_owners, beside_memo)) return true;
                if (const auto until = night_by_clock(*source->calendar_, t, memo)) {
                    clock_until = *until;
                    if (place_by_clock()) return true;
                }
                // Skip a known session break. An unresolved calendar still needs the raw feed.
                const auto day = cal::session_day_at(*source->calendar_, t, memo);
                if (day && !day->in_session_at(t)) continue;
                failed = true;
                return false;
            }
            return false;
        }
    };

    // Pair the slots with the chart bars that own them, in one walk. Nothing is
    // paired where an input bar has no place in the calendar.
    std::optional<Parts> pair() const {
        struct ChartBar { std::int64_t key; int first; };
        struct Slot { std::int64_t owner; int first, until; };
        Parts parts(n_);
        std::deque<ChartBar> charts;  // begun, and no later one has slots yet
        std::deque<Slot> slots;       // begun, and their chart bar hasn't
        std::optional<std::int64_t> chart, slot, holder;  // of the input bar before
        std::optional<std::size_t> dropped;  // the entry of its slot, when that is left out
        std::int64_t floor = 0;
        bool active = false;  // the first of `charts` has slots
        int seen = 0;
        Rows rows(this);
        Row row{};
        while (rows.next(row)) {
            // The bars of a session break belong to nothing.
            if (seen != row.index) parts.leave_out(seen, row.index);
            seen = row.index + 1;
            if (chart != row.chart) {
                chart = row.chart;
                charts.push_back({row.chart, row.index});
            }
            // A date's own close can part a slot between two chart bars.
            if (slot != row.slot || holder != row.owner) {
                slot = row.slot;
                holder = row.owner;
                slots.push_back({row.owner, row.index, seen});
            } else if (!slots.empty()) {
                slots.back().until = seen;
            } else if (dropped) {
                parts.listed[*dropped].until = seen;
            }
            while (!charts.empty() && !slots.empty()) {
                const auto [key, chart_first] = charts.front();
                const auto [owner, first, until] = slots.front();
                if (owner == key) {
                    const auto own = input_[first].timestamp;
                    if (!active) floor = std::max(key, input_[chart_first].timestamp);
                    active = true;
                    const auto stamp = std::max(own, floor);
                    floor = after_stamp(stamp);
                    if (stamp == own) {
                        parts.set(first, Part::opens);
                    } else if (first + 1 < n_ && stamp == input_[first + 1].timestamp) {
                        parts.set(first, Part::opens_late);
                    } else {
                        parts.set(first, Part::listed);
                        parts.listed.push_back({first, first, stamp});
                    }
                    ++parts.path_bars;
                    dropped.reset();
                    slots.pop_front();
                } else if (!active && owner < key) {
                    // Its chart bar has no input bar.
                    parts.leave_out(first, until);
                    dropped = parts.listed.size() - 1;
                    slots.pop_front();
                } else {
                    // The kernel walks the prices of a chart bar without slots.
                    active = false;
                    charts.pop_front();
                }
            }
        }
        if (rows.failed) return std::nullopt;
        for (const auto& left : slots) parts.leave_out(left.first, left.until);
        if (seen != n_) parts.leave_out(seen, n_);
        std::sort(parts.listed.begin(), parts.listed.end(),
                  [](const Listed& a, const Listed& b) { return a.from < b.from; });
        return parts;
    }

    // A position among the input bars, and in the list.
    struct Cursor {
        int at = 0;
        std::size_t listed = 0;
    };
    // What the next input bar is to the path, past those left out.
    Part reach(Cursor& cursor) const {
        while (cursor.at < n_) {
            const auto part = parts_->at(cursor.at);
            if (part != Part::listed) return part;
            // A slot left out can hold a break with an entry of its own.
            const auto& listed = parts_->listed;
            while (listed[cursor.listed].from < cursor.at) ++cursor.listed;
            if (listed[cursor.listed].until == cursor.at) return part;
            cursor.at = listed[cursor.listed].until;
        }
        return Part::none;
    }
    bool read(Cursor& cursor, Bar& out) const {
        const auto part = reach(cursor);
        if (part == Part::none) return false;
        out = input_[cursor.at++];
        if (part == Part::opens_late) out.timestamp = input_[cursor.at].timestamp;
        if (part == Part::listed) out.timestamp = parts_->listed[cursor.listed].stamp;
        while (reach(cursor) == Part::joins) {
            const Bar& bar = input_[cursor.at++];
            out.high = std::max(out.high, bar.high);
            out.low = std::min(out.low, bar.low);
            out.close = bar.close;
            out.volume += bar.volume;
        }
        return true;
    }

    bool selected_ = false;
    std::int64_t begin_ = 0, end_ = 0;
    NativeBarView view_{nullptr, 0};
    std::vector<Bar> segment_, scratch_;
    Cursor cursor_;
    std::optional<Bar> next_;

public:
    MagnifierPathSource(const Bar* input, int n, const std::string& input_tf,
                         const std::string& script_tf, const std::string& session,
                         const std::string& timezone, const ChartLookup& lookup,
                         const SessionCorrections& own_hours)
        : input_(input), n_(input && n > 0 ? n : 0), lookup_(lookup), own_hours_(own_hours) {
        count_ = static_cast<std::size_t>(n_);
        if (n_ == 0) return;
        input_tf_ = cal::parse_timeframe(input_tf);
        chart_tf_ = cal::parse_timeframe(script_tf);
        slot_tf_ = cal::parse_timeframe(tradingview_intrabar_timeframe(script_tf));
        if (!input_tf_ || !chart_tf_ || !slot_tf_) return;
        // A coarser feed cannot build the requested slots. Walk its original
        // stamps; the consumer's interval cuts already select their owners.
        const auto input_ms = fixed_ms(*input_tf_);
        const auto slot_ms = fixed_ms(*slot_tf_);
        if (!aggregates_input(input_ms, slot_ms)
            && (input_ms != slot_ms || !cal::can_straddle(*input_tf_, *chart_tf_))) return;
        for (int i = 1; i < n_; ++i)
            if (input_[i].timestamp <= input_[i - 1].timestamp) return;
        calendar_ = chart_hours(session, timezone);
        if (!calendar_) return;
        any_day_ = any_day_hours(calendar_);
        parts_ = pair();
        if (parts_) count_ = parts_->path_bars;
    }

    std::size_t count() const override { return count_; }
    bool for_each(Visitor visitor, void* context) const override {
        if (visitor == nullptr) path_invariant("null magnifier visitor");
        if (!parts_) {
            for (int i = 0; i < n_; ++i) if (!visitor(context, input_[i])) return false;
        } else {
            Cursor cursor;
            Bar bar{};
            while (read(cursor, bar)) if (!visitor(context, bar)) return false;
        }
        return true;
    }

    NativeBarView segment(std::int64_t begin, std::int64_t end) override {
        if (end < begin || (selected_ && (begin < begin_ || end < end_)))
            path_invariant("magnifier window moved backwards");
        if (selected_ && begin == begin_ && end == end_) return view_;
        if (!parts_) {
            // Fallback is the input view itself: no path allocation or copy.
            const Bar* first = input_;
            const Bar* last = input_;
            if (n_ != 0) {
                const auto less = [](const Bar& bar, std::int64_t t) { return bar.timestamp < t; };
                first = std::lower_bound(input_, input_ + n_, begin, less);
                last = std::lower_bound(first, input_ + n_, end, less);
            }
            view_ = {first, n_ == 0 ? 0 : static_cast<std::size_t>(last - first)};
            next_ = n_ == 0 || last == input_ + n_ ? std::nullopt : std::optional<Bar>(*last);
        } else {
            // A candidate cursor and second reusable buffer make publication
            // atomic. Keep overlap rows from the previous window, then append
            // only new rows; look-ahead is a distinct single-bar buffer.
            auto candidate = cursor_;
            auto next = next_;
            scratch_.clear();
            for (const auto& bar : segment_)
                if (bar.timestamp >= begin) scratch_.push_back(bar);
            Bar bar{};
            for (;;) {
                if (next) { bar = *next; next.reset(); }
                else if (!read(candidate, bar)) break;
                if (bar.timestamp >= end) { next = bar; break; }
                if (bar.timestamp >= begin) scratch_.push_back(bar);
            }
            segment_.swap(scratch_);
            cursor_ = candidate;
            next_ = next;
            view_ = {segment_.data(), segment_.size()};
        }
        begin_ = begin;
        end_ = end;
        selected_ = true;
        return view_;
    }
    const Bar* next_after_segment() const noexcept override {
        return next_ ? &*next_ : nullptr;
    }
};

} // namespace

std::unique_ptr<NativeLowerPathSource> make_magnifier_path_source(
        const Bar* bars, int n, const std::string& input_tf,
        const std::string& script_tf, const std::string& session,
        const std::string& timezone) {
    return make_magnifier_path_source(bars, n, input_tf, script_tf, session, timezone, nullptr);
}

std::unique_ptr<NativeLowerPathSource> make_magnifier_path_source(
        const Bar* bars, int n, const std::string& input_tf,
        const std::string& script_tf, const std::string& session,
        const std::string& timezone, const ChartLookup& lookup, const SessionCorrections& own_hours) {
    return std::make_unique<MagnifierPathSource>(bars, n, input_tf, script_tf, session, timezone,
                                                  lookup, own_hours);
}

}  // namespace pineforge::source
