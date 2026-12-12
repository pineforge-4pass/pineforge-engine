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
        if (!current_partial_bar()) {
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
        // The owned script recorded on 2026-12-06 also sends on the
        // closing calculation after a fill on the last stretch.
        const bool after_fill = !results.at(bar_index_).fills.empty();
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
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& got = strategy.results[i];
        const auto& want = expected[i];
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
    if (ok) std::printf("PASS [%s]: fills, position and closed trades on %zu bars\n", name, bars.size());
    return ok;
}
}  // namespace

int main() {
    // TradingView reading (#1393, #1248): measured on TradingView with an owned
    // script (2026-12-06) that sends each market order after the previous one
    // fills, with calc_on_order_fills. On every cycle one historical bar fills
    // at most four of them, closes and entries alike, and the fifth fills at
    // the next bar's open: C E E E then E E E, C E C E then C E C, and seven
    // entries from flat as four then three. Each row below follows from that
    // rule for its own number of orders.

    // Four unit entries then two make six longs. Bar 3 requests one close.
    // At bar 4's open it closes all six trades in one fill, leaving three
    // fills for entries. The fourth entry is already working for bar 5.
    // TradingView (owned script, 2026-12-06): C E E E then E.
    const bool close_all = check("entries after a whole close", Shape::CloseAll,
        {{"", 0, 0}, {"EEEE", 4, 0}, {"EE", 6, 0}, {"", 6, 0}, {"CEEE", 3, 6}, {"E", 4, 6}});

    // Bar 1 opens one short; bar 2 asks to close it. Close, entry, close,
    // entry on bar 3 book two trades and leave one short. Its waiting close
    // books trade three on bar 4, which issues no orders. Stopping re-entry
    // after three closed trades also lets a broken same-bar loop finish.
    // TradingView (owned script, 2026-12-06): C E C E then C.
    const bool alternate = check("alternating close and entry", Shape::Alternate,
        {{"", 0, 0}, {"E", -1, 0}, {"", -1, 0}, {"CECE", -1, 2}, {"C", 0, 3}});

    // One signal starts six unit entries. Four fit on the first fill bar,
    // two on the next, leaving six longs and no closed trades.
    // TradingView (owned script, 2026-12-06): four entries then the rest.
    const bool entries = check("entries only", Shape::Entries,
        {{"", 0, 0}, {"EEEE", 4, 0}, {"EE", 6, 0}});
    return close_all && alternate && entries ? 0 : 1;
}
