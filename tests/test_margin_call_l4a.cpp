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
#include <tuple>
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
    explicit ShortPathHost(double margin = 100.0, double qty_step = 0.0,
                           double capital = 1000.0) {
        initial_capital_ = capital;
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
    CHECK(host.row(0).exit_id == "Close position order");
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
    // At 100 equity and margin are both 1000, which is enough. At 100.01
    // equity is 1000 - 10 * 0.01 = 999.90 and the margin 1000.10.
    // expectation corrected: 100 -> 100.01, the first tick short of margin.
    CHECK(near(host.liquidation_price(), 100.01));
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

void test_zero_margin_keeps_fractional_long() {
    struct LongHost final : MarginHost {
        LongHost() {
            // With zero required margin, rounding at the entry bar's high
            // cannot trim the quantity before the requested close.
            initial_capital_ = 1032383.8221439;
            margin_long_ = margin_short_ = 0.0;
            commission_value_ = 0.0;
            process_orders_on_close_ = false;
            syminfo_.pointvalue = 1.0;
            syminfo_.qty_step = qty_step_ = 0.01;
            syminfo_mintick_ = 0.00001;
        }
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() == 0) strategy_entry("L", true, kNaN, kNaN, 891538.56);
            if (pine_bar_index() == 1) strategy_close("L", "survivor");
        }
    } host;
    const Bar tape[] = {
        bar(1749754800000LL, 1.15776, 1.15798, 1.15754, 1.15798),
        bar(1749755700000LL, 1.15798, 1.15808, 1.15760, 1.15761),
        bar(1749756600000LL, 1.15762, 1.15798, 1.15748, 1.15788),
        bar(1749757500000LL, 1.15788, 1.15804, 1.15762, 1.15762),
    };
    host.run(tape, 4);
    const bool ready = host.last_error().empty() && host.script_bars_processed() == 4
                    && host.trade_count() == 1;
    CHECK(ready);
    if (!ready) {
        std::fprintf(stderr, "NOT COMPARED zero margin: error '%s'/'' bars %lld/4 trades %d/1\n",
                     host.last_error().c_str(), static_cast<long long>(host.script_bars_processed()),
                     host.trade_count());
        return;
    }
    const auto trade = host.row(0);
    CHECK(trade.exit_comment == "survivor");
    CHECK(trade.exit_time == tape[2].timestamp);
    CHECK(std::abs(trade.qty - 891538.56) < 1e-6);
    CHECK(std::abs(trade.exit_price - tape[2].open) < 1e-12);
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

bool single_short_call(ShortPathHost& host, const Bar (&tape)[2]) {
    host.run(tape, 2);
    const bool ready = host.last_error().empty() && host.script_bars_processed() == 2
                    && host.trade_count() == 1;
    CHECK(ready);
    if (!ready) {
        std::fprintf(stderr, "NOT COMPARED high %.12g: error '%s'/'' bars %lld/2 trades %d/1\n",
                     tape[1].high, host.last_error().c_str(),
                     static_cast<long long>(host.script_bars_processed()), host.trade_count());
        return false;
    }
    CHECK(host.row(0).exit_comment == "Margin call");
    CHECK(near(host.row(0).exit_price, tape[1].high, 1e-12));
    return true;
}

void test_short_one_step_boundary() {
    constexpr double step = 0.0001;
    for (const double entry : {1999.99, 2000.00}) {
        const double high = entry == 1999.99 ? 2000.00 : 2000.01;
        const double capital = 10 * entry;
        const double equity = capital - (high - entry) * 10;
        const double raw = 10 - equity / high;
        const double distance = std::abs(raw / step - std::round(raw / step));
        CHECK(raw < step);
        CHECK(high == 2000.00 ? distance < 1e-6 : distance > 1e-6);
        const Bar tape[] = {
            bar(1000, entry, entry, entry - 1, entry),
            bar(2000, entry, high, entry - 1, entry),
        };
        ShortPathHost plain(100, step, capital);
        ShortPathHost tagged(100, step, capital);
        tagged.set_syminfo_metadata("margin_zero_cover_full_liquidation", 1.0);
        const bool plain_ready = single_short_call(plain, tape);
        const bool tagged_ready = single_short_call(tagged, tape);
        if (high == 2000.00) {
            // A shortfall of 0.20 at 2000 covers exactly one step.
            if (tagged_ready) {
                CHECK(near(tagged.trade_size(0), 4 * step, 1e-12));
                CHECK(near(tagged.position(), -(10 - 4 * step), 1e-12));
            }
        } else {
            // At 2000.01 the same shortfall covers less than one step.
            if (plain_ready) {
                CHECK(near(plain.trade_size(0), 1.0, 1e-12));
                CHECK(near(plain.position(), -9.0, 1e-12));
            }
            if (tagged_ready) {
                CHECK(near(tagged.trade_size(0), 1.0, 1e-12));
                CHECK(near(tagged.position(), -9.0, 1e-12));
            }
        }
    }
}

void test_short_nonzero_cover() {
    const Bar tape[] = {
        bar(1000, 100, 100, 99, 100),
        bar(2000, 100, 100.80, 99, 100),
    };
    ShortPathHost host(100, 0.1);
    host.set_syminfo_metadata("margin_zero_cover_full_liquidation", 1.0);
    if (!single_short_call(host, tape)) return;
    // The deficit buys 1.58 steps. Count one step before multiplying by four.
    CHECK(near(host.trade_size(0), 0.4));
    CHECK(near(host.position(), -9.6));
}

void test_short_account_fx() {
    const Bar tape[] = {
        bar(1000, 100, 100, 99, 100),
        bar(2000, 100, 105, 99.5, 104),
    };
    constexpr double rate = 2;
    ShortPathHost host;
    CHECK(host.set_account_currency_fx_scalar(rate));
    if (!single_short_call(host, tape)) return;
    // Five units at 100 cost 1000. At 105 the account has 950 left.
    const double cut = 4 * (5 - 950 / (105 * rate));
    CHECK(near(host.trade_size(0), cut));
    CHECK(near(host.position(), -(5 - cut)));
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
    CHECK(host.row(0).exit_id == "Close position order");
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

void test_margin_call_after_fill_calculation() {
    struct LongHost final : MarginHost {
        explicit LongHost(bool after_fills) {
            attach_pine_execution_adapter();
            source::PineStrategyConfig config;
            config.initial_capital = 1000;
            config.margin_long = 50;
            config.calc_on_order_fills = after_fills;
            configure_pine_strategy(config);
            set_syminfo_pointvalue(1);
            set_syminfo_metadata("qty_step", 1);
            set_syminfo_mintick(0.01);
        }
        int calculations = 0, calls = 0;
        void on_source_bar(const Bar&) override {
            ++calculations;
            if (pine_bar_index() == 0 && position() == 0)
                strategy_entry("L", true, kNaN, kNaN, 15);
        }
        void on_margin_call(const native_order::MarginCallEvent& call) override {
            ++calls;
            CHECK(call.required == 450 && call.equity == 400);
            CHECK(call.fill_price == 60 && call.units == 4);
        }
    };
    const Bar tape[] = {
        bar(0, 100, 100, 100, 100),
        bar(60000, 100, 100, 60, 61),
        bar(120000, 61, 61, 61, 61),
    };
    const auto play = [&](LongHost& host, const char* mode, int calculations) {
        host.run(tape, 3);
        const int rows = margin_rows(host);
        const bool ready = host.last_error().empty() && host.script_bars_processed() == 3
                        && host.calculations == calculations && host.calls == 1
                        && host.trade_count() == 1 && rows == 1;
        CHECK(ready);
        if (!ready) {
            std::fprintf(stderr, "NOT COMPARED calc_on_order_fills=%s: error '%s'/'' bars %lld/3 "
                         "calculations %d/%d trades %d/1 margin_rows %d/1 margin_calls %d/1 held %.12g/11\n",
                         mode, host.last_error().c_str(), static_cast<long long>(host.script_bars_processed()),
                         host.calculations, calculations, host.trade_count(), rows, host.calls, host.position());
            return false;
        }
        const auto trade = host.row(0);
        std::printf("calc_on_order_fills=%s calculations=%d trades=%d margin_calls=%d "
                    "entry=%.12g exit=%.12g qty=%.12g entry_bar=%d exit_bar=%d held=%.12g\n",
                    mode, host.calculations, host.trade_count(), host.calls, trade.entry_price,
                    trade.exit_price, trade.qty, trade.entry_bar_index, trade.exit_bar_index, host.position());
        // Rule 21: the low needs 450 against equity 400. Cut 4 * floor(50 / 30).
        CHECK(trade.is_long && trade.entry_price == 100 && trade.exit_price == 60 && trade.qty == 4);
        CHECK(trade.entry_bar_index == 1 && trade.exit_bar_index == 1);
        CHECK(host.position() == 11);
        return true;
    };
    LongHost close_only(false), after_fills(true);
    const bool off = play(close_only, "off", 3);
    const bool on = play(after_fills, "on", 4);
    if (!off || !on) return;
    const auto row = [](const Trade& t) {
        return std::make_tuple(t.entry_id, t.exit_id, t.exit_comment, t.is_long, t.entry_time,
                               t.exit_time, t.entry_price, t.exit_price, t.qty, t.pnl, t.commission);
    };
    CHECK(row(close_only.row(0)) == row(after_fills.row(0)));
}

void test_long_at_negative_low() {
    struct LongHost final : MarginHost {
        LongHost(double capital, double margin) {
            initial_capital_ = capital;
            margin_long_ = margin;
            process_orders_on_close_ = false;
            syminfo_.pointvalue = 1000;
            syminfo_.qty_step = qty_step_ = 1;
            syminfo_mintick_ = 0.01;
        }
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() == 0) strategy_entry("Oak", true, kNaN, kNaN, 1);
        }
    };
    const Bar tape[] = {
        bar(0, 47, 47, 47, 47),
        bar(60000, 47.13, 47.13, 47.13, 47.13),
        bar(120000, 17.73, 17.85, -40.32, -37.63),
    };
    // Only the middle account falls below its signed requirement at the low.
    struct Row { double capital, margin; int calls; };
    const Row rows[] = {{107610, 100, 0}, {63258, 50, 1}, {79386, 50, 0}};
    for (const auto& row : rows) {
        LongHost host(row.capital, row.margin);
        host.run(tape, 3);
        const bool ready = host.last_error().empty() && host.script_bars_processed() == 3
                        && host.trade_count() == row.calls;
        CHECK(ready);
        if (!ready) {
            std::fprintf(stderr, "NOT COMPARED capital %.0f: error '%s'/'' bars %lld/3 trades %d/%d\n",
                         row.capital, host.last_error().c_str(),
                         static_cast<long long>(host.script_bars_processed()), host.trade_count(), row.calls);
            continue;
        }
        CHECK(host.position() == 1 - row.calls);
        if (!row.calls) {
            CHECK(near(host.average(), 47.13));
            continue;
        }
        const auto trade = host.row(0);
        CHECK(trade.entry_time == tape[1].timestamp && near(trade.entry_price, 47.13));
        CHECK(trade.exit_comment == "Margin call" && trade.is_long && trade.qty == 1);
        CHECK(trade.exit_time == tape[2].timestamp && near(trade.exit_price, tape[2].low));
    }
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
        CHECK(host.row(0).exit_id == "Close position order");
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
    test_zero_margin_keeps_fractional_long();
    test_grid_floor_before_four_x();
    test_short_one_step_boundary();
    test_short_nonzero_cover();
    test_short_account_fx();
    test_leveraged_long_adverse_low();
    test_margin_call_after_fill_calculation();
    test_long_at_negative_low();
    test_stream_tick_margin_checkpoint();
    std::printf("%d passed, %d failed\\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
