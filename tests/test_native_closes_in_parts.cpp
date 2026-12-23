// SPDX-License-Identifier: Apache-2.0
// A program works out its sizes as doubles: 1000 / 86 is 11.627906976744185.
// The book counts units of 0.00000001, here 1,162,790,697 of them. A program
// that closes by the sizes it sent, by their sum, by parts of them or by the
// position it reads is flat all the same, and one that leaves a unit on purpose
// keeps it. Sizes that lie between two declared steps are counted in the same
// units and end where they end in a run without a step.
//
// docs/pages/native-engine.md, "What a host gets from a quantity": an order
// "closes a lot whole when less than one `1e-8` unit would stay of that lot,
// and it is over there when less than one would stay of the order, by the
// counts or by the sizes as asked for. A close that ends inside a lot goes up
// to the next whole unit." The book of version 1.16.0 was a double, and there
// `a - a / 2 - a / 2` is zero.
//
// Every row runs long and short, with orders executed at once and with orders
// that trade at the next price, and by Reduce and by Transact where its orders
// only close.
//
// Red before: every size was cut down by itself. Parts left a unit or more, and
// the sale of a sum opened the other side. A sum named at the match was refused,
// or stopped the run, when it stood a last bit beside what is held. With a declared
// step a third of three still sold a unit less, and what the program then worked
// out as its rest left units open or was refused. The sum of more than ten large sizes
// left units open, opened the other side or was refused.
#include "native_current_fixture.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

// What an order asks for, worked out from the position read before it. Units of
// a long are positive here, and a short row is the mirror.
using Order = std::function<double(double held)>;

Order by(double units) {
    return [units](double) { return units; };
}

struct Row {
    const char* name;
    std::vector<Order> orders;
    std::vector<std::int64_t> after;  // the position after the last orders, in units of 0.00000001
    std::size_t trades;
    std::optional<double> step = {};
};

enum class Kind { Reduce, Transact };
enum class Fills { AtOnce, NextPrice };

std::int64_t counted(double units) { return std::llround(units * 1e8); }

void play(const Row& row, double side, Kind kind, Fills fills) {
    Host host;
    std::vector<double> held;
    const auto read = [&](const Host& h) { return side * h.physical_position().signed_units; };
    const auto send = [&](Host& h, const Order& order) {
        const double units = order(read(h));
        return put(h, kind == Kind::Reduce && units < 0 ? reduce(-units) : tx(side * units));
    };
    host.calculation = [&](Host& h) {
        if (fills == Fills::AtOnce) {
            if (h.calculations > 1) return;
            for (const auto& order : row.orders) {
                apply(h, send(h, order));
                held.push_back(read(h));
            }
            return;
        }
        // One order a bar. The next bar reads what it did.
        const auto bar = static_cast<std::size_t>(h.calculations);
        if (bar > 1) held.push_back(read(h));
        if (bar <= row.orders.size()) send(h, row.orders[bar - 1]);
    };
    auto setup = spec("closes-in-parts");
    setup.quantity_grid = row.step;
    if (fills == Fills::NextPrice) setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (std::size_t i = 0; i <= row.orders.size(); ++i)
        bars.push_back({1, 1, 1, 1, 1, T + static_cast<std::int64_t>(i) * 60000});
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);

    REQUIRE(held.size() == row.orders.size());
    const std::size_t before = held.size() - row.after.size();
    for (std::size_t i = 0; i < row.after.size(); ++i) {
        const auto units = counted(held[before + i]);
        if (units != row.after[i])
            std::printf(" after order %zu: actual=%lld expected=%lld\n", before + i + 1,
                        static_cast<long long>(units), static_cast<long long>(row.after[i]));
        CHECK(units == row.after[i]);
    }
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == row.orders.size());
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    CHECK(host.rows().size() == row.trades);
    CHECK(host.lots().empty() == (row.after.back() == 0));
}

// The run works out 1000 / price for each entry, or the host does at the match.
// The program sells the sum of the same three quotients.
struct Quotients : Host {
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = 1000 / facts.default_resolved_price;
        return terms;
    }
};

void entries_worth_1000(Host& host, double side, const no::OrderIntent& entry) {
    host.calculation = [&](Host& h) {
        if (h.calculations <= 3) {
            apply(h, put(h, {entry, "open", ""}));
            return;
        }
        CHECK(counted(side * h.physical_position().signed_units) == 3'435'811'489);
        apply(h, put(h, tx(-side * (1000.0 / 86 + 1000.0 / 87 + 1000.0 / 89))));
    };
    run(host, spec("closes-in-parts"), {86, 87, 89, 90});
    completed(host);
    CHECK(host.physical_position().signed_units == 0 && host.lots().empty());
    CHECK(host.rows().size() == 3);
}

// A target for half of an entry and a stop for all of it. The target ends the
// stop of a cancel group, and the program closes the other half itself. In a
// reduce group the stop keeps what the target left.
void target_and_stop(double side, no::GroupEffect effect) {
    const double units = 1000.0 / 86;
    const auto at = [&](double level) { return 100 + side * level; };
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side * units));
        if (h.calculations == 2) {
            auto target = reduce(units / 2, "target"), stop = reduce(units, "stop");
            target.trigger = no::Limit{at(5)};
            stop.trigger = no::Stop{at(-5)};
            target.group = no::Member{1, 1, effect};
            stop.group = no::Member{1, 2, effect};
            put(h, target);
            put(h, stop);
        }
        if (h.calculations == 4) {
            CHECK(counted(side * h.physical_position().signed_units) == 581'395'348);
            if (effect == no::GroupEffect::Cancel) put(h, reduce(units / 2));
        }
    };
    auto setup = spec("closes-in-parts");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {at(0), at(0), at(5), at(5), at(-5)});
    completed(host);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 3);
    CHECK(host.physical_position().signed_units == 0 && host.lots().empty());
    CHECK(host.rows().size() == 2);
}

// A roster names the first and the third entry. The host closes it in two
// halves of their own sum, and names the size at the match. The second entry
// stays.
void roster_in_halves(double side) {
    struct Halves : Host {
        const double first = 1000.0 / 88, third = 1000.0 / 90;
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
                terms.units = (first + third) / 2;
            return terms;
        }
    } host;
    no::CohortHandle roster{};
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            h.cohort_add(roster, put(h, tx(side * host.first)));
            put(h, tx(side * 1000.0 / 87));
            h.cohort_add(roster, put(h, tx(side * host.third)));
        } else if (h.calculations < 4) {
            no::Request half{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "half", ""};
            half.owner = no::BindCohort{roster};
            put(h, half);
        }
    };
    auto setup = spec("closes-in-parts");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100, 100});
    completed(host);
    CHECK(counted(side * host.physical_position().signed_units) == 1'149'425'287);
    CHECK(host.lots().size() == 1 && host.rows().size() == 3);
}

// Shares of the position that the run works out, each measured at the call. All
// are sent together, so none sees what the others leave.
void shares_of_the_call(double side, const std::vector<double>& entries, double part,
                        const std::vector<std::int64_t>& closes) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1)
            for (const double units : entries) put(h, tx(side * units));
        if (h.calculations == 2)
            for (std::size_t i = 0; i < closes.size(); ++i)
                put(h, {no::Reduce{no::ScopeFraction{part, no::ScopeClaim::Gross,
                                                     no::ScopeBasis::AtAcceptance}}, "part", ""});
    };
    auto setup = spec("closes-in-parts");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {1, 1, 1});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == entries.size() + closes.size());
    for (std::size_t i = 0; i < closes.size(); ++i)
        CHECK(counted(fills[entries.size() + i].closed_units) == closes[i]);
    CHECK(host.physical_position().signed_units == 0 && host.lots().empty());
}

// The sale of 34.358114906 ends where the entries end, and pays 100 for each of
// their 34.35811489 units.
void pays_for_what_it_trades(double side) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        double sum = 0;
        for (const double price : {86.0, 87.0, 89.0}) {
            apply(h, put(h, tx(side * 1000 / price)));
            sum += 1000 / price;
        }
        const auto fill = apply(h, put(h, tx(-side * sum)));
        near(fill.current_ticket, 3435.811489);
        CHECK(counted(fill.closed_units) == 3'435'811'489 && fill.opened_units == 0);
        CHECK(fill.filled_working == fill.closed_units);
    };
    auto setup = spec("closes-in-parts", 100);
    setup.fee_kind = NativeFeeKind::CashPerUnit;
    run(host, setup, {1, 1});
    completed(host);
}

// The host names the sum of its two entries at the match, for a close or for an
// opening that only closes the other side. The sum can stand a last bit beside what
// is held: 0.1 + 0.2 is 0.30000000000000004 of 0.3, and 0.7 + 0.1 is
// 0.7999999999999999 of 0.8. These two lie between two steps of 0.5.
void sum_named_at_the_match(double side, std::optional<double> step, no::OpeningShape shape,
                            no::ExecutionGridPolicy policy) {
    struct Named : Host {
        double units = 0;
        no::OpeningShape shape = no::OpeningShape::Transact;
        no::ExecutionGridPolicy policy = no::ExecutionGridPolicy::ExplicitUnits;
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
                terms.units = units;
                terms.shape = shape;
                terms.grid_policy = policy;
            }
            return terms;
        }
    } host;
    const double first = step ? 0.7 : 0.1, second = step ? 0.1 : 0.2;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        no::Request close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""};
        for (const double units : {first, second}) {
            const auto entry = put(h, tx(side * (step ? 1 : units)));
            apply(h, entry);
            if (!step) continue;
            // An entry is a whole number of steps. A close leaves less of it.
            host.units = 1 - units;
            close.owner = no::BindOpening{entry, h.cycle()};
            apply(h, put(h, close));
        }
        host.units = first + second;
        host.shape = shape;
        host.policy = policy;
        close.owner = no::Independent{};
        if (shape == no::OpeningShape::CloseOpposite)
            close.intent = no::HostSized{no::HostSizedKind::Open, side > 0 ? no::Side::Short : no::Side::Long};
        const auto all = put(h, close);
        const auto preview = h.inspect_current_execution(command(all));
        CHECK(!preview.terms_rejection && preview.settlement_readiness == ex::Status::Applied);
        const auto fill = apply(h, all);
        CHECK(counted(fill.closed_units) == (step ? 80'000'000 : 30'000'000) && fill.opened_units == 0);
        CHECK(fill.terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
    };
    auto setup = spec("closes-in-parts");
    setup.quantity_grid = step;
    run(host, setup, {1, 1});
    completed(host);
    CHECK(host.physical_position().signed_units == 0 && host.lots().empty());
    CHECK(host.rows().size() == (step ? 4u : 2u));
}

// One entry, then so many of another size, and a close by their own sum.
std::vector<Order> closed_by_sum(double first, int times, double each) {
    std::vector<Order> orders{by(first)};
    double sum = first;
    for (int i = 0; i < times; ++i) {
        orders.push_back(by(each));
        sum += each;
    }
    orders.push_back(by(-sum));
    return orders;
}

// The host names the sum of its entries at the match. 0.1 is 26,843,545.6 of the steps between
// two doubles of this size, so each addition puts 0.4 of a step on top. With eleven of them the
// sum stands 1.64 units of 0.00000001 above what is held, and with fourteen 2.09. It still means
// all of it, as in version 1.16.0.
void long_sum_named_at_the_match(double side, std::optional<double> step, no::OpeningShape shape,
                                 no::ExecutionGridPolicy policy, int times) {
    struct Named : Host {
        double units = 0;
        no::OpeningShape shape = no::OpeningShape::Transact;
        no::ExecutionGridPolicy policy = no::ExecutionGridPolicy::ExplicitUnits;
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
                terms.units = units;
                terms.shape = shape;
                terms.grid_policy = policy;
            }
            return terms;
        }
    } host;
    host.shape = shape;
    host.policy = policy;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        for (int i = 0; i <= times; ++i) {
            const double units = i ? 0.1 : 16'777'216;
            apply(h, put(h, tx(side * units)));
            host.units += units;
        }
        no::Request close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""};
        if (shape == no::OpeningShape::CloseOpposite)
            close.intent = no::HostSized{no::HostSizedKind::Open, side > 0 ? no::Side::Short : no::Side::Long};
        CHECK(apply(h, put(h, close)).opened_units == 0);
    };
    auto setup = spec("closes-in-parts");
    setup.quantity_grid = step;
    run(host, setup, {1, 1});
    completed(host);
    CHECK(host.physical_position().signed_units == 0 && host.lots().empty());
    CHECK(host.rows().size() == static_cast<std::size_t>(times) + 1);
}

// Forty lots of a million units. An order for no more than the oldest lot goes by its count.
// Only one for more can be a sum of several lots, and it is held against them.
void one_lot_goes_by_its_count(double side) {
    struct Watch {
        order_action::TradeWork work;
        order_action::TradeWork* before = std::exchange(order_action::TradeWork::active, &work);
        ~Watch() { order_action::TradeWork::active = before; }
    } watch;
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1)
            for (int i = 0; i < 40; ++i) put(h, tx(side * 1e6));
        if (h.calculations == 2) {
            put(h, tx(-side * 2e6));
            for (int i = 2; i < 40; ++i) put(h, tx(-side * 1e6));
        }
    };
    auto setup = spec("closes-in-parts");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {1, 1, 1});
    completed(host);
    CHECK(host.lots().empty() && host.rows().size() == 40);
    CHECK(watch.work.measures == 1);
}

// A sale cuts the older of two large entries, and the program closes the rest that it works
// out or the position that it reads. The run allows two lots, so both entries come in again
// only where nothing stayed of either.
void both_entries_again(double side, double first, double second, double sale, bool reads) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        const auto enter = [&] {
            for (const double units : {first, second}) apply(h, put(h, tx(side * units)));
        };
        enter();
        apply(h, put(h, reduce(sale)));
        apply(h, put(h, reduce(reads ? side * h.physical_position().signed_units : first + second - sale)));
        CHECK(h.lots().empty());
        enter();
    };
    auto setup = spec("closes-in-parts");
    setup.max_open_lots = 2;
    run(host, setup, {1, 1});
    completed(host);
    CHECK(host.lots().size() == 2 && host.rows().size() == 3);
}

struct Part {
    const char* name;
    double size;
    int times;
    std::int64_t sold;              // by each of them, in units of 0.00000001
    std::optional<double> rest = {};  // named by the program, if not what it works out
};

// An entry of 3 loses parts that lie between two steps. The host names each at the match,
// and it goes up to the next whole unit. Then the program closes the rest that it works
// out: 3 less these parts, one after the other. It names that at the match, too, or at the
// call.
void parts_between_steps(double side, double step, const Part& part, bool at_call) {
    struct Named : Host {
        double units = 0;
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
                terms.units = units;
                terms.grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
            }
            return terms;
        }
    } host;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        const no::Request named{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "part", ""};
        apply(h, put(h, tx(side * 3)));
        double rest = 3;
        host.units = part.size;
        for (int i = 0; i < part.times; ++i) {
            CHECK(counted(apply(h, put(h, named)).closed_units) == part.sold);
            rest -= part.size;
        }
        const std::int64_t held = 300'000'000 - part.times * part.sold;
        CHECK(counted(side * h.physical_position().signed_units) == held);
        host.units = part.rest.value_or(rest);
        const auto fill = apply(h, put(h, at_call ? reduce(host.units) : named));
        CHECK(counted(fill.closed_units) == held && fill.opened_units == 0);
    };
    auto setup = spec("closes-in-parts");
    setup.quantity_grid = step;
    run(host, setup, {1, 1});
    completed(host);
    CHECK(host.physical_position().signed_units == 0 && host.lots().empty());
}

// A fill takes its size off the other members of its group. As doubles 0.8 - 0.1 - 0.7
// leaves 1.1e-16 and 1 - 0.7 - 0.2 - 0.1 leaves 2.8e-17. Neither is a unit of the book, so
// "when its group has taken all of it, the request ends with `CancelReason::Group`"
// (docs/pages/native-engine.md). The step is 1, and a close has left 0.8 of the first entry.
void a_group_takes_all_of_a_size(double side, const no::Request& last,
                                 std::initializer_list<const char*> parts, double held) {
    struct Named : Host {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            const auto& request = facts.definition->request;
            if (std::holds_alternative<no::HostSized>(request.intent)) {
                terms.units = std::stod(request.label);
                terms.grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
            }
            return terms;
        }
    } host;
    const auto part = [](const char* units) {
        return no::Request{no::HostSized{no::HostSizedKind::Close, std::nullopt}, units, ""};
    };
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        apply(h, put(h, tx(side)));
        apply(h, put(h, part("0.2")));
        apply(h, put(h, tx(side)));
        for (const char* units : parts) {
            auto close = part(units);
            close.group = no::Member{7, 1, no::GroupEffect::Reduce};
            put(h, close);
        }
        auto other = last;
        other.group = no::Member{7, 2, no::GroupEffect::Reduce};
        put(h, other);
    };
    auto setup = spec("closes-in-parts");
    setup.quantity_grid = 1;
    run(host, setup, {100, 100});
    completed(host);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto ended = events<no::CancelledEvent>(host);
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].request().label == last.label && ended[0].reason == no::CancelReason::Group);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 3 + parts.size());
    near(side * host.physical_position().signed_units, held);
}

}  // namespace

int main() {
    double half = 0;
    const Order half_read = [&](double held) { return -(half = held / 2); };
    const Order half_again = [&](double) { return -half; };
    const Order all_read = [](double held) { return -held; };

    const double a = 1000.0 / 86, b = 1000.0 / 87, d = 1000.0 / 89, o = 1000.0 / 90;
    const double odd = 10000.0 / 333, even = 10000.0 / 331, whole = 10000.0 / 6;
    // Four last bits of these sizes are more than one unit, but for the two of
    // about five million.
    const double e9 = 10000 / 0.00001, e8 = 1000 / 0.00001001, e7 = 2000 / 0.0001005;
    const double u = 1000 / 0.00001, v = 1000 / 0.00001006;
    const double m = 5000 / 0.001005, n = 5000 / 0.001012;
    const double x = 2000 / 0.0001, q = 1000 / 0.00001004, r = 1000 / 0.00001044;

    std::vector<Row> closes = {
        {"an entry in halves", {by(a), by(-a / 2), by(-a / 2)}, {1'162'790'697, 581'395'348, 0}, 2},
        {"three entries, their own sum", {by(a), by(b), by(d), by(-(a + b + d))}, {3'435'811'489, 0}, 3},
        {"three entries, half of the position read, twice", {by(a), by(b), by(d), half_read, half_again},
         {3'435'811'489, 1'717'905'744, 0}, 4},
        {"one unit left on purpose", {by(a), by(-11.62790696)}, {1'162'790'697, 1}, 1},
        {"three tenths less one, then the rest", {by(0.3), by(-0.1), by(-(0.3 - 0.1))},
         {30'000'000, 20'000'000, 0}, 2},
        {"the same with a step of a tenth", {by(0.3), by(-0.1), by(-(0.3 - 0.1))},
         {30'000'000, 20'000'000, 0}, 2, 0.1},
        {"a whole number of pairs in halves", {by(whole), by(-whole / 2), by(-whole / 2)},
         {166'666'666'666, 83'333'333'332, 0}, 2},
        {"an odd count in halves", {by(odd), by(-odd / 2), by(-odd / 2)},
         {3'003'003'003, 1'501'501'501, 0}, 2},
        {"an odd count in thirds", {by(odd), by(-odd / 3), by(-odd / 3), by(-odd / 3)},
         {3'003'003'003, 2'002'002'001, 1'001'000'999, 0}, 3},
        {"an even count in halves", {by(even), by(-even / 2), by(-even / 2)},
         {3'021'148'036, 1'510'574'017, 0}, 2},
        {"an even count in thirds", {by(even), by(-even / 3), by(-even / 3), by(-even / 3)},
         {3'021'148'036, 2'014'098'690, 1'007'049'344, 0}, 3},
        {"a small entry and a large one, half of the position read, twice",
         {by(22 / 84.5), by(339 / 84.5), half_read, half_again}, {427'218'933, 213'609'466, 0}, 3},
        // Only the last bit of the sum keeps what it asks for beyond the thirds from being 7.
        {"an entry's own size and seven units of the next, then the rest",
         {by(1.0 / 3), by(10), by(-(1.0 / 3 + 7)), by(-3)}, {1'033'333'333, 300'000'000, 0}, 3},
        {"four entries' own sum and seven units of the next, then the rest",
         {by(1.0 / 3), by(1.0 / 3), by(1.0 / 3), by(1.0 / 3), by(10), by(-(4.0 / 3 + 7)), by(-3)},
         {1'133'333'332, 300'000'000, 0}, 6},
        {"a thousand million units in halves", {by(e9), by(-e9 / 2), by(-e9 / 2)}, {0}, 2},
        {"a hundred million units in halves", {by(e8), by(-e8 / 2), by(-e8 / 2)}, {0}, 2},
        {"a hundred million units in thirds", {by(e8), by(-e8 / 3), by(-e8 / 3), by(-e8 / 3)}, {0}, 3},
        {"twenty million units in halves", {by(e7), by(-e7 / 2), by(-e7 / 2)}, {0}, 2},
        {"two entries of a hundred million, their own sum", {by(u), by(v), by(-(u + v))}, {0}, 2},
        {"two entries of five million, their own sum", {by(m), by(n), by(-(m + n))}, {0}, 2},
        {"two entries of twenty million, half of the position read, twice",
         {by(x), by(e7), half_read, half_again}, {0}, 3},
        {"a hundred million twice, the position read", {by(q), by(r), all_read}, {0}, 2},
        {"a hundred million twice, their own sum", {by(q), by(r), by(-(q + r))}, {0}, 2},
    };
    std::vector<Order> many;
    double sum = 0;
    for (int price = 50; price < 250; ++price) {
        many.push_back(by(1000.0 / price));
        sum += 1000.0 / price;
    }
    many.push_back(by(-sum));
    closes.push_back({"two hundred entries, their own sum", many, {0}, 200});
    // Each addition rounds, and here all of them round the same way. From 16,777,216 units on
    // two doubles stand 0.3725 units of 0.00000001 apart. 0.9 is 241,591,910.4 of these steps
    // and 0.1 is 26,843,545.6, so an addition loses 0.4 of a step or puts 0.4 on top. With
    // eleven of them that makes 1.64 units, and four last bits are 1.49. From 8,388,608 units on
    // they stand 0.1863 units apart. 0.7 is 375,809,638.4 of these: fourteen lose 1.04 units.
    closes.push_back({"sixteen million units and eleven times 0.9, their own sum",
                      closed_by_sum(16'777'216, 11, 0.9), {0}, 12});
    closes.push_back({"sixteen million units and eleven times 0.1, their own sum",
                      closed_by_sum(16'777'216, 11, 0.1), {0}, 12});
    closes.push_back({"eight million units and fourteen times 0.7, their own sum",
                      closed_by_sum(8'388'608, 14, 0.7), {0}, 15});
    // No addition rounds here, and the last order leaves what it says.
    auto but_one = closed_by_sum(8'388'608, 14, 0.5);
    but_one.back() = by(-8'388'614.99999999);
    closes.push_back({"eight million units and fourteen times 0.5, one unit left on purpose",
                      but_one, {1}, 15});
    // A close between two steps comes in only where it ends with a lot, and only a Reduce does.
    const Row on_a_step{"sixteen million units and eleven times 0.9, their own sum, step of a tenth",
                        closed_by_sum(16'777'216, 11, 0.9), {0}, 12, 0.1};

    const std::vector<Row> turns = {
        {"a turn by twice the position read, then the position read",
         {by(a), by(b), by(d), [](double held) { return -2 * held; }, all_read},
         {3'435'811'489, -3'435'811'489, 0}, 4},
        // The sizes asked for leave 1,111,111,111.11 less 1.65 units to open.
        {"a turn by the position read and a new size, then the new size",
         {by(a), by(b), by(d), [=](double held) { return -(held + o); }, by(o)},
         {3'435'811'489, -1'111'111'109, 0}, 4},
        {"a turn by the entries' own sum and a new size, then the new size",
         {by(a), by(b), by(d), by(-(a + b + d + o)), by(o)}, {3'435'811'489, -1'111'111'111, 0}, 4},
        // The sum is rounded down by its last bit, so 7 less this bit are asked for beyond the entry.
        {"a turn by the entry's own size and seven units, then the seven",
         {by(1.0 / 3), by(-(1.0 / 3 + 7)), by(7)}, {33'333'333, -700'000'000, 0}, 2},
    };

    for (const double side : {1.0, -1.0}) {
        const std::string mirror = side > 0 ? ", long" : ", short";
        const auto check = [&](const Row& row, Kind kind) {
            for (const auto fills : {Fills::AtOnce, Fills::NextPrice}) {
                const auto name = row.name + mirror + (kind == Kind::Reduce ? ", reduce" : ", transact")
                    + (fills == Fills::AtOnce ? ", at once" : ", at the next price");
                test(name.c_str(), [&] { play(row, side, kind, fills); });
            }
        };
        for (const auto& row : closes) {
            check(row, Kind::Reduce);
            check(row, Kind::Transact);
        }
        for (const auto& row : turns) check(row, Kind::Transact);
        check(on_a_step, Kind::Reduce);

        const auto named = [&](const char* what, const auto& body) { test((what + mirror).c_str(), body); };
        const auto way = side > 0 ? no::Side::Long : no::Side::Short;
        named("entries sized by the run at the match", [&] {
            Host host;
            entries_worth_1000(host, side, no::Sized{way, no::CashValue{1000}, no::SizeTime::AtMatch});
        });
        named("entries sized by the run at the call", [&] {
            Host host;
            entries_worth_1000(host, side, no::Sized{way, no::CashValue{1000}, no::SizeTime::AtAcceptance});
        });
        named("entries sized by the host at the match", [&] {
            Quotients host;
            entries_worth_1000(host, side, no::HostSized{no::HostSizedKind::Open, way});
        });
        named("a target for half and a stop for all, cancel group",
              [&] { target_and_stop(side, no::GroupEffect::Cancel); });
        named("a target for half and a stop for all, reduce group",
              [&] { target_and_stop(side, no::GroupEffect::Reduce); });
        named("a roster in halves", [&] { roster_in_halves(side); });
        named("three thirds of seven units held at the call",
              [&] { shares_of_the_call(side, {7}, 1.0 / 3, {233'333'334, 233'333'334, 233'333'332}); });
        named("three thirds of two entries held at the call",
              [&] { shares_of_the_call(side, {0.7, 0.1}, 1.0 / 3, {26'666'667, 26'666'667, 26'666'666}); });
        named("two halves of three of the smallest units held at the call",
              [&] { shares_of_the_call(side, {0.00000001, 0.00000002}, 0.5, {1, 2}); });
        named("an order pays for what it trades", [&] { pays_for_what_it_trades(side); });
        using Shape = no::OpeningShape;
        using Policy = no::ExecutionGridPolicy;
        named("closing the other side by the sum of 0.1 and 0.2",
              [&] { sum_named_at_the_match(side, {}, Shape::CloseOpposite, Policy::SnapToGrid); });
        named("a close by the sum of 0.1 and 0.2, exact units",
              [&] { sum_named_at_the_match(side, {}, Shape::Transact, Policy::ExplicitUnits); });
        named("closing the other side by the sum of 0.7 and 0.1, step 0.5",
              [&] { sum_named_at_the_match(side, 0.5, Shape::CloseOpposite, Policy::SnapToGrid); });
        named("a close by the sum of 0.7 and 0.1, step 0.5",
              [&] { sum_named_at_the_match(side, 0.5, Shape::Transact, Policy::SnapToGrid); });
        named("a close by the sum of 0.7 and 0.1, step 0.5, exact units",
              [&] { sum_named_at_the_match(side, 0.5, Shape::Transact, Policy::ExplicitUnits); });
        const struct {
            const char* name;
            std::optional<double> step;
            Shape shape;
            Policy policy;
            int times;
        } long_sums[] = {
            {"closing the other side by the sum of twelve entries", {}, Shape::CloseOpposite,
             Policy::SnapToGrid, 11},
            {"a close by the sum of twelve entries, exact units", {}, Shape::Transact,
             Policy::ExplicitUnits, 11},
            {"closing the other side by the sum of twelve entries, step of a tenth", 0.1,
             Shape::CloseOpposite, Policy::SnapToGrid, 11},
            {"a close by the sum of twelve entries, step of a tenth, exact units", 0.1, Shape::Transact,
             Policy::ExplicitUnits, 11},
            // Up to four last bits beside, the sum lies on the step. This one lies between two.
            {"a close by the sum of fifteen entries, step of a tenth", 0.1, Shape::Transact,
             Policy::SnapToGrid, 14},
        };
        for (const auto& row : long_sums)
            named(row.name, [&] {
                long_sum_named_at_the_match(side, row.step, row.shape, row.policy, row.times);
            });
        named("forty lots, two of them at once and then one by one", [&] { one_lot_goes_by_its_count(side); });
        // Units: the older entry, the next one and the sale.
        const double large[][3] = {
            {13'812'498.7, 9'189'606.8, 283'723.0},
            {48'767'574.0, 57'168'805.3, 2'513'084.7},
            {14'884'056.1567, 10'884'916.6963, 1'277'402.5402},
        };
        for (const auto& units : large)
            for (const bool reads : {false, true}) {
                const auto name = std::to_string(units[0]) + " and " + std::to_string(units[1])
                    + (reads ? " again, behind the position read" : " again, behind the rest worked out");
                named(name.c_str(), [&] { both_entries_again(side, units[0], units[1], units[2], reads); });
            }
        const Part parts[] = {
            {"a third", 1.0 / 3, 1, 33'333'334},
            {"two thirds twice", 2.0 / 3, 2, 66'666'667},
            {"a third three times", 1.0 / 3, 3, 33'333'334},
            {"a third three times and then 2", 1.0 / 3, 3, 33'333'334, 2.0},
        };
        for (const double step : {0.1, 0.5, 1.0})
            for (const auto& part : parts)
                for (const bool at_call : {false, true}) {
                    const auto name = part.name + (", step " + std::to_string(step))
                        + (at_call ? ", the rest at the call" : ", the rest at the match");
                    named(name.c_str(), [&] { parts_between_steps(side, step, part, at_call); });
                }
        named("a group takes all of a close",
              [&] { a_group_takes_all_of_a_size(side, reduce(0.8, "all"), {"0.1", "0.7"}, 1); });
        named("a group takes all of an entry that waits", [&] {
            auto entry = tx(side, "all");
            entry.trigger = no::Limit{100 - side * 50};
            a_group_takes_all_of_a_size(side, entry, {"0.7", "0.2", "0.1"}, 0.8);
        });
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
