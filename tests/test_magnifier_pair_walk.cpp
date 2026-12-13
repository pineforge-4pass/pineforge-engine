#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {
constexpr std::int64_t minute = 60000;
constexpr int quarter = 15;
constexpr char legs[] = "1500-0420,0845-1415";
int failures = 0;

#define CHECK(expr) do { if (!(expr)) { ++failures; \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #expr); } } while (false)

bool count(const char* name, std::size_t actual, std::size_t expected) {
    if (actual == expected) return true;
    ++failures;
    std::fprintf(stderr, "NOT COMPARED %s: expected %zu, got %zu\n", name, expected, actual);
    return false;
}

std::vector<Bar> feed(int open, int span, int step = 1) {
    std::vector<Bar> bars;
    for (int t = 0; t < span; t += step) {
        const double o = 400 + 5 * t;
        bars.push_back({o, o + 4, o - 2, o + 1, 3, (open + t) * minute});
    }
    return bars;
}

void clock_row(const char* name, const char* session, const char* chart, const char* source,
               const char* expected, const char* actual, const char* lower,
               int open, int span, int step, bool magnified = true, const char* zone = "UTC") {
    const auto bars = feed(open, span, step);
    const auto rows = history_tick_window(bars.data(), static_cast<int>(bars.size()),
                                          source, chart, session, zone, magnified);
    if (!count(name, rows.size(), 1)) return;
    const auto& row = rows.front();
    if (!row.reason.empty() || row.required_input_clock != expected
        || row.actual_input_clock != actual || row.lower_clock != lower) {
        ++failures;
        std::fprintf(stderr, "FAIL %s: expected clocks %s/%s/%s and admitted; got %s/%s/%s (%s)\n",
                     name, expected, actual, lower, row.required_input_clock.c_str(),
                     row.actual_input_clock.c_str(), row.lower_clock.c_str(), row.reason.c_str());
    }
}

void clocks() {
    // Measured (N1, H1223): minute input on the two-leg chart.
    clock_row("measured (N1) session", legs, "15", "1", "1m", "1m", "2m", 15 * 60, 15, 1);
    clock_row("derived continuous", "24x7", "15", "1", "1m", "1m", "2m", 0, 15, 1);
    // The unsupplied second leg sets the clock even on the aligned first leg.
    clock_row("derived leg offset", legs, "60", "5", "5m", "5m", "10m", 15 * 60, 60, 5);
    // The leg opens on a local whole hour but a half-hour off the UTC hour.
    clock_row("derived epoch offset", "0800-1200", "1D", "30", "30m", "30m", "60m",
              6 * 60 + 30, 4 * 60, 30, true, "UTC+1:30");
    clock_row("derived control", "24x7", "30", "5", "5m", "5m", "5m", 0, 30, 5);
    clock_row("derived control", "24x7", "60", "10", "10m", "10m", "10m", 0, 60, 10);
    clock_row("derived control", "24x7", "1D", "60", "60m", "60m", "60m", 0, 24 * 60, 60);
    clock_row("derived control off", legs, "15", "15", "15m", "15m", "none", 15 * 60, 15, 15, false);
}

struct Reader : PineStrategyHost {
    struct Read { int chart; Bar bar; std::size_t lots; };
    struct Fill { std::string id; double price; std::int64_t chart; };
    std::vector<Read> reads;
    std::vector<Fill> fills;

    explicit Reader(const char* session) {
        PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        config.initial_capital = 1000000;
        config.pyramiding = 256;
        configure_pine_strategy(config);
        set_syminfo_session(session);
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() >= 4) return; // The following bar supplies the last fill.
        reads.push_back({pine_bar_index(), bar, physical_position().lot_count});
        strategy_entry(std::to_string(reads.size()), true, na<double>(), na<double>(), 1);
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.request().label, fill.resolved_price, fill.interval_open_ms()});
    }
};

struct Point { double quote; bool ends_group; };

void pair(std::vector<Point>& points, const Bar& first, const Bar& last) {
    const double high = std::max(first.high, last.high), low = std::min(first.low, last.low);
    const bool high_first = high - first.open < first.open - low;
    points.insert(points.end(), {{first.open, false}, {high_first ? high : low, false},
                                 {high_first ? low : high, false}, {last.close, true}});
}

// Measured (N1): the first four chart bars after either leg opens.
void session_walk(int open) {
    auto bars = feed(open, 5 * quarter);
    // Put distinct, unvisited extremes on the two minutes lent to the next bars.
    bars[14] = {859, 967, 138, 831, 3, bars[14].timestamp};
    bars[44] = {376, 997, 184, 387, 3, bars[44].timestamp};
    Reader reader(legs);
    reader.run(bars.data(), static_cast<int>(bars.size()), "1", "15", true);
    if (!reader.last_error().empty()) {
        ++failures;
        std::fprintf(stderr, "NOT COMPARED measured (N1) walk: expected completed run, got %s\n",
                     reader.last_error().c_str());
        return;
    }
    const auto& rows = reader.history_tick_coverage();
    // expectation corrected: 2 * (29 + 33) -> 2 * (32 + 36), because a flat smaller bar stops at all four points.
    // Derived from rules 1 and 12c; the old value had no TradingView reading.
    if (!count("measured (N1) chart rows", rows.size(), 5)
        || !count("measured (N1) bodies", reader.reads.size(), 2 * (32 + 36))) return;
    const bool compare_fills = count("measured (N1) fills", reader.fills.size(), reader.reads.size());
    std::size_t index = 0;
    for (int chart = 0; chart < 4; ++chart) {
        const int begin = chart * quarter, end = begin + quarter;
        std::vector<Point> points;
        // expectation corrected: 1 -> 4, because a flat smaller bar stops at all four points.
        // Derived from rules 1 and 12c; the old value had no TradingView reading.
        const auto boundary = [&](double price) {
            const Bar flat{price, price, price, price, 0, 0};
            pair(points, flat, flat);
        };
        if (chart % 2) boundary(bars[begin].open);
        for (int i = begin - chart % 2; i + 1 < end; i += 2)
            pair(points, bars[i], bars[i + 1]);
        if (chart % 2 == 0) boundary(bars[end - 1].close);
        const auto& row = rows[chart];
        CHECK(row.reason.empty() && row.required_input_clock == "1m");
        CHECK(row.required_points == static_cast<int>(points.size()) && row.bodies == row.required_points);
        double high = bars[begin].open, low = high;
        for (std::size_t k = 0; k < points.size(); ++k, ++index) {
            const auto& read = reader.reads[index];
            const auto& p = points[k];
            const bool terminal = k + 1 == points.size();
            CHECK(read.chart == chart && read.bar.close == p.quote);
            high = std::max(high, p.quote);
            low = std::min(low, p.quote);
            if (terminal) {
                high = bars[begin].high;
                low = bars[begin].low;
                for (int i = begin + 1; i < end; ++i) {
                    high = std::max(high, bars[i].high);
                    low = std::min(low, bars[i].low);
                }
            }
            // Check the straddler through its second extreme after the opening bar.
            // expectation corrected: 4 -> 7, because a flat smaller bar stops at all four points.
            // Derived from rules 1 and 12c; the old value had no TradingView reading.
            if (terminal || chart % 2 == 0 || k < 7)
                CHECK(read.bar.high == high && read.bar.low == low);
            CHECK(read.lots == index);
            if (!compare_fills) continue;
            const auto& fill = reader.fills[index];
            const double price = terminal ? bars[end].open
                : p.ends_group ? points[k + 1].quote : p.quote;
            if (fill.price != price || fill.id != std::to_string(index + 1)
                || fill.chart != bars[terminal ? end : begin].timestamp) {
                ++failures;
                std::fprintf(stderr, "FAIL measured (N1) fill: chart %d execution %zu, expected %.0f, got %.0f (%s)\n",
                             chart, k + 1, price, fill.price, fill.id.c_str());
            }
        }
    }
}

void unmeasured_edges() {
    // Derived: a run starting at a chart open cannot supply the previous
    // minute of its first straddler. The following aligned bar is complete.
    const auto continuous = feed(quarter, 2 * quarter);
    auto rows = history_tick_window(continuous.data(), static_cast<int>(continuous.size()),
                                    "1", "15", "24x7", "UTC", true);
    if (count("derived continuous phases", rows.size(), 2)) {
        CHECK(rows[0].phase == "starts with straddler");
        CHECK(rows[0].reason == "incomplete lower-timeframe feed");
        CHECK(rows[0].missing_from_ms == (quarter - 1) * minute);
        CHECK(rows[0].missing_to_ms == quarter * minute);
        // expectation corrected: 29 -> 32, because a flat smaller bar stops at all four points.
        // Derived from rules 1 and 12c; the old value had no TradingView reading.
        CHECK(rows[1].reason.empty() && rows[1].actual_points == 32);
    }
    // Derived: the last bar of an odd-length leg owns its clipped last group.
    constexpr char session[] = "0023-0108";
    auto bars = feed(23, 3 * quarter);
    rows = history_tick_window(bars.data(), static_cast<int>(bars.size()), "1", "15", session, "UTC", true);
    if (count("derived odd leg", rows.size(), 3)) {
        CHECK(rows.back().reason.empty() && rows.back().actual_slots == 8 && rows.back().actual_points == 32);
        const auto path = tradingview_magnifier_bars(bars.data(), static_cast<int>(bars.size()),
                                                     "1", "15", session, "UTC");
        if (count("derived clipped path", path.size(), 8 + 9 + 8)) {
            const auto& last = path.back();
            CHECK(last.timestamp == bars.back().timestamp && last.volume == bars.back().volume);
            CHECK(last.open == bars.back().open && last.close == bars.back().close);
        }
    }
    // Derived: the missing minute supplies both a boundary close and a straddler.
    const auto missing = bars[quarter - 1].timestamp;
    bars.erase(bars.begin() + quarter - 1);
    rows = history_tick_window(bars.data(), static_cast<int>(bars.size()), "1", "15", session, "UTC", true);
    if (count("derived missing minute", rows.size(), 3)) {
        for (int i : {0, 1}) {
            CHECK(rows[i].reason == "incomplete lower-timeframe feed");
            CHECK(rows[i].missing_from_ms == missing && rows[i].missing_to_ms == missing + minute);
        }
        CHECK(rows.back().reason.empty());
    }
}

} // namespace

int main() {
    clocks();
    session_walk(15 * 60);
    session_walk(24 * 60 + 8 * 60 + 45);
    unmeasured_edges();
    return failures != 0;
}
