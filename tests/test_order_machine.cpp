// Recorded on TradingView in December 2026: the trades. The other result
// columns are the machine's own words. The scaled examples are marked
// separately in the input.
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using Words = std::vector<std::string>;

struct Example {
    std::string cap, when, lots, resting, calls, trades;
};

const Example examples[] = {
#include "order_programs.inc"
};

struct Program {
    std::string cap, when, lots, resting, calls, book, orders, trades;
    std::string exits, cover, before = "-";
};

const Program with_exits[] = {
#include "order_machine_programs.inc"
};

[[noreturn]] void invalid(const std::string& field, const std::string& value) {
    throw std::invalid_argument("expected " + field + ", got '" + value + "'");
}

Words split(const std::string& text, char delimiter) {
    Words result;
    std::size_t begin = 0;
    for (;;) {
        const auto end = text.find(delimiter, begin);
        result.push_back(text.substr(begin, end - begin));
        if (end == std::string::npos) return result;
        begin = end + 1;
    }
}

Words words(const std::string& text) {
    return text == "-" ? Words{} : split(text, ' ');
}

std::string join(const Words& parts, const std::string& separator = " ") {
    if (parts.empty()) return "-";
    std::string result = parts.front();
    for (std::size_t i = 1; i < parts.size(); ++i) result += separator + parts[i];
    return result;
}

template<class T>
T number(const std::string& text) {
    T value{};
    const auto end = text.data() + text.size();
    const auto read = std::from_chars(text.data(), end, value);
    if (read.ec != std::errc{} || read.ptr != end || !(value >= 0) || !std::isfinite(value))
        invalid("nonnegative number", text);
    return value;
}

Side side_of(const std::string& word) {
    if (word == "buy") return Side::Buy;
    if (word == "sell") return Side::Sell;
    invalid("buy or sell", word);
}

// A passed buy limit is above the point, a passed buy stop below it.
// Only a price with @ is shared across calculations.
constexpr double point_price = 1000;

Price price_of(std::string word, Side side, int calculation) {
    if (word == "mkt") return {};
    if (word.size() <= 3) invalid("price", word);
    const bool fixed = word.back() == '@';
    if (fixed) word.pop_back();
    const auto kind = word.substr(0, 3);
    const auto distance = word.substr(3);
    const bool stop = kind == "stp";
    if (!stop && kind != "lim") invalid("limit or stop", word);
    const double past = distance == "far" ? -point_price * (fixed ? 0.04 : 0.05)
                      : fixed && distance.empty() ? 0
                      : fixed && distance == "1" ? point_price * 0.008
                      : fixed && distance == "2" ? point_price * 0.01
                      : number<double>(distance);
    const double base = point_price + (fixed ? 0 : calculation * 0.125);
    const double price = base + ((side == Side::Buy) == stop ? -past : past);
    return {stop ? Price::Stop : Price::Limit, price};
}

struct Results {
    std::string book, orders, trades, exits, cover;
};

// In one slot the youngest id comes first, but lots of one id keep their order.
std::size_t lot_rank(const std::string& id, const Words& seen) {
    std::uint32_t hash = 0;
    for (unsigned char c : id) hash = 31U * hash + c;
    const auto slot = (hash ^ (hash >> 16)) & (seen.size() <= 12 ? 15U : 31U);
    const auto younger = std::find(seen.rbegin(), seen.rend(), id) - seen.rbegin();
    return slot * seen.size() + younger;
}

class Player {
    struct Call {
        std::string name, quote;
    };
    struct Holding {
        std::string name;
        Steps left;
    };

    int scale_;
    Machine machine_;
    std::vector<Call> calls_;
    std::vector<Holding> fifo_;
    Words trades_;

    std::string amount(Steps steps) const {
        char buffer[64];
        const auto end = std::to_chars(buffer, buffer + sizeof buffer,
                                       static_cast<double>(steps) / scale_,
                                       std::chars_format::fixed);
        return {buffer, end.ptr};
    }

    QuantityIntent wish(const std::string& text) const {
        if (text == "all") return QuantityIntent::all();
        if (text == "half") return QuantityIntent::fraction(1, 2);
        if (text == "quarter") return QuantityIntent::fraction(1, 4);
        const double units = number<double>(text);
        // A positive reduction below one whole step omits the quantity.
        return units > 0 && pineforge::order_action::asked_step_count(units, 1.0 / scale_) == 0
            ? QuantityIntent::all() : QuantityIntent::units(units);
    }

    void send(const std::string& word, const std::string& name, int cap, int calculation) {
        const auto w = split(word, ':');
        if (std::find(w.begin(), w.end(), "") != w.end()) invalid("call", word);
        if (word == "cancel_all") return machine_.cancel_all();
        if (w[0] == "cancel" && w.size() == 2) return machine_.cancel(w[1]);

        const auto ref = calls_.size();
        calls_.push_back({name, "mkt"});
        if (w[0] == "exit" && w.size() == 6) {
            const auto side = side_of(w[4]);
            std::vector<Leg> legs;
            for (const auto& leg : split(w[5], '+')) {
                const auto price = price_of(leg, side, calculation);
                if (price.kind == Price::Market) invalid("exit price", leg);
                if (std::any_of(legs.begin(), legs.end(), [&](const Leg& other) {
                    return other.kind == price.kind;
                })) invalid("one price per leg", leg);
                legs.push_back({price.kind, price.level});
            }
            return machine_.exit({w[1], w[1], 4, ref}, {w[2] == "*" ? "" : w[2]},
                                 wish(w[3]), std::move(legs));
        }
        if (word == "close_all" || (w[0] == "close" && w.size() == 4)) {
            const bool all = word == "close_all";
            const std::string key = all ? "close_all" : "close_" + w[3];
            return machine_.close({key, key, 3, ref}, {all ? "" : w[1]},
                                  all ? QuantityIntent::all() : wish(w[2]));
        }
        const bool entry = w[0] == "entry";
        if (!(entry && w.size() == 5) &&
            !(w[0] == "order" && (w.size() == 4 || w.size() == 5))) invalid("call", word);
        const auto side = side_of(w[2]);
        const auto units = number<double>(w[3]);
        if (w.size() == 5) calls_.back().quote = w[4];
        const auto price = price_of(calls_.back().quote, side, calculation);
        if (entry) machine_.entry({w[1], w[1], 1, ref}, side, units, cap, price);
        else machine_.order({w[1], w[1], 2, ref}, side, units, price);
    }

    // The displayed trade list spends the oldest holding first, even
    // when a fill took units from a different lot of the same side.
    void point() {
        for (const auto& fill : machine_.jump(point_price)) {
            if (fill.price != point_price) invalid("point price", std::to_string(fill.price));
            const auto& name = calls_.at(fill.call.ref).name;
            Steps left = fill.steps;
            for (auto& lot : fifo_) {
                if (!left) break;
                if (!lot.left || (lot.left > 0) == (fill.side == Side::Buy)) continue;
                const Steps used = std::min(left, std::abs(lot.left));
                lot.left += lot.left > 0 ? -used : used;
                left -= used;
                trades_.push_back(lot.name + ">" + name + ":" + amount(used));
            }
            Steps accounted = fill.opened;
            for (const auto& cut : fill.taken) accounted += cut.steps;
            if (accounted != fill.steps || left != fill.opened)
                invalid("cuts and opening to balance", name);
            if (left) fifo_.push_back({name, fill.side == Side::Buy ? left : -left});
        }
    }

    std::string book() const {
        Words result;
        for (const auto& lot : machine_.book())
            result.push_back(lot.id + (lot.steps > 0 ? "+" : "") + amount(lot.steps));
        return result.empty() ? "0" : join(result, "/");
    }

    std::string orders() const {
        Words result;
        for (const auto& order : machine_.orders()) {
            const auto& call = calls_.at(order.call.ref);
            result.push_back(call.name + (order.side == Side::Buy ? ":buy:" : ":sell:")
                             + amount(order.steps) + ":" + call.quote);
        }
        return join(result);
    }

    std::string exits() const {
        Words result;
        for (const auto& lot : machine_.lots()) {
            for (const auto& exit : lot.exits) {
                result.push_back(calls_.at(exit.call.ref).name + "@" + calls_.at(lot.ref).name
                                 + ":" + amount(exit.work.at(0).steps)
                                 + (exit.asleep ? "~" : ""));
            }
        }
        return join(result);
    }

    std::string cover() const {
        Words result;
        for (const auto& call : machine_.cover())
            result.push_back(calls_.at(call.call.ref).name
                             + (call.waiting ? ":waiting" : ":covering"));
        return join(result);
    }

    std::string calculate(const std::string& text, const std::string& prefix,
                          int cap, int calculation) {
        machine_.start();
        Words books;
        for (const auto& word : words(text)) {
            send(word, prefix + std::to_string(books.size() + 1), cap, calculation);
            books.push_back(book());
        }
        return join(books);
    }

public:
    Player(int scale, const std::string& before)
        : scale_(scale), machine_({1.0 / scale, 0.001}, lot_rank) {
        // These lots lived and closed before the displayed trade list began.
        if (before == "-") return;
        for (const auto& id : split(before, ',')) {
            for (auto side : {Side::Buy, Side::Sell}) {
                machine_.start();
                machine_.order({id, id, 2, 0}, side, 1);
                machine_.jump(point_price);
            }
        }
    }

    Results play(const Program& p) {
        const int cap = number<int>(p.cap);
        const bool five = p.when == "open, five bars";
        const bool level = p.when == "level" || p.when.compare(0, 6, "level ") == 0;
        if (!five && !level && p.when != "open" && p.when != "close" &&
            p.when != "a later bar" && p.when != "a later bar, every bar")
            invalid("fill time", p.when);
        for (const auto& lot : words(p.lots)) {
            const auto sign = lot.find_first_of("+-");
            if (sign == 0 || sign == std::string::npos) invalid("open lot", lot);
            const auto ref = calls_.size();
            const auto id = lot.substr(0, sign);
            const auto units = number<double>(lot.substr(sign + 1));
            if (!units) invalid("positive lot", lot);
            calls_.push_back({"S" + std::to_string(ref + 1), "mkt"});
            machine_.start();
            machine_.order({id, id, 2, ref}, lot[sign] == '+' ? Side::Buy : Side::Sell, units);
            point();
            if (fifo_.size() != ref + 1 || !trades_.empty()) invalid("opening holding", lot);
        }
        if (!five) calculate(p.resting, "R", cap, -1);
        auto rounds = split(p.calls, '|');
        if (rounds.size() != (five ? 5U : 1U)) invalid("one call list per calculation", p.calls);
        Words books;
        Results result;
        for (std::size_t i = 0; i < rounds.size(); ++i) {
            auto& text = rounds[i];
            if (!text.empty() && text.front() == ' ') text.erase(0, 1);
            if (!text.empty() && text.back() == ' ') text.pop_back();
            const auto prefix = five ? std::string(1, "abcde"[i]) : "";
            books.push_back(calculate(text, prefix, cap, static_cast<int>(i)));
            if (i + 1 == rounds.size()) {
                result.orders = orders();
                result.exits = exits();
                result.cover = cover();
            }
            point();
        }
        result.book = join(books, " | ");
        for (const auto& lot : fifo_)
            if (lot.left) trades_.push_back(lot.name + ">Z:" + amount(std::abs(lot.left)));
        std::sort(trades_.begin(), trades_.end());
        result.trades = join(trades_);
        return result;
    }
};

// Calls and points. Run each row with both sides of the holding.
Side opposite(Side side) {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

void expect(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}

struct Trade {
    std::string key;
    Side side;
    Steps steps;
    double price;
    bool refused = false;
};

void expect_fills(const std::vector<Fill>& fills, std::initializer_list<Trade> expected) {
    if (fills.size() != expected.size())
        invalid(std::to_string(expected.size()) + " fills", std::to_string(fills.size()));
    auto at = fills.begin();
    for (const auto& trade : expected) {
        if (at->call.key != trade.key) invalid(trade.key, at->call.key);
        expect(at->side == trade.side, "wrong side for " + trade.key);
        expect(at->refused == trade.refused, "wrong refusal for " + trade.key);
        if (at->refused)
            expect(at->taken.empty() && !at->opened && !at->lot, "refusal moved units");
        if (at->steps != trade.steps)
            invalid(std::to_string(trade.steps) + " steps", std::to_string(at->steps));
        if (at->price != trade.price)
            invalid("price " + std::to_string(trade.price), std::to_string(at->price));
        ++at;
    }
}

Machine empty_machine() {
    return Machine({1, 1}, lot_rank);
}

Machine holding(Side side, Steps steps) {
    auto machine = empty_machine();
    machine.start();
    machine.order({"H", "H", 2, 0}, side, steps);
    expect_fills(machine.point(100), {{"H", side, steps, 100}});
    machine.start();
    return machine;
}

std::vector<Leg> passed_limit(Side held) {
    return {{Price::Limit, held == Side::Buy ? 99.0 : 101.0}};
}

Ticket add_lot(Machine& m, Side side, const std::string& id, Steps units) {
    m.start();
    m.order({id, id, 2, 0}, side, units);
    const auto fills = m.jump(100);
    expect_fills(fills, {{id, side, units, 100}});
    m.start();
    return fills.front().lot;
}

// Derived, not measured: the correction spends against the second scope
// in the book, but the first scope still has first claim at the fill.
void first_scope(Side side) {
    auto m = empty_machine();
    const auto a = add_lot(m, side, "A", 3);
    add_lot(m, side, "B", 2);
    m.close({"C", "C", 3, 1}, {"A"}, QuantityIntent::units(1));
    m.close({"C", "C", 3, 2}, {"B"}, QuantityIntent::units(2));
    const auto& book = m.book();
    expect(book.at(0).steps == (side == Side::Buy ? 2 : -2)
           && book.at(1).steps == (side == Side::Buy ? 2 : -1),
           "correction did not play the difference against the new scope");
    const auto fills = m.jump(100);
    expect_fills(fills, {{"C", opposite(side), 2, 100}});
    expect(fills[0].call.ref == 2 && fills[0].taken.size() == 1
           && fills[0].taken[0].lot == a && fills[0].taken[0].steps == 2,
           "correction lost the first scope or the last call");
}

// Derived, not measured: closing one whole lot ends the named call.
// Its remaining order can still be withdrawn without resetting the book.
void cancel_leftover(Side side) {
    auto m = holding(side, 2);
    add_lot(m, side, "H", 5);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(),
           {{Price::Limit, side == Side::Buy ? 110.0 : 90.0}});
    m.order({"O", "O", 2, 2}, opposite(side), 2, {Price::Stop, 100});
    expect_fills(m.jump(100), {{"O", opposite(side), 2, 100}});
    expect(m.cover().empty() && m.lots().at(0).exits.size() == 1, "missing leftover");
    m.start();
    m.order({"P", "P", 2, 3}, side, 1);
    m.cancel("X");
    expect(m.lots()[0].exits.empty() && m.book().size() == 2 && m.book()[1].id == "P",
           "withdrawing a leftover reset the book or left its order");
}

// Derived, not measured: even a miss wakes the exit with three units.
void cancel_and_wake(Side side) {
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {}, QuantityIntent::all(), passed_limit(side));
    m.order({"O", "O", 2, 2}, opposite(side), 2);
    expect(m.lots()[0].exits.at(0).asleep, "order did not put the exit to sleep");
    m.cancel("missing");
    expect(!m.lots()[0].exits[0].asleep && m.lots()[0].exits[0].work.at(0).steps == 3
           && std::abs(m.book().at(0).steps) == 3, "miss did not use the book it found");
    m.cancel("O");
    expect(m.orders().empty() && std::abs(m.book().at(0).steps) == 5,
           "withdrawing an order did not restore the holding");
    expect_fills(m.jump(100), {{"X", opposite(side), 3, 100}});
}

void expect_cut(const Fill& fill, Ticket lot, Steps steps) {
    expect(fill.taken.size() == 1 && fill.taken[0].lot == lot
           && fill.taken[0].steps == steps, "wrong lot or quantity for " + fill.call.key);
}

// Recorded: 2 each time, or half of 4, 6 and 5.
// A withdrawal ends cover; a plain order never creates it.
void later_lots(Side side) {
    const auto other = opposite(side);
    enum Action { Fixed, Half, Withdraw, Plain };
    for (auto action : {Fixed, Half, Withdraw, Plain}) {
        Machine m({0.5, 1}, lot_rank); // two steps per unit
        m.start();
        m.order({"L", "L", 2, 0}, side, 4);
        const auto first = m.jump(100).at(0).lot;
        m.start();
        if (action == Plain) m.order({"C", "C", 2, 1}, other, 2);
        else m.exit({"C", "C", 4, 1}, {"L"}, action == Half
                    ? QuantityIntent::fraction(1, 2) : QuantityIntent::units(2),
                    {{Price::Market}});
        const auto initial = m.jump(100);
        expect_fills(initial, {{"C", other, 4, 100}});
        expect_cut(initial[0], first, 4);
        if (action == Withdraw) {
            m.start();
            m.cancel_all();
        }
        for (Steps units : {6, 5}) {
            m.start();
            m.order({"L", "L", 2, 2}, side, units);
            const auto fills = m.jump(100);
            if (action == Plain || action == Withdraw) {
                expect_fills(fills, {{"L", side, units * 2, 100}});
            } else {
                const Steps cut = action == Half ? units : 4;
                expect_fills(fills, {{"L", side, units * 2, 100}, {"C", other, cut, 100}});
                expect_cut(fills[1], fills[0].lot, cut);
            }
        }
    }
}

// Recorded: a whole lot ends named cover. A buy that gets there
// before the sell still gets its own part of the exit.
void end_of_cover(Side side) {
    const auto other = opposite(side);
    for (bool together : {false, true}) {
        auto m = empty_machine();
        const auto l = add_lot(m, side, "L", 4);
        add_lot(m, side, "M", 3);
        m.exit({"C", "C", 4, 1}, {"L"}, QuantityIntent::all(), {{Price::Market}});
        if (together) m.entry({"L", "L", 1, 2}, side, 6, 5);
        const auto fills = m.jump(100);
        if (!together) {
            expect_fills(fills, {{"C", other, 4, 100}});
            add_lot(m, side, "L", 6);
        } else if (side == Side::Buy) {
            expect_fills(fills, {{"L", side, 6, 100}, {"C", other, 4, 100},
                                 {"C", other, 6, 100}});
            expect_cut(fills[2], fills[0].lot, 6);
        } else {
            expect_fills(fills, {{"C", other, 4, 100}, {"L", side, 6, 100}});
        }
        expect_cut(fills[together && side == Side::Buy ? 1 : 0], l, 4);
        add_lot(m, side, "L", 5);
    }
}

// Recorded: each part spends its own lot, including when an
// unrelated lot sits between two lots of the same name.
void held_lots(Side side) {
    const auto other = opposite(side);
    const struct { QuantityIntent wish; bool middle; Steps first, second; } rows[] = {
        {QuantityIntent::units(2), false, 2, 2},
        {QuantityIntent::fraction(1, 2), false, 2, 3},
        {QuantityIntent::units(5), false, 4, 5},
        {QuantityIntent::units(2), true, 2, 2},
    };
    for (const auto& row : rows) {
        auto m = empty_machine();
        const auto a = add_lot(m, side, "A", 4);
        if (row.middle) add_lot(m, side, "B", 3);
        const auto b = add_lot(m, side, "A", 6);
        m.exit({"C", "C", 4, 1}, {"A"}, row.wish, {{Price::Market}});
        expect(std::abs(m.book().back().steps) == 6 - row.second,
               "market leg did not play into its own lot");
        const auto fills = m.jump(100);
        expect_fills(fills, {{"C", other, row.first, 100}, {"C", other, row.second, 100}});
        expect_cut(fills[0], a, row.first);
        expect_cut(fills[1], b, row.second);
    }
}

// Recorded: a later play can spend the first lot, both lots, or
// neither. A collected part can outlive its own lot.
void market_neighbours(Side side) {
    const auto other = opposite(side);
    for (bool order_first : {false, true}) {
        auto m = empty_machine();
        const auto a = add_lot(m, side, "A", 4);
        const auto middle = add_lot(m, side, "B", 3);
        const auto b = add_lot(m, side, "A", 6);
        const auto order = [&] { m.order({"O", "O", 2, 1}, other, 5); };
        if (order_first) order();
        m.exit({"C", "C", 4, 2}, {"A"}, QuantityIntent::units(2), {{Price::Market}});
        if (!order_first) order();
        const auto fills = m.jump(100);
        if (order_first) {
            expect_fills(fills, {{"O", other, 5, 100}, {"C", other, 2, 100},
                                 {"C", other, 2, 100}});
            expect(fills[1].owner == a, "collected part lost its owner");
            expect_cut(fills[1], middle, 2);
            expect_cut(fills[2], b, 2);
        } else {
            expect_fills(fills, {{"C", other, 2, 100}, {"O", other, 5, 100}});
            expect_cut(fills[0], b, 2);
        }
        const auto& cuts = fills[order_first ? 0 : 1].taken;
        expect(cuts.size() == 2 && cuts[0].lot == a && cuts[0].steps == 4
               && cuts[1].lot == middle && cuts[1].steps == 1, "wrong oldest lots");
    }
    auto m = empty_machine();
    const auto a = add_lot(m, side, "A", 4);
    const auto b = add_lot(m, side, "A", 6);
    auto half = m;
    half.exit({"C", "C", 4, 1}, {"A"}, QuantityIntent::fraction(1, 2), {{Price::Market}});
    half.order({"O", "O", 2, 2}, other, 5);
    expect_fills(half.jump(100), {{"O", other, 5, 100}});
    expect(half.lots().size() == 1 && half.lots()[0].number == b
           && std::abs(half.lots()[0].steps) == 5, "sleeping parts filled");

    m.exit({"C", "C", 4, 1}, {"A"}, QuantityIntent::units(2), {{Price::Market}});
    m.exit({"D", "D", 4, 2}, {"A"}, QuantityIntent::units(3), {{Price::Market}});
    const auto fills = m.jump(100);
    expect_fills(fills, {{"C", other, 2, 100}, {"D", other, 2, 100}, {"C", other, 2, 100}});
    expect_cut(fills[0], a, 2);
    expect_cut(fills[1], a, 2);
    expect_cut(fills[2], b, 2);
}

// Derived, not measured: on a held lot the market comes first. At
// birth a named price precedes a general market, then a general price.
void market_priority(Side side) {
    const auto other = opposite(side);
    auto m = holding(side, 5);
    const double level = side == Side::Buy ? 110 : 90;
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::units(4), {{Price::Limit, level}});
    m.exit({"Y", "Y", 4, 2}, {}, QuantityIntent::all(), {{Price::Limit, level}});
    m.exit({"C", "C", 4, 3}, {}, QuantityIntent::units(2), {{Price::Market}});
    m.order({"H", "H", 2, 4}, side, 5, {Price::Limit, 100});
    expect_fills(m.jump(100), {{"C", other, 2, 100}, {"H", side, 5, 100},
                               {"C", other, 1, 100}});
    expect_fills(m.jump(level), {{"X", other, 3, level}, {"X", other, 4, level}});
}

// Recorded on TradingView: only the market order and the stop slip.
void fill_prices(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    const double slipped = 100 + direction * 2;
    Machine m({1, 1, 2}, lot_rank);
    m.start();
    m.order({"L", "L", 2, 0}, side, 1, {Price::Limit, 100});
    m.order({"S", "S", 2, 1}, side, 1, {Price::Stop, 100});
    m.order({"M", "M", 2, 2}, side, 1);
    expect_fills(m.jump(100), {{"M", side, 1, slipped}, {"S", side, 1, slipped},
                               {"L", side, 1, 100}});

    // Derived, not measured: a distance starts at the slipped opening.
    expect(m.lots().at(0).opened_at == slipped, "wrong opening price");
    m.start();
    m.exit({"X", "X", 4, 3}, {"M"}, QuantityIntent::all(), {{Price::Limit, 4, true}});
    expect_fills(m.point(100 + direction * 4), {});
    const double target = slipped + direction * 4;
    expect_fills(m.point(target), {{"X", opposite(side), 1, target}});
}

// Recorded on TradingView: the highest price includes slippage on either side.
void highest_price(Side side) {
    const double slipped = side == Side::Buy ? 102 : 98;
    Machine m({1, 1, 2}, lot_rank);
    m.start();
    Call call{"A", "A", 2, 0, From::NextPoint, {}, 0, slipped};
    m.order(call, side, 1);
    call.highest = slipped - 1;
    m.order(call, side, 1);
    m.order({"B", "B", 2, 1, From::NextPoint, {}, 0, slipped}, side, 1);
    expect_fills(m.jump(100), {{"A", side, 0, slipped, true}, {"B", side, 1, slipped}});
    expect(m.orders().empty(), "refused order still waiting");
    m.start();
    m.order(call, side, 1, {Price::Stop, 100});
    expect_fills(m.point(100), {{"A", side, 0, slipped, true}});
}

// Recorded on TradingView: a refusal takes nothing and leaves its play in the book.
void refused_fill(Side side) {
    const auto other = opposite(side);
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), passed_limit(side));
    m.entry({"T", "T", 1, 2, From::NextPoint, {}, 0, 99}, other, 2, 2);
    auto later = m;
    expect_fills(m.jump(100), {{"T", other, 0, 100, true}});
    expect(m.lots().at(0).exits.at(0).asleep && m.book().at(0).id == "T",
           "refusal woke an exit or reset the book");
    m.start();
    m.cancel("absent");
    expect_fills(m.jump(100), {{"X", other, 5, 100}});

    later.order({"M", "M", 2, 3}, other, 2);
    expect_fills(later.jump(100), {{"T", other, 0, 100, true}, {"M", other, 2, 100}});
    expect(later.book().at(0).id == "T" && later.lots().at(0).exits.at(0).work.at(0).steps == 0,
           "later fill gave the exit units from the refused order");
    later.start();
    later.cancel("absent");
    expect_fills(later.jump(100), {{"X", other, 3, 100}});
}

// Derived, not measured: only a move has to go through a limit.
void through_limit(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    Machine m({1, 1, 0, 2}, lot_rank);
    m.start();
    m.order({"L", "L", 2, 0}, side, 1, {Price::Limit, 100});
    auto at = m;
    auto past = m;
    expect_fills(m.point(100 - direction), {});
    expect_fills(m.point(100 - direction * 2), {{"L", side, 1, 100}});
    expect_fills(at.jump(100), {{"L", side, 1, 100}});
    expect_fills(past.jump(100 - direction), {{"L", side, 1, 100 - direction}});

    Machine capped({1, 1, 0, 2}, lot_rank);
    capped.jump(100);
    capped.start();
    capped.order({"L", "L", 2, 1, From::ThisPoint, {}, 0, 99}, side, 1, {Price::Limit, 100});
    auto now = capped;
    expect_fills(now.this_point(), {{"L", side, 0, 100, true}});
    expect_fills(capped.point(100 - direction * 2), {{"L", side, 1, 100}});
}

// Recorded on TradingView: the stop arms a limit even at the last point.
void stop_limit(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    const double stop = 100 + direction * 5;
    const double limit = 100 + direction * 3;
    Machine m({1, 1, 2}, lot_rank);
    m.jump(100);
    m.start();
    m.order({"A", "A", 2, 0}, side, 1, {Price::StopLimit, stop, limit});
    expect_fills(m.point(100), {});
    expect_fills(m.point(stop), {});
    expect(m.orders().at(0).armed, "stop did not arm the limit");
    const double past = 100 + direction * 2;
    expect_fills(m.jump(past), {{"A", side, 1, past}});

    m.start();
    m.order({"B", "B", 2, 1}, side, 1, {Price::StopLimit, stop, 100 + direction * 7});
    m.order({"L", "L", 2, 2}, side, 1, {Price::Limit, 100 + direction * 6});
    expect_fills(m.point(stop), {{"L", side, 1, stop}, {"B", side, 1, stop}});
}

// Recorded on TradingView: a repeat keeps the armed order by both ticks and size.
void repeat_stop_limit(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    const double stop = 100 + direction * 5;
    const double limit = 100 + direction * 3;
    auto m = empty_machine();
    m.start();
    m.entry({"A", "A", 1, 0}, side, 1, 2, {Price::StopLimit, stop, limit});
    expect_fills(m.point(stop), {});
    const auto place = m.orders().at(0).place;
    m.start();
    const auto repeat = [&](double s, double l, Steps size, bool keep) {
        auto copy = m;
        copy.entry({"A", "A", 1, 1}, side, size, 2, {Price::StopLimit, s, l});
        const auto& order = copy.orders().at(0);
        expect(order.armed == keep && (order.place == place) == keep,
               "wrong place or arming after a repeat");
        if (!keep) {
            expect_fills(copy.jump(100), {});
            expect_fills(copy.point(stop + direction), {});
        }
        expect_fills(copy.jump(100), {{"A", side, size, 100}});
    };
    repeat(stop, limit, 1, true);
    repeat(stop - direction * 0.3, limit + direction * 0.3, 1, true);
    repeat(stop, limit - direction * 0.3, 1, false);
    repeat(stop + direction * 0.3, limit, 1, false);
    repeat(stop, limit, 2, false);
}

// Recorded on TradingView: an armed trail follows each better point.
void trail_prices(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), {{Price::Trail, price(10), false, 4}});
    expect_fills(m.point(price(9)), {});
    expect(!m.lots().at(0).exits.at(0).trail.armed, "trail armed too early");
    expect_fills(m.point(price(12)), {});
    auto better = m;
    expect_fills(m.point(price(9)), {});
    expect_fills(m.point(price(8)), {{"X", opposite(side), 5, price(8)}});
    expect_fills(better.point(price(15)), {});
    const auto next = better.next(price(15), price(9));
    expect(next == price(11), "missed improved stop on the way back");
    expect_fills(better.point(*next), {{"X", opposite(side), 5, price(11)}});
}

// Recorded on TradingView: a partial close and a new offset keep the best price.
void trail_memory(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 5);
    const Call exit{"X", "X", 4, 1};
    const auto trail = [&](Machine& machine, double activation, double offset) {
        machine.exit(exit, {"H"}, QuantityIntent::all(),
                     {{Price::Trail, price(activation), false, offset}});
    };
    trail(m, 10, 4);
    expect_fills(m.point(price(12)), {});
    expect_fills(m.point(price(11)), {});
    m.start();
    auto cut = m;
    cut.close({"C", "C", 3, 2}, {"H"}, QuantityIntent::units(2));
    expect_fills(cut.jump(price(11)), {{"C", opposite(side), 2, price(11)}});
    expect_fills(cut.point(price(8)), {{"X", opposite(side), 3, price(8)}});

    auto tighter = m;
    const auto place = m.lots().at(0).exits.at(0).work.at(0).place;
    trail(tighter, 10, 2);
    expect(tighter.lots().at(0).exits.at(0).work.at(0).place == place, "offset moved the trail");
    expect_fills(tighter.point(price(11)), {});
    expect_fills(tighter.point(price(10)), {{"X", opposite(side), 5, price(10)}});

    for (const double activation : {11.0, 9.7, 10.0}) {
        auto fresh = m;
        if (activation == 10) fresh.cancel("X");
        trail(fresh, activation, 4);
        const auto& state = fresh.lots().at(0).exits.at(0).trail;
        expect(state.armed && state.activation == price(activation) && state.best == price(11),
               "new trail did not start at the last point");
        expect_fills(fresh.point(price(8)), {});
        expect_fills(fresh.point(price(7)), {{"X", opposite(side), 5, price(7)}});
    }
}

// Derived, not measured: a trail counts from the opening on the winning side.
// Its stop rounds outwards, beats a reached limit and slips like other stops.
void trail_stop(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    Machine m({1, 1, 2}, lot_rank);
    m.start();
    m.order({"H", "H", 2, 0}, side, 2);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), {{Price::Trail, 8, true, 3.5}});
    expect_fills(m.jump(100), {{"H", side, 2, 100 + direction * 2}});
    expect_fills(m.point(100 + direction * 10), {});
    expect(m.lots().at(0).exits.at(0).trail.armed, "distance failed to arm");
    expect_fills(m.point(100 + direction * 7), {});
    m.start();
    m.exit({"X", "X", 4, 2}, {"H"}, QuantityIntent::units(1),
           {{Price::Limit, 100}, {Price::Trail, 8, true, 3.5}});
    expect_fills(m.point(100 + direction * 6), {{"X", opposite(side), 1, 100 + direction * 4}});
}

// Derived, not measured: seek only levels crossed in the direction of travel.
void next_level(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    Machine m({1, 1, 0, 2}, lot_rank);
    m.start();
    m.order({"H", "H", 2, 0}, side, 5);
    m.jump(100);
    m.start();
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), {{Price::Trail, 10, true, 4}});
    expect(!m.next(100, price(12)), "unarmed trail offered a fill");
    expect_fills(m.point(price(12)), {});
    m.order({"A", "A", 2, 2}, side, 1, {Price::Stop, price(16)});
    m.order({"B", "B", 2, 3}, opposite(side), 1, {Price::Stop, price(5)});
    m.order({"L", "L", 2, 4}, opposite(side), 1, {Price::Limit, price(13)});
    expect(m.next(price(12), price(18)) == price(15), "limit missed its through distance");
    expect(m.next(price(15), price(16)) == price(16), "missed stop at the end");
    expect(m.next(price(12), 100) == price(8), "missed nearer trail");
    expect(m.next(price(8), 100) == price(5), "returned the starting point");
    expect(!m.next(price(12), price(14)) && !m.next(price(12), price(9))
           && !m.next(price(12), price(12)), "found a level outside the move");
    expect_fills(m.point(price(15)), {{"L", opposite(side), 1, price(13)}});
}

// Derived, not measured: resume inside a calculation, with a close still to fill.
void resume_machine(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const auto other = opposite(side);
    const Steps direction = side == Side::Buy ? 1 : -1;
    auto m = holding(side, 5);
    m.order({"J", "J", 2, 1}, side, 3);
    m.jump(100);
    m.start();
    m.exit({"X", "X", 4, 2}, {"H"}, QuantityIntent::all(), {{Price::Trail, 10, true, 4}});
    m.order({"A", "A", 2, 3}, side, 2, {Price::StopLimit, price(12), price(9)});
    m.exit({"Z", "Z", 4, 4}, {"A"}, QuantityIntent::all(), {{Price::Stop, price(7)}});
    expect(m.next(100, price(14)) == price(12) && !m.orders().at(0).armed,
           "looking for a stop changed the order");
    expect_fills(m.point(price(12)), {});
    expect_fills(m.point(price(11)), {});
    m.start();
    m.exit({"Y", "Y", 4, 5}, {"J"}, QuantityIntent::all(), {{Price::Stop, price(10)}});
    m.close({"C", "C", 3, 6, From::ThisPoint}, {"J"}, QuantityIntent::units(1));

    auto restored = empty_machine();
    restored.restore(m.state());
    const auto resume = [&](Machine& machine) {
        expect(machine.held() == direction * 8 && machine.projected() == direction * 7,
               "lost the pending close");
        expect(machine.cover().at(1).waiting && machine.orders().at(0).armed
               && machine.lots().at(0).exits.at(0).trail.armed
               && machine.lots().at(1).exits.at(0).asleep, "lost working state");
        expect(machine.next(price(11), 100) == price(9), "sleeping exit offered a price");
        expect_fills(machine.this_point(), {{"C", other, 1, price(11)}});
        expect_fills(machine.point(price(10)), {{"Y", other, 2, price(10)}});
        expect_fills(machine.point(price(9)), {{"A", side, 2, price(9)}});
        expect_fills(machine.point(price(8)), {{"X", other, 5, price(8)}});
        expect_fills(machine.point(price(7)), {{"Z", other, 2, price(7)}});
        machine.start();
        machine.order({"N", "N", 2, 7}, side, 1);
        const auto fills = machine.jump(100);
        expect_fills(fills, {{"N", side, 1, 100}});
        return fills.at(0).lot;
    };
    const Ticket ticket = resume(m);
    expect(resume(restored) == ticket && restored.state().seen == m.state().seen
           && restored.held() == direction && restored.projected() == direction,
           "resumed with different tickets, history or balances");
}

// Recorded on TradingView: refusal ends the order but leaves its play.
// Derived, not measured: the exit stays at work.
void refused_call(Side side) {
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), passed_limit(side));
    m.order({"A", "A", 2, 2}, side, 2);
    m.refuse("A");
    expect(m.orders().empty(), "refused order still working");
    expect(m.book().size() == 2 && m.book()[0].id == "H" && m.book()[1].id == "A"
           && m.book()[0].steps == (side == Side::Buy ? 5 : -5)
           && m.book()[1].steps == (side == Side::Buy ? 2 : -2), "refusal changed the book");
    expect_fills(m.point(100), {{"X", opposite(side), 5, 100}});
}

// Recorded on TradingView: add the holding before deciding there are no units.
void zero_own_units(Side side) {
    auto m = holding(side, 5);
    m.entry({"A", "A", 1, 1}, opposite(side), 0, 2);
    expect_fills(m.point(100), {{"A", opposite(side), 5, 100}});
    expect(m.lots().empty(), "zero own units opened a lot");
    m.start();
    m.entry({"A", "A", 1, 2}, side, 3, 2, {Price::Stop, 100});
    m.entry({"A", "A", 1, 3}, side, 0, 2);
    expect(m.orders().empty(), "older order survived zero units from flat");
    expect_fills(m.point(100), {});
}

// Recorded on TradingView: a close has its own key, distinct from its scope.
void withdraw_close(Side side) {
    auto m = holding(side, 5);
    m.close({"C", "C", 3, 1}, {}, QuantityIntent::all());
    m.cancel("C");
    expect(m.orders().empty() && m.book().size() == 1, "whole close not withdrawn");
    m.close({"D", "D", 3, 2}, {"H"}, QuantityIntent::all());
    m.cancel("H");
    expect_fills(m.point(100), {{"D", opposite(side), 5, 100}});
}

// Recorded on TradingView: exits see what the close left before the book resets.
void exit_after_withdrawal(Side side) {
    for (Steps closed : {5, 2}) {
        auto m = holding(side, 5);
        m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), passed_limit(side));
        m.close({"C", "C", 3, 2}, {"H"}, QuantityIntent::units(closed));
        m.cancel("C");
        if (closed == 5) expect_fills(m.point(100), {});
        else expect_fills(m.point(100), {{"X", opposite(side), 3, 100}});
    }
}

// Derived, not measured: one waiting call, two lots and two opening prices.
void distance_from_opening(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    const double first = 100 + direction * 10;
    const double second = first + direction;
    auto m = empty_machine();
    m.point(100);
    m.start();
    m.entry({"H", "H", 1, 0}, side, 2, 2, {Price::Stop, first});
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(),
           {{Price::Limit, 4, true}, {Price::Stop, 3, true}});
    expect(m.cover().at(0).waiting, "exit did not wait for its lot");
    expect_fills(m.point(first), {{"H", side, 2, first}});
    m.start();
    m.entry({"H", "H", 1, 2}, side, 3, 2);
    expect_fills(m.point(second), {{"H", side, 3, second}});
    expect(m.lots().at(0).opened_at == first && m.lots().at(1).opened_at == second,
           "lots did not keep their opening prices");
    for (const auto& lot : m.lots()) {
        const auto& legs = lot.exits.at(0).legs;
        expect(legs.at(0).level == lot.opened_at + direction * 4
               && legs.at(1).level == lot.opened_at - direction * 3,
               "exit distances do not start at the lot's fill");
    }
    auto losing = m;
    const double limit = first + direction * 4;
    const double stop = second - direction * 3;
    expect_fills(m.point(limit), {{"X", opposite(side), 2, limit}});
    expect_fills(losing.point(stop), {{"X", opposite(side), 3, stop}});
}

// Recorded on TradingView: the close trades at the end of the calculation.
void close_at_call(Side side) {
    const auto other = opposite(side);
    for (bool close_first : {true, false}) {
        auto m = holding(side, 5);
        const auto close = [&] {
            m.close({"C", "C", 3, 1, From::ThisPoint}, {"H"}, QuantityIntent::all());
        };
        if (close_first) close();
        m.order({"O", "O", 2, 2}, other, 2);
        if (!close_first) close();
        expect_fills(m.this_point(), {{"C", other, close_first ? 5 : 3, 100}});
        expect_fills(m.point(101), {{"O", other, 2, 101}});
    }
    auto m = holding(side, 5);
    m.close({"C", "C", 3, 1, From::ThisPoint}, {"H"}, QuantityIntent::all());
    m.cancel("C");
    expect_fills(m.this_point(), {});
    expect_fills(m.point(101), {});
}

// Derived, not measured: tied closes trade in queue order.
void two_closes(Side side) {
    auto m = holding(side, 5);
    m.close({"D", "D", 3, 1, From::ThisPoint}, {"H"}, QuantityIntent::units(2));
    m.close({"C", "C", 3, 2, From::ThisPoint}, {"H"}, QuantityIntent::all());
    expect_fills(m.this_point(), {{"D", opposite(side), 2, 100}, {"C", opposite(side), 3, 100}});
}

// Derived, not measured: the rank gets even the ids whose lots are gone.
void rank_history(Side side) {
    Words history;
    Machine m({1, 1}, [&](const std::string& id, const Words& seen) -> std::size_t {
        history = seen;
        return std::find(seen.rbegin(), seen.rend(), id) - seen.rbegin();
    });
    m.start();
    m.order({"A", "A", 2, 0}, side, 1);
    m.point(100);
    m.start();
    m.close({"C", "C", 3, 1}, {}, QuantityIntent::all());
    m.point(100);
    for (const auto& id : Words{"H", "B", "H"}) {
        m.start();
        m.order({"O", id, 2, 2}, side, 1);
        m.point(100);
    }
    const auto first = m.lots().at(0).number;
    const auto middle = m.lots().at(1).number;
    const auto last = m.lots().at(2).number;
    m.start();
    m.exit({"X", "X", 4, 3}, {}, QuantityIntent::all(), passed_limit(side));
    expect(history == Words{"A", "H", "B"}, "wrong first-lot history: " + join(history));
    const auto fills = m.point(100);
    expect(fills.size() == 3 && fills[0].owner == middle && fills[1].owner == first
           && fills[2].owner == last, "rank or lot order lost");
}

// Recorded on TradingView: call order sets the size, even at the same price.
void same_price_twice(Side side) {
    const auto other = opposite(side);
    for (bool close_first : {true, false}) {
        auto m = holding(side, 5);
        const Call now{"C", "C", 3, 1, From::ThisPoint};
        if (close_first) m.close(now, {}, QuantityIntent::all());
        m.entry({"T", "T", 1, 2}, other, 4, 2);
        if (!close_first) m.close(now, {}, QuantityIntent::all());
        if (close_first) expect_fills(m.this_point(), {{"C", other, 5, 100}});
        else expect_fills(m.this_point(), {});
        expect_fills(m.point(100), {{"T", other, close_first ? 4 : 9, 100}});

        auto add = holding(side, 5);
        if (close_first) add.close(now, {"H"}, QuantityIntent::units(2));
        add.entry({"A", "A", 1, 2}, side, 3, 2);
        if (!close_first) add.close(now, {"H"}, QuantityIntent::units(2));
        expect_fills(add.this_point(), {{"C", other, 2, 100}});
        expect_fills(add.point(100), {{"A", side, 3, 100}});
    }
}

// Derived, not measured: both collections use the call's trading moment.
void priced_at_call(Side side) {
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), passed_limit(side));
    m.order({"S", "S", 2, 2}, side, 1, {Price::Stop, 100});
    m.entry({"L", "L", 1, 3, From::ThisPoint}, side, 2, 3, {Price::Limit, 100});
    expect_fills(m.this_point(), {{"L", side, 2, 100}});
    expect_fills(m.point(100), {{"S", side, 1, 100}, {"X", opposite(side), 5, 100}});
}

// Recorded on TradingView: the harder tick is the order's level.
void price_ticks(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    auto m = empty_machine();
    m.start();
    m.order({"S", "S", 2, 0}, side, 1, {Price::Stop, 100.4});
    m.order({"L", "L", 2, 1}, side, 1, {Price::Limit, 100.4});
    expect(m.orders().at(0).price.level == (side == Side::Buy ? 101 : 100)
           && m.orders().at(1).price.level == (side == Side::Buy ? 100 : 101),
           "stop or limit rounded towards the easier tick");
    for (auto kind : {Price::Stop, Price::Limit})
        expect(on_tick({kind, 100}, side, 1).level == 100, "whole tick moved");
    m.cancel_all();
    m.order({"S", "S", 2, 2}, side, 1, {Price::Stop, 100 + direction * 0.5});
    expect_fills(m.point(100), {});
    expect_fills(m.point(100 + direction), {{"S", side, 1, 100 + direction}});

    // Derived, not measured: identity cases and a level just off a tick.
    expect(on_tick({Price::Market, 100.4}, side, 1).level == 100.4
           && on_tick({Price::Stop, 100.4}, side, 0).level == 100.4
           && on_tick({Price::Stop, 100 + direction * 1e-10}, side, 1).level == 100,
           "market, missing tick or near tick moved");
}

// Recorded on TradingView: calling again compares the tick, not the raw price.
void entry_place(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    auto m = empty_machine();
    m.start();
    m.entry({"A", "A", 1, 0}, side, 1, 2, {Price::Limit, 100});
    m.entry({"B", "B", 1, 1}, side, 1, 2, {Price::Limit, 100});
    const auto place = m.orders().at(0).place;
    auto changed = m;
    m.entry({"A", "A", 1, 2}, side, 1, 2, {Price::Limit, 100 + direction * 0.3});
    expect(m.orders().at(0).place == place, "same tick lost its place");
    expect_fills(m.point(100), {{"A", side, 1, 100}, {"B", side, 1, 100}});
    changed.entry({"A", "A", 1, 2}, side, 1, 2, {Price::Limit, 100 + direction * 1.3});
    const auto& orders = changed.orders();
    expect(orders.at(1).call.key == "A" && orders[1].place > orders[0].place
           && orders[1].price.level == 100 + direction, "new tick kept the old place");
    expect_fills(changed.point(100), {{"B", side, 1, 100}, {"A", side, 1, 100}});
}

// Derived, not measured: each exit leg keeps its own place by its final tick.
void exit_ticks(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {}, QuantityIntent::all(),
           {{Price::Limit, 1.4, true}, {Price::Stop, 1.4, true}});
    const auto& exit = m.lots().at(0).exits.at(0);
    const double limit = 100 + direction * 2;
    const double stop = 100 - direction * 2;
    expect(exit.legs.at(0).level == limit && exit.legs.at(1).level == stop,
           "exit did not round outwards");
    const auto work = exit.work;
    m.exit({"X", "X", 4, 2}, {}, QuantityIntent::all(),
           {{Price::Stop, 2.4, true}, {Price::Limit, 1.7, true}});
    expect(exit.work.at(0).place > work.at(1).place
           && exit.work.at(1).place == work.at(0).place,
           "one changed leg moved the other");
    expect_fills(m.point(stop), {});
    expect_fills(m.point(limit), {{"X", opposite(side), 5, limit}});
}

void shares(Side side) {
    struct Share { Steps held; int percent; Steps taken; };
    // Recorded on TradingView: all exits, and closes at 10% of 3 and
    // 12%, 25% and 99% of 10. Derived, not measured: the other closes.
    const Share rows[] = {
        {3, 10, 1}, {3, 34, 1}, {3, 60, 1}, {3, 67, 2},
        {10, 4, 1}, {10, 12, 1}, {10, 25, 2}, {10, 30, 3}, {10, 99, 9}
    };
    for (const auto& row : rows) {
        const auto wish = QuantityIntent::fraction(row.percent, 100);
        auto exit = holding(side, row.held);
        exit.exit({"X", "X", 4, 1}, {"H"}, wish, passed_limit(side));
        expect_fills(exit.point(100), {{"X", opposite(side), row.taken, 100}});
        auto close = holding(side, row.held);
        close.close({"C", "C", 3, 1}, {"H"}, wish);
        expect_fills(close.point(100), {{"C", opposite(side), row.taken, 100}});
    }
    // Derived, not measured: the minimum cannot take a reserved step.
    auto m = holding(side, 3);
    m.exit({"X", "X", 4, 1}, {}, QuantityIntent::all(), passed_limit(side));
    m.exit({"Y", "Y", 4, 2}, {}, QuantityIntent::fraction(10, 100), passed_limit(side));
    expect(m.lots().at(0).exits.at(1).work.at(0).steps == 0, "share took a reserved step");
    expect_fills(m.point(100), {{"X", opposite(side), 3, 100}});
}

// Recorded: tied stops keep their order across calls, even with
// new text. The fill carries the most recent text.
void text_at_one_level(Side side) {
    const auto other = opposite(side);
    enum Kind { ExitStop, EntryStop, OrderStop };
    const struct { Kind first, second; std::vector<int> calls; } rows[] = {
        {ExitStop, OrderStop, {-1, 0, 1, 2}},
        {OrderStop, ExitStop, {-1, 1}},
        {EntryStop, OrderStop, {-1, 0, 1}},
        {OrderStop, EntryStop, {-1}},
        {OrderStop, OrderStop, {0, 1, 2}},
    };
    for (const auto& row : rows) {
        for (int text : row.calls) {
            auto m = row.first == ExitStop || row.second == ExitStop
                ? holding(side, 10) : empty_machine();
            const auto send = [&](Kind kind, std::string key, Steps size, std::size_t stamp) {
                Call call{key, key, 2, stamp};
                const Price stop{Price::Stop, 100};
                if (kind == ExitStop) {
                    call.function = 4;
                    m.exit(call, {}, QuantityIntent::units(size),
                           {{Price::Stop, 100, false, 0, stamp}});
                } else if (kind == EntryStop) {
                    call.function = 1;
                    call.text = stamp;
                    m.entry(call, other, size, 3, stop);
                } else {
                    call.text = stamp;
                    m.order(call, other, size, stop);
                }
            };
            send(row.first, "A", 4, 0);
            send(row.second, "B", 3, 0);
            m.start();
            if (text >= 0) send(row.first, "A", 4, text);
            const auto fills = m.jump(100);
            expect_fills(fills, {{"A", other, 4, 100}, {"B", other, 3, 100}});
            expect(fills[0].call.text == static_cast<std::size_t>(std::max(0, text)),
                   "fill lost the new text");
        }
    }
}

// Recorded: changing the group alone loses the place even when
// the same seven units are still working.
void group_at_one_level(Side side) {
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 90 : 110;
    for (bool change : {false, true}) {
        auto m = holding(side, 10);
        m.exit({"X", "X", 4, 1}, {}, QuantityIntent::units(3), passed_limit(side));
        Call y{"Y", "Y", 4, 2};
        m.exit(y, {}, QuantityIntent::all(), {{Price::Stop, stop}});
        m.order({"S", "S", 2, 3}, other, 2, {Price::Stop, stop});
        expect_fills(m.jump(100), {{"X", other, 3, 100}});
        m.start();
        if (change) y.group = {Group::Reduce, "O"};
        m.exit(y, {}, QuantityIntent::all(), {{Price::Stop, stop}});
        if (change) expect_fills(m.jump(stop), {{"S", other, 2, stop}, {"Y", other, 7, stop}});
        else expect_fills(m.jump(stop), {{"Y", other, 7, stop}, {"S", other, 2, stop}});
    }
}

bool calls_and_points() {
    const struct { const char* name; void (*run)(Side); } rows[] = {
        {"first scope", first_scope},
        {"cancel leftover", cancel_leftover},
        {"cancel and wake", cancel_and_wake},
        {"later lots", later_lots},
        {"end of cover", end_of_cover},
        {"held lots", held_lots},
        {"market neighbours", market_neighbours},
        {"market priority", market_priority},
        {"fill prices", fill_prices},
        {"highest price", highest_price},
        {"refused fill", refused_fill},
        {"through a limit", through_limit},
        {"stop-limit", stop_limit},
        {"repeat a stop-limit", repeat_stop_limit},
        {"trail prices", trail_prices},
        {"trail memory", trail_memory},
        {"trail stop", trail_stop},
        {"next level", next_level},
        {"resume machine", resume_machine},
        {"refused call", refused_call},
        {"zero own units", zero_own_units},
        {"withdraw a close", withdraw_close},
        {"exit after withdrawal", exit_after_withdrawal},
        {"distance from opening", distance_from_opening},
        {"close at call", close_at_call},
        {"two closes", two_closes},
        {"rank history", rank_history},
        {"same price twice", same_price_twice},
        {"priced at call", priced_at_call},
        {"shares", shares},
        {"price ticks", price_ticks},
        {"entry place", entry_place},
        {"exit ticks", exit_ticks},
        {"text at one level", text_at_one_level},
        {"group at one level", group_at_one_level},
    };
    bool good = true;
    for (const auto& row : rows) {
        for (auto side : {Side::Buy, Side::Sell}) {
            try {
                row.run(side);
            } catch (const std::exception& error) {
                std::cout << "FAIL " << row.name << (side == Side::Buy ? " long: " : " short: ")
                          << error.what() << '\n';
                good = false;
            }
        }
    }
    return good;
}

struct Counts {
    std::size_t programs = 0, equal = 0, different = 0, open = 0;
    Words details;

    void unreadable(const std::string& label, const std::string& reason) {
        ++programs;
        ++different;
        std::cout << "NOT COMPARED " << label << ": " << reason << '\n';
    }

    void compare(const Program& p, int scale, const std::string& label, bool unresolved) {
        Results result;
        try {
            result = Player(scale, p.before).play(p);
        } catch (const std::exception& error) {
            return unreadable(label, error.what());
        }
        ++programs;
        std::string diff;
        const auto check = [&](const char* column, const std::string& table,
                               const std::string& actual) {
            if (!table.empty() && table != actual)
                diff += std::string("\n  ") + column + " | table " + table + " | machine " + actual;
        };
        check("book after each call", p.book, result.book);
        check("orders at the end", p.orders, result.orders);
        check("trades", p.trades, result.trades);
        check("exits at the end", p.exits, result.exits);
        check("cover at the end", p.cover, result.cover);
        if (unresolved) ++open;
        else if (diff.empty()) ++equal;
        else ++different;
        if (!diff.empty() && details.size() < 20)
            details.push_back((unresolved ? "OPEN " : "FAIL ") + label + diff);
    }

    bool print(const std::string& name) const {
        std::cout << name << ": programs " << programs << ", equal " << equal
                  << ", different " << different << ", open " << open << '\n';
        for (const auto& diff : details) std::cout << diff << '\n';
        return programs && !different;
    }
};

bool read_line(std::istream& input, std::string& line) {
    if (!std::getline(input, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
}

bool table(const std::string& path) {
    std::ifstream input(path);
    std::string line;
    const std::string header =
        "set\ttest\tn\tcap\tfills at\topen lots\tresting since an earlier bar\tcalls\t"
        "book after each call\torders at the end\ttrades";
    const auto extended = header + "\texits at the end\tcover at the end\tids before\tbars";
    if (!read_line(input, line) || (line != header && line != extended)) {
        std::cout << "NOT COMPARED " << path << ": expected header '" << header << "' or '"
                  << extended << "', got '" << line << "'\n";
        return false;
    }
    const bool exits = line == extended;
    const std::size_t columns = exits ? 15 : 11;
    Counts counts;
    while (read_line(input, line)) {
        const auto row = split(line, '\t');
        const auto location = path + ":" + std::to_string(counts.programs + 2);
        if (row.size() != columns || std::find(row.begin(), row.end(), "") != row.end()
            || (row[1] != "fit" && row[1] != "blind" && row[1] != "open")) {
            counts.unreadable(location, "expected " + std::to_string(columns)
                              + " nonempty fields and a test class, got '" + line + "'");
            continue;
        }
        counts.compare({row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10],
                        exits ? row[11] : "", exits ? row[12] : "", exits ? row[13] : "-"},
                       100, row[0] + " n=" + row[2], row[1] == "open");
    }
    if (input.bad() || !input.eof() || !counts.programs) {
        std::cout << "NOT COMPARED " << path << ": expected complete nonempty table, got "
                  << counts.programs << " rows, read error=" << (input.bad() || !input.eof()) << '\n';
        return false;
    }
    return counts.print(path);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        Counts counts;
        for (const auto& p : examples)
            counts.compare({p.cap, p.when, p.lots, p.resting, p.calls, {}, {}, p.trades, {}, {}},
                           10000, "program " + std::to_string(counts.programs + 1), false);
        Counts exits;
        for (const auto& p : with_exits)
            exits.compare(p, 100, "program " + std::to_string(exits.programs + 1), false);
        const bool good = counts.print("orders");
        const bool good_exits = exits.print("exits");
        return calls_and_points() && good && good_exits ? 0 : 1;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i)
        if (!table(argv[i])) good = false;
    return good ? 0 : 1;
}
