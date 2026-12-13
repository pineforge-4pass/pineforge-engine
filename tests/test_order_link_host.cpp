#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cassert>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::array<Bar, 6> bars{{
    {100, 101,  99, 100, 1, 1704067200000LL},
    {101, 103, 100, 102, 1, 1704067260000LL},
    {102, 104,  98, 101, 1, 1704067320000LL},
    {103, 104,  96, 102, 1, 1704067380000LL},
    {104, 107,  93, 100, 1, 1704067440000LL},
    {102, 104, 100, 101, 1, 1704067500000LL},
}};

struct Script final : source::PineStrategyHost {
    using Body = std::function<void(Script&, int)>;

    explicit Script(Body body, const source::PineStrategyConfig& config = {})
        : body(std::move(body)) {
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        // Resting orders belong to the order machine, even between bars.
        assert(native_working_requests().empty());
        positions.push_back(signed_position_size());
        averages.push_back(position_avg_price());
        closed.push_back(trade_count());
        const bool flat = signed_position_size() == 0;
        runups.push_back(flat ? 0 : open_trade_max_runup(0));
        drawdowns.push_back(flat ? 0 : open_trade_max_drawdown(0));
        body(*this, pine_bar_index());
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent&,
                                 const NativeDecisionContext&) override {
        ++native_fills;
    }

    void play() {
        run(bars.data(), static_cast<int>(bars.size()));
        assert(last_error().empty());
        assert(native_fills == 0);
        assert(positions.size() == bars.size());
    }

    Body body;
    int native_fills = 0;
    std::vector<double> positions, averages, runups, drawdowns;
    std::vector<int> closed;
};

void old_adapter_submit_stops_run() {
    Script script([](Script& host, int bar) {
        if (bar == 0) {
            source::PineExecutionAdapter adapter(host);
            adapter.order("old", true, 1);
        }
    });
    script.run(bars.data(), static_cast<int>(bars.size()));
    assert(script.native_state().kind == NativeLifecycleKind::Failed);
    assert(script.last_error() == "an order came from the old path");
    assert(script.positions.size() == 1 && script.native_fills == 0);
    assert(script.native_working_requests().empty());
}

void replay_then_finish_partly_open(bool buy) {
    Script script([buy](Script& host, int bar) {
        if (bar == 0) host.strategy_order("earlier", !buy, 1);
        if (bar == 1) host.strategy_entry("held", buy, none, none, 3);
        if (bar == 4) host.strategy_close("held", "trim", 1);
    });
    const pf_selected_window_config_v1 window{
        sizeof(pf_selected_window_config_v1), 1, bars[2].timestamp, bars.back().timestamp + 60'000};
    const int status = strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&script), &window);
    assert(status == 0);
    script.play();
    assert(script.native_state().kind == NativeLifecycleKind::Completed);
    const double side = buy ? 1 : -1;
    assert((script.positions == std::vector<double>{0, 0, 3 * side, 3 * side, 3 * side, 2 * side}));

    // The last open fills the close. Only the remaining units get a final mark.
    assert(script.trade_count() == 1 && script.report_trade_count() == 2);
    const auto closed = script.get_trade(0);
    const auto open = script.get_report_trade(1);
    assert(closed.entry_id == "held" && closed.entry_time == window.start_ms);
    assert(closed.entry_price == bars[2].open && closed.exit_price == bars.back().open);
    assert(!closed.open_at_end && closed.qty == 1 && closed.exit_time == bars.back().timestamp);
    assert(open.entry_incarnation == closed.entry_incarnation && open.open_at_end);
    assert(open.qty == 2 && open.exit_price == bars.back().close);
    assert(script.live_position_size() == 2 * side);

    // From 102 the bars went up to 107 and down to 93. The closed unit and
    // the two open ones saw the same of it.
    const double best = buy ? 5 : 9;
    const double worst = buy ? 9 : 5;
    assert(closed.max_runup == best && closed.max_drawdown == worst);
    assert(open.max_runup == 2 * best && open.max_drawdown == 2 * worst);
}

void hold_then_close(bool buy) {
    Script script([buy](Script& host, int bar) {
        if (bar == 0) host.strategy_entry("held", buy, none, none, 2, "in");
        if (bar == 3) host.strategy_close("held", "out");
    });
    script.play();
    const double size = buy ? 2 : -2;
    assert((script.positions == std::vector<double>{0, size, size, size, 0, 0}));
    assert((script.closed == std::vector<int>{0, 0, 0, 0, 1, 1}));
    assert(script.trade_count() == 1 && script.report_trade_count() == 1);
    const auto trade = script.get_trade(0);
    assert(trade.is_long == buy && trade.qty == 2 && !trade.open_at_end);
    assert(trade.entry_id == "held" && trade.entry_comment == "in" && trade.exit_comment == "out");
    assert(trade.entry_time == bars[1].timestamp && trade.entry_price == 101);
    assert(trade.exit_time == bars[4].timestamp && trade.exit_price == 104);
    assert(trade.pnl == size * 3);
}

void limit_waits_three_bars(bool buy) {
    const double limit = buy ? 95 : 105;
    Script script([=](Script& host, int bar) {
        if (bar == 0) host.strategy_entry("resting", buy, limit);
        if (bar == 4) host.strategy_close("resting", "done", none, 100, false, 7);
    });
    script.play();
    assert((script.positions == std::vector<double>{0, 0, 0, 0, buy ? 1.0 : -1.0, 0}));
    assert(script.averages[4] == limit);
    assert(script.trade_count() == 1);
    const auto trade = script.get_trade(0);
    assert(trade.is_long == buy && trade.entry_id == "resting");
    assert(trade.entry_bar_index == 4 && trade.entry_time == bars[4].timestamp);
    assert(trade.entry_price == limit && trade.exit_price == bars[5].open);
    assert(trade.exit_bar_index == 5 && trade.exit_comment == "done");
}

void turn_and_stay_open(bool buy) {
    Script script([buy](Script& host, int bar) {
        if (bar == 0) host.strategy_entry("first", buy, none, none, 2);
        if (bar == 2) host.strategy_entry("second", !buy, none, none, 3);
    });
    script.play();
    const double first = buy ? 2 : -2;
    const double second = buy ? -3 : 3;
    assert((script.positions == std::vector<double>{0, first, first, second, second, second}));
    assert(script.averages[2] == 101 && script.averages[3] == 103);
    assert((script.closed == std::vector<int>{0, 0, 0, 1, 1, 1}));
    assert(script.trade_count() == 1 && script.report_trade_count() == 2);
    const auto closed = script.get_trade(0);
    assert(closed.entry_id == "first" && closed.is_long == buy && closed.qty == 2);
    assert(closed.exit_time == bars[3].timestamp && closed.exit_price == 103);

    // The last mark belongs to the report. The lot is still open.
    const auto open = script.get_report_trade(1);
    assert(open.open_at_end && open.entry_id == "second" && open.is_long != buy);
    assert(open.qty == 3 && open.entry_price == 103 && open.entry_time == bars[3].timestamp);
    assert(open.exit_price == bars.back().close && open.exit_time == bars.back().timestamp);
    assert(open.pnl == second * (bars.back().close - 103));
    assert(script.live_position_size() == second);

    // Its three units turned at 103, before a bar up to 107 and down to 93.
    // The script read the same figures at each close, first those of the two
    // units from 101.
    const double best = buy ? 30 : 12;
    const double worst = buy ? 12 : 30;
    assert(open.max_runup == best && open.max_drawdown == worst);
    assert((script.runups ==
            std::vector<double>{0, buy ? 4.0 : 2.0, 6, buy ? 21.0 : 3.0, best, best}));
    assert((script.drawdowns ==
            std::vector<double>{0, buy ? 2.0 : 4.0, 6, buy ? 3.0 : 21.0, worst, worst}));
}

void open_in_the_last_bar(bool buy) {
    source::PineStrategyConfig config;
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = 0.5;
    Script script([buy](Script& host, int bar) {
        if (bar == 4) host.strategy_entry("late", buy, none, none, 1);
    }, config);
    script.play();
    assert(script.trade_count() == 0 && script.report_trade_count() == 1);
    const auto open = script.get_report_trade(0);
    assert(open.open_at_end && open.entry_price == 102);

    // The rest of that bar goes two up and two down. The opening's fee comes
    // off both figures, the script reads them without it.
    assert(open.max_runup == 1.5 && open.max_drawdown == 2.5);
    assert(script.runups.back() == 2 && script.drawdowns.back() == 2);
}
} // namespace

int main() {
    old_adapter_submit_stops_run();
    for (bool buy : {true, false}) {
        replay_then_finish_partly_open(buy);
        hold_then_close(buy);
        limit_waits_three_bars(buy);
        turn_and_stay_open(buy);
        open_in_the_last_bar(buy);
    }
}
