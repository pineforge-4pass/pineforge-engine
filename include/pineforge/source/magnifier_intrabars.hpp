#pragma once

#include <pineforge/bar.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/native_bar_views.hpp>
#include <pineforge/session_time.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pineforge { class SessionDates; }

namespace pineforge::source {

/// The intrabar timeframe TradingView's bar magnifier walks on a chart of
/// `chart_tf`, from the table in TradingView's help centre ("What is bar
/// magnifier backtesting mode"), each row covering the chart timeframes from
/// it up to the next one: below 30S 1S, 30S 5S, 1 10S, 5 30S, 10 1, 15 2,
/// 30 5, 60 10, 240 30, 1D 60, 3D 240, 1W and up 1D. Empty for a literal that
/// does not parse. the TradingView intrabar import measured every row the population
/// uses against TradingView's own request.security_lower_tf bars and
/// magnified tapes (tests/fixtures/magnifier_intrabars).
std::string tradingview_intrabar_timeframe(std::string_view chart_tf);

// Admission counts occupied lower slots before the script runs. Quiet
// intervals within a magnified chart bar add no points or missing time.
struct HistoryTickCoverage {
    std::optional<std::int64_t> chart_open_ms, chart_end_ms, available_from_ms,
        available_to_ms, missing_from_ms, missing_to_ms;
    std::string session, timezone, required_input_clock, actual_input_clock, lower_clock;
    std::string path_kind = "unavailable", phase = "unavailable", reason;
    int required_slots = -1, actual_slots = -1, required_points = -1, actual_points = -1;
    std::optional<int> bodies;
    struct Observation { std::uint64_t ordinal; double quote; };
    std::vector<Observation> observations;
};

std::vector<HistoryTickCoverage> history_tick_window(
    const Bar* input, int n, const std::string& input_tf, const std::string& script_tf,
    const std::string& session, const std::string& timezone, bool magnified);
std::string history_tick_coverage_json(const std::vector<HistoryTickCoverage>&);

/// The lower-timeframe path TradingView's bar magnifier walks for every chart
/// bar of a run whose chart bars are aggregated from `bars` (input timeframe
/// `input_tf`, chart timeframe `script_tf`, the symbol's `session` in
/// `timezone`), as bars for IntrabarPath::lower_tf on the input's own grid.
///
/// TradingView's intrabars are the symbol's regular bars at the table's
/// timeframe. Fixed slots count from the session open and restart after a comma:
/// `1700-1700` from 17:00, also where nothing trades before 18:00. `0930-1200A0900U1300-1600`
/// counts from 09:00 but opens its first bar at 09:30. Slots are cut at
/// the session close and owned by the chart bar that holds their LAST minute,
/// so on a 15-minute chart a 2-minute intrabar across a boundary belongs to the later
/// bar. A chart bar's path is its owned intrabars in order, each open a
/// discrete point, then its extremes and close. The chart bar's own open and
/// close add no point. Here that is:
///   - each owned intrabar at its first input, the first one no earlier than
///     the chart bar's own open and first input, each later one at least one
///     millisecond after the one before;
///   - nothing for a chart bar that owns no intrabar: the run walks that
///     bar's own open, high, low and close.
///
/// The input bars come back unchanged when they are the table's intrabars and
/// divide the chart timeframe (a 10-minute chart on 1-minute bars), when they
/// are coarser (a 1- or 5-minute chart needs 10- or 30-second bars), when their
/// times do not rise, or when a timeframe, the session or a bar's calendar
/// interval outside a session break cannot be resolved.
std::vector<Bar> tradingview_magnifier_bars(const Bar* bars, int n,
                                            const std::string& input_tf,
                                            const std::string& script_tf,
                                            const std::string& session,
                                            const std::string& timezone);

/// The same logical path without retaining the input or a whole-run path.
/// Input stays immutable and alive through the consumer's public run exit.
/// Construction decides whole-input fallback and caches count; whole walks
/// have independent cursors, and segment storage survives all const reads.
std::unique_ptr<NativeLowerPathSource> make_magnifier_path_source(
    const Bar* bars, int n, const std::string& input_tf,
    const std::string& script_tf, const std::string& session,
    const std::string& timezone);

// The given chart columns share one ordered set of open times. They
// supply the same boundary prints to the path builder and the script.
using ChartLookup = std::function<std::optional<Bar>(std::int64_t)>;
std::vector<HistoryTickCoverage> history_tick_window(
    const Bar* input, int n, const std::string& input_tf, const std::string& script_tf,
    const std::string& session, const std::string& timezone, bool magnified,
    const ChartLookup& lookup);
// The same rows, handed over one after the other. Only the row being built is
// held; the writer may change it or move it away. `own_hours` are the dates
// with hours of their own, for the rows as for the path, and no bar is missing
// on the `days_off`. On a chart of single days trading there opens the next day.
// With `nights` the rows tell for which day a night counts, as where no list of all trading days does.
// Such a list, or null, names the dates that trade although the hours leave them out, as a Saturday.
void visit_history_tick_window(
    const Bar* input, int n, const std::string& input_tf, const std::string& script_tf,
    const std::string& session, const std::string& timezone, bool magnified,
    const ChartLookup& lookup, const std::vector<Bar>& chart_only,
    const std::function<void(HistoryTickCoverage&)>& write,
    const SessionCorrections& own_hours = {}, const SessionHolidays& days_off = {}, bool nights = false,
    const SessionDates* trading_days = nullptr);
std::unique_ptr<NativeLowerPathSource> make_magnifier_path_source(
    const Bar* bars, int n, const std::string& input_tf,
    const std::string& script_tf, const std::string& session,
    const std::string& timezone, const ChartLookup& lookup,
    const SessionCorrections& own_hours = {});

/// The coverage of one run, a row for each chart bar, in the run's scratch
/// store. Memory holds a fixed window of the rows and the one row that is
/// open, however long the run is. Reading returns a row by value. A copy
/// shares the stored rows.
class HistoryTickRows {
public:
    /// No rows, and no store to add any to.
    HistoryTickRows() = default;
    /// `bytes` is the size of the window.
    HistoryTickRows(std::size_t bytes, const std::string& directory, const ScratchIoPolicy& io);

    std::size_t size() const noexcept { return count_; }
    bool empty() const noexcept { return count_ == 0; }
    HistoryTickCoverage at(std::size_t index) const;
    HistoryTickCoverage operator[](std::size_t index) const { return at(index); }
    HistoryTickCoverage front() const { return at(0); }
    HistoryTickCoverage back() const { return at(count_ - 1); }

    struct const_iterator {
        using iterator_category = std::input_iterator_tag;
        using difference_type = std::ptrdiff_t;
        using value_type = HistoryTickCoverage;
        using reference = HistoryTickCoverage;
        using pointer = void;
        const HistoryTickRows* rows = nullptr;
        std::size_t index = 0;
        HistoryTickCoverage operator*() const { return rows->at(index); }
        const_iterator& operator++() { ++index; return *this; }
        const_iterator operator++(int) { auto old = *this; ++index; return old; }
        bool operator==(const const_iterator& other) const { return index == other.index; }
        bool operator!=(const const_iterator& other) const { return index != other.index; }
    };
    const_iterator begin() const noexcept { return {this, 0}; }
    const_iterator end() const noexcept { return {this, count_}; }

    void push_back(const HistoryTickCoverage& row);
    void pop_back();
    /// Joins neighbouring rows into one where `opening` gives their first inputs the same
    /// chart bar, and names that bar's opening in it. For a script that has not run yet.
    void join(const std::function<std::int64_t(std::int64_t)>& opening);
    /// One row to change in place. Opening another one stores it.
    HistoryTickCoverage& open(std::size_t index);
    /// Gives up the stored rows and keeps their number.
    void release() noexcept { state_.reset(); }
    void clear() noexcept { release(); count_ = 0; }

    /// The most that one bar of the run's input adds: `text` to the text of all
    /// rows and `rows` to the store, for a session and a time zone of this length.
    struct BarBytes { std::size_t text, rows; };
    static BarBytes most_for_a_bar(std::size_t session_chars, std::size_t timezone_chars);

private:
    struct State;
    std::shared_ptr<State> state_;
    std::size_t count_ = 0;
};
static_assert(sizeof(HistoryTickRows) == sizeof(std::vector<HistoryTickCoverage>));

/// The bytes of history_tick_coverage_json in order, in pieces of at most one
/// row. A piece is valid only during its call, so a writer that keeps none of
/// them holds the text of one row, however long the run is.
void visit_history_tick_coverage_json(const HistoryTickRows& rows,
                                      const std::function<void(std::string_view)>& write);
/// The text of a run refused before its first calculation: the first row with
/// a reason, and in `coverage_rows` how many rows the run has.
std::string history_tick_refusal_json(const HistoryTickCoverage& row, std::size_t rows);

}  // namespace pineforge::source
