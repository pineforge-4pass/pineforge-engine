// What a program asks its base class about the present book is what the same order
// does (docs/native-settlement.md, docs/native-scoped-close.md).
#include "native_current_fixture.hpp"

#include <optional>
#include <vector>

using namespace r4_test;

namespace {
using Status = ex::Status;
constexpr double kRate = 2; // account currency for one unit of the quote

// The questions are protected: a host asks them about itself.
struct Program : Host {
    using Host::inspect_native_reversal_at;
    using Host::inspect_native_reversal_v1;
    using Host::inspect_native_settlement;
    using Host::inspect_native_settlement_scoped;
    using Host::inspect_native_settlement_scoped_at;
    using Host::inspect_native_settlement_selected;
    using Host::inspect_native_settlement_selected_at;
    using Host::project_native_reversal_v1;
    using Host::project_native_settlement_at;
    using Host::project_native_settlement_scoped_v1;
    using Host::project_native_settlement_selected_v1;
    using Host::project_native_settlement_v1;
};

// Every way to ask one thing.
struct Answers {
    std::vector<ex::SettlementInspection> seen;
    std::vector<ex::AccountEffectProjection> account;
};

ex::Fill at(double price, std::optional<double> charge = {}) {
    return {price, "asked", "", 0, charge};
}

Answers ask(const Program& host, const ex::Action& action, const ex::Fill& fill) {
    return {{host.inspect_native_settlement(action, fill),
             host.inspect_native_settlement_scoped(action, fill, ex::Book{}),
             host.inspect_native_settlement_scoped_at(action, fill, ex::Book{}, kRate)},
            {host.project_native_settlement_v1(action, fill),
             host.project_native_settlement_at(action, fill, kRate),
             host.project_native_settlement_scoped_v1(action, fill, ex::Book{})}};
}

Answers ask(const Program& host, const ex::Action& action, const ex::Fill& fill,
            const ex::SelectedOpeningSet& only) {
    Answers out{{host.inspect_native_settlement_selected(action, fill, only),
                 host.inspect_native_settlement_selected_at(action, fill, only, kRate)},
                {host.project_native_settlement_selected_v1(action, fill, only)}};
    if (only.incarnations.size() == 1) {
        const ex::OpeningExposure one{only.incarnations.front(), only.cycle};
        out.seen.push_back(host.inspect_native_settlement_scoped(action, fill, one));
        out.seen.push_back(host.inspect_native_settlement_scoped_at(action, fill, one, kRate));
        out.account.push_back(host.project_native_settlement_scoped_v1(action, fill, one));
    }
    return out;
}

Answers ask(const Program& host, const ex::ReverseTo& turn, const ex::Fill& fill) {
    return {{host.inspect_native_reversal_v1(turn, fill),
             host.inspect_native_reversal_at(turn, fill, kRate)},
            {host.project_native_reversal_v1(turn, fill)}};
}

void every(const Answers& answers, Status expected) {
    for (const auto& row : answers.seen) CHECK(row.status == expected);
    for (const auto& row : answers.account) CHECK(row.status == expected);
}

struct Openings {
    std::vector<no::RequestHandle> sent;
    std::int64_t cycle = 0;

    ex::SelectedOpeningSet chosen(const std::vector<std::size_t>& which) const {
        ex::SelectedOpeningSet out{cycle, {}};
        for (const auto i : which) out.incarnations.push_back(sent[i].incarnation);
        return out;
    }
};

// Trades these sizes, one at 100, one at 110 and one at 120, then asks at 130.
void at_130(const std::vector<double>& units, const std::function<void(Program&, const Openings&)>& then) {
    Program host;
    Openings open;
    bool asked = false;
    host.calculation = [&](Host&) {
        const auto bar = static_cast<std::size_t>(host.calculations) - 1;
        if (bar < units.size()) {
            open.sent.push_back(put(host, tx(units[bar])));
            open.cycle = apply(host, open.sent.back()).cycle_after;
        }
        if (bar < 3) return;
        asked = true;
        then(host, open);
    };
    auto setup = spec("book-questions", 2);
    setup.account_fx = kRate;
    run(host, setup, {100, 110, 120, 130});
    completed(host);
    CHECK(asked);
}

struct Row {
    const char* name;
    ex::Action action;
    double turn;                 // a turn to these units instead of the action
    std::vector<std::size_t> of; // the openings it names; none: the whole book
    double closed, opened, left;
    std::size_t lots;
};

no::Request order(const Row& row, const Openings& open) {
    auto out = flat("asked");
    if (const auto* cut = std::get_if<order_action::Reduce>(&row.action)) out = reduce(cut->units, "asked");
    if (const auto* flow = std::get_if<order_action::Transact>(&row.action))
        out = tx(flow->signed_units, "asked");
    if (row.turn != 0) out.intent = no::ReverseTo{row.turn};
    if (row.of.size() == 1) out.owner = no::BindOpening{open.sent[row.of.front()], open.cycle};
    if (row.of.size() > 1) {
        std::vector<no::RequestHandle> openings;
        for (const auto i : row.of) openings.push_back(open.sent[i]);
        out.owner = no::BindOpenings{std::move(openings), open.cycle};
    }
    return out;
}

void compare(const std::vector<double>& units, const Row& row) {
    scenario = row.name;
    at_130(units, [&](Program& host, const Openings& open) {
        const auto before = host.native_continuation_hash();
        const auto said = row.turn != 0 ? ask(host, ex::ReverseTo{row.turn}, at(130))
            : row.of.empty() ? ask(host, row.action, at(130))
                             : ask(host, row.action, at(130), open.chosen(row.of));
        CHECK(host.native_continuation_hash() == before);

        const auto trade = apply(host, put(host, order(row, open)));
        const auto book = host.physical_position();
        double paid = 0;
        for (const auto& lot : host.lots()) paid += lot.entry_fee(lot.qty);
        near(trade.closed_units, row.closed);
        near(trade.opened_units, row.opened);
        near(std::abs(book.signed_units), row.left);
        CHECK(book.lot_count == row.lots);

        every(said, Status::Applied);
        const auto same = [&](const auto& answer) {
            CHECK(answer.closed_units == trade.closed_units);
            CHECK(answer.opened_units == trade.opened_units);
            CHECK(answer.current_ticket == trade.current_ticket);
            CHECK(answer.would_open == (row.opened != 0));
            CHECK(answer.resulting_lot_count == book.lot_count);
            near(answer.resulting_abs_units, std::abs(book.signed_units));
            near(answer.resulting_abs_notional, row.left * 130 * kRate);
        };
        for (const auto& answer : said.seen) same(answer);
        for (const auto& answer : said.account) {
            same(answer);
            near(answer.signed_units_after, book.signed_units);
            near(answer.realized_balance, host.balance());
            near(answer.remaining_entry_cost, paid);
            near(answer.marked_equity, host.native_marked_equity(130));
            CHECK(answer.cycle_after == (book.lot_count ? host.cycle() : 0));
        }
    });
}

void the_question_is_the_trade() {
    using order_action::Reduce;
    using order_action::Transact;
    const Row rows[] = {
        {"a close of everything", ex::Flatten{}, 0, {}, 4, 0, 0, 0},
        {"a close of a part", Reduce{1.5}, 0, {}, 1.5, 0, 2.5, 2},
        // "A close asks for what is held, however much it names" (docs/pages/native-engine.md).
        // expectation corrected: UnrepresentableQuantity -> Applied, because a close of more
        // than the book can count is no longer refused.
        {"a close of more than the book counts", Reduce{1e12}, 0, {}, 4, 0, 0, 0},
        {"a sale of a part", Transact{-1.5}, 0, {}, 1.5, 0, 2.5, 2},
        {"a sale beyond the position", Transact{-6}, 0, {}, 4, -2, 2, 1},
        {"one more lot", Transact{2}, 0, {}, 0, 2, 6, 4},
        {"more digits than the book counts", Transact{0.123456789}, 0, {}, 0, 0.12345678, 4.12345678, 4},
        {"a turn to an exact size", {}, -0.1, {}, 4, -0.1, 0.1, 1},
        {"a turn to a third", {}, -1.0 / 3, {}, 4, -0.33333333, 0.33333333, 1},
        {"one opening", ex::Flatten{}, 0, {1}, 2.5, 0, 1.5, 2},
        {"a part of one opening", Reduce{0.5}, 0, {1}, 0.5, 0, 3.5, 3},
        {"two openings", ex::Flatten{}, 0, {0, 2}, 1.5, 0, 2.5, 1},
        {"a part of two openings", Reduce{1.25}, 0, {0, 2}, 1.25, 0, 2.75, 2},
    };
    for (const auto& row : rows) compare({1, 2.5, 0.5}, row);
}

// An order without room in 0.00000001 makes the unit of its book larger, and a later one brings
// the finer unit back (docs/pages/native-engine.md, "What a host gets from a quantity"). "The
// answer is the order's: a question counts its size in the unit that the book would take for this
// order, and leaves the book as it is" (docs/native-settlement.md).
void very_large_sizes() {
    using order_action::Reduce;
    using order_action::Transact;
    struct Case { std::vector<double> before; Row row; };
    const Case cases[] = {
        {{}, {"a first lot of 1e12 units", Transact{1e12}, 0, {}, 0, 1e12, 1e12, 1}},
        {{1, 2.5, 0.5}, {"1e12 units beside small lots", Transact{1e12}, 0, {}, 0, 1e12, 1e12 + 4, 4}},
        {{5e10}, {"as many units again", Transact{5e10}, 0, {}, 0, 5e10, 1e11, 2}},
        {{5e10}, {"a turn to as many units", {}, -5e10, {}, 5e10, -5e10, 5e10, 1}},
        {{1e11, -1e11}, {"a small lot after a large one",
                         Transact{0.33333333}, 0, {}, 0, 0.33333333, 0.33333333, 1}},
        {{1e11, 0.5, -1e11}, {"a part of a small lot after a large one",
                              Reduce{0.33333333}, 0, {1}, 0.33333333, 0, 0.16666667, 1}},
    };
    for (const double side : {1.0, -1.0}) {
        for (auto [units, row] : cases) {
            for (auto& size : units) size *= side;
            if (auto* flow = std::get_if<Transact>(&row.action)) flow->signed_units *= side;
            row.turn *= side;
            row.opened *= side;
            compare(units, row);
        }
    }
}

// A larger unit cuts no size (the first page above). The order gets the word of a call, the
// question that of a fill.
void a_size_between_two_large_units() {
    for (const double side : {1.0, -1.0}) {
        at_130({side * 1e11}, [&](Program& host, const Openings&) {
            const double between = side * 0.33333333;
            every(ask(host, order_action::Transact{between}, at(130)), Status::UnrepresentableQuantity);
            const auto sent = host.submit(tx(between));
            CHECK(sent.status == no::SubmitStatus::Rejected);
            CHECK(sent.reason == no::RequestRejectReason::OffGrid);
        });
    }
}

// Everything trades at 0.1 without a fee, so nothing is won and 0.125 stay. As doubles the
// average of three and of six times 0.1 is one last bit more than 0.1. A run in ten digits
// marks its whole position from that average and is off by some last bits; any other run adds
// lot by lot and is not (docs/pages/native-engine.md, "How the account reckons"). Before the
// fill the same is said as behind it.
void the_equity_asked_is_the_accounts() {
    struct Shown final : Program {
        mutable std::vector<double> equity;
        NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
            equity.push_back(view.account.marked_equity);
            return NativePrecommitVerdict::Admit;
        }
    };
    for (const bool ten_digits : {false, true}) {
        scenario = ten_digits ? "the equity in ten digits" : "the equity lot by lot";
        Shown host;
        std::vector<double> behind;
        host.calculation = [&](Host&) {
            // From flat, one more lot, a close of the first, and a turn.
            for (const double units : {3., 3., -3., -6.}) {
                const auto said = ask(host, order_action::Transact{units}, at(.1));
                apply(host, put(host, tx(units)));
                behind.push_back(host.native_marked_equity(.1));
                for (const auto& answer : said.account) CHECK(answer.marked_equity == behind.back());
                CHECK((behind.back() == .125) == !ten_digits);
            }
        };
        auto setup = spec("equity-asked");
        setup.initial_capital = .125;
        setup.account_fx = kRate;
        setup.ten_digit_money = ten_digits;
        run(host, setup, {.1});
        completed(host);
        CHECK(host.equity == behind);
        CHECK(behind.size() == 4);
    }
}

// The page of the scoped questions, "Refusals": the price, the fee, the size and the
// book, then the openings, then a close of nothing.
void refusals_in_their_order() {
    at_130({1, 2.5, 0.5}, [](Program& host, const Openings& open) {
        using order_action::Reduce;
        using order_action::Transact;
        constexpr double nan = std::numeric_limits<double>::quiet_NaN();
        const auto one = open.chosen({1});
        const ex::SelectedOpeningSet nobody{open.cycle, {999999}};
        const struct { const char* name; Answers said; Status expected; } rows[] = {
            {"no price", ask(host, ex::Flatten{}, at(nan), nobody), Status::InvalidPrice},
            {"no fee", ask(host, Reduce{-1}, at(130, nan)), Status::InvalidAccounting},
            {"less than nothing", ask(host, Reduce{-1}, at(130), nobody), Status::InvalidQuantity},
            {"no size", ask(host, Transact{nan}, at(130)), Status::InvalidQuantity},
            {"no such opening", ask(host, Reduce{0}, at(130, 1), nobody), Status::InvalidCloseTarget},
            {"opening zero", ask(host, ex::Flatten{}, at(130), {open.cycle, {0}}), Status::InvalidCloseTarget},
            {"no opening named", ask(host, ex::Flatten{}, at(130), {open.cycle, {}}), Status::InvalidCloseTarget},
            {"one opening twice", ask(host, ex::Flatten{}, at(130), open.chosen({1, 1})),
             Status::InvalidCloseTarget},
            {"another cycle", ask(host, ex::Flatten{}, at(130), {open.cycle + 1, one.incarnations}),
             Status::InvalidCloseTarget},
            {"cycle zero", ask(host, ex::Flatten{}, at(130), {0, one.incarnations}), Status::InvalidCloseTarget},
            {"a sale of one opening", ask(host, Transact{-1}, at(130), one), Status::InvalidCloseTarget},
            {"nothing to close", ask(host, Reduce{0}, at(130), one), Status::NoEffect},
            {"a fee for nothing", ask(host, Reduce{0}, at(130, 1), one), Status::InvalidAccounting},
            {"a turn to nothing", ask(host, ex::ReverseTo{0}, at(130)), Status::InvalidQuantity},
            {"a turn to the same side", ask(host, ex::ReverseTo{1}, at(130)), Status::InvalidCloseTarget},
            {"less than the book counts", ask(host, Transact{1e-9}, at(130)), Status::UnrepresentableQuantity},
            {"a close of less than that", ask(host, Reduce{1e-9}, at(130)), Status::UnrepresentableQuantity},
            // expectation corrected: refused at 1e12 -> at 1e18, because the book takes a larger unit
            // for 1e12 ("The answer is the order's", docs/native-settlement.md). The lot of 0.5 is
            // no whole number of a unit above 0.1, and that one has no room for 1e18.
            {"more than any unit counts", ask(host, Transact{1e18}, at(130)), Status::UnrepresentableQuantity},
        };
        for (const auto& row : rows) {
            scenario = row.name;
            every(row.said, row.expected);
        }
    });
}

void before_the_first_run() {
    for (const bool configured : {false, true}) {
        Program host;
        if (configured) REQUIRE(host.configure_native(spec()).status == NativeSetupStatus::Applied);
        const auto opens = ask(host, order_action::Transact{2}, at(100));
        every(opens, Status::Applied);
        for (const auto& answer : opens.seen)
            CHECK(answer.closed_units == 0 && answer.opened_units == 2 && answer.resulting_abs_units == 2
                  && answer.resulting_lot_count == 1);
        for (const auto& answer : opens.account) CHECK(answer.signed_units_after == 2);
        const auto large = ask(host, order_action::Transact{1e12}, at(100));
        every(large, Status::Applied);
        for (const auto& answer : large.seen) CHECK(answer.opened_units == 1e12);
        every(ask(host, ex::Flatten{}, at(100)), Status::NoEffect);
        every(ask(host, order_action::Reduce{1}, at(100)), Status::NoEffect);
        every(ask(host, ex::ReverseTo{-1}, at(100)), Status::InvalidCloseTarget);
    }
}

// The book is counted as in the run: 0.1 and 0.2 are 0.3, not 0.30000000000000004.
void after_the_run() {
    Program host;
    host.calculation = [&](Host&) {
        if (host.calculations > 1) return;
        for (const double units : {0.1, 0.2}) apply(host, put(host, tx(units)));
    };
    run(host, spec(), {100, 100});
    completed(host);
    CHECK(host.physical_position().signed_units == 0.3);
    const auto closes = ask(host, ex::Flatten{}, at(100));
    every(closes, Status::Applied);
    for (const auto& answer : closes.seen)
        CHECK(answer.closed_units == 0.3 && answer.resulting_lot_count == 0);
    const auto stays = ask(host, order_action::Reduce{0}, at(100));
    every(stays, Status::NoEffect);
    for (const auto& answer : stays.account)
        CHECK(answer.signed_units_after == 0.3 && answer.resulting_lot_count == 2);
}

// 0.00000001 has no room for 1e11 units, neither in the run nor behind it.
void after_a_run_in_a_larger_unit() {
    for (const double side : {1.0, -1.0}) {
        Program host;
        host.calculation = [&](Host&) {
            if (host.calculations == 1) apply(host, put(host, tx(side * 1e11)));
        };
        run(host, spec(), {100, 100});
        completed(host);
        const auto part = ask(host, order_action::Reduce{1}, at(100));
        every(part, Status::Applied);
        for (const auto& answer : part.seen)
            CHECK(answer.closed_units == 1 && answer.resulting_abs_units == 1e11 - 1);
        const auto stays = ask(host, order_action::Reduce{0}, at(100));
        every(stays, Status::NoEffect);
        for (const auto& answer : stays.account) CHECK(answer.signed_units_after == side * 1e11);
    }
}

// Beside 200e6 units the doubles stand about three steps of 0.00000001 apart. The position
// shows the two steps that it has beyond them, and no more of it with the next two.
void a_small_opening_beside_a_large_position() {
    Program host;
    host.calculation = [&](Host&) {
        if (host.calculations > 1) return;
        for (const double units : {200000000.0, 0.00000002}) apply(host, put(host, tx(units)));
    };
    run(host, spec(), {100, 100});
    completed(host);
    const auto opens = ask(host, order_action::Transact{0.00000002}, at(100));
    every(opens, Status::Applied);
    for (const auto& answer : opens.seen)
        CHECK(answer.opened_units == 0.00000002 && answer.resulting_lot_count == 3);
}
} // namespace

int main() {
    test("the question is the trade", the_question_is_the_trade);
    test("very large sizes", very_large_sizes);
    test("a size between two large units", a_size_between_two_large_units);
    test("the equity asked is the account's", the_equity_asked_is_the_accounts);
    test("refusals in their order", refusals_in_their_order);
    test("before the first run", before_the_first_run);
    test("after the run", after_the_run);
    test("after a run in a larger unit", after_a_run_in_a_larger_unit);
    test("a small opening beside a large position", a_small_opening_beside_a_large_position);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
