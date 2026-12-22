#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

enum class Request { Close, Entry, Order };
struct Case {
    const char* name;
    Side held;
    Request request;
    bool on_close = false;
};

constexpr Case opening[] = {
    // Derived from rule 13's one order at the open (family case F1)
    {"F1", Side::Sell, Request::Close},
    // Derived from rule 13's one order at the open (family case F2)
    {"F2", Side::Sell, Request::Entry},
    // Derived from rule 13's one order at the open (family case F3)
    {"F3", Side::Sell, Request::Order},
    // Derived from rule 13's one order at the open (family case F4)
    {"F4", Side::Buy, Request::Close},
    // Derived from rule 13's one order at the open (family case F5)
    {"F5", Side::Buy, Request::Entry},
    // Derived from rule 13's one order at the open (family case F6)
    {"F6", Side::Buy, Request::Order},
    // Derived from rule 13's one order in the close's second round (family case F7)
    {"F7", Side::Sell, Request::Close, true},
    // Derived from rule 13's one order in the close's second round (family case F8)
    {"F8", Side::Buy, Request::Close, true},
};

constexpr double step = 0.5, capital = 500, fraction = 0.5, entry = 100, gap = 100;
constexpr Steps size = 20, turn = 3, cut = 5; // S = 10 units, P = 1.5, N = 2.5
constexpr char call_id[] = "Margin call 0";

struct Book final : Host, Money {
    const Case row;
    const Side side;
    Market market{step, 1, 0};
    Account account{market, {capital, 1, fraction, fraction, Terms::Percent, 0, true}};
    Machine machine{market, [](const std::string&, std::size_t n, std::size_t younger) {
        return n - younger;
    }, this};
    std::vector<Fill> fills;

    explicit Book(Case c) : row(c), side(c.held == Side::Sell ? Side::Buy : Side::Sell) {
        // The first look at the close still covers the lot at this rate.
        account.rate(0.875);
    }
    Allowed asked(const Asked& call) override { return account.asked(call); }
    Due booked(const Booked& lot, Steps waiting) override { return account.booked(lot, waiting); }
    Due look(double price, Steps waiting) override { return account.look(price, waiting); }
    std::string margin_call_id(Ticket number) const override {
        return "Margin call " + std::to_string(number);
    }
    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double, bool) override {
        const Instruction x{"X", "X"};
        switch (row.request) {
        case Request::Close:
            machine.place(machine.closing(x, {"S"}, QuantityIntent::all()));
            break;
        case Request::Entry:
            // The entry supplies only P. The machine adds the opposing lot.
            machine.place(machine.quote(x, side, turn, {}, 1));
            break;
        case Request::Order:
            machine.place(machine.quote(x, side, cut, {}));
            break;
        }
        // The next look uses par and issues the first call behind X.
        account.rate(1);
    }
};

bool matches(const Fill& fill, Side side, double price, const char* id, bool margin,
             Ticket original, Steps closed, Steps opened) {
    if (fill.refused || fill.margin != margin || fill.terms.lot_id != id
        || fill.side != side || fill.price != price || fill.steps != closed + opened
        || fill.opened != opened) return false;
    if (!closed) return fill.taken.empty();
    return fill.taken.size() == 1 && fill.taken.front().lot == original
        && fill.taken.front().steps == closed;
}

bool check(Case row) {
    Book book(row);
    auto& m = book.machine;
    auto& fills = book.fills;
    Run run(m, {false, false, row.on_close}, book);
    const Steps direction = row.held == Side::Sell ? -1 : 1;
    const double close = direction < 0 ? 102 : 94;
    const double equity = capital + direction * size * step * (close - entry);
    const double unit_cost = close * fraction;
    const double missing = size * step * unit_cost - equity;
    const Steps call = 4 * static_cast<Steps>(std::floor(missing / unit_cost / step));
    if (call <= 0 || call >= size || cut + call > size) {
        std::cerr << row.name << " NOT COMPARED: need 0 < M < " << size << " and N+M <= "
                  << size << " steps, got M=" << call << ", N+M=" << cut + call << '\n';
        return false;
    }

    m.jump(entry);
    m.start();
    m.place(m.quote({"S", "S"}, row.held, size, {}));
    run.open(entry);
    if (fills.size() != 1 || !matches(fills.front(), row.held, entry, "S", false, 0, 0, size)
        || m.held() != direction * size) {
        std::cerr << row.name << " NOT COMPARED: expected one S fill at " << entry << ", held "
                  << direction * size << " steps; got " << fills.size() << " fills, held "
                  << m.held() << '\n';
        return false;
    }
    const Ticket original = fills.front().lot;
    fills.clear();
    run.close(close);
    if (!row.on_close) {
        const auto& queue = m.orders();
        if (!fills.empty() || queue.size() != 2 || queue.front().terms.key != "X"
            || !queue.back().margin || queue.back().terms.lot_id != call_id
            || queue.back().steps != call || queue.front().place >= queue.back().place) {
            std::cerr << row.name << " NOT COMPARED: expected no closing fills, X then "
                      << call_id << " (" << call << " steps); got " << fills.size()
                      << " fills and " << queue.size() << " orders\n";
            for (const auto& order : queue)
                std::cerr << "  " << order.terms.lot_id << " steps " << order.steps
                          << " place " << order.place << '\n';
            return false;
        }
        run.open(gap);
    }

    const double price = row.on_close ? close : gap;
    const Steps closed = row.request == Request::Order ? cut : size;
    const Steps opened = row.request == Request::Entry ? turn : 0;
    const Steps reduced = row.request == Request::Order ? call : 0;
    const Steps end = direction * (size - closed - opened - call);
    const auto& lots = m.lots();
    const bool owners = row.request == Request::Order
        ? lots.size() == 1 && lots.front().number == original && lots.front().id == "S"
        : lots.size() == (opened ? 2u : 1u) && lots.back().id == call_id
            && lots.back().steps == -direction * call
            && (!opened || (lots.front().id == "X" && lots.front().steps == -direction * opened));
    if (fills.size() == 2 && matches(fills[0], book.side, price, "X", false, original, closed, opened)
        && matches(fills[1], book.side, price, call_id, true, original, reduced, call - reduced)
        && owners && m.held() == end) return true;

    std::cerr << row.name << " FAIL: expected X " << closed + opened << " then " << call_id
              << ' ' << call << " at " << price << ", held " << end << " steps; got "
              << fills.size() << " fills, held " << m.held() << '\n';
    if (fills.size() != 2)
        std::cerr << row.name << " NOT COMPARED: expected 2 fills, got " << fills.size() << '\n';
    for (const auto& f : fills)
        std::cerr << "  " << f.terms.lot_id << " steps " << f.steps << " at " << f.price
                  << " opened " << f.opened << " refused " << f.refused << '\n';
    for (const auto& lot : lots) std::cerr << "  held " << lot.id << ' ' << lot.steps << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : opening) ok &= check(row);
    return ok ? 0 : 1;
}
