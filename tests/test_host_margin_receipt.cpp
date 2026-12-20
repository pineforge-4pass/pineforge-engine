#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
namespace no = native_order;

class Host final : public source::PineStrategyHost {
public:
    Host() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.margin_short = 50;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double market = std::numeric_limits<double>::quiet_NaN();
        if (!pine_bar_index()) strategy_entry("sale", false, market, market, 20);
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.definition->origin != no::RequestOrigin::KernelLiquidation) return;
        ++fills;
        for (const auto& row : native_events(fill.ordinal)) {
            if (!row.command) continue;
            const auto* receipt = std::get_if<no::MarginCallReceipt>(&*row.command);
            if (!receipt) continue;
            ++receipts;
            const auto& call = receipt->call;
            linked = receipt->applied.ordinal == fill.ordinal && receipt->handle() == fill.handle()
                && call.id == fill.request().label && call.bar_time_ms == 180000
                && call.units == 1 && call.fill_price == 101
                && call.equity == 980 && call.required == 1010;
        }
    }

    void on_margin_call(const no::MarginCallEvent& call) override {
        ++notices;
        ordered = linked && call.ticket && call.fill_price == 101;
    }

    int fills = 0, receipts = 0, notices = 0;
    bool linked = false, ordered = false;
};
}

int main() {
    // At 101 the short has lost 20 and needs half of 2020.
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {100, 100, 100, 100, 1, 120000},
                        {100, 101, 100, 100, 1, 180000}};
    Host host;
    host.run(bars, 3, "1", "1");
    if (host.last_run_status() || host.fills != 1) {
        std::cerr << "NOT COMPARED: status " << host.last_run_status() << "/0, liquidations "
                  << host.fills << "/1: " << host.last_error() << '\n';
        return 1;
    }
    if (host.receipts == 1 && host.notices == 1 && host.ordered) return 0;
    std::cerr << "Expected one linked receipt before notice; receipts " << host.receipts
              << ", notices " << host.notices << ", ordered " << host.ordered << '\n';
    return 1;
}
