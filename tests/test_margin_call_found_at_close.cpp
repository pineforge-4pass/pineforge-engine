// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_host.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
namespace om = order_machine;

struct Trade {
    std::string label;
    int bar;
    double units;
    double price;
};

struct Record {
    std::vector<Trade> trades;
    std::vector<std::string> notices;

    bool check(const char* row, double held, const std::vector<Trade>& expected,
               double position, const std::vector<std::string>& calls) const {
        for (const auto& t : trades)
            std::fprintf(stderr, "%s: %s bar %d units %.12g price %.12g\n",
                         row, t.label.c_str(), t.bar, t.units, t.price);
        for (const auto& id : notices)
            std::fprintf(stderr, "%s: notice %s\n", row, id.c_str());
        std::fprintf(stderr, "%s: held %.12g/%.12g trades %zu/%zu notices %zu/%zu\n",
                     row, held, position, trades.size(), expected.size(), notices.size(), calls.size());
        if (trades.size() != expected.size() || notices.size() != calls.size()) {
            std::fprintf(stderr, "%s FAIL: details NOT COMPARED, counts above differ\n", row);
            return false;
        }
        const auto same_units = [](double a, double b) {
            // Compare whole hundred-millionths, including after a split fill.
            return std::round(a * 1e8) == std::round(b * 1e8);
        };
        bool ok = same_units(held, position) && notices == calls;
        for (std::size_t i = 0; i < trades.size(); ++i) {
            const auto& got = trades[i];
            const auto& want = expected[i];
            if (got.label != want.label || got.bar != want.bar || got.price != want.price
                || !same_units(got.units, want.units)) {
                std::fprintf(stderr, "%s FAIL: trade %zu expected %s bar %d units %.12g price %.12g\n",
                             row, i, want.label.c_str(), want.bar, want.units, want.price);
                ok = false;
            }
        }
        if (!ok) std::fprintf(stderr, "%s FAIL: trades, notices or position differ\n", row);
        return ok;
    }
};

struct Book final : NativeStrategyHost {
    NativeRunSpec spec;
    Record record;
    std::vector<double> opens;
    std::function<void(int)> script;
    bool accepted = true;

    Book(double capital, double rate, double step, NativeCloseExecution timing) {
        spec.identity = {"call at the close", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "synthetic";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = capital;
        spec.price_tick = .01;
        spec.point_value = spec.account_fx = 1;
        spec.quantity_grid = step;
        spec.fee_kind = NativeFeeKind::CashPerUnit;
        spec.fee_value = 0;
        spec.close_execution = timing;
        spec.event_retention = NativeEventRetention::Full;
        auto& m = spec.margin.emplace();
        m.initial_long = m.initial_short = rate;
        m.maintenance_long = m.maintenance_short = rate;
        m.margin_call_multiple = 4;
    }

    void send(double units, const char* label, no::Trigger trigger = no::Market{}) {
        no::Request request{no::Transact{units}, label, "", trigger};
        const std::uint64_t rank = units > 0 ? 1 : 3; // among market orders
        request.fill_priority = {rank, rank};
        const auto status = submit(request).status;
        std::fprintf(stderr, "%s submit %d/%d\n", label, int(status), int(no::SubmitStatus::Accepted));
        accepted &= status == no::SubmitStatus::Accepted;
    }

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        opens.push_back(physical_position().signed_units);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        script(ctx.coordinate.interval_index);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason why, const no::ExecutionAppliedEvent*) override {
        if (why == NativeCalculationReason::BarClose) on_native_bar(bar, ctx);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e, const NativeDecisionContext&) override {
        double units = e.opened_units;
        if (e.closed_units) {
            const auto lot = get_trade(static_cast<int>(e.first_trade_index));
            units += lot.is_long ? -e.closed_units : e.closed_units;
        }
        record.trades.push_back({e.request().label, e.interval_index(), units, e.resolved_price});
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        record.notices.push_back(event.id);
    }

    bool drive(const char* row, std::vector<Bar> bars) {
        int count = 0;
        for (auto& bar : bars) bar.timestamp = ++count * 60'000;
        const auto setup = configure_native(spec);
        std::fprintf(stderr, "%s setup %d/%d\n", row, int(setup.status), int(NativeSetupStatus::Applied));
        if (setup.status != NativeSetupStatus::Applied) {
            std::fprintf(stderr, "%s NOT COMPARED: setup failed\n", row);
            return false;
        }
        run(bars.data(), count);
        std::fprintf(stderr, "%s status %d/0 error '%s'/'' accepted %d/1 bars %lld/%d opens %zu/%d\n",
                     row, last_run_status(), last_error().c_str(), int(accepted),
                     static_cast<long long>(script_bars_processed()), count, opens.size(), count);
        if (last_run_status() || !last_error().empty() || !accepted
            || script_bars_processed() != count || opens.size() != bars.size()) {
            std::fprintf(stderr, "%s NOT COMPARED: run incomplete\n", row);
            return false;
        }
        return true;
    }
};

using Timing = NativeCloseExecution;
using Cadence = NativeCalculationTrigger;

Bar flat(double price) { return {price, price, price, price, 1, 0}; }

// The low comes before the buy stop. The first shortfall is at the close.
bool long_book(const char* row, Timing timing, bool sell) {
    Book book(1000, .5, 1, timing);
    // The shortage is a fifth of a step. Only five times it has a whole step to sell.
    // Source: docs/pages/native-engine.md: "A margin call sells the shortage times
    // `margin_call_multiple`, cut to whole steps and at most what is held. If that
    // leaves none, there is no call."
    book.spec.margin->margin_call_multiple = 5;
    book.script = [&](int bar) {
        if (bar == 0) book.send(20, "buy", no::Stop{100});
        if (bar == 1 && sell) book.send(-book.physical_position().signed_units, "close");
    };
    if (!book.drive(row, {flat(99), {98, 101, 97, 99, 1, 0}, flat(99)})) return false;
    // Source: derived: rules 1 and 13, 97 < 100 < 101 so the stop buys 20 at 100.
    std::vector<Trade> trades{{"buy", 1, 20, 100}};
    // Source: derived: 990 - 980 = 10 and 5 * 10 / 49.5 = 1.01, so call zero sells one.
    trades.push_back({"Margin call 0", 1, -1, 99});
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the price at
    // which the account's look finds the shortage", so the calculation reads 19.
    // expectation corrected: a sale of 20 and a short of 1 -> a sale of 19 and flat,
    // because the call no longer waits behind the calculation.
    if (sell) trades.push_back({"close", 1, -19, 99});
    const double held = sell ? 0 : 19;
    std::fprintf(stderr, "%s next opening %.12g/%.12g\n", row, book.opens[2], held);
    // Source: derived: rule 21c, one shortage and no cancellation give one notice numbered zero.
    const bool ok = book.record.check(row, book.physical_position().signed_units, trades, held,
                                      {"Margin call 0"});
    if (book.opens[2] != held) std::fprintf(stderr, "%s FAIL: next opening differs\n", row);
    return ok && book.opens[2] == held;
}

// The instruction's start selects an immediate close. Both timings use the
// same closing calculation and the same account on whole units.
struct ClosingBook : om::Host {
    om::Market market{1, .01};
    om::Account account{market, {1000, 1, .5, .5}};
    om::Machine orders{market, &account};
    Record record;
    int bar = 0;
    om::Steps at_call = 0;
    om::Steps after_call = 0;

    bool passed(double) override { return false; }
    void calculate(double, bool) override {
        if (bar == 0) {
            orders.place(orders.quote({"buy", "buy"}, om::Side::Buy, 20, {om::Price::Stop, 100}));
            return;
        }
        at_call = orders.held();
        orders.place(orders.closing({"close", "close", om::From::ThisPoint}, {},
                                    QuantityIntent::units(at_call)));
        after_call = orders.held();
    }
    void filled(const om::Fill& f) override {
        const double units = f.side == om::Side::Buy ? f.steps : -f.steps;
        record.trades.push_back({f.terms.lot_id, bar, units, f.price});
        if (f.margin) record.notices.push_back(f.terms.lot_id);
    }
};

bool immediate(const char* row, bool on_close) {
    ClosingBook book;
    om::Run run(book.orders, {false, false, on_close}, book);
    run.open(99);
    run.close(99);
    ++book.bar;
    run.open(98);
    run.move(97);
    run.move(101);
    run.close(99);
    std::fprintf(stderr, "%s held before and after submission %lld %lld\n", row,
                 static_cast<long long>(book.at_call), static_cast<long long>(book.after_call));
    // Source: derived: rules 6 and 3a, the book spends 20 but both reads of the lots still give 20.
    const bool queued = book.at_call == 20 && book.after_call == 20;
    if (!queued) std::fprintf(stderr, "%s FAIL: expected 20 until the calculation ended\n", row);
    // Source: derived: rules 21b, 21c, 3a and 7, 10 < 49.5 so call zero sells one before 20.
    // expectation corrected here and below: 0 -> Margin call 0, because the machine gives a call
    // its whole name. docs/order-machine.md, rule 21: "Number calls from `Margin call 0`".
    const std::vector<Trade> expected{{"buy", 1, 20, 100}, {"Margin call 0", 1, -1, 99},
                                      {"close", 1, -20, 99}};
    // Source: derived: rules 16 and 21c, 20 - 1 - 20 = -1, one delivery numbered zero.
    return book.record.check(row, book.orders.held(), expected, -1, {"Margin call 0"}) && queued;
}

// A synthetic high first, then the sell stop and the low. Each short loses
// one per unit on the way back to 100. The deficit lies a little more than
// halfway into a step. Four times that is then no whole step, where the last
// bits of the money would decide.
bool short_book(const char* row, double rate, Cadence cadence, double entry,
                double deficit, double call) {
    const double capital = entry * (100 * rate + 1) - deficit;
    Book book(capital, rate, .0001, Timing::AfterCalculation);
    book.spec.calculation = cadence;
    book.script = [&](int bar) {
        if (bar == 2) book.send(-entry, "sell", no::Stop{99});
        if (bar == 3) book.send(-book.physical_position().signed_units, "close");
    };
    if (!book.drive(row, {flat(100), flat(100), flat(100), {100, 101, 98, 100, 1, 0}}))
        return false;
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the price at
    // which the account's look finds the shortage", so the calculation reads what is left.
    // expectation corrected: the close buys the entry's units and leaves a long of the
    // call's -> it buys what the call left and the run ends flat.
    const std::vector<Trade> trades{{"sell", 3, -entry, 99}, {"Margin call 0", 3, call, 100},
                                    {"close", 3, entry - call, 100}};
    return book.record.check(row, book.physical_position().signed_units, trades, 0, {"Margin call 0"});
}

// Source: docs/pages/native-engine.md: "A margin call sells the shortage times
// `margin_call_multiple`, cut to whole steps and at most what is held."
// expectation corrected: 1.5468 -> 1.547, .366 -> .3662, 1.5312 -> 1.5314 and
// .3644 -> .3646, because the multiple is taken before the cut to whole steps.
bool short_books() {
    // 19.338 / 50 = .38676, and four times that is 1.54704.
    bool ok = short_book("R3", .5, Cadence::BarClose, 451.6129, 19.338, 1.547);
    // 9.156 / 100 = .09156, and four times that is .36624.
    ok &= short_book("R4", 1, Cadence::BarClose, 226.523, 9.156, .3662);
    // 19.143 / 50 = .38286, and four times that is 1.53144.
    ok &= short_book("R5", .5, Cadence::BarCloseAndFills, 447.0441, 19.143, 1.5314);
    // 9.116 / 100 = .09116, and four times that is .36464.
    ok &= short_book("R6", 1, Cadence::BarCloseAndFills, 225.3707, 9.116, .3646);
    return ok;
}

Bar gap(double price) { return {price, price + 2, price - 1, price + 1, 1, 0}; }

bool beside_stop(const char* row, double side, double open, const std::vector<Trade>& trades,
                 double held, const std::vector<std::string>& calls) {
    Book book(10000, 1, 1, Timing::AfterCalculation);
    book.spec.margin->initial_long = book.spec.margin->initial_short = 0;
    book.spec.fee_value = 1;
    book.script = [&](int bar) {
        if (bar != 0) return;
        book.send(side * 100, "entry");
        book.send(side * 10, "stop", no::Stop{100 + side});
    };
    return book.drive(row, {flat(100), gap(open)})
        && book.record.check(row, book.physical_position().signed_units, trades, held, calls);
}

bool beside_close(const char* row, double cut, const std::vector<Trade>& trades,
                  double held, const std::vector<std::string>& calls) {
    Book book(2200, .5, 1, Timing::NextEligiblePoint);
    book.spec.margin->initial_long = book.spec.margin->initial_short = 0;
    book.script = [&](int bar) {
        if (bar == 0) book.send(40, "entry", no::Stop{110});
        if (bar == 1) {
            book.cancel_all();
            book.send(-cut, "cut");
        }
    };
    return book.drive(row, {flat(100), {100, 111, 99, 100, 1, 0}, gap(100)})
        && book.record.check(row, book.physical_position().signed_units, trades, held, calls);
}

bool fixed_books() {
    // The fee on 100 units leaves 9900 against 10000 at the first close, but a
    // long that covers its whole worth has no price at which its money ends.
    // Source: docs/pages/native-engine.md: "A long with a maintenance of 1 is never
    // called." 1.16.0 doesn't call it either.
    // expectation corrected: calls of 4 and 28, 78 left -> no call, 110 left, twice.
    bool ok = beside_stop("fixed R1", 1, 104,
        {{"entry", 0, 100, 100}, {"stop", 1, 10, 104}}, 110, {});
    ok &= beside_stop("fixed R2", 1, 102,
        {{"entry", 0, 100, 100}, {"stop", 1, 10, 102}}, 110, {});
    // The same short is called: floor(4 * 100 / (100 - 1)) = 4 at the close that opened
    // it, with a fee of 1 for each unit. Behind the stop at 98 it has 9886 + 192 = 10078
    // against 106 * 98 = 10388, and floor(4 * 310 / (98 - 1)) = 12.
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the price at
    // which the account's look finds the shortage".
    // expectation corrected: call zero in the second bar at 98 -> in the first at 100.
    ok &= beside_stop("fixed R3", -1, 98,
        {{"entry", 0, -100, 100}, {"Margin call 0", 0, 4, 100}, {"stop", 1, -10, 98},
         {"Margin call 1", 1, 12, 98}}, -94, {"Margin call 0", "Margin call 1"});

    // At the close 2000 - 1800 = 200 sells 4 * 200 / 50 = 16 before the calculation
    // cancels what is waiting. The cut at the next open leaves 22.
    // Source: docs/pages/native-engine.md: "A margin call trades at once".
    // expectation corrected: calls one and two of 16 and 6 behind the cut, 16 left ->
    // call zero of 16 at the close before it, 22 left. There is no call to cancel.
    ok &= beside_close("fixed R4", 2, {
        {"entry", 1, 40, 110}, {"Margin call 0", 1, -16, 100}, {"cut", 2, -2, 100}},
        22, {"Margin call 0"});
    // expectation corrected: call one of 16 behind the cut -> call zero before it.
    ok &= beside_close("fixed R5", 8, {
        {"entry", 1, 40, 110}, {"Margin call 0", 1, -16, 100}, {"cut", 2, -8, 100}},
        16, {"Margin call 0"});
    return ok;
}

// A short, then a buy stop that turns it long on the way up. Price step 1,
// maintenance only, no cancellation.
bool turn_on_the_way() {
    Book book(1040, .5, 1, Timing::NextEligiblePoint);
    book.spec.margin->initial_long = book.spec.margin->initial_short = 0;
    book.spec.price_tick = 1;
    book.script = [&](int bar) {
        if (bar == 0) book.send(-10, "first");
        if (bar == 1) book.send(30, "turn", no::Stop{100});
    };
    // Source: derived: rules 21b and 21c, 1040 - 10 * 10 = 940 < .5 * 20 * 100 = 1000; floor(4 * 60 / 50) = 4; -10 + 30 - 4 = 16.
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the price at
    // which the account's look finds the shortage: ... the price of a fill."
    // expectation corrected: 120 -> 100, because the call no longer waits for the high.
    const std::vector<Trade> trades{{"first", 1, -10, 90}, {"turn", 2, 30, 100},
                                    {"Margin call 0", 2, -4, 100}};
    return book.drive("fixed R6", {flat(90), flat(90), {90, 120, 89, 110, 1, 0}, flat(110)})
        && book.record.check("fixed R6", book.physical_position().signed_units, trades, 16,
                             {"Margin call 0"});
}

// A cancel and a close of the whole position at the chart close where a
// call is found. The call has traded there, the close takes what it left.
bool call_behind_close() {
    Book book(2400, .5, 1, Timing::NextEligiblePoint);
    book.spec.margin->initial_long = book.spec.margin->initial_short = 0;
    book.script = [&](int bar) {
        if (bar == 0) book.send(40, "entry", no::Stop{120});
        if (bar == 1) {
            book.cancel_all();
            book.send(-book.physical_position().signed_units, "close_all");
        }
    };
    // The look at the close calls 4 * 400 / 50 = 32, so the calculation reads 8.
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the price at
    // which the account's look finds the shortage".
    // expectation corrected: no call and a close of 40 -> 32 called at the close, then a
    // close of 8, because the call no longer waits for the next open.
    const std::vector<Trade> trades{{"entry", 1, 40, 120}, {"Margin call 0", 1, -32, 100},
                                    {"close_all", 2, -8, 110}};
    return book.drive("fixed R7", {flat(100), {100, 121, 99, 100, 1, 0}, gap(110)})
        && book.record.check("fixed R7", book.physical_position().signed_units, trades, 0,
                             {"Margin call 0"});
}

// The call has traded before the calculation reads the lots, so a close of what it
// reads ends flat.
bool call_before_close() {
    constexpr auto row = "call first, then the close";
    Book book(1100, .5, 1, Timing::AfterCalculation);
    book.script = [&](int bar) {
        if (bar == 0) book.send(20, "entry", no::Stop{110});
        if (bar == 1) {
            for (const auto& lot : book.native_open_lots(100))
                if (lot.entry_label == "entry") book.send(-lot.signed_units, "close");
        }
    };
    if (!book.drive(row, {flat(100), {100, 111, 99, 100, 1, 0}, flat(100)})) return false;
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the price at
    // which the account's look finds the shortage".
    // expectation corrected: a close of 20 and a short lot of 8 -> a close of 12 and no lot,
    // because the lot has 12 left when the calculation reads it.
    const std::vector<Trade> trades{{"entry", 1, 20, 110}, {"Margin call 0", 1, -8, 100},
                                    {"close", 1, -12, 100}};
    const bool ok = book.record.check(row, book.physical_position().signed_units, trades, 0,
                                      {"Margin call 0"});
    if (!book.native_open_lots(100).empty()) {
        std::fprintf(stderr, "%s FAIL: expected no lot at the end\n", row);
        return false;
    }
    return ok;
}

bool call_behind_cover(const char* row) {
    Book book(450, .5, 1, Timing::NextEligiblePoint);
    book.spec.margin->initial_long = book.spec.margin->initial_short = 0;
    book.spec.price_tick = 1;
    book.script = [&](int bar) {
        if (bar == 0) book.send(-10, "short", no::Stop{90});
        if (bar == 1) {
            book.cancel_all();
            book.send(2, "cover");
        }
    };
    // At 92 the ten units need 460 against 430, and 4 * 30 / 46 = 2.6.
    // Source: docs/pages/native-engine.md: "A margin call sells the shortage times
    // `margin_call_multiple`, cut to whole steps and at most what is held." and "A margin
    // call trades at once, at the price at which the account's look finds the shortage".
    // expectation corrected: 1 unit and -7 left -> 2 units and -6 left, because one
    // whole unit below a step is the script's rule.
    // expectation corrected: call one behind the cover at 90 -> call zero at the close, 92.
    const std::vector<Trade> trades{
        {"short", 1, -10, 90}, {"Margin call 0", 1, 2, 92}, {"cover", 2, 2, 90}};
    return book.drive(row, {flat(100), {100, 101, 89, 92, 1, 0}, flat(90)})
        && book.record.check(row, book.physical_position().signed_units, trades, -6, {"Margin call 0"});
}

// A later look changes the shortage, then the account recovers. The later
// shortage makes a new one, recovery changes nothing.
bool recount() {
    ClosingBook book;
    auto& m = book.orders;
    m.jump(100);
    m.start();
    m.place(m.quote({"buy", "buy"}, om::Side::Buy, 20, {}));
    m.jump(100);
    m.look(99);
    const auto check = [&](om::Steps units, om::Ticket place, const char* id,
                           unsigned long long numbers) {
        std::fprintf(stderr, "recount: orders %zu/1 numbers %llu/%llu\n", m.orders().size(),
                     static_cast<unsigned long long>(m.state().margin_calls), numbers);
        if (m.orders().size() != 1) {
            std::fprintf(stderr, "recount FAIL: order NOT COMPARED, expected one\n");
            return false;
        }
        const auto& o = m.orders().front();
        std::fprintf(stderr, "recount: id %s/%s units %lld/%lld place %llu/%llu\n",
                     o.terms.lot_id.text().c_str(), id, static_cast<long long>(o.steps),
                     static_cast<long long>(units), static_cast<unsigned long long>(o.place),
                     static_cast<unsigned long long>(place));
        // Source: derived: rule 21c, each order made takes the next number and advances the count once.
        return m.state().margin_calls == numbers && o.terms.lot_id == id && o.steps == units
            && o.place == place;
    };
    // Source: derived: rules 21b and 21c, 990 - 980 < 49.5 gives one, directly behind the buy.
    bool ok = check(1, 2, "Margin call 0", 1);
    m.look(95);
    // Source: derived: rules 21b and 21c, floor((950 - 900) / 47.5) * 4 = 4; a later shortfall
    // is a new call with a new place behind intervening orders and the next number.
    ok &= check(4, 3, "Margin call 1", 2);
    m.look(100);
    // Source: derived: rule 21b, 1000 - 1000 = 0 leaves the four where they were.
    ok &= check(4, 3, "Margin call 1", 2);
    if (!ok) std::fprintf(stderr, "recount FAIL: a later look made the wrong order\n");
    return ok;
}

// No call would be found at a price of 0, but the one that waits trades there.
bool waiting_call_at_zero() {
    ClosingBook book;
    auto& m = book.orders;
    m.jump(100);
    m.start();
    m.place(m.quote({"buy", "buy"}, om::Side::Buy, 20, {}));
    m.jump(100);
    m.look(95); // 950 - 900 = 50 are missing, and floor(50 / 47.5) * 4 = 4.
    ++book.bar;
    for (const auto& fill : m.jump(0)) book.filled(fill);
    const auto numbers = static_cast<unsigned long long>(m.state().margin_calls);
    std::fprintf(stderr, "call at 0: numbers %llu/1\n", numbers);
    // Source: docs/order-machine.md: "At a price of exactly 0 no call is found and none is
    // numbered ... A call that waits already trades there with the count it had, like at any
    // other price."
    return book.record.check("call at 0", m.held(), {{"Margin call 0", 1, -4, 0}}, 16,
                             {"Margin call 0"}) && numbers == 1;
}

// A cut that covers the shortage cannot withdraw the call behind it.
bool between_rounds() {
    struct Replacement final : ClosingBook {
        void calculate(double price, bool closing) override {
            if (!bar) return ClosingBook::calculate(price, closing);
            orders.cancel_all();
            orders.place(orders.closing({"cut", "cut"}, {}, QuantityIntent::units(1)));
        }
    } book;
    om::Run run(book.orders, {false, false, true}, book);
    run.open(99);
    run.close(99);
    ++book.bar;
    run.open(98);
    run.move(97);
    run.move(101);
    run.close(99);
    ++book.bar;
    run.open(100);
    // expectation corrected: bar 2 at 100 -> bar 1 at 99, because orders on
    // close take the deferred call after the cut at this close (rules :101).
    const std::vector<Trade> trades{{"buy", 1, 20, 100}, {"cut", 1, -1, 99},
                                    {"Margin call 1", 1, -1, 99}};
    // Source: derived: rule 21b, 19 * 49.5 < 980 leaves call one intact; 20 - 1 - 1 = 18.
    return book.record.check("between rounds", book.orders.held(), trades, 18, {"Margin call 1"});
}
} // namespace

int main() {
    bool ok = long_book("A", Timing::AfterCalculation, false);
    ok &= long_book("B", Timing::NextEligiblePoint, false);
    ok &= immediate("C", true);
    ok &= immediate("D", false);
    ok &= long_book("E", Timing::AfterCalculation, true);
    ok &= short_books();
    ok &= fixed_books();
    ok &= turn_on_the_way();
    ok &= call_behind_close();
    ok &= call_before_close();
    ok &= call_behind_cover("held call behind a later cover");
    ok &= recount();
    ok &= waiting_call_at_zero();
    ok &= between_rounds();
    return ok ? 0 : 1;
}
