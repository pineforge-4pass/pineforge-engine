// A close keeps immediately = true from the calculation that sent it. Without
// units there, it trades at the close of the bar if the calculation at that
// close gives it some. It takes close_entries_rule = "ANY": under FIFO a close
// without units is no order at all.
#include "order_words.hpp"

#include <orders/closes.hpp>
#include <pineforge/order_run.hpp>

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
namespace orders = pine::orders;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

// Opens ten of "L" at 100. The calculation after that fill sends one close
// twice, the second time with immediately = true. Both ask for all ten. The
// first takes them out of the book, so 10 - 10 = 0 are left for the second.
// The prices and sizes here are our own.
struct Script final : Host {
    const bool all;     // strategy.close_all, or else strategy.close("L")
    const bool another; // one more close in the calculation at the bar's close
    const Side side;
    orders::Desk machine{Market{1, 1}, order_words::lot_rank};
    orders::Settings settings{1, 1, 1};
    Run run{machine, {true}, *this};
    std::vector<Fill> fills;
    int calculations = 0;

    Script(bool close_all, bool close_again, Side opening)
        : all(close_all), another(close_again), side(opening) {
        settings.close_by_id = true;
        machine.jump(100);
        machine.start();
        machine.order({"L", "L"}, side, 10);
    }

    Steps lot() const { return side == Side::Buy ? 10 : -10; }
    Side other_side() const { return side == Side::Buy ? Side::Sell : Side::Buy; }
    std::string id() const { return all ? orders::close_all_id : orders::close_id(1); }

    void send(const orders::Moment& now, bool immediately) {
        orders::CloseCall call{all ? "" : "L", 1};
        call.immediately = immediately;
        if (all) orders::close_all(machine, settings, now, call);
        else orders::close(machine, settings, now, call);
    }

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double price, bool closing) override {
        const orders::Moment now{price, 10'000, 1, closing};
        switch (++calculations) {
        case 1: // after the fill at the open
            CHECK(!closing && machine.held() == lot());
            send(now, false);
            send(now, true);
            break;
        case 2: // the close of that bar
            CHECK(closing && machine.held() == lot());
            if (another) orders::close(machine, settings, now, {"L", 2, 1});
            break;
        case 3: // the next close
            if (!another) machine.order({"out", "out"}, other_side(), 10);
            break;
        }
    }
};

// At the close the book has all ten again, and the close of one unit brings a
// look at the lot. The immediate close is first in the lot's list, so it gets
// the ten and trades there.
void units_at_the_close(bool all, Side side) {
    Script s(all, true, side);
    s.run.open(100);
    s.run.close(110);
    CHECK(s.calculations == 2 && s.fills.size() == 2);
    const auto& out = s.fills[1];
    CHECK(out.terms.key == s.id() && out.side == s.other_side() && out.steps == 10);
    CHECK(out.price == 110 && !out.opened && s.machine.held() == 0);
    s.run.open(120);
    CHECK(s.fills.size() == 2);
}

// Nothing gives it units at the close. It stays without any, and it goes with
// its lot when another order takes the ten at 130.
void no_units_at_the_close(bool all, Side side) {
    Script s(all, false, side);
    s.run.open(100);
    s.run.close(110);
    s.run.open(120);
    CHECK(s.calculations == 2 && s.fills.size() == 1 && s.machine.held() == s.lot());
    const auto& exits = s.machine.lots().at(0).exits;
    CHECK(exits.size() == 1 && exits.at(0).terms.key == s.id() && exits.at(0).work.at(0).steps == 0);
    s.run.close(120);
    s.run.open(130);
    CHECK(s.fills.size() == 2 && s.fills[1].terms.key == "out" && s.fills[1].price == 130);
    CHECK(s.machine.held() == 0 && s.machine.lots().empty() && s.machine.cover().empty());
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(bool, Side); } cases[] = {
        {"units at the close", units_at_the_close},
        {"no units at the close", no_units_at_the_close},
    };
    bool good = true;
    for (const auto& test : cases) {
        for (const bool all : {true, false}) {
            for (const auto side : {Side::Buy, Side::Sell}) {
                try {
                    test.run(all, side);
                } catch (const std::exception& error) {
                    std::cerr << "FAIL " << test.name << (all ? ", close_all" : ", close")
                              << (side == Side::Buy ? ", long: " : ", short: ") << error.what() << '\n';
                    good = false;
                }
            }
        }
    }
    return good ? 0 : 1;
}
