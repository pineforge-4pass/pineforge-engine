// SPDX-License-Identifier: Apache-2.0
// An exit call that says what already stands is not worked out again, and one with
// other prices alone writes these where they stand. Two desks get the same random
// script. On the second every exit carries another price limit than the call
// before, so high that no fill meets it: none of its calls repeats the last one,
// and each goes the whole way. Both must show the same answers, fills, places,
// labels and book after every step.
#include <orders/call.hpp>

#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pine::orders::Call;
using pine::orders::CallOrigin;
using pine::orders::Sender;
using pineforge::QuantityIntent;

constexpr Steps no_limit = std::numeric_limits<Steps>::max();

// Every number to its last bit.
struct Text {
    std::ostringstream out;
    Text() { out << std::hexfloat; }
    template<class T> Text& operator<<(const T& value) { out << value << ' '; return *this; }
    Text& operator<<(const std::optional<double>& value) {
        return value ? *this << *value : *this << "none";
    }
    Text& operator<<(const std::optional<Grant>& grant) {
        if (!grant) return *this << "no-grant";
        return *this << grant->level << grant->units << grant->client_terms << grant->limit;
    }
    Text& operator<<(const Sender& s) { return *this << int(s.function) << s.ref << s.text; }
    Text& operator<<(const Price& p) { return *this << int(p.kind) << p.level << p.limit; }
    Text& operator<<(const Trigger& t) { return *this << static_cast<const Price&>(t) << t.offset; }
    // The price limit is left out: it is what the two desks differ in.
    Text& operator<<(const Instruction& t) {
        return *this << t.key << t.lot_id << int(t.from) << int(t.group.kind) << t.group.name;
    }
    Text& operator<<(const QuantityIntent& wish) {
        *this << int(wish.kind());
        if (wish.kind() == QuantityIntent::Kind::Units) *this << wish.units();
        if (wish.kind() == QuantityIntent::Kind::Fraction) *this << wish.numerator() << wish.denominator();
        return *this;
    }
    Text& operator<<(const Leg& leg) {
        return *this << int(leg.kind) << leg.level << leg.from_opening << leg.offset << leg.client_terms;
    }
};

struct Played : pine::orders::Desk {
    using Desk::Desk;
    using Desk::book_revision;

    void show(Text& t) const {
        const auto& s = state();
        t << s.tail << s.here << s.margin_calls << s.name_places << held() << projected() << exit_count();
        for (const auto& name : s.seen) t << name;
        for (const auto& row : s.book) t << row.id << row.steps << row.lot << row.below;
        for (const std::string_view name : {"G", "H"})
            for (const auto kind : {Group::Cancel, Group::Reduce})
                t << s.groups.find({kind, name}).value_or(0);
        for (const auto& o : orders()) {
            const auto label = placement(o);
            t << "\norder" << o.terms << int(o.side) << o.steps << o.price << o.place << o.armed << o.margin
              << o.team << int(o.first_leg) << o.no_side << o.lowered << o.sent << o.seed << label.sender
              << label.origin.bar;
            if (o.close) t << "closes" << o.close->id;
        }
        for (const auto& c : cover()) {
            const auto label = placement(c);
            t << "\ncover" << c.terms << c.terms.call << c.scope.id << c.wish << c.waiting << c.number
              << label.sender << label.origin.bar;
            for (const auto& leg : c.legs) t << leg;
        }
        for (const auto& lot : lots()) {
            t << "\nlot" << lot.number << lot.id << lot.steps << lot.size << lot.opened_at << lot.below
              << lot.arrival << sender(lot);
            for (const auto ticket : lot.spent) t << "spent" << ticket;
            for (const auto& key : done(lot)) t << "done" << key;
            for (const auto& x : lot.exits) show(t, x);
        }
    }

private:
    void show(Text& t, const Exit& x) const {
        const auto label = placement(x);
        t << "\nexit" << x.number << x.terms << x.terms.call << x.plan << x.made << x.asleep << x.team << x.cover
          << x.scope.id << x.wish << label.sender << label.origin.bar;
        for (const auto& leg : x.legs) t << leg;
        for (const auto& p : x.work)
            t << "price" << int(p.kind) << p.level << p.leg << p.place << p.steps << p.reservation
              << p.last_call << p.client_terms << int(p.first_leg) << p.entry << sender(x, p);
        const auto& trail = x.trail;
        t << "trail" << trail.price << trail.distance << trail.start << trail.offset << trail.best
          << trail.place << int(trail.halt);
    }
};

// A limit that is reached from the start and leaves so many units to the script's calls.
Limits::Terms leaving(Steps room) {
    Limits::Terms terms;
    terms.day_fills = 0;
    terms.left_to_calls = room;
    return terms;
}

// A desk and what belongs to the script that plays on it.
struct Seat {
    Steps room = no_limit; // what the script's calls may trade
    Limits limits{leaving(no_limit)};
    int calls = 0;
    Played desk;

    Seat() : desk({1, 1}, nullptr, &limits) {
        // Each call has an origin of its own, so a label that stays behind shows.
        desk.call_origin = [this](Sender, double, double) {
            CallOrigin origin;
            origin.bar = ++calls;
            return origin;
        };
    }
    Seat(const Seat&) = delete;
    Seat& operator=(const Seat&) = delete;

    // An exit shows another call only when it goes over to that one, even
    // after its own call has left the book.
    void check_labels() {
        for (const auto& lot : desk.lots())
            for (const auto& x : lot.exits) {
                const std::pair now(x.cover, desk.placement(x).origin.bar);
                const auto [it, fresh] = labels.try_emplace(x.number, now);
                if (!fresh && it->second.first == now.first && it->second != now)
                    throw std::runtime_error("FAIL an exit lost the label of its call");
                it->second = now;
            }
    }
    std::map<Ticket, std::pair<Ticket, std::int32_t>> labels;
};

struct Said {
    Call call;
    Scope scope;
    QuantityIntent wish = QuantityIntent::all();
    std::vector<Leg> legs;
};

// How often each case of a repeated call really came up.
struct Met {
    int calls = 0, repeated = 0, same_book = 0, waiting = 0, several = 0, unnamed = 0, in_group = 0,
        without_units = 0, used_up = 0, fills = 0;
    // The same of those that only had other prices, and those where one price of two has moved.
    int moved = 0, moved_several = 0, moved_unnamed = 0, moved_in_group = 0, moved_without_units = 0,
        one_of_two = 0;
};

class Game {
    std::mt19937 random_;
    Met& met_;
    Seat repeating_, whole_;
    std::map<std::pair<std::string, std::string>, Said> said_; // the last call of each exit
    // The book and the room that each exit met when it was last repeated.
    std::map<std::pair<std::string, std::string>, std::tuple<std::uint64_t, Steps, Steps>> stood_;
    int limits_ = 0;

    std::size_t under(std::size_t n) { return random_() % n; }
    bool in(std::size_t percent) { return under(100) < percent; }
    template<class T> T one_of(std::initializer_list<T> values) { return *(values.begin() + under(values.size())); }

    // Do the same on both and compare what each answers.
    void both(const char* what, const std::function<void(Seat&, Text&)>& step) {
        std::string shown[2];
        Seat* seats[] = {&repeating_, &whole_};
        for (int i = 0; i < 2; ++i) {
            Text text;
            try {
                step(*seats[i], text);
            } catch (const std::exception& e) {
                text << "threw" << e.what();
            }
            seats[i]->check_labels();
            text << "\nbook";
            seats[i]->desk.show(text);
            shown[i] = text.out.str();
        }
        if (shown[0] == shown[1]) return;
        std::cerr << what << "\n--- a call may be repeated\n" << shown[0]
                  << "\n--- every call goes the whole way\n" << shown[1] << '\n';
        throw std::runtime_error("FAIL the two desks differ");
    }
    static void answer(Text& t, const Outcomes& outcomes) {
        for (const auto& o : outcomes)
            t << "outcome" << int(o.what) << o.key << o.place << o.before << int(o.why) << o.here;
    }
    void answer(Text& t, const Played& desk, const Fills& fills) {
        for (const auto& f : fills) {
            ++met_.fills;
            t << "fill" << f.terms << int(f.side) << f.steps << f.price << f.opened << f.lot << f.owner << f.leg
              << f.margin << int(f.refused) << f.place << f.left << f.price_order << f.general_cover << f.team
              << f.trigger << f.raw_price << desk.sender(f);
            for (const auto& cut : f.taken)
                t << cut.lot << cut.steps << cut.index << cut.remaining << cut.opened_at << cut.opening;
            for (const auto& arm : f.arms) t << arm.cover << arm.index << arm.leg << arm.level << arm.id << arm.place;
        }
    }

    double price() { return static_cast<double>(92 + under(17)); }
    Group group() {
        if (in(60)) return {};
        return {in(70) ? Group::Reduce : in(70) ? Group::Cancel : Group::ReduceAll, one_of({"G", "H"})};
    }
    // "An exit's group always reduces." (docs/order-machine.md, rule 14.)
    Group group_of_an_exit() {
        auto made = group();
        if (made.kind != Group::None) made.kind = Group::Reduce;
        return made;
    }
    QuantityIntent wish() {
        if (in(50)) return QuantityIntent::all();
        if (in(50)) return QuantityIntent::units(static_cast<double>(1 + under(12)));
        return QuantityIntent::fraction(static_cast<double>(1 + under(4)), 4);
    }
    Leg leg(Price::Kind kind) {
        Leg made;
        made.kind = kind;
        made.from_opening = in(30);
        made.level = made.from_opening ? static_cast<double>(1 + under(8)) : price();
        if (made.from_opening && in(4)) made.level = pine::orders::none;
        if (kind == Price::Trail) made.offset = static_cast<double>(1 + under(4));
        made.client_terms = under(3);
        return made;
    }
    std::vector<Leg> legs() {
        if (in(3)) return {{Price::Market}};
        std::vector<Leg> made;
        if (in(75)) made.push_back(leg(Price::Limit));
        if (in(75)) made.push_back(leg(Price::Stop));
        if (in(8)) made.push_back(leg(Price::Stop));
        if (in(12)) made.push_back(leg(Price::Trail));
        return made;
    }
    Said fresh() {
        Said next;
        next.call.key = next.call.lot_id = one_of({"X", "Y", "Z"});
        next.call.function = pine::orders::Exit;
        next.call.ref = 1 + under(3);
        next.call.group = group_of_an_exit();
        if (in(2)) next.call.from = From::ThisPoint;
        next.scope.id = one_of({"", "A", "B"});
        next.wish = wish();
        next.legs = legs();
        return next;
    }
    // One thing of the call is another one now.
    void change(Said& next) {
        const auto what = under(6);
        if (what == 0) next.wish = wish();
        else if (what == 1) next.call.group = group_of_an_exit();
        else if (what == 2 || next.legs.empty()) next.legs = legs();
        else {
            auto& one = next.legs.at(under(next.legs.size()));
            if (what == 3) one.level += in(50) ? 1 : -1;
            else if (what == 4) one.client_terms = (one.client_terms + 1) % 3;
            else one = leg(one.kind == Price::Market ? Price::Stop : one.kind);
        }
    }
    // The script follows the market: all its prices go along, or one of them.
    void move(Said& next) {
        const double by = one_of({-2., -1., 1., 2.});
        const auto alone = in(70) ? next.legs.size() : under(next.legs.size() + 1);
        for (std::size_t i = 0; i < next.legs.size(); ++i)
            if (alone == next.legs.size() || i == alone) next.legs[i].level += by;
    }

    void exit() {
        Said next;
        if (said_.empty() || in(20)) {
            next = fresh();
        } else {
            auto it = said_.begin();
            std::advance(it, under(said_.size()));
            next = it->second;
            if (in(40)) next.call.ref = 1 + under(3); // another line of the script can send the same exit
            if (in(20)) change(next);
            else if (in(40)) move(next);
        }
        said_[{next.call.key, next.scope.id.text()}] = next;
        ++met_.calls;
        both("exit", [&](Seat& seat, Text& text) {
            auto call = next.call;
            call.highest = 1e6; // far above every price here
            if (&seat == &whole_) *call.highest += ++limits_;
            const auto revision = seat.desk.book_revision();
            const auto tail = seat.desk.state().tail;
            answer(text, seat.desk.exit(call, next.scope, next.wish, next.legs));
            if (tail == seat.desk.state().tail) return;
            // Each exit that is made anew changes the book, and so does its call.
            const auto changes = seat.desk.book_revision() - revision;
            if (changes > 1 || (changes && !moves(seat.desk, tail))) return;
            if (&seat == &whole_) throw std::logic_error("NOT COMPARED: this desk must go the whole way");
            if (changes) count_moved(next, tail);
            else count(next);
        });
    }
    // Does an exit belong to the call that came behind this ticket? It has got the next one.
    static bool moves(const Played& desk, Ticket tail) {
        for (const auto& lot : desk.lots())
            for (const auto& x : lot.exits)
                if (x.cover == tail + 1) return true;
        return false;
    }
    void count_moved(const Said& next, Ticket tail) {
        ++met_.moved;
        int exits = 0;
        for (const auto& lot : repeating_.desk.lots())
            for (const auto& x : lot.exits) {
                if (x.cover != tail + 1) continue;
                ++exits;
                met_.moved_in_group += x.team != 0;
                met_.moved_without_units += !x.made;
                met_.one_of_two += x.work.size() == 2 && (x.work[0].place > tail) != (x.work[1].place > tail);
            }
        met_.moved_several += exits > 1;
        met_.moved_unnamed += next.scope.id.empty();
    }
    void count(const Said& next) {
        ++met_.repeated;
        std::size_t covered = 0;
        bool any = false;
        for (const auto& lot : repeating_.desk.lots()) {
            if (!next.scope.includes(lot.id)) continue;
            any = true;
            bool found = false;
            for (const auto& x : lot.exits) {
                if (x.terms.key != next.call.key) continue;
                found = true;
                met_.in_group += x.team != 0;
                met_.without_units += !x.made;
                break;
            }
            covered += found;
            met_.used_up += !found;
        }
        met_.waiting += !any;
        met_.several += covered > 1;
        met_.unnamed += next.scope.id.empty();
        const auto& desk = repeating_.desk;
        const std::tuple now(desk.book_revision(), desk.projected(), repeating_.room);
        auto& before = stood_[{next.call.key, next.scope.id.text()}];
        met_.same_book += std::exchange(before, now) == now;
    }

    void order() {
        Call call;
        call.key = one_of({"A", "B", "C", "D"});
        call.lot_id = one_of({"A", "B"});
        call.function = pine::orders::Order;
        call.ref = 1 + under(3);
        call.group = group();
        const auto side = in(65) ? Side::Buy : Side::Sell;
        const auto units = static_cast<double>(1 + under(10));
        Price at;
        if (in(45)) at = Price{one_of({Price::Limit, Price::Stop}), price()};
        else if (in(5)) at = Price{Price::StopLimit, price(), price()};
        both("order", [&](Seat& s, Text& t) { answer(t, s.desk.order(call, side, units, at)); });
    }
    void close() {
        Call call;
        const Scope scope{one_of({"", "A", "B"})};
        call.key = "close " + scope.id;
        call.function = pine::orders::Close;
        call.ref = 4;
        const auto size = wish();
        const bool by_id = in(50);
        both("close", [&](Seat& s, Text& t) { answer(t, s.desk.close(call, scope, size, by_id)); });
    }
    void print() {
        const double at = price();
        const auto kind = under(8);
        both("print", [&](Seat& s, Text& t) {
            auto& desk = s.desk;
            if (kind == 0) answer(t, desk, desk.jump(at));
            else if (kind == 2) answer(t, desk, desk.observed(at));
            else if (kind == 3) answer(t, desk, desk.after_close());
            else if (kind == 4) desk.look(at);
            else answer(t, desk, desk.point(at, kind == 5));
        });
    }

public:
    Game(unsigned seed, Met& met) : random_(seed), met_(met) {}

    void play(int steps) {
        for (int i = 0; i < steps; ++i) {
            const auto what = under(100);
            if (what < 40) exit();
            else if (what < 52) order();
            else if (what < 55) close();
            else if (what < 58) {
                const std::string key = one_of({"X", "Y", "Z", "A", "B", "C", "D"});
                both("cancel", [&](Seat& s, Text& t) { answer(t, s.desk.cancel(key)); });
            } else if (what < 59) {
                if (in(30)) both("cancel all", [](Seat& s, Text& t) { answer(t, s.desk.cancel_all()); });
            } else if (what < 61) {
                const Steps room = one_of<Steps>({0, 5, no_limit, no_limit});
                both("room", [&](Seat& s, Text&) {
                    s.room = room;
                    s.limits.declare(leaving(room));
                });
            } else if (what < 80) {
                const double at = price();
                both("start", [&](Seat& s, Text&) { s.desk.start_calculation(at); });
            } else {
                print();
            }
        }
    }
};
} // namespace

int main() {
    Met met;
    for (unsigned seed = 1; seed <= 200; ++seed) {
        try {
            Game(seed, met).play(400);
        } catch (const std::exception& e) {
            std::cerr << "game " << seed << ": " << e.what() << '\n';
            return 1;
        }
    }
    std::cout << "exit calls " << met.calls << ", repeated " << met.repeated << ": on the same book "
              << met.same_book << ", waiting " << met.waiting << ", several lots " << met.several
              << ", unnamed " << met.unnamed << ", in a group " << met.in_group << ", without units "
              << met.without_units << ", lots already used " << met.used_up << "; with other prices " << met.moved
              << ": several lots " << met.moved_several << ", unnamed " << met.moved_unnamed << ", in a group "
              << met.moved_in_group << ", without units " << met.moved_without_units << ", one price of two "
              << met.one_of_two << "; fills " << met.fills / 2 << '\n';
    for (int cases : {met.repeated, met.same_book, met.waiting, met.several, met.unnamed, met.in_group,
                      met.without_units, met.used_up, met.moved, met.moved_several, met.moved_unnamed,
                      met.moved_in_group, met.moved_without_units, met.one_of_two}) {
        if (cases) continue;
        std::cerr << "NOT COMPARED: a case of the repeated call never came up\n";
        return 1;
    }
    return 0;
}
