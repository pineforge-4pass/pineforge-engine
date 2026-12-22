// SPDX-License-Identifier: Apache-2.0
// At a halt that a trail's own start has made, every trail sees the tick, also at an open and after
// the close. Only the pass after the second round shows the chart's own price. Away from such a
// halt only the chart's own price starts a trail. The rule is recorded on TradingView; the prices
// and the money here are made up.
#include <pineforge/order_machine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t first_bar = 20'000LL * 24 * 60 * minute;
constexpr int bar_count = 4;

// All prices are those of the long side. The short side has 200 - price in their place.
struct Prices { double open, high, low, close; };
struct Sale { double units, price; int bar; };

// The first lot of 10 opens at 100. The exit for all lots is called at a close of tick 100, which
// is the start of its trail. The second lot of 10 opens after that call.
struct Row {
    const char* name;
    double capital;
    double offset, limit;
    Prices bars[bar_count - 1]; // after a first bar at 100: the call, then two more
    int held;                   // at the end
    Sale sales[4];
    bool third = false;    // one more lot of 10, sent at the close of bar 2
    bool on_close = false; // process_orders_on_close
    bool live = false;     // every price of bar 2 is a print of its own
};

// Half of the value is required, 1,000 for 20 units at 100, and a unit pays 2.50 at each fill. With
// 1,030 the second lot is paid for by 1,030 - 25 = 1,005. Its own fee leaves 980. The 20 missing
// are less than a unit, so the margin call sells one unit of the first lot. 977.50 then carry 19.
constexpr double short_of_money = 1030, rich = 100'000;
const double last_bit = std::nextafter(100.0, 200.0);

const Row rows[] = {
    // The account looks between the two passes. Its call puts every exit to sleep and wakes only
    // those of the lot it cuts. The open's own price is better than the tick, if only by its last
    // bit, and wakes the exits of the second lot.
    {"margin call at the open", short_of_money, 1, none,
     {{100, 100, 100, 100}, {100.4, 110, 98, 98}, {98, 98, 98, 98}}, 0,
     {{1, 100, 2}, {9, 99, 2}, {10, 99, 2}}},
    {"margin call at the open, limit", short_of_money, 50, 103,
     {{100, 100, 100, 100}, {100.4, 110, 100, 100}, {100, 100, 100, 100}}, 0,
     {{1, 100, 2}, {9, 103, 2}, {10, 103, 2}}},
    {"margin call at the open, last bit", short_of_money, 1, none,
     {{100, 100, 100, 100}, {last_bit, 110, 98, 98}, {98, 98, 98, 98}}, 0,
     {{1, 100, 2}, {9, 99, 2}, {10, 99, 2}}},
    // The second lot opens at 98. The first one leaves at its stop, and with it goes the halt of
    // the start, which its trail has used at the call. The high rounds to 100 but is short of it.
    {"high short of the start", rich, 3, none,
     {{100, 100, 100, 100}, {98, 99.6, 97, 97}, {98, 98, 98, 98}}, 10,
     {{10, 97, 2}}},
    // The third lot opens at tick 100. The halt of its start shows that tick to the second lot too.
    {"open of a third lot at the start", rich, 3, none,
     {{100, 100, 100, 100}, {98, 99.6, 97, 97}, {99.6, 110, 97, 97}}, 0,
     {{10, 97, 2}, {10, 97, 3}, {10, 97, 3}}, true},
    // The second lot opens at the close of the call, 100.4, which is tick 100.
    {"margin call after the close", short_of_money, 1, none,
     {{100, 100.4, 100, 100.4}, {100, 110, 98, 98}, {98, 98, 98, 98}}, 0,
     {{1, 100, 1}, {9, 99, 2}, {10, 99, 2}}, false, true},
    // A print beyond a stop would sell at the print, so these prints meet the stops.
    {"live, margin call at the open", short_of_money, 1, none,
     {{100, 100, 100, 100}, {100.4, 110, 99, 110}, {110, 110, 110, 110}}, 0,
     {{1, 100, 2}, {9, 99, 2}, {10, 99, 2}}, false, false, true},
    {"live, high short of the start", rich, 3, none,
     {{100, 100, 100, 100}, {98, 99.6, 97, 97}, {97, 97, 97, 97}}, 10,
     {{10, 97, 2}}, false, false, true},
};

double at(int side, double price) { return side > 0 ? price : 200 - price; }

struct Book final : source::PineStrategyHost {
    Book(const Row& shape, int direction) : row(shape), side(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.margin_long = config.margin_short = 50;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 2.5;
        config.process_orders_on_close = row.on_close;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_order("first", side > 0, 10);
        if (bar == 1) {
            strategy_order("second", side > 0, 10);
            strategy_exit("exit", "", at(side, row.limit), none, none, row.offset, 100);
        }
        if (bar == 2 && row.third) strategy_order("third", side > 0, 10);
    }

    const Row& row;
    const int side;
};

bool run(Book& book) {
    const auto& row = book.row;
    Bar bars[bar_count];
    bars[0] = {100, 100, 100, 100, 1, first_bar};
    for (int i = 1; i < bar_count; ++i) {
        const auto& p = row.bars[i - 1];
        const double high = at(book.side, p.high), low = at(book.side, p.low);
        bars[i] = {at(book.side, p.open), std::fmax(high, low), std::fmin(high, low),
                   at(book.side, p.close), 1, first_bar + i * minute};
    }
    if (!row.live) {
        book.run(bars, bar_count, "1", "1");
        return !book.last_run_status() && book.script_bars_processed() == bar_count;
    }
    // The low is nearer to the open here than the high, so it comes first.
    const auto& p = row.bars[1];
    std::uint64_t print = 0;
    bool fed = book.stream_begin(bars, 2, "1", "1");
    for (double price : {p.open, p.low, p.high, p.close}) {
        ++print;
        fed = fed && book.stream_push_tick({bars[2].timestamp + static_cast<std::int64_t>(print),
                                            print, at(book.side, price), 1});
    }
    return fed && book.stream_end();
}

bool check(const Row& row, int side) {
    Book book(row, side);
    const char* direction = side > 0 ? " long" : " short";
    if (!run(book) || !book.last_error().empty()) {
        std::cerr << "NOT COMPARED " << row.name << direction << ": '" << book.last_error()
                  << "'\n";
        return false;
    }
    int sales = 0;
    bool same = book.live_position_size() == side * row.held;
    for (const auto& sale : row.sales) {
        if (!sale.units) break;
        if (sales < book.trade_count()) {
            const auto got = book.get_trade(sales);
            same = same && got.qty == sale.units && got.exit_price == at(side, sale.price)
                && got.exit_bar_index == sale.bar;
        }
        ++sales;
    }
    if (same && sales == book.trade_count()) return true;
    std::cerr << "FAIL " << row.name << direction << ": expected";
    for (const auto& sale : row.sales) {
        if (!sale.units) break;
        std::cerr << ' ' << sale.units << '@' << at(side, sale.price) << " on " << sale.bar;
    }
    std::cerr << " and " << side * row.held << " held, got";
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto got = book.get_trade(i);
        std::cerr << ' ' << got.qty << '@' << got.exit_price << " on " << got.exit_bar_index;
    }
    std::cerr << " and " << book.live_position_size() << " held\n";
    return false;
}

// A native host can walk by single calls. No other call shows the same price again, so one call
// has both passes. Nobody but the machine is asked here: the first best price is the one reported.
struct Reported final : order_machine::Money {
    double first = none;

    order_machine::Allowed asked(const order_machine::Asked& call) override { return {call.units}; }
    order_machine::Due booked(const order_machine::Booked&, order_machine::Steps waiting) override {
        return {waiting};
    }
    order_machine::Due look(double, order_machine::Steps waiting) override { return {waiting}; }
    void activated(const order_machine::Instruction&, order_machine::Ticket, order_machine::Trigger,
                   double best, order_machine::Side, order_machine::Steps,
                   order_machine::Ticket) override {
        first = best;
    }
};

bool single_call(bool jump, int side) {
    using namespace order_machine;
    Reported reported;
    Machine book({1, 1}, [](const auto&, auto, auto) { return 0u; }, &reported);
    book.jump(at(side, 90));
    book.start();
    book.place(book.quote({"open", "lot"}, side > 0 ? Side::Buy : Side::Sell, 1, {}));
    book.jump(at(side, 90));
    book.start();
    book.protect({{"trail", "lot"}, {"lot"}, QuantityIntent::all(),
                  {{Price::Trail, 100, false, 3}}}, {{book.lots().at(0).number, 0}});
    if (jump) book.jump(at(side, 100.4));
    else book.point(at(side, 100.4));
    const auto best = book.lots().at(0).exits.at(0).trail.best;
    if (reported.first == 100 && best == at(side, 100.4)) return true;
    std::cerr << "FAIL single call, " << (jump ? "jump" : "move") << (side > 0 ? " long" : " short")
              << ": expected 100 first and then " << at(side, 100.4) << ", got " << reported.first
              << " and " << best.value_or(none) << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (int side : {1, -1}) {
        try {
            for (const auto& row : rows)
                if (!check(row, side)) ok = false;
            for (bool jump : {true, false})
                if (!single_call(jump, side)) ok = false;
        } catch (const std::exception& error) {
            std::cerr << "NOT COMPARED: " << error.what() << '\n';
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
