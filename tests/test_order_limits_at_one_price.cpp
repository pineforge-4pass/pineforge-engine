// SPDX-License-Identifier: Apache-2.0
// One price can reach many limits that wait as orders. They trade one at a time: what buys goes ahead of
// what sells, then the harder price, and of equal ones the one sent first. A fill can end one of the
// others, give it another turn or bring a new one. No fill goes over all that wait to find the next.
// The order machine alone, with prices and units of our own.
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::order_action::TradeWork;

bool bounded(const char* what, std::uint64_t counted, std::uint64_t most) {
    const bool ok = counted <= most;
    std::printf("%s%s: %llu (at most %llu)\n", ok ? "" : "FAIL ", what,
                static_cast<unsigned long long>(counted), static_cast<unsigned long long>(most));
    return ok;
}

// So many limits, at nine prices on each side of the one that reaches them all. In pairs the first of
// two that trades ends the other.
bool crowd(std::size_t count, bool pairs) {
    struct Sent {
        std::uint64_t key;
        bool sells;
        double level;
    };
    Machine book({1, 1});
    book.start_calculation(100);
    std::vector<Sent> sent;
    for (std::uint64_t key = 1; key <= count; ++key) {
        const bool sells = key % 3 == 0;
        const double away = 1 + static_cast<double>(key * 5 % 9);
        sent.push_back({key, sells, sells ? 100 - away : 100 + away});
        Instruction terms{Name(key), Name(key)};
        if (pairs) terms.group = {Group::Cancel, Name((key + 1) / 2)};
        book.place(book.quote(std::move(terms), sells ? Side::Sell : Side::Buy, 1,
                              {Price::Limit, sent.back().level}));
    }

    TradeWork work;
    auto* const before = std::exchange(TradeWork::active, &work);
    const auto fills = book.jump(100);
    TradeWork::active = before;

    std::stable_sort(sent.begin(), sent.end(), [](const Sent& a, const Sent& b) {
        if (a.sells != b.sells) return b.sells;
        return a.sells ? a.level > b.level : a.level < b.level;
    });
    std::vector<Name> wanted;
    std::set<std::uint64_t> traded; // the pairs of which one has
    for (const auto& order : sent)
        if (!pairs || traded.insert((order.key + 1) / 2).second) wanted.push_back(Name(order.key));

    std::size_t same = 0;
    while (same < fills.size() && same < wanted.size()) {
        const auto fill = fills[same];
        if (!(fill.terms.key == wanted[same]) || fill.steps != 1) break;
        ++same;
    }
    bool ok = same == wanted.size() && same == fills.size() && book.orders().empty();
    std::printf("%s%zu limits%s: %zu fills, %zu wanted, the first %zu the same\n", ok ? "" : "FAIL ", count,
                pairs ? " in pairs" : "", fills.size(), wanted.size(), same);
    // Only a library that is built with assertions counts them. This program always has its own.
    if (work.queue_rows) {
        ok &= bounded("  orders gone over for those that have a turn", work.queue_rows, 8 * count);
        ok &= bounded("  orders gone over to find one of them", work.queued, 16 * count);
    }
    return ok;
}

// A program that sends orders of all kinds, many at once, and answers some fills with a call.
struct Book : Machine {
    std::mt19937 dice;
    std::uint64_t calls = 0, batch = 0;

    // With `beside` a trail runs in the same queue, whose stop no price here comes near. It has nothing to
    // do with the others, but where a trail stands each fill goes over all that wait.
    Book(std::uint32_t seed, bool beside) : Machine({1, 1}), dice(seed) {
        start_calculation(100);
        const Name key("trail");
        if (beside) place_price({key, key}, Side::Sell, {Price::Trail, 100, 1000}, 1);
        jump(100);
        start_calculation(100);
    }
    bool runs_beside() const { return !orders().empty() && orders()[0].trailing(); }

    std::uint32_t roll(std::uint32_t sides) { return static_cast<std::uint32_t>(dice()) % sides; }
    double level() { return 95 + roll(11); }
    Price price() {
        const double first = level(), second = level();
        switch (roll(12)) {
        case 0: return {Price::Stop, first};
        case 1: return {Price::StopLimit, first, second};
        default: return {Price::Limit, first};
        }
    }
    Group group() {
        static const Group groups[] = {{Group::Cancel, "a"}, {Group::Reduce, "a"}, {Group::ReduceAll, "a"},
                                       {Group::Reduce, "b"}};
        const auto one = roll(16);
        return one < 4 ? groups[one] : Group{};
    }
    void send(From from) {
        const Name key(++calls);
        Instruction terms{key, key, from, group()};
        terms.batch = batch;
        const auto side = roll(2) ? Side::Buy : Side::Sell;
        const Steps units = 1 + roll(3);
        place(quote(std::move(terms), side, units, price()));
    }
    // A new order, the end of one that waits, or a call for it: on the other side it keeps its row, and at
    // another price it goes behind the others.
    void answer() {
        const auto what = roll(5);
        if (what < 2) return send(what ? From::ThisPoint : From::NextPoint);
        const Name key(std::uint64_t{1} + roll(static_cast<std::uint32_t>(calls)));
        const auto at = level();
        std::size_t slot = 0;
        while (slot < orders().size() && orders()[slot].terms.key != key) ++slot;
        if (slot == orders().size()) return;
        if (what == 2) return withdraw(slot);
        const Order old = orders()[slot];
        auto price = old.sent;
        if (what == 4) price.level = at;
        auto next = quote(old.terms, what == 3 ? other_side(old.side) : old.side, old.steps, price, {}, old.place);
        amend(old.place, std::move(next));
    }
    std::string play() {
        std::ostringstream fills;
        const auto receive = [&](const Order& order, double raw, double at, const Preferred& first,
                                 const Take& take, std::size_t pending) {
            as_placed(order, raw, at, first, take, pending);
            if (!roll(6)) answer();
        };
        for (int step = 0; step < 8; ++step) {
            batch += !roll(4);
            for (auto more = roll(60); more--;) send(From::NextPoint);
            const double to = level();
            const bool jumps = roll(2), on_the_way = roll(2);
            const auto traded = jumps ? jump(to, receive) : point(to, on_the_way, receive);
            for (const auto fill : traded)
                fills << fill.terms.key << (fill.side == Side::Buy ? " buys " : " sells ") << fill.steps << " at "
                      << fill.price << " opens " << fill.opened << " refused " << int(fill.refused) << '\n';
            start_calculation(to);
        }
        return fills.str();
    }
};

bool two_ways(std::uint32_t seeds) {
    std::size_t lines = 0;
    TradeWork ours, theirs;
    for (std::uint32_t seed = 1; seed <= seeds; ++seed) {
        Book book(seed, false), beside(seed, true);
        if (book.runs_beside() || !beside.runs_beside()) {
            std::printf("FAIL the trail that lies far away doesn't run beside one of the books alone\n");
            return false;
        }
        auto* const before = std::exchange(TradeWork::active, &ours);
        const auto fills = book.play();
        TradeWork::active = &theirs;
        const auto others = beside.play();
        TradeWork::active = before;
        if (fills != others) {
            std::printf("FAIL seed %u\nthe fills:\n%sbeside a trail far away:\n%s", static_cast<unsigned>(seed),
                        fills.c_str(), others.c_str());
            return false;
        }
        lines += static_cast<std::size_t>(std::count(fills.begin(), fills.end(), '\n'));
    }
    std::printf("%u programs with %zu fills: the same beside a trail far away\n", static_cast<unsigned>(seeds),
                lines);
    if (ours.queue_rows)
        std::printf("  orders gone over: %llu, and %llu there\n", static_cast<unsigned long long>(ours.queue_rows),
                    static_cast<unsigned long long>(theirs.queue_rows));
    return true;
}
} // namespace

int main() {
    const bool few = crowd(20, false), many = crowd(400, false);
    const bool few_pairs = crowd(20, true), pairs = crowd(400, true);
    const bool same = two_ways(300);
    return few && many && few_pairs && pairs && same ? 0 : 1;
}
