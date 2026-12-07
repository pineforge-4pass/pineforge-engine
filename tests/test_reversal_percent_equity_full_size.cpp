#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>

namespace {
using namespace pineforge;

enum class Shape { Distinct, Reissue, Flat, DistinctBuys, LargerShort };

class Book final : public source::PineStrategyHost {
public:
    explicit Book(Shape shape) : shape_(shape) {
        source::PineStrategyConfig config;
        config.initial_capital = 12'000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 2;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.00001);
    }

    void on_source_bar(const Bar&) override {
        if (shape_ == Shape::LargerShort) {
            if (pine_bar_index() == 0) {
                strategy_entry("Aster", false);
                strategy_exit("Aster bracket", "Aster", 150, 500);
            }
            if (pine_bar_index() == 2) {
                for (int i = 0; i < 3; ++i) {
                    strategy_entry("Birch", true);
                    strategy_exit("Birch bracket", "Birch", 405, 150);
                }
                strategy_entry("Cedar", true);
                strategy_exit("Cedar bracket", "Cedar", 415, 150);
            }
            return;
        }
        const bool buy = shape_ == Shape::DistinctBuys;
        if (pine_bar_index() == 0 && shape_ != Shape::Flat) {
            enter("Aster", "Aster bracket", !buy);
        }
        if (pine_bar_index() == 2) {
            enter("Birch", "Birch bracket", buy);
            if (shape_ != Shape::Flat) {
                const bool reissue = shape_ == Shape::Reissue;
                enter(reissue ? "Birch" : "Cedar", reissue ? "Birch bracket" : "Cedar bracket", buy);
            }
        }
    }

    int entry_fills = 0;
    int turns = 0;
    double closed = 0;
    double opened = 0;

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        const bool buy = shape_ == Shape::DistinctBuys || shape_ == Shape::LargerShort;
        if (buy ? event.opened_units <= 0 : event.opened_units >= 0) return;
        ++entry_fills;
        if (event.request().label == "Birch" && event.interval_index() == 3) {
            ++turns;
            closed = event.closed_units;
            opened = event.opened_units;
        }
    }

private:
    void enter(const char* id, const char* bracket, bool is_long) {
        strategy_entry(id, is_long);
        strategy_exit(bracket, id, is_long ? 400.0 : 150.0, is_long ? 150.0 : 400.0);
    }

    Shape shape_;
};

bool check(Shape shape, const char* name, double closed, double opened) {
    constexpr auto quarter = 900'000LL;
    const Bar bars[] = {
        {320, 321, 319, 320, 10, 1 * quarter},
        {320, 321, 319, 320, 10, 2 * quarter},
        {320, 321, 199, 201, 10, 3 * quarter},
        {201, 202, 199, 201, 10, 4 * quarter},
        {201, 202, 199, 201, 10, 5 * quarter},
    };
    Book book(shape);
    book.run(bars, 5, "15", "15", false);
    if (!book.last_error().empty() || book.entry_fills != 1 || book.turns != 1) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 1 opening on the entry side, 1 Birch fill on bar 3; "
                     "got %d, %d; run error '%s'\n",
                     name, book.entry_fills, book.turns, book.last_error().c_str());
        return false;
    }
    if (std::abs(book.closed - closed) < 1e-10 && std::abs(book.opened - opened) < 1e-10)
        return true;
    std::fprintf(stderr, "FAIL %s: expected closed %.5f opened %.5f; got %.5f %.5f\n",
                 name, closed, opened, book.closed, book.opened);
    return false;
}

bool check_larger_short() {
    constexpr auto quarter = 900'000LL;
    const Bar bars[] = {
        {320, 321, 319, 320, 10, 1 * quarter},
        {320, 321, 319, 320, 10, 2 * quarter},
        {320, 401, 319, 400, 10, 3 * quarter},
        {400, 401, 399, 400, 10, 4 * quarter},
        {400, 420, 399, 418, 10, 5 * quarter},
    };
    Book book(Shape::LargerShort);
    book.run(bars, 5, "15", "15", false);
    if (!book.last_error().empty() || book.closed_trade_count() != 2 || book.entry_fills != 1) {
        std::fprintf(stderr, "NOT COMPARED larger short: expected 2 closed trades and 1 long opening; "
                     "got %zu and %d; run error '%s'\n",
                     book.closed_trade_count(), book.entry_fills, book.last_error().c_str());
        return false;
    }
    const auto seed = book.get_trade(0);
    const auto turn = book.get_trade(1);
    if (!seed.is_long && seed.entry_id == "Aster" && seed.exit_id == "Birch"
        && std::abs(seed.qty - 0.75) < 1e-10 && seed.exit_price == 400
        && turn.is_long && turn.entry_id == "Cedar" && turn.exit_id == "Cedar bracket"
        && std::abs(turn.qty - 0.597) < 1e-10 && turn.exit_price == 415)
        return true;
    std::fprintf(stderr, "FAIL larger short: expected Aster/Birch 0.75000 at 400, "
                 "Cedar/Cedar bracket 0.59700 at 415; got %s/%s %.5f at %.2f, %s/%s %.5f at %.2f\n",
                 seed.entry_id.c_str(), seed.exit_id.c_str(), seed.qty, seed.exit_price,
                 turn.entry_id.c_str(), turn.exit_id.c_str(), turn.qty, turn.exit_price);
    return false;
}
} // namespace

int main() {
    // (a) 2% of 12000 at 320 buys 0.75. At 201 equity is 12000 - 0.75 * 119 = 11910.75.
    // The first sell closes 0.75 and opens 11910.75 * 0.02 / 201 = 1.185149...,
    // floored to 1.18514. The second ID has no slot.
    bool ok = check(Shape::Distinct, "distinct sells", 0.75, -1.18514);
    // (b) Same equity and prices. Reissuing the same ID sells 1.18514 units in total:
    // 0.75 closes the long and 1.18514 - 0.75 = 0.43514 opens short.
    ok &= check(Shape::Reissue, "reissued sell", 0.75, -0.43514);
    // (c) From flat there is no closing leg: 12000 * 0.02 / 201 = 1.194029...,
    // floored to 1.19402 short.
    ok &= check(Shape::Flat, "sell from flat", 0.0, -1.19402);
    // (d) 2% of 12000 at 320 sells 0.75. At 201 equity is 12000 + 0.75 * 119 = 12089.25.
    // The first buy closes 0.75 and opens 12089.25 * 0.02 / 201 = 1.202910...,
    // floored to 1.20291. The second ID has no slot.
    ok &= check(Shape::DistinctBuys, "distinct buys", 0.75, 1.20291);
    // (e) Sell 12000 * 0.02 / 320 = 0.75. At 400 equity is 12000 - 0.75 * 80 = 11940.
    // Each buy sizes to 11940 * 0.02 / 400 = 0.597, less than the short. The reissued
    // first buy closes 0.75; the other buy opens 0.597 and owns the exit at 415.
    ok &= check_larger_short();
    return ok ? 0 : 1;
}
