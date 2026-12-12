#include "entry_amount_fixture.hpp"

#include <cmath>
#include <cstddef>
#include <cstdio>

namespace {
using namespace entry_amount;

// Derived, not measured: 20 ticks of 0.25 move a market fill by 5.
// 5000 / 100 buys 50 units. At 105, 47.5 costs 4987.50 and the next
// quarter unit would cost 5013.75 in total.
constexpr double kCapital = 5'000;
constexpr double kClose = 100;
constexpr double kBuy = 105;
constexpr double kSell = 95;
constexpr double kCloseUnits = 50;
constexpr double kBuyUnits = 47.5;

struct Row {
    const char* name;
    void (*submit)(Host&);
    double before, after;
    double fill_price = missing;
};

class Book final : public Host {
public:
    explicit Book(const Row& r) : Host(Amount::Fixed, true, 1, 100), row(r) {
        auto config = fixture_configuration();
        config.initial_capital = kCapital;
        config.commission_value = 0;
        config.slippage = 20;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.25);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 && row.before < 0)
            strategy_entry("seed", false, missing, missing, -row.before);
        if (last_bar != 1) return;
        held = live_position_size();
        equity = native_marked_equity(kClose);
        row.submit(*this);
    }

    const Row& row;
    double held = missing, equity = missing;
};

bool check(const Row& row) {
    Book book(row);
    // The seed sells at 100, so the turn has the same equity as a flat buy.
    // A refused buy must not wait for the cheaper open on the last bar.
    const bool done = book.completed({flat(0, kBuy), flat(1, kClose), flat(2, 90)});
    if (!done || book.held != row.before || book.equity != kCapital) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' held %g/%g "
                     "equity %g/%g\n", row.name, int(done), book.last_error().c_str(),
                     book.held, row.before, book.equity, kCapital);
        return false;
    }

    // Each run has at most one fill, including the seed on the refused turn.
    const std::size_t count = std::isfinite(row.fill_price);
    if (book.fills.size() != count || book.live_position_size() != row.after
        || book.pending_order_count() != 0) {
        std::fprintf(stderr, "%s FAIL: fills %zu/%zu position %g/%g pending %d/0; "
                     "fill details NOT COMPARED\n", row.name, book.fills.size(), count,
                     book.live_position_size(), row.after, book.pending_order_count());
        return false;
    }
    if (!count) return true;
    const auto& fill = book.fills.front();
    const char* id = row.before == 0 ? "test" : "seed";
    const int bar_index = row.before == 0 ? 1 : 0;
    const bool at_close = fill.at_close(ClosePoint::AfterCalculation);
    if (fill.id == id && fill.bar == bar_index && at_close && fill.price == row.fill_price
        && fill.opened == row.after && fill.closed == 0) return true;
    std::fprintf(stderr, "%s FAIL: id %s/%s bar %d/%d at close %d/1 price %.17g/%g "
                 "opened %g/%g closed %g/0\n", row.name, fill.id.c_str(), id, fill.bar,
                 bar_index, int(at_close), fill.price, row.fill_price, fill.opened,
                 row.after, fill.closed);
    return false;
}

void market_buy(Host& book) {
    book.strategy_entry("test", true, missing, missing, kCloseUnits);
}
} // namespace

int main() {
    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    bool ok = check({"market entry sized at close", market_buy, 0, 0});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"market order sized at close", [](Host& b) {
        b.strategy_order("test", true, kCloseUnits);
    }, 0, 0});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"market entry sized at buy price", [](Host& b) {
        b.strategy_entry("test", true, missing, missing, kBuyUnits);
    }, 0, kBuyUnits, kBuy});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"turn from short", market_buy, -1, -1, kClose});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"stop at close", [](Host& b) {
        b.strategy_entry("test", true, missing, kClose, kCloseUnits);
    }, 0, 0});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"limit at close", [](Host& b) {
        b.strategy_entry("test", true, kClose, missing, kCloseUnits);
    }, 0, kCloseUnits, kClose});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"market short sized at close", [](Host& b) {
        b.strategy_entry("test", false, missing, missing, kCloseUnits);
    }, 0, -kCloseUnits, kSell});
    return ok ? 0 : 1;
}
