#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

const Group group{Group::Reduce, "pair"};
const Call take{"take", "take", 0, 0, From::NextPoint, group};

Machine holding() {
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    m.start();
    m.order({"lot", "lot"}, Side::Buy, 37);
    require(m.jump(641).size() == 1 && m.held() == 37, "missing opening");
    m.start();
    return m;
}

const Exit& first(const Machine& m) {
    return m.lots().at(0).exits.at(0);
}

void reduce_to_zero(Machine& m) {
    m.order({"add", "add", 0, 0, From::NextPoint, group}, Side::Buy, 13,
            {Price::Stop, 653});
    const auto fills = m.point(653);
    require(fills.size() == 1 && fills[0].call.key == "add"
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
    require(x.work[0].place == place && x.work[0].steps == 0 && x.legs[0].text == 41,
            "repeat changed the empty order");
    offer(53);
    offer(41);
    const auto fills = m.point(683);
    require(fills.size() == 1 && fills[0].steps == 17 && fills[0].call.text == 53,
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
    require(fills.size() == 1 && fills[0].call.text == 73, "lost the new limit");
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
            && fills[0].price == 617 && fills[0].call.text == 97 && fills[0].call.ref == 83,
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
    require(fills.size() == 1 && fills[0].call.key == "rest" && fills[0].steps == 26,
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
    require(fills.size() == 1 && fills[0].steps == 14 && fills[0].call.text == 89,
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
