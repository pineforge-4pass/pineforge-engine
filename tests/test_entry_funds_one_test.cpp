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

    Book(double units, Waiting waiting, Calls calls, double margin = 100)
        : Host(Amount::Fixed, false, 2, margin), held(units), waiting(waiting), calls(calls) {
        auto config = fixture_configuration();
        config.initial_capital = 1'000'000;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void enter(const char* id, double units) {
        strategy_entry(id, units > 0, missing, missing, std::abs(units));
    }

    void close_held(double units = missing, std::uint64_t site = 1) {
        strategy_close("held", "", units, missing, false, site);
    }

    int pending(const char* id) const {
        int count = 0;
        for (int i = 0; i < pending_order_count(); ++i) {
            pf_pending_order_v1_t row{};
            if (pending_intent_view().copy_v1(i, &row)) return -1;
            count += std::string(row.id) == id;
        }
        return count;
    }

    void close_claims(int& count, double& units) const {
        for (int i = 0; i < pending_order_count(); ++i) {
            pf_pending_order_v1_t row{};
            if (pending_intent_view().copy_v1(i, &row)) { units = missing; return; }
            if (std::string(row.id) != close_id) continue;
            ++count;
            units += row.qty;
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

    // F4. Derived, not measured. The second buy costs (9300 - 1000) * 120
    // = 996000. The first buy's loss of 20000 cannot debit the second order.
    const auto buys = [](Book& b) {
        b.enter("first", 100);
        b.enter("next", 9300);
    };
    Book pair(-1000, Waiting::None, buys, 0);
    // expectation corrected: 100 -> 9400, because both buys use the equity at their call.
    ok &= check("F4", pair, 120, 1, {{"first", 1000, 100}, {"next", 0, 9300}}, 9400);
    // Rule 21b: 148000 short at 120 calls 4932. Cutting the first 100
    // leaves a second call for 4532, capped at the remaining 4468.
    // Both margin fills and the flat position were re-pinned without a reading.
    Book funded_pair(-1000, Waiting::None, buys);
    ok &= check("F4 with margin", funded_pair, 120, 1,
                {{"first", 1000, 100}, {"next", 0, 9300},
                 // Rule 21c: each issue takes a number.
                 {"__margin_call__", 4932, 0}, {"__margin_call__", 4468, 0}}, 0);

    // F5. Derived from the rule, not measured. Neither waiting close releases margin.
    // The buy fills before the close's sell: recorded on TradingView (2026-12-12)
    // with a third order. With these two alone the list of trades is the same.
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
                                      {{"next", 0, 3500}, {close_id, 6000, 0}}, 3500);
                else ok &= check("F5a refused", add, 100, 0, {{close_id, 6000, 0}}, 0);
            }
        }
    }
    return ok;
}

// Recorded on TradingView (2026-12-13), our own script: a close and an
// opposite entry at one open use the balance at the entry's calling close.
bool separate_close_funds() {
    // The gain from the first fill would cover 8400 * 120; the calling
    // balance cannot. The named close trades alone.
    Book gain(1000, Waiting::None, [](Book& b) {
        b.close_held();
        b.enter("next", -9400);
    });
    bool ok = check("close gain", gain, 120, 1, {{close_id, 1000, 0}}, 0);

    // The loss on the short would leave too little for 8300 * 120.
    const auto close_and_buy = [](Book& b) {
        b.close_held();
        b.enter("next", 9300);
    };
    Book loss(-1000, Waiting::None, close_and_buy, 0);
    ok &= check("close loss", loss, 120, 1, {{close_id, 1000, 0}, {"next", 0, 9300}}, 9300);
    // The entry still buys 9300. Rule 21b then sells 4 * floor(136000 / 120).
    // Margin sale and remaining long re-pinned without a reading.
    Book loss_margin(-1000, Waiting::None, close_and_buy);
    ok &= check("close loss with margin", loss_margin, 120, 1,
                {{close_id, 1000, 0}, {"next", 0, 9300}, {"__margin_call__", 4532, 0}}, 4768);

    // Only the seed's ticket has been paid at the call. The close ticket
    // would take the balance below the cost of 9999 units at the open.
    const auto close_and_sell = [](Book& b) {
        b.close_held();
        b.enter("next", -10000);
    };
    Book fee(1, Waiting::None, close_and_sell, 0);
    source::StrategyOverrides settings;
    settings.initial_capital = 1'000'200;
    settings.commission_type = static_cast<int>(pineforge::CommissionType::CASH_PER_ORDER);
    settings.commission_value = 200;
    fee.set_strategy_override(settings);
    ok &= check("close ticket", fee, 100, 1, {{close_id, 1, 0}, {"next", 0, -10000}}, -10000);
    // The two new fees leave a 400 deficit at the open, after the full sell.
    // Margin buy and remaining short re-pinned without a reading.
    Book fee_margin(1, Waiting::None, close_and_sell);
    fee_margin.set_strategy_override(settings);
    ok &= check("close fee with margin", fee_margin, 100, 1,
                {{close_id, 1, 0}, {"next", 0, -10000}, {"__margin_call__", 16, 0}}, -9984);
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

// Recorded on TradingView (2026-12-13), FIFO closes: after a cancel both closes fill and the second opens the other side.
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
    const bool fills_match = cancel
        ? check(name, book, 100, 0, {{close_id, 3, 0}, {close_id, 0, -3}}, -3)
        : check(name, book, 100, 0, {{close_id, 3, 0}}, 0);
    if (!fills_match) return false;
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
// Derived, not measured: at the open the buys fill before the close's sell.
bool slots(bool close, bool cancel) {
    Book book(3, cancel ? Waiting::Exit : Waiting::None, [=](Book& b) {
        if (close) b.close_held();
        if (close && cancel) b.strategy_cancel("wait");
        b.enter("first", 2);
        if (!close && cancel) b.strategy_cancel("wait");
        b.enter("next", 1);
    });
    if (close && cancel)
        return check("E4 close cancel", book, 100, 0, {{"first", 0, 2}, {close_id, 3, 0}}, 2);
    if (close)
        return check("E4 close", book, 100, 1, {{"first", 0, 2}, {"next", 0, 1}, {close_id, 3, 0}}, 3);
    if (cancel)
        return check("E4 cancel", book, 100, 1, {{"first", 0, 2}, {"next", 0, 1}}, 6);
    return check("E4 held", book, 100, 0, {{"first", 0, 2}}, 5);
}

// Derived, not measured: a price away from this bar cannot take the one
// remaining slot. A market order of the same size does (the held row above).
bool waiting_prices() {
    bool ok = true;
    for (double side : {-1.0, 1.0}) {
        for (bool stop : {false, true}) {
            int waiting = -1;
            Book book(side * 3, Waiting::None, [=, &waiting](Book& b) {
                b.strategy_entry("rest", side > 0, stop ? missing : 100 - 10 * side,
                                 stop ? 100 + 10 * side : missing, 2);
                waiting = b.pending("rest");
                b.enter("next", side);
            });
            const auto label = std::string(stop ? "waiting stop" : "waiting limit")
                + (side > 0 ? " long" : " short");
            ok &= check(label, book, 100, 1, {{"next", 0, side}}, 4 * side);
            if (waiting != 1) {
                std::fprintf(stderr, "%s NOT COMPARED: orders waiting before add %d/1\n",
                             label.c_str(), waiting);
                ok = false;
            }
        }
    }
    return ok;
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
    double default_value = 100;
    int slip = 0;
    bool raw_order = false;
    QtyType basis = QtyType::PERCENT_OF_EQUITY;
    double commission = 0;
    double sizing_price = missing;
};

class FlatBook final : public Host {
public:
    FlatBook(const FlatRow& r, double margin) : Host(Amount::DefaultEquity, false, 2, margin), row(r) {
        auto config = fixture_configuration();
        config.initial_capital = row.equity;
        config.default_qty_type = static_cast<int>(row.basis);
        config.default_qty_value = row.default_value;
        config.commission_type = static_cast<int>(pineforge::CommissionType::PERCENT);
        config.commission_value = row.commission;
        config.slippage = row.slip;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(row.tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", row.step);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        sized = default_entry_qty(row.close);
        if (row.raw_order) strategy_order("entry", row.buy, row.qty, row.limit, row.stop);
        else strategy_entry("entry", row.buy, row.limit, row.stop, row.qty);
        placed = pending_order_count();
        if (std::isfinite(row.sizing_price)) {
            pf_pending_order_v1_t order{};
            if (placed == 1 && !pending_intent_view().copy_v1(0, &order)
                && std::string(order.id) == "entry") frozen = order.qty;
        }
    }

    const FlatRow& row;
    double sized = missing;
    double frozen = missing;
    int placed = -1;
};

struct MarginClose {
    double units = 0;
    double price = missing;
};

bool flat_check(const FlatRow& row, double margin = 100, MarginClose close = {}) {
    FlatBook book(row, margin);
    const bool done = book.completed({flat(0, row.close), row.next});
    if (!done || book.placed < 0) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' call count %d/observed\n",
                     row.name, int(done), book.last_error().c_str(), book.placed);
        return false;
    }
    if (std::isfinite(row.sizing_price) && book.frozen != std::abs(row.opened)) {
        std::fprintf(stderr, "%s FAIL: at call (basis %g) units %g/%g placed %d/%d; "
                     "fill details NOT COMPARED\n", row.name, row.sizing_price,
                     book.frozen, std::abs(row.opened), book.placed, row.placed);
        return false;
    }
    const auto* fill = book.only_fill("entry");
    const auto* cut = book.only_fill("__margin_call__");
    const std::size_t count = (row.opened != 0) + (close.units != 0);
    const double position = row.opened - std::copysign(close.units, row.opened);
    if ((std::isnan(row.default_units) || book.sized == row.default_units)
        && book.placed == row.placed && book.pending_order_count() == 0
        && book.fills.size() == count && book.live_position_size() == position
        && (!close.units || (cut && cut == &book.fills.back() && cut->bar == 1
                             && cut->closed == close.units && cut->opened == 0
                             && cut->price == close.price))
        && (!count || (fill && fill->bar == 1 && fill->price == row.price
                       && fill->opened == row.opened && fill->closed == 0))) return true;
    std::fprintf(stderr, "%s FAIL: default %.17g/%.17g placed %d/%d pending %d/0 fills %zu/%zu "
                 "position %.17g/%.17g price %.17g/%.17g%s\n", row.name, book.sized,
                 row.default_units, book.placed, row.placed, book.pending_order_count(),
                 book.fills.size(), count, book.live_position_size(), position,
                 fill ? fill->price : missing, row.price,
                 book.fills.size() == count ? "" : "; fill details NOT COMPARED");
    return false;
}

// Keep the complete entry at zero margin. At full margin the very same
// order must pass its price test before the account can close any units.
bool flat_with_margin(const FlatRow& row, MarginClose close) {
    return flat_check(row, 0) && flat_check(row, 100, close);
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
    // Margin sale and remaining long re-pinned without a reading.
    ok &= flat_with_margin({"R3", 9999.9999999, 1, 1, 99, flat(1, 100),
                            true, 100, missing, missing, 1, 100, 100}, {1, 100});
    // Recorded on TradingView (sub-step reading): a size is cut down to whole steps.
    ok &= flat_check({"fixed just below three steps", 1000, 1, 1, 100, flat(1, 100),
                      true, missing, missing, missing, 1, 2, 100, 2, 2.999999997,
                      0, false, QtyType::FIXED});
    // Rule 18c: the decimal request is below 0.9 even though it equals the binary product of three steps.
    ok &= flat_check({"fixed below three steps of 0.3", 1000, 1, 0.3, 100, flat(1, 100),
                      true, missing, missing, missing, 1, 0.6, 100, 0.6, 0.8999999999999999,
                      0, false, QtyType::FIXED});
    return ok;
}

// Measured on TradingView (2026-12-12), our own reading of a recorded case.
// T1: 800.5 ticks becomes 801. Cost 1001250 exceeds the account by 0.0001,
// whereas pricing at the raw close would cost only 1000625.
bool half_tick() {
    constexpr double tick = 0.125, raw = 800.5 * tick, mark = 801 * tick;
    constexpr double equity = 1'001'249.9999;
    Book turn(-3, Waiting::None, [](Book& b) { b.enter("next", 10000); });
    source::StrategyOverrides settings;
    settings.initial_capital = equity;
    turn.set_strategy_override(settings);
    turn.set_syminfo_mintick(tick);
    const bool done = turn.completed({flat(0, mark), flat(1, mark),
                                      bar(2, mark, mark, 100, raw), flat(3, 100)});
    const auto* seed = turn.only_fill("held");
    if (!done || !seed || seed->price != mark || seed->opened != -3 || turn.before != -3) {
        std::fprintf(stderr, "T1 NOT COMPARED: completed %d/1 error '%s'/'' price %g/%g "
                     "seed %g/-3 held %g/-3\n", int(done), turn.last_error().c_str(),
                     seed ? seed->price : missing, mark, seed ? seed->opened : missing, turn.before);
        return false;
    }
    const auto* fill = turn.only_fill("next");
    bool ok = turn.placed == 1 && turn.fills.size() == 2 && fill && fill->bar == 3
        && fill->price == 100 && fill->closed == 3 && fill->opened == 0
        && turn.live_position_size() == 0;
    if (!ok)
        std::fprintf(stderr, "T1 FAIL: placed %d/1 fills %zu/2 closed %g/3 opened %g/0 position %g/0\n",
                     turn.placed, turn.fills.size(), fill ? fill->closed : missing,
                     fill ? fill->opened : missing, turn.live_position_size());
    // Measured on TradingView (2026-12-12), our own reading of a recorded case.
    // T2: the same cost from flat leaves no transaction for the better open.
    ok &= flat_check({"T2", equity, tick, 1, raw, flat(1, 100),
                      true, 10000, missing, missing, 0, 0, missing});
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
    // Margin sale and remaining long re-pinned without a reading.
    ok &= flat_with_margin({"stop-limit", 1000, 1, 1, 100, touch, true, 10, 110, 100, 1, 10, 110},
                           {4, 98});
    return ok;
}

bool slipped_sizes() {
    const Bar reach = bar(1, 1000, 1008, 992, 1000);
    bool ok = true;
    for (const bool raw : {false, true}) {
        const auto run = [&](const char* name, double percent, double stop,
                             double opened, double price, MarginClose close = {}) {
            const auto label = std::string(name) + (raw ? " order" : " entry");
            const FlatRow row{label.c_str(), 1'000'000, 1, 1, 1000, reach, opened > 0,
                              missing, missing, stop, 1, opened, price, missing, percent, 2, raw};
            return close.units ? flat_with_margin(row, close) : flat_check(row);
        };
        // Measured on TradingView (2026-12-12), our own script.
        // K1: 100 percent buys 994 at the slipped level, 998 at the slipped close.
        ok &= run("K1 resting buy", 100, 1004, 994, 1006);
        // Measured on TradingView (2026-12-12), our own script.
        ok &= run("K1 passed buy", 100, 996, 998, 1002);
        // Measured on TradingView (2026-12-12), our own script.
        // K2 also covers the two Z1 sells with stops. Each costs less than
        // the account at the bare close, including the resting sell.
        // Margin buy and remaining short re-pinned without a reading.
        ok &= run("K2 Z1 resting sell", 99, 996, -995, 994, {64, 1010});
        // Measured on TradingView (2026-12-12), our own script.
        // Margin buy and remaining short re-pinned without a reading.
        ok &= run("K2 Z1 passed sell", 99, 1004, -991, 998, {32, 1010});
        // Measured on TradingView (2026-12-12), our own script.
        ok &= run("Z1 market buy", 99, missing, 988, 1002);
        // Measured on TradingView (2026-12-12), our own script.
        // Margin buy and remaining short re-pinned without a reading.
        ok &= run("Z1 market sell", 99, missing, -991, 998, {32, 1010});
        // Measured on TradingView (2026-12-12), our own script.
        ok &= run("Z1 passed buy", 99, 996, 988, 1002);
        // Measured on TradingView (2026-12-12), our own script.
        ok &= run("Z1 resting buy", 99, 1004, 984, 1006);
    }
    return ok;
}

// Recorded on TradingView (2026-12-13), our own script: a cash size is fixed at the call at the price the order would get.
// Recorded on TradingView (2026-12-13), our own percentage script: the
// percentage size reserves its fee at the same price as the cash size.
bool prices_at_call() {
    constexpr double equity = 1'000'000, money = 500'000, close = 100;
    bool ok = true;
    for (const double side : {-1.0, 1.0}) {
        const double away = close + 5 * side;
        const double better = close - 5 * side;
        const double gap = close + 8 * side;
        const double improvement = close - 8 * side;
        for (const QtyType type : {QtyType::CASH, QtyType::PERCENT_OF_EQUITY}) {
            const bool cash = type == QtyType::CASH;
            const auto run = [&](const char* name, double limit, double stop, double quote,
                                 double open, double fill, double commission = 0.05) {
                const auto label = std::string(name) + (side > 0 ? " buy" : " sell")
                    + (cash ? " cash" : " percent") + (commission ? " with fee" : " no fee");
                const double gross = quote * (cash ? 1.0 : 1.0 + commission / 100.0);
                const double units = std::floor(money / gross);
                return flat_check({label.c_str(), equity, 1, 1, close, flat(1, open), side > 0,
                                   missing, limit, stop, 1, side * units, fill, missing,
                                   cash ? money : 50.0, 1, false, type, commission, quote});
            };
            ok &= run("market", missing, missing, close + side, gap, gap + side);
            ok &= run("passed stop", missing, better, close + side, gap, gap + side);
            ok &= run("resting stop", missing, away, away + side, gap, gap + side);
            ok &= run("resting limit", better, missing, better, improvement, improvement);
            ok &= run("marketable limit", away, missing, close, improvement, improvement);
            ok &= run("resting stop-limit", close + 10 * side, away, away, gap, gap);
            // Derived, not measured: the fee-free percentage still uses the slipped stop.
            if (!cash) ok &= run("resting stop", missing, away, away + side, gap, gap + side, 0);
        }
    }
    return ok;
}

class LimitPair final : public Host {
public:
    LimitPair(QtyType type, bool buy_first)
        : Host(Amount::DefaultEquity, false, 2, 100), buy_first(buy_first) {
        auto config = fixture_configuration();
        config.initial_capital = 100'000;
        config.default_qty_type = static_cast<int>(type);
        config.default_qty_value = type == QtyType::CASH ? config.initial_capital : 100;
        config.commission_type = static_cast<int>(pineforge::CommissionType::PERCENT);
        config.commission_value = 0.05;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        for (bool buy : {buy_first, !buy_first})
            strategy_entry(buy ? "buy" : "sell", buy, buy ? 101 : 99);
        placed = pending_order_count();
    }

    void on_native_margin_call(const no::MarginCallEvent&) override { ++calls; }

    const bool buy_first;
    int placed = -1, calls = 0;
};

// Recorded on TradingView (2026-12-13), our own script: two opposite limits
// trade independently at one open. Even a first fill short by its fee
// gets no margin call between the two fills.
bool opposite_limits() {
    bool ok = true;
    for (const auto type : {QtyType::CASH, QtyType::PERCENT_OF_EQUITY}) {
        const double units = type == QtyType::CASH ? 1000 : 999;
        for (bool buy_first : {true, false}) {
            LimitPair book(type, buy_first);
            const bool done = book.completed({flat(0, 100), flat(1, 100)});
            const auto label = std::string(type == QtyType::CASH ? "cash" : "percent")
                + (buy_first ? " buy first" : " sell first");
            if (!done || book.placed != 2 || book.fills.size() != 2) {
                std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' placed %d/2 "
                             "fills %zu/2 margin calls %d/0\n", label.c_str(), int(done),
                             book.last_error().c_str(), book.placed, book.fills.size(), book.calls);
                ok = false;
                continue;
            }
            const auto& buy = book.fills[0];
            const auto& sell = book.fills[1];
            if (buy.id == "buy" && sell.id == "sell" && buy.bar == 1 && sell.bar == 1
                && buy.phase == NativePathPhase::Open && sell.phase == NativePathPhase::Open
                && buy.price == 100 && sell.price == 100 && buy.opened == units && buy.closed == 0
                && sell.opened == 0 && sell.closed == units && book.calls == 0
                && book.live_position_size() == 0 && book.pending_order_count() == 0) continue;
            std::fprintf(stderr, "%s FAIL: first %s/buy opened %g/%g second %s/sell closed %g/%g "
                         "margin calls %d/0 position %g/0 pending %d/0\n", label.c_str(),
                         buy.id.c_str(), buy.opened, units, sell.id.c_str(), sell.closed, units,
                         book.calls, book.live_position_size(), book.pending_order_count());
            ok = false;
        }
    }
    return ok;
}

bool slipped_flat() {
    // Measured on TradingView (2026-12-12), our own script.
    // X1: 9900 fits exactly at 101; one more tick refuses the entire fill.
    bool ok = flat_check({"X1 exact", 999900, 1, 1, 100, flat(1, 100),
                          true, 9900, missing, missing, 1, 9900, 101, missing, 100, 1});
    // Measured on TradingView (2026-12-12), our own script.
    ok &= flat_check({"X1 gap", 999900, 1, 1, 100, flat(1, 101),
                      true, 9900, missing, missing, 1, 0, missing, missing, 100, 1});
    // Measured on TradingView (2026-12-12), our own script.
    // X2: the better opening quote cannot rescue a failed price at the call.
    ok &= flat_check({"X2", 999900, 1, 1, 100, flat(1, 99),
                      true, 9999, missing, missing, 0, 0, missing, missing, 100, 1});
    // Measured on TradingView (2026-12-12), our own script.
    // X3: the sell fits at 99 but not at the bare close of 100.
    ok &= flat_check({"X3", 999900, 1, 1, 100, flat(1, 99),
                      false, 10100, missing, missing, 0, 0, missing, missing, 100, 1});
    // Measured on TradingView (2026-12-12), our own script.
    // X4: a bare open of 101 books at 100. At 102 even the slipped price fails.
    // Margin buy and remaining short re-pinned without a reading.
    ok &= flat_with_margin({"X4 exact", 999900, 1, 1, 100, flat(1, 101),
                            false, 9999, missing, missing, 1, -9999, 100, missing, 100, 1},
                           {792, 102});
    // Measured on TradingView (2026-12-12), our own script.
    ok &= flat_check({"X4 gap", 999900, 1, 1, 100, flat(1, 102),
                      false, 9999, missing, missing, 1, 0, missing, missing, 100, 1});
    // Measured on TradingView (2026-12-12), our own script.
    // X5: cost fits but the buy would trade at 102.
    ok &= flat_check({"X5", 999900, 1, 1, 100, flat(1, 101),
                      true, 9999, missing, 101, 0, 0, missing, missing, 100, 1});
    // Measured on TradingView (2026-12-12), our own script.
    ok &= flat_check({"100 percent sell", 999900, 1, 1, 100, flat(1, 99),
                      false, missing, missing, missing, 0, 0, missing, missing, 100, 1});
    return ok;
}

struct SlippedTurn {
    const char* name;
    bool buy;
    double qty, open;
    int placed;
    double position;
    double margin = 100;
    MarginClose close = {};
};

class TurnBook final : public Host {
public:
    explicit TurnBook(const SlippedTurn& row)
        : Host(Amount::DefaultEquity, false, 2, row.margin), row(row) {
        auto config = fixture_configuration();
        config.initial_capital = 999700;
        config.default_qty_value = 100;
        config.commission_value = 0;
        config.slippage = 1;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("seed", !row.buy, missing, missing, 200);
        if (last_bar != 2) return;
        equity = native_marked_equity(100);
        strategy_entry("turn", row.buy, missing, missing, row.qty);
        placed = pending_order_count();
    }
    const SlippedTurn& row;
    double equity = missing;
    int placed = -1;
};

bool slipped_turns() {
    // Seed fills at 99 for a long or 101 for a short. Its 200 open profit
    // brings equity to 999900 at the bare close of 100 in both directions.
    const SlippedTurn rows[] = {
        // Measured on TradingView (2026-12-12), our own script.
        {"Y1 down", false, 10100, 99, 1, 0},
        // Measured on TradingView (2026-12-12), our own script.
        {"Y1 up", false, 10100, 102, 1, 0},
        // Measured on TradingView (2026-12-12), our own script.
        {"Y2 down", true, 9999, 99, 0, -200},
        // Measured on TradingView (2026-12-12), our own script.
        {"Y2 up", true, 9999, 101, 0, -200},
        // Measured on TradingView (2026-12-12), our own script.
        {"Y3 exact", true, 9900, 100, 1, 9900, 0},
        // Measured on TradingView (2026-12-12), our own script.
        {"Y3 gap", true, 9900, 101, 1, -200},
        // Measured on TradingView (2026-12-12), our own script.
        {"Y4 sell", false, missing, 100, 1, 0},
        // Measured on TradingView (2026-12-12), our own script.
        {"Y4 buy", true, missing, 100, 1, 9900, 0},
        // The short closes at 101. With full margin the new long needs
        // 999900 against 999700. At the 100 mark the same 200 is missing.
        // Both margin sales and remaining longs were re-pinned without a reading.
        {"Y3 exact with margin", true, 9900, 100, 1, 9900, 100, {8, 99}},
        {"Y4 buy with margin", true, missing, 100, 1, 9900, 100, {8, 99}},
    };
    bool ok = true;
    for (const auto& r : rows) {
        const double seed_open = r.buy ? 102 : 98;
        const double held = r.buy ? -200 : 200;
        TurnBook book(r);
        const bool done = book.completed({flat(0, 100), flat(1, seed_open),
                                          flat(2, 100), flat(3, r.open)});
        const auto* seed = book.only_fill("seed");
        if (!done || !seed || seed->opened != held || seed->price != (r.buy ? 101 : 99)
            || book.equity != 999900) {
            std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' held %g/%g "
                         "seed price %g/%d equity %.17g/999900\n", r.name, int(done),
                         book.last_error().c_str(), seed ? seed->opened : missing, held,
                         seed ? seed->price : missing, r.buy ? 101 : 99, book.equity);
            ok = false;
            continue;
        }
        const auto* fill = book.only_fill("turn");
        const auto* cut = book.only_fill("__margin_call__");
        const bool traded = r.position != held;
        const double price = r.open + (r.buy ? 1 : -1);
        const auto count = 1u + traded + (r.close.units != 0);
        const double remaining = r.position - std::copysign(r.close.units, r.position);
        if (book.placed == r.placed && book.fills.size() == count
            && book.live_position_size() == remaining && book.pending_order_count() == 0
            && (!r.close.units || (cut && cut == &book.fills.back() && cut->bar == 3
                                   && cut->closed == r.close.units && cut->opened == 0
                                   && cut->price == r.close.price))
            && (traded ? fill && fill->bar == 3 && fill->price == price
                            && fill->closed == 200 && fill->opened == r.position : !fill)) continue;
        std::fprintf(stderr, "%s FAIL: placed %d/%d fills %zu/%d position %g/%g price %g/%g "
                     "closed %g/%d pending %d/0%s\n", r.name, book.placed, r.placed, book.fills.size(),
                     int(count), book.live_position_size(), remaining, fill ? fill->price : missing,
                     traded ? price : missing, fill ? fill->closed : 0, traded ? 200 : 0,
                     book.pending_order_count(), book.fills.size() == count
                         ? "" : "; fill details NOT COMPARED");
        ok = false;
    }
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
        for (int i = 0; i < pending_order_count(); ++i) {
            pf_pending_order_v1_t order{};
            if (pending_intent_view().copy_v1(i, &order)) { turn = missing; return; }
            const double placed = order.is_long ? order.qty : -order.qty;
            if (std::string(order.id) == "turn") turn += placed;
            if (std::string(order.id) == "later") later += placed;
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
    ok &= separate_close_funds();
    ok &= waiting_prices();
    ok &= rounding();
    ok &= half_tick();
    ok &= quotes();
    ok &= slipped_sizes();
    ok &= prices_at_call();
    ok &= opposite_limits();
    ok &= slipped_flat();
    ok &= slipped_turns();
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
