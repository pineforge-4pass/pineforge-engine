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

    explicit Daily(Orders place, bool on_close = false, double fee_percent = 0, bool every_tick = false)
        : orders(place) {
        source::PineStrategyConfig config{};
        config.initial_capital = 1100;
        config.margin_long = config.margin_short = 50;
        config.commission_value = fee_percent;
        config.process_orders_on_close = on_close;
        config.src_series_active = true;
        if (every_tick) {
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
        }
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
        CHECK(set_chart_bars(days.data(), static_cast<int>(days.size())));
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

// docs/pages/magnifier.md: "The final execution reports the served chart bar's high and low,
// even when that brings an extreme back inside its earlier range." A served chart bar gives its
// open, close and volume too. The hours of the second day don't reach the day's own high and
// low, and those of the third day pass them.
void every_tick_ends_with_the_daily_bar() {
    Daily host([](Daily&, int) {}, false, 0, true);
    const std::vector<Bar> days{send, {101, 112, 90, 104, 50, 2 * day}, {104, 107, 100, 103, 60, 3 * day}};
    const std::vector<Bar> minutes{send, {102, 106, 99, 105, 1, 2 * day + hour},
                                   {104, 109, 98, 103, 2, 3 * day + hour}};
    CHECK(host.set_chart_bars(days.data(), static_cast<int>(days.size())));
    host.run(minutes.data(), static_cast<int>(minutes.size()), "1", "1D", true);
    CHECK(host.last_run_status() == 0 && host.last_error().empty());
    // Four prices a day. The second day also opens and closes at a price of its own.
    CHECK(host.chart.size() == 4 + 6 + 4);
    if (host.chart.size() != 4 + 6 + 4) return;
    const std::size_t closing[]{3, 9, 13};
    for (std::size_t i = 0; i < days.size(); ++i) {
        const auto& got = host.chart[closing[i]];
        const auto& want = days[i];
        if (got.timestamp == want.timestamp && got.open == want.open && got.high == want.high
            && got.low == want.low && got.close == want.close && got.volume == want.volume) continue;
        ++failures;
        std::cerr << __func__ << ": day " << i + 1 << " ends with " << got.open << ' ' << got.high << ' '
                  << got.low << ' ' << got.close << " volume " << got.volume << ", expected " << want.open << ' '
                  << want.high << ' ' << want.low << ' ' << want.close << " volume " << want.volume << '\n';
    }
}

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

void buy_and_hold_ends_at_daily_close() {
    // pineforge.h: "held to the last close. Without a fill use the first open". The
    // chart opens at 100 and closes at 125. The minute that ends it closes at 110.
    Daily host([](Daily&, int) {});
    host.play({send, {100, 125, 99, 125, 10, 2 * day}},
              {send, {100, 110, 99, 110, 1, 3 * day - minute}});
    ReportC report{};
    host.fill_report(&report);
    CHECK(report.metrics.equity.buy_hold_return_pct == 25);
    BacktestEngine::free_report(&report);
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

const Bar signal_day{104, 110, 100, 105, 1, day};
const Bar signal_minute{104, 109, 101, 105, 1, day};

void short_at_daily_low(Daily& host, int) {
    if (host.live_position_size() != 0) return;
    const auto& bar = host.chart.back();
    host.strategy_entry("short", false, none, bar.low, 1);
    host.strategy_exit("cover", "short", bar.low - (bar.high - bar.low), bar.high);
}

bool closed_book(const Daily& host, int count, const char* row) {
    if (host.last_run_status() == 0 && host.last_error().empty()
        && host.trade_count() == count && host.report_trade_count() == count) return true;
    std::cerr << row << ": NOT COMPARED: expected status 0, " << count
              << " closed trades and " << count << " report rows, got "
              << host.last_run_status() << ", " << host.trade_count() << " and "
              << host.report_trade_count() << " " << host.last_error() << '\n';
    ++failures;
    return false;
}

bool short_fill(const Trade& trade, int entry_day, double entry, int exit_day, double exit) {
    return !trade.is_long && trade.qty == 1 && !trade.open_at_end
        && trade.entry_bar_index == entry_day - 1 && trade.entry_time == entry_day * day
        && trade.exit_bar_index == exit_day - 1 && trade.exit_time == exit_day * day
        && trade.entry_price == entry && trade.exit_price == exit;
}

void daily_low_alone_cannot_cover_short() {
    // Derived, not measured: day 1 sets 100, 110 and 100 - (110 - 100) = 90.
    // Day 2 crosses 100 on the way to 98. Only the chart touches 90;
    // the hours stop at 91. Day 3 falls from 96 through 90 to 89: cover at 90.
    Daily host(short_at_daily_low);
    host.play({signal_day, {105, 108, 90, 96, 2, 2 * day}, {96, 100, 88, 94, 1, 3 * day}},
              {signal_minute, {105, 107, 98, 99, 1, 2 * day}, {99, 101, 91, 96, 1, 2 * day + hour},
               {96, 99, 89, 94, 1, 3 * day}});
    if (!closed_book(host, 1, __func__)) return;
    CHECK(short_fill(host.get_trade(0), 2, 100, 3, 90));
}

void hourly_low_then_high_stops_short() {
    // Derived, not measured: day 1 sets entry 100, stop 110 and limit 90.
    // Day 2 falls to 98 through 100, then rises to 111 through 110: both
    // fills are on day 2. The daily open of 107 is nearer 112 than 97.
    Daily host(short_at_daily_low);
    host.play({signal_day, {107, 112, 97, 107, 2, 2 * day}},
              {signal_minute, {107, 108, 98, 102, 1, 2 * day},
               {102, 111, 101, 107, 1, 2 * day + hour}});
    if (!closed_book(host, 1, __func__)) return;
    CHECK(short_fill(host.get_trade(0), 2, 100, 2, 110));
}

void hourly_high_before_short_cannot_stop_it() {
    // Derived, not measured: day 2 visits 111 before crossing 100 down to 98.
    // The stop at 110 is still waiting at that high. After entry the rebound
    // ends at 102, above the 90 limit. Day 3 crosses 110 on the way to 111.
    Daily host(short_at_daily_low);
    host.play({signal_day, {102, 112, 97, 102, 2, 2 * day}, {102, 112, 100, 105, 1, 3 * day}},
              {signal_minute, {102, 111, 101, 107, 1, 2 * day},
               {107, 108, 98, 102, 1, 2 * day + hour}, {102, 111, 101, 105, 1, 3 * day}});
    if (!closed_book(host, 1, __func__)) return;
    CHECK(short_fill(host.get_trade(0), 2, 100, 3, 110));
}

void daily_prefix_then_hourly_stops() {
    // Derived, not measured: no minutes yet. Day 2 walks 102 -> 97 -> 112,
    // selling at 100 and covering at 110. Its close sets 97, 112 and 82.
    // Day 3's hours visit 113 before selling at 97 on the fall to 95.
    // The daily low would come first. Only day 4 rises past 112 after entry.
    Daily host(short_at_daily_low);
    host.play({signal_day, {102, 112, 97, 102, 2, 2 * day},
               {102, 114, 94, 102, 2, 3 * day}, {102, 114, 100, 105, 1, 4 * day}},
              {{102, 113, 101, 107, 1, 3 * day}, {107, 108, 95, 102, 1, 3 * day + hour},
               {102, 113, 101, 105, 1, 4 * day}});
    if (!closed_book(host, 2, __func__)) return;
    CHECK(short_fill(host.get_trade(0), 2, 100, 2, 110));
    CHECK(short_fill(host.get_trade(1), 3, 97, 4, 112));
}

void rebuilt_days_match_minutes_alone() {
    // Derived, not measured: day 2 reaches 98 then 111, selling at 100
    // and covering at 110. The new limit is 98 - (111 - 98) = 85.
    // Day 3 falls through 98 to 96, then through 85 to 84: both fills on day 3.
    const std::vector<Bar> minutes{signal_day, {107, 108, 98, 102, 1, 2 * day},
        {102, 111, 101, 107, 1, 2 * day + hour}, {107, 108, 96, 98, 1, 3 * day},
        {98, 99, 84, 90, 1, 3 * day + hour}};
    Daily split(short_at_daily_low);
    split.play({signal_day, {107, 111, 98, 107, 2, 2 * day}, {107, 108, 84, 90, 2, 3 * day}},
               minutes);
    // Without daily bars a minute of day 4 ends day 3. It meets no order.
    auto alone = minutes;
    alone.push_back({90, 90, 90, 90, 1, 4 * day});
    Daily plain(short_at_daily_low);
    plain.run(alone.data(), static_cast<int>(alone.size()), "1", "1D", true);
    if (!closed_book(split, 2, "rebuilt days") || !closed_book(plain, 2, "minutes alone")) return;
    CHECK(short_fill(split.get_trade(0), 2, 100, 2, 110));
    CHECK(short_fill(split.get_trade(1), 3, 98, 3, 85));
    for (int i = 0; i < 2; ++i) {
        const auto a = split.get_trade(i);
        const auto b = plain.get_trade(i);
        CHECK(a.is_long == b.is_long && a.qty == b.qty);
        CHECK(a.entry_bar_index == b.entry_bar_index && a.entry_time == b.entry_time
              && a.entry_price == b.entry_price);
        CHECK(a.exit_bar_index == b.exit_bar_index && a.exit_time == b.exit_time
              && a.exit_price == b.exit_price);
    }
}
} // namespace

int main() {
    every_tick_ends_with_the_daily_bar();
    order_at_daily_open();
    daily_low_is_not_a_halt();
    stop_and_limit_at_daily_close();
    market_at_daily_close();
    buy_and_hold_ends_at_daily_close();
    hourly_entry_then_stop();
    margin_before_waiting_stop();
    margin_survives_recovery();
    margin_at_small_open<true>();
    margin_at_small_open<false>();
    closing_call_before_stop_at_shared_open();
    only_the_uncovered_day_uses_its_range();
    daily_low_alone_cannot_cover_short();
    hourly_low_then_high_stops_short();
    hourly_high_before_short_cannot_stop_it();
    daily_prefix_then_hourly_stops();
    rebuilt_days_match_minutes_alone();
    return failures ? 1 : 0;
}
