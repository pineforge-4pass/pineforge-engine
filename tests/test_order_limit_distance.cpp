#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>

using namespace pineforge::order_machine;

namespace {

// The tick is 0.25 and the run asks for 2 ticks past a limit. A bid stands at 10.
// Without a number of its own it needs the run's: 10 - 2 * 0.25 = 9.50. With 0 it needs
// a touch of 10, with 3 it needs 10 - 3 * 0.25 = 9.25. "Exactly at the trigger, book the
// limit's own price" (docs/order-machine.md): all three pay 10. A run without a grid
// counts the same distances in the tick it declares.
int own_numbers() {
    struct Row {
        std::optional<std::uint32_t> ticks;
        double due;
    };
    int failures = 0;
    for (const bool grid : {true, false}) {
        for (const Row& row : {Row{std::nullopt, 9.5}, Row{0u, 10}, Row{3u, 9.25}}) {
            const auto declared = grid ? std::nullopt : std::optional{PriceSteps{0.25}};
            Machine book({1, grid ? 0.25 : 0, 0, 0.5}, nullptr, nullptr, declared);
            Instruction bid{"bid", "bid"};
            bid.ticks_through = row.ticks;
            book.jump(11);
            book.place(book.quote(bid, Side::Buy, 1, {Price::Limit, 10}));
            book.start();
            const double crossing = book.next(11, 9).value_or(0);
            const auto short_of_it = book.point(row.due + 0.25).size();
            const auto fills = book.point(row.due);
            const double paid = fills.size() == 1 ? fills[0].price : 0;
            if (crossing == row.due && short_of_it == 0 && paid == 10) continue;
            ++failures;
            std::cerr << "FAIL: " << (grid ? "with" : "without") << " a grid a bid that needs " << row.due
                      << " is crossed at " << crossing << ", has " << short_of_it
                      << " fills one tick before and pays " << paid << ", expected 10\n";
        }
    }
    return failures;
}

// Two bids at 10 are the calls 5 and 7, and the price that comes to 10 is number 6 among the
// calls: the first bid was sent before it, the other one at it. A run that asks for no
// distance at an opening trades the first where a bar opens at 10. The other one meets that
// price as the first of the bar's way and waits for 9.50. A bar without a print begins no way,
// so its opening trades both. A print at 10 that opens no bar trades neither of them. Where the
// run asks for the distance at an opening, too, both wait at all three.
int at_an_opening() {
    const struct {
        const char* name;
        Fills (*reach)(Machine&);
        std::size_t touched; // the bids that trade at 10 without the distance at an opening
    } rows[] = {
        {"an opening", [](Machine& m) { return m.jump(10, Machine::as_placed, {}, 6); }, 1},
        {"an opening without a print",
         [](Machine& m) { return m.carried_open(10, Machine::as_placed, {}, 6); }, 2},
        {"a print", [](Machine& m) { return m.jump(10, Machine::as_placed, {}, 6, false); }, 0},
    };
    int failures = 0;
    for (const bool asked : {false, true}) {
        for (const auto& row : rows) {
            Market market{1, 0.25, 0, 0.5};
            market.limit_distance_at_opening = asked;
            Machine book(market);
            book.jump(11);
            for (const std::uint64_t call : {5, 7}) {
                Instruction bid{"bid " + std::to_string(call), "bid"};
                bid.call = call;
                book.place(book.quote(bid, Side::Buy, 1, {Price::Limit, 10}));
            }
            book.start();
            const auto touched = row.reach(book);
            const bool right = touched.size() == (asked ? 0 : row.touched)
                && (touched.empty() || touched[0].terms.call == 5);
            const auto rest = book.point(9.5).size();
            if (right && touched.size() + rest == 2) continue;
            ++failures;
            std::cerr << "FAIL: " << (asked ? "with" : "without") << " the distance at an opening " << row.name
                      << " at 10 trades " << touched.size() << " bids and 9.50 trades " << rest << '\n';
        }
    }
    return failures;
}

} // namespace

int main() { return own_numbers() + at_an_opening() != 0; }
