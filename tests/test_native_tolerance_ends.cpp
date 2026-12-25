// SPDX-License-Identifier: Apache-2.0
// A run declares a quantity tolerance of a quarter of a unit. The book counts
// units of 0.00000001, so that is 25,000,000 of them. An order that ends no
// farther than this from the end of a lot ends there: it leaves no small rest
// in the book and opens none on the other side.
//
// docs/native-settlement.md, "Quantity tolerance": "If the lot the request ends
// in would keep at most `t`, it closes whole; if a whole lot leaves a rest
// above zero and at most `t` and the next member lot is larger than `t`, that
// lot is not touched; if the next lot is itself at most `t`, it closes whole
// instead, so dust behind a boundary is taken rather than left (a request
// exactly at a boundary still ends there, as the exact walk does). The scope's
// end is a boundary too: a `Reduce` or a crossing `Transact` at most `t` past
// the book closes the book and opens nothing."
//
// Every row runs long and short, by Reduce and by Transact, with an order
// executed at once and with one that trades at the next price, and in a run
// that declares a step of 0.00000001 as in one that declares none.
//
// Red before: a small lot right behind the end stayed, and a market order of
// the other side that waited for its price went by its count alone. An entry in
// the same reduce group lost the lot that such an order closed and not its size,
// and the run could stop there. With a declared step no lot closed whole within
// the tolerance.
#include "native_current_fixture.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

struct Row {
    const char* name;
    std::vector<double> lots;
    double order;                     // of the other side
    std::vector<std::int64_t> stays;  // the lots behind it in units of 0.00000001, of the other side below zero
    std::size_t trades;
    double tolerance = 0.25;
};

enum class Kind { Reduce, Transact };
enum class Way { AtOnce, NextPrice };
using Step = std::optional<double>;

struct Book : Host {
    // An order without a size gets 20 units when it trades.
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) terms.units = 20;
        return terms;
    }
};

std::int64_t counted(double units) { return std::llround(units * 1e8); }

// Units of a long are positive here, and a short row is the mirror.
void send(Host& book, double units, double side, Kind kind, Way way) {
    const bool cut = units < 0 && kind == Kind::Reduce;
    const auto order = put(book, cut ? reduce(-units) : tx(side * units));
    if (way == Way::AtOnce) apply(book, order);
}

// One order a bar. An order pays 1 for each unit.
void trade(Host& book, const std::vector<double>& orders, double side, Kind kind, Way way, double tolerance,
           Step step) {
    book.calculation = [&](Host&) {
        const auto bar = static_cast<std::size_t>(book.calculations);
        if (bar <= orders.size()) send(book, orders[bar - 1], side, kind, way);
    };
    auto setup = spec("tolerance-ends", 1);
    setup.fee_kind = NativeFeeKind::CashPerUnit;
    setup.quantity_grid = step;
    setup.quantity_tolerance = tolerance;
    if (way == Way::NextPrice) setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (std::size_t i = 0; i <= orders.size(); ++i)
        bars.push_back({1, 1, 1, 1, 1, T + static_cast<std::int64_t>(i) * 60000});
    book.run(bars.data(), static_cast<int>(bars.size()));
    completed(book);
}

void play(const Row& row, double side, Kind kind, Way way, Step step) {
    Host book;
    auto orders = row.lots;
    orders.push_back(-row.order);
    trade(book, orders, side, kind, way, row.tolerance, step);

    std::vector<std::int64_t> stays;
    const bool turned = side * book.physical_position().signed_units < 0;
    for (const auto& lot : book.lots()) stays.push_back(turned ? -counted(lot.qty) : counted(lot.qty));
    if (stays != row.stays)
        for (const auto units : stays) std::printf(" a lot of %lld units stays\n", static_cast<long long>(units));
    CHECK(stays == row.stays);
    CHECK(book.rows().size() == row.trades);

    // The order gets the size it asked for, and pays for the units it trades.
    const auto fills = events<no::ExecutionAppliedEvent>(book);
    REQUIRE(fills.size() == orders.size());
    const auto& fill = fills.back();
    CHECK(counted(fill.closed_units + std::abs(fill.opened_units)) == counted(row.order));
    CHECK(counted(fill.filled_working) == counted(row.order));
    // expectation corrected: the size asked for -> the units traded, because "An order pays
    // for the units it trades" (docs/pages/native-engine.md, "What a host gets from a
    // quantity"): its trades and its opening bear the whole fee, as in 1.16.0.
    double traded = std::abs(fill.opened_units);
    for (const auto& trade : book.rows()) traded += trade.qty;
    near(fill.current_ticket, traded);
}

// A tolerance of a hundredth of a unit covers no unit. The program's own halves
// of 1000 / 86 end where their entry ends, as in a run without a tolerance.
void halves(double side, Kind kind, Way way) {
    const double units = 1000.0 / 86;
    Host book;
    trade(book, {units, -units / 2, -units / 2}, side, kind, way, 1e-10, {});
    CHECK(book.physical_position().signed_units == 0 && book.lots().empty());
    CHECK(book.rows().size() == 2);
}

// "`GroupEffect::Reduce` takes the units of each fill off every one of them", and
// within the tolerance a close is "charged its request" (docs/pages/native-engine.md).
// So beside a close for 10.25 of 10 units an entry for 20 has 20 - 10.25 = 9.75 left,
// and beside one for 9.75 it has 10.25. Version 1.16.0 trades the same. The entry waits
// 10 below the price, and its 20 units come with its call or when it trades.
void entry_of_its_group(double close, double side, Kind kind, Way way, bool open, Step step) {
    Book book;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(10 * side));
        if (h.calculations != 2) return;
        auto entry = tx(20 * side, "entry");
        if (open) entry.intent = no::HostSized{no::HostSizedKind::Open, side > 0 ? no::Side::Long : no::Side::Short};
        entry.trigger = no::Limit{100 - 10 * side};
        entry.group = no::Member{7, 1, no::GroupEffect::Reduce};
        put(h, entry);
        auto request = kind == Kind::Reduce ? reduce(close) : tx(-close * side, "close");
        request.group = no::Member{7, 2, no::GroupEffect::Reduce};
        const auto order = put(h, request);
        if (way == Way::AtOnce) apply(h, order);
    };
    auto setup = spec("tolerance-in-a-group");
    setup.quantity_grid = step;
    setup.quantity_tolerance = 0.25;
    if (way == Way::NextPrice) setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(book, setup, {100, 100, 100, 100 - 10 * side});
    completed(book);

    const auto fills = events<no::ExecutionAppliedEvent>(book);
    REQUIRE(fills.size() == 3);
    CHECK(counted(side * fills[2].opened_units) == counted(20 - close));
    CHECK(counted(side * book.physical_position().signed_units) == counted(20 - close));
}

}  // namespace

int main() {
    const std::vector<Row> ends = {
        {"a quarter short of a lot", {10}, 9.75, {}, 1},
        {"a quarter past a lot", {10}, 10.25, {}, 1},
        {"a quarter past the first of two lots", {10, 3}, 10.25, {300'000'000}, 1},
        {"a quarter short of the first of two lots", {10, 3}, 9.75, {300'000'000}, 1},
        {"an eighth past a lot, before a small one", {10, 0.25}, 10.125, {}, 2},
        // The first small lot already takes more than the tenth that is left.
        {"a tenth past a lot, before two small ones", {10, 0.2, 0.2, 5}, 10.1, {20'000'000, 500'000'000}, 2},
        {"both lots, the second a small one", {10, 0.25}, 10.25, {}, 2},
        {"the first lot exactly, before a small one", {10, 0.25}, 10, {25'000'000}, 1},
        {"a tenth past a small lot", {0.2, 2.9}, 0.3, {290'000'000}, 1},
        {"half of a lot of 0.4", {0.4}, 0.2, {}, 1},
        // The start of a lot is not the end of one.
        {"0.2 of a larger lot", {2.9}, 0.2, {270'000'000}, 1},
        {"one unit more than a quarter short", {10}, 9.74999999, {25'000'001}, 1},
        {"one unit more than a quarter past", {10, 3}, 10.25000001, {274'999'999}, 2},
        // 0.29 / 0.00000001 is 28999999.999999996.
        {"0.29 short, and that is the tolerance", {10}, 9.71, {}, 1, 0.29},
    };
    const Row turn{"one unit more than a quarter past the book", {10}, 10.25000001, {-25'000'001}, 1};
    struct Pair {
        const char* name;
        double close;
        bool open;
    };
    const Pair pairs[] = {
        {"a quarter past, beside an entry for 20", 10.25, false},
        {"a quarter short, beside an entry for 20", 9.75, false},
        {"a quarter past, beside an entry that gets 20", 10.25, true},
        {"a quarter short, beside an entry that gets 20", 9.75, true},
    };

    for (const double side : {1.0, -1.0}) {
        const std::string mirror = side > 0 ? ", long" : ", short";
        for (const auto way : {Way::AtOnce, Way::NextPrice}) {
            const std::string when = way == Way::AtOnce ? ", at once" : ", at the next price";
            for (const auto kind : {Kind::Reduce, Kind::Transact}) {
                const auto name = [&](const char* what, Step step = {}) {
                    return what + mirror + (kind == Kind::Reduce ? ", reduce" : ", transact") + when
                        + (step ? ", step 0.00000001" : "");
                };
                for (const Step step : {Step{}, Step{0.00000001}}) {
                    for (const auto& row : ends)
                        test(name(row.name, step).c_str(), [&] { play(row, side, kind, way, step); });
                    if (kind == Kind::Transact)
                        test(name(turn.name, step).c_str(), [&] { play(turn, side, kind, way, step); });
                    for (const auto& pair : pairs)
                        test(name(pair.name, step).c_str(),
                             [&] { entry_of_its_group(pair.close, side, kind, way, pair.open, step); });
                }
                test(name("an entry in halves").c_str(), [&] { halves(side, kind, way); });
            }
        }
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
