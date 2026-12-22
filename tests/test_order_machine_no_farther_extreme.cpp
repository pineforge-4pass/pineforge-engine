// docs/order-machine.md, under "Trails": "Skip the trails' look just after a start pause if the
// raw extreme goes no farther than that start, measured the way the price moves. The account
// still looks." The prices and sizes here are our own.
#include <orders/call.hpp>
#include <pineforge/order_run.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::NativePathPhase;
using pineforge::QuantityIntent;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// A lot of nine units. Prices count in ticks from its opening, up for a long, down for a short.
struct Walk : Host, Money {
    const int d;
    const double tick;
    const int opening;
    pine::orders::Desk desk;
    Run run;
    Run::Quote seen;
    std::vector<Fill> fills;
    std::vector<double> looks;

    explicit Walk(int d, double tick = 1, int opening = 100)
        : d(d), tick(tick), opening(opening),
          desk({1, tick}, [](const auto&, auto, auto) { return std::size_t{0}; }, this),
          run(desk, {}, *this), seen{at(0), at(0), at(0)} {
        desk.start();
        desk.order({"lot", "lot"}, with(), 9);
        require(desk.jump(at(0)).size() == 1 && desk.held() == 9 * d, "NOT COMPARED: no lot of nine");
        desk.start();
    }

    double at(double ticks) const { return (opening + d * ticks) * tick; }
    Side with() const { return d > 0 ? Side::Buy : Side::Sell; }
    Side against() const { return d > 0 ? Side::Sell : Side::Buy; }

    Allowed asked(const Asked& order) override { return {order.units}; }
    Due booked(const Booked&, Steps waiting) override { return {waiting}; }
    Due look(double price, Steps waiting) override {
        looks.push_back(price);
        return {waiting};
    }
    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override { fills.push_back(fill); }

    void exit(const char* id, double units, std::vector<Leg> legs) {
        desk.exit({id, id}, {"lot"}, QuantityIntent::units(units), std::move(legs));
    }
    // X sells two units. Its trail starts at `start` and stays far behind.
    // Y sells four. Its trail runs already, `offset` ticks behind the price of the call.
    void call(double start, double offset, bool limit = false) {
        std::vector<Leg> legs{{Price::Trail, at(start), false, 15 * tick}};
        if (limit) legs.push_back({Price::Limit, at(start)});
        exit("X", 2, std::move(legs));
        exit("Y", 4, {{Price::Trail, at(-4), false, offset * tick}});
    }
    // An order takes all units and is cancelled. The exits get theirs back only at
    // the next look at the lot, and X's start brings that look.
    void take_and_cancel() {
        desk.order({"all", "all"}, against(), 9);
        desk.cancel("all");
        for (const auto& exit : desk.lots().at(0).exits)
            require(!exit.made, "NOT COMPARED: an exit has its units before the look");
    }

    void add(const Fills& made) {
        for (const auto& fill : made) fills.push_back(fill);
    }
    void quote(double price) {
        const Run::Quote next{price, std::max(seen.high, price), std::min(seen.low, price)};
        run.prices(std::exchange(seen, next), next);
    }
    void expect(double ticks) const {
        double sold = std::numeric_limits<double>::quiet_NaN();
        for (const auto& fill : fills)
            if (fill.terms.key == "Y" && fill.steps == 4) sold = fill.price;
        require(sold == at(ticks), "Y sold its four units at " + std::to_string(sold)
                                   + ", expected " + std::to_string(at(ticks)));
    }
};

// Live prices show only their ends: the extreme, four ticks, then back. With an order on the
// way the walk reaches the start in the same leg as that order.
enum class Way { Bar, Alone, Live, LivePastOrder };

// From the opening to the raw extreme, up or down.
void reach(Walk& w, Way way, double extreme) {
    if (way == Way::Bar) {
        w.run.open(w.at(0));
        w.run.move(extreme);
    } else if (way == Way::Alone) {
        w.add(w.desk.jump(w.at(0)));
        w.add(w.desk.extreme(extreme));
    } else {
        const bool up = w.d * (extreme - w.at(0)) > 0;
        if (way == Way::LivePastOrder)
            w.desk.order({"other", "other"}, w.with(), 1,
                         up ? Price{Price::Stop, w.at(3)} : Price{Price::Limit, w.at(-3)});
        w.quote(extreme);
    }
}

// Up to the raw extreme, then four ticks below the opening. Y sells at `ticks` on a whole bar.
void go(Walk& w, Way way, double extreme, double ticks) {
    const double back = w.at(-4);
    reach(w, way, extreme);
    if (way == Way::Bar) {
        w.run.move(back);
    } else if (way == Way::Alone) {
        while (const auto level = w.desk.next(w.desk.state().here, back)) {
            if (*level == back) break;
            w.add(w.desk.point(*level, true));
        }
        w.add(w.desk.point(back));
    } else {
        w.quote(w.at(4));
        w.quote(back);
        ticks = ticks > 0 ? 4 : -4;
    }
    w.expect(ticks);
}

struct Row {
    const char* name;
    double start, offset;
    bool taken, limit;
    double extreme, sold;
};

const Row rows[] = {
    // Y got its units back in the pass of X's start and did not look there. Its stop stays at 0.
    {"as far as the start", 8, 0, true, false, 8, 0},
    {"a quarter tick short of the start", 8, 0, true, false, 7.75, 0},
    // The extreme is another price: Y sees 8.25, which holds its stop at 8.
    {"a quarter tick farther", 8, 0, true, false, 8.25, 8},
    {"the start is a tick before", 7, 0, true, false, 8, 8},
    // Y saw the tick at the pause: 8 - 3.
    {"running and not made anew", 8, 3, false, false, 8, 5},
    // The limit fills first, so X's start is gone and nothing pauses. Y sees the extreme: 8 - 3.
    {"a limit takes the start away", 8, 3, false, true, 8, 5},
};

void shape(const Row& row, int d, Way way) {
    Walk w(d);
    w.call(row.start, row.offset, row.limit);
    if (row.taken) w.take_and_cancel();
    go(w, way, w.at(row.extreme), row.sold);
}

// A long on the way down, a short on the way up. X's start lies behind the price, so X runs from
// the call, and the price meets that start on its way back. A resting order opens a second lot
// there, whose own trail runs from that tick.
const std::pair<const char*, double> against_the_lot[] = {
    {"against the lot, as far as the start", -8},
    // A better price for the new trail than the start, but no farther on the way: no look.
    {"against the lot, a quarter tick short of the start", -7.75},
    // Farther, but a worse price: the new trail keeps the tick.
    {"against the lot, a quarter tick farther", -8.25},
};

void meets_start_behind(double extreme, int d, Way way) {
    Walk w(d);
    w.exit("X", 2, {{Price::Trail, w.at(-8), false, 15}});
    w.desk.order({"lot", "lot"}, w.with(), 9, {Price::Limit, w.at(-8)});
    reach(w, way, w.at(extreme));
    // Live, the order on the way fills at the same print. It opens a lot of its own, without X.
    const auto& lots = w.desk.lots();
    const auto made = std::find_if(lots.begin(), lots.end(), [&](const auto& lot) {
        return lot.id == "lot" && lot.opened_at == w.at(-8);
    });
    require(made != lots.end(), "NOT COMPARED: no lot at the start");
    const auto best = made->exits.at(0).trail.best;
    require(best == w.at(-8), "the new trail saw " + std::to_string(best.value_or(0)) + ", expected "
                              + std::to_string(w.at(-8)));
}

// The start is 24 ticks as a product of doubles. The next double decides.
void last_bit(int d, Way way) {
    for (const bool farther : {false, true}) {
        Walk w(d, d > 0 ? 0.2 : 0.6, 24 - 8 * d);
        w.call(8, 0);
        w.take_and_cancel();
        const double start = w.at(8);
        go(w, way, std::nextafter(start, farther ? start + d : start - d), farther ? 8 : 0);
    }
}

void account(int d) {
    Walk w(d);
    w.call(8, 0);
    w.take_and_cancel();
    go(w, Way::Bar, w.at(8), 0);
    // At the open, at the pause, at the extreme and at the other extreme.
    require(w.looks == std::vector<double>{w.at(0), w.at(8), w.at(8), w.at(-4)},
            "the account missed a look");
}

// A close is no extreme, also that of a smaller bar. There the next look sees the raw price.
void closes(int d) {
    const struct {
        void (*walk)(Walk&);
        double sold;
    } ends[] = {
        {[](Walk& w) { w.run.close(w.at(8)); w.run.open(w.at(6)); }, 6},
        {[](Walk& w) { w.run.move(w.at(8), NativePathPhase::Close); w.run.move(w.at(-4)); }, 8},
        {[](Walk& w) { w.run.pause_before_jump(w.at(8)); w.run.jump_to_close(w.at(6)); }, 6},
    };
    for (const auto& end : ends) {
        Walk w(d);
        w.call(8, 0);
        w.take_and_cancel();
        w.run.open(w.at(0));
        end.walk(w);
        w.expect(end.sold);
    }
}
} // namespace

int main() {
    bool good = true;
    const auto check = [&](const std::string& name, const auto& test) {
        try {
            test();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
            good = false;
        }
    };
    const std::pair<const char*, Way> ways[] = {
        {"bar", Way::Bar}, {"machine alone", Way::Alone},
        {"live", Way::Live}, {"live past an order", Way::LivePastOrder},
    };
    for (const int d : {1, -1}) {
        const std::string side = d > 0 ? "long, " : "short, ";
        for (const auto& [name, way] : ways) {
            const auto where = side + name + ", ";
            for (const auto& row : rows) check(where + row.name, [&, way = way] { shape(row, d, way); });
            for (const auto& row : against_the_lot)
                check(where + row.first, [&, way = way] { meets_start_behind(row.second, d, way); });
            check(where + "last bit", [&, way = way] { last_bit(d, way); });
        }
        check(side + "account", [&] { account(d); });
        check(side + "closes", [&] { closes(d); });
    }
    return good ? 0 : 1;
}
