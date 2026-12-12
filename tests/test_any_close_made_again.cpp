// Under close_entries_rule "ANY" a close stands on the lots of its id. When a
// later order of the same calculation takes units out of such a lot, the close
// is made again behind it, for what is left. A later close of the same lot
// takes the earlier one's place, unless nothing is left for it.

#include "entry_amount_fixture.hpp"

#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace entry_amount;

enum class Call { Close, Order, Entry, Cancel, CloseAll };

struct Made {
    Call call;
    const char* id;    // the lot a close names, or the order to cancel
    double units = missing;
    const char* name = "";  // each close has its own line and its own comment
};

struct Want {
    const char* name;
    double closed, opened;
};

struct Row {
    const char* name;
    double second;  // held: 2 units of A (not in the last table), then these units of B
    std::vector<Made> calls;
    std::vector<Want> fills;  // in order
    double left;              // positive on the side held before
    bool alone = false;       // only B is held, with an exit X far away and a cap of one

    double held() const { return (alone ? 0 : 2) + second; }
};

class Book final : public Host {
public:
    Book(const Row& row, double side)
        : Host(Amount::Fixed, false, row.alone ? 1 : 3, 100), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = config.slippage = 0;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.5);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 && !row_.alone) strategy_entry("A", side_ > 0, missing, missing, 2);
        if (last_bar == 1) strategy_entry("B", side_ > 0, missing, missing, row_.second);
        if (last_bar == 3 && row_.alone) strategy_exit("X", "B", missing, side_ > 0 ? 50 : 150);
        if (last_bar == 5) after = live_position_size();
        if (last_bar != 4) return;
        before = live_position_size();
        std::uint64_t site = 11;
        for (const auto& call : row_.calls) {
            if (call.call == Call::Close)
                strategy_close(call.id, call.name, call.units, missing, false, site++);
            if (call.call == Call::Order) strategy_order(call.name, side_ < 0, call.units);
            if (call.call == Call::Entry)
                strategy_entry(call.name, side_ < 0, missing, missing, call.units);
            if (call.call == Call::Cancel) strategy_cancel(call.id);
            if (call.call == Call::CloseAll) strategy_close_all();
        }
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (e.interval_index() != 5) return;
        const auto& request = e.request();
        got += line(request.comment.empty() ? request.label : request.comment, e.closed_units,
                    -side_ * e.opened_units);
    }

    static std::string line(const std::string& name, double closed, double opened) {
        return name + " closed " + std::to_string(closed) + " opened "
            + std::to_string(opened + 0.0) + "; ";
    }

    std::string got;
    double before = 0, after = 0;

private:
    const Row& row_;
    const double side_;
};

constexpr auto C = Call::Close;
constexpr auto O = Call::Order;
constexpr auto E = Call::Entry;
constexpr auto X = Call::Cancel;
constexpr auto All = Call::CloseAll;

// TradingView, recorded 2026-12-13 with a script that makes the same calls
// with the same sizes, on both sides, over a whole chart.
const Row rows[] = {
    {"a close alone", 3, {{C, "B", 1.5, "close"}}, {{"close", 1.5, 0}}, 3.5},
    {"the order stays in the older lot", 3, {{C, "B", 1.5, "close"}, {O, "", 2, "order"}},
     {{"close", 1.5, 0}, {"order", 2, 0}}, 1.5},
    {"less is left than the close asked for", 3, {{C, "B", 1.5, "close"}, {O, "", 3, "order"}},
     {{"order", 3, 0}, {"close", 0.5, 0}}, 1.5},
    {"nothing is left", 3, {{C, "B", 1.5, "close"}, {O, "", 4, "order"}}, {{"order", 4, 0}}, 1},
    {"an entry takes all that is shown", 3, {{C, "B", 1.5, "close"}, {E, "", 1, "entry"}},
     {{"entry", 4.5, 0}}, 0.5},
    {"a second close finds nothing", 3,
     {{C, "B", 1.5, "close"}, {O, "", 3, "order"}, {C, "B", 1, "second"}},
     {{"order", 3, 0}, {"close", 0.5, 0}}, 1.5},
    {"the order first", 3, {{O, "", 3, "order"}, {C, "B", 1.5, "close"}},
     {{"order", 3, 0}, {"close", 1.5, 0}}, 0.5},
    {"the entry first", 3, {{E, "", 1, "entry"}, {C, "B", 1.5, "close"}}, {{"entry", 5, 1}}, -1},

    {"all of the close fits", 10, {{C, "B", 2, "close"}, {O, "", 5, "order"}},
     {{"order", 5, 0}, {"close", 2, 0}}, 5},
    {"a part of it fits", 10, {{C, "B", 6, "close"}, {O, "", 5, "order"}},
     {{"order", 5, 0}, {"close", 1, 0}}, 6},
    {"none of it fits", 10, {{C, "B", 8, "close"}, {O, "", 5, "order"}}, {{"order", 5, 0}}, 7},
    {"behind two orders", 10, {{C, "B", 2, "close"}, {O, "", 5, "order"}, {O, "", 3, "more"}},
     {{"order", 5, 0}, {"more", 3, 0}, {"close", 2, 0}}, 2},
    {"closes of two lots", 10, {{C, "B", 4, "close"}, {C, "A", 1, "other"}, {O, "", 5, "order"}},
     {{"order", 5, 0}, {"close", 2, 0}}, 5},
    {"the order takes the whole lot", 10, {{C, "A", 1, "close"}, {O, "", 5, "order"}},
     {{"order", 5, 0}}, 7},
    {"an entry beside a small close", 10, {{C, "B", 2, "close"}, {E, "", 1, "entry"}},
     {{"entry", 11, 0}}, 1},
    {"a second close of the lot", 10, {{C, "B", 2, "close"}, {C, "B", 4, "second"}},
     {{"second", 4, 0}}, 8},
    {"an order between two closes", 10,
     {{C, "B", 2, "close"}, {O, "", 5, "order"}, {C, "B", 4, "second"}},
     {{"order", 5, 0}, {"second", 3, 0}}, 4},
    {"an order, then two closes", 10,
     {{O, "", 5, "order"}, {C, "B", 2, "close"}, {C, "B", 4, "second"}},
     {{"order", 5, 0}, {"second", 3, 0}}, 4},

    // One lot of 8 units, with its exit X working and an entry cap of one. A
    // cancel puts the closed units back into the projected position.
    // TradingView, recorded 2026-12-13, on both sides, over a whole chart.
    {"two closes of everything", 8, {{C, "B", missing, "close"}, {C, "B", missing, "second"}}, {}, 8, true},
    {"a cancel between two closes", 8,
     {{C, "B", missing, "close"}, {X, "X"}, {C, "B", missing, "second"}}, {{"close", 8, 0}}, 0, true},
    {"a cancel of nothing between two closes", 8,
     {{C, "B", missing, "close"}, {X, "none"}, {C, "B", missing, "second"}}, {}, 8, true},
    {"a close and an order", 8, {{C, "B", missing, "close"}, {O, "", 8, "order"}},
     {{"close", 8, 0}, {"order", 0, 8}}, -8, true},
    {"a cancel before the order", 8, {{C, "B", missing, "close"}, {X, "X"}, {O, "", 8, "order"}},
     {{"order", 8, 0}}, 0, true},
    {"a close and an entry", 8, {{C, "B", missing, "close"}, {E, "", 3, "entry"}},
     {{"close", 8, 0}, {"entry", 0, 3}}, -3, true},
    {"a cancel before the entry", 8, {{C, "B", missing, "close"}, {X, "X"}, {E, "", 3, "entry"}},
     {{"entry", 8, 3}}, -3, true},
    {"a cancel, a second close and an entry", 8,
     {{C, "B", missing, "close"}, {X, "X"}, {C, "B", missing, "second"}, {E, "", 3, "entry"}},
     {{"close", 8, 0}, {"entry", 0, 3}}, -3, true},
    {"two closes of a part", 8, {{C, "B", 3, "close"}, {C, "B", 4, "second"}}, {{"second", 2, 0}}, 6, true},
    {"a cancel between two closes of a part", 8,
     {{C, "B", 3, "close"}, {X, "X"}, {C, "B", 4, "second"}}, {{"second", 4, 0}}, 4, true},
    {"a cancel between a close of all and a close", 8,
     {{All, ""}, {X, "X"}, {C, "B", missing, "second"}}, {{"__close__", 8, 0}}, 0, true},

    // Derived, not measured: the order leaves the lot less than the close
    // asked for, while other lots still show enough.
    {"more than the lot has left", 10, {{C, "A", 1.5, "close"}, {O, "", 1, "order"}},
     {{"order", 1, 0}, {"close", 1, 0}}, 10},
};

bool check(const Row& row, double side) {
    Book book(row, side);
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100),
                                      flat(4, 100), flat(5, 100)});
    std::string want;
    for (const auto& fill : row.fills) want += Book::line(fill.name, fill.closed, fill.opened);
    const bool compared = done && book.before == side * row.held();
    if (compared && book.got == want && book.after == side * row.left) return true;
    std::cerr << (compared ? "FAIL " : "NOT COMPARED ") << row.name
              << (side > 0 ? ", long" : ", short") << ": held " << book.before << ", left "
              << book.after << '/' << side * row.left << ", fills " << book.got << "expected "
              << want << "error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (double side : {1.0, -1.0}) ok &= check(row, side);
    return ok ? 0 : 1;
}
