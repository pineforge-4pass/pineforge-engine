// With calculations on fills, the calculation after a stop entry's fill sends a close.
// Measured on TradingView (2026-12-13), long and short, orders on close on and off: the close
// fills where the piece of the bar ended in which the entry filled. A bar is its open, then the
// way to the first extreme, to the second extreme and to the close. For an entry that fills at
// the open that point is the open itself.
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <iostream>
#include <limits>

namespace {
using pineforge::Bar;
using pineforge::Trade;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double stop_level = 96;

// Long prices; a short mirrors them around 100.
struct Place {
    const char* name;
    double open, high, low, close;  // the bar that reaches the stop at 96
    double entry, exit;
};
constexpr Place places[] = {
    {"at the open", 97, 105, 93, 99, 97, 97},                         // low first
    {"on the way to the first extreme", 94, 98, 84, 90, 96, 98},      // high first
    {"on the way to the second extreme", 94, 106, 91, 99, 96, 106},   // low first
};

enum class Close { Id, IdNow, AllNow };
constexpr std::array<const char*, 3> close_names = {
    "close", "close immediately", "close_all immediately"};

class Host : public pineforge::source::PineStrategyHost {
public:
    Host(const Place& place, Close close, int side, bool on_close)
        : place_(place), close_(close), side_(side) {
        pineforge::source::PineStrategyConfig c;
        c.initial_capital = 20'000;
        c.calc_on_order_fills = true;
        c.process_orders_on_close = on_close;
        configure_pine_strategy(c);
        set_syminfo_session("24x7");
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1);
        on_close_ = on_close;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && live_position_size() == 0) {
            strategy_entry("A", side_ > 0, missing, at(stop_level), 1);
            return;
        }
        if (live_position_size() == 0) return;
        if (close_ == Close::AllNow) strategy_close("", "", missing, missing, true);
        else strategy_close("A", "", missing, missing, close_ == Close::IdNow, 7'001);
    }

    bool check() {
        std::array<Bar, 4> bars = {bar(0, 94, 94, 94, 94),
                                   bar(1, place_.open, place_.high, place_.low, place_.close),
                                   bar(2, 70, 70, 70, 70), bar(3, 60, 60, 60, 60)};
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        const bool ready = last_error().empty() && last_run_status() == 0;
        bool ok = ready && trade_count() == 1 && live_position_size() == 0;
        if (ok) {
            const Trade& t = get_trade(0);
            ok = t.entry_bar_index == 1 && t.exit_bar_index == 1
                && t.entry_price == at(place_.entry) && t.exit_price == at(place_.exit);
        }
        if (!ok) {
            std::cerr << "FAIL entry " << place_.name << ", " << close_names[static_cast<int>(close_)]
                      << (side_ > 0 ? ", long" : ", short") << ", orders on close "
                      << (on_close_ ? "on" : "off") << ": expected one trade, entry bar 1 at "
                      << at(place_.entry) << ", exit bar 1 at " << at(place_.exit) << "; got";
            if (!ready)
                std::cerr << " NOT COMPARED: status " << last_run_status() << "/0, error '"
                          << last_error() << "'/'';";
            for (int i = 0; i < trade_count(); ++i) {
                const Trade& t = get_trade(i);
                std::cerr << " [entry bar " << t.entry_bar_index << " at " << t.entry_price
                          << ", exit bar " << t.exit_bar_index << " at " << t.exit_price << ']';
            }
            std::cerr << " position " << live_position_size() << '\n';
        }
        return ok;
    }

private:
    double at(double price) const { return side_ > 0 ? price : 200 - price; }
    Bar bar(int index, double open, double high, double low, double close) const {
        return {at(open), at(side_ > 0 ? high : low), at(side_ > 0 ? low : high), at(close), 1000,
                1'704'067'200'000LL + 60'000LL * index};
    }

    const Place& place_;
    Close close_;
    int side_;
    bool on_close_ = false;
};
} // namespace

int main() {
    int passed = 0, failed = 0;
    for (const auto& place : places)
        for (Close close : {Close::Id, Close::IdNow, Close::AllNow})
            for (int side : {1, -1})
                for (bool on_close : {true, false})
                    ++(Host(place, close, side, on_close).check() ? passed : failed);
    std::cout << passed << " passed, " << failed << " failed, 0 skipped\n";
    return failed == 0 ? 0 : 1;
}
