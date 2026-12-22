#include <pineforge/pineforge.h>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

// Derived, not measured. docs/order-machine.md:250-254,513-517,529-531:
// the opening buy holds two 0.1 steps at 40. Both sales are priced, so
// the turn asks for 2 + 2 = 4 steps. At 44 the first sale closes one
// step and takes one from its peer, leaving +1 held and -3 queued.
// docs/order-machine.md:540-545,553,579-580,628-635: at 48 the book
// spends one of those three steps and opens the other two under "turn".
// This must give -0.2 exactly. Cutting the double difference 0.3 - 0.1
// down to tenths again would lose one step.
class Turn final : public source::PineStrategyHost {
public:
    Turn() {
        source::PineStrategyConfig config;
        config.initial_capital = 800;
        config.margin_long = config.margin_short = 100;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.1);
    }

    void on_source_bar(const Bar&) override {
        const auto i = pine_bar_index();
        if (i == 0) strategy_entry("seed", true, missing, missing, 0.2);
        if (i == 1) {
            constexpr int reduce = 2;
            strategy_order("trim", false, 0.1, 44, missing, "pair", reduce);
            strategy_entry("turn", false, 48, missing, 0.2, {}, "pair", reduce);
        }
        if (i == 1 || i == 2) {
            const auto& view = pending_intent_view();
            const int index = i == 1 ? 1 : 0;
            counts[i - 1] = view.size();
            pf_pending_order_v1_t row{};
            if (view.copy_v1(index, &row) == 0 && std::string(row.id) == "turn")
                queued[i - 1] = row.is_long ? row.qty : -row.qty;
        }
        if (i == 2) held = live_position_size();
        if (i == 3) {
            const auto lots = native_open_lots(48);
            survivors = static_cast<int>(lots.size());
            if (survivors == 1 && lots[0].entry_label == "turn") remainder = lots[0].signed_units;
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back(event);
    }

    int counts[2]{-1, -1}, survivors = -1;
    double queued[2]{missing, missing}, held = missing, remainder = missing;
    std::vector<native_order::ExecutionAppliedEvent> fills;
};
} // namespace

int main() try {
    Turn host;
    const Bar bars[] = {{40, 40, 40, 40, 1, 60'000}, {40, 40, 40, 40, 1, 120'000},
                        {44, 44, 44, 44, 1, 180'000}, {48, 48, 48, 48, 1, 240'000}};
    host.run(bars, 4, "1", "1");
    if (host.last_run_status() || !host.last_error().empty() || host.script_bars_processed() != 4
        || host.counts[0] != 2 || host.counts[1] != 1 || host.fills.size() != 3 || host.survivors != 1) {
        std::cerr << "NOT COMPARED turn: status=" << host.last_run_status() << "/0 error='"
                  << host.last_error() << "'/'' bars=" << host.script_bars_processed()
                  << "/4 pending=" << host.counts[0] << "/2 then " << host.counts[1]
                  << "/1 fills=" << host.fills.size() << "/3 open lots=" << host.survivors << "/1\n";
        return 1;
    }
    const auto& seed = host.fills[0];
    const auto& trim = host.fills[1];
    const auto& turn = host.fills[2];
    if (seed.request().label != "seed" || seed.opened_units != 0.2 || seed.resolved_price != 40
        || trim.request().label != "trim" || trim.closed_units != 0.1 || trim.resolved_price != 44
        || host.queued[0] != -0.4 || host.queued[1] != -0.3 || host.held != 0.1
        || turn.request().label != "turn" || turn.interval_index() != 3 || turn.resolved_price != 48
        || turn.filled_working != 0.3 || turn.closed_units != 0.1 || turn.opened_units != -0.2
        || host.remainder != -0.2 || host.live_position_size() != -0.2) {
        std::cerr << std::setprecision(17) << "FAIL turn: queued=" << host.queued[0] << "/-0.4 then "
                  << host.queued[1] << "/-0.3 held=" << host.held << "/0.1 filled=" << turn.filled_working
                  << "/0.3 closed=" << turn.closed_units << "/0.1 opened=" << turn.opened_units
                  << "/-0.2 lot=" << host.remainder << "/-0.2 position=" << host.live_position_size() << "/-0.2\n";
        return 1;
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "NOT COMPARED turn: " << e.what() << '\n';
    return 1;
}
