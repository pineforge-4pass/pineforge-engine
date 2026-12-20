#include "entry_amount_fixture.hpp"

#include <algorithm>
#include <exception>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using pineforge::Bar;
using entry_amount::flat;
using entry_amount::missing;

Bar reach(int index, double open, double extreme) {
    return entry_amount::bar(index, open, std::max(open, extreme), std::min(open, extreme), open);
}

struct Fill {
    const char* id;
    int bar;
    double price, opened, closed;
};

struct Book final : entry_amount::Host {
    using Orders = std::function<void(Book&, int)>;
    Orders orders;

    explicit Book(Orders send, bool on_close = false)
        : Host(entry_amount::Amount::UntypedUnits, on_close), orders(std::move(send)) {
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        orders(*this, last_bar);
    }

    void check(const std::vector<Bar>& bars, const std::vector<Fill>& expected, double position) {
        if (!completed(bars) || last_run_status())
            throw std::runtime_error("incomplete run: " + last_error());
        if (fills.size() != expected.size())
            throw std::runtime_error("expected " + std::to_string(expected.size())
                                     + " fills, got " + std::to_string(fills.size()));
        for (std::size_t i = 0; i < fills.size(); ++i) {
            const auto& got = fills[i];
            const auto& want = expected[i];
            if (got.id != want.id || got.bar != want.bar || got.price != want.price
                || got.opened != want.opened || got.closed != want.closed)
                throw std::runtime_error("fill " + std::to_string(i) + ": " + got.id
                    + " on bar " + std::to_string(got.bar) + " at " + std::to_string(got.price)
                    + " opened " + std::to_string(got.opened) + " closed " + std::to_string(got.closed));
        }
        if (live_position_size() != position || physical_position().signed_units != position)
            throw std::runtime_error("expected position " + std::to_string(position)
                                     + ", got " + std::to_string(live_position_size()));
    }
};

// A target placed with the entry takes a share of the opening seven.
// 40% gives two steps even after a cut; 10% gives the minimum one.
// derived from the order rules
void opening_share(double d) {
    for (bool later : {false, true}) {
        for (double percent : {40., 10.}) {
            const double target = 100 + 6*d;
            Book book([=](Book& h, int i) {
                if (i == 0) {
                    h.strategy_entry("E", d > 0, missing, missing, 7);
                    h.strategy_exit("X", "E", target, 100 - 6*d, missing, missing, missing, percent);
                }
                if (later && i == 1) h.strategy_order("cut", d < 0, 3);
            });
            const double take = percent == 40 ? 2 : 1;
            const auto cross = reach(later ? 2 : 1, 100, 100 + 8*d);
            if (later)
                book.check({flat(0, 100), flat(1, 100), cross},
                           {{"E", 1, 100, 7*d, 0}, {"cut", 2, 100, 0, 3}, {"X", 2, target, 0, take}},
                           (4 - take)*d);
            else
                book.check({flat(0, 100), cross},
                           {{"E", 1, 100, 7*d, 0}, {"X", 1, target, 0, take}}, (7 - take)*d);
        }
    }
}

// A level already passed at the call trades with the market order's
// timing and price: the calling close if enabled, otherwise the next open.
// derived from the order rules
void passed_at_call(double d) {
    enum Kind { Market, Stop, Limit };
    for (bool on_close : {false, true}) {
        for (auto kind : {Market, Stop, Limit}) {
            Book book([=](Book& h, int i) {
                if (i == 0) h.strategy_entry("E", d > 0, missing, missing, 3);
                if (i != 1) return;
                if (kind == Market) h.strategy_order("X", d < 0, 3);
                if (kind == Stop) h.strategy_exit("X", "", missing, 100 + 2*d);
                if (kind == Limit) h.strategy_exit("X", "", 100 - 2*d, missing);
            }, on_close);
            book.check({flat(0, 100), flat(1, 100), reach(2, 100 + d, 100 + 5*d)},
                       {{"E", on_close ? 0 : 1, 100, 3*d, 0},
                        {"X", on_close ? 1 : 2, on_close ? 100 : 100 + d, 0, 3}}, 0);
            const auto phase = on_close ? pineforge::NativePathPhase::Close
                                        : pineforge::NativePathPhase::Open;
            if (book.fills.back().phase != phase)
                throw std::runtime_error("expected the market order's fill point");
        }
    }
}

// A named target covers the first add. Another order takes the first
// lot whole, so the existing add keeps its target but the next gets none.
// derived from the order rules
void named_cover(double d) {
    const double target = 100 + 8*d;
    Book book([=](Book& h, int i) {
        if (i == 0) h.strategy_entry("E", d > 0, missing, missing, 2);
        if (i == 1) h.strategy_exit("X", "E", target, missing);
        if (i == 2) h.strategy_entry("E", d > 0, missing, missing, 3);
        if (i == 3) h.strategy_order("cut", d < 0, 2);
        if (i == 4) h.strategy_entry("E", d > 0, missing, missing, 4);
    });
    book.check({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100 + d),
                flat(4, 100 + 2*d), reach(5, 100 + 3*d, 100 + 9*d)},
               {{"E", 1, 100, 2*d, 0}, {"E", 3, 100 + d, 3*d, 0},
                {"cut", 4, 100 + 2*d, 0, 2}, {"E", 5, 100 + 3*d, 4*d, 0},
                {"X", 5, target, 0, 3}}, 4*d);
    const auto lots = book.native_open_lots(100 + 3*d);
    if (book.closed_trade_count() != 2 || book.closed_trade(0).entry_bar_index != 1
        || book.closed_trade(1).entry_bar_index != 3 || lots.size() != 1 || lots[0].entry_bar_index != 5)
        throw std::runtime_error("only the second add should remain open");
}

// A global target covers new lots even after a whole lot closes.
// It cannot follow a new position through flat or across a turn.
// derived from the order rules
void global_cover(double d) {
    const double target = 100 + 8*d;
    for (bool turn : {false, true}) {
        Book book([=](Book& h, int i) {
            if (i == 0) h.strategy_entry("A", d > 0, missing, missing, 2);
            if (i == 1) h.strategy_exit("X", "", target, missing);
            if (i == 2) h.strategy_entry("B", d > 0, missing, missing, 3);
            if (i == 3) h.strategy_order("cut", d < 0, 2);
            if (i == 4) h.strategy_entry("C", d > 0, missing, missing, 4);
            if (i == 5) h.strategy_order("trim", d < 0, 3);
            if (i == 6) h.strategy_entry("next", turn ? d < 0 : d > 0, missing, missing, 1);
        });
        std::vector<Fill> expected{{"A", 1, 100, 2*d, 0}, {"B", 3, 100 + d, 3*d, 0},
                                   {"cut", 4, 100 + 2*d, 0, 2}, {"C", 5, 100 + 3*d, 4*d, 0},
                                   {"trim", 6, 100 + 4*d, 0, 3}};
        if (!turn) expected.push_back({"X", 6, target, 0, 4});
        const double next = turn ? -d : d;
        expected.push_back({"next", 7, 100, next, turn ? 4. : 0.});
        book.check({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100 + d),
                    flat(4, 100 + 2*d), flat(5, 100 + 3*d),
                    reach(6, 100 + 4*d, turn ? 100 + 5*d : 100 + 9*d),
                    reach(7, 100, 100 + 9*d)}, expected, next);
    }
}

// The turn goes first at the shared price. It trades five (three plus
// two), even after the add. The collected stop still trades three;
// the limit has no lot left when its turn comes.
// derived from the order rules
void exit_after_turn(double d) {
    for (bool stop : {false, true}) {
        const double level = 100 + (stop ? -4 : 4)*d;
        Book book([=](Book& h, int i) {
            if (i == 0) h.strategy_entry("E", d > 0, missing, missing, 3);
            if (i == 1) {
                h.strategy_entry("R", d < 0, stop ? missing : level, stop ? level : missing, 2);
                h.strategy_exit("X", "E", stop ? missing : level, stop ? level : missing);
            }
            if (i == 2) h.strategy_entry("add", d > 0, missing, missing, 1);
        });
        std::vector<Fill> expected{{"E", 1, 100, 3*d, 0}, {"add", 3, 100, d, 0},
                                   {"R", 3, level, -d, 4}};
        if (stop) expected.push_back({"X", 3, level, -3*d, 0});
        book.check({flat(0, 100), flat(1, 100), flat(2, 100),
                    reach(3, 100, 100 + (stop ? -6 : 6)*d)}, expected, stop ? -4*d : -d);
    }
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(double); } rows[] = {
        {"opening share", opening_share},
        {"passed at call", passed_at_call},
        {"named cover", named_cover},
        {"global cover", global_cover},
        {"exit after turn", exit_after_turn},
    };
    int failures = 0;
    for (const auto& row : rows) {
        for (double d : {1., -1.}) {
            try {
                row.run(d);
            } catch (const std::exception& error) {
                std::cerr << row.name << (d > 0 ? "/long: " : "/short: ") << error.what() << '\n';
                ++failures;
            }
        }
    }
    return failures ? 1 : 0;
}
