// SPDX-License-Identifier: Apache-2.0
// A close at a stop, a limit or a trail is one order for all the lots of its scope.
// It has no side until it has met them, takes what is held of them at its turn,
// never opens, and ends with the last of them. A trail has one start and one best
// price for all of them. The order machine alone, then native programs.
#include "native_current_fixture.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;
namespace om = pineforge::order_machine;

namespace {

// Whole units, no slippage, and whole prices unless a row names its tick.
struct Book : om::Machine {
    explicit Book(double tick = 1, om::Money* money = nullptr)
        : Machine({1, tick}, money) {
        start_calculation(100);
    }
    using Machine::place_price;
    std::uint64_t call = 0; // the number of what is sent from now on
    om::Instruction named(const char* key) const {
        om::Instruction terms{key, key};
        terms.call = call;
        return terms;
    }
    void send(const char* key, om::Side side, om::Steps units, om::Price price = {}) {
        place(quote(named(key), side, units, price));
    }
    // Without units of its own it closes all there is of its scope. One that names the
    // lots of a set has met them, any other waits for its turn.
    void send_close(om::Price price, om::Steps units = 0, om::Scope scope = {}) {
        const bool waiting = !scope.set || scope.empty();
        place_price(named("close"), om::Side::Sell, price, units, std::move(scope), waiting);
    }
    // One unit of a roster at market.
    void send_market_close(std::shared_ptr<const om::Openings> roster) {
        om::Scope scope;
        scope.set = std::move(roster);
        place_price({"market", "market"}, om::Side::Sell, {}, 1, std::move(scope));
    }
};

// Each order is a batch of its own, and so is the trail: it has its own turn.
struct TrailBook : Book {
    explicit TrailBook(om::Money* money = nullptr, double tick = 1) : Book(tick, money) {}
    using Machine::newest_call;
    using Machine::trade_at_once;
    std::uint64_t calls = 0;
    om::Instruction call_of(const char* key) {
        om::Instruction terms{key, key};
        terms.batch = ++calls;
        return terms;
    }
    void send(const char* key, om::Side side, om::Steps units) {
        place(quote(call_of(key), side, units, {}));
    }
    // It closes everything, or a roster, one point behind the best price since its start,
    // unless a row names another distance.
    void send_trail(double start, std::shared_ptr<const om::Openings> roster = {}, double behind = 1,
                    std::optional<double> best_before = {}) {
        om::Scope scope;
        scope.set = std::move(roster);
        place_price(call_of("trail"), om::Side::Sell, {om::Price::Trail, start, behind}, 0, std::move(scope),
                    true, false, 0, {}, true, best_before);
    }
};

void waits_for_lots() {
    Book book;
    book.send_close({om::Price::Stop, 95});
    CHECK(book.jump(90).empty() && book.orders().size() == 1);
    // The lot opens at 94, below the stop: the close trades at that print too.
    book.send("lot", om::Side::Buy, 2);
    const auto fills = book.jump(94);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].terms.key == "lot" && fills[0].opened == 2);
    CHECK(fills[1].terms.key == "close" && fills[1].side == om::Side::Sell);
    CHECK(fills[1].steps == 2 && fills[1].price == 94);
    CHECK(book.held() == 0 && book.orders().empty());
}

void never_opens() {
    Book book;
    book.send("lot", om::Side::Buy, 2);
    book.jump(100);
    book.send_close({om::Price::Limit, 105}, 3);
    const auto fills = book.jump(105);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].steps == 2 && fills[0].opened == 0); // 3 asked, 2 held
    CHECK(book.held() == 0 && book.orders().empty());
}

// A close trades against the lots held, and an order in the queue has opened none yet.
void trades_against_the_lots_held() {
    Book book;
    book.send("lot", om::Side::Buy, 1);
    CHECK(!book.closing_side());
    book.jump(100);
    CHECK(book.closing_side() == om::Side::Sell);
    book.send("turn", om::Side::Sell, 3);
    book.jump(100);
    REQUIRE(book.held() == -2);
    CHECK(book.closing_side() == om::Side::Buy);
    book.send("out", om::Side::Buy, 2);
    book.jump(100);
    CHECK(book.held() == 0 && !book.closing_side());
}

void ends_with_its_lots() {
    Book book;
    book.send("lot", om::Side::Buy, 1);
    book.send_close({om::Price::Stop, 95});
    book.jump(100);
    REQUIRE(book.held() == 1 && book.orders().size() == 1);
    book.send("out", om::Side::Sell, 1);
    book.jump(100);
    CHECK(book.held() == 0 && book.orders().empty());
    // 94 is below 95, but the next lot is not its own.
    book.send("next", om::Side::Buy, 1);
    CHECK(book.jump(94).size() == 1 && book.held() == 1);
}

// It writes down each close that has ended without a trade: at a price where it found
// nothing, or with the lots that another fill has taken.
struct Endings final : om::Money {
    struct Ended { om::Name close; om::Ticket place; double price; bool turn; };
    std::vector<Ended> closes;
    std::vector<om::Name> lost;
    void lost_lots(const om::Instruction& close) override { lost.push_back(close.key); }
    om::Due booked(const om::Booked&, om::Steps) override { return {}; }
    om::Due look(double, om::Steps) override { return {}; }
    void closed_nothing(const om::Instruction& close, om::Ticket place, double price, bool turn) override {
        closes.push_back({close.key, place, price, turn});
    }
};

// A sale takes the only unit at 101, and the close behind it is reached there as well. It
// finds nothing, so it ends at that turn: nobody is asked what it trades, and whoever
// listens hears of its end once. No fill has ended its cancel group, so the limit of that
// group still buys at 90. The close is one at market, which has no units of its own, or a
// trail with one unit: it starts at 102 and has its stop one point behind that.
void ends_at_its_own_turn(bool trail) {
    Endings ended;
    Book book(1, &ended);
    const auto send = [&](const char* key, om::Side side, om::Price price, om::Steps units,
                          om::Order::Target target = {}) {
        om::Instruction terms{key, key};
        terms.group = {om::Group::Cancel, "group"};
        book.place_price(std::move(terms), side, price, units, std::move(target));
        return book.orders().back().place;
    };
    book.send("lot", om::Side::Buy, 1);
    book.jump(100);
    send("limit", om::Side::Buy, {om::Price::Limit, 90}, 1);
    om::Ticket place = 0;
    if (trail) {
        om::Scope sold;
        sold.closed_by = om::Side::Sell;
        sold.complete = true;
        send("close", om::Side::Sell, {om::Price::Trail, 101, 1}, 1, sold);
        CHECK(book.jump(102).empty());
        // expectation corrected: the place of its call -> the one from here on, because "the stop of a trail is
        // an order of its own, which comes into being where the trail starts" (NativeOrderRules, trail_meets_at_best).
        place = book.orders().back().place;
    }
    book.send("out", om::Side::Sell, 1);
    if (!trail) place = send("close", om::Side::Sell, {}, 0, om::Scope{});
    std::string turns;
    const auto fills = book.jump(101, [&](const om::Order& order, double raw, double price, const auto& first,
                                          const auto& take, std::size_t pending) {
        turns += order.terms.key.text() + ' ';
        om::Machine::as_placed(order, raw, price, first, take, pending);
    });
    CHECK(turns == "out " && fills.size() == 1 && book.held() == 0);
    REQUIRE(ended.closes.size() == 1 && ended.lost.empty());
    const auto& end = ended.closes[0];
    CHECK(end.close == "close" && end.place == place && end.price == 101 && end.turn);
    CHECK(book.orders().size() == 1);
    CHECK(book.jump(90).size() == 1 && book.held() == 1);
}

void covers_one_opening() {
    Book book;
    book.send("A", om::Side::Buy, 1);
    book.jump(100);
    book.send_close({om::Price::Stop, 95}, 0, {"B"});
    CHECK(book.jump(94).empty() && book.orders().size() == 1); // only A is held
    book.send("B", om::Side::Buy, 2);
    const auto fills = book.jump(94);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].terms.key == "close" && fills[1].steps == 2);
    REQUIRE(book.lots().size() == 1);
    CHECK(book.lots()[0].id == "A" && book.held() == 1 && book.orders().empty());
}

std::shared_ptr<om::Openings> openings(const std::vector<om::Ticket>& numbers) {
    auto set = std::make_shared<om::Openings>();
    set->numbers.assign(numbers.begin(), numbers.end());
    return set;
}

// The openings 1, 2 and 3 have one unit each. A list is complete at the call.
void three_lots_and_a_list(Book& book, std::vector<om::Ticket> numbers) {
    for (const char* opening : {"1", "2", "3"}) book.send(opening, om::Side::Buy, 1);
    book.jump(100);
    om::Scope list;
    list.set = openings(std::move(numbers));
    list.complete = true;
    book.send_close({om::Price::Stop, 95}, 0, list);
    book.jump(100);
    REQUIRE(book.held() == 3 && book.orders().size() == 1);
}

void closes_a_list() {
    Book book;
    three_lots_and_a_list(book, {1, 3});
    const auto fills = book.jump(94);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "close" && fills[0].steps == 2 && fills[0].opened == 0);
    REQUIRE(book.lots().size() == 1);
    CHECK(book.lots()[0].id == "2" && book.orders().empty());
}

// An order for two units takes the oldest lots, 1 and 2. The third is still held.
void ends_with_its_list() {
    Book book;
    three_lots_and_a_list(book, {1, 2});
    book.send("out", om::Side::Sell, 2);
    book.jump(100);
    REQUIRE(book.lots().size() == 1);
    CHECK(book.lots()[0].id == "3" && book.orders().empty());
}

// The openings 1, 2 and 3 have one unit each. The close is called for lots that are held, and
// no other can come under it. A sale ahead of it takes all of them. So the close ends with
// that fill wherever it stands: at market, as a stop that is far away, or as a trail that has
// not had its first price yet, in the batch of the sale or in one of its own. Whoever listens
// hears of its end once, and nobody is asked what it trades. No fill has ended its cancel
// group, so the limit of that group still buys at 90.
struct Called {
    const char* what;
    om::Scope lots;
    om::Steps sold; // the oldest units
};
const Called called[] = {{"one opening", {"1"}, 1}, {"a list", {{}, openings({1, 2})}, 2}, {"everything", {}, 3}};

void ends_with_the_lots_of_its_call(const Called& call, om::Price price, bool one_batch) {
    Endings ended;
    Book book(1, &ended);
    for (const char* opening : {"1", "2", "3"}) book.send(opening, om::Side::Buy, 1);
    book.jump(100);
    om::Instruction limit{"limit", "limit"}, out{"out", "out"}, close{"close", "close"};
    limit.batch = 1;
    out.batch = 2;
    close.batch = one_batch ? 2 : 3;
    limit.group = close.group = {om::Group::Cancel, "group"};
    book.place_price(std::move(limit), om::Side::Buy, {om::Price::Limit, 90}, 1);
    book.place_price(std::move(out), om::Side::Sell, {}, call.sold);
    auto lots = call.lots;
    lots.complete = lots.bound = true;
    book.place_price(std::move(close), om::Side::Sell, price, 0, std::move(lots),
                     price.kind == om::Price::Trail);
    std::string turns;
    const auto fills = book.jump(100, [&](const om::Order& order, double raw, double at, const auto& first,
                                          const auto& take, std::size_t pending) {
        turns += order.terms.key.text() + ' ';
        om::Machine::as_placed(order, raw, at, first, take, pending);
    });
    CHECK(turns == "out " && fills.size() == 1 && book.held() == 3 - call.sold);
    CHECK(ended.closes.empty());
    REQUIRE(ended.lost.size() == 1);
    CHECK(ended.lost[0] == "close");
    CHECK(book.orders().size() == 1);
    CHECK(book.jump(90).size() == 1 && book.held() == 4 - call.sold);
}

// Its first lot leaves by another order. "A close on a roster stands until it has
// traded its units, its group has ended it, or the program ends it, also while
// nothing of the roster is held" (docs/pages/native-engine.md).
void waits_for_the_roster() {
    Book book;
    const auto roster = openings({1});
    om::Scope scope;
    scope.set = roster;
    book.send("1", om::Side::Buy, 1);
    book.send_close({om::Price::Stop, 95}, 0, scope);
    book.jump(100);
    REQUIRE(book.orders().size() == 1);
    const auto place = book.orders()[0].place;
    book.send("out", om::Side::Sell, 1);
    book.jump(100);
    REQUIRE(book.held() == 0 && book.orders().size() == 1);
    CHECK(!book.orders()[0].has_side() && book.orders()[0].place == place);
    // The next opening is below the stop, but nobody has put it on the roster yet.
    book.send("2", om::Side::Buy, 1);
    CHECK(book.jump(94).size() == 1 && book.held() == 1);
    roster->numbers.push_back(2);
    const auto fills = book.jump(94);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "close" && fills[0].steps == 1);
    CHECK(book.held() == 0 && book.orders().empty());
}

// On quarter ticks a stop at 100.10 sells a long lot at 100.00, the next tick
// below it, and buys a short one back at 100.25, the next one above it.
void takes_the_tick_of_each_side() {
    Book book(.25);
    om::Scope scope;
    scope.set = openings({1, 2});
    book.send("1", om::Side::Buy, 1);
    book.jump(101);
    book.send_close({om::Price::Stop, 100.10}, 0, scope);
    CHECK(book.jump(100.25).empty());
    REQUIRE(book.orders().size() == 1);
    CHECK(book.orders()[0].price.level == 100 && book.orders()[0].sent.level == 100.10);
    book.send("out", om::Side::Sell, 1);
    book.jump(101);
    book.send("2", om::Side::Sell, 1);
    CHECK(book.jump(100).size() == 1); // short from here, and 100.25 is still above
    REQUIRE(book.held() == -1 && book.orders().size() == 1);
    CHECK(book.orders()[0].price.level == 100.25 && book.orders()[0].sent.level == 100.10);
    const auto fills = book.jump(100.25);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].side == om::Side::Buy && fills[0].steps == 1 && fills[0].price == 100.25);
    CHECK(book.held() == 0 && book.orders().empty());
}

// At market it stands too, in the place of its call, and no price reaches it while
// nothing of the roster is held. It sells the next lot that is put there.
void market_close_stands_for_the_roster() {
    Book book;
    const auto roster = openings({});
    book.send_market_close(roster);
    REQUIRE(book.orders().size() == 1);
    const auto place = book.orders()[0].place;
    CHECK(book.jump(100).empty());
    book.send("1", om::Side::Buy, 1);
    CHECK(book.jump(100).size() == 1 && book.held() == 1);
    REQUIRE(book.orders().size() == 1);
    CHECK(!book.orders()[0].has_side() && book.orders()[0].place == place);
    roster->numbers.push_back(1);
    const auto fills = book.jump(100);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "market" && fills[0].steps == 1 && fills[0].opened == 0);
    CHECK(book.held() == 0 && book.orders().empty());
}

// A lot below zero counts with its sign, so lots can be open where the position is zero. A close at market has
// its turn there, for its roster or for a list, but it has nothing to close and ends. An order ahead of it can
// bring the position back. Then it closes its unit.
void market_close_beside_a_lot_below_zero(bool list, bool back) {
    Endings ended;
    Book book(1, &ended);
    book.send("1", om::Side::Buy, 7);
    book.jump(100);
    book.start();
    auto below = book.quote(book.named("2"), om::Side::Buy, 1, {});
    below.order.steps = -7; // quote() itself takes no units below zero
    book.place(std::move(below));
    book.jump(100);
    REQUIRE(book.lots().size() == 2 && book.held() == 0);
    if (back) book.send("3", om::Side::Buy, 4);
    om::Scope scope;
    scope.set = openings({1});
    scope.complete = list;
    book.place_price({"market", "market"}, om::Side::Sell, {}, 1, std::move(scope));
    const auto fills = book.jump(100);
    CHECK(book.orders().empty());
    if (back) {
        REQUIRE(fills.size() == 2);
        CHECK(fills[1].terms.key == "market" && fills[1].steps == 1 && fills[1].opened == 0);
        CHECK(book.held() == 3 && ended.closes.empty());
    } else {
        CHECK(fills.empty() && book.lots().size() == 2);
        REQUIRE(ended.closes.size() == 1);
        CHECK(ended.closes[0].close == "market" && ended.closes[0].price == 100 && ended.closes[0].turn);
    }
}

// A lot below zero can also be one of its own. The lots 1 and 2 add up to -4 here, so nothing of this roster can be
// sold, although the position is 5.
std::shared_ptr<om::Openings> roster_below_zero(Book& book) {
    book.send("1", om::Side::Buy, 3);
    book.send("3", om::Side::Buy, 9);
    book.jump(100);
    book.start();
    auto below = book.quote(book.named("2"), om::Side::Buy, 1, {});
    below.order.steps = -7; // quote() itself takes no units below zero
    book.place(std::move(below));
    book.jump(100);
    REQUIRE(book.lots().size() == 3 && book.held() == 5);
    return openings({1, 2});
}

// At market its close ends at its turn.
void market_close_beside_its_own_lot_below_zero() {
    Endings ended;
    Book book(1, &ended);
    book.send_market_close(roster_below_zero(book));
    CHECK(book.jump(100).empty() && book.orders().empty() && book.held() == 5);
    REQUIRE(ended.closes.size() == 1);
    CHECK(ended.closes[0].close == "market" && ended.closes[0].price == 100 && ended.closes[0].turn);
}

// At a price it waits, also where that price is met, for the next lot of the roster. With that one there are two
// units: 3 - 7 + 6.
void waits_beside_its_own_lot_below_zero() {
    Book book;
    const auto roster = roster_below_zero(book);
    om::Scope scope;
    scope.set = roster;
    book.send_close({om::Price::Limit, 105}, 0, scope);
    REQUIRE(book.orders().size() == 1);
    const auto place = book.orders()[0].place;
    CHECK(book.jump(105).empty());
    REQUIRE(book.orders().size() == 1);
    CHECK(!book.orders()[0].has_side() && book.orders()[0].place == place && book.held() == 5);
    book.send("4", om::Side::Buy, 6);
    CHECK(book.jump(100).size() == 1 && book.held() == 11);
    roster->numbers.push_back(4);
    const auto fills = book.jump(105);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "close" && fills[0].steps == 2 && fills[0].opened == 0);
    CHECK(book.held() == 9 && book.orders().empty());
}

// It has no turn there, so nobody waits behind it: a stop sent later meets the lot
// that is on no roster, and sells it.
void stop_passes_a_standing_market_close() {
    Book book;
    book.send_market_close(openings({}));
    book.send("1", om::Side::Buy, 1);
    book.send_close({om::Price::Stop, 95});
    CHECK(book.jump(100).size() == 1 && book.held() == 1);
    const auto fills = book.jump(94);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "close" && fills[0].steps == 1 && fills[0].opened == 0);
    CHECK(book.held() == 0 && book.orders().size() == 1);
}

// This close is for ten units. Its roster holds four, and the next lot has eight. It sells
// the four and "stands until it has traded its units", as above, in its old place and with
// no side: 10 - 4 = 6, and 8 - 6 = 2 stay. A limit waits for its price again. A stop has
// been met, so it sells at the print at which the next lot opens.
void waits_with_what_is_left(bool limit) {
    Book book;
    om::Scope scope;
    scope.set = openings({1, 2});
    book.send("1", om::Side::Buy, 4);
    book.jump(100);
    if (limit) book.send_close({om::Price::Limit, 105}, 10, scope);
    else book.send_close({om::Price::Stop, 95}, 10, scope);
    REQUIRE(book.orders().size() == 1);
    const auto place = book.orders()[0].place;
    const auto part = book.jump(limit ? 105 : 94);
    REQUIRE(part.size() == 1);
    CHECK(part[0].steps == 4 && part[0].left == 6 && part[0].opened == 0);
    REQUIRE(book.held() == 0 && book.orders().size() == 1);
    CHECK(!book.orders()[0].has_side() && book.orders()[0].steps == 6 && book.orders()[0].place == place);
    book.send("2", om::Side::Buy, 8);
    if (limit) CHECK(book.jump(100).size() == 1 && book.held() == 8);
    const auto rest = book.jump(limit ? 105 : 98);
    REQUIRE(rest.size() == (limit ? 1u : 2u));
    const auto last = rest[rest.size() - 1];
    CHECK(last.terms.key == "close" && last.steps == 6 && last.left == 0 && last.price == (limit ? 105 : 98));
    CHECK(book.held() == 2 && book.orders().empty());
}

// A part that has traded ends nobody, for its order goes on. It lowers the others like
// any other fill. The close sells its roster's four at 105. The stop beside it is for nine
// of the twenty units that are on no roster.
void part_in_a_group(om::Group::Kind kind) {
    Book book;
    om::Scope scope;
    scope.set = openings({1});
    book.send("1", om::Side::Buy, 4);
    book.send("2", om::Side::Buy, 20);
    book.jump(100);
    const auto send = [&](const char* key, om::Price price, om::Steps units, om::Order::Target target = {}) {
        om::Instruction terms{key, key};
        terms.group = {kind, "group"};
        book.place_price(std::move(terms), om::Side::Sell, price, units, std::move(target));
    };
    send("close", {om::Price::Limit, 105}, 10, scope);
    send("stop", {om::Price::Stop, 95}, 9);
    const auto part = book.jump(105);
    REQUIRE(part.size() == 1 && book.orders().size() == 2);
    CHECK(part[0].steps == 4 && part[0].left == 6);
    const auto fills = book.jump(95);
    REQUIRE(fills.size() == 1);
    if (kind == om::Group::Cancel) {
        CHECK(fills[0].steps == 9 && book.held() == 11);
        CHECK(book.orders().empty()); // this fill has ended its order, and the close with it
    } else {
        CHECK(fills[0].steps == 5 && book.held() == 15); // 9 - 4
        REQUIRE(book.orders().size() == 1);
        CHECK(book.orders()[0].terms.key == "close" && book.orders()[0].steps == 1); // 6 - 5
    }
}

// One unit is held long. An order sells two: 1 - 2 = -1. A close at 104 is a
// stop that buys if it is the new position's. One at 90 ends with the old one.
// "A close without an owner meets its lots at its first turn, at the first price
// after its call, whether that price has reached it or not. That is its own
// place: behind the orders sent before it, ahead of those sent behind it, market
// or not." "Behind a bar's closing calculation only market orders trade", so a
// close sent there has its first turn behind that round. In a run fed by prints
// one sent from the hook of an opening "comes behind all market orders of that
// print" (docs/pages/native-engine.md).
enum class Sent { Before, Calculation, Print }; // before the turn's price, or at it
struct Turn {
    const char* name;
    om::Price price;  // of the order that turns
    bool close_first; // sent before that order
    Sent sent;        // when both were sent
    double before;    // a print ahead of the turn's own at 98
    bool works;       // the close is the new position's
};
const Turn turns[] = {
    {"behind a turn at market", {}, false, Sent::Before, 0, true},
    {"before a turn at market", {}, true, Sent::Before, 0, false},
    {"behind a turn right after the calculation", {}, false, Sent::Calculation, 0, true},
    {"before a turn right after the calculation", {}, true, Sent::Calculation, 0, true},
    {"behind a turn sent at the print", {}, false, Sent::Print, 0, true},
    {"before a turn sent at the print", {}, true, Sent::Print, 0, true},
    {"behind a turn at its price", {om::Price::Stop, 99}, false, Sent::Before, 0, true},
    {"before a turn at its price", {om::Price::Stop, 99}, true, Sent::Before, 0, false},
    // 101 does not reach the stop at 99, so the close meets the old lot there.
    {"behind a turn reached later", {om::Price::Stop, 99}, false, Sent::Before, 101, false},
};

void beside_a_turn(const Turn& turn) {
    Book book;
    book.send("lot", om::Side::Buy, 1);
    book.jump(100);
    if (turn.sent == Sent::Calculation) book.start_calculation(98);
    const std::uint64_t print = 1; // the number of the turn's price among the calls
    if (turn.sent == Sent::Print) book.call = print + 1;
    if (turn.close_first) book.send_close({om::Price::Stop, turn.works ? 104. : 90.});
    book.send("turn", om::Side::Sell, 2, turn.price);
    if (!turn.close_first) book.send_close({om::Price::Stop, turn.works ? 104. : 90.});
    if (turn.before) CHECK(book.jump(turn.before).empty());
    const auto traded = turn.sent == Sent::Calculation
        ? book.after_close(om::Machine::as_placed, {}, true)
        : turn.sent == Sent::Print ? book.jump(98, om::Machine::as_placed, {}, print)
                                   : book.jump(98);
    CHECK(traded.size() == 1 && book.held() == -1);
    if (!turn.works) {
        // A stop at 90 would buy at once if it had passed to the short.
        CHECK(book.orders().empty() && book.jump(98).empty() && book.held() == -1);
        return;
    }
    const auto fills = book.jump(105);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].side == om::Side::Buy && fills[0].steps == 1 && fills[0].price == 105);
    CHECK(book.held() == 0 && book.orders().empty());
}

// The turn leaves one unit short at 100, already past a start at 103. Behind the
// turn the trail is that unit's and buys it back one point behind 100, at 101.
// Before the turn it is the long unit's and ends with it.
void trail_beside_a_turn(bool behind) {
    TrailBook book;
    book.send("lot", om::Side::Buy, 1);
    book.jump(100);
    if (!behind) book.send_trail(103);
    book.send("turn", om::Side::Sell, 2);
    if (behind) book.send_trail(103);
    CHECK(book.jump(100).size() == 1 && book.held() == -1);
    CHECK(book.orders().size() == (behind ? 1u : 0u));
    const auto fills = book.jump(101);
    if (!behind) {
        CHECK(fills.empty() && book.held() == -1);
        return;
    }
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "trail" && fills[0].side == om::Side::Buy);
    CHECK(fills[0].steps == 1 && fills[0].price == 101);
    CHECK(book.held() == 0 && book.orders().empty());
}

// The sale ahead of the trail closes the lot held at its call. The trail has not
// met it, waits, and sells the next lot one point behind 107, at 106.
void trail_waits_for_lots() {
    TrailBook book;
    book.send("lot", om::Side::Buy, 1);
    book.jump(100);
    book.send("out", om::Side::Sell, 1);
    book.send_trail(103);
    CHECK(book.jump(100).size() == 1 && book.held() == 0 && book.orders().size() == 1);
    book.send("next", om::Side::Buy, 1);
    CHECK(book.jump(100).size() == 1 && book.held() == 1);
    CHECK(book.jump(107).empty());
    const auto fills = book.jump(106);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "trail" && fills[0].steps == 1 && fills[0].price == 106);
    CHECK(book.held() == 0 && book.orders().empty());
}

// A trail that is a member of a group runs from 103 on. Read back from the state of the book it goes on: its best price
// is 107 then, and it sells one point behind that, at 106. Red before: no price moved it any more.
void a_running_trail_is_read_back() {
    TrailBook book;
    book.send("lot", om::Side::Buy, 1);
    book.jump(100);
    auto terms = book.call_of("trail");
    terms.group = {om::Group::Cancel, "group"};
    book.place_price(std::move(terms), om::Side::Sell, {om::Price::Trail, 103, 1}, 0, om::Scope{}, true);
    CHECK(book.jump(103).empty());
    book.restore(book.state());
    CHECK(book.jump(107).empty());
    const auto fills = book.jump(106);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "trail" && fills[0].steps == 1 && fills[0].price == 106);
}

// It keeps the roster: lot 1 is on it until its last unit has gone.
struct RosterClient final : om::Money {
    std::shared_ptr<om::Openings> roster = openings({1});
    const om::Machine* book = nullptr;
    om::Due booked(const om::Booked& lot, om::Steps) override {
        for (const auto& cut : lot.taken)
            if (!cut.remaining && book->lots()[cut.index].id == "1") roster->numbers.clear();
        return {};
    }
    om::Due look(double, om::Steps) override { return {}; }
};

// The trail of a roster with lot 1, and lot 2 beside it. An order sells lot 1, the
// older one, at 107. That is the best price, and its stop is one point behind it, at
// 106. Nothing of the roster is held there: lot 2 stays. "Its trail then keeps its start
// and its best price, and the next lot comes under it at the trail's next turn"
// (docs/pages/native-engine.md): lot 3 is sold at 106 once it is on the roster.
// expectation corrected: lot 3 stays at 106 -> it is sold there, because the best price
// belongs to the order now, not to an exit of lot 1.
// expectation corrected: the place of its call stays -> that of 107 does, because "the stop of a trail is an
// order of its own, which comes into being where the trail starts" (NativeOrderRules, trail_meets_at_best).
void trail_rests_without_its_lots() {
    RosterClient client;
    TrailBook book(&client);
    client.book = &book;
    for (const char* opening : {"1", "2"}) book.send(opening, om::Side::Buy, 1);
    book.send_trail(103, client.roster);
    CHECK(book.jump(100).size() == 2);
    REQUIRE(book.orders().size() == 1 && book.orders()[0].has_side());
    book.send("out", om::Side::Sell, 1);
    CHECK(book.jump(107).size() == 1 && book.held() == 1);
    REQUIRE(book.orders().size() == 1);
    const auto place = book.orders()[0].place;
    CHECK(book.jump(106).empty() && book.held() == 1);
    REQUIRE(book.orders().size() == 1);
    CHECK(!book.orders()[0].has_side() && book.orders()[0].place == place);
    book.send("3", om::Side::Buy, 1);
    CHECK(book.jump(106).size() == 1 && !book.orders()[0].has_side());
    client.roster->numbers.push_back(3);
    const auto fills = book.jump(106);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "trail" && fills[0].steps == 1 && fills[0].price == 106);
    CHECK(book.held() == 1 && book.orders().empty());
}

// A trail has seen the price at which it loses its last lot. Here that is a trade at once at 109, where no look of the
// trails follows. The stop goes from 106 to 108 and has its new place at once, ahead of what is sent next.
void stop_moves_as_the_last_lot_leaves() {
    RosterClient client;
    TrailBook book(&client);
    client.book = &book;
    book.send("1", om::Side::Buy, 1);
    book.send_trail(103, client.roster);
    CHECK(book.jump(100).size() == 1 && book.jump(107).empty());
    const auto before = book.orders()[0].place;
    book.pass_print(109);
    book.newest_call = 1; // a price is being visited
    om::Order sale;
    sale.terms = book.call_of("out");
    sale.side = om::Side::Sell;
    sale.steps = 1;
    CHECK(book.trade_at_once(std::move(sale), 109).size() == 1 && book.held() == 0);
    book.send("next", om::Side::Buy, 1);
    REQUIRE(book.orders().size() == 2 && !book.orders()[0].has_side());
    CHECK(book.orders()[0].price.level == 109 && book.orders()[0].price.limit == 108);
    const auto place = book.orders()[0].place;
    CHECK(place > before && place < book.orders()[1].place);
    CHECK(book.jump(109).size() == 1);
    CHECK(book.orders().size() == 1 && book.orders()[0].place == place);
}

// Lot 1 takes the best price to 107. Lot 2 opens at 106.50 and comes under the stop as it
// stands, one point behind 107 and not behind 106.50. The print at 106 sells both, in one
// fill.
void one_trail_for_all_lots() {
    TrailBook book(nullptr, .25);
    book.send("1", om::Side::Buy, 1);
    book.send_trail(103);
    CHECK(book.jump(100).size() == 1 && book.jump(107).empty());
    book.send("2", om::Side::Buy, 2);
    CHECK(book.jump(106.5).size() == 1 && book.held() == 3);
    REQUIRE(book.orders().size() == 1);
    CHECK(book.orders()[0].price.level == 107 && book.orders()[0].price.limit == 106);
    const auto fills = book.jump(106);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "trail" && fills[0].steps == 3 && fills[0].taken.size() == 2);
    CHECK(fills[0].price == 106 && book.held() == 0 && book.orders().empty());
}

// The call names a best price from before, 110. That doesn't move the start: 102 is short
// of 103. At 103 the trail starts with the better one of the two, and its stop stands 8
// points behind it, at 110 - 8 = 102. Behind 103 it would stand at 95.
void starts_with_a_named_best_price() {
    TrailBook book;
    book.send("1", om::Side::Buy, 1);
    book.send_trail(103, {}, 8, 110);
    CHECK(book.jump(100).size() == 1 && book.jump(102).empty());
    REQUIRE(book.orders().size() == 1);
    CHECK(!book.orders()[0].trailing());
    CHECK(book.jump(103).empty() && book.orders()[0].trailing() && book.orders()[0].price.level == 110);
    const auto fills = book.jump(102);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].steps == 1 && fills[0].price == 102);
    CHECK(book.held() == 0 && book.orders().empty());
}

// Its client asks for ten units where the trail sells the roster's four, one point behind
// 107. The six that are left wait in its place. Its stop has been met, so it sells them at
// the print at which the next lot opens.
void trail_waits_with_what_is_left() {
    TrailBook book;
    book.send("1", om::Side::Buy, 4);
    book.send_trail(103, openings({1, 2}));
    CHECK(book.jump(100).size() == 1 && book.jump(107).empty());
    REQUIRE(book.orders().size() == 1);
    const auto place = book.orders()[0].place;
    const auto part = book.jump(106, [](const om::Order& order, double, double price, const auto& first,
                                        const auto& take, std::size_t) {
        take(10, price, first, order.terms.highest, {});
    });
    REQUIRE(part.size() == 1);
    CHECK(part[0].steps == 4 && part[0].left == 6 && part[0].price == 106);
    REQUIRE(book.orders().size() == 1);
    CHECK(!book.orders()[0].has_side() && book.orders()[0].steps == 6 && book.orders()[0].place == place);
    book.send("2", om::Side::Buy, 8);
    const auto rest = book.jump(108);
    REQUIRE(rest.size() == 2);
    CHECK(rest[1].terms.key == "trail" && rest[1].steps == 6 && rest[1].left == 0 && rest[1].price == 108);
    CHECK(book.held() == 2 && book.orders().empty());
}

// Each of the 400 lots has an exit, and 100 stops are sent behind them. At the price where
// they meet the lots the exits are gone over once for all of them, to see who is ahead.
// After that nobody has a lot left to ask about. A test always has its assertions, but
// only a library that has them too counts this. The call for the exits goes over the lots
// as well, and so shows whether this library does.
void lots_are_gone_over_once() {
    using pineforge::order_action::TradeWork;
    constexpr std::size_t held = 400;
    TrailBook book;
    const auto gone_over = [](const auto& step) {
        TradeWork work;
        auto* const before = std::exchange(TradeWork::active, &work);
        step();
        TradeWork::active = before;
        return work.asked;
    };
    for (std::size_t i = 0; i < held; ++i) book.send(std::to_string(i).c_str(), om::Side::Buy, 1);
    book.jump(100);
    const bool counts = gone_over([&] {
        book.protect({book.call_of("exit"), {}, pineforge::QuantityIntent::all(), {{om::Price::Limit, 200}}});
    }) > 0;
    for (int i = 0; i < 100; ++i)
        book.place_price(book.call_of("stop"), om::Side::Sell, {om::Price::Stop, 95}, 0, om::Scope{}, true);
    CHECK(gone_over([&] { book.jump(101); }) == (counts ? held : 0));
    CHECK(std::all_of(book.orders().begin(), book.orders().end(),
                      [](const om::Order& stop) { return stop.has_side(); }));
    CHECK(gone_over([&] { book.jump(101); }) == 0);
}

// Two orders name one number and two name the next, and 100 has reached all four.
// The first batch trades whole, its market order and then its limit, and only then
// has the second one its turn: also behind a calculation where every order can trade.
// If the market orders have ranks, the batch of the lower one goes first, and the
// limit keeps its place behind its own market order. Of the four units only the
// limit's goes the other way: 1 + 1 + 1 - 1 = 2.
void two_batches_at_one_price(double side, bool calculated, bool ranked) {
    Book book;
    const auto with = side > 0 ? om::Side::Buy : om::Side::Sell;
    const auto against = side > 0 ? om::Side::Sell : om::Side::Buy;
    const auto send = [&](const char* key, std::uint64_t batch, om::Side way, om::Price price,
                          std::uint64_t rank = 0) {
        om::Instruction terms{key, key};
        terms.batch = batch;
        terms.rank = {rank, rank};
        book.place(book.quote(std::move(terms), way, 1, price));
    };
    send("limit", 1, against, {om::Price::Limit, 100});
    send("first", 1, with, {}, ranked ? 1 : 0);
    send("second", 2, with, {});
    send("stop", 2, with, {om::Price::Stop, 100});
    const auto fills = calculated ? book.after_close() : book.jump(100);
    std::string traded;
    for (const auto& fill : fills) traded += fill.terms.key + " ";
    CHECK(traded == (ranked ? "second stop first limit " : "first limit second stop "));
    CHECK(book.held() == 2 * side && book.orders().empty());
}

// A program opens one unit and turns it at market. Its stop at 96 has met the
// first unit and ends with it. As the short's it would buy at once: the price
// is never below 100. A short program runs as the mirror image.
struct Program : Host {
    explicit Program(double way) : side(way) {}
    double side;
    no::RequestHandle lot, turn, stop;
    unsigned slippage = 0; // in ticks
    bool after_fills = false; // calculates behind each fill as well

    double at(double offset) const { return 100 + side * offset; }
    no::RequestHandle send(no::Request request, double offset) {
        request.trigger = no::Stop{at(offset)};
        return put(*this, request);
    }
    // A close on a roster takes all that is held of it.
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::BindCohort>(facts.definition->request.owner))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
    void send_stop() { stop = send(flat("stop"), -4); }
    void send_turn() { turn = put(*this, tx(-2 * side, "turn")); }
    // Each bar runs from its open to its close. The last can turn back on the way, or the one that
    // has so many behind it.
    void over(const std::vector<std::pair<double, double>>& path, NativeCloseExecution closing,
              std::optional<double> dip = {}, std::size_t behind = 0) {
        auto setup = spec("close-at-price");
        setup.close_execution = closing;
        setup.slippage_ticks = slippage;
        if (after_fills) setup.calculation = NativeCalculationTrigger::BarCloseAndFills;
        REQUIRE(configure_native(setup).status == NativeSetupStatus::Applied);
        std::vector<Bar> bars;
        for (const auto& [open, close] : path) {
            const double from = at(open), to = at(close);
            bars.push_back({from, std::max(from, to), std::min(from, to), to, 1,
                            T + int64_t(bars.size()) * 60000});
        }
        if (dip) {
            auto& bar = bars[bars.size() - 1 - behind];
            bar.high = std::max(bar.high, at(*dip));
            bar.low = std::min(bar.low, at(*dip));
        }
        run(bars.data(), int(bars.size()));
        completed(*this);
    }
    // The stop has met the unit and ends with it. The turn leaves that many units.
    std::vector<no::ExecutionAppliedEvent> check(double left = -1) {
        const auto fills = events<no::ExecutionAppliedEvent>(*this);
        REQUIRE(fills.size() == 2);
        CHECK(fills[0].handle() == lot && fills[1].handle() == turn);
        near(fills[1].closed_units, 1);
        near(fills[1].opened_units, left * side);
        const auto bound = events<no::CloseBoundEvent>(*this);
        REQUIRE(bound.size() == 1);
        CHECK(bound[0].definition->handle == stop && bound[0].ordinal < fills[1].ordinal);
        CHECK(bound[0].side == (side > 0 ? no::Side::Long : no::Side::Short));
        const auto gone = events<no::CancelledEvent>(*this);
        REQUIRE(gone.size() == 1);
        CHECK(gone[0].handle() == stop && gone[0].reason == no::CancelReason::OwnerGone);
        near(physical_position().signed_units, left * side);
        return fills;
    }
    // The turn leaves one unit on the other side. The trail is that unit's.
    void check_trail(double price) {
        const auto fills = events<no::ExecutionAppliedEvent>(*this);
        REQUIRE(fills.size() == 3);
        CHECK(fills[0].handle() == lot && fills[1].handle() == turn && fills[2].handle() == stop);
        near(fills[2].resolved_price, price);
        near(fills[2].closed_units, 1);
        const auto bound = events<no::CloseBoundEvent>(*this);
        REQUIRE(bound.size() == 1);
        CHECK(bound[0].definition->handle == stop && bound[0].ordinal > fills[1].ordinal);
        CHECK(bound[0].side == (side > 0 ? no::Side::Short : no::Side::Long));
        CHECK(events<no::CancelledEvent>(*this).empty());
        near(physical_position().signed_units, 0);
    }
    // One lot is sold at 102. The next is bought at 108, and the trail sells it.
    void check_second_lot(double price) {
        const auto fills = events<no::ExecutionAppliedEvent>(*this);
        REQUIRE(fills.size() == 4);
        CHECK(fills[0].handle() == lot && fills[1].handle() == turn && fills[3].handle() == stop);
        near(fills[1].resolved_price, at(2));
        near(fills[2].resolved_price, at(8));
        near(fills[3].resolved_price, at(price));
        near(physical_position().signed_units, 0);
    }
    // It starts at a price and sells two points behind the best one since.
    no::Request trail(double start) const {
        auto close = flat("trail");
        close.trigger = no::Trail{2, at(start)};
        return close;
    }
    // All that is held of a roster, five points behind.
    no::Request roster_trail(const no::CohortHandle& roster, double start) const {
        auto close = flat("trail");
        close.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt};
        close.owner = no::BindCohort{roster};
        close.trigger = no::Trail{5, at(start)};
        return close;
    }
    void check_best(const std::optional<NativeTrailState>& state, double best) const {
        REQUIRE(state && state->activated);
        near(state->best_price, at(best));
        near(state->current_level, at(best - 2));
    }

    int64_t now = T;
    uint64_t prints = 0;
    void print(double offset) { REQUIRE(stream_push_tick({now++, ++prints, at(offset), 1})); }
    // A run on ticks. One unit is held at 100, the last price. It can be the first of a
    // roster: its order joins while it works, for one that has ended is refused.
    void hold_on_ticks(NativeCloseExecution closing, no::CohortHandle* roster = nullptr) {
        auto setup = spec("close-at-price");
        setup.close_execution = closing;
        setup.slippage_ticks = slippage;
        REQUIRE(configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar warmup{100, 100, 100, 100, 1, T - 60000};
        REQUIRE(stream_begin(&warmup, 1, "1", "1"));
        print(0);
        lot = put(*this, tx(side, "lot"));
        if (roster) {
            *roster = cohort_open();
            cohort_add(*roster, lot);
        }
        print(0);
        REQUIRE(physical_position().signed_units == side);
    }
    void end_ticks() {
        REQUIRE(stream_end(false));
        CHECK(last_error().empty());
    }
};

// The unit is bought at 102 on the way to 106, and the notice of that fill sends
// the two others. No market order trades on the way, so the stop meets the unit
// held there, and the turn trades at the next opening.
void sent_on_the_way(double side, bool behind) {
    Program p(side);
    p.calculation = [&](Host& h) { if (h.calculations == 1) p.lot = p.send(tx(side, "lot"), 2); };
    p.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.lot) return;
        if (behind) p.send_turn();
        p.send_stop();
        if (!behind) p.send_turn();
    };
    p.over({{0, 0}, {0, 6}, {6, 6}}, NativeCloseExecution::NextEligiblePoint);
    const auto fills = p.check();
    near(fills[0].resolved_price, p.at(2));
    near(fills[1].resolved_price, p.at(6));
    CHECK(fills[1].interval_index() == fills[0].interval_index() + 1);
}

// The unit is bought at 102 on the way to 104, and the notice of that fill sends a sale at
// 103 and a trail. The way has passed the trail's start at 101 already. Still the trail
// "meets its lots at its first turn, at the first price after its call, whether that price
// has reached it or not" (docs/pages/native-engine.md). So it ends with the unit, and a
// calculation behind the sale finds no trail to replace. A sale of two units leaves one on
// the other side: as that unit's the trail would start at 101 on the way to 96 and buy at 98.
void trail_sent_past_its_start(double side, double sold, bool calculates) {
    Program p(side);
    p.after_fills = calculates;
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) p.lot = p.send(tx(side, "lot"), 2);
        if (calculates && h.calculations == 3)
            CHECK(h.replace(p.stop, p.trail(1)).status == no::ReplaceStatus::NotWorking);
    };
    p.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.lot) return;
        auto sale = tx(-sold * side, "sale");
        sale.trigger = no::Limit{p.at(3)};
        p.turn = put(p, sale);
        p.stop = put(p, p.trail(1));
    };
    p.over({{0, 0}, {0, 4}, {4, -4}, {-4, 4}}, NativeCloseExecution::NextEligiblePoint);
    const auto fills = p.check(1 - sold);
    near(fills[0].resolved_price, p.at(2));
    near(fills[1].resolved_price, p.at(3));
}

// Two units are held at 100, and the stop of a trail is met there. "In every round a program's
// orders go one at a time: of those that can trade there, the one that was sent first"
// (docs/pages/native-engine.md). So the trail closes both units before the order behind it has
// its turn. A stop at 97 has "nothing held at that turn" and "ends with `NoEffectEvent`". One
// more unit is bought behind the trail and stays. A trail without a distance has its stop at
// its best price, and the way that leaves for 96 meets it. One that knows 105 from before has
// its stop two points behind that, at 103, and the opening print meets it.
struct MetAtOnce {
    const char* name;
    int unit; // the notice of its fill sends the trail; 0: the calculation that buys the second
    double behind;
    std::optional<double> best; // known from before
};
const MetAtOnce met_at_once[] = {
    {"a running trail", 1, 0, {}},
    {"a trail that starts there", 2, 0, {}},
    {"a trail with a best price from before", 0, 2, 5.},
};

void trail_closes_in_its_turn(double side, const MetAtOnce& row, bool opens) {
    Program p(side);
    no::RequestHandle second, behind;
    const auto send_trail = [&] {
        no::Trail trail{row.behind};
        if (row.best) trail.best_seed = p.at(*row.best);
        auto close = flat("trail");
        close.trigger = trail;
        p.stop = put(p, close);
    };
    const auto send_behind = [&] {
        auto next = opens ? tx(side, "behind") : flat("behind");
        if (opens) next.trigger = no::Limit{p.at(20)};
        else next.trigger = no::Stop{p.at(-3)};
        behind = put(p, next);
    };
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) p.lot = put(p, tx(side, "first"));
        if (h.calculations != 2) return;
        second = put(p, tx(side, "second"));
        if (row.unit) return;
        send_trail();
        send_behind();
    };
    p.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        const int unit = fill.handle() == p.lot ? 1 : fill.handle() == second ? 2 : 0;
        if (!unit || !row.unit) return;
        if (unit == row.unit) send_trail();
        if (unit == 2) send_behind();
    };
    p.over({{0, 0}, {0, 0}, {0, 6}}, NativeCloseExecution::NextEligiblePoint, -4);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == (opens ? 4u : 3u));
    CHECK(fills[2].handle() == p.stop);
    near(fills[2].closed_units, 2);
    near(fills[2].resolved_price, 100);
    if (opens) {
        CHECK(fills[3].handle() == behind);
        near(fills[3].resolved_price, 100);
    }
    const auto ended = events<no::NoEffectEvent>(p);
    REQUIRE(ended.size() == (opens ? 0u : 1u));
    if (!opens) CHECK(ended[0].handle() == behind && ended[0].ordinal > fills[2].ordinal);
    const auto bound = events<no::CloseBoundEvent>(p);
    CHECK(bound.size() == 1 && bound[0].definition->handle == p.stop);
    CHECK(events<no::CancelledEvent>(p).empty());
    near(p.physical_position().signed_units, opens ? side : 0);
}

// The same on the way. A limit buys the first unit of a roster at 98. The roster's trail meets
// it there and starts, and the way goes on to 96. So the trail sells it before the limit that
// was sent behind it buys at 98, too.
void roster_trail_closes_in_its_turn(double side) {
    Program p(side);
    const auto limit = [&](const char* label) {
        auto request = tx(side, label);
        request.trigger = no::Limit{p.at(-2)};
        return put(p, request);
    };
    no::RequestHandle behind;
    p.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        p.lot = limit("first");
        const auto roster = h.cohort_open();
        h.cohort_add(roster, p.lot);
        auto close = p.roster_trail(roster, 0);
        close.trigger = no::Trail{0};
        p.stop = put(p, close);
        behind = limit("behind");
    };
    p.over({{0, 0}, {0, -4}}, NativeCloseExecution::NextEligiblePoint);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].handle() == p.lot && fills[1].handle() == p.stop && fills[2].handle() == behind);
    for (const auto& fill : fills) near(fill.resolved_price, p.at(-2));
    near(p.physical_position().signed_units, side);
}

// The stop is sent with nothing held, and an order that opens still waits at 150.
// The next opening is its first turn: "With nothing held at that turn it ends with
// `NoEffectEvent`, whatever opens behind it" (docs/pages/native-engine.md). So the
// unit and the turn that the next calculation sends trade without it.
// expectation corrected: bound to the unit and gone with it -> no effect before the
// unit is bought, because the stop waited for an opening before.
void ends_at_its_first_turn(double side, NativeCloseExecution closing) {
    Program p(side);
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p.send_stop();
            p.send(tx(side, "far"), 50);
        }
        if (h.calculations != 2) return;
        p.lot = put(p, tx(side, "lot"));
        p.send_turn();
    };
    p.over({{0, 0}, {0, 0}, {0, 0}}, closing);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == p.lot && fills[1].handle() == p.turn);
    const auto ended = events<no::NoEffectEvent>(p);
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].handle() == p.stop && ended[0].ordinal < fills[0].ordinal);
    CHECK(events<no::CloseBoundEvent>(p).empty() && events<no::CancelledEvent>(p).empty());
    near(p.physical_position().signed_units, -side);
}

// A run on ticks looks at each order in its own place after a calculation, so
// a stop sent there before the turn is the old unit's.
void sent_in_a_tick_run(double side) {
    Program p(side);
    p.hold_on_ticks(NativeCloseExecution::AfterCalculation);
    p.calculation = [&](Host&) {
        if (p.stop.incarnation) return;
        p.send_stop();
        p.send_turn();
    };
    // The next minute's first print ends this bar and calls the calculation.
    p.now = T + 60000;
    p.print(0);
    p.end_ticks();
    p.check();
}

// The long unit held at 100 has reached the trail's start at 99 where the trail
// is sent. The turn trades one print later. Sent behind it, the trail is the
// short unit's: 98 is the best price, 99 the level one point behind it, and the
// print at 99.5 is past that. Sent first, it ends with the unit the turn closes.
void trail_beside_a_turn_on_ticks(double side, bool behind, std::optional<double> start) {
    Program p(side);
    p.hold_on_ticks(NativeCloseExecution::AfterCalculation);
    auto close = flat("trail");
    close.trigger = no::Trail{1, start};
    if (behind) p.send_turn();
    p.stop = put(p, close);
    if (!behind) p.send_turn();
    for (const double offset : {0., -2., -.5}) p.print(offset);
    p.end_ticks();
    if (behind) p.check_trail(p.at(-.5));
    else p.check();
}

// A trail counts from the first price after its call. This one is sent at 107,
// and that price counts for nothing. The next one is past its start at 103, so it
// is the best price, and none reaches the level two points behind it.
enum class Closes { All, Lot, Roster, Child, Units }; // what the trail closes
struct Look {
    const char* name;
    Closes what;
    NativeCloseExecution closing;
    double next, dip; // the next bar opens and closes at one, by way of the other
    int entry;        // the calculation that sends the unit's order; the second sends the trail
};
const auto at_open = NativeCloseExecution::NextEligiblePoint;
const auto at_close = NativeCloseExecution::AfterCalculation;
const Look looks[] = {
    {"a lower opening", Closes::All, at_open, 4, 4, 1},
    {"a lower opening, one lot", Closes::Lot, at_open, 4, 4, 1},
    {"a lower opening, a roster", Closes::Roster, at_open, 4, 4, 1},
    {"a dip on the way", Closes::All, at_open, 6, 4.5, 1},
    {"right after a calculation", Closes::All, at_close, 4, 4, 1},
    {"right after a calculation, one lot", Closes::Lot, at_close, 4, 4, 1},
    // The unit is bought at 107 too, right after the calculation that sends both.
    {"right after its own entry", Closes::All, at_close, 4, 4, 2},
    {"right after its own entry, a roster", Closes::Roster, at_close, 4, 4, 2},
    {"right after its own entry, a child", Closes::Child, at_close, 4, 4, 2},
};

void trail_counts_after_its_call(double side, const Look& look) {
    Program p(side);
    no::CohortHandle roster{};
    std::optional<NativeTrailState> state;
    p.calculation = [&](Host& h) {
        if (h.calculations == look.entry) {
            p.lot = put(p, tx(side, "lot"));
            roster = h.cohort_open();
            h.cohort_add(roster, p.lot);
        }
        if (h.calculations == 2) {
            auto close = p.trail(3);
            if (look.what == Closes::Lot) close.owner = no::BindOpening{p.lot, h.cycle()};
            if (look.what == Closes::Child) close.owner = no::WaitForApplied{p.lot};
            if (look.what == Closes::Roster) {
                close.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt};
                close.owner = no::BindCohort{roster};
            }
            p.stop = put(p, close);
        }
        if (h.calculations == 3) state = h.trail_state(p.stop);
    };
    p.over({{0, 0}, {0, 7}, {look.next, look.next}}, look.closing, look.dip);
    p.check_best(state, look.next);
    CHECK(events<no::ExecutionAppliedEvent>(p).size() == 1);
    near(p.physical_position().signed_units, side);
}

// A price starts a trail, and what a purchase is booked at is none. The bar opens
// at 109.99, below the trail's start at 110. The second lot is booked at 110, one
// tick of slippage above that. The trail has not started, so the fall to 105 sells
// nothing.
void slippage_starts_no_trail(double side) {
    Program p(side);
    p.slippage = 1;
    std::optional<NativeTrailState> state;
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) p.lot = put(p, tx(side, "first"));
        if (h.calculations == 2) {
            p.stop = put(p, p.trail(10));
            put(p, tx(side, "second"));
        }
        if (h.calculations == 3) state = h.trail_state(p.stop);
    };
    p.over({{0, 0}, {0, 9}, {9.99, 5}}, at_open);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 2);
    near(fills[1].resolved_price, p.at(10));
    CHECK(state && !state->activated);
    near(p.physical_position().signed_units, 2 * side);
}

// The same on ticks. 104 is the best price, and 101.5 the first past the level
// at 102: it sells there.
void trail_counts_after_its_call_on_ticks(double side) {
    Program p(side);
    p.hold_on_ticks(NativeCloseExecution::NextEligiblePoint);
    p.print(7);
    p.stop = put(p, p.trail(3));
    const auto sent = p.trail_state(p.stop);
    CHECK(sent && !sent->activated);
    p.print(4);
    p.check_best(p.trail_state(p.stop), 4);
    p.print(1.5);
    p.end_ticks();
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == p.stop);
    near(fills[1].resolved_price, p.at(1.5));
    near(p.physical_position().signed_units, 0);
}

// The same for a trail that is replaced with its state kept. Its best price is
// 105. Another order sells half a unit at 110, and the notice of that fill moves
// the trail. It has run since 105, so it has seen that print, and the first price
// after the call, 106, is past the level at 108.
// expectation corrected: best price 105 and sold at 103.5 -> 110 and 106, because
// the option "carries the predecessor's live trigger state" (native_order.hpp), and
// "best_price is the best print since the start" (native_host.hpp). These are the
// numbers of version 1.16.0.
void moved_trail_counts_after_its_call_on_ticks(double side) {
    Program p(side);
    p.hold_on_ticks(NativeCloseExecution::NextEligiblePoint);
    p.stop = put(p, p.trail(3));
    p.print(5);
    p.check_best(p.trail_state(p.stop), 5);
    p.turn = put(p, reduce(.5, "half"));
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.turn) return;
        no::ReplaceOptions options;
        options.retain_trigger_state = true;
        const auto result = h.replace(p.stop, p.trail(4), options);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        p.stop = *result.successor;
    };
    p.print(10);
    p.check_best(p.trail_state(p.stop), 10);
    p.print(6);
    p.end_ticks();
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == p.turn && fills[2].handle() == p.stop);
    near(fills[1].resolved_price, p.at(10));
    near(fills[2].resolved_price, p.at(6));
    near(p.physical_position().signed_units, 0);
}

// What the notice of a fill does with the trail.
enum class Moved { Not, Kept, KeptHandle, Nearer, Plain, Anew };
struct Move { const char* name; Moved how; };
const Move moves[] = {
    {"left alone", Moved::Not},
    {"moved with its state", Moved::Kept},
    {"moved with its state and its handle", Moved::KeptHandle},
    {"moved nearer with its state", Moved::Nearer},
    {"moved", Moved::Plain},
    {"sent anew", Moved::Anew},
};
bool keeps(Moved how) { return how != Moved::Plain && how != Moved::Anew; }
double distance(Moved how) { return how == Moved::Nearer ? 3 : 4; }

no::RequestHandle move_trail(Host& h, const no::RequestHandle& trail, const no::Request& request, Moved how) {
    if (how == Moved::Not) return trail;
    if (how == Moved::Anew) {
        REQUIRE(h.cancel(trail).status == no::CancelStatus::Cancelled);
        return put(h, request);
    }
    no::ReplaceOptions options;
    options.retain_trigger_state = keeps(how);
    options.keep_handle = how == Moved::KeptHandle;
    const auto result = h.replace(trail, request, options);
    REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
    return *result.successor;
}

// The trail and the row of its request say the same: it waits, or this is its best price
// and its stop that many points behind.
void check_told(const Program& p, std::optional<double> best, double behind) {
    const auto state = p.trail_state(p.stop);
    const auto row = p.native_working_request(p.stop);
    REQUIRE(state && row);
    const auto* track = std::get_if<no::TrailTrack>(&row->trigger_state);
    CHECK(state->activated == best.has_value() && (track != nullptr) == best.has_value());
    if (!best || !track) return;
    near(state->best_price, p.at(*best));
    near(state->current_level, p.at(*best - behind));
    near(track->best, p.at(*best));
}

// "best_price is the best print since the start" (native_host.hpp). In a run fed by
// prints the program stands at the print of the fill, whatever price the other order
// gets there. A trail that runs has seen it, so the notice tells it, and a replacement
// "carries the predecessor's live trigger state" (native_order.hpp). A trail that
// starts at that very print has its turn by the time of its call. Behind the other
// order it still waits when the program hears of the fill, and so does the state that
// is kept. Two units are held at 100, and the trail sells one of them four points
// behind its best price. The fill comes at 110, and 106, 103.5 and 95 follow. Four
// points behind 110, or three, the print at 106 sells. A trail that waits behind the
// fill has its best price at 106 and its stop at 102, or at 103. 95 is past both. A
// stop is booked five hundredths beyond its print. Orders of one batch "have their turn
// together" and "The program hears of their fills after the last one"
// (docs/pages/native-engine.md), so a trail in the limit's batch has had its turn by then,
// whichever of the two was sent first, and also if 110 itself is its start or its first price.
// No later print comes back to that start, so a trail that begins anew behind the fill sells
// nothing.
struct Standing {
    const char* name;            // the other order
    bool buys;                   // a stop that buys a third unit, else a limit that sells the first
    double price;                // its own, and it trades there
    bool ahead;                  // sent before the trail
    std::optional<double> start; // the trail's
    std::vector<double> prints;  // before the one at 110
    bool runs;                   // the trail, when the program hears of the fill
    std::uint64_t batch = 0;     // the number that both name
};
const Standing standings[] = {
    {"a limit", false, 10, false, {}, {4}, true},
    {"a stop sent before it", true, 10, true, {}, {4}, true},
    {"a limit that the print jumps over", false, 8, false, {}, {4, 7}, true},
    {"a limit sent after it, at its first price", false, 10, false, {}, {}, true},
    {"a limit sent before it, at its first price", false, 10, true, {}, {}, false},
    {"a limit sent before it, at its start", false, 10, true, 5, {4}, false},
    {"a stop sent before it, at its first price", true, 10, true, {}, {}, false},
    {"a stop sent before it, at its start", true, 10, true, 5, {4}, false},
    {"a limit of its batch, at its start", false, 10, true, 5, {4}, true, 1},
    {"a limit of its batch sent after it, at its start", false, 10, false, 5, {4}, true, 1},
    {"a limit of its batch, its start at that price", false, 10, true, 10, {4}, true, 1},
    {"a limit of its batch sent after it, its start at that price", false, 10, false, 10, {4}, true, 1},
    {"a limit of its batch, its start and its first price", false, 10, true, 10, {}, true, 1},
    {"a limit of its batch, at its first price", false, 10, true, {}, {}, true, 1},
    {"a limit of its batch sent after it, at its first price", false, 10, false, {}, {}, true, 1},
};

void trail_has_seen_the_print(double side, const Standing& row, Moved how, Closes what) {
    Program p(side);
    p.slippage = 5;
    p.hold_on_ticks(at_open);
    const auto second = put(p, tx(side, "second"));
    const auto roster = p.cohort_open();
    p.cohort_add(roster, second);
    p.print(0);
    const auto trail = [&](double behind) {
        auto close = what == Closes::Units ? tx(-side, "trail") : reduce(1, "trail");
        if (what == Closes::Lot) close.owner = no::BindOpening{second, p.cycle()};
        if (what == Closes::Roster) {
            close.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt};
            close.owner = no::BindCohort{roster};
        }
        no::Trail ride{behind, std::nullopt};
        if (row.start) ride.arm_price = p.at(*row.start);
        close.trigger = ride;
        close.batch = row.batch;
        return close;
    };
    const auto send_other = [&] {
        auto other = row.buys ? tx(side, "other") : reduce(1, "other");
        other.batch = row.batch;
        if (row.buys) other.trigger = no::Stop{p.at(row.price)};
        else other.trigger = no::Limit{p.at(row.price)};
        p.turn = put(p, other);
    };
    if (row.ahead) send_other();
    p.stop = put(p, trail(4));
    if (!row.ahead) send_other();
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.turn) return;
        const std::optional<double> print = 10, waits;
        check_told(p, row.runs ? print : waits, 4);
        p.stop = move_trail(h, p.stop, trail(distance(how)), how);
        check_told(p, row.runs && keeps(how) ? print : waits, distance(how));
    };
    for (const double offset : row.prints) p.print(offset);
    for (const double offset : {10., 6., 3.5, -5.}) p.print(offset);
    p.end_ticks();
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    const bool holds_110 = how == Moved::Not || (row.runs && keeps(how));
    const bool sells = holds_110 || row.start != 10.;
    REQUIRE(fills.size() == (sells ? 4u : 3u));
    CHECK(fills[2].handle() == p.turn);
    near(fills[2].resolved_price, p.at(row.buys ? row.price + .05 : row.price));
    if (!sells) return;
    CHECK(fills[3].handle() == p.stop);
    near(fills[3].resolved_price, p.at((holds_110 ? 6 : -5) - .05));
}

// On a bar's way it is the price at which the other order trades, before its slippage.
// The trail starts where the bar opens, at 100, and the price rises to 110. The order
// trades at 108 on the way, so the notice tells 108 and 108 - 4 = 104. The next bar
// falls from 110, and the trail sells at 110 - 4 = 106, or at 107 three points behind,
// less five hundredths. In one batch the two say the same if 108 itself is the trail's
// start, whichever was sent first. A trail that begins anew at 108 starts at the bar's next
// corner, 110. If the bar opens at 110, the limit stands there, and the trail names no start:
// that is its first price, and the notice tells 110 and 110 - 4 = 106.
void trail_has_seen_the_way(double side, bool buys, Moved how, bool one_batch = false, bool ahead = false,
                            bool opening = false) {
    Program p(side);
    p.slippage = 5;
    const double met = opening ? 10 : 8;
    const auto trail = [&](double behind) {
        auto close = reduce(1, "trail");
        no::Trail ride{behind, std::nullopt};
        if (one_batch && !opening) ride.arm_price = p.at(met);
        close.trigger = ride;
        close.batch = one_batch;
        return close;
    };
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) p.lot = put(p, tx(2 * side, "lots"));
        if (h.calculations != 2) return;
        if (!ahead) p.stop = put(p, trail(4));
        auto other = buys ? tx(side, "other") : reduce(1, "other");
        if (buys) other.trigger = no::Stop{p.at(met)};
        else other.trigger = no::Limit{p.at(met)};
        other.batch = one_batch;
        p.turn = put(p, other);
        if (ahead) p.stop = put(p, trail(4));
    };
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.turn) return;
        check_told(p, met, 4);
        p.stop = move_trail(h, p.stop, trail(distance(how)), how);
        if (keeps(how)) check_told(p, met, distance(how));
        else check_told(p, {}, 4);
    };
    p.over({{0, 0}, {0, 0}, {opening ? 10. : 0., 10}, {10, 0}}, at_open);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == p.turn && fills[2].handle() == p.stop);
    near(fills[1].resolved_price, p.at(buys ? met + .05 : met));
    near(fills[2].resolved_price, p.at(10 - distance(how) - .05));
}

// Two limits trade on one way, at 104 and at 108. Each notice tells the best price up to its
// own fill, so the second one says 108, not 104. The next bar falls from 110, and the trail
// sells four points behind it.
void trail_has_seen_two_fills_on_the_way(double side) {
    Program p(side);
    const std::vector<double> prices{4, 8};
    std::vector<no::RequestHandle> limits;
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) p.lot = put(p, tx(3 * side, "lots"));
        if (h.calculations != 2) return;
        auto close = reduce(1, "trail");
        close.trigger = no::Trail{4, std::nullopt};
        p.stop = put(p, close);
        for (const double price : prices) {
            auto other = reduce(1, "other");
            other.trigger = no::Limit{p.at(price)};
            limits.push_back(put(p, other));
        }
    };
    std::size_t told = 0;
    p.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        if (told == limits.size()) return; // the lots and the trail
        REQUIRE(fill.handle() == limits[told]);
        check_told(p, prices[told++], 4);
    };
    p.over({{0, 0}, {0, 0}, {0, 10}, {10, 0}}, at_open);
    CHECK(told == 2);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 4 && fills[3].handle() == p.stop);
    for (std::size_t i = 0; i < 2; ++i) near(fills[i + 1].resolved_price, p.at(prices[i]));
    near(fills[3].resolved_price, p.at(6));
}

// The program takes the only lot of a roster off it, or sells that lot at once, in the
// notice of a purchase at 110. The trail has seen that price as well. With nothing of
// the roster held it "keeps its start and its best price, and the next lot comes under
// it at the trail's next turn" (docs/pages/native-engine.md). So the next lot, bought at
// 108, is sold five points behind 110, at 105, and not behind 108.
void last_lot_leaves_in_a_notice(double side, bool sold) {
    Program p(side);
    no::CohortHandle roster{};
    p.hold_on_ticks(at_open, &roster);
    p.stop = put(p, p.roster_trail(roster, 4));
    p.print(4);
    p.turn = put(p, tx(side, "other"));
    no::RequestHandle next;
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.turn) return;
        if (sold) {
            auto sale = reduce(1, "sale");
            sale.owner = no::BindOpening{p.lot, h.cycle()};
            apply(h, put(h, sale));
        } else {
            h.cohort_remove(roster, p.lot);
        }
        check_told(p, 10, 5);
        next = put(h, tx(side, "next"));
        h.cohort_add(roster, next);
    };
    for (const double offset : {10., 8., 8., 5.}) p.print(offset);
    p.end_ticks();
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == (sold ? 5u : 4u));
    CHECK(fills[fills.size() - 2].handle() == next && fills.back().handle() == p.stop);
    near(fills[fills.size() - 2].resolved_price, p.at(8));
    near(fills.back().resolved_price, p.at(5));
    near(p.physical_position().signed_units, sold ? side : 2 * side);
}

// A trail has started at 103 and seen 110. It is replaced with its state kept, and its
// successor waits for a purchase at 107. "A child is an order from its entry's opening on,
// wherever it was sent" (docs/pages/native-engine.md), so before that no price moves it. Two
// other purchases trade at 112 and at 109. Each notice still tells 110 and the stop at 105, and
// one more replacement there takes 110 along. So behind its entry the trail stands at 105, and
// the print at 104.5 sells. Version 1.16.0 tells 110 in both notices, too. With all sides
// turned the best price is 90 and the stop stands above it, at 95. 1.16.0 tells 85.
// A trail that waits for an order which only closes has no stop.
void kept_trail_waits_for_its_entry(double side) {
    Program p(side);
    p.hold_on_ticks(at_open);
    auto trail = reduce(1, "trail");
    trail.trigger = no::Trail{5, p.at(3)};
    p.stop = put(p, trail);
    p.print(10);
    auto sale = reduce(1, "sale");
    sale.trigger = no::Limit{p.at(20)};
    trail.owner = no::WaitForApplied{put(p, sale)};
    p.stop = move_trail(p, p.stop, trail, Moved::Kept);
    const auto behind_sale = p.trail_state(p.stop);
    REQUIRE(behind_sale);
    near(behind_sale->best_price, p.at(10));
    CHECK(std::isnan(behind_sale->current_level));
    auto buy = tx(side, "entry");
    buy.trigger = no::Limit{p.at(7)};
    const auto entry = put(p, buy);
    trail.owner = no::WaitForApplied{entry};
    p.stop = move_trail(p, p.stop, trail, Moved::Kept);
    unsigned notices = 0;
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.turn) return;
        ++notices;
        check_told(p, 10, 5);
        p.stop = move_trail(h, p.stop, trail, Moved::Kept);
        check_told(p, 10, 5);
    };
    for (const double offset : {12., 9.}) {
        p.turn = put(p, tx(side, "other"));
        p.print(offset);
        check_told(p, 10, 5);
    }
    CHECK(notices == 2);
    for (const double offset : {7., 4.5}) p.print(offset);
    p.end_ticks();
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 5);
    CHECK(fills[3].handle() == entry && fills[4].handle() == p.stop);
    near(fills[3].resolved_price, p.at(7));
    near(fills[4].resolved_price, p.at(4.5));
    near(p.physical_position().signed_units, 3 * side);
}

// "A trail that starts at that very price has its turn by the time of its call"
// (docs/pages/native-engine.md). The limit was sent before the trail and trades where the
// trail starts. So a program reads the fill, then the order that it sends in the notice,
// and then the start. Among prints the way from 104 to 110 passes the start at 105. No
// order trades between two prints, so the trail has its turn at 110, behind the limit.
// Version 1.16.0 records the same.
void starts_behind_a_fill(double side, bool on_the_way) {
    Program p(side);
    const auto send = [&] {
        auto other = reduce(1, "other");
        other.trigger = no::Limit{p.at(on_the_way ? 8 : 10)};
        p.turn = put(p, other);
        auto close = reduce(1, "trail");
        close.trigger = no::Trail{4, p.at(on_the_way ? 8 : 5)};
        p.stop = put(p, close);
    };
    std::uint64_t filled = 0, answered = 0;
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.turn) return;
        auto answer = reduce(1, "answer");
        answer.trigger = no::Limit{p.at(50)};
        const auto sent = h.submit(answer);
        REQUIRE(sent.status == no::SubmitStatus::Accepted);
        filled = fill.ordinal;
        answered = sent.event_ordinal;
    };
    if (on_the_way) {
        p.calculation = [&](Host& h) {
            if (h.calculations == 1) p.lot = put(p, tx(2 * side, "lots"));
            if (h.calculations == 2) send();
        };
        p.over({{0, 0}, {0, 0}, {0, 10}}, at_open);
    } else {
        p.hold_on_ticks(at_open);
        put(p, tx(side, "second"));
        p.print(0);
        send();
        for (const double offset : {4., 10.}) p.print(offset);
        p.end_ticks();
    }
    const auto starts = events<no::ActivatedEvent>(p);
    REQUIRE(filled && starts.size() == 1);
    CHECK(starts[0].definition->handle == p.stop);
    CHECK(filled < answered && answered < starts[0].ordinal);
}

// The same limit takes the only lot of a roster. The way to the print has passed the
// trail's start at 105, but nothing of the roster is held when the trail has its turn. So
// it still waits, as it does behind an opening that reaches both ("a trail starts with the
// second lot" below). It starts with the next lot, bought at 108, and sells it five points
// behind that price, at 103. Version 1.16.0 prints these prices.
void last_lot_leaves_before_the_start(double side) {
    Program p(side);
    no::CohortHandle roster{};
    p.hold_on_ticks(at_open, &roster);
    auto other = reduce(1, "other");
    other.trigger = no::Limit{p.at(10)};
    p.turn = put(p, other);
    p.stop = put(p, p.roster_trail(roster, 5));
    no::RequestHandle next;
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != p.turn) return;
        check_told(p, {}, 5);
        next = put(h, tx(side, "next"));
        h.cohort_add(roster, next);
    };
    for (const double offset : {4., 10., 8., 8., 5., 3.}) p.print(offset);
    p.end_ticks();
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 4);
    CHECK(fills[1].handle() == p.turn && fills[2].handle() == next && fills[3].handle() == p.stop);
    near(fills[2].resolved_price, p.at(8));
    near(fills[3].resolved_price, p.at(3));
    near(p.physical_position().signed_units, 0);
}

// The rows of the orders "first" and "second" in the record of a run.
std::vector<std::string> record_of(const Program& p) {
    std::vector<std::string> rows;
    const auto add = [&](const no::Request& request, const char* step) {
        if (request.label == "first" || request.label == "second") rows.push_back(request.label + " " + step);
    };
    for (const auto& row : p.native_events(0)) {
        if (!row.command) continue;
        const auto& event = *row.command;
        if (const auto* bound = std::get_if<no::CloseBoundEvent>(&event)) add(bound->definition->request, "bound");
        if (const auto* met = std::get_if<no::ActivatedEvent>(&event)) add(met->definition->request, "reached");
        if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&event)) add(fill->request(), "filled");
    }
    return rows;
}

// "In every round a program's orders go one at a time: of those that can trade there, the
// one that was sent first, whatever its kind, its side and the distance of its price." and
// "A turn that only starts a trail or meets the stop of a stop-limit is a turn like any
// other." (docs/pages/native-engine.md). So the record has what one print brings in the
// order of the calls, as in version 1.16.0. Two units are held at 100. The first print is
// 104, where a close meets them.
struct Recorded {
    const char* name; // the first order and the second
    void (*set)(const Program&, no::Request& first, no::Request& second);
    double last; // the second print
    std::vector<std::string> rows;
};
const Recorded recorded[] = {
    // 110 is past both starts, and the way there passes the one at 105 first.
    {"two trails",
     [](const Program& p, no::Request& first, no::Request& second) {
         first.trigger = no::Trail{4, p.at(8)};
         second.trigger = no::Trail{4, p.at(5)};
     },
     10, {"first bound", "second bound", "first reached", "second reached"}},
    // Without a start of its own the trail starts at 104 at once. 97 is past its stop, four
    // points behind 104, and past the one at 98.
    {"a trail and a stop",
     [](const Program& p, no::Request& first, no::Request& second) {
         first.trigger = no::Trail{4, std::nullopt};
         second.trigger = no::Stop{p.at(-2)};
     },
     -3, {"first bound", "first reached", "second bound", "first reached", "first filled",
          "second reached", "second filled"}},
    // 110 meets the stop at 109, and is too high for the limit at 107.
    {"a stop-limit and a trail",
     [](const Program& p, no::Request& first, no::Request& second) {
         first = tx(p.side, "first");
         first.trigger = no::StopLimit{p.at(9), p.at(7)};
         second.trigger = no::Trail{4, p.at(5)};
     },
     10, {"second bound", "first reached", "second reached"}},
};

void recorded_by_call(double side, const Recorded& row) {
    Program p(side);
    p.hold_on_ticks(at_open);
    put(p, tx(side, "other lot"));
    p.print(0);
    auto first = reduce(1, "first"), second = reduce(1, "second");
    row.set(p, first, second);
    put(p, first);
    put(p, second);
    // The program hears of a fill before the next order has its turn.
    p.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        CHECK(record_of(p).back() == fill.request().label + " filled");
    };
    for (const double offset : {4., row.last}) p.print(offset);
    p.end_ticks();
    CHECK(record_of(p) == row.rows);
}

// 100, where the trail is sent, is its start. No later print reaches it again, so
// the trail never starts and the unit is held.
void trail_sent_at_its_start(double side, bool calculated) {
    Program p(side);
    p.hold_on_ticks(NativeCloseExecution::NextEligiblePoint);
    if (calculated) {
        p.calculation = [&](Host&) { if (!p.stop.incarnation) p.stop = put(p, p.trail(0)); };
        p.now = T + 60000; // the print ends the bar, and its calculation comes first
    } else {
        p.stop = put(p, p.trail(0));
    }
    for (const double offset : {-1., -2.5}) p.print(offset);
    p.end_ticks();
    CHECK(events<no::ExecutionAppliedEvent>(p).size() == 1);
    CHECK(events<no::ActivatedEvent>(p).empty());
    near(p.physical_position().signed_units, side);
}

// Two units are held, and the turn leaves one on the other side. The trail is
// sent behind the turn, so that unit is its own. 100 is past its start at 103
// already, and it trades one point behind the best price, at 101.
void trail_behind_a_turn(double side, NativeCloseExecution closing) {
    Program p(side);
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) p.lot = put(p, tx(2 * side, "lots"));
        if (h.calculations != 2) return;
        p.turn = put(p, tx(-3 * side, "turn"));
        auto close = flat("trail");
        close.trigger = no::Trail{1, p.at(3)};
        p.stop = put(p, close);
    };
    p.over({{0, 0}, {0, 0}, {0, 0}, {0, 1}}, closing);
    p.check_trail(p.at(1));
}

// One unit is held, and an order that turns it waits three points below. The
// close is sent behind that order, and a later calculation can replace it. The
// next bar opens five points below. "A close without an owner meets its lots at
// its first turn" (docs/pages/native-engine.md), and here the other order's turn
// comes first. So the close buys back the unit which that order leaves, whatever
// a replace keeps: "the option changes the events a run records, never what it
// matches" (native_order.hpp). The opening is the price for a limit and a stop.
// A trail starts there and trades two points behind it, on the way back.
enum class Replaced { No, Plain, KeepHandle, KeepBinding, Elsewhere };
struct Behind { const char* name; Replaced how; };
const Behind behinds[] = {
    {"sent", Replaced::No},
    {"replaced", Replaced::Plain},
    {"replaced with its handle", Replaced::KeepHandle},
    {"replaced with its binding", Replaced::KeepBinding},
    {"moved", Replaced::Elsewhere},
};

void close_behind_a_turn(double side, NativeCloseExecution closing, om::Price::Kind kind, Replaced how) {
    Program p(side);
    const auto close = [&](double further) {
        auto request = kind == om::Price::Trail ? p.trail(6 + further) : flat("close");
        if (kind == om::Price::Limit) request.trigger = no::Limit{p.at(4 + further)};
        if (kind == om::Price::Stop) request.trigger = no::Stop{p.at(-8 - further)};
        return request;
    };
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) p.lot = put(p, tx(side, "lot"));
        if (h.calculations == (how == Replaced::No ? 3 : 2)) {
            p.turn = p.send(tx(-2 * side, "turn"), -3);
            p.stop = put(p, close(0));
        }
        if (h.calculations != 3 || how == Replaced::No) return;
        no::ReplaceOptions options;
        options.keep_handle = how == Replaced::KeepHandle;
        options.keep_binding = how == Replaced::KeepBinding;
        const auto result = h.replace(p.stop, close(how == Replaced::Elsewhere ? 1 : 0), options);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        p.stop = *result.successor;
    };
    p.over({{0, 0}, {0, 0}, {0, 0}, {-5, -2}}, closing);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].handle() == p.lot && fills[1].handle() == p.turn && fills[2].handle() == p.stop);
    near(fills[1].resolved_price, p.at(-5));
    near(fills[2].resolved_price, p.at(kind == om::Price::Trail ? -3 : -5));
    near(fills[2].closed_units, 1);
    const auto bound = events<no::CloseBoundEvent>(p);
    REQUIRE(!bound.empty());
    CHECK(bound.back().ordinal > fills[1].ordinal);
    CHECK(bound.back().side == (side > 0 ? no::Side::Short : no::Side::Long));
    near(p.physical_position().signed_units, 0);
}

// 100, where the close is sent, has reached its price already. "Behind a bar's
// closing calculation only market orders trade: an order at a price has its first
// turn at the next opening" (docs/pages/native-engine.md), also in a run that trades
// after the calculation.
// expectation corrected: bar 2 at 100 -> bar 3 at 100.5 in that run, because an
// order at a price no longer trades right after the calculation.
void close_reached_where_it_is_sent(double side, NativeCloseExecution closing, bool limit) {
    Program p(side);
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) p.lot = put(p, tx(side, "lot"));
        if (h.calculations != 2) return;
        auto close = flat("close");
        close.trigger = no::Stop{p.at(1)};
        if (limit) close.trigger = no::Limit{p.at(-1)};
        p.stop = put(p, close);
    };
    p.over({{0, 0}, {0, 0}, {.5, .5}}, closing);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == p.stop && fills[1].interval_index() == 2);
    near(fills[1].resolved_price, p.at(.5));
    near(p.physical_position().signed_units, 0);
}

// The calculation comes at 107, and the print that ended its bar follows it at
// 104. A run on ticks that trades after the calculation looks at a trail there
// too: 107 is the best price, and 104 is past the level at 105. Else 104 is the
// best price, and 101.5 is past the level at 102.
void trail_of_a_calculation_on_ticks(double side, NativeCloseExecution closing) {
    Program p(side);
    p.hold_on_ticks(closing);
    p.print(7);
    p.calculation = [&](Host&) { if (!p.stop.incarnation) p.stop = put(p, p.trail(3)); };
    p.now = T + 60000;
    for (const double offset : {4., 1.5}) p.print(offset);
    p.end_ticks();
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == p.stop);
    near(fills[1].resolved_price, p.at(closing == at_close ? 4 : 1.5));
    near(p.physical_position().signed_units, 0);
}

// A roster's first lot is bought at 100, and an order sent at 108 takes it: at
// the next opening at 111, or on the way from 108 to 112 as a limit at 110. The
// second lot is bought at 108, and the price then falls to 90. "In every round a
// program's orders go one at a time: of those that can trade there, the one that
// was sent first", and a trail that starts there takes its turn in the same way.
// With nothing of the roster held it "keeps its start and its best price, and the
// next lot comes under it at the trail's next turn" (docs/pages/native-engine.md).
// So a trail sent before that order starts at 110 where the first lot leaves, or
// runs since 104 and has its best price there. It sells the second lot five
// points behind. Sent behind the order it does not start there: the roster is
// empty at its turn. A start at 104 then comes with the second lot at 108. Or the
// trail has started at 108 where the bar opens, and runs when the first lot
// leaves on the way. Version 1.16.0 prints these prices for all eight.
struct Leaving {
    const char* name;
    bool first; // the trail is sent before the order that takes the first lot
    double start;
    bool on_the_way;
    std::optional<double> best; // where the first lot leaves
    std::optional<double> sold; // the second lot
};
const Leaving leavings[] = {
    {"a trail starts at the opening", true, 10, false, 11, 6},
    {"a trail runs at the opening", true, 4, false, 11, 6},
    {"a trail starts on the way", true, 10, true, 10, 5},
    {"a trail runs on the way", true, 4, true, 10, 5},
    {"a trail sent too late for the opening", false, 10, false, {}, {}},
    {"a trail sent too late on the way", false, 10, true, {}, {}},
    {"a trail starts with the second lot", false, 4, false, {}, 3},
    {"a trail sent late runs on the way", false, 4, true, 10, 5},
};

void last_lot_leaves(double side, const Leaving& leaving) {
    Program p(side);
    no::CohortHandle roster{};
    std::optional<NativeTrailState> seen; // in the notice of the first lot's sale
    const auto send_trail = [&] { p.stop = put(p, p.roster_trail(roster, leaving.start)); };
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p.lot = put(p, tx(side, "first"));
            roster = h.cohort_open();
            h.cohort_add(roster, p.lot);
            if (leaving.first) send_trail();
        }
        if (h.calculations == 2) {
            auto sale = tx(-side, "sale");
            if (leaving.on_the_way) sale.trigger = no::Limit{p.at(10)};
            p.turn = put(p, sale);
            if (!leaving.first) send_trail();
        }
        if (h.calculations == 3) h.cohort_add(roster, put(p, tx(side, "second")));
    };
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == p.turn) seen = h.trail_state(p.stop);
    };
    const std::pair<double, double> rise{8, 12}, gap{11, 8};
    p.over({{0, 0}, {0, 8}, leaving.on_the_way ? rise : gap, {8, -10}}, at_open);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == (leaving.sold ? 4u : 3u));
    CHECK(fills[0].handle() == p.lot && fills[1].handle() == p.turn);
    near(fills[1].resolved_price, p.at(leaving.on_the_way ? 10 : 11));
    near(fills[2].resolved_price, p.at(8));
    REQUIRE(seen && seen->activated == leaving.best.has_value());
    if (leaving.best) near(seen->best_price, p.at(*leaving.best));
    near(p.physical_position().signed_units, leaving.sold ? 0 : side);
    if (!leaving.sold) return;
    CHECK(fills[3].handle() == p.stop);
    near(fills[3].resolved_price, p.at(*leaving.sold));
}

// The first lot leaves at 106 on the way to 108, and the trail keeps that best price. The next
// one is bought at 112, where the way from an opening begins or on the way from 114 to 100. "On a
// bar's way the price at which the next lot opens does not count for the best price either. The
// first one that does is that of the next order that has its turn farther on that way"
// (docs/pages/native-engine.md). Another order trades at 111 on the same way: its notice is told
// 111 and 106, and the trail sells at 106.
// expectation corrected: 112 and 107, sold at 107 -> 111 and 106, sold at 106, because a look at
// the price where the way stands shows it to no running trail. Version 1.16.0 shows them the
// price of each turn on the way ahead of what that turn does, and no price twice
// (src/native_execution_consumer.cpp:7857-7864 there).
void next_lot_comes_at_a_look(double side, bool on_the_way) {
    Program p(side);
    no::CohortHandle roster{};
    no::RequestHandle next, last;
    const auto order = [&](double units, const char* label, no::Trigger trigger) {
        auto request = tx(units * side, label);
        request.trigger = trigger;
        return put(p, request);
    };
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p.lot = order(1, "first", no::Market{});
            roster = h.cohort_open();
            h.cohort_add(roster, p.lot);
            p.stop = put(p, p.roster_trail(roster, 4));
            order(-1, "sale", no::Limit{p.at(6)});
        }
        if (h.calculations != 2) return;
        if (on_the_way) p.turn = order(1, "other", no::Stop{p.at(13)});
        else p.turn = order(1, "other", no::Market{});
    };
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == p.turn) {
            next = order(1, "next", no::Limit{p.at(12)});
            h.cohort_add(roster, next);
        }
        if (fill.handle() == next) last = order(1, "last", no::Limit{p.at(11)});
        if (fill.handle() == last) check_told(p, 11, 5);
    };
    const std::pair<double, double> fall{8, 0}, rise{12, 30};
    p.over({{0, 0}, {0, 8}, on_the_way ? fall : rise}, at_open, on_the_way ? 14. : 0.);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 6);
    near(fills[1].resolved_price, p.at(6));
    CHECK(fills[2].handle() == p.turn && fills[3].handle() == next);
    near(fills[3].resolved_price, p.at(12));
    CHECK(fills[4].handle() == last && fills[5].handle() == p.stop);
    near(fills[4].resolved_price, p.at(11));
    near(fills[5].resolved_price, p.at(6));
    near(p.physical_position().signed_units, 2 * side);
}

// As above the trail keeps 106 as its best price, and nothing of the roster is held at 108. The
// next bar opens at 114 and falls to 100, or it goes from 108 over 112 to 100. A lot bought at 112
// on the way down leaves the trail at 106, so it sells at 101, or five points behind 111 if an
// order trades there or only meets its stop. A lot bought at 110 on the way up counts 112 where that
// "stretch ends", and "a lot bought at a corner counts the corner's price, for the next stretch
// begins there" (docs/pages/native-engine.md), also one bought at once in the calculation there: it
// is sold at 107. An order at 112 that sells the lot again shows that price to nobody either, so the
// third lot, bought at 110, is sold at 101. Moved with its state in the notice of the next lot the
// trail is still the same one and sells at 106. Version 1.16.0 leaves a moved trail out for the
// rest of that way and sells at 101; it has the other prices, by reading.
enum class Beside { Nobody, Trades, MeetsItsStop, Moves, Sells, Calculates };
struct NextLot {
    const char* name;
    Beside what;
    double opens;  // the bar
    double bought; // the next lot
    double best;   // the trail's in the end
};
const NextLot next_lots[] = {
    {"nobody else there", Beside::Nobody, 14, 12, 6},
    {"another order trades", Beside::Trades, 14, 12, 11},
    {"another order meets its stop", Beside::MeetsItsStop, 14, 12, 11},
    {"the trail is moved, another order trades", Beside::Moves, 14, 12, 11},
    {"another order sells it at the same price", Beside::Sells, 14, 12, 6},
    {"the way turns farther on", Beside::Nobody, 8, 10, 12},
    {"bought where the way turns", Beside::Nobody, 8, 12, 12},
    {"bought in the calculation where the way turns", Beside::Calculates, 8, 12, 12},
};

void next_lot_on_the_way(double side, const NextLot& row) {
    Program p(side);
    p.after_fills = row.what == Beside::Calculates;
    const bool trades = row.what == Beside::Trades || row.what == Beside::Moves;
    no::CohortHandle roster{};
    no::RequestHandle next;
    bool turned = false;
    unsigned told = 0;
    const auto order = [&](double units, const char* label, no::Trigger trigger) {
        auto request = tx(units * side, label);
        request.trigger = trigger;
        return put(p, request);
    };
    const auto buy = [&](const char* label, no::Trigger trigger) {
        const auto lot = order(1, label, trigger);
        p.cohort_add(roster, lot);
        return lot;
    };
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            p.lot = buy("first", no::Market{});
            p.stop = put(p, p.roster_trail(roster, 4));
            order(-1, "sale", no::Limit{p.at(6)});
        }
        if (h.calculations == 2) {
            no::Trigger there = no::Limit{p.at(row.bought)};
            if (row.opens < row.bought) there = no::Stop{p.at(row.bought)};
            if (row.what == Beside::Calculates) p.turn = order(1, "other", there);
            else next = buy("next", there);
            if (trades) p.turn = order(1, "other", no::Limit{p.at(11)});
            if (row.what == Beside::MeetsItsStop) order(-1, "other", no::StopLimit{p.at(11), p.at(15)});
            if (row.what == Beside::Sells) {
                order(-1, "other", no::Stop{p.at(row.bought)});
                buy("third", no::Limit{p.at(10)});
            }
        }
        if (!std::exchange(turned, false)) return;
        next = buy("next", no::Market{});
        apply(h, next);
    };
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == next) {
            ++told;
            near(fill.resolved_price, p.at(row.bought));
            check_told(p, 6, 5);
            if (row.what == Beside::Moves) {
                p.stop = move_trail(h, p.stop, p.roster_trail(roster, 4), Moved::Kept);
                check_told(p, 6, 5);
            }
        }
        if (fill.handle() != p.turn) return;
        turned = !trades;
        if (!trades) return;
        ++told;
        check_told(p, 11, 5);
    };
    p.over({{0, 0}, {0, 8}, {row.opens, 0}}, at_open, std::max(row.opens, 12.));
    CHECK(told == (trades ? 2u : 1u));
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(!fills.empty() && fills.back().handle() == p.stop);
    near(fills.back().resolved_price, p.at(row.best - 5));
}

// The only lot is taken off the roster at 105, and the trail keeps that best price. The next bar
// opens at 108, falls to 104 and closes at 106. So its close is no corner, for "a lot bought at a
// corner counts the corner's price". The next lot is bought on the way down at 107, or at the close:
// by a stop that the notice of a purchase at 104 sends, or at once in the notice of that stop. For
// the first one the close is the next price that counts, so it is sold at 101. For the others that is
// the next opening at 104, which is no better than 105, so they are sold at 100. If the lot's notice
// sends a stop at 50, that stop has a look at the same price. It never trades, and the trail sells
// where it does without it, as in version 1.16.0, by reading.
struct Looked {
    const char* name;
    bool at_close;
    bool at_once;
    double sold;
};
const Looked looked[] = {
    {"on the way", false, false, 1},
    {"at a bar's close", true, false, 0},
    {"at once at a bar's close", true, true, 0},
};

void a_look_shows_no_price(double side, const Looked& row, bool far) {
    Program p(side);
    no::CohortHandle roster{};
    no::RequestHandle corner, next;
    const auto order = [&](const char* label, no::Trigger trigger) {
        auto request = tx(side, label);
        request.trigger = trigger;
        return put(p, request);
    };
    // This order buys the next lot, or its notice does.
    const auto buy = [&](no::Trigger trigger) {
        p.turn = order("turn", trigger);
        if (row.at_once) return;
        next = p.turn;
        p.cohort_add(roster, next);
    };
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p.lot = put(p, tx(side, "first"));
            roster = h.cohort_open();
            h.cohort_add(roster, p.lot);
            p.stop = put(p, p.roster_trail(roster, 4));
        }
        if (h.calculations == 2) h.cohort_remove(roster, p.lot);
        if (h.calculations != 3) return;
        if (row.at_close) corner = order("corner", no::Limit{p.at(4)});
        else buy(no::Limit{p.at(7)});
    };
    p.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == corner) {
            buy(no::Stop{p.at(6)});
        } else if (row.at_once && fill.handle() == p.turn) {
            next = put(p, tx(side, "next"));
            h.cohort_add(roster, next);
            apply(h, next);
        } else if (fill.handle() == next) {
            near(fill.resolved_price, p.at(row.at_close ? 6 : 7));
            check_told(p, 5, 5);
            if (far) p.send(tx(-side, "far"), -50);
        }
    };
    p.over({{0, 0}, {0, 5}, {5, 8}, {8, 6}, {4, -10}}, at_open, 4., 1);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == std::size_t(3 + row.at_close + row.at_once));
    CHECK(fills[fills.size() - 2].handle() == next && fills.back().handle() == p.stop);
    near(fills.back().resolved_price, p.at(row.sold));
    near(p.physical_position().signed_units, (1 + row.at_close + row.at_once) * side);
}

// The first lot is sold at 102, before the trail's start at 104, and the price
// rises to 108 with nothing held. The second lot is bought there where no trail
// has a turn: right after a bar's calculation, or at once inside it. So the trail
// starts at the next opening, 106, and sells at 101 on the way to 90. Version
// 1.16.0 prints these prices, and those on ticks below.
void starts_at_the_next_price(double side, NativeCloseExecution closing, bool at_once) {
    Program p(side);
    no::CohortHandle roster{};
    p.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p.lot = put(p, tx(side, "first"));
            roster = h.cohort_open();
            h.cohort_add(roster, p.lot);
            p.stop = put(p, p.roster_trail(roster, 4));
        }
        if (h.calculations == 2) p.turn = put(p, tx(-side, "sale"));
        if (h.calculations != 3) return;
        const auto second = put(p, tx(side, "second"));
        h.cohort_add(roster, second);
        if (at_once) apply(h, second);
    };
    p.over({{0, 0}, {0, 2}, {2, 8}, {6, -10}}, closing);
    p.check_second_lot(1);
}

// A minute without a print opens at the last price, 108, and buys the second lot
// there. No trail starts in it. 106 is the first print for the trail, and 100 the
// first past its level at 101. A run on ticks that trades after the calculation
// gives every order its own turn there: 108 is the best price, and 102 is past
// the level at 103.
void starts_at_the_next_print(double side, NativeCloseExecution closing) {
    Program p(side);
    no::CohortHandle roster{};
    p.hold_on_ticks(closing, &roster);
    p.stop = put(p, p.roster_trail(roster, 4));
    p.print(2);
    p.turn = put(p, tx(-side, "sale"));
    for (const double offset : {2., 8.}) p.print(offset);
    no::RequestHandle second;
    p.calculation = [&](Host& h) {
        if (second.incarnation) return;
        second = put(p, tx(side, "second"));
        h.cohort_add(roster, second);
    };
    p.now = T + 120000;
    for (const double offset : {6., 2., 0.}) p.print(offset);
    p.end_ticks();
    p.check_second_lot(closing == at_close ? 2 : 0);
}

// The order that opens one unit brings the trail of that position along. The turn
// behind it trades at the same print, before the trail has met its lot, and no
// other order can open for it: it ends there. As the short unit's it would start
// at 100, which is past 103 already, and buy back two points behind it, at 102.
void trail_ends_before_its_turn(double side) {
    Program p(side);
    p.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        p.lot = put(p, tx(side, "lot"));
        auto close = p.trail(3);
        close.owner = no::WaitForApplied{p.lot, no::NativeArmVisibility::Working,
                                         no::NativeArmFirstMatch::AtArmPrint, no::NativeArmScope::Book};
        p.stop = put(p, close);
        p.send_turn();
    };
    p.over({{0, 0}, {0, 0}, {0, 5}}, NativeCloseExecution::NextEligiblePoint);
    const auto fills = events<no::ExecutionAppliedEvent>(p);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == p.lot && fills[1].handle() == p.turn);
    CHECK(fills[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    const auto gone = events<no::CancelledEvent>(p);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == p.stop && gone[0].reason == no::CancelReason::OwnerGone);
    near(p.physical_position().signed_units, -side);
}

} // namespace

int main() {
    test("no price before the first lot", waits_for_lots);
    test("at most what is held", never_opens);
    test("against the lots held", trades_against_the_lots_held);
    test("ends with its lots", ends_with_its_lots);
    test("a market close ends at its own turn", [] { ends_at_its_own_turn(false); });
    test("a trail with units ends at its own turn", [] { ends_at_its_own_turn(true); });
    test("covers one opening", covers_one_opening);
    test("closes a list of openings", closes_a_list);
    test("ends with the last lot of its list", ends_with_its_list);
    const std::pair<const char*, om::Price> forms[] = {
        {"at market", {}}, {"a stop", {om::Price::Stop, 95}}, {"a trail", {om::Price::Trail, 105, 1}}};
    for (const auto& call : called)
        for (const auto& [form, price] : forms)
            for (const bool one_batch : {false, true})
                test((std::string("ends with the lots of its call, ") + call.what + ", " + form
                      + (one_batch ? ", in the batch of the sale" : "")).c_str(),
                     [&, price = price] { ends_with_the_lots_of_its_call(call, price, one_batch); });
    test("waits for the next lot of its roster", waits_for_the_roster);
    test("takes the tick of the side it meets", takes_the_tick_of_each_side);
    test("a market close stands for its roster", market_close_stands_for_the_roster);
    test("a market close at a position of zero", [] { market_close_beside_a_lot_below_zero(false, false); });
    test("a market close behind the order that brings it back", [] { market_close_beside_a_lot_below_zero(false, true); });
    test("a market close for a list at a position of zero", [] { market_close_beside_a_lot_below_zero(true, false); });
    test("the same behind the order that brings it back", [] { market_close_beside_a_lot_below_zero(true, true); });
    test("a market close beside its own lot below zero", market_close_beside_its_own_lot_below_zero);
    test("a limit waits beside its own lot below zero", waits_beside_its_own_lot_below_zero);
    test("a stop passes a standing market close", stop_passes_a_standing_market_close);
    test("a limit waits with what is left", [] { waits_with_what_is_left(true); });
    test("a stop waits with what is left", [] { waits_with_what_is_left(false); });
    test("a part ends nobody", [] { part_in_a_group(om::Group::Cancel); });
    test("a part lowers the others", [] { part_in_a_group(om::Group::ReduceAll); });
    for (const auto& turn : turns) test(turn.name, [&] { beside_a_turn(turn); });
    test("a trail behind a turn", [] { trail_beside_a_turn(true); });
    test("a trail before a turn", [] { trail_beside_a_turn(false); });
    test("a trail waits for lots", trail_waits_for_lots);
    test("a running trail is read back", a_running_trail_is_read_back);
    test("a trail rests without its lots", trail_rests_without_its_lots);
    test("a stop moves as the last lot leaves", stop_moves_as_the_last_lot_leaves);
    test("one trail for all lots", one_trail_for_all_lots);
    test("a trail starts with a named best price", starts_with_a_named_best_price);
    test("a trail waits with what is left", trail_waits_with_what_is_left);
    test("lots are gone over once for all closes", lots_are_gone_over_once);
    for (const double side : {1., -1.}) {
        const std::string way = side > 0 ? "long, " : "short, ";
        for (const bool calculated : {false, true})
            for (const bool ranked : {false, true})
                test((way + "two batches " + (calculated ? "behind a calculation" : "at an opening")
                      + (ranked ? ", ranked" : "")).c_str(),
                     [=] { two_batches_at_one_price(side, calculated, ranked); });
        for (const bool behind : {true, false})
            test((way + "sent on the way " + (behind ? "behind" : "before") + " the turn").c_str(),
                 [=] { sent_on_the_way(side, behind); });
        for (const double sold : {1., 2.})
            for (const bool calculates : {false, true})
                test((way + "a trail sent past its start ends with its position, "
                      + (sold == 1 ? "sold" : "turned")
                      + (calculates ? ", with a calculation behind each fill" : "")).c_str(),
                     [=] { trail_sent_past_its_start(side, sold, calculates); });
        for (const auto& row : met_at_once)
            for (const bool opens : {false, true})
                test((way + row.name + " closes in its turn, " + (opens ? "a unit" : "a stop")
                      + " behind it").c_str(),
                     [&] { trail_closes_in_its_turn(side, row, opens); });
        test((way + "a roster's trail that starts there closes in its turn").c_str(),
             [=] { roster_trail_closes_in_its_turn(side); });
        test((way + "ends at its first turn with nothing held, next opening").c_str(),
             [=] { ends_at_its_first_turn(side, NativeCloseExecution::NextEligiblePoint); });
        test((way + "ends at its first turn with nothing held, right after a calculation").c_str(),
             [=] { ends_at_its_first_turn(side, NativeCloseExecution::AfterCalculation); });
        test((way + "sent before the turn in a tick run").c_str(), [=] { sent_in_a_tick_run(side); });
        test((way + "a trail behind a turn, next opening").c_str(),
             [=] { trail_behind_a_turn(side, NativeCloseExecution::NextEligiblePoint); });
        test((way + "a trail behind a turn, right after the calculation").c_str(),
             [=] { trail_behind_a_turn(side, NativeCloseExecution::AfterCalculation); });
        test((way + "a trail ends with its position before its own turn").c_str(),
             [=] { trail_ends_before_its_turn(side); });
        test((way + "a trail behind a turn on ticks").c_str(),
             [=] { trail_beside_a_turn_on_ticks(side, true, 100 - side); });
        test((way + "a trail behind a turn on ticks, no start price").c_str(),
             [=] { trail_beside_a_turn_on_ticks(side, true, {}); });
        test((way + "a trail before a turn on ticks").c_str(),
             [=] { trail_beside_a_turn_on_ticks(side, false, 100 - side); });
        for (const auto& look : looks)
            test((way + "a trail counts after its call, " + look.name).c_str(),
                 [&] { trail_counts_after_its_call(side, look); });
        test((way + "slippage starts no trail").c_str(), [=] { slippage_starts_no_trail(side); });
        test((way + "a trail counts after its call, on ticks").c_str(),
             [=] { trail_counts_after_its_call_on_ticks(side); });
        test((way + "a moved trail counts after its call, on ticks").c_str(),
             [=] { moved_trail_counts_after_its_call_on_ticks(side); });
        for (const auto& move : moves) {
            const auto trail = way + "a trail " + move.name + " behind ";
            for (const auto& row : standings)
                test((trail + row.name).c_str(),
                     [&] { trail_has_seen_the_print(side, row, move.how, Closes::All); });
            test((trail + "a limit, one lot").c_str(),
                 [&] { trail_has_seen_the_print(side, standings[0], move.how, Closes::Lot); });
            test((trail + "a limit, a roster").c_str(),
                 [&] { trail_has_seen_the_print(side, standings[0], move.how, Closes::Roster); });
            // One that names units waits for no lot, and says the same.
            for (const auto& row : standings)
                if (row.start == 10.)
                    test((trail + row.name + ", by units").c_str(),
                         [&] { trail_has_seen_the_print(side, row, move.how, Closes::Units); });
            for (const bool buys : {false, true})
                test((trail + (buys ? "a stop" : "a limit") + " on the way").c_str(),
                     [&] { trail_has_seen_the_way(side, buys, move.how); });
            for (const bool ahead : {false, true})
                for (const bool opening : {false, true})
                    test((trail + "a limit of its batch" + (ahead ? "" : " sent after it")
                          + (opening ? " at an opening" : " on the way")).c_str(),
                         [&] { trail_has_seen_the_way(side, false, move.how, true, ahead, opening); });
        }
        test((way + "a trail behind two limits on one way").c_str(),
             [=] { trail_has_seen_two_fills_on_the_way(side); });
        for (const bool sold : {false, true})
            test((way + "the last lot of a roster " + (sold ? "sold" : "taken off") + " in a notice").c_str(),
                 [=] { last_lot_leaves_in_a_notice(side, sold); });
        test((way + "a kept trail waits for its entry").c_str(),
             [=] { kept_trail_waits_for_its_entry(side); });
        for (const bool on_the_way : {false, true})
            test((way + "a trail starts behind a fill " + (on_the_way ? "on the way" : "among prints")).c_str(),
                 [=] { starts_behind_a_fill(side, on_the_way); });
        test((way + "the last lot of a roster leaves before its trail has its turn").c_str(),
             [=] { last_lot_leaves_before_the_start(side); });
        for (const auto& row : recorded)
            test((way + "one print in the record, " + row.name).c_str(), [&] { recorded_by_call(side, row); });
        for (const bool calculated : {false, true})
            test((way + "a trail sent at its start" + (calculated ? " in a calculation" : "")).c_str(),
                 [=] { trail_sent_at_its_start(side, calculated); });
        for (const auto& leaving : leavings)
            test((way + "the last lot leaves, " + leaving.name).c_str(),
                 [&] { last_lot_leaves(side, leaving); });
        for (const bool on_the_way : {false, true})
            test((way + "the next lot comes at a look " + (on_the_way ? "on the way" : "where a way begins")).c_str(),
                 [=] { next_lot_comes_at_a_look(side, on_the_way); });
        for (const auto& row : next_lots)
            test((way + "the next lot on a way, " + row.name).c_str(), [&] { next_lot_on_the_way(side, row); });
        for (const auto& row : looked)
            for (const bool far : {false, true})
                test((way + "the next lot " + row.name + (far ? ", a stop far away behind it" : "")).c_str(),
                     [&] { a_look_shows_no_price(side, row, far); });
        const std::pair<const char*, om::Price::Kind> kinds[] = {
            {"a limit ", om::Price::Limit}, {"a stop ", om::Price::Stop}, {"a trail ", om::Price::Trail}};
        for (const auto closing : {at_open, at_close}) {
            const std::string run = closing == at_close ? ", right after a calculation" : ", next opening";
            for (const auto& [name, kind] : kinds)
                for (const auto& behind : behinds)
                    test((way + name + behind.name + " behind a turn" + run).c_str(),
                         [&, kind = kind] { close_behind_a_turn(side, closing, kind, behind.how); });
            for (const bool limit : {false, true})
                test((way + (limit ? "a limit" : "a stop") + " reached where it is sent" + run).c_str(),
                     [=] { close_reached_where_it_is_sent(side, closing, limit); });
            test((way + "a trail of a calculation on ticks" + run).c_str(),
                 [=] { trail_of_a_calculation_on_ticks(side, closing); });
            if (closing == at_close)
                test((way + "a trail waits, the next lot bought right after a calculation").c_str(),
                     [=] { starts_at_the_next_price(side, closing, false); });
            test((way + "a trail waits, the next lot bought at once" + run).c_str(),
                 [=] { starts_at_the_next_price(side, closing, true); });
            test((way + "a trail waits, the next lot bought without a print" + run).c_str(),
                 [=] { starts_at_the_next_print(side, closing); });
        }
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
