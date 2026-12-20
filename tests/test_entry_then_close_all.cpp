// A market strategy.entry on the other side and a strategy.close_all, called
// by one calculation in either order, leave the new entry's lot as the one
// open trade.
//
// What the platform does when one position "H" of size q0 is held and one
// calculation calls:
//   (A) a market entry "R" on the other side with quantity q, then
//       close_all. The entry is played into the book at once, as if it had
//       filled, and turns the position (docs/order-machine.md, rule 6). The
//       close of all lots uses only the lots open at the call, and the book
//       then shows nothing left on their side, so it trades nothing (rule 7).
//   (B) close_all, then the same "R". The close counts only the earlier
//       lots, so it closes "H", and "R" opens with q alone, not q + q0
//       (rules 6 and 7).
// After the fills, in both orders, the position is q on the other side, "R"
// is the one open trade and "H" is the one closed trade.
//
// Eight runs: the held side (long, short) x the call order (A, B) x the
// settings:
//   S0  process_orders_on_close off, calc_on_order_fills off, pyramiding 2,
//       q = 1. Orders wait for the next open (rule 3a): "H", placed by the
//       calculation of bar 2, fills at bar 3's open, and the orders of bar 6
//       fill at bar 7's open.
//   S1  process_orders_on_close on, calc_on_order_fills on, pyramiding 2,
//       q = 1.5. A second round runs at the close (rule 3a): "H" fills at
//       bar 2's close, and the orders of bar 6 at bar 6's close.
// "H" is a market entry of quantity q0 = 1. Nothing is placed after bar 6.
// One made-up symbol, ten bars that each open and close at 100, and a
// quantity step of 0.5: 1 and 1.5 are whole steps, so no size is cut
// (rule 4).
//
// A bar's line is the state after the fills listed on that bar; a fill is
// listed on the bar at whose open or close it fills. The script reads the
// position, its open trades and its closed trades at the start of every
// calculation. With orders on the close, a bar's fills come after that bar's
// own calculation, so a bar's line is the last reading taken before any fill
// listed on a later bar. A reading dates the fills it has seen by the bars of
// its open lots and of its closed trades' exits.
//
// Checked, in every run: from the fill bar of the bar-6 orders to the last
// bar, the position is q on the other side, with one open and one closed
// trade; from the fill bar of "H" to bar 5, the position is q0 on the held
// side, with one open and no closed trade.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr int kBars = 10;
constexpr std::int64_t kStart = 1704067200000LL;  // 2024-01-01 00:00 UTC
constexpr std::int64_t kMinute = 60000LL;
constexpr double kMid = 100.0;    // every bar opens and closes here
constexpr double kRange = 1.0;    // bars: O 100, H 101, L 99, C 100
constexpr double kQtyStep = 0.5;
constexpr double kHeldQty = 1.0;  // q0
constexpr int kHeldBar = 2;       // the calculation that places "H"
constexpr int kCallBar = 6;       // the calculation that calls "R" and close_all
constexpr int kFirstLine = 5;     // the first bar printed

struct Settings {
    const char* name;
    bool on_close;      // process_orders_on_close
    bool on_fills;      // calc_on_order_fills
    double entry_qty;   // q, the quantity of "R"
    int held_fill_bar;  // the bar "H" fills on
    int fill_bar;       // the bar the orders of bar 6 fill on
};

const Settings kSettings[] = {
    {"S0", false, false, 1.0, 3, 7},
    {"S1", true, true, 1.5, 2, 6},
};

// What the script reads at the start of a calculation.
struct Reading {
    int last_fill_bar = -1;  // the latest bar a fill seen so far is listed on
    double position = kNaN;
    long long open = -1;
    long long closed = -1;
};

int bar_of(std::int64_t time) { return static_cast<int>((time - kStart) / kMinute); }

class EntryThenCloseAllHost final : public source::PineStrategyHost {
public:
    EntryThenCloseAllHost(bool held_long, bool entry_first, const Settings& settings)
        : held_long(held_long), entry_first(entry_first), entry_qty(settings.entry_qty) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = settings.on_close;
        config.calc_on_order_fills = settings.on_fills;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", kQtyStep);
    }

    void on_source_bar(const Bar&) override {
        read_state();
        // The calls are made by a bar's own calculation, never by a
        // recalculation after a fill.
        if (!ordinary_calculation()) return;
        const int i = pine_bar_index();
        if (i == kHeldBar) strategy_entry("H", held_long, kNaN, kNaN, kHeldQty);
        if (i != kCallBar) return;
        if (entry_first) {
            strategy_entry("R", !held_long, kNaN, kNaN, entry_qty);
            strategy_close_all();
        } else {
            strategy_close_all();
            strategy_entry("R", !held_long, kNaN, kNaN, entry_qty);
        }
    }

    // The last reading taken before any fill listed after `bar`. Readings
    // are kept in the order they are taken, and the bar of the latest fill
    // a reading has seen never falls.
    Reading line(int bar) const {
        Reading found;
        for (const Reading& reading : readings)
            if (reading.last_fill_bar <= bar) found = reading;
        return found;
    }

    const bool held_long;
    const bool entry_first;
    const double entry_qty;
    std::vector<Reading> readings;

private:
    bool ordinary_calculation() const {
        const auto point = current_execution_point();
        return point
            && point->decision.coordinate.provenance == NativePriceProvenance::Calculation;
    }

    void read_state() {
        Reading reading;
        for (const auto& lot : pyramid_entries_)
            reading.last_fill_bar = std::max(reading.last_fill_bar, bar_of(lot.time));
        for (std::size_t r = 0; r < closed_trade_count(); ++r)
            reading.last_fill_bar = std::max(
                reading.last_fill_bar, bar_of(get_trade(static_cast<int>(r)).exit_time));
        reading.position = signed_position_size();
        reading.open = static_cast<long long>(pyramid_entries_.size());
        reading.closed = static_cast<long long>(closed_trade_count());
        readings.push_back(reading);
    }
};

std::vector<Bar> flat_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i < kBars; ++i)
        bars.push_back({kMid, kMid + kRange, kMid - kRange, kMid, 1000.0, kStart + i * kMinute});
    return bars;
}
} // namespace

int main() {
    int checks = 0;
    int failures = 0;
    for (const bool held_long : {true, false}) {
        for (const bool entry_first : {true, false}) {
            for (const Settings& settings : kSettings) {
                const char* side = held_long ? "long" : "short";
                const char* order = entry_first ? "A" : "B";
                std::vector<Reading> lines(static_cast<std::size_t>(kBars));
                std::string error;
                try {
                    const std::vector<Bar> bars = flat_bars();
                    EntryThenCloseAllHost host(held_long, entry_first, settings);
                    host.run(bars.data(), static_cast<int>(bars.size()));
                    error = host.last_error();
                    for (int bar = 0; bar < kBars; ++bar)
                        lines[static_cast<std::size_t>(bar)] = host.line(bar);
                } catch (const std::exception& caught) {
                    error = std::string("exception: ") + caught.what();
                }
                if (!error.empty()) {
                    ++failures;
                    std::printf("RUN FAIL %s %s %s %s\n", side, order, settings.name,
                                error.c_str());
                }
                // +1 when "H" is long, -1 when it is short.
                const double held_sign = held_long ? 1.0 : -1.0;
                for (int bar = 0; bar < kBars; ++bar) {
                    const Reading& seen = lines[static_cast<std::size_t>(bar)];
                    if (bar >= kFirstLine)
                        std::printf("%s %s %s bar %d position %.17g open %lld closed %lld\n",
                                    side, order, settings.name, bar, seen.position, seen.open,
                                    seen.closed);
                    Reading want;
                    if (bar >= settings.fill_bar) {
                        want.position = -held_sign * settings.entry_qty;
                        want.open = 1;
                        want.closed = 1;
                    } else if (bar >= settings.held_fill_bar && bar < kCallBar) {
                        want.position = held_sign * kHeldQty;
                        want.open = 1;
                        want.closed = 0;
                    } else {
                        continue;
                    }
                    ++checks;
                    if (seen.position == want.position && seen.open == want.open
                        && seen.closed == want.closed)
                        continue;
                    ++failures;
                    std::printf("CHECK FAIL %s %s %s bar %d position %.17g open %lld closed %lld"
                                " want position %.17g open %lld closed %lld\n",
                                side, order, settings.name, bar, seen.position, seen.open,
                                seen.closed, want.position, want.open, want.closed);
                }
            }
        }
    }
    std::printf("test_entry_then_close_all: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
