// Percentage exits on two openings: target fills and report rows against hand-derived values.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double no_price = std::numeric_limits<double>::quiet_NaN();
constexpr double entry_qty = 0.02;
constexpr double share = entry_qty / 2;
constexpr std::int64_t hour = 3600000;
constexpr std::int64_t first_hour = 400000 * hour;

std::vector<Bar> hourly_bars() {
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        bars.push_back({open, high, low, close, 10.0,
                        first_hour + static_cast<std::int64_t>(bars.size()) * hour});
    };
    add(100.00, 100.00, 100.00, 100.00);  // 0: signal the first opening.
    add(100.00, 100.20, 99.80, 100.00);    // 1: fill the first opening.
    add(100.00, 101.10, 100.00, 100.80);   // 2: touch the first target.
    add(100.00, 100.50, 99.50, 100.00);    // 3: signal the second opening.
    add(94.00, 94.50, 93.50, 94.00);       // 4: fill below both targets.
    add(94.50, 98.10, 94.00, 98.00);       // 5: touch the second target.
    add(94.00, 94.00, 94.00, 94.00);       // 6: fill the remaining close.
    return bars;
}

struct Fill {
    std::uint64_t handle, owner;
    int bar;
    double price, units;
};

class Replay final : public source::PineStrategyHost {
public:
    using source::PineStrategyHost::native_state;

    explicit Replay(bool partial) : partial_(partial) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.00001);
        set_syminfo_metadata("series_origin_ms", first_hour);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        ++bar_count;
        if (i == 0 || i == 3)
            strategy_entry("Long", true, no_price, no_price, entry_qty);
        const double limit = signed_position_size() == 0
            ? no_price : position_avg_price() * 1.01;
        if (partial_)
            strategy_exit("TP", "Long", limit, no_price, no_price, no_price, no_price, 50);
        else
            strategy_exit("TP", "Long", limit, no_price);
        if (i == 5) strategy_close("Long");
    }

    int bar_count = 0;
    std::vector<Fill> entries, targets;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "Long" && event.opened_units > 0)
            entries.push_back({event.handle().incarnation, 0, event.interval_index(),
                               event.resolved_price, event.opened_units});
        if (event.request().label == "TP" && event.closed_units > 0)
            targets.push_back({event.handle().incarnation, 0, event.interval_index(),
                               event.resolved_price, event.closed_units});
    }

    bool partial_;
};

struct Row {
    int entry, exit;
    double qty, price;
    bool tp, open;
};
struct Target {
    int owner, exit;
    double price, units;
};
struct Expected {
    std::vector<Row> rows;
    std::vector<Target> targets;
};

// Not measured on TradingView: the bars are invented and every expected
// value is derived by hand here.
// The first signal fills at bar 1 open 100.00 and bar 2 high 101.10 reaches
// bar[1].open * 1.01. The second signal fills at bar 4 open 94.00, below
// the first target, and bar 4 high 94.50 cannot reach it. In the full-exit
// case bar 5 reaches bar[4].open * 1.01. In the 50% case, after the first
// 0.01 closes, the remaining average is
// (0.01 * bar[1].open + 0.02 * bar[4].open) / 0.03; its 1% target is that
// average * 1.01, and FIFO closes the first remaining 0.01 before the
// second opening. The final 0.02 closes at bar 6 open bar[6].open.
Expected expected(const std::vector<Bar>& bars, bool partial) {
    const double first_target = bars.at(1).open * 1.01;
    const double partial_average = (share * bars.at(1).open
                                    + entry_qty * bars.at(4).open)
        / (share + entry_qty);
    const double partial_target = partial_average * 1.01;
    const double full_target = bars.at(4).open * 1.01;
    const double close_price = bars.at(6).open;
    if (partial) {
        return {
            {{1, 2, share, first_target, true, false},
             {1, 5, share, partial_target, true, false},
             {4, 6, entry_qty, close_price, false, false}},
            {{1, 2, first_target, share}, {4, 5, partial_target, share}}
        };
    }
    return {
        {{1, 2, entry_qty, first_target, true, false},
         {4, 5, entry_qty, full_target, true, false}},
        {{1, 2, first_target, entry_qty}, {4, 5, full_target, entry_qty}}
    };
}

std::string compare_rows(const Replay& host, const std::vector<Row>& rows,
                         const std::vector<Bar>& bars) {
    if (host.report_trade_count() != static_cast<int>(rows.size())) {
        std::cerr << "  NOT COMPARED: report rows " << host.report_trade_count()
                  << ", expected " << rows.size() << '\n';
        return "wrong report row count";
    }
    for (int i = 0; i < host.report_trade_count(); ++i) {
        const auto got = host.get_report_trade(i);
        const auto& want = rows[static_cast<std::size_t>(i)];
        const bool match = got.entry_id == "Long" && got.is_long
            && got.entry_bar_index == want.entry
            && std::abs(got.entry_price - bars[want.entry].open) < 1e-8
            && got.exit_bar_index == want.exit
            && std::abs(got.exit_price - want.price) < 1e-8
            && std::abs(got.qty - want.qty) < 1e-8
            && got.open_at_end == want.open
            && got.exit_id == (want.tp ? "TP" : "__close__Long");
        std::cerr << (match ? "  " : "  NOT COMPARED: ")
                  << "trade " << i << " got " << got.entry_bar_index << '@'
                  << got.entry_price << " -> " << got.exit_bar_index << '@'
                  << got.exit_price << " size " << got.qty << "; expected "
                  << want.entry << '@' << bars[want.entry].open << " -> "
                  << want.exit << '@' << want.price << " size " << want.qty << '\n';
        if (!match) return "different trade";
    }
    return {};
}

std::string check_targets(const Replay& host, const Expected& want) {
    const bool same_count = host.targets.size() == want.targets.size();
    std::cerr << (same_count ? "  " : "  NOT COMPARED: ")
              << "target fills " << host.targets.size() << ", expected "
              << want.targets.size() << '\n';
    if (!same_count) return "wrong number of target fills";
    std::set<std::uint64_t> handles;
    for (const auto& fill : host.targets) {
        const bool unique = fill.handle != 0 && handles.insert(fill.handle).second;
        std::cerr << (unique ? "  " : "  NOT COMPARED: ")
                  << "target handle " << fill.handle << ", units " << fill.units
                  << ", price " << fill.price << '\n';
        if (!unique) return "repeated target order handle";
    }
    for (std::size_t index = 0; index < want.targets.size(); ++index) {
        const auto& target = want.targets[index];
        const auto& fill = host.targets[index];
        const bool match = fill.bar == target.exit
            && std::abs(fill.price - target.price) < 1e-8
            && std::abs(fill.units - target.units) < 1e-8;
        std::cerr << (match ? "  " : "  NOT COMPARED: ")
                  << "target " << index << " for opening " << target.owner
                  << " got bar " << fill.bar << '@' << fill.price << " units "
                  << fill.units << "; expected bar " << target.exit << '@'
                  << target.price << " units " << target.units << '\n';
        if (!match) return "target fill differs from the hand-derived fill";
    }
    return {};
}

int failures = 0;
constexpr const char* count_row = "control.report-count";
constexpr const char* order_row = "percentage.target-fills";
constexpr const char* fifo_row = "percentage.report-rows";
constexpr const char* control_row = "control.target-touch";

void verdict(const char* name, const std::string& problem, const std::string& reason) {
    if (!problem.empty()) ++failures;
    std::cout << (problem.empty() ? "PASS " : "FAIL ") << name << ": " << reason << '\n';
    if (!problem.empty()) std::cout << "  " << problem << '\n';
}

void compare(const std::vector<Bar>& bars, bool partial) {
    const auto want = expected(bars, partial);
    Replay host(partial);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    const auto native = host.native_state();
    const bool ready = host.last_error().empty()
        && host.bar_count == static_cast<int>(bars.size())
        && native.spec && native.spec->quantity_grid
        && *native.spec->quantity_grid == 0.00001;
    std::cerr << (ready ? "  " : "  NOT COMPARED: ")
              << "replay error '" << host.last_error() << "', bars " << host.bar_count
              << ", expected " << bars.size() << '\n';
    if (!ready) {
        verdict(count_row, "replay precondition failed", "synthetic replay completed");
        return;
    }
    verdict(count_row, host.report_trade_count() == static_cast<int>(want.rows.size())
                ? "" : "wrong hand-derived report count",
            partial ? "three hand-derived rows" : "two hand-derived rows");
    const auto baseline_problem = check_targets(host, want);
    verdict(order_row, baseline_problem, "distinct handles, hand-derived target fills");
    verdict(fifo_row, compare_rows(host, want.rows, bars), "report rows match the hand-derived rows");

    auto changed = bars;
    changed[2].high = bars.at(1).open * 1.01 - 0.01;
    Replay control(partial);
    control.run(changed.data(), static_cast<int>(changed.size()), "60", "60");
    // Both equal lots survive to bar 4. Bar 5 reaches their average plus 1%.
    const double target = (bars[1].open + bars[4].open) / 2 * 1.01;
    Expected control_want;
    if (partial) control_want.targets = {{1, 5, target, share}, {4, 5, target, share}};
    else control_want.targets = {{4, 5, target, 2 * entry_qty}};
    const bool clean = host.last_error().empty() && control.last_error().empty();
    std::string problem = baseline_problem;
    if (!clean) {
        problem = "NOT COMPARED: expected both replay errors empty";
    } else {
        const auto changed_problem = check_targets(control, control_want);
        if (!changed_problem.empty()) problem = changed_problem;
    }
    std::ostringstream detail;
    const auto print = [&](const char* label, const auto& observed, const auto& targets) {
        detail << ' ' << label << '=' << observed.size() << '/' << targets.size() << " got";
        for (const auto& fill : observed)
            detail << ' ' << fill.bar << '@' << fill.price << 'x' << fill.units;
        detail << " expected";
        for (const auto& expected_fill : targets)
            detail << ' ' << expected_fill.exit << '@' << expected_fill.price << 'x' << expected_fill.units;
    };
    detail << (partial ? "half" : "full");
    print("baseline", host.targets, want.targets);
    print("changed", control.targets, control_want.targets);
    detail << " errors='" << host.last_error() << "'/'" << control.last_error()
           << "' expected empty";
    verdict(control_row, problem, detail.str());
}

class NamedExits final : public source::PineStrategyHost {
public:
    NamedExits(bool paired, double pair_units) : paired_(paired), pair_units_(pair_units) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("A", true, no_price, no_price, 2);
        if (i == 2) {
            strategy_entry("B", true, no_price, no_price, 2);
            if (paired_) strategy_exit("XB", "B", bar.close + 0.5, no_price,
                                       no_price, no_price, no_price, 100, "", pair_units_);
        }
        if (i == 3 && !paired_) {
            strategy_exit("XA", "A", 44, no_price, no_price, no_price, no_price, 50);
            strategy_exit("XB", "B", bar.open + 5, no_price, no_price, no_price, no_price, 50);
        }
        if (i == 5) strategy_close_all();
    }
private:
    bool paired_;
    double pair_units_;
};

Bar hour_bar(int i, double open, double high, double low, double close) {
    return {open, high, low, close, 10, first_hour + i * hour};
}

struct NamedTrade {
    const char* entry;
    const char* exit;
    int entry_bar, exit_bar;
    double units, price;
};

void check_named(const char* name, bool paired, const Bar& third, const Bar& fourth,
                 const Bar& fifth, const std::vector<NamedTrade>& expected, double pair_units = no_price) {
    const std::vector<Bar> bars{hour_bar(0, 40, 40, 40, 40), hour_bar(1, 40, 41, 39, 40),
        hour_bar(2, 40, 42, 40, 42), third, fourth, fifth, hour_bar(6, 43, 43, 43, 43)};
    NamedExits host(paired, pair_units);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!host.last_error().empty() || host.report_trade_count() != static_cast<int>(expected.size())) {
        std::cerr << "NOT COMPARED: error '" << host.last_error() << "', expected ''; rows "
                  << host.report_trade_count() << ", expected " << expected.size() << '\n';
        verdict(name, "replay or trade count differs", "named exit bookings");
        return;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto got = host.get_report_trade(static_cast<int>(i));
        const auto& want = expected[i];
        if (got.open_at_end || !got.is_long || got.entry_id != want.entry || got.exit_id != want.exit
            || got.entry_bar_index != want.entry_bar || got.exit_bar_index != want.exit_bar
            || got.entry_price != bars[want.entry_bar].open || got.exit_price != want.price
            || got.qty != want.units) {
            std::cerr << "trade " << i << ": " << got.entry_id << '/' << got.exit_id << ' '
                      << got.qty << " from " << got.entry_bar_index << '@' << got.entry_price
                      << " to " << got.exit_bar_index << '@' << got.exit_price << "; expected "
                      << want.entry << '/' << want.exit << ' ' << want.units << " from "
                      << want.entry_bar << '@' << bars[want.entry_bar].open << " to "
                      << want.exit_bar << '@' << want.price << '\n';
            verdict(name, "different trade", "named exit bookings");
            return;
        }
    }
    verdict(name, {}, "named exit bookings");
}

void named_exits() {
    // #1483 follow-up: each exit takes half of its named entry's size, but both close the oldest lot.
    // The higher limit fills first if both fill at the open; otherwise the first reach wins.
    // measured on TradingView with owned scripts (2026-12-10); the bars are invented.
    const auto b = hour_bar(3, 42, 43, 41, 42);
    const auto quiet = hour_bar(5, 43, 43, 42, 43);
    const NamedTrade finish{"B", "__close__", 3, 6, 2, 43};
    check_named("both limits below the open", false, b, hour_bar(4, 49, 50, 48, 49), quiet,
                {{"A", "XB", 1, 4, 1, 49}, {"A", "XA", 1, 4, 1, 49}, finish});
    check_named("open between limits", false, b, hour_bar(4, 45, 48, 43, 46), quiet,
                {{"A", "XA", 1, 4, 1, 45}, {"A", "XB", 1, 4, 1, 47}, finish});
    check_named("both limits above the open", false, b, hour_bar(4, 42, 48, 41, 46), quiet,
                {{"A", "XA", 1, 4, 1, 44}, {"A", "XB", 1, 4, 1, 47}, finish});
    check_named("limits on successive bars", false, b, hour_bar(4, 42, 45, 41, 43),
                hour_bar(5, 43, 48, 42, 46),
                {{"A", "XA", 1, 4, 1, 44}, {"A", "XB", 1, 5, 1, 47}, finish});
    check_named("only the lower limit trades", false, b, hour_bar(4, 42, 45, 41, 43), quiet,
                {{"A", "XA", 1, 4, 1, 44}, {"A", "__close__", 1, 6, 1, 43}, finish});
    check_named("only the second entry's limit trades", false, hour_bar(3, 36, 37, 35, 36),
                hour_bar(4, 38, 42, 37, 40), quiet,
                {{"A", "XB", 1, 4, 1, 41}, {"A", "__close__", 1, 6, 1, 43}, finish});
    check_named("neither limit trades", false, b, hour_bar(4, 42, 43, 41, 42), quiet,
                {{"A", "__close__", 1, 6, 2, 43}, finish});

    // #1483 follow-up: the exit sent with the second entry closes the first lot when its limit trades.
    // measured on TradingView with owned scripts (2026-12-10); the bars are invented.
    check_named("entry open then exit at its limit", true, hour_bar(3, 42, 43, 41, 42),
                hour_bar(4, 42, 43, 41, 42), quiet, {{"A", "XB", 1, 3, 2, 42.5}, finish});
    check_named("entry and exit for two units at the same open", true, hour_bar(3, 45, 46, 44, 45),
                hour_bar(4, 42, 43, 41, 42), quiet, {{"A", "XB", 1, 3, 2, 45}, finish}, 2);
    check_named("entry open before a later limit", true, hour_bar(3, 41, 42, 40, 41),
                hour_bar(4, 42, 43, 41, 42), quiet, {{"A", "XB", 1, 4, 2, 42.5}, finish});
}
}  // namespace

int main() {
    const auto bars = hourly_bars();
    compare(bars, true);
    compare(bars, false);
    named_exits();
    return failures == 0 ? 0 : 1;
}
