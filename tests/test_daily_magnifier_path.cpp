#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr auto hour = 60 * minute;
constexpr auto day = 24 * hour;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
const Bar send{100, 100, 100, 100, 1, day};
int failures = 0;

#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << __func__ << ':' << __LINE__ << ": " #condition "\n"; \
    ++failures; } } while (false)

struct Daily final : source::PineStrategyHost {
    using Orders = void (*)(Daily&, int);
    struct Fill { bool margin; double price, opened; };
    Orders orders;
    std::vector<Bar> chart, hours;
    std::vector<Fill> fills;

    explicit Daily(Orders place, bool on_close = false, double fee_percent = 0) : orders(place) {
        source::PineStrategyConfig config{};
        config.initial_capital = 1100;
        config.margin_long = config.margin_short = 50;
        config.commission_value = fee_percent;
        config.process_orders_on_close = on_close;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        chart.push_back(bar);
        orders(*this, pine_bar_index());
    }

    void on_native_sub_bar(const Bar& bar, const NativeDecisionContext&) override {
        hours.push_back(bar);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.definition->origin == native_order::RequestOrigin::KernelLiquidation,
                         fill.resolved_price, fill.opened_units});
    }

    void play(const std::vector<Bar>& days, const std::vector<Bar>& minutes) {
        std::vector<std::int64_t> stamps;
        for (const auto& bar : days) stamps.push_back(bar.timestamp);
        const auto column = [&](const char* name, double Bar::*field) {
            std::vector<double> values;
            for (const auto& bar : days) values.push_back(bar.*field);
            CHECK(set_recorded_series(name, stamps.data(), values.data(), static_cast<int>(days.size())));
        };
        column("chart.open", &Bar::open);
        column("chart.high", &Bar::high);
        column("chart.low", &Bar::low);
        column("chart.close", &Bar::close);
        column("chart.volume", &Bar::volume);
        run(minutes.data(), static_cast<int>(minutes.size()), "1", "1D", true);
        CHECK(last_run_status() == 0 && last_error().empty());
        CHECK(chart.size() == days.size());
        for (std::size_t i = 0; i < chart.size() && i < days.size(); ++i) {
            const auto& got = chart[i];
            const auto& want = days[i];
            CHECK(got.timestamp == want.timestamp && got.open == want.open && got.high == want.high
                  && got.low == want.low && got.close == want.close && got.volume == want.volume);
        }
    }
};

void order_at_daily_open() {
    // derived from the stated rule: 101 is a halt before the first hour opens at 105.
    Daily host([](Daily& s, int i) {
        if (i == 0) s.strategy_order("buy", true, 1);
    });
    host.play({send, {101, 110, 99, 106, 10, 2 * day}},
              {send, {105, 108, 104, 106, 2, 2 * day + minute}});
    CHECK(host.report_trade_count() == 1);
    if (host.report_trade_count() == 1)
        CHECK(host.get_report_trade(0).entry_price == 101);
}

void daily_low_is_not_a_halt() {
    // derived from the stated rule: the hours reach 97 and 98, never the daily low of 90.
    Daily host([](Daily& s, int i) {
        if (i == 0) s.strategy_order("buy", true, 1, 90);
    });
    host.play({send, {100, 106, 90, 101, 10, 2 * day}},
              {send, {100, 103, 97, 102, 1, 2 * day}, {102, 105, 98, 101, 1, 2 * day + hour}});
    CHECK(host.hours.size() == 3);
    CHECK(host.report_trade_count() == 0);
}

void stop_and_limit_at_daily_close() {
    // derived from the stated rule: the jump from 102 to 110 reaches both orders at 110.
    Daily host([](Daily& s, int i) {
        if (i != 0) return;
        s.strategy_order("stop", true, 1, none, 110);
        s.strategy_order("limit", false, 1, 110);
    });
    host.play({send, {100, 112, 98, 110, 10, 2 * day}}, {send, {100, 104, 99, 102, 1, 2 * day}});
    CHECK(host.trade_count() == 1);
    if (host.trade_count() != 1) return;
    const auto& trade = host.get_trade(0);
    CHECK(trade.entry_price == 110 && trade.exit_price == 110);
    CHECK(trade.entry_time == 2 * day && trade.exit_time == 2 * day);
}

void market_at_daily_close() {
    // derived from the stated rule: orders on the close trade at 94 after the last hour closes at 99.
    Daily host([](Daily& s, int i) {
        if (i == 1) s.strategy_order("buy", true, 1);
    }, true);
    host.play({send, {100, 103, 92, 94, 10, 2 * day}}, {send, {100, 102, 98, 99, 1, 2 * day}});
    CHECK(host.report_trade_count() == 1);
    if (host.report_trade_count() == 1)
        CHECK(host.get_report_trade(0).entry_price == 94);
}

void hourly_entry_then_stop() {
    // derived from the stated rule: the low occurs in the first minute, but the hour
    // visits 106 before 90. The rise buys at 105 and the fall sells at 95.
    Daily host([](Daily& s, int i) {
        if (i != 0) return;
        s.strategy_entry("buy", true, none, 105, 1);
        s.strategy_exit("sell", "buy", none, 95);
    });
    host.play({send, {100, 120, 90, 102, 10, 2 * day}},
              {send, {100, 101, 90, 100, 1, 2 * day}, {100, 106, 99, 102, 1, 2 * day + 30 * minute}});
    CHECK(host.hours.size() == 2);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() != 1) return;
    const auto& trade = host.get_trade(0);
    CHECK(trade.entry_price == 105 && trade.exit_price == 95);
    CHECK(trade.entry_time == 2 * day && trade.exit_time == 2 * day);
}

void margin_before_waiting_stop() {
    // derived from the stated rule: 20 bought at 100 leave 800 at 85. The
    // shortfall is 850 - 800, so sell 4 * floor(50 / 42.5) = 4 at 81.
    // Sizing at 81 would sell 8. The waiting stop also trades at 81, second.
    Daily host([](Daily& s, int i) {
        if (i == 0) s.strategy_order("buy", true, 20);
        if (i == 1) s.strategy_order("stop", false, 1, none, 83);
    });
    const Bar held{100, 100, 100, 100, 1, 2 * day};
    host.play({send, held, {85, 88, 80, 86, 10, 3 * day}},
              {send, held, {81, 88, 80, 86, 2, 3 * day + hour}});
    CHECK(host.trade_count() == 2);
    if (host.trade_count() != 2) return;
    const auto call = host.get_trade(0);
    const auto stop = host.get_trade(1);
    CHECK(call.exit_comment == "Margin call" && call.qty == 4 && call.exit_price == 81);
    CHECK(stop.exit_id == "stop" && stop.qty == 1 && stop.exit_price == 81);
}

void margin_survives_recovery() {
    // derived from the stated rule: at 80 the account needs 800 and has 700,
    // so it sells 4 * floor(100 / 40) = 8. At 102 it has 1140 against 1020.
    // expectation corrected: sale then stop -> stop then sale, because
    // the opening round takes buys first and recovery keeps the call.
    Daily host([](Daily& s, int i) {
        if (i == 0) s.strategy_order("buy", true, 20);
        if (i == 1) s.strategy_order("add", true, 1, none, 101);
    });
    const Bar held{100, 100, 100, 100, 1, 2 * day};
    host.play({send, held, {80, 104, 80, 101, 10, 3 * day}},
              {send, held, {102, 104, 99, 101, 2, 3 * day}});
    CHECK(host.trade_count() == 1 && host.fills.size() == 3);
    if (host.trade_count() != 1 || host.fills.size() != 3) return;
    const auto call = host.get_trade(0);
    CHECK(call.exit_comment == "Margin call" && call.qty == 8 && call.exit_price == 102);
    CHECK(call.exit_time == 3 * day);
    CHECK(host.fills[1].opened == 1 && host.fills[1].price == 102 && host.fills[2].margin);
}

// The stop arms at the second extreme. Its limit fills on the return to
// 100. The fee leaves 1100 - 105 = 995 against 1000, so one unit waits.
// The next open reaches the other stop. The buy trades first on either side.
template<bool Buy>
void margin_at_small_open() {
    constexpr double next = Buy ? 103 : 97;
    Daily host([](Daily& s, int i) {
        if (i != 0) return;
        s.strategy_order("held", Buy, 20, 100, Buy ? 101 : 99);
        s.strategy_order("add", Buy, 1, none, next);
    }, false, 5.25);
    const Bar first{100, 101, Buy ? 99. : 98., 100, 1, 2 * day};
    const Bar second{next, next, next, next, 1, 2 * day + hour};
    host.play({send, {100, Buy ? 103. : 101., Buy ? 99. : 97., next, 2, 2 * day}},
              {send, first, second});
    // A later look can send a new call. Inspect the first opening round.
    if (host.fills.size() < 3 || host.trade_count() < 1) {
        std::cerr << "NOT COMPARED: expected at least 3 fills and 1 trade, got "
                  << host.fills.size() << " and " << host.trade_count() << '\n';
        ++failures;
        return;
    }
    const auto& stop = host.fills[Buy ? 1 : 2];
    const auto& call = host.fills[Buy ? 2 : 1];
    CHECK(!stop.margin && stop.price == next);
    CHECK(call.margin && call.price == next);
    const auto cut = host.get_trade(0);
    CHECK(cut.entry_price == 100 && cut.exit_price == next && cut.qty == 1);
}

void closing_call_before_stop_at_shared_open() {
    // derived from the stated rule: buying 21 at the 100 close costs 105 in
    // fees, leaving 995 against 1050. The call is 4 * floor(55 / (100 * 0.5) / 1)
    // = 4 units. At 95 a fresh look would call for 8. The chart and hour
    // open together there, so the four sell before the stop at that one halt.
    Daily host([](Daily& s, int i) {
        if (i != 0) return;
        s.strategy_order("buy", true, 21);
        s.strategy_order("stop", false, 1, none, 95);
    }, true, 5);
    host.play({send, {95, 102, 90, 98, 10, 2 * day}},
              {send, {95, 100, 94, 98, 2, 2 * day + hour}});
    CHECK(host.trade_count() == 2 && host.fills.size() == 3);
    if (host.trade_count() != 2 || host.fills.size() != 3) return;
    CHECK(host.fills[1].margin && !host.fills[2].margin);
    const auto call = host.get_trade(0);
    const auto stop = host.get_trade(1);
    CHECK(call.entry_time == day && call.entry_price == 100);
    CHECK(call.exit_comment == "Margin call" && call.qty == 4 && call.exit_price == 95);
    CHECK(stop.exit_id == "stop" && stop.qty == 1 && stop.exit_price == 95);
    CHECK(call.exit_time == 2 * day && stop.exit_time == 2 * day);
}

void only_the_uncovered_day_uses_its_range() {
    // derived from the stated rule: only the middle day visits 95. The
    // following day's high of 110 cannot sell at 105 on its hourly path.
    Daily host([](Daily& s, int i) {
        if (i == 0) s.strategy_order("buy", true, 1, 95);
        if (i == 2) s.strategy_order("sell", false, 1, 105);
    });
    host.play({send, {100, 110, 90, 100, 10, 2 * day}, {100, 110, 90, 100, 10, 3 * day},
               {100, 110, 90, 100, 10, 4 * day}},
              {send, {100, 102, 98, 100, 1, 2 * day}, {100, 102, 98, 100, 1, 4 * day}});
    CHECK(host.hours.size() == 3);
    CHECK(host.trade_count() == 0 && host.report_trade_count() == 1);
    if (host.report_trade_count() != 1) return;
    const auto trade = host.get_report_trade(0);
    CHECK(trade.entry_time == 3 * day && trade.entry_price == 95 && trade.open_at_end);
}
} // namespace

int main() {
    order_at_daily_open();
    daily_low_is_not_a_halt();
    stop_and_limit_at_daily_close();
    market_at_daily_close();
    hourly_entry_then_stop();
    margin_before_waiting_stop();
    margin_survives_recovery();
    margin_at_small_open<true>();
    margin_at_small_open<false>();
    closing_call_before_stop_at_shared_open();
    only_the_uncovered_day_uses_its_range();
    return failures ? 1 : 0;
}
