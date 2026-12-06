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

enum class Shape { CloseAll, Alternate, Entries };

struct BarResult {
    std::string fills;  // E = entry, C = close; one letter per applied order
    double position = no_price;
    std::size_t closed = 0;
};

// An expected row of kObserved marks a bar whose fills, position and closed
// trades are printed and not compared. No TradingView side: not yet measured
// on an owned script (#1393).
const BarResult kObserved{"observed only", no_price, 0};

class Cascade final : public source::PineStrategyHost {
public:
    Cascade(Shape shape, std::size_t n) : results(n), shape_(shape) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.pyramiding = shape == Shape::Alternate ? 0 : 6;
        configure_pine_strategy(config);
    }
    std::vector<BarResult> results;

private:
    Shape shape_;

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        auto& fills = results.at(fill.cursor.point.interval_index).fills;
        fills += fill.closed_units == 0.0 ? 'E' : fill.opened_units == 0.0 ? 'C' : '?';
    }

    void on_source_bar(const Bar&) override {
        const auto position = physical_position();
        const bool after_fill = current_partial_bar().has_value();
        if (!after_fill) {
            auto& result = results.at(bar_index_);
            result.position = position.signed_units;
            result.closed = closed_trade_count();
        }
        if (shape_ == Shape::Alternate) {
            if (bar_index_ == 0)
                strategy_entry("unit", false, no_price, no_price, 1.0);
            else if (bar_index_ == 2 || bar_index_ == 3) {
                if (position.signed_units != 0.0)
                    strategy_close("unit", "", no_price, no_price, false, 1);
                else if (bar_index_ == 3 && closed_trade_count() < 3)
                    strategy_entry("unit", false, no_price, no_price, 1.0);
            }
            return;
        }
        if (shape_ == Shape::CloseAll && bar_index_ == 3) {
            strategy_close_all();
            return;
        }
        const bool restart = shape_ == Shape::CloseAll && bar_index_ == 4;
        if ((bar_index_ == 0 || (after_fill && (bar_index_ <= 2 || restart)))
            && position.lot_count < (restart ? 4U : 6U))
            strategy_entry(std::to_string(position.lot_count), true, no_price, no_price, 1.0);
    }
};

bool check(const char* name, Shape shape, const std::vector<BarResult>& expected) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < expected.size(); ++i)
        bars.push_back({100, 100, 100, 100, 10, static_cast<std::int64_t>(i + 1) * 900000});
    Cascade strategy(shape, bars.size());
    strategy.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!strategy.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED [%s]: expected a completed run, got: %s\n",
                     name, strategy.last_error().c_str());
        return false;
    }
    bool ok = true;
    std::size_t compared = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& got = strategy.results[i];
        const auto& want = expected[i];
        if (want.fills == kObserved.fills) {
            std::printf("OBSERVED [%s] bar %zu: fills/position/closed '%s'/%.0f/%zu (not compared;"
                        " No TradingView side: not yet measured on an owned script, #1393)\n",
                        name, i, got.fills.c_str(), got.position, got.closed);
            continue;
        }
        ++compared;
        if (std::isnan(got.position)) {
            std::fprintf(stderr, "NOT COMPARED [%s] bar %zu: expected a closing calculation, got none\n",
                         name, i);
            ok = false;
        } else if (got.fills != want.fills || got.position != want.position || got.closed != want.closed) {
            std::fprintf(stderr, "FAIL [%s] bar %zu: fills/position/closed expected '%s'/%.0f/%zu,"
                         " got '%s'/%.0f/%zu\n", name, i, want.fills.c_str(), want.position,
                         want.closed, got.fills.c_str(), got.position, got.closed);
            ok = false;
        }
    }
    if (ok) std::printf("PASS [%s]: fills, position and closed trades on %zu of %zu bars\n", name, compared,
                        bars.size());
    return ok;
}
}  // namespace

int main() {
    // One signal starts six unit entries; bar 3 requests one close of them all
    // and bar 4 starts four more. Bars 1 to 5 (how many entries each bar fills,
    // the close at bar 4's open and the entries around it) are printed, not
    // compared. No TradingView side: not yet measured on an owned script
    // (#1393).
    const bool close_all = check("entries after a whole close", Shape::CloseAll,
        {{"", 0, 0}, kObserved, kObserved, kObserved, kObserved, kObserved});

    // Bar 1 opens one short; bar 2 asks to close it. Bars 3 and 4 (the
    // closes and entries that follow, and the close that waits for bar 4) are
    // printed, not compared. No TradingView side: not yet measured on an owned
    // script (#1393). Stopping re-entry after three closed trades also lets a
    // broken same-bar loop finish.
    const bool alternate = check("alternating close and entry", Shape::Alternate,
        {{"", 0, 0}, {"E", -1, 0}, {"", -1, 0}, kObserved, kObserved});

    // One signal starts six unit entries. Bars 1 and 2 (how many of them fill
    // on the first fill bar and how many on the next) are printed, not
    // compared. No TradingView side: not yet measured on an owned script
    // (#1393).
    const bool entries = check("entries only", Shape::Entries,
        {{"", 0, 0}, kObserved, kObserved});
    return close_all && alternate && entries ? 0 : 1;
}
