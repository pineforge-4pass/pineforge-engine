#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

enum class Cancel { None, Turn, Other };

struct Row {
    const char* name;
    double first, second; // No second call when zero.
    double final_long;    // Signed position starting from a long holding.
    Cancel cancel = Cancel::None;
};

class HeldBook : public Host {
public:
    explicit HeldBook(bool is_long) : Host(Amount::Fixed, false, 1, 100), long_(is_long) {
        auto config = fixture_configuration();
        config.initial_capital = 1'000'000;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    bool play() {
        return completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100), flat(4, 100)});
    }

    double held = missing;
    const bool long_;
};

class Book final : public HeldBook {
public:
    Book(const Row& row, bool is_long, bool loop, bool protect)
        : HeldBook(is_long), row_(row), loop_(loop), protect_(protect) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("held", long_, missing, missing, 3);
        if (last_bar == 1) {
            if (protect_) strategy_exit("guard", "held", missing, long_ ? 90 : 110);
            if (row_.cancel == Cancel::Other)
                strategy_order("other", true, 1, 90);
        }
        if (last_bar != 2) return;
        held = live_position_size();
        guards = waiting("guard");
        if (loop_) {
            for (int i = 0; i < 2; ++i) {
                if (i == 1) between_calls();
                strategy_entry("S", !long_, missing, missing, i == 0 ? row_.first : row_.second);
            }
        } else {
            strategy_entry("S", !long_, missing, missing, row_.first);
            if (row_.second != 0) {
                between_calls();
                strategy_entry("S", !long_, missing, missing, row_.second);
            }
        }
        turns = waiting("S");
    }

    int guards = -1, turns = -1, first_turns = -1;
    int before_cancel = -1, after_cancel = -1;

private:
    int waiting(const char* id) {
        int count = 0;
        for (int i = 0; i < pending_order_count(); ++i) {
            pf_pending_order_v1_t order{};
            if (pending_intent_view().copy_v1(i, &order) != 0) return -1;
            if (std::string(order.id) == id) ++count;
        }
        return count;
    }

    void between_calls() {
        first_turns = waiting("S");
        if (row_.cancel == Cancel::None) return;
        const char* id = row_.cancel == Cancel::Turn ? "S" : "other";
        before_cancel = waiting(id);
        strategy_cancel(id);
        after_cancel = waiting(id);
    }

    const Row& row_;
    bool loop_, protect_;
};

bool check(const Row& row, bool is_long, bool loop, bool protect) {
    Book book(row, is_long, loop, protect);
    const bool done = book.play();
    const double side = is_long ? 1 : -1;
    const std::string label = std::string(row.name) + (is_long ? " long" : " short")
        + (loop ? " loop" : " direct") + (protect ? " guarded" : "");
    const int first = row.second == 0 ? -1 : 1;
    const bool cancel = row.cancel != Cancel::None;
    if (!done || book.held != side * 3 || book.guards != int(protect)
        || book.first_turns != first || book.before_cancel != (cancel ? 1 : -1)
        || book.after_cancel != (cancel ? 0 : -1)) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' held %g/%g "
                     "guards %d/%d first orders %d/%d cancel before %d/%d after %d/%d\n",
                     label.c_str(), int(done), book.last_error().c_str(), book.held, side * 3,
                     book.guards, int(protect), book.first_turns, first, book.before_cancel,
                     cancel ? 1 : -1, book.after_cancel, cancel ? 0 : -1);
        return false;
    }
    const auto* turn = book.only_fill("S");
    const double expected = side * row.final_long;
    const double units = turn ? std::abs(turn->closed) + std::abs(turn->opened) : missing;
    const bool ok = book.turns == 1 && book.fills.size() == 2 && turn && turn->bar == 3
        && units == 3 - row.final_long && book.live_position_size() == expected;
    std::printf("%s %s: waiting %d/1 fills %zu/2 turn bar %d/3 units %g/%g position %g/%g\n",
                ok ? "PASS" : "FAIL", label.c_str(), book.turns, book.fills.size(),
                turn ? turn->bar : -1, units, 3 - row.final_long, book.live_position_size(), expected);
    return ok;
}

// TradingView, 2026-12-12: repeated entry with a standing exit,
// case D, both sides. Reach the exit only after the turn has filled.
bool remainder_exit(bool is_long) {
    const Row row{"remainder", 2, 2, 1};
    Book book(row, is_long, false, true);
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100),
                                      bar(4, 100, 111, 89, 100), flat(5, 100)});
    const double held = is_long ? 3 : -3;
    if (!done || book.held != held || book.guards != 1 || book.first_turns != 1) {
        std::fprintf(stderr, "remainder NOT COMPARED: completed %d/1 held %g/%g "
                     "guards %d/1 first orders %d/1 error '%s'/''\n", int(done),
                     book.held, held, book.guards, book.first_turns, book.last_error().c_str());
        return false;
    }
    const auto* turn = book.only_fill("S");
    const auto* guard = book.only_fill("guard");
    const bool ok = turn && turn->bar == 3 && turn->closed == 2 && turn->opened == 0
        && (is_long ? !guard && book.fills.size() == 2 && book.live_position_size() == 1
                    : guard && book.fills.size() == 3 && guard->bar == 4
                      && guard->closed == 1 && guard->opened == 0 && book.live_position_size() == 0);
    std::printf("%s remainder %s: turn %g/2 guard %g/%d position %g/%d\n",
                ok ? "PASS" : "FAIL", is_long ? "long" : "short", turn ? turn->closed : missing,
                guard ? guard->closed : 0, int(!is_long), book.live_position_size(), int(is_long));
    return ok;
}

class PriceChange final : public HeldBook {
public:
    explicit PriceChange(bool same) : HeldBook(true), same_(same) {
        auto config = fixture_configuration();
        config.initial_capital = 1000;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0)
            strategy_entry("bid", true, same_ ? missing : 95, same_ ? 105 : missing, 1);
        if (last_bar == 1) {
            before = pending_order_count();
            strategy_entry("bid", true, missing, 120, 9);
            after = pending_order_count();
        }
    }
    int before = -1, after = -1;
private:
    bool same_;
};

// Derived, not measured: the new amount fits at the close (900),
// but not at its stop (1080). Only a matching shape keeps the old order.
bool price_change(bool same) {
    PriceChange book(same);
    if (!book.completed({flat(0, 100), flat(1, 100), bar(2, 100, 110, 90, 100), flat(3, 100)})
        || book.before != 1) {
        std::fprintf(stderr, "price change NOT COMPARED: bar %d/3 error '%s'/'' prior %d/1\n",
                     book.last_bar, book.last_error().c_str(), book.before);
        return false;
    }
    const auto* fill = book.only_fill("bid");
    const bool ok = book.after == int(same) && book.live_position_size() == int(same)
        && (same ? fill && fill->bar == 2 && fill->price == 105 && fill->opened == 1
                 : book.fills.empty());
    std::printf("%s price change %s: waiting %d/%d position %g/%d\n",
                ok ? "PASS" : "FAIL", same ? "same" : "different", book.after, int(same),
                book.live_position_size(), int(same));
    return ok;
}

class Sequence final : public HeldBook {
public:
    Sequence(bool is_long, int calls, bool last)
        : HeldBook(is_long), calls_(calls), last_(last) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("Seed", long_, missing, missing, 3);
        if (last_bar != 2) return;
        held = live_position_size();
        for (int call = 0; call < calls_; ++call)
            strategy_entry("First", !long_, missing, missing, 2);
        if (last_) strategy_entry("Last", !long_, missing, missing, 2);
        waiting = pending_order_count();
    }

    int waiting = -1;

private:
    int calls_;
    bool last_;
};

bool sequence(const char* name, bool is_long, int calls, bool last,
              double first_closed, double last_closed, double last_opened, double position) {
    Sequence book(is_long, calls, last);
    const double start = is_long ? 3 : -3;
    if (!book.play() || book.held != start) {
        std::fprintf(stderr, "%s NOT COMPARED: last bar %d/4 error '%s'/'' held %g/%g\n",
                     name, book.last_bar, book.last_error().c_str(), book.held, start);
        return false;
    }
    const auto* a = book.only_fill("First");
    const auto* b = book.only_fill("Last");
    const int orders = last_opened ? 2 : 1;
    const bool ok = book.waiting == orders && book.fills.size() == std::size_t(orders + 1)
        && a && a->bar == 3 && a->closed == first_closed && a->opened == 0
        && (last_opened ? b && b->bar == 3 && b->ordinal > a->ordinal
                          && b->closed == last_closed && b->opened == last_opened : !b)
        && book.live_position_size() == position;
    std::printf("%s %s: waiting %d/%d First closed %g/%g Last closed %g/%g "
                "opened %g/%g position %g/%g\n", ok ? "PASS" : "FAIL", name, book.waiting,
                orders, a ? a->closed : missing, first_closed, b ? b->closed : 0, last_closed,
                b ? b->opened : 0, last_opened, book.live_position_size(), position);
    return ok;
}
} // namespace

int main() {
    const Row rows[] = {
        // Measured on TradingView (2026-12-12), our own script: the same entry id called again in one calculation.
        {"H1 once", 5, 0, -5},
        // Measured on TradingView (2026-12-12), our own script: the same entry id called again in one calculation.
        {"H2 twice", 5, 5, -2},
        // Measured on TradingView (2026-12-12), our own script: the same entry id called again in one calculation.
        {"H3 flatten", 3, 3, 0},
        // Measured on TradingView (2026-12-12), our own script: the same entry id called again in one calculation.
        {"H4 reduce", 2, 2, 1},
        // Measured on TradingView (2026-12-12), our own script: the same entry id called again in one calculation.
        {"H5 smaller", 5, 3, 0},
        // Measured on TradingView (2026-12-12), our own script: the same entry id called again in one calculation.
        {"H5 larger", 3, 5, -2},
        // Derived, not measured: derived from the rule; no TradingView reading yet.
        {"H6 cancel turn, five", 5, 5, -5, Cancel::Turn},
        // Derived, not measured: derived from the rule; no TradingView reading yet.
        {"H6 cancel turn, three", 3, 3, -3, Cancel::Turn},
        // Derived, not measured: derived from the rule; no TradingView reading yet.
        {"H6 cancel other, five", 5, 5, -5, Cancel::Other},
        // Derived, not measured: derived from the rule; no TradingView reading yet.
        {"H6 cancel other, three", 3, 3, -3, Cancel::Other},
    };
    bool ok = true;
    for (const auto& row : rows) {
        for (bool is_long : {true, false}) {
            for (bool protect : {false, true}) {
                ok &= check(row, is_long, false, protect);
                if (row.second != 0) ok &= check(row, is_long, true, protect);
            }
        }
    }
    // Measured on TradingView (2026-12-12), our own script.
    ok &= sequence("two sells then Last", true, 2, true, 2, 0, 0, 1);
    // Measured on TradingView (2026-12-12), our own script.
    ok &= sequence("two buys then Last", false, 2, true, 2, 1, 2, 2);
    // Measured on TradingView (2026-12-12), our own script.
    ok &= sequence("three buys", false, 3, false, 3, 0, 0, 0);
    // Measured on TradingView (2026-12-12), our own script.
    ok &= sequence("three buys then Last", false, 3, true, 3, 0, 2, 2);
    ok &= remainder_exit(true);
    ok &= remainder_exit(false);
    ok &= price_change(true);
    ok &= price_change(false);
    return ok ? 0 : 1;
}
