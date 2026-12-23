// TradingView's bar-magnifier intrabars (the TradingView intrabar import): the table
// that picks the intrabar timeframe for a chart, and the lower-timeframe path
// the Pine adapter hands the kernel's intrabar path for a magnified run.
#include <pineforge/source/magnifier_intrabars.hpp>

#include <pineforge/detail/native_rows.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>

#include "../native_calendar_memo.hpp"
#include "../canonical_json.hpp"

#include <algorithm>
#include <cstdint>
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
std::int64_t input_cut(const cal::SessionCalendar& calendar, const cal::Timeframe& input,
                       std::int64_t boundary, cal::SessionDayMemo& memo) {
    const auto cell = cal::interval_containing(calendar, input, boundary, memo);
    return cell && cell->last_traded_close_ms > boundary ? cell->eligible_open_ms : boundary;
}

// Consecutive input opens up to the next cut belong to the same lower slot.
struct InputOwners {
    std::optional<cal::NativeInterval> chart, slot, owner;
    std::int64_t next_slot_input = 0;

    bool locate(const cal::SessionCalendar& calendar, const cal::Timeframe& input_tf,
                const cal::Timeframe& lower_tf, const cal::Timeframe& chart_tf,
                std::int64_t t, cal::SessionDayMemo& memo) {
        if (!slot || t >= next_slot_input) {
            const auto cell = cal::interval_containing(calendar, input_tf, t, memo);
            if (!cell || cell->last_traded_close_ms <= cell->eligible_open_ms) return false;
            slot = cal::lower_owner(calendar, path_clock(input_tf, lower_tf), *cell, memo);
            if (!slot || slot->last_traded_close_ms <= slot->open_ms) return false;
            owner = cal::lower_owner(calendar, chart_tf, *slot, memo);
            if (!owner) return false;
            next_slot_input = input_cut(calendar, input_tf, slot->last_traded_close_ms, memo);
        }
        if (!chart || t >= cal::lower_cut(calendar, chart_tf, input_tf, chart->next_period_open_ms, memo)) {
            chart = cal::chart_for_input(calendar, chart_tf, input_tf, t, memo);
            if (!chart) return false;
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
    auto hours = cal::parse_session(session, timezone);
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
        const std::function<void(HistoryTickCoverage&)>& write) {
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
    cal::SessionDayMemo usual_memo, any_day_memo;
    const auto outside = [&](const cal::SessionCalendar& hours, std::int64_t t, cal::SessionDayMemo& days) {
        const auto b = cal::chart_for_input(hours, *chart, *source, t, days);
        return !b || b->last_traded_close_ms <= t || b->next_period_open_ms <= t;
    };
    // Whether only the default week leaves out the bar that opens at t.
    const auto off_week = [&](std::int64_t t) {
        return any_day && outside(*usual, t, usual_memo) && !outside(*any_day, t, any_day_memo);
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
        const bool extra = off_week(uncovered ? next_chart->timestamp : first->timestamp);
        const auto* calendar = extra ? &*any_day : &*usual;
        auto& memo = extra ? any_day_memo : usual_memo;
        // Count the same four halts the driver visits on an uncovered bar.
        if (uncovered) {
            const auto open = next_chart++->timestamp;
            const auto span = cal::interval_containing(*calendar, *chart, open, memo);
            auto& row = add(prototype);
            row.chart_open_ms = row.available_from_ms = open;
            row.chart_end_ms = row.available_to_ms = span ? span->last_traded_close_ms : open;
            row.required_input_clock = row.actual_input_clock = clock_name(*chart);
            row.required_slots = row.actual_slots = 0;
            row.required_points = row.actual_points = points_per_bar;
            row.path_kind = "chart OHLC only";
            continue;
        }
        auto b = cal::chart_for_input(*calendar, *chart, *source, first->timestamp, memo);
        if (!b || b->last_traded_close_ms <= first->timestamp
            || b->next_period_open_ms <= first->timestamp) {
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
        if (cal::schedule_at(*calendar, begin).all_day() && current
            && current->chart_end_ms < begin) {
            auto gap = prototype;
            gap.chart_open_ms = current->chart_end_ms;
            gap.chart_end_ms = begin;
            gap.missing_from_ms = gap.chart_open_ms;
            gap.missing_to_ms = begin;
            gap.reason = "missing chart interval in history tick input";
            add(gap);
        }
        auto& row = add(prototype);
        const Bar* chart_first = first;
        const Bar* next = at(cal::lower_cut(*calendar, *chart, *source, b->next_period_open_ms, memo));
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
        if (!magnified) {
            row.required_slots = row.actual_slots = 0;
            row.required_points = row.actual_points = points_per_bar;
            row.path_kind = "chart OHLC only";
            if (source_ms < chart_ms && chart_ms % source_ms == 0) {
                const Bar* p = chart_first;
                for (auto t = begin; t < end;) {
                    const auto step = std::min(source_ms, end - t);
                    if (p != next && p->timestamp == t) ++p;
                    else missing(row, t, t + step);
                    t += step;
                }
                if (row.missing_from_ms || p != next) row.reason = "incomplete chart input";
            }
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
            const auto lo = slot->eligible_open_ms, hi = slot->last_traded_close_ms;
            if (hi <= lo) break;
            const auto owner = cal::lower_owner(*calendar, *chart, *slot, memo);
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

[[noreturn]] void path_failure(const char* message) {
    throw coded<std::runtime_error>(RunFailureCode::run_options_rejected,
                                    {{"option", "intrabar_path"}}, message);
}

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
// caches, cursor positions and buffer addresses introduce no broker state.
class MagnifierPathSource final : public NativeLowerPathSource {
    const Bar* input_;
    int n_;
    ChartLookup lookup_;
    std::optional<cal::Timeframe> input_tf_, chart_tf_, slot_tf_;
    std::optional<cal::SessionCalendar> calendar_, any_day_;
    bool fallback_ = true;
    std::size_t count_ = 0;

    struct Row {
        std::int64_t chart, slot, owner;
        int index;
    };
    struct Rows {
        const MagnifierPathSource* source;
        int at = 0;
        bool failed = false;
        cal::SessionDayMemo memo, any_day_memo;
        InputOwners owners, any_day_owners;

        explicit Rows(const MagnifierPathSource* value) : source(value) {}
        // Calendar memos are disposable caches, not part of cursor position.
        Rows(const Rows& other)
            : source(other.source), at(other.at), failed(other.failed), owners(other.owners),
              any_day_owners(other.any_day_owners) {}
        void take_memos(Rows& other) {
            memo = std::move(other.memo);
            any_day_memo = std::move(other.any_day_memo);
        }
        bool next(Row& row) {
            while (at < source->n_) {
                const int index = at++;
                const auto t = source->input_[index].timestamp;
                const auto place = [&](const std::optional<cal::SessionCalendar>& hours,
                                       InputOwners& found, cal::SessionDayMemo& days) {
                    if (!hours || !found.locate(*hours, *source->input_tf_, *source->slot_tf_,
                                                *source->chart_tf_, t, days)) return false;
                    row = {found.chart->open_ms, found.slot_key(*source->input_tf_, *source->slot_tf_, t),
                           found.owner->open_ms, index};
                    return true;
                };
                if (place(source->calendar_, owners, memo)
                    || place(source->any_day_, any_day_owners, any_day_memo)) return true;
                // Skip a known session break. An unresolved calendar still needs the raw feed.
                const auto day = cal::session_day_at(*source->calendar_, t, memo);
                if (day && !day->in_session_at(t)) continue;
                failed = true;
                return false;
            }
            return false;
        }
    };
    struct Span {
        std::int64_t key, owner;
        int first, last;
        Bar value;
    };
    struct Spans {
        Rows rows;
        bool slots;
        std::optional<Row> pending;
        Spans(const MagnifierPathSource* source, bool is_slot) : rows(source), slots(is_slot) {}
        std::optional<Span> next() {
            Row row{};
            if (pending) { row = *pending; pending.reset(); }
            else if (!rows.next(row)) {
                if (rows.failed) path_failure("magnifier calendar lookup changed after pre-scan");
                return std::nullopt;
            }
            Span out{slots ? row.slot : row.chart, slots ? row.owner : row.chart,
                     row.index, row.index, rows.source->input_[row.index]};
            while (rows.next(row)) {
                if ((slots ? row.slot : row.chart) != out.key) {
                    pending = row;
                    break;
                }
                out.last = row.index;
                if (slots) {
                    const Bar& bar = rows.source->input_[row.index];
                    out.value.high = std::max(out.value.high, bar.high);
                    out.value.low = std::min(out.value.low, bar.low);
                    out.value.close = bar.close;
                    out.value.volume += bar.volume;
                }
            }
            if (rows.failed) path_failure("magnifier calendar lookup changed after pre-scan");
            return out;
        }
    };
    struct Cursor {
        const MagnifierPathSource* source;
        Spans charts, slots;
        std::optional<Span> chart, slot;
        std::int64_t floor = 0;
        bool active = false;
        explicit Cursor(const MagnifierPathSource* value)
            : source(value), charts(value, false), slots(value, true), slot(slots.next()) {}

        bool next(Bar& out) {
            while (!active) {
                chart = charts.next();
                if (!chart) return false;
                while (slot && slot->owner < chart->key) slot = slots.next();
                // No owned slot: the kernel walks this chart bar's own OHLC.
                if (!slot || slot->owner != chart->key) continue;
                floor = std::max(chart->key, source->input_[chart->first].timestamp);
                active = true;
            }
            out = slot->value;
            out.timestamp = std::max(out.timestamp, floor);
            floor = after_stamp(out.timestamp);
            slot = slots.next();
            active = slot && slot->owner == chart->key;
            return true;
        }
    };

    bool selected_ = false;
    std::int64_t begin_ = 0, end_ = 0;
    NativeBarView view_{nullptr, 0};
    std::vector<Bar> segment_, scratch_;
    std::unique_ptr<Cursor> cursor_;
    std::optional<Bar> next_;

public:
    MagnifierPathSource(const Bar* input, int n, const std::string& input_tf,
                         const std::string& script_tf, const std::string& session,
                         const std::string& timezone, const ChartLookup& lookup)
        : input_(input), n_(input && n > 0 ? n : 0), lookup_(lookup) {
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
        // Decide whole-feed fallback before counting or publishing any groups.
        Rows rows(this);
        Row row{};
        while (rows.next(row)) {}
        if (rows.failed) return;
        fallback_ = false;
        count_ = 0;
        Cursor cursor(this);
        Bar bar{};
        while (cursor.next(bar)) {
            if (count_ == std::numeric_limits<std::size_t>::max())
                throw coded<std::overflow_error>(RunFailureCode::run_options_rejected,
                                                 {{"option", "intrabar_path"}},
                                                 "magnifier path count exhausted");
            ++count_;
        }
    }

    std::size_t count() const override { return count_; }
    bool for_each(Visitor visitor, void* context) const override {
        if (visitor == nullptr) path_invariant("null magnifier visitor");
        if (fallback_) {
            for (int i = 0; i < n_; ++i) if (!visitor(context, input_[i])) return false;
        } else {
            Cursor cursor(this);
            Bar bar{};
            while (cursor.next(bar)) if (!visitor(context, bar)) return false;
        }
        return true;
    }

    NativeBarView segment(std::int64_t begin, std::int64_t end) override {
        if (end < begin || (selected_ && (begin < begin_ || end < end_)))
            path_invariant("magnifier window moved backwards");
        if (selected_ && begin == begin_ && end == end_) return view_;
        if (fallback_) {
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
            auto candidate = cursor_ ? std::make_unique<Cursor>(*cursor_)
                                     : std::make_unique<Cursor>(this);
            // The copy carries position only. Hand the candidate what the
            // published cursor's calendar memos have resolved, or every window
            // binds two memos and resolves its session days again. A candidate
            // that fails takes them with it: the published cursor keeps its
            // position, and the next candidate starts from empty memos.
            if (cursor_) {
                candidate->charts.rows.take_memos(cursor_->charts.rows);
                candidate->slots.rows.take_memos(cursor_->slots.rows);
            }
            auto next = next_;
            scratch_.clear();
            for (const auto& bar : segment_)
                if (bar.timestamp >= begin) scratch_.push_back(bar);
            Bar bar{};
            for (;;) {
                if (next) { bar = *next; next.reset(); }
                else if (!candidate->next(bar)) break;
                if (bar.timestamp >= end) { next = bar; break; }
                if (bar.timestamp >= begin) scratch_.push_back(bar);
            }
            segment_.swap(scratch_);
            cursor_.swap(candidate);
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
        const std::string& timezone, const ChartLookup& lookup) {
    return std::make_unique<MagnifierPathSource>(bars, n, input_tf, script_tf, session, timezone,
                                                  lookup);
}

}  // namespace pineforge::source
