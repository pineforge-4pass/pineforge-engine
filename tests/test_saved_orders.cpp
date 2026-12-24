// SPDX-License-Identifier: Apache-2.0
// A book of orders with its account is saved, loaded into a new one and played on.
// Two books get the same random calls and prices. Now and then the second one is saved
// and thrown away, and a new one loads the bytes and takes its place, for a few steps or
// for many. Both have to give the same answers and to save the same bytes after every step.
#include "../src/source/save_order_link.hpp"
#include "saved_difference.hpp"
#include "saved_in_blocks.hpp"
#include "saved_places.hpp"

#include <cstddef>
#include <exception>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pine::orders::Call;
using pine::orders::Desk;
using pineforge::QuantityIntent;
namespace save = pineforge::save;

// When a script's run asks its limits, and what one that is reached stops.
pineforge::NativeOrderRules script_rules() {
    pineforge::NativeOrderRules rules;
    rules.drawdown_behind_closes = rules.day_loss_at_each_price = true;
    rules.risk_limits_stop_calls = rules.loss_days_count_open = true;
    return rules;
}

// A book, and what a run keeps beside it.
struct Seat {
    const Market market{1, 1};
    Account account{market, Terms{6000, 1, 0.5, 0.5, Terms::PerUnit, 0.25}};
    pine::orders::Risk risk{6000, script_rules()};
    Desk desk{market, &account, &risk};
    int calls = 0;

    Seat() {
        // Each call has an origin of its own, so one that comes back wrong shows.
        desk.call_origin = [this](pine::orders::Sender, double, double) {
            pine::orders::CallOrigin origin;
            origin.bar = ++calls;
            return origin;
        };
    }
    Seat(const Seat&) = delete;
    Seat& operator=(const Seat&) = delete;

    std::string saved() const {
        return saved_test::saved_by([this](save::Writer& out) {
            save::write(out, calls);
            save::write(out, desk);
            save::write(out, account);
            save::write(out, risk);
        });
    }
    void load(const std::string& bytes) {
        saved_test::loaded_by(bytes, [this](save::Reader& in) {
            save::read(in, calls);
            save::read(in, desk);
            save::read(in, account);
            save::read(in, risk);
        });
    }
};

// Which part of two books differs, and where in it.
std::string difference(const Seat& one, const Seat& other) {
    using saved_test::difference;
    const Machine &a = one.desk, &b = other.desk;
    std::string text = "the machine's state" + difference(a.state(), b.state());
    text += "\nthe machine" + difference(a, b);
    text += "\nthe desk" + difference(one.desk, other.desk);
    text += "\nthe account's state" + difference(one.account.state(), other.account.state());
    text += "\nthe account" + difference(one.account, other.account);
    text += "\nthe limits' state" + difference(one.risk.state(), other.risk.state());
    text += "\nthe limits" + difference(one.risk, other.risk);
    return text;
}

// What the loaded books really held.
struct Met {
    std::size_t loads = 0, orders = 0, covers = 0, waiting_covers = 0, exits = 0, trails = 0, groups = 0,
                fills = 0, margin_calls = 0, limits = 0, untold = 0;
};

// What draws a number has a name that no header uses. A check of the order of draws goes
// by these names alone.
class Game {
    std::mt19937 random_;
    Met& met_;
    Seat whole_;
    std::unique_ptr<Seat> stopped_ = std::make_unique<Seat>();
    int steps_left_ = 3;

    std::size_t drawn_below(std::size_t n) { return random_() % n; }
    bool by_chance(std::size_t percent) { return drawn_below(100) < percent; }
    template<class T> T drawn_from(std::initializer_list<T> values) {
        const std::size_t place = drawn_below(values.size());
        return *(values.begin() + place);
    }

    void on_both_books(const char* what, const std::function<void(Seat&, std::ostream&)>& step) {
        std::string said[2];
        Seat* seats[] = {&whole_, stopped_.get()};
        for (int i = 0; i < 2; ++i) {
            std::ostringstream out;
            out << std::hexfloat;
            step(*seats[i], out);
            const auto& account = seats[i]->account;
            out << "\naccount " << account.equity(100) << ' ' << account.average_price() << ' '
                << account.liquidation_price().value_or(0);
            said[i] = out.str();
        }
        if (said[0] != said[1]) {
            std::cerr << what << "\n--- never stopped" << said[0] << "\n--- saved and loaded" << said[1] << '\n';
            throw std::runtime_error("FAIL the two books give other answers");
        }
        const std::string bytes = whole_.saved();
        if (stopped_->saved() != bytes)
            throw std::runtime_error(std::string("FAIL the two books save other bytes behind: ") + what
                                     + "\n" + difference(whole_, *stopped_));
        if (--steps_left_) return;
        steps_left_ = drawn_from({1, 2, 3, 20});
        auto next = std::make_unique<Seat>();
        next->load(bytes);
        if (next->saved() != bytes)
            throw std::runtime_error(std::string("FAIL a loaded book saves other bytes behind: ") + what
                                     + "\n" + difference(whole_, *next));
        stopped_ = std::move(next);
        count();
    }
    void count() {
        const auto& state = stopped_->desk.state();
        ++met_.loads;
        met_.orders += state.orders.size();
        for (const auto& order : state.orders) met_.groups += order.team != 0;
        met_.covers += state.cover.size();
        for (const auto& cover : state.cover) met_.waiting_covers += cover.waiting != 0;
        for (const auto& lot : state.lots)
            for (const auto& exit : lot.exits) {
                ++met_.exits;
                met_.trails += exit.trail.best.has_value();
            }
        met_.margin_calls += state.margin_calls;
        met_.limits += stopped_->risk.stopped().has_value();
        met_.untold += !stopped_->risk.due().empty();
    }

    static void answer(std::ostream& out, const Outcomes& outcomes) {
        for (const auto& o : outcomes)
            out << "\nanswer " << int(o.what) << ' ' << o.key.text() << ' ' << o.place << ' ' << o.before << ' '
                << int(o.why) << ' ' << o.here;
    }
    void answer(std::ostream& out, Seat& seat, const Fills& fills) {
        for (const auto& f : fills) {
            met_.fills += &seat == &whole_;
            out << "\nfill " << f.terms.key.text() << ' ' << int(f.side) << ' ' << f.steps << ' ' << f.price << ' '
                << f.opened << ' ' << f.lot << ' ' << f.owner << ' ' << f.leg << ' ' << f.margin << ' '
                << int(f.refused) << ' ' << f.place << ' ' << f.left << ' ' << seat.desk.sender(f).ref;
            if (f.refused) continue;
            const double equity = seat.account.equity(f.price);
            if (!f.opened && !f.taken.empty()) seat.risk.closed(equity);
            seat.risk.filled(equity);
        }
    }

    double any_price() { return static_cast<double>(92 + drawn_below(17)); }
    double any_units() { return static_cast<double>(1 + drawn_below(20)); }
    QuantityIntent any_size() {
        if (by_chance(50)) return QuantityIntent::all();
        if (by_chance(50)) return QuantityIntent::units(any_units());
        return QuantityIntent::fraction(static_cast<double>(1 + drawn_below(4)), 4);
    }
    Call any_call(pine::orders::Function function, std::string key, std::string lot) {
        Call made;
        made.key = std::move(key);
        made.lot_id = std::move(lot);
        made.function = function;
        made.ref = 1 + drawn_below(3);
        made.text = drawn_below(3);
        return made;
    }
    Leg any_leg(Price::Kind kind) {
        Leg made;
        made.kind = kind;
        made.from_opening = by_chance(30);
        made.level = made.from_opening ? static_cast<double>(1 + drawn_below(8)) : any_price();
        if (kind == Price::Trail) made.offset = static_cast<double>(1 + drawn_below(4));
        made.client_terms = drawn_below(3);
        return made;
    }

    void send_an_entry() {
        // The last id has more letters than a text holds without memory of its own.
        const std::string id = drawn_from({"A", "B", "C", "an entry with a long name"});
        auto next = any_call(pine::orders::Entry, id, id);
        if (by_chance(40)) next.group = {by_chance(50) ? Group::Reduce : Group::Cancel, drawn_from({"G", "H"})};
        const auto side = by_chance(60) ? Side::Buy : Side::Sell;
        const auto size = any_units();
        Price at;
        if (by_chance(50)) at = Price{drawn_from({Price::Limit, Price::Stop}), any_price()};
        else if (by_chance(10)) at = Price{Price::StopLimit, any_price(), any_price()};
        if (by_chance(60)) {
            on_both_books("entry", [&](Seat& s, std::ostream& out) {
                answer(out, s.desk.entry(next, side, size, 3, at));
            });
        } else {
            next.function = pine::orders::Order;
            on_both_books("order", [&](Seat& s, std::ostream& out) {
                answer(out, s.desk.order(next, side, size, at));
            });
        }
    }
    void send_an_exit() {
        const std::string key = drawn_from({"X", "Y", "Z"});
        auto next = any_call(pine::orders::Exit, key, key);
        if (by_chance(30)) next.group = {Group::Reduce, drawn_from({"G", "H"})};
        const Scope scope{drawn_from({"", "A", "B", "an entry with a long name"})};
        const auto size = any_size();
        std::vector<Leg> legs;
        if (by_chance(75)) legs.push_back(any_leg(Price::Limit));
        if (by_chance(75)) legs.push_back(any_leg(Price::Stop));
        if (by_chance(20)) legs.push_back(any_leg(Price::Trail));
        on_both_books("exit", [&](Seat& s, std::ostream& out) { answer(out, s.desk.exit(next, scope, size, legs)); });
    }
    void send_a_close() {
        const Scope scope{drawn_from({"", "A", "B"})};
        const auto next = any_call(pine::orders::Close, "close " + scope.id.text(), "");
        const auto size = any_size();
        const bool by_id = by_chance(50);
        on_both_books("close", [&](Seat& s, std::ostream& out) {
            answer(out, s.desk.close(next, scope, size, by_id));
        });
    }
    void a_new_price() {
        const double at = any_price();
        const auto kind = drawn_below(9);
        const bool tells = by_chance(50); // Otherwise a limit that was reached waits for the next price.
        on_both_books("a price", [&](Seat& s, std::ostream& out) {
            auto& desk = s.desk;
            if (kind == 0) answer(out, s, desk.jump(at));
            else if (kind == 1) answer(out, s, desk.observed(at));
            else if (kind == 2) answer(out, s, desk.after_close());
            else if (kind == 3) desk.look(at);
            else if (kind == 4) answer(out, s, desk.margin_call(at));
            else answer(out, s, desk.point(at, kind < 7));
            const double equity = s.account.equity(at);
            const bool held = s.account.held() != 0;
            s.risk.at_price(equity, held);
            if (tells) out << "\nlimit " << int(s.risk.passed(equity, held));
        });
    }
    void a_new_day() {
        const double at = any_price();
        on_both_books("a day", [&](Seat& s, std::ostream& out) {
            const double equity = s.account.equity(at);
            out << s.risk.next_day(equity);
            s.risk.at_price(equity, false);
        });
    }
    void new_limits() {
        pine::orders::RiskLimits next;
        if (by_chance(50)) next.fills_per_day = static_cast<int>(6 + drawn_below(20));
        if (by_chance(50)) next.drawdown.amounts[0] = static_cast<double>(200 + drawn_below(2000));
        if (by_chance(50)) next.loss_per_day.amounts[1] = static_cast<double>(5 + drawn_below(30));
        on_both_books("limits", [&](Seat& s, std::ostream&) { s.risk.declare(next); });
    }

public:
    Game(unsigned seed, Met& met) : random_(seed), met_(met) {}

    void play_steps(int steps) {
        for (int i = 0; i < steps; ++i) {
            const auto what = drawn_below(100);
            if (what < 22) send_an_entry();
            else if (what < 40) send_an_exit();
            else if (what < 44) send_a_close();
            else if (what < 48) {
                const std::string key = drawn_from({"X", "Y", "Z", "A", "B", "C"});
                on_both_books("cancel", [&](Seat& s, std::ostream& out) { answer(out, s.desk.cancel(key)); });
            } else if (what < 49) {
                on_both_books("cancel all", [](Seat& s, std::ostream& out) { answer(out, s.desk.cancel_all()); });
            } else if (what < 51) {
                const double rate = drawn_from({1.0, 1.25, 0.8});
                on_both_books("rate", [&](Seat& s, std::ostream&) { s.account.rate(rate); });
            } else if (what < 53) new_limits();
            else if (what < 56) a_new_day();
            else if (what < 74) {
                const double at = any_price();
                on_both_books("calculation", [&](Seat& s, std::ostream&) { s.desk.start_calculation(at); });
            } else a_new_price();
        }
    }
};

std::string bytes_of(const Children& children) {
    save::Writer out;
    save::write(out, children);
    return out.take();
}
// Orders that wait for the opening of another one keep their parents and their turns.
void waiting_for_a_parent() {
    std::mt19937 random(7);
    Children whole, stopped;
    std::size_t seen = 0;
    for (std::size_t step = 0; step < 4000 / saved_test::kThin; ++step) {
        const Ticket child = 1 + random() % 40, parent = 1 + random() % 40;
        const bool comes = random() % 3 != 0 && child != parent;
        for (auto* each : {&whole, &stopped}) comes ? each->add(child, parent) : void(each->remove(child));
        for (Ticket number = 1; number <= 40; ++number) {
            seen += whole.next(number) != 0;
            if (whole.parent(number) != stopped.parent(number) || whole.first(number) != stopped.first(number)
                || whole.next(number) != stopped.next(number))
                throw std::runtime_error("FAIL an order waits for another one than before");
        }
        const auto bytes = bytes_of(whole);
        if (bytes_of(stopped) != bytes) throw std::runtime_error("FAIL the waiting orders save other bytes");
        Children next;
        save::Reader in(bytes);
        save::read(in, next);
        in.done();
        stopped = std::move(next);
    }
    if (!seen) throw std::runtime_error("NOT COMPARED: no order ever stood behind another one");
}
} // namespace

int main() {
    try {
        waiting_for_a_parent();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    Met met;
    for (unsigned seed = 1; seed <= 120 / saved_test::kThin; ++seed) {
        try {
            Game(seed, met).play_steps(240);
        } catch (const std::exception& error) {
            std::cerr << "game " << seed << ": " << error.what() << '\n';
            return 1;
        }
    }
    std::cout << "loaded " << met.loads << " books with " << met.orders << " orders (" << met.groups
              << " in a group), " << met.covers << " exit calls (" << met.waiting_covers << " that wait for a lot), "
              << met.exits << " exits on lots (" << met.trails << " trails that move), " << met.margin_calls
              << " margin calls, " << met.limits << " with a limit reached and " << met.untold
              << " with one not told yet; " << met.fills << " fills\n";
    if (saved_test::kThin > 1) return 0;
    if (met.orders && met.groups && met.covers && met.waiting_covers && met.exits && met.trails
        && met.margin_calls && met.limits && met.untold && met.fills)
        return 0;
    std::cerr << "NOT COMPARED: one of these never came up\n";
    return 1;
}
