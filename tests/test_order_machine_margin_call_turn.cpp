#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <algorithm>
#include <exception>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

// These calls trade in this order at one open, under both close
// rules. The prices, the money and the fees here are our own.
//
// A short of 16 fills at the open of 100. Its fee of 64 leaves 746
// against 800 of margin, so the look at that open calls for
// 4 * floor(54 / 50) = 4. The calculation after the fill buys one more
// than the open short: 17.
struct Desk final : Host {
    Market market{1, 1};
    Account account;
    Machine machine{market, &account};
    Run run{machine, {true, false}, *this};
    std::vector<Fill> fills;
    Steps waiting = 0; // the call's units when the calculation starts
    Steps sized = 0;   // the buy's units at its call

    explicit Desk(bool fifo) : account(market, {810, 1, 0.5, 0.5, Terms::Percent, 4, fifo}) {
        machine.jump(100);
        machine.start();
        machine.entry({"S", "S"}, Side::Sell, 16, 1);
    }

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double, bool closing) override {
        if (closing || sized) return;
        CHECK(machine.held() == -16 && fills.size() == 1);
        for (const auto& order : machine.orders())
            if (order.margin) waiting += order.steps;
        machine.entry({"L", "L"}, Side::Buy, 1, 1);
        CHECK(!machine.orders().empty() && machine.orders().back().terms.key == "L");
        sized = machine.orders().back().steps;
    }

    void play() {
        run.open(100);
        run.close(100);
        CHECK(waiting == 4 && sized == 17);
        const auto& sale = fills.at(0);
        CHECK(sale.terms.key == "S" && sale.side == Side::Sell && sale.price == 100);
        CHECK(sale.steps == 16 && sale.opened == 16 && sale.taken.empty());
    }
};

// Under FIFO the call is one order, made at the look before the buy was
// called. It is older, so it buys four first. The buy then closes the
// twelve left and opens five.
void margin_call_before_the_turn() {
    Desk d(true);
    d.play();
    CHECK(d.fills.size() == 3);
    const auto& call = d.fills[1];
    CHECK(call.margin && !call.refused && call.side == Side::Buy && call.price == 100);
    CHECK(call.steps == 4 && call.taken.size() == 1 && call.taken.front().steps == 4 && !call.opened);
    const auto& turn = d.fills[2];
    CHECK(!turn.margin && turn.terms.key == "L" && turn.side == Side::Buy && turn.price == 100);
    CHECK(turn.steps == 17 && turn.taken.size() == 1 && turn.taken.front().steps == 12);
    CHECK(turn.opened == 5 && d.machine.held() == 5);
}

// A buy that turns the position trades first, and the margin call never trades.
// Under ANY the call is a market exit on the short's lot. The buy's play
// takes that lot in the book, so the exit is asleep at the call's turn.
// The buy closes all sixteen and opens one. The lot and the call end with
// that fill, and no margin call trades.
void turn_before_the_margin_call() {
    Desk d(false);
    d.play();
    CHECK(std::none_of(d.fills.begin(), d.fills.end(), [](const Fill& f) { return f.margin; }));
    CHECK(d.fills.size() == 2);
    const auto& turn = d.fills[1];
    CHECK(turn.terms.key == "L" && turn.side == Side::Buy && turn.price == 100);
    CHECK(turn.steps == 17 && turn.taken.size() == 1 && turn.taken.front().steps == 16);
    CHECK(turn.opened == 1 && d.machine.held() == 1);
    CHECK(d.machine.lots().size() == 1 && d.machine.lots().front().id == "L");
}

// A margin call waits while the closing calculation closes one lot at
// once. The prices, the money and the sizes here are our own.
//
// A market entry opens the first lot at a bar's open of 100. Stop entries
// open the others on the way up, at 110 and 111. Back at 100 the account
// is two short. One unit needs 50, so the call is for a single unit. The
// closing calculation then closes one lot at once. The next bar stays at
// 100, where nothing is missing any more, and its calculation closes
// everything for the open after it.
struct Scene {
    std::vector<std::string> ids; // in the order the lots open
    Steps size;                   // of each lot
    std::string closed;           // at once, by the first calculation; empty: none
    bool stops_first = false;     // the stop entries are called before the market entry
    std::vector<Steps> sizes = {};       // of each lot, when they differ
    double missing = 2;                  // short at the first close
    Steps call = 1;                      // the call's units then
    std::vector<std::size_t> calls = {}; // the order of the entry calls, when given
    double low = 0;                      // the next bar's low, when it has one
};

Steps size_of(const Scene& scene, std::size_t lot) {
    return scene.sizes.empty() ? scene.size : scene.sizes.at(lot);
}

double opening(std::size_t lot) { return lot ? 109 + static_cast<double>(lot) : 100; }

double capital(const Scene& scene) {
    // At 100 each unit needs 50, and the dearer lots have lost the difference.
    double money = -scene.missing;
    for (std::size_t i = 0; i < scene.ids.size(); ++i)
        money += static_cast<double>(size_of(scene, i)) * (50 + opening(i) - 100);
    return money;
}

struct Closing final : Host {
    Scene scene;
    bool oldest_first;
    Market market{1, 1};
    Account account;
    Machine machine{market, &account};
    Run run{machine, {}, *this};
    std::vector<Fill> fills;
    std::vector<Ticket> lots; // in the order they opened
    std::string point, sales; // each sale: where, by whom, from which lot, units
    int closes = 0;           // closing calculations so far
    Steps waiting = 0;        // the call's units when the second one starts
    // The expected call, including any parts that wait.
    // expectation corrected: 0 -> Margin call 0, because the machine gives a call its
    // whole name. docs/order-machine.md, rule 21: "Number calls from `Margin call 0`".
    std::string call = "Margin call 0";
    std::map<std::string, double> halt_prices{{"Margin call 0", 100}};

    Closing(Scene scene_, bool fifo)
        : scene(std::move(scene_)), oldest_first(fifo),
          account(market, {capital(scene), 1, 0.5, 0.5, Terms::Percent, 0, fifo}) {}

    bool passed(double) override { return false; }

    void filled(const Fill& fill) override {
        fills.push_back(fill);
        if (fill.opened) lots.push_back(fill.lot);
        for (const auto& taken : fill.taken) {
            const auto lot = std::find(lots.begin(), lots.end(), taken.lot) - lots.begin();
            if (!sales.empty()) sales += ", ";
            sales += point + (fill.margin ? "call" : fill.terms.key) + " "
                   + scene.ids.at(static_cast<std::size_t>(lot)) + " " + std::to_string(taken.steps);
        }
        if (fill.margin) {
            CHECK(fill.terms.lot_id == call);
            CHECK(fill.price == halt_prices.at(call) && !fill.refused);
        }
    }

    void calculate(double, bool closing) override {
        CHECK(closing);
        const auto count = scene.ids.size();
        const auto enter = [&](std::size_t i) {
            const auto& id = scene.ids[i];
            machine.entry({id, id}, Side::Buy, static_cast<double>(size_of(scene, i)), count,
                          i ? Price{Price::Stop, opening(i)} : Price{});
        };
        switch (++closes) {
        case 1:
            if (!scene.calls.empty()) {
                for (const auto i : scene.calls) enter(i);
                break;
            }
            if (!scene.stops_first) enter(0);
            for (std::size_t i = 1; i < count; ++i) enter(i);
            if (scene.stops_first) enter(0);
            break;
        case 2:
            for (const auto& order : machine.orders())
                if (order.margin) waiting += order.steps;
            if (scene.closed.empty()) break;
            machine.close(Call{"x", "x", 0, 0, From::ThisPoint}, {scene.closed},
                          QuantityIntent::all(), !oldest_first);
            break;
        default:
            machine.close(Call{"z", "z"}, {}, QuantityIntent::all(), !oldest_first);
        }
    }

    void play() {
        run.open(100);
        run.close(100);
        run.open(100);
        run.move(std::max(112.0, opening(scene.ids.size() - 1) + 1));
        CHECK(lots.size() == scene.ids.size() && fills.size() == lots.size());
        for (std::size_t i = 0; i < lots.size(); ++i) {
            const auto& entry = fills[i];
            CHECK(entry.terms.lot_id == scene.ids[i] && entry.price == opening(i));
            CHECK(entry.side == Side::Buy && entry.opened == size_of(scene, i) && entry.taken.empty());
        }
        point = "close 1 ";
        run.close(100);
        CHECK(waiting == scene.call);
    }

    void next_bar() {
        point = "open 2 ";
        run.open(100);
        if (scene.low) {
            point = "low 2 ";
            call = "Margin call 1";
            halt_prices.emplace(call, scene.low);
            run.move(scene.low);
        }
        // Finish the previous halt before labeling any fills as closing trades.
        run.reply(pineforge::NativePathPhase::Close);
        call = "Margin call 0";
        point = "close 2 ";
        run.close_after_reply(100);
        point = "open 3 ";
        run.open(100);
        CHECK(closes == 3 && machine.held() == 0 && machine.lots().empty());
        CHECK(machine.state().margin_calls == (scene.low ? 2 : 1));
    }
};

// The call sells one unit from each lot before the immediate close.
// Under ANY the waiting call trades before the immediate close and takes
// one unit from each lot, two units for a call of one. The close of A
// finds nothing.
void every_lot_before_the_close() {
    Closing d({{"A", "B"}, 1, "A"}, false);
    d.play();
    CHECK(d.fills.size() == 4);
    for (std::size_t i = 2; i < d.fills.size(); ++i) {
        const auto& call = d.fills[i];
        CHECK(call.margin && call.side == Side::Sell && call.steps == 1 && !call.opened);
        CHECK(call.taken.size() == 1 && call.taken.front().steps == 1);
    }
    // The close of A makes the call's exit on A anew, behind the one on B.
    CHECK(d.fills[2].taken.front().lot == d.lots[1] && d.fills[3].taken.front().lot == d.lots[0]);
    d.next_bar();
    CHECK(d.fills.size() == 4);
}

// Under FIFO the call sells from the oldest lot before the immediate close.
// Under FIFO the waiting call trades first too, but takes its one unit from
// the oldest lot, A. The immediate close took its unit from the
// calculation's book, so it still sells one, and that closes B.
void one_unit_before_the_close() {
    Closing d({{"A", "B"}, 1, "A"}, true);
    d.play();
    CHECK(d.fills.size() == 4);
    const auto& call = d.fills[2];
    CHECK(call.margin && call.side == Side::Sell && call.steps == 1 && !call.opened);
    CHECK(call.taken.size() == 1 && call.taken.front().lot == d.lots[0]);
    const auto& close = d.fills[3];
    CHECK(!close.margin && close.terms.key == "x" && close.side == Side::Sell && close.price == 100);
    CHECK(close.steps == 1 && !close.opened);
    CHECK(close.taken.size() == 1 && close.taken.front().lot == d.lots[1]);
    d.next_bar();
    CHECK(d.fills.size() == 4);
}

// Under ANY the call's exits trade by the place a look last gave them. The
// closed lot's exits are made anew, so the call's exit there goes last. A
// close with units on that lot puts it to sleep. The close of everything a
// bar later wakes it, and it trades at that same close.
void one_unit_from_every_lot() {
    const struct { const char* name; Scene scene; const char* sales; } rows[] = {
        // The call sells A, then the closed lot B.
        {"older lot closed, names swapped", {{"B", "A"}, 1, "B"}, "close 1 call A 1, close 1 call B 1"},
        // The call sells A, then the closed lot B.
        {"newer lot closed", {{"A", "B"}, 1, "B"}, "close 1 call A 1, close 1 call B 1"},
        // The call sells B, then the closed lot A, whichever entry was called first.
        {"entries called the other way", {{"A", "B"}, 1, "A", true}, "close 1 call B 1, close 1 call A 1"},
        // The close sells A less the call's unit; that unit trades at the next close.
        {"older of two lots of two", {{"A", "B"}, 2, "A"},
         "close 1 call B 1, close 1 x A 1, close 2 call A 1, open 3 z B 1"},
        // The close sells B less the call's unit; that unit trades at the next close.
        {"newer of two lots of two", {{"A", "B"}, 2, "B"},
         "close 1 call A 1, close 1 x B 1, close 2 call B 1, open 3 z A 1"},
        // The closed lot goes last of three: B, C, then A.
        {"oldest of three lots", {{"A", "B", "C"}, 1, "A"},
         "close 1 call B 1, close 1 call C 1, close 1 call A 1"},
        // The close sells two of A; the call's unit trades at the next close.
        {"older of two lots of three", {{"A", "B"}, 3, "A"},
         "close 1 call B 1, close 1 x A 2, close 2 call A 1, open 3 z B 2"},
    };
    for (const auto& row : rows) {
        Closing d(row.scene, false);
        d.play();
        d.next_bar();
        if (d.sales != row.sales)
            throw std::runtime_error(std::string(row.name) + ": expected '" + row.sales
                                     + "', got '" + d.sales + "'");
    }
}
// The call sells its own size from every lot, capped at the lot. The lots
// go in id order, not in the order they filled, and the lot the immediate
// close names goes last. Under FIFO the call is one order, oldest lot
// first, and the close keeps its lot's book size.
void call_size_on_every_lot() {
    const struct {
        const char* name;
        Scene scene;
        bool fifo;
        const char* sales;
        Steps last; // units of the last fill, when it is one fill for several lots
    } rows[] = {
        // The call sells lots in map-slot order, not in fill order: A, B, C.
        {"ids not in fill order", {{"C", "A", "B"}, 1, "", false, {}, 2, 1, {1, 0, 2}}, false,
         "close 1 call A 1, close 1 call B 1, close 1 call C 1", 0},
        // The call sells its own size, four, from each lot of thirty.
        {"two lots of thirty", {{"A", "B"}, 30, "", false, {}, 75, 4}, false,
         "close 1 call A 4, close 1 call B 4, open 3 z A 26, open 3 z B 26", 0},
        // The close sells B less the call's unit; that unit trades at the next close.
        {"newer lot of two closed", {{"A", "B"}, 0, "B", false, {1, 2}}, false,
         "close 1 call A 1, close 1 x B 1, close 2 call B 1", 0},
        // Ids in both cases go in map-slot order: a, B, C.
        {"ids of both cases", {{"B", "a", "C"}, 1, "", true}, false,
         "close 1 call a 1, close 1 call B 1, close 1 call C 1", 0},
        // The closed lot goes last: the close sells 26, the call's four trade at the next close.
        {"older lot of thirty closed", {{"A", "B"}, 30, "A", false, {}, 75, 4}, false,
         "close 1 call B 4, close 1 x A 26, close 2 call A 4, open 3 z B 26", 0},
        // Under FIFO a second call at the low is sized anew and sells from the oldest lot.
        {"FIFO, a second call at the low", {{"A", "B"}, 30, "", false, {}, 75, 4, {}, 92}, true,
         "close 1 call A 4, low 2 call A 8, open 3 z A 18, open 3 z B 30", 48},
        // Under FIFO the close keeps its lot's book size and takes it oldest first.
        {"FIFO, older lot of two closed", {{"A", "B"}, 0, "A", false, {2, 1}}, true,
         "close 1 call A 1, close 1 x A 1, close 1 x B 1", 2},
        // The margin call sells lots in map-slot order, newest first within a
        // slot: ids LB, LX, LM are sold LM, LB, LX.
        {"map-slot order", {{"LB", "LX", "LM"}, 1, ""}, false,
         "close 1 call LM 1, close 1 call LB 1, close 1 call LX 1", 0},
        // Ids that share a map slot go newest first: ids A, Q, P are sold
        // P, Q, A.
        {"newest first within a slot", {{"A", "Q", "P"}, 1, ""}, false,
         "close 1 call P 1, close 1 call Q 1, close 1 call A 1", 0},
        // An id takes its place at its fill. Called MN, XY, AB and filled MN,
        // AB, XY, all in one slot: the newest filled goes first, XY, AB, MN.
        {"place at the fill", {{"MN", "AB", "XY"}, 1, "", false, {}, 2, 1, {0, 2, 1}}, false,
         "close 1 call XY 1, close 1 call AB 1, close 1 call MN 1", 0},
        // With thirteen ids, one in each slot from 1 to 13, the call still goes
        // in slot order at 16 places: the slot 12 id LH sells between K and M.
        {"thirteen ids at 16 places",
         {{"M", "LH", "K", "J", "I", "H", "G", "F", "E", "D", "C", "B", "A"}, 1, ""}, false,
         "close 1 call A 1, close 1 call B 1, close 1 call C 1, close 1 call D 1, "
         "close 1 call E 1, close 1 call F 1, close 1 call G 1, close 1 call H 1, "
         "close 1 call I 1, close 1 call J 1, close 1 call K 1, close 1 call LH 1, "
         "close 1 call M 1", 0},
    };
    for (const auto& row : rows) {
        Closing d(row.scene, row.fifo);
        d.play();
        d.next_bar();
        if (d.sales != row.sales)
            throw std::runtime_error(std::string(row.name) + ": expected '" + row.sales
                                     + "', got '" + d.sales + "'");
        if (row.last) CHECK(d.fills.back().steps == row.last && d.fills.back().taken.size() == 2);
    }
}
// A close placed in the call's own calculation takes only the lot's free
// units: of A's thirty it gets twenty-six, because the call's exit there
// holds four. B's exit of four and the close trade at the next fill point.
// A's exit of four trades at the fill point after that.
void close_after_call_takes_free_units() {
    Closing d({{"A", "B"}, 30, "A", false, {}, 75, 4}, false);
    d.play();
    d.next_bar();
    CHECK(d.sales.find("close 1 call B 4, close 1 x A 26, close 2 call A 4") == 0);
    CHECK(d.sales.find("close 1 call A") == std::string::npos);
    CHECK(d.sales.find("open 2 ") == std::string::npos);
    const auto close = std::find_if(d.fills.begin(), d.fills.end(),
                                    [](const Fill& f) { return f.terms.key == "x"; });
    CHECK(close != d.fills.end() && close->steps == 26 && !close->opened && close->taken.size() == 1);
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } cases[] = {
        {"margin call before the turn FIFO", margin_call_before_the_turn},
        {"turn before the margin call ANY", turn_before_the_margin_call},
        {"margin call before the close ANY", every_lot_before_the_close},
        {"margin call before the close FIFO", one_unit_before_the_close},
        {"margin call takes one unit from every lot ANY", one_unit_from_every_lot},
        {"margin call sells its size from every lot", call_size_on_every_lot},
        {"close after the call takes free units ANY", close_after_call_takes_free_units},
    };
    bool good = true;
    for (const auto& test : cases) {
        try {
            test.run();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.name << ": " << error.what() << '\n';
            good = false;
        }
    }
    return good ? 0 : 1;
}
