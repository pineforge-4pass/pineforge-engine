#include <pineforge/order_money.hpp>

#include "order_words.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

struct Desk {
    Market market{1, 1};
    Account account{market, {360, 1, 0.6, 0.6}};
    Machine machine{market, order_words::lot_rank, &account};

    Desk(Side side, double close) {
        // Twelve units just fit at 50. At 52 a short lacks 38.4;
        // at 44 a long lacks 28.8. Each shortage calls for four.
        machine.jump(50);
        machine.start();
        machine.entry({"held", "held"}, side, 12, 1);
        const auto entry = machine.jump(50);
        CHECK(entry.size() == 1 && entry.front().opened == 12);
        CHECK(machine.orders().empty());
        CHECK(machine.point(close).empty());
        machine.look(close);
        machine.start();
        CHECK(machine.orders().size() == 1 && machine.orders().front().margin);
        CHECK(machine.orders().front().steps == 4);
    }

    void cancel_and_close() {
        machine.cancel_all();
        CHECK(machine.orders().size() == 1 && machine.orders().front().margin);
        machine.close({"close", "close"}, {}, QuantityIntent::all());
        CHECK(machine.margin_call(52).empty());
    }

    void check_call(const std::vector<Fill>& fills, Side side, double price,
                    Steps opened, Steps balance) const {
        CHECK(fills.size() == 1);
        const auto& fill = fills.front();
        CHECK(fill.margin && !fill.refused && fill.price == price);
        CHECK(fill.side == side && fill.steps == 4);
        CHECK(fill.opened == opened && machine.held() == balance);
        CHECK(fill.lot == fill.place && !machine.lots().empty());
        const auto& lot = machine.lots().back();
        // derived from the rule; the old value had no TradingView reading
        CHECK(!lot.id.empty() && lot.id == fill.call.lot_id && lot.number == fill.lot);
        CHECK(lot.steps == (side == Side::Buy ? opened : -opened));
        const auto& booked = account.state().lots;
        CHECK(booked.size() == machine.lots().size());
        CHECK(booked.back().number == lot.number && booked.back().steps == lot.steps);
    }
};

// The rule is recorded on TradingView; the prices here are our own.
void cancel_only() {
    Desk desk(Side::Buy, 44);
    auto& m = desk.machine;
    const auto cancelled = m.cancel_all();
    CHECK(m.orders().size() == 1 && m.orders().front().margin);
    CHECK(cancelled.empty());
    CHECK(m.margin_call(44).empty());
    // No new look can supply a replacement before the opening round.
    const auto fills = m.jump(48);
    CHECK(fills.size() == 1 && fills.front().margin && !fills.front().refused);
    CHECK(fills.front().side == Side::Sell && fills.front().steps == 4);
    CHECK(fills.front().price == 48 && m.held() == 8);
}

// The rule is recorded on TradingView; the prices here are our own.
void next_open() {
    Desk desk(Side::Sell, 52);
    auto& m = desk.machine;
    desk.cancel_and_close();
    CHECK(m.this_point().empty() && m.held() == -12);
    const auto fills = m.jump(54);
    CHECK(fills.size() == 2 && fills.front().call.key == "close");
    CHECK(fills.front().price == 54 && fills.front().steps == 12 && !fills.front().opened);
    CHECK(fills.front().place < fills.back().place);
    desk.check_call({fills.back()}, Side::Buy, 54, 4, 4);
}

// Deliver the two turns separately to expose the balance at handoff.
// The rule is recorded on TradingView; the prices here are our own.
void on_close() {
    Desk desk(Side::Sell, 52);
    auto& m = desk.machine;
    desk.cancel_and_close();
    m.look(52);
    CHECK(m.orders().size() == 2 && m.orders().back().margin);
    CHECK(m.orders().front().place < m.orders().back().place);
    const auto close = m.point(52);
    CHECK(close.size() == 1 && close.front().call.key == "close");
    CHECK(close.front().price == 52 && close.front().steps == 12 && m.held() == 0);
    desk.check_call(m.margin_call(52), Side::Buy, 52, 4, 4);
}

// The rule is recorded on TradingView; the prices here are our own.
void after_long_exit() {
    Desk desk(Side::Buy, 44);
    auto& m = desk.machine;
    m.exit({"stop", "stop"}, {"held"}, QuantityIntent::all(), {{Price::Stop, 43}});
    const auto exit = m.point(43);
    CHECK(exit.size() == 1 && exit.front().owner && m.held() == 0);
    desk.check_call(m.margin_call(43), Side::Sell, 43, 4, -4);
}

// The rule is recorded on TradingView; the prices here are our own.
void after_short_exit() {
    Desk desk(Side::Sell, 52);
    auto& m = desk.machine;
    m.exit({"stop", "stop"}, {"held"}, QuantityIntent::all(), {{Price::Stop, 53}});
    const auto exit = m.point(53);
    CHECK(exit.size() == 1 && exit.front().owner && m.held() == 0);
    desk.check_call(m.margin_call(53), Side::Buy, 53, 4, 4);
}

// The rule is recorded on TradingView; the prices here are our own.
void more_than_held() {
    Desk desk(Side::Sell, 52);
    auto& m = desk.machine;
    m.order({"reduce", "reduce"}, Side::Buy, 9);
    const auto cut = m.point(52);
    CHECK(cut.size() == 1 && cut.front().steps == 9 && m.held() == -3);
    const auto remaining = m.lots().front().number;
    const auto call = m.margin_call(52);
    desk.check_call(call, Side::Buy, 52, 1, 1);
    const auto& taken = call.front().taken;
    CHECK(taken.size() == 1 && taken.front().lot == remaining && taken.front().steps == 3);
}

// The rule is recorded on TradingView; the prices here are our own.
void adds_to_long() {
    Desk desk(Side::Sell, 52);
    auto& m = desk.machine;
    m.entry({"turn", "turn"}, Side::Buy, 5, 1);
    const auto turn = m.point(52);
    CHECK(turn.size() == 1 && turn.front().opened == 5 && m.held() == 5);
    desk.check_call(m.margin_call(52), Side::Buy, 52, 4, 9);
    CHECK(m.lots().size() == 2 && m.lots().front().steps == 5);
}

// The rule is recorded on TradingView; the prices here are our own.
void adds_to_short() {
    Desk desk(Side::Buy, 44);
    auto& m = desk.machine;
    m.entry({"turn", "turn"}, Side::Sell, 5, 1);
    const auto turn = m.point(44);
    CHECK(turn.size() == 1 && turn.front().opened == 5 && m.held() == -5);
    desk.check_call(m.margin_call(44), Side::Sell, 44, 4, -9);
    CHECK(m.lots().size() == 2 && m.lots().front().steps == -5);
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } cases[] = {
        {"cancel only", cancel_only},
        {"next open", next_open},
        {"on close", on_close},
        {"after long exit", after_long_exit},
        {"after short exit", after_short_exit},
        {"more than held", more_than_held},
        {"adds to long", adds_to_long},
        {"adds to short", adds_to_short},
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
