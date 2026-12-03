#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <vector>

using namespace pineforge;

namespace {
// Read the actual driver in both versions. Older adapters can select only
// their ordinary lower path; both builds face exactly the same assertions.
template<class Config>
auto request_history(Config& c, int) -> decltype(c.calc_on_every_history_tick = true, void()) {
    c.calc_on_every_history_tick = true;
    using Storage = decltype(c.varip_storage);
    c.varip_storage = Storage::OutsideStore;
}
template<class Config> void request_history(Config&, long) {}

struct Reader final : source::PineStrategyHost {
    int bodies = 0;
    void on_source_bar(const Bar&) override { ++bodies; }
};
const char* phase(NativePathPhase p) {
    switch (p) {
    case NativePathPhase::Open: return "Open";
    case NativePathPhase::Low: return "Low";
    case NativePathPhase::High: return "High";
    case NativePathPhase::Close: return "Close";
    default: return "unknown";
    }
}
}

int main() {
    source::PineStrategyConfig config{};
    request_history(config, 0);
    Reader reader;
    reader.configure_pine_strategy(config);
    reader.fixture_retain_all_events();
    std::vector<Bar> feed;
    for (int t = 0; t < 60000; t += 10000) feed.push_back({10, 10, 10, 10, 1, t});
    reader.run(feed.data(), 6, "10S", "1", true);
    if (!reader.last_error().empty()) {
        std::cerr << "NOT COMPARED flat lower: required=completed run; actual=" << reader.last_error() << '\n';
        return 1;
    }
    const NativePathPhase wanted[]{NativePathPhase::Open, NativePathPhase::Low,
                                   NativePathPhase::High, NativePathPhase::Close};
    std::vector<NativeDriverPoint> path;
    for (const auto& event : reader.native_events(0))
        if (event.driver) path.push_back(*event.driver);
    if (path.size() != 24) {
        std::cerr << "NOT COMPARED flat lower: required_points=24; actual_points=" << path.size() << '\n';
        return 1;
    }
    bool ok = reader.bodies == 24;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const auto& p = path[i];
        if (p.coordinate.path_phase != wanted[i % 4] || !p.matching
            || p.excursion != (i % 4 != 0) || p.raw_price != 10
            || (i != 0 && p.coordinate.ordinal <= path[i - 1].coordinate.ordinal)) ok = false;
    }
    if (!ok) {
        std::cerr << "FAIL flat lower: required (phase,matching,excursion) "
                     "(Open,1,0) (Low,1,1) (High,1,1) (Close,1,1) per slot; actual:";
        for (const auto& p : path)
            std::cerr << " (" << phase(p.coordinate.path_phase) << ',' << p.matching << ','
                      << p.excursion << ")@" << p.coordinate.ordinal;
        std::cerr << "; required_bodies=24; actual_bodies=" << reader.bodies << '\n';
    }
    return ok ? 0 : 1;
}
