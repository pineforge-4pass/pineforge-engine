#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace pineforge;

namespace {
struct Reader final : source::PineStrategyHost {
    std::vector<double> quotes;

    Reader() {
        source::PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar& bar) override { quotes.push_back(bar.close); }
};
} // namespace

int main() {
    std::array<Bar, 15> minutes{};
    for (int i = 0; i < 15; ++i) {
        const double open = 100 + 10 * i;
        minutes[i] = {open, open + 4, open - 1, open + 2, 1, i * std::int64_t{60000}};
    }
    minutes[0].low = minutes[0].open;

    // The first open and low are separate visits. The seventh pair ends
    // at 232 before the chart jumps to the fifteenth minute's close.
    constexpr std::array<double, 29> expected{
        100, 100, 114, 112, 120, 119, 134, 132, 140, 139, 154, 152,
        160, 159, 174, 172, 180, 179, 194, 192, 200, 199, 214, 212,
        220, 219, 234, 232, 242};
    Reader reader;
    reader.run(minutes.data(), static_cast<int>(minutes.size()), "1", "15", true);
    const auto& rows = reader.history_tick_coverage();
    if (reader.last_run_status() != 0 || !reader.last_error().empty() || rows.size() != 1) {
        std::cerr << "NOT COMPARED: expected success and one chart bar, got status "
                  << reader.last_run_status() << ", " << reader.last_error() << ", "
                  << rows.size() << " bars\n";
        return 1;
    }
    const auto& row = rows.front();
    std::vector<NativeDriverPoint> path;
    for (const auto& event : reader.native_events(0))
        if (event.driver) path.push_back(*event.driver);
    if (!row.reason.empty() || row.required_slots != 7 || row.actual_slots != 7
        || row.required_points != 29 || row.actual_points != 29 || path.size() != expected.size()) {
        std::cerr << "NOT COMPARED: expected 7/7 pairs, 29/29 points and 29 driver visits; got "
                  << row.required_slots << '/' << row.actual_slots << ", " << row.required_points
                  << '/' << row.actual_points << ", " << path.size() << ' ' << row.reason << '\n';
        return 1;
    }
    if (path[0].coordinate.path_phase != NativePathPhase::Open
        || path[1].coordinate.path_phase != NativePathPhase::Low
        || path[0].coordinate.ordinal >= path[1].coordinate.ordinal) {
        std::cerr << "FAIL: expected the open then the low at distinct driver ordinals\n";
        return 1;
    }
    if (row.bodies != 29 || row.observations.size() != expected.size()
        || reader.quotes.size() != expected.size()) {
        std::cerr << "NOT COMPARED: expected 29 bodies, observations and reads; got "
                  << row.bodies.value_or(-1) << ", "
                  << row.observations.size() << ", " << reader.quotes.size() << ' ' << row.reason << '\n';
        return 1;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& point = row.observations[i];
        if (path[i].raw_price != expected[i] || point.ordinal != i + 1
            || point.quote != expected[i] || reader.quotes[i] != expected[i]) {
            std::cerr << "FAIL: expected point " << i + 1 << " at " << expected[i]
                      << ", driver " << path[i].raw_price << ", got " << point.ordinal << " at " << point.quote
                      << ", script read " << reader.quotes[i] << '\n';
            return 1;
        }
    }
}
