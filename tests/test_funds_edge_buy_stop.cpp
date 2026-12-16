#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

constexpr double tick = 0.00025;
constexpr double mark = 38.123;
constexpr double stop = 38.125;
constexpr double gap = 152501 * tick; // one tick above the stop
constexpr double units = 12.5;

struct Order {
    bool buy;
    double limit, stop, qty;
};

constexpr Order buy_stop{true, missing, stop, units};
constexpr double earlier = 152496 * tick;
constexpr Order older_stop{true, missing, earlier, 2.5};
constexpr Order older_limit{false, earlier, missing, 2.5};
constexpr Order sell_limit{false, stop, missing, units};

struct Row {
    const char* name;
    double capital, short_entry, open;
    int pending;
    double fill_price, opened;
    const Order* prior = nullptr;
    Order order = buy_stop;
};

class Book final : public Host {
public:
    explicit Book(const Row& row) : Host(Amount::Fixed, false, 1, 100), row_(row) {
        auto config = fixture_configuration();
        config.initial_capital = row.capital;
        config.slippage = 0;
        config.commission_value = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 0.25);
        set_margin_call_enabled(true);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 && row_.short_entry != 0)
            strategy_entry("held", false, missing, missing, 1);
        if (last_bar == 1 && row_.prior) send(*row_.prior);
        if (last_bar != 2) return;
        held = live_position_size();
        before = pending_order_count();
        send(row_.order);
        after = pending_order_count();
    }

    double held = missing;
    int before = -1, after = -1;

private:
    void send(const Order& order) {
        strategy_entry("next", order.buy, order.limit, order.stop, order.qty);
    }
    const Row& row_;
};

bool check(const Row& row) {
    const bool turn = row.short_entry != 0;
    const double start = turn ? row.short_entry : mark;
    Book book(row);
    const bool done = book.completed({flat(0, start), flat(1, start), flat(2, mark),
                                      bar(3, row.open, 38.126, mark, stop)});
    const auto* seed = book.only_fill("held");
    const bool seeded = turn ? seed && seed->bar == 1 && seed->price == start
        && seed->opened == -1 && seed->closed == 0 : !seed;
    const int prior = row.prior != nullptr;
    const int held = turn ? -1 : 0;
    if (!done || !seeded || book.held != held || book.before != prior || book.after < 0) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' bar %d/3 "
                     "seed bar %d/%d price %.17g/%.17g opened %g/%d closed %g/0 "
                     "held %g/%d prior %d/%d after %d/observed\n", row.name, int(done),
                     book.last_error().c_str(), book.last_bar, seed ? seed->bar : -1,
                     turn ? 1 : -1, seed ? seed->price : 0, row.short_entry,
                     seed ? seed->opened : 0, held, seed ? seed->closed : 0,
                     book.held, held, book.before, prior, book.after);
        return false;
    }
    const bool fills = std::isfinite(row.fill_price);
    const std::size_t count = int(turn) + int(fills);
    const double position = fills ? row.opened : held;
    if (book.after != row.pending || book.fills.size() != count
        || book.live_position_size() != position || book.pending_order_count() != 0) {
        std::fprintf(stderr, "%s FAIL: waiting at call %d/%d fills %zu/%zu position %g/%g "
                     "still waiting %d/0; fill details NOT COMPARED\n", row.name, book.after,
                     row.pending, book.fills.size(), count, book.live_position_size(),
                     position, book.pending_order_count());
        return false;
    }
    if (!fills) return true;
    const auto& fill = book.fills.back();
    const auto phase = row.open == gap ? NativePathPhase::Open : NativePathPhase::High;
    if (fill.id == "next" && fill.bar == 3 && fill.phase == phase
        && fill.price == row.fill_price && fill.closed == -held && fill.opened == row.opened)
        return true;
    std::fprintf(stderr, "%s FAIL: id %s/next bar %d/3 phase %d/%d price %.17g/%.17g "
                 "closed %g/%d opened %g/%g\n", row.name, fill.id.c_str(), fill.bar,
                 int(fill.phase), int(phase), fill.price, row.fill_price,
                 fill.closed, -held, fill.opened, row.opened);
    return false;
}
} // namespace

int main() {
    // Derived from the rule: K6 sections 1 and 2. Round half up to ten
    // significant digits. The rate is 1 and the buy opens 12.5 units,
    // even when its first unit closes a short. The cost at the calling
    // close is r(12.5 * 38.123) = 476.5375, below either equity.
    // At the stop the opening costs 476.5625. Either side is 0.008 away:
    // r(r(476.5705) / 12.5) = 38.12564 covers both 38.125 and 38.12525.
    // r(r(476.5545) / 12.5) = 38.12436 fails at the call, so nothing
    // waits and even the closing unit of a turn cannot trade.
    // The nearest price comparison is 0.00039 away, or 39000 last digits.
    const Row rows[] = {
        // Derived from the rule: K6 sections 1 and 2. From flat, equity
        // is capital. A touch pays the stop; a gap pays the higher open.
        {"flat inside funded", 476.5705, 0, mark, 1, stop, units},
        {"flat inside underfunded", 476.5545, 0, mark, 0, missing, 0},
        {"flat gap funded", 476.5705, 0, gap, 1, gap, units},
        {"flat gap underfunded", 476.5545, 0, gap, 0, missing, 0},

        // Derived from the rule: K6 sections 1 and 2. One short marked
        // at the call gives 476.4435 + (38.25 - 38.123) = 476.5705 or
        // 476.6775 + (38 - 38.123) = 476.5545. Capital alone gives the
        // opposite answers. At the gap the long still has room:
        // 0.008 - 13.5 * 0.00025 - 0.002 = 0.002625.
        {"turn inside funded", 476.4435, 38.25, mark, 1, stop, units},
        {"turn inside underfunded", 476.6775, 38, mark, 0, missing, 0},
        {"turn gap funded", 476.4435, 38.25, gap, 1, gap, units},
        {"turn gap underfunded", 476.6775, 38, gap, 0, missing, 0},

        // Derived from the rule: K6 sections 1 and 2, same-id rule.
        // Derived, not measured. The old 2.5 at 38.124 costs 95.31.
        // The new close cost 476.5375 exceeds 476.5295 (on the turn,
        // 476.6525 - 0.123). The old stop is gone in both cases. Only
        // the short's closing unit can wait and trade at the new stop.
        {"replace from flat", 476.5295, 0, mark, 0, missing, 0, &older_stop},
        {"replace to close", 476.6525, 38, mark, 1, stop, 0, &older_stop},

        // Derived from the rule: K6 sections 1 and 2, same-id rule.
        // Derived, not measured. The new sale fits at the close but
        // 38.12436 is below its limit. The earlier limit still sells
        // 2.5 at 38.124, below its budget of r(476.5545/2.5) = 190.6218.
        {"keep limit", 476.5545, 0, mark, 1, earlier, -2.5, &older_limit, sell_limit},
    };
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
