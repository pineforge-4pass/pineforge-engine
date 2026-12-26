/*
 * Explicit strategy.entry quantity against a quantity step.  The expected floor
 * is derived by integer arithmetic on the decimal digits of the request, so it
 * is independent of the binary64 arithmetic the engine performs.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        ++checks;                                                              \
        if (!(expr)) {                                                         \
            ++failures;                                                        \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
        }                                                                      \
    } while (false)

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// A decimal number as an integer mantissa and a count of fractional digits.
struct Decimal {
    std::int64_t mantissa;
    int places;
};

std::int64_t power10(int places) {
    std::int64_t value = 1;
    for (int i = 0; i < places; ++i) value *= 10;
    return value;
}

double decimal_value(Decimal value) {
    return static_cast<double>(value.mantissa)
        / static_cast<double>(power10(value.places));
}

// The expected quantity: scale the request and the step to one integer
// denominator, divide the integers, and rebuild the largest multiple of the
// step not above the request.
std::int64_t decimal_lots(Decimal quotient, Decimal step) {
    const int places = std::max(quotient.places, step.places);
    const std::int64_t quotient_scaled =
        quotient.mantissa * power10(places - quotient.places);
    const std::int64_t step_scaled =
        step.mantissa * power10(places - step.places);
    return quotient_scaled / step_scaled;
}

double decimal_floor(Decimal quotient, Decimal step) {
    return decimal_value({decimal_lots(quotient, step) * step.mantissa, step.places});
}

double book_floor(Decimal quantity, Decimal step) {
    return decimal_lots(quantity, step) * step.mantissa * power10(8 - step.places) * 1e-8;
}

std::uint64_t bits(double value) {
    std::uint64_t out = 0;
    std::memcpy(&out, &value, sizeof out);
    return out;
}

Bar flat_bar(int index) {
    return Bar{1.0, 1.0, 1.0, 1.0, 1.0, 300000LL * index};
}

std::vector<Bar> opening_bars() {
    return {flat_bar(0), flat_bar(1), flat_bar(2)};
}

std::vector<Bar> oca_bars(int placement_bar = 0) {
    std::vector<Bar> bars;
    for (int i = 0; i <= placement_bar + 3; ++i) bars.push_back(flat_bar(i));
    // The sibling's limit is untouched at placement and on the following bar.
    // Both side mirrors reach it only on the bar where the book is closed.
    bars[placement_bar + 2].high = 1.5;
    bars[placement_bar + 2].low = 0.5;
    return bars;
}

// Opens one long position with an explicit quantity on the first bar and
// closes it on the second.
class ExplicitEntryProbe final : public pineforge::source::PineStrategyHost {
public:
    ExplicitEntryProbe(double requested, double step) : requested_(requested) {
        initial_capital_ = 100.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        margin_long_ = 0.0;
        margin_short_ = 0.0;
        pyramiding_ = 1;
        slippage_ = 0;
        process_orders_on_close_ = true;
        calc_on_order_fills_ = false;
        qty_step_ = step;
        syminfo_.pointvalue = 1.0;
        syminfo_mintick_ = 0.01;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("open", true, kNaN, kNaN, requested_);
        } else if (bar_index_ == 1) {
            strategy_close_all();
        }
    }

    double last_trade_quantity() const {
        if (trade_count() == 0) return kNaN;
        return get_trade(trade_count() - 1).qty;
    }

private:
    double requested_;
};

void check_explicit_entry(const char* row, double request, Decimal requested,
                          Decimal step, bool has_grid = true) {
    std::printf("  %s\n", row);
    const double grid = has_grid ? decimal_value(step) : 0.0;
    ExplicitEntryProbe probe(request, grid);
    const std::vector<Bar> bars = opening_bars();
    probe.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 1);

    if (has_grid) {
        const double expected = decimal_floor(requested, step);
        CHECK(bits(probe.last_trade_quantity()) == bits(expected));
    } else {
        CHECK(bits(probe.last_trade_quantity()) == bits(book_floor(requested, step)));
    }
}

void test_explicit_entry_path() {
    std::printf("test_explicit_entry_path\n");
    const Decimal step{1, 4};

    // At scale 16 the step is 10^12. Integer division gives
    // 33899999999998727 / 1000000000000 = 33899, remainder 999999998727;
    // 33899 * 1000000000000 / 10^16 = 33899 / 10000 = 3.3899.
    // The request is a binary64 literal; its 17-digit mantissa is used only
    // by decimal_floor, never converted to double to construct the request.
    check_explicit_entry("below 3.39, step 0.0001",
                         3.3899999999998727, Decimal{33899999999998727LL, 16},
                         step);

    // At scale 16: 31399999999998727 / 1000000000000 = 31399,
    // remainder 999999998727; 31399 * 1000000000000 / 10^16
    // = 31399 / 10000 = 3.1399.
    check_explicit_entry("below 3.14, step 0.0001",
                         3.1399999999998727, Decimal{31399999999998727LL, 16},
                         step);

    // At scale 4: 339 * 10^2 = 33900; step = 1; 33900 / 1 = 33900
    // lots, so 33900 * 1 / 10^4 = 3.39, preserving the on-grid request.
    check_explicit_entry("on 3.39, step 0.0001",
                         3.39, Decimal{339, 2}, step);

    // At scale 16: 33900000000000006 / 1000000000000 = 33900,
    // remainder 6; 33900 * 1000000000000 / 10^16
    // = 33900 / 10000 = 3.39.
    check_explicit_entry("above 3.39, step 0.0001",
                         3.3900000000000006, Decimal{33900000000000006LL, 16},
                         step);

    // expectation corrected: 3.38999999 -> 3.38999, because the sixth
    // digit of 3.3899999999998727 is in the 0.00001 place.
    check_explicit_entry("below 3.39, zero step",
                         3.3899999999998727, Decimal{33899999999998727LL, 16},
                         {1, 5}, false);
}

// Exercise RAW order admission independently of strategy.entry and its sizing.
// The source quantity stays literal; only its executable units use the lot grid.
class ExplicitOrderProbe final : public pineforge::source::PineStrategyHost {
public:
    ExplicitOrderProbe(double requested, double step, bool is_long, int oca_type = 0,
                       double opposite_units = 0.0)
        : requested_(requested), is_long_(is_long), oca_type_(oca_type),
          opposite_units_(opposite_units) {
        source::PineStrategyConfig config;
        config.initial_capital = 100.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.commission_value = 0.0;
        config.margin_long = 0.0;
        config.margin_short = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        if (step > 0.0) set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        const int placement_bar = opposite_units_ > 0.0 ? 1 : 0;
        const int close_bar = placement_bar + (oca_type_ == 1 ? 2 : 1);
        if (pine_bar_index() == 0 && opposite_units_ > 0.0) {
            strategy_order("seed", !is_long_, opposite_units_);
        }
        if (pine_bar_index() == placement_bar) {
            strategy_order("open", is_long_, requested_, kNaN, kNaN,
                           oca_type_ == 1 ? "cancel" : "", oca_type_);
            if (oca_type_ == 1) {
                strategy_order("sibling", is_long_, 1.0, is_long_ ? 0.5 : 1.5,
                               kNaN, "cancel", 1);
                read_pending_quantity("sibling", sibling_at_placement);
            }
            read_pending_quantity("open", source_quantity);
        }
        if (pine_bar_index() == placement_bar + 1) {
            position_after_primary = live_position_size();
            sibling_pending = read_pending_quantity("sibling", sibling_after_primary);
        }
        if (pine_bar_index() == close_bar) {
            position_before_close = live_position_size();
            strategy_close_all();
        }
    }

    double source_quantity = kNaN;
    double sibling_at_placement = kNaN;
    double sibling_after_primary = 0;
    bool sibling_pending = true;
    double position_after_primary = kNaN;
    double position_before_close = kNaN;

private:
    bool read_pending_quantity(const char* id, double& units) const {
        for (int i = 0; i < pending_order_count(); ++i) {
            pf_pending_order_v1_t row{};
            if (pending_intent_view().copy_v1(i, &row) == 0
                && std::strcmp(row.id, id) == 0) {
                CHECK(row.quantity_intent_kind == 2U);
                units = row.quantity_intent_units;
                return true;
            }
        }
        return false;
    }

    double requested_;
    bool is_long_;
    int oca_type_;
    double opposite_units_;
};

// expectation corrected: trade 2.5 -> RE10024 and no fills, because a plain order rejects a negative size.
void check_negative_order(const ExplicitOrderProbe& probe) {
    const auto failure = run_failure_value_of(probe);
    CHECK(failure.code == RunFailureCode::pine_invalid_argument);
    CHECK(failure.args && *failure.args ==
          "{\"argument\":\"RE10024\",\"function\":\"strategy.order\",\"rule\":\"must_be_positive\"}");
    CHECK(probe.last_error().find("RE10024") != std::string::npos);
    CHECK(probe.trade_count() == 0);
    CHECK(probe.live_position_size() == 0.0);
}

void test_explicit_order_decimal_boundary(const char* cancel_control_row = nullptr) {
    struct Row {
        const char* name;
        double request;
        Decimal magnitude;
        Decimal step;
        bool has_grid;
    };
    const Row rows[] = {
        {"below 3.39, step 0.0001", 3.3899999999998727,
         {33899999999998727LL, 16}, {1, 4}, true},
        {"below 3.14, step 0.0001", 3.1399999999998727,
         {31399999999998727LL, 16}, {1, 4}, true},
        {"below 0.03683, step 0.00001", 0.036829999999999,
         {36829999999999LL, 15}, {1, 5}, true},
        {"on-grid control", 3.39, {339, 2}, {1, 4}, true},
        {"above-grid control", 3.3900000000000006,
         {33900000000000006LL, 16}, {1, 4}, true},
        {"non-decimal grid control", 1.125, {1125, 3}, {25, 2}, true},
        // The same 0.00001 cut as the entry above, including with a sibling.
        {"gridless control", 3.3899999999998727,
         {33899999999998727LL, 16}, {1, 5}, false},
        {"negative-qty control", -2.625, {2625, 3}, {25, 2}, true},
    };
    const auto bars = opening_bars();
    if (!cancel_control_row) for (const auto& row : rows) {
        for (bool is_long : {true, false}) {
            std::printf("  strategy.order %s %s\n", is_long ? "long" : "short", row.name);
            const double step = row.has_grid ? decimal_value(row.step) : 0.0;
            // Integer decimal division is independent of both engine floors.
            const double expected = row.has_grid
                ? decimal_floor(row.magnitude, row.step) : book_floor(row.magnitude, row.step);
            ExplicitOrderProbe probe(row.request, step, is_long);
            probe.run(bars.data(), static_cast<int>(bars.size()));
            if (row.request < 0) {
                check_negative_order(probe);
                continue;
            }
            CHECK(probe.last_error().empty());
            CHECK(bits(probe.source_quantity) == bits(row.request));
            CHECK(bits(probe.position_before_close) == bits(is_long ? expected : -expected));
            CHECK(probe.trade_count() == 1);
            CHECK(probe.live_position_size() == 0.0);
            if (probe.trade_count() != 1) continue;
            const auto trade = probe.get_trade(0);
            CHECK(bits(trade.qty) == bits(expected));
            CHECK(trade.is_long == is_long);
            CHECK(trade.entry_id == "open");
            CHECK(trade.entry_time == bars[0].timestamp);
            CHECK(trade.exit_time == bars[1].timestamp);
            CHECK(!trade.open_at_end);
        }
    }
    const auto cancel_bars = oca_bars();
    bool matched = false;
    for (const auto& row : rows) {
        if (cancel_control_row && std::strcmp(cancel_control_row, row.name) != 0) continue;
        matched = true;
        for (bool is_long : {true, false}) {
            std::printf("  strategy.order oca.cancel %s %s\n",
                        is_long ? "long" : "short", row.name);
            const double step = row.has_grid ? decimal_value(row.step) : 0.0;
            const Decimal grid = row.step;
            const auto primary = decimal_lots(row.magnitude, grid);
            const auto h = grid.mantissa * power10(8 - grid.places);
            // A selected cancellation-only control also runs on the earlier
            // unfloored tree. Its quantities must equal either the independent
            // decimal floor or the raw input magnitude. The default matrix
            // always requires the exact floor, including the above-grid row.
            const auto matches_units = [&](double actual, bool sibling = false) {
                // Rule 18 books the total whole step count as a whole number of 0.00000001 units.
                const auto total = primary + (sibling ? 100000000 / h : 0);
                return bits(actual) == bits((total * h) * 1e-8)
                    || (cancel_control_row
                        && bits(actual) == bits(std::abs(row.request) + sibling));
            };
            ExplicitOrderProbe probe(row.request, step, is_long, 1);
            probe.run(cancel_bars.data(), static_cast<int>(cancel_bars.size()));
            if (row.request < 0) {
                check_negative_order(probe);
                continue;
            }
            CHECK(probe.last_error().empty());
            CHECK(bits(probe.source_quantity) == bits(row.request));
            CHECK(bits(probe.sibling_at_placement) == bits(1.0));
            // A market order belongs to no group: the limit it names one with
            // keeps working and adds its lot when its price is reached.
            CHECK(probe.sibling_pending);
            CHECK(bits(probe.sibling_after_primary) == bits(1.0));
            CHECK(matches_units(is_long ? probe.position_after_primary
                                        : -probe.position_after_primary));
            CHECK(matches_units(is_long ? probe.position_before_close
                                        : -probe.position_before_close, true));
            CHECK(probe.trade_count() == 2);
            CHECK(probe.live_position_size() == 0.0);
            if (probe.trade_count() != 2) continue;
            const auto added = probe.get_trade(1);
            CHECK(bits(added.qty) == bits(1.0));
            CHECK(added.is_long == is_long);
            CHECK(added.entry_id == "sibling");
            CHECK(added.entry_time == cancel_bars[2].timestamp);
            CHECK(added.exit_time == cancel_bars[2].timestamp);
            CHECK(!added.open_at_end);
            const auto trade = probe.get_trade(0);
            CHECK(matches_units(trade.qty));
            CHECK(trade.is_long == is_long);
            CHECK(trade.entry_id == "open");
            CHECK(trade.entry_time == cancel_bars[0].timestamp);
            CHECK(trade.exit_time == cancel_bars[2].timestamp);
            CHECK(!trade.open_at_end);
        }
    }
    CHECK(matched);
}

void test_oca_cancel_floored_opposite_bound() {
    const double request = 2.625;
    const double step = decimal_value({25, 2});
    const double executable = decimal_floor({2625, 3}, {25, 2});
    const double opposite_units = decimal_value({1, 0});
    const auto bars = oca_bars(1);
    CHECK(opposite_units < executable);
    for (bool is_long : {true, false}) {
        std::printf("  strategy.order oca.cancel opposite bound %s\n",
                    is_long ? "long" : "short");
        ExplicitOrderProbe probe(request, step, is_long, 1, opposite_units);
        probe.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(probe.last_error().empty());
        CHECK(bits(probe.source_quantity) == bits(request));
        CHECK(bits(probe.sibling_at_placement) == bits(1.0));
        // expectation corrected: flat -> the signed remainder, because the
        // whole raw order trades and only the held part closes the seed.
        // Derived, not measured: 2.625 rounds down to 2.5 in quarter steps,
        // so the primary order closes one unit and opens 1.5 on bar 1.
        const double remainder = executable - opposite_units;
        const double position = is_long ? remainder : -remainder;
        CHECK(bits(probe.position_after_primary) == bits(position));
        // The market order left the limit alone, so its lot joins the book.
        CHECK(probe.sibling_pending);
        CHECK(bits(probe.sibling_after_primary) == bits(1.0));
        CHECK(bits(probe.position_before_close) == bits(position + (is_long ? 1.0 : -1.0)));
        CHECK(probe.live_position_size() == 0.0);
        CHECK(probe.trade_count() == 3);
        if (probe.trade_count() != 3) continue;
        const auto seed = probe.get_trade(0);
        CHECK(bits(seed.qty) == bits(opposite_units));
        CHECK(seed.is_long == !is_long);
        CHECK(seed.entry_id == "seed");
        CHECK(seed.entry_time == bars[0].timestamp);
        CHECK(seed.exit_time == bars[1].timestamp);
        CHECK(!seed.open_at_end);
        const auto opened = probe.get_trade(1);
        CHECK(bits(opened.qty) == bits(remainder));
        CHECK(opened.is_long == is_long);
        CHECK(opened.entry_id == "open");
        CHECK(opened.entry_time == bars[1].timestamp);
        CHECK(opened.exit_time == bars[3].timestamp);
        CHECK(!opened.open_at_end);
        const auto added = probe.get_trade(2);
        CHECK(bits(added.qty) == bits(1.0));
        CHECK(added.is_long == is_long);
        CHECK(added.entry_id == "sibling");
        CHECK(added.entry_time == bars[3].timestamp);
        CHECK(added.exit_time == bars[3].timestamp);
        CHECK(!added.open_at_end);
    }
}

// Cash and percent sizing use the declared lot size or the first six digits.
class CashPercentStepProbe final : public pineforge::source::PineStrategyHost {
public:
    CashPercentStepProbe(QtyType qty_type, double qty_value, bool is_long,
                         const char* metadata_key, double step)
        : is_long_(is_long) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(qty_type);
        config.default_qty_value = qty_value;
        config.pyramiding = 4;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = 0.0;
        config.margin_short = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        syminfo_.pointvalue = 1.0;
        syminfo_mintick_ = 0.01;
        if (metadata_key != nullptr && step > 0.0) {
            set_syminfo_metadata(metadata_key, step);
        }
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry(is_long_ ? "L" : "S", is_long_);
        } else if (pine_bar_index() == 2) {
            strategy_close_all();
        }
    }

private:
    bool is_long_;
};

void test_cash_and_percent_qty_step_floor() {
    std::printf("test_cash_and_percent_qty_step_floor\n");
    struct Row {
        const char* label;
        QtyType qty_type;
        double qty_value;
        double cash_budget;
        double entry_price;
        double price_delta;
        double expected_qty;
        double expected_value;
        double expected_pnl;
        const char* metadata_key;
        double step;
    };
    // The prices are made up. 10000 / 2460.50 = 4.06421459 and 5000 / 2445.60 = 2.04448806 are cut
    // to the step, never rounded to the nearest one: 2.0444, and not 2.0445.
    // expectation corrected: the sizes and prices of the old bars -> those below, because the prices are made up.
    const Row rows[] = {
        {"cash full qty_step 0.0001", QtyType::CASH, 10000.0, 10000.0,
         2460.50, 9.0, 4.0642, 9999.9641, 36.5778, "qty_step", 0.0001},
        {"percent full qty_step 0.0001", QtyType::PERCENT_OF_EQUITY, 10.0, 10000.0,
         2460.50, 9.0, 4.0642, 9999.9641, 36.5778, "qty_step", 0.0001},
        {"cash full mincontract 0.0001", QtyType::CASH, 10000.0, 10000.0,
         2460.50, 9.0, 4.0642, 9999.9641, 36.5778, "mincontract", 0.0001},
        {"percent full mincontract 0.0001", QtyType::PERCENT_OF_EQUITY, 10.0, 10000.0,
         2460.50, 9.0, 4.0642, 9999.9641, 36.5778, "mincontract", 0.0001},
        {"cash full no-step control", QtyType::CASH, 10000.0, 10000.0,
         2460.50, 9.0, 4.0642, 9999.9641, 36.5778, nullptr, 0.0},
        {"percent full no-step control", QtyType::PERCENT_OF_EQUITY, 10.0, 10000.0,
         2460.50, 9.0, 4.0642, 9999.9641, 36.5778, nullptr, 0.0},
        {"cash halved qty_step 0.0001", QtyType::CASH, 5000.0, 5000.0,
         2445.60, 10.0, 2.0444, 4999.78464, 20.444, "qty_step", 0.0001},
        {"percent halved qty_step 0.0001", QtyType::PERCENT_OF_EQUITY, 5.0, 5000.0,
         2445.60, 10.0, 2.0444, 4999.78464, 20.444, "qty_step", 0.0001},
        {"cash halved no-step control", QtyType::CASH, 5000.0, 5000.0,
         2445.60, 10.0, 2.0444, 4999.78464, 20.444, nullptr, 0.0},
        {"percent halved no-step control", QtyType::PERCENT_OF_EQUITY, 5.0, 5000.0,
         2445.60, 10.0, 2.0444, 4999.78464, 20.444, nullptr, 0.0},
    };
    for (const Row& row : rows) {
        for (bool is_long : {true, false}) {
            std::printf("  %s %s\n", row.label, is_long ? "long" : "short");
            const double exit_price = is_long
                ? row.entry_price + row.price_delta
                : row.entry_price - row.price_delta;
            const std::vector<Bar> bars = {
                {row.entry_price, row.entry_price, row.entry_price, row.entry_price, 1.0, 0},
                {row.entry_price, row.entry_price, row.entry_price, row.entry_price, 1.0, 300000LL},
                {exit_price, exit_price, exit_price, exit_price, 1.0, 600000LL},
                {exit_price, exit_price, exit_price, exit_price, 1.0, 900000LL},
            };
            CashPercentStepProbe probe(row.qty_type, row.qty_value, is_long,
                                       row.metadata_key, row.step);
            probe.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(probe.last_error().empty());
            CHECK(probe.trade_count() == 1);
            if (probe.trade_count() != 1) continue;
            const auto trade = probe.get_trade(0);
            CHECK(trade.is_long == is_long);
            CHECK(!trade.open_at_end);
            if (row.step > 0.0) {
                CHECK(std::fabs(trade.qty - row.expected_qty) <= 1e-12);
                CHECK(std::fabs(trade.qty * trade.entry_price - row.expected_value) <= 1e-6);
                CHECK(std::fabs(trade.pnl - row.expected_pnl) <= 1e-6);
            } else {
                // expectation corrected: 4.06421459 -> 4.06421, because 10000 / 2460.50
                // cuts at 0.00001; 5000 / 2445.60 likewise cuts 2.04448806 -> 2.04448.
                const auto units = row.cash_budget == 10000 ? 406'421'000 : 204'448'000;
                CHECK(trade.qty > row.expected_qty);
                CHECK(trade.qty == units * 1e-8);
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        test_explicit_entry_path();
        test_explicit_order_decimal_boundary();
        test_oca_cancel_floored_opposite_bound();
        test_cash_and_percent_qty_step_floor();
    } else if (argc == 3 && std::strcmp(argv[1], "--oca-cancel-control") == 0) {
        test_explicit_order_decimal_boundary(argv[2]);
    } else {
        std::fprintf(stderr, "usage: %s [--oca-cancel-control ROW]\n", argv[0]);
        return 2;
    }
    std::printf("\n=== Results: %d checks, %d failures ===\n",
                checks, failures);
    return failures == 0 ? 0 : 1;
}
