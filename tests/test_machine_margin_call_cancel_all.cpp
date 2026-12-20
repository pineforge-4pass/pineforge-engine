#include <pineforge/order_money.hpp>

#include "order_words.hpp"

#include <iostream>
#include <string>

namespace {
using namespace pineforge::order_machine;

struct ScriptMoney final : Money {
    Account account;

    explicit ScriptMoney(const Market& market) : account(market, {64}) {}
    Allowed asked(const Asked& call) override { return account.asked(call); }
    Due booked(const Booked& lot, Steps waiting) override { return account.booked(lot, waiting); }
    Due look(double price, Steps waiting) override { return account.look(price, waiting); }
    std::string margin_call_id(Ticket number) const override {
        return "Margin call " + std::to_string(number);
    }
};

bool call_number(bool cancel) {
    const char* name = cancel ? "cancel before issue" : "keep until issue";
    Market market{1, 1};
    ScriptMoney money(market);
    pine::orders::Desk machine(market, order_words::lot_rank, &money);
    machine.jump(10);
    machine.start();
    machine.order({"held", "held"}, Side::Sell, 5);
    const auto opened = machine.jump(10);
    if (opened.size() != 1 || machine.held() != -5 || !machine.orders().empty()) {
        std::cerr << name << " NOT COMPARED: expected 1 fill, -5 held, 0 orders; got "
                  << opened.size() << ", " << machine.held() << ", " << machine.orders().size() << '\n';
        return false;
    }

    // Buying back one leaves four short. They need 60 against equity of 39.
    machine.start();
    machine.order({"cut", "cut"}, Side::Buy, 1);
    const auto cut = machine.jump(15);
    const auto& orders = machine.orders();
    if (cut.size() != 1 || machine.held() != -4 || orders.size() != 1
        || !orders.front().margin || orders.front().close || !orders.front().terms.lot_id.empty()
        || machine.state().margin_calls != 0) {
        std::cerr << name << " NOT COMPARED: expected 1 fill, -4 held, 1 unnumbered call, count 0; got "
                  << cut.size() << ", " << machine.held() << ", " << orders.size() << " orders, id '"
                  << (orders.empty() ? "" : orders.front().terms.lot_id) << "', count "
                  << machine.state().margin_calls << '\n';
        return false;
    }

    if (!cancel) {
        // Take the original call at its turn, before a fresh look can replace it.
        const auto place = orders.front().place;
        const auto fills = machine.margin_call(15);
        if (fills.size() != 1 || !fills.front().margin || fills.front().place != place) {
            std::cerr << name << " NOT COMPARED: expected 1 margin fill at place " << place
                      << "; got " << fills.size() << " fills, first place "
                      << (fills.empty() ? 0 : fills.front().place) << '\n';
            return false;
        }
        if (fills.front().terms.lot_id == money.margin_call_id(0)
            && machine.state().margin_calls == 1) return true;
        std::cerr << name << " FAIL: expected 'Margin call 0', count 1; got '"
                  << fills.front().terms.lot_id << "', count " << machine.state().margin_calls << '\n';
        return false;
    }

    machine.cancel_all();
    if (!orders.empty()) {
        std::cerr << name << " FAIL: expected 0 orders after cancel; got " << orders.size() << '\n';
        return false;
    }
    const auto before_look = machine.state().margin_calls;
    machine.look(15);
    if (orders.size() != 1 || !orders.front().margin || orders.front().close) {
        std::cerr << name << " NOT COMPARED: expected 1 margin call after look; got "
                  << orders.size() << " orders\n";
        return false;
    }
    const auto& id = orders.front().terms.lot_id;
    const auto count = machine.state().margin_calls;
    if (id == money.margin_call_id(1) && count == 2 && before_look == 1) return true;
    std::cerr << name << " FAIL: expected count 1 before look, then 'Margin call 1', count 2; got count "
              << before_look << ", then '" << id << "', count " << count << '\n';
    return false;
}
} // namespace

int main() {
    const bool kept = call_number(false);
    const bool cancelled = call_number(true);
    return kept && cancelled ? 0 : 1;
}
