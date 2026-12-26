#pragma once
/*
 * engine_internal.hpp — RUNTIME-PRIVATE header. Lives in src/, not in
 * include/pineforge/, so external consumers cannot reach these symbols.
 *
 * Declares the path-resolution helpers shared between the runtime's
 * translation units after the phase-7 split:
 *
 *   engine_path_resolve.cpp  - definitions of path::* helpers
 *   native_execution_consumer.cpp - request matching (uses path helpers)
 *   engine_orders.cpp        - execute_market_* (uses path helpers)
 *
 * The pineforge::internal namespace makes the helpers cross-TU visible
 * without exposing them to external consumers (-fvisibility=hidden on
 * the runtime target keeps them out of any final .so symbol table).
 */

#include <pineforge/engine.hpp>
#include <pineforge/order_action.hpp>

#include "native_feed_period.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge {
namespace internal {

// A copied quote keeps its identity even for NaN. The two zero signs
// compare equal, just as they do when the account compares prices.
inline bool same_quote(double a, double b) noexcept {
    return a == b || std::memcmp(&a, &b, sizeof a) == 0;
}

template <typename Word>
inline Word load_word(const char* p) noexcept {
    Word word;
    std::memcpy(&word, p, sizeof word);
    return word;
}

// Compares the length and every byte where the texts stand: most of them are so short that a
// call would take longer. The last word may overlap the previous one.
inline bool same_text(const std::string& a, const std::string& b) noexcept {
    const std::size_t n = a.size();
    if (n != b.size()) return false;
    const char* x = a.data();
    const char* y = b.data();
    if (n >= 8) {
        for (std::size_t i = 0; i + 8 < n; i += 8) {
            if (load_word<std::uint64_t>(x + i) != load_word<std::uint64_t>(y + i)) return false;
        }
        return load_word<std::uint64_t>(x + n - 8) == load_word<std::uint64_t>(y + n - 8);
    }
    if (n >= 4) {
        return load_word<std::uint32_t>(x) == load_word<std::uint32_t>(y)
            && load_word<std::uint32_t>(x + n - 4) == load_word<std::uint32_t>(y + n - 4);
    }
    // Three bytes or fewer: the first, the middle and the last are all of them.
    return n == 0 || (x[0] == y[0] && x[n / 2] == y[n / 2] && x[n - 1] == y[n - 1]);
}

PeriodStamps late_day_opens(const std::string&, const std::string&,
                            const PeriodStamps&, detail::FeedTimes, int, const std::string&);

// Trading date of the period boundary used by crosses_boundary (Monday for weeks).
int64_t session_period_key(int64_t ms, const std::string& tz, const std::string& session,
                           CalendarPeriod period);

// Whether each night trades right behind the last day in front of it, by a file of days with a night apart that stamps
// them at their openings: the one of a Monday is on Friday's evening then. In front of a day off it trades, too, and
// counts for the day behind. Not where Monday's is on Sunday's evening, nor where no Monday tells it.
bool nights_follow_last_days(const Bar* rows, std::size_t count, const std::string& tz);

// A chart bar of several days that came in begins with its first day, the date of its stamp (TradingPeriod::row_date),
// whatever time that stamp has: midnight of the date, say, in a market that opens on the evening before. For each of
// `bars` with a row of that day ahead of its stamp, and behind the bar before it, `found` gets the places of the bar
// and of the first such row. `date_of` gives the date of a row. Bars, rows and dates are in order.
// In hours with a night apart from the day the one in front of a day off counts for the day behind it. By the hours
// alone it has the date of the day off, and nobody has to tell the run of that. The rows show it where a bar's date has
// none ahead of the stamp and the last one there lies in such a night: rows of whole days (`whole_days`) lack that date
// altogether then, and shorter ones have it by day. `night_of` gives the opening of the night in which a row lies. For
// whole days it does so only where nights_follow_last_days: elsewhere the bar can carry the date of a day off itself,
// and the last row ahead of it is a day of the bar in front.
template <typename DateOf, typename NightOf, typename Found>
void visit_first_days(const Bar* bars, std::size_t n_bars, const Bar* rows, std::size_t n_rows, bool whole_days,
                      const std::string& tz, const std::string& session, const DateOf& date_of,
                      const NightOf& night_of, const Found& found) {
    const auto before = [](const Bar& row, int64_t ms) { return row.timestamp < ms; };
    const auto place = [&](const Bar* row) { return static_cast<std::size_t>(row - rows); };
    const Bar* const end = rows + n_rows;
    const Bar *from = rows, *front = rows;  // behind the last stamp, and where the bar in front begins
    for (std::size_t bar = 0; bar < n_bars; ++bar) {
        const auto stamp = bars[bar].timestamp;
        const Bar* const until = std::lower_bound(from, end, stamp, before);
        const auto date = TradingPeriod::row_date(stamp, CalendarPeriod::DAY, tz, session);
        const Bar* first = std::partition_point(from, until,
            [&](const Bar& row) { return date_of(place(&row)) < date; });
        const auto by_night = [&] {
            const bool its_own = until != end && date_of(place(until)) == date;
            return whole_days ? !its_own : its_own && !night_of(place(until));
        };
        if (first == until && until != from) {
            const std::optional<int64_t> night = night_of(place(until - 1));
            const Bar* const opens = night && by_night() ? std::lower_bound(from, until, *night, before) : until;
            if (!bar || opens != front) first = opens;  // the bar in front keeps a row
        }
        if (first != until) found(bar, place(first));
        from = until;
        front = first;
    }
}
// Gives each of `bars` that has such rows the opening of their day, where `rows` are shorter than a day. The hours can
// have the night of a Monday on Friday's evening, and a market can trade it on Sunday's: there it is the first row.
// False where no bar has any.
bool open_with_first_days(std::vector<Bar>& bars, const Bar* rows, std::size_t n_rows, const std::string& tz,
                          const std::string& session);

// Build the chart partition from ordered calendar days, given as open and
// exclusive close. The caller supplies a nonempty calendar.
void build_calendar_day_partition(
    NativeDayPartition& out, const std::string& tz, const std::string& session,
    const SessionDates& days,
    std::size_t projection_cache_bytes, const std::string& scratch_directory);

// The same for one day alone. Few ask for its date, its week and its month, so these are
// worked out when something first reads the day while it is the active partition.
void set_lone_day(NativeDayPartition& out, const std::string& tz, const std::string& session,
                  const SessionPeriod& day);

// A transaction spends the booked close first. Whole steps already
// account for the entire order. In continuous units the low part of the
// sum belongs to the opening after the opposite book has been consumed.
inline double transaction_opening(order_action::Transact flow, double closed,
                                  const order_action::SizeStep& step) noexcept {
    const double units = std::abs(flow.signed_units);
    if (closed == 0.0) return units;
    const double rest = std::max(0.0, order_action::StepBalance::difference(units, closed, step));
    return step > 0 ? rest : flow.opening_magnitude(rest);
}

struct QuantityBalance {
    double deducted;
    double left;
};

// Adjacent step counts can print as the same balance. Absorb a debit
// only if subtracting it directly also leaves the balance unchanged.
inline double working_remainder(double before, double amount,
                                const order_action::SizeStep& step) noexcept {
    const double counted = order_action::StepBalance::difference(before, amount, step);
    return counted == before ? before - amount : counted;
}

// The book counts whole units even without a declared step. A plain
// difference can end one last place beside the size it trades, or lose a unit.
inline order_action::SizeStep counted_step(const order_action::SizeStep& declared) noexcept {
    if (declared != 0.0) return declared;
    return {order_action::quantity_unit, declared.arithmetic()};
}

// So it does for two sizes of which one lies between two declared steps.
inline order_action::SizeStep counted_step(const order_action::SizeStep& declared,
                                           double first, double second) noexcept {
    if (order_action::StepBalance::count_pair(first, second, declared)) return declared;
    return {order_action::quantity_unit, declared.arithmetic()};
}

// A plan can take at most what earlier plans left. The same
// capped subtraction applies to a grant, a working order and a group cut.
inline std::optional<QuantityBalance> balance_after(double before, double requested,
                                                    const order_action::SizeStep& step) noexcept {
    if (!std::isfinite(before) || before < 0.0 || !std::isfinite(requested) || requested < 0.0)
        return std::nullopt;
    // A size that nothing is taken from stays as it is, to the last bit.
    if (requested == 0.0 && before > 0.0) return QuantityBalance{0.0, before};
    const double amount = std::min(before, requested);
    const double left = working_remainder(before, amount, counted_step(step, before, amount));
    if (!(left >= 0.0 && left <= before)) return std::nullopt;
    // Less than one unit left of a cut is no size.
    if (amount > 0.0 && left < order_action::quantity_unit) return QuantityBalance{amount, 0.0};
    return QuantityBalance{left == before ? 0.0 : amount, left};
}

// ── Path-resolution helpers (defined in engine_path_resolve.cpp) ──
// The open-proximity rule: O -> H -> L -> C when the open is nearer the high
// (|H-O| < |O-L|), otherwise O -> L -> H -> C, ties low-first. A run that
// declares a leg order (NativeRunSpec::path_order) is walked in it by the
// consumer (NativeExecutionConsumer::path_high_first), which hands that order
// to the intrabar sampler itself (sample_price_path_ordered below). Until R5
// lane D2-A a thread-local override, installed around the sampler alone,
// carried it in here; it was AUTO everywhere else, which is what this
// answers.
bool bar_path_uses_high_first(const Bar& bar);
// Return earliest path position (segment index + [0..1] interpolation) where
// price level is crossed on OHLC path. Returns false if never crossed.
// The caller chooses the leg order (O->H->L->C or O->L->H->C), so a position
// found here lies on the same walk as the matcher's own (src/native_matching.hpp).
bool first_touch_position(const Bar& bar, bool high_first, double level,
                          double* out_pos);
// Same 4-waypoint path, but with the leg order chosen by the caller (so a
// tick-quantized twin of a bar walks the raw bar's leg order).
void fill_bar_path_points_ordered(const Bar& bar, bool high_first, double path[4]);
// ── The magnifier sampler in a caller's leg order (defined in magnifier.cpp) ──
// sample_price_path and sample_price_path_volume_weighted
// (<pineforge/magnifier.hpp>) walk the open-proximity order; these forms walk
// the order the caller resolved and give, bit for bit, what the public forms
// give when bar_path_uses_high_first(bar) answers `high_first`. The native
// intrabar driver samples through them in its run's declared order. Neither
// keeps state between calls.
void sample_price_path_ordered(const Bar& bar, bool high_first, int n_samples,
                               MagnifierDistribution dist, std::vector<double>& out);
void sample_price_path_volume_weighted_ordered(const Bar& bar, bool high_first,
                                               int base_samples, double mean_volume,
                                               int min_samples, int max_samples,
                                               MagnifierDistribution dist,
                                               std::vector<double>& out);

// The four ENDPOINTS samples of one bar -- the open, the two turning points
// and the close -- computed directly (the optional-hook and quiet-point changes): the same values, from
// the same operations, as the general routine gives for four samples, without
// its t-value pass. It answers false, writing nothing, for every bar whose
// four turning times are not four distinct ones (a zero, non-finite or
// zero-length leg), which the general routine serves.
bool sample_endpoints4(const Bar& bar, bool high_first, double out[4]) noexcept;

// sample_price_path_ordered takes sample_endpoints4 for every four-sample
// ENDPOINTS call unless set_direct_endpoints(false) turns it off, which
// restores the general routine for every call. The path is exact, so it is
// not a run-spec choice: the switch and the counts exist so
// tests/test_magnifier_endpoints4.cpp can hold the two computations equal bit
// for bit and see which one ran. Both are process-wide and a sampler call
// only reads them; no host reaches either.
struct EndpointPathCounts {
    std::uint64_t direct = 0;
    std::uint64_t general = 0;
};

void set_direct_endpoints(bool enabled) noexcept;
// Enabled, zeroes the counts and counts every later four-sample ENDPOINTS
// call by the path it took; disabled, stops counting.
void count_endpoint_paths(bool enabled) noexcept;
EndpointPathCounts endpoint_path_counts() noexcept;
#ifndef NDEBUG
// The bars that were split into finer ones (RuntimeChildren).
extern thread_local std::uint64_t lower_tf_syntheses_for_test;
#endif
// Days, weeks and months are cut by the calendar, not by length. A trading day holds two bars of
// 1440 minutes when its session has two parts, or when a holiday's trading counts for the day
// after it. So bars in minutes are never the days themselves.
inline bool joined_by_calendar(const std::string& requested_tf, const std::string& bar_tf) {
    return tf_is_daily_or_higher(requested_tf) && !tf_is_daily_or_higher(bar_tf);
}
// Is a requested bar put together from rows of `bar_tf`? Shorter rows are, also where they don't
// divide it, such as five days and a week. A row of its own timeframe is the requested bar itself.
inline bool joins_rows(const std::string& requested_tf, const std::string& bar_tf) {
    const int ratio = tf_ratio(bar_tf, requested_tf), row = tf_to_seconds(bar_tf);
    // Months have no length that tells whether they are the same.
    if (ratio == -1) return !same_timeframe(requested_tf, bar_tf);
    return (row > 0 && row < tf_to_seconds(requested_tf)) || (ratio == 1 && joined_by_calendar(requested_tf, bar_tf));
}
// ── Fused settlement (the compact context reads, defined in engine_execution.cpp) ──
// A settlement call that a book of at most one lot settles in one pass
// (BacktestEngine::NativeSettlementStage::OneLot) takes that pass unless
// set_fused_settlement(false) turns it off, which restores the staged chain
// for every call. The pass is exact, so it is not a run-spec choice: the
// switch and the counts exist so tests/test_native_fused_settlement.cpp can
// hold the two computations equal bit for bit and see which one ran. Both are
// process-wide and a run only reads them; no host reaches either.
// The fused-capable entries, as the counts index them: the inspection of a
// candidate, the precommit preview and the settlement of an order.
enum class SettlementEntry : int { Inspect = 0, Preview = 1, Settle = 2 };
inline constexpr int kSettlementEntries = 3;

struct SettlementPathCounts {
    std::uint64_t fused[kSettlementEntries] = {};
    std::uint64_t staged[kSettlementEntries] = {};
};

void set_fused_settlement(bool enabled) noexcept;
// Enabled, zeroes the counts and counts every later call of a fused-capable
// entry by the path it took; disabled, stops counting.
void count_settlement_paths(bool enabled) noexcept;
SettlementPathCounts settlement_path_counts() noexcept;

// The row's P&L is net of both fees. Only its entry share belongs in the
// cost, and that share is already in account currency, even for a split lot.
template<class Row>
double closed_trade_return_percent(const Row& row, double point_value,
                                   double fx, double missing = 0.0) noexcept {
    const double entry_value = row.entry_price * row.qty * point_value * fx;
    return return_percent(row.pnl, entry_value + row.entry_commission, missing);
}

// READ-running-1215: a closed row shows the account's result at its
// close. Add its profit to the list, then deduct the entry fees
// still held, including the share left after a partial close.
template<class Row, class Fold>
void set_close_total(Row& row, Fold& prefix, double outstanding, bool in_losses) {
    prefix.add(row.pnl, row.pnl_pct);
    row.cumulative_pnl = close_total(prefix, outstanding, in_losses);
}

// Default only the closed row's text. A fill that also opens a lot
// supplies that lot's original comment separately.
inline std::string_view closed_row_comment(bool by_script, const std::string& comment,
                                           std::string_view exit_id) {
    return by_script && is_na(comment) ? exit_id : std::string_view(comment);
}

// Only the detached report row gets the caller's display text.
inline void set_report_text(Trade& row, const std::string& entry_comment,
                            std::string exit_id, std::string exit_comment) {
    row.entry_comment = entry_comment;
    row.exit_id = std::move(exit_id);
    row.exit_comment = std::move(exit_comment);
}

// ── Report metrics (defined in engine_report.cpp) ──
// Project one resident ledger row at a time on the sink path. Sink OFF keeps
// its existing array construction, including its original padding behavior.
inline TradeC report_trade_row(const Trade& t) {
    TradeC row{};
    row.entry_time = t.entry_time;
    row.exit_time = t.exit_time;
    row.entry_price = t.entry_price;
    row.exit_price = t.exit_price;
    row.pnl = t.pnl;
    row.pnl_pct = t.pnl_pct;
    row.is_long = t.is_long ? 1 : 0;
    row.max_runup = t.max_runup;
    row.max_drawdown = t.max_drawdown;
    row.qty = t.qty;
    row.commission = t.commission;
    row.entry_bar_index = t.entry_bar_index;
    row.exit_bar_index = t.exit_bar_index;
    row.open_at_end = t.open_at_end ? 1 : 0;
    row.entry_commission = t.entry_commission;
    return row;
}

// The four metric blocks of a report, computed from explicit values and no
// engine or host pointer, so one computation serves both readers of a presented
// report: BacktestEngine::fill_metrics_section, right after present_report, and
// NativeExecutionConsumer::fill_selected_report, over a captured presentation
// after the selected seal. The trade blocks (all, longs, shorts) read `trades`
// over `trades_len`; the equity block reads `equity_curve` over `equity_len`
// points -- the length the engine's equity vector had when the curve was copied
// out, not script_bars_processed -- and `net_profit` as the presentation left
// it. The blocks are written in that order, as fill_metrics_section always did.
// compute_equity_stats takes the non-recursive global timezone lock when
// `chart_timezone` is non-UTC: never call this while holding a ScopedTimezone.
void compute_report_metrics(pf_metrics_t& result,
                            const TradeC* trades, int trades_len,
                            const pf_equity_point_t* equity_curve, int64_t equity_len,
                            double net_profit, double initial_capital,
                            const std::string& chart_timezone,
                            double first_bar_open, double last_close,
                            int64_t bars_in_market);
// The same four blocks with the equity block's observation count stated
// separately from the path result: the denominator of
// time_in_market_pct and nothing else. The signature above is this one with
// observation_count = equity_len, so every ordinary report computes exactly what
// it computed. A selected-window capture is its window anchor followed by M
// script-bar observations; its reader passes equity_len = M + 1 and
// observation_count = M, both held by the consumer apart from the presented
// report (NativeExecutionConsumer::fill_selected_report).
void compute_report_metrics(pf_metrics_t& result,
                            const TradeC* trades, int trades_len,
                            const pf_equity_point_t* equity_curve, int64_t equity_len,
                            double net_profit, double initial_capital,
                            const std::string& chart_timezone,
                            double first_bar_open, double last_close,
                            int64_t bars_in_market, int64_t observation_count,
                            const metrics::EquityExtremes* path = nullptr,
                            std::size_t trade_window = 0,
                            const double* closing_equity = nullptr,
                            const metrics::FirstFill* fill = nullptr,
                            bool count_open_rows = true,
                            order_action::Arithmetic how = order_action::Arithmetic::Plain);

// Several weeks or months as one period: its first and its last trading date
// (days since 1970-01-01).
struct DatePeriod {
    int64_t first;
    int64_t last;
};
// Each year counts its weeks from its first Monday. The days before that Monday
// belong to the last period of the year before, which can hold fewer weeks.
inline DatePeriod week_period(int64_t date, int weeks) noexcept {
    const auto first_monday = [](int64_t year) {
        const int64_t january = native_calendar::native_civil_days(year, 1, 1);
        return january + ((4 - january) % 7 + 7) % 7;  // day 4 was a Monday
    };
    const int64_t monday = date - ((date + 3) % 7 + 7) % 7;
    const int64_t year = native_calendar::native_civil_date(monday).year;
    const int64_t width = int64_t{7} * weeks;
    const int64_t first = monday - (monday - first_monday(year)) % width;
    return {first, std::min(first + width, first_monday(year + 1)) - 1};
}
// The same weeks as their caller counts them. Day -3 is Monday, 1969-12-29. One
// week is the same in both counts.
inline DatePeriod week_period(int64_t date, int weeks, WeekCount count) noexcept {
    if (count == WeekCount::each_year && weeks > 1) return week_period(date, weeks);
    const int64_t width = int64_t{7} * weeks;
    const int64_t first = date - ((date + 3) % width + width) % width;
    return {first, first + width - 1};
}
// The first date of a month, counted from January of the year 0.
inline int64_t month_begins(int64_t month) noexcept {
    const int64_t of_year = (month % 12 + 12) % 12;
    return native_calendar::native_civil_days((month - of_year) / 12, static_cast<int>(of_year) + 1, 1);
}
// Each year counts its months from January, so its last period can hold fewer.
inline DatePeriod month_period(int64_t date, int months, WeekCount count = WeekCount::each_year) noexcept {
    const auto civil = native_calendar::native_civil_date(date);
    const int64_t january = civil.year * 12, month = january + civil.month - 1;
    if (count == WeekCount::from_1969) {
        const int64_t first = month - (month % months + months) % months;
        return {month_begins(first), month_begins(first + months) - 1};
    }
    const int64_t first = month - (month - january) % months;
    return {month_begins(first), month_begins(std::min(first + months, january + 12)) - 1};
}
// The period of `count` weeks or months that holds `date`.
inline DatePeriod joined_period(int64_t date, CalendarPeriod unit, int count,
                                WeekCount from = WeekCount::each_year) noexcept {
    return unit == CalendarPeriod::WEEK ? week_period(date, count, from) : month_period(date, count, from);
}
// Whether both ways of counting give the same periods: a single one, and months
// that divide a year.
inline bool counts_agree(CalendarPeriod unit, int count) noexcept {
    return unit < CalendarPeriod::WEEK || count == 1 || (unit == CalendarPeriod::MONTH && 12 % count == 0);
}
inline bool counts_agree(const std::string& timeframe) {
    return counts_agree(calendar_period_for(timeframe), tf_multiplier(timeframe));
}

// Whether time() with this session and timezone argument reads hours that the call
// wrote itself. Such a text counts its own days: neither the symbol's hours nor its
// holidays touch them (session_time.cpp).
bool writes_own_hours(const std::string& session, const std::string& tz);

// A call that names a timezone and no hours reads the symbol's usual hours in that zone, as if it had written them.
// Gives the text that it would have written, and nothing for any other call. A symbol's text can leave its Monday to
// Friday unsaid, but hours in a call count every day, so here these days are named. None for hours with a night apart
// in front of the day either: there such a call stays on the symbol's clock.
std::optional<std::string> hours_beside_zone(const std::string& session, const std::string& tz,
                                             const std::string& symbol_hours);

// Whether the symbol's hours behind the word "regular" hold an instant, as time() tells a
// script: not on a day off, nor behind an early close. Every instant from it on that lies
// before `until` has the same answer. Where that isn't known, `until` is the instant itself.
struct HeldHours {
    bool held;
    int64_t until;
};
HeldHours regular_hours_at(int64_t ms, const std::string& tz, const std::string& session);

// The native instrument vocabulary distinguishes continuous quotes from
// listed sessions. Compare it as ASCII without copying the run's string.
inline bool trades_in_listed_sessions(std::string_view kind) noexcept {
    // Every row of a request asks. A letter and its capital differ in one bit.
    const auto matches = [kind](std::string_view name) {
        return std::equal(kind.begin(), kind.end(), name.begin(), name.end(),
                          [](char c, char lower) { return (c | 0x20) == lower; });
    };
    switch (kind.size()) {
    case 3: return !matches("cfd");
    case 5: return !matches("forex");
    case 6: return !matches("crypto");
    default: return true;
    }
}

// Whether a market of this kind has a day on each date of its hours, with trades or without: forex and cfd. Such a day
// can also end at midnight. PineStrategyHost::hours_stand_alone asks the same of the symbol that a script reads.
inline bool goes_by_hours_alone(std::string_view kind) noexcept {
    return !trades_in_listed_sessions(kind) && kind.size() != std::string_view("crypto").size();
}

}  // namespace internal
}  // namespace pineforge
