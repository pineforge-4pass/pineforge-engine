#include "entry_amount_fixture.hpp"

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <variant>

namespace {
using namespace entry_amount;

constexpr double oversized = 15'000; // One and a half times the account at the call.
constexpr const char* close_id = "__close__held";
enum class Waiting { None, Exit, Stop };

class Book final : public Host {
public:
    using Calls = std::function<void(Book&)>;

    Book(double units, Waiting waiting, Calls calls)
        : Host(Amount::Fixed, false, 2, 100), held(units), waiting(waiting), calls(calls) {
        auto config = fixture_configuration();
        config.initial_capital = 1'000'000;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_margin_call_enabled(false);
    }

    void enter(const char* id, double units) {
        strategy_entry(id, units > 0, missing, missing, std::abs(units));
    }

    void close_held(double units = missing, std::uint64_t site = 1) {
        strategy_close("held", "", units, missing, false, site);
    }

    int pending(const char* id) const {
        int count = 0;
        for (const auto& row : adapter_.fixture_pending_snapshots())
            count += row.snapshot.source_id == id;
        return count;
    }

    void close_claims(int& count, double& units) const {
        for (const auto& row : adapter_.fixture_pending_snapshots()) {
            if (row.snapshot.family != source::PineOrderFamily::Close) continue;
            ++count;
            units += row.snapshot.projection_remaining_qty;
        }
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) enter("held", held);
        if (last_bar == 1) {
            const double stop = held > 0 ? 50 : 150;
            if (waiting == Waiting::Exit) strategy_exit("wait", "held", missing, stop);
            if (waiting == Waiting::Stop) strategy_entry("wait", held < 0, missing, stop, 1);
        }
        if (last_bar != 2) return;
        before = live_position_size();
        resting = pending("wait");
        calls(*this);
        placed = pending("next");
    }

    const double held;
    const Waiting waiting;
    const Calls calls;
    double before = missing;
    int resting = -1, placed = -1;
};

struct Expected {
    const char* id;
    double closed, opened;
};

bool check(const std::string& row, Book& book, double open, int placed,
           std::initializer_list<Expected> expected, double position) {
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, open)});
    // A close can release another fill inside its callback. Compare settlement order.
    std::sort(book.fills.begin(), book.fills.end(),
              [](const Fill& a, const Fill& b) { return a.ordinal < b.ordinal; });
    const auto* seed = book.only_fill("held");
    const int waiting = book.waiting != Waiting::None;
    if (!done || !seed || seed->bar != 1 || seed->opened != book.held || seed->closed != 0
        || seed->price != 100 || book.before != book.held || book.resting != waiting) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' seed bar %d/1 "
                     "opened %g/%g closed %g/0 price %g/100 held %g/%g waiting %d/%d\n",
                     row.c_str(), int(done), book.last_error().c_str(), seed ? seed->bar : -1,
                     seed ? seed->opened : missing, book.held, seed ? seed->closed : missing,
                     seed ? seed->price : missing, book.before, book.held, book.resting, waiting);
        return false;
    }
    if (book.placed != placed || book.fills.size() != expected.size() + 1
        || book.live_position_size() != position) {
        std::fprintf(stderr, "%s FAIL: next at call %d/%d fills %zu/%zu position %g/%g; "
                     "fill details NOT COMPARED\n", row.c_str(), book.placed, placed,
                     book.fills.size(), expected.size() + 1, book.live_position_size(), position);
        return false;
    }
    std::size_t index = 1;
    for (const auto& want : expected) {
        const auto& got = book.fills[index++];
        if (got.id != want.id || got.bar != 3 || got.price != open
            || got.closed != want.closed || got.opened != want.opened) {
            std::fprintf(stderr, "%s FAIL: fill %zu id %s/%s bar %d/3 price %g/%g "
                         "closed %g/%g opened %g/%g\n", row.c_str(), index - 1, got.id.c_str(),
                         want.id, got.bar, got.price, open, got.closed, want.closed, got.opened, want.opened);
            return false;
        }
    }
    return true;
}

bool funds() {
    // F1. Derived from the rule, not measured. 350000 fits, but 420000 exceeds 400000.
    Book large(6000, Waiting::None, [](Book& b) { b.enter("next", 3500); });
    bool ok = check("F1", large, 120, 1, {}, 6000);

    // F2. Derived from the rule, not measured. Only the add costs 120 per unit.
    Book small(6000, Waiting::None, [](Book& b) { b.enter("next", 2000); });
    ok &= check("F2", small, 120, 1, {{"next", 0, 2000}}, 8000);

    // F3. Derived from the rule, not measured. The sell transacts 8000 and opens 2000.
    Book turn(6000, Waiting::None, [](Book& b) { b.enter("next", -2000); });
    ok &= check("F3", turn, 120, 1, {{"next", 6000, -2000}}, -2000);

    // F4. Derived from the rule, not measured. The second buy costs (9300 - 1000) * 120
    // = 996000. The earlier close's loss of 20000 leaves only 980000.
    Book pair(-1000, Waiting::None, [](Book& b) {
        b.enter("first", 100);
        b.enter("next", 9300);
    });
    ok &= check("F4", pair, 120, 1, {{"first", 1000, 100}}, 100);

    // F5. Derived from the rule, not measured. Neither waiting close releases margin.
    for (bool protect : {false, true}) {
        for (bool fits : {false, true}) {
            Book add(6000, protect ? Waiting::Exit : Waiting::None, [=](Book& b) {
                if (!protect) b.close_held();
                b.enter("next", fits ? 3500 : 5000);
            });
            if (protect) {
                if (fits) ok &= check("F5b fits", add, 100, 1, {{"next", 0, 3500}}, 9500);
                else ok &= check("F5b refused", add, 100, 0, {}, 6000);
            } else {
                if (fits) ok &= check("F5a fits", add, 100, 1,
                                      {{close_id, 6000, 0}, {"next", 0, 3500}}, 3500);
                else ok &= check("F5a refused", add, 100, 0, {{close_id, 6000, 0}}, 0);
            }
        }
    }
    return ok;
}

// Measured on TradingView (2026-12-12), our own script: close, cancel and opposite entry in one calculation.
bool close_then_turn(double side, double open, bool fits) {
    enum class Action { Nothing, Cancel, Unknown, Late, Early, Internal, Move, Replace,
                        Repeat, SameExit, OtherExit };
    struct Row {
        const char* name;
        Waiting waiting;
        Action action;
        double funded, cut;
    };
    const Row rows[] = {
        {"exit", Waiting::Exit, Action::Cancel, 8, 3},
        {"stop", Waiting::Stop, Action::Cancel, 8, 3},
        {"nothing", Waiting::Exit, Action::Nothing, 5, 0},
        {"no exit", Waiting::None, Action::Nothing, 5, 0},
        {"unknown", Waiting::Exit, Action::Unknown, 5, 0},
        {"late", Waiting::Stop, Action::Late, 5, 0},
        {"early", Waiting::Exit, Action::Early, 5, 0},
        {"close name", Waiting::None, Action::Internal, 5, 0},
        {"move stop", Waiting::Stop, Action::Move, 5, 0},
        {"replace by limit", Waiting::Stop, Action::Replace, 5, 0},
        {"repeat close site", Waiting::None, Action::Repeat, 5, 0},
        {"repeat exit", Waiting::Exit, Action::SameExit, 5, 0},
        {"other exit", Waiting::Exit, Action::OtherExit, 5, 0},
    };
    bool ok = true;
    for (const auto& row : rows) {
        Book book(side * 3, row.waiting, [=](Book& b) {
            if (row.action == Action::Early) b.strategy_cancel("wait");
            b.close_held();
            if (row.action == Action::Repeat) b.close_held();
            if (row.action == Action::Cancel) b.strategy_cancel("wait");
            if (row.action == Action::Unknown) b.strategy_cancel("absent");
            if (row.action == Action::Internal) b.strategy_cancel(close_id);
            if (row.action == Action::Move)
                b.strategy_entry("wait", side < 0, missing, side > 0 ? 40 : 160, 1);
            if (row.action == Action::Replace)
                b.strategy_entry("wait", side < 0, side > 0 ? 160 : 40, missing, 1);
            if (row.action == Action::SameExit || row.action == Action::OtherExit)
                b.strategy_exit(row.action == Action::SameExit ? "wait" : "other",
                                "held", missing, side > 0 ? 50 : 150);
            b.enter("next", -side * (fits ? 5 : oversized));
            if (row.action == Action::Late) b.strategy_cancel("wait");
        });
        const auto label = std::string(fits ? "C-f " : "C-o ") + row.name
            + (side > 0 ? " long" : " short") + (open > 100 ? " up" : " down");
        const double opened = -side * (fits ? row.funded : row.cut);
        if (opened == 0) ok &= check(label, book, open, 0, {{close_id, 3, 0}}, 0);
        else ok &= check(label, book, open, 1, {{close_id, 3, 0}, {"next", 0, opened}}, opened);
    }
    return ok;
}

// Measured on TradingView (2026-12-12), our own script: first call, cancel and opposite entry in one calculation.
bool first_call(bool cancel, bool fits) {
    struct Row {
        const char* name;
        void (*first)(Book&);
        Expected fill;
        double funded, cut;
    };
    const Row rows[] = {
        {"close", [](Book& b) { b.close_held(); }, {close_id, 3, 0}, 5, 0},
        {"part", [](Book& b) { b.close_held(1); }, {close_id, 1, 0}, 7, 2},
        {"order", [](Book& b) { b.strategy_order("first", false, 1); }, {"first", 1, 0}, 7, 2},
        {"add", [](Book& b) { b.enter("first", 2); }, {"first", 0, 2}, 10, 5},
        {"turn", [](Book& b) { b.enter("first", -2); }, {"first", 3, -2}, 5, 0},
        {"cut turn", [](Book& b) { b.enter("first", -oversized); }, {"first", 3, 0}, 5, 0},
    };
    bool ok = true;
    for (const auto& row : rows) {
        Book book(3, cancel ? Waiting::Stop : Waiting::Exit, [=](Book& b) {
            row.first(b);
            if (cancel) b.strategy_cancel("wait");
            b.enter("next", fits ? -5 : -oversized);
        });
        const auto label = std::string(fits ? "D-f " : "D-o ") + row.name
            + (cancel ? " cancel" : " keep");
        const double order = cancel ? (fits ? 8 : 3) : (fits ? row.funded : row.cut);
        const double before = 3 - row.fill.closed + row.fill.opened;
        const double closed = std::min(order, std::max(0.0, before));
        if (order == 0) ok &= check(label, book, 100, 0, {row.fill}, before);
        else ok &= check(label, book, 100, 1,
                         {row.fill, {"next", closed, closed - order}}, before - order);
    }
    return ok;
}

// Measured on TradingView (2026-12-12), our own script: first call, cancel and opposite entry in one calculation.
// Observe the second close's claim before the first one settles.
bool second_close(bool cancel) {
    int claims = 0;
    double units = 0;
    Book book(3, Waiting::Stop, [&](Book& b) {
        b.close_held();
        if (cancel) b.strategy_cancel("wait");
        b.close_held(missing, 2);
        b.close_claims(claims, units);
    });
    const char* name = cancel ? "D close cancel close" : "D close close";
    if (!check(name, book, 100, 0, {{close_id, 3, 0}}, 0)) return false;
    const int expected = cancel ? 2 : 1;
    if (claims == expected && units == 3 * expected) return true;
    std::fprintf(stderr, "%s FAIL: claims %d/%d units %g/%d\n",
                 name, claims, expected, units, 3 * expected);
    return false;
}

// Measured on TradingView (2026-12-12), our own script: close, cancel and opposite entry in one calculation.
bool reset() {
    Book removed(3, Waiting::None, [](Book& b) {
        b.close_held();
        b.enter("add", 2);
        b.strategy_cancel("add");
        b.enter("next", -5);
    });
    bool ok = check("E1 cancel add", removed, 100, 1, {{close_id, 3, 0}, {"next", 0, -8}}, -8);

    Book once(3, Waiting::Stop, [](Book& b) {
        b.close_held();
        b.strategy_cancel("wait");
        b.enter("turn", -2);
        b.enter("next", -5);
    });
    ok &= check("E2 count from reset", once, 100, 1,
                {{close_id, 3, 0}, {"turn", 0, -5}, {"next", 0, -5}}, -10);

    Book all(3, Waiting::None, [](Book& b) {
        b.close_held();
        b.strategy_cancel_all();
        b.enter("next", -5);
    });
    ok &= check("E3 cancel all", all, 100, 1, {{"next", 3, -5}}, -5);

    return ok;
}

// Measured on TradingView (2026-12-12), our own script: first call, cancel and opposite entry in one calculation.
// E4 observes the same reset through the slots available for additions.
bool slots(bool close, bool cancel) {
    Book book(3, cancel ? Waiting::Exit : Waiting::None, [=](Book& b) {
        if (close) b.close_held();
        if (close && cancel) b.strategy_cancel("wait");
        b.enter("first", 2);
        if (!close && cancel) b.strategy_cancel("wait");
        b.enter("next", 1);
    });
    if (close && cancel)
        return check("E4 close cancel", book, 100, 0, {{close_id, 3, 0}, {"first", 0, 2}}, 2);
    if (close)
        return check("E4 close", book, 100, 1, {{close_id, 3, 0}, {"first", 0, 2}, {"next", 0, 1}}, 3);
    if (cancel)
        return check("E4 cancel", book, 100, 1, {{"first", 0, 2}, {"next", 0, 1}}, 6);
    return check("E4 held", book, 100, 0, {{"first", 0, 2}}, 5);
}

struct FlatRow {
    const char* name;
    double equity, tick, step, close;
    Bar next;
    bool buy;
    double qty, limit, stop;
    int placed;
    double opened, price;
    double default_units = missing;
    double percent = 100;
};

class FlatBook final : public Host {
public:
    explicit FlatBook(const FlatRow& r) : Host(Amount::DefaultEquity, false, 2, 100), row(r) {
        auto config = fixture_configuration();
        config.initial_capital = row.equity;
        config.default_qty_value = row.percent;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(row.tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", row.step);
        set_margin_call_enabled(false);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        sized = default_entry_qty(row.close);
        strategy_entry("entry", row.buy, row.limit, row.stop, row.qty);
        placed = pending_order_count();
    }

    const FlatRow& row;
    double sized = missing;
    int placed = -1;
};

bool flat_check(const FlatRow& row) {
    FlatBook book(row);
    const bool done = book.completed({flat(0, row.close), row.next});
    if (!done || book.placed < 0) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' call count %d/observed\n",
                     row.name, int(done), book.last_error().c_str(), book.placed);
        return false;
    }
    const auto* fill = book.only_fill("entry");
    const std::size_t count = row.opened != 0;
    if ((std::isnan(row.default_units) || book.sized == row.default_units)
        && book.placed == row.placed && book.pending_order_count() == 0
        && book.fills.size() == count && book.live_position_size() == row.opened
        && (!count || (fill && fill->bar == 1 && fill->price == row.price
                       && fill->opened == row.opened && fill->closed == 0))) return true;
    std::fprintf(stderr, "%s FAIL: default %.17g/%.17g placed %d/%d pending %d/0 fills %zu/%zu "
                 "position %.17g/%.17g price %.17g/%.17g%s\n", row.name, book.sized,
                 row.default_units, book.placed, row.placed, book.pending_order_count(),
                 book.fills.size(), count, book.live_position_size(), row.opened,
                 fill ? fill->price : missing, row.price,
                 book.fills.size() == count ? "" : "; fill details NOT COMPARED");
    return false;
}

bool rounding() {
    constexpr double price = 158429 * 0.01;
    // Measured on TradingView (2026-12-12), our own script.
    // R1: 1050595.773 buys 663.1335. Rounded cost exceeds the raw equity.
    bool ok = flat_check({"R1", 1050595.7726900012, 0.01, 0.0001, price, flat(1, price),
                          true, missing, missing, missing, 0, 0, missing, 663.1335});
    // Measured on TradingView (2026-12-12), our own script.
    // R2: the same quantity fits with funds on the rounded side of the boundary.
    ok &= flat_check({"R2", 1050595.8, 0.01, 0.0001, price, flat(1, price),
                      true, missing, missing, missing, 1, 663.1335, price, 663.1335});
    // Measured on TradingView (2026-12-12), our own reading of a recorded case.
    // R3: cost 10000 exceeds equity only at the fill. The rounded price budget is 100.
    ok &= flat_check({"R3", 9999.9999999, 1, 1, 99, flat(1, 100),
                      true, 100, missing, missing, 1, 100, 100});
    return ok;
}

bool quotes() {
    const Bar touch = bar(1, 112, 114, 98, 100);
    // Measured on TradingView (2026-12-12), our own script.
    // Q1: sized at 100, accepted there, then tested at 110 on the downward leg.
    bool ok = flat_check({"Q1 percent", 1000, 1, 1, 100, touch,
                          false, missing, missing, 110, 1, 0, missing, 10});
    ok &= flat_check({"Q1 one less", 1000, 1, 1, 100, touch,
                      false, 9, missing, 110, 1, -9, 110});
    // Measured on TradingView (2026-12-12), our own script.
    // Q2 and Q3: the open supplies the price for either marketable order.
    for (bool buy : {false, true}) {
        for (double qty : {10.0, missing}) {
            for (double open : {99.0, 100.0, 101.0}) {
                const auto name = std::string(buy ? "Q3 limit" : "Q2 stop")
                    + (std::isnan(qty) ? " percent " : " fixed ") + std::to_string(int(open));
                const double units = open > 100 ? 0 : (buy ? 10 : -10);
                ok &= flat_check({name.c_str(), 1000, 1, 1, 100, flat(1, open), buy,
                                  qty, buy ? 110 : missing, buy ? missing : 110,
                                  1, units, units ? open : missing, 10});
            }
        }
    }
    // Measured on TradingView (2026-12-12), our own script.
    // Q4: a resting buy stop must already fit at its level when called.
    ok &= flat_check({"Q4", 1000, 1, 1, 100, touch, true, 10, missing, 110, 0, 0, missing});
    // Derived from the rule, not measured. Once activated, the limit waits for the dip.
    ok &= flat_check({"stop-limit", 1000, 1, 1, 100, touch, true, 10, 110, 100, 1, 10, 110});
    return ok;
}

// At the signal one unit is 0.0005 percent of the account.
constexpr double capital = 20'000'000;
constexpr double lot = 80'000;

struct TurnRow {
    const char* name;
    double percent, open, placed, filled;
};

class WaitingAdd final : public Host {
public:
    WaitingAdd(const TurnRow& row, double side, bool follow, bool protect)
        : Host(Amount::DefaultEquity, false, 2, 100), side(side), follow(follow), protect(protect) {
        auto config = fixture_configuration();
        config.initial_capital = capital;
        config.default_qty_value = row.percent;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_margin_call_enabled(false);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("held", side > 0, missing, missing, lot);
        if (last_bar == 1 && protect)
            strategy_exit("exit", "held", missing, side > 0 ? 90 : 110);
        if (last_bar != 2) return;
        before = live_position_size();
        resting = pending_order_count();
        strategy_entry("add", side > 0, missing, missing, lot);
        strategy_entry("turn", side < 0);
        if (follow) strategy_entry("later", side < 0, missing, missing, 5);
        for (const auto& item : native_working_requests()) {
            const auto& request = item.definition->request;
            const auto* amount = std::get_if<no::Transact>(&request.intent);
            const double placed = amount ? amount->signed_units : missing;
            if (request.label == "turn") turn += placed;
            if (request.label == "later") later += placed;
        }
    }

    const double side;
    const bool follow, protect;
    double before = missing, turn = 0, later = 0;
    int resting = -1;
};

enum class Protection { None, Live, Suspended };

bool waiting_turn(const TurnRow& row, double side, double later,
                  Protection protection = Protection::None) {
    const bool touch = protection != Protection::None;
    const bool protect = later != 0 || touch;
    const auto name = std::string(row.name) + (side > 0 ? " long" : " short")
        + (touch ? " exit" : "");
    WaitingAdd book(row, side, later != 0, protect);
    const Bar next = touch ? bar(3, row.open, 112, 88, 100) : flat(3, row.open);
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100), next});
    const auto* seed = book.only_fill("held");
    const auto* add = book.only_fill("add");
    if (!done || !seed || seed->opened != side * lot || seed->bar != 1
        || book.before != side * lot || book.resting != int(protect)) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' seed %g/%g "
                     "bar %d/1 held %g/%g resting %d/%d\n", name.c_str(), int(done),
                     book.last_error().c_str(), seed ? seed->opened : missing, side * lot,
                     seed ? seed->bar : -1, book.before, side * lot, book.resting, int(protect));
        return false;
    }
    // Opposite sides can trade in either order. Count the whole transaction,
    // including units that closed a lot before the rest opened.
    const auto matches = [&](const char* id, double amount) {
        const auto* f = book.only_fill(id);
        return amount == 0 ? !f : f && f->bar == 3 && f->price == row.open
            && f->closed + std::abs(f->opened) == amount;
    };
    const auto* exit = book.only_fill("exit");
    const double closed = protection == Protection::Live ? lot : 0;
    const double expected = side * (2 * lot - row.filled - later - closed);
    const std::size_t count = 2 + (row.filled != 0) + (later != 0) + (closed != 0);
    if (book.turn == -side * row.placed && book.later == -side * later
        && book.fills.size() == count && matches("add", lot)
        && matches("turn", row.filled) && matches("later", later)
        && (closed == 0 ? !exit : exit && exit->bar == 3 && exit->closed == closed
            && exit->opened == 0 && exit->price == (side > 0 ? 90 : 110))
        && book.live_position_size() == expected) return true;
    std::fprintf(stderr, "%s FAIL: turn %g/%g later %g/%g fills %zu/%zu add %g/%g "
                 "exit %g/%g position %g/%g%s\n", name.c_str(), book.turn, -side * row.placed,
                 book.later, -side * later, book.fills.size(), count,
                 add ? add->closed + std::abs(add->opened) : 0, lot, exit ? exit->closed : 0,
                 closed, book.live_position_size(), expected,
                 book.fills.size() == count ? "" : "; fill details NOT COMPARED");
    return false;
}

bool waiting_additions(double side) {
    // Measured on TradingView (2026-12-12), our own script.
    // W1 through W3: 280000 less the filled 80000 fits at 100, not at 101.
    bool ok = waiting_turn({"W1", 60, 100, 280000, 280000}, side, 0);
    ok &= waiting_turn({"W2", 60, 101, 280000, 0}, side, 0);
    ok &= waiting_turn({"W3", 60.0005, 99, 0, 0}, side, 0);
    // Measured on TradingView (2026-12-12), our own script.
    ok &= flat_check({side > 0 ? "W4 long" : "W4 short", capital, 1, 1, 100, flat(1, 99),
                      side > 0, missing, missing, missing, 0, 0, missing, 200001, 100.0005});
    // Measured on TradingView (2026-12-12), our own script.
    // W5 and W6: observe the later order and, without that order taking
    // the held lot, let the path reach its protective stop.
    const TurnRow refused{"W5", 60.0005, 99, 0, 0};
    const TurnRow declined{"W6", 60, 101, 280000, 0};
    ok &= waiting_turn(refused, side, 160005);
    ok &= waiting_turn(refused, side, 0, Protection::Live);
    ok &= waiting_turn(declined, side, 5);
    ok &= waiting_turn(declined, side, 0, Protection::Suspended);
    // Measured on TradingView (2026-12-12), our own script.
    // W7: the close is a fixed 160000, leaving no projected units for the next call.
    ok &= waiting_turn({"W7", 100.0005, 100, 160000, 160000}, side, 5);
    return ok;
}
} // namespace

int main() {
    bool ok = funds();
    ok &= rounding();
    ok &= quotes();
    for (double side : {-1.0, 1.0}) ok &= waiting_additions(side);
    for (bool fits : {false, true}) {
        for (double side : {-1.0, 1.0})
            for (double open : {90.0, 110.0})
                ok &= close_then_turn(side, open, fits);
        for (bool cancel : {false, true}) ok &= first_call(cancel, fits);
    }
    for (bool cancel : {false, true}) {
        ok &= second_close(cancel);
        for (bool close : {false, true}) ok &= slots(close, cancel);
    }
    ok &= reset();
    return ok ? 0 : 1;
}
