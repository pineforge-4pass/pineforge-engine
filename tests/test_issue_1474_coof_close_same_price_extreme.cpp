#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double no_price = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t bar_ms = 900000;

struct BarResult {
    std::string fills;  // E = entry, C = close
    double position = no_price;
    std::size_t closed = 0;
    double last_price = no_price;
    NativePathPhase last_phase = NativePathPhase::None;
};

class Cascade final : public source::PineStrategyHost {
public:
    Cascade(bool is_long, std::size_t n) : results(n), is_long_(is_long) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
    }

    std::vector<BarResult> results;

private:
    bool is_long_;

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        auto& result = results.at(fill.cursor.point.interval_index);
        result.fills += fill.closed_units == 0.0 ? 'E' : fill.opened_units == 0.0 ? 'C' : '?';
        result.last_price = fill.resolved_price;
        result.last_phase = fill.cursor.point.path_phase;
    }

    void on_source_bar(const Bar&) override {
        const auto position = physical_position();
        const bool after_fill = current_partial_bar().has_value();
        auto& result = results.at(bar_index_);
        if (std::isnan(result.position)) {
            result.position = position.signed_units;
            result.closed = closed_trade_count();
        }
        if (!after_fill && bar_index_ == 0) {
            strategy_entry("unit", is_long_, no_price, no_price, 1.0);
        } else if (after_fill && bar_index_ == 1) {
            if (position.signed_units == 0.0)
                strategy_entry("unit", is_long_, no_price, no_price, 1.0);
            else if (closed_trade_count() < 2)
                strategy_close("unit", "", no_price, no_price, false, 1);
        }
    }
};

bool check(const char* name, bool is_long, const Bar& fill_bar) {
    const std::vector<Bar> bars{
        {18, 21, 16, 19, 10, bar_ms},
        fill_bar,
        {31, 34, 29, 30, 10, 3 * bar_ms},
    };
    const double units = is_long ? 1.0 : -1.0;
    const std::vector<BarResult> expected{{"", 0, 0}, {"ECEC", units, 0}, {"E", units, 2}};
    Cascade strategy(is_long, bars.size());
    strategy.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!strategy.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED [%s]: expected a completed run, got: %s\n",
                     name, strategy.last_error().c_str());
        std::fprintf(stderr, "FAIL [%s]\n", name);
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& got = strategy.results[i];
        const auto& want = expected[i];
        if (std::isnan(got.position)) {
            std::fprintf(stderr, "NOT COMPARED [%s] bar %zu: expected a calculation, got none\n",
                         name, i);
            ok = false;
        } else if (got.position != want.position || got.closed != want.closed) {
            std::fprintf(stderr, "[%s] bar %zu: position/closed expected %.0f/%zu, got %.0f/%zu\n",
                         name, i, want.position, want.closed, got.position, got.closed);
            ok = false;
        }
        if (got.fills.size() != want.fills.size()) {
            std::fprintf(stderr, "NOT COMPARED [%s] bar %zu: expected %zu fills ('%s'), got %zu ('%s')\n",
                         name, i, want.fills.size(), want.fills.c_str(),
                         got.fills.size(), got.fills.c_str());
            ok = false;
        } else if (got.fills != want.fills) {
            std::fprintf(stderr, "[%s] bar %zu: expected fills '%s', got '%s'\n",
                         name, i, want.fills.c_str(), got.fills.c_str());
            ok = false;
        } else if (i == 2 && (got.last_phase != NativePathPhase::Open
                              || got.last_price != bars[i].open)) {
            std::fprintf(stderr, "[%s] bar %zu: expected entry at the open (%g, phase %d), got %g, phase %d\n",
                         name, i, bars[i].open, static_cast<int>(NativePathPhase::Open),
                         got.last_price, static_cast<int>(got.last_phase));
            ok = false;
        }
    }
    std::printf("%s [%s]: fills, position and closed trades\n", ok ? "PASS" : "FAIL", name);
    return ok;
}
}  // namespace

int main() {
    // TradingView: at most four fills on a bar, the fifth at the next open, measured 2026-12-06.
    const bool r1 = check("r1 flat long", true, {23, 23, 23, 23, 10, 2 * bar_ms});
    // TradingView: at most four fills on a bar, the fifth at the next open, measured 2026-12-06.
    const bool r2 = check("r2 flat short", false, {23, 23, 23, 23, 10, 2 * bar_ms});
    // TradingView: at most four fills on a bar, the fifth at the next open, measured 2026-12-06.
    const bool r3 = check("r3 open at high", true, {25, 25, 21, 24, 10, 2 * bar_ms});
    // TradingView: at most four fills on a bar, the fifth at the next open, measured 2026-12-06.
    const bool r4 = check("r4 open at low", false, {21, 25, 21, 22, 10, 2 * bar_ms});
    // TradingView: at most four fills on a bar, the fifth at the next open, measured 2026-12-06.
    const bool k1 = check("k1 distinct points long", true, {24, 25, 21, 23, 10, 2 * bar_ms});
    // TradingView: at most four fills on a bar, the fifth at the next open, measured 2026-12-06.
    const bool k2 = check("k2 distinct points short", false, {22, 25, 21, 23, 10, 2 * bar_ms});
    return r1 && r2 && r3 && r4 && k1 && k2 ? 0 : 1;
}
