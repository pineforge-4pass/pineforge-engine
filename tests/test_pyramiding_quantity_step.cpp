// Spending the newer entry's bracket frees a slot even when the FIFO fill
// leaves both physical lots open. The size of a slot is one entry, not units.
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.01;
constexpr double ticks = 50000;
constexpr double distance = ticks * tick;
constexpr std::int64_t hour = 3600000;
constexpr std::int64_t first_hour = 410000 * hour;
constexpr int bar_count = 10;

std::vector<Bar> hourly_bars() {
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low) {
        bars.push_back({open, high, low, open, 10.0,
                        first_hour + static_cast<std::int64_t>(bars.size()) * hour});
    };
    add(2400, 2400, 2400);
    add(2400, 2420, 2380);  // 1: first entry
    add(2700, 2720, 2680);  // 2: second entry
    add(2650, 2670, 2550);  // 3: try adding at full cap
    add(2600, 2620, 2150);  // 4: touch 2200 but not 1900
    add(2450, 2470, 2350);
    add(2450, 2470, 2350);  // 6: try adding again
    add(2350, 2370, 2300);  // 7: third entry
    add(2120, 2140, 1875);  // 8: touch 1900 only
    add(1920, 1940, 1800);  // 9: touch 1850
    return bars;
}

class Host final : public source::PineStrategyHost {
public:
    Host(bool buy, double step, bool unmargined) : buy_(buy) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        if (unmargined) config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        if (step > 0) set_syminfo_metadata("qty_step", step);
    }
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("E", buy_, na, na, 1.50);
        if (i == 1) strategy_entry("E", buy_, na, na, 0.50);
        // The first add is refused at the cap. The second is admitted
        // after the newer bracket spends its slot.
        if (i == 3 || i == 6) strategy_entry("E", buy_, na, na, 1.00);
        strategy_exit("X", "E", na, na, na, na, na, 100, "", na, "", ticks, ticks);
        if (i == 6 || i == 7) {
            auto& lots = i == 6 ? before : after;
            for (const auto& lot : pyramid_entries_)
                lots.emplace_back(lot.entry_bar_index, lot.qty);
        }
    }
    using Lots = std::vector<std::pair<int, double>>;
    Lots before, after;
private:
    bool buy_;
};

bool check_lots(const char* label, const Host::Lots& got, const Host::Lots& want) {
    const bool same_count = got.size() == want.size();
    std::cerr << (same_count ? "  " : "  NOT COMPARED: ")
              << label << " (" << got.size() << " lots):";
    for (const auto& [bar, qty] : got) std::cerr << ' ' << bar << ':' << qty;
    std::cerr << "; expected " << want.size() << " lots:";
    for (const auto& [bar, qty] : want) std::cerr << ' ' << bar << ':' << qty;
    std::cerr << '\n';
    return got == want;
}

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here.
// Sizes 1.50, 0.50 and 1.00 are 6/2/4 steps of 0.25, 150/50/100 of 0.01,
// and 12/4/8 of 0.125; no step leaves them as sent. The first two orders fill
// on 1 and 2. The add on 3 is refused. On 4 the newer lower level is
// 2700 - 500 = 2200, between low 2150 and open 2600. It takes 0.50 FIFO
// from entry 1, leaving 1.00 at 1 and 0.50 at 2. The add on 6 fills on 7.
// On 8, 1850 < 1875 <= 2400 - 500 = 1900 < 2120, closing 1.00 at 1 and
// 0.50 at 2. On 9, 1800 <= 2350 - 500 = 1850 < 1920, closing 1.00 at 7.
// None of the three lower touches gaps through the level, and no high
// reaches the corresponding upper level: 2900, 3200 or 2850.
// The time for each fill is the first timestamp plus its bar index times one hour.
// For shorts the lower level is the target; for longs it is the stop.
bool check(const std::vector<Bar>& bars, bool buy, double step, bool unmargined) {
    const auto replay = [&](Host& host, const std::vector<Bar>& input, const char* label) {
        host.run(input.data(), static_cast<int>(input.size()), "60", "60");
        const auto& error = host.last_error();
        if (!error.empty()) std::cerr << "  NOT COMPARED:";
        std::cerr << ' ' << label << " run error '" << error << "', expected empty\n";
        return error.empty();
    };
    Host host(buy, step, unmargined);
    if (!replay(host, bars, "baseline")) return false;
    const Host::Lots before{{1, 1.00}, {2, 0.50}};
    const Host::Lots after{{1, 1.00}, {2, 0.50}, {7, 1.00}};
    bool ok = check_lots("before adding", host.before, before);
    ok &= check_lots("after adding", host.after, after);
    struct Slice { int fifo, bracket, touch; double qty; };
    const std::array<Slice, 4> want{{{1, 2, 4, 0.50}, {1, 1, 8, 1.00},
                                   {2, 1, 8, 0.50}, {7, 7, 9, 1.00}}};
    const int closed = host.trade_count();
    const int reported = host.report_trade_count();
    const int expected = static_cast<int>(want.size());
    const bool same_counts = closed == expected && reported == expected;
    std::cerr << (same_counts ? "  " : "  NOT COMPARED: ")
              << "closed " << closed << ", reported " << reported
              << "; expected " << expected << " of each\n";
    if (!same_counts) return false;
    for (int i = 0; i < expected; ++i) {
        const auto [entry, origin, touch, qty] = want[i];
        const double level = bars.at(origin).open - distance;
        int hit = origin;
        while (hit < bar_count && bars.at(hit).low > level) ++hit;
        std::cerr << (hit == touch ? "  " : "  NOT COMPARED: ") << "first lower touch at ";
        if (hit == bar_count) std::cerr << "no bar";
        else std::cerr << hit;
        std::cerr << ", expected " << touch << " for level " << level << '\n';
        if (hit != touch) return false;
        const double open = bars[hit].open;
        std::cerr << (open >= level ? "  " : "  NOT COMPARED: ") << "touch open " << open
                  << ", expected at least " << level << '\n';
        if (!(open >= level)) return false;
        const double upper = bars[origin].open + distance;
        for (int b = origin; b <= hit; ++b) {
            const double high = bars[b].high;
            std::cerr << (high < upper ? "  " : "  NOT COMPARED: ")
                      << "high at " << b << ": " << high << ", expected below " << upper << '\n';
            if (!(high < upper)) return false;
        }
        const auto t = host.get_trade(i);
        std::cerr << "  trade " << i << ": " << t.entry_bar_index << '@' << t.entry_price
                  << " -> " << t.exit_bar_index << '@' << t.exit_price << ", times "
                  << t.entry_time << " -> " << t.exit_time << ", size " << t.qty << ", long "
                  << t.is_long << ", IDs '" << t.entry_id << "'/'" << t.exit_id << "'\n"
                  << "  expected: " << entry << '@' << bars[entry].open << " -> "
                  << hit << '@' << level << ", times " << bars[entry].timestamp << " -> "
                  << bars[hit].timestamp << ", size " << qty << ", long " << buy
                  << ", IDs 'E'/'X'\n";
        ok &= t.entry_id == "E" && t.exit_id == "X" && t.is_long == buy && t.qty == qty
            && t.entry_bar_index == entry && t.exit_bar_index == hit
            && t.entry_time == bars[entry].timestamp && t.exit_time == bars[hit].timestamp
            && std::abs(t.entry_price - bars[entry].open) < 1e-7
            && std::abs(t.exit_price - level) < 1e-7;
    }

    // At 2220 the low on 4 misses 2200. Both slots are still used on 6
    // and the add must be refused, leaving just the two original lots on 7.
    auto changed = bars;
    changed[4].low = 2220;
    Host control(buy, step, unmargined);
    if (!replay(control, changed, "control")) return false;
    ok &= check_lots("control after adding", control.after, {{1, 1.50}, {2, 0.50}});
    std::cerr << "  control lots " << control.after.size() << ", baseline lots "
              << host.after.size() << "; expected different counts (2 vs 3)\n";
    ok &= control.after.size() != host.after.size();
    return ok;
}
} // namespace

int main() {
    const auto bars = hourly_bars();
    std::cerr << (bars.size() == bar_count ? "" : "NOT COMPARED: ")
              << "hourly bars " << bars.size() << ", expected " << bar_count << '\n';
    if (bars.size() != bar_count) throw std::runtime_error("wrong hourly bar count");
    bool ok = true;
    const auto row = [&](bool buy, double step, bool unmargined) {
        const char* side = buy ? "long" : "short";
        const char* margin = unmargined ? "zero margin" : "ordinary margin";
        std::cerr << side << " step " << step << ' ' << margin << '\n';
        const bool passed = check(bars, buy, step, unmargined);
        std::cerr << (passed ? "PASS " : "FAIL ") << side << " step " << step << ' '
                  << margin << '\n';
        ok &= passed;
    };
    for (bool buy : {true, false}) {
        row(buy, 0.25, false);
        row(buy, 0.25, true);
    }
    row(true, 0.01, true);
    row(true, 0.125, false);
    row(true, 0.01, false);
    row(true, 0, false);
    return ok ? 0 : 1;
}
