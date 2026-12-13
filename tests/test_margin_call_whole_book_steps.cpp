#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr double step = .1;
constexpr double tick = .01;
constexpr int lots = 100;

class Book final : public source::PineStrategyHost {
public:
    using Script = std::function<void(Book&, int)>;

    Book(Script script, double capital, int slip = 0, double fee = 0, double grid = step)
        : script_(script) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        config.pyramiding = lots;
        config.slippage = slip;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", grid);
    }

    void on_source_bar(const Bar&) override {
        positions.push_back({signed_position_size(), open_count()});
        script_(*this, pine_bar_index());
    }

    bool play(const char* name, int count, double price = 100) {
        std::vector<Bar> bars(count, Bar{price, price, price, price, 1, 0});
        for (int i = 0; i < count; ++i) bars[i].timestamp = (i + 1) * 60'000;
        run(bars.data(), count, "1", "1");
        if (last_run_status() || !last_error().empty() || int(positions.size()) != count) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %zu/%d\n",
                         name, last_run_status(), last_error().c_str(), positions.size(), count);
            return false;
        }
        return true;
    }

    bool result(const char* name, int trades, double held = 0) const {
        const int count = open_count();
        const int expected = held == 0 ? 0 : 1;
        if (trade_count() != trades || count != expected) {
            std::fprintf(stderr, "%s NOT COMPARED: trades %d/%d, open lots %d/%d\n",
                         name, trade_count(), trades, count, expected);
            return false;
        }
        if (live_position_size() == held && (!count || open_trade_size(0) == held)) return true;
        std::fprintf(stderr, "%s FAIL: held %.17g/%.17g, open units %.17g/%.17g\n",
                     name, live_position_size(), held, count ? open_trade_size(0) : 0, held);
        return false;
    }

    bool trade(const char* name, int i, const std::string& entry, int from, const char* exit,
               int to, double units, double entry_price = 100, double exit_price = 100) const {
        const auto t = get_trade(i);
        const double size = t.is_long ? t.qty : -t.qty;
        if (t.entry_id == entry && t.entry_bar_index == from && t.exit_id == exit
            && t.exit_bar_index == to && size == units
            && t.entry_price == entry_price && t.exit_price == exit_price) return true;
        std::fprintf(stderr, "%s FAIL: trade %d entry %s/%s bar %d/%d exit %s/%s bar %d/%d "
                     "units %.17g/%.17g prices %.17g/%.17g %.17g/%.17g\n",
                     name, i, t.entry_id.c_str(), entry.c_str(), t.entry_bar_index, from,
                     t.exit_id.c_str(), exit, t.exit_bar_index, to, size, units,
                     t.entry_price, entry_price, t.exit_price, exit_price);
        return false;
    }

    using PineStrategyHost::open_trade_entry_bar_index;
    using PineStrategyHost::open_trade_entry_id;
    struct Position {
        double units;
        int count;
    };
    std::vector<Position> positions;

private:
    int open_count() const {
        int count = 0;
        while (count <= lots && !std::isnan(open_trade_size(count))) ++count;
        return count;
    }

    Script script_;
};

// Derived from the rule, not measured: the open needs 380 steps.
// The call takes one step from each of the 100 lots held.
bool whole_book() {
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("seed", true, market, market, step);
        if (bar == 1)
            for (int i = 1; i < lots; ++i)
                b.strategy_entry(std::to_string(i), true, market, market, step);
    }, 50, 2);
    if (!book.play("whole book", 3) || !book.result("whole book", lots)) return false;
    for (int i = 0; i < lots; ++i) {
        const auto id = i == 0 ? "seed" : std::to_string(i);
        if (!book.trade("whole book", i, id, i == 0 ? 1 : 2, "__margin_call__", 2,
                        step, 10002 * tick, 9998 * tick)) return false;
    }
    return true;
}

// Derived from the rule, not measured: buying four steps against three
// short opens one. One more makes two, and a sale of two closes both lots.
// expectation corrected: .3 -> 3 * step, because both trades and positions
// show the units of a whole number of steps, even for a decimal request.
bool turn_and_add() {
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_order("short", false, .3);
        if (bar == 1) b.strategy_order("turn", true, .4);
        if (bar == 2) b.strategy_order("add", true, step);
        if (bar == 3) b.strategy_order("sale", false, 2 * step);
    }, 1000);
    if (!book.play("turn", 5) || !book.result("turn", 3)) return false;
    if (book.positions[1].units != -3 * step || book.positions[2].units != step
        || book.positions[3].units != 2 * step || book.positions[3].count != 2) {
        std::fprintf(stderr, "turn FAIL: before %.17g/%.17g after %.17g/%.17g "
                     "after add %.17g/%.17g lots %d/2\n", book.positions[1].units, -3 * step,
                     book.positions[2].units, step, book.positions[3].units, 2 * step,
                     book.positions[3].count);
        return false;
    }
    return book.trade("turn", 0, "short", 1, "turn", 2, -3 * step)
        && book.trade("turn", 1, "turn", 2, "sale", 4, step)
        && book.trade("turn", 2, "add", 3, "sale", 4, step);
}

// Derived from the rule, not measured: .3 and 3 * step both ask for
// three steps. The sale takes the whole lot without opening a short.
bool one_lot() {
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("long", true, market, market, .3);
        if (bar == 1) b.strategy_order("sale", false, 3 * step);
    }, 1000);
    return book.play("one lot", 3) && book.result("one lot", 1)
        && book.trade("one lot", 0, "long", 1, "sale", 2, 3 * step);
}

// Derived from the rule, not measured: the fee leaves 169 against 180.
// expectation corrected: 1.4 -> 14 * step, because the call takes four
// of eighteen steps. Closing the rest must let the script enter again.
bool enter_again() {
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("first", true, market, market, 1.8);
        if (bar == 2) b.strategy_close("first", "", market, market, true);
        if (bar == 3 && b.live_position_size() == 0)
            b.strategy_entry("next", true, market, market, .5);
    }, 181, 0, 12);
    if (!book.play("re-entry", 5) || !book.result("re-entry", 2, .5)
        || !book.trade("re-entry", 0, "first", 1, "__margin_call__", 1, 4 * step)
        || !book.trade("re-entry", 1, "first", 1, "__close__first", 2, 14 * step)) return false;
    const auto flat = book.positions[3];
    if (book.positions[2].units == 14 * step && flat.units == 0 && flat.count == 0
        && book.open_trade_entry_id(0) == "next" && book.open_trade_entry_bar_index(0) == 4)
        return true;
    std::fprintf(stderr, "re-entry FAIL: rest %.17g/%.17g held %.17g/0 lots %d/0 "
                 "last entry %s/next bar %d/4\n", book.positions[2].units, 14 * step,
                 flat.units, flat.count, book.open_trade_entry_id(0).c_str(),
                 book.open_trade_entry_bar_index(0));
    return false;
}

// Recorded on TradingView, 2026-12-13: a quantity cut to zero steps counts
// as not given. A percentage on the same call then sizes it; with none, the
// call takes the whole lot. A quantity of at least one step takes precedence
// over the percentage.
template<class Place>
bool reduce_held(const char* name, double held, Place place, double closed,
                 const char* exit = "__close__held") {
    Book book([&](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", true, market, market, held);
        if (bar == 1) place(b);
    }, 1000 * held, 0, 0, 1);
    if (!book.play(name, 3)) return false;
    if (book.positions[1].units != held || book.positions[1].count != 1) {
        std::fprintf(stderr, "%s NOT COMPARED: held %.17g/%.17g, lots %d/1\n",
                     name, book.positions[1].units, held, book.positions[1].count);
        return false;
    }
    return book.result(name, 1, held - closed)
        && book.trade(name, 0, "held", 1, exit, 2, closed);
}

template<class Place>
bool reduce_three(const char* name, Place place, double closed) {
    return reduce_held(name, 3, place, closed);
}

bool unit_exit(const char* name, double qty, double limit, double stop, double closed,
               double percent = 50, double held = 3) {
    return reduce_held(name, held, [=](Book& b) {
        b.strategy_exit("exit", "held", limit, stop, market, market, market, percent, "", qty);
    }, closed, "exit");
}

// Recorded on TradingView: a margin call cuts the shortage over the step
// down to whole steps, with no allowance for the last bit.
// Derived from the rule, not measured: the fee leaves 11592.9 against
// 11710. In binary 117.1 / 11.71 is just below ten, so four nines trade.
bool shortage_below_whole_step() {
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", true, market, market, 1000);
    }, 11710, 0, 117.1, 1);
    const char* name = "shortage below a whole step";
    return book.play(name, 2, 11.71) && book.result(name, 1, 964)
        && book.trade(name, 0, "held", 1, "__margin_call__", 1, 36, 11.71, 11.71);
}

// Derived from the rule, not measured.
// expectation corrected: 2.5 -> 2, because asking for 2.5 opens two steps.
// The fee leaves 100 against 200. The call wants four but can take only two.
bool cap_at_whole_lot() {
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", true, market, market, 2.5);
    }, 200, 0, 100, 1);
    const char* name = "call capped at the whole lot";
    return book.play(name, 2) && book.result(name, 1)
        && book.trade(name, 0, "held", 1, "__margin_call__", 1, 2);
}
} // namespace

int main() {
    bool ok = whole_book();
    ok &= turn_and_add();
    ok &= one_lot();
    ok &= enter_again();
    ok &= unit_exit("half unit, half percent", .5, 100, market, 1);
    ok &= unit_exit("half unit, whole percent", .5, 100, market, 3, 100);
    ok &= unit_exit("one and a half", 1.5, 100, market, 1);
    ok &= unit_exit("two and a half", 2.5, market, 100, 2);
    ok &= unit_exit("half unit of ten, half percent", .5, 100, market, 5, 50, 10);
    ok &= unit_exit("half unit of ten, four percent", .5, 100, market, 1, 4, 10);
    ok &= unit_exit("two of ten, half percent", 2, 100, market, 2, 50, 10);
    ok &= unit_exit("seven of ten, half percent", 7, 100, market, 7, 50, 10);
    ok &= reduce_three("zero close", [](Book& b) { b.strategy_close("held", "", 0); }, 3);
    ok &= reduce_three("half close, half percent",
                       [](Book& b) { b.strategy_close("held", "", .5, 50); }, 1);
    ok &= reduce_held("zero close of ten, half percent", 10,
                      [](Book& b) { b.strategy_close("held", "", 0, 50); }, 5);
    // The half close above also checks the 50% share of three.
    ok &= reduce_three("ten percent", [](Book& b) { b.strategy_close("held", "", market, 10); }, 1);
    ok &= reduce_three("67 percent", [](Book& b) { b.strategy_close("held", "", market, 67); }, 2);
    ok &= shortage_below_whole_step();
    ok &= cap_at_whole_lot();
    return ok ? 0 : 1;
}
