// TradingView's bar-magnifier intrabars (the TradingView intrabar import): the table
// that picks the intrabar timeframe for a chart, and the lower-timeframe path
// the Pine adapter hands the kernel's intrabar path for a magnified run.
#include <pineforge/source/magnifier_intrabars.hpp>

#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>

#include "../native_calendar_memo.hpp"
#include "../canonical_json.hpp"

#include <algorithm>
#include <cstdint>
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

Bar one_price(double price, std::int64_t timestamp) noexcept {
    Bar bar{};
    bar.open = bar.high = bar.low = bar.close = price;
    bar.volume = 0.0;
    bar.timestamp = timestamp;
    return bar;
}

// A chart boundary print shares the adjacent execution when their prices match.
bool separate_print(double chart_price, double adjacent_price) noexcept {
    return chart_price != adjacent_price;
}

// A parent interval owns a child bar's entire OHLC at its last traded instant.
auto lower_owner(const cal::SessionCalendar& calendar, const cal::Timeframe& parent,
                 const cal::NativeInterval& slot, cal::SessionDayMemo& memo) {
    return cal::interval_containing(calendar, parent, slot.last_traded_close_ms - 1, memo);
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
        if (!chart || t >= chart->next_period_open_ms) {
            chart = cal::interval_containing(calendar, chart_tf, t, memo);
            if (!chart) return false;
        }
        if (!slot || t >= next_slot_input) {
            const auto cell = cal::interval_containing(calendar, input_tf, t, memo);
            if (!cell || cell->last_traded_close_ms <= cell->eligible_open_ms) return false;
            slot = lower_owner(calendar, lower_tf, *cell, memo);
            if (!slot || slot->last_traded_close_ms <= slot->open_ms) return false;
            owner = lower_owner(calendar, chart_tf, *slot, memo);
            if (!owner) return false;
            next_slot_input = input_cut(calendar, input_tf, slot->last_traded_close_ms, memo);
        }
        return true;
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
    if (seconds < 30) return "1S";
    if (seconds < kMinute) return "5S";
    if (seconds < 5 * kMinute) return "10S";
    if (seconds < 10 * kMinute) return "30S";
    if (seconds < 15 * kMinute) return "1";
    if (seconds < 30 * kMinute) return "2";
    if (seconds < 60 * kMinute) return "5";
    if (seconds < 240 * kMinute) return "10";
    if (seconds < kDay) return "30";
    if (seconds < 3 * kDay) return "60";
    if (seconds < 7 * kDay) return "240";
    return "1D";
}

std::vector<HistoryTickCoverage> history_tick_window(
        const Bar* input, int n, const std::string& input_tf, const std::string& script_tf,
        const std::string& session, const std::string& timezone, bool magnified) {
    // A traded bar has four halts even at one price. A print has one.
    constexpr int points_per_bar = 4;
    HistoryTickCoverage prototype;
    prototype.session = session;
    prototype.timezone = timezone;
    const auto calendar = cal::parse_session(session, timezone);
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
    if (!calendar || !chart || !source || (source_ms <= 0 && !supplied)
        || (magnified && !lower)) {
        prototype.reason = "history tick input or calendar interval unavailable";
        return {prototype};
    }
    if (!input || n <= 0) {
        prototype.reason = "empty history tick input";
        prototype.actual_input_clock = "unavailable";
        return {prototype};
    }
    for (int i = 1; i < n; ++i) {
        if (input[i].timestamp <= input[i - 1].timestamp) {
            prototype.reason = "history tick input is not strictly ordered";
            return {prototype};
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
    std::vector<HistoryTickCoverage> result;
    cal::SessionDayMemo memo;
    // The weekday mask controls which bars trade, not where the declared
    // legs open. Include the other leg even at a masked week's edge.
    const auto mask = session.rfind(':');
    const auto clock_calendar = magnified && mask != std::string::npos
        ? cal::parse_session(session.substr(0, mask), timezone) : std::nullopt;
    cal::SessionDayMemo clock_memo;
    std::optional<cal::NativeSessionDay> day;
    auto leg_clock = lower_ms;
    const Bar* first = input;
    while (first != input + n) {
        auto b = cal::interval_containing(*calendar, *chart, first->timestamp, memo);
        if (!b || b->last_traded_close_ms <= first->timestamp
            || b->next_period_open_ms <= first->timestamp) {
            auto& row = result.emplace_back(prototype);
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
                day = clock_calendar ? cal::session_day_at(*clock_calendar, begin, clock_memo)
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
        if (calendar->all_day() && !result.empty() && result.back().chart_end_ms < begin) {
            auto gap = prototype;
            gap.chart_open_ms = result.back().chart_end_ms;
            gap.chart_end_ms = begin;
            gap.missing_from_ms = gap.chart_open_ms;
            gap.missing_to_ms = begin;
            gap.reason = "missing chart interval in history tick input";
            result.push_back(std::move(gap));
        }
        auto& row = result.emplace_back(prototype);
        const Bar* chart_first = first;
        const Bar* next = at(b->next_period_open_ms);
        auto row_end = end;
        if (chart_input) {
            // One input bar per row: it ends where the next input bar inside its
            // interval starts, else at the interval's last traded close.
            next = first + 1;
            if (next != input + n && next->timestamp < b->next_period_open_ms)
                row_end = next->timestamp;
        }
        row.chart_open_ms = chart_input ? first->timestamp : b->open_ms;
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
        const bool usable_feed = lower->is_calendar() ? supplied : source_ms <= required_ms;
        row.required_slots = row.actual_slots = 0;
        row.required_points = row.actual_points = 0;
        const Bar* last_owned_input = nullptr;
        while (slot && slot->eligible_open_ms < end) {
            const auto lo = slot->eligible_open_ms, hi = slot->last_traded_close_ms;
            if (hi <= lo) break;
            const auto owner = lower_owner(*calendar, *chart, *slot, memo);
            if (!owner) break;
            if (owner->open_ms != b->open_ms) {
                // The next chart owns this slot. This chart closes at its
                // last trade, which can precede several empty slots.
                const bool closing_print = !last_owned_input
                    || separate_print((next - 1)->close, last_owned_input->close);
                row.required_points += closing_print;
                if (usable_feed) row.actual_points += closing_print;
                break;
            }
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
                    if (part < chart_first) {
                        row.available_from_ms = part->timestamp;
                        const bool leading_print = separate_print(chart_first->open, part->open);
                        row.required_points += leading_print;
                        row.actual_points += leading_print;
                    }
                    // A slot is one print only when the whole span stayed
                    // at its opening price and nothing traded.
                    const int points = std::all_of(part, past, [&](const Bar& bar) {
                        return bar.volume == 0.0 && bar.open == part->open && bar.high == part->open
                            && bar.low == part->open && bar.close == part->open;
                    }) ? 1 : points_per_bar;
                    row.required_points += points;
                    // Only a fixed clock has a grid in milliseconds.
                    if (std::all_of(part, past, [&](const Bar& bar) {
                            return !source_ms || (bar.timestamp - from) % source_ms == 0;
                        })) {
                        last_owned_input = past - 1;
                        ++row.actual_slots;
                        row.actual_points += points;
                    }
                    part = past;
                }
            }
            if (hi >= end) break;
            slot = cal::interval_containing(*calendar, *lower, slot->next_input_open_ms, memo);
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
    return result;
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

std::vector<Bar> tradingview_magnifier_bars(const Bar* bars, int n,
                                            const std::string& input_tf,
                                            const std::string& script_tf,
                                            const std::string& session,
                                            const std::string& timezone) {
    std::vector<Bar> unchanged;
    if (!bars || n <= 0) return unchanged;
    unchanged.assign(bars, bars + n);

    const auto input = cal::parse_timeframe(input_tf);
    const auto chart = cal::parse_timeframe(script_tf);
    const auto intrabar = cal::parse_timeframe(tradingview_intrabar_timeframe(script_tf));
    if (!input || !chart || !intrabar) return unchanged;
    // Aggregate finer input bars. At the intrabar's own timeframe the
    // input already is the path; coarser input cannot supply those bars.
    const std::int64_t input_ms = fixed_ms(*input);
    const std::int64_t intrabar_ms = fixed_ms(*intrabar);
    if (!aggregates_input(input_ms, intrabar_ms)) return unchanged;
    for (int i = 1; i < n; ++i) {
        if (bars[i].timestamp <= bars[i - 1].timestamp) return unchanged;
    }
    const auto calendar = cal::parse_session(session, timezone);
    if (!calendar) return unchanged;
    cal::SessionDayMemo memo;

    // Every input bar's chart bar, and its intrabar with the chart bar that
    // owns it -- the one holding the intrabar's last traded instant. Both are
    // the calendar's own intervals, the ones the kernel aggregates with.
    struct Row { std::int64_t chart_open; std::int64_t slot_open; std::int64_t owner_open; };
    std::vector<Row> rows(static_cast<std::size_t>(n));
    InputOwners owners;
    for (int i = 0; i < n; ++i) {
        if (!owners.locate(*calendar, *input, *intrabar, *chart, bars[i].timestamp, memo)) return unchanged;
        rows[static_cast<std::size_t>(i)] = {owners.chart->open_ms, owners.slot->open_ms, owners.owner->open_ms};
    }

    // Consecutive runs of the input: chart bars, and intrabars with their
    // owner. Both partitions are time-ordered, and an owner never precedes
    // the chart bar of its intrabar's first input.
    struct Span { std::int64_t key; std::int64_t owner; int first; int last; };
    std::vector<Span> charts, slots;
    for (int i = 0; i < n; ++i) {
        const auto& row = rows[static_cast<std::size_t>(i)];
        if (charts.empty() || charts.back().key != row.chart_open)
            charts.push_back({row.chart_open, row.chart_open, i, i});
        else
            charts.back().last = i;
        if (slots.empty() || slots.back().key != row.slot_open)
            slots.push_back({row.slot_open, row.owner_open, i, i});
        else
            slots.back().last = i;
    }

    std::vector<Bar> path;
    path.reserve(slots.size() + 2 * charts.size());
    std::size_t slot = 0;
    for (const auto& bar : charts) {
        // An intrabar owned by a chart bar the input never reaches has no
        // chart bar to walk in; TradingView has none either.
        while (slot < slots.size() && slots[slot].owner < bar.key) ++slot;
        const std::size_t owned_begin = slot;
        while (slot < slots.size() && slots[slot].owner == bar.key) ++slot;
        if (owned_begin == slot) continue;  // the kernel walks the chart bar's own OHLC
        const Bar& chart_first = bars[bar.first];
        const Bar& chart_last = bars[bar.last];
        std::int64_t floor = chart_first.timestamp;
        if (slots[owned_begin].first < bar.first
            && separate_print(chart_first.open, bars[slots[owned_begin].first].open)) {
            // A distinct chart open trades before the straddler's open.
            path.push_back(one_price(chart_first.open, floor));
            ++floor;
        }
        for (std::size_t s = owned_begin; s < slot; ++s) {
            const Span& span = slots[s];
            Bar intrabar = bars[span.first];
            for (int i = span.first + 1; i <= span.last; ++i) {
                intrabar.high = std::max(intrabar.high, bars[i].high);
                intrabar.low = std::min(intrabar.low, bars[i].low);
                intrabar.close = bars[i].close;
                intrabar.volume += bars[i].volume;
            }
            intrabar.timestamp = std::max(bars[span.first].timestamp, floor);
            floor = intrabar.timestamp + 1;
            path.push_back(intrabar);
        }
        if (slots[slot - 1].last < bar.last && separate_print(chart_last.close, path.back().close)) {
            // A distinct chart close trades after the last owned slot.
            path.push_back(one_price(chart_last.close, std::max(chart_last.timestamp, floor)));
        }
    }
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
    std::optional<cal::Timeframe> input_tf_, chart_tf_, slot_tf_;
    std::optional<cal::SessionCalendar> calendar_;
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
        cal::SessionDayMemo memo;
        InputOwners owners;

        explicit Rows(const MagnifierPathSource* value) : source(value) {}
        // Calendar memos are disposable caches, not part of cursor position.
        Rows(const Rows& other)
            : source(other.source), at(other.at), failed(other.failed), owners(other.owners) {}
        bool next(Row& row) {
            if (at == source->n_) return false;
            const auto t = source->input_[at].timestamp;
            if (!owners.locate(*source->calendar_, *source->input_tf_, *source->slot_tf_,
                               *source->chart_tf_, t, memo)) {
                failed = true;
                return false;
            }
            row = {owners.chart->open_ms, owners.slot->open_ms, owners.owner->open_ms, at++};
            return true;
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
        bool active = false, opening = false, closing = false;
        explicit Cursor(const MagnifierPathSource* value)
            : source(value), charts(value, false), slots(value, true), slot(slots.next()) {}

        bool next(Bar& out) {
            while (!active) {
                chart = charts.next();
                if (!chart) return false;
                while (slot && slot->owner < chart->key) slot = slots.next();
                // No owned slot: the kernel walks this chart bar's own OHLC.
                if (!slot || slot->owner != chart->key) continue;
                const Bar& first = source->input_[chart->first];
                floor = first.timestamp;
                opening = slot->first < chart->first && separate_print(first.open, slot->value.open);
                closing = false;
                active = true;
            }
            if (opening) {
                out = one_price(source->input_[chart->first].open, floor);
                floor = after_stamp(floor);
                opening = false;
            } else if (closing) {
                const Bar& last = source->input_[chart->last];
                out = one_price(last.close, std::max(last.timestamp, floor));
                active = false;
            } else {
                out = slot->value;
                out.timestamp = std::max(out.timestamp, floor);
                floor = after_stamp(out.timestamp);
                const int last = slot->last;
                slot = slots.next();
                if (!slot || slot->owner != chart->key) {
                    closing = last < chart->last
                        && separate_print(source->input_[chart->last].close, out.close);
                    if (!closing) active = false;
                }
            }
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
                         const std::string& timezone)
        : input_(input), n_(input && n > 0 ? n : 0) {
        count_ = static_cast<std::size_t>(n_);
        if (n_ == 0) return;
        input_tf_ = cal::parse_timeframe(input_tf);
        chart_tf_ = cal::parse_timeframe(script_tf);
        slot_tf_ = cal::parse_timeframe(tradingview_intrabar_timeframe(script_tf));
        if (!input_tf_ || !chart_tf_ || !slot_tf_) return;
        const auto input_ms = fixed_ms(*input_tf_);
        const auto slot_ms = fixed_ms(*slot_tf_);
        if (!aggregates_input(input_ms, slot_ms)) return;
        for (int i = 1; i < n_; ++i)
            if (input_[i].timestamp <= input_[i - 1].timestamp) return;
        calendar_ = cal::parse_session(session, timezone);
        if (!calendar_) return;
        // A failure anywhere means today's ENTIRE unchanged input. Decide
        // before the count/digest can emit even one aggregated row.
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
                candidate->charts.rows.memo = std::move(cursor_->charts.rows.memo);
                candidate->slots.rows.memo = std::move(cursor_->slots.rows.memo);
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
    return std::make_unique<MagnifierPathSource>(bars, n, input_tf, script_tf, session, timezone);
}

}  // namespace pineforge::source
