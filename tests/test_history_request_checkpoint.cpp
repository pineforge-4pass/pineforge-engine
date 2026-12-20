#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
using Values = std::array<double, 2>;

struct Host final : source::PineStrategyHost {
    Values live{}, saved{};
    std::array<int, 2> deliveries{};
    std::vector<Values> reads;

    void configure_security_evaluators() override {
        register_security_lower_tf_eval(0, "1", input_tf_);
        register_security_lower_tf_eval(1, "1", input_tf_);
    }
    void evaluate_security(int site, const Bar& child, bool) override {
        ++deliveries.at(site);
        live.at(site) = site == 0 ? child.close : child.open;
    }
    void snapshot_script_state() override { saved = live; }
    void restore_script_state() override { live = saved; }
    void commit_script_state() override { saved = live; }
    void on_source_bar(const Bar&) override {
        reads.push_back(live);
        // A calculation can change its working cells. The next one starts
        // with the same two published values and consumes no new children.
        live = {-1, -2};
    }
};
} // namespace

int main() {
    Host host;
    source::PineStrategyConfig config{};
    config.calc_on_every_history_tick = true;
    config.varip_storage = source::PineVaripStorage::OutsideStore;
    host.configure_pine_strategy(config);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_mintick(1);
    const Bar chart[]{{100, 103, 99, 100, 2, 120000}, {97, 110, 94, 101, 2, 240000}};
    const Bar feed[]{{100, 103, 99, 99, 1, 120000}, {99, 101, 99, 101, 1, 180000},
                     {97, 98, 94, 95, 1, 240000}, {95, 110, 95, 103, 1, 300000}};
    const bool attached = host.set_aux_security_feed(feed, 4, "1");
    if (attached) host.run(chart, 2, "2", "2");
    if (!attached || !host.last_error().empty() || host.reads.size() != 8 ||
        host.deliveries != std::array<int, 2>{4, 4}) {
        std::fprintf(stderr, "NOT COMPARED: feed %d/1, error '%s'/'', reads %zu/8, deliveries %d/4 %d/4\n",
                     attached, host.last_error().c_str(), host.reads.size(),
                     host.deliveries[0], host.deliveries[1]);
        return 1;
    }
    const Values expected[]{{101, 99}, {103, 95}};
    for (std::size_t i = 0; i < host.reads.size(); ++i) {
        if (host.reads[i] == expected[i / 4]) continue;
        std::fprintf(stderr, "FAIL calculation %zu: got %g,%g expected %g,%g\n", i,
                     host.reads[i][0], host.reads[i][1], expected[i / 4][0], expected[i / 4][1]);
        return 1;
    }
}
