// SPDX-License-Identifier: Apache-2.0
// Sizes in a native book are whole counts of one unit, 0.00000001 at first, in 64 bits. An
// order without room there makes the unit larger, by ten as often as it takes, as long as every
// count of the book stays a whole number (docs/pages/native-engine.md, "What a host gets from a
// quantity").
//
// The numbers of `trades`, `fees` and `whole_equity` are those of version 1.16.0. It prints the
// same with a quantity step of 1, of 1000 and with none, except where a step cuts a size worked
// out from money. It trades the orders of `declared_steps`, too.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace r4_test;

const std::optional<double> steps[] = {std::nullopt, 1.0, 1000.0};

NativeRunSpec million(std::optional<double> step = {}, double percent = 0) {
    auto out = spec("growing-unit", percent);
    out.initial_capital = 1000000;
    out.price_tick = 1e-7;
    out.quantity_grid = step;
    out.fee_kind = NativeFeeKind::Percent;
    out.close_execution = NativeCloseExecution::NextEligiblePoint;
    return out;
}

// The first calculation sends the entries, the third one what `later` sends. A market order
// trades at the next bar: the entries at 0.000004, the later ones at 0.000005.
struct Plan {
    std::vector<no::Request> entries;
    std::function<void(Host&)> later = {};
    double second = 4e-6, fifth = 5e-6;
};

void play(Host& host, const Plan& plan, const NativeRunSpec& terms = million()) {
    host.calculation = [&plan](Host& h) {
        if (h.calculations == 1)
            for (const auto& entry : plan.entries) put(h, entry);
        if (h.calculations == 3 && plan.later) plan.later(h);
    };
    run(host, terms, {4e-6, plan.second, 4e-6, 5e-6, plan.fifth, 6e-6});
    completed(host);
    CHECK(events<no::RejectedEvent>(host).empty());
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

std::function<void(Host&)> sends(const no::Request& request) {
    return [request](Host& h) { put(h, request); };
}

// A stop at 0.0000032 with a target at 0.0000055. The one that trades ends the other.
std::function<void(Host&)> protects(double units) {
    return [units](Host& h) {
        auto stop = reduce(units, "stop"), target = reduce(units, "target");
        stop.trigger = no::Stop{3.2e-6};
        stop.group = no::Member{1, 1, no::GroupEffect::Cancel};
        target.trigger = no::Limit{5.5e-6};
        target.group = no::Member{1, 2, no::GroupEffect::Cancel};
        put(h, stop);
        put(h, target);
    };
}

std::string label(const std::string& what, const std::optional<double>& step) {
    return step ? what + ", step " + std::to_string(static_cast<int>(*step)) : what;
}

// The equity at 0.000006 while all is held, then the closed profit of each way out.
struct Program {
    const char* name;
    std::vector<double> entries;
    double units, held, half, whole, stop, target;
};
const Program programs[] = {
    {"5e10 units", {5e10}, 5e10, 1100000, 25000, 50000, -40000, 75000},
    {"two orders of 6e10 units", {6e10, 6e10}, 1.2e11, 1240000, 60000, 120000, -96000, 180000},
    {"2.5e11 units", {2.5e11}, 2.5e11, 1500000, 125000, 250000, -200000, 375000},
    {"1e13 units", {1e13}, 1e13, 21000000, 5000000, 10000000, -8000000, 15000000},
};

void trades(const Program& p, const std::optional<double>& step) {
    const double units = p.units;
    std::vector<no::Request> market, limit;
    for (const double size : p.entries) {
        market.push_back(tx(size));
        limit.push_back(tx(size));
        limit.back().trigger = no::Limit{3.5e-6};
    }
    const auto ends = [&](const char* what, double profit, double left, const Plan& plan) {
        const auto name = label(std::string(p.name) + ", " + what, step);
        test(name.c_str(), [&] {
            Host host;
            play(host, plan, million(step));
            near(host.net(), profit);
            near(host.native_marked_equity(6e-6), 1000000 + profit + left * (left > 0 ? 2e-6 : 1e-6));
            CHECK(host.physical_position().signed_units == left);
        });
    };
    test(p.name, [&] {
        Host host;
        play(host, {market}, million(step));
        CHECK(host.physical_position().signed_units == units);
        CHECK(host.lots().size() == p.entries.size());
        near(host.native_marked_equity(6e-6), p.held);
    });
    ends("half", p.half, units / 2, {market, sends(reduce(units / 2))});
    ends("whole", p.whole, 0, {market, sends(reduce(units))});
    ends("everything", p.whole, 0, {market, sends(flat())});
    ends("turn", p.whole, -units, {market, sends(tx(-2 * units))});
    ends("turn to", p.whole, -units, {market, sends({no::ReverseTo{-units}, "turn", ""})});
    ends("stop", p.stop, 0, {market, protects(units), 4e-6, 3.2e-6});
    ends("target", p.target, 0, {market, protects(units), 4e-6, 5.5e-6});
    // From 0.0000035 to 0.000005 it is as far as from 0.000004 to 0.0000055.
    ends("limit entry", p.target, 0, {limit, sends(reduce(units)), 3.5e-6});
}

void fees() {
    // 0.1 % of 1,000,000 at the entry and of 1,250,000 at the close.
    test("2.5e11 units with a fee, whole", [] {
        Host host;
        play(host, {{tx(2.5e11)}, sends(reduce(2.5e11))}, million({}, 0.1));
        near(host.net(), 247750);
    });
    test("2.5e11 units with a fee, half", [] {
        Host host;
        play(host, {{tx(2.5e11)}, sends(reduce(1.25e11))}, million({}, 0.1));
        near(host.net(), 123875);
        near(host.native_marked_equity(6e-6), 1373375);
    });
}

void whole_equity() {
    for (const auto time : {no::SizeTime::AtMatch, no::SizeTime::AtAcceptance}) {
        const bool late = time == no::SizeTime::AtMatch;
        no::Sized all;
        all.basis = no::EquityFraction{1};
        all.time = time;
        const no::Request market{all, "entry", ""};
        auto limit = market;
        limit.trigger = no::Limit{3.5e-6};
        for (const auto& step : steps) {
            const auto name = label(late ? "the whole equity, reckoned at the fill"
                                         : "the whole equity, reckoned at the call", step);
            test(name.c_str(), [&] {
                Host host;
                play(host, {{market}, sends(flat())}, million(step));
                near(host.net(), 250000);
                REQUIRE(host.rows().size() == 1);
                CHECK(host.rows()[0].qty == 2.5e11);
            });
            test((name + ", limit").c_str(), [&] {
                Host host;
                play(host, {{limit}, {}, 3.5e-6}, million(step));
                // 1,000,000 / 0.0000035, cut to whole steps.
                near(host.physical_position().signed_units,
                     !late ? 2.5e11 : !step ? 1000000 / 3.5e-6 : *step == 1 ? 285714285714.0 : 285714285000.0);
            });
        }
    }
}

// A declared step doesn't bound the size: the book counts in finer units all the same.
void declared_steps() {
    const std::vector<double> orders[] = {{5e10, 5e10}, {2.5e11}};
    for (const double step : {1.0, 100.0}) {
        for (const double side : {1.0, -1.0}) {
            for (const auto& sizes : orders) {
                double units = 0;
                std::vector<no::Request> entries;
                for (const double size : sizes) {
                    units += size;
                    entries.push_back(tx(side * size));
                }
                const auto name = label(std::string(sizes.size() > 1 ? "twice 5e10 units" : "2.5e11 units at once")
                                            + (side > 0 ? ", long" : ", short"), step);
                test(name.c_str(), [&] {
                    Host host;
                    play(host, {entries}, million(step));
                    CHECK(host.physical_position().signed_units == side * units);
                    CHECK(host.lots().size() == sizes.size());
                });
                test((name + ", closed").c_str(), [&] {
                    Host host;
                    play(host, {entries, sends(reduce(units))}, million(step));
                    near(host.net(), side * units * 1e-6);
                    CHECK(host.physical_position().signed_units == 0);
                });
            }
        }
    }
    // A step of 0.25 is 25 units of 0.01 and no whole number of 0.1. In units of 0.01 there is
    // room for 40 of these orders, not for 41.
    test("the declared step stays a whole number of units", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1)
                for (int i = 0; i < 41; ++i) put(h, tx(2.25e15));
            if (h.calculations == 2) {
                CHECK(h.physical_position().signed_units == 9e16);
                put(h, reduce(9e16));
            }
        };
        run(host, million(0.25), {4e-6, 4e-6, 4e-6, 4e-6});
        completed(host);
        const auto refusals = events<no::MatchRejectedEvent>(host);
        REQUIRE(refusals.size() == 1);
        CHECK(refusals.front().reason == no::MatchRejectReason::UnrepresentableQuantity);
        CHECK(host.rows().size() == 40);
        CHECK(host.physical_position().signed_units == 0);
    });
}

// "A size that is a whole number of the book's unit trades exactly as it was named"
// (docs/order-machine.md), as in version 1.16.0. A double doesn't hold the count of these units in
// 0.00000001.
void as_named() {
    for (const auto& step : {steps[0], steps[1]}) {
        for (const double units : {100'000'000'004.0, -100'000'000'004.0}) {
            const auto name = label(units > 0 ? "100,000,000,004 units, long" : "100,000,000,004 units, short", step);
            test(name.c_str(), [&] {
                Host host;
                play(host, {{tx(units)}}, million(step));
                CHECK(host.physical_position().signed_units == units);
            });
        }
    }
}

// A close asks for what is held, whatever it names.
void closes_of_more() {
    for (const auto& step : steps) {
        for (const double held : {5e10, 2.5e11}) {
            for (const double named : {1e12, 0x1p64, 1e300}) {
                const auto ends = [&](const char* what, double price, const Plan& plan) {
                    const auto name = label(what, step);
                    test(name.c_str(), [&] {
                        Host host;
                        play(host, plan, million(step));
                        near(host.net(), held * (price - 4e-6));
                        CHECK(host.physical_position().signed_units == 0);
                        CHECK(host.rows().size() == 1);
                    });
                };
                ends("a close of more than is held", 5e-6, {{tx(held)}, sends(reduce(named))});
                ends("a stop of more than is held", 3.2e-6, {{tx(held)}, protects(named), 4e-6, 3.2e-6});
                ends("a target of more than is held", 5.5e-6, {{tx(held)}, protects(named), 4e-6, 5.5e-6});
            }
        }
    }
    test("a close of 2^64 units ends a position of 0.00000004", [] {
        Host host;
        play(host, {{tx(4e-8)}, sends(reduce(0x1p64))});
        CHECK(host.physical_position().signed_units == 0);
        CHECK(host.rows().size() == 1);
    });
    test("a waiting close is replaced by one of more than is held", [] {
        Host host;
        play(host, {{tx(2.5e11)}, [](Host& h) {
            auto target = reduce(1, "target");
            target.trigger = no::Limit{5.5e-6};
            const auto old = put(h, target);
            target.intent = no::Reduce{no::ExplicitUnits{1e300}};
            CHECK(h.replace(old, target).status == no::ReplaceStatus::Replaced);
        }, 4e-6, 5.5e-6});
        near(host.net(), 375000);
        CHECK(host.physical_position().signed_units == 0);
    });
    // One that waits for its entry takes what that opens. A lot of eight decimals has no larger
    // unit, so the book stays in this one while the close waits and at its turn.
    for (const double side : {1.0, -1.0}) {
        for (const bool stop : {true, false}) {
            const auto name = std::string(stop ? "a stop" : "a target")
                + " of more than is held that waits for its entry, " + (side > 0 ? "long" : "short");
            test(name.c_str(), [&] {
                const double price = (side > 0) == stop ? 3e-6 : 5e-6;
                Host host;
                host.calculation = [&](Host& h) {
                    if (h.calculations > 1) return;
                    auto close = reduce(1e12);
                    close.owner = no::WaitForApplied{put(h, tx(side * 0.12345678))};
                    if (stop) close.trigger = no::Stop{price};
                    else close.trigger = no::Limit{price};
                    put(h, close);
                };
                run(host, million(), {4e-6, 4e-6, price, price});
                completed(host);
                CHECK(events<no::MatchRejectedEvent>(host).empty());
                CHECK(host.physical_position().signed_units == 0);
                REQUIRE(host.rows().size() == 1);
                CHECK(host.rows()[0].qty == 0.12345678);
                near(host.rows()[0].exit_price, price);
            });
        }
    }
}

void refused(Host& h, const no::Request& request, no::RequestRejectReason reason) {
    const auto out = h.submit(request);
    CHECK(out.status == no::SubmitStatus::Rejected && !out.handle);
    CHECK(out.reason == reason);
}

// A size that is no whole number of the larger unit keeps the unit as it is.
void small_sizes() {
    using Reason = no::RequestRejectReason;
    test("a lot of eight decimals refuses the large order by name", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, tx(0.12345678));
            if (h.calculations == 2) {
                refused(h, tx(2.5e11), Reason::InvalidQuantity);
                near(h.physical_position().signed_units, 0.12345678);
                put(h, reduce(0.12345678));
            }
            if (h.calculations == 3) put(h, tx(2.5e11));
        };
        run(host, million(), {4e-6, 4e-6, 4e-6, 4e-6});
        completed(host);
        CHECK(host.physical_position().signed_units == 2.5e11);
    });
    test("a waiting order of eight decimals refuses it too", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations > 1) return;
            auto small = tx(0.12345678);
            small.trigger = no::Limit{1e-6};
            const auto waiting = put(h, small);
            refused(h, tx(2.5e11), Reason::InvalidQuantity);
            CHECK(h.cancel(waiting).status == no::CancelStatus::Cancelled);
            put(h, tx(2.5e11));
        };
        run(host, million(), {4e-6, 4e-6});
        completed(host);
        CHECK(host.physical_position().signed_units == 2.5e11);
    });
    // Beside the small lot each of the large orders fits alone. Once it has left, a larger unit
    // has room for both.
    test("two orders that get their room at the fill", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, tx(0.12345678));
            if (h.calculations != 2) return;
            put(h, reduce(0.12345678));
            put(h, tx(5e10));
            put(h, tx(5e10));
        };
        run(host, million(), {4e-6, 4e-6, 4e-6});
        completed(host);
        CHECK(events<no::MatchRejectedEvent>(host).empty());
        CHECK(host.lots().size() == 2);
        CHECK(host.physical_position().signed_units == 1e11);
    });
    test("a waiting order of whole units trades them in the larger unit", [] {
        Host host;
        auto waiting = tx(1.5, "waiting");
        waiting.trigger = no::Limit{3.5e-6};
        play(host, {{waiting, tx(2.5e11)}, {}, 4e-6, 3.5e-6});
        REQUIRE(host.lots().size() == 2);
        CHECK(host.lots().front().qty == 2.5e11);
        near(host.lots().back().qty, 1.5);
        near(host.physical_position().signed_units, 2.5e11 + 1.5);
    });
    test("a lot of seven decimals stays whole beside the large one", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, tx(0.1234567));
            if (h.calculations == 2) put(h, tx(2.5e11));
            if (h.calculations == 3) {
                REQUIRE(h.lots().size() == 2);
                near(h.lots().front().qty, 0.1234567);
                CHECK(h.lots().back().qty == 2.5e11);
                // The book counts in 0.0000001 now.
                refused(h, tx(0.12345678), Reason::OffGrid);
                refused(h, reduce(0.12345678), Reason::OffGrid);
                refused(h, tx(0.00000001), Reason::InvalidQuantity);
                put(h, reduce(2.5e11));
            }
            if (h.calculations == 4) {
                // The small lot went first, so as much is left of the large one.
                near(h.physical_position().signed_units, 0.1234567);
                put(h, reduce(1));
            }
            // An empty book has room in 0.00000001 again.
            if (h.calculations == 5) put(h, tx(0.00000001));
        };
        run(host, million(), {4e-6, 4e-6, 4e-6, 4e-6, 4e-6, 4e-6});
        completed(host);
        CHECK(host.physical_position().signed_units == 0.00000001);
    });
    test("2^63 units are too many", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations > 1) return;
            refused(h, tx(0x1p63), Reason::InvalidQuantity);
            put(h, tx(0x1p62));
        };
        run(host, million(), {4e-6, 4e-6});
        completed(host);
        CHECK(host.physical_position().signed_units == 0x1p62);
    });
}

// Once 0.00000001 has room for all again, the next order brings it back. An order for a share
// does so before the share is cut.
void third_of_one_unit(const char* beside, const std::function<void(Host&)>& first,
                       const std::function<void(Host&)>& second) {
    test((std::string("a third of one unit ") + beside).c_str(), [&] {
        Host host;
        no::RequestHandle lot;
        double closed = 0;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) {
                lot = put(h, tx(1));
                first(h);
            }
            if (h.calculations != 2) return;
            second(h);
            no::Request third{no::Reduce{no::ScopeFraction{1.0 / 3}}, "third", ""};
            third.owner = no::BindOpening{lot, h.cycle()};
            closed = apply(h, put(h, third)).closed_units;
        };
        run(host, million(), {4e-6, 4e-6, 4e-6});
        completed(host);
        CHECK(closed == 0.33333333);
    });
}

void shares() {
    no::RequestHandle other;
    third_of_one_unit("beside 5e10 units that trade at once", [](Host&) {},
                      [](Host& h) { apply(h, put(h, tx(5e10))); });
    third_of_one_unit("beside a waiting order that is replaced",
                      [&](Host& h) {
                          auto limit = tx(5e10);
                          limit.trigger = no::Limit{1e-6};
                          other = put(h, limit);
                      },
                      [&](Host& h) {
                          auto limit = tx(4.5e10);
                          limit.trigger = no::Limit{1e-6};
                          CHECK(h.replace(other, limit).status == no::ReplaceStatus::Replaced);
                      });
    third_of_one_unit("behind 2.5e11 units that are sold",
                      [&](Host& h) { other = put(h, tx(2.5e11)); },
                      [&](Host& h) {
                          auto close = reduce(2.5e11);
                          close.owner = no::BindOpening{other, h.cycle()};
                          apply(h, put(h, close));
                      });
}

// An order that takes the place of another needs room for the larger of the two, not for both.
// 0.00000001 has room for 5e10 units and none for 1e11.
void replacements() {
    const auto unit = [](const Host& h) -> double {
        const auto* book = NativeExecutionConsumer::settlement_book(h);
        REQUIRE(book);
        return book->book_unit();
    };
    const auto at = [](no::Request order, const no::Trigger& trigger) {
        order.trigger = trigger;
        return order;
    };
    no::Sized share; // 200,000 of 1,000,000 buy 5e10 units at 0.000004
    share.basis = no::EquityFraction{0.2};
    share.time = no::SizeTime::AtAcceptance;
    const auto market = tx(5e10), limit = at(market, no::Limit{1e-6}), stop = at(market, no::Stop{9e-6}),
               bought = at({share, "open", ""}, no::Limit{1e-6});
    struct Case { const char* name; no::Request older, newer; double price; };
    for (const auto& c : {Case{"a stop takes the place of a limit", limit, stop, 9e-6},
                          Case{"an order at market takes the place of another", market, market, 4e-6},
                          Case{"a size from money takes the place of a limit", limit, bought, 1e-6}}) {
        test(c.name, [&] {
            Host host;
            host.calculation = [&](Host& h) {
                if (h.calculations > 1) return;
                auto order = put(h, c.older);
                // At market the first of the two that go waits in a short row, the second in a whole one.
                for (int i = 0; i < 2; ++i) {
                    const auto out = h.replace(order, c.newer);
                    REQUIRE(out.status == no::ReplaceStatus::Replaced && out.successor);
                    order = *out.successor;
                    CHECK(unit(h) == 1e-8);
                }
            };
            run(host, million(), {4e-6, c.price, c.price});
            completed(host);
            near(host.physical_position().signed_units, 5e10);
        });
    }
    test("a refused call leaves the older order and its room", [&] {
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations > 1) return;
            put(h, limit);
            const auto second = put(h, limit);
            CHECK(unit(h) == 1e-7);
            CHECK(h.replace(second, at(tx(0), no::Limit{1e-6})).status == no::ReplaceStatus::ReplaceRejected);
            CHECK(unit(h) == 1e-7);
        };
        run(host, million(), {4e-6, 1e-6, 1e-6});
        completed(host);
        CHECK(host.physical_position().signed_units == 1e11);
    });
}

// A preview answers in the unit that it needs and leaves the book in the one that it found.
void questions() {
    // This share of the equity gets its units at the fill, so the call itself needs no room.
    const auto asks = [](Host& h, double share, double units, double unit) {
        no::Sized size;
        size.basis = no::EquityFraction{share};
        const auto order = put(h, {size, "entry", ""});
        const auto* book = NativeExecutionConsumer::settlement_book(h);
        REQUIRE(book && book->book_unit() == unit);
        const auto before = h.native_continuation_hash();
        const auto answer = h.inspect_current_execution(command(order));
        CHECK(answer.settlement_readiness == ex::Status::Applied);
        near(answer.account.signed_units_after, units);
        CHECK(book->book_unit() == unit);
        CHECK(h.native_continuation_hash() == before);
    };
    test("a preview of 2.5e11 units leaves the finest unit", [&] {
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) asks(h, 1, 2.5e11, 1e-8);
        };
        run(host, million(), {4e-6, 4e-6});
        completed(host);
        CHECK(host.physical_position().signed_units == 2.5e11);
    });
    test("a preview of 2.5e9 units leaves the larger unit", [&] {
        // The large lot is closed, but no order has brought the finer unit back.
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(2.5e11));
            if (h.calculations == 2) put(h, flat());
            if (h.calculations == 3) asks(h, 0.01, 2.5e9, 1e-7);
        };
        run(host, million(), {4e-6, 4e-6, 4e-6, 4e-6});
        completed(host);
        CHECK(host.physical_position().signed_units == 2.5e9);
    });
}

void margin_call() {
    test("a margin call sells units of the grown book", [] {
        // Three orders of 8e10 units at 0.000004. At 0.000002 they have lost 480,000, so 140,000
        // are there, and half of the position's worth, 240,000, is due. What is missing takes
        // 100,000 / (0.000002 / 2) = 1e11 units, and the call is for twice as many.
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations > 1) return;
            for (int i = 0; i < 3; ++i) put(h, tx(8e10));
        };
        auto terms = million();
        terms.initial_capital = 620000;
        terms.margin = NativeMarginModel{0, 0, 0.5, 0.5, 2};
        run(host, terms, {4e-6, 4e-6, 2e-6, 2e-6});
        completed(host);
        const auto calls = events<no::MarginCallEvent>(host);
        REQUIRE(calls.size() == 1);
        near(calls.front().units, 2e11);
        near(host.physical_position().signed_units, 4e10);
    });
    test("a margin call is cut to whole units of the grown book", [] {
        // 1e11 units count in 0.0000001. At 3 the money lacks 500,000, so 1,000,000 / 3 units
        // restore it. The call is for twice as many, 666,666.66666666 and more.
        // expectation corrected: 666666.6666666 -> 666666.6666667, because four last bits of sums
        // of 1.5e11 are worth more than a step, and "a call that lies that close below its next
        // whole step sells this step as well, never more than one" (docs/pages/native-engine.md).
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, tx(1e11));
        };
        auto terms = million();
        terms.initial_capital = 249999500000;
        terms.margin = NativeMarginModel{0, 0, 0.5, 0.5, 2};
        run(host, terms, {4, 4, 3, 3});
        completed(host);
        const auto calls = events<no::MarginCallEvent>(host);
        REQUIRE(calls.size() == 1);
        CHECK(std::abs(calls.front().units - 666666.6666667) < 1e-8);
    });
    test("the last bits of large sums make no second margin call", [] {
        // 1e11 units are sold at 4. At 5 the money lacks 500,001, so 200,000.4 units restore it,
        // and the next step goes with them, as above. The two sums are 2.5e11 then and still lie
        // one last bit apart, as much money as 122 steps restore. That is no shortage.
        // Red before the change: the last bits made the call 488 steps larger.
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, tx(-1e11));
        };
        auto terms = million();
        terms.initial_capital = 349999499999;
        terms.margin = NativeMarginModel{0, 0, 0.5, 0.5, 1};
        run(host, terms, {4, 4, 5, 5, 5});
        completed(host);
        const auto calls = events<no::MarginCallEvent>(host);
        REQUIRE(calls.size() == 1);
        CHECK(std::abs(calls.front().units - 200000.4000001) < 1e-8);
    });
}

// The digest of the last report point "is the point's, whenever it is asked for"
// (docs/pages/native-engine.md). So the lot in it keeps the count that it had there, also when the
// book has taken another unit behind the point. A run that records its digests works each one out at
// its point, the other one only when the program asks.
void a_point_ahead_of_another_unit() {
    enum Way { Larger, Back, Called };
    const char* const names[] = {"an order behind a report point makes the unit larger",
                                 "an order behind a report point brings the first unit back",
                                 "a margin call behind a report point brings the first unit back"};
    auto small = tx(0.12345678), large = tx(2.5e11);
    small.trigger = large.trigger = no::Limit{1e-6};
    for (const Way way : {Larger, Back, Called}) {
        const auto asked_behind_it = [&](bool recorded) {
            Host host;
            no::RequestHandle waiting;
            std::uint64_t digest = 0;
            host.calculation = [&](Host& h) {
                if (h.calculations == 1) put(h, tx(1e10));
                if (h.calculations == (way == Larger ? 3 : 1)) {
                    waiting = put(h, large);
                    refused(h, small, no::RequestRejectReason::OffGrid); // the unit is 0.0000001 now
                }
                // Without the large order the unit stays until the book next looks for room.
                if (h.calculations == 2 && way != Larger)
                    CHECK(h.cancel(waiting).status == no::CancelStatus::Cancelled);
                if (h.calculations == 3 && way == Back) put(h, small);
                if (h.calculations == 3 && way != Called) digest = h.broker_state_hash();
            };
            // At 0.000002 the position has lost 20,000 of 25,000, and half of its worth, 10,000, is due.
            host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
                if (fill.closed_units > 0) digest = h.broker_state_hash();
            };
            auto terms = million();
            terms.report_policy = NativeReportPolicy::KernelRecorded;
            if (way == Called) {
                terms.initial_capital = 25000;
                terms.margin = NativeMarginModel{0, 0, 0.5, 0.5, 1};
            }
            host.set_broker_state_hash_recording(recorded);
            const double last = way == Called ? 2e-6 : 4e-6;
            run(host, terms, {4e-6, 4e-6, last, last});
            completed(host);
            CHECK(digest != 0);
            return digest;
        };
        test(names[way], [&] { CHECK(asked_behind_it(false) == asked_behind_it(true)); });
    }
}
} // namespace

int main() {
    for (const auto& step : steps)
        for (const auto& program : programs) trades(program, step);
    fees();
    whole_equity();
    declared_steps();
    as_named();
    closes_of_more();
    small_sizes();
    shares();
    replacements();
    questions();
    margin_call();
    a_point_ahead_of_another_unit();
    return failures ? 1 : 0;
}
