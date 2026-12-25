// Every waiting order, every exit with its prices and every lot goes by the label of the call
// that sent it last: which function, which line of the script, which text. That holds however
// many others stand beside it, come and go.
#include <orders/call.hpp>

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <map>
#include <random>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pine::orders::Call;
using pine::orders::Desk;
using pine::orders::Sender;
using pineforge::QuantityIntent;

constexpr int many = 11; // lots, and ids for the orders and the exits

struct ExitCall {
    Call call;
    double limit, stop;
    std::size_t limit_text, stop_text;
};

struct Book {
    Desk desk{{1, 1}};
    struct Sent {
        std::map<std::string, Sender> orders, lots;
        std::map<std::string, ExitCall> exits;
    } sent;
    std::size_t given = 0; // no two calls share a line or a text
    std::size_t most_orders = 0, most_exits = 0;

    Call call(const std::string& id, std::uint8_t function) {
        Call made{id, id, function};
        made.ref = ++given;
        made.text = ++given;
        return made;
    }

    Book() {
        desk.start();
        for (int i = 0; i < many; ++i) {
            const auto id = "L" + std::to_string(i);
            const auto open = call(id, pine::orders::Order);
            desk.order(open, Side::Buy, 10);
            sent.lots[id] = open.sender();
        }
        desk.jump(100);
    }

    // No price comes any more, so everything that is sent waits.
    void step(std::mt19937& random) {
        const auto number = std::to_string(random() % many);
        const auto any = [&](unsigned count) { return static_cast<double>(random() % count); };
        const auto order = "O" + number, exit = "X" + number;
        desk.start();
        switch (random() % 7) {
        case 0:
        case 1: { // Now and then with the price that it has.
            const auto next = call(order, pine::orders::Order);
            desk.order(next, Side::Buy, 10, {Price::Limit, 40 + any(3)});
            sent.orders[order] = next.sender();
            break;
        }
        case 2:
            desk.cancel(order);
            sent.orders.erase(order);
            break;
        case 3:
        case 4: {
            const ExitCall next{call(exit, pine::orders::Exit), 150 + any(3), 60 - any(3), ++given, ++given};
            send(number, next);
            sent.exits.insert_or_assign(exit, next);
            break;
        }
        case 5: // The same call once more.
            if (const auto last = sent.exits.find(exit); last != sent.exits.end()) send(number, last->second);
            break;
        default:
            desk.cancel(exit);
            sent.exits.erase(exit);
        }
        most_orders = std::max(most_orders, sent.orders.size());
        most_exits = std::max(most_exits, sent.exits.size());
    }

    void send(const std::string& number, const ExitCall& exit) {
        desk.exit(exit.call, {"L" + number}, QuantityIntent::all(),
                  {{Price::Limit, exit.limit, false, 0, exit.limit_text},
                   {Price::Stop, exit.stop, false, 0, exit.stop_text}});
    }

    // Whose label is another one than its call gave. Empty if there is none.
    std::string wrong() const {
        if (desk.orders().size() != sent.orders.size() || desk.cover().size() != sent.exits.size()
            || desk.lots().size() != sent.lots.size()) return "a book with other rows than were sent";
        for (const auto& order : desk.orders())
            if (!(desk.sender(order) == sent.orders.at(order.terms.key))) return "order " + order.terms.key.text();
        for (const auto& cover : desk.cover())
            if (!(desk.sender(cover) == sent.exits.at(cover.terms.key).call.sender()))
                return "the call of exit " + cover.terms.key.text();
        std::size_t exits = 0;
        for (const auto& lot : desk.lots()) {
            if (!(desk.sender(lot) == sent.lots.at(lot.id))) return "lot " + lot.id.text();
            for (const auto& exit : lot.exits) {
                ++exits;
                const auto& last = sent.exits.at(exit.terms.key);
                if (!(desk.sender(exit) == last.call.sender()) || exit.work.size() != 2)
                    return "exit " + exit.terms.key.text();
                for (const auto& price : exit.work) {
                    auto label = last.call.sender();
                    label.text = price.kind == Price::Limit ? last.limit_text : last.stop_text;
                    if (!(desk.sender(exit, price) == label)) return "a price of exit " + exit.terms.key.text();
                }
            }
        }
        return exits == sent.exits.size() ? "" : "a book with other exits than were sent";
    }
};
} // namespace

int main() {
    std::mt19937 random(1223);
    Book book;
    for (int step = 0; step < 6000; ++step) {
        const auto wrong = step ? (book.step(random), book.wrong()) : book.wrong();
        if (wrong.empty()) continue;
        std::cerr << "FAIL step " << step << ": " << wrong << '\n';
        return 1;
    }
    std::cout << "up to " << book.most_orders << " orders and " << book.most_exits << " exits at a time\n";
    // The first few labels have a place of their own, so the book has to hold more of them.
    if (book.most_orders > 6 && book.most_exits > 6) return 0;
    std::cerr << "FAIL the book never held many\n";
    return 1;
}
