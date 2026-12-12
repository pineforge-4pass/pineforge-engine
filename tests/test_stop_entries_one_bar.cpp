// Recorded on TradingView in December 2026, on both sides: one bar reaches
// several stop entries. Inside the bar each one fills at its level, the
// nearer level first. An open past two levels of one side fills the farther
// one first, and at an open every buy fills before a sell. The bar on which
// a stop was called plays no part. Its units are fixed at the call: what
// the other side held then, plus its own. The fill asks for no free entry.
#include "entry_amount_fixture.hpp"

#include <iostream>
#include <utility>

namespace {
using namespace entry_amount;

struct Call {
    int bar;
    const char* id;
    bool buy;
    double stop, units = 1;
};

struct Want {
    const char* id;
    double price, closed, opened;
};

struct Row {
    const char* name;
    std::vector<Call> calls;
    Bar path;
    std::vector<Want> fills;
    double position;
};

// Prices and sides are written for side 1. Side -1 mirrors them around 100.
class Stops final : public Host {
public:
    Stops(const std::vector<Call>& calls, double side, double protect)
        : Host(Amount::Fixed, false, 1, 0), calls(calls), side(side), protect(protect) {
        set_syminfo_string("tickerid", "AAA:XXX");
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        for (const auto& c : calls) {
            if (c.bar != last_bar) continue;
            strategy_entry(c.id, c.buy == (side > 0), missing, at(c.stop), c.units);
            // The first entry of a row can have a stop of its own.
            if (protect > 0 && &c == &calls.front()) strategy_exit("Out", c.id, missing, at(protect));
        }
    }

    double at(double price) const { return side > 0 ? price : 200 - price; }

    const std::vector<Call>& calls;
    const double side, protect;
};

// Bar 1 fills what bar 0 called. Every stop waits when bar 3 comes.
bool check(const Row& row, double side, double protect = 0) {
    Stops host(row.calls, side, protect);
    Bar path = row.path;
    if (side < 0) path = bar(3, host.at(path.open), host.at(path.low), host.at(path.high), host.at(path.close));
    const bool done = host.completed({flat(0, 100), flat(1, 100), flat(2, 100), path, flat(4, path.close)});
    std::vector<Fill> seen;
    for (const auto& f : host.fills) if (f.bar == 3) seen.push_back(f);
    bool ok = done && seen.size() == row.fills.size()
        && host.live_position_size() == side * row.position;
    for (std::size_t i = 0; ok && i < seen.size(); ++i) {
        const auto& want = row.fills[i];
        ok = seen[i].id == want.id && seen[i].price == host.at(want.price)
            && seen[i].closed == want.closed && seen[i].opened == side * want.opened;
    }
    if (ok) return true;
    std::cerr << (done ? "FAIL " : "NOT COMPARED ") << row.name << (side > 0 ? "" : ", mirrored")
              << ": expected";
    for (const auto& want : row.fills)
        std::cerr << ' ' << want.id << '@' << host.at(want.price) << " closed " << want.closed
                  << " opened " << side * want.opened;
    std::cerr << ", position " << side * row.position << "; got";
    for (const auto& f : seen)
        std::cerr << ' ' << f.id << '@' << f.price << " closed " << f.closed << " opened " << f.opened;
    std::cerr << ", position " << host.live_position_size() << ", last bar " << host.last_bar
              << ", error '" << host.last_error() << "'\n";
    return false;
}

const Bar through = bar(3, 100, 106, 99, 104);      // reaches 102, then 105
const Bar gap = flat(3, 107);                       // opens past both
const Bar half_gap = bar(3, 103, 106, 102.5, 104);  // opens past 102 only

const Call held{0, "Held", false, missing};
Call near(int bar, double units = 1) { return {bar, "Near", true, 102, units}; }
Call far(int bar) { return {bar, "Far", true, 105}; }
} // namespace

int main() {
    const std::vector<Want> inside{{"Near", 102, 1, 1}, {"Far", 105, 0, 2}};
    const std::vector<Want> opening{{"Far", 107, 1, 1}, {"Near", 107, 0, 2}};
    const std::vector<std::pair<const char*, std::vector<Call>>> orders{
        {"far, near at one close", {held, far(2), near(2)}},
        {"near, far at one close", {held, near(2), far(2)}},
        {"far a bar earlier", {held, far(1), near(2)}},
        {"near a bar earlier", {held, near(1), far(2)}},
        {"far a bar earlier and called again", {held, far(1), near(2), far(2)}},
        {"near a bar earlier and called again", {held, near(1), far(2), near(2)}},
    };
    std::vector<Row> rows;
    for (const auto& [name, calls] : orders) {
        rows.push_back({name, calls, through, inside, 3});
        rows.push_back({name, calls, gap, opening, 3});
    }
    rows.push_back({"near with three units", {held, far(1), near(2, 3)}, through,
                    {{"Near", 102, 1, 3}, {"Far", 105, 0, 2}}, 5});
    rows.push_back({"near with three units, gap", {held, far(1), near(2, 3)}, gap,
                    {{"Far", 107, 1, 1}, {"Near", 107, 0, 4}}, 5});
    rows.push_back({"open past near only", {held, far(2), near(2)}, half_gap,
                    {{"Near", 103, 1, 1}, {"Far", 105, 0, 2}}, 3});
    rows.push_back({"nothing held", {far(2), near(2)}, through,
                    {{"Near", 102, 0, 1}, {"Far", 105, 0, 1}}, 2});
    rows.push_back({"nothing held, gap", {far(2), near(2)}, gap,
                    {{"Far", 107, 0, 1}, {"Near", 107, 0, 1}}, 2});

    // Two opposite stops the price has passed at the call. The buy is refused
    // while a long fills the only entry. A third stop waits for its level.
    const Bar fall = bar(3, 100, 101, 96, 98);
    const Call sell{2, "Sell", false, 102}, buy{2, "Buy", true, 98}, low{2, "Low", false, 97};
    const Call long_one{0, "Held", true, missing};
    rows.push_back({"long held, sell, buy, low", {long_one, sell, buy, low}, fall,
                    {{"Sell", 100, 1, -1}, {"Low", 97, 0, -2}}, -3});
    rows.push_back({"long held, buy, sell", {long_one, buy, sell}, fall, {{"Sell", 100, 1, -1}}, -1});

    bool ok = true;
    for (const auto& row : rows)
        for (double side : {1.0, -1.0}) ok &= check(row, side);

    // From flat the buy comes first on either side, so these don't mirror.
    const Bar rise = bar(3, 100, 104, 99, 102);
    const Call high{2, "High", true, 103};
    for (const auto& [first, second] : {std::pair{sell, buy}, std::pair{buy, sell}}) {
        ok &= check({"opposite stops, low", {first, second, low}, fall,
                     {{"Buy", 100, 0, 1}, {"Sell", 100, 1, 0}, {"Low", 97, 0, -1}}, -1}, 1);
        ok &= check({"opposite stops, high", {first, second, high}, rise,
                     {{"Buy", 100, 0, 1}, {"Sell", 100, 1, 0}, {"High", 103, 0, 1}}, 1}, 1);
    }

    // Derived from the same rule, not measured: the first stop opens, its own
    // exit closes it, and the same bar then reaches the second stop.
    for (double side : {1.0, -1.0})
        ok &= check({"the first stopped out", {near(2), {2, "Next", true, 106}},
                     bar(3, 102.5, 107, 99, 106.5),
                     {{"Near", 102.5, 0, 1}, {"Out", 99.5, 1, 0}, {"Next", 106, 0, 1}}, 1}, side, 99.5);
    return ok ? 0 : 1;
}
