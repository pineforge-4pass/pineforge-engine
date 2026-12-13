#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
using Phase = NativePathPhase;

struct Calculation {
    Phase phase;
    double price;
    std::size_t lots;
    double last_entry;
};

struct Script final : source::PineStrategyHost {
    std::vector<Calculation> seen;

    explicit Script(bool after_fills) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = after_fills;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 1) strategy_order("return", true, 1, 55, 58);
        if (pine_bar_index() != 2) return;

        // The script bar already has the chart close. Read the walk's quote.
        const auto point = current_execution_point().value();
        const auto lots = physical_position().lot_count;
        seen.push_back({point.decision.coordinate.path_phase, point.price, lots,
                        lots ? open_trade_entry_price(static_cast<int>(lots - 1)) : 0});
        if (point.decision.coordinate.path_phase == Phase::Close)
            strategy_order("add", true, 1);
    }
};

bool check(const char* name, bool after_fills, double chart_close,
           const std::vector<Calculation>& expected) {
    Bar minutes[60];
    for (int i = 0; i < 60; ++i)
        minutes[i] = {50, 51, 49, 50, 1, (1440 + i) * 60'000};
    // Minutes 42 and 43 form the last two-minute bar owned by chart bar 2.
    // It walks 50, 48, 60, 53. The buy arms at 58 and fills on the return.
    // Minute 44 sets the chart close but its pair belongs to the next bar.
    minutes[43] = {50, 60, 48, 53, 1, minutes[43].timestamp};
    minutes[44] = {53, chart_close, 53, chart_close, 1, minutes[44].timestamp};

    Script script(after_fills);
    script.run(minutes, 60, "1", "15", true);
    if (script.last_run_status() != 0 || !script.last_error().empty()
        || script.script_bars_processed() != 4) {
        std::cerr << name << " NOT COMPARED: expected status 0, no error and 4 chart bars; got "
                  << script.last_run_status() << ", '" << script.last_error() << "' and "
                  << script.script_bars_processed() << " chart bars\n";
        return false;
    }
    if (script.seen.size() != expected.size()) {
        std::cerr << name << " FAIL: expected " << expected.size() << " calculations, got "
                  << script.seen.size() << "; prices NOT COMPARED\n";
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& want = expected[i];
        const auto& got = script.seen[i];
        if (got.phase != want.phase || got.price != want.price || got.lots != want.lots
            || got.last_entry != want.last_entry) {
            std::cerr << name << " FAIL calculation " << i << ": expected phase "
                      << static_cast<int>(want.phase) << " at " << want.price << ", "
                      << want.lots << " lots, last at " << want.last_entry << "; got phase "
                      << static_cast<int>(got.phase) << " at " << got.price << ", "
                      << got.lots << " lots, last at " << got.last_entry << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    // Derived from rules 1 and 2 for the last smaller close; not measured.
    const bool due = check("distinct closes", true, 57,
                           {{Phase::Close, 53, 1, 55}, {Phase::None, 57, 2, 57}});
    // Derived from rules 1 and 2 for the last smaller close; not measured.
    const bool quiet = check("no calculation due", false, 57, {{Phase::None, 57, 1, 55}});
    // Derived from rules 1 and 2 for the last smaller close; not measured.
    const bool shared = check("equal closes", true, 53, {{Phase::None, 53, 1, 55}});
    return due && quiet && shared ? 0 : 1;
}
