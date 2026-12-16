#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

// Public native-route twin for the legacy margin-call family.  Every position
// begins with a source command in on_source_bar; all observations come from
// closed trades, the physical-position projection, or the restored generated
// margin_liquidation_price surface.  Deliberately synthetic owner snapshots
// from the retired route are itemized in DELETION-LEDGER.md instead.

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int passed = 0;
int failed = 0;

#define CHECK(expr) do {                                                       \
    if (expr) ++passed; else {                                                 \
        ++failed; std::printf("FAIL %d %s\\n", __LINE__, #expr);             \
    }                                                                          \
} while (0)

bool near(double actual, double expected, double tolerance = 1e-6) {
    return std::abs(actual - expected) <= tolerance;
}

Bar bar(std::int64_t timestamp, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, timestamp};
}

class MarginHost : public source::PineStrategyHost {
public:
    Trade row(int index) const { return get_trade(index); }
    double trade_size(int i) const {
        const Trade trade = get_trade(i);
        const double signed_size = closed_trade_size(i);
        CHECK(trade.qty >= 0.0);
        CHECK(signed_size == (trade.is_long ? trade.qty : -trade.qty));
        return trade.is_long ? signed_size : -signed_size;
    }
    double position() const { return physical_position().signed_units; }
    double average() const { return physical_position().average_price; }
    double liquidation_price() const { return margin_liquidation_price(); }
};

class ShortPathHost final : public MarginHost {
public:
    explicit ShortPathHost(double margin = 100.0, double qty_step = 0.0) {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        // The control uses the same bars with a zero requirement on both sides.
        margin_long_ = margin_short_ = margin;
        process_orders_on_close_ = true;
        qty_step_ = qty_step;
        syminfo_mintick_ = 0.01;
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false, kNaN, kNaN, kNaN);
    }
};

class LeveragedLongHost final : public MarginHost {
public:
    LeveragedLongHost() {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 20.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        margin_long_ = 50.0;
        process_orders_on_close_ = true;
        syminfo_mintick_ = 0.01;
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, kNaN, kNaN, 20.0);
    }
};

class StreamShortHost final : public MarginHost {
public:
    static constexpr double kQtyStep = 0.0001;
    StreamShortHost() {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 10.0;
        margin_short_ = 100.0;
        process_orders_on_close_ = true;
        syminfo_.qty_step = qty_step_ = kQtyStep;
        syminfo_mintick_ = 0.01;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false, kNaN, kNaN, 10.0);
    }
};

int margin_rows(const MarginHost& host) {
    int count = 0;
    for (int index = 0; index < host.trade_count(); ++index) {
        if (host.row(index).exit_comment == "Margin call") ++count;
    }
    return count;
}

void test_short_adverse_path() {
    // A short fills at 100. At the high of 105 the account lacks 100.
    const std::vector<Bar> tape = {
        bar(1000, 100.0, 100.0, 99.0, 100.0),
        bar(2000, 100.0, 105.0, 99.5, 104.0),
        bar(3000, 104.0, 130.0, 103.0, 128.0),
        bar(4000, 128.0, 140.0, 127.0, 139.0),
    };
    ShortPathHost host;
    host.run(tape.data(), static_cast<int>(tape.size()));

    CHECK(host.last_error().empty());
    CHECK(host.trade_count() >= 1);
    if (host.trade_count() < 1) {
        std::fprintf(stderr, "NOT COMPARED short: expected at least one trade, got %d\n",
                     host.trade_count());
        return;
    }
    CHECK(margin_rows(host) >= 1);
    CHECK(host.row(0).exit_id == "__margin_call__");
    CHECK(host.row(0).exit_comment == "Margin call");
    CHECK(near(host.row(0).entry_price, 100.0));
    CHECK(near(host.row(0).exit_price, 105.0));
    // derived from rules 18 and 21: no declared step, so the cut counts in 1e-8 units
    // expectation corrected: 3.8092 -> 3.8095238, because 100 / 105 covers 95238095 units.
    CHECK(host.trade_size(0) == 4 * 95238095 * 0.00000001);
    CHECK(host.row(0).entry_time == 1000);
    CHECK(host.row(0).exit_time == 2000);
    CHECK(host.position() < 0.0);
    CHECK(std::abs(host.position()) < 10.0);
    CHECK(near(host.average(), 100.0));
}

void test_liquidation_price_and_no_adverse_call() {
    const std::vector<Bar> tape = {
        bar(1000, 100.0, 100.0, 99.0, 100.0),
        bar(2000, 100.0, 100.0, 99.5, 100.0),
    };
    ShortPathHost host;
    host.run(tape.data(), static_cast<int>(tape.size()));

    CHECK(host.last_error().empty());
    CHECK(host.trade_count() == 0);
    CHECK(margin_rows(host) == 0);
    CHECK(near(host.position(), -10.0));
    CHECK(near(host.average(), 100.0));
    CHECK(near(host.liquidation_price(), 100.0));
    CHECK(std::isfinite(host.liquidation_price()));
}

void test_zero_margin_keeps_the_short() {
    const std::vector<Bar> tape = {
        bar(1000, 100.0, 100.0, 99.0, 100.0),
        bar(2000, 100.0, 105.0, 99.5, 104.0),
        bar(3000, 104.0, 200.0, 103.0, 199.0),
    };
    ShortPathHost host(/*margin=*/0.0);
    host.run(tape.data(), static_cast<int>(tape.size()));

    CHECK(host.last_error().empty());
    CHECK(host.trade_count() == 0);
    CHECK(margin_rows(host) == 0);
    CHECK(near(host.position(), -10.0));
    CHECK(near(host.average(), 100.0));
    // A position with zero required margin has no liquidation price.
    CHECK(std::isnan(host.liquidation_price()));
}

void test_grid_floor_before_four_x() {
    const std::vector<Bar> tape = {
        bar(1000, 100.0, 100.0, 99.0, 100.0),
        bar(2000, 100.0, 105.0, 99.5, 104.0),
        bar(3000, 104.0, 130.0, 103.0, 128.0),
    };
    ShortPathHost host(/*margin=*/100.0, /*qty_step=*/0.5);
    host.run(tape.data(), static_cast<int>(tape.size()));

    CHECK(host.last_error().empty());
    CHECK(host.trade_count() >= 2);
    if (host.trade_count() < 2) {
        std::fprintf(stderr, "NOT COMPARED grid: expected at least two trades, got %d\n",
                     host.trade_count());
        return;
    }
    CHECK(host.row(0).exit_comment == "Margin call");
    CHECK(near(host.trade_size(0), 2.0));
    CHECK(near(host.row(0).exit_price, 105.0));
    CHECK(host.row(1).exit_comment == "Margin call");
    CHECK(near(host.trade_size(1), 8.0));
    CHECK(near(host.row(1).exit_price, 130.0));
    CHECK(near(host.position(), 0.0));
}

void test_leveraged_long_adverse_low() {
    const std::vector<Bar> tape = {
        bar(1000, 100.0, 100.0, 100.0, 100.0),
        bar(2000, 100.0, 101.0, 95.0, 96.0),
    };
    LeveragedLongHost host;
    host.run(tape.data(), static_cast<int>(tape.size()));

    CHECK(host.last_error().empty());
    CHECK(host.trade_count() == 1);
    if (host.trade_count() != 1) {
        std::fprintf(stderr, "NOT COMPARED long: expected one trade, got %d\n", host.trade_count());
        return;
    }
    CHECK(host.row(0).exit_id == "__margin_call__");
    CHECK(host.row(0).exit_comment == "Margin call");
    CHECK(near(host.row(0).entry_price, 100.0));
    CHECK(near(host.row(0).exit_price, 95.0));
    // derived from rules 18 and 21: no declared step, so the cut counts in 1e-8 units
    // expectation corrected: 4.2104/15.7896 -> 4.21052628/15.78947372,
    // because 50 / 47.5 covers 105263157 units before the fourfold cut.
    CHECK(host.trade_size(0) == 4 * 105263157 * 0.00000001);
    CHECK(host.position() == (2000000000 - 4 * 105263157) * 0.00000001);
    CHECK(host.liquidation_price() < 100.0);
}

void test_stream_tick_margin_checkpoint() {
    // The first print of the next minute opens the bar. Read the account
    // before another print or the close can move the walk forward.
    const Bar warmup[] = {
        bar(0, 100.0, 100.0, 100.0, 100.0),
        bar(60000, 100.0, 100.0, 100.0, 100.0),
    };
    StreamShortHost host;
    CHECK(host.stream_begin(warmup, 2, "1", "1"));
    CHECK(near(host.position(), -10.0));
    const TradeTick adverse{120000, 1, 105.0, 1.0};
    CHECK(host.stream_push_tick(adverse));
    // Recorded on TradingView (2026-12-15): without a calculation the
    // next print trades the units counted at the shortfall.
    CHECK(host.trade_count() == 0);
    CHECK(host.position() == -10.0);
    CHECK(host.stream_push_tick({120001, 2, 104.0, 1.0}));
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) {
        CHECK(host.row(0).exit_id == "__margin_call__");
        CHECK(host.row(0).exit_comment == "Margin call");
        CHECK(host.row(0).exit_price == 104.0);
        // "If something is missing, the call is for `4 × floor(missing / (price × rate) / step)` steps; if that is zero, for one whole unit."
        // At 105 the deficit is 1050 - 950 = 100.
        CHECK(host.trade_size(0) == 4 * 9523 * StreamShortHost::kQtyStep);
    } else {
        std::fprintf(stderr, "NOT COMPARED adverse print: expected one trade, got %d\n",
                     host.trade_count());
    }
    CHECK(host.position() == -(100000 - 4 * 9523) * StreamShortHost::kQtyStep);
    CHECK(host.stream_end(false));
}

}  // namespace

int main() {
    test_short_adverse_path();
    test_liquidation_price_and_no_adverse_call();
    test_zero_margin_keeps_the_short();
    test_grid_floor_before_four_x();
    test_leveraged_long_adverse_low();
    test_stream_tick_margin_checkpoint();
    std::printf("%d passed, %d failed\\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
