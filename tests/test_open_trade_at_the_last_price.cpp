// SPDX-License-Identifier: Apache-2.0
// A trade can open at the very last price of the data. Its order has slipped there, so at that price the
// trade has lost this much already, and the report says so as its drawdown. That is the same for a script
// alone, beside a program that hears of its fills, beside one that has an order of its own, and for a trade
// that the program opens itself.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <utility>

namespace {
using namespace pineforge;
namespace no = native_order;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

enum class Program { None, Hears, HasAnOrder, Opens };
constexpr const char* names[] = {"a script alone", "beside a program that hears of its fills",
                                 "beside a program with an order far away", "opened by the program"};

struct Script : source::PineStrategyHost {
    const Program program;
    const bool buys;

    Script(Program beside, bool long_side, bool on_close) : program(beside), buys(long_side) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = on_close;
        config.slippage = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void send(double units, no::Trigger trigger) {
        no::Request request;
        request.intent = no::Transact{units};
        request.trigger = std::move(trigger);
        submit(request);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0 && program == Program::HasAnOrder) send(1, no::Limit{1}); // never reached
        if (pine_bar_index() != 1) return;
        if (program == Program::Opens) send(buys ? 3 : -3, no::Market{});
        else strategy_entry("a", buys, none, none, 3);
    }
};

struct Listener final : Script {
    using Script::Script;
    void on_native_applied_event(const no::ExecutionAppliedEvent&, const NativeDecisionContext&) override {}
};

// All prices are 100. The entry is called in the second bar. It trades at the close of that bar, or else at one
// live print behind it, and the data end there.
double drawdown(Script& script, bool on_close) {
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {100, 100, 100, 100, 1, 120000}};
    if (on_close) script.run(bars, 2, "1", "1");
    else if (!script.stream_begin(bars, 2, "1", "1") || !script.stream_push_tick({180000, 1, 100, 1})
             || !script.stream_end()) return none;
    ReportC report{};
    script.fill_report(&report);
    const bool one = script.last_error().empty() && report.trades_len == 1 && report.trades[0].open_at_end == 1;
    const double lost = one ? report.trades[0].max_drawdown : none;
    BacktestEngine::free_report(&report);
    return lost;
}
} // namespace

int main() {
    int failures = 0;
    for (const bool on_close : {false, true})
        for (const bool buys : {true, false})
            for (const Program program : {Program::None, Program::Hears, Program::HasAnOrder, Program::Opens}) {
                Script quiet(program, buys, on_close);
                Listener hears(program, buys, on_close);
                Script& script = program == Program::Hears ? hears : quiet;
                const double lost = drawdown(script, on_close);
                if (lost == 6) continue; // three units, two ticks of 1 each
                ++failures;
                std::printf("FAIL %s, %s at %s: a drawdown of %g, wanted 6 (%s)\n", names[static_cast<int>(program)],
                            buys ? "bought" : "sold", on_close ? "the last close" : "a last live print", lost,
                            script.last_error().c_str());
            }
    if (!failures) std::puts("PASS");
    return failures ? 1 : 0;
}
