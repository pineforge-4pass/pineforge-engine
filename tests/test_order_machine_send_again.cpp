// SPDX-License-Identifier: Apache-2.0
// An order that is cancelled or sent anew gives up its turn in the queue. That costs the
// same whatever else the book holds, and the book comes out as after a look at every lot
// and every group. The order machine alone, then native programs whose older order has
// no row.
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::order_machine::storage {
struct NameReads {
    static std::uint64_t count(const Pool& pool) { return pool.file_.backing_reads(); }
};
} // namespace pineforge::order_machine::storage

using namespace r4_test;
namespace om = pineforge::order_machine;

namespace {

// Whole units and whole prices. Keys and ids are numbers, as a native program's are.
struct Book : om::Machine {
    // Forgetful: before each such call it is given back its own state. Then it knows
    // neither the lots that have nothing to come nor the numbers of the groups.
    explicit Book(bool forgets = false, const om::Limits* limits = nullptr)
        : Machine({1, 1}, nullptr, limits), forgetful(forgets) {
        start_calculation(100);
    }
    const bool forgetful;
    bool in_round = false;
    std::uint64_t calls = 0;

    void forget() {
        if (forgetful && !in_round) restore(state());
    }
    om::Instruction call(om::Group group = {}) {
        const om::Name key(++calls);
        return {key, key, om::From::NextPoint, std::move(group)};
    }
    void open(om::Group group, om::Side side, om::Steps units, om::Price price = {}) {
        place(quote(call(std::move(group)), side, units, price));
    }
    void close(om::Group group, om::Side side, om::Steps units, om::Price price, om::Scope scope = {},
               bool no_side = false) {
        place_price(call(std::move(group)), side, price, units, std::move(scope), no_side);
    }
    // Exits on the lots held now, and on those still to come. Those of one number share
    // the units of a lot.
    void protect_lots(om::Instruction terms, om::Scope scope, pineforge::QuantityIntent wish,
                      const std::vector<om::Leg>& legs, std::uint64_t number = 0) {
        terms.call = number;
        protect(om::Cover{std::move(terms), std::move(scope), wish, legs});
    }
    // A close whose size comes at the match puts the exits to sleep at its call.
    void sleep(const om::Scope& scope) { prepare_close(scope); }

    void remove(om::Ticket place) {
        om::storage::Index<> selected(match_pool());
        selected.insert(place);
        remove_selected(selected);
    }
    void cancel_order(std::size_t slot) {
        if (!forgetful) return withdraw(slot);
        forget();
        remove(orders()[slot].place);
    }
    void send_anew(std::size_t slot, om::Group group, om::Steps units, om::Price price) {
        const om::Order old = orders()[slot];
        const bool armed = old.armed && price.kind == om::Price::StopLimit;
        auto terms = call(std::move(group));
        if (old.close) {
            if (forgetful) {
                forget();
                remove(old.place);
            }
            place_price(std::move(terms), old.side, price, units, om::Order::Target(old.close),
                        old.no_side, armed, 0, forgetful ? std::nullopt : std::optional{slot});
            return;
        }
        auto next = quote(std::move(terms), old.side, units, price);
        if (next.why != om::Outcome::Why::None || !next.order.steps) return;
        next.order.armed = armed;
        if (!forgetful)
            return place_price(std::move(next.order.terms), next.order.side, next.order.price,
                               next.order.steps, std::move(next.order.close), false, armed, 0, slot, false);
        forget();
        submit(std::move(next), {old.place, 0}, old.place);
    }
    // The same order once more, at its own price or at another one. The book that forgets
    // takes it out and puts a new one in.
    void move(std::size_t slot, om::Steps units, om::Price price) {
        const om::Order old = orders()[slot];
        ++calls;
        if (forgetful) forget();
        else if (lots_settled()
                 && move_order(slot, calls, old.terms.call, old.terms.batch, old.side, price, units)) return;
        auto terms = old.terms;
        terms.key = terms.lot_id = om::Name(calls);
        const bool closes(old.close);
        place_price(std::move(terms), old.side, price, units, om::Order::Target(old.close), closes, false,
                    0, slot, closes);
    }
    // An opening called again under its key, at another price or with other units, as a script
    // moves its entry. The book that forgets takes it out and puts a new one in. False where
    // the call has nothing new, or is one for another kind of order.
    bool call_again(std::size_t slot, om::Steps units, om::Price price, om::From from = om::From::NextPoint) {
        const om::Order old = orders()[slot];
        if (old.close || old.price.kind != price.kind) return false;
        auto terms = old.terms;
        terms.from = from;
        auto next = quote(std::move(terms), old.side, units, price, {}, old.place);
        const auto& due = next.order.price;
        if (old.steps == units && old.price.level == due.level && old.price.limit == due.limit) return false;
        if (forgetful) {
            forget();
            submit(std::move(next), {old.place, 0}, old.place);
        } else {
            amend(old.place, std::move(next));
        }
        return true;
    }
    using Machine::meet_lots;
    std::optional<std::size_t> row(std::uint64_t key, std::size_t likely = std::string::npos) const {
        return slot_of(key, likely);
    }
};

const om::Group pair{om::Group::Reduce, "pair"};

struct Touched {
    std::uint64_t replace, cancel, again;
};

// The program's stop and target stand in one group. It sends the stop anew and cancels
// the target. Further up stand `others` orders, and as many lots have an exit each. At last
// it calls one of the others again as it is and cancels it.
Touched touched(int others, bool forgetful) {
    Book book(forgetful);
    for (int i = 0; i < others; ++i) book.open({}, om::Side::Buy, 1);
    REQUIRE(book.jump(100).size() == std::size_t(others));
    book.protect_lots(book.call(), {}, pineforge::QuantityIntent::all(), {{om::Price::Stop, 50}});
    for (int i = 0; i < others; ++i) book.open({}, om::Side::Buy, 1, {om::Price::Limit, 40});
    book.close(pair, om::Side::Sell, 1, {om::Price::Stop, 90});
    const auto stop = book.calls;
    book.close(pair, om::Side::Sell, 1, {om::Price::Limit, 110});
    const auto target = book.calls;
    book.open({}, om::Side::Buy, 1, {om::Price::Limit, 41});
    // The first call behind a change of the lots looks at each of them.
    book.cancel_order(*book.row(book.calls));

    const auto count = [&](auto act) {
        const auto before = book.rows_touched();
        act();
        return book.rows_touched() - before;
    };
    Touched result{};
    result.replace = count([&] { book.send_anew(*book.row(stop), pair, 1, {om::Price::Stop, 91}); });
    result.cancel = count([&] { book.cancel_order(*book.row(target)); });
    CHECK(book.orders().size() == std::size_t(others) + 1 && book.orders().back().price.level == 91);
    result.again = count([&] {
        const om::Order old = book.orders().front();
        const auto sent = book.amend(old.place, book.quote(old.terms, old.side, old.steps, old.price));
        CHECK(sent.front().what == om::Outcome::What::Kept);
        book.cancel_order(0);
    });
    return result;
}

void costs_the_same_in_every_book() {
    const auto few = touched(10, false), many = touched(1000, false);
    std::printf("rows touched: a replace %llu and %llu, a cancel %llu and %llu, a call again %llu and %llu\n",
                (unsigned long long)few.replace, (unsigned long long)many.replace,
                (unsigned long long)few.cancel, (unsigned long long)many.cancel,
                (unsigned long long)few.again, (unsigned long long)many.again);
    CHECK(few.replace == many.replace && few.cancel == many.cancel && few.again == many.again);
    // The count does see the lots: a book that forgets looks at each of them.
    const auto all = touched(1000, true);
    CHECK(all.replace >= 1000 && all.cancel >= 1000 && all.again >= 1000);
}

// An order sent anew stands where it stood in memory, and so do the others. The next new
// order takes the place of one that has gone.
void rows_stand_still() {
    Book book;
    const auto open = [&](double level) { book.open({}, om::Side::Buy, 1, {om::Price::Limit, level}); };
    for (int i = 0; i < 5; ++i) open(40 + i);
    std::vector<const om::Order*> rows;
    for (const auto& order : book.orders()) rows.push_back(&order);
    const auto still = [&] {
        CHECK(book.orders().size() == rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i) CHECK(&book.orders()[i] == rows[i]);
    };
    book.move(1, 2, {om::Price::Limit, 50});
    std::rotate(rows.begin() + 1, rows.begin() + 2, rows.end());
    still();
    CHECK(book.orders().back().steps == 2 && book.orders().back().price.level == 50);
    book.cancel_order(2);
    std::rotate(rows.begin() + 2, rows.begin() + 3, rows.end());
    open(60);
    still();
    CHECK(book.orders().back().price.level == 60);
}

// Two units held at 100, with a stop at 90 and a target at 110.
void hold(Book& book) {
    book.open({}, om::Side::Buy, 2);
    REQUIRE(book.jump(100).size() == 1);
    book.start_calculation(100);
    book.close(pair, om::Side::Sell, 2, {om::Price::Stop, 90}, {}, true);
    book.close(pair, om::Side::Sell, 2, {om::Price::Limit, 110}, {}, true);
}

// A quiet bar. Behind it both are sent anew, so much farther out than they stood first.
void move_both(Book& book, double farther) {
    book.pass_print(100);
    book.meet_lots();
    book.start_calculation(100);
    // The older one stands first each time.
    book.move(0, 2, {om::Price::Stop, 90 - farther});
    book.move(0, 2, {om::Price::Limit, 110 + farther});
}

// Both are sent anew behind every bar, at the prices they have or at others in turn. Answers
// how often the room between them was worked out for that.
std::uint64_t drawn(int bars, double farther) {
    Book book;
    hold(book);
    bool quiet = true;
    for (int bar = 1; bar <= bars; ++bar) {
        quiet &= book.quiet(91, 109, true) && book.unmet() == 2;
        move_both(book, bar % 2 ? farther : 0);
    }
    CHECK(quiet && !book.quiet(90, 109, true) && !book.quiet(91, 110, true));
    const auto times = book.bands_drawn();
    REQUIRE(book.orders().size() == 2);
    CHECK(book.orders()[0].terms.key == om::Name(book.calls - 1) && book.orders()[0].no_side);
    CHECK(book.jump(110).size() == 1 && book.held() == 0 && book.orders().empty());
    return times;
}

void keeps_the_band(double farther) {
    const auto few = drawn(10, farther), many = drawn(1000, farther);
    std::printf("bands drawn, prices %g farther out in turn: %llu for ten bars and %llu for a thousand\n",
                farther, (unsigned long long)few, (unsigned long long)many);
    CHECK(few == many);
}

// The same for two entries that are called again under their keys, each time at another price.
std::uint64_t drawn_for_entries(int bars) {
    Book book;
    book.open({}, om::Side::Buy, 1, {om::Price::Limit, 90});
    book.open({}, om::Side::Buy, 1, {om::Price::Stop, 110});
    book.start_calculation(100);
    bool quiet = true;
    for (int bar = 1; bar <= bars; ++bar) {
        quiet &= book.quiet(91, 109, true);
        book.pass_print(100);
        book.start_calculation(100);
        const double farther = bar % 2;
        quiet &= book.call_again(0, 1, {om::Price::Limit, 90 - farther});
        quiet &= book.call_again(0, 1, {om::Price::Stop, 110 + farther});
    }
    CHECK(quiet && !book.quiet(90, 109, true) && !book.quiet(91, 110, true));
    const auto times = book.bands_drawn();
    CHECK(book.orders().size() == 2 && book.jump(110).size() == 1 && book.held() == 1);
    return times;
}

void keeps_the_band_of_entries() {
    const auto few = drawn_for_entries(10), many = drawn_for_entries(1000);
    std::printf("bands drawn, two entries called again: %llu for ten bars and %llu for a thousand\n",
                (unsigned long long)few, (unsigned long long)many);
    CHECK(few == many);
}

// An order that moves behind the others of its group looks for the group's name once, and
// again only when a group has got or lost a name since. The pool has no memory here, so
// each look into it reads its file.
void finds_its_group_once() {
    using pineforge::detail::ScratchRun;
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(0));
    Book book;
    const auto& groups = book.state().groups;
    const auto& pool = groups.pool();
    pool->configure(0);
    for (const double level : {90, 91}) book.open(pair, om::Side::Buy, 1, {om::Price::Limit, level});
    const auto team = book.orders()[0].team;
    const auto find = [&] { CHECK(groups.count({om::Group::Reduce, "pair"})); };
    const auto move = [&] { book.move(0, 1, {om::Price::Limit, 90}); };
    const auto reads = [&](auto act) {
        find(); // each count begins behind such a look
        const auto before = om::storage::NameReads::count(*pool);
        act();
        return static_cast<unsigned long long>(om::storage::NameReads::count(*pool) - before);
    };
    const auto one = reads(find), first = reads(move), second = reads(move), again = reads(move);
    book.open({om::Group::Reduce, "other"}, om::Side::Buy, 1, {om::Price::Limit, 80});
    const auto behind = reads(move);
    std::printf("reads: %llu to find a group; to move an order in it %llu, %llu and again %llu, "
                "behind a new name %llu\n", one, first, second, again, behind);
    CHECK(one != 0 && first == one && second == one && again == 0 && behind == one);
    for (const auto& order : book.orders())
        CHECK((order.team == team) == (order.terms.group.name == "pair"));
}

// Both orders of a pair are sent anew again and again. Each asks for its member once, and again
// only when a member has left its group or a group has got or lost a name since.
void asks_for_its_member_once() {
    Book book;
    const auto open = [&](const char* name) {
        book.open({om::Group::Reduce, name}, om::Side::Buy, 1, {om::Price::Limit, 90});
        return book.calls;
    };
    const auto asked = [&] {
        const auto before = book.rows_touched();
        for (int i = 0; i < 2; ++i) {
            std::size_t slot = 0; // the older one
            while (book.orders()[slot].terms.group.name != "pair") ++slot;
            book.move(slot, 1, {om::Price::Limit, 90});
        }
        return book.rows_touched() - before;
    };
    open("pair");
    open("pair");
    const auto settles = [&](std::uint64_t first) {
        const auto one = asked(), two = asked(), three = asked();
        std::printf("members asked for, both sent anew three times: %llu, %llu, %llu\n", (unsigned long long)one,
                    (unsigned long long)two, (unsigned long long)three);
        CHECK(one == first && two == first && three == 0);
    };
    settles(2); // they join by the name first
    const auto other = open("other");
    settles(2); // a new name: they join once more
    open("other");
    settles(0); // that name was there already
    book.cancel_order(*book.row(other));
    CHECK(asked() == 2 && asked() == 0); // one has left, the names are the same
}

// A program sends each of its closes anew behind one bar. The last one costs what the first
// one does, however many have gone before it.
std::uint64_t last_of(int closes) {
    Book book;
    book.open({}, om::Side::Buy, 1);
    REQUIRE(book.jump(100).size() == 1);
    book.start_calculation(100);
    for (int i = 0; i < closes; ++i) book.close({}, om::Side::Sell, 1, {om::Price::Limit, 110}, {}, true);
    CHECK(book.quiet(91, 109, true));
    book.pass_print(100);
    book.meet_lots();
    book.start_calculation(100);
    std::uint64_t rows = 0;
    for (int i = 0; i < closes; ++i) {
        const auto oldest = book.orders().front().terms.key.number();
        const auto before = book.rows_touched();
        book.move(*book.row(oldest, 0), 1, {om::Price::Limit, 110});
        rows = book.rows_touched() - before;
    }
    CHECK(book.quiet(91, 109, true) && book.unmet() == std::size_t(closes));
    // The one that was sent anew first trades first.
    const auto fills = book.jump(110);
    CHECK(!fills.empty() && fills[0].terms.key == om::Name(book.calls - closes + 1) && book.held() == 0);
    return rows;
}

void costs_the_same_behind_the_others() {
    const auto few = last_of(10), many = last_of(1000);
    std::printf("rows touched by the last close sent anew: %llu of ten and %llu of a thousand\n",
                (unsigned long long)few, (unsigned long long)many);
    CHECK(few == 1 && many == 1); // its own
}

// Whatever row the search for an order begins at.
void finds_an_order_from_every_row() {
    Book book;
    for (const double level : {90, 91, 92}) book.open({}, om::Side::Buy, 1, {om::Price::Limit, level});
    for (std::size_t from = 0; from < 5; ++from) {
        for (std::uint64_t key = 1; key < 4; ++key) CHECK(book.row(key, from) == key - 1);
        CHECK(!book.row(4, from));
    }
    CHECK(!Book().row(1, 0));
}

// What has moved waits at its new price alone.
void leaves_its_old_price() {
    Book held;
    hold(held);
    CHECK(held.quiet(91, 109, true));
    move_both(held, 1);
    CHECK(held.quiet(90, 110, true) && !held.quiet(89, 110, true) && !held.quiet(90, 111, true));
    CHECK(held.jump(110).empty() && held.jump(111).size() == 1 && held.held() == 0);

    Book flat;
    flat.open({}, om::Side::Buy, 1, {om::Price::Limit, 90});
    flat.start_calculation(100);
    CHECK(flat.quiet(91, 100, true) && !flat.quiet(90, 100, true));
    flat.move(0, 1, {om::Price::Limit, 85});
    CHECK(flat.quiet(86, 100, true) && !flat.quiet(85, 100, true));
    flat.move(0, 1, {om::Price::Limit, 95});
    CHECK(flat.quiet(96, 100, true) && !flat.quiet(95, 100, true));
    CHECK(flat.jump(96).empty() && flat.jump(95).size() == 1 && flat.held() == 1);
}

// At 100 a stop waits ten away, for the two units held or for two to be bought. Five away on
// the other side it is due at the next price, whichever that is. Back before that price comes
// it waits where it was, also when somebody has asked in between.
void goes_past_the_price(bool holds, bool asked, bool back) {
    const double way = holds ? -1 : 1, wait = 100 + way * 10, past = 100 - way * 5;
    Book book;
    if (holds) {
        hold(book);
    } else {
        book.open({}, om::Side::Buy, 2, {om::Price::Stop, wait});
        book.start_calculation(100);
    }
    CHECK(book.quiet(91, 109, true));
    book.pass_print(100);
    book.meet_lots();
    book.start_calculation(100);
    book.move(0, 2, {om::Price::Stop, past});
    if (asked) CHECK(!book.quiet(100, 100, true) && !book.quiet(91, 109, true));
    if (back) book.move(book.orders().size() - 1, 2, {om::Price::Stop, wait});
    CHECK(book.quiet(91, 109, true) == back && book.quiet(100, 100, true) == back);
    CHECK(!book.quiet(std::min(wait, 100.0), std::max(wait, 100.0), true));

    if (back) CHECK(book.jump(100).empty());
    const auto fills = book.jump(back ? wait : 100);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].price == (back ? wait : 100) && fills[0].steps == 2);
    CHECK(book.held() == (holds ? 0 : 2) && book.orders().empty());
}

// An order that is sent anew at its own price stands behind the others, under another
// name. Behind one that is cancelled the others move up. A call finds each order by its
// name where it stands now.
void is_found_by_name() {
    Book book;
    for (int i = 0; i < 20; ++i) book.open({}, om::Side::Buy, 1, {om::Price::Limit, 90});
    const auto all_found = [&] {
        bool found = true;
        // A book that is asked this often keeps a table of the names.
        for (int times = 0; times < 10; ++times)
            for (std::size_t row = 0; row < book.orders().size(); ++row) {
                std::vector<std::size_t> places;
                book.each_order(book.orders()[row].terms.lot_id,
                                [&](std::size_t place, const om::Order&) { places.push_back(place); });
                found &= places == std::vector{row};
            }
        return found;
    };
    CHECK(book.quiet(91, 109, true) && all_found());
    const auto times = book.bands_drawn();
    book.move(3, 1, book.orders()[3].sent);
    CHECK(book.quiet(91, 109, true) && book.bands_drawn() == times);
    CHECK(book.orders().back().terms.key == om::Name(book.calls) && all_found());
    // One that waits farther out than another leaves the bounds of the prices as they are.
    for (const double level : {80, 90}) book.open({}, om::Side::Buy, 1, {om::Price::Limit, level});
    CHECK(book.quiet(91, 109, true) && all_found());
    book.cancel_order(20);
    CHECK(book.orders().size() == 21 && all_found());
}

// All that a book keeps between two calls.
std::string words(const om::State& state) {
    std::ostringstream out;
    out.precision(17);
    const auto maybe = [&](const std::optional<double>& value) {
        if (value) out << ' ' << *value;
        else out << " -";
    };
    out << "tail " << state.tail << " here " << state.here;
    for (const auto& order : state.orders) {
        out << "\norder " << order.place << " key " << order.terms.key << " group "
            << int(order.terms.group.kind) << order.terms.group.name << " team " << order.team
            << (order.side == om::Side::Buy ? " buys " : " sells ") << order.steps << " at "
            << int(order.price.kind) << ' ' << order.price.level << ' ' << order.price.limit
            << " scope " << (order.close ? order.close->id.text() : "none") << " armed " << order.armed
            << " no side " << order.no_side << " lowered " << order.lowered << " leg "
            << int(order.first_leg) << " from " << int(order.terms.from);
    }
    for (const auto& lot : state.lots) {
        out << "\nlot " << lot.number << " id " << lot.id << " units " << lot.steps << " spent "
            << lot.spent.size();
        for (const auto& x : lot.exits) {
            out << "\n  exit " << x.number << " key " << x.terms.key << " cover " << x.cover << " team "
                << x.team << " plan " << x.plan << " made " << x.made << " asleep " << x.asleep
                << " trail " << x.trail.place << ' ' << int(x.trail.halt);
            maybe(x.trail.best);
            for (const auto work : x.work) {
                out << " | " << int(work.kind);
                maybe(work.level);
                out << ' ' << work.place << ' ' << work.steps << ' ' << int(work.first_leg) << ' '
                    << (work.reservation ? work.reservation->units : -1) << ' '
                    << (work.last_call ? work.last_call->units : -1);
            }
        }
    }
    for (const auto& cover : state.cover)
        out << "\ncover " << cover.number << " key " << cover.terms.key << " waits " << cover.waiting;
    for (const auto row : state.book) out << "\nbook " << row.lot << ' ' << row.id << ' ' << row.steps;
    return out.str();
}

std::string words(const om::Fills& fills) {
    std::ostringstream out;
    out.precision(17);
    for (const auto fill : fills)
        out << fill.terms.key << (fill.side == om::Side::Buy ? " buys " : " sells ") << fill.steps << " at "
            << fill.price << " opens " << fill.opened << " lot " << fill.lot << " place " << fill.place
            << " team " << fill.team << " left " << fill.left << " refused " << int(fill.refused) << '\n';
    return out.str();
}

// What was still to come to a lot when an order that has nothing to do with it left.
struct Kinds {
    int cancelled = 0, sent = 0, called = 0, in_round = 0;
    int asleep = 0;   // an exit behind a close that has not traded
    int spent = 0;    // an exit whose reservation is over
    int unfilled = 0; // an exit at market that got no units
    int started = 0;  // a trail that gets or loses its claim
    int cut = 0;      // an exit that gets other units
    int quiet = 0;    // a bar on whose way nothing happened
    int kept = 0;     // such a bar behind orders that were sent anew, with the band from before
};

// The same calls on two books, one of which forgets.
struct Twins {
    explicit Twins(unsigned seed) : seed(seed), dice(seed) {}
    const unsigned seed;
    std::mt19937 dice;
    int step = 0;
    Book now{false}, whole{true};
    Kinds kinds;

    int roll(int sides) { return int(dice() % unsigned(sides)); }
    double level() { return 90 + roll(21); }
    om::Side side() { return roll(4) ? om::Side::Buy : om::Side::Sell; }
    om::Group group() {
        static const om::Group groups[] = {{}, {}, {om::Group::Cancel, "a"}, {om::Group::Reduce, "a"},
                                           {om::Group::ReduceAll, "a"}, {om::Group::Reduce, "b"}};
        return groups[roll(6)];
    }
    om::Price price() {
        const double first = level(), second = level();
        switch (roll(3)) {
        case 0: return {om::Price::Limit, first};
        case 1: return {om::Price::Stop, first};
        default: return {om::Price::StopLimit, first, second};
        }
    }
    om::Scope scope() {
        const auto& lots = now.lots();
        return lots.empty() || roll(2) ? om::Scope{} : om::Scope{lots[roll(int(lots.size()))].id};
    }
    std::vector<om::Leg> legs() {
        const double below = 90 + roll(10), above = 101 + roll(10), offset = 1 + roll(3);
        switch (roll(6)) {
        case 0: return {{om::Price::Stop, below}};
        case 1: return {{om::Price::Limit, above}};
        case 2: return {{om::Price::Stop, below}, {om::Price::Limit, above}};
        case 3: return {{om::Price::Market}};
        default: return {{om::Price::Trail, above - 5, false, offset}};
        }
    }

    template<class Act> void both(const char* name, Act act) {
        act(now);
        act(whole);
        same(name, words(now.state()), words(whole.state()));
    }
    void same(const char* name, const std::string& ours, const std::string& theirs) {
        if (ours == theirs) return;
        std::printf("seed %u, step %d, %s\nnow: %s\nafter a look at everything: %s\n", seed, step, name,
                    ours.c_str(), theirs.c_str());
        REQUIRE(ours == theirs);
    }

    void tally(const om::Lots& before) {
        bool asleep = false, spent = false, unfilled = false, started = false, cut = false;
        for (const auto& lot : before) {
            spent |= !lot.spent.empty();
            for (const auto& x : lot.exits) {
                asleep |= x.asleep;
                unfilled |= x.legs.front().kind == om::Price::Market
                    && (x.work.empty() || !x.work.front().steps);
                for (const auto& later : now.lots())
                    for (const auto& y : later.exits) {
                        if (y.number != x.number) continue;
                        started |= (x.trail.place != 0) != (y.trail.place != 0);
                        cut |= !x.asleep && x.made != y.made;
                    }
            }
        }
        kinds.asleep += asleep;
        kinds.spent += spent;
        kinds.unfilled += unfilled;
        kinds.started += started;
        kinds.cut += cut;
    }

    void call_again(Book& book, std::size_t slot, om::Steps units, om::Price at,
                    om::From from = om::From::NextPoint) {
        const bool called = book.call_again(slot, units, at, from);
        kinds.called += called && &book == &now;
    }

    // One order leaves the queue, is sent anew at a price or called again under its key.
    void change_order() {
        if (now.orders().empty()) return;
        const auto slot = std::size_t(roll(int(now.orders().size())));
        const auto before = now.lots();
        const bool anew = now.orders()[slot].price.kind != om::Price::Market && roll(3);
        if (anew && roll(2)) {
            const om::Steps units = 1 + roll(3);
            auto at = now.orders()[slot].sent;
            at.level = level();
            both("called again", [&](Book& book) { call_again(book, slot, units, at); });
        } else if (anew) {
            // Most programs send it under the same group.
            const auto next = roll(3) ? now.orders()[slot].terms.group : group();
            const om::Steps units = 1 + roll(3);
            const auto at = price();
            both("sent anew", [&](Book& book) { book.send_anew(slot, next, units, at); });
            ++kinds.sent;
        } else {
            both("cancelled", [&](Book& book) { book.cancel_order(slot); });
            ++kinds.cancelled;
        }
        tally(before);
    }

    // Bars on whose way nothing can happen. Behind each a program sends some of its orders
    // anew, half of them at the prices they have.
    void quiet_bars() {
        bool sent = false;
        for (int bars = 1 + roll(4); bars--;) {
            const double here = now.state().here, low = here - roll(4), high = here + roll(4);
            const auto before = now.bands_drawn();
            const bool ours = now.quiet(low, high, true), theirs = whole.quiet(low, high, true);
            same("is the bar quiet", ours ? "yes" : "no", theirs ? "yes" : "no");
            if (!ours) return;
            ++kinds.quiet;
            kinds.kept += std::exchange(sent, false) && now.bands_drawn() == before;
            both("a quiet bar", [&](Book& book) {
                book.pass_print(here);
                book.meet_lots();
                book.start_calculation(here);
            });
            for (auto left = now.orders().size(); left--;) {
                const auto slot = std::size_t(roll(int(now.orders().size())));
                auto at = now.orders()[slot].sent;
                if (at.kind == om::Price::Market || !roll(3)) continue;
                if (!roll(8)) at = price();
                else if (roll(2)) at.level = level();
                const om::Steps units = 1 + roll(3);
                if (roll(2)) both("moved", [&](Book& book) { book.move(slot, units, at); });
                else both("called again behind a bar", [&](Book& book) { call_again(book, slot, units, at); });
                sent = true;
            }
        }
    }

    // The price goes on. A program can answer the first fill with a change of its own.
    void move() {
        const double to = level();
        const int way = roll(3), pick = roll(8), answer = roll(4);
        const bool answers = roll(2);
        const om::Steps units = 1 + roll(3);
        const auto at = price();
        const auto next = group();
        const auto walk = [&](Book& book) {
            bool due = answers;
            const auto receive = [&](const om::Order& order, double raw, double price,
                                     const Book::Preferred& first, const Book::Take& take,
                                     std::size_t peers) {
                Book::as_placed(order, raw, price, first, take, peers);
                if (!std::exchange(due, false) || book.orders().empty()) return;
                const auto slot = std::size_t(pick) % book.orders().size();
                kinds.in_round += &book == &now;
                const bool priced = book.orders()[slot].price.kind != om::Price::Market;
                if (priced && !answer) call_again(book, slot, units, at, om::From::ThisPoint);
                else if (priced && answer == 1) book.send_anew(slot, next, units, at);
                else book.cancel_order(slot);
            };
            book.in_round = true;
            const auto fills = way == 0 ? book.jump(to, receive) : book.point(to, way == 1, receive);
            book.in_round = false;
            return words(fills);
        };
        const auto ours = walk(now), theirs = walk(whole);
        same("fills", ours, theirs);
        same("a price", words(now.state()), words(whole.state()));
        both("a calculation", [&](Book& book) { book.start_calculation(to); });
    }

    // A sale from the first lot lowers the exit that claims the whole second one. That exit
    // trades and leaves a unit there. The next call has nothing to do with the lot, and its
    // look gives the unit to the trail that had no claim behind the exit.
    void frees_a_claim() {
        const om::Group alike{om::Group::Reduce, "a"};
        const auto all = pineforge::QuantityIntent::all();
        both("two lots", [](Book& b) {
            b.open({}, om::Side::Buy, 1);
            b.open({}, om::Side::Buy, 2);
            b.jump(100);
            b.start_calculation(100);
        });
        const om::Scope first{now.lots().at(0).id}, second{now.lots().at(1).id};
        both("a sale, two exits and an order far away", [&](Book& b) {
            b.close(alike, om::Side::Sell, 1, {om::Price::Limit, 104}, first);
            b.protect_lots(b.call(alike), second, all, {{om::Price::Limit, 105}});
            b.protect_lots(b.call(), second, all, {{om::Price::Trail, 110, false, 1}});
            b.open({}, om::Side::Buy, 1, {om::Price::Limit, 90});
        });
        both("the sale and the first exit trade", [](Book& b) {
            b.jump(104);
            b.jump(105);
            b.start_calculation(105);
        });
        const auto before = now.lots();
        both("the order far away cancelled", [](Book& b) { b.cancel_order(0); });
        tally(before);
    }

    void play() {
        if (seed % 4 == 0) frees_a_claim();
        for (step = 0; step < 60; ++step) {
            const auto way = side();
            const om::Steps units = 1 + roll(3);
            const auto at = price();
            const auto own = group();
            const auto of = scope();
            const auto out = now.held() > 0 ? om::Side::Sell : om::Side::Buy;
            const bool waits = !now.held() || !roll(3);
            const auto with = legs();
            // Two exits of one key that take from a lot once count as one. When the first has
            // traded and left some of the lot, the second stands there till the next look.
            const bool once = roll(2);
            const auto wish = !once && roll(2) ? pineforge::QuantityIntent::all()
                                               : pineforge::QuantityIntent::units(1);
            const std::uint64_t number = roll(2);
            const auto pick = roll(8);
            switch (roll(14)) {
            case 0: both("an opening", [&](Book& b) { b.open(own, way, units); }); break;
            case 1:
            case 2: both("an opening at a price", [&](Book& b) { b.open(own, way, units, at); }); break;
            case 3:
                both("a close at a price", [&](Book& b) { b.close(own, out, units, at, of, waits); });
                break;
            case 4:
                both("a close", [&](Book& b) {
                    b.place(b.closing(b.call(), of, pineforge::QuantityIntent::units(double(units))));
                });
                break;
            case 5: both("a close without its size", [&](Book& b) { b.sleep(of); }); break;
            case 6:
            case 7:
                both("exits", [&](Book& b) {
                    auto terms = b.call(own);
                    // "An exit's group always reduces." (docs/order-machine.md, rule 14.)
                    if (own.kind != om::Group::None) terms.group.kind = om::Group::Reduce;
                    if (once) terms.key = "one";
                    terms.once_per_lot = once;
                    b.protect_lots(std::move(terms), of, wish, with, number);
                });
                break;
            case 8:
                if (now.cover().empty()) break;
                both("exits cancelled", [&](Book& b) {
                    b.forget();
                    b.remove(b.cover()[std::size_t(pick) % b.cover().size()].number);
                });
                break;
            case 9: move(); break;
            case 10:
            case 11: quiet_bars(); break;
            default: change_order();
            }
        }
    }
};

void leaves_the_same_book() {
    Kinds all;
    for (unsigned seed = 1; seed <= 400; ++seed) {
        Twins twins(seed);
        twins.play();
        const auto& one = twins.kinds;
        all.cancelled += one.cancelled;
        all.sent += one.sent;
        all.called += one.called;
        all.in_round += one.in_round;
        all.asleep += one.asleep;
        all.spent += one.spent;
        all.unfilled += one.unfilled;
        all.started += one.started;
        all.cut += one.cut;
        all.quiet += one.quiet;
        all.kept += one.kept;
    }
    std::printf("cancelled %d, sent anew %d, called again %d, in a round %d; with an exit asleep %d, a spent "
                "one %d, one at market without units %d, a trail's claim %d, other units %d\n",
                all.cancelled, all.sent, all.called, all.in_round, all.asleep, all.spent, all.unfilled,
                all.started, all.cut);
    std::printf("quiet bars %d, with the band from before the orders %d\n", all.quiet, all.kept);
    CHECK(all.cancelled && all.sent && all.called && all.in_round);
    CHECK(all.asleep && all.spent && all.unfilled && all.started && all.cut);
    CHECK(all.quiet && all.kept);
}

// An order that has its turn has left the queue. Its successor takes the next place.
void has_its_turn() {
    Book book;
    book.open({}, om::Side::Buy, 2);
    book.jump(100);
    book.close({}, om::Side::Sell, 2, {om::Price::Limit, 105});
    const auto older = book.calls;
    const auto fills = book.jump(105, [&](const om::Order& order, double, double price,
                                          const Book::Preferred& first, const Book::Take& take, std::size_t) {
        take(1, price, first, {}, {});
        CHECK(order.terms.key == om::Name(older) && !book.row(older));
        book.close({}, om::Side::Sell, 1, {om::Price::Limit, 106});
    });
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].steps == 1 && book.held() == 1);
    REQUIRE(book.orders().size() == 1);
    CHECK(book.orders()[0].terms.key == om::Name(book.calls) && book.orders()[0].steps == 1);
    CHECK(book.jump(106).size() == 1 && book.held() == 0 && book.orders().empty());
}

// While a limit gives calls no order, an exit stays as it was made, also when a sale has cut
// its lot. The end of the limit changes nothing in the book, but the next cancel looks again.
void looks_again_behind_a_limit() {
    om::Limits::Terms one_fill_a_day;
    one_fill_a_day.day_fills = 1;
    one_fill_a_day.left_to_calls = 0;
    om::Limits limits(one_fill_a_day);
    Book book(false, &limits);
    book.open({}, om::Side::Buy, 5);
    REQUIRE(book.jump(100).size() == 1);
    book.protect_lots(book.call(), {}, pineforge::QuantityIntent::all(), {{om::Price::Limit, 120}});
    book.open({}, om::Side::Sell, 3, {om::Price::Limit, 110});
    book.open({}, om::Side::Buy, 1, {om::Price::Limit, 40});
    book.open({}, om::Side::Buy, 1, {om::Price::Limit, 41});
    limits.filled(1000);
    REQUIRE(book.jump(110).size() == 1 && book.held() == 2);
    book.start_calculation(110);
    const auto units_behind_a_cancel = [&] {
        book.cancel_order(book.orders().size() - 1);
        return book.lots().at(0).exits.at(0).made;
    };
    CHECK(units_behind_a_cancel() == 5);
    limits.start_day(1, 1000);
    CHECK(units_behind_a_cancel() == 2);
    CHECK(book.jump(120).size() == 1 && book.held() == 0 && book.orders().empty());
}

no::Request priced(no::Request request, no::Trigger trigger) {
    request.trigger = trigger;
    return request;
}

void only_the_new_one_trades(const Host& host, double price) {
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].request().label == "new");
    near(fills[1].resolved_price, price);
    near(host.physical_position().signed_units, 0);
}

// The trail runs from 110 and would sell at 108. A stop at 90 takes its place.
void was_a_trail(bool keeps_handle) {
    Host host;
    no::RequestHandle close;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
        if (h.calculations == 2) close = put(h, priced(reduce(1, "old"), no::Trail{2}));
        if (h.calculations != 4) return;
        no::ReplaceOptions options;
        options.keep_handle = keeps_handle;
        const auto result = h.replace(close, priced(reduce(1, "new"), no::Stop{90}), options);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        CHECK((*result.successor == close) == keeps_handle);
    };
    run(host, spec("was-a-trail"), {100, 100, 110, 110, 105, 90});
    only_the_new_one_trades(host, 90);
}

// The stop at 90 waits for the opening at 95. Before that, a target at 105 that waits
// for nobody takes its place.
void was_a_waiting_child() {
    Host host;
    no::RequestHandle child;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            const auto entry = put(h, priced(tx(1), no::Limit{95}));
            auto stop = priced(reduce(1, "old"), no::Stop{90});
            stop.owner = no::WaitForApplied{entry};
            child = put(h, stop);
        }
        if (h.calculations == 2) {
            const auto result = h.replace(child, priced(reduce(1, "new"), no::Limit{105}));
            REQUIRE(result.status == no::ReplaceStatus::Replaced);
        }
    };
    run(host, spec("was-a-waiting-child"), {100, 100, 95, 89, 105});
    only_the_new_one_trades(host, 105);
}

} // namespace

int main() {
    test("costs the same in every book", costs_the_same_in_every_book);
    test("rows stand still", rows_stand_still);
    test("keeps the band", [] { keeps_the_band(0); });
    test("keeps the band of an order that moves", [] { keeps_the_band(1); });
    test("keeps the band of entries called again", keeps_the_band_of_entries);
    test("leaves its old price", leaves_its_old_price);
    test("finds its group once", finds_its_group_once);
    test("asks for its member once", asks_for_its_member_once);
    test("costs the same behind the others", costs_the_same_behind_the_others);
    test("finds an order from every row", finds_an_order_from_every_row);
    test("is found by its name", is_found_by_name);
    test("leaves the same book", leaves_the_same_book);
    test("has its turn", has_its_turn);
    test("looks again behind a limit", looks_again_behind_a_limit);
    test("was a trail", [] { was_a_trail(false); });
    test("was a trail, handle kept", [] { was_a_trail(true); });
    test("was a waiting child", was_a_waiting_child);
    for (const bool holds : {true, false})
        for (const bool asked : {true, false})
            for (const bool back : {true, false})
                test("goes past the price", [&] { goes_past_the_price(holds, asked, back); });
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
