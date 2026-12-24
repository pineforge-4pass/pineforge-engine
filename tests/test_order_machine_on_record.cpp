#include <orders/call.hpp>

#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;
using pine::orders::Leg;
using pineforge::QuantityIntent;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

const Group group{Group::Reduce, "pair"};
const Call take{"take", "take", 0, 0, From::NextPoint, group};

Machine holding(Side side = Side::Buy, Money* money = nullptr, const Limits* limits = nullptr) {
    Machine m({1, 1}, money, limits);
    m.start_calculation(641);
    m.order({"lot", "lot"}, side, 37);
    require(m.jump(641).size() == 1 && m.held() == (side == Side::Buy ? 37 : -37), "missing opening");
    m.start();
    return m;
}

const Exit& first(const Machine& m) {
    return m.lots().at(0).exits.at(0);
}

void reduce_to_zero(Machine& m, const char* id = "add") {
    const auto side = m.held() > 0 ? Side::Buy : Side::Sell;
    const double price = side == Side::Buy ? 653 : 629;
    m.order({id, id, 0, 0, From::NextPoint, group}, side, 13, {Price::Stop, price});
    const auto fills = m.point(price);
    require(fills.size() == 1 && fills[0].terms.key == id
            && first(m).work.at(0).steps == 0, "group did not take the order to zero");
    m.start();
}

// The rule is recorded on TradingView; the prices here are our own.
void same_terms_at_zero() {
    auto m = holding();
    const auto offer = [&](std::size_t text) {
        m.exit(take, {"lot"}, QuantityIntent::units(17), {{Price::Limit, 683, false, 0, text}});
    };
    offer(41);
    const auto place = first(m).work.at(0).place;
    reduce_to_zero(m);
    offer(41);
    const auto& x = first(m);
    require(x.work[0].place == place && x.work[0].steps == 0 && m.leg_text(x, 0) == 41,
            "repeat changed the empty order");
    offer(53);
    offer(41);
    const auto fills = m.point(683);
    require(fills.size() == 1 && fills[0].steps == 17 && m.sender(fills[0]).text == 53,
            "the old comment replaced the working comment");
}

// The rule is recorded on TradingView; the prices here are our own.
void same_grant() {
    auto m = holding();
    const auto bid = [&](double wish) {
        m.exit(take, {"lot"}, QuantityIntent::units(wish), {{Price::Stop, 619}});
    };
    bid(47);
    reduce_to_zero(m);
    bid(59);
    require(first(m).work[0].steps == 0, "larger request restored the cut");
    bid(23);
    const auto place = first(m).work[0].place;
    bid(61);
    require(first(m).plan == 61 && first(m).work[0].place == place
            && first(m).work[0].steps == 23, "compared the request instead of the grant");
}

// The rule is recorded on TradingView; the prices here are our own.
void one_price_changes() {
    auto m = holding();
    const auto bracket = [&](Leg limit) {
        m.exit(take, {"lot"}, QuantityIntent::units(17),
               {limit, {Price::Stop, 607, false, 0, 71}});
    };
    const Leg original{Price::Limit, 691, false, 0, 43};
    bracket(original);
    reduce_to_zero(m);
    const auto stop = first(m).work.at(1).place;
    bracket({Price::Limit, 31, true, 0, 73});
    const auto limit = first(m).work[0].place;
    bracket(original);
    const auto& work = first(m).work;
    require(work[0].place == limit && work[0].level == 672
            && work[1].place == stop && work[1].steps == 0, "the legs shared a record");
    const auto fills = m.point(672);
    require(fills.size() == 1 && m.sender(fills[0]).text == 73, "lost the new limit");
}

// The rule is recorded on TradingView; the prices here are our own.
void back_to_old_terms() {
    auto m = holding();
    const auto original = [&] {
        m.exit(take, {"lot"}, QuantityIntent::units(19), {{Price::Stop, 601, false, 0, 47}});
    };
    original();
    m.exit({"rest", "rest"}, {"lot"}, QuantityIntent::all(), {{Price::Limit, 709}});
    reduce_to_zero(m);
    auto replacement = take;
    replacement.ref = 83;
    m.exit(replacement, {"lot"}, QuantityIntent::units(11), {{Price::Stop, 617, false, 0, 97}});
    const auto place = first(m).work[0].place;
    require(m.lots()[0].exits[1].made == 26, "neighbour missed the smaller plan");
    original();
    original();
    require(m.lots()[0].exits[1].made == 18, "neighbour missed the repeated plan");
    const auto fills = m.point(617);
    require(fills.size() == 1 && fills[0].place == place && fills[0].steps == 11
            && fills[0].price == 617 && m.sender(fills[0]).text == 97 && m.sender(fills[0]).ref == 83,
            "returning to the record displaced the new stop");
}

// The rule is recorded on TradingView; the prices here are our own.
void neighbour_gets_units_back() {
    auto m = holding();
    const auto reserve = [&](double units) {
        m.exit(take, {"lot"}, QuantityIntent::units(units), {{Price::Stop, 611}});
    };
    reserve(23);
    m.exit({"rest", "rest", 0, 0, From::NextPoint, group}, {"lot"},
           QuantityIntent::all(), {{Price::Limit, 701}});
    reduce_to_zero(m);
    reserve(11);
    reserve(23);
    const auto fills = m.point(701);
    require(fills.size() == 1 && fills[0].terms.key == "rest" && fills[0].steps == 26,
            "the older plan replaced the neighbour's working size");
}

// The rule is recorded on TradingView; the prices here are our own.
void cut_and_repeat() {
    auto m = holding();
    const auto stop = [&](std::size_t text) {
        m.exit(take, {"lot"}, QuantityIntent::units(17), {{Price::Stop, 593, false, 0, text}});
    };
    stop(79);
    m.order({"cut", "cut", 0, 0, From::NextPoint, group}, Side::Sell, 23,
            {Price::Limit, 661});
    const auto cut = m.point(661);
    require(cut.size() == 1 && m.held() == 14 && first(m).work[0].steps == 0,
            "the cut brought the stop back");
    m.start();
    stop(89);
    stop(79);
    const auto fills = m.point(593);
    require(fills.size() == 1 && fills[0].steps == 14 && m.sender(fills[0]).text == 89,
            "the record missed the cut of the lot");
}

// The rule is recorded on TradingView; the prices here are our own.
void one_lot_looks() {
    auto m = holding();
    m.order({"other", "other"}, Side::Buy, 29);
    require(m.jump(647).size() == 1, "missing second opening");
    m.start();
    const auto stop = [&](double price) {
        m.exit(take, {}, QuantityIntent::units(17), {{Price::Stop, price}});
    };
    stop(613);
    reduce_to_zero(m);
    stop(629);
    m.exit({"later", "later"}, {"lot"}, QuantityIntent::all(), {{Price::Limit, 719}});
    stop(613);
    require(first(m).work[0].level == 613
            && m.lots().at(1).exits.at(0).work.at(0).level == 629,
            "reviewing one lot changed the other lot's record");
}

// Derived, not measured: use holding() and reduce_to_zero() for the opening
// and add, cut_and_repeat's 661 for the cut and neighbour_gets_units_back's
// 701 for the tied limits.
double shared_limit(const Machine& m) {
    return m.held() > 0 ? 701 : 581; // 60 ticks from the opening in either direction
}

void call_x(Machine& m, double units) {
    m.exit({"X", "X", 0, 0, From::NextPoint, group}, {"lot"},
           QuantityIntent::units(units), {{Price::Limit, shared_limit(m)}});
}

// Rule 14. Only the group cuts X. Put the sale and both
// markers on the added lot so none of them reviews X's lot.
Machine after_group_cut(Side side = Side::Buy, Money* money = nullptr, const Limits* limits = nullptr) {
    auto m = holding(side, money, limits);
    const double price = side == Side::Buy ? 661 : 621;
    call_x(m, 14);
    reduce_to_zero(m);
    call_x(m, 26);
    m.exit({"F", "F"}, {"add"}, QuantityIntent::units(1), {{Price::Limit, shared_limit(m)}});
    m.exit({"cut", "cut", 0, 0, From::NextPoint, group}, {"add"},
           QuantityIntent::units(5), {{Price::Limit, price}});
    const auto cut = m.point(price);
    require(cut.size() == 1 && cut[0].terms.key == "cut" && cut[0].steps == 5,
            "missing grouped sale");
    m.start();
    m.exit({"M", "M"}, {"add"}, QuantityIntent::units(3), {{Price::Limit, shared_limit(m)}});
    const auto& x = first(m);
    const auto& order = x.work.at(0);
    const auto& record = order.reservation;
    require(x.made == 26 && order.steps == 21 && record && record->units == 14,
            "expected X cut to 21 from 26 with 14 on record");
    return m;
}

void expect_after_f(Machine& m, const char* second, Steps second_units,
                    const char* third, Steps third_units) {
    const auto fills = m.point(shared_limit(m));
    require(fills.size() == 3 && fills[0].terms.key == "F" && fills[0].steps == 1,
            "expected three fills with F selling one first");
    require(fills[1].terms.key == second && fills[2].terms.key == third,
            "X and M filled in the wrong order");
    require(fills[1].steps == second_units && fills[2].steps == third_units,
            "wrong units for X or M");
}

// Rule 10. The neighbour alone makes the lot look.
void look_after_cut() {
    auto m = after_group_cut();
    // Derived, not measured: the later limit from one_lot_looks.
    m.exit({"later", "later"}, {"lot"}, QuantityIntent::all(), {{Price::Limit, 719}});
    expect_after_f(m, "M", 3, "X", 26);
}

// Rule 11b. The last call asked for 26, but the record still says 14.
void direct_repeat_after_cut() {
    for (auto side : {Side::Buy, Side::Sell}) for (bool fifo : {true, false}) {
        Account account({1, 1}, {100000, 1, 1, 1, Terms::Percent, 0, fifo});
        auto m = after_group_cut(side, &account);
        const auto place = first(m).work[0].place;
        call_x(m, 26);
        // expectation corrected: M 3, X 26 -> X 21, M 3, because rule 11b
        // keeps the reduced order (26 - 5) at its place ahead of M.
        require(first(m).work[0].place == place, "direct repeat moved the cut order");
        expect_after_f(m, "X", 21, "M", 3);
    }
}

// The rule is recorded on TradingView; the prices here are our own. The repeat leaves the 14 on
// record. So the neighbour's look makes X anew with all its 26 units, behind M.
void look_after_the_repeat() {
    auto m = after_group_cut();
    call_x(m, 26);
    m.exit({"later", "later"}, {"lot"}, QuantityIntent::all(), {{Price::Limit, 719}});
    // expectation corrected: X 21, M 3 -> M 3, X 26, because a call that repeats the last one
    // leaves what is on record as it was.
    expect_after_f(m, "M", 3, "X", 26);
}

void bracket(Machine& m, double limit, double units) {
    m.exit(take, {"lot"}, QuantityIntent::units(units), {{Price::Limit, limit}, {Price::Stop, 607}});
}

// A sale of the group from the added lot. It lowers the exit on the other lot and brings that
// lot no look.
void lower(Machine& m, const char* id, double units, double price) {
    m.exit({id, id, 0, 0, From::NextPoint, group}, {"add"}, QuantityIntent::units(units),
           {{Price::Limit, price}});
    const auto fills = m.point(price);
    require(fills.size() == 1 && fills[0].terms.key == id && fills[0].steps == units,
            "missing grouped sale");
    m.start();
}

// Derived, not measured. The limit moves. The stop is what the last call asked for, so it keeps
// its place and the units it has left.
void last_call_of_each_price() {
    auto m = holding();
    bracket(m, 691, 14);
    reduce_to_zero(m);
    bracket(m, 691, 26);
    lower(m, "cut", 5, 661);
    const auto stop = first(m).work.at(1).place;
    bracket(m, 683, 26);
    const auto& work = first(m).work;
    require(work[0].level == 683 && work[0].steps == 26, "the moved limit missed its units");
    require(work[1].place == stop && work[1].steps == 26 - 5, "the moved limit remade the stop");
    const auto fills = m.point(607);
    require(fills.size() == 1 && fills[0].steps == 26 - 5, "wrong stop fill");
}

// Derived, not measured. The stop is at zero, but the limit has units, so the group has not
// emptied the exit. The next call goes on record for both, and the one after it, for six again,
// makes both anew.
void one_price_at_zero() {
    auto m = holding();
    m.order({"add", "add"}, Side::Buy, 13);
    require(m.jump(641).size() == 1, "missing second opening");
    m.start();
    bracket(m, 691, 6);
    lower(m, "one", 2, 655);
    bracket(m, 683, 6);
    lower(m, "two", 4, 659);
    require(first(m).work.at(0).steps == 2 && first(m).work.at(1).steps == 0,
            "NOT COMPARED: expected the stop alone at zero");
    bracket(m, 683, 9);
    lower(m, "three", 4, 663);
    bracket(m, 683, 6);
    const auto fills = m.point(607);
    require(fills.size() == 1 && fills[0].steps == 6, "the stop at zero kept its older record");
}

// Derived, not measured. A better price of the trail makes both orders anew with all their units:
// the stop, because it moves, and the limit, because 14 is still on record for it.
void better_price_makes_both_anew() {
    auto m = holding();
    const auto call = [&](double units) {
        m.exit(take, {"lot"}, QuantityIntent::units(units),
               {{Price::Limit, 701}, {Price::Trail, 665, false, 20}});
    };
    call(14);
    reduce_to_zero(m);
    call(26);
    lower(m, "cut", 5, 661);
    require(m.point(665).empty() && first(m).work.at(1).steps == 26,
            "NOT COMPARED: expected a stop with all its units");
    const auto fills = m.point(701);
    require(fills.size() == 1 && fills[0].steps == 26, "the better price asked the last call");
}

double from_opening(Side side, double ticks) {
    return side == Side::Buy ? 641 + ticks : 641 - ticks;
}

// The rule is recorded on TradingView; the numbers here are our own. The group empties X of 14,
// the script calls it for 26, and the group takes five. X's trail runs so far behind that the
// fixed stop doesn't move. A better price asks only what is on record. That is still 14, so X has
// all its 26 units again. Without that price it keeps 21.
void better_price_asks_the_record() {
    for (auto side : {Side::Buy, Side::Sell}) for (bool farther : {true, false}) {
        auto m = holding(side);
        const auto call = [&](double units) {
            m.exit(take, {"lot"}, QuantityIntent::units(units),
                   {{Price::Stop, from_opening(side, -22)},
                    {Price::Trail, from_opening(side, 0), false, 100}});
        };
        call(14);
        reduce_to_zero(m);
        require(m.point(from_opening(side, 24)).empty() && first(m).work.at(0).steps == 0,
                "NOT COMPARED: expected X still at zero, as it is on record");
        m.start();
        call(26);
        lower(m, "cut", 5, from_opening(side, 20));
        require(!farther || m.point(from_opening(side, 24.5)).empty(), "the farther price traded");
        const auto fills = m.point(from_opening(side, -22));
        require(fills.size() == 1 && fills[0].steps == (farther ? 26 : 26 - 5),
                "a better price asked the last call");
    }
}

// X's trail starts at 24 ticks and stays so far behind that the fixed stop is the nearer one.
void call_with_a_far_trail(Machine& m, Side side) {
    m.exit(take, {"lot"}, QuantityIntent::units(26),
           {{Price::Stop, from_opening(side, -22)},
            {Price::Trail, from_opening(side, 24), false, 100}});
}

// A market order that a limit replaces still counts in the book, so X is called for 26 and gets 14.
void call_beside_a_sale(Machine& m, Side side) {
    m.order({"sale", "sale"}, other_side(side), 23);
    m.order({"sale", "sale"}, other_side(side), 23, {Price::Limit, from_opening(side, 160)});
    call_with_a_far_trail(m, side);
    require(first(m).made == 14, "NOT COMPARED: expected X to get 14 of 26");
}

// The rule is recorded on TradingView; the numbers here are our own. The group empties X, the
// start of X's trail brings it back with 26 beside a record of 14, and the group takes five. The
// script then calls X in the same words and could have 26. The start has asked for just these, so
// the order stays as the group has left it.
void call_in_the_words_of_a_better_price() {
    for (auto side : {Side::Buy, Side::Sell}) {
        auto m = holding(side);
        call_beside_a_sale(m, side);
        reduce_to_zero(m);
        require(m.point(from_opening(side, 24)).empty() && first(m).work.at(0).steps == 26,
                "NOT COMPARED: expected X back with 26 from the start of its trail");
        lower(m, "cut", 5, from_opening(side, 20));
        call_with_a_far_trail(m, side);
        require(first(m).made == 26, "NOT COMPARED: expected the call to get 26");
        const auto fills = m.point(from_opening(side, -22));
        require(fills.size() == 1 && fills[0].steps == 26 - 5, "the same words made the stop anew");
    }
}

// The rule is recorded on TradingView; the numbers here are our own. The group empties X, the
// start of X's trail brings it back with 26 beside a record of 14, and the group takes five. A
// price half a tick farther leaves the stop on its tick. It asks only what is on record, not what
// the start has asked for, so X has all 26 again. Without that price X keeps 21.
void better_price_behind_a_cut() {
    for (auto side : {Side::Buy, Side::Sell}) for (bool farther : {true, false}) {
        auto m = holding(side);
        call_beside_a_sale(m, side);
        reduce_to_zero(m);
        require(m.point(from_opening(side, 24)).empty() && first(m).work.at(0).steps == 26
                && first(m).work[0].reservation && first(m).work[0].reservation->units == 14,
                "NOT COMPARED: expected X back with 26 beside 14 on record");
        lower(m, "cut", 5, from_opening(side, 20));
        require(!farther || m.point(from_opening(side, 24.5)).empty(), "the farther price traded");
        const auto fills = m.point(from_opening(side, -22));
        require(fills.size() == 1 && fills[0].steps == (farther ? 26 : 26 - 5),
                "a better price asked the one before it");
    }
}

// The rule is recorded on TradingView; the numbers here are our own. The start of its trail gives
// X all of its 26 units. That is the last call from then on, so the same call as before, which
// gets 14 beside the same sale, makes the stop anew.
void better_price_ends_the_last_call() {
    for (auto side : {Side::Buy, Side::Sell}) {
        auto m = holding(side);
        call_beside_a_sale(m, side);
        m.start(); // the sale no longer counts in the book
        require(m.point(from_opening(side, 24)).empty() && first(m).work.at(0).steps == 26,
                "NOT COMPARED: expected X with 26 from the start of its trail");
        m.start();
        call_beside_a_sale(m, side);
        const auto fills = m.point(from_opening(side, -22));
        require(fills.size() == 1 && fills[0].steps == 14,
                "the call before the better price still counted as the last one");
    }
}

// All eight answers are recorded on TradingView, in 136 rounds; the prices here are our own. The
// group empties X. A call for 26 in place of 14 brings it back, or, where it has a trail alone, a
// better price. The first terms stay on record all the while. The group lowers X by four, or takes
// all of it again. A look by somebody else's call gives X all its units. X's own call in the same
// words doesn't, also where only the better price has said them.
void recorded_rounds() {
    enum class Look { None, Neighbour, Cancel };
    const struct { const char* round; bool trail, twice, repeat; Look look; Steps sold; } rows[] = {
        {"called again, then a neighbour's call", false, false, true, Look::Neighbour, 26},
        {"called again, then a cancel of nobody", false, false, true, Look::Cancel, 26},
        {"a neighbour's call alone", false, false, false, Look::Neighbour, 26},
        {"called again alone", false, false, true, Look::None, 26 - 4},
        {"moved by its trail, then a neighbour's call", true, false, false, Look::Neighbour, 14},
        {"moved by its trail alone", true, false, false, Look::None, 14 - 4},
        {"moved by its trail, then called again", true, false, true, Look::None, 14 - 4},
        {"emptied twice, called again, then a neighbour's call", false, true, true, Look::Neighbour, 26},
    };
    for (const auto& row : rows) for (auto side : {Side::Buy, Side::Sell}) {
        auto m = holding(side);
        const auto call = [&](double units) {
            const Leg leg = row.trail ? Leg{Price::Trail, from_opening(side, 0), false, 20}
                                      : Leg{Price::Stop, from_opening(side, -22)};
            m.exit(take, {"lot"}, QuantityIntent::units(units), {leg});
        };
        // A purchase of the group beside a long lot, a sale beside a short one: X loses everything.
        const auto adds = [&](const char* id, double ticks) {
            const double price = from_opening(side, ticks);
            m.order({id, id, 0, 0, From::NextPoint, group}, side, 13, {Price::Stop, price});
            require(m.point(price).size() == 1, "missing purchase of the group");
            m.start();
        };
        call(14);
        adds("add", 12);
        require(first(m).work.at(0).steps == (row.trail ? 14 : 0),
                "NOT COMPARED: expected X at zero, or back at its moved stop");
        if (!row.trail) call(26);
        if (row.twice) {
            adds("more", 13);
        } else {
            m.exit({"cut", "cut", 0, 0, From::NextPoint, group}, {"add"}, QuantityIntent::units(4),
                   {{Price::Stop, from_opening(side, 8)}});
            require(m.point(from_opening(side, 8)).size() == 1, "missing sale of the group");
            m.start();
        }
        if (row.repeat) call(row.trail ? 14 : 26);
        if (row.look == Look::Neighbour)
            m.exit({"later", "later"}, {"lot"}, QuantityIntent::units(1),
                   {{Price::Limit, from_opening(side, 78)}});
        if (row.look == Look::Cancel) {
            m.start();
            m.cancel("nobody");
        }
        const auto fills = m.point(from_opening(side, row.trail ? 12 - 20 : -22));
        require(fills.size() == 1 && fills[0].terms.key == "take" && fills[0].steps == row.sold, row.round);
    }
}

// The rule is recorded on TradingView; the numbers here are our own. The group empties X, and in
// the same point its trail sees a better price and gives it a stop with its units. That stop stands
// beside its older level, which stays on record. So the neighbour's look makes it anew with all the
// units that the group has lowered since. The better price is noted as the last call: X's own call
// in the same words leaves it lowered.
void moved_stop_beside_the_record() {
    for (const bool again : {false, true}) {
        auto m = holding();
        const auto call = [&] {
            m.exit(take, {"lot"}, QuantityIntent::units(14), {{Price::Trail, 641, false, 20}});
        };
        call();
        m.order({"add", "add", 0, 0, From::NextPoint, group}, Side::Buy, 13, {Price::Stop, 653});
        require(m.point(653).size() == 1 && first(m).work.at(0).level == 653 - 20
                && first(m).work[0].steps == 14, "NOT COMPARED: expected a moved stop with its units");
        m.start();
        m.exit({"cut", "cut", 0, 0, From::NextPoint, group}, {"add"}, QuantityIntent::units(3),
               {{Price::Stop, 649}});
        require(m.point(649).size() == 1, "missing grouped sale");
        m.start();
        if (again) call();
        else m.exit({"later", "later"}, {"lot"}, QuantityIntent::all(), {{Price::Limit, 719}});
        const auto fills = m.point(653 - 20);
        // expectation corrected behind the neighbour's look: 11 -> 14, because a stop that its trail
        // has moved behind a group that emptied the exit leaves the older level on record.
        require(fills.size() == 1 && fills[0].steps == (again ? 14 - 3 : 14),
                again ? "the same words made the moved stop anew" : "the moved stop stayed lowered");
    }
}

// The rule is recorded on TradingView; the numbers here are our own. The sale takes X's units and
// leaves 14 beside a lot of -14, so nothing is held. In the same point a better price gives X its
// units back, because the calls still count with 23. The next look finds nothing held and takes
// them again, although the stop is on record where it stands.
void back_from_zero_is_asked_again() {
    auto m = holding();
    m.entry({"less", "less"}, Side::Buy, 1, 9, {}, OrderSize{23, 23});
    require(m.jump(641).size() == 1 && m.held() == 23, "missing lot below zero");
    m.start();
    m.exit(take, {"lot"}, QuantityIntent::units(11), {{Price::Trail, 641, false, 20}});
    m.order({"sale", "sale", 0, 0, From::NextPoint, group}, Side::Sell, 23, {Price::Limit, 653});
    require(m.point(653).size() == 1 && m.held() == 0 && first(m).work.at(0).level == 653 - 20
            && first(m).work[0].steps == 11, "NOT COMPARED: expected the stop back with its units");
    m.start();
    m.cancel("absent");
    require(m.point(653 - 20).empty(), "the exit kept its units with nothing held");
}

// Derived, not measured. X's trail still waits for its start, so the limit is all that X has, and
// the group has emptied it. The first call leaves it at zero, and the second gives it 26 beside
// the older record. So the neighbour's look brings back what the group has taken since.
void waiting_trail_has_no_order() {
    auto m = holding();
    const auto call = [&](double units) {
        m.exit(take, {"lot"}, QuantityIntent::units(units),
               {{Price::Limit, 701}, {Price::Trail, 665, false, 20}});
    };
    call(14);
    reduce_to_zero(m);
    call(14);
    call(26);
    lower(m, "cut", 5, 661);
    m.exit({"later", "later"}, {"lot"}, QuantityIntent::all(), {{Price::Limit, 719}});
    const auto fills = m.point(701);
    require(fills.size() == 1 && fills[0].steps == 26, "the waiting trail counted as an order");
}

// Derived, not measured: the rule says that a call back to the record leaves the order alone
// and the record right again. So nothing stands beside it, and a look that could give X no
// more than ten leaves the order for 26 as it is.
void look_after_the_call_back() {
    Limits::Terms terms;
    Limits limits(terms);
    auto m = holding(Side::Buy, nullptr, &limits);
    const auto call = [&](double price, double units) {
        m.exit(take, {"lot"}, QuantityIntent::units(units), {{Price::Limit, price}});
    };
    call(701, 14);
    reduce_to_zero(m);
    call(691, 26);
    call(701, 14);
    terms.day_fills = 0; // reached from the start
    terms.left_to_calls = 10;
    limits.declare(terms);
    m.restore(m.state()); // no look has seen this book yet, so the cancel makes one
    m.cancel("absent");
    const auto fills = m.point(691);
    require(fills.size() == 1 && fills[0].steps == 26, "the look changed the order at 691");
}

// The rule is recorded on TradingView; the numbers of the lots and the prices here are our own.
// Sales of the group from the added lot take all of X's units twice, 14 and then 26. A call that
// repeats the last one (26) or says what is on record (14) leaves X at zero. Another number gives
// X its units, behind the rival on the added lot.
void repeat_after_second_zero() {
    for (auto side : {Side::Buy, Side::Sell}) for (bool fifo : {true, false})
        for (const double again : {26.0, 14.0, 24.0}) {
            Account account({1, 1}, {100000, 1, 1, 1, Terms::Percent, 0, fifo});
            auto m = holding(side, &account);
            m.order({"add", "add"}, side, 60);
            require(m.jump(641).size() == 1, "missing second opening");
            m.start();
            call_x(m, 14);
            lower(m, "one", 14, side == Side::Buy ? 655 : 627);
            call_x(m, 26);
            lower(m, "two", 26, side == Side::Buy ? 661 : 621);
            const auto& cut = first(m).work.at(0);
            require(!cut.steps && cut.reservation && cut.reservation->units == 14
                    && first(m).made == 26,
                    "NOT COMPARED: expected X at zero, 14 on record and 26 granted before the call");
            m.exit({"M", "M"}, {"add"}, QuantityIntent::units(3), {{Price::Limit, shared_limit(m)}});
            call_x(m, again);
            const auto fills = m.point(shared_limit(m));
            // expectation corrected: M 3, X 26 -> M 3 alone for the call for 26, because the
            // recording leaves X at zero: M trades and X does not in 13 of 13 blocks.
            require(!fills.empty() && fills[0].terms.key == "M" && fills[0].steps == 3,
                    "expected M to sell three first");
            if (again == 24)
                require(fills.size() == 2 && fills[1].terms.key == "X" && fills[1].steps == 24,
                        "another number gave X no units");
            else
                require(fills.size() == 1, "a call for the last or the recorded number brought X back");
        }
}

// The limit leaves X 14, the number on record, but X claims 26. So the look makes it anew for 14:
// the rule is recorded on TradingView; the numbers here are our own. Derived, not measured: that
// ends the memory of the last call.
void repeat_after_book_look() {
    for (auto side : {Side::Buy, Side::Sell}) {
        Limits::Terms terms;
        Limits limits(terms);
        auto m = after_group_cut(side, nullptr, &limits);
        terms.day_fills = 0; // reached from the start
        terms.left_to_calls = 14;
        limits.declare(terms);
        m.restore(m.state()); // no look has seen this book yet, so the cancel makes one
        m.cancel("absent");
        // expectation corrected: 21 -> 14 standing at the look and X 21, M 3 -> M 3, X 26,
        // because a look leaves alone only what claims and gets just what is on record.
        require(first(m).made == 14 && first(m).work[0].steps == 14,
                "NOT COMPARED: expected X made anew for 14 at the look");
        terms.left_to_calls = 26;
        limits.declare(terms);
        call_x(m, 26);
        expect_after_f(m, "M", 3, "X", 26);
    }
}

// Rule 11c. Calling the recorded size keeps the cut.
void call_back_to_record_after_cut() {
    auto m = after_group_cut();
    call_x(m, 14);
    expect_after_f(m, "X", 21, "M", 3);
}

// Rule 11a. A third size puts X behind M.
void third_size_after_cut() {
    auto m = after_group_cut();
    call_x(m, 24);
    expect_after_f(m, "M", 3, "X", 24);
}

// Rule 10. The repeated stop asks for four again.
// Derived, not measured: prices, younger lot first ("newer" has place 0
// of 16, "older" 10) and stop sizes from the recorded trades. The exit
// on an absent lot is omitted.
void repeat_with_lower_grant() {
    Machine m({1, 1});
    m.start();
    m.order({"older", "older"}, Side::Buy, 4);
    m.order({"newer", "newer"}, Side::Buy, 6);
    require(m.jump(641).size() == 2, "missing opening lots");
    m.start();
    const auto stop = [&] {
        m.exit({"stop", "stop"}, {}, QuantityIntent::units(4), {{Price::Stop, 619}});
    };
    m.order({"sell", "sell"}, Side::Sell, 9);
    m.order({"newer", "newer"}, Side::Buy, 8);
    stop();
    // The correction spends the last unit of the newer lot in the book.
    // The older lot's stop is still awake when its grant drops to three.
    m.order({"sell", "sell"}, Side::Sell, 3);
    stop();
    const auto fills = m.jump(619);
    require(fills.size() == 5 && fills[2].steps == 3 && fills[3].steps == 3
            && fills[4].steps == 4 && m.held() == 5, "repeat missed the lower grant");
}

// Derived, not measured: a single lot, synthetic prices and a step that
// represents a quarter exactly.
constexpr double step = 0.25;

Machine open_lot(Side side, double units) {
    Machine m({step, 1});
    m.start();
    m.order({"lot", "lot"}, side, units);
    require(m.jump(641).size() == 1, "missing opening");
    m.start();
    return m;
}

// Rule 11b. Only the comment changes after the cut.
// Derived, not measured: use our own text numbers for the two comments.
void comment_after_cut() {
    auto m = open_lot(Side::Buy, 7);
    const auto offer = [&](std::size_t text) {
        m.exit(take, {"lot"}, QuantityIntent::all(), {{Price::Limit, 701, false, 0, text}});
    };
    m.exit({"cut", "cut", 0, 0, From::NextPoint, group}, {"lot"},
           QuantityIntent::units(2), {{Price::Limit, 661}});
    offer(41);
    const auto cut = m.point(661);
    require(cut.size() == 1 && cut[0].steps * step == 2 && first(m).made * step == 5
            && first(m).work.at(0).steps * step == 3, "expected three left of five");
    m.start();
    offer(53);
    const auto fills = m.point(701);
    require(fills.size() == 1 && fills[0].steps * step == 5 && m.sender(fills[0]).text == 53,
            "changed comment did not restore five under the new text");

    // Derived, not measured: isolate the quarter stop without a group cut.
    auto uncut = open_lot(Side::Buy, 7);
    const auto quarter = QuantityIntent::fraction(1, 4);
    uncut.exit(take, {"lot"}, quarter, {{Price::Stop, 619, false, 0, 41}});
    uncut.exit(take, {"lot"}, quarter, {{Price::Stop, 619, false, 0, 53}});
    const auto sale = uncut.point(619);
    require(sale.size() == 1 && sale[0].steps * step == 1.75 && uncut.sender(sale[0]).text == 53,
            "quarter stop kept the old comment");
}

// Rule 11b. The larger request matters on a later lot
// or when an older plan gives units back on this lot.
void larger_request_at_same_grant() {
    const auto expect_trade = [](Machine& m, double price, double units) {
        const auto fills = m.point(price);
        require(fills.size() == 1 && fills[0].terms.key == take.key
                && fills[0].steps * step == units, "lost the larger request");
    };

    // Derived, not measured: trim the short with one buy. A grouped
    // sale cuts the old stop to zero and opens a new lot under the call.
    auto short_lot = open_lot(Side::Sell, 4);
    short_lot.order({"trim", "trim"}, Side::Buy, 2);
    require(short_lot.jump(641).size() == 1, "missing trim");
    short_lot.start();
    const Leg loss{Price::Stop, 31, true};
    short_lot.exit(take, {"lot"}, QuantityIntent::fraction(1, 2), {loss});
    short_lot.exit(take, {"lot"}, QuantityIntent::units(4), {loss});
    short_lot.order({"add", "lot", 0, 0, From::NextPoint, group}, Side::Sell, 2,
                    {Price::Limit, 661});
    require(short_lot.point(661).size() == 1, "missing grouped sale");
    expect_trade(short_lot, 692, 2);

    // Derived, not measured: use fixed stops and keep only the older
    // reservations that limit the grant. The quarter close leaves 5.25.
    const auto reserve = [](Machine& m, double units) {
        m.exit({"older", "older"}, {"lot"}, QuantityIntent::units(units), {{Price::Stop, 601}});
    };
    const auto ask = [](Machine& m, double units) {
        m.exit(take, {"lot"}, QuantityIntent::units(units), {{Price::Stop, 619}});
    };
    auto partial = open_lot(Side::Buy, 7);
    reserve(partial, 2);
    ask(partial, 5);
    ask(partial, 8);
    partial.cancel("older");
    partial.close({"trim", "trim"}, {"lot"}, QuantityIntent::fraction(1, 4));
    require(partial.jump(641).size() == 1, "missing quarter close");
    expect_trade(partial, 619, 5.25);

    auto released = open_lot(Side::Buy, 8);
    reserve(released, 1);
    released.exit({"other", "other"}, {"lot"}, QuantityIntent::units(5), {{Price::Stop, 607}});
    ask(released, 2);
    ask(released, 4);
    released.cancel("older");
    released.exit({"other", "other"}, {"lot"}, QuantityIntent::units(2), {{Price::Stop, 607}});
    expect_trade(released, 619, 4);
}

} // namespace

int main() {
    const struct { const char* name; void (*run)(); } rows[] = {
        {"same terms at zero", same_terms_at_zero},
        {"same grant", same_grant},
        {"one price changes", one_price_changes},
        {"back to old terms", back_to_old_terms},
        {"neighbour gets units back", neighbour_gets_units_back},
        {"cut and repeat", cut_and_repeat},
        {"one lot looks", one_lot_looks},
        {"look after cut", look_after_cut},
        {"direct repeat after cut", direct_repeat_after_cut},
        {"look after the repeat", look_after_the_repeat},
        {"last call of each price", last_call_of_each_price},
        {"one price at zero", one_price_at_zero},
        {"better price makes both anew", better_price_makes_both_anew},
        {"better price asks the record", better_price_asks_the_record},
        {"call in the words of a better price", call_in_the_words_of_a_better_price},
        {"better price behind a cut", better_price_behind_a_cut},
        {"better price ends the last call", better_price_ends_the_last_call},
        {"recorded rounds", recorded_rounds},
        {"moved stop beside the record", moved_stop_beside_the_record},
        {"back from zero is asked again", back_from_zero_is_asked_again},
        {"waiting trail has no order", waiting_trail_has_no_order},
        {"look after the call back", look_after_the_call_back},
        {"repeat after second zero", repeat_after_second_zero},
        {"repeat after book look", repeat_after_book_look},
        {"call back to record after cut", call_back_to_record_after_cut},
        {"third size after cut", third_size_after_cut},
        {"repeat with lower grant", repeat_with_lower_grant},
        {"comment after cut", comment_after_cut},
        {"larger request at same grant", larger_request_at_same_grant},
    };
    int status = 0;
    for (const auto& row : rows) {
        try {
            row.run();
        } catch (const std::exception& e) {
            std::cerr << row.name << ": " << e.what() << '\n';
            status = 1;
        }
    }
    return status;
}
