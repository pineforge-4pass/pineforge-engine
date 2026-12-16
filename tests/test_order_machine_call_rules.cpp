#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

struct ScriptMoney final : Money {
    Account account;

    ScriptMoney(const Market& prices, const Terms& terms) : account(prices, terms) {}
    std::string margin_call_id(Ticket number) const override {
        return "Margin call " + std::to_string(number);
    }
    Allowed asked(const Asked& call) override { return account.asked(call); }
    Due booked(const Booked& lot, Steps waiting) override { return account.booked(lot, waiting); }
    Due look(double price, Steps waiting) override { return account.look(price, waiting); }
};

// The rule is recorded on TradingView; the prices here are our own.
struct Desk {
    Market market;
    ScriptMoney account;
    Machine machine;

    explicit Desk(bool fifo, double slip = 0)
        : market{1, 1, slip}, account(market, {1024, 1, 0.5, 0.5, Terms::Percent, 0, fifo}),
          machine(market, order_words::lot_rank, &account) {
        machine.jump(128);
        machine.start();
        machine.order({"held", "held"}, Side::Sell, 16, {Price::Limit, 128});
        const auto opened = machine.jump(128);
        CHECK(opened.size() == 1 && opened.front().opened == 16 && machine.held() == -16);
    }
};

// The rule is recorded on TradingView; the prices here are our own.
void slipped_call(bool fifo) {
    Desk d(fifo, 2);
    auto& m = d.machine;
    // Equity 976 falls 72 short. Four units leave twelve, so the
    // opening tick fits the FIFO ceiling of 976 / 6 but the fill does not.
    m.look(131);
    CHECK(m.orders().size() == 1 && m.orders().front().steps == 4);
    const auto fills = m.jump(162);
    CHECK(fills.size() == 1);
    const auto& fill = fills.front();
    CHECK(fill.margin && fill.side == Side::Buy && fill.price == 164);
    if (fifo) {
        CHECK(fill.terms.highest && *fill.terms.highest > 162 && *fill.terms.highest < 164);
        CHECK(fill.refused && !fill.steps && fill.taken.empty() && m.held() == -16);
    } else {
        CHECK(!fill.terms.highest && !fill.refused && fill.steps == 4);
        CHECK(fill.taken.size() == 1 && fill.taken.front().lot == fill.owner && m.held() == -12);
    }
}

// The rule is recorded on TradingView; the prices here are our own.
void unpriced_after_last_cut() {
    Desk d(false);
    const auto due = d.account.look(131, 0);
    CHECK(due.sent && due.steps == 4 && !due.highest);
    const auto lot = d.machine.lots().front().number;
    const auto carried = d.account.booked({lot, -16, 131, false, 0, 16, {{lot, 16}}}, due.steps);
    CHECK(carried.steps == due.steps && !carried.sent && !carried.highest);
}

struct ClosingDesk : Desk, Host {
    bool oldest_first;
    Ticket waiting = 0;
    std::vector<Fill> fills;

    explicit ClosingDesk(bool fifo) : Desk(fifo), oldest_first(fifo) {}

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double, bool closing) override {
        CHECK(closing);
        if (waiting) {
            CHECK(machine.held() == -4 && machine.orders().empty());
            machine.close(Call{"later", "later"}, {}, QuantityIntent::all(), !oldest_first);
            return;
        }
        CHECK(fills.empty() && machine.held() == -16);
        CHECK(machine.orders().size() == 1 && machine.orders().front().margin);
        waiting = machine.orders().front().place;
        const Call now{"close", "close", 0, 0, pine::orders::close_start(true, closing)};
        machine.close(now, {}, QuantityIntent::all(), !oldest_first);
    }
};

void closing_queue(bool fifo) {
    ClosingDesk d(fifo);
    Run run(d.machine, {}, d);
    run.open(128);
    run.close(131);
    const auto& close = d.fills.back();
    CHECK(!close.margin && close.terms.key == "close" && close.price == 131);
    if (fifo) {
        // The waiting call buys first. The close
        // has its units from the calculation's book and keeps them.
        CHECK(d.fills.size() == 2 && d.fills[0].place < close.place);
        const auto& call = d.fills[0];
        CHECK(call.margin && call.steps == 4 && call.price == 131 && call.place == d.waiting);
        CHECK(close.steps == 16 && close.opened == 4 && d.machine.held() == 4);
        return;
    }
    // The call's exit has the first claim on four
    // of the sixteen, so the close gets twelve. Playing those into the book
    // puts the call's exit to sleep.
    CHECK(d.fills.size() == 1 && close.steps == 12 && !close.opened);
    // Derived from the machine.
    CHECK(d.machine.held() == -4 && d.machine.state().seen.back() == "held");
    CHECK(d.machine.lots().size() == 1 && d.machine.lots().front().id == "held");
    // Nothing is missing at the next close. The close sent there wakes the
    // exit, and it takes its four under the first call's name.
    run.open(131);
    CHECK(d.fills.size() == 1);
    run.close(131);
    CHECK(d.fills.size() == 2 && d.machine.held() == 0);
    const auto& call = d.fills.back();
    CHECK(call.margin && call.steps == 4 && call.price == 131 && !call.opened);
    // Derived from the machine. The exit is made again after the first
    // close, so its ticket is later, and it sells what that close left.
    CHECK(d.fills[0].place < call.place && call.place > d.waiting);
    CHECK(call.owner == d.fills[0].taken.at(0).lot && call.taken.size() == 1);
    CHECK(call.taken.front().lot == call.owner && call.taken.front().steps == 4);
    CHECK(call.terms.lot_id == "Margin call 0" && d.machine.state().margin_calls == 1);
}

// The rule is recorded on TradingView; the prices here are our own.
void call_names() {
    Desk d(false);
    auto& m = d.machine;
    m.look(131);
    const auto first = m.margin_call(131);
    CHECK(first.size() == 1 && first.front().margin && first.front().steps == 4);
    CHECK(first.front().terms.lot_id == "Margin call 0");
    // The twelve still short need 876 against equity of 796.
    m.look(146);
    const auto second = m.margin_call(146);
    CHECK(second.size() == 1 && second.front().margin && second.front().steps == 4);
    CHECK(second.front().terms.lot_id == "Margin call 1");
    CHECK(m.state().seen.size() == 1); // Neither fill opened a lot.
}

// The prices here are our own. Every lot gives the
// call's own size, or all it has, and the lots go by name.
void split_call_names() {
    Market market{1, 1};
    ScriptMoney account(market, {816, 1, 0.5, 0.5, Terms::Percent, 0, false});
    Machine m(market, order_words::lot_rank, &account);
    m.jump(96);
    m.start();
    m.entry({"A", "A"}, Side::Sell, 2, 3);
    m.entry({"B", "B"}, Side::Sell, 5, 3);
    m.entry({"C", "C"}, Side::Sell, 11, 3);
    const auto opened = m.jump(96);
    CHECK(opened.size() == 3 && m.held() == -18);
    CHECK(m.state().margin_calls == 0);

    // Booking the last lot leaves 48 missing, a call for four. When its
    // turn comes it takes four from every lot, and both units of A.
    const auto first = m.margin_call(96);
    CHECK(first.size() == 3 && m.held() == -8);
    for (std::size_t i = 0; i < first.size(); ++i) {
        CHECK(first[i].margin && first[i].owner == opened[i].lot);
        CHECK(first[i].steps == (i ? 4 : 2));
        CHECK(first[i].terms.lot_id == "Margin call 0");
    }

    // At the next halt 560 is needed against 464, four again. The one
    // left of B goes with four of C. The call has its name before it trades.
    m.look(140);
    // Derived from the machine.
    CHECK(m.orders().size() == 1 && m.orders().front().terms.lot_id == "Margin call 1");
    const auto next = m.margin_call(140);
    CHECK(next.size() == 2 && m.held() == -3);
    CHECK(next[0].owner == opened[1].lot && next[0].steps == 1);
    CHECK(next[1].owner == opened[2].lot && next[1].steps == 4);
    for (const auto& fill : next) CHECK(fill.margin && fill.terms.lot_id == "Margin call 1");
}

// The rule is recorded on TradingView; the prices here are our own.
void refused_call_name() {
    Desk d(true);
    auto& m = d.machine;
    m.look(132);
    const auto first = m.jump(161);
    CHECK(first.size() == 1 && first[0].margin && first[0].refused);
    CHECK(first[0].terms.highest && *first[0].terms.highest < first[0].price);
    CHECK(first[0].terms.lot_id == "Margin call 0" && !first[0].steps && m.held() == -16);
    m.look(161);
    const auto next = m.margin_call(161);
    CHECK(next.size() == 1 && next[0].margin && next[0].steps == 16);
    CHECK(next[0].terms.lot_id == "Margin call 1");
}

// The rule is recorded on TradingView; the prices here are our own.
struct CancellingDesk : Desk, Host {
    Ticket close_place = 0;
    std::vector<Fill> fills;

    CancellingDesk() : Desk(true) {}

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double, bool) override {
        if (close_place) return;
        CHECK(machine.orders().size() == 1);
        const auto old = machine.orders().front();
        CHECK(old.margin && old.steps == 4 && old.terms.lot_id == "Margin call 0");
        machine.cancel_all();
        CHECK(machine.orders().empty());
        machine.close({"cut", "cut"}, {}, QuantityIntent::units(2));
        CHECK(machine.orders().size() == 1);
        close_place = machine.orders().front().place;
        CHECK(close_place > old.place);
    }

    Ticket replacement(Steps steps) const {
        const auto& call = machine.orders().back();
        CHECK(call.margin && call.steps == steps && call.place > close_place);
        CHECK(call.terms.lot_id == "Margin call 1");
        return call.place;
    }
};

// The rule is recorded on TradingView; the prices here are our own.
void cancel_inside_bar() {
    CancellingDesk d;
    Run run(d.machine, {false, true}, d);
    run.open(132);
    run.move(141);
    CHECK(d.fills.size() == 1 && d.fills[0].place == d.close_place);
    CHECK(d.fills[0].price == 132 && d.fills[0].steps == 2 && d.machine.held() == -14);
    // Fourteen now need 987 against 834. This look calls for eight.
    CHECK(d.machine.orders().size() == 1);
    const auto next = d.replacement(8);
    run.move(121);
    CHECK(d.fills.size() == 2 && d.fills[1].place == next);
    CHECK(d.fills[1].margin && d.fills[1].terms.lot_id == "Margin call 1");
    CHECK(d.fills[1].price == 141 && d.fills[1].steps == 8 && d.machine.held() == -6);
}

// The rule is recorded on TradingView; the prices here are our own.
void cancel_at_close() {
    CancellingDesk d;
    Run run(d.machine, {}, d);
    run.open(128);
    run.close(132);
    CHECK(d.fills.empty() && d.machine.held() == -16);
    CHECK(d.machine.orders().size() == 2 && d.machine.orders().front().place == d.close_place);
    const auto next = d.replacement(4);
    run.open(130);
    CHECK(d.fills.size() == 2 && d.fills[0].place == d.close_place && d.fills[1].place == next);
    CHECK(d.fills[0].price == 130 && d.fills[0].steps == 2);
    CHECK(d.fills[1].margin && d.fills[1].terms.lot_id == "Margin call 1");
    CHECK(d.fills[1].price == 130 && d.fills[1].steps == 4 && d.machine.held() == -10);
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } cases[] = {
        {"ANY after the last cut", unpriced_after_last_cut},
        {"slipped call ANY", [] { slipped_call(false); }},
        {"slipped call FIFO", [] { slipped_call(true); }},
        {"successive call names", call_names},
        {"split call names ANY", split_call_names},
        {"refused call name FIFO", refused_call_name},
        {"cancel inside bar", cancel_inside_bar},
        {"cancel at close", cancel_at_close},
        {"closing queue ANY", [] { closing_queue(false); }},
        {"closing queue FIFO", [] { closing_queue(true); }},
    };
    bool good = true;
    for (const auto& test : cases) {
        try {
            test.run();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.name << ": " << error.what() << '\n';
            good = false;
        }
    }
    return good ? 0 : 1;
}
