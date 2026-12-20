#include "entry_amount_fixture.hpp"

#include <cmath>
#include <cstdio>

namespace {
using namespace entry_amount;

constexpr double capital = 10'050;

struct Row {
    const char* name;
    double held;
    void (*send)(Host&);
    double open, final_position;
    double margin = 100;
    double liquidated = 0;
};

class Book final : public Host {
public:
    explicit Book(const Row& row) : Host(Amount::Fixed, false, 1, row.margin), row_(row) {
        auto config = fixture_configuration();
        config.initial_capital = capital;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        last_bar = pine_bar_index();
        if (last_bar == 0)
            strategy_entry("held", row_.held > 0, missing, missing, std::abs(row_.held));
        if (last_bar != 2) return;
        before = live_position_size();
        equity = native_marked_equity(bar.close);
        row_.send(*this);
        placed = pending_order_count();
    }

    double before = missing, equity = missing;
    int placed = -1;

private:
    const Row& row_;
};

bool check(const Row& row) {
    Book book(row);
    // Return to an affordable price so a deferred fill cannot pass as a refusal.
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100),
                                      flat(3, row.open), flat(4, 100)});
    const auto* seed = book.only_fill("held");
    if (!done || !seed || seed->bar != 1 || seed->price != 100 || seed->opened != row.held
        || book.before != row.held || book.equity != capital) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' seed bar %d/1 "
                     "price %g/100 opened %g/%g held %g/%g equity %g/%g\n", row.name,
                     int(done), book.last_error().c_str(), seed ? seed->bar : -1,
                     seed ? seed->price : missing, seed ? seed->opened : missing, row.held,
                     book.before, row.held, book.equity, capital);
        return false;
    }
    const double closed = std::abs(row.held - row.final_position);
    const std::size_t trades = (closed != 0) + (row.liquidated != 0);
    const double remaining = row.final_position + row.liquidated;
    if (book.placed != 1 || book.fills.size() != 1 + trades || book.closed_trade_count() != trades
        || book.live_position_size() != remaining || book.pending_order_count() != 0) {
        std::fprintf(stderr, "%s FAIL: placed %d/1 fills %zu/%zu trades %zu/%zu position %g/%g "
                     "pending %d/0; fill details NOT COMPARED\n", row.name, book.placed,
                     book.fills.size(), 1 + trades, book.closed_trade_count(), trades,
                     book.live_position_size(), remaining, book.pending_order_count());
        return false;
    }
    if (row.liquidated) {
        const auto& cut = book.fills.back();
        if (cut.id != "Margin call 0" || cut.bar != 3 || cut.phase != NativePathPhase::Open
            || cut.price != row.open || cut.closed != row.liquidated || cut.opened != 0) {
            std::fprintf(stderr, "%s FAIL: expected margin close of %g at %g, got %s %g at %g\n",
                         row.name, row.liquidated, row.open, cut.id.c_str(), cut.closed, cut.price);
            return false;
        }
    }
    if (!closed) return true;
    const auto& fill = book.fills[1];
    if (fill.bar == 3 && fill.phase == NativePathPhase::Open && fill.price == row.open
        && fill.closed == closed && fill.opened == 0) return true;
    std::fprintf(stderr, "%s FAIL: bar %d/3 phase %d/%d price %g/%g closed %g/%g opened %g/0\n",
                 row.name, fill.bar, int(fill.phase), int(NativePathPhase::Open),
                 fill.price, row.open, fill.closed, closed, fill.opened);
    return false;
}
} // namespace

int main() {
    using namespace entry_amount;
    const auto sell = [](Host& b) { b.strategy_order("sell", false, 1); };
    const auto buy = [](Host& b) { b.strategy_order("buy", true, 1); };
    // Derived, not measured: 99 * 101 = 9999, 99 * 103 = 10197, 95 * 103 = 9785.
    const Row rows[] = {
        // Derived from a recorded rule: a plain order that only makes the position smaller
        // fills only when the units it leaves fit the open at the equity of the calling close;
        // a close or an exit takes no test.
        {"long fits", 100, sell, 101, 99},
        // Derived from a recorded rule: a plain order that only makes the position smaller
        // fills only when the units it leaves fit the open at the equity of the calling close;
        // a close or an exit takes no test.
        {"long refused", 100, sell, 103, 100},
        // Derived from a recorded rule: a plain order that only makes the position smaller
        // fills only when the units it leaves fit the open at the equity of the calling close;
        // a close or an exit takes no test.
        {"close", 100, [](Host& b) { b.strategy_close("held", "", 1); }, 103, 99},
        // Derived from a recorded rule: a plain order that only makes the position smaller
        // fills only when the units it leaves fit the open at the equity of the calling close;
        // a close or an exit takes no test.
        {"passed exit limit", 100, [](Host& b) {
            b.strategy_exit("exit", "held", 99, missing, missing, missing, missing, 100, "", 1);
        }, 103, 99},
        // Derived from a recorded rule: a plain order that only makes the position smaller
        // fills only when the units it leaves fit the open at the equity of the calling close;
        // a close or an exit takes no test.
        {"sell five", 100, [](Host& b) { b.strategy_order("sell", false, 5); }, 103, 95},
        {"short fits", -100, buy, 101, -99, 0},
        // The buy fits the calling equity: 99 * 101 = 9999 <= 10050.
        // expectation corrected: 0 -> 1, because the 49 shortfall against
        // equity of 9950 is smaller than one unit at 101.
        {"short fits with margin", -100, buy, 101, -99, 100, 1},
        // The buy fails at 103. The whole short still needs 10300.
        // expectation corrected: 0 -> 20, because 4 * floor((10300 - 9750) / 103) = 20.
        {"short refused", -100, buy, 103, -100, 100, 20},
    };
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
