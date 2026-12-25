// SPDX-License-Identifier: Apache-2.0
// A look at the lots asks those that something has happened to since the last one, and those it
// left with an exit asleep or short of its claim. Two books get the same random calls and prices.
// One is restored from its own state before every step, so its looks ask every lot. Both must
// show the same after each step. A lot that nothing has happened to costs a cancel nothing.
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

struct Book final : Machine {
    Book() : Machine({1, 1}) { start_calculation(100); }

    // As a script's cancel does it: the others of a cancel group end, too.
    Outcomes cancel(Ticket number) {
        storage::Index<> numbers(match_pool());
        numbers.insert(number);
        return cancel_selected(numbers, nullptr);
    }

    void show(std::ostream& out) const {
        out << std::hexfloat << "\nbook " << state().tail << ' ' << held() << ' ' << projected();
        for (const auto& o : orders())
            out << "\norder " << o.terms.key << ' ' << int(o.side) << ' ' << o.steps << ' ' << o.place << ' '
                << o.team << ' ' << int(o.first_leg);
        for (const auto& c : cover()) out << "\ncover " << c.number << ' ' << c.waiting;
        for (const auto& lot : lots()) {
            out << "\nlot " << lot.number << ' ' << lot.id << ' ' << lot.steps;
            for (const auto exit : lot.spent) out << " spent " << exit;
            for (const auto& x : lot.exits) {
                out << "\nexit " << x.number << ' ' << x.terms.key << ' ' << x.plan << ' ' << x.made << ' '
                    << x.asleep << ' ' << x.team << ' ' << x.cover << ' ' << x.trail.best.value_or(0) << ' '
                    << x.trail.place;
                for (const auto& p : x.work)
                    out << " price " << int(p.kind) << ' ' << p.level.value_or(0) << ' ' << p.place << ' '
                        << p.steps << ' ' << int(p.first_leg);
            }
        }
    }
};

class Game {
    std::mt19937 random_;
    Book due_, all_;

    std::size_t under(std::size_t n) { return random_() % n; }
    bool in(std::size_t percent) { return under(100) < percent; }
    template<class T> T one_of(std::initializer_list<T> values) { return *(values.begin() + under(values.size())); }

    template<class Step>
    void both(const char* what, const Step& step) {
        all_.restore(all_.state());
        std::string shown[2];
        Book* const books[] = {&due_, &all_};
        for (int i = 0; i < 2; ++i) {
            std::ostringstream said;
            try {
                step(*books[i], said);
            } catch (const std::exception& e) {
                said << "threw " << e.what();
            }
            books[i]->show(said);
            shown[i] = said.str();
        }
        if (shown[0] == shown[1]) return;
        throw std::runtime_error(std::string(what) + "\n--- the lots that are due are asked\n" + shown[0]
                                 + "\n--- every lot is asked\n" + shown[1]);
    }
    static void answer(std::ostream& said, const Outcomes& outcomes) {
        for (const auto& o : outcomes) said << "outcome " << int(o.what) << ' ' << o.key << ' ' << o.place << ' ';
    }

    double price() { return static_cast<double>(92 + under(17)); }
    Group group() {
        if (in(60)) return {};
        return {one_of({Group::Reduce, Group::Cancel, Group::ReduceAll}), one_of({"G", "H"})};
    }
    QuantityIntent wish() {
        if (in(50)) return QuantityIntent::all();
        if (in(50)) return QuantityIntent::units(static_cast<double>(1 + under(8)));
        return QuantityIntent::fraction(static_cast<double>(1 + under(4)), 4);
    }

    void order() {
        Instruction terms{one_of({"E", "F"}), one_of({"A", "B", "C", "7"})};
        terms.group = group();
        const auto side = in(70) ? Side::Buy : Side::Sell;
        const auto units = static_cast<Steps>(1 + under(6));
        Price at;
        if (in(40)) at = Price{one_of({Price::Limit, Price::Stop}), price()};
        both("order", [&](Book& book, std::ostream& said) {
            answer(said, book.place(book.quote(terms, side, units, at)));
        });
    }
    void exit() {
        const auto* const key = one_of({"X", "Y", "Z"});
        Instruction terms{key, key};
        terms.once_per_lot = in(70);
        terms.group = group();
        Cover next{terms, Scope{one_of({"", "A", "B", "7"})}, wish(), {}};
        if (in(25)) {
            next.terms.group = {};
            next.legs.push_back({Price::Market});
        } else {
            if (in(70)) next.legs.push_back({Price::Limit, price()});
            if (in(70)) next.legs.push_back({Price::Stop, price()});
            if (in(20)) next.legs.push_back({Price::Trail, price(), false, static_cast<double>(1 + under(4))});
        }
        const auto& calls = due_.cover();
        const auto old = std::find_if(calls.begin(), calls.end(), [&](const Cover& call) {
            return call.terms.key == next.terms.key && call.scope.id == next.scope.id;
        });
        const Ticket ticket = old == calls.end() ? 0 : old->number;
        both("exit", [&](Book& book, std::ostream& said) {
            const auto outcome = ticket ? book.amend(ticket, next) : book.protect(next);
            said << "outcome " << int(outcome.what);
        });
    }
    void close() {
        const Scope scope{one_of({"", "A", "B", "7"})};
        const auto size = wish();
        both("close", [&](Book& book, std::ostream& said) {
            answer(said, book.place(book.closing({"close", "close"}, scope, size)));
        });
    }
    void cancel() {
        std::vector<Ticket> standing;
        for (const auto& order : due_.orders()) standing.push_back(order.place);
        for (const auto& call : due_.cover()) standing.push_back(call.number);
        if (standing.empty()) return;
        const auto ticket = standing[under(standing.size())];
        both("cancel", [&](Book& book, std::ostream& said) { answer(said, book.cancel({ticket})); });
    }
    void print() {
        const auto at = price();
        const bool calculates = in(60);
        both("print", [&](Book& book, std::ostream& said) {
            for (const auto& fill : book.jump(at))
                said << "fill " << fill.terms.key << ' ' << fill.steps << ' ' << fill.owner << ' ' << fill.place << ' ';
            if (calculates) book.start_calculation(at);
        });
    }

public:
    explicit Game(unsigned seed) : random_(seed) {}

    void play(int steps) {
        for (int i = 0; i < steps; ++i) {
            const auto what = under(100);
            if (what < 25) order();
            else if (what < 55) exit();
            else if (what < 63) close();
            else if (what < 82) cancel();
            else print();
        }
    }
};

// So many lots have an exit each, and one of them has just got another. What does a cancel ask?
// Guests are lots that have come and gone since, with an exit each and no look in between.
std::uint64_t asked_by_a_cancel(std::size_t lots, int guests) {
    Book book;
    const auto exits = [&](std::size_t wanted) {
        if (book.exit_count() != wanted) throw std::runtime_error("each lot must have its exits");
    };
    for (std::size_t i = 0; i < lots; ++i)
        book.place(book.quote({"in", "lot " + std::to_string(i)}, Side::Buy, 2, {}));
    book.jump(100);
    book.start_calculation(100);
    book.protect({{"out", "out"}, {}, QuantityIntent::all(), {{Price::Stop, 50}}});
    exits(lots);
    const auto far_away = [&] {
        book.place(book.quote({"far", "far"}, Side::Buy, 1, {Price::Limit, 40}));
        return book.orders().back().place;
    };
    book.cancel({far_away()}); // the first one looks at each of them
    book.protect({{"own", "own"}, Scope{"lot 0"}, QuantityIntent::all(), {{Price::Limit, 150}}});
    for (int i = 0; i < guests; ++i) {
        book.place(book.quote({"in", "guest"}, Side::Buy, 1, {}));
        book.jump(100);
        exits(lots + 2);
        book.place(book.closing({"close", "close"}, Scope{"guest"}, QuantityIntent::all()));
        book.jump(100);
        exits(lots + 1);
    }
    const auto ticket = far_away();
    const auto before = book.rows_touched();
    book.cancel({ticket});
    return book.rows_touched() - before;
}
} // namespace

int main() {
    try {
        for (unsigned seed = 1; seed <= 40; ++seed) {
            try {
                Game(seed).play(250);
            } catch (const std::exception& e) {
                throw std::runtime_error("game " + std::to_string(seed) + ": " + e.what());
            }
        }
        const auto few = asked_by_a_cancel(5, 0), many = asked_by_a_cancel(500, 0);
        const auto later = asked_by_a_cancel(5, 100);
        std::cout << "a cancel asks " << few << " among 5 lots, " << many << " among 500, and " << later
                  << " among 5 when 100 others have come and gone\n";
        if (few != many) throw std::runtime_error("lots that nothing has happened to must not be asked");
        if (few != later) throw std::runtime_error("a lot that is due must be asked, whoever came and went since");
    } catch (const std::exception& e) {
        std::cerr << "test_order_machine_due_looks: " << e.what() << '\n';
        return 1;
    }
}
