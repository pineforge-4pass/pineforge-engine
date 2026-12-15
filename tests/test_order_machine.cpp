// Recorded on TradingView in December 2026: the trades. The other result
// columns are the machine's own words. The scaled examples are marked
// separately in the input.
#include "order_words.hpp"
#include "trade_print.hpp"
#include "native_current_fixture.hpp"

#include <pineforge/order_action.hpp>
#include <orders/call.hpp>
#include <pineforge/order_run.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;
using pine::orders::Leg;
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
    std::string exits, cover, before = "-", close_rule = "FIFO";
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

Price price_of(std::string word, Side side, int calculation, const order_words::Window* window,
               const order_words::ProgramCycle& cycle) {
    if (word == "mkt") return {};
    if (word.size() <= 3) invalid("price", word);
    const bool fixed = word.back() == '@';
    if (fixed) word.pop_back();
    const auto kind = word.substr(0, 3);
    const auto distance = word.substr(3);
    const bool stop = kind == "stp";
    if (!stop && kind != "lim") invalid("limit or stop", word);
    const int offset = fixed ? 0 : calculation;
    const auto first = static_cast<int>(cycle.calls);
    const double base = window ? window->at(static_cast<std::size_t>(first + offset)).close
                               : point_price + offset * 0.125;
    const double past = order_words::price_distance(distance, window ? base : point_price,
                                                    fixed, window && cycle.later);
    const double price = base + ((side == Side::Buy) == stop ? -past : past);
    return {stop ? Price::Stop : Price::Limit, price};
}

struct Results {
    std::string book, orders, trades, exits, cover;
};

// The table abbreviates close ids and counts lines from one. Only the
// hash uses the full spelling; the book and the history use the short id.
std::string ranked_id(const std::string& id) {
    if (id == "close_all") return "Close position order";
    const std::string prefix = "close_line";
    if (id.compare(0, prefix.size(), prefix) != 0) return id;
    auto line = id.substr(prefix.size());
    if (!line.empty() && line.find_first_not_of("0123456789") == std::string::npos)
        line = std::to_string(number<int>(line) - 1);
    return "Close entry(s) order strategy.close_" + line;
}

// In one slot the youngest id comes first, but lots of one id keep their order.
std::size_t lot_rank(const std::string& id, std::size_t count, std::size_t younger) {
    std::uint32_t hash = 0;
    for (unsigned char c : ranked_id(id)) hash = 31U * hash + c;
    const auto slot = (hash ^ (hash >> 16)) & (count <= 12 ? 15U : 31U);
    return slot * count + younger;
}

class Player {
    struct Call {
        std::string name, quote;
    };
    struct Holding {
        std::string name;
        Steps left;
        double price;
    };

    int scale_;
    bool any_;
    const order_words::Window* window_;
    order_words::ProgramCycle cycle_;
    Machine machine_;
    std::vector<Call> calls_;
    std::vector<Holding> fifo_;
    std::map<Ticket, Holding> openers_;
    Words trades_;
    std::vector<trade_print::Trade> played_;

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

    std::vector<Outcome> send(const std::string& word, const std::string& name,
                              int cap, int calculation) {
        const auto w = split(word, ':');
        if (std::find(w.begin(), w.end(), "") != w.end()) invalid("call", word);
        if (word == "cancel_all") return machine_.cancel_all();
        if (w[0] == "cancel" && w.size() == 2) return machine_.cancel(w[1]);
        if (w[0] == "cancel_close" && w.size() == 2) {
            const auto& line = w[1];
            if (line != "all" && (line.compare(0, 4, "line") != 0 || line.size() == 4
                || line.find_first_not_of("0123456789", 4) != std::string::npos))
                invalid("close line or all", word);
            return machine_.cancel("close_" + w[1]);
        }

        const auto ref = calls_.size();
        calls_.push_back({name, "mkt"});
        if (w[0] == "exit" && w.size() == 6) {
            const auto side = side_of(w[4]);
            std::vector<Leg> legs;
            for (const auto& leg : split(w[5], '+')) {
                const auto price = price_of(leg, side, calculation, window_, cycle_);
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
            const Scope scope{all ? "" : w[1]};
            const auto size = all ? QuantityIntent::all() : wish(w[2]);
            return machine_.close({key, key, 3, ref}, scope, size, any_);
        }
        const bool entry = w[0] == "entry";
        if (!(entry && w.size() == 5) &&
            !(w[0] == "order" && (w.size() == 4 || w.size() == 5))) invalid("call", word);
        const auto side = side_of(w[2]);
        const auto units = number<double>(w[3]);
        if (w.size() == 5) calls_.back().quote = w[4];
        const auto price = price_of(calls_.back().quote, side, calculation, window_, cycle_);
        if (entry) return machine_.entry({w[1], w[1], 1, ref}, side, units, cap, price);
        return machine_.order({w[1], w[1], 2, ref}, side, units, price);
    }

    void piece(const Holding& lot, const std::string& closer, Steps units, trade_print::Number exit = {}) {
        trades_.push_back(lot.name + ">" + closer + ":" + amount(units));
        if (window_)
            played_.push_back({lot.name, closer, lot.price, exit, static_cast<double>(units) / scale_});
    }

    // A lot can open and close in one round. Remember its opener and
    // price even if the lot is gone by the time the round returns.
    void filled(const Fill& fill) {
        const auto& name = calls_.at(machine_.sender(fill).ref).name;
        Steps accounted = fill.opened;
        for (const auto& cut : fill.taken) {
            accounted += cut.steps;
            if (any_) piece(openers_.at(cut.lot), name, cut.steps, fill.price);
        }
        if (accounted != fill.steps) invalid("cuts and opening to balance", name);
        if (any_) {
            if (fill.opened) openers_.emplace(fill.lot, Holding{name, fill.opened, fill.price});
            return;
        }

        // FIFO displays the oldest holding even if a different lot was cut.
        Steps left = fill.steps;
        for (auto& lot : fifo_) {
            if (!left) break;
            if (!lot.left || (lot.left > 0) == (fill.side == Side::Buy)) continue;
            const Steps used = std::min(left, std::abs(lot.left));
            lot.left += lot.left > 0 ? -used : used;
            left -= used;
            piece(lot, name, used, fill.price);
        }
        if (left != fill.opened) invalid("cuts and opening to balance", name);
        if (left) fifo_.push_back({name, fill.side == Side::Buy ? left : -left, fill.price});
    }

    void point(double price = point_price) {
        for (const auto& fill : machine_.jump(price)) {
            if (fill.price != price) invalid("point price", std::to_string(fill.price));
            filled(fill);
        }
    }

    std::string book() const {
        Words result;
        for (const auto& lot : machine_.book()) {
            const std::string id = lot.id.empty() ? "None" : lot.id;
            result.push_back(id + (lot.steps > 0 ? "+" : "") + amount(lot.steps));
        }
        return result.empty() ? "0" : join(result, "/");
    }

    std::string orders() const {
        Words result;
        for (const auto& order : machine_.orders()) {
            const auto& call = calls_.at(machine_.sender(order).ref);
            result.push_back(call.name + (order.side == Side::Buy ? ":buy:" : ":sell:")
                             + amount(order.steps) + ":" + call.quote);
        }
        return join(result);
    }

    std::string exits() const {
        Words result;
        for (const auto& lot : machine_.lots()) {
            for (const auto& exit : lot.exits) {
                result.push_back(calls_.at(machine_.sender(exit).ref).name + "@"
                                 + calls_.at(machine_.sender(lot).ref).name
                                 + ":" + amount(exit.work.at(0).steps)
                                 + (exit.asleep ? "~" : ""));
            }
        }
        return join(result);
    }

    std::string cover() const {
        Words result;
        for (const auto& call : machine_.cover())
            result.push_back(calls_.at(machine_.sender(call).ref).name
                             + (call.waiting ? ":waiting" : ":covering"));
        return join(result);
    }

    std::string calculate(const std::string& text, const std::string& prefix,
                          int cap, int calculation) {
        Words books;
        for (const auto& word : words(text)) {
            send(word, prefix + std::to_string(books.size() + 1), cap, calculation);
            books.push_back(book());
        }
        return join(books);
    }

    void seed(const std::string& lot) {
        const auto sign = lot.find_first_of("+-");
        if (sign == 0 || sign == std::string::npos) invalid("open lot", lot);
        const auto ref = calls_.size();
        const auto id = lot.substr(0, sign);
        const auto units = number<double>(lot.substr(sign + 1));
        if (!units) invalid("positive lot", lot);
        calls_.push_back({"S" + std::to_string(ref + 1), "mkt"});
        machine_.order({id, id, 2, ref}, lot[sign] == '+' ? Side::Buy : Side::Sell, units);
    }

    template<class AtClose>
    void chart(bool on_close, const std::vector<double>& prices, AtClose at_close) {
        struct Callbacks final : Host {
            Player& player;
            AtClose& issue;
            std::size_t k = 0;

            Callbacks(Player& p, AtClose& fn) : player(p), issue(fn) {}
            bool passed(double) override { return false; }
            void calculate(double, bool) override { issue(k); }
            void filled(const Fill& fill) override { player.filled(fill); }
        } host(*this, at_close);

        When when;
        when.on_close = on_close;
        Run run(machine_, when, host);
        auto bars = *window_;
        cycle_.price_seed_slots(bars, prices, on_close);
        for (const auto& bar : bars) {
            const bool low_first = bar.open - bar.low <= bar.high - bar.open;
            run.open(bar.open);
            run.move(low_first ? bar.low : bar.high);
            run.move(low_first ? bar.high : bar.low);
            run.close(bar.close);
            ++host.k;
        }
    }

public:
    Player(int scale, const std::string& before, const std::string& close_rule,
           const order_words::Window* window)
        : scale_(scale), any_(close_rule == "ANY"), window_(window),
          machine_({1.0 / scale, 0.001}, lot_rank) {
        if (!any_ && close_rule != "FIFO") invalid("close rule FIFO or ANY", close_rule);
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

    template<class Print>
    Results play(const Program& p, Print& print, const order_words::SeedPrices& seeds,
                 std::size_t line) {
        const int cap = number<int>(p.cap);
        const bool five = p.when == "open, five bars" || p.when == "close, five bars";
        const bool level = p.when == "level" || p.when.compare(0, 6, "level ") == 0;
        if (!five && !level && p.when != "open" && p.when != "close" &&
            p.when != "a later bar" && p.when != "a later bar, every bar")
            invalid("fill time", p.when);
        const auto lots = words(p.lots);
        const auto prices = seeds.for_lots(line, lots.size());
        std::map<std::string, double> openings;
        auto rounds = split(p.calls, '|');
        if (rounds.size() != (five ? 5U : 1U)) invalid("one call list per calculation", p.calls);
        for (auto& text : rounds) {
            if (!text.empty() && text.front() == ' ') text.erase(0, 1);
            if (!text.empty() && text.back() == ' ') text.pop_back();
        }
        Words books;
        Results result;
        const auto issue = [&](std::size_t i) {
            const auto prefix = five ? std::string(1, "abcde"[i]) : "";
            books.push_back(calculate(rounds[i], prefix, cap, static_cast<int>(i)));
            if (i + 1 == rounds.size()) {
                result.orders = orders();
                result.exits = exits();
                result.cover = cover();
            }
        };
        if (window_) {
            const bool repeat = p.when == "a later bar, every bar";
            cycle_ = order_words::ProgramCycle(*window_, lots.size(), p.resting, rounds.size(),
                                               repeat || p.when == "a later bar");
            chart(p.when == "close" || p.when == "close, five bars", prices, [&](std::size_t k) {
                for (std::size_t i = 0; i < lots.size(); ++i)
                    if (k == cycle_.seed_bar(i)) seed(lots[i]);
                if (k == cycle_.start) {
                    if (machine_.lots().size() != lots.size() || !trades_.empty())
                        invalid("opening holding", p.lots);
                    if (k < cycle_.calls) calculate(p.resting, "R", cap, -1);
                }
                if (k >= cycle_.calls && k < cycle_.cleanup) {
                    const auto i = k - cycle_.calls;
                    if (i < rounds.size()) issue(i);
                    else if (repeat) calculate(rounds.front(), "", cap, static_cast<int>(i));
                }
                if (k == cycle_.cleanup) machine_.cancel_all();
            });
        } else {
            for (std::size_t i = 0; i < lots.size(); ++i) {
                machine_.start();
                seed(lots[i]);
                point(prices.empty() ? point_price : prices[i]);
                if (machine_.lots().size() != i + 1 || !trades_.empty()) invalid("opening holding", lots[i]);
                if (!prices.empty())
                    openings.emplace(calls_.back().name, machine_.lots().back().opened_at);
            }
            if (!prices.empty()) point(); // Return to the program price before any resting calls.
            if (!five) {
                machine_.start();
                calculate(p.resting, "R", cap, -1);
            }
            for (std::size_t i = 0; i < rounds.size(); ++i) {
                machine_.start();
                issue(i);
                point();
            }
        }
        result.book = join(books, " | ");
        if (any_) {
            for (const auto& lot : machine_.lots())
                piece({calls_.at(machine_.sender(lot).ref).name, lot.steps, lot.opened_at},
                      "Z", std::abs(lot.steps));
        } else {
            for (const auto& lot : fifo_)
                if (lot.left) piece(lot, "Z", std::abs(lot.left));
        }
        print.capture([&](auto& out) {
            if (window_) {
                out.played.trades = std::move(played_);
            } else {
                out.played.pieces(trades_, point_price);
                order_words::entry_prices(out.played, openings);
            }
            out.played.holding(machine_, amount(machine_.held()));
        });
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
    bool margin = false;
};

void expect_fills(const std::vector<Fill>& fills, std::initializer_list<Trade> expected) {
    if (fills.size() != expected.size())
        invalid(std::to_string(expected.size()) + " fills", std::to_string(fills.size()));
    auto at = fills.begin();
    for (const auto& trade : expected) {
        if (at->terms.key != trade.key) invalid(trade.key, at->terms.key);
        expect(at->side == trade.side, "wrong side for " + trade.key);
        expect(at->margin == trade.margin, "wrong margin flag for " + trade.key);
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
    expect(m.sender(fills[0]).ref == 2 && fills[0].taken.size() == 1
           && fills[0].taken[0].lot == a && fills[0].taken[0].steps == 2,
           "correction lost the first scope or the last call");
}

// "What's left opens a lot with the id of the order that fills, also for an exit or a close."
void projected_close_remainder() {
    auto m = empty_machine();
    add_lot(m, Side::Sell, "older", 2);
    add_lot(m, Side::Sell, "target", 4);
    const Call cut{"cut", "cut", 3};
    m.close(cut, {"target"}, QuantityIntent::units(3));
    m.close(cut, {"target"}, QuantityIntent::units(1));
    // The correction sells two. A later close spends the last unit of
    // its target and both older units before the projected opening.
    m.close({"later", "later", 3}, {"target"}, QuantityIntent::units(3));
    const auto& book = m.book();
    expect(book.size() == 1 && book.front().id == "cut"
           && book.front().steps == -2 && !book.front().lot,
           "the close gave its projected opening the target's priority");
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

// Derived, not measured: withdrawing a sleeping bracket resets the
// book once. A second withdrawal must leave a later play in place.
void second_withdrawal(Side side) {
    const auto other = opposite(side);
    const double direction = side == Side::Buy ? 1 : -1;
    const double stop = 100 - direction * 2;
    auto m = holding(side, 6);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(),
           {{Price::Limit, 100 + direction * 3}, {Price::Stop, stop}});
    m.order({"A", "A", 2, 2}, other, 2);
    expect(m.lots().at(0).exits.at(0).asleep && std::abs(m.projected()) == 4,
           "first order did not put the bracket to sleep");
    m.cancel("X");
    expect(m.cover().empty() && m.lots()[0].exits.empty() && m.projected() == m.held(),
           "withdrawing cover did not restore the book");
    m.order({"B", "B", 2, 3}, other, 1);
    m.cancel("X");
    expect(std::abs(m.projected()) == 5 && m.lots()[0].exits.empty(),
           "second withdrawal changed the book or brought the bracket back");
    expect_fills(m.jump(stop), {{"A", other, 2, stop}, {"B", other, 1, stop}});
    expect(std::abs(m.held()) == 3, "the bracket spent units after withdrawal");
}

void expect_cut(const Fill& fill, Ticket lot, Steps steps) {
    expect(fill.taken.size() == 1 && fill.taken[0].lot == lot
           && fill.taken[0].steps == steps, "wrong lot or quantity for " + fill.terms.key);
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

// A lot can have both a general and a named exit.
void twin_cover(Side side) {
    const double near = side == Side::Buy ? 105 : 95;
    const double far = side == Side::Buy ? 110 : 90;
    const auto all = QuantityIntent::all();
    for (const std::string key : {"X", "Y"}) {
        auto m = holding(side, 2);
        m.order({"A", "A", 2}, side, 3);
        m.exit({"X", "X", 4}, {}, all, {{Price::Limit, far}});
        m.exit({key, key, 4}, {"A"}, all, {{Price::Limit, near}});
        expect_fills(m.jump(100), {{"A", side, 3, 100}});
        const auto& exits = m.lots().back().exits;
        // The first reservation leaves the second one no units.
        expect(exits.size() == 2 && exits.back().made == 0, "expected a reserved lot");
        expect_fills(m.jump(near), {{key, opposite(side), 3, near}});
        add_lot(m, side, "B", 1);
        expect(m.lots().front().exits.size() == 1, "lost the other lot's exit");
        // Recorded on TradingView (COVER reading).
        // A named fill ends its general twin's future cover even at zero units.
        expect(m.lots().back().exits.empty() == (key == "X"), "wrong future cover after a whole lot");
    }
}

// The named exit on a younger lot can survive the end of its call.
void surviving_named_exit(Side side) {
    const double near = side == Side::Buy ? 105 : 95;
    const double far = side == Side::Buy ? 110 : 90;
    const auto all = QuantityIntent::all();
    auto m = empty_machine();
    m.start();
    m.order({"A", "A", 2}, side, 1);
    m.exit({"X", "X", 4}, {}, all, {{Price::Limit, far}});
    m.exit({"X", "X", 4}, {"A"}, all, {{Price::Limit, near}});
    const auto first = m.jump(100).at(0).lot;
    const auto second = add_lot(m, side, "A", 1);
    const auto other = add_lot(m, side, "H", 1);

    // Taking the older A ends the named call, not its exit on the younger A.
    m.order({"cut", "cut", 2}, opposite(side), 1);
    expect_cut(m.jump(100).at(0), first, 1);
    expect(m.cover().size() == 1 && m.cover().front().scope.id.empty(),
           "a plain cut must leave general cover");
    const auto named = m.jump(near);
    expect_fills(named, {{"X", opposite(side), 1, near}});
    expect_cut(named.front(), second, 1);

    // The old general exit on H still trades. A new B must not inherit one.
    add_lot(m, side, "B", 1);
    const auto general = m.jump(far);
    expect_fills(general, {{"X", opposite(side), 1, far}});
    expect_cut(general.front(), other, 1);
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
    expect_fills(m.point(100), {{"A", side, 1, slipped}});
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

// Derived, not measured: a stop reached at the open sleeps from the
// entry call, whether the price lets the entry trade or not.
void entry_against_a_stop(Side side) {
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 98 : 102;
    for (Steps own : {1, 4}) {
        auto m = holding(side, 5);
        m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), {{Price::Stop, stop}});
        expect(m.next(100, stop) == stop, "missing stop before the entry");
        auto refused = m;
        Call call{"T", "T", 1, 2, From::NextPoint, {}, 0, stop};
        m.entry(call, other, own, 2);
        call.highest = stop - 1;
        refused.entry(call, other, own, 2);
        expect(m.lots().at(0).exits.at(0).asleep && refused.lots().at(0).exits.at(0).asleep,
               "entry left the stop working until the open");

        expect_fills(m.jump(stop), {{"T", other, 5 + own, stop}});
        expect(m.lots().size() == 1 && m.lots()[0].id == "T" && std::abs(m.held()) == own
               && m.lots()[0].exits.empty() && m.cover().empty(), "new lot inherited the stop");
        expect_fills(refused.jump(stop), {{"T", other, 0, stop, true}});
        expect(refused.lots().at(0).exits.at(0).asleep && std::abs(refused.held()) == 5
               && refused.book().at(0).id == "T" && std::abs(refused.projected()) == own,
               "refusal woke the stop or undid the entry's play");
        expect_fills(refused.point(stop), {});
    }
}

// Derived, not measured: a move and a jump need the same distance.
void through_limit(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    Machine m({1, 1, 0, 2}, lot_rank);
    m.start();
    m.order({"L", "L", 2, 0}, side, 1, {Price::Limit, 100});
    auto at = m;
    auto past = m;
    expect_fills(m.point(100 - direction), {});
    expect_fills(m.point(100 - direction * 2), {{"L", side, 1, 100}});
    // Derived from the recorded rule (open at the limit needs the required distance), not measured.
    expect_fills(at.jump(100), {});
    // Derived from the recorded rule (open at the limit needs the required distance), not measured.
    expect_fills(past.jump(100 - direction), {});

    Machine capped({1, 1, 0, 2}, lot_rank);
    capped.jump(100);
    capped.start();
    capped.order({"L", "L", 2, 1, From::ThisPoint, {}, 0, 99}, side, 1, {Price::Limit, 100});
    auto now = capped;
    // At 100 the two ticks of depth are still missing.
    expect_fills(now.this_point(), {});
    expect(now.orders().size() == 1 && now.orders().front().place == capped.orders().at(0).place,
           "limit lost its place before the required depth");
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

    // It goes to the back of the queue when its stop is reached: a limit
    // called after it at the same level trades first.
    auto queue = empty_machine();
    queue.start();
    queue.order({"A", "A", 2, 0}, side, 1, {Price::StopLimit, stop, limit});
    queue.order({"L", "L", 2, 1}, side, 1, {Price::Limit, limit});
    expect_fills(queue.point(stop), {});
    expect_fills(queue.point(limit), {{"L", side, 1, limit}, {"A", side, 1, limit}});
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

// Recorded on TradingView with other numbers: a zero distance trades at
// the start itself. A positive distance follows the next turning point.
void trail_start(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    for (double offset : {0.0, 2.0}) {
        auto m = holding(side, 3);
        m.exit({"T", "T", 4}, {"H"}, QuantityIntent::all(), {{Price::Trail, 5, true, offset}});
        expect(m.next(100, price(6)) == price(5), "walk missed the start");
        const auto start = m.point(price(5), true);
        if (!offset) {
            expect_fills(start, {{"T", opposite(side), 3, price(5)}});
            continue;
        }
        expect_fills(start, {});
        expect(m.lots().at(0).exits.at(0).trail.best == price(5), "did not arm at the start");
        expect_fills(m.point(price(6)), {});
        expect(m.next(price(6), 100) == price(4), "missed stop after the turn");
        expect_fills(m.point(price(4), true), {{"T", opposite(side), 3, price(4)}});
    }
}

// Recorded on TradingView in December 2026 with other numbers:
// a limit on the way takes its unit without moving the trail.
// A second trail's start does move it, as in shared_start_point.
void trail_between_points(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 3);
    m.exit({"T", "T", 4}, {"H"}, QuantityIntent::units(2), {{Price::Trail, 5, true, 1}});
    m.exit({"L", "L", 4}, {"H"}, QuantityIntent::units(1), {{Price::Limit, price(7)}});
    const auto before = m.state().tail;
    expect_fills(m.point(price(5), true), {});
    const auto& x = m.lots().at(0).exits.at(0);
    const auto place = x.work.at(0).place;
    expect(x.trail.best == price(5) && place > before, "missed the first trail price");
    expect_fills(m.point(price(7), true), {{"L", opposite(side), 1, price(7)}});

    // Derived, not measured: resume on the way to the turn.
    auto restored = empty_machine();
    restored.restore(m.snapshot());
    for (auto* run : {&m, &restored}) {
        const auto& exit = run->lots().at(0).exits.at(0);
        expect(run->state().here == price(7) && exit.trail.best == price(5)
               && exit.work.at(0).place == place, "another order moved the trail");
        expect_fills(run->point(price(9)), {});
        expect(exit.trail.best == price(9) && exit.work.at(0).place > place,
               "missed the turning point");
        expect_fills(run->point(price(8), true), {{"T", opposite(side), 2, price(8)}});
    }
}

// Recorded on TradingView with other numbers: the older of two equal
// stops trades first. A better price makes just the trail younger.
void trail_place(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const Trade trail{"T", opposite(side), 1, price(4)}, stop{"S", opposite(side), 1, price(4)};
    for (double at : {5.0, 6.0}) {
        auto m = holding(side, 2);
        expect_fills(m.point(price(at)), {});
        m.start();
        m.exit({"T", "T", 4}, {}, QuantityIntent::units(1),
               {{Price::Trail, 5, true, 2}, {Price::Limit, price(9)}});
        m.exit({"S", "S", 4}, {}, QuantityIntent::units(1), {{Price::Stop, price(4)}});
        const auto& x = m.lots().at(0).exits.at(0);
        const auto limit = x.work.at(0).place;
        expect(x.trail.best == price(at), "trail missed the call");
        expect_fills(m.point(price(6)), {});
        expect(x.work.at(0).place == limit, "trail moved its limit");
        const auto fills = m.point(price(4), true);
        if (at == 5) expect_fills(fills, {stop, trail});
        else expect_fills(fills, {trail, stop});
    }
}

// Derived from the rule; the old value had no TradingView reading.
// The new start is already past. In 4.1 S filled before T, one each.
void past_trail_start(Side side) {
    auto m = holding(side, 2);
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 98 : 102;
    const double past = side == Side::Buy ? 99 : 101;
    const auto one = QuantityIntent::units(1);
    m.exit({"T", "T", 4}, {}, one, {{Price::Trail, 100, false, 2}});
    m.exit({"S", "S", 4}, {}, one, {{Price::Stop, stop}});
    m.exit({"T", "T", 4}, {}, one, {{Price::Trail, past, false, 2}});
    expect_fills(m.point(stop), {{"T", other, 1, stop}, {"S", other, 1, stop}});
}

// Recorded on TradingView with other numbers: an improvement or the
// first start wakes a sleeping trail and with it the other exits of its
// lot. A stop on its own keeps sleeping.
void sleeping_trail(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const auto other = opposite(side);
    for (double start : {5.0, 8.0}) {
        auto m = holding(side, 4);
        m.exit({"S", "S", 4}, {}, QuantityIntent::units(1), {{Price::Stop, price(-1)}});
        m.exit({"T", "T", 4}, {}, QuantityIntent::all(),
               {{Price::Trail, start, true, start == 5 ? 2.0 : 0.0}, {Price::Limit, price(10)}});
        expect_fills(m.point(price(5)), {});
        m.start();
        m.order({"M", "M", 2, 0, From::NextPoint, {}, 0, 1}, other, 3);
        const auto& exits = m.lots().at(0).exits;
        const auto order = exits.at(1).work.at(1).place;
        expect(exits[0].asleep && exits[1].asleep, "market play did not put exits to sleep");
        expect_fills(m.jump(price(5)), {{"M", other, 0, price(5), true}});
        expect(exits[0].asleep && exits[1].asleep, "refusal woke an exit");
        m.start();
        const auto tail = m.state().tail;
        auto quiet = m;
        expect_fills(quiet.jump(price(5)), {});
        const auto& still = quiet.lots().at(0).exits;
        expect(still.at(0).asleep && still.at(1).asleep && still[1].work.at(1).place == order,
               "same opening woke an exit");
        expect_fills(m.jump(price(6)), {});
        expect(exits.at(0).asleep == (start == 8), "trail and stop did not wake together");
        const auto& x = exits.at(1);
        if (start == 5) {
            expect(!x.asleep && x.work.at(1).place != order && x.trail.best == price(6),
                   "better opening did not wake the trail");
            for (const auto& leg : x.work)
                expect(leg.place > tail && leg.steps == 3, "wake lost the plan or kept a place");
            expect_fills(m.point(price(4), true), {{"T", other, 3, price(4)}});
        } else {
            expect(x.asleep && !x.trail.best && m.next(price(6), price(11)) == price(8),
                   "sleeping trail missed its start");
            expect_fills(m.point(price(8), true), {{"T", other, 3, price(8)}});
        }
        expect(!exits.at(0).asleep && exits.at(0).work.at(0).steps == 1,
               "stop did not wake with the trail");
    }
}

// Recorded on TradingView with other numbers: only another start
// forgets the best price. A distance and a price are different starts.
void trail_terms(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 3);
    const Call call{"T", "T", 4};
    const double start = price(5);
    m.exit(call, {}, QuantityIntent::all(), {{Price::Trail, start, false, 4}});
    expect_fills(m.point(price(8)), {});
    expect_fills(m.point(price(6)), {});
    m.start();
    m.exit(call, {}, QuantityIntent::units(2),
           {{Price::Trail, start, false, 3}, {Price::Limit, price(10)}});
    const auto& x = m.lots().at(0).exits.at(0);
    expect(x.trail.best == price(8) && x.work.at(1).steps == 2, "same start lost its best");
    auto another = m;
    another.order({"J", "J", 2}, side, 1);
    expect_fills(another.jump(price(6)), {{"J", side, 1, price(6)}});
    expect(another.lots().at(0).exits.at(0).trail.best == price(8)
           && another.lots().at(1).exits.at(0).trail.best == price(6), "lots shared a best price");
    m.exit(call, {}, QuantityIntent::units(2), {{Price::Trail, start, true, 3}});
    expect(!x.trail.best && !x.trail.price && x.trail.distance == start,
           "price and distance shared a start");
    expect_fills(m.point(price(5)), {});
}

// Recorded on TradingView in December 2026 with other numbers:
// both a half tick and less than half go to the farther tick.
void trail_start_ticks(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    for (double distance : {4.5, 4.4}) {
        auto m = holding(side, 3);
        m.exit({"T", "T", 4}, {"H"}, QuantityIntent::all(), {{Price::Trail, distance, true, 0}});
        const auto start = price(5);
        expect(m.next(100, price(6)) == start, "wrong tick for the start");
        expect_fills(m.point(start, true), {{"T", opposite(side), 3, start}});
    }
}

// Only a strictly nearer distance replaces the given price.
// A gap past both still fills the one that would have been reached first.
void paired_levels(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    for (auto kind : {Price::Trail, Price::Limit, Price::Stop}) {
        const int d = kind == Price::Stop ? -1 : 1;
        for (double distance : {3.0, 5.0, 7.0}) {
            auto m = holding(side, 2);
            m.exit({"X", "X", 4}, {}, QuantityIntent::all(),
                   {{kind, price(d * 5), false, 0, 11}, {kind, distance, true, 0, 12}});
            expect(m.next(100, price(d * 8)) == price(d * std::min(5.0, distance)),
                   "missed the nearer level");
            const auto fills = m.jump(price(d * 8));
            expect_fills(fills, {{"X", opposite(side), 2, price(d * 8)}});
            const std::size_t leg = distance < 5 ? 1 : 0;
            expect(fills[0].leg == leg && m.sender(fills[0]).text == 11 + leg,
                   "gap filled the farther leg");
        }
    }

    // A short's limit and profit meet at 3292395 - 8387 ticks.
    // Book the two units once at the better closing print.
    if (side == Side::Sell) {
        constexpr double scale = 1000;
        constexpr double tick = 1 / scale;
        constexpr double step = 0.01;
        Machine m({step, tick}, lot_rank);
        m.start();
        m.order({"S", "S"}, side, 7);
        const auto opening = m.point(3292395 / scale);
        expect_fills(opening, {{"S", side, 700, 3292395 * tick}});
        const double limit = 3284008 / scale;
        const double profit = 8387 * tick;
        expect(opening.front().price - profit == limit, "exit inputs did not meet");
        const double close = 3283365 / scale;
        m.point(close);
        m.start();
        m.exit({"V", "V"}, {"S"}, QuantityIntent::units(2),
               {{Price::Limit, limit}, {Price::Limit, profit, true}});
        const auto fills = m.point(close);
        expect_fills(fills, {{"V", Side::Buy, 200, 3283365 * tick}});
        expect(fills.front().price_order.level == (3292395 - 8387) * tick,
               "closing fill missed the shared limit");
    }
}

void nearer_stop(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    for (double best : {4.0, 8.0}) {
        auto m = holding(side, 2);
        m.exit({"X", "X", 4}, {}, QuantityIntent::all(),
               {{Price::Stop, price(2), false, 0, 21}, {Price::Trail, 4, true, 3, 22}});
        expect_fills(m.jump(price(best)), {});
        const auto fills = m.jump(100);
        expect_fills(fills, {{"X", opposite(side), 2, 100}});
        const std::size_t leg = best == 4 ? 0 : 1;
        expect(fills[0].leg == leg && m.sender(fills[0]).text == 21 + leg,
               "fixed stop and trail competed as separate orders");
    }
}

void shared_start_point(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 2);
    m.exit({"A", "A", 4}, {}, QuantityIntent::units(1), {{Price::Trail, 2, true, 1}});
    m.exit({"B", "B", 4}, {}, QuantityIntent::units(1), {{Price::Trail, 6, true, 4}});
    expect_fills(m.point(price(2), true), {});
    expect_fills(m.point(price(6), true), {});
    expect_fills(m.point(price(5), true), {{"A", opposite(side), 1, price(5)}});
}

void trail_queue(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 2);
    const auto send = [&](const std::string& key, double start) {
        m.exit({key, key, 4}, {}, QuantityIntent::units(1), {{Price::Trail, start, true, 2}});
    };
    send("A", 2);
    send("B", 3);
    send("A", 4);
    expect_fills(m.point(price(7)), {});
    expect_fills(m.point(price(5)), {{"B", opposite(side), 1, price(5)},
                                     {"A", opposite(side), 1, price(5)}});
}

void booked_start(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    Machine m({1, 1, 2}, lot_rank);
    m.start();
    m.order({"H", "H", 2}, side, 2);
    m.exit({"X", "X", 4}, {"H"}, QuantityIntent::all(), {{Price::Trail, 0, true, 1}});
    expect_fills(m.jump(100), {{"H", side, 2, price(2)}, {"X", opposite(side), 2, price(-2)}});
}

// The same decimal print lies just beyond the saved product. At a
// second look it wakes the trail behind the other stop on that tick.
void trail_last_bit(Side side) {
    const bool buy = side == Side::Buy;
    const auto other = opposite(side);
    const double tick = buy ? 0.3 : 0.1;
    const double print = buy ? 0.9 : 0.3;
    const double stop = (buy ? 2 : 4) * tick;
    Machine m({1, tick}, lot_rank);
    m.start();
    m.order({"H", "H", 2}, side, 2);
    m.jump(stop);
    m.start();
    m.exit({"T", "T", 4}, {}, QuantityIntent::units(1), {{Price::Trail, print, false, tick}});
    expect_fills(m.point(print), {});
    const auto& x = m.lots().at(0).exits.at(0);
    expect(m.state().here == print && x.trail.best == 3 * tick, "lost the chart or the tick");
    m.start();
    m.order({"S", "S", 2}, other, 1, {Price::Stop, stop});
    m.order({"M", "M", 2, 0, From::NextPoint, {}, 0, 0}, other, 1);
    expect_fills(m.jump(3 * tick), {{"M", other, 0, 3 * tick, true}});
    expect(x.asleep, "equal tick woke the trail");
    m.start();
    expect_fills(m.point(print), {});
    expect_fills(m.point(stop), {{"S", other, 1, stop}, {"T", other, 1, stop}});
}

// The immediate limit can reduce the stop only if the closing look
// wakes the trail before the limit trades.
void closing_look(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 3);
    const Group group{Group::Reduce, "pair"};
    m.exit({"T", "T", 4, 0, From::NextPoint, group}, {}, QuantityIntent::units(2),
           {{Price::Trail, 2, true, 2}});
    expect_fills(m.point(price(2)), {});
    expect_fills(m.point(price(6), true), {});
    m.start();
    m.order({"Q", "Q", 2}, opposite(side), 1);
    m.order({"L", "L", 2, 0, From::ThisPoint, group}, opposite(side), 1, {Price::Limit, price(6)});
    expect_fills(m.this_point(), {{"L", opposite(side), 1, price(6)}});
    const auto& x = m.lots().at(0).exits.at(0);
    expect(!x.asleep && x.trail.best == price(6) && x.work.at(0).steps == 1,
           "the trail woke after the limit");
    m.cancel("Q");
    expect_fills(m.point(price(4)), {{"T", opposite(side), 1, price(4)}});
}

// Recorded on TradingView: an armed trail follows each better point.
void trail_prices(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), {{Price::Trail, price(10), false, 4}});
    expect_fills(m.point(price(9)), {});
    expect(!m.lots().at(0).exits.at(0).trail.best, "trail armed too early");
    expect_fills(m.point(price(12)), {});
    auto better = m;
    expect_fills(m.point(price(9)), {});
    expect_fills(m.point(price(8)), {{"X", opposite(side), 5, price(8)}});
    expect_fills(better.point(price(15)), {});
    const auto next = better.next(price(15), price(9));
    expect(next == price(11), "missed improved stop on the way back");
    expect_fills(better.point(*next), {{"X", opposite(side), 5, price(11)}});
}

// Recorded on TradingView in December 2026 with other numbers:
// changing the offset keeps the best price but moves the stop.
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
    expect(tighter.lots().at(0).exits.at(0).work.at(0).place > place, "offset kept the stop's place");
    expect_fills(tighter.point(price(11)), {});
    expect_fills(tighter.point(price(10)), {{"X", opposite(side), 5, price(10)}});

    for (const double activation : {11.0, 9.7, 10.0}) {
        auto fresh = m;
        if (activation == 10) fresh.cancel("X");
        trail(fresh, activation, 4);
        const auto& state = fresh.lots().at(0).exits.at(0).trail;
        expect(state.price == price(activation) && state.best == price(11),
               "new trail did not start at the last point");
        expect_fills(fresh.point(price(8)), {});
        expect_fills(fresh.point(price(7)), {{"X", opposite(side), 5, price(7)}});
    }
}

// A trail drops the fraction of its offset before placing the stop.
// The stop beats a reached limit and slips like other stops.
void trail_stop(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    Machine m({1, 1, 2}, lot_rank);
    m.start();
    m.order({"H", "H", 2, 0}, side, 2);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(), {{Price::Trail, 8, true, 3.5}});
    expect_fills(m.jump(100), {{"H", side, 2, 100 + direction * 2}});
    expect_fills(m.point(100 + direction * 10), {});
    expect(m.lots().at(0).exits.at(0).trail.best.has_value(), "distance failed to arm");
    expect(m.next(100 + direction * 10, 100) == 100 + direction * 7,
           "the trail did not drop the fractional tick");
    expect_fills(m.point(100 + direction * 8), {});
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
    expect(m.next(100, price(12)) == price(10), "missed the start before the turn");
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
    expect(m.next(100, price(14)) == price(10) && !m.orders().at(0).armed,
           "looking for a stop changed the order");
    expect_fills(m.point(price(10), true), {});
    expect(m.next(price(10), price(14)) == price(12) && !m.orders().at(0).armed,
           "missed the stop after the start");
    expect_fills(m.point(price(12)), {});
    expect_fills(m.point(price(11)), {});
    m.start();
    m.exit({"Y", "Y", 4, 5}, {"J"}, QuantityIntent::all(), {{Price::Stop, price(10)}});
    m.close({"C", "C", 3, 6, From::ThisPoint}, {"J"}, QuantityIntent::units(1));

    auto restored = empty_machine();
    restored.restore(m.snapshot());
    const auto resume = [&](Machine& machine) {
        expect(machine.held() == direction * 8 && machine.projected() == direction * 7,
               "lost the pending close");
        expect(machine.cover().at(1).waiting && machine.orders().at(0).armed
               && machine.lots().at(0).exits.at(0).trail.best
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
           && restored.state().seen_at == m.state().seen_at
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
        const auto& work = lot.exits.at(0).work;
        expect(work.at(0).level == lot.opened_at + direction * 4
               && work.at(1).level == lot.opened_at - direction * 3,
               "exit distances do not start at the lot's fill");
    }
    auto losing = m;
    const double limit = first + direction * 4;
    const double stop = second - direction * 3;
    expect_fills(m.point(limit), {{"X", opposite(side), 2, limit}});
    expect_fills(losing.point(stop), {{"X", opposite(side), 3, stop}});
}

// Recorded on TradingView with other numbers: a call waits through a turn.
// Derived, not measured: the waiting entry turns the holding back.
void waiting_across_a_turn(Side side) {
    const auto other = opposite(side);
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::all(),
           {{Price::Limit, price(3)}, {Price::Stop, price(-3)}});
    m.entry({"P", "P", 1, 2}, side, 6, 3, {Price::Stop, price(4)});
    m.exit({"Y", "Y", 4, 3}, {"P"}, QuantityIntent::all(),
           {{Price::Limit, price(7)}, {Price::Stop, price(2)}});
    const auto& exits = m.lots().at(0).exits;
    expect(exits.size() == 1 && exits[0].terms.key == "X" && exits[0].legs.size() == 2
           && !exits[0].asleep && m.cover().at(1).waiting, "waiting call worked on H");
    m.entry({"T", "T", 1, 4}, other, 2, 3);
    expect(exits.at(0).asleep, "entry left H's exit working");
    expect_fills(m.jump(100), {{"T", other, 7, 100}});
    expect(m.lots().size() == 1 && m.lots()[0].id == "T" && m.lots()[0].exits.empty()
           && m.cover().size() == 1 && m.cover()[0].waiting && m.cover()[0].scope.id == "P",
           "turn lost waiting cover or gave T an exit");
    m.start();
    const auto& waiting = m.cover().at(0);
    expect(waiting.waiting && waiting.legs.at(0).level == price(7)
           && waiting.legs.at(1).level == price(2) && m.next(100, price(7)) == price(4),
           "expected the entry before either exit");
    const auto fills = m.point(price(4));
    expect_fills(fills, {{"P", side, 6, price(4)}});
    const auto& p = m.lots().at(0);
    expect(fills[0].opened == 4 && p.id == "P" && p.exits.size() == 1
           && p.exits[0].terms.key == "Y" && !p.exits[0].asleep && !m.cover().at(0).waiting
           && p.exits[0].work.at(0).steps == 4 && p.exits[0].work.at(1).steps == 4
           && m.next(price(4), price(7)) == price(7) && m.next(price(4), 100) == price(2),
           "P did not get just its own four-unit exit");
    m.start();
    m.entry({"T", "T", 1, 5}, other, 1, 3);
    expect_fills(m.jump(price(2)), {{"T", other, 5, price(2)}});
    expect(m.lots().size() == 1 && m.lots()[0].exits.empty() && m.cover().empty(),
           "P's exit survived its full close");
}

// Derived, not measured: the replacement gets the waiting bracket.
// The next lot of the same name needs its own call for the new prices.
void replacement_and_fresh_cover(Side side) {
    const auto other = opposite(side);
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = empty_machine();
    m.point(100);
    m.start();
    m.entry({"H", "H", 1, 1}, side, 5, 2, {Price::Limit, price(-6)});
    m.exit({"X", "X", 4, 2}, {"H"}, QuantityIntent::all(),
           {{Price::Limit, price(3)}, {Price::Stop, price(-2)}});
    expect_fills(m.jump(100), {});
    m.start();
    m.entry({"H", "H", 1, 3}, side, 5, 2);
    expect_fills(m.jump(100), {{"H", side, 5, 100}});
    m.start();
    const auto& x = m.lots().at(0).exits.at(0);
    expect(!x.asleep && x.work.at(0).steps == 5 && x.work.at(1).steps == 5
           && m.next(100, price(3)) == price(3) && m.next(100, price(-2)) == price(-2),
           "replacement did not get both prices");
    m.entry({"H", "H", 1, 4}, other, 3, 2);
    expect(x.asleep && !m.next(100, price(3)) && !m.next(100, price(-2)),
           "a price still worked after the entry took the lot");
    const auto turn = m.jump(100);
    expect_fills(turn, {{"H", other, 8, 100}});
    expect(m.lots().size() == 1 && m.lots()[0].exits.empty() && m.cover().empty(),
           "the new H inherited X");
    m.start();
    m.exit({"X", "X", 4, 5}, {"H"}, QuantityIntent::all(),
           {{Price::Limit, price(-6)}, {Price::Stop, price(5)}});
    expect_fills(m.point(price(3)), {});
    expect_fills(m.point(price(-2)), {});
    expect(m.next(100, price(5)) == price(5) && m.next(100, price(-6)) == price(-6),
           "new bracket kept an old level");
    const auto fills = m.point(price(-6));
    expect_fills(fills, {{"X", side, 3, price(-6)}});
    expect_cut(fills[0], turn[0].lot, 3);
    expect(m.lots().empty() && m.cover().empty(), "fresh cover outlived its lot");
}

// Derived, not measured: neither the named nor the general exit can
// claim any of the new holding when a later close asks for half.
void half_after_a_turn(Side side) {
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 97 : 103;
    auto m = holding(side, 5);
    m.exit({"X", "X", 4, 1}, {"H"}, QuantityIntent::units(2), {{Price::Stop, stop}});
    m.exit({"Y", "Y", 4, 2}, {}, QuantityIntent::all(), {{Price::Stop, stop}});
    const auto& exits = m.lots().at(0).exits;
    expect(!exits.at(0).asleep && exits[0].work.at(0).steps == 2
           && !exits.at(1).asleep && exits[1].work.at(0).steps == 3,
           "expected two stops sharing five units");
    m.entry({"H", "H", 1, 3}, other, 8, 2);
    expect(exits[0].asleep && exits[1].asleep, "a stop stayed awake on the spent lot");
    const auto turn = m.jump(stop);
    expect_fills(turn, {{"H", other, 13, stop}});
    expect(m.lots().size() == 1 && m.lots()[0].exits.empty() && m.cover().empty(),
           "the old holding left a claim on the new one");
    m.start();
    m.close({"C", "C", 3, 4}, {}, QuantityIntent::fraction(1, 2));
    const auto fills = m.jump(100);
    expect_fills(fills, {{"C", side, 4, 100}});
    expect_cut(fills[0], turn[0].lot, 4);
    m.start();
    expect(m.book().size() == 1 && m.book()[0].lot == turn[0].lot
           && std::abs(m.book()[0].steps) == 4 && m.lots().at(0).exits.empty()
           && m.cover().empty(), "old cover returned after the half close");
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

// The oldest lot in the displayed list need not be the lot
// that a named close took. Each calculation trades at its closing price.
void named_close_on_close(Side side) {
    Machine m({0.01, 1}, lot_rank);
    const auto on_close = [&] {
        expect_fills(m.this_point(), {});
        return m.jump(100);
    };
    expect_fills(m.point(100), {});
    m.start();
    m.entry({"Z", "Z", 1}, side, 1, 2);
    const auto first = on_close();
    expect_fills(first, {{"Z", side, 100, 100}});
    for (Steps size : {100, 101}) {
        m.start();
        m.entry({"L41", "L41", 1}, side, size / 100.0, 2);
        const auto opened = on_close();
        expect_fills(opened, {{"L41", side, size, 100}});
        m.start();
        m.close({"C", "C", 3}, {"L41"}, QuantityIntent::all());
        const auto closed = on_close();
        expect_fills(closed, {{"C", opposite(side), size, 100}});
        expect_cut(closed[0], opened[0].lot, size);
        expect(m.lots().size() == 1 && m.lots()[0].number == first[0].lot
               && m.lots()[0].id == "Z" && m.lots()[0].steps == (side == Side::Buy ? 100 : -100),
               "named close spent the older lot or left part of the named lot");
    }
}

// Derived from the rule; the old value had no TradingView reading.
// A and Q share a slot. In 4.1 Q opened last so X took Q's two before A's one.
void rank_before_open(Side side) {
    auto m = empty_machine();
    const auto all = QuantityIntent::all();
    m.start();
    m.exit({"W", "W", 4}, {"A"}, all, {{Price::Stop, 100}}); // nothing to cover
    m.order({"A", "A", 2}, side, 1);
    m.order({"Q", "Q", 2}, side, 2);
    m.exit({"W", "W", 4}, {"Q"}, all, {{Price::Stop, 100}});
    m.cancel("W"); // Q keeps its place
    const auto opened = m.jump(100);
    expect_fills(opened, {{"A", side, 1, 100}, {"Q", side, 2, 100}});
    m.start();
    m.exit({"X", "X", 4}, {}, all, {{Price::Stop, 100}});
    const auto fills = m.jump(100);
    expect_fills(fills, {{"X", opposite(side), 1, 100}, {"X", opposite(side), 2, 100}});
    expect_cut(fills[0], opened[0].lot, 1);
    expect_cut(fills[1], opened[1].lot, 2);
}

// Derived, not measured: the rank gets even the ids whose lots are gone.
void rank_history(Side side) {
    Machine m({1, 1}, [](const std::string&, std::size_t, std::size_t younger) {
        return younger;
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
    const auto& history = m.state().seen;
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

    // Derived, not measured: identity cases.
    expect(on_tick({Price::Market, 100.4}, side, 1).level == 100.4
           && on_tick({Price::Stop, 100.4}, side, 0).level == 100.4,
           "market or missing tick moved");
}

// Recorded on TradingView in December 2026 on charts with these price
// scales and ticks, for limits, stops and trail starts: 0.99 times
// 0.01 / scale^2 past a tick stays on it, 1.01 times doesn't.
void near_ticks(Side side) {
    const struct { double scale, ticks; } charts[] = {
        {100, 1}, {1000, 1}, {100, 25}, {100000, 1}, {1, 1}, {1, 5}};
    for (const auto& chart : charts) {
        const double tick = chart.ticks / chart.scale, slack = 0.01 / chart.scale / chart.scale;
        for (auto kind : {Price::Limit, Price::Stop, Price::Trail}) {
            const double past = Price{kind}.reached_above(side) ? slack : -slack;
            const auto level = [&](double part) {
                return on_tick({kind, 1000 * tick + part * past}, side, tick, 1 / chart.scale).level;
            };
            expect(level(0.99) == 1000 * tick, "a near level left its tick");
            expect(level(1.01) == (past > 0 ? 1001 : 999) * tick, "a farther level stayed");
        }
    }
    // From an opening at 100, with whole ticks.
    for (double part : {0.99, 1.01}) {
        Machine m({1, 1}, lot_rank);
        m.start();
        m.order({"A", "A", 2}, side, 1);
        m.jump(100);
        m.exit({"X", "X", 4}, {}, QuantityIntent::all(), {{Price::Limit, 5 + part * 0.01, true}});
        const double gain = part < 1 ? 5 : 6;
        expect(m.lots().at(0).exits.at(0).work.at(0).level == 100 + (side == Side::Buy ? gain : -gain),
               "a distance used another allowance");
    }
}

constexpr double price_scales[] = {4., 32., 100., 100000.};

void tick_edges(Side side) {
    const bool rising = side == Side::Buy;
    const double direction = rising ? 1 : -1;
    for (const double scale : price_scales) {
        const double tick = 1 / scale;
        const double n = 100.50 * scale;
        const auto check = [&](double price, double index, const char* label) {
            const auto stop = on_tick({Price::Stop, price}, side, tick, tick);
            expect(stop.level == index * tick, std::to_string(scale) + ": " + label);
        };
        check(100.50, n, "whole tick");
        check(100.50 - 0.4 * tick, rising ? n : n - 1, "four tenths below");
        check(100.50 - 0.6 * tick, rising ? n : n - 1, "six tenths below");
        check(100.50 + 0.4 * tick, rising ? n + 1 : n, "four tenths above");

        // The last price inside the allowance and its neighbour straddle the edge.
        const double allowance = 0.01 / scale;
        double edge = (n + direction * allowance) / scale;
        const auto inside = [&](double price) {
            return direction * (price / tick - n) <= allowance;
        };
        while (!inside(edge)) edge = std::nextafter(edge, 100.50);
        const double outward = 100.50 + direction;
        while (inside(std::nextafter(edge, outward))) edge = std::nextafter(edge, outward);
        check(edge, n, "last price inside");
        check(std::nextafter(edge, outward), n + direction, "first price outside");
        check(direction * allowance / scale, 0, "allowance at zero");
    }
}

// A trail starts at the price booked for the opening lot. It drops
// fractional ticks from its offset, so half a tick leaves the stop at
// that price. The opening print reaches the stop without improving the
// best price, and the stop fills on that same print.
void trail_at_opening_tick() {
    namespace no = pineforge::native_order;
    using pineforge::NativeGridRounding;
    using pineforge::NativePriceGrid;
    constexpr double level = 100.50;
    for (const double scale : price_scales) {
        const double tick = 1 / scale;
        Machine machine({1, tick}, lot_rank);
        machine.start();
        machine.entry({"lot", "lot"}, Side::Buy, 1, 1);
        machine.exit({"exit", "exit"}, {"lot"}, QuantityIntent::all(),
                     {{Price::Trail, 0, true, 0.5 * tick}});
        const auto fills = machine.jump(level);
        expect(fills.size() == 2 && fills.front().opened == 1 && machine.held() == 0,
               std::to_string(scale) + ": machine did not close on the opening print");
        expect(fills.back().price_order.kind == Price::Stop && fills.back().price == level,
               std::to_string(scale) + ": machine left the opening tick");

        const pineforge::Bar bars[] = {
            {level, level, level, level, 1, r4_test::T},
            {level - tick, level - tick, level - tick, level - tick, 1, r4_test::T + 60000}
        };
        for (const auto grid : {NativePriceGrid::None, NativePriceGrid::QuantizeFills,
                                NativePriceGrid::QuantizeFillsAndTriggers}) {
            for (const auto rounding : {NativeGridRounding::HalfUp, NativeGridRounding::Directional}) {
                auto spec = r4_test::spec();
                spec.price_tick = tick;
                spec.price_grid = grid;
                spec.grid_rounding = rounding;
                const auto label = std::to_string(scale) + " grid " + std::to_string(int(grid))
                                 + " rounding " + std::to_string(int(rounding));
                r4_test::Host host;
                host.beginning = [&label](r4_test::Host& h) {
                    const auto entry = h.submit(r4_test::tx(1));
                    expect(entry.handle.has_value(), label + ": missing opening order");
                    no::Request exit{no::Reduce{no::OwnerOpenedUnits{}}, "exit", ""};
                    exit.owner = no::WaitForApplied{*entry.handle};
                    exit.trigger = no::Trail{0, std::nullopt, no::TrailTicks{0.5}};
                    expect(h.submit(exit).handle.has_value(), label + ": missing trail");
                };
                expect(host.configure_native(spec).status == pineforge::NativeSetupStatus::Applied,
                       label + ": configuration failed");
                host.run(bars, 2);
                expect(host.last_error().empty() &&
                       host.native_state().kind == pineforge::NativeLifecycleKind::Completed,
                       label + ": native run did not complete: " + host.last_error());
                expect(host.rows().size() == 1 && host.physical_position().signed_units == 0,
                       label + ": expected one closed lot");
                const auto& trade = host.rows().back();
                expect(trade.entry_bar_index == 0 && trade.exit_bar_index == 0,
                       label + ": trail did not close on the opening bar");
                expect(trade.exit_price == level, label + ": trail left the opening tick");
            }
        }
    }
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
    expect(orders.at(1).terms.key == "A" && orders[1].place > orders[0].place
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
    expect(exit.work.at(0).level == limit && exit.work.at(1).level == stop,
           "exit did not round outwards");
    const auto work = exit.work;
    m.exit({"X", "X", 4, 2}, {}, QuantityIntent::all(),
           {{Price::Stop, 2.4, true}, {Price::Limit, 1.7, true}});
    expect(exit.work.at(1).place > work.at(1).place
           && exit.work.at(0).place == work.at(0).place,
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
            expect(m.sender(fills[0]).text == static_cast<std::size_t>(std::max(0, text)),
                   "fill lost the new text");
        }
    }
}

const Group reduce{Group::Reduce, "O"};
const Group cancel{Group::Cancel, "O"};
const Group separate{Group::Reduce, "Q"};

Call member(const std::string& key, Group group, std::uint8_t function = 2) {
    return {key, key, function, 0, From::NextPoint, std::move(group)};
}

// Recorded: a change of group or working units sends the stop behind
// an order at the same level. Asking for the four still working leaves
// it where the reduction put it.
void group_at_one_level(Side side) {
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 90 : 110;
    enum Change { Leave, Repeat, Join, Four, Text, Message, Move };
    const struct { Group group; bool late; Change change; Steps size; bool y_first; } rows[] = {
        {{}, false, Repeat, 7, true},
        {{}, false, Join, 7, false},
        {reduce, false, Leave, 4, false},
        {reduce, false, Repeat, 4, false},
        {reduce, true, Leave, 4, true},
        {reduce, true, Repeat, 4, true},
        {reduce, true, Four, 4, true},
        {reduce, true, Text, 7, false},
        {reduce, true, Message, 7, false},
        {reduce, true, Move, 7, false},
    };
    for (const auto& row : rows) {
        auto m = holding(side, 10);
        m.exit(member("X", row.group, 4), {}, QuantityIntent::units(3), passed_limit(side));
        auto y = member("Y", row.group, 4);
        m.exit(y, {}, QuantityIntent::all(), {{Price::Stop, stop}});
        const auto order = [&] { m.order({"S", "S", 2, 3}, other, 2, {Price::Stop, stop}); };
        if (!row.late) order();
        expect_fills(m.jump(100), {{"X", other, 3, 100}});
        m.start();
        if (row.late) order();
        if (row.change == Join) y.group = reduce;
        if (row.change == Move) y.group = separate;
        const std::size_t text = row.change == Text ? 1 : row.change == Message ? 2 : 0;
        if (row.change != Leave)
            m.exit(y, {}, row.change == Four ? QuantityIntent::units(4) : QuantityIntent::all(),
                   {{Price::Stop, stop, false, 0, text}});
        const Trade s{"S", other, 2, stop}, exit{"Y", other, row.size, stop};
        const auto fills = m.jump(stop);
        if (row.y_first) expect_fills(fills, {exit, s});
        else expect_fills(fills, {s, exit});
        if (!row.y_first && row.size == 7)
            expect(fills[1].opened == 2, "collected stop lost its last two units");
    }
}

// Recorded: a limit takes 3 of 10. The stop made for 7 now works
// for 4. Text numbers stand for the text of that leg only.
void repeat_leg(Side side) {
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 90 : 110;
    const double farther = side == Side::Buy ? 80 : 120;
    const double limit = side == Side::Buy ? 105 : 95;
    const auto whole = QuantityIntent::all();
    auto m = holding(side, 10);
    m.exit(member("X", reduce, 4), {"H"}, QuantityIntent::units(3), passed_limit(side));
    m.exit(member("Y", reduce, 4), {"H"}, whole, {{Price::Stop, stop}});
    expect_fills(m.jump(100), {{"X", other, 3, 100}});
    const auto& exit = m.lots()[0].exits.at(0);
    expect(exit.made == 7 && exit.work.at(0).steps == 4, "reduction lost the original units");
    const auto reduced = exit.work.at(0);
    const struct {
        QuantityIntent wish;
        double level;
        std::size_t text;
        Group group;
        Steps expected;
    } rows[] = {
        {whole, stop, 0, reduce, 4},
        {whole, stop, 1, reduce, 7},
        {whole, stop, 2, reduce, 7},
        {whole, stop, 3, reduce, 7},
        {whole, farther, 0, reduce, 7},
        {QuantityIntent::units(6), stop, 0, reduce, 6},
        {QuantityIntent::units(10), stop, 0, reduce, 4},
        {QuantityIntent::units(4), stop, 0, reduce, 4},
        {QuantityIntent::units(4), farther, 0, reduce, 4},
        {QuantityIntent::units(7), stop, 0, reduce, 4},
        {QuantityIntent::fraction(100, 100), stop, 0, reduce, 4},
        {whole, stop, 0, {}, 7},
        {whole, stop, 0, separate, 7},
    };
    for (const auto& row : rows) {
        auto copy = m;
        copy.start();
        copy.exit(member("Y", row.group, 4), {"H"}, row.wish,
                  {{Price::Stop, row.level, false, 0, row.text}});
        const auto& leg = copy.lots().at(0).exits.at(0).work.at(0);
        // Compare the working size with the previous grant.
        expect((leg.place == reduced.place) ==
                   (row.group == reduce && row.level == stop && row.expected == reduced.steps),
               "wrong place after calling the stop again");
        expect(leg.place == reduced.place || leg.place > m.state().tail,
               "the replacement did not go to the back");
        if (row.level != stop) expect_fills(copy.jump(stop), {});
        expect_fills(copy.jump(row.level), {{"Y", other, row.expected, row.level}});
    }
    // A change outside the stop's text leaves that number alone. A new
    // limit gets all seven even as the stop still works for four.
    for (int i = 0; i < 3; ++i) {
        m.start();
        auto y = member("Y", reduce, 4);
        y.ref = i + 1;
        y.text = y.ref;
        m.exit(y, {"H"}, whole, {{Price::Stop, stop}});
        // Only the leg's own comment is on record.
        const auto& leg = m.lots().at(0).exits.at(0).work.at(0);
        expect(leg.place == reduced.place && leg.steps == reduced.steps,
               "text outside the stop moved it or undid its reduction");
        expect_fills(m.jump(100), {});
    }
    auto unchanged = m;
    expect_fills(unchanged.jump(stop), {{"Y", other, 4, stop}});
    m.start();
    m.exit(member("Y", reduce, 4), {"H"}, whole,
           {{Price::Limit, limit, false, 0, 4}, {Price::Stop, stop}});
    auto winning = m;
    expect_fills(m.jump(stop), {{"Y", other, 4, stop}});
    expect_fills(winning.jump(limit), {{"Y", other, 7, limit}});
}

// Recorded on TradingView with other numbers: changing one of two
// reduced prices gives only that leg its full units and a new place.
void move_one_leg(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = holding(side, 10);
    const auto bracket = [&](double limit) {
        m.exit(member("Y", reduce, 4), {}, QuantityIntent::all(),
               {{Price::Limit, price(limit)}, {Price::Stop, price(-4)}});
    };
    m.exit(member("X", reduce, 4), {}, QuantityIntent::units(3), {{Price::Limit, price(2)}});
    bracket(5);
    expect_fills(m.point(price(2)), {{"X", opposite(side), 3, price(2)}});
    const auto& work = m.lots().at(0).exits.at(0).work;
    expect(work.at(0).steps == 4 && work.at(1).steps == 4, "group missed a leg");
    const auto stop = work[1].place;
    const auto tail = m.state().tail;
    m.start();
    bracket(6);
    expect(work.at(0).steps == 7 && work[0].place > tail
           && work.at(1).steps == 4 && work[1].place == stop, "changed both legs");
    expect_fills(m.point(price(6)), {{"Y", opposite(side), 7, price(6)}});
}

// Recorded on TradingView with other numbers: a repeat restores the
// full order. Only a change in working units costs it its place here.
void repeat_order(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const Price stop{Price::Stop, price(6)};
    auto m = empty_machine();
    m.start();
    const auto b = member("B", reduce);
    m.order(b, side, 7, stop);
    const Ticket initial = m.orders().at(0).place;
    m.start();
    m.order(b, side, 7, stop);
    expect(m.orders().at(0).place == initial, "unreduced order moved");
    m.order(member("A", reduce), side, 3, {Price::Stop, price(2)});
    expect_fills(m.point(price(2)), {{"A", side, 3, price(2)}});
    expect(m.orders().at(0).steps == 4, "missed order reduction");
    const Ticket lowered = m.orders()[0].place;
    for (bool change : {false, true}) {
        auto copy = m;
        copy.start();
        auto next = b;
        next.text = change ? 1 : 0;
        copy.order(next, side, 7, stop);
        expect(copy.orders().at(0).place > lowered, "restored order kept its place");
        expect_fills(copy.jump(price(6)), {{"B", side, 7, price(6)}});
    }
}

// Derived, not measured: synthetic sizes and levels for the rules on
// group membership, withdrawal, replacement and the two collections.
void distinct_groups(Side side) {
    auto m = empty_machine();
    m.start();
    m.order(member("A", cancel), side, 2, {Price::Limit, 100});
    m.order(member("B", reduce), side, 5, {Price::Limit, 100});
    expect_fills(m.jump(100), {{"A", side, 2, 100}, {"B", side, 5, 100}});
}

void outside_group(Side side) {
    for (const auto& group : {cancel, reduce}) {
        auto m = empty_machine();
        m.start();
        m.order(member("A", group), side, 2);
        m.order(member("B", group), side, 5, {Price::Limit, 100});
        // A saved call can carry its original request without a membership
        // ticket. The name still identifies a correction.
        auto saved = m.snapshot();
        saved.broker.orders.at(0).terms.group = group;
        auto corrected = empty_machine();
        corrected.restore(saved);
        const auto result = corrected.order(member("A", reduce), side, 2);
        expect(result.size() == 1 && result.front().what == Outcome::What::Corrected
                   && result.front().place == saved.broker.orders.at(0).place,
               "a group request without membership changed the correction");

        // Replacing a nonmember cannot withdraw B.
        auto replaced = empty_machine();
        replaced.restore(saved);
        replaced.order(member("A", separate), side, 3);
        expect_fills(replaced.jump(100), {{"A", side, 3, 100}, {"B", side, 5, 100}});

        auto withdrawn = m;
        withdrawn.cancel("A");
        expect_fills(withdrawn.jump(100), {{"B", side, 5, 100}});
        expect_fills(m.jump(100), {{"A", side, 2, 100}, {"B", side, 5, 100}});
    }
}

// Recorded on TradingView in December 2026 with other numbers: the name
// matters for a market correction, but the kind of group does not.
void market_correction(Side side) {
    auto m = empty_machine();
    m.start();
    m.entry(member("A", reduce, 1), side, 3, 1);
    for (const auto& group : {reduce, cancel}) {
        auto copy = m;
        copy.entry(member("A", group, 1), side, 2, 1);
        expect(copy.projected() == (side == Side::Buy ? 2 : -4),
               "correction did not play the difference");
        expect_fills(copy.jump(12), {{"A", side, 2, 12}});
    }
    m.entry(member("A", separate, 1), side, 2, 1);
    expect(m.orders().empty() && std::abs(m.projected()) == 3,
           "another name bypassed the entry limit or undid the first play");

    // The name of the last call counts, even if that call changed nothing.
    auto renamed = empty_machine();
    renamed.start();
    renamed.order(member("M", reduce), side, 2);
    renamed.order(member("M", separate), side, 2);
    expect(std::abs(renamed.projected()) == 4, "another name did not play its full size");
    renamed.order(member("M", separate), side, 3);
    expect(renamed.projected() == (side == Side::Buy ? 5 : -3),
           "third call missed the name of the second");
    expect_fills(renamed.jump(12), {{"M", side, 3, 12}});
}

void market_place(Side side) {
    auto m = empty_machine();
    m.start();
    m.entry(member("A", reduce, 1), side, 2, 1);
    m.order({"B", "B", 2}, side, 1);
    m.start();
    m.entry(member("A", separate, 1), side, 2, 1);
    expect(std::abs(m.projected()) == 2, "later call did not play its full size");
    // Recorded on TradingView: a market
    // call under a new group name plays at the back, behind the order placed
    // after its first call (fixtures/order_machine_v44/groups-mixed.tsv:455,
    // mix-mu n=1). Expectation corrected: A first broke that recording.
    expect_fills(m.jump(12), {{"B", side, 1, 12}, {"A", side, 2, 12}});
}

void capped_member(Side side) {
    auto m = empty_machine();
    m.start();
    const auto a = member("A", cancel, 1);
    const Price stop{Price::Stop, 12};
    m.entry(a, side, 2, 1, stop);
    m.order(member("B", cancel), side, 1, stop);
    m.order({"M", "M", 2}, side, 1);
    m.entry(a, side, 2, 1, stop);
    expect_fills(m.jump(12), {{"M", side, 1, 12}});
}

void withdraw_collected(Side side) {
    const double easier = side == Side::Buy ? 99 : 101;
    auto m = empty_machine();
    m.start();
    m.order(member("A", cancel), side, 2, {Price::Stop, easier});
    m.order(member("B", cancel), side, 5, {Price::Stop, 100});
    m.order(member("C", cancel), side, 3, {Price::Stop, 100});
    m.order(member("D", cancel), side, 4, {Price::Limit, 100});
    expect_fills(m.jump(100), {{"B", side, 5, 100}});
    expect_fills(m.jump(100), {});
}

void lower_own_side(Side side) {
    const double later = side == Side::Buy ? 110 : 90;
    auto m = empty_machine();
    m.start();
    m.order(member("A", reduce), side, 2, {Price::Stop, 100});
    m.order(member("B", reduce), side, 5, {Price::Stop, later});
    m.order(member("C", reduce), opposite(side), 7, {Price::Limit, later});
    expect_fills(m.jump(100), {{"A", side, 2, 100}});
    expect_fills(m.jump(later), {{"B", side, 3, later}});
}

void stop_or_limit(Side side) {
    for (auto kind : {Price::Stop, Price::Limit}) {
        auto m = empty_machine();
        m.start();
        m.order(member("A", reduce), side, 3, {kind, 100});
        m.order(member("B", reduce), side, 5, {kind, 100});
        expect_fills(m.jump(100), {{"A", side, 3, 100},
                                   {"B", side, kind == Price::Stop ? 5 : 2, 100}});
    }
}

void withdraw_member(Side side) {
    for (const auto& group : {cancel, reduce}) {
        for (bool next : {false, true}) {
            auto m = empty_machine();
            m.start();
            m.order(member("A", group), side, 2, {Price::Stop, 100});
            m.order(member("B", group), side, 5, {Price::Stop, 100});
            if (next) m.start();
            m.order({"M", "M", 2, 0}, side, 1);
            m.cancel("A");
            expect(m.book().empty(), "member withdrawal did not clear the play");
            if (group == cancel) expect_fills(m.jump(100), {{"M", side, 1, 100}});
            else expect_fills(m.jump(100), {{"M", side, 1, 100}, {"B", side, 5, 100}});
        }
    }
}

// Recorded on TradingView with other numbers: moving a price or size
// keeps the other member. Changing function, group or kind takes it out.
void replace_member(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const double later = price(10);
    for (const auto& group : {cancel, reduce}) {
        auto m = empty_machine();
        m.start();
        m.order(member("A", group), side, 4, {Price::Stop, 100});
        m.order(member("B", group), side, 2, {Price::Stop, 100});
        m.start();
        m.order(member("A", group), side, 5, {Price::Stop, later});
        expect_fills(m.jump(100), {{"B", side, 2, 100}});
        if (group == cancel) expect_fills(m.jump(later), {});
        else expect_fills(m.jump(later), {{"A", side, 3, later}});
    }
    auto m = holding(side, 1);
    const auto a = member("A", cancel);
    const Price stop{Price::Stop, price(5)};
    m.order(a, side, 4, stop);
    m.order(member("B", cancel), side, 2, {Price::Stop, price(6)});
    m.start();
    for (const auto quote : {stop, Price{Price::Stop, price(7)}}) {
        auto copy = m;
        copy.order(a, side, quote.level == stop.level ? 5 : 4, quote);
        expect(copy.orders().size() == 2, "price or size withdrew the group");
    }
    const auto alone = [](const Machine& copy) {
        expect(copy.orders().size() == 1 && copy.orders()[0].terms.key == "A",
               "replacement left the other member");
    };
    auto function = m;
    function.entry(member("A", cancel, 1), side, 4, 2, stop);
    alone(function);
    auto group = m;
    group.order(member("A", reduce), side, 4, stop);
    alone(group);
    auto kind = m;
    kind.order(a, side, 4, {Price::Limit, price(5)});
    alone(kind);
    auto market = m;
    market.order(a, side, 4);
    alone(market);
    expect(market.orders()[0].terms.group == Group{}, "market kept a group");
    m.entry(member("A", cancel, 1), side, 4, 1, stop);
    expect(m.orders().empty(), "refused replacement kept the cancel group");
}

void rejoin_group(Side side) {
    const double later = side == Side::Buy ? 110 : 90;
    for (const auto& group : {cancel, reduce}) {
        auto m = empty_machine();
        m.start();
        m.order(member("A", group), side, 5, {Price::Stop, 100});
        m.order(member("B", group), side, 4, {Price::Stop, later});
        expect_fills(m.jump(100), {{"A", side, 5, 100}});
        expect(m.orders().empty(), "withdrawn member still present");
        m.start();
        m.order(member("B", group), side, 4, {Price::Stop, later});
        expect_fills(m.jump(later), {{"B", side, 4, later}});
    }
}

// Derived, not measured: losing a lot is not a group event.
void lost_lot(Side side) {
    const double later = side == Side::Buy ? 110 : 90;
    auto m = holding(side, 5);
    m.exit(member("X", reduce, 4), {"H"}, QuantityIntent::all(), {{Price::Limit, later}});
    m.order(member("B", reduce), opposite(side), 3, {Price::Limit, later});
    m.order({"A", "A", 2, 0}, opposite(side), 5, {Price::Stop, 100});
    expect_fills(m.jump(100), {{"A", opposite(side), 5, 100}});
    expect_fills(m.jump(later), {{"B", opposite(side), 3, later}});
}

// Recorded: cutting the owner leaves 8 - 5. Cutting an older lot
// instead leaves the exit with 6 - 3.
void cut_or_reduce(Side side) {
    const auto other = opposite(side);
    const double later = side == Side::Buy ? 110 : 90;
    for (bool older : {false, true}) {
        auto m = empty_machine();
        if (older) add_lot(m, side, "A", 3);
        const auto h = add_lot(m, side, "H", 8);
        m.exit(member("X", reduce, 4), {"H"}, QuantityIntent::units(6), {{Price::Limit, later}});
        const Steps size = older ? 3 : 5;
        m.order(member("O", reduce), other, size, {Price::Stop, 100});
        expect_fills(m.jump(100), {{"O", other, size, 100}});
        const auto fills = m.jump(later);
        expect_fills(fills, {{"X", other, 3, later}});
        expect_cut(fills[0], h, 3);
    }
}

// Derived, not measured: synthetic sizes for withdrawing an entry
// now, withdrawing it later, and moving it beyond the other entry.
void grouped_entries(Side side) {
    const double far = side == Side::Buy ? 110 : 90;
    enum Action { Now, Later, Replace };
    for (auto action : {Now, Later, Replace}) {
        const auto& group = action == Later ? reduce : cancel;
        const auto a = member("A", group, 1);
        auto m = empty_machine();
        m.start();
        m.entry(a, side, 2, 3, {Price::Stop, action == Replace ? 100 : far});
        m.entry(member("B", group, 1), side, 5, 3, {Price::Stop, 100});
        if (action != Now) m.start();
        if (action == Replace) m.entry(a, side, 2, 3, {Price::Stop, far});
        else m.cancel("A");
        if (action == Now) expect_fills(m.jump(100), {});
        else expect_fills(m.jump(100), {{"B", side, 5, 100}});
        expect_fills(m.jump(far), {});
    }
}

// Recorded: limits trade 3 and 2, stops 3 and 5.
// When either leg trades, the other leg has no further claim.
void shared_exit(Side side) {
    const auto other = opposite(side);
    const double limit = side == Side::Buy ? 110 : 90;
    const double stop = side == Side::Buy ? 90 : 110;
    const auto x = member("X", reduce, 4);
    const auto all = QuantityIntent::all();
    for (bool stopped : {false, true}) {
        for (bool both : {false, true}) {
            auto m = empty_machine();
            const auto a = add_lot(m, side, "A", 3);
            const auto b = add_lot(m, side, "B", 5);
            std::vector<Leg> legs;
            if (!stopped || both) legs.push_back({Price::Limit, limit});
            if (stopped || both) legs.push_back({Price::Stop, stop});
            m.exit(x, {}, all, legs);
            const double price = stopped ? stop : limit;
            const Steps second = stopped ? 5 : 2;
            const auto fills = m.jump(price);
            expect_fills(fills, {{"X", other, 3, price}, {"X", other, second, price}});
            expect_cut(fills[0], a, 3);
            expect_cut(fills[1], b, second);
            expect_fills(m.jump(stopped ? limit : stop), {});
            m.start();
            m.exit(x, {}, all, legs);
            expect_fills(m.jump(price), {});
        }
    }
}

// Recorded: an earlier limit lowers both of the other lot's legs.
// Two stops collected together keep their full sizes.
void separate_exits(Side side) {
    const auto other = opposite(side);
    const double near = side == Side::Buy ? 105 : 95;
    const double far = side == Side::Buy ? 110 : 90;
    const double stop = side == Side::Buy ? 90 : 110;
    for (const auto& group : {reduce, Group{}}) {
        for (bool both : {false, true}) {
            auto m = empty_machine();
            add_lot(m, side, "A", 3);
            add_lot(m, side, "B", 5);
            const auto send = [&] {
                std::vector<Leg> legs{{Price::Limit, near}};
                if (both) legs.push_back({Price::Stop, stop});
                m.exit(member("X", group, 4), {"A"}, QuantityIntent::all(), legs);
                legs[0].level = far;
                m.exit(member("Y", group, 4), {"B"}, QuantityIntent::all(), legs);
            };
            send();
            if (both) {
                auto first = m;
                expect_fills(first.jump(stop), {{"X", other, 3, stop}, {"Y", other, 5, stop}});
            }
            expect_fills(m.jump(near), {{"X", other, 3, near}});
            const Steps size = group == reduce ? 2 : 5;
            if (both) {
                auto second = m;
                expect_fills(second.jump(stop), {{"Y", other, size, stop}});
            }
            m.start();
            send();
            expect_fills(m.jump(far), {{"Y", other, size, far}});
            m.start();
            send();
            expect_fills(m.jump(far), {});
        }
    }
}

// Recorded on TradingView with other numbers: a fill ends its exit.
// Repeating the other exit leaves it at zero after a reduction.
void finished_exit(Side side) {
    const auto other = opposite(side);
    const double far = side == Side::Buy ? 110 : 90;
    for (const auto& group : {reduce, Group{}}) {
        auto m = holding(side, 8);
        const auto send = [&] {
            m.exit(member("X", group, 4), {"H"}, QuantityIntent::units(4), passed_limit(side));
            m.exit(member("Y", group, 4), {"H"}, QuantityIntent::units(4), {{Price::Limit, far}});
        };
        send();
        expect_fills(m.jump(100), {{"X", other, 4, 100}});
        m.start();
        send();
        if (group == reduce) {
            expect_fills(m.jump(far), {});
            const auto& lot = m.lots().at(0);
            expect(m.done(lot) == Words{"X"} && std::abs(lot.steps) == 4
                   && lot.exits.size() == 1 && lot.exits[0].terms.key == "Y"
                   && lot.exits[0].work.at(0).steps == 0, "reduction finished the other exit");
        } else expect_fills(m.jump(far), {{"Y", other, 4, far}});
    }
}

// Recorded on TradingView with other numbers: zero working units still
// reserve the plan. Only the terms and the units available count.
void zero_claim(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const auto y = [&](Machine& m, Steps units, double level, Group group, std::size_t text) {
        m.exit(member("Y", group, 4), {}, QuantityIntent::units(units),
               {{Price::Stop, price(level), false, 0, text}});
    };
    auto m = holding(side, 10);
    auto capped = m;
    capped.exit({"older", "older", 4}, {}, QuantityIntent::units(4), {{Price::Limit, price(9)}});
    for (auto* run : {&m, &capped}) {
        run->exit(member("X", reduce, 4), {}, QuantityIntent::units(3), {{Price::Limit, price(2)}});
        y(*run, 3, -4, reduce, 0);
        expect_fills(run->point(price(2)), {{"X", opposite(side), 3, price(2)}});
        const auto& lot = run->lots().at(0);
        expect(run->done(lot) == Words{"X"} && !lot.exits.empty() && lot.exits.back().plan == 3
               && lot.exits.back().work.at(0).steps == 0, "lost the claim at zero");
        run->start();
    }
    // The same grant keeps its place even at zero.
    const auto place = capped.lots().at(0).exits.at(1).work.at(0).place;
    y(capped, 5, -4, reduce, 0);
    const auto& limited = capped.lots().at(0).exits.at(1);
    expect(limited.plan == 5 && limited.made == 3 && limited.work.at(0).steps == 0,
           "requested size undid a reduction");
    expect(limited.work.at(0).place == place, "the repeat moved the stop at zero");
    m.exit({"Z", "Z", 4}, {}, QuantityIntent::all(), {{Price::Limit, price(8)}});
    expect(m.lots().at(0).exits.at(1).work.at(0).steps == 4, "later exit spent the claim");
    const struct { double level; Group group; std::size_t text; Steps steps; } rows[] = {
        {-4, reduce, 0, 0}, {-5, reduce, 0, 3}, {-4, separate, 0, 3}, {-4, reduce, 1, 3}
    };
    for (const auto& row : rows) {
        auto copy = m;
        y(copy, 3, row.level, row.group, row.text);
        expect(copy.lots().at(0).exits.at(0).work.at(0).steps == row.steps,
               "wrong units after repeating a claim");
        if (row.steps)
            expect_fills(copy.point(price(row.level)), {{"Y", opposite(side), 3, price(row.level)}});
        else expect_fills(copy.point(price(row.level)), {});
    }
    expect_fills(m.point(price(8)), {{"Z", opposite(side), 4, price(8)}});
}

// Recorded on TradingView with other numbers: the cut that takes an
// exit to zero cannot also renew it. A later cut or waking can.
void cut_after_zero(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const auto other = opposite(side);
    for (bool own : {false, true}) {
        auto m = holding(side, 10);
        if (own)
            m.exit(member("X", reduce, 4), {}, QuantityIntent::units(3), {{Price::Limit, price(2)}});
        else
            m.order(member("X", reduce), other, 8, {Price::Limit, price(2)});
        m.exit(member("Y", reduce, 4), {}, QuantityIntent::units(3), {{Price::Stop, price(-4)}});
        expect_fills(m.point(price(2)), {{"X", other, own ? 3 : 8, price(2)}});
        const auto& y = m.lots().at(0).exits.at(0);
        // The order X cuts the lot to 2. The exit has seen that cut.
        expect(y.work.at(0).steps == 0 && y.made == (own ? 3 : 2), "same cut renewed the exit");
        m.start();
        if (own) {
            auto wake = m;
            wake.order({"M", "M", 2}, other, 1);
            expect_fills(wake.jump(price(2)), {{"M", other, 1, price(2)}});
            expect_fills(wake.point(price(-4)), {{"Y", other, 3, price(-4)}});
        }
        const Steps cut = own ? 5 : 1;
        const Steps left = own ? 2 : 1;
        m.order({"O", "O", 2}, other, cut, {Price::Limit, price(3)});
        expect_fills(m.point(price(3)), {{"O", other, cut, price(3)}});
        expect(y.made == left && y.work.at(0).steps == left, "later cut missed the exit");
        expect_fills(m.point(price(-4)), {{"Y", other, left, price(-4)}});
    }
}

// Derived from the rule; the old value had no TradingView reading.
// O's cut cannot renew Y. In 4.1 cancelling X before another fill
// still left Y at zero, so only O traded.
void cancel_after_reduction(Side side) {
    auto m = holding(side, 4);
    const auto other = opposite(side);
    const double far = side == Side::Buy ? 102 : 98;
    m.order(member("O", reduce), other, 2, {Price::Limit, 100});
    m.exit({"X", "X", 4}, {}, QuantityIntent::units(1), {{Price::Limit, far}});
    m.exit(member("Y", reduce, 4), {}, QuantityIntent::units(2), {{Price::Limit, 100}});
    expect_fills(m.point(100), {{"O", other, 2, 100}});
    m.start();
    m.cancel("X");
    expect_fills(m.jump(100), {{"Y", other, 2, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
// A lowers B and C to one each. B then takes the collected C to zero.
// In 4.1 C's fill renewed D, which traded three instead of one.
void collected_at_zero(Side side) {
    auto m = holding(side, 6);
    const auto other = opposite(side);
    const auto price = [side](double loss) { return side == Side::Buy ? 100 - loss : 100 + loss; };
    m.exit(member("A", reduce, 4), {}, QuantityIntent::units(1), {{Price::Limit, 100}});
    m.exit(member("B", reduce, 4), {}, QuantityIntent::units(2), {{Price::Stop, price(2)}});
    m.exit(member("C", reduce, 4), {}, QuantityIntent::units(2), {{Price::Stop, price(1)}});
    m.exit({"D", "D", 4}, {}, QuantityIntent::all(), {{Price::Stop, price(3)}});
    expect_fills(m.point(100), {{"A", other, 1, 100}});
    expect_fills(m.jump(price(2)), {{"B", other, 1, price(2)}, {"C", other, 1, price(2)}});
    expect_fills(m.point(price(3)), {{"D", other, 1, price(3)}});
}

// The first cut leaves four on each price. Moving just the limit
// restores seven there. The next cut takes only the stop to zero.
void cut_one_price(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const auto other = opposite(side);
    auto m = holding(side, 10);
    const auto bracket = [&](double gain) {
        m.exit(member("Y", reduce, 4), {}, QuantityIntent::units(7),
               {{Price::Limit, price(gain)}, {Price::Stop, price(-2)}});
    };
    bracket(5);
    m.order(member("A", reduce), other, 3, {Price::Limit, price(1)});
    expect_fills(m.point(price(1)), {{"A", other, 3, price(1)}});
    m.start();
    bracket(6);
    m.order(member("B", reduce), other, 4, {Price::Limit, price(2)});
    expect_fills(m.point(price(2)), {{"B", other, 4, price(2)}});
    expect_fills(m.point(price(-2)), {});
    expect_fills(m.point(price(6)), {{"Y", other, 3, price(6)}});
}

// Recorded: a working exit spends its own reservation.
// The other exit keeps the units the group left, even after a miss.
void same_lot(Side side) {
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 90 : 110;
    enum Action { Hold, Repeat, Miss, Reverse };
    const struct { Group x, y; Steps units; Action action; Steps expected; } rows[] = {
        {reduce, reduce, 0, Hold, 4},
        {{}, {}, 0, Hold, 7},
        {reduce, separate, 0, Hold, 7},
        {reduce, reduce, 7, Hold, 4},
        {reduce, reduce, 5, Hold, 2},
        {reduce, reduce, 0, Repeat, 4},
        {reduce, reduce, 0, Miss, 4},
        {reduce, reduce, 0, Reverse, 10},
    };
    for (const auto& row : rows) {
        auto m = holding(side, 10);
        const auto y = [&] {
            const auto wish = row.units ? QuantityIntent::units(row.units) : QuantityIntent::all();
            m.exit(member("Y", row.y, 4), {"H"}, wish, {{Price::Stop, stop}});
        };
        if (row.action == Reverse) y();
        m.exit(member("X", row.x, 4), {"H"}, QuantityIntent::units(3), passed_limit(side));
        if (row.action != Reverse) y();
        if (row.action == Reverse) expect_fills(m.jump(100), {});
        else expect_fills(m.jump(100), {{"X", other, 3, 100}});
        m.start();
        if (row.action == Repeat) y();
        if (row.action == Miss) m.cancel("missing");
        expect_fills(m.jump(stop), {{"Y", other, row.expected, stop}});
    }
}

// Recorded on TradingView in December 2026 with other numbers:
// a moved stop takes its claim back. Even on a gap there is one stop.
void grouped_trail(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const auto other = opposite(side);
    auto m = holding(side, 10);
    const auto y = member("Y", reduce, 4);
    m.exit(member("X", reduce, 4), {"H"}, QuantityIntent::units(3), {{Price::Limit, price(6)}});
    m.exit(y, {"H"}, QuantityIntent::all(), {{Price::Trail, price(5), false, 5, 32}});
    expect_fills(m.point(price(6)), {{"X", other, 3, price(6)}});
    expect_fills(m.point(price(12)), {});
    const auto place = m.lots().at(0).exits.at(0).work.at(0).place;
    m.start();
    const auto update = [&](Machine& machine, double activation) {
        machine.exit(y, {"H"}, QuantityIntent::all(),
                     {{Price::Trail, price(activation), false, 3, 32},
                      {Price::Stop, price(4), false, 0, 31}});
    };
    update(m, 5);
    const auto& exit = m.lots().at(0).exits.at(0);
    expect(exit.work.size() == 1 && exit.made == 7 && exit.work[0].steps == 7
           && exit.work[0].place > place, "the moved stop kept its reduction or place");
    const auto moved = exit.work[0].place;
    auto gap = m;
    auto changed = m;
    const auto trail = m.point(price(9));
    expect_fills(trail, {{"Y", other, 7, price(9)}});
    expect(trail[0].leg == 0 && m.sender(trail[0]).text == 32, "wrong trail leg or text");
    const auto stop = gap.jump(price(3));
    expect_fills(stop, {{"Y", other, 7, price(3)}});
    expect(stop[0].leg == 0 && gap.sender(stop[0]).text == 32, "gap filled the farther stop");

    // Recorded on TradingView in December 2026 with other numbers:
    // a new start resets the trail, but the same stop now keeps its place.
    update(changed, 4.75);
    const auto& fresh = changed.lots().at(0).exits.at(0);
    expect(fresh.trail.place > moved && fresh.work.at(0).place == moved,
           "new activation must move the trail but keep the same stop");
    expect_fills(changed.point(price(9)), {{"Y", other, 7, price(9)}});
}

// Recorded on TradingView in December 2026 with other numbers: lowering
// an armed order makes it wait for the stop again. At the stop it arms
// again in the same round, behind orders already waiting at the limit.
void lowered_stop_limit(Side side) {
    const double direction = side == Side::Buy ? 1 : -1;
    const double stop = 12, limit = stop - 2 * direction;
    auto m = empty_machine();
    m.start();
    m.order(member("B", reduce), side, 5, {Price::StopLimit, stop, limit});
    m.order(member("A", reduce), side, 2, {Price::Limit, stop - direction});
    expect_fills(m.point(stop), {});
    expect_fills(m.point(stop - direction), {{"A", side, 2, stop - direction}});
    expect_fills(m.point(limit), {});
    expect_fills(m.point(stop), {});
    expect_fills(m.point(limit), {{"B", side, 3, limit}});

    Machine at_stop({1, 1, 1}, lot_rank);
    at_stop.start();
    at_stop.order(member("B", reduce), side, 5, {Price::StopLimit, stop, stop});
    at_stop.order(member("A", reduce), side, 2, {Price::Stop, stop});
    at_stop.order({"L", "L", 2}, side, 1, {Price::Limit, stop});
    expect_fills(at_stop.point(stop), {{"A", side, 2, stop + direction},
                                      {"L", side, 1, stop}, {"B", side, 3, stop}});
}

// Recorded on TradingView with other numbers: a repeat restores the
// full size. Derived, not measured: the stop-limit keeps its arming
// only when the new units match the units still working.
void grouped_stop_limit(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const Price quote{Price::StopLimit, price(5), price(3)};
    for (bool armed_first : {false, true}) {
        auto m = empty_machine();
        m.start();
        const auto b = member("B", reduce);
        m.order(b, side, 7, quote);
        const double level = price(armed_first ? 6 : 4);
        m.order(member("A", reduce), side, 3, {Price::Stop, level});
        if (armed_first) expect_fills(m.point(price(5)), {});
        expect_fills(m.point(level), {{"A", side, 3, level}});
        expect(m.orders().at(0).armed == armed_first && m.orders()[0].steps == 4,
               "reduction missed the stop-limit or changed its arming");
        if (!armed_first) expect_fills(m.point(price(5)), {});
        const auto place = m.orders()[0].place;
        m.start();
        for (Steps units : {4, 7}) {
            for (bool change : {false, true}) {
                auto copy = m;
                auto next = b;
                next.text = change ? 1 : 0;
                copy.order(next, side, units, quote);
                const auto& order = copy.orders().at(0);
                expect(order.armed == (units == 4) && (order.place == place) == order.armed
                       && order.steps == units, "repeat used the old request");
                if (units == 7) {
                    expect_fills(copy.point(price(3)), {});
                    expect_fills(copy.point(price(5)), {});
                }
                const auto fills = copy.point(price(3));
                expect_fills(fills, {{"B", side, units, price(3)}});
                expect(copy.sender(fills[0]).text == next.text, "stop-limit lost its latest text");
            }
        }
    }
}

// Recorded on TradingView with other numbers: a group lowers the
// surviving orders together. Derived, not measured: use queue order,
// with the other exits on the filling lot last, to settle a tie.
void lower_in_order(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const auto other = opposite(side);
    const double level = price(6);
    const Leg limit{Price::Limit, level}, stop{Price::Stop, price(-5)};
    for (bool order_first : {false, true}) {
        auto m = holding(side, 15);
        add_lot(m, side, "J", 10);
        m.exit(member("X", reduce, 4), {"H"}, QuantityIntent::units(1), {limit});
        m.exit(member("Y", reduce, 4), {"H"}, QuantityIntent::units(8), {limit});
        const auto z = member("Z", reduce, 4);
        const auto size = QuantityIntent::units(order_first ? 5 : 3);
        if (!order_first) m.exit(z, {"J"}, size, {stop});
        m.order(member("O", reduce), other, order_first ? 3 : 5, {Price::Limit, level});
        m.exit(z, {"J"}, size, {limit, stop});
        const Trade x{"X", other, 1, level}, y{"Y", other, 3, level};
        const Trade o{"O", other, 2, level}, second{"Z", other, 2, level};
        const auto fills = m.point(level);
        if (order_first) expect_fills(fills, {x, o, second, y});
        else expect_fills(fills, {x, second, o, y});
    }
}

// Recorded on TradingView with other numbers: a group cuts the units
// but leaves the price ceiling. A jump above it refuses the whole rest.
void reduced_ceiling(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    auto m = empty_machine();
    m.start();
    m.order(member("A", reduce), side, 6, {Price::Stop, price(2)});
    auto b = member("B", reduce);
    b.highest = price(7) - 1;
    m.order(b, side, 10, {Price::Stop, price(5)});
    expect_fills(m.point(price(2)), {{"A", side, 6, price(2)}});
    expect(m.orders().at(0).steps == 4 && m.orders()[0].terms.highest == b.highest,
           "reduction lost the ceiling");
    expect_fills(m.jump(price(7)), {{"B", side, 0, price(7), true}});
    expect(std::abs(m.held()) == 6 && m.orders().empty(), "refusal left a trade or an order");
}

// The rule is recorded on TradingView: a refused order is gone, and its
// cancel group with it.
void refused_member(Side side) {
    auto m = empty_machine();
    m.start();
    auto a = member("A", cancel);
    a.highest = 99;
    const double later = side == Side::Buy ? 105 : 95;
    m.order(a, side, 3, {Price::Stop, 100});
    m.order(member("B", cancel), side, 5, {Price::Stop, later});
    expect_fills(m.jump(100), {{"A", side, 0, 100, true}});
    expect(m.orders().empty(), "refusal left a member of its cancel group working");
    expect(m.point(later).empty(), "a member of the refused group filled");
}

// Recorded on TradingView in December 2026 with other numbers:
// the better price restores five units on the stop but leaves the
// limit reduced. Derived: resume with a market leg due now.
void resume_group(Side side) {
    const auto price = [side](double gain) { return side == Side::Buy ? 100 + gain : 100 - gain; };
    const auto other = opposite(side);
    auto m = holding(side, 8);
    const auto h = m.lots().front().number;
    const auto j = add_lot(m, side, "J", 3);
    m.exit(member("X", reduce, 4), {"H"}, QuantityIntent::units(3), {{Price::Limit, price(6)}});
    m.exit(member("Y", reduce, 4), {"H"}, QuantityIntent::all(),
           {{Price::Trail, price(6), false, 4, 11}, {Price::Limit, price(15)}});
    expect_fills(m.point(price(6)), {{"X", other, 3, price(6)}});
    expect_fills(m.point(price(12)), {});
    expect_fills(m.point(price(11)), {});
    m.start();
    m.order(member("Z", reduce), other, 5, {Price::Stop, price(4)});
    m.exit({"C", "C", 4, 1, From::ThisPoint}, {"J"}, QuantityIntent::units(1),
           {{Price::Market, 0, false, 0, 12}});

    auto restored = empty_machine();
    restored.restore(m.snapshot());
    const auto resume = [&](Machine& machine) {
        const auto& y = machine.lots().at(0).exits.at(0);
        expect(y.terms.group == reduce && y.trail.best == price(12)
               && y.made == 5 && y.work.at(0).steps == 2 && y.work.at(1).steps == 5
               && std::abs(machine.held()) == 8 && std::abs(machine.projected()) == 7,
               "lost the remade trail or the pending market leg");
        const auto now = machine.this_point();
        expect_fills(now, {{"C", other, 1, price(11)}});
        expect_cut(now[0], j, 1);
        expect(machine.sender(now[0]).text == 12 && machine.next(price(11), 100) == price(8),
               "lost the market text or the best price");
        const auto trail = machine.point(price(8));
        expect_fills(trail, {{"Y", other, 5, price(8)}});
        expect_cut(trail[0], h, 5);
        expect(machine.sender(trail[0]).text == 11, "lost the trail text");
        expect_fills(machine.point(price(4)), {});
        expect(machine.lots().size() == 1 && machine.lots()[0].number == j
               && std::abs(machine.held()) == 2, "wrong lot after the reduced stop");
    };
    resume(m);
    resume(restored);
    expect(restored.state().tail == m.state().tail && restored.projected() == m.projected(),
           "resumed with different places or book");
}

struct Account : Money {
    Market market;
    double capital;
    double equity;
    double close = 0;
    double rate;
    double fee;
    double profit = 0, loss = 0;
    std::vector<Booked> lots;
    std::vector<Asked> questions;
    std::vector<Booked> postings;
    std::vector<Steps> waiting_at_fill;
    std::vector<Due> after_fill;

    Account(Market market, double capital, double rate = 1, double fee = 0)
        : market(market), capital(capital), equity(capital), rate(rate), fee(fee) {}

    // Ten significant digits, half up, never coarser than a whole unit.
    static double r(double value) {
        if (!value) return 0;
        const double places = 9 - std::floor(std::log10(std::abs(value)));
        const double scale = std::pow(10.0, std::max(0.0, places));
        return std::floor(value * scale + 0.5) / scale;
    }

    Allowed asked(const Asked& call) override {
        questions.push_back(call);
        const Steps direction = call.side == Side::Buy ? 1 : -1;
        const Steps along = direction * call.held;
        const Steps same = std::max<Steps>(0, along);
        const Steps against = std::max<Steps>(0, -along);
        const auto cost = [&](Steps steps) { return steps * market.step * close * rate; };
        Steps units = call.units;
        if (call.entry && r(cost(call.own + same)) > equity) units -= call.own;
        if (r(cost(std::abs(along + units))) > equity) return {0, true};
        const Steps opening = units - against;
        if (opening <= 0) return {units};
        const double highest = r(r((equity - cost(same)) / rate) / (opening * market.step));
        const double price = call.price.kind == Price::Market
            ? close + direction * market.slippage : call.price.level;
        if (price > highest) return {0, true};
        return {units, false, highest};
    }

    Due assess(double price, Steps waiting) {
        close = price;
        Steps held = 0;
        double open = 0;
        for (const auto& lot : lots) {
            held += std::abs(lot.steps);
            open += (price - lot.price) * (lot.steps * market.step);
        }
        equity = capital + (profit - loss) + open;
        const double missing = r(r(held * market.step * price * rate) - equity);
        const bool sent = held && missing > 0;
        if (sent) {
            const Steps whole = static_cast<Steps>(std::floor(missing / (price * rate) / market.step));
            const Steps one = static_cast<Steps>(std::round(1 / market.step));
            waiting = std::min(held, whole ? 4 * whole : one);
        }
        const Steps left = held - waiting;
        const double highest = left > 0 ? r(r(equity / rate) / (left * market.step))
                                        : std::numeric_limits<double>::infinity();
        return {waiting, highest, sent};
    }

    Due booked(const Booked& lot, Steps waiting) override {
        postings.push_back(lot);
        waiting_at_fill.push_back(waiting);
        Due due{waiting};
        const auto post = [&](Steps units, double result) {
            // Only the result and fee of this part are still to be booked.
            auto next = assess(lot.price, due.steps);
            next.sent |= due.sent;
            due = next;
            profit += std::max(0.0, result);
            loss += std::max(0.0, -result);
            loss += fee * (units * market.step);
        };
        if (lot.opened) {
            lots.push_back(lot);
            post(std::abs(lot.steps), 0);
        }
        for (const auto& cut : lot.taken) {
            auto it = std::find_if(lots.begin(), lots.end(),
                                   [&](const Booked& held) { return held.lot == cut.lot; });
            expect(it != lots.end(), "closed an unknown lot");
            const Steps steps = lot.steps > 0 ? cut.steps : -cut.steps;
            const double result = (lot.price - it->price) * (steps * market.step);
            it->steps -= steps;
            if (!it->steps) lots.erase(it);
            post(cut.steps, result);
        }
        after_fill.push_back(due);
        return due;
    }

    Due look(double price, Steps waiting) override {
        return assess(price, lots.empty() ? 0 : waiting);
    }
};

// Recorded on TradingView with other numbers: one fill spends two lots and opens a third.
void booked_lots(Side side) {
    const Steps direction = side == Side::Buy ? 1 : -1;
    Account money({1, 1, 1}, 2000);
    Machine m(money.market, lot_rank, &money);
    m.look(100);
    m.start();
    m.order({"A", "A", 2, 11}, side, 2);
    m.order({"B", "B", 2, 12}, side, 3);
    const auto first = m.jump(100);
    const double opening = 100 + direction;
    expect_fills(first, {{"A", side, 2, opening}, {"B", side, 3, opening}});
    std::vector<std::size_t> notes;
    for (const auto& posting : money.postings) notes.push_back(m.sender(posting).ref);
    m.start();
    m.order({"C", "C", 2, 13}, opposite(side), 9);
    const auto last = m.jump(104);
    const double price = 104 - direction;
    expect_fills(last, {{"C", opposite(side), 9, price}});
    for (auto i = notes.size(); i < money.postings.size(); ++i)
        notes.push_back(m.sender(money.postings[i]).ref);
    struct Expected {
        Ticket lot;
        Steps steps;
        double price;
        bool opened;
        std::size_t ref;
        Steps whole;
        std::vector<Taken> taken;
    };
    const std::vector<Expected> expected{
        {first[0].lot, 2 * direction, opening, true, 11, 2, {}},
        {first[1].lot, 3 * direction, opening, true, 12, 3, {}},
        {first[0].lot, 5 * direction, price, false, 13, 9, {{first[0].lot, 2}, {first[1].lot, 3}}},
        {last[0].lot, -4 * direction, price, true, 13, 9, {}},
    };
    expect(money.postings.size() == expected.size(), "wrong number of bookings");
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = money.postings[i];
        const auto& b = expected[i];
        expect(a.lot == b.lot && a.steps == b.steps && a.price == b.price
               && a.opened == b.opened && notes[i] == b.ref && a.whole == b.whole
               && a.taken.size() == b.taken.size(),
               "wrong booking at " + std::to_string(i));
        for (std::size_t j = 0; j < b.taken.size(); ++j)
            expect(a.taken[j].lot == b.taken[j].lot && a.taken[j].steps == b.taken[j].steps,
                   "wrong lot in close");
    }
}

// Five units fit at 10 but not at 11. Only the same member survives
// the refusal. Losing a cancel member also takes its neighbour out.
void refused_replacement(Side side) {
    for (const auto& group : {cancel, reduce}) {
        Account money({1, 1}, 50);
        Machine m(money.market, lot_rank, &money);
        m.look(10);
        m.start();
        const auto a = member("A", group);
        m.order(a, side, 2, {Price::Stop, 10});
        m.order(member("B", group), side, 1, {Price::Stop, 10});
        m.start();
        const Price stop{Price::Stop, 11};
        m.order(a, side, 5, stop);
        expect(m.orders().size() == 2 && m.orders()[0].steps == 2
               && m.orders()[0].price.level == 10, "refusal changed the same member");
        const auto gone = [&](const Machine& copy) {
            if (group == cancel) expect(copy.orders().empty(), "refusal left the cancel group");
            else expect(copy.orders().size() == 1 && copy.orders()[0].terms.key == "B",
                        "refusal left the wrong reduce member");
        };
        auto kind = m;
        kind.order(a, side, 5, {Price::Limit, 11});
        gone(kind);
        auto name = m;
        name.order(member("A", {group.kind, "N"}), side, 5, stop);
        gone(name);
        m.entry(member("A", group, 1), side, 5, 1, stop);
        gone(m);
    }
}

// Derived, not measured: a new request can replace, end or leave the old one.
void ask_again(Side side) {
    for (const Price old : {Price{}, Price{Price::Limit, 100}}) {
        for (Steps own : {4, 10, 11}) {
            Account money({1, 1, 1}, 1000);
            Machine m(money.market, lot_rank, &money);
            m.look(100);
            m.start();
            m.entry({"A", "A", 1, 1}, side, 2, 1, old);
            const auto before = m.orders().at(0);
            const auto book = m.projected();
            m.entry({"A", "A", 1, 2}, side, own + 0.5, 1);
            const auto& asked = money.questions.at(1);
            expect(asked.entry && asked.side == side && asked.own == own
                   && asked.units == own && !asked.held, "wrong entry question");
            if (own == 11) {
                expect(m.orders().empty() && m.projected() == book, "empty entry kept an order");
            } else if (own == 10 && side == Side::Buy) {
                // Ten fit at 100 but not at 101. Only an older market order stays.
                expect(m.projected() == book, "refusal played into the book");
                if (old.kind == Price::Market) {
                    const auto& kept = m.orders().at(0);
                    expect(kept.place == before.place && m.sender(kept).ref == 1 && kept.steps == 2
                           && kept.terms.highest == 500, "refusal changed the older order");
                } else expect(m.orders().empty(), "refusal kept a different kind of price");
            } else {
                const auto& placed = m.orders().at(0);
                expect(placed.steps == own && m.sender(placed).ref == 2
                       && placed.terms.highest == 1000.0 / own, "wrong accepted entry");
            }
        }
    }

    Account money({1, 1}, 1000);
    Machine m(money.market, lot_rank, &money);
    m.look(100);
    m.start();
    m.entry({"A", "A", 1, 1}, side, 6, 1);
    m.entry({"B", "B", 1, 2}, side, 5, 1, {Price::Limit, 100.5});
    expect(money.questions.at(1).price.level == (side == Side::Buy ? 100 : 101)
           && m.orders().size() == 1, "lot limit ran before the question or level rounding");
    m.order({"B", "B", 2, 3}, side, 6);
    expect_fills(m.jump(100), {{"A", side, 6, 100}, {"B", side, 6, 100}});
    m.start();
    m.cancel_all();
    const auto other = opposite(side);
    m.entry({"C", "C", 1, 4}, other, 11, 1);
    const auto& turn = money.questions.back();
    // The rule is recorded on TradingView.
    expect(turn.own == 11 && turn.units == 23 && turn.held == m.held()
           && m.orders().size() == 1 && !m.orders().front().margin
           && m.orders().back().steps == 12, "entry lost the part that closes");
    m.cancel_all();
    m.order({"D", "D", 2, 5}, other, 12);
    m.order({"D", "D", 2, 6}, other, 1);
    const auto& plain = money.questions.back();
    // The rule is recorded on TradingView.
    expect(!plain.entry && plain.own == 1 && plain.units == 1 && plain.held == m.held()
           && m.orders().size() == 1 && !m.orders().front().margin
           && m.sender(m.orders().back()).ref == 5 && std::isinf(*m.orders().back().terms.highest),
           "plain order left too much or lost the whole close");
    const auto count = money.questions.size();
    m.close({"C", "C", 3, 7}, {}, QuantityIntent::all());
    m.exit({"X", "X", 4, 8}, {}, QuantityIntent::all(), {{Price::Stop, 100}});
    expect(money.questions.size() == count, "asked about a close or an exit");
    // The rule is recorded on TradingView.
    expect_fills(m.jump(100), {{"D", other, 12, 100}});
}

Trade margin_trade(Side side, Steps steps, double price) {
    return {"", side, steps, price, steps == 0, true};
}

const Order& waiting_call(const Machine& m) {
    const auto& orders = m.orders();
    expect(std::count_if(orders.begin(), orders.end(), [](const Order& o) { return o.margin; })
           == 1, "expected one waiting margin call");
    return *std::find_if(orders.begin(), orders.end(), [](const Order& o) { return o.margin; });
}

// Recorded on TradingView: sizes in steps of 0.0001, prices in ticks of 0.01.
void orders_at_open() {
    const struct {
        double capital;
        int close, open;
        Steps first, second, sale, call, left;
        double fee;
        bool short_after_sale;
    } rows[] = {
        {1000006.26, 182514, 182513, 3287439, 3287439, 547906, 2191500, 3835472, 0, true},
        {985225.8067559999, 188000, 188016, 3144337, 3144337, 524056, 2098004, 3666614, 0, true},
        {998610.148192, 182552, 182551, 3282166, 3282166, 2188111, 4376096, 125, 0, false},
        {1000000, 182147, 182148, 3294042, 3294042, 2196028, 4392056, 0, 0, false},
        {995058.387993, 182552, 182551, 5450821, 0, 545082, 0, 4905739, 45, false},
    };
    for (const auto& row : rows) {
        Account money({0.0001, 0.01}, row.capital, 1, row.fee);
        Machine m(money.market, lot_rank, &money);
        const double price = row.open * money.market.tick;
        const auto units = [&](Steps n) { return n * money.market.step; };
        const auto sell = [&] { m.order({"Q", "Q", 2, 3}, Side::Sell, units(row.sale)); };
        m.look(row.close * money.market.tick);
        m.start();
        if (row.second) {
            m.entry({"A", "A", 1, 1}, Side::Buy, units(row.first), 2);
            m.entry({"B", "B", 1, 2}, Side::Buy, units(row.second), 2);
            sell();
        } else {
            sell();
            m.entry({"A", "A", 1, 1}, Side::Buy, units(row.first - row.sale), 2);
        }
        const auto fills = m.jump(price);
        const Trade first{"A", Side::Buy, row.first, price};
        const Trade sale{"Q", Side::Sell, row.sale, price};
        if (row.second)
            expect_fills(fills, {first, {"B", Side::Buy, row.second, price}, sale});
        else expect_fills(fills, {first, sale});
        expect_cut(fills.back(), fills.front().lot, row.sale);
        expect(!money.after_fill.at(0).sent && (!row.second || money.after_fill.at(1).sent)
               && money.after_fill.back().sent == row.short_after_sale,
               "wrong shortage after a fill at the open");
        m.look(price);
        const auto call = m.margin_call(price);
        if (row.call) expect_fills(call, {margin_trade(Side::Sell, row.call, price)});
        else expect_fills(call, {});
        expect(m.held() == row.left, "wrong holding after the opening orders");
    }
}

// The rule is recorded on TradingView (a margin call keeps its side and units); the prices here are our own.
// The close pays for 100. A second 60 leaves 20 short.
void opening_balance(Side side) {
    const auto other = opposite(side);
    const Steps direction = side == Side::Buy ? 1 : -1;
    // The call keeps the side and size it had at issue.
    // The call from the second lot has no number until collection.
    const struct { Steps against, call, left; bool second; } rows[] = {
        {0, 80, 40, true}, {10, 40, 70, true}, {25, 80, 15, true},
        {35, 80, 5, true}, {45, 75, 0, true}, {60, 60, 0, true},
        {75, 45, 0, true}, {110, 80, 40, true}, {90, 0, -30, false},
    };
    for (const auto& row : rows) {
        Account money({1, 1}, 10000);
        Machine m(money.market, lot_rank, &money);
        m.look(100);
        m.start();
        m.entry({"A", "A", 1, 1}, side, 60, 2);
        if (row.second) m.entry({"B", "B", 1, 2}, side, 60, 2);
        if (row.against)
            m.order({"Q", "Q", 2, 3}, other, row.against,
                    other == Side::Buy ? Price{Price::Limit, 110} : Price{});
        const Trade a{"A", side, 60, 100}, b{"B", side, 60, 100};
        const Trade q{"Q", other, row.against, 100};
        if (row.against == 110) expect(m.orders().size() == 2, "oversized order placed");
        const auto fills = m.jump(100);
        if (!row.second) expect_fills(fills, {a, q});
        else if (row.against && row.against <= 100) expect_fills(fills, {a, b, q});
        else expect_fills(fills, {a, b});
        if (row.second) {
            expect(money.after_fill.at(1).sent && money.after_fill[1].steps == 80,
                   "second lot did not send 80");
            if (fills.size() == 3)
                expect(money.waiting_at_fill.at(2) == 80, "sale lost the waiting steps");
            expect(waiting_call(m).steps == (row.against == 10 ? 40 : 80),
                   "wrong size before the call's turn");
        }
        const auto call = m.margin_call(100);
        if (row.call) expect_fills(call, {margin_trade(other, row.call, 100)});
        else expect_fills(call, {});
        expect(m.held() == direction * row.left, "wrong balance after the call");
    }
}

// The rule is recorded on TradingView; the prices here are our own.
// The first fee leaves 2360 for 76 units costing 2432. The second
// fill calls for eight, but the limit turns the position before the look.
void call_after_turn_at_halt(Side side) {
    const auto other = opposite(side);
    Account money({1, 1}, 2560, 1, 5);
    Machine m(money.market, lot_rank, &money);
    m.look(32);
    m.start();
    m.order({"first", "first"}, side, 40);
    m.order({"second", "second"}, side, 36);
    m.order({"across", "across"}, other, 79, {Price::Limit, 32});
    const auto fills = m.jump(32);
    expect_fills(fills, {{"first", side, 40, 32}, {"second", side, 36, 32},
                         {"across", other, 79, 32}});
    expect(waiting_call(m).steps == 8 && fills.back().opened == 3,
           "expected a shortage before the limit turned the position");
    m.look(32);
    const auto call = m.margin_call(32);
    expect_fills(call, {margin_trade(side, 3, 32)});
    expect_cut(call.front(), fills.back().lot, 3);
    expect(m.held() == 0, "the call did not close the lot at the halt");
}

// Derived, not measured: at half margin a fee of 2 leaves 200 missing.
Machine full_account(Account& money, Side side) {
    Machine m(money.market, lot_rank, &money);
    m.look(100);
    m.start();
    m.entry({"N", "N", 1, 1}, side, 100, 1);
    expect_fills(m.jump(100), {{"N", side, 100, 100}});
    expect(m.orders().empty(), "opening fee counted before booking");
    m.look(100);
    expect(waiting_call(m).steps == 16 && waiting_call(m).terms.highest == 114.2857143,
           "wrong call after the fee");
    return m;
}

// The issuing look leaves 84 units
// against 4800 of equity. Recovery alone does not send a new call.
void issued_call_ceiling(Side side) {
    Account money({1, 1}, 5000, 0.5, 2);
    auto m = full_account(money, side);
    const auto issued = waiting_call(m);
    const auto count = m.state().margin_calls;
    expect(!issued.terms.lot_id.empty(), "issuing look did not number the call");
    m.look(side == Side::Buy ? 110 : 90);
    const auto& kept = waiting_call(m);
    expect(kept.place == issued.place && kept.terms.lot_id == issued.terms.lot_id
           && m.state().margin_calls == count && kept.steps == 16,
           "solvent look replaced or resized the issued call");
    expect(kept.terms.highest == issued.terms.highest, "solvent look repriced the issued call");
}

// Recorded on TradingView: cancel all, close all, then the call opens a lot.
// Derived, not measured: the sizes and prices.
void call_after_close(Side side) {
    Account money({1, 1}, 5000, 0.5, 2);
    auto m = full_account(money, side);
    m.start();
    m.cancel_all();
    m.close({"C", "C", 3, 2}, {}, QuantityIntent::all());
    expect_fills(m.margin_call(100), {});
    expect(!m.projected(), "the close did not spend the book");
    m.look(100);
    expect(m.projected() == m.held(), "sending a call did not restore the book");
    const auto other = opposite(side);
    const auto fills = m.jump(101);
    expect_fills(fills, {{"C", other, 100, 101}, margin_trade(other, 16, 101)});
    expect(fills[1].opened == 16 && money.postings.back().opened
           && money.postings.back().lot == fills[1].lot && money.waiting_at_fill.at(1) == 0,
           "the round did not own the call before the close");
}

// Recorded on TradingView: buys first, then the older order of a side.
// Derived, not measured: the sizes and prices.
void market_turns(Side side) {
    Account money({1, 1}, 5000, 0.5, 2);
    auto m = full_account(money, side);
    const double price = side == Side::Buy ? 110 : 90;
    m.look(price);
    m.start();
    const auto other = opposite(side);
    m.order({"A", "A", 2, 2}, side, 2);
    m.order({"B", "B", 2, 3}, other, 5);
    const Trade a{"A", side, 2, price}, b{"B", other, 5, price};
    const auto call = margin_trade(other, 16, price);
    const auto fills = m.jump(price);
    if (side == Side::Buy) expect_fills(fills, {a, call, b});
    else expect_fills(fills, {call, b, a});
    expect(std::abs(m.held()) == 81, "wrong balance after three market orders");
}

// Derived, not measured: neither a move nor a solvent look replaces the call.
void waiting_between_points(Side side) {
    Account money({1, 1}, 5000, 0.5, 2);
    auto m = full_account(money, side);
    const auto old = waiting_call(m);
    const double better = side == Side::Buy ? 110 : 90;
    expect_fills(m.point(better), {});
    expect(waiting_call(m).terms.highest == old.terms.highest, "move repriced the call");
    m.look(better);
    const auto& kept = waiting_call(m);
    // The ceiling uses the equity that sent the call.
    expect(kept.steps == 16 && kept.place == old.place && kept.terms.highest == old.terms.highest,
           "covered look changed the issued call");
    m.start();
    m.close({"C", "C", 3, 2, From::ThisPoint}, {}, QuantityIntent::all());
    expect_fills(m.this_point(), {{"C", opposite(side), 100, better}});
    expect(waiting_call(m).steps == 16, "close removed the call");
    m.look(better);
    expect(m.orders().empty(), "flat look left a call");
    expect_fills(m.margin_call(better), {});
}

// The rule is recorded on TradingView (a margin call keeps its side and units); the prices here are our own.
// Restore the account separately and turn the position before the call trades.
void resume_call(Side side) {
    Account money({1, 1}, 5000, 0.5, 2);
    auto m = full_account(money, side);
    auto saved = money;
    Machine restored(saved.market, lot_rank, &saved);
    restored.restore(m.snapshot());
    m.cancel_all();
    expect_fills(m.margin_call(100), {});
    // The rule is recorded on TradingView.
    expect(m.orders().empty(), "cancel all kept the original account's call");
    restored.start();
    restored.cancel("");
    expect(waiting_call(restored).steps == 16
           && waiting_call(restored).terms.highest == 114.2857143,
           "lost the saved call or cancelled it by name");
    const auto other = opposite(side);
    restored.order({"T", "T", 2, 2}, other, 107);
    expect_fills(restored.point(100), {{"T", other, 107, 100}});
    expect_fills(restored.margin_call(100), {margin_trade(other, 16, 100)});
    const Steps held = other == Side::Buy ? 23 : -23;
    expect(restored.held() == held && saved.waiting_at_fill.back() == 0
           && saved.lots.size() == 2 && saved.lots[0].steps + saved.lots[1].steps == held
           && money.lots.size() == 1, "restored the wrong account");
}

// Recorded on TradingView: the old call keeps its price test beside a stop.
// Derived, not measured: the fee, prices and sizes in this example.
void call_beside_stop(Side side) {
    const auto other = opposite(side);
    const struct { Side holding; double open; Steps old, next; } rows[] = {
        {Side::Buy, 108, 0, 56}, {Side::Buy, 102, 8, 24}, {Side::Sell, 98, 8, 8},
    };
    for (const auto& row : rows) {
        if (row.holding != side) continue;
        Account money({1, 1}, 10000, 1, 2);
        Machine m(money.market, lot_rank, &money);
        m.look(100);
        m.start();
        m.entry({"N", "N", 1, 1}, side, 100, 1);
        m.order({"S", "S", 2, 2}, side, 12, {Price::Stop, side == Side::Buy ? 101.0 : 99.0});
        expect_fills(m.jump(100), {{"N", side, 100, 100}});
        m.look(100);
        const auto old = waiting_call(m);
        expect(old.steps == 8 && old.terms.highest == 106.5217391, "wrong old price test");
        const auto fills = m.jump(row.open);
        const auto call = margin_trade(other, row.old, row.open);
        const Trade stop{"S", side, 12, row.open};
        if (side == Side::Buy) expect_fills(fills, {stop, call});
        else expect_fills(fills, {call, stop});
        expect(fills[side == Side::Buy ? 1 : 0].terms.highest == old.terms.highest
               && money.waiting_at_fill.at(1) == 0,
               "first fill saw or changed the call in the round");
        if (side == Side::Buy && row.old)
            expect(money.waiting_at_fill.at(2) == 52, "old call displaced the stop's call");
        m.look(row.open);
        expect_fills(m.margin_call(row.open), {margin_trade(other, row.next, row.open)});
        expect(std::abs(m.held()) == 112 - row.old - row.next, "wrong holding after the stop");
    }
}

// Recorded on TradingView: a close can send another call before the old
// one trades. A passed limit on the lot comes after the old call instead.
// Derived, not measured: four units short, at half margin.
void call_beside_reduction(Side side) {
    const auto other = opposite(side);
    for (Steps size : {8, 5, 2}) {
        for (bool close : {true, false}) {
            Account money({1, 1}, 5000, 0.5, 2);
            auto m = full_account(money, side);
            m.start();
            m.cancel_all();
            if (close) m.close({"K", "K", 3, 2}, {}, QuantityIntent::units(size));
            else m.order({"M", "M", 2, 2}, other, size);
            expect_fills(m.margin_call(100), {});
            m.look(100);
            const auto fills = m.jump(100);
            const auto old = margin_trade(other, 16, 100);
            if (!close && size == 2) expect_fills(fills, {old});
            else expect_fills(fills, {{close ? "K" : "M", other, size, 100}, old});
            expect(fills.back().terms.highest == 114.2857143, "a reduction repriced the old call");
            m.look(100);
            if (close && size == 2) {
                expect(money.waiting_at_fill.at(2) == 8, "lost the shortage after the close");
                expect_fills(m.margin_call(100), {margin_trade(other, 8, 100)});
            } else expect_fills(m.margin_call(100), {});
        }
    }
    Account money({1, 1}, 5000, 0.5, 2);
    auto m = full_account(money, side);
    m.start();
    m.cancel_all();
    m.exit({"X", "X", 4, 3}, {}, QuantityIntent::units(2), passed_limit(side));
    m.look(100);
    expect_fills(m.jump(100), {margin_trade(other, 16, 100), {"X", other, 2, 100}});
    m.look(100);
    expect_fills(m.margin_call(100), {});
}

// "All exits fall asleep." "A look after a lot alone does none of this:
// what fills later in the same round still meets the old book."
void recovered_call_sleeps_exits(Side side) {
    Account money({1, 1}, 500, 0.5);
    Machine m(money.market, lot_rank, &money);
    m.look(100);
    m.start();
    m.order({"A", "A"}, side, 6);
    m.order({"B", "B"}, side, 5);
    const auto limit = side == Side::Buy ? 140.0 : 60.0;
    const auto protect = [&] {
        m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, limit}});
    };
    protect();
    expect_fills(m.jump(100), {{"A", side, 6, 100}, {"B", side, 5, 100}});
    const auto place = waiting_call(m).place;
    const auto asleep = [&](std::size_t i) { return m.lots().at(i).exits.at(0).asleep; };
    expect(!asleep(0) && !asleep(1) && !m.state().margin_calls, "booking issued the call");
    const auto recovered = side == Side::Buy ? 120.0 : 80.0;
    m.look(recovered);
    expect(waiting_call(m).place == place && m.state().margin_calls == 1
           && asleep(0) && asleep(1), "first issue left an exit awake after recovery");
    protect();
    m.look(recovered);
    expect(!asleep(0) && !asleep(1) && m.state().margin_calls == 1,
           "a carried order put the renewed exits to sleep again");
}

// Derived, not measured: a fill sends 20 while both stops are working.
// A point that sends the same 20 puts both to sleep, even on a repeat.
void call_and_stops(Side side) {
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 99 : 101;
    for (bool at_point : {false, true}) {
        Account money({1, 1}, 10000);
        Machine m(money.market, lot_rank, &money);
        m.look(100);
        m.start();
        m.order({"A", "A", 2, 1}, side, 60);
        m.order({"B", "B", 2, 2}, side, 45);
        m.exit({"X", "X", 4, 3}, {"A"}, QuantityIntent::all(), {{Price::Stop, stop}});
        m.exit({"Y", "Y", 4, 4}, {"B"}, QuantityIntent::all(), {{Price::Stop, stop}});
        const auto opens = m.jump(100);
        expect_fills(opens, {{"A", side, 60, 100}, {"B", side, 45, 100}});
        const auto first = waiting_call(m);
        expect(first.steps == 20 && !m.lots()[0].exits.at(0).asleep
               && !m.lots()[1].exits.at(0).asleep, "fill put an exit to sleep");
        if (at_point) {
            m.look(100);
            expect(waiting_call(m).place > first.place && m.lots()[0].exits[0].asleep
                   && m.lots()[1].exits[0].asleep, "same shortage did not send a new call");
            const auto fills = m.margin_call(stop);
            expect_fills(fills, {margin_trade(other, 20, stop), {"X", other, 40, stop}});
            expect_cut(fills[0], opens[0].lot, 20);
            expect_cut(fills[1], opens[0].lot, 40);
            expect(m.lots().size() == 1 && m.lots()[0].number == opens[1].lot
                   && m.lots()[0].exits.at(0).asleep, "uncut lot woke up");
            expect(m.sender(money.postings.at(2)).ref == m.sender(fills[0]).ref
                   && m.sender(money.postings.at(3)).ref == 3 && money.postings[3].price == stop,
                   "missing margin or exit booking");
            expect_fills(m.point(stop), {});
        } else {
            expect_fills(m.margin_call(100), {margin_trade(other, 20, 100)});
            // The exits of untouched lots stay asleep.
            expect(m.lots().at(1).exits.at(0).asleep, "untouched exit woke on collection");
            expect_fills(m.point(stop), {{"X", other, 40, stop}});
            expect(m.lots().at(0).exits.at(0).asleep, "the untouched stop woke up");
        }
    }
}

// Rebuild exits on cut lots so a reached price trades in this round.
// The exits on other lots stay asleep.
void renewed_claim(Side side) {
    const auto other = opposite(side);
    const double stop = side == Side::Buy ? 99 : 101;
    Account money({1, 1}, 10000);
    Machine m(money.market, lot_rank, &money);
    m.look(100);
    m.start();
    m.order({"A", "A", 2, 1}, side, 60);
    m.order({"B", "B", 2, 2}, side, 45);
    m.exit({"X", "X", 4, 3}, {"A"}, QuantityIntent::units(5), {{Price::Stop, stop}});
    m.exit({"Y", "Y", 4, 4}, {"B"}, QuantityIntent::all(), {{Price::Stop, stop}});
    expect_fills(m.jump(100), {{"A", side, 60, 100}, {"B", side, 45, 100}});
    const auto fills = m.margin_call(stop);
    expect_fills(fills, {margin_trade(other, 20, stop), {"X", other, 5, stop}});
    expect_fills(m.point(stop), {});
    expect(m.lots().at(1).exits.at(0).asleep, "the call woke the uncut lot");
    expect(m.held() == (side == Side::Buy ? 80 : -80), "unexpected second cut");
}

// Derived, not measured: the call's slipped price exceeds its ceiling.
void refused_margin(Side side) {
    Account money({1, 1, 2}, 10000);
    Machine m(money.market, lot_rank, &money);
    m.look(100);
    m.start();
    m.order({"A", "A", 2, 1}, side, 60, {Price::Limit, 100});
    m.order({"B", "B", 2, 2}, side, 45, {Price::Limit, 100});
    expect_fills(m.jump(100), {{"A", side, 60, 100}, {"B", side, 45, 100}});
    m.start();
    m.exit({"X", "X", 4, 3}, {}, QuantityIntent::all(), {{Price::Stop, 100}});
    m.look(100);
    expect(waiting_call(m).terms.highest == 117.6470588, "wrong ceiling for 85");
    expect_fills(m.margin_call(side == Side::Buy ? 120 : 116),
                 {margin_trade(opposite(side), 0, 118)});
    expect(m.orders().empty() && m.held() == m.projected() && money.postings.size() == 2
           && m.lots()[0].exits[0].asleep && m.lots()[1].exits[0].asleep,
           "refusal booked a trade, played the call or woke an exit");
    expect_fills(m.point(100), {});
}

template<class Run>
void expect_invalid(const std::string& name, Run run) {
    try {
        run();
    } catch (const std::invalid_argument& error) {
        const std::string text = error.what();
        const auto got = text.find(", got ");
        expect(text.find("order machine: " + name + " must be ") == 0
               && got != std::string::npos && got + 6 < text.size(),
               "wrong error for " + name + ": " + text);
        return;
    }
    throw std::runtime_error("accepted invalid " + name);
}

void missing_exit_levels() {
    // A native host can supply a grid without a script.
    struct Grid : Money {
        Allowed asked(const Asked& request) override { return {request.units}; }
        Due booked(const Booked&, Steps) override { return {}; }
        Due look(double, Steps) override { return {}; }
        ExitLevel exit_level() const override {
            return [](double, PriceSteps, Price price, Side) {
                expect(!std::isnan(price.level), "missing price reached the grid");
                return price.level;
            };
        }
    } grid;
    const double none = std::numeric_limits<double>::quiet_NaN();
    const auto check = [&](const char* name, std::vector<Leg> legs, Price::Kind kind,
                           double open, double price, std::size_t text) {
        Machine m({1, 1, 1}, lot_rank, &grid);
        m.start();
        m.order({"lot", "lot"}, Side::Buy, 1);
        const auto exit = [&] { m.exit({"out", "out"}, {"lot"}, QuantityIntent::all(), legs); };
        exit();
        m.restore(m.snapshot());
        const auto births = m.jump(10);
        expect(!births.empty() && births.front().opened == 1, "NOT COMPARED: expected one opening");
        if (kind == Price::Market) {
            // Recorded on TradingView (2026-12-15): the missing limit
            // takes the first open with slippage and its own comment.
            expect(births.size() == 2 && births.back().price_order.kind == kind
                   && births.back().price == price && m.sender(births.back()).text == text, name);
            return;
        }
        expect(births.size() == 1 && m.held() == 1, name);
        m.start();
        exit();
        const auto fills = m.jump(open);
        expect(fills.size() == 1 && fills.front().price_order.kind == kind
               && fills.front().price == price && m.sender(fills.front()).text == text, name);
    };
    // Recorded on TradingView (2026-12-15): a limit without a level
    // trades at the open even when a stop is already crossed.
    check("unpriced limit", {{Price::Stop, 11, false, 0, 2}, {Price::Limit, none, true, 0, 1}},
          Price::Market, 10, 9, 1);
    // Recorded on TradingView (2026-12-15): a stop without a level
    // never trades and leaves a finite limit working.
    check("unpriced stop", {{Price::Stop, none, true}, {Price::Limit, 12, false, 0, 1}},
          Price::Limit, 12, 12, 1);
    // Recorded on TradingView (2026-12-15): a trail without a start
    // never runs; the fixed stop alone can trade.
    check("unpriced start", {{Price::Trail, none, true}, {Price::Stop, 9, false, 0, 2}},
          Price::Stop, 8, 7, 2);
    // Recorded on TradingView (2026-12-15): a finite limit supplies
    // the price when the profit distance has no level.
    check("priced term", {{Price::Limit, none, true}, {Price::Limit, 12, false, 0, 1}},
          Price::Limit, 12, 12, 1);

    // Derived from the list order of exits; no TradingView reading of two such exits
    const auto all = QuantityIntent::all();
    const auto reserve_first = [&](Steps size, QuantityIntent claim) {
        Machine m({1, 1}, lot_rank, &grid);
        add_lot(m, Side::Buy, "lot", size);
        m.exit({"A", "A"}, {"lot"}, claim, {});
        return m;
    };
    const auto profit = [&](Machine& m) {
        m.exit({"B", "B"}, {"lot"}, all, {{Price::Limit, none, true}});
    };
    auto full = reserve_first(1, all);
    auto closing = full;
    profit(full);
    expect_fills(full.jump(100), {});
    expect(full.held() == 1, "an unpriced profit took the first claim");

    auto half = reserve_first(2, QuantityIntent::fraction(1, 2));
    profit(half);
    const auto rest = half.jump(100);
    expect_fills(rest, {{"B", Side::Sell, 1, 100}});
    expect(rest.front().price_order.kind == Price::Market && half.held() == 1,
           "the remaining unit did not trade at the open");

    closing.close({"C", "C"}, {"lot"}, all, true);
    expect_fills(closing.jump(100), {{"C", Side::Sell, 1, 100}});
}

// Derived from the locked text: an infinite distance gives no level; no TradingView reading
void infinite_distances(Side side) {
    pineforge::order_machine::Machine broker({1, 1, 1}, lot_rank);
    const int d = side == Side::Buy ? 1 : -1;
    broker.start();
    broker.place(broker.quote({"lot", "lot"}, side, 1, {}));
    const auto opening = broker.jump(100);
    expect_fills(opening, {{"lot", side, 1, 100.0 + d}});
    broker.start();
    const auto lot = opening.front().lot;
    const auto all = QuantityIntent::all();
    const double inf = std::numeric_limits<double>::infinity();
    for (double distance : {inf, -inf}) {
        auto loss = broker;
        loss.protect({{"loss", "loss"}, {"lot"}, all, {{Price::Stop, distance, true}}}, {{lot, 0}});
        expect_fills(loss.jump(100 - d * 50), {});
        expect(loss.held() == d && loss.lots().front().exits.at(0).work.empty(),
               "an infinite loss made a working stop");

        auto profit = broker;
        profit.protect({{"profit", "profit"}, {"lot"}, all, {{Price::Limit, distance, true}}}, {{lot, 0}});
        const auto fills = profit.jump(100);
        expect_fills(fills, {{"profit", opposite(side), 1, 100.0 - d}});
        expect(fills.front().price_order.kind == Price::Market && !profit.held(),
               "an infinite profit did not close at the next open");
    }
}

void caller_values() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    expect_invalid("Market::step", [=] { Machine({inf, 1}, lot_rank); });
    expect_invalid("Market::tick", [] { Machine({1, 0}, lot_rank); });
    expect_invalid("Market::slippage", [] { Machine({1, 0.25, 0.3}, lot_rank); });
    expect_invalid("Market::through", [] { Machine({1, 0.25, 0, 0.4}, lot_rank); });
    expect_invalid("Market::unit", [] { Machine({1, 1, 0, 0, 2}, lot_rank); });
    expect_invalid("Rank", [] { Machine({1, 1}, {}); });

    auto m = holding(Side::Buy, 2);
    const Call call{"rest", "rest"};
    const auto all = QuantityIntent::all();
    m.order(call, Side::Sell, 1, {Price::Stop, 95});
    m.exit(call, {}, all, {{Price::Limit, 105}});
    const auto snapshot = [&] {
        const auto& s = m.state();
        const auto& lot = s.lots.at(0);
        const auto& exit = lot.exits.at(0);
        const auto& order = s.orders.at(0);
        const auto& book = s.book.at(0);
        const auto& cover = s.cover.at(0);
        return std::make_tuple(s.here, s.tail, s.seen, s.seen_at, s.lots.size(), lot.number, lot.steps,
            lot.exits.size(), exit.asleep, exit.work.at(0).steps, exit.work.at(0).level,
            s.orders.size(), order.terms.key, order.place, order.steps, order.price.level,
            s.book.size(), book.id, book.lot, book.steps, s.cover.size(), cover.terms.key,
            cover.waiting, cover.legs.size(), cover.legs.at(0).level);
    };
    const auto before = snapshot();
    const auto reject = [&](const std::string& name, auto run) {
        expect_invalid(name, run);
        expect(snapshot() == before, "rejecting " + name + " changed the machine");
    };
    reject("units", [&] { m.entry(call, Side::Buy, -1, 2); });
    reject("units", [&] { m.order(call, Side::Sell, inf); });
    reject("Price::level", [&] { m.entry(call, Side::Buy, 1, 2, {Price::Stop, nan}); });
    reject("Price::level", [&] { m.order(call, Side::Sell, 1, {Price::Limit, inf}); });
    reject("Price::level", [&] { m.order(call, Side::Sell, 1, {Price::StopLimit, nan, 1}); });
    reject("Price::limit", [&] { m.order(call, Side::Sell, 1, {Price::StopLimit, 1, nan}); });
    reject("Price::kind", [&] { m.order(call, Side::Sell, 1, {Price::Trail}); });
    auto capped = call;
    capped.highest = nan;
    reject("Call::highest", [&] { m.entry(capped, Side::Buy, 1, 2); });
    reject("Call::highest", [&] { m.order(capped, Side::Sell, 1); });
    reject("Call::highest", [&] { m.close(capped, {}, all); });
    reject("Call::highest", [&] { m.exit(capped, {}, all, {}); });
    reject("QuantityIntent::units()", [&] { m.close(call, {}, QuantityIntent::units(-1)); });
    reject("QuantityIntent::units()", [&] { m.exit(call, {}, QuantityIntent::units(nan), {}); });
    reject("Leg::level", [&] { m.exit(call, {}, all, {{Price::Limit, inf}}); });
    reject("Leg::level", [&] { m.exit(call, {}, all, {{Price::Limit, 1}, {Price::Stop, nan}}); });
    reject("Leg::level", [&] { m.exit(call, {}, all, {{Price::Trail, nan}}); });
    reject("Leg::offset", [&] { m.exit(call, {}, all, {{Price::Trail, 1, false, -1}}); });
    reject("Leg::kind", [&] { m.exit(call, {}, all, {{Price::StopLimit}}); });

    reject("price", [&] { m.jump(nan); });
    reject("price", [&] { m.point(inf); });
    reject("price", [&] { m.look(nan); });
    reject("price", [&] { m.margin_call(-inf); });
    reject("from", [&] { m.next(nan, 1); });
    reject("to", [&] { m.next(1, inf); });

    struct Replies final : Money {
        Allowed allowed{1};
        Due due;
        Allowed asked(const Asked&) override { return allowed; }
        Due booked(const Booked&, Steps) override { return due; }
        Due look(double, Steps) override { return due; }
    } money;
    Machine desk({1, 1}, lot_rank, &money);
    money.allowed = {-1};
    expect_invalid("Allowed::units", [&] { desk.order(call, Side::Buy, 1); });
    money.allowed = {1, false, nan};
    expect_invalid("Allowed::highest", [&] { desk.order(call, Side::Buy, 1); });
    money.allowed = {1};
    const auto bad_due = [&](const char* name, Due due) {
        money.due = due;
        expect_invalid(name, [&] { desk.look(1); });
        auto opening = desk;
        opening.order(call, Side::Buy, 1);
        expect_invalid(name, [&] { opening.jump(1); });
    };
    bad_due("Due::steps", {-1});
    bad_due("Due::highest", {1, nan});
}

// Derived from the rule; the old value had no TradingView reading.
void fill_across_lots(Side side) {
    auto m = holding(side, 2);
    add_lot(m, side, "B", 3);
    m.order({"C", "C"}, opposite(side), 4);
    const auto place = m.orders().at(0).place;
    const auto fills = m.jump(100);
    expect_fills(fills, {{"C", opposite(side), 4, 100}});
    const auto& fill = fills.front();
    expect(fill.taken.size() == 2 && fill.taken[0].steps == 2 && fill.taken[1].steps == 2,
           "the order did not spend both lots");
    expect(fill.place == place && fill.left == 0 && fill.price_order.kind == Price::Market,
           "the rest of the lot is not a working part of the order");
}

// Derived from the rule; the old value had no TradingView reading.
void armed_fill(Side side) {
    auto m = empty_machine();
    const double stop = side == Side::Buy ? 106 : 94;
    const double limit = side == Side::Buy ? 104 : 96;
    m.order({"A", "A"}, side, 3, {Price::StopLimit, stop, limit});
    expect_fills(m.point(stop), {});
    const auto place = m.orders().at(0).place;
    const auto fills = m.jump(100);
    expect_fills(fills, {{"A", side, 3, 100}});
    const auto& fill = fills.front();
    expect(fill.place == place && fill.left == 0 && fill.price_order.kind == Price::Limit
           && fill.price_order.level == limit, "fill lost the armed limit");
}

// Derived from the rule; the old value had no TradingView reading.
void exit_fill_places(Side side) {
    auto m = holding(side, 3);
    const double limit = side == Side::Buy ? 107 : 93;
    const double stop = side == Side::Buy ? 96 : 104;
    m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, limit}, {Price::Stop, stop}});
    const auto& work = m.lots().at(0).exits.at(0).work;
    const auto leg = [&](double price) {
        auto copy = m;
        const auto fills = copy.point(price);
        expect_fills(fills, {{"X", opposite(side), 3, price}});
        const auto& fill = fills.front();
        expect(fill.place == work.at(fill.leg).place && fill.left == 0
               && fill.price_order.kind == work.at(fill.leg).kind && fill.price_order.level == price,
               "fill lost the working leg");
        return fill.place;
    };
    expect(leg(limit) != leg(stop), "both legs reported the same place");
}

// Derived from the rule; the old value had no TradingView reading.
void margin_fill_place(Side side) {
    Account money({1, 1}, 5000, 0.5, 2);
    auto m = full_account(money, side);
    const auto place = waiting_call(m).place;
    auto refused = m;
    const auto check = [&](const std::vector<Fill>& fills, Steps steps, double price) {
        expect_fills(fills, {margin_trade(opposite(side), steps, price)});
        const auto& fill = fills.front();
        expect(fill.place == place && fill.left == 0 && fill.price_order.kind == Price::Market,
               "wrong order on the margin fill");
    };
    check(refused.margin_call(120), 0, 120);
    check(m.jump(100), 16, 100);
}

using What = Outcome::What;
using Why = Outcome::Why;

void expect_outcomes(const std::vector<Outcome>& actual, std::initializer_list<Outcome> expected) {
    if (actual.size() != expected.size())
        invalid(std::to_string(expected.size()) + " outcomes", std::to_string(actual.size()));
    auto got = actual.begin();
    for (const auto& want : expected) {
        if (got->key != want.key) invalid(want.key, got->key);
        expect(got->what == want.what, "wrong outcome for " + want.key);
        expect(got->place == want.place, "wrong standing place for " + want.key);
        expect(got->before == want.before, "wrong earlier place for " + want.key);
        expect(got->why == want.why, "wrong reason for " + want.key);
        expect(got->here == want.here, "wrong chart price for " + want.key);
        ++got;
    }
}

// Derived from the rule; the old value had no TradingView reading.
void placed_call(Side side) {
    auto m = empty_machine();
    m.point(42.25);
    m.start();
    const auto result = m.entry({"A", "A"}, side, 2, 1);
    expect_outcomes(result, {{What::Placed, "A", m.orders().at(0).place, 0, Why::None, 42.25}});
}

// Derived from the rule; the old value had no TradingView reading.
void replaced_call(Side side) {
    auto m = holding(side, 2);
    m.order({"A", "A"}, side, 3, {Price::Stop, 105});
    const auto before = m.orders().at(0).place;
    const auto result = m.order({"A", "A"}, side, 3, {Price::Stop, 106});
    const auto place = m.orders().at(0).place;
    expect(place > before, "replacement kept its place");
    expect_outcomes(result, {{What::Replaced, "A", place, before, Why::None, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void corrected_in_place(Side side) {
    auto m = holding(side, 5);
    m.close({"C", "C"}, {}, QuantityIntent::units(2));
    const auto place = m.orders().at(0).place;
    expect_outcomes(m.close({"C", "C"}, {}, QuantityIntent::units(2)),
                    {{What::Corrected, "C", place, place, Why::None, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void corrected_units(Side side) {
    auto m = empty_machine();
    m.order({"A", "A"}, side, 2);
    const auto before = m.orders().at(0).place;
    const auto result = m.order({"A", "A"}, side, 3);
    const auto place = m.orders().at(0).place;
    expect(place > before, "new units did not move the order");
    expect_outcomes(result, {{What::Corrected, "A", place, before}});
}

// Derived from the rule; the old value had no TradingView reading.
void kept_call(Side side) {
    auto m = empty_machine();
    const Price limit{Price::Limit, 12};
    m.order({"A", "A"}, side, 2, limit);
    const auto place = m.orders().at(0).place;
    m.start();
    expect_outcomes(m.order({"A", "A"}, side, 2, limit), {{What::Kept, "A", place, place}});
}

// "The same order as the one that stands there (function, group, prices, units):
// it keeps its place and only takes the new comment, whichever bar it was called on."
void equal_amend_keeps_priority(Side side) {
    pineforge::order_machine::Machine broker({1, 1}, lot_rank);
    const Price limit{Price::Limit, 12};
    const auto first = broker.place(broker.quote({"A", "A"}, side, 2, limit)).at(0).place;
    const auto second = broker.place(broker.quote({"B", "B"}, side, 1, limit)).at(0).place;
    const auto tail = broker.state().tail;
    const auto reply = broker.amend(first, broker.quote({"A", "A"}, side, 2, limit, {}, first));
    expect_outcomes(reply, {{What::Kept, "A", first, first}});
    const auto& front = broker.orders().at(0);
    expect(first && first < second && front.place == first && broker.state().tail == tail
           && front.price.kind == limit.kind && front.price.level == limit.level,
           "equal amendment moved or repriced the first limit");
    const auto fills = broker.jump(limit.level);
    expect_fills(fills, {{"A", side, 2, 12}, {"B", side, 1, 12}});
    expect(fills[0].place == first && fills[1].place == second, "lost priority at the tie");
}

// Derived from the rule; the old value had no TradingView reading.
void cancelled_call(Side side) {
    auto m = holding(side, 3);
    m.order(member("A", cancel), side, 2, {Price::Stop, 107});
    m.order(member("B", cancel), side, 1, {Price::Limit, 93});
    m.exit(member("X", cancel, 4), {}, QuantityIntent::all(), passed_limit(side));
    expect_outcomes(m.cancel("A"), {{What::Cancelled, "A", 0, 0, Why::Withdrawn, 100},
                                    {What::Cancelled, "B", 0, 0, Why::Withdrawn, 100},
                                    {What::Cancelled, "X", 0, 0, Why::Withdrawn, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void cancelled_all(Side side) {
    auto m = holding(side, 3);
    add_lot(m, side, "J", 1);
    m.exit({"X", "X"}, {}, QuantityIntent::all(), passed_limit(side));
    m.order({"B", "B"}, side, 2);
    m.order({"A", "A"}, side, 3);
    expect_outcomes(m.cancel_all(), {{What::Cancelled, "B", 0, 0, Why::Withdrawn, 100},
                                     {What::Cancelled, "A", 0, 0, Why::Withdrawn, 100},
                                     {What::Cancelled, "X", 0, 0, Why::Withdrawn, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void working_exit(Side side) {
    auto m = holding(side, 3);
    add_lot(m, side, "J", 2);
    const auto call = [&](double level) {
        return m.exit({"X", "X"}, {}, QuantityIntent::all(),
                      {{Price::Limit, level}, {Price::Stop, 97}});
    };
    expect_outcomes(call(104), {{What::Placed, "X", 0, 0, Why::None, 100}});
    expect_outcomes(call(104), {{What::Kept, "X", 0, 0, Why::None, 100}});
    expect_outcomes(call(106), {{What::Replaced, "X", 0, 0, Why::None, 100}});

    // TradingView exposes the resulting orders but no summary of a call.
    // The last lot keeps its order whether the first places or replaces.
    auto mixed = holding(side, 3);
    add_lot(mixed, side, "J", 2);
    const auto place = [&](Scope scope, double level) {
        return mixed.exit({"X", "X"}, scope, QuantityIntent::all(), {{Price::Limit, level}});
    };
    place({"J"}, 104);
    expect_outcomes(place({}, 104), {{What::Kept, "X", 0, 0, Why::None, 100}});
    place({"H"}, 106);
    expect_outcomes(place({}, 104), {{What::Kept, "X", 0, 0, Why::None, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void withdrawn_exit(Side side) {
    auto m = holding(side, 3);
    const auto all = QuantityIntent::all();
    m.exit({"X", "X"}, {"H"}, all, passed_limit(side));
    // A call without a price keeps the exit and its claim and replaces
    // its orders with none.
    expect_outcomes(m.exit({"X", "X"}, {"H"}, all, {}),
                    {{What::Replaced, "X", 0, 0, Why::None, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void limited_call(Side side) {
    auto m = holding(side, 3);
    expect_outcomes(m.entry({"A", "A"}, side, 1, 1),
                    {{What::Refused, "A", 0, 0, Why::EntryLimit, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void account_refusal(Side side) {
    Account money({1, 1}, 50);
    Machine m(money.market, lot_rank, &money);
    m.look(10);
    m.point(10.25);
    m.start();
    const Price stop{Price::Stop, 11};
    expect_outcomes(m.order({"A", "A"}, side, 5, stop),
                    {{What::Refused, "A", 0, 0, Why::Money, 10.25}});
    m.order({"A", "A"}, side, 2, stop);
    const auto place = m.orders().at(0).place;
    const auto result = m.order({"A", "A"}, side, 5, stop);
    expect(m.orders().at(0).place == place, "refusal removed the standing order");
    expect_outcomes(result, {{What::Refused, "A", place, place, Why::Money, 10.25}});
}

// Derived from the rule; the old value had no TradingView reading.
void explicit_refusal(Side side) {
    auto m = holding(side, 2);
    m.order({"A", "A"}, side, 1);
    expect_outcomes(m.refuse("A"), {{What::Refused, "A", 0, 0, Why::None, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void waiting_exit(Side side) {
    auto m = empty_machine();
    m.point(17);
    m.order({"A", "A"}, side, 2);
    const auto result = m.exit({"X", "X"}, {"A"}, QuantityIntent::all(), passed_limit(side));
    expect(m.cover().at(0).waiting, "exit did not wait for the lot");
    expect_outcomes(result, {{What::Nothing, "X", 0, 0, Why::None, 17}});
}

// Derived from the rule; the old value had no TradingView reading.
void call_without_units(Side side) {
    auto m = empty_machine();
    expect_outcomes(m.order({"A", "A"}, side, 0), {{What::Refused, "A", 0, 0, Why::NoUnits}});
    m.order({"A", "A"}, side, 2);
    expect_outcomes(m.order({"A", "A"}, side, 0), {{What::Cancelled, "A", 0, 0, Why::NoUnits}});
}

// Derived from the rule; the old value had no TradingView reading.
void close_without_units(Side side) {
    auto m = holding(side, 3);
    expect_outcomes(m.close({"C", "C"}, {"J"}, QuantityIntent::all()),
                    {{What::Refused, "C", 0, 0, Why::NothingToCover, 100}});
    expect_outcomes(m.close({"C", "C"}, {"H"}, QuantityIntent::units(0)),
                    {{What::Nothing, "C", 0, 0, Why::None, 100}});
    m.close({"C", "C"}, {"H"}, QuantityIntent::all());
    const auto place = m.orders().at(0).place;
    expect_outcomes(m.close({"C", "C"}, {"H"}, QuantityIntent::all()),
                    {{What::Refused, "C", place, place, Why::NothingToCover, 100}});
}

// Derived from the rule; the old value had no TradingView reading.
void cancelled_scopes(Side side) {
    auto m = holding(side, 3);
    add_lot(m, side, "J", 2);
    for (const auto* id : {"H", "J"})
        m.exit({"X", "X"}, {id}, QuantityIntent::all(), passed_limit(side));
    expect_outcomes(m.cancel("X"), {{What::Cancelled, "X", 0, 0, Why::Withdrawn, 100},
                                    {What::Cancelled, "X", 0, 0, Why::Withdrawn, 100}});
}

bool calls_and_points() {
    const struct { const char* name; void (*run)(Side); } rows[] = {
        {"booked lots", booked_lots},
        {"refused replacement", refused_replacement},
        {"ask again", ask_again},
        {"opening balance", opening_balance},
        {"call after turn at halt", call_after_turn_at_halt},
        {"issued call ceiling", issued_call_ceiling},
        {"call after close", call_after_close},
        {"market turns", market_turns},
        {"waiting between points", waiting_between_points},
        {"resume call", resume_call},
        {"call beside stop", call_beside_stop},
        {"call beside reduction", call_beside_reduction},
        {"recovered call sleeps exits", recovered_call_sleeps_exits},
        {"call and stops", call_and_stops},
        {"renewed claim", renewed_claim},
        {"refused margin", refused_margin},
        {"first scope", first_scope},
        {"cancel leftover", cancel_leftover},
        {"cancel and wake", cancel_and_wake},
        {"second withdrawal", second_withdrawal},
        {"later lots", later_lots},
        {"end of cover", end_of_cover},
        {"twin cover", twin_cover},
        {"surviving named exit", surviving_named_exit},
        {"held lots", held_lots},
        {"market neighbours", market_neighbours},
        {"market priority", market_priority},
        {"infinite distances", infinite_distances},
        {"fill prices", fill_prices},
        {"highest price", highest_price},
        {"refused fill", refused_fill},
        {"entry against a stop", entry_against_a_stop},
        {"through a limit", through_limit},
        {"stop-limit", stop_limit},
        {"repeat a stop-limit", repeat_stop_limit},
        {"trail start", trail_start},
        {"trail between points", trail_between_points},
        {"trail place", trail_place},
        {"past trail start", past_trail_start},
        {"sleeping trail", sleeping_trail},
        {"trail terms", trail_terms},
        {"trail start ticks", trail_start_ticks},
        {"paired levels", paired_levels},
        {"nearer stop", nearer_stop},
        {"shared start point", shared_start_point},
        {"trail queue", trail_queue},
        {"booked start", booked_start},
        {"trail last bit", trail_last_bit},
        {"closing look", closing_look},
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
        {"waiting across a turn", waiting_across_a_turn},
        {"replacement and fresh cover", replacement_and_fresh_cover},
        {"half after a turn", half_after_a_turn},
        {"close at call", close_at_call},
        {"two closes", two_closes},
        {"named close on close", named_close_on_close},
        {"rank before open", rank_before_open},
        {"rank history", rank_history},
        {"same price twice", same_price_twice},
        {"priced at call", priced_at_call},
        {"shares", shares},
        {"price ticks", price_ticks},
        {"entry place", entry_place},
        {"exit ticks", exit_ticks},
        {"text at one level", text_at_one_level},
        {"group at one level", group_at_one_level},
        {"repeat leg", repeat_leg},
        {"move one leg", move_one_leg},
        {"repeat order", repeat_order},
        {"near ticks", near_ticks},
        {"tick edges", tick_edges},
        {"distinct groups", distinct_groups},
        {"outside group", outside_group},
        {"market correction", market_correction},
        {"market place", market_place},
        {"capped member", capped_member},
        {"withdraw collected", withdraw_collected},
        {"lower own side", lower_own_side},
        {"stop or limit", stop_or_limit},
        {"withdraw member", withdraw_member},
        {"replace member", replace_member},
        {"rejoin group", rejoin_group},
        {"lost lot", lost_lot},
        {"cut or reduce", cut_or_reduce},
        {"grouped entries", grouped_entries},
        {"shared exit", shared_exit},
        {"separate exits", separate_exits},
        {"finished exit", finished_exit},
        {"zero claim", zero_claim},
        {"cut after zero", cut_after_zero},
        {"cancel after reduction", cancel_after_reduction},
        {"collected at zero", collected_at_zero},
        {"cut one price", cut_one_price},
        {"same lot", same_lot},
        {"grouped trail", grouped_trail},
        {"lowered stop-limit", lowered_stop_limit},
        {"grouped stop-limit", grouped_stop_limit},
        {"lower in order", lower_in_order},
        {"reduced ceiling", reduced_ceiling},
        {"refused member", refused_member},
        {"resume group", resume_group},
    };
    bool good = true;
    try {
        projected_close_remainder();
    } catch (const std::exception& error) {
        std::cout << "FAIL projected close remainder: " << error.what() << '\n';
        good = false;
    }
    try {
        trail_at_opening_tick();
    } catch (const std::exception& error) {
        std::cout << "FAIL trail at opening tick: " << error.what() << '\n';
        good = false;
    }
    try {
        caller_values();
        missing_exit_levels();
    } catch (const std::exception& error) {
        std::cout << "FAIL caller values: " << error.what() << '\n';
        good = false;
    }
    try {
        orders_at_open();
    } catch (const std::exception& error) {
        std::cout << "FAIL orders at open: " << error.what() << '\n';
        good = false;
    }
    const auto run_row = [&](const char* name, void (*run)(Side)) {
        for (auto side : {Side::Buy, Side::Sell}) {
            try {
                run(side);
            } catch (const std::exception& error) {
                std::cout << "FAIL " << name << (side == Side::Buy ? " long: " : " short: ")
                          << error.what() << '\n';
                good = false;
            }
        }
    };
    for (const auto& row : rows) run_row(row.name, row.run);
    run_row("fill across lots", fill_across_lots);
    run_row("armed fill", armed_fill);
    run_row("exit fill places", exit_fill_places);
    run_row("margin fill place", margin_fill_place);
    run_row("placed call", placed_call);
    run_row("replaced call", replaced_call);
    run_row("corrected in place", corrected_in_place);
    run_row("corrected units", corrected_units);
    run_row("kept call", kept_call);
    run_row("equal amend keeps priority", equal_amend_keeps_priority);
    run_row("cancelled call", cancelled_call);
    run_row("cancelled all", cancelled_all);
    run_row("working exit", working_exit);
    run_row("withdrawn exit", withdrawn_exit);
    run_row("limited call", limited_call);
    run_row("account refusal", account_refusal);
    run_row("explicit refusal", explicit_refusal);
    run_row("waiting exit", waiting_exit);
    run_row("call without units", call_without_units);
    run_row("close without units", close_without_units);
    run_row("cancelled scopes", cancelled_scopes);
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

    template<class Print>
    void compare(const Program& p, int scale, const std::string& label, bool unresolved,
                 Print& print, const order_words::SeedPrices& seeds = {},
                 const order_words::Window* window = nullptr) {
        Results result;
        print.capture([&](auto& out) {
            out.recorded.pieces(words(p.trades));
            order_words::entry_prices(out.recorded, seeds.on_line(programs + 2));
        });
        try {
            result = Player(scale, p.before, p.close_rule, window).play(p, print, seeds, programs + 2);
        } catch (const std::exception& error) {
            print.error(error.what());
            return unreadable(label, error.what());
        }
        print.status = "played";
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
        print.grade = unresolved ? "open" : diff.empty() ? "equal" : "different";
        print.capture([&](auto& out) { out.reason = diff; });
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

bool table(const std::string& path, const char* output = trade_print::output()) {
    std::ifstream input(path);
    std::string line;
    const std::string header =
        "set\ttest\tn\tcap\tfills at\topen lots\tresting since an earlier bar\tcalls\t"
        "book after each call\torders at the end\ttrades";
    const auto extended = header + "\texits at the end\tcover at the end\tids before\tbars";
    const std::string rule = "\tclose rule";
    read_line(input, line);
    const bool has_rule = line == header + rule || line == extended + rule;
    if (!has_rule && line != header && line != extended) {
        std::cout << "NOT COMPARED " << path << ": expected header '" << header << "' or '"
                  << extended << "' with optional 'close rule', got '" << line << "'\n";
        return false;
    }
    const bool exits = line == extended || line == extended + rule;
    const std::size_t columns = (exits ? 15 : 11) + has_rule;
    order_words::SeedPrices seeds;
    if (!seeds.load(path)) return false;
    order_words::ProgramBars bars;
    if (!exits && !bars.load(path)) return false;
    Counts counts;
    while (read_line(input, line)) {
        const auto row = split(line, '\t');
        const auto location = path + ":" + std::to_string(counts.programs + 2);
        order_words::ProgramRow print("test_order_machine", path, "machine", counts.programs + 2, &row, output);
        if (row.size() != columns || std::find(row.begin(), row.end(), "") != row.end()
            || (row[1] != "fit" && row[1] != "blind" && row[1] != "open")) {
            print.error("invalid table row");
            counts.unreadable(location, "expected " + std::to_string(columns)
                              + " nonempty fields and a test class, got '" + line + "'");
            continue;
        }
        const auto* window = bars.find(row);
        if (!exits) print.bars = window ? "recorded" : "set-up";
        counts.compare({row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10],
                        exits ? row[11] : "", exits ? row[12] : "", exits ? row[13] : "-",
                        has_rule ? row.back() : "FIFO"},
                       100, row[0] + " n=" + row[2], row[1] == "open", print, seeds, window);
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
        for (const auto& p : examples) {
            trade_print::Row print("test_order_machine", "orders", "machine", counts.programs + 1);
            counts.compare({p.cap, p.when, p.lots, p.resting, p.calls, {}, {}, p.trades, {}, {}},
                           10000, "program " + std::to_string(counts.programs + 1), false, print);
        }
        Counts exits;
        for (const auto& p : with_exits) {
            trade_print::Row print("test_order_machine", "exits", "machine", exits.programs + 1);
            exits.compare(p, 100, "program " + std::to_string(exits.programs + 1), false, print);
        }
        const bool good = counts.print("orders");
        const bool good_exits = exits.print("exits");
        const bool bars = order_words::check_program_bars("machine", table);
        return calls_and_points() && good && good_exits && bars ? 0 : 1;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i)
        if (!table(argv[i])) good = false;
    return good ? 0 : 1;
}
