// SPDX-License-Identifier: Apache-2.0
// The largest drawdown is counted only at fills that end units, each at its own
// price. No halt, no high or low of a bar and no entry's fill counts.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

// Prices are ticks in favour of the position, counted from 10,000. One tick
// and one unit are worth 1, so every sum below is whole. There are no fees.
struct Ticks {
    double open, best, worst, close;
};

constexpr Ticks flat(double price) {
    return {price, price, price, price};
}

struct Order {
    int bar;
    const char* id;
    bool opens;
    int units;
    double stop = none;
};

struct Expected {
    const char* exit;
    int units;
    int bar;
    double price;
};

struct Case {
    const char* name;
    double drawdown;
    std::initializer_list<Ticks> bars;
    std::initializer_list<Order> orders;
    std::initializer_list<Expected> trades;
    int held;
    double margin_percent = 0;
    int margin_calls = 0;
    int fills_per_day = 0;
    double loss_per_day = 0;
    int only = 0;  // 1 or -1 plays the case on that side alone
};

struct Book final : source::PineStrategyHost {
    Book(const Case& row, int side) : row_(row), side_(side) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'340;
        config.margin_long = config.margin_short = row.margin_percent;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("qty_step", 1);
        set_pine_risk_max_drawdown(row.drawdown, false);
        if (row.fills_per_day) set_pine_risk_max_intraday_filled_orders(row.fills_per_day);
        if (row.loss_per_day > 0) set_pine_risk_max_intraday_loss(row.loss_per_day, false);
    }

    double price(double ticks) const { return 10'000 + side_ * ticks; }
    std::uint64_t fills() const { return broker_fill_event_seq_; }

    void on_source_bar(const Bar&) override {
        for (const auto& order : row_.orders) {
            if (order.bar != pine_bar_index()) continue;
            const bool buy = order.opens == (side_ > 0);
            strategy_order(order.id, buy, order.units, none, price(order.stop));
            ++calls;
        }
    }

    void margin_call_issued(std::uint64_t) override { ++margin_calls; }

    std::size_t calls = 0;
    int margin_calls = 0;

private:
    const Case& row_;
    const int side_;
};

bool check(const Case& test, int side) {
    constexpr std::int64_t start = 20'000LL * 86'400'000;
    const char* direction = side > 0 ? "long " : "short ";
    Book book(test, side);
    std::vector<Bar> bars;
    for (const auto& t : test.bars) {
        const double best = book.price(t.best), worst = book.price(t.worst);
        const auto slot = static_cast<std::int64_t>(bars.size());
        bars.push_back({book.price(t.open), std::max(best, worst), std::min(best, worst),
                        book.price(t.close), 1, start + slot * 900'000});
    }
    const int count = static_cast<int>(bars.size());
    book.run(bars.data(), count, "15", "15");
    if (book.last_run_status() || !book.last_error().empty()
        || book.script_bars_processed() != count || book.calls != test.orders.size()) {
        std::cerr << "FAIL " << direction << test.name << ": status " << book.last_run_status()
                  << "/0, error '" << book.last_error() << "'/'', bars "
                  << book.script_bars_processed() << '/' << count << ", calls " << book.calls << '/'
                  << test.orders.size() << "; trades NOT COMPARED\n";
        return false;
    }
    // An order fills once, even if it ends units of several lots.
    std::uint64_t fills = 0;
    for (const auto& order : test.orders) fills += order.opens ? 1 : 0;
    const Expected* before = nullptr;
    for (const auto& want : test.trades) {
        if (!before || std::string(before->exit) != want.exit || before->bar != want.bar) ++fills;
        before = &want;
    }
    if (book.closed_trade_count() != test.trades.size() || book.fills() != fills
        || book.live_position_size() != side * test.held
        || book.margin_calls != test.margin_calls) {
        std::cerr << "FAIL " << direction << test.name << ": trades " << book.closed_trade_count()
                  << '/' << test.trades.size() << ", fills " << book.fills() << '/' << fills
                  << ", held " << book.live_position_size() << '/' << side * test.held
                  << ", margin calls " << book.margin_calls << '/' << test.margin_calls
                  << "; individual trades NOT COMPARED\n";
        return false;
    }
    int i = 0;
    for (const auto& want : test.trades) {
        const auto got = book.get_trade(i++);
        if (got.exit_id == want.exit && got.is_long == (side > 0) && got.qty == want.units
            && got.exit_bar_index == want.bar && got.exit_price == book.price(want.price)) continue;
        std::cerr << "FAIL " << direction << test.name << " trade " << i << ": expected "
                  << want.units << " by " << want.exit << " on " << want.bar << '@'
                  << book.price(want.price) << ", got " << (got.is_long ? "long " : "short ")
                  << got.qty << " by " << got.exit_id << " on " << got.exit_bar_index << '@'
                  << got.exit_price << '\n';
        return false;
    }
    return true;
}

constexpr auto drawdown = source::kMaxDrawdownComment;
constexpr auto loss = source::kIntradayLossComment;
constexpr auto fill_count = "Close Position (Max number of filled orders in one day)";
constexpr auto margin_call = "Close position order";

// Recorded on TradingView, there with 0.01 for a tick and a unit: 13 units are held from -5, a
// stop at -15 ends 5 and the bar goes on to -69. The equity is down 13 * 10 = 130 at the stop's
// fill. At the end of the way it would be 5 * 10 + 8 * 64 = 562, but no fill ends units there.
const std::initializer_list<Ticks> fall = {flat(-5), flat(-5), {-5, -5, -69, -40}, flat(-40)};
const std::initializer_list<Order> stopped = {{0, "held", true, 13}, {1, "cut", false, 5, -15}};

const Case cases[] = {
    {"limit 450", 450, fall, stopped, {{"cut", 5, 2, -15}}, 8},
    {"limit 200", 200, fall, stopped, {{"cut", 5, 2, -15}}, 8},
    {"limit 130", 130, fall, stopped, {{"cut", 5, 2, -15}, {drawdown, 8, 2, -69}}, 0},

    // At a margin of 1 percent the 778 left at -69 don't cover 8 units, so a call takes one there.
    // Its fill ends a unit, so 562 counts now. The limit's close comes at the next look, at -40.
    {"limit 450 with a margin call", 450, fall, stopped,
     {{"cut", 5, 2, -15}, {margin_call, 1, 2, -69}, {drawdown, 7, 2, -40}}, 0, 1, 1},
    {"limit 600 with a margin call", 600, fall, stopped,
     {{"cut", 5, 2, -15}, {margin_call, 1, 2, -69}}, 7, 1, 1},
    // The stop's fill has reached the limit. Its close comes in place of the call.
    {"limit 130 before a margin call", 130, fall, stopped,
     {{"cut", 5, 2, -15}, {drawdown, 8, 2, -69}}, 0, 1},

    // The 500 gained at the high are gone before the cut. From the capital it is down 10 * 5 = 50.
    {"a high is no peak", 100, {flat(0), flat(0), {0, 50, -1, 0}, flat(-5), flat(-5)},
     {{0, "held", true, 10}, {2, "cut", false, 2}}, {{"cut", 2, 3, -5}}, 8},

    // The cut at 30 makes a peak 300 above the capital. The stop's fill leaves
    // 2 * 30 + 2 * 15 + 6 * 15 = 180 of it, so it is down 120.
    {"a cut makes the peak", 120, {flat(0), flat(0), flat(30), {30, 30, -20, 0}},
     {{0, "held", true, 10}, {1, "gain", false, 2}, {2, "cut", false, 2, 15}},
     {{"gain", 2, 2, 30}, {"cut", 2, 3, 15}, {drawdown, 6, 3, -20}}, 0},

    // The 5 units added at 20 find the equity 5 * 20 = 100 above the capital. The cut at 5 finds it
    // 5 * 15 - 5 * 5 = 50 below: down 150 from there, but 50 from the peak that counts.
    {"an entry's fill makes no peak", 100,
     {flat(0), flat(0), flat(20), flat(5), flat(5), flat(5)},
     {{0, "held", true, 5}, {1, "more", true, 5}, {2, "cut", false, 1}, {3, "again", true, 1},
      {4, "less", false, 1}},
     {{"cut", 1, 3, 5}, {"less", 1, 5, 5}}, 9},

    // The cut is the day's second fill and is down 10 * 10 = 100. The count is noted last.
    {"filled orders and drawdown at one fill", 100, {flat(0), flat(0), flat(-10), flat(-10)},
     {{0, "held", true, 10}, {1, "cut", false, 2}},
     {{"cut", 2, 2, -10}, {fill_count, 8, 2, -10}}, 0, 0, 0, 2},

    // The daily loss sees 8 * 10 = 80 at the cut and nothing more at that price. The next price
    // brings 2 * 10 + 8 * 11 = 108. A drawdown limit that is not reached changes nothing.
    {"daily loss beside a drawdown limit", 1'000, {flat(0), flat(0), flat(-10), flat(-11)},
     {{0, "held", true, 10}, {1, "cut", false, 2}},
     {{"cut", 2, 2, -10}, {loss, 8, 3, -11}}, 0, 0, 0, 0, 100},

    // Two limits reached in one round share a close, and the one reached last signs it. Recorded
    // on TradingView. After a cut the daily loss sees what is still held and the cuts before it:
    // 8 * 11 = 88 at the first cut here, and the second is the day's third fill.
    {"the daily loss, then the count", 1'000, {flat(0), flat(0), flat(-11), flat(-11)},
     {{0, "held", true, 10}, {1, "cut", false, 2}, {1, "next", false, 2}},
     {{"cut", 2, 2, -11}, {"next", 2, 2, -11}, {fill_count, 6, 2, -11}}, 0, 0, 0, 3, 80},
    // The first cut leaves 2 * 11 = 22. The second finds 11 + 8 * 11 = 99.
    {"the count, then the daily loss", 1'000, {flat(0), flat(0), flat(-11), flat(-11)},
     {{0, "held", true, 10}, {1, "cut", false, 8}, {1, "next", false, 1}},
     {{"cut", 8, 2, -11}, {"next", 1, 2, -11}, {loss, 1, 2, -11}}, 0, 0, 0, 2, 80},
    // By one fill the daily loss is noted first, then the drawdown, then the count.
    {"the daily loss and the count at one fill", 1'000, {flat(0), flat(0), flat(-11), flat(-11)},
     {{0, "held", true, 10}, {1, "cut", false, 8}, {1, "next", false, 1}},
     {{"cut", 8, 2, -11}, {"next", 1, 2, -11}, {fill_count, 1, 2, -11}}, 0, 0, 0, 3, 80},
    // The daily loss sees 8 * 11 = 88 at the cut, and the drawdown is 10 * 11 = 110 there.
    {"the daily loss and the drawdown at one fill", 100, {flat(0), flat(0), flat(-11), flat(-11)},
     {{0, "held", true, 10}, {1, "cut", false, 2}},
     {{"cut", 2, 2, -11}, {drawdown, 8, 2, -11}}, 0, 0, 0, 0, 80},
    // The first cut is down 10 * 11 = 110, and the second is the day's third fill.
    {"the drawdown, then the count", 100, {flat(0), flat(0), flat(-11), flat(-11)},
     {{0, "held", true, 10}, {1, "cut", false, 2}, {1, "next", false, 2}},
     {{"cut", 2, 2, -11}, {"next", 2, 2, -11}, {fill_count, 6, 2, -11}}, 0, 0, 0, 3},
    // The added unit is the day's second fill. The cut after it is down 10 * 11 = 110.
    {"the count, then the drawdown", 100, {flat(0), flat(0), flat(-11), flat(-11)},
     {{0, "held", true, 10}, {1, "added", true, 1}, {1, "cut", false, 2}},
     {{"cut", 2, 2, -11}, {drawdown, 8, 2, -11}, {drawdown, 1, 2, -11}}, 0, 0, 0, 2, 0, 1},
    // The same calls for a short. Buys fill first, so the cut is the day's second fill and
    // reaches both limits.
    {"the count and the drawdown, then a sale", 100, {flat(0), flat(0), flat(-11), flat(-11)},
     {{0, "held", true, 10}, {1, "added", true, 1}, {1, "cut", false, 2}},
     {{"cut", 2, 2, -11}, {fill_count, 8, 2, -11}, {fill_count, 1, 2, -11}}, 0, 0, 0, 2, 0, -1},
};
} // namespace

int main() {
    bool ok = true;
    for (const auto& test : cases) {
        for (int side : {1, -1}) {
            if (test.only == -side) continue;
            try {
                if (!check(test, side)) ok = false;
            } catch (const std::exception& error) {
                std::cerr << "FAIL " << (side > 0 ? "long " : "short ") << test.name << ": "
                          << error.what() << "; trades NOT COMPARED\n";
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
}
