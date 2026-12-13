#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

struct Script final : source::PineStrategyHost {
    explicit Script(bool every_point) {
        source::PineStrategyConfig config{};
        config.calc_on_order_fills = true;
        config.calc_on_every_history_tick = every_point;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    struct Run {
        bool isnew, isconfirmed, confirmed_field;
    };
    std::vector<Run> runs;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("entry", true, na<double>(), 25);
            return;
        }
        runs.push_back({is_first_tick(), is_last_tick(), is_last_tick_});
        if (signed_position_size() > 0) strategy_close("entry");
    }
};

bool check(bool every_point, std::size_t expected) {
    // The second bar opens above the stop. The entry and its close each
    // cause a calculation before the ordinary closing calculation.
    const Bar bars[]{{20, 22, 17, 21, 10, 0}, {26, 28, 23, 27, 10, 60'000}};
    Script script(every_point);
    script.run(bars, 2, "1", "1");
    if (script.last_run_status() != 0 || !script.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED: expected a completed run, got status %d: %s\n",
                     script.last_run_status(), script.last_error().c_str());
        return false;
    }
    if (script.runs.size() != expected) {
        std::fprintf(stderr, "NOT COMPARED: expected %zu runs on the second bar, got %zu\n",
                     expected, script.runs.size());
        return false;
    }
    for (const auto& run : script.runs) {
        // Version 5 rules 23 and 24: barstate.isnew and isconfirmed are true on every history run.
        if (!run.isnew || !run.isconfirmed || !run.confirmed_field) {
            std::fprintf(stderr, "FAIL: expected true on every history run, got "
                         "isnew=%d isconfirmed=%d is_last_tick_=%d\n",
                         run.isnew, run.isconfirmed, run.confirmed_field);
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    // The walk visits both extremes even when no order fills there.
    return check(false, 3) && check(true, 4) ? 0 : 1;
}
