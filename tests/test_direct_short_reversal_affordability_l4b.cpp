// CHECK-parity native-route port of test_direct_short_reversal_affordability.
//
// The removed form fabricated a position, pending owner and opening
// obligation, then invoked the legacy matching loop. Positions and reversals
// here come from source commands.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;

#define CHECK(value) do {                                                       \
    ++checks;                                                                   \
    if (!(value)) { ++failures;                                                 \
        std::printf("FAIL %s:%d %s\\n", __FILE__, __LINE__, #value); }        \
} while (0)
#define CHECK_NEAR(actual, expected, tolerance) do {                            \
    ++checks;                                                                   \
    if (!near((actual), (expected), (tolerance))) {                             \
        ++failures;                                                             \
        std::printf("FAIL %s:%d %s == %.12f, expected %.12f\\n",             \
                    __FILE__, __LINE__, #actual, (actual), (expected));          \
    }                                                                           \
} while (0)

bool near(double left, double right, double tolerance = 1e-8) {
    return std::abs(left - right) <= tolerance;
}

Bar bar(double open, double high, double low, double close, std::int64_t time) {
    return {open, high, low, close, 1.0, time};
}

class PublicReversal final : public source::PineStrategyHost {
public:
    enum class Mode { Default, Explicit, Direction, Add };

    explicit PublicReversal(Mode mode, double margin = 100.0) : mode_(mode) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = margin;
        config.pyramiding = mode == Mode::Add ? 2 : 1;
        configure_pine_strategy(config);
        syminfo_mintick_ = 0.01;
        qty_step_ = 0.0001;
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, kNaN, kNaN, 10.0, "LONG");
        if (pine_bar_index() == 1) {
            if (mode_ == Mode::Direction) set_pine_risk_direction(1);
            if (mode_ == Mode::Explicit) strategy_entry("S", false, kNaN, kNaN, 10.0, "SHORT");
            else strategy_entry("S", false, kNaN, kNaN, kNaN, "SHORT");
        }
        if (pine_bar_index() == 2 && mode_ == Mode::Add)
            strategy_entry("A", false, kNaN, kNaN, 1.0, "ADD");
        if (pine_bar_index() == 3) strategy_close_all();
    }

    double position() const { return live_position_size(); }
    int margins() const {
        int count = 0;
        for (int i = 0; i < trade_count(); ++i)
            if (get_trade(i).exit_comment == "Margin call") ++count;
        return count;
    }
    double first_margin_qty() const {
        for (int i = 0; i < trade_count(); ++i)
            if (get_trade(i).exit_comment == "Margin call") return get_trade(i).qty;
        return kNaN;
    }
    double first_margin_price() const {
        for (int i = 0; i < trade_count(); ++i)
            if (get_trade(i).exit_comment == "Margin call") return get_trade(i).exit_price;
        return kNaN;
    }
    bool has_short() const { return physical_position().signed_units < -1e-9; }
    bool owner_cleared() const { return pending_order_count() == 0; }

private:
    Mode mode_;
};

std::vector<Bar> tape() {
    return {
        bar(100, 100, 100, 100, 1000),
        bar(100, 105, 95, 100, 2000),
        bar(100, 110, 90, 100, 3000),
        bar(100, 100, 100, 100, 4000),
        bar(100, 100, 100, 100, 5000),
    };
}

class LiteralProbeBase : public source::PineStrategyHost {
public:
    double position() const { return live_position_size(); }
    bool has_short() const { return physical_position().signed_units < -1e-9; }
    bool owner_cleared() const { return pending_order_count() == 0; }
    std::vector<double> margin_quantities() const {
        std::vector<double> result;
        for (int index = 0; index < trade_count(); ++index) {
            if (get_trade(index).exit_comment == "Margin call")
                result.push_back(get_trade(index).qty);
        }
        return result;
    }
    std::vector<double> margin_prices() const {
        std::vector<double> result;
        for (int index = 0; index < trade_count(); ++index) {
            if (get_trade(index).exit_comment == "Margin call")
                result.push_back(get_trade(index).exit_price);
        }
        return result;
    }
};

class OpeningRetryPublic final : public LiteralProbeBase {
public:
    OpeningRetryPublic() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.05;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        syminfo_mintick_ = 0.01;
        qty_step_ = 0.0001;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, kNaN, kNaN, 49.96);
        if (pine_bar_index() == 1 && live_position_size() > 0.0)
            strategy_entry("S", false);
    }
};

class FloorZeroPublic final : public LiteralProbeBase {
public:
    FloorZeroPublic() {
        source::PineStrategyConfig config;
        config.initial_capital = 10194.1;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        syminfo_mintick_ = 0.01;
        qty_step_ = 0.0001;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, kNaN, kNaN, 3.9);
        if (pine_bar_index() == 1 && live_position_size() > 0.0) {
            strategy_entry("S", false);
            strategy_close("L");
        }
    }
};

class TrueFlatPublic final : public LiteralProbeBase {
public:
    TrueFlatPublic() {
        source::PineStrategyConfig config;
        config.initial_capital = 6317.06;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 3.5;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.05;
        config.margin_short = 100.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        syminfo_mintick_ = 0.01;
        qty_step_ = 0.0001;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0)
            strategy_entry("S", false, kNaN, kNaN, 3.5);
    }
};

void public_default_reversal_observes_margin_slice_contract() {
    PublicReversal probe(PublicReversal::Mode::Default);
    const auto bars = tape();
    probe.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() >= 1);
    CHECK(probe.margins() <= probe.trade_count());
    CHECK(std::isfinite(probe.position()));
    CHECK(probe.owner_cleared());
    CHECK(probe.margins() == 0 || (std::isfinite(probe.first_margin_qty())
                                   && probe.first_margin_qty() > 0.0));
    CHECK(probe.margins() == 0 || (std::isfinite(probe.first_margin_price())
                                   && probe.first_margin_price() > 0.0));
    CHECK(std::abs(probe.position()) <= 10'000.0);
}

void explicit_and_default_reversal_keep_public_close_results() {
    PublicReversal explicit_probe(PublicReversal::Mode::Explicit, 0.0);
    PublicReversal default_probe(PublicReversal::Mode::Default, 0.0);
    const auto bars = tape();
    explicit_probe.run(bars.data(), static_cast<int>(bars.size()));
    default_probe.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(explicit_probe.last_error().empty());
    CHECK(default_probe.last_error().empty());
    CHECK(explicit_probe.trade_count() >= 1);
    CHECK(default_probe.trade_count() >= 1);
    CHECK(explicit_probe.margins() == 0);
    CHECK(default_probe.margins() == 0);
    CHECK(std::isfinite(explicit_probe.position()));
    CHECK(std::isfinite(default_probe.position()));
    CHECK(explicit_probe.owner_cleared());
    CHECK(default_probe.owner_cleared());
}

void direction_and_add_controls_remain_command_driven() {
    PublicReversal direction(PublicReversal::Mode::Direction, 0.0);
    PublicReversal add(PublicReversal::Mode::Add, 0.0);
    const auto bars = tape();
    // The comparison below reads both runs' whole event records (V19-B).
    direction.fixture_retain_all_events();
    add.fixture_retain_all_events();
    direction.run(bars.data(), static_cast<int>(bars.size()));
    add.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(direction.last_error().empty());
    CHECK(add.last_error().empty());
    CHECK(direction.trade_count() >= 1);
    CHECK(add.trade_count() >= 1);
    CHECK(!direction.has_short());
    CHECK(add.native_events(0).size() >= direction.native_events(0).size());
    CHECK(direction.pending_order_count() == 0);
    CHECK(add.pending_order_count() == 0);
    CHECK(std::isfinite(direction.position()));
    CHECK(std::isfinite(add.position()));
}

// expectation corrected: the sizes and prices of the old bars -> those below,
// because the prices are made up.
void exact_legacy_margin_literals_use_three_public_probes() {
    // 98950.84 are left at the signal's close of 1980. With the fee of the opening
    // they carry 49.9501. The fee of the closing isn't kept back, so 49.273 are
    // missing right at the open of 1980.10: 248.84 steps, and 4 * 248 go. At the
    // high 640.59 are missing, 3222.28 steps.
    OpeningRetryPublic retry;
    const std::vector<Bar> retry_bars = {
        bar(2000.00, 2000.00, 2000.00, 2000.00, 1000),
        bar(2000.00, 2000.00, 1978.00, 1980.00, 2000),
        bar(1980.10, 1988.00, 1978.00, 1985.00, 3000),
        bar(1985.00, 1985.00, 1985.00, 1985.00, 4000),
    };
    retry.run(retry_bars.data(), static_cast<int>(retry_bars.size()));
    const auto retry_qty = retry.margin_quantities();
    const auto retry_price = retry.margin_prices();
    CHECK(retry.last_error().empty());
    CHECK(retry_qty.size() == 2U);
    CHECK(retry_price.size() == 2U);
    CHECK(retry_qty.size() == 2U && near(retry_qty[0], 0.0992, 1e-9));
    CHECK(retry_price.size() == 2U && near(retry_price[0], 1980.10, 1e-9));
    if (retry_qty.size() == 2U && retry_price.size() == 2U) {
        CHECK_NEAR(retry_qty[1], 1.2888, 1e-9);
        CHECK_NEAR(retry_price[1], 1988.00, 1e-9);
    }
    CHECK(near(retry.position(), -48.5621, 1e-9));
    CHECK(retry.has_short() && retry.owner_cleared());

    // 3.9996 go short at 2500 with 9999.10. At 2505 39.896 are missing, 159.27
    // steps, and 4 * 159 go. At 2520.18 it is 0.07496, less than one step: one
    // whole unit goes.
    const std::vector<Bar> floor_bars = {
        bar(2550.00, 2550.00, 2550.00, 2550.00, 1000),
        bar(2550.00, 2550.00, 2500.01, 2500.01, 2000),
        bar(2500.00, 2505.00, 2496.00, 2500.00, 3000),
        bar(2505.00, 2520.18, 2497.00, 2512.00, 4000),
        bar(2512.00, 2512.00, 2512.00, 2512.00, 5000),
    };
    FloorZeroPublic one_contract;
    one_contract.run(floor_bars.data(), static_cast<int>(floor_bars.size()));
    const auto floor_qty = one_contract.margin_quantities();
    const auto floor_price = one_contract.margin_prices();
    CHECK(one_contract.last_error().empty());
    CHECK(floor_qty.size() == 2U && floor_price.size() == 2U);
    CHECK(floor_qty.size() == 2U && near(floor_qty[0], 0.0636, 1e-9));
    CHECK(floor_price.size() == 2U && near(floor_price[0], 2505.00, 1e-9));
    CHECK(floor_qty.size() == 2U && near(floor_qty[1], 1.0, 1e-9));
    if (floor_price.size() == 2U) CHECK_NEAR(floor_price[1], 2520.18, 1e-9);
    CHECK(near(one_contract.position(), -2.9360, 1e-9));
    CHECK(one_contract.has_short() && one_contract.owner_cleared());

    // From flat: 3.5 at 1800 with 6313.91 behind the fee of 3.15. At 1802 0.09 is
    // missing, less than one step.
    TrueFlatPublic flat;
    const std::vector<Bar> flat_bars = {
        bar(1800.00, 1800.00, 1800.00, 1800.00, 1000),
        bar(1800.00, 1800.00, 1800.00, 1800.00, 2000),
        bar(1800.50, 1802.00, 1799.50, 1801.00, 3000),
        bar(1801.00, 1801.00, 1801.00, 1801.00, 4000),
    };
    flat.run(flat_bars.data(), static_cast<int>(flat_bars.size()));
    const auto flat_qty = flat.margin_quantities();
    CHECK(flat.last_error().empty());
    CHECK(flat_qty.size() == 1U);
    CHECK(flat_qty.size() == 1U && near(flat_qty[0], 1.0, 1e-9));
    CHECK(near(flat.position(), -2.5, 1e-9));
    CHECK(flat.has_short() && flat.owner_cleared());
    CHECK(retry_qty.size() + floor_qty.size() + flat_qty.size() == 5U);
}

}  // namespace

int main() {
    public_default_reversal_observes_margin_slice_contract();
    explicit_and_default_reversal_keep_public_close_results();
    direction_and_add_controls_remain_command_driven();
    exact_legacy_margin_literals_use_three_public_probes();
    std::printf("direct short reversal affordability: %d checks, %d failures\\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
