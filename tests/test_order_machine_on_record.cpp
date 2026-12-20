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

Machine holding(Side side = Side::Buy, Money* money = nullptr) {
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; }, money);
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
Machine after_group_cut(Side side = Side::Buy, Money* money = nullptr) {
    auto m = holding(side, money);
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

// Derived from rules 11b and 14: the second cut leaves X at zero
// beside the original record. Only the rival on the added lot trades.
void repeat_after_second_zero() {
    for (auto side : {Side::Buy, Side::Sell}) for (bool fifo : {true, false}) {
        Account account({1, 1}, {100000, 1, 1, 1, Terms::Percent, 0, fifo});
        auto m = holding(side, &account);
        call_x(m, 14);
        reduce_to_zero(m);
        call_x(m, 26);
        reduce_to_zero(m, "second");
        const auto cut = first(m).work.at(0);
        require(cut.reservation && cut.reservation->units == 14 && first(m).made == 26,
                "NOT COMPARED: expected 14 on record and 26 granted before the repeat");
        m.exit({"M", "M"}, {"add"}, QuantityIntent::units(3), {{Price::Limit, shared_limit(m)}});
        call_x(m, 26);
        const auto repeated = first(m).work.at(0);
        const auto fills = m.point(shared_limit(m));
        require(fills.size() == 1 && fills[0].terms.key == "M" && fills[0].steps == 3,
                "the repeat brought X back beside M");
        require(repeated.place == cut.place && repeated.steps == 0, "the empty order moved");
    }
}

// A look capped at the recorded 14 keeps the order. It is not a call for 14.
void repeat_after_book_look() {
    for (auto side : {Side::Buy, Side::Sell}) {
        Steps room = 14;
        Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; },
                  nullptr, [&] { return room; });
        m.restore(after_group_cut(side).snapshot());
        m.cancel("absent");
        require(first(m).made == 14 && first(m).work[0].steps == 21,
                "NOT COMPARED: expected grant 14 and 21 standing at the look");
        room = 26;
        call_x(m, 26);
        expect_after_f(m, "X", 21, "M", 3);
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
// Derived, not measured: prices, younger lot first and stop sizes from
// the recorded trades. The exit on an absent lot is omitted.
void repeat_with_lower_grant() {
    Machine m({1, 1}, [](const auto&, auto, auto younger) { return younger; });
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
    Machine m({step, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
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
