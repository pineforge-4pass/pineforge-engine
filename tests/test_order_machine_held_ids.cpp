// SPDX-License-Identifier: Apache-2.0
// The table of names has the id of a lot since the lot opened. So neither a close that names it nor
// the fill that takes the last of it looks for the id. They only ask whether the table grows, and a
// table that lies in a file is not read for that.
//
// The table gives the order in which one call closes several lots. Two books get the same random
// calls and prices. One of them looks for the id of each of its lots, as for a lot that somebody has
// handed in. Both must make the same trades, one behind the other. A third book, whose table grows
// only when a new name comes, must give itself away.
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::order_machine::storage {
struct NameReads {
    static std::uint64_t count(const Pool& pool) { return pool.file_.backing_reads(); }
};
} // namespace pineforge::order_machine::storage

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

struct Book final : Machine {
    // So many bytes of the table of names lie in memory.
    explicit Book(std::size_t names = std::size_t{32} << 20) : Machine({1, 1}) {
        state().seen.pool()->configure(names);
        start_calculation(100);
    }

    // As a script's cancel does it: the others of a cancel group end, too.
    Outcomes cancel(Ticket number) {
        storage::Index<> numbers(match_pool());
        numbers.insert(number);
        return cancel_selected(numbers, nullptr);
    }
    // From here on it looks for the ids of the lots that it holds now.
    void look_for_ids() {
        if (std::none_of(lots().begin(), lots().end(), [](const Lot& lot) { return lot.seen; })) return;
        State handed_in = state();
        for (auto& lot : handed_in.lots) lot.seen = false;
        restore(std::move(handed_in));
    }
    // As if the table had not grown since it had so many places.
    void keep_places(std::size_t places) {
        if (state().name_places == places) return;
        State smaller = state();
        smaller.name_places = places;
        restore(std::move(smaller));
    }
    std::string show() const {
        std::ostringstream out;
        out << "\nbook " << held() << ", last ticket " << state().tail << ", " << state().seen.size()
            << " names in " << state().name_places << " places";
        for (const auto& lot : lots()) {
            out << "\nlot " << lot.number << ' ' << lot.id << ' ' << lot.steps;
            for (const auto& x : lot.exits)
                for (const auto& p : x.work)
                    out << ", " << x.terms.key << " with ticket " << p.place << " for " << p.steps;
        }
        for (const auto& o : orders()) out << "\norder " << o.terms.key << ' ' << o.place << ' ' << o.steps;
        return out.str();
    }
};

// How often is the table read for the call of a close, and for the fill that ends the lot?
void nobody_looks_for_a_held_id() {
    using pineforge::detail::ScratchRun;
    ScratchRun::Scope alone(std::make_shared<ScratchRun>(0)); // no shared pages: each look reads the file
    Book book(0);
    const auto id = [](int number) { return "entry " + std::to_string(number); };
    for (int i = 0; i < 40; ++i) {
        book.place(book.quote({"in", id(i)}, Side::Buy, 1, {}));
        book.jump(100);
        book.start_calculation(100);
    }
    const auto reads = [&](const auto& act) {
        const auto& pool = *book.state().seen.pool();
        const auto before = storage::NameReads::count(pool);
        act();
        return storage::NameReads::count(pool) - before;
    };
    bool found = false;
    const auto look = reads([&] { found = book.state().seen_at.count({0, id(7)}); });
    const auto call = reads([&] {
        book.place(book.closing({"out", "out"}, Scope{id(7)}, QuantityIntent::all()));
    });
    const auto fill = reads([&] { book.jump(100); });
    std::cout << "the table is read " << look << " times to look for an id, " << call
              << " times for a close that names a lot and " << fill << " times for its fill\n";
    if (!found || !look || book.lots().size() != 39)
        throw std::runtime_error("NOT COMPARED: a look must read the table, and the close must end one lot");
    if (call || fill) throw std::runtime_error("nobody may look for the id of a held lot");
}

struct Count {
    int several = 0; // prices at which exits have closed more than one lot
    int late = 0;    // prices at which the third book has made other trades
    std::uint64_t sum = 14695981039346656037u; // over all answers and trades
};
// This sum was taken from the program before its names were laid in buckets.
constexpr std::uint64_t known_sum = 14404176265293484588u;

class Game {
    std::mt19937 random_;
    const unsigned kind_; // of its ids
    Count& count_;
    Book now_, looks_, late_;
    std::vector<std::string> ids_;
    std::size_t most_ = 0; // so many ids for now

    std::size_t under(std::size_t n) { return random_() % n; }
    bool in(std::size_t percent) { return under(100) < percent; }
    template<class T> T one_of(std::initializer_list<T> values) { return *(values.begin() + under(values.size())); }

    // One step for all three. Has the third book answered otherwise?
    template<class Step>
    bool each(const char* what, const Step& step) {
        looks_.look_for_ids();
        const auto names = late_.state().seen.size(), places = late_.state().name_places;
        Book* const books[] = {&now_, &looks_, &late_};
        std::string said[3];
        for (int i = 0; i < 3; ++i) {
            std::ostringstream out;
            try {
                step(*books[i], out);
            } catch (const std::exception& e) {
                out << "threw " << e.what();
            }
            said[i] = out.str();
        }
        const auto ours = said[0] + now_.show(), looked = said[1] + looks_.show();
        if (ours != looked)
            throw std::runtime_error(std::string(what) + "\n--- no id of a held lot is looked for" + ours
                                     + "\n--- each of them is" + looked);
        for (const unsigned char letter : said[0]) count_.sum = (count_.sum ^ letter) * 1099511628211u;
        const bool other = said[2] != said[0];
        if (other) late_.restore(now_.state());
        if (late_.state().seen.size() == names) late_.keep_places(places);
        return other;
    }
    static void answer(std::ostream& said, const Outcomes& outcomes) {
        for (const auto& o : outcomes) said << "\noutcome " << int(o.what) << ' ' << o.key << ' ' << o.place;
    }
    // The next price. On how many lots have exits traded there?
    static int reach(Book& book, double price, std::ostream& said) {
        Ticket last = 0;
        int lots = 0;
        for (const auto& fill : book.jump(price)) {
            said << "\nfill " << fill.terms.key << ' ' << int(fill.side) << ' ' << fill.steps << " at " << fill.price
                 << " opens " << fill.opened << " takes";
            for (const auto& cut : fill.taken) said << ' ' << cut.lot << ':' << cut.steps;
            lots += fill.owner && std::exchange(last, fill.owner) != fill.owner;
        }
        book.start_calculation(price);
        return lots;
    }

    // Three kinds of ids: with a number that counts up, as most scripts have them, with hashes that lie far
    // apart, or every second one with the same hash. 31 * 'A' + 'a' is 31 * 'B' + 'B', so all words of these
    // pairs have one place in the table.
    std::string new_id() {
        const auto number = ids_.size();
        std::ostringstream id;
        if (kind_ == 0) {
            id << "id " << number;
        } else if (kind_ == 1 && number % 2) {
            for (int bit = 8; bit--;) id << (((number >> bit) & 1) ? "BB" : "Aa");
        } else {
            id << std::hex << static_cast<std::uint32_t>(number + 1) * 0x9E3779B1u;
        }
        ids_.push_back(id.str());
        return ids_.back();
    }
    // Three less than there may be: a lot that a close or an exit opens has the id of that one.
    std::string next_id() {
        if (ids_.empty() || (ids_.size() + 3 < most_ && in(75))) return new_id();
        return ids_[under(ids_.size())];
    }
    // That of a lot, or of an order that can still open one.
    std::string held_id() {
        const auto lots = now_.lots().size(), all = lots + now_.orders().size();
        if (!all) return "nobody";
        const auto at = under(all);
        return at < lots ? now_.lots()[at].id.text() : now_.orders()[at - lots].terms.lot_id.text();
    }
    double price() { return static_cast<double>(92 + under(17)); }
    Group group() {
        if (in(60)) return {};
        const auto kind = one_of({Group::Reduce, Group::Cancel, Group::ReduceAll});
        return {kind, one_of({"G", "H"})};
    }

    void order() {
        const auto id = next_id();
        Instruction terms{id, id};
        terms.group = group();
        const auto side = in(85) ? Side::Buy : Side::Sell;
        const auto units = static_cast<Steps>(1 + under(3));
        Price at;
        if (in(35)) at = Price{one_of({Price::Limit, Price::Stop}), price()};
        each("order", [&](Book& book, std::ostream& said) {
            answer(said, book.place(book.quote(terms, side, units, at)));
        });
    }
    void exit() {
        const auto& calls = now_.cover();
        Cover next{{}, {}, QuantityIntent::all(), {}};
        if (!calls.empty() && in(25)) { // the same call once more
            const auto& old = calls[under(calls.size())];
            next = Cover{old.terms, old.scope, old.wish, old.legs};
        } else {
            const auto* const key = one_of({"X", "Y"});
            next.terms = Instruction{key, key};
            next.terms.once_per_lot = in(70);
            if (in(40)) next.terms.group = {Group::Reduce, one_of({"G", "H"})}; // the only kind for an exit
            if (in(40)) next.scope.id = held_id();
            next.legs.push_back({Price::Limit, price()});
            if (in(50)) next.legs.push_back({Price::Stop, price()});
        }
        const auto old = std::find_if(calls.begin(), calls.end(), [&](const Cover& call) {
            return call.terms.key == next.terms.key && call.scope.id == next.scope.id;
        });
        const Ticket ticket = old == calls.end() ? 0 : old->number;
        each("exit", [&](Book& book, std::ostream& said) {
            const auto outcome = ticket ? book.amend(ticket, next) : book.protect(next);
            said << "\noutcome " << int(outcome.what);
        });
    }
    void close() {
        Scope scope;
        if (in(85)) scope.id = held_id();
        const auto size = in(60) ? QuantityIntent::all() : QuantityIntent::units(1);
        each("close", [&](Book& book, std::ostream& said) {
            answer(said, book.place(book.closing({"out", "out"}, scope, size)));
        });
    }
    void cancel() {
        std::vector<Ticket> standing;
        for (const auto& order : now_.orders()) standing.push_back(order.place);
        for (const auto& call : now_.cover()) standing.push_back(call.number);
        if (standing.empty()) return;
        const auto ticket = standing[under(standing.size())];
        each("cancel", [&](Book& book, std::ostream& said) { answer(said, book.cancel(ticket)); });
    }
    void print() {
        const auto at = price();
        count_.late += each("price", [&](Book& book, std::ostream& said) {
            const auto lots = reach(book, at, said);
            if (&book == &now_ && lots > 1) ++count_.several;
        });
    }
    void step() {
        const auto what = under(100);
        if (what < 30) order();
        else if (what < 55) exit();
        else if (what < 68) close();
        else if (what < 75) cancel();
        else print();
    }
    // Ids that the table lacks open a lot each, all others closed, until it has as many as it shall have.
    void fill_table() {
        std::size_t next = 0;
        while (now_.state().seen.size() < most_) {
            while (next < ids_.size() && now_.state().seen_at.count({0, ids_[next]})) ++next;
            const auto id = next < ids_.size() ? ids_[next] : new_id();
            each("a flat book", [&](Book& book, std::ostream& said) {
                answer(said, book.place(book.closing({"out", "out"}, {}, QuantityIntent::all())));
                reach(book, 100, said);
            });
            each("a new id", [&](Book& book, std::ostream& said) {
                answer(said, book.place(book.quote({id, id}, Side::Buy, 1, {})));
                reach(book, 100, said);
            });
        }
    }

public:
    Game(unsigned seed, Count& count) : random_(seed), kind_(seed % 3), count_(count) {}

    // The table is due to grow with one id more than three quarters of its places. First ids come at
    // random. Then it has just so many, and calls and fills go on with these: the next look lets it grow.
    void play(int steps) {
        for (const std::size_t ids : {13, 25, 49}) {
            most_ = ids;
            for (int i = 0; i < steps; ++i) step();
            fill_table();
            for (int i = 0; i < steps; ++i) step();
        }
    }
};
} // namespace

int main() {
    try {
        nobody_looks_for_a_held_id();
        Count count;
        for (unsigned seed = 1; seed <= 100; ++seed) {
            try {
                Game(seed, count).play(60);
            } catch (const std::exception& e) {
                throw std::runtime_error("game " + std::to_string(seed) + ": " + e.what());
            }
        }
        std::cout << "exits have closed several lots at one price " << count.several
                  << " times; a table that grows only with a new name has made other trades " << count.late
                  << " times; the sum over all answers and trades is " << count.sum << '\n';
        if (!count.several) throw std::runtime_error("NOT COMPARED: exits must close several lots at one price");
        if (count.late < 20) throw std::runtime_error("NOT COMPARED: names in wrong places must show in the trades");
        if (count.sum != known_sum) throw std::runtime_error("these games must give the trades that they gave before");
    } catch (const std::exception& e) {
        std::cerr << "test_order_machine_held_ids: " << e.what() << '\n';
        return 1;
    }
}
