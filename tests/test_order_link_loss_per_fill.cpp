// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.1;
constexpr std::int64_t start = 1'741'564'800'000; // 2025-03-10 00:00 UTC
constexpr std::int64_t time_of(int bar) { return start + bar * 900'000LL; }
constexpr char loss[] = "Close Position (Max intraday Loss)";

// Keep the script's day and slot when omitting stretches with no calls
// or fills from the fifteen-minute path.
class Halts final : public source::PineStrategyHost {
public:
    std::size_t first_closes = 0;
    int stopped_orders = -1;
    std::string opening_fills;
    std::string carried;

    Halts() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = 50;
        config.close_entries_rule_any = true;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.5;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 0.001);
        set_syminfo_pointvalue(1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_pine_risk_max_intraday_loss(1100, false);
    }

    void on_source_bar(const Bar& bar) override {
        const auto since = (bar.timestamp - start) / 900'000;
        const auto day = std::to_string(since / 96);
        const auto slot = since % 96;
        const auto at = day + "." + std::to_string(slot);
        const auto price = [&](double pct) {
            return std::round(bar.close * (1 + pct / 100) / tick) * tick;
        };
        const auto signal = [&](const std::string& id, double p) {
            std::ostringstream text;
            text << id << ' ' << at << ' ' << std::setprecision(12) << p;
            return text.str();
        };
        const auto wait = [&](const std::string& id, bool buy, double pct, bool stop, bool entry) {
            const double p = price(pct);
            const double limit = stop ? none : p;
            const double trigger = stop ? p : none;
            if (entry) strategy_entry(id, buy, limit, trigger, 0.01, signal(id, p));
            else strategy_order(id, buy, 0.01, limit, trigger, {}, 0, signal(id, p));
        };
        const auto waiting = [&](const std::string& id, double near) {
            wait(id + "1", true, -near, false, false);
            wait(id + "2", true, near, true, false);
            wait(id + "3", false, near * 1.3, false, false);
            wait(id + "4", false, -near * 1.3, true, false);
            wait(id + "5", true, -near * 1.7, false, true);
            wait(id + "6", true, near * 1.7, true, true);
        };
        if (slot == 8) {
            strategy_entry("A", true, none, none, 1, signal("A", bar.close));
            strategy_entry("B", true, none, none, 1, signal("B", bar.close));
        }
        if (slot == 10) waiting("W", 1);
        if (slot == 12) {
            waiting("N", 0.15);
            strategy_exit("XB", "B", price(0.6), price(-0.6));
            strategy_close("A", "CA " + at);
        }
        if (since == 13) first_closes = closed_trade_count();
        if (slot == 14) {
            strategy_entry("R", true, none, none, 0.01, signal("R", bar.close));
            wait("R1", true, -0.1, false, false);
            wait("R2", true, 0.1, true, false);
        }
        if (slot == 80) {
            strategy_cancel_all();
            strategy_close_all("E " + day);
            stopped_orders = pending_order_count();
        }
    }

    // Both buys fill before the sells. Inspect the lots before
    // the next account close.
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_open_ms() != time_of(105)) return;
        opening_fills += fill.request().comment + ";";
        if (closed_trade_count() == 8)
            for (const auto& lot : native_open_lots(fill.resolved_price))
                carried += lot.entry_label + ";";
    }
};

// Reduced path from the trade tape. The entry signals give the sending
// closes; the W and N levels bracket their reference closes. The extrema
// needed before the exits follow from the excursions less the entry fee.
// Repeat prints where the unobserved part of a bar is immaterial.
constexpr Bar bars[] = {
    {81900.9, 81900.9, 81900.9, 81900.9, 1, time_of(8)},
    {81900.9, 81900.9, 81838.1, 81900.9, 1, time_of(9)},
    {81900.9, 82694.2, 81900.9, 82376.4, 1, time_of(10)},
    {82376.4, 82376.4, 81878.3, 81878.3, 1, time_of(12)},
    {81878.3, 82000.0, 81747.0, 81755.5, 1, time_of(13)},
    {81755.5, 82761.0, 81755.5, 82087.1, 1, time_of(14)},
    {82087.1, 82087.1, 81718.6, 81718.6, 1, time_of(33)},
    {81718.6, 81718.6, 81305.5, 81305.5, 1, time_of(34)},
    {81305.5, 84031.5, 81305.5, 83776.8, 1, time_of(37)},
    {83776.8, 83776.8, 80976.0, 80976.0, 1, time_of(56)},
    {80976.0, 80976.0, 80976.0, 80976.0, 1, time_of(80)},
    {79285.3, 79285.3, 79285.3, 79285.3, 1, time_of(96 + 8)},
    {79285.3, 79285.3, 79285.3, 79285.3, 1, time_of(96 + 9)},
};

struct Expected {
    const char* entry;
    int from, to;
    int entry_ticks, exit_ticks;
    double units;
    const char* reason;
};

// Trades in closing order. Prices are in ticks, and times are in
// quarter hours from the start.
constexpr Expected tape[] = {
    {"A",   9,  13, 819009, 818783, 1,    "CA 0.12"},
    {"B",   9,  13, 819009, 820000, 1,    loss},
    {"N1", 13,  14, 817555, 820380, 0.01, "N3 0.12 82038"},
    {"N2", 14,  33, 820011, 817186, 0.01, "N4 0.12 81718.6"},
    {"N6", 14,  34, 820871, 813055, 0.01, "W4 0.10 81305.5"},
    {"N5", 34,  37, 816695, 834473, 0.01, "W3 0.10 83447.3"},
    // Version 5 rule 22: only the two new lots receive the kept close.
    {"A", 105, 105, 792853, 792853, 1,    "E 0"},
    {"B", 105, 105, 792853, 792853, 1,    "E 0"},
    {"W1", 34, 105, 815526, 792853, 0.01, loss},
    {"W2", 37, 105, 832002, 792853, 0.01, loss},
    {"W6", 37, 105, 837768, 792853, 0.01, loss},
    {"W5", 56, 105, 809760, 792853, 0.01, loss},
};

bool replay() {
    Halts s;
    s.run(bars, static_cast<int>(std::size(bars)), "15", "15");
    if (s.last_run_status() != 0 || !s.last_error().empty()) {
        std::cerr << "NOT COMPARED: expected status 0, no error, got " << s.last_run_status()
                  << " '" << s.last_error() << "'\n";
        return false;
    }
    if (s.first_closes != 2) {
        std::cerr << "FAIL at 03:15: expected 2 closed trades, got " << s.first_closes
                  << "; trade details NOT COMPARED\n";
        return false;
    }
    const std::string fills = "A 1.8 79285.3;B 1.8 79285.3;E 0;E 0;" + std::string(loss) + ";";
    if (s.stopped_orders != 0 || s.opening_fills != fills || s.carried != "W1;W2;W6;W5;") {
        std::cerr << "FAIL stopped close: expected 0 orders, then " << fills
                  << " with W1;W2;W6;W5; left after E 0, got " << s.stopped_orders
                  << " orders, " << s.opening_fills << " with " << s.carried << " left\n";
        return false;
    }
    for (std::size_t i = 0; i < std::size(tape); ++i) {
        if (i == s.first_closes && s.closed_trade_count() != std::size(tape)) {
            std::cerr << "FAIL trade count: expected " << std::size(tape) << ", got "
                      << s.closed_trade_count() << "; remaining trades NOT COMPARED\n";
            return false;
        }
        const auto& want = tape[i];
        const auto got = s.closed_trade(i);
        if (!got.is_long || got.entry_id != want.entry || got.qty != want.units
            || got.entry_price != want.entry_ticks * tick || got.exit_price != want.exit_ticks * tick
            || got.entry_time != time_of(want.from) || got.exit_time != time_of(want.to)
            || got.exit_comment != want.reason
            || (got.close_cause == execution::CloseCause::RiskLimit) != (got.exit_comment == loss)) {
            std::cerr << std::setprecision(17) << "FAIL trade " << i + 1 << ": expected long "
                      << want.entry << ' ' << want.units << " at " << time_of(want.from) << '@'
                      << want.entry_ticks * tick << " -> " << time_of(want.to) << '@'
                      << want.exit_ticks * tick << " (" << want.reason << "), got "
                      << (got.is_long ? "long " : "short ") << got.entry_id << ' ' << got.qty
                      << " at " << got.entry_time << '@' << got.entry_price << " -> "
                      << got.exit_time << '@' << got.exit_price << " (" << got.exit_comment
                      << ", cause " << static_cast<int>(got.close_cause) << ")\n";
            return false;
        }
    }
    if (s.live_position_size() == 0) return true;
    std::cerr << "FAIL expected flat after the second open, got " << s.live_position_size() << '\n';
    return false;
}

// Derived from the opening-fill rule. Covering at 100 has only the first
// fee of 3 in view. The second fee puts the flat account down 6. The
// waiting buy sees the booked loss, even in the same opening round.
bool opening(bool same_open) {
    struct Retry final : source::PineStrategyHost {
        explicit Retry(bool same) : together(same) {
            source::PineStrategyConfig config;
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = 3;
            configure_pine_strategy(config);
            set_syminfo_mintick(1);
            set_pine_risk_max_intraday_loss(5, false);
        }
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() == 0) strategy_entry("first", false);
            if (pine_bar_index() == 1) {
                strategy_close("first");
                strategy_order("retry", true, 1, together ? none : 95);
            }
        }
        bool together;
    } s(same_open);
    const Bar path[] = {
        {100, 100, 100, 100, 1, time_of(0)},
        {100, 100, 100, 100, 1, time_of(1)},
        {100, 100, 100, 100, 1, time_of(2)},
        {94, 95, 90, 92, 1, time_of(3)},
    };
    s.run(path, 4, "15", "15");
    if (s.last_run_status() != 0 || !s.last_error().empty() || s.closed_trade_count() != 2) {
        std::cerr << "NOT COMPARED retry: expected status 0, no error and 2 trades, got "
                  << s.last_run_status() << " '" << s.last_error() << "' and "
                  << s.closed_trade_count() << '\n';
        return false;
    }
    const auto first = s.closed_trade(0);
    const auto retry = s.closed_trade(1);
    const int bar = same_open ? 2 : 3;
    const double price = same_open ? 100 : 94;
    if (first.entry_id != "first" || first.pnl != -6 || first.exit_bar_index != 2
        || retry.entry_id != "retry" || retry.entry_bar_index != bar || retry.entry_price != price) {
        std::cerr << "NOT COMPARED: expected first -6 on bar 2 and retry " << bar << '@' << price
                  << ", got " << first.entry_id << ' ' << first.pnl << " on bar "
                  << first.exit_bar_index << " and " << retry.entry_id << ' '
                  << retry.entry_bar_index << '@' << retry.entry_price << '\n';
        return false;
    }
    if (retry.exit_bar_index == bar && retry.exit_price == price && retry.exit_comment == loss)
        return true;
    std::cerr << "FAIL expected retry closed by loss at " << bar << '@' << price << ", got "
              << retry.exit_comment << ' ' << retry.exit_bar_index << '@' << retry.exit_price << '\n';
    return false;
}

// Derived. expectation corrected: three at 101 and one left open ->
// four at 104, because the third buy sees two fees but the next pause is
// the high. The stop at 102 fills first. Recovery cannot undo the breach.
bool crossed_level() {
    struct Stops final : source::PineStrategyHost {
        Stops() {
            source::PineStrategyConfig config;
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = 3;
            configure_pine_strategy(config);
            set_syminfo_mintick(1);
            set_pine_risk_max_intraday_loss(6, false);
        }
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() == 0) {
                for (const char* id : {"one", "two", "three"})
                    strategy_order(id, true, 1, none, 101);
                strategy_order("waiting", true, 1, none, 102);
            }
            if (pine_bar_index() == 1) strategy_order("new", true, 1);
        }
    } s;
    const Bar path[] = {
        {100, 100, 100, 100, 1, time_of(0)},
        {100, 104, 99, 103, 1, time_of(1)},
        {103, 103, 103, 103, 1, time_of(2)},
    };
    s.run(path, 3, "15", "15");
    const auto open = s.native_open_lots(103);
    if (s.last_run_status() != 0 || !s.last_error().empty() || s.closed_trade_count() != 4
        || !open.empty()) {
        std::cerr << "NOT COMPARED stops: expected status 0, no error, 4 closed and 0 open, got "
                  << s.last_run_status() << " '" << s.last_error() << "', "
                  << s.closed_trade_count() << " and " << open.size() << '\n';
        return false;
    }
    const char* ids[] = {"one", "two", "three", "waiting"};
    for (std::size_t i = 0; i < std::size(ids); ++i) {
        const auto t = s.closed_trade(i);
        const double entry = i == 3 ? 102 : 101;
        if (t.entry_id != ids[i] || !t.is_long || t.entry_price != entry || t.exit_price != 104
            || t.qty != 1 || t.exit_comment != loss || t.exit_bar_index != 1) {
            std::cerr << "FAIL stop " << i << ": expected " << ids[i] << " long 1 at " << entry
                      << " -> 104 by loss on bar 1, got " << t.entry_id << ' ' << t.qty
                      << " at " << t.entry_price << " -> " << t.exit_price << ' ' << t.exit_comment
                      << " on bar " << t.exit_bar_index << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    bool ok = replay();
    ok &= opening(true);
    ok &= opening(false);
    ok &= crossed_level();
    return ok ? 0 : 1;
}
