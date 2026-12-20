// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
using source::OrderLink;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;
bool expect(const char* label, double want, double got) {
    if (want == got) return true;
    ++failures;
    std::cerr << label << ": expected " << want << ", got " << got << '\n';
    return false;
}

struct Script final : source::PineStrategyHost {
    OrderLink link{*this};
    Script(double capital, double fee, bool every) {
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        config_.initial_capital = initial_capital_ = capital;
        config_.margin_long = config_.margin_short = 50;
        config_.close_entries_rule_any = false;
        reset_run_state();
        commission_type_ = CommissionType::CASH_PER_ORDER;
        config_.commission_type = static_cast<int>(commission_type_);
        config_.commission_value = commission_value_ = fee;
        NativeBeginArgs args{};
        args.bar_magnifier = true;
        scheduler_.capture_begin(args);
        config_.calc_on_every_history_tick = every;
        config_.calc_on_order_fills = !every;
        link.begin();
    }
    void on_source_bar(const Bar&) override { ++failures; }
    using PineStrategyHost::signed_position_size;
};

void recovery() {
    Script s(13, 2, true);
    s.link.bar({10, 10, 10, 10, 86'400'000, 0, 0}, [&](const auto&, bool closing) {
        if (closing) s.link.order("held", false, none, none, 1, {}, {}, 0);
    });
    // The two fees leave 9 against 10 required at the end of the return.
    // At 11 the two units cover their margin again, but one must still go.
    int calls = 0;
    s.link.bar({10, 11, 9, 11, 172'800'000, 1, 1, {{10, 10, 9, 10}}},
               [&](const auto& point, bool closing) {
        ++calls;
        if (point.close == 9) s.link.entry("turn", true, none, 10, 2, {}, {}, 0);
        if (closing) expect("call still waiting", 2, s.signed_position_size());
    });
    s.link.end();
    // expectation corrected: 4 -> 5, because every tick includes the
    // smaller close at 10 before the chart closes at 11 (rule 24).
    expect("open, two extremes, smaller close, chart", 5, calls);
    expect("after recovery", 1, s.signed_position_size());
    if (expect("NOT COMPARED: turn and margin sale", 2, s.closed_trade_count()))
        expect("margin sale on chart", 11, s.closed_trade(1).exit_price);
}

void return_leg(double chart) {
    Script s(10000, 0, false);
    s.link.bar({100, 100, 100, 100, 86'400'000, 0, 0}, [&](const auto&, bool) {
        s.link.order("lot", true, 90, none, 2, {}, {}, 0);
    });
    // The trail starts at 91. A sale at 95 earns no calculation at 99.
    // Only the look at 99 can raise the stop to 96 before the jump.
    int calls = 0;
    s.link.bar({100, 102, 90, chart, 172'800'000, 1, 1, {{100, 102, 90, 99}}},
               [&](const auto& point, bool closing) {
        ++calls;
        if (closing) {
            expect("chart", chart, point.close);
        } else if (expect("only the low", 90, point.close)) {
            s.link.order("half", false, 95, none, 1, {}, {}, 0);
            s.link.exit({"trail", "lot", none, 100, none, none, 91, none, none, none, 3,
                         {}, {}, {}, {}, {}});
        }
    });
    s.link.end();
    expect("low and chart", 2, calls);
    if (!expect("NOT COMPARED: return fills", chart == 99 ? 1 : 2, s.closed_trade_count())) return;
    expect("on the way", 95, s.closed_trade(0).exit_price);
    if (chart != 99) expect("jump through stop", chart, s.closed_trade(1).exit_price);
}
} // namespace

int main() {
    recovery();
    return_leg(94);
    return_leg(99);
    return failures ? 1 : 0;
}
