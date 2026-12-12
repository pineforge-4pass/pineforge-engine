// The entry cap counts the lots of the book at the call. Every market order
// sent before in the same calculation has been played into that book, the
// plain orders too: one that opens takes a slot, one that closes frees the
// slots of the lots it closes. An entry that only corrects its own order is
// not asked again. What an order has played stays in the book when a later
// call replaces it or is refused under its name; a cancel takes it out.

#include "entry_amount_fixture.hpp"

#include <cstddef>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace entry_amount;

enum class Kind { Entry, FarStopEntry, Order, CloseHalf, Cancel, FarExit };

struct Call {
    Kind kind;
    const char* id;
    double units = 0;  // positive on the first side
};

struct Row {
    const char* name;
    int cap;
    std::vector<std::pair<const char*, double>> lots;  // held on the first side
    std::vector<Call> calls;
    std::map<std::string, std::pair<double, double>> fills;  // closed, opened
    // A correction plays the change of the order's size, a smaller order as
    // a sell on either side. So the mirrored calls can fill differently.
    std::map<std::string, std::pair<double, double>> mirrored{};
};

class Book final : public Host {
public:
    Book(const Row& row, double side)
        : Host(Amount::Fixed, false, row.cap, 100), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        const auto next = static_cast<std::size_t>(last_bar);
        if (next < row_.lots.size())
            send({Kind::Entry, row_.lots[next].first, row_.lots[next].second});
        if (last_bar != 4) return;
        position = live_position_size();
        for (const auto& call : row_.calls) send(call);
    }

    double position = 0;

private:
    void send(const Call& call) {
        const bool buy = side_ * call.units > 0;
        const double units = std::abs(call.units);
        switch (call.kind) {
        case Kind::Entry: return strategy_entry(call.id, buy, missing, missing, units);
        case Kind::FarStopEntry: return strategy_entry(call.id, buy, missing, buy ? 150 : 50, units);
        case Kind::Order: return strategy_order(call.id, buy, units);
        case Kind::CloseHalf: return strategy_close(call.id, "", missing, 50);
        case Kind::Cancel: return strategy_cancel(call.id);
        // The exit of the named entry, at a stop the test never reaches.
        case Kind::FarExit:
            return strategy_exit(std::string(call.id) + " exit", call.id, missing, buy ? 50 : 150);
        }
    }
    const Row& row_;
    const double side_;
};

constexpr auto entry = Kind::Entry, far_stop = Kind::FarStopEntry, order = Kind::Order,
               close_half = Kind::CloseHalf, cancel = Kind::Cancel, far_exit = Kind::FarExit;

const Row rows[] = {
    // Recorded on TradingView with scripts that make exactly these calls, on
    // the side named here. The other side is the mirror image, derived.
    // Short.
    {"an order takes the only slot", 1, {}, {{order, "P", 1}, {entry, "C", 1}, {entry, "B", 1}},
     {{"P", {0, 1}}}},
    {"an order takes the last slot", 2, {{"B", 3}},
     {{order, "P", 3}, {entry, "C", 2}, {entry, "B", 2}}, {{"P", {0, 3}}}},
    {"an order frees the slot of the lot it closes", 2, {{"C", 1}, {"C", 3}},
     {{order, "Q", -1}, {entry, "B", 2}, {order, "Q", -1}}, {{"Q", {1, 0}}, {"B", {0, 2}}}},
    // Long.
    {"an order and an entry fill the cap", 2, {},
     {{order, "Q", 2}, {entry, "A", 1}, {entry, "D", 1}, {entry, "D", 1}, {entry, "D", 2}},
     {{"Q", {0, 2}}, {"A", {0, 1}}}},
    {"an order closes the only lot", 1, {{"B", 1}}, {{order, "Q", -1}, {entry, "B", 3}},
     {{"Q", {1, 0}}, {"B", {0, 3}}}},
    {"a corrected turn leaves two lots in the book", 1, {{"S", 3}},
     {{entry, "L", -2}, {entry, "L", -3}, {entry, "F", -3}}, {{"L", {3, 0}}},
     {{"L", {3, 0}}, {"F", {0, -3}}}},
    {"a turn called twice at the held size", 1, {{"S", 3}},
     {{entry, "F", -3}, {entry, "F", -3}, {entry, "L", -1}, {entry, "L", -2}}, {{"F", {3, 0}}},
     {{"F", {3, 0}}, {"L", {0, -2}}}},
    {"a refused call leaves its older order's lot in the book", 1, {{"B", 1}},
     {{entry, "A", -1}, {entry, "B", 1}, {far_stop, "B", 2}, {entry, "B", 3}}, {{"A", {1, -1}}}},
    {"a cancel takes the lots out of the book", 2, {{"B", 2}},
     {{entry, "A", -1}, {entry, "A", -1}, {order, "B", 2}, {cancel, "A"}, {entry, "B", 1}},
     {{"B", {0, 1}}}},
    // Short again.
    {"a waiting entry leaves its older order's lots in the book", 2, {{"B", 2}, {"C", 2}},
     {{entry, "A", -2}, {far_stop, "A", -1}, {entry, "C", 2}}, {{"C", {0, 4}}}},
    {"a close takes its own lots in the book", 2, {{"C", 2}, {"B", 4}},
     {{close_half, "B"}, {entry, "B", 3}}, {{"__close__B", {2, 0}}}},
    // Both sides.
    {"an entry corrects its turn", 1, {{"S", 4}}, {{entry, "L", -1}, {entry, "L", -2}},
     {{"L", {2, 0}}}},
    // Derived from the same rule, not measured.
    {"a turn called three times, each call with its exit", 1, {{"S", 3}},
     {{entry, "F", -3}, {far_exit, "F", -3}, {entry, "F", -3}, {far_exit, "F", -3},
      {entry, "F", -3}, {far_exit, "F", -3}, {entry, "L", -3}, {far_exit, "L", -3}},
     {{"F", {3, 0}}}, {{"F", {3, 0}}, {"L", {0, -3}}}},
    {"an order turns the position", 1, {{"B", 1}}, {{order, "Q", -3}, {entry, "C", -1}},
     {{"Q", {1, -2}}}},
    {"an entry corrects its order over the cap", 1, {},
     {{entry, "A", 1}, {order, "Q", 1}, {entry, "A", 2}}, {{"Q", {0, 1}}, {"A", {0, 2}}}},
};

std::string text(const std::map<std::string, std::pair<double, double>>& fills) {
    std::string out;
    for (const auto& fill : fills)
        out += fill.first + " closed " + std::to_string(fill.second.first)
            + " opened " + std::to_string(fill.second.second + 0.0) + "; ";
    return out;
}

bool check(const Row& row, double side) {
    Book book(row, side);
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100),
                                      flat(4, 100), flat(5, 100)});
    double held = 0;
    for (const auto& lot : row.lots) held += side * lot.second;
    std::map<std::string, std::pair<double, double>> got;
    for (const auto& fill : book.fills) {
        if (fill.bar != 5) continue;
        got[fill.id].first += fill.closed;
        got[fill.id].second += side * fill.opened;
    }
    const bool compared = done && book.position == held;
    // A row with two outcomes is recorded on the long side.
    const bool mirror = !row.mirrored.empty() && side < 0;
    const auto& expected = mirror ? row.mirrored : row.fills;
    if (compared && text(got) == text(expected)) return true;
    std::cerr << (compared ? "FAIL " : "NOT COMPARED ") << row.name
              << (side > 0 ? ", long" : ", short") << ": held " << book.position << '/' << held
              << ", fills " << text(got) << "expected " << text(expected)
              << "error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (double side : {-1.0, 1.0}) ok &= check(row, side);
    return ok ? 0 : 1;
}
