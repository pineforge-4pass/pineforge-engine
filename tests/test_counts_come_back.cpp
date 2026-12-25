// SPDX-License-Identifier: Apache-2.0
// What an order has left and what a lot keeps are counts of 64 bits. Behind a lot far below zero an order
// has more left than they can hold, and the count comes back at the other end, below zero. That is less than
// the next lot has, so the next lot takes it whole, and what it keeps comes back as well. Made up after
// lists of trades of TradingView, where an exit ends the oldest lots first. That a plain order and an order
// of a host do the same is derived, and so are the counts at the very ends.
#include <pineforge/order_money.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
using order_machine::Side;
using order_machine::Steps;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

void expect(const std::string& where, const std::string& expected, const std::string& got) {
    if (got == expected) return;
    ++failures;
    std::cerr << "FAIL " << where << "\n  expected: " << expected << "\n  got:      " << got << '\n';
}

// The machine and its account alone, in whole steps. All units count on the side of the lots.

constexpr Steps lowest = std::numeric_limits<Steps>::min();       // -2^63
constexpr Steps deep = std::numeric_limits<Steps>::max() - 999;   // 2^63 - 1000

struct Turn {
    std::vector<Steps> closed; // by the order, one behind the other
    std::vector<Steps> left;   // every lot behind it
};

// The first lot has -deep units, and the others bring the position back to zero. Then a lot of `units` opens,
// and an order of the other side has as many. That lot and that order come twice.
struct Row {
    Steps units;
    std::vector<Steps> others;
    Turn turns[2];
};

const Row rows[] = {
    // What the order has left behind the first lot is just the highest count, and it ends every lot.
    {999, {deep}, {{{-deep, deep, 999}, {}}, {{999}, {}}}},
    // One more is the lowest count.
    {1000, {deep}, {{{-deep, lowest}, {-1000, 1000}}, {{-1000, 1000, 1000}, {}}}},
    {5000, {deep}, {{{-deep, lowest + 4000}, {-5000, 5000}}, {{-5000, 5000, 5000}, {}}}},
    // The second lot keeps the lowest count. So the next order comes to the other end once more.
    {5000, {4000, deep - 4000},
     {{{-deep, lowest + 4000}, {lowest, deep - 4000, 5000}},
      {{lowest, lowest + 5000}, {-10'000, 5000, 5000}}}},
};

std::string text(const std::vector<Steps>& counts) {
    std::string all;
    for (const Steps count : counts) all += ' ' + std::to_string(count);
    return all.empty() ? " none" : all;
}

template<class Lots>
std::string units_of(const Lots& lots) {
    std::vector<Steps> units;
    for (const auto& lot : lots) units.push_back(lot.units());
    return text(units);
}

// A close of the newest lot leaves the others alone in the machine, while its account ends the oldest first.
// Behind a plain order both have the same lots.
void counts(const Row& row, bool buy, bool plain) {
    const Side side = buy ? Side::Buy : Side::Sell;
    const order_machine::Market market{1, 1};
    order_machine::Account account(market, {1, 1, 0, 0});
    order_machine::Machine book(market, &account);
    book.jump(1);
    const auto open = [&](const char* name, Steps units) {
        book.start();
        auto order = book.quote({name, name}, side, 1, {});
        order.order.steps = units; // quote() itself takes no units below zero
        book.place(std::move(order));
        book.jump(1);
    };
    open("first", -deep);
    for (const Steps units : row.others) open("other", units);
    const char* const names[] = {"new", "newer"};
    for (int i = 0; i < 2; ++i) {
        const Turn& turn = row.turns[i];
        open(names[i], row.units);
        book.start();
        if (plain) book.place(book.quote({"out", "out"}, order_machine::other_side(side), row.units, {}));
        else book.place(book.closing({"out", "out"}, {names[i]}, QuantityIntent::all()));
        book.jump(1);
        const std::string where = std::to_string(row.units) + " units behind " + std::to_string(row.others.size())
            + (row.others.size() > 1 ? " lots, " : " lot, ") + (buy ? "long, " : "short, ")
            + (plain ? "a plain order" : "a close") + ", turn " + std::to_string(i + 1);
        expect(where + ": closed", text(turn.closed), units_of(account.closed()));
        expect(where + ": lots", text(turn.left), units_of(account.state().lots));
        if (plain) expect(where + ": lots of the machine", text(turn.left), units_of(book.lots()));
        expect(where + ": both positions", "0 and 0",
               std::to_string(account.held()) + " and " + std::to_string(book.held()));
    }
}

// The same behind a script. In steps of 0.000001 its limit on the position is 2^63 + 124,192 of them, which
// come back as -(2^63 - 124,192). So its first entry opens a lot of -9,223,372,036,854.651616 units. Plain
// orders bring the position back to zero, and then two lots of 5 units come and go.
enum class Way { exit, plain, by_name };

struct Script final : source::PineStrategyHost {
    const bool buy;
    const Way way;
    std::vector<no::RequestHandle> openings; // of the lots
    std::string seen;

    Script(bool any, bool buy, Way way) : buy(buy), way(way) {
        source::PineStrategyConfig config;
        config.close_entries_rule_any = any;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_position_size(9'223'372'036'854.9);
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("A", buy, none, none, 5);
        if (bar == 1) {
            for (int i = 0; i < 10; ++i) strategy_order("B" + std::to_string(i), buy, 900'000'000'000.0);
            strategy_order("C", buy, 223'000'000'000.0);
            strategy_order("D", buy, 372'036'854.651616);
        }
        if (bar == 2) strategy_order("E", buy, 5);
        if (bar == 3) out("E");
        if (bar == 4) {
            read();
            strategy_order("F", buy, 5);
        }
        if (bar == 5) out("F");
        if (bar == 6) read();
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        if (fill.opened_units != 0) openings.push_back(fill.handle());
    }

    // An order of the other side for 5 units: an exit of the new lot, a plain order, or one that the host
    // sends beside the script for all the lots, each by its name.
    void out(const std::string& lot) {
        if (way == Way::exit) return strategy_exit("X" + lot, lot, buy ? 90 : 110, none);
        if (way == Way::plain) return strategy_order("X", !buy, 5);
        no::Request request;
        request.label = "own";
        request.intent = no::Reduce{no::ExplicitUnits{5}};
        request.owner = no::BindOpenings{openings, position_cycle_seq_};
        if (!submit(request).handle) seen += "refused; ";
        openings.erase(openings.begin()); // it ends the oldest lot
    }

    void read() {
        const double sign = buy ? 1 : -1;
        std::ostringstream reading;
        reading << std::fixed << std::setprecision(2) << "holds " << sign * signed_position_size() + 0.0 << ", open";
        for (int i = 0; i < position_entry_count_; ++i) reading << ' ' << sign * open_trade_size(i);
        reading << ", closed";
        for (int i = 0; i < trade_count(); ++i) reading << ' ' << sign * closed_trade_size(i);
        seen += reading.str() + "; ";
    }
};

void script(bool any, bool buy, Way way) {
    std::vector<Bar> bars;
    for (int i = 1; i <= 7; ++i) bars.push_back({100, 100, 100, 100, 1, i * 60'000LL});
    SymInfo symbol;
    symbol.qty_step = 0.000001;
    Script host(any, buy, way);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", InputsMap{}, symbol);
    // The oldest lot goes whole, and the second one stands below zero behind that. The next order meets counts
    // that all have their room. It ends every lot.
    std::string nine;
    for (int i = 0; i < 9; ++i) nine += " 900000000000.00";
    const std::string first = " -9223372036854.65 -9223372036849.90";
    const std::string others = " -8323372036859.65" + nine + " 223000000000.00 372036854.65 5.00";
    const char* const ways[] = {"an exit of the new lot", "a plain order", "a host's order for all lots by name"};
    expect(std::string(any ? "ANY" : "FIFO") + (buy ? ", long, " : ", short, ") + ways[static_cast<int>(way)],
           "holds 0.00, open" + others + ", closed" + first + "; holds 0.00, open, closed" + first + others + " 5.00; ",
           host.seen + host.last_error());
}

// A script reads the size of an open trade from the lot's own count, like the position. The list of lots has a double,
// and beyond 2^50 steps a division doesn't always give the count back. A closed trade has nothing but such a double.
// Where a close takes a whole lot, its decimal is that of the order and gives the count again. Each lot is alone.
struct Size {
    double limit;           // on the position
    double units;           // of the entry
    double position, trade; // as the script reads them, open and closed
};

const Size sizes[] = {
    // The limit is 2^63 + 1192 steps, which come back as -(2^63 - 1192). The entry opens that many (made up after
    // TradingView's readings).
    {9'223'372'036'854.777, 5, -9'223'372'036'854.7734375, -9'223'372'036'854.7734375},
    // Two lots that TradingView has shown (recorded), below 2^53 steps and beyond. The list has 38196812772.283714.
    {1'000'000'000'000.0, 7'319'839'352.564811, 7'319'839'352.5648108, 7'319'839'352.5648108},
    {1'000'000'000'000.0, 38'196'812'772.283712, 38'196'812'772.283707, 38'196'812'772.283707},
    // expectation corrected: trade 432'109'876'543.21 -> 432'109'876'543.20996, because TradingView works out the size
    // of a trade above zero from its count, too (recorded).
    {1'000'000'000'000.0, 432'109'876'543.21, 432'109'876'543.20996, 432'109'876'543.20996},
};

std::string size_text(const char* name, double units) {
    std::ostringstream all;
    all << std::setprecision(17) << name << ' ' << units;
    return all.str();
}

struct Reader final : source::PineStrategyHost {
    const Size& row;
    const bool buy;
    std::string seen;

    Reader(const Size& row, bool buy) : row(row), buy(buy) {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_position_size(row.limit);
        if (pine_bar_index() == 0) strategy_entry("A", buy, none, none, row.units);
        if (pine_bar_index() == 1) {
            seen = size_text("position", signed_position_size()) + size_text(", open", open_trade_size(0));
            if (row.trade > 0) strategy_close_all();
        }
        if (pine_bar_index() == 2 && row.trade > 0) seen += size_text(", closed", closed_trade_size(0));
    }
};

void reads(const Size& row, bool buy) {
    std::vector<Bar> bars;
    for (int i = 1; i <= 3; ++i) bars.push_back({100, 100, 100, 100, 1, i * 60'000LL});
    SymInfo symbol;
    symbol.qty_step = 0.000001;
    Reader host(row, buy);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", InputsMap{}, symbol);
    const double sign = buy ? 1 : -1;
    auto expected = size_text("position", sign * row.position) + size_text(", open", sign * row.trade);
    if (row.trade > 0) expected += size_text(", closed", sign * row.trade);
    expect(size_text("the size of a trade for", row.units) + (buy ? ", long" : ", short"), expected,
           host.seen + host.last_error());
}
} // namespace

int main() {
    for (const bool buy : {true, false}) {
        for (const Row& row : rows)
            for (const bool plain : {false, true}) counts(row, buy, plain);
        // Under ANY an exit ends its own lot, and nothing is left behind that.
        script(false, buy, Way::exit);
        for (const bool any : {false, true})
            for (const Way way : {Way::plain, Way::by_name}) script(any, buy, way);
        for (const Size& row : sizes) reads(row, buy);
    }
    if (!failures) std::cout << "PASS\n";
    return failures ? 1 : 0;
}
