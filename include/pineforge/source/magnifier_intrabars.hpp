#pragma once

#include <pineforge/bar.hpp>
#include <pineforge/native_bar_views.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
/// timeframe. Fixed slots count from the session open and restart after a comma.
/// `1800-1700` counts from 17:00 but trades from 18:00; `0930-1200A0900U1300-1600`
/// counts from 09:00 but opens its first bar at 09:30. Slots are cut at
/// the session close and owned by the chart bar that holds their LAST minute,
/// so on a 15-minute chart a 2-minute intrabar across a boundary belongs to the later
/// bar. A chart bar's path is its own open, its owned intrabars (each open a
/// discrete point, then its extremes and close), then its own close. Here
/// that is:
///   - a one-price chart open at its first input, if the first owned
///     intrabar straddles that input and opens at a different price;
///   - owned intrabars at their first inputs, with the straddler stamped at
///     the chart's first input or one millisecond after a separate open;
///   - a one-price chart close at its last input, if that input belongs to
///     a later slot and its close differs from the last owned slot's close.
///
/// The input bars come back unchanged when the table's intrabar is the input
/// timeframe itself (a 10-minute chart on 1-minute bars), cannot be built
/// from it (a 1- or 5-minute chart needs 10- or 30-second bars), or when a
/// bar's calendar interval cannot be resolved.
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
std::vector<HistoryTickCoverage> history_tick_window(
    const Bar* input, int n, const std::string& input_tf, const std::string& script_tf,
    const std::string& session, const std::string& timezone, bool magnified,
    const ChartLookup& lookup, const std::vector<Bar>& chart_only);
std::unique_ptr<NativeLowerPathSource> make_magnifier_path_source(
    const Bar* bars, int n, const std::string& input_tf,
    const std::string& script_tf, const std::string& session,
    const std::string& timezone, const ChartLookup& lookup);

}  // namespace pineforge::source
