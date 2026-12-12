// Mirror a pair of opposite entries followed by a whole close. The
// subsequent reversal uses either a fresh id or the previous lot's id.
// Both percentage exits must still read the new opening's original size.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr int kBars = 14;
constexpr std::int64_t kStart = 1704067200000LL;  // 2024-01-01 00:00 UTC
constexpr std::int64_t kMinute = 60000LL;

// The inputs. Every bar is O 100, H 102, L 98, C 100.
constexpr double kQty = 32.0;            // the default quantity of every entry
constexpr double kLimitOffset = 0.25;    // an exit's limit: one tick from the close
constexpr double kFirstPercent = 50.0;   // exit "B50"
constexpr double kSecondPercent = 25.0;  // exit "B25"

struct Observation {
    int bar;
    double script_position;
    double live_position;
    std::size_t closed;
};

class BatchedHost final : public source::PineStrategyHost {
public:
    BatchedHost(bool into_long, bool reuse_id)
        : into_long(into_long), first_reversal_id(reuse_id ? "B" : "C") {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = kQty;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.25;
        config.slippage = 0;
        config.close_entries_rule_any = false;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        observations.push_back(
            {i, signed_position_size(), live_position_size(), closed_trade_count()});
        const bool held = into_long;  // the side of L, T and the last B
        const double s = into_long ? 1.0 : -1.0;
        if (i == 0) strategy_entry("L", held);
        if (i == 2) {
            // Each entry includes the opposite lot projected at its call.
            strategy_entry("S", !held);
            strategy_entry("T", held);
            strategy_close_all();
        }
        if (i == 4) strategy_entry(first_reversal_id, !held);
        if (i == 6) strategy_entry("B", held);
        if (i == 8)
            strategy_exit("B50", "B", bar.close + s * kLimitOffset, kNaN,
                          kNaN, kNaN, kNaN, kFirstPercent);
        if (i == 10)
            strategy_exit("B25", "B", bar.close + s * kLimitOffset, kNaN,
                          kNaN, kNaN, kNaN, kSecondPercent);
    }

    const bool into_long;
    const std::string first_reversal_id;
    std::vector<Observation> observations;
};

struct Checks {
    std::string context;
    int failures = 0;

    void require(bool value, const std::string& label) {
        if (!value) {
            ++failures;
            std::fprintf(stderr, "FAIL %s: %s\n", context.c_str(), label.c_str());
        }
    }
    void units(double actual, double expected, const std::string& label) {
        if (actual != expected) {
            ++failures;
            std::fprintf(stderr, "FAIL %s: %s expected %.17g, got %.17g\n",
                         context.c_str(), label.c_str(), expected, actual);
        }
    }
    void count(long long actual, long long expected, const std::string& label) {
        if (actual != expected) {
            ++failures;
            std::fprintf(stderr, "FAIL %s: %s expected %lld, got %lld\n",
                         context.c_str(), label.c_str(), expected, actual);
        }
    }
};

struct ExpectedRow {
    std::string entry_id;
    bool is_long;
    double qty;
    int entry_bar;
    int exit_bar;
    const char* exit_id;  // Null for a reversal's closing fill: not asserted.
};

void verify(const BatchedHost& host, Checks& checks) {
    checks.require(host.last_error().empty(), "run error: " + host.last_error());

    const bool held = host.into_long;
    const double s = host.into_long ? 1.0 : -1.0;
    const double first_exit = kQty * kFirstPercent / 100.0;    // 16
    const double second_exit = kQty * kSecondPercent / 100.0;  // 8
    // Measured on TradingView (2026-12-12): buys fill first; the whole close sells the last long or buys a lot the final sell closes.
    const std::array<ExpectedRow, 6> rows{{
        {"L", held, kQty, 1, 3, "S"},
        {held ? "T" : "S", true, kQty, 3, 3, held ? "S" : "T"},
        {held ? "T" : "__close__", true, kQty, 3, 3, held ? "__close__" : "T"},
        {host.first_reversal_id, !held, kQty, 5, 7, nullptr},
        {"B", held, first_exit, 7, 9, "B50"},
        {"B", held, second_exit, 7, 11, "B25"}}};

    checks.count(static_cast<long long>(host.closed_trade_count()),
                 static_cast<long long>(rows.size()), "closed rows after the run");
    for (std::size_t r = 0; r < host.closed_trade_count(); ++r) {
        const Trade trade = host.get_trade(static_cast<int>(r));
        const std::string label = "row " + std::to_string(r);
        if (r >= rows.size()) {
            // A fill the scenario does not have: name it.
            checks.require(false, label + " is not expected: entry id " + trade.entry_id
                + ", exit id " + trade.exit_id + ", qty " + std::to_string(trade.qty)
                + ", closed on bar "
                + std::to_string(static_cast<long long>((trade.exit_time - kStart) / kMinute)));
            continue;
        }
        const auto& want = rows[r];
        checks.units(trade.qty, want.qty, label + " qty");
        checks.require(trade.is_long == want.is_long, label + " side");
        checks.require(trade.entry_id == want.entry_id,
                       label + " entry id " + want.entry_id + ", got " + trade.entry_id);
        checks.require(trade.entry_time == kStart + want.entry_bar * kMinute,
                       label + " opened on bar " + std::to_string(want.entry_bar));
        checks.require(trade.exit_time == kStart + want.exit_bar * kMinute,
                       label + " closed on bar " + std::to_string(want.exit_bar));
        if (want.exit_id)
            checks.require(trade.exit_id == want.exit_id,
                           label + " exit id " + want.exit_id + ", got " + trade.exit_id);
    }

    checks.count(static_cast<long long>(host.observations.size()), kBars,
                 "one observation per bar");
    const auto position = [&](int bar, double expected_units, std::size_t closed) {
        if (host.observations.size() <= static_cast<std::size_t>(bar)) return;
        const auto& seen = host.observations[static_cast<std::size_t>(bar)];
        const std::string label = "bar " + std::to_string(bar);
        checks.count(seen.bar, bar, label + " callback index");
        checks.units(seen.script_position, expected_units, label + " script position");
        checks.units(seen.live_position, expected_units, label + " physical position");
        checks.count(static_cast<long long>(seen.closed), static_cast<long long>(closed),
                     label + " closed rows");
    };
    position(0, 0.0, 0);
    position(2, s * kQty, 0);
    // Measured on TradingView (2026-12-12): all three trades close at the same open and the next entry starts flat.
    position(3, 0.0, 3);
    position(4, 0.0, 3);
    position(6, -s * kQty, 3);
    position(8, s * kQty, 4);
    position(10, s * (kQty - first_exit), 5);                 // 16
    position(12, s * (kQty - first_exit - second_exit), 6);   // 8
    position(13, s * (kQty - first_exit - second_exit), 6);
}
} // namespace

int main() {
    Checks checks;
    for (const bool into_long : {true, false}) {
        for (const bool reuse_id : {false, true}) {
            checks.context = std::string("batched")
                + (into_long ? "/into-long" : "/into-short")
                + (reuse_id ? "/reused-id" : "/distinct-ids");
            try {
                std::vector<Bar> bars;
                for (int i = 0; i < kBars; ++i)
                    bars.push_back({100.0, 102.0, 98.0, 100.0, 1000.0, kStart + i * kMinute});
                BatchedHost host(into_long, reuse_id);
                host.run(bars.data(), static_cast<int>(bars.size()));
                verify(host, checks);
            } catch (const std::exception& error) {
                checks.require(false, std::string("exception: ") + error.what());
            }
        }
    }
    if (checks.failures == 0) std::puts("batched reversal direction: OK");
    return checks.failures == 0 ? 0 : 1;
}
