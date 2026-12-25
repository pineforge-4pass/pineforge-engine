// SPDX-License-Identifier: Apache-2.0
// A price that goes on and on moves every trail on every bar, and nobody trades. Such a bar only
// takes the stops along where they stand: no exit is made anew but one whose trail passes a fixed
// stop, no round is opened, and the bounds of the quiet question go along. Starts, moves, turns
// and trades are those of a run that walks over the whole book at every price and makes every
// exit anew. A bar that moves no trail asks as many of a thousand as of ten. The order machine
// and its walk alone, with prices and units of our own.
#include <pineforge/order_action.hpp>
#include <pineforge/order_run.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using pineforge::order_action::TradeWork;

constexpr std::size_t lot_count = 50; // of two units
constexpr int starting = 5, going = 40; // bars on which the trails start, and on which all move
constexpr double farthest = starting + going;

double distance(std::size_t exit) { return 5.0 + static_cast<double>(exit % 7); }

struct Walk : Host {
    struct Trade {
        std::string key;
        double price;
        Steps units;
        bool operator==(const Trade& other) const {
            return key == other.key && price == other.price && units == other.units;
        }
    };
    const double up;
    Machine book{{1, 1}};
    Run run{book, When{}, *this};
    std::size_t exits = 0;
    std::vector<Trade> trades;
    std::vector<std::pair<double, Ticket>> rows; // level and place of every price, after every bar
    std::uint64_t made = 0, rounds = 0, bands = 0; // of the bars on which all trails move

    // So far on the winning side of the opening price.
    double at(double way) const { return 200 + up * way; }

    Walk(bool quick, Side side, bool grouped, std::size_t lots = lot_count) : up(side == Side::Buy ? 1 : -1) {
        run.ask_first(quick);
        book.start_calculation(at(0));
        for (std::size_t i = 0; i < lots; ++i) {
            const auto id = "lot" + std::to_string(i);
            book.place(book.quote({id, id}, side, 2, {}));
        }
        run.jump(at(0));
        trades.clear();
        book.start();
        for (std::size_t i = 0; i < book.lots().size(); ++i) {
            // One lot in five has two exits, and one in five a fixed stop beside the trail.
            const bool two = i % 5 == 3;
            protect(i, two ? 1 : 2, i % 5 == 4, grouped && i == lot_count / 2);
            if (two) protect(i, 1, false, false);
        }
    }

    void protect(std::size_t lot, double units, bool fixed, bool grouped) {
        const auto key = "exit" + std::to_string(exits);
        Leg trail;
        trail.kind = Price::Trail;
        trail.level = at(1.0 + static_cast<double>(exits % 3));
        trail.offset = distance(exits);
        std::vector<Leg> legs{{Price::Limit, at(150)}, trail};
        if (fixed) legs.push_back({Price::Stop, at(-1)});
        Cover call{{key, key}, {book.lots()[lot].id}, QuantityIntent::units(units), legs};
        if (grouped) call.terms.group = {Group::Reduce, std::string("alone")};
        call.terms.call = ++exits;
        book.protect(std::move(call));
    }

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override {
        trades.push_back({fill.terms.key.text(), fill.price, fill.steps});
    }

    void bar(double open, double close) {
        run.jump(at(open));
        run.move_after_reply(at(open));
        run.move(at(close));
        run.close(at(close));
        for (const auto& lot : book.lots())
            for (const auto& exit : lot.exits)
                for (const auto& price : exit.work)
                    if (price.level) rows.push_back({*price.level, price.place});
    }

    void play() {
        for (int i = 0; i < starting; ++i) bar(i, i + 1);
        TradeWork work;
        auto* const before = std::exchange(TradeWork::active, &work);
        const auto drawn = book.bands_drawn();
        for (int i = starting; i < starting + going; ++i) bar(i, i + 1);
        TradeWork::active = before;
        made = work.exits_made;
        rounds = work.rounds;
        bands = book.bands_drawn() - drawn;
        bar(farthest, farthest - 30);
    }

    // How many trails are asked on bars between the nearest stop and the best price.
    std::uint64_t wait() {
        for (int i = 0; i < starting; ++i) bar(i, i + 1);
        TradeWork work;
        auto* const before = std::exchange(TradeWork::active, &work);
        for (int i = 0; i < going; ++i) bar(starting - 2, starting - 1);
        TradeWork::active = before;
        return work.trail_looks;
    }
};

// Only a library with assertions counts its work. A price put on its tick shows whether this one does.
bool library_counts() {
    TradeWork work;
    auto* const before = std::exchange(TradeWork::active, &work);
    const Machine book{{1, 1}};
    book.mark(3);
    TradeWork::active = before;
    return work.marks != 0;
}

// An exit in a group is made anew at every move, in the middle of the others.
bool compare(const char* name, Side side, bool grouped, bool counts) {
    Walk quick(true, side, grouped), full(false, side, grouped);
    for (auto* walk : {&quick, &full}) {
        if (walk->book.lots().size() != lot_count || walk->book.exit_count() != walk->exits) {
            std::printf("%s: NOT COMPARED: the lots or their exits are missing\n", name);
            return false;
        }
        walk->play();
    }

    const bool same = quick.trades == full.trades && quick.rows == full.rows;
    std::printf("%s: %s%zu trades and %zu prices with their places, as the full walk has them\n",
                name, same ? "" : "FAIL ", quick.trades.size(), quick.rows.size());

    // Every stop has followed the price as far as it went. The nearest one trades first, and of
    // two at one price the one whose trail was sent first.
    bool right = quick.trades.size() == quick.exits && quick.book.lots().empty();
    Steps units = 0;
    std::pair<double, std::size_t> last{0, 0};
    for (const auto& trade : quick.trades) {
        const std::size_t exit = std::stoul(trade.key.substr(4));
        const std::pair<double, std::size_t> turn{(quick.at(farthest) - trade.price) * quick.up, exit};
        right &= turn.first == distance(exit) && last < turn;
        last = turn;
        units += trade.units;
    }
    right &= units == 2 * static_cast<Steps>(lot_count);
    std::printf("%s: %severy stop trades its distance behind the best price\n", name, right ? "" : "FAIL ");

    bool few = true;
    // An exit with a fixed stop is made anew as the stop of its trail comes to that one, and as it
    // passes it.
    if (counts && !grouped) {
        constexpr std::uint64_t most = 2 * lot_count / 5;
        few = quick.made <= most && quick.rounds <= most && quick.bands <= most
            && full.made >= going * lot_count;
        std::printf("%s: %s%llu exits made anew, %llu rounds, %llu bounds drawn on %d bars (at most %llu "
                    "of each), %llu made anew by the full walk\n",
                    name, few ? "" : "FAIL ", static_cast<unsigned long long>(quick.made),
                    static_cast<unsigned long long>(quick.rounds), static_cast<unsigned long long>(quick.bands),
                    going, static_cast<unsigned long long>(most), static_cast<unsigned long long>(full.made));
    }
    return same && right && few;
}

// The full walk asks every trail on every bar, so one that is asked is counted.
bool ask_alike(const char* name, Side side) {
    struct Asked { std::uint64_t quick, full; std::size_t trails; bool wait; };
    const auto ask = [&](std::size_t lots) {
        Walk quick(true, side, false, lots), full(false, side, false, lots);
        const auto by_quick = quick.wait(), by_full = full.wait();
        const bool wait = quick.trades.empty() && full.trades.empty() && quick.book.exit_count() == quick.exits;
        return Asked{by_quick, by_full, quick.exits, wait && quick.exits >= lots};
    };
    const auto few = ask(10), many = ask(1000);
    const bool alike = few.wait && many.wait && few.quick == many.quick
        && few.full >= going * few.trails && many.full >= going * many.trails;
    std::printf("%s: %s%d bars that move no trail ask %llu times where %zu wait and %llu times where %zu do "
                "(the same expected), the full walk %llu and %llu times\n",
                name, alike ? "" : "FAIL ", going, static_cast<unsigned long long>(few.quick), few.trails,
                static_cast<unsigned long long>(many.quick), many.trails,
                static_cast<unsigned long long>(few.full), static_cast<unsigned long long>(many.full));
    return alike;
}
} // namespace

int main() {
    const bool counts = library_counts();
    bool ok = compare("rising", Side::Buy, false, counts);
    ok &= compare("falling", Side::Sell, false, counts);
    ok &= compare("rising, one in a group", Side::Buy, true, counts);
    if (counts) {
        ok &= ask_alike("rising", Side::Buy);
        ok &= ask_alike("falling", Side::Sell);
    } else {
        std::puts("this library counts no work: only prices, places and trades are compared");
    }
    return ok ? 0 : 1;
}
