// The entry cap counts the lots of the book at the call. Every market order
// sent before in the same calculation has been played into that book, the
// plain orders too: one that opens takes a slot, one that closes frees the
// slots of the lots it closes. An entry that only corrects its own order is
// not asked again.

#include "entry_amount_fixture.hpp"

#include <cstddef>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace entry_amount;

struct Call {
    bool entry;  // otherwise a plain order
    const char* id;
    double units;  // positive on the first side
};

struct Row {
    const char* name;
    int cap;
    std::vector<std::pair<const char*, double>> lots;  // held on the first side
    std::vector<Call> calls;
    std::map<std::string, std::pair<double, double>> fills;  // closed, opened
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
        if (next < row_.lots.size()) send({true, row_.lots[next].first, row_.lots[next].second});
        if (last_bar != 4) return;
        position = live_position_size();
        for (const auto& call : row_.calls) send(call);
    }

    double position = 0;

private:
    void send(const Call& call) {
        const bool buy = side_ * call.units > 0;
        if (call.entry) strategy_entry(call.id, buy, missing, missing, std::abs(call.units));
        else strategy_order(call.id, buy, std::abs(call.units));
    }
    const Row& row_;
    const double side_;
};

constexpr bool order = false, entry = true;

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
    // Both sides.
    {"an entry corrects its turn", 1, {{"S", 4}}, {{entry, "L", -1}, {entry, "L", -2}},
     {{"L", {2, 0}}}},
    // Derived from the same rule, not measured.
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
    if (compared && text(got) == text(row.fills)) return true;
    std::cerr << (compared ? "FAIL " : "NOT COMPARED ") << row.name
              << (side > 0 ? ", long" : ", short") << ": held " << book.position << '/' << held
              << ", fills " << text(got) << "expected " << text(row.fills)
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
