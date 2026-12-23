#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <iterator>
#include <limits>

using namespace pineforge;

namespace {

constexpr double kAbsent = std::numeric_limits<double>::quiet_NaN();
constexpr double kUnits = 3;
constexpr int kChangeBar = 3;
int failures = 0;

struct TrailCall {
    double points;
    int offset;
    double price = kAbsent;
};

struct TrailHost final : source::PineStrategyHost {
    const bool is_long;
    const TrailCall before;
    const TrailCall after;
    const bool cancel_first;
    const bool close_part;

    TrailHost(bool long_side, TrailCall first, TrailCall next, bool cancel, bool part)
        : is_long(long_side), before(first), after(next), cancel_first(cancel), close_part(part) {
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(0.01);
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0)
            strategy_entry("entry", is_long, kAbsent, kAbsent, kUnits);
        if (bar_index_ == kChangeBar && cancel_first)
            strategy_cancel("trail");
        if (bar_index_ == kChangeBar && close_part)
            strategy_close("entry", "", 1);
        const auto& call = bar_index_ < kChangeBar ? before : after;
        strategy_exit("trail", "entry", kAbsent, kAbsent, call.points, call.offset, call.price);
    }
};

struct RecallBars {
    Bar call;
    Bar next;
    Bar later;
    Bar last{80.50, 80.75, 80.00, 80.25, 1000, 420000};
};

// From the peak at 86, the two stops are 82 and 81. Reach one per bar.
constexpr RecallBars kInsideBand{
    {84.50, 84.75, 83.50, 84.00, 1000, 240000},
    {84.00, 84.25, 81.50, 81.75, 1000, 300000},
    {81.75, 81.75, 80.50, 80.75, 1000, 360000},
};

// The first open is through 82 but not 81. The following open clears 81.
constexpr RecallBars kOpenThrough{
    kInsideBand.call,
    {81.50, 81.75, 81.25, 81.50, 1000, 300000},
    {80.75, 80.75, 80.25, 80.50, 1000, 360000},
};

// Only 81 is live on the way to the calling close. Bar 4 stays above 82.
constexpr RecallBars kOpenBackInside{
    {84.50, 84.75, 81.25, 81.50, 1000, 240000},
    {83.00, 84.25, 82.50, 83.50, 1000, 300000},
    {83.50, 83.75, 82.00, 82.50, 1000, 360000},
};

// The close and next open agree. Bar 5 reaches 81, bar 6 reaches 80.50.
constexpr RecallBars kCancelAndRecall{
    {84.50, 85.75, 84.25, 85.50, 1000, 240000},
    {85.50, 85.50, 83.00, 83.50, 1000, 300000},
    {83.50, 83.75, 80.75, 81.25, 1000, 360000},
    {81.25, 81.50, 80.25, 80.25, 1000, 420000},
};

// The close reaches the new activation only. Bar 5 misses 80, bar 6 reaches it.
constexpr RecallBars kChangedActivation{
    {84.50, 85.75, 84.25, 85.00, 1000, 240000},
    {85.00, 85.00, 82.50, 83.00, 1000, 300000},
    {83.00, 83.25, 80.50, 81.50, 1000, 360000},
    {81.50, 81.75, 79.75, 79.75, 1000, 420000},
};

void expect_exit(const char* name, bool is_long, TrailCall first, TrailCall next,
                 const RecallBars& recall, int exit_bar, double exit_price,
                 bool cancel_first = false, bool close_part = false) {
    Bar bars[] = {
        {80.00, 80.50, 79.75, 80.00, 1000,  60000},
        {80.00, 83.00, 79.75, 82.50, 1000, 120000},
        {82.50, 86.00, 82.25, 84.50, 1000, 180000},
        recall.call,
        recall.next,
        recall.later,
        recall.last,
    };
    // Reflect the entire walk about the entry at 80, swapping high and low.
    if (!is_long) {
        for (Bar& bar : bars) {
            bar = {160 - bar.open, 160 - bar.low, 160 - bar.high, 160 - bar.close,
                   bar.volume, bar.timestamp};
        }
    }

    TrailHost host(is_long, first, next, cancel_first, close_part);
    host.run(bars, static_cast<int>(std::size(bars)));
    const int part = close_part ? 1 : 0;  // the trade ahead of the trail's
    if (!host.last_error().empty() || host.trade_count() != 1 + part) {
        std::cerr << name << ": FAIL, exit NOT COMPARED: expected " << 1 + part
                  << " closed trades and no error, got " << host.trade_count()
                  << " trades, error: " << host.last_error() << '\n';
        ++failures;
        return;
    }
    const Trade trade = host.get_trade(part);
    const auto check = [name](const char* field, const auto& actual, const auto& expected) {
        if (actual != expected) {
            std::cerr << name << ": FAIL " << field << ": expected " << expected
                      << ", got " << actual << '\n';
            ++failures;
        }
    };
    check("side", trade.is_long, is_long);
    check("entry bar", trade.entry_bar_index, 1);
    check("entry price", trade.entry_price, 80.00);
    check("exit id", trade.exit_id, "trail");
    check("exit bar", trade.exit_bar_index, exit_bar);
    check("exit price", trade.exit_price, exit_price);
    check("exit quantity", trade.qty, kUnits - part);
    check("remaining position", host.live_position_size(), 0.0);
    if (!close_part) return;
    const Trade closed = host.get_trade(0);
    check("part's exit bar", closed.exit_bar_index, kChangeBar + 1);
    check("part's exit price", closed.exit_price, bars[kChangeBar + 1].open);
    check("part's quantity", closed.qty, 1.0);
}

void expect_exit(const char* name, bool is_long, int first, int next,
                 const RecallBars& recall, int exit_bar, double exit_price) {
    expect_exit(name, is_long, {525, first}, {525, next}, recall, exit_bar, exit_price);
}

// The prices here are our own.
void test_larger_offset_long() {
    expect_exit(__func__, true, 400, 500, kInsideBand, 5, 81.00);
}

// The prices here are our own.
void test_larger_offset_short() {
    expect_exit(__func__, false, 400, 500, kInsideBand, 5, 79.00);
}

// The prices here are our own. A close of a part in the same calculation
// keeps the best price too.
void test_larger_offset_after_part_close_long() {
    expect_exit(__func__, true, {525, 400}, {525, 500}, kInsideBand, 5, 81.00,
                /*cancel_first=*/false, /*close_part=*/true);
}

// The prices here are our own.
void test_larger_offset_after_part_close_short() {
    expect_exit(__func__, false, {525, 400}, {525, 500}, kInsideBand, 5, 79.00,
                /*cancel_first=*/false, /*close_part=*/true);
}

// The prices here are our own.
void test_smaller_offset_long() {
    expect_exit(__func__, true, 500, 400, kInsideBand, 4, 82.00);
}

// The prices here are our own.
void test_smaller_offset_short() {
    expect_exit(__func__, false, 500, 400, kInsideBand, 4, 78.00);
}

// The prices here are our own.
void test_smaller_offset_open_through_long() {
    expect_exit(__func__, true, 500, 400, kOpenThrough, 4, 81.50);
}

// The prices here are our own.
void test_smaller_offset_open_through_short() {
    expect_exit(__func__, false, 500, 400, kOpenThrough, 4, 78.50);
}

// The prices here are our own.
void test_smaller_offset_open_back_inside_long() {
    expect_exit(__func__, true, 500, 400, kOpenBackInside, 5, 82.00);
}

// The prices here are our own.
void test_smaller_offset_open_back_inside_short() {
    expect_exit(__func__, false, 500, 400, kOpenBackInside, 5, 78.00);
}

// The prices here are our own.
void test_smaller_offset_price_activation_long() {
    expect_exit(__func__, true, {kAbsent, 500, 85.25}, {kAbsent, 400, 85.25},
                kInsideBand, 4, 82.00);
}

// The prices here are our own.
void test_smaller_offset_price_activation_short() {
    expect_exit(__func__, false, {kAbsent, 500, 74.75}, {kAbsent, 400, 74.75},
                kInsideBand, 4, 78.00);
}

// The prices here are our own.
void test_cancel_and_recall_long() {
    expect_exit(__func__, true, {525, 500}, {525, 500}, kCancelAndRecall,
                6, 80.50, /*cancel_first=*/true);
}

// The prices here are our own.
void test_cancel_and_recall_short() {
    expect_exit(__func__, false, {525, 500}, {525, 500}, kCancelAndRecall,
                6, 79.50, /*cancel_first=*/true);
}

// The prices here are our own.
void test_changed_activation_long() {
    expect_exit(__func__, true, {525, 500}, {500, 500}, kChangedActivation, 6, 80.00);
}

// The prices here are our own.
void test_changed_activation_short() {
    expect_exit(__func__, false, {525, 500}, {500, 500}, kChangedActivation, 6, 80.00);
}

}  // namespace

int main() {
    test_larger_offset_long();
    test_larger_offset_short();
    test_larger_offset_after_part_close_long();
    test_larger_offset_after_part_close_short();
    test_smaller_offset_long();
    test_smaller_offset_short();
    test_smaller_offset_open_through_long();
    test_smaller_offset_open_through_short();
    test_smaller_offset_open_back_inside_long();
    test_smaller_offset_open_back_inside_short();
    test_smaller_offset_price_activation_long();
    test_smaller_offset_price_activation_short();
    test_cancel_and_recall_long();
    test_cancel_and_recall_short();
    test_changed_activation_long();
    test_changed_activation_short();
    return failures ? 1 : 0;
}
