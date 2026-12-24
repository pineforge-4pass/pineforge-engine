// `volume` in the calculations of a bar with calc_on_every_history_tick. Recorded on
// TradingView: each of the four prices of a smaller bar adds a quarter of its volume, and the
// last calculation of the chart bar reads the chart bar's own. Without smaller bars each of
// the chart bar's four prices adds a quarter.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
int failures = 0;

struct Script final : source::PineStrategyHost {
    std::vector<double> volumes, obvs;  // in each calculation
    ta::OBV obv, before;                // as the chart bar before has left it

    Script() {
        source::PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }
    void snapshot_script_state() override { before = obv; }
    void restore_script_state() override { obv = before; }
    void on_source_bar(const Bar& bar) override {
        volumes.push_back(bar.volume);
        obvs.push_back(obv.compute(bar.close, bar.volume));
    }
    bool calculated(const std::vector<Bar>& bars, std::size_t count, bool smaller = true) {
        run(bars.data(), static_cast<int>(bars.size()), smaller ? "1" : "15", "15", smaller);
        if (last_run_status() == 0 && last_error().empty() && volumes.size() == count) return true;
        ++failures;
        std::cerr << "NOT COMPARED: expected " << count << " calculations, got " << volumes.size()
                  << ", status " << last_run_status() << ' ' << last_error() << '\n';
        return false;
    }
};

// Names the first calculation that reads something else.
void compare(const std::string& name, const std::vector<double>& expected, const double* got) {
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (got[i] == expected[i]) continue;
        ++failures;
        std::cerr << std::setprecision(17) << "FAIL " << name << ", calculation " << i + 1 << " of "
                  << expected.size() << ": expected " << expected[i] << ", got " << got[i] << '\n';
        return;
    }
}

// The volume so far at each of the four prices of these smaller bars.
std::vector<double> quarters(const std::vector<double>& smaller) {
    std::vector<double> volumes;
    double so_far = 0;
    for (const double volume : smaller)
        for (int price = 0; price < 4; ++price) volumes.push_back(so_far += volume / 4);
    return volumes;
}

// A chart bar of 15 minutes and the volumes of its smaller bars, two minutes each.
struct ChartBar {
    const char* name;
    std::vector<double> smaller;
    bool opens_alone, closes_alone;  // at a price that no smaller bar has there
    double volume;                   // its own
};
// The first smaller bar of the second one counts whole, with the minute before the chart bar.
// So shortly before its end that chart bar has read 94, more than its own 57.
const std::vector<ChartBar> chart{
    {"a chart bar with seven smaller bars", {5, 6, 7, 9, 10, 11, 13}, false, true, 100},
    {"a chart bar whose first smaller bar began before it", {40, 5, 6, 7, 9, 10, 11, 8}, true, false, 57},
    {"a chart bar with a missing smaller bar", {6, 7, 9, 10, 11, 13}, false, true, 58},
};
constexpr std::size_t calculations = (4 * 7 + 1) + (1 + 4 * 8) + (4 * 6 + 1);

std::vector<Bar> minutes() {
    std::vector<Bar> bars;
    // Opens at p, falls to p - 1, rises to p + 2 and closes at p + 1. The second minute trades one.
    const auto add = [&](int start, double volume) {
        const double p = 100 + 2 * start;
        bars.push_back({p, p + 2, p - 1, p + 1, volume - 1, start * minute});
        bars.push_back({p + 1, p + 1, p + 1, p + 1, 1, (start + 1) * minute});
    };
    int start = 0;
    for (const auto& bar : chart)
        for (const double volume : bar.smaller) {
            if (start == 36) start += 2;  // two minutes without a trade
            add(start, volume);
            start += 2;
        }
    add(start, 3);
    bars.pop_back();  // the third chart bar ends between these two
    return bars;
}

void volume_so_far() {
    Script script;
    if (!script.calculated(minutes(), calculations)) return;
    std::size_t at = 0;
    for (const auto& bar : chart) {
        auto expected = quarters(bar.smaller);
        if (bar.opens_alone) expected.insert(expected.begin(), 0);
        if (bar.closes_alone) expected.push_back(0);
        expected.back() = bar.volume;
        compare(bar.name, expected, &script.volumes[at]);
        if (&bar == &chart.back()) {
            // It lies above the close of the second one, which has closed above the first. So
            // ta.obv is the second one's volume and what this one has so far.
            for (double& volume : expected) volume += chart[1].volume;
            compare("ta.obv", expected, &script.obvs[at]);
        }
        at += expected.size();
    }
}

// The quarters are added one after the other. Decimals show it in their last digits.
void decimals() {
    const std::vector<double> smaller{1.1, 2.3, 0.7, 3.9, 0.1, 1.3, 2.7};
    std::vector<Bar> bars;
    std::int64_t opened = 0;
    for (const double volume : smaller) {
        bars.push_back({100, 102, 99, 101, volume, opened});
        opened += 2 * minute;  // nothing trades in the second minute
    }
    bars.push_back({100, 102, 99, 101, 1, 15 * minute});  // ends the chart bar and begins the next
    auto expected = quarters(smaller);
    Script script;
    if (!script.calculated(bars, expected.size())) return;
    expected.pop_back();  // the last calculation reads the chart bar's own
    compare("decimals", expected, script.volumes.data());
}

void without_smaller_bars() {
    Script script;
    if (!script.calculated({{100, 104, 99, 103, 40, 0}, {105, 106, 101, 102, 10, 15 * minute}}, 8, false)) return;
    compare("without smaller bars", {10, 20, 30, 40, 2.5, 5, 7.5, 10}, script.volumes.data());
}

void market_without_volume() {
    auto bars = minutes();
    for (auto& bar : bars) bar.volume = std::numeric_limits<double>::quiet_NaN();
    Script script;
    if (!script.calculated(bars, calculations)) return;
    for (std::size_t i = 0; i < script.volumes.size(); ++i) {
        if (std::isnan(script.volumes[i])) continue;
        ++failures;
        std::cerr << "FAIL a market without volume, calculation " << i + 1 << ": expected na, got "
                  << script.volumes[i] << '\n';
        return;
    }
}
} // namespace

int main() {
    volume_so_far();
    decimals();
    without_smaller_bars();
    market_without_volume();
    return failures ? 1 : 0;
}
