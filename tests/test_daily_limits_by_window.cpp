#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr char split[] = "1500-0500,0845-1345";
constexpr char joined[] = "0930-1130E0925-1131S1300-1500E1300-1501";
constexpr int day = 24 * 60;
constexpr int night = 15 * 60, morning = 8 * 60 + 45;
constexpr int before_break = 9 * 60 + 30, afternoon = 13 * 60;

enum Action { Wait, Buy, Sell };
struct RoundTrip {
    int entry, exit;
    double pnl;
};
struct Reading {
    std::int64_t time;
    bool first, last, change;
};

struct Chart final : source::PineStrategyHost {
    std::vector<Bar> bars;
    std::vector<Action> calls;
    std::vector<Reading> seen;

    explicit Chart(const char* session) {
        source::PineStrategyConfig cfg{};
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.commission_value = 0;
        cfg.slippage = 0;
        cfg.process_orders_on_close = false;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
    }

    void add(int minute, double price, Action call = Wait) {
        constexpr std::int64_t monday = 978'912'000'000LL;
        bars.push_back({price, price, price, price, 10, monday + minute * 60'000LL});
        calls.push_back(call);
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        seen.push_back({bar.timestamp, session_isfirstbar_, session_islastbar_,
                        tf_change(prev_bar_timestamp_, bar.timestamp, "D",
                                  syminfo_.timezone, syminfo_.session)});
        if (calls.at(i) == Buy) strategy_entry(std::to_string(i), true);
        if (calls.at(i) == Sell) strategy_close_all();
    }

    bool play(const char* row) {
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        if (last_run_status() || !last_error().empty() || bars.empty() || seen.size() != bars.size()) {
            std::cerr << "NOT COMPARED " << row << ": expected status 0, no error, "
                      << bars.size() << " bars; got " << last_run_status() << ", '"
                      << last_error() << "', " << seen.size() << " bars\n";
            return false;
        }
        for (std::size_t i = 0; i < bars.size(); ++i) {
            if (seen[i].time == bars[i].timestamp) continue;
            std::cerr << "NOT COMPARED " << row << " bar " << i << ": expected "
                      << bars[i].timestamp << ", got " << seen[i].time << '\n';
            return false;
        }
        return true;
    }

    bool trades(const char* row, std::initializer_list<RoundTrip> expected) {
        if (closed_trade_count() != expected.size()) {
            std::cerr << "FAIL " << row << ": expected " << expected.size()
                      << " trades, got " << closed_trade_count() << "; fills NOT COMPARED\n";
            return false;
        }
        std::size_t i = 0;
        for (const auto& want : expected) {
            const Trade actual = closed_trade(i++);
            const auto id = std::to_string(want.entry - 1);
            if (actual.entry_id == id && actual.is_long && actual.qty == 1
                && actual.entry_bar_index == want.entry && actual.exit_bar_index == want.exit
                && actual.entry_time == bars[want.entry].timestamp
                && actual.exit_time == bars[want.exit].timestamp
                && actual.pnl == want.pnl) continue;
            std::cerr << "FAIL " << row << " trade " << i << ": expected call " << id
                      << ", +1 on bars " << want.entry << '/' << want.exit << " at "
                      << bars[want.entry].timestamp << '/' << bars[want.exit].timestamp
                      << ", net " << want.pnl << "; got call " << actual.entry_id
                      << ", " << (actual.is_long ? 1 : -1) * actual.qty
                      << " on bars " << actual.entry_bar_index << '/' << actual.exit_bar_index
                      << " at " << actual.entry_time << '/' << actual.exit_time
                      << ", net " << actual.pnl << '\n';
            return false;
        }
        if (live_position_size() == 0) return true;
        std::cerr << "FAIL " << row << ": expected flat, got " << live_position_size() << '\n';
        return false;
    }
};

// A comma starts a fresh day at each open. A midnight inside a window does not.
bool daily_loss() {
    constexpr char row[] = "loss at night and by day";
    Chart chart(split);
    chart.set_pine_risk_max_intraday_loss(10, false);
    chart.add(night, 100, Buy);
    chart.add(night + 15, 100);
    chart.add(night + 30, 90);
    chart.add(day, 100, Buy);
    chart.add(day + 15, 100, Sell);
    chart.add(day + 30, 100);
    chart.add(day + morning, 100, Buy);
    chart.add(day + morning + 15, 100);
    chart.add(day + morning + 30, 90);
    chart.add(day + morning + 45, 100, Buy);
    chart.add(day + morning + 60, 100, Sell);
    chart.add(day + morning + 75, 100);
    chart.add(day + night, 100, Buy);
    chart.add(day + night + 15, 100, Sell);
    chart.add(day + night + 30, 100);
    // 90 - 100 = -10 twice. Calls 3 and 9 are blocked. Calls 6 (08:45)
    // and 12 (15:00) fill one bar later; the final sale earns 100 - 100 = 0.
    return chart.play(row) && chart.trades(row, {{1, 2, -10}, {7, 8, -10}, {13, 14, 0}});
}

// A carried unit starts the new window at its opening price.
bool carried(const char* row, double open) {
    Chart chart(split);
    chart.set_pine_risk_max_intraday_loss(10, false);
    chart.add(night, 100, Buy);
    chart.add(night + 15, 100);
    chart.add(day + morning, open);
    chart.bars.back().low = chart.bars.back().close = open - 5;
    chart.add(day + morning + 15, open - 10);
    chart.add(day + morning + 30, open - 10);
    // At 80 the entry has lost 20 already; at 120 it has gained 20.
    // Both survive a drop of 5 and exit on a drop of 10: 70 - 100 = -30
    // or 110 - 100 = +10, including the overnight change.
    return chart.play(row) && chart.trades(row, {{1, 3, open - 10 - 100}});
}

void trip(Chart& chart, int start, double sale) {
    chart.add(start, 100, Buy);
    chart.add(start + 15, 100, Sell);
    chart.add(start + 30, sale);
}

bool streak(const char* row, int limit, std::initializer_list<RoundTrip> expected) {
    Chart chart(split);
    chart.set_pine_risk_max_cons_loss_days(limit);
    for (int i = 0; i < 4; ++i) {
        trip(chart, i * day + night, 90);
        trip(chart, (i + 1) * day + morning, 90);
    }
    return chart.play(row) && chart.trades(row, expected);
}

bool fill_budget() {
    constexpr char row[] = "spent fill budget at both comma opens";
    Chart chart(split);
    chart.set_pine_risk_max_intraday_filled_orders(4);
    for (int start : {night, day + morning, day + night}) {
        trip(chart, start, 100);
        trip(chart, start + 45, 100);
        trip(chart, start + 90, 100);
    }
    // 4 / 2 fills per trip = 2 trips out of 3 in each window, each worth 100 - 100 = 0.
    return chart.play(row) && chart.trades(row, {{1, 2, 0}, {4, 5, 0}, {10, 11, 0},
                                                 {13, 14, 0}, {19, 20, 0}, {22, 23, 0}});
}

// An S break keeps the morning's day. With no morning bars the afternoon
// opens the day instead, so the previous day's four fills no longer count.
bool afternoon_open() {
    constexpr char row[] = "first afternoon after a missing morning";
    Chart chart(joined);
    chart.set_pine_risk_max_intraday_filled_orders(4);
    trip(chart, before_break, 100);
    trip(chart, before_break + 45, 100);
    trip(chart, afternoon, 100);
    trip(chart, day + afternoon, 100);
    if (!chart.play(row)) return false;
    // 2 * (buy + sell) = 4. No room today, 4 - 2 = 2 left tomorrow.
    // Each sale earns 100 - 100 = 0.
    bool ok = chart.trades(row, {{1, 2, 0}, {4, 5, 0}, {10, 11, 0}});
    for (int i : {6, 9}) {
        const auto& got = chart.seen[i];
        const bool first = i == 9;
        if (got.first == first && !got.last && got.change == first) continue;
        std::cerr << "FAIL " << row << " bar " << i << ": expected first/last/change "
                  << first << "/0/" << first << ", got "
                  << got.first << '/' << got.last << '/' << got.change << '\n';
        ok = false;
    }
    return ok;
}

bool joined_loss() {
    constexpr char row[] = "loss spans the break";
    Chart chart(joined);
    chart.set_pine_risk_max_intraday_loss(10, false);
    chart.add(before_break, 100, Buy);
    chart.add(before_break + 15, 100);
    chart.add(before_break + 30, 90);
    trip(chart, afternoon, 100);
    trip(chart, day + afternoon, 100);
    // 90 - 100 = -10 blocks the afternoon. Tomorrow's first trip earns 100 - 100 = 0.
    return chart.play(row) && chart.trades(row, {{1, 2, -10}, {7, 8, 0}});
}

bool joined_streak() {
    constexpr char row[] = "two losses in one day";
    Chart chart(joined);
    chart.set_pine_risk_max_cons_loss_days(2);
    trip(chart, before_break, 90);
    trip(chart, afternoon, 90);
    trip(chart, day + afternoon, 90);
    trip(chart, 2 * day + before_break, 90);
    // 2 * (90 - 100) = -20 on day one, 90 - 100 = -10 on day two. Day three is blocked.
    return chart.play(row) && chart.trades(row, {{1, 2, -10}, {4, 5, -10}, {7, 8, -10}});
}
} // namespace

int main() {
    bool ok = daily_loss();
    ok &= carried("gap down", 80);
    ok &= carried("gap up", 120);
    ok &= fill_budget();
    // One loss of 90 - 100 = -10 per window. Three losses cost 30, five cost 50.
    // Each window uses three bars; all remaining attempts through window eight fail.
    ok &= streak("three losing windows", 3, {{1, 2, -10}, {4, 5, -10}, {7, 8, -10}});
    ok &= streak("five losing windows", 5, {{1, 2, -10}, {4, 5, -10}, {7, 8, -10},
                                            {10, 11, -10}, {13, 14, -10}});
    ok &= afternoon_open();
    ok &= joined_loss();
    ok &= joined_streak();
    return ok ? 0 : 1;
}
