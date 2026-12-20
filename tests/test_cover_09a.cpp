// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
using Bars = std::vector<Bar>;
using Time = std::int64_t;

constexpr Time start = 1'743'379'200'000LL;
constexpr Time minute = 60'000;
constexpr Time hour = 60 * minute;
constexpr Time day = 24 * hour;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

Bar flat(Time offset, double price = 100) {
    return {price, price, price, price, 1, start + offset};
}

Bar range(Time hours, double price = 100) {
    return {price, price + 1, price - 1, price, 100, start + hours * hour};
}

Bar quarter(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 100, start + index * 15 * minute};
}

template<class Actual, class Expected>
void expect(const std::string& field, const Actual& actual, const Expected& expected) {
    if (actual == expected) return;
    std::ostringstream message;
    message.precision(17);
    message << field << ": expected " << expected << ", got " << actual;
    throw std::runtime_error(message.str());
}

struct Entry {
    int open;
    int close;
    std::string name;
    double units = absent;
    bool opposite = false;
};

struct Script : Host {
    bool buy;
    std::vector<Entry> entries;
    int close_all = -1;
    int observe = -1;
    double observed = absent;
    std::function<void(Host&, int)> before_orders;

    Script(bool buy, bool at_close, int lots = 1, double capital = 1'000'000, double fee = 0,
           double margin = 100)
        : buy(buy) {
        source::PineStrategyConfig config{};
        config.process_orders_on_close = at_close;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = lots;
        config.margin_long = config.margin_short = margin;
        if (fee) {
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = fee;
        }
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == observe) observed = live_position_size();
        if (before_orders) before_orders(*this, i);
        for (const auto& entry : entries) {
            if (i == entry.open)
                strategy_entry(entry.name, buy != entry.opposite, absent, absent, entry.units);
            if (i == entry.close) strategy_close(entry.name);
        }
        if (i == close_all) strategy_close_all();
    }

    void play(const Bars& bars, const char* interval = nullptr) {
        const int count = static_cast<int>(bars.size());
        if (interval) run(bars.data(), count, interval, interval);
        else run(bars.data(), count);
        if (last_run_status() || !last_error().empty() || script_bars_processed() != count)
            throw std::runtime_error("NOT COMPARED status " + std::to_string(last_run_status())
                + "/0, error '" + last_error() + "'/'', bars "
                + std::to_string(script_bars_processed()) + "/" + std::to_string(count));
    }

    void closed(std::size_t count) const {
        expect("NOT COMPARED closed trades", closed_trade_count(), count);
    }

    Trade row(std::size_t i, const std::string& name) const {
        if (closed_trade_count() <= i)
            throw std::runtime_error("NOT COMPARED expected at least " + std::to_string(i + 1)
                + " closed trades, got " + std::to_string(closed_trade_count()));
        const Trade trade = closed_trade(i);
        expect("entry " + std::to_string(i), trade.entry_id, name);
        expect(name + " long", trade.is_long, buy);
        return trade;
    }

    void flat_finish() const {
        expect("final position", live_position_size(), 0.0);
    }
};

void direction_lock(bool buy) {
    Script s(buy, true, 4, 1000);
    s.set_pine_risk_direction(buy ? 1 : -1);
    s.before_orders = [](Host& h, int i) {
        if (i != 0) return;
        h.strategy_entry("Long", true, absent, absent, 1);
        h.strategy_entry("Short", false, absent, absent, 1);
    };
    s.close_all = 1;
    s.play({flat(0), flat(minute)});
    s.closed(1);
    expect("allowed units", s.row(0, buy ? "Long" : "Short").qty, 1);
    s.flat_finish();
}

void closing_drawdown() {
    Script s(true, true, 8, 1000);
    s.set_pine_risk_max_drawdown(5, false);
    s.entries = {{0, -1, "D0", 1}, {1, -1, "D1", 1}, {2, -1, "D2", 1},
                 {3, -1, "D3", 1}, {5, -1, "D4", 1}};
    s.close_all = 4;
    s.play({flat(0), {110, 110, 90, 90, 1, start + minute},
            {80, 80, 70, 75, 1, start + 2 * minute},
            {70, 70, 60, 65, 1, start + 3 * minute},
            flat(4 * minute, 60), flat(5 * minute, 60)});
    s.closed(4);
    s.flat_finish();
    expect("remaining lots", s.physical_position().lot_count, std::size_t{0});
}

void path_loss() {
    Script s(true, true, 8, 1000, 0, 0);
    s.set_pine_risk_max_intraday_loss(5, false);
    s.entries = {{0, -1, "first", 1}, {2, -1, "blocked", 1}, {3, -1, "tomorrow", 1}};
    s.close_all = 4;
    s.play({flat(0), {100, 101, 90, 92, 1, start + minute},
            {92, 94, 91, 93, 1, start + 2 * minute}, flat(day), flat(day + minute)});
    s.closed(2);
    const Trade first = s.row(0, "first");
    expect("first entry", first.entry_price, 100);
    expect("first exit", first.exit_price, 90);
    expect("first exit time", first.exit_time, start + minute);
    const Trade next = s.row(1, "tomorrow");
    expect("next units", next.qty, 1);
    expect("next comment", next.exit_comment, "Close position order");
    s.flat_finish();
}

void two_losing_days() {
    Script s(true, true, 4, 1000, 0, 0);
    s.set_pine_risk_max_cons_loss_days(2);
    s.entries = {{0, -1, "loss0", 1}, {2, -1, "loss2", 1}, {4, -1, "loss4", 1}};
    s.before_orders = [](Host& h, int i) {
        if (i == 1 || i == 3 || i == 5) h.strategy_close_all();
    };
    s.play({flat(0), flat(minute, 90), flat(day), flat(day + minute, 90),
            flat(2 * day), flat(2 * day + minute, 90)});
    s.closed(2);
    expect("first loss", s.row(0, "loss0").pnl, -10);
    expect("second loss", s.row(1, "loss2").pnl, -10);
    s.flat_finish();
    expect("remaining lots", s.physical_position().lot_count, std::size_t{0});
}

void stop_loss(bool buy, bool quiet) {
    Script s(buy, false, 4);
    s.entries = {{0, -1, "IL_1", 100}, {4, -1, "IL_2", 1}};
    s.before_orders = [buy](Host& h, int i) {
        h.set_pine_risk_max_intraday_loss(2500, false);
        if (i == 1) h.strategy_exit("X1", "IL_1", absent, buy ? 2374 : 2426);
    };
    s.play({
        quarter(0, 2400, 2400, 2400, 2400),
        buy ? quarter(1, 2400, 2400, 2376, 2376) : quarter(1, 2400, 2424, 2400, 2424),
        buy ? quarter(2, 2376, 2376, 2370, 2372) : quarter(2, 2424, 2430, 2424, 2428),
        quarter(3, 2426, 2426, 2426, 2426),
        quarter(4, 2426, 2426, 2426, 2426),
        quiet ? quarter(5, 2426, 2426, 2426, 2426) : quarter(5, 2426, 2426, 2422, 2424),
        quarter(6, 2422, 2422, 2420, 2420),
        quarter(7, 2420, 2420, 2420, 2420)
    });
    const Trade first = s.row(0, "IL_1");
    expect("stop name", first.exit_id, "X1");
    expect("stop result", first.pnl, -2600);
    s.flat_finish();
}

void limit_before_loss() {
    Script s(true, false, 1, 1'000'000, 0, 0);
    s.entries = {{0, -1, "first", 1}};
    s.before_orders = [](Host& h, int i) {
        h.set_pine_risk_max_intraday_loss(5, false);
        if (i == 1) h.strategy_exit("script_exit", "first", 101, absent);
    };
    s.play({flat(0), flat(minute), {100, 102, 90, 100, 1, start + 2 * minute}});
    s.closed(1);
    const Trade trade = s.row(0, "first");
    expect("limit exit", trade.exit_id, "script_exit");
    expect("limit time", trade.exit_time, start + 2 * minute);
    expect("limit comment", trade.exit_comment, "script_exit");
    s.flat_finish();
}

void third_fill(bool buy) {
    Script s(buy, false, 4);
    s.before_orders = [](Host& h, int) { h.set_pine_risk_max_intraday_filled_orders(3); };
    s.entries = {{0, 4, "FO_1"}, {8, -1, "FO_2"}, {12, -1, "FO_3"}};
    const Bars bars = {
        quarter(0, 2400, 2400, 2400, 2400),
        quarter(1, 2400, 2402, 2398, 2401),
        quarter(2, 2401, 2403, 2400, 2402),
        quarter(3, 2402, 2406, 2401, 2405),
        quarter(4, 2405, 2409, 2404, 2408),
        quarter(5, 2410, 2412, 2409, 2411),
        quarter(6, 2411, 2414, 2410, 2413),
        quarter(7, 2413, 2416, 2412, 2415),
        quarter(8, 2415, 2419, 2414, 2418),
        quarter(9, 2420, 2424, 2416, 2422),
        quarter(10, 2422, 2425, 2420, 2423),
        quarter(11, 2423, 2426, 2421, 2425),
        quarter(12, 2425, 2429, 2424, 2428),
        quarter(13, 2430, 2434, 2428, 2432),
        quarter(14, 2432, 2436, 2430, 2435)
    };
    s.play(bars);
    s.closed(2);
    const Trade first = s.row(0, "FO_1");
    expect("first entry time", first.entry_time, bars[1].timestamp);
    expect("first exit time", first.exit_time, bars[5].timestamp);
    const Trade second = s.row(1, "FO_2");
    expect("second entry time", second.entry_time, bars[9].timestamp);
    expect("second exit time", second.exit_time, bars[9].timestamp);
    expect("second entry price", second.entry_price, 2420);
    expect("second exit price", second.exit_price, 2420);
    s.flat_finish();
}

void opening_close_all() {
    Script s(true, false);
    s.set_syminfo_session("24x7");
    s.set_chart_timezone("UTC");
    s.before_orders = [](Host& h, int) { h.set_pine_risk_max_intraday_filled_orders(2); };
    s.entries = {{0, -1, "first"}, {2, -1, "blocked"}, {4, 5, "next_day"}};
    s.close_all = 1;
    const Bars bars = {flat(0), flat(minute), flat(2 * minute), flat(3 * minute),
                       flat(day), flat(day + minute), flat(day + 2 * minute)};
    s.play(bars);
    s.closed(2);
    const Trade first = s.row(0, "first");
    expect("first entry time", first.entry_time, bars[1].timestamp);
    expect("first exit time", first.exit_time, bars[2].timestamp);
    expect("first exit comment", first.exit_comment, "Close position order");
    const Trade next = s.row(1, "next_day");
    expect("next entry time", next.entry_time, bars[5].timestamp);
    expect("next exit time", next.exit_time, bars[6].timestamp);
    s.flat_finish();
}

struct LossDays final : Script {
    explicit LossDays(bool buy) : Script(buy, false, 4) {
        before_orders = [](Host& h, int) { h.set_pine_risk_max_cons_loss_days(2); };
    }
};

void second_day(bool buy) {
    const double adverse = buy ? 90 : 110;
    LossDays s(buy);
    s.entries = {{0, 1, "CL_D1"}, {3, 4, "CL_D2A"}, {5, 6, "CL_D2B"},
                 {7, -1, "CL_D3_OPEN"}, {8, -1, "CL_D3"}};
    s.close_all = 9;
    s.play({range(0), range(1), range(2, adverse), range(24), range(25),
            range(26, adverse), range(28), range(30, adverse), range(48),
            range(49), range(50, adverse)});
    s.closed(3);
    expect("day one", s.row(0, "CL_D1").pnl, -10);
    expect("first on day two", s.row(1, "CL_D2A").pnl, -10);
    expect("second on day two", s.row(2, "CL_D2B").pnl, -10);
}

void net_day(bool buy, bool positive) {
    const double sign = buy ? 1 : -1;
    const double adverse = 100 - sign * 10;
    const double win = 100 + sign * (positive ? 30 : 5);
    LossDays s(buy);
    s.entries = {{0, 1, "D1_L1"}, {2, 3, "D1_W"}, {4, 5, "D1_L2"},
                 {7, 8, "D2_L"}, {10, 11, "D3_E"}};
    s.play({range(0), range(1), range(2, adverse), range(3), range(4, win),
            range(5), range(6, adverse), range(24), range(25), range(26, adverse),
            range(48), range(49), range(50, 100 + 5 * sign)});
    s.closed(positive ? 5 : 4);
    expect("opening loss", s.row(0, "D1_L1").pnl, -10);
    expect("middle win", s.row(1, "D1_W").pnl, positive ? 30 : 5);
    expect("last loss", s.row(2, "D1_L2").pnl, -10);
    expect("next loss", s.row(3, "D2_L").pnl, -10);
    if (positive) expect("third day", s.row(4, "D3_E").pnl, 5);
    s.flat_finish();
}

void idle_days(bool buy) {
    LossDays s(buy);
    s.set_chart_timezone("UTC");
    Bars bars;
    for (int n = 1; n <= 9; ++n) {
        const int i = static_cast<int>(bars.size());
        const int at = (n - 1) * 24;
        bars.push_back(range(at));
        if (n == 2 || n == 4 || n == 6) continue;
        s.entries.push_back({i, i + 1, "D" + std::to_string(n)});
        bars.push_back(range(at + 1));
        bars.push_back(range(at + 2, buy ? 90 : 110));
    }
    s.play(bars);
    s.closed(5);
    const char* const names[] = {"D1", "D3", "D5", "D7", "D8"};
    for (std::size_t i = 0; i < 5; ++i)
        expect(names[i], s.row(i, names[i]).pnl, -10);
    s.flat_finish();
}

struct Session final : Script {
    Session(bool buy, const char* hours, const char* chart, bool at_close = true,
            double fee = 0, const char* zone = "America/New_York")
        : Script(buy, at_close, 1, 1'000'000, fee, 0) {
        set_syminfo_session(hours);
        set_syminfo_timezone(zone);
        set_chart_timezone(chart);
    }
};

void timed_block(bool buy, int attempt, const char* chart) {
    Session s(buy, "1700-1700", chart);
    s.set_pine_risk_max_intraday_loss(5, false);
    s.entries = {{0, -1, "first"}, {2, 3, "blocked"}, {4, 5, "next"}};
    s.observe = 3;
    const Bars bars = {flat(22 * hour), flat(23 * hour, buy ? 90 : 110),
                       flat(attempt * hour), flat((attempt + 1) * hour),
                       flat(46 * hour), flat(47 * hour, buy ? 102 : 98)};
    s.play(bars, "60");
    s.closed(2);
    expect("after blocked call", s.observed, 0);
    const Trade first = s.row(0, "first");
    expect("first loss", first.pnl, -10);
    expect("loss time", first.exit_time, bars[1].timestamp);
    const Trade next = s.row(1, "next");
    expect("next gain", next.pnl, 2);
    expect("next entry", next.entry_time, bars[4].timestamp);
    s.flat_finish();
}

void adjacent_sessions(bool buy) {
    const double adverse = buy ? 90 : 110;
    Session s(buy, "1700-1700", "UTC");
    s.set_pine_risk_max_cons_loss_days(2);
    s.entries = {{0, 1, "A"}, {5, 6, "B"}, {7, 8, "C"}};
    s.observe = 8;
    const Bars bars = {flat(22 * hour), flat(23 * hour, adverse), flat(24 * hour),
                       flat(45 * hour), flat(48 * hour), flat(49 * hour),
                       flat(50 * hour, adverse), flat(73 * hour), flat(74 * hour, adverse)};
    s.play(bars, "60");
    s.closed(2);
    expect("after third attempt", s.observed, 0);
    const Trade first = s.row(0, "A");
    const Trade second = s.row(1, "B");
    expect("first loss", first.pnl, -10);
    expect("second loss", second.pnl, -10);
    expect("first exit", first.exit_time, bars[1].timestamp);
    expect("second exit", second.exit_time, bars[6].timestamp);
    s.flat_finish();
}

enum class Split { Separate, Unset, Restore, Unknown };

void split_losses(bool buy, Split mode) {
    const double adverse = buy ? 90 : 110;
    Session s(buy, "1500-0500,0845-1345", "Asia/Taipei", true, 0, "Asia/Taipei");
    if (mode == Split::Separate || mode == Split::Restore)
        s.set_syminfo_string("session_legs", "leg");
    if (mode == Split::Restore) s.set_syminfo_string("session_legs", "day");
    if (mode == Split::Unknown) s.set_syminfo_string("session_legs", "legs");
    s.set_pine_risk_max_cons_loss_days(2);
    s.entries = {{0, 1, "N1"}, {2, 3, "D1"}, {4, 5, "N2"}};
    const Bars bars = {flat(7 * hour), flat(8 * hour, adverse), flat(day + 45 * minute),
                       flat(25 * hour + 45 * minute, adverse), flat(31 * hour), flat(32 * hour)};
    s.play(bars, "60");
    const Trade night = s.row(0, "N1");
    const Trade morning = s.row(1, "D1");
    expect("night loss", night.pnl, -10);
    expect("morning loss", morning.pnl, -10);
    expect("night exit", night.exit_time, bars[1].timestamp);
    expect("morning exit", morning.exit_time, bars[3].timestamp);
    s.flat_finish();
}

void timed_fees(bool buy, bool at_close) {
    Session s(buy, "1700-1700", "UTC", at_close, 3);
    s.set_pine_risk_max_intraday_loss(5, false);
    const Bar movement{100, 101, 99, 100, 1, start + 26 * hour};
    const Bar gain = flat((at_close ? 47 : 48) * hour, buy ? 110 : 90);
    Bars bars;
    if (at_close) {
        bars = {flat(22 * hour), flat(23 * hour), flat(25 * hour), movement,
                flat(27 * hour), flat(46 * hour), gain};
        s.entries = {{0, 1, "first"}, {2, 4, "capped"}, {5, 6, "next"}};
    } else {
        bars = {flat(21 * hour), flat(22 * hour), flat(23 * hour), flat(25 * hour),
                movement, flat(46 * hour), flat(47 * hour), gain};
        s.entries = {{0, 1, "first"}, {3, 4, "capped"}, {5, 6, "next"}};
    }
    s.play(bars, at_close ? "15" : "60");
    s.closed(3);
    const Trade first = s.row(0, "first");
    expect("first fees", first.pnl, -6);
    expect("first comment", first.exit_comment, "Close entry(s) order first");
    expect("first exit", first.exit_time, bars[at_close ? 1 : 2].timestamp);
    const Trade capped = s.row(1, "capped");
    expect("capped entry", capped.entry_time, bars[at_close ? 2 : 4].timestamp);
    expect("capped exit", capped.exit_time, bars[at_close ? 3 : 4].timestamp);
    const Trade next = s.row(2, "next");
    expect("next entry", next.entry_time, bars[at_close ? 5 : 6].timestamp);
    expect("next profit", next.pnl, 4);
    s.flat_finish();
}

Bars local_hours(bool buy) {
    return {flat(12 * hour), flat(13 * hour), flat(14 * hour), flat(26 * hour),
            {100, 101, 99, 100, 1, start + 27 * hour}, flat(28 * hour),
            flat(29 * hour), flat(30 * hour, buy ? 110 : 90)};
}

void continuous_fees(bool buy, bool local) {
    Session s(buy, "24x7", local ? "Asia/Tokyo" : "UTC+8", false, 3,
              local ? "America/New_York" : "UTC");
    s.set_pine_risk_max_intraday_loss(5, false);
    s.entries = {{0, 1, "first"}, {3, 4, local ? "before" : "capped"},
                 {5, 6, local ? "after" : "next"}};
    const Bars bars = local ? local_hours(buy) : Bars{
        flat(0), flat(hour), flat(2 * hour), flat(16 * hour),
        {100, 101, 99, 100, 1, start + 17 * hour}, flat(day),
        flat(25 * hour), flat(26 * hour, buy ? 110 : 90)
    };
    s.play(bars, "60");
    s.closed(3);
    const Trade first = s.row(0, "first");
    expect("first fees", first.pnl, -6);
    expect("first comment", first.exit_comment, "Close entry(s) order first");
    expect("first exit", first.exit_time, bars[2].timestamp);
    const Trade middle = s.row(1, local ? "before" : "capped");
    expect("middle entry", middle.entry_time, bars[4].timestamp);
    const Trade last = s.row(2, local ? "after" : "next");
    expect("last entry", last.entry_time, bars[6].timestamp);
    s.flat_finish();
}

void continuous_streak(bool buy) {
    Session s(buy, "24x7", "Asia/Tokyo", true, 3);
    s.set_pine_risk_max_cons_loss_days(1);
    s.entries = {{0, 1, "first"}, {3, 4, "before"}, {5, 6, "after"}};
    s.play(local_hours(buy), "60");
    expect("first loss", s.row(0, "first").pnl, -6);
    s.flat_finish();
}

void continuous_fills(bool buy) {
    Session s(buy, "24x7", "Asia/Tokyo");
    s.set_pine_risk_max_intraday_filled_orders(2);
    s.entries = {{0, 1, "first"}, {3, 4, "before"}, {5, 6, "after"}};
    const Bars bars = local_hours(buy);
    s.play(bars, "60");
    s.closed(2);
    expect("second fill", s.row(0, "first").exit_time, bars[1].timestamp);
    s.flat_finish();
}

void remaining_room(bool buy, bool full) {
    Script s(buy, false, 4);
    s.before_orders = [](Host& h, int) { h.set_pine_risk_max_position_size(3); };
    if (full) s.entries = {{0, -1, "PS_FULL", 3}, {1, -1, "PS_OVER", 2}};
    else s.entries = {{0, -1, "PS_1", 2}, {1, -1, "PS_2", 3}};
    s.observe = 2;
    s.close_all = 2;
    s.play({range(0), range(1), range(2), range(3)});
    s.closed(full ? 1 : 2);
    expect("after addition", s.observed, buy ? 3 : -3);
    if (full) {
        expect("full lot", s.row(0, "PS_FULL").qty, 3);
    } else {
        expect("first lot", s.row(0, "PS_1").qty, 2);
        expect("addition", s.row(1, "PS_2").qty, 1);
    }
    s.flat_finish();
}

void opposite_pair() {
    Script s(true, true, 0);
    s.before_orders = [](Host& h, int) { h.set_pine_risk_max_position_size(10); };
    s.entries = {{0, -1, "S", 1, true}, {0, -1, "L", 2}};
    s.observe = 1;
    s.close_all = 1;
    s.play({range(0), range(1)});
    s.closed(2);
    expect("after pair", s.observed, 2);
    const Trade first = s.row(0, "L");
    expect("first sale", first.exit_id, "S");
    expect("units sold first", first.qty, 1);
    expect("remaining units sold", s.row(1, "L").qty, 2);
    s.flat_finish();
}

enum class Opening { Together, Later, Single, Turn, Default };

void open_caps(bool buy, Opening orders) {
    Session s(buy, "24x7", "UTC", false);
    source::StrategyOverrides settings{};
    settings.pyramiding = 2;
    settings.default_qty_type = static_cast<int>(QtyType::FIXED);
    settings.default_qty_value = 5;
    s.set_strategy_override(settings);
    s.set_pine_risk_max_position_size(3);
    const bool turn = orders == Opening::Turn;
    const bool use_default = orders == Opening::Default;
    const bool add = orders == Opening::Together || orders == Opening::Later;
    s.entries = {{0, -1, "first", use_default ? absent : 2}};
    if (turn) s.entries.push_back({1, -1, "reverse", 5, true});
    if (add) s.entries.push_back({orders == Opening::Together ? 0 : 1, -1, "add", 2});
    s.observe = turn || orders == Opening::Later ? 1 : 0;
    const Bars bars = {flat(0, 1), flat(hour, 1), flat(2 * hour, 1)};
    s.play(bars, "60");

    const double sign = buy ? 1 : -1;
    s.closed(turn ? 1 : 0);
    expect("before fill", s.observed, turn || orders == Opening::Later ? 2 * sign : 0);
    if (turn) {
        const Trade first = s.row(0, "first");
        expect("units closed on turn", first.qty, 2);
        expect("turn time", first.exit_time, bars[2].timestamp);
    }
    const double first_units = turn ? -3 : (use_default ? 3 : 2);
    expect("final position", s.live_position_size(), sign * (add ? 3 : first_units));
    const auto lots = s.native_open_lots(absent);
    const std::size_t count = add ? 2 : 1;
    expect("NOT COMPARED open lots", lots.size(), count);
    expect("first label", lots[0].entry_label, turn ? "reverse" : "first");
    expect("first fill time", lots[0].entry_time_ms, bars[turn ? 2 : 1].timestamp);
    expect("first size", lots[0].signed_units, sign * first_units);
    if (add) {
        expect("add label", lots[1].entry_label, "add");
        expect("add time", lots[1].entry_time_ms, bars[orders == Opening::Together ? 1 : 2].timestamp);
        expect("add size", lots[1].signed_units, sign);
    }
}

// Measured on TradingView (2026-12-20, owned scripts): a margin call found after the day's last
// fill waits for the next open. The losing-days limit reached at the same day's end doesn't
// remove it. The call trades first, then the limit trades every unit held at the day's end, so
// the call's units end up on the other side and stay there: the run takes no more orders. Out
// of the limit's reach, the script's own close leaves nothing. Prices and sizes are synthetic.
void losing_day_with_margin_call(bool buy, int days) {
    Script s(buy, true, 9, 10000);
    source::StrategyOverrides settings{};
    settings.commission_type = static_cast<int>(CommissionType::PERCENT);
    settings.commission_value = 10;
    s.set_strategy_override(settings);
    s.set_syminfo_session("24x7");
    s.set_syminfo_timezone("UTC");
    s.set_chart_timezone("UTC");
    s.set_syminfo_metadata("qty_step", 1);
    s.set_pine_risk_max_cons_loss_days(days);
    s.entries = {{1, -1, "A", 5000}, {2, -1, "B", 4405}};
    s.close_all = 3;
    s.observe = 4;
    const Bars bars = {flat(23 * hour, 1), flat(46 * hour, 1), flat(47 * hour, 1),
                       flat(48 * hour, 1), flat(49 * hour, 1)};
    s.play(bars, "60");
    // Both fees leave 9059.5 for 9405 units: 345.5 is missing, and 4 * 345 units are called.
    s.closed(3);
    const bool reached = days == 1;
    const char* const names[] = {"A", "A", "B"};
    const int units[] = {1380, 3620, 4405};
    for (std::size_t i = 0; i < 3; ++i) {
        const Trade trade = s.row(i, names[i]);
        const std::string at = "trade " + std::to_string(i);
        expect(at + " units", trade.qty, units[i]);
        expect(at + " exit", trade.exit_time, bars[3].timestamp);
        if (i == 0) expect(at + " comment", trade.exit_comment, "Margin call");
        else if (reached)
            expect(at + " comment", trade.exit_comment, "Close Position (Max consecutive loss days)");
    }
    const double left = reached ? (buy ? -1380 : 1380) : 0;
    expect("after the script's close", s.observed, left);
    expect("final position", s.live_position_size(), left);
}

void last_win(bool buy) {
    Session s(buy, "24x7", "UTC", true, 0, "UTC");
    s.set_pine_risk_max_cons_loss_days(1);
    s.entries = {{0, 1, "loss"}, {2, 3, "win"}, {4, 5, "day_two"}, {6, 7, "day_three"}};
    s.observe = 5;
    const Bars bars = {flat(8 * hour), flat(9 * hour, buy ? 90 : 110),
                       flat(10 * hour), flat(11 * hour, buy ? 104 : 96),
                       flat(32 * hour), flat(33 * hour), flat(56 * hour), flat(57 * hour)};
    s.play(bars, "60");
    s.closed(2);
    const Trade loss = s.row(0, "loss");
    const Trade win = s.row(1, "win");
    expect("loss time", loss.exit_time, bars[1].timestamp);
    expect("win time", win.exit_time, bars[3].timestamp);
    expect("loss", loss.pnl, -10);
    expect("win", win.pnl, 4);
    expect("after blocked attempt", s.observed, 0);
    s.flat_finish();
}

void first_breach(bool buy, bool percent, bool adverse_first) {
    Session s(buy, "24x7", "UTC", true, 0, "UTC");
    source::StrategyOverrides settings{};
    settings.initial_capital = 1000;
    s.set_strategy_override(settings);
    s.set_pine_risk_max_intraday_loss(percent ? 0.5 : 5, percent);
    s.entries = {{0, -1, "held"}, {3, -1, "later"}};
    s.observe = 1;
    const double sign = buy ? 1 : -1;
    const double adverse = 100 - 10 * sign;
    const double favorable = 100 + (adverse_first ? 12 : 2) * sign;
    const Bars bars = {flat(0), {100, 101, 99, 100, 1, start + hour},
                       {100, buy ? favorable : adverse, buy ? adverse : favorable,
                        100, 1, start + 2 * hour},
                       flat(3 * hour), flat(4 * hour)};
    s.play(bars, "60");
    s.closed(1);
    expect("held units", s.observed, sign);
    const Trade trade = s.row(0, "held");
    expect("breach time", trade.exit_time, bars[2].timestamp);
    expect("breach price", trade.exit_price, buy ? 90 : 110);
    s.flat_finish();
}

void following_year(bool buy, const char* zone) {
    constexpr Time later = 40 * day + 12 * hour;
    constexpr Time earlier = later - 365 * day;
    Session s(buy, "24x7", "UTC", true, 0, zone);
    s.set_pine_risk_max_intraday_loss(5, false);
    s.entries = {{0, -1, "first"}, {2, 3, "blocked"}, {4, 5, "next_year"}};
    s.observe = 3;
    const Bars bars = {flat(earlier), flat(earlier + hour, buy ? 90 : 110),
                       flat(earlier + 2 * hour), flat(earlier + 3 * hour),
                       flat(later), flat(later + hour, buy ? 102 : 98)};
    s.play(bars, "60");
    s.closed(2);
    expect("after blocked call", s.observed, 0);
    expect("first exit", s.row(0, "first").exit_time, bars[1].timestamp);
    const Trade next = s.row(1, "next_year");
    expect("later entry", next.entry_time, bars[4].timestamp);
    expect("later exit", next.exit_time, bars[5].timestamp);
    s.flat_finish();
}

void idle_regular_sessions(bool buy) {
    Session s(buy, "0900-1600", "UTC", true, 0, "UTC");
    s.set_pine_risk_max_cons_loss_days(2);
    s.entries = {{0, 1, "first"}, {4, 5, "after_empty"}, {6, 7, "next"}};
    const double adverse = buy ? 90 : 110;
    const Bars bars = {flat(9 * hour), flat(10 * hour, adverse), flat(33 * hour),
                       flat(57 * hour), flat(81 * hour), flat(82 * hour, adverse),
                       flat(105 * hour), flat(106 * hour, adverse)};
    s.play(bars, "60");
    s.closed(3);
    const char* const names[] = {"first", "after_empty", "next"};
    const int exits[] = {1, 5, 7};
    for (std::size_t i = 0; i < 3; ++i) {
        const Trade trade = s.row(i, names[i]);
        expect(trade.entry_id + " result", trade.pnl, -10);
        expect(trade.entry_id + " exit", trade.exit_time, bars[exits[i]].timestamp);
    }
    s.flat_finish();
}

void timed_open(bool buy) {
    Session s(buy, "1700-1700", "UTC", false);
    s.set_pine_risk_max_intraday_loss(5, false);
    s.entries = {{0, -1, "first"}, {3, 4, "blocked"}, {6, 7, "next"}};
    s.observe = 4;
    const Bars bars = {flat(21 * hour), flat(22 * hour), flat(23 * hour, buy ? 90 : 110),
                       flat(25 * hour), flat(26 * hour), flat(27 * hour),
                       flat(46 * hour), flat(47 * hour), flat(48 * hour, buy ? 102 : 98)};
    s.play(bars, "60");
    s.closed(2);
    expect("after blocked call", s.observed, 0);
    const Trade first = s.row(0, "first");
    expect("first entry", first.entry_time, bars[1].timestamp);
    expect("first exit", first.exit_time, bars[2].timestamp);
    const Trade next = s.row(1, "next");
    expect("next entry", next.entry_time, bars[7].timestamp);
    expect("next exit", next.exit_time, bars[8].timestamp);
    s.flat_finish();
}

void rounded_extreme(bool buy) {
    constexpr double tick = 0.01;
    Session s(buy, "24x7", "UTC", true, 0, "UTC");
    s.set_syminfo_mintick(tick);
    s.set_pine_risk_max_intraday_loss(5, false);
    s.entries = {{0, -1, "target"}};
    const double high = buy ? 100 : 106 + 0.3 * tick;
    const double low = buy ? 94 - 0.3 * tick : 100;
    s.play({flat(0), {100, high, low, 100, 1, start + minute}});
    s.closed(1);
    const Trade trade = s.row(0, "target");
    expect("exit time", trade.exit_time, start + minute);
    expect("rounded price", trade.exit_price, buy ? 94 : 106);
}

bool check(const std::string& name, const std::function<void()>& run) {
    try {
        run();
        std::cout << "PASS " << name << '\n';
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        return false;
    }
}

template<class Function, class... Args>
bool both(const std::string& name, Function run, Args... args) {
    bool ok = check(name + " long", [&] { run(true, args...); });
    ok &= check(name + " short", [&] { run(false, args...); });
    return ok;
}
} // namespace

int main() {
    bool ok = both("direction lock", direction_lock);
    ok &= check("drawdown at closing fills", closing_drawdown);
    ok &= check("path loss and reset", path_loss);
    ok &= check("two losing days", two_losing_days);
    ok &= both("stop before a moving bar", stop_loss, false);
    ok &= check("limit before loss", limit_before_loss);
    ok &= check("stop before a flat bar", [] { stop_loss(true, true); });
    ok &= both("third fill closes the new lot", third_fill);
    ok &= check("opening close all counts", opening_close_all);
    ok &= both("two trades on the second losing day", second_day);
    ok &= both("net win ending with a loss", net_day, true);
    ok &= both("net loss ending with a loss", net_day, false);
    ok &= both("idle days reset the streak", idle_days);
    ok &= both("timed block after chart midnight", timed_block, 25, "UTC");
    ok &= both("timed block after both midnights", timed_block, 29, "UTC");
    ok &= both("timed block with clocks aligned", timed_block, 29, "America/New_York");
    ok &= both("timed fees at the open", timed_fees, false);
    ok &= both("adjacent timed losses", adjacent_sessions);
    ok &= both("split losses with separate legs", split_losses, Split::Separate);
    ok &= both("split losses without a setting", split_losses, Split::Unset);
    ok &= both("split losses after switching back", split_losses, Split::Restore);
    ok &= both("split losses with an unknown setting", split_losses, Split::Unknown);
    ok &= both("continuous fees across chart midnight", continuous_fees, false);
    ok &= both("continuous fees across local midnight", continuous_fees, true);
    ok &= both("continuous losing day", continuous_streak);
    ok &= both("continuous fill count", continuous_fills);
    ok &= both("one unit of room", remaining_room, false);
    ok &= both("no room left", remaining_room, true);
    ok &= check("opposite orders at one close", opposite_pair);
    ok &= both("timed fees at the close", timed_fees, true);
    ok &= both("same bar addition", open_caps, Opening::Together);
    ok &= both("later addition", open_caps, Opening::Later);
    ok &= both("single opening", open_caps, Opening::Single);
    ok &= both("turn with a cap", open_caps, Opening::Turn);
    ok &= both("default size with a cap", open_caps, Opening::Default);
    ok &= both("losing day with a waiting margin call", losing_day_with_margin_call, 1);
    ok &= both("waiting margin call within the limit", losing_day_with_margin_call, 3);
    ok &= both("net loss ending with a win", last_win);
    ok &= both("cash loss at second extreme", first_breach, false, false);
    ok &= both("cash loss at first extreme", first_breach, false, true);
    ok &= both("percentage loss at second extreme", first_breach, true, false);
    ok &= both("percentage loss at first extreme", first_breach, true, true);
    ok &= both("following year with aligned clocks", following_year, "UTC");
    ok &= both("following year with offset clocks", following_year, "Etc/GMT+4");
    ok &= both("idle regular sessions", idle_regular_sessions);
    ok &= both("timed block at the next open", timed_open);
    ok &= check("short high rounds down", [] { rounded_extreme(false); });
    ok &= check("long low rounds up", [] { rounded_extreme(true); });
    return ok ? 0 : 1;
}
