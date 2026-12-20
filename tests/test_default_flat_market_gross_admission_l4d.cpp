// A29 CHECK-parity native-route twin. Base body copied from ab9714be;
// rewrite only owner-private drives/reads while retaining literal checks.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define pending_orders_ l4d_pending_rows()
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

/*
 * Production default MARKET/MARKET gross admission.
 *
 * At the canonical range start, both stop expressions are na, so Long then
 * Short arrive as omitted-qty MARKET strategy.entry calls. With default
 * percent_of_equity=100, each freezes one account-equity lot. TradingView
 * keeps Long because the later Short's gross transaction is ~200% of equity.
 *
 * These tests pin the production behavior and its deliberate non-target scope.
 *
 * TradingView refuses the later Short in
 * the exact-book controls with a third call (Long-1/Short-2/Long-3, a
 * replaced Short, a priced or raw third order, a third entry cancelled on the
 * bar; tape w10-sameopen-shapes-base), under a commission (w10-sameopen-pair-
 * comm, 0.1 %) and with the bar magnifier (w10-sameopen-shapes-mag): the Long
 * alone fills. With slippage it runs the Short close-only instead
 * (w10-sameopen-shapes-slip). That reading does not establish the short
 * balance in the full equity slippage control below.
 * TradingView also fills the raw third order at the same open.
 * The pending books below are internal observations, not trade recordings.
 */

#include <cmath>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;
using pineforge::source::PendingOrder;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static constexpr double kNaN =
    std::numeric_limits<double>::quiet_NaN();

static bool near(double a, double b, double tolerance = 1e-9) {
    return std::abs(a - b) <= tolerance;
}


static Bar flat_bar(double price, int64_t timestamp) {
    Bar bar;
    bar.open = price;
    bar.high = price;
    bar.low = price;
    bar.close = price;
    bar.volume = 1000.0;
    bar.timestamp = timestamp;
    return bar;
}

struct Snapshot {
    double signed_position = 0.0;
    int trades = 0;
    std::string pending_book;
    std::string trade_book;
    int candidates = 0;
    size_t queued = 0;
    int replacements = 0;
};

static void check_snapshot(const Snapshot& actual, double signed_position,
                           int trades, const char* pending_book,
                           const char* trade_book) {
    if (!near(actual.signed_position, signed_position)) {
        std::printf("  snapshot position actual=%.17g expected=%.17g\n",
                    actual.signed_position, signed_position);
    }
    CHECK(near(actual.signed_position, signed_position));
    CHECK(actual.trades == trades);
    CHECK(actual.pending_book == pending_book);
    CHECK(actual.trade_book == trade_book);
}

enum class Shape {
    OPPOSITE,
    SAME_ID,
    SAME_DIRECTION,
    THREE_CALLS,
    REPLACEMENT,
    OCA,
    PRICED_THIRD,
    RAW_THIRD,
    CANCELED_THIRD,
};

struct Probe : public pineforge::source::PineStrategyHost {
    explicit Probe(Shape shape = Shape::OPPOSITE) : shape_(shape) {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        pyramiding_ = 1;
        margin_long_ = 100.0;
        margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        qty_step_ = 0.0;
    }

    Shape shape_;
    bool placed_ = false;
    size_t queued_after_signal = 0;
    int candidates_after_signal = 0;
    int replacements_after_signal = 0;
    Snapshot after_signal;
    Snapshot after_fill;

    static const char* order_type_name(OrderType type) {
        switch (type) {
            case OrderType::MARKET: return "M";
            case OrderType::ENTRY: return "E";
            case OrderType::EXIT: return "X";
            case OrderType::RAW_ORDER: return "R";
        }
        return "?";
    }

    static std::string number(double value) {
        if (std::isnan(value)) return "na";
        std::ostringstream out;
        out << std::fixed << std::setprecision(4) << value;
        return out.str();
    }

    // Rule 18: q is the amount supplied at the call. The mirror's qty
    // already includes sizing, even when the caller supplied no amount.
    static std::string request(const pineforge::source::PineStrategyHost& host,
                               int index, const PendingOrder& order) {
        double opening = 0;
        int close_only = 0, source = -1;
        const int status = host.probe_fill_qty(index, kNaN, &opening, &close_only, &source);
        if (status != 0)
            return "NOT COMPARED: sizing source status " + std::to_string(status) + " expected 0";
        // Both a fixed default (AT_FILL) and a money default omit the argument.
        return number(source == PF_FILL_QTY_PARTITION_AT_FILL ||
                      source == PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT ? kNaN : order.qty);
    }

    Snapshot snapshot() const {
        Snapshot result;
        result.signed_position = signed_position_size();
        result.trades = trade_count();
        std::ostringstream orders;
        orders << "[";
        const auto& book = pending_orders_;
        result.queued = book.size();
        for (size_t i = 0; i < book.size(); ++i) {
            if (i != 0) orders << ",";
            const PendingOrder& order = book[i];
            // Rule 4 and 5a: only entries with units stand after the calls.
            const auto* transaction = order.pine_frozen_market_instruction.transaction();
            result.candidates += order.type == OrderType::MARKET && transaction &&
                                 transaction->transaction_units > 0;
            result.replacements += order.replaced_order_incarnation != 0;
            orders << order.id << ":" << order_type_name(order.type)
                   << ":" << (order.is_long ? "L" : "S")
                   << ":q=" << request(*this, static_cast<int>(i), order)
                   << ":l=" << number(order.legs.prices().limit_price)
                   << ":s=" << number(order.legs.prices().stop_price)
                   << ":o=" << (order.oca_name.empty() ? "-" : order.oca_name)
                   << "/" << order.oca_type
                   << ":r=" << (order.replaced_order_incarnation != 0);
        }
        orders << "]";
        result.pending_book = orders.str();

        std::ostringstream trades;
        trades << "[";
        for (size_t i = 0; i < trades_.size(); ++i) {
            if (i != 0) trades << ",";
            const Trade& trade = trades_[i];
            trades << (trade.is_long ? "L" : "S")
                   << ":" << trade.entry_id << ">" << trade.exit_id
                   << ":" << number(trade.entry_price)
                   << ">" << number(trade.exit_price)
                   << ":q=" << number(trade.qty)
                   << ":p=" << number(trade.pnl);
        }
        trades << "]";
        result.trade_book = trades.str();
        return result;
    }

    void capture_signal() {
        after_signal = snapshot();
        candidates_after_signal = after_signal.candidates;
        queued_after_signal = after_signal.queued;
        replacements_after_signal = after_signal.replacements;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && !placed_) {
            placed_ = true;
            switch (shape_) {
                case Shape::OPPOSITE:
                    strategy_entry("Long", true);
                    strategy_entry("Short", false);
                    break;
                case Shape::SAME_ID:
                    strategy_entry("Same", true);
                    capture_signal();
                    strategy_entry("Same", false);
                    break;
                case Shape::SAME_DIRECTION:
                    strategy_entry("Long-1", true);
                    strategy_entry("Long-2", true);
                    break;
                case Shape::THREE_CALLS:
                    strategy_entry("Long-1", true);
                    strategy_entry("Short-2", false);
                    strategy_entry("Long-3", true);
                    break;
                case Shape::REPLACEMENT:
                    strategy_entry("Long", true);
                    strategy_entry("Short", false);
                    strategy_entry("Short", false);
                    break;
                case Shape::OCA:
                    strategy_entry("Long", true, kNaN, kNaN, kNaN,
                                   "", "G", 1);
                    strategy_entry("Short", false, kNaN, kNaN, kNaN,
                                   "", "G", 1);
                    break;
                case Shape::PRICED_THIRD:
                    strategy_entry("Long", true);
                    strategy_entry("Short", false);
                    strategy_entry("Priced", true, kNaN, 200.0, 1.0);
                    break;
                case Shape::RAW_THIRD:
                    strategy_entry("Long", true);
                    strategy_entry("Short", false);
                    strategy_order("Raw", true, 1.0);
                    break;
                case Shape::CANCELED_THIRD:
                    strategy_entry("Long", true);
                    strategy_entry("Short", false);
                    strategy_entry("Third", true);
                    strategy_cancel("Third");
                    break;
            }
            capture_signal();
        }
        if (bar_index_ == 1) {
            after_fill = snapshot();
        }
    }
};

static Snapshot run_probe(Probe& probe) {
    const Bar bars[] = {
        flat_bar(100.0, 600'000),
        flat_bar(100.0, 1'200'000),
    };
    probe.run(bars, 2);
    return probe.after_fill;
}

static void test_default_exact_pair_admission() {
    std::printf("-- production default exact-pair gross admission --\n");

    Probe probe;
    const Snapshot result = run_probe(probe);
    // Derived, not measured: the Short must also cover the waiting Long.
    // Its gross size fails the price check at the call, so it never waits.
    CHECK(probe.queued_after_signal == 1);
    CHECK(probe.candidates_after_signal == 1);
    check_snapshot(
        probe.after_signal, 0.0, 0,
        "[Long:M:L:q=na:l=na:s=na:o=-/0:r=0]",
        "[]");
    // Long fills its frozen quantity.
    check_snapshot(result, 10.0, 0, "[]", "[]");
}

static void test_exact_book_controls_remain_ordinary() {
    std::printf("-- id/direction/third/replacement/OCA controls --\n");
    struct Expected {
        Shape shape;
        const char* signal_book;
        double fill_position;
        int fill_trades;
        const char* fill_book;
        const char* trade_book;
    };
    // Derived, not measured: the pending books show working orders at
    // the signal and after the fills.
    // The first buy takes the only entry slot. The opposite entry fails
    // the price check and a further buy entry has no slot.
    const char* long_only = "[Long:M:L:q=na:l=na:s=na:o=-/0:r=0]";
    const char* first_only = "[Long-1:M:L:q=na:l=na:s=na:o=-/0:r=0]";
    const Expected expected[] = {
        {Shape::SAME_DIRECTION, first_only, 10.0, 0, "[]", "[]"},
        {Shape::THREE_CALLS, first_only, 10.0, 0, "[]", "[]"},
        {Shape::REPLACEMENT, long_only, 10.0, 0, "[]", "[]"},
        // Rule 5b: the order retains the name but belongs to no group.
        {Shape::OCA, "[Long:M:L:q=na:l=na:s=na:o=G/0:r=0]", 10.0, 0, "[]", "[]"},
        {Shape::PRICED_THIRD, long_only, 10.0, 0, "[]", "[]"},
        // The plain buy needs no entry slot. With only one default entry
        // waiting it trades at the same open and leaves no pending order.
        // expectation corrected: 11 -> 7, because eleven units at 100
        // require 1100 against 1000 and the account sells four.
        {Shape::RAW_THIRD,
         "[Long:M:L:q=na:l=na:s=na:o=-/0:r=0,"
         "Raw:R:L:q=1.0000:l=na:s=na:o=-/0:r=0]",
         7.0, 1, "[]", "[L:Long>Close position order:100.0000>100.0000:q=4.0000:p=0.0000]"},
        {Shape::CANCELED_THIRD, long_only, 10.0, 0, "[]", "[]"},
    };
    for (const Expected& value : expected) {
        Probe probe(value.shape);
        const Snapshot result = run_probe(probe);
        check_snapshot(probe.after_signal, 0.0, 0, value.signal_book, "[]");
        check_snapshot(result, value.fill_position, value.fill_trades,
                       value.fill_book, value.trade_book);
    }

    // Derived, not measured: count the working orders in the signal books.
    Probe same_id(Shape::SAME_ID);
    run_probe(same_id);
    // Recorded on TradingView: reversing a pending id stops at the call.
    check_snapshot(same_id.after_signal, 0.0, 0,
                   "[Same:M:L:q=na:l=na:s=na:o=-/0:r=0]", "[]");
    CHECK(same_id.queued_after_signal == 1);
    CHECK(same_id.replacements_after_signal == 0);
    const std::string args = run_failure_args_of(same_id);
    CHECK(same_id.last_run_status() == 1 && same_id.closed_trade_count() == 0 &&
          args.find("\"argument\":\"RE10028\"") != std::string::npos);

    Probe three(Shape::THREE_CALLS);
    run_probe(three);
    // Rule 4: the first buy occupies the only slot.
    CHECK(three.queued_after_signal == 1);
    CHECK(three.candidates_after_signal == 1);

    Probe replacement(Shape::REPLACEMENT);
    run_probe(replacement);
    CHECK(replacement.queued_after_signal == 1);
    CHECK(replacement.replacements_after_signal == 0);

    Probe oca(Shape::OCA);
    run_probe(oca);
    CHECK(oca.candidates_after_signal == 1);

    Probe canceled(Shape::CANCELED_THIRD);
    run_probe(canceled);
    CHECK(canceled.queued_after_signal == 1);
}

enum class ConfigControl {
    DEFAULT_FIXED_5_5,
    EXPLICIT_KI65_5_5,
    MARGIN_50,
    COMMISSION,
    SLIPPAGE,
    RISK_LONG_ONLY,
    POOC,
    COOF,
    MAGNIFIER,
};

struct ConfigProbe : public pineforge::source::PineStrategyHost {
    explicit ConfigProbe(ConfigControl control) : control_(control) {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        pyramiding_ = 1;
        margin_long_ = 100.0;
        margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        qty_step_ = 0.0;
        switch (control_) {
            case ConfigControl::DEFAULT_FIXED_5_5:
                default_qty_type_ = QtyType::FIXED;
                default_qty_value_ = 5.5;
                break;
            case ConfigControl::EXPLICIT_KI65_5_5:
                default_qty_type_ = QtyType::FIXED;
                default_qty_value_ = 1.0;
                pyramiding_ = 2;
                break;
            case ConfigControl::MARGIN_50:
                margin_long_ = 50.0;
                margin_short_ = 50.0;
                break;
            case ConfigControl::COMMISSION:
                commission_value_ = 0.1;
                break;
            case ConfigControl::SLIPPAGE:
                slippage_ = 1;
                syminfo_mintick_ = 0.01;
                break;
            case ConfigControl::RISK_LONG_ONLY:
                risk_direction_ = RiskDirection::LONG_ONLY;
                break;
            case ConfigControl::POOC:
                process_orders_on_close_ = true;
                break;
            case ConfigControl::COOF:
                calc_on_order_fills_ = true;
                break;
            case ConfigControl::MAGNIFIER:
                bar_magnifier_enabled_ = true;
                break;
        }
    }

    ConfigControl control_;
    bool placed_ = false;
    Snapshot after_signal;
    Snapshot after_fill;

    Snapshot snapshot() const {
        Snapshot result;
        result.signed_position = signed_position_size();
        result.trades = trade_count();
        std::ostringstream orders;
        orders << "[";
        const auto& book = pending_orders_;
        for (size_t i = 0; i < book.size(); ++i) {
            if (i != 0) orders << ",";
            const PendingOrder& order = book[i];
            orders << order.id << ":" << Probe::order_type_name(order.type)
                   << ":" << (order.is_long ? "L" : "S")
                   << ":q=" << Probe::request(*this, static_cast<int>(i), order)
                   << ":l=" << Probe::number(order.legs.prices().limit_price)
                   << ":s=" << Probe::number(order.legs.prices().stop_price)
                   << ":o=" << (order.oca_name.empty() ? "-" : order.oca_name)
                   << "/" << order.oca_type
                   << ":r=" << (order.replaced_order_incarnation != 0);
        }
        orders << "]";
        result.pending_book = orders.str();
        std::ostringstream trades;
        trades << "[";
        for (size_t i = 0; i < trades_.size(); ++i) {
            if (i != 0) trades << ",";
            const Trade& trade = trades_[i];
            trades << (trade.is_long ? "L" : "S")
                   << ":" << trade.entry_id << ">" << trade.exit_id
                   << ":" << Probe::number(trade.entry_price)
                   << ">" << Probe::number(trade.exit_price)
                   << ":q=" << Probe::number(trade.qty)
                   << ":p=" << Probe::number(trade.pnl);
        }
        trades << "]";
        result.trade_book = trades.str();
        return result;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && !placed_) {
            placed_ = true;
            if (control_ == ConfigControl::EXPLICIT_KI65_5_5) {
                strategy_entry("Long", true, kNaN, kNaN, 5.5);
                strategy_entry("Short", false, kNaN, kNaN, 5.5);
            } else {
                strategy_entry("Long", true);
                strategy_entry("Short", false);
            }
            after_signal = snapshot();
        }
        if (bar_index_ == 1) {
            after_fill = snapshot();
        }
    }
};

static Snapshot run_config(ConfigProbe& probe) {
    const Bar bars[] = {
        flat_bar(100.0, 600'000),
        flat_bar(100.0, 1'200'000),
    };
    if (probe.control_ == ConfigControl::MAGNIFIER) {
        probe.run(bars, 2, "1", "1", /*bar_magnifier=*/true, 4,
                  MagnifierDistribution::ENDPOINTS);
    } else {
        probe.run(bars, 2);
    }
    return probe.after_fill;
}

static void test_configuration_controls_and_explicit_ki65_stay_inert() {
    std::printf("-- fixed/explicit/risk/scheduler configuration controls --\n");
    struct Expected {
        ConfigControl control;
        const char* signal_book;
        double fill_position;
        int fill_trades;
        const char* trade_book;
    };
    // Derived, not measured: these signal books show the orders admitted
    // at the call. A turn must fit before any of the waiting orders fill.
    const char* buy_only = "[Long:M:L:q=na:l=na:s=na:o=-/0:r=0]";
    const char* both =
        "[Long:M:L:q=na:l=na:s=na:o=-/0:r=0,"
        "Short:M:S:q=na:l=na:s=na:o=-/0:r=0]";
    const Expected expected[] = {
        // recorded (dfx1, report :81-88)
        {ConfigControl::DEFAULT_FIXED_5_5, buy_only, 5.5, 0, "[]"},
        // Recorded: with explicit sizes just over half the equity each,
        // the buy fills and the sell is refused at its call.
        {ConfigControl::EXPLICIT_KI65_5_5,
         "[Long:M:L:q=5.5000:l=na:s=na:o=-/0:r=0]",
         5.5, 0, "[]"},
        // At half margin the two full equity sizes fit exactly. Slippage
        // and the direction restriction each leave a closing sell only.
        {ConfigControl::MARGIN_50, both, -10.0, 1,
         "[L:Long>Short:100.0000>100.0000:q=10.0000:p=0.0000]"},
        // expectation corrected: 9.99000999 -> 9.99000, because the 0.1% fee
        // gives 1000 / 100.1 = 9.99000999... and the sixth digit is at 0.00001.
        {ConfigControl::COMMISSION, buy_only, 999'000'000 * 1e-8, 0, "[]"},
        {ConfigControl::SLIPPAGE, both, 0.0, 1,
         "[L:Long>Short:100.0100>99.9900:q=9.9990:p=-0.2000]"},
        {ConfigControl::RISK_LONG_ONLY, both, 0.0, 1,
         "[L:Long>Short:100.0000>100.0000:q=10.0000:p=0.0000]"},
        // The two fill-timing settings change when an order fills, not what
        // its call admits (version 5 rule 19): at full margin the sell does
        // not fit beside the waiting buy.
        {ConfigControl::POOC, buy_only, 10.0, 0, "[]"},
        {ConfigControl::COOF, buy_only, 10.0, 0, "[]"},
        {ConfigControl::MAGNIFIER, buy_only, 10.0, 0, "[]"},
    };
    for (const Expected& value : expected) {
        ConfigProbe probe(value.control);
        const Snapshot result = run_config(probe);
        check_snapshot(probe.after_signal, 0.0, 0, value.signal_book, "[]");
        check_snapshot(result, value.fill_position, value.fill_trades,
                       "[]", value.trade_book);
    }
}

int main() {
    std::printf("--- production default flat MARKET gross admission ---\n");
    test_default_exact_pair_admission();
    test_exact_book_controls_remain_ordinary();
    test_configuration_controls_and_explicit_ki65_stay_inert();

    std::printf("\n=== Results: %d passed, %d failed ===\n",
                tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
