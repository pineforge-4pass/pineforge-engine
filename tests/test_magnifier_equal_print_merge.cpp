#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {
constexpr std::int64_t minute = 60000;
constexpr int quarter = 15;
constexpr int session_open = 6 * 60 + 12;
constexpr char session[] = "0612-0712";
constexpr int chart_count = 4;
constexpr int odd = chart_count - 1;
constexpr int even = odd - 1;
int failures = 0;

#define CHECK(expr) do { if (!(expr)) { ++failures; \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #expr); } } while (false)

bool count(const char* name, std::size_t actual, std::size_t expected) {
    if (actual == expected) return true;
    ++failures;
    std::fprintf(stderr, "NOT COMPARED %s: expected %zu, got %zu\n", name, expected, actual);
    return false;
}

std::vector<Bar> feed() {
    std::vector<Bar> bars;
    for (int t = 0; t < chart_count * quarter; ++t) {
        const double open = 240 + 9 * t;
        bars.push_back({open, open + 4, open - 2, open + 2, 3, (session_open + t) * minute});
    }
    return bars;
}

struct Reader : PineStrategyHost {
    std::vector<Bar> reads[chart_count];
    std::vector<native_order::ExecutionAppliedEvent> fills;

    Reader() {
        PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        config.initial_capital = 1000000;
        configure_pine_strategy(config);
        set_syminfo_session(session);
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar& bar) override {
        const int chart = pine_bar_index();
        if (chart < 0 || chart >= chart_count) {
            CHECK(chart >= 0 && chart < chart_count);
            return;
        }
        reads[chart].push_back(bar);
        if (chart == even && reads[chart].size() == 28)
            strategy_entry("terminal", true, na<double>(), na<double>(), 1);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back(fill);
    }

    bool walk(const std::vector<Bar>& bars) {
        run(bars.data(), static_cast<int>(bars.size()), "1", "15", true);
        if (!last_error().empty()) {
            ++failures;
            std::fprintf(stderr, "NOT COMPARED history walk: expected completed run, got %s\n",
                         last_error().c_str());
            return false;
        }
        return count("chart rows", history_tick_coverage().size(), chart_count);
    }
};

void check_row(const Reader& reader, int chart, int slots, int points, const char* name) {
    const auto& row = reader.history_tick_coverage()[chart];
    CHECK(row.reason.empty() && row.required_slots == slots && row.actual_slots == slots);
    CHECK(row.required_points == points && row.actual_points == points && row.bodies == points);
    count(name, reader.reads[chart].size(), points);
}

void check_quotes(const std::vector<Bar>& reads, const std::vector<double>& want, const char* name) {
    if (!count(name, reads.size(), want.size())) return;
    for (std::size_t i = 0; i < want.size(); ++i) CHECK(reads[i].close == want[i]);
}

std::vector<double> pair_quotes(const std::vector<Bar>& bars, int first, int end) {
    std::vector<double> quotes;
    for (int i = first; i < end; i += 2) {
        const auto& a = bars[i];
        const auto& b = bars[i + 1];
        const double high = std::max(a.high, b.high), low = std::min(a.low, b.low);
        const bool high_first = high - a.open < a.open - low;
        quotes.insert(quotes.end(), {a.open, high_first ? high : low,
                                    high_first ? low : high, b.close});
    }
    return quotes;
}

void check_batch(const std::vector<Bar>& path, std::int64_t begin, int slots, const char* name) {
    const auto before = [](const Bar& bar, std::int64_t t) { return bar.timestamp < t; };
    const auto first = std::lower_bound(path.begin(), path.end(), begin, before);
    const auto last = std::lower_bound(first, path.end(), begin + quarter * minute, before);
    count(name, static_cast<std::size_t>(last - first), slots);
}

void equal_prints() {
    auto bars = feed();
    const int odd_start = odd * quarter, even_start = even * quarter;
    auto& borrowed = bars[odd_start - 1];
    borrowed.open = bars[odd_start].open;
    borrowed.high = borrowed.open + 3;
    borrowed.close = bars[odd_start - 2].close;
    borrowed.low = borrowed.close - 2;

    Reader reader;
    if (!reader.walk(bars)) return;
    const auto path = tradingview_magnifier_bars(bars.data(), static_cast<int>(bars.size()),
                                                 "1", "15", session, "UTC");

    // Odd equal open, measured on TradingView with owned scripts.
    check_row(reader, odd, 8, 32, "odd equal open executions");
    check_batch(path, bars[odd_start].timestamp, 8, "odd equal open batch groups");
    check_quotes(reader.reads[odd], pair_quotes(bars, odd_start - 1, chart_count * quarter),
                 "odd equal open quotes");

    // Even equal close, measured on TradingView with owned scripts.
    check_row(reader, even, 7, 28, "even equal close executions");
    check_batch(path, bars[even_start].timestamp, 7, "even equal close batch groups");
    if (count("order from execution 28", reader.fills.size(), 1)) {
        const auto& fill = reader.fills.front();
        CHECK(fill.request().label == "terminal" && fill.resolved_price == bars[odd_start].open
              && fill.interval_open_ms() == bars[odd_start].timestamp);
    }
}

void unequal_prints() {
    auto bars = feed();
    bars.front().low = bars.front().open;
    Reader reader;
    if (!reader.walk(bars)) return;

    // "the chart bar's open, if its first smaller bar opens at another price (the chart's own prices, not rounded)"
    check_row(reader, odd, 8, 33, "odd unequal open executions");
    // "on the way; a jump, if the last smaller bar closes elsewhere"
    check_row(reader, 0, 7, 29, "session open with unequal close executions");

    // Equal prices within a pair, measured on TradingView with owned scripts.
    auto quotes = pair_quotes(bars, 0, quarter - 1);
    quotes.push_back(bars[quarter - 1].close);
    check_quotes(reader.reads[0], quotes, "equal pair open and low remain separate");
}

} // namespace

int main() {
    equal_prints();
    unequal_prints();
    return failures != 0;
}
