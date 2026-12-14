// Issue #1451: with calc_on_every_history_tick and no bar magnifier, input on
// the chart's own timeframe runs as served. Each input bar is one chart bar
// that opens at its own stamp, even when the stamp is not its calendar
// interval's open or another input bar shares that interval. Nothing is
// merged, dropped or refused. The rows build synthetic bars on the same
// harness as test_history_tick_adapter.cpp.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/detail/udt_graph.hpp>
#include <pineforge/selected_window.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { ++failures; \
    std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr); } } while (false)

PineStrategyConfig history_config() {
    PineStrategyConfig config{};
    config.calc_on_every_history_tick = true;
    config.varip_storage = PineVaripStorage::OutsideStore;
    config.src_series_active = true;
    return config;
}

// Three price rows, used in turn: each bar walks its open, high, low, close.
const Bar kPrices[]{{100, 102, 96, 99, 10, 0},
                    {104, 106, 98, 103, 10, 0},
                    {110, 112, 101, 108, 10, 0}};

std::vector<Bar> bars_at(const std::vector<std::int64_t>& opens) {
    std::vector<Bar> bars;
    for (std::size_t k = 0; k < opens.size(); ++k) {
        bars.push_back(kPrices[k % 3]);
        bars.back().timestamp = opens[k];
    }
    return bars;
}

struct Client : PineStrategyHost {
    explicit Client(PineStrategyConfig config) {
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    struct Read {
        int index;
        double quote, prior;
        bool first, last;
    };
    std::vector<Read> reads;
    void snapshot_script_state() override {}
    void restore_script_state() override {}
    void commit_script_state() override {}
    void on_source_bar(const Bar& bar) override {
        reads.push_back({pine_bar_index(), bar.close, source_series("close")[1],
                         is_first_tick(), is_last_tick()});
    }
    // Input and chart on the same timeframe, no magnifier.
    void walk(const std::vector<Bar>& bars, const char* tf) {
        run(bars.data(), static_cast<int>(bars.size()), tf, tf, false);
    }
};

// Runs `bars` on a chart of `tf` from input of the same timeframe. Each input
// bar must run as one chart bar, in order: four executions at its open,
// high, low and close, the prior close being the previous input bar's, and
// one admitted coverage row that opens at the bar's own stamp and ends
// after it, no later than the next bar. Returns the coverage rows.
std::vector<HistoryTickCoverage> runs_as_served(const char* session, const char* zone,
                                                const char* tf, const std::vector<Bar>& bars) {
    Client client(history_config());
    client.set_syminfo_session(session);
    client.set_syminfo_timezone(zone);
    client.walk(bars, tf);
    if (!client.last_error().empty())
        std::fprintf(stderr, "run refused: %s\n", client.last_error().c_str());
    CHECK(client.last_error().empty());
    const std::size_t n = bars.size();
    const auto coverage = client.history_tick_coverage();
    CHECK(client.reads.size() == 4 * n && coverage.size() == n);
    if (client.reads.size() != 4 * n || coverage.size() != n) return {};
    for (std::size_t i = 0; i < 4 * n; ++i) {
        const auto& r = client.reads[i];
        const auto& b = bars[i / 4];
        const double points[]{b.open, b.high, b.low, b.close};
        CHECK(r.index == static_cast<int>(i / 4) && r.quote == points[i % 4]);
        // Version 5 rules 23 and 24: barstate.isnew and isconfirmed are true on every history run.
        CHECK(r.first && r.last);
        CHECK(i < 4 ? std::isnan(r.prior) : r.prior == bars[i / 4 - 1].close);
    }
    for (std::size_t k = 0; k < n; ++k) {
        const auto& row = coverage[k];
        CHECK(row.reason.empty() && row.path_kind == "chart OHLC only" && row.bodies == 4);
        CHECK(row.chart_open_ms == bars[k].timestamp && row.chart_end_ms);
        if (!row.chart_end_ms) continue;
        CHECK(*row.chart_end_ms > bars[k].timestamp);
        if (k + 1 < n) CHECK(*row.chart_end_ms <= bars[k + 1].timestamp);
    }
    return coverage;
}

constexpr std::int64_t kHourMs = 3600000, kDayMs = 24 * kHourMs;
// 6 Jan 2025 00:00 UTC, a Monday.
constexpr std::int64_t kMonday = 1736121600000LL;

// A daily chart on daily bars, session 09:00 to 17:00 UTC, Monday to Friday:
// a bar at Wednesday's open, a bar stamped mid-session on Thursday, a bar at
// Friday's open followed by a bar on Saturday (not a session day) at the open
// time, and a bar at Monday's open. Before #1451 the run was refused with
// "misaligned chart input".
// Measured on TradingView (trade lists exported 2026-12-07 14:07 UTC): two
// history-tick scripts on a daily market whose bars include weekend sessions
// and a session-day bar stamped in the afternoon; with each bar run as
// served, the engine matched every TradingView trade. The bars here are
// synthetic, and the row ends asserted below are engine records with no
// TradingView side.
void daily_as_served() {
    const auto bars = bars_at({kMonday + 2 * kDayMs + 9 * kHourMs,
                               kMonday + 3 * kDayMs + 13 * kHourMs,
                               kMonday + 4 * kDayMs + 9 * kHourMs,
                               kMonday + 5 * kDayMs + 9 * kHourMs,
                               kMonday + 7 * kDayMs + 9 * kHourMs});
    const auto coverage = runs_as_served("0900-1700:23456", "UTC", "1D", bars);
    if (coverage.size() != bars.size()) return;
    // The mid-session bar and Friday's bar end at their day's last traded
    // close; the Saturday bar runs as its own chart bar after Friday's.
    // Kept at the earlier value: no TradingView reading yet.
    CHECK(coverage[1].chart_end_ms == kMonday + 3 * kDayMs + 17 * kHourMs);
    CHECK(coverage[2].chart_end_ms == kMonday + 4 * kDayMs + 17 * kHourMs);
}

// No TradingView side: synthetic; follows the daily rule (TradingView's bars
// stand as served). A 60-minute chart on 60-minute bars, 24x7 UTC, with the
// middle bar stamped 15 minutes after its interval's open.
void intraday_as_served() {
    const auto bars = bars_at({0, kHourMs + kHourMs / 4, 2 * kHourMs});
    const auto coverage = runs_as_served("24x7", "UTC", "60", bars);
    if (coverage.size() != bars.size()) return;
    // The late bar runs from its own stamp to its interval's end.
    // Kept at the earlier value: no TradingView reading yet.
    CHECK(coverage[0].chart_end_ms == kHourMs);
    CHECK(coverage[1].chart_end_ms == 2 * kHourMs);
}

// Two input bars inside one calendar day of a daily chart, 24x7 UTC, run as
// two chart bars as served: no merge, no refusal. Engine-pinned (not
// TV-measured): no TradingView reading has two bars in one calendar day;
// synthetic, it follows the daily rule above.
void same_day_as_served() {
    const auto bars = bars_at({kMonday, kMonday + 12 * kHourMs, kMonday + kDayMs});
    const auto coverage = runs_as_served("24x7", "UTC", "1D", bars);
    if (coverage.size() != bars.size()) return;
    // The first bar ends where the second one starts; the second at the day's end.
    // Kept at the earlier value: no TradingView reading yet.
    CHECK(coverage[0].chart_end_ms == bars[1].timestamp);
    CHECK(coverage[1].chart_end_ms == kMonday + kDayMs);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string row = argv[1];
    if (row == "daily_as_served") daily_as_served();
    else if (row == "intraday_as_served") intraday_as_served();
    else if (row == "same_day_as_served") same_day_as_served();
    else return 2;
    return failures != 0;
}
