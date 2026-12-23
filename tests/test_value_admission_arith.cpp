// Raw-argument overflow through real source command doors.
// Written before the checked header / adapter changes; expectations come
// from revision 3 section 4. The supervisor builds and runs these rows.
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "order_link_replay.hpp"
#include "../src/source/pine_checked_arith.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <string>

using namespace pineforge;

namespace {
int failures = 0;
const char* row = "";
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kMax = std::numeric_limits<double>::max();
constexpr std::int64_t kTime = 1700000040000LL;

#define CHECK(expr) do { if (!(expr)) {                                      \
    std::fprintf(stderr, "FAIL [%s] %s:%d %s\n", row, __FILE__, __LINE__, #expr); \
    ++failures;                                                             \
} } while (0)

bool same_bits(double a, double b) {
    std::uint64_t left = 0, right = 0;
    std::memcpy(&left, &a, sizeof left);
    std::memcpy(&right, &b, sizeof right);
    return left == right;
}

Bar bar(int index, double price = 100.0) {
    return Bar{price, price, price, price, 1.0,
               kTime + static_cast<std::int64_t>(index) * 60000};
}

// Frozen pre-change arithmetic, including the original operation order.
// These calculate an oracle; none reads a product result or substitutes a
// fixture's expected numeric value for an input.
double old_level(double level, double tick) {
    if (!std::isfinite(level)) return level;
    int digits = -1;
    if (std::isfinite(tick) && tick > 0.0) {
        double scaled = tick;
        for (int d = 0; d <= 10; ++d) {
            const double k = std::floor(scaled + 0.5);
            if (k >= 1.0 && std::abs(scaled - k) <= 1e-6 * k) { digits = d; break; }
            scaled *= 10.0;
        }
    }
    if (digits < 0) return level;
    double scale = 1.0;
    for (int d = 0; d < digits; ++d) scale *= 10.0;
    const double point = 1.0 / scale;
    const double points = level / point;
    const double grid = std::floor(points + 0.5);
    return std::abs(points - grid) <= 0.01 / scale ? grid / scale : level;
}

double old_decimal_tick(double value, double tick) {
    const double k = std::floor(value / tick + 0.5);
    const double inverse = 1.0 / tick;
    const double n = std::floor(inverse + 0.5);
    if (n > 0.0 && std::abs(inverse - n) <= 1e-6 * n) return k / n;
    return k * tick;
}

double old_bar_tick(double value, double tick) {
    const double k = std::floor(value / tick + 0.5);
    if (k * tick == value) return value;
    return old_decimal_tick(value, tick);
}

double old_directional(double value, double tick, bool upward) {
    const double scaled = value / tick;
    return (upward ? std::ceil(scaled - 1e-9) : std::floor(scaled + 1e-9)) * tick;
}

double old_threshold(double level, double tick, bool buy, bool limit) {
    if (!std::isfinite(level) || !std::isfinite(tick) || tick <= 0.0) return level;
    if (level <= 0.0) return 0.0;
    const bool upward = limit ? !buy : buy;
    double scaled = level / tick;
    const double inverse = 1.0 / tick;
    const double n = std::floor(inverse + 0.5);
    if (n > 0.0 && std::abs(inverse - n) <= 1e-6 * n) {
        scaled = level * n;
        const double nearest = std::floor(scaled + 0.5);
        if (old_bar_tick(level, tick) == level) scaled = nearest;
    }
    const double target = upward ? std::ceil(scaled - 1e-12) : std::floor(scaled + 1e-12);
    const double grid = target * tick;
    double threshold = grid + (upward ? -0.5 : 0.5) * tick;
    const auto reaches = [&](double price) {
        const double rounded = std::floor(price / tick + 0.5);
        return upward ? rounded >= target : rounded <= target;
    };
    for (int i = 0; i < 16 && !reaches(threshold); ++i)
        threshold = std::nextafter(threshold, upward ? kInf : -kInf);
    for (int i = 0; i < 16; ++i) {
        const double candidate = std::nextafter(threshold, upward ? -kInf : kInf);
        if (!reaches(candidate)) break;
        threshold = candidate;
    }
    return threshold;
}

enum class Door { EntryLimit, EntryStop, OrderLimit, OrderStop };
bool is_limit(Door d) { return d == Door::EntryLimit || d == Door::OrderLimit; }
bool is_entry(Door d) { return d == Door::EntryLimit || d == Door::EntryStop; }

class PriceHost final : public source::PineStrategyHost {
public:
    PriceHost(Door door, double level, double tick, bool percent_default = false,
              bool other_level = false, bool is_long = true)
        : door_(door), level_(level), percent_default_(percent_default), other_level_(other_level),
          is_long_(is_long) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        config.default_qty_type = static_cast<int>(percent_default
            ? QtyType::PERCENT_OF_EQUITY : QtyType::FIXED);
        config.default_qty_value = 1.0;
        // Rule 18 sizes a buy stop at the higher of here and its working level.
        config.calc_on_order_fills = percent_default;
        config.margin_long = config.margin_short = 0.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ != 0) return;
        called = true;
        const double absent_or_other = other_level_ ? 100.0 : kNaN;
        const double limit = is_limit(door_) ? level_ : absent_or_other;
        const double stop = is_limit(door_) ? absent_or_other : level_;
        try {
            if (is_entry(door_))
                strategy_entry("raw", is_long_, limit, stop, percent_default_ ? kNaN : 1.0);
            else
                strategy_order("raw", is_long_, 1.0, limit, stop);
            pf_pending_order_v1_t pending{};
            if (pending_intent_view().copy_v1(0, &pending) == 0
                && std::strcmp(pending.id, "raw") == 0) {
                projected = true;
                projected_level = is_limit(door_) ? pending.limit_price : pending.stop_price;
            }
        } catch (const std::exception& error) {
            failure = classify_run_failure(error);
        }
    }

    void check_trigger(double trigger) const {
        namespace om = order_machine;
        const auto& run = source::OrderLinkTest::active(link_);
        const auto& orders = run.machine.orders();
        if (orders.size() != 1) {
            std::fprintf(stderr, "NOT COMPARED [%s] trigger: got %zu orders, expected 1\n",
                         row, orders.size());
            ++failures;
            return;
        }
        const auto& order = orders.front();
        CHECK(order.terms.key == "raw" && order.side == om::Side::Buy);
        const auto price = order.working_price();
        CHECK(price.kind == (is_limit(door_) ? om::Price::Limit : om::Price::Stop));
        CHECK(same_bits(price.level, projected_level));

        // Start each jump from the admitted order. The test only needs
        // the match, without posting the extreme price to the account.
        om::Machine matcher(run.market);
        const auto matches = [&](double print) {
            matcher.restore(run.machine.state());
            const auto fills = matcher.jump(print);
            return fills.size() == 1 && !fills.front().refused && fills.front().terms.key == "raw";
        };
        CHECK(matches(trigger));
        const double away = is_limit(door_) ? kInf : -kInf;
        double outside = std::nextafter(trigger, away);
        if (trigger == 0.0) outside = is_limit(door_) ? run.market.tick : -run.market.tick;
        if (std::isfinite(outside)) CHECK(!matches(outside));
        else CHECK(is_limit(door_) && trigger == kMax && matches(price.level));
    }

    bool called = false, projected = false;
    double projected_level = kNaN;
    RunFailureValue failure{};
private:
    Door door_;
    double level_;
    bool percent_default_, other_level_, is_long_;
};

void run_price(PriceHost& host) {
    const Bar input = bar(0);
    host.run(&input, 1, "1", "1", false);
    CHECK(host.called);
    CHECK(host.last_error().empty());
}

// Two prices make a stop-limit, and the huge one is held like any other.
void held_stop_limit(const char* name, Door d, double level, double tick) {
    row = name;
    PriceHost host(d, level, tick, false, true);
    run_price(host);
    CHECK(host.failure.code == RunFailureCode::none);
    CHECK(host.projected);
    CHECK(same_bits(host.projected_level, (is_limit(d) ? 0x1p63 : -0x1p63) * tick));
}

// Two ticks of 1e308 are more than any number holds. The order stands at an
// infinite stop, and the next bar leaves it waiting.
void unreachable_stop(const char* name, Door d) {
    row = name;
    PriceHost host(d, 1.5e308, 1e308);
    const Bar bars[]{bar(0), bar(1)};
    host.run(bars, 2, "1", "1", false);
    CHECK(host.called && host.last_error().empty());
    CHECK(host.failure.code == RunFailureCode::none);
    CHECK(host.projected);
    CHECK(host.projected_level == kInf);
    CHECK(host.report_trade_count() == 0 && host.pending_order_count() == 1);
}

void check_price(const char* name, Door d, double level, double tick, double working,
                 double trigger) {
    row = name;
    PriceHost host(d, level, tick);
    run_price(host);
    CHECK(host.failure.code == RunFailureCode::none);
    CHECK(host.projected);
    CHECK(same_bits(host.projected_level, working));
    CHECK(std::isfinite(trigger));
    host.check_trigger(trigger);
}

void price_bits(const char* name, Door d, double level, double tick) {
    const double submitted = old_level(level, tick);
    // derived from the rule; the old value had no TradingView reading
    // 1. expectation corrected: submitted -> working, because a buy
    // limit rounds down and a buy stop rounds up to a whole tick.
    const double working = old_directional(submitted, tick, !is_limit(d));
    check_price(name, d, level, tick, working, old_threshold(submitted, tick, true, is_limit(d)));
}

// The largest signed count rounds to 2^63 as a double. One more tick
// for a rising level wraps the count to -2^63 before conversion.
void capped_price(const char* name, Door d, double level, double tick) {
    const double working = (is_limit(d) ? 0x1p63 : -0x1p63) * tick;
    check_price(name, d, level, tick, working, working);
}

// A price of strategy.entry or strategy.order counts in ticks, and the count
// is held at the end of its range. At a 0.01 tick the largest number counts
// more ticks than any number holds: it is reached at the next open, and with
// a minus it never fills. Recorded on TradingView.
void table_rows() {
    const Door doors[] = {Door::EntryLimit, Door::EntryStop, Door::OrderLimit, Door::OrderStop};
    const char* names[] = {"entry_limit", "entry_stop", "order_limit", "order_stop"};
    const Bar bars[]{bar(0), bar(1, 101.0)};
    for (int i = 0; i < 4; ++i) {
        for (const bool is_long : {true, false}) {
            for (const double price : {kMax, -kMax}) {
                const bool reached = price > 0.0;
                const std::string name = std::string(names[i]) + (is_long ? "_long" : "_short")
                    + (reached ? "_largest" : "_minus_largest");
                row = name.c_str();
                PriceHost host(doors[i], price, 0.01, false, false, is_long);
                host.run(bars, 2, "1", "1", false);
                CHECK(host.called && host.last_error().empty());
                CHECK(host.failure.code == RunFailureCode::none);
                CHECK(host.projected);
                // A falling level (buy limit, sell stop) is held at 2^63 ticks
                // with the sign of the price. A rising one (buy stop, sell
                // limit) takes one tick more and wraps to the other end.
                const bool rising = is_long != is_limit(doors[i]);
                const double level = (reached != rising ? 0x1p63 : -0x1p63) * 0.01;
                CHECK(same_bits(host.projected_level, level));
                // Filled at the next open, 101, or still waiting.
                CHECK(host.live_position_size() == (reached ? (is_long ? 1.0 : -1.0) : 0.0));
                CHECK(host.pending_order_count() == (reached ? 0 : 1));
                CHECK(host.report_trade_count() == (reached ? 1 : 0));
                if (reached && host.report_trade_count() == 1) {
                    const auto trade = host.get_report_trade(0);
                    CHECK(trade.is_long == is_long && trade.entry_bar_index == 1);
                    CHECK(trade.entry_price == 101.0);
                }
            }
        }
    }
    row = "";
}

class CountHost final : public source::PineStrategyHost {
public:
    explicit CountHost(double point = 1) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6 * point; // pays for the small order at any point value
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(point);
    }
    RunFailureValue failure{};
    bool filled = false;
    void on_source_bar(const Bar&) override {
        const auto& run = source::OrderLinkTest::active(link_);
        if (bar_index_ == 0) {
            // expectation corrected: a standing order of 1 unit behind the large entry -> one of
            // 0.00123456 units before it, because the unit of an empty book grows until it counts
            // 1e11 units. Beside eight decimals it can't grow, and such an order is refused
            // (docs/order-machine.md, "More than the book can count").
            strategy_order("standing", true, 0.00123456, 100, kNaN);
            const auto tail = run.machine.state().tail;
            const auto notes = run.notes.size();
            const auto alone = [&] {
                return run.machine.orders().size() == 1 && run.machine.state().tail == tail
                    && run.notes.size() == notes;
            };
            try {
                strategy_entry("too big", true, kNaN, kNaN, 1e11);
            } catch (const std::exception& error) {
                failure = classify_run_failure(error);
                return;
            }
            CHECK(alone());
            strategy_order("standing", false, 1e11, 200, kNaN);
            CHECK(alone());
        } else if (bar_index_ == 1) {
            filled = run.machine.held() == 123456 && run.machine.orders().empty();
        }
    }
};

void price_rows() {
    row = "uncountable order takes no id";
    CountHost counts;
    const Bar bars[]{bar(0), bar(1)};
    counts.run(bars, 2, "1", "1", false);
    CHECK(counts.last_error().empty() && counts.filled);
    row = "nonfinite cost keeps count refusal";
    CountHost cost(1e298);
    cost.run(bars, 1, "1", "1", false);
    CHECK(cost.failure.code == RunFailureCode::none); // moved: an overflow carries on and prints absent
    CHECK(cost.last_run_status() == 0 && cost.trade_count() == 0); // moved: an overflow carries on and prints absent
    const Door doors[] = {Door::EntryLimit, Door::EntryStop, Door::OrderLimit, Door::OrderStop};
    const char* decimal[] = {"entry_limit_decimal_overflow", "entry_stop_decimal_overflow",
                            "order_limit_decimal_overflow", "order_stop_decimal_overflow"};
    const char* quotient[] = {"entry_limit_trigger_overflow", "entry_stop_trigger_overflow",
                             "order_limit_trigger_overflow", "order_stop_trigger_overflow"};
    const char* finite[] = {"entry_limit_near_boundary_bits", "entry_stop_near_boundary_bits",
                           "order_limit_near_boundary_bits", "order_stop_near_boundary_bits"};
    const char* small_tick[] = {"entry_limit_small_tick_bits", "entry_stop_small_tick_bits",
                               "order_limit_small_tick_bits", "order_stop_small_tick_bits"};
    for (int i = 0; i < 4; ++i) {
        // expectation corrected: refused -> runs, because TradingView counts
        // such a price like any huge one
        held_stop_limit(decimal[i], doors[i], 1e308, 0.01);
        capped_price(quotient[i], doors[i], 1e308, 1e-11);
        capped_price(finite[i], doors[i], 1e306, 0.01);
        capped_price(small_tick[i], doors[i], 1e296, 1e-11);
    }
    // expectation corrected: refused -> runs, because TradingView counts such
    // a price like any huge one
    unreachable_stop("entry_stop_grid_product_overflow", Door::EntryStop);
    unreachable_stop("order_stop_grid_product_overflow", Door::OrderStop);
    // expectation corrected: overflow -> 1.2e308, because rule 12a counts a buy limit down to one tick.
    // Even the largest finite print is below the next half-tick boundary, 1.8e308.
    check_price("entry_limit_boundary_add_overflow", Door::EntryLimit, 1.5e308, 1.2e308, 1.2e308, kMax);
    check_price("order_limit_boundary_add_overflow", Door::OrderLimit, 1.5e308, 1.2e308, 1.2e308, kMax);
    price_bits("entry_stop_grid_product_bits", Door::EntryStop, 1.3e308, 7e307);
    price_bits("order_stop_grid_product_bits", Door::OrderStop, 1.3e308, 7e307);
    price_bits("entry_limit_boundary_add_bits", Door::EntryLimit, 1.3e308, 1e308);
    price_bits("order_limit_boundary_add_bits", Door::OrderLimit, 1.3e308, 1e308);
    // expectation corrected: refused -> runs, because TradingView counts such
    // a price like any huge one
    row = "entry_stop_directional_overflow";
    PriceHost held(Door::EntryStop, 1e308, 1e-11, true);
    run_price(held);
    CHECK(held.failure.code == RunFailureCode::none);
    CHECK(held.projected);
    CHECK(same_bits(held.projected_level, -0x1p63 * 1e-11));
    // At 100, one percent of 1e6 asks for 100 units, which is 1e296 steps.
    row = "entry_stop_directional_bits";
    PriceHost fine(Door::EntryStop, 1e296, 1e-11, true);
    constexpr double fine_step = 1e-294;
    fine.set_syminfo_metadata("qty_step", fine_step);
    run_price(fine);
    // expectation corrected: admitted -> refused, because the book counts declared
    // steps, and no count holds 1e296 of them. The run goes on without the order.
    CHECK(fine.failure.code == RunFailureCode::none && !fine.failure.args);
    CHECK(!fine.projected);
    CHECK(!order_machine::whole_step_size(100.0, fine_step).steps);
    // The decimal division spelling differs from multiplication by 0.01.
    price_bits("entry_limit_decimal_spelling_bits", Door::EntryLimit, 2409.49, 0.01);
    price_bits("order_stop_decimal_spelling_bits", Door::OrderStop, 2409.49, 0.01);
    price_bits("entry_limit_half_tick_11_805_bits", Door::EntryLimit, 11.805, 0.01);
    price_bits("order_stop_half_tick_13_775_bits", Door::OrderStop, 13.775, 0.01);
    // expectation corrected: -0 -> +0, because rule 1 converts a rising count of zero to a price.
    check_price("entry_stop_zero_level_bits", Door::EntryStop, 0.0, 0.01, 0.0, 0.0);
    price_bits("order_limit_zero_level_bits", Door::OrderLimit, 0.0, 0.01);
}

class TrailHost final : public source::PineStrategyHost {
public:
    TrailHost(double points, double tick, double entry) : points_(points) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 0.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        entry_ = entry;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", true, kNaN, kNaN, 1.0);
        if (bar_index_ != 1) return;
        called = true;
        CHECK(physical_position().signed_units == 1.0);
        try { strategy_exit("trail", "E", kNaN, kNaN, points_, 1.0); }
        catch (const std::exception& error) { failure = classify_run_failure(error); }
    }
    void run_probe() {
        const Bar input[] = {bar(0, entry_), bar(1, entry_)};
        run(input, 2, "1", "1", false);
        CHECK(called);
        CHECK(last_error().empty());
    }
    void check_activation(double expected) const {
        int found = 0;
        link_.standing_orders([&](const source::OrderLink::StandingOrder& order) {
            if (order.id != "trail") return true;
            CHECK(order.from_entry == "E" && same_bits(order.activation, expected));
            ++found;
            return true;
        });
        CHECK(found == 1);
    }
    bool called = false;
    RunFailureValue failure{};
private:
    double points_, entry_;
};

void trail_rows() {
    row = "exit_trail_tolerance_overflow";
    TrailHost overflow(-kMax, 1e308, 1e308);
    overflow.run_probe();
    // The raw distance is missing before tick conversion.
    CHECK(overflow.failure.code == RunFailureCode::none);
    CHECK(overflow.live_position_size() == 1.0);

    // The count is finite. Its product with the tick overflows before
    // the machine can add the distance to the lot's opening price.
    row = "exit_trail_distance_overflow";
    TrailHost product(-0.99 * kMax, 1e308, 1e308);
    product.run_probe();

    row = "exit_trail_large_finite_bits";
    TrailHost finite(kMax, 0.01, 100.0);
    finite.run_probe();
    CHECK(finite.failure.code == RunFailureCode::none);
    // Recorded on TradingView (2026-12-15): a rising start takes one
    // tick beyond the largest count and is counted just once.
    finite.check_activation(-0x1p63 * 0.01);

    row = "trail_constant_rule_fallback";
    TrailHost fallback(-kMax, 1e308, 1e308);
    fallback.run_probe();
    // The missing distance leaves the held unit open.
    CHECK(fallback.failure.code == RunFailureCode::none);
    CHECK(fallback.live_position_size() == 1.0);
}

// One signal bar asks for a cash entry. Read the opening quantity before
// a later fill can introduce any account arithmetic.
class QuantityFallbackHost final : public source::PineStrategyHost {
public:
    QuantityFallbackHost(double cash, double grid) : cash_(cash) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 0.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        configure_pine_strategy(config);
        qty_step_ = grid;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ != 0) return;
        called = true;
        try {
            strategy_entry("fallback", true, kNaN, kNaN, cash_, "", "", 0,
                           static_cast<int>(QtyType::CASH));
        } catch (const std::exception& error) {
            failure = classify_run_failure(error);
        }
    }
    bool called = false;
    RunFailureValue failure{};
private:
    double cash_;
};

void quantity_rows() {
    row = "quantity_infinite_intermediate_fallback";
    const double cash = 1e308;
    const double price = 2.0;
    const double quantity_grid = 0.001;
    // These four CHECKs document setup arithmetic and do not cover the product.
    // Point value and account FX are both 1; no fee is reserved for CASH.
    const double unquantized_units = cash / price;
    CHECK(std::isfinite(unquantized_units) && unquantized_units > 0.0);
    CHECK(std::isfinite(quantity_grid) && quantity_grid > 0.0);
    const double grid_quotient = unquantized_units / quantity_grid + 1e-6;
    CHECK(!std::isfinite(grid_quotient));
    CHECK(!std::isfinite(std::floor(grid_quotient) * quantity_grid));

    QuantityFallbackHost host(cash, quantity_grid);
    const Bar input = bar(0, price);
    host.run(&input, 1, "1", "1", false);
    CHECK(host.called);
    // expectation corrected: RE10024 -> no failure, because no recording shows a stop at 5e307 units.
    // Recorded on TradingView: an order of 1e100 to 1e307 units is dropped and the script runs on.
    CHECK(host.failure.code == RunFailureCode::none);
    CHECK(!host.failure.args);
    pf_pending_order_v1_t pending{};
    CHECK(host.pending_intent_view().copy_v1(0, &pending) != 0);
    CHECK(host.pending_order_count() == 0);
    double contracts = kNaN;
    int close_only = -1, partition = -1;
    CHECK(host.probe_fill_qty(0, price, &contracts, &close_only, &partition) == -1);
    // The rejected size leaves no order and this signal bar has no next open.
    CHECK(host.live_position_size() == 0.0);
    CHECK(host.last_error().empty());
    CHECK(run_failure_value_of(host).code == RunFailureCode::none);

    row = "quantity_packed_count_overflow";
    // Source: derived: rules :103, :632. Cash 2e11 / price 2 = 1e11 units,
    // below 1e12. On this grid they are 1e305 steps, a multiple of 2^64, so they count as 0.
    // A size of nothing leaves zero orders and no quantity to probe.
    QuantityFallbackHost packed(2e11, 1e-294);
    packed.run(&input, 1, "1", "1", false);
    CHECK(packed.called);
    // expectation corrected: overflow -> none, because only the order is refused and the run goes on.
    CHECK(packed.failure.code == RunFailureCode::none && !packed.failure.args);
    CHECK(packed.pending_order_count() == 0);
    CHECK(packed.probe_fill_qty(0, price, &contracts, &close_only, &partition) == -1);
}

void checked_helper_rows() {
    row = "checked_finite_overflow";
    CHECK(!source::checked_mul(kMax, 2.0));
    CHECK(!source::checked_div(kMax, 0.5));
    CHECK(!source::checked_add(kMax, kMax));
    CHECK(!source::checked_add(-kMax, -kMax));

    row = "checked_near_boundary_bits";
    const double below = std::nextafter(kMax / 2.0, 0.0);
    const auto mul = source::checked_mul(below, 2.0);
    const auto div = source::checked_div(below, 0.5);
    const auto add = source::checked_add(below, below);
    CHECK(mul && same_bits(*mul, below * 2.0));
    CHECK(div && same_bits(*div, below / 0.5));
    CHECK(add && same_bits(*add, below + below));
    const auto zero = source::checked_mul(-0.0, 2.0);
    CHECK(zero && same_bits(*zero, -0.0 * 2.0));

    row = "nonfinite_input_is_not_overflow";
    const auto inf = source::checked_mul(kInf, 2.0);
    const auto nan = source::checked_div(kNaN, 0.5);
    const auto opposite = source::checked_add(kInf, -kInf);
    CHECK(inf && *inf == kInf);
    CHECK(nan && std::isnan(*nan));
    CHECK(opposite && std::isnan(*opposite));

    row = "na_price_absence";
    PriceHost absence(Door::EntryLimit, kNaN, 0.01);
    run_price(absence);
    CHECK(absence.failure.code == RunFailureCode::none);
}
} // namespace

int main() {
    table_rows();
    price_rows();
    trail_rows();
    quantity_rows();
    checked_helper_rows();
    return failures == 0 ? 0 : 1;
}
