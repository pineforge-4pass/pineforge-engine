#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;
const char* scenario = "";

void check(bool ok, const char* expr, int line) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("  FAIL  [%s] %s:%d  %s\n", scenario, __FILE__, line, expr);
}

#define CHECK(expr) check((expr), #expr, __LINE__)

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kTolerance = 1e-12;
constexpr std::int64_t kStart = 1704067200000LL;

bool near_quantity(double actual, double expected) {
    return std::abs(actual - expected) < kTolerance;
}

std::vector<Bar> bars() {
    std::vector<Bar> result;
    for (int index = 0; index < 7; ++index) {
        result.push_back({100.0, 100.0, 100.0, 100.0, 1.0,
                          kStart + static_cast<std::int64_t>(index) * 60000});
    }
    return result;
}

struct OrderCase {
    const char* name;
    bool calc_on_order_fills;
    bool initial_long;
    double first_qty;
    double second_qty;
    double close_qty;
};

class AnyOrderStrategy final : public source::PineStrategyHost {
public:
    explicit AnyOrderStrategy(const OrderCase& spec) : spec_(spec) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = spec.calc_on_order_fills;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.close_entries_rule_any = true;
        config.pyramiding = 2;
        config.margin_long = 0.0;
        config.margin_short = 0.0;
        configure_pine_strategy(config);
        syminfo_mintick_ = 0.01;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && !opened_) {
            strategy_order("First", !spec_.initial_long, spec_.first_qty);
            strategy_order("Second", !spec_.initial_long, spec_.second_qty);
            opened_ = true;
        }
        if (bar_index_ == 2 && !covered_) {
            strategy_close("Second", "partial", spec_.close_qty, kNaN, false);
            strategy_order("Cover", spec_.initial_long,
                           spec_.first_qty + spec_.second_qty);
            covered_ = true;
        }
    }

private:
    const OrderCase& spec_;
    bool opened_ = false;
    bool covered_ = false;
};

void check_order_case(const OrderCase& spec) {
    scenario = spec.name;
    const auto input = bars();
    AnyOrderStrategy strategy(spec);
    strategy.run(input.data(), static_cast<int>(input.size()));

    CHECK(strategy.last_error().empty());
    CHECK(near_quantity(strategy.live_position_size(), 0.0));
    CHECK(strategy.closed_trade_count() == 2);
    if (strategy.closed_trade_count() < 2) return;

    const auto first = strategy.get_trade(0);
    const auto second = strategy.get_trade(1);
    CHECK(first.entry_id == "First");
    CHECK(second.entry_id == "Second");
    CHECK(first.is_long != spec.initial_long);
    CHECK(second.is_long != spec.initial_long);
    CHECK(near_quantity(first.qty, spec.first_qty));
    CHECK(near_quantity(second.qty, spec.second_qty));
    CHECK(first.exit_id == "Cover");
    CHECK(second.exit_id == "Cover");
}

struct TurnCase {
    const char* name;
    double default_qty;
    double quantity_step;
    bool held_long;
};

class DefaultTurnStrategy final : public source::PineStrategyHost {
public:
    explicit DefaultTurnStrategy(const TurnCase& spec) : spec_(spec) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = spec.default_qty;
        config.close_entries_rule_any = true;
        config.pyramiding = 2;
        config.margin_long = 0.0;
        config.margin_short = 0.0;
        configure_pine_strategy(config);
        syminfo_mintick_ = 0.01;
        if (spec.quantity_step > 0.0) set_syminfo_metadata("qty_step", spec.quantity_step);
    }

    double position_before_turn = kNaN;

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && !seeded_) {
            strategy_entry("SeedA", spec_.held_long);
            seeded_ = true;
        }
        if (bar_index_ == 2 && !turned_) {
            position_before_turn = live_position_size();
            strategy_entry("Turn", !spec_.held_long, kNaN, kNaN, kNaN, "old");
            strategy_close_all();
            // Both limits rest; measured on TradingView with owned scripts (2026-12-04).
            strategy_order("Below", spec_.held_long, 1.0, spec_.held_long ? 99.0 : 101.0);
            strategy_order("Above", !spec_.held_long, 1.0, spec_.held_long ? 101.0 : 99.0);
            strategy_entry("Turn", !spec_.held_long, kNaN, kNaN, kNaN, "new");
            turned_ = true;
        }
    }

private:
    const TurnCase& spec_;
    bool seeded_ = false;
    bool turned_ = false;
};

void check_turn_case(const TurnCase& spec) {
    scenario = spec.name;
    const auto input = bars();
    DefaultTurnStrategy strategy(spec);
    strategy.run(input.data(), static_cast<int>(input.size()));

    CHECK(strategy.last_error().empty());
    CHECK(near_quantity(strategy.position_before_turn,
                        (spec.held_long ? 1.0 : -1.0) * spec.default_qty));
    CHECK(near_quantity(strategy.live_position_size(), 0.0));
    CHECK(strategy.closed_trade_count() == 1);
    if (strategy.closed_trade_count() == 0) return;

    const auto first = strategy.get_trade(0);
    CHECK(first.is_long == spec.held_long);
    CHECK(near_quantity(first.qty, spec.default_qty));
    CHECK(first.exit_id == "Turn");
    CHECK(first.exit_comment == "new");
}

}  // namespace

int main() {
    const OrderCase order_cases[] = {
        // strategy.order() nets against its own units and an ANY close applies only to lots still open; measured on TradingView with owned scripts (2026-12-05).
        {"k2_short_off", false, true, 2.0, 3.0, 1.5},
        // strategy.order() nets against its own units and an ANY close applies only to lots still open; measured on TradingView with owned scripts (2026-12-05).
        {"k2_long_off", false, false, 2.0, 3.0, 1.5},
        // calc_on_order_fills leaves the trade list unchanged from the rows without it; measured on TradingView with owned scripts (2026-12-05).
        {"a1_short_on", true, true, 2.0, 3.0, 1.5},
        // calc_on_order_fills leaves the trade list unchanged from the rows without it; measured on TradingView with owned scripts (2026-12-05).
        {"a1_long_on", true, false, 2.0, 3.0, 1.5},
        // strategy.order() nets against its own units and an ANY close applies only to lots still open for another quantity and split; measured on TradingView with owned scripts (2026-12-05).
        {"k2_variant_short", false, true, 3.0, 2.0, 0.75},
        // strategy.order() nets against its own units and an ANY close applies only to lots still open for another quantity and split; measured on TradingView with owned scripts (2026-12-05).
        {"k2_variant_long", false, false, 3.0, 2.0, 0.75},
    };
    for (const auto& spec : order_cases) check_order_case(spec);

    const TurnCase turn_cases[] = {
        // a no-quantity strategy.entry() turn at default quantity 2.5 fills once as the held position's close and opens 0; measured on TradingView with owned scripts (2026-12-04).
        {"a3_quantity_two_and_a_half_long", 2.5, 0.0, true},
        // a no-quantity strategy.entry() turn at default quantity 2.5 fills once as the held position's close and opens 0 on the mirror side; measured on TradingView with owned scripts (2026-12-04).
        {"a3_quantity_two_and_a_half_short", 2.5, 0.0, false},
        // default quantity 1 only reduces the held position and the replacement carries its new comment; measured on TradingView with owned scripts (2026-12-04).
        {"a3_quantity_one_long", 1.0, 1.0, true},
        // default quantity 1 only reduces the held position and the replacement carries its new comment on the mirror side; measured on TradingView with owned scripts (2026-12-04).
        {"a3_quantity_one_short", 1.0, 1.0, false},
    };
    for (const auto& spec : turn_cases) check_turn_case(spec);

    std::printf("test_order_any_default_turn: %d checks, %d failures\n",
                checks, failures);
    return failures == 0 ? 0 : 1;
}
