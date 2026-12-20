#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

using namespace pineforge;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;

#define CHECK(expression) do { ++checks; if (!(expression)) { \
    ++failures; std::fprintf(stderr, "FAIL %s:%d: %s\n", \
                             __FILE__, __LINE__, #expression); } } while (false)

std::uint64_t bits(double value) {
    std::uint64_t result = 0;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

class F7Route final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("old", true, kNaN, kNaN, 1.0);
        if (bar_index_ == 1) strategy_entry("flip", false, kNaN, kNaN, 0.1);
    }
};

class F8Route final : public source::PineStrategyHost {
public:
    F8Route() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.1;
        config.pyramiding = 1;
        config.calc_on_order_fills = true;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("old", true, kNaN, kNaN, 1.0);
        if (bar_index_ == 1 && !race_issued_) {
            race_issued_ = true;
            strategy_entry("first", false);
            strategy_exit("first-x", "first", 1.0, 200.0);
            strategy_entry("second", false, kNaN, 50.0);
            strategy_exit("second-x", "second", 1.0, 200.0);
        }
    }

private:
    bool race_issued_ = false;
};

class PercentProjectionRoute final : public source::PineStrategyHost {
public:
    PercentProjectionRoute() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'012.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 6.0;
        config.pyramiding = 100;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("one", true, kNaN, kNaN, 1.0);
        if (bar_index_ == 1) strategy_entry("three", true, kNaN, kNaN, 3.0);
        if (bar_index_ == 2) {
            strategy_entry("percent-flip", false, kNaN, kNaN, 50.0, "", "", 0,
                           static_cast<int>(QtyType::PERCENT_OF_EQUITY));
        }
    }

    double realized_balance() const { return closed_trade_equity(); }
};

void exact_reversal_state_is_observed() {
    const Bar basic[] = {
        {100, 100, 100, 100, 1, 1'000},
        {100, 100, 100, 100, 1, 2'000},
        {90, 90, 90, 90, 1, 3'000},
        {90, 90, 90, 90, 1, 4'000},
    };
    F7Route f7;
    f7.run(basic, 4);
    CHECK(f7.last_error().empty());
    CHECK(bits(std::abs(f7.physical_position().signed_units))
          == UINT64_C(0x3fb999999999999a));

    F8Route f8;
    f8.run(basic, 4);
    CHECK(f8.last_error().empty());
    // "first" closes the held unit and opens its own 1.1; "second" never
    // reaches its stop. Derived from the recorded entry rule, not measured.
    if (bits(std::abs(f8.physical_position().signed_units)) != bits(1.1)) {
        std::fprintf(stderr, "F8 diagnostic: position=%.17g bits=%016llx trades=%d\n",
                     f8.physical_position().signed_units,
                     static_cast<unsigned long long>(bits(
                         std::abs(f8.physical_position().signed_units))),
                     f8.trade_count());
    }
    CHECK(bits(std::abs(f8.physical_position().signed_units)) == bits(1.1));

    const Bar percent_bars[] = {
        {100, 100, 100, 100, 1, 1'000},
        {100, 100, 100, 100, 1, 2'000},
        {100, 100, 100, 100, 1, 3'000},
        {110, 110, 110, 110, 1, 4'000},
        {110, 110, 110, 110, 1, 5'000},
    };
    PercentProjectionRoute percent;
    percent.run(percent_bars, 5);
    CHECK(percent.last_error().empty());
    // Derived, not measured: a script's entry has no size type of its own.
    // Recorded on TradingView for the default percent size with a cash fee,
    // turns included: the equity counts every paid fee, and the order's own
    // fee comes off. Here (1000 * 50% - 6) / 100 = 4.94 units.
    CHECK(bits(std::abs(percent.physical_position().signed_units))
          == bits(4.94));
    CHECK(percent.trade_count() == 2);
    if (percent.trade_count() == 2) {
        // Derived, not measured: the reversal spreads the fee of 6 over
        // 4 + 4.94 units, so the first unit pays r(6 / 8.94).
        // expectation corrected: 6 / 8.94 -> 0.6711409396, because rule 17 rounds each lot's share.
        CHECK(std::abs((percent.get_trade(0).commission - 6.0)
                       - 0.6711409396) < 1e-12);
        CHECK(percent.get_trade(1).commission == 6.0 + 2.013422819);
    }
    // Opening fees and the gain leave 1040. The two lots closed one and three units.
    // expectation corrected: 24 / 8.94 -> 0.6711409396 + 2.013422819, because each lot pays its own rounded share.
    CHECK(std::abs(percent.realized_balance() - (1040.0 - 0.6711409396 - 2.013422819)) < 1e-12);
}

// Half of the equity, from flat, as an add or as a turn. The size is the
// declared default or comes with the call.
class HalfEquity final : public source::PineStrategyHost {
public:
    HalfEquity(CommissionType fee, double held, bool typed) : held_(held), typed_(typed) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000.0;
        config.default_qty_type = static_cast<int>(typed ? QtyType::FIXED
                                                         : QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = typed ? 1.0 : 50.0;
        config.commission_type = static_cast<int>(fee);
        config.commission_value = 6.0;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && held_ != 0.0)
            strategy_entry("held", held_ > 0.0, kNaN, kNaN, std::abs(held_));
        if (bar_index_ != 1) return;
        if (typed_) {
            strategy_entry("half", true, kNaN, kNaN, 50.0, "", "", 0,
                           static_cast<int>(QtyType::PERCENT_OF_EQUITY));
        } else {
            strategy_entry("half", true);
        }
    }

private:
    const double held_;
    const bool typed_;
};

void typed_percent_is_sized_like_the_default() {
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 1'000},
        {100, 100, 100, 100, 1, 2'000},
        {100, 100, 100, 100, 1, 3'000},
        {100, 100, 100, 100, 1, 4'000},
    };
    for (auto fee : {CommissionType::PERCENT, CommissionType::CASH_PER_ORDER,
                     CommissionType::CASH_PER_CONTRACT}) {
        for (double held : {0.0, 1.0, -1.0}) {
            HalfEquity declared(fee, held, false);
            HalfEquity typed(fee, held, true);
            declared.run(bars, 4);
            typed.run(bars, 4);
            CHECK(declared.last_error().empty() && typed.last_error().empty());
            const double expected = declared.physical_position().signed_units;
            const double actual = typed.physical_position().signed_units;
            // Half of 1000 at 100, less fees, is between four and five units.
            const double held_on_side = held > 0.0 ? held : 0.0;
            CHECK(expected > 4.0 + held_on_side && expected < 5.0 + held_on_side);
            CHECK(std::abs(actual - expected) < 1e-12);
            if (!(std::abs(actual - expected) < 1e-12)) {
                std::fprintf(stderr, "fee type %d, held %g: typed %.17g, default %.17g\n",
                             static_cast<int>(fee), held, actual, expected);
            }
        }
    }
}
} // namespace

int main() {
    exact_reversal_state_is_observed();
    typed_percent_is_sized_like_the_default();
    std::printf("L8b exact reversal literals: %d checks, %d failures\n",
                checks, failures);
    return failures == 0 ? 0 : 1;
}
