// SPDX-License-Identifier: Apache-2.0
// A limit for the rest of the run stops the account's calls for good: from then on a call only keeps units of each lot,
// and no order ever comes of it. Money can be missing at every look that is left, so one exit on a lot keeps the units
// of all such calls in a row. It keeps as many as one exit for each call, so all that comes later is left the same.
#include "order_words.hpp"

#include <pineforge/order_money.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

constexpr double step = 0.0001;
constexpr int looks = 100;  // that find money missing; the script closes a part of the first lot after half of them
constexpr Steps called = 8; // by the account at each

// Limits of which this one was reached: 20 were lost, with one fill, on the first day or before the second.
Limits stopped_by(Limits::Kind kind) {
    const Limits::Loss ten{10};
    Limits::Terms terms;
    switch (kind) {
    case Limits::Kind::Drawdown: terms.drawdown = ten; break;
    case Limits::Kind::LossDays: terms.loss_days = 1; break;
    case Limits::Kind::DayLoss: terms.day_loss = ten; break;
    case Limits::Kind::DayFills: terms.day_fills = 1; break;
    }
    Limits limits(terms);
    limits.start_day(1, 1000);
    limits.look(1000);
    if (kind == Limits::Kind::LossDays) limits.start_day(2, 980);
    limits.filled(980);
    limits.look(980);
    return limits;
}

// An account that calls for `missing` units at a look.
struct ShortMoney final : Money {
    Steps missing = 0;

    Due booked(const Booked&, Steps) override { return {}; }
    Due look(double, Steps) override { return {missing, std::nullopt, missing != 0}; }
};

// What stands for one sender: how many rows, and the units that they keep together.
struct Kept {
    std::ptrdiff_t rows = 0;
    Steps steps = 0;

    bool operator==(const Kept& other) const { return rows == other.rows && steps == other.steps; }
};

template<class Rows, class Units>
Kept kept(const Rows& rows, bool by_account, Units units_of) {
    Kept all;
    for (const auto& row : rows) {
        if (is_account_call(row.terms) != by_account) continue;
        ++all.rows;
        all.steps += units_of(row);
    }
    return all;
}

struct Result {
    std::optional<Limits::Kind> stop;
    Kept first, second; // by the account's exits on the two lots
    Kept later;         // by the terms of the account from which a later lot gets its exits
    Kept script;        // by the script's close on the first lot
    Ticket calls = 0;
    std::vector<std::string> trades; // sorted
};

Result play(Limits::Kind kind) {
    ShortMoney money;
    Limits limits(Limits::Terms{});
    pine::orders::Desk machine({step, 1}, &money, &limits);
    Result result;
    const auto trade = [&](double price) {
        for (const auto& fill : machine.jump(price))
            result.trades.push_back(fill.terms.key + " " + std::to_string(fill.steps));
    };
    machine.jump(100);
    machine.start();
    machine.order({"N", "N"}, Side::Buy, 10);
    machine.order({"M", "M"}, Side::Buy, 10);
    trade(100);

    // From here on the limit leaves nothing to a call, to the account's as little as to the script's.
    // It was reached behind the two openings: one that leaves no number to a call refuses their fills.
    limits = stopped_by(kind);
    result.stop = limits.stopped();
    auto terms = limits.terms();
    terms.left_to_calls = 0;
    limits.declare(terms);
    money.missing = called;
    for (int i = 0; i < looks; ++i) {
        if (i == looks / 2) {
            machine.start();
            machine.close({"U", "U"}, {"N"}, QuantityIntent::units(0.4), true);
        }
        machine.look(100);
    }
    result.calls = machine.state().margin_calls;
    result.later = kept(machine.cover(), true, [](const Cover& c) { return std::llround(c.wish.units() / step); });
    if (machine.lots().size() == 2) {
        const auto plan = [](const Exit& x) { return x.plan; };
        result.first = kept(machine.lots()[0].exits, true, plan);
        result.second = kept(machine.lots()[1].exits, true, plan);
        result.script = kept(machine.lots()[0].exits, false, plan);
    }
    money.missing = 0;
    trade(100); // no order has come of all this
    std::sort(result.trades.begin(), result.trades.end());
    return result;
}

std::ostream& operator<<(std::ostream& out, const Kept& all) {
    return out << all.steps << " in " << all.rows;
}

// The calls keep 800 steps of each lot, and the script's close keeps 4000 of the first.
// expectation corrected: what the script's orders traded behind the calls (95200 of the first lot, 99200 of the others)
// -> what the calls keep, because one limit now stops the script and the account alike: neither trades again alone.
bool as_wanted(const char* name, Limits::Kind kind, std::ptrdiff_t first, std::ptrdiff_t second, std::ptrdiff_t terms) {
    const auto result = play(kind);
    constexpr Steps all = looks * called;
    const std::vector<std::string> trades{"M 100000", "N 100000"};
    const bool good = result.stop == kind && result.calls == looks && result.first == Kept{first, all}
        && result.second == Kept{second, all} && result.later == Kept{terms, all} && result.script == Kept{1, 4000}
        && result.trades == trades;
    std::ostream& out = good ? std::cout : std::cerr;
    out << (good ? "" : "FAIL ") << name << (result.stop == kind ? ": " : " was not reached: ") << result.calls
        << " calls keep " << result.first << " exits on the first lot, " << result.second << " on the second and "
        << result.later << " terms for later ones, wanted " << looks << ", " << Kept{first, all} << ", "
        << Kept{second, all} << " and " << Kept{terms, all} << "; the script's close keeps " << result.script
        << ", wanted " << Kept{1, 4000} << "; trades:";
    for (const auto& one : result.trades) out << ' ' << one << ',';
    out << '\n';
    return good;
}

// A call has its place in front of the first exit that is no close. Q opens while the limit of the day holds, with
// such an exit and behind it the script's close of everything, so that close leaves the calls all of Q. Two calls of
// 6 keep 6 and 4 of its 10 units. The call of the next day wakes both, and the later one trades first (rule 10).
bool in_front_of_a_priced_exit() {
    ShortMoney money;
    Limits limits(Limits::Terms{});
    pine::orders::Desk machine({1, 1}, &money, &limits);
    std::vector<std::string> trades;
    const auto note = [&](const auto& fills) {
        for (const auto& fill : fills) trades.push_back(fill.terms.key + " " + std::to_string(fill.steps));
    };
    machine.jump(100);
    machine.start();
    machine.order({"P", "P"}, Side::Buy, 5);
    machine.order({"Q", "Q"}, Side::Buy, 10, {Price::Stop, 110});
    note(machine.jump(100));

    limits = stopped_by(Limits::Kind::DayFills);
    auto terms = limits.terms();
    terms.left_to_calls = 0;
    limits.declare(terms);
    machine.start();
    machine.exit({"Z", "Z"}, {"Q"}, QuantityIntent::units(4), {{Price::Limit, 200}});
    machine.close({"U", "U"}, {}, QuantityIntent::all(), true); // of P, and of Q when that opens
    note(machine.point(110));
    money.missing = 6;
    machine.look(110);
    machine.look(110);

    limits.start_day(2, 980);
    machine.look(110);
    note(machine.reply());
    std::sort(trades.begin(), trades.end());
    const std::vector<std::string> wanted{"Margin call 1 4", "P 5", "Q 10", "U 5"};
    const bool good = trades == wanted && machine.state().margin_calls == 3;
    std::ostream& out = good ? std::cout : std::cerr;
    out << (good ? "" : "FAIL ") << "in front of a priced exit: " << machine.state().margin_calls
        << " calls, wanted 3; trades:";
    for (const auto& one : trades) out << ' ' << one << ',';
    out << " wanted:";
    for (const auto& one : wanted) out << ' ' << one << ',';
    out << '\n';
    return good;
}
} // namespace

int main() {
    // The script's close stands between the calls on the first lot, so there are two rows of them.
    const bool drawdown = as_wanted("a drawdown", Limits::Kind::Drawdown, 2, 1, 2);
    const bool days = as_wanted("a day lost", Limits::Kind::LossDays, 2, 1, 2);
    // After a limit of the day each call can still trade by itself, so each keeps its own exit.
    const bool loss = as_wanted("the loss of a day", Limits::Kind::DayLoss, looks, looks, looks);
    const bool fills = as_wanted("the fills of a day", Limits::Kind::DayFills, looks, looks, looks);
    const bool place = in_front_of_a_priced_exit();
    return drawdown && days && loss && fills && place ? 0 : 1;
}
