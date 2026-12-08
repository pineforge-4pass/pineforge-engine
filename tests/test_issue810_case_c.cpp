// Percentage exits belong to each opening order; closed rows are booked FIFO.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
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
    add(100.00, 100.20, 99.80, 100.00);    // 1: fill the first, signal the second.
    add(100.50, 101.10, 100.50, 100.80);   // 2: fill the second and touch 101.00.
    add(100.50, 100.80, 100.40, 100.60);   // 3: request the remaining close.
    add(99.00, 99.00, 99.00, 99.00);       // 4: fill that market close.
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
        if (i == 0 || i == 1)
            strategy_entry("Long", true, no_price, no_price, entry_qty);
        const double limit = signed_position_size() == 0
            ? no_price : position_avg_price() * 1.01;
        if (partial_)
            strategy_exit("TP", "Long", limit, no_price, no_price, no_price, no_price, 50);
        else
            strategy_exit("TP", "Long", limit, no_price);
        if (i == 3) strategy_close("Long");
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

// Not measured on TradingView: the bars are invented and every expected value is derived by hand here.
// The first signal fills at bar 1 open 100.00. The second fills at bar 2
// open 100.50, so the first standing target is 100.00 * 1.01 = 101.00.
// Bar 2 high 101.10 reaches that target. Each 0.02 opening contributes
// 0.01 to the 50% target, and FIFO closes the first opening before the
// second. The remaining units close at bar 4 open 99.00. Without the
// percentage, each target closes its full 0.02 opening at 101.00.
Expected expected(bool partial) {
    if (partial) {
        return {
            {{1, 2, share, 101.00, true, false},
             {2, 2, share, 101.00, true, false},
             {1, 4, share, 99.00, false, false},
             {2, 4, share, 99.00, false, false}},
            {{1, 2, 101.00, share}, {2, 2, 101.00, share}}
        };
    }
    return {
        {{1, 2, entry_qty, 101.00, true, false},
         {2, 2, entry_qty, 101.00, true, false}},
        {{1, 2, 101.00, entry_qty}, {2, 2, 101.00, entry_qty}}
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
    for (const auto& target : want.targets) {
        const auto match = [&] (const Fill& fill) {
            return fill.bar == target.exit && std::abs(fill.price - target.price) < 1e-8
                && std::abs(fill.units - target.units) < 1e-8;
        };
        const int matches = static_cast<int>(
            std::count_if(host.targets.begin(), host.targets.end(), match));
        std::cerr << (matches == 1 ? "  " : "  NOT COMPARED: ")
                  << "target at bar " << target.exit << '@' << target.price
                  << " matches " << matches << ", expected 1\n";
        if (matches != 1) return "missing target fill";
    }
    return {};
}

int failures = 0;
constexpr const char* count_row = "control.report-count";
constexpr const char* order_row = "percentage.order-per-opening";
constexpr const char* fifo_row = "percentage.fifo-bookings";
constexpr const char* control_row = "control.target-touch";

void verdict(const char* name, const std::string& problem, const char* reason) {
    if (!problem.empty()) ++failures;
    std::cout << (problem.empty() ? "PASS " : "FAIL ") << name << ": " << reason << '\n';
    if (!problem.empty()) std::cout << "  " << problem << '\n';
}

void compare(const std::vector<Bar>& bars, bool partial) {
    const auto want = expected(partial);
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
            partial ? "four hand-derived rows" : "two hand-derived rows");
    verdict(order_row, check_targets(host, want), "one target order per opening");
    verdict(fifo_row, compare_rows(host, want.rows, bars), "FIFO rows retain target ownership");

    auto changed = bars;
    changed[2].high = 100.90;
    Replay control(partial);
    control.run(changed.data(), static_cast<int>(changed.size()), "60", "60");
    const bool changed_result = control.targets.size() != host.targets.size();
    std::cerr << (changed_result ? "  " : "  NOT COMPARED: ")
              << "control target fills " << control.targets.size() << ", baseline "
              << host.targets.size() << "; expected different\n";
    verdict(control_row, changed_result ? "" : "changed bar did not change target fills",
            "lower target-touch high changes the result");
}
}  // namespace

int main() {
    const auto bars = hourly_bars();
    compare(bars, true);
    compare(bars, false);
    return failures == 0 ? 0 : 1;
}
