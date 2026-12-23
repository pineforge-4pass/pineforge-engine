// SPDX-License-Identifier: Apache-2.0
// Between two prices nothing that waits can trade, start or follow: such a bar needs no
// walk. The machine answers for the lowest and the highest price of a bar at once.
//
// The levels are worked out by hand on quarter ticks about a price of 100, as distances
// from it. Every row runs for a long position and, mirrored about 100, for a short one.
// The answer is yes up to one tick before a level. It is no on the level, beyond it and
// for a bar that goes past it. Beside the levels every tick is asked, alone and with the
// way to it, and the answer has to be yes exactly where a price leaves the book as it is.
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace {
namespace om = pineforge::order_machine;
using om::Price;
using pineforge::QuantityIntent;

constexpr double tick = 0.25;
int asked = 0, failures = 0;

struct Book : om::Machine {
    explicit Book(double way)
        : Machine({1, tick}), side(way) { start_calculation(100); }

    double at(double distance) const { return 100 + side * distance; }
    om::Side along(bool way) const { return way == (side > 0) ? om::Side::Buy : om::Side::Sell; }
    Price limit(double distance) const { return {Price::Limit, at(distance)}; }
    Price stop(double distance) const { return {Price::Stop, at(distance)}; }
    Price stop_limit(double stop, double limit) const { return {Price::StopLimit, at(stop), at(limit)}; }

    // Each call is a batch of its own.
    om::Instruction call(const char* key) {
        om::Instruction terms{key, key};
        terms.batch = ++calls;
        return terms;
    }
    void send(bool way, Price price = {}, std::optional<std::uint32_t> ticks_through = {},
              const char* key = "order") {
        auto terms = call(key);
        terms.ticks_through = ticks_through;
        place(quote(std::move(terms), along(way), 1, price));
    }
    // Armed: it has met its stop before. Without a scope it is for every lot. It can take the
    // place of an older one, and then stands last. Without units of its own it takes what is held.
    void send_close(Price price, bool armed = false, om::Scope scope = {},
                    std::optional<std::size_t> old = {}, om::Steps units = 0) {
        place_price(call("close"), along(false), price, units, std::move(scope), true, armed, 0, old);
    }
    using Machine::take_sides;
    using Machine::meet_lots;
    // On each lot of its scope, now or as it opens. Without a scope it is for every lot.
    void send_exit(const std::vector<om::Leg>& legs, om::Scope scope = {}) {
        protect({call("exit"), std::move(scope), QuantityIntent::all(), legs});
    }
    // One order for all the lots that it meets at its turn, three points behind the best price.
    void send_trail(double start) {
        place_price(call("trail"), along(false), {Price::Trail, at(start), 3}, 0, om::Scope{}, true);
    }
    // The first price of the next bar, and a calculation there.
    void go(double distance) {
        jump(at(distance));
        start_calculation(at(distance));
    }
    void hold() {
        send(true);
        go(0);
    }

    double side;
    std::uint64_t calls = 0;
};

// The lots that a client names, and it can name others later. So far it has named none.
om::Scope roster(std::shared_ptr<const om::Openings> lots = std::make_shared<om::Openings>()) {
    return {{}, std::move(lots)};
}

struct Row {
    const char* name;
    std::function<void(Book&)> send;
    double from = 0;                   // where the price stands behind the calculation
    std::optional<double> below = {};  // the nearest level on either side
    std::optional<double> above = {};
    bool never = false;                // no price at all is quiet

    bool inside(double at) const { return !never && (!below || *below < at) && (!above || at < *above); }
};

const std::vector<Row> rows{
    {"nothing waits", [](Book&) {}},
    {"an order at a limit", [](Book& b) { b.send(true, b.limit(-2)); }, 0, -2},
    {"an order at a limit, the other side", [](Book& b) { b.send(false, b.limit(2)); }, 0, {}, 2},
    {"a limit that the price has reached", [](Book& b) { b.send(true, b.limit(1)); }, 0, 1},
    {"an order at a stop", [](Book& b) { b.send(true, b.stop(2)); }, 0, {}, 2},
    {"an order at a stop, the other side", [](Book& b) { b.send(false, b.stop(-2)); }, 0, -2},
    {"two orders on one side", [](Book& b) { b.send(true, b.limit(-3)); b.send(false, b.stop(-1)); }, 0, -1},
    {"a stop-limit before its stop", [](Book& b) { b.send(true, b.stop_limit(2, 1)); }, 0, {}, 2},
    {"a stop-limit behind its stop",
     [](Book& b) { b.send(true, b.stop_limit(2, 1)); b.go(2.25); }, 2.25, 1},
    {"an order at the market", [](Book& b) { b.send(true); }, 0, {}, {}, true},
    {"a position without an exit", [](Book& b) { b.hold(); }},
    {"a stop and a target",
     [](Book& b) { b.hold(); b.send_exit({{Price::Stop, b.at(-2)}, {Price::Limit, b.at(2)}}); }, 0, -2, 2},
    {"a trail before its start",
     [](Book& b) { b.hold(); b.send_exit({{Price::Trail, b.at(2), false, 3}}); }, 0, {}, 2},
    // It started at 2 and stops three behind, at -1. The next better price moves it.
    {"a trail that runs",
     [](Book& b) { b.hold(); b.send_exit({{Price::Trail, b.at(2), false, 3}}); b.go(2); }, 2, -1, 2.25},
    // It stops at 1. On the way back the walk halts at its start, which no price has touched.
    {"a trail that opened past its start",
     [](Book& b) { b.hold(); b.send_exit({{Price::Trail, b.at(2), false, 3}}); b.go(4); }, 4, 2, 4.25},
    // A close at the call has put the exit to sleep. Its trail can still start.
    {"a sleeping stop beside a start",
     [](Book& b) {
         b.hold();
         b.send_exit({{Price::Stop, b.at(-2)}, {Price::Trail, b.at(2), false, 3}});
         b.prepare_close({});
     }, 0, {}, 2},
    {"a close that waits for a position", [](Book& b) { b.send_close(b.stop(-2)); }},
    {"a close that has yet to meet its lots",
     [](Book& b) { b.hold(); b.send_close(b.stop(-2)); }, 0, {}, {}, true},
    {"a trail that waits for a position", [](Book& b) { b.send_trail(2); }},
    {"a trail that has yet to meet its lots", [](Book& b) { b.hold(); b.send_trail(2); }, 0, {}, {}, true},
    {"a trail of all lots before its start",
     [](Book& b) { b.hold(); b.send_trail(2); b.go(0); }, 0, {}, 2},
    // As above: it started at 2 and stops three behind.
    {"a trail of all lots that runs",
     [](Book& b) { b.hold(); b.send_trail(2); b.go(2); }, 2, -1, 2.25},
    {"a close by the account", [](Book& b) { b.hold(); b.account_close({"limit", "limit"}); }, 0, {}, {}, true},
    // The exit comes to life with the fill of its entry at -2. Before that it has no price.
    {"an exit for an entry that waits beside a position",
     [](Book& b) {
         b.hold();
         b.send(true, b.limit(-2), {}, "next");
         b.send_exit({{Price::Stop, b.at(-3)}, {Price::Limit, b.at(2)}}, om::Scope{"next"});
     }, 0, -2},
    // The lot that is held is not one of theirs. They wait for others, at every price.
    {"a stop for a roster without a lot",
     [](Book& b) { b.hold(); b.send_close(b.stop(-2), false, roster()); }},
    {"a trail for a roster without a lot",
     [](Book& b) { b.hold(); b.send_close({Price::Trail, b.at(2), 3}, false, roster()); }},
    {"a close at market for a roster without a lot",
     [](Book& b) { b.hold(); b.send_close({}, false, roster()); }},
    // This one waits for no other lot. It ends at the next price.
    {"a close whose lot is not held",
     [](Book& b) { b.hold(); b.send_close(b.stop(-2), false, om::Scope{"next", {}, {}, true}); },
     0, {}, {}, true},
};

// A bar between two distances, whichever is the lower price.
bool quiet(const Row& row, double side, double one, double other) {
    Book book(side);
    row.send(book);
    const auto [low, high] = std::minmax({book.at(one), book.at(other)});
    return book.quiet(low, high);
}

std::vector<double> state(const Book& book) {
    std::vector<double> all;
    for (const auto& order : book.orders()) {
        all.push_back(static_cast<double>(order.place));
        all.push_back(order.armed);
        all.push_back(order.no_side);
        all.push_back(static_cast<double>(order.side));
        all.push_back(static_cast<double>(order.steps));
        all.push_back(order.price.level);
        all.push_back(order.price.limit);
    }
    for (const auto& lot : book.lots()) {
        all.push_back(static_cast<double>(lot.number));
        all.push_back(static_cast<double>(lot.steps));
        for (const auto& exit : lot.exits) {
            all.push_back(exit.trail.best.value_or(0));
            all.push_back(exit.trail.pending());
        }
    }
    return all;
}

// Does a bar that opens at this price trade, meet or move anything there?
bool changes(const Row& row, double side, double at) {
    Book book(side);
    row.send(book);
    const auto before = state(book);
    return !book.jump(book.at(at)).empty() || state(book) != before;
}

bool halts(const Row& row, double side, double from, double to) {
    Book book(side);
    row.send(book);
    return book.next(book.at(from), book.at(to)).has_value();
}

void check(bool ok, const Row& row, double side, const char* what, double at) {
    ++asked;
    if (ok) return;
    ++failures;
    std::printf("FAIL %s, %s: %s, %+g\n", row.name, side > 0 ? "long" : "short", what, at);
}

void play(const Row& row, double side) {
    for (double at = row.from - 4; at <= row.from + 4; at += tick) {
        const bool way = row.inside(row.from) && row.inside(at);
        check(quiet(row, side, row.from, at) == way, row, side, "the way there", at);
        const bool walk = changes(row, side, row.from) || halts(row, side, row.from, at) || changes(row, side, at);
        check(walk == !way, row, side, "the walk there", at);
        check(quiet(row, side, at, at) == !changes(row, side, at), row, side, "one price alone", at);
    }
    if (row.never) return;
    const double low = row.below ? *row.below + tick : row.from - 4;
    const double high = row.above ? *row.above - tick : row.from + 4;
    check(quiet(row, side, low, high), row, side, "all the room between the levels", low);
    if (row.below) {
        check(!quiet(row, side, *row.below, high), row, side, "a bar down to the level", *row.below);
        check(!quiet(row, side, *row.below - 3, high), row, side, "a bar past the level", *row.below - 3);
    }
    if (row.above) {
        check(!quiet(row, side, low, *row.above), row, side, "a bar up to the level", *row.above);
        check(!quiet(row, side, low, *row.above + 3), row, side, "a bar past the level", *row.above + 3);
    }
}

// Closes that have yet to meet their lots meet them at the first price. A caller that sees to
// that is told whether the way is quiet for closes that have met them. Behind the first price
// that is the answer for everybody, and nothing is worked out a second time for it. They stand
// there as behind a walk to that price, and the next walk halts where it does behind that one.
const std::vector<Row> closes{
    {"a stop and a target without their lots",
     [](Book& b) { b.hold(); b.send_close(b.stop(-2)); b.send_close(b.limit(2)); }, 0, -2, 2},
    {"a stop-limit behind its stop, without its lots",
     [](Book& b) { b.hold(); b.send_close(b.stop_limit(-2, 1), true); }, 0, {}, 1},
    {"a stop and a target for the second of two lots, without it",
     [](Book& b) {
         b.send(true, {}, {}, "first");
         b.hold();
         b.send_close(b.stop(-2), false, om::Scope{"order"});
         b.send_close(b.limit(2), false, om::Scope{"order"});
     }, 0, -2, 2},
    // The stop at -1 has gone, and what was found for it. Nothing meets before the next question.
    {"a stop sent anew behind the answer",
     [](Book& b) {
         b.hold();
         b.send_close(b.stop(-1));
         b.send_close(b.limit(2));
         b.quiet(100, 100, true);
         b.send_close(b.stop(-2), false, {}, 0);
         b.meet_lots();
     }, 0, -2, 2},
    // The one at -1 meets none, and goes on waiting.
    {"a stop and a target beside a stop for a roster without a lot",
     [](Book& b) {
         b.hold();
         b.send_close(b.stop(-1), false, roster());
         b.send_close(b.stop(-2));
         b.send_close(b.limit(2));
     }, 0, -2, 2},
};

std::size_t with_lots(const Book& closes) {
    return std::count_if(closes.orders().begin(), closes.orders().end(),
                         [](const om::Order& order) { return !order.close->empty(); });
}

void without_lots(const Row& row, double side) {
    for (double one = -3; one <= 3; one += tick)
        for (double other = -3; other <= 3; other += tick) {
            Book book(side);
            row.send(book);
            const auto [low, high] = std::minmax({book.at(one), book.at(other)});
            const bool way = row.inside(one) && row.inside(other);
            check(!book.quiet(low, high), row, side, "for everybody", other);
            check(book.quiet(low, high, true) == way, row, side, "for a caller that binds them", other);
            if (!way) continue;
            check(book.unmet() == with_lots(book), row, side, "all of them wait", other);
            const auto drawn = book.bands_drawn();
            book.pass_print(book.at(one));
            book.meet_lots();
            check(book.quiet(low, high) && !book.unmet(), row, side, "behind the first price", other);
            check(book.bands_drawn() == drawn, row, side, "its edges stay", other);
            Book walked(side);
            row.send(walked);
            walked.pass_print(walked.at(one));
            walked.take_sides({});
            check(state(book) == state(walked), row, side, "they stand as behind a walk", other);
            for (double at = -4; at <= 4; at += tick)
                check(book.next(book.at(one), book.at(at)) == walked.next(walked.at(one), walked.at(at)), row,
                      side, "the next halt", at);
            check(!book.jump(book.at(3)).empty() && !walked.jump(walked.at(3)).empty(), row, side, "it trades", 3);
            check(state(book) == state(walked), row, side, "the same lots go", other);
        }
}

// A close at market waits for the first lot of its roster. The order at -2 opens it on the way of a
// bar, where nothing trades at market. The limit at -1 has to be passed by eight ticks. So it stays,
// and with it the nearest level. From that fill on the close is due at the next opening, wherever
// the bar goes from there, also if another close has met its lots before. If such a bar counted as
// quiet, the close would wait for the first price at a level, however many bars away.
void a_roster_gets_its_first_lot(double side) {
    const Row row{"a close at market for a roster that gets its first lot", {}};
    for (const bool another : {false, true}) {
        Book book(side);
        const auto lots = std::make_shared<om::Openings>();
        book.hold();
        book.send(true, book.limit(-1), 8);
        book.send(true, book.limit(-2), {}, "7");
        book.send_close({}, false, roster(lots), {}, 1);
        if (another) book.send_close(book.stop(-4));
        check(book.quiet(100, 100, true), row, side, "before it", 0);
        book.meet_lots();
        const auto on_the_way = [](const om::Order& order) { return order.price.kind != Price::Market; };
        const auto opens = [&](const om::Order& order, double raw, double price,
                               const om::Machine::Preferred& first, const om::Machine::Take& take,
                               std::size_t others) {
            om::Machine::as_placed(order, raw, price, first, take, others);
            lots->numbers.push_back(7);
        };
        check(book.jump(book.at(-2), opens, on_the_way).size() == 1, row, side, "it opens", -2);
        check(!book.quiet(100, 100, true), row, side, "behind it", 0);
        check(book.jump(book.at(0)).size() == 1, row, side, "the close trades", 0);
    }
}

// A price counts on its nearest tick: 98.1 is 98 and trades there, 98.2 is 98.25.
void between_ticks(double side) {
    const Row row{"a price between two ticks", [](Book& b) { b.send(true, b.limit(-2)); }, 0, -2};
    check(!quiet(row, side, 0, -1.9), row, side, "nearest to the level", -1.9);
    check(quiet(row, side, 0, -1.8), row, side, "nearest to the tick before", -1.8);
}

// It trades two ticks past its limit: 2 + 2 * 0.25 = 2.5. The answer is no from the limit itself
// on, because not every price asks for that distance (Market::limit_distance_at_opening).
// expectation corrected: yes down to 2.25 -> yes down to 1.75, because of that.
void with_a_distance(double side) {
    const Row row{"a limit to be passed by two ticks", [](Book& b) { b.send(true, b.limit(-2), 2); }, 0, -2};
    check(quiet(row, side, 0, -1.75), row, side, "one tick before the limit", -1.75);
    check(!quiet(row, side, 0, -2), row, side, "at the limit", -2);
    check(!changes(row, side, -2.25), row, side, "past the limit by one tick", -2.25);
    check(changes(row, side, -2.5), row, side, "past the limit by two ticks", -2.5);
}

struct Raw : om::Machine {
    Raw() : Machine({1, 0}, nullptr, nullptr, om::PriceSteps{0.01}) {
        start_calculation(100);
    }
};

// Without a tick a level is what it is, down to the last bit.
void without_a_tick() {
    Raw book;
    book.place(book.quote({"bid", "bid"}, om::Side::Buy, 1, {Price::Limit, 98.1}));
    book.place(book.quote({"offer", "offer"}, om::Side::Sell, 1, {Price::Limit, 101.9}));
    const Row row{"raw prices", {}};
    const double low = std::nextafter(98.1, 100), high = std::nextafter(101.9, 100);
    check(book.quiet(low, high), row, 1, "the last bit before both levels", low);
    check(!book.quiet(98.1, high), row, 1, "the lower level", 98.1);
    check(!book.quiet(low, 101.9), row, 1, "the upper level", 101.9);
}

struct TwoUnits : om::Machine {
    TwoUnits() : Machine({1, 0.2, 0, 0, 0.1}) { start_calculation(100); }
};

// Two price units of 0.1 make this tick. 103.05 goes to the unit 103.1 and from there to the
// tick 103.2, where the offer waits. 103 is a tick of its own.
void between_units() {
    TwoUnits book;
    book.place(book.quote({"offer", "offer"}, om::Side::Sell, 1, {Price::Limit, 103.2}));
    const Row row{"a price between two units", {}};
    check(book.quiet(100, 103), row, 1, "on the tick before", 103);
    check(!book.quiet(100, 103.05), row, 1, "up to the level by its unit", 103.05);
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        for (const auto& row : rows) play(row, side);
        for (const auto& row : closes) without_lots(row, side);
        a_roster_gets_its_first_lot(side);
        between_ticks(side);
        with_a_distance(side);
    }
    without_a_tick();
    between_units();
    std::printf("%d of %d answers differ\n", failures, asked);
    return failures ? 1 : 0;
}
