// SPDX-License-Identifier: Apache-2.0
// A program's account values what it holds at the price as it is, whatever word
// the price grid has (docs/pages/native-engine.md, "Price grid"), as in version
// 1.16.0. One that counts money in ten digits values it on the tick, as a
// script's account does (the same page, and test_script_account_price for the same
// prices). The tick is 1 in every row but the closed trade's, one unit moves one
// for one, no fee.
#include "native_current_fixture.hpp"

#include <pineforge/native_c_api.h>

#include <string>

using namespace r4_test;

namespace {
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Grid {
    const char* name;
    NativePriceGrid word;
    std::uint32_t c_word;
    bool ten_digits;  // the account sees each price on the tick
};
constexpr Grid grids[] = {
    {"none", NativePriceGrid::None, PF_NATIVE_PRICE_GRID_NONE, false},
    {"fills", NativePriceGrid::QuantizeFills, PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS, false},
    {"fills and triggers", NativePriceGrid::QuantizeFillsAndTriggers,
     PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS_AND_TRIGGERS, false},
    {"none, ten digits", NativePriceGrid::None, PF_NATIVE_PRICE_GRID_NONE, true},
    {"fills, ten digits", NativePriceGrid::QuantizeFills, PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS, true},
    {"fills and triggers, ten digits", NativePriceGrid::QuantizeFillsAndTriggers,
     PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS_AND_TRIGGERS, true},
};

struct Book final : Host {
    std::vector<no::MarginCallEvent> calls;
    double profit(double price) const { return open_profit(price); }
    void on_native_margin_call(const no::MarginCallEvent& call) override { calls.push_back(call); }
};

NativeRunSpec settings(const Grid& grid, double capital) {
    auto s = spec("account-price");
    s.price_tick = 1;
    s.price_grid = grid.word;
    s.ten_digit_money = grid.ten_digits;
    s.quantity_grid = 1;
    s.initial_capital = capital;
    s.report_policy = NativeReportPolicy::KernelRecorded;
    return s;
}

// Ten units from 100 with 10,000 of capital. The second close is a gain, the
// third a loss, so the greatest fall is the sum of both.
struct Held {
    const char* name;
    double units, second, third, gain, loss;
};
constexpr Held held[] = {
    // 10 * 8.4 = 84 and 10 * 3.4 = 34. On the ticks 108 and 97 it is 80 and 30.
    {"long between two ticks", 10, 108.4, 96.6, 84, 34},
    // The same distances. On the ticks 92 and 103 it is 80 and 30.
    {"short between two ticks", -10, 91.6, 103.4, 84, 34},
    // Prices on the tick stay as they are.
    {"long on the tick", 10, 108, 97, 80, 30},
    {"short on the tick", -10, 92, 103, 80, 30},
};

void what_is_held(const Grid& grid, Held row) {
    double seen = row.second;
    if (grid.ten_digits) {
        seen = row.units > 0 ? 108 : 92;
        row.gain = 80;
        row.loss = 30;
    }
    Book h;
    h.calculation = [&](Host&) {
        if (h.calculations == 1) apply(h, put(h, tx(row.units)));
        if (h.calculations == 2) {
            near(h.native_marked_equity(row.second), 10000 + row.gain);
            near(h.profit(row.second), row.gain);
            const auto lots = h.native_open_lots(row.second);
            REQUIRE(lots.size() == 1);
            CHECK(lots[0].mark == seen);
            near(lots[0].unrealized_pnl, row.gain);
            double visited = missing;
            h.native_visit_open_lots(row.second, &visited, [](void* to, const NativeOpenLotView& lot) {
                *static_cast<double*>(to) = lot.unrealized_pnl;
            });
            near(visited, row.gain);
        }
        if (h.calculations == 3) {
            // Without a mark the lot answers only what the prints have shown it.
            const auto lots = h.native_open_lots(missing);
            REQUIRE(lots.size() == 1);
            near(lots[0].favorable_excursion, row.gain);
            near(lots[0].adverse_excursion, row.loss);
        }
    };
    run(h, settings(grid, 10000), {100, row.second, row.third});
    completed(h);
    CHECK(h.calculations == 3);
    ReportC report{};
    h.fill_report(&report);
    CHECK(report.equity_curve_len == 3);
    if (report.equity_curve_len == 3) {
        near(report.equity_curve[1].equity, 10000 + row.gain);
        near(report.equity_curve[1].open_profit, row.gain);
        near(report.equity_curve[2].equity, 10000 - row.loss);
    }
    near(report.metrics.equity.max_equity_drawdown, row.gain + row.loss);
    BacktestEngine::free_report(&report);
}

// One unit from 0.3 to 0.7 with a tick of 0.1 and no grid. In doubles 0.7 - 0.3 is
// the number below, as in version 1.16.0. With 7 * 0.1 and 3 * 0.1, each the next
// double above its price, the open lot and the closed trade have 0.4 in ten digits.
void closed_trade(const Grid& grid, double side) {
    Book h;
    const double gain = side * (grid.ten_digits ? .4 : .39999999999999997);
    h.calculation = [&](Host&) {
        if (h.calculations == 1) apply(h, put(h, tx(side)));
        if (h.calculations != 2) return;
        const auto lots = h.native_open_lots(.7);
        REQUIRE(lots.size() == 1);
        CHECK(lots[0].unrealized_pnl == gain);
        apply(h, put(h, flat()));
    };
    auto s = settings(grid, 10000);
    s.price_tick = .1;
    run(h, s, {.3, .7});
    completed(h);
    REQUIRE(h.rows().size() == 1);
    CHECK(h.rows()[0].entry_price == .3 && h.rows()[0].exit_price == .7);
    CHECK(h.rows()[0].pnl == gain);
}

// A thousand units from 100. A tenth of their value has to be covered. A call sells
// four times what is missing, cut to whole units. With a grid it trades on the tick, and
// what a unit gains there is added to the tenth that it gives back
// (docs/pages/native-engine.md, "When equity falls short").
// expectation corrected: the notice's 8,900 for 9,060 and 10,700 for 10,940 -> the units
// of the call, because the notice tells what the sale leaves (native_order.hpp,
// MarginCallEvent). What the look found shows in the size of the sale.
struct Margin {
    const char* name;
    double units, price, capital;
    double called[2];   // without a grid, and with one
    double on_tick[2];  // the same in ten digits
};
constexpr Margin margins[] = {
    // 18,300 - 9,400 = 8,900 is short of 9,060. The tick 91 leaves 9,300 for 9,100.
    // 4 * 160 / 9.06 = 70.6, and sold on the tick 91: 4 * 160 / (9.06 + .4) = 67.7.
    {"long, short of money only between the ticks", 1000, 90.6, 18300, {70, 67}, {0, 0}},
    // 18,800 - 9,600 = 9,200 covers 9,040. The tick 90 leaves 8,800 for 9,000.
    // Sold at 90.4: 4 * 200 / (9 + .4) = 85.1, and on the tick 90: 4 * 200 / 9 = 88.9.
    {"long, short of money only on the tick", 1000, 90.4, 18800, {0, 0}, {85, 88}},
    // 20,100 - 9,400 = 10,700 is short of 10,940. The tick 109 leaves 11,100 for 10,900.
    // 4 * 240 / 10.94 = 87.8, and bought on the tick 109: 4 * 240 / (10.94 + .4) = 84.7.
    {"short, short of money only between the ticks", -1000, 109.4, 20100, {87, 84}, {0, 0}},
    // 20,800 - 9,600 = 11,200 covers 10,960. The tick 110 leaves 10,800 for 11,000.
    // Bought at 109.6: 4 * 200 / (11 + .4) = 70.2, and on the tick 110: 4 * 200 / 11 = 72.7.
    {"short, short of money only on the tick", -1000, 109.6, 20800, {0, 0}, {70, 72}},
};

void margin_call(const Grid& grid, const Margin& row) {
    Book h;
    h.calculation = [&](Host&) {
        if (h.calculations == 1) apply(h, put(h, tx(row.units)));
    };
    auto s = settings(grid, row.capital);
    s.margin = NativeMarginModel{0.1, 0.1, 0.1, 0.1, 4};
    run(h, s, {100, row.price, row.price});
    completed(h);
    CHECK(h.calculations == 3);
    // The sale is four times what is missing, so one call is enough.
    const double called = (grid.ten_digits ? row.on_tick : row.called)[grid.word != NativePriceGrid::None];
    CHECK(h.calls.size() == (called ? 1u : 0u));
    if (called && !h.calls.empty()) CHECK(h.calls[0].units == called);
}

// Ten units from 100 lose 94 at 90.6 and 96 at 90.4. On the ticks 91 and 90
// they lose 90 and 100, so in ten digits it is the other way round.
struct Loss {
    const char* name;
    double units, price, limit;
    bool reached;
};
constexpr Loss losses[] = {
    {"long, a limit of 92 is reached between the ticks", 10, 90.6, 92, true},
    {"long, a limit of 98 is reached only on the tick", 10, 90.4, 98, false},
    {"short, a limit of 92 is reached between the ticks", -10, 109.4, 92, true},
    {"short, a limit of 98 is reached only on the tick", -10, 109.6, 98, false},
};

void loss_limit(const Grid& grid, const Loss& row, bool daily) {
    Book h;
    h.calculation = [&](Host&) {
        if (h.calculations == 1) apply(h, put(h, tx(row.units)));
        if (h.calculations == 3) CHECK(h.native_risk_state().blocked == (row.reached != grid.ten_digits));
    };
    auto s = settings(grid, 10000);
    auto& limits = s.risk.emplace();
    (daily ? limits.max_intraday_loss : limits.max_drawdown) = NativeLossLimit{row.limit, false};
    run(h, s, {100, row.price, row.price});
    completed(h);
    CHECK(h.calculations == 3);
}

// 64.5 percent of 10,084 is 6,504.18. At the price of the call that buys 60
// units at 108.4 and sells 71 at 91.6. Of 10,080, the equity on the tick, it is
// 6,501.6, for 59 and 70 units only. That is the account in ten digits.
// expectation corrected: 100 -> 60 and 71, with 64.5 percent in place of 99.2,
// because the limit an order waits for plays no part in a size fixed at the
// call (docs/pages/native-engine.md, "The sizing price").
void share_of_the_equity(const Grid& grid, double side) {
    Book h;
    h.calculation = [&](Host&) {
        if (h.calculations == 1) apply(h, put(h, tx(side * 10)));
        if (h.calculations != 2) return;
        no::Sized share;
        share.side = side > 0 ? no::Side::Long : no::Side::Short;
        share.basis = no::EquityFraction{0.645};
        share.time = no::SizeTime::AtAcceptance;
        put(h, {share, "share", "", no::Limit{100}});
    };
    run(h, settings(grid, 10000), {100, side > 0 ? 108.4 : 91.6, 100 - side});
    completed(h);
    const int bought = (side > 0 ? 60 : 71) - grid.ten_digits;
    CHECK(h.physical_position().signed_units == side * (10 + bought));
}

// The same account behind the C interface. The order of the first close fills
// at the second open.
struct CBook {
    double units;
    pf_strategy_t host{};
    int bars = 0;
    double equity = missing;

    static int calculate(void* user, const pf_bar_t* bar, const pf_native_decision_v1*) {
        auto& book = *static_cast<CBook*>(user);
        ++book.bars;
        if (book.bars == 1) {
            pf_native_request_v1 order{};
            order.struct_size = sizeof order;
            order.version = PF_NATIVE_API_VERSION;
            order.label = "open";
            order.intent = PF_NATIVE_INTENT_TRANSACT;
            order.intent_value = book.units;
            std::uint64_t id = 0;
            const int sent = strategy_native_submit_v1(book.host, &order, &id, nullptr);
            CHECK(sent == PF_NATIVE_OK);
        }
        if (book.bars == 3) {
            const int read = strategy_native_marked_equity_v1(book.host, bar->close, &book.equity);
            CHECK(read == PF_NATIVE_OK);
        }
        return 0;
    }
};

void through_c(const Grid& grid, double side) {
    CBook book{side * 10};
    pf_native_callbacks_v1 callbacks{};
    callbacks.struct_size = sizeof callbacks;
    callbacks.version = PF_NATIVE_API_VERSION;
    callbacks.user = &book;
    callbacks.on_bar = CBook::calculate;
    book.host = strategy_native_host_create_v1(&callbacks);
    REQUIRE(book.host);
    pf_native_run_spec_v1 s{};
    s.struct_size = sizeof s;
    s.session_key = "account-price";
    s.run_number = 1;
    s.input_tf = s.script_tf = "1";
    s.ticker = s.basecurrency = "MOCK";
    s.tickerid = "TEST:MOCK";
    s.type = "crypto";
    s.currency = "USD";
    s.description = s.volumetype = s.chart_timezone = "";
    s.timezone = "UTC";
    s.session = "24x7";
    s.allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_BOTH;
    s.initial_capital = 10000;
    s.point_value = s.account_fx = s.price_tick = 1;
    s.fee_kind = PF_NATIVE_FEE_CASH_PER_UNIT;
    pf_native_run_spec_ext_v1 ext{};
    ext.struct_size = sizeof ext;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_REPORT | PF_NATIVE_SPEC_EXT_PRICE_GRID;
    ext.report_policy = PF_NATIVE_REPORT_KERNEL_RECORDED;
    ext.price_grid = grid.c_word;
    if (grid.ten_digits) ext.present_mask |= PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY;
    ext.ten_digit_money = grid.ten_digits;
    const int configured = strategy_configure_native_ext_v1(book.host, &s, &ext);
    CHECK(configured == PF_NATIVE_OK);
    pf_bar_t bars[3]{};
    const double closes[] = {100, 100, side > 0 ? 108.4 : 91.6};
    for (int i = 0; i < 3; ++i) {
        bars[i].open = bars[i].high = bars[i].low = bars[i].close = closes[i];
        bars[i].volume = 1;
        bars[i].timestamp = T + i * 60000LL;
    }
    pf_report_t report{};
    const int ran = strategy_native_run_v1(book.host, bars, 3, &report);
    CHECK(ran == PF_NATIVE_OK && book.bars == 3);
    // 10,000 + 10 * 8.4 = 10,084. On the tick it is 10,080.
    const double equity = grid.ten_digits ? 10080 : 10084;
    near(book.equity, equity);
    CHECK(report.equity_curve_len == 3);
    if (report.equity_curve_len == 3) near(report.equity_curve[2].equity, equity);
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(book.host);
}

template<class F>
void row(const Grid& grid, const char* name, F f) {
    const std::string label = std::string("grid ") + grid.name + ": " + name;
    test(label.c_str(), f);
}
} // namespace

int main() {
    for (const auto& grid : grids) {
        for (const auto& r : held) row(grid, r.name, [&] { what_is_held(grid, r); });
        for (const auto& r : margins) row(grid, r.name, [&] { margin_call(grid, r); });
        for (const auto& r : losses) {
            row(grid, r.name, [&] { loss_limit(grid, r, false); });
            row(grid, r.name, [&] { loss_limit(grid, r, true); });
        }
        row(grid, "a long share of the equity", [&] { share_of_the_equity(grid, 1); });
        row(grid, "a short share of the equity", [&] { share_of_the_equity(grid, -1); });
        row(grid, "long through C", [&] { through_c(grid, 1); });
        row(grid, "short through C", [&] { through_c(grid, -1); });
    }
    for (const auto* grid : {&grids[0], &grids[3]}) {
        row(*grid, "a long's closed trade", [&] { closed_trade(*grid, 1); });
        row(*grid, "a short's closed trade", [&] { closed_trade(*grid, -1); });
    }
    return failures == 0 ? 0 : 1;
}
