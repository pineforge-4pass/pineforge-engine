// SPDX-License-Identifier: Apache-2.0
// "A number nearer to what is held than one unit of 0.00000001 means all of it."
// (docs/pages/native-engine.md, "What a host gets from a quantity")
//
// A program works out what it holds in its own way: three times a third, or what a sale of
// a third leaves of three. The book counts units. Whichever way such a number comes in, the
// close ends flat, in the preview as in the fill, as it did in version 1.16.0. A number one
// unit beside what is held means what it says.
#include "native_terms_fixture.hpp"

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace r4_terms;

constexpr double unit = 0.00000001;
constexpr double third = 1.0 / 3;

// How a program names the units of a close.
enum class Way {
    OtherSide,  // as an opening on the other side, answered with CloseOpposite
    Explicit,   // as a HostSized close, answered with ExplicitUnits
    Ordinary,   // as a HostSized close, answered with the units alone
    AtCall,     // as a Reduce
};

const char* name(Way way) {
    switch (way) {
    case Way::OtherSide: return "other side";
    case Way::Explicit: return "explicit";
    case Way::Ordinary: return "ordinary";
    case Way::AtCall: return "at the call";
    }
    return "";
}

struct Program : TermsHost {
    const double side;
    std::map<std::string, no::ExecutionTerms> answers;

    explicit Program(double side) : side(side) {
        resolver = [this](const NativeExecutionTermsFacts& facts) {
            const auto found = answers.find(facts.definition->request.label);
            auto terms = found == answers.end() ? no::ExecutionTerms{} : found->second;
            terms.resolved_price = facts.default_resolved_price;
            return terms;
        };
    }

    double held() const { return side * physical_position().signed_units; }

    no::RequestHandle open(double units) {
        const auto opening = put(*this, tx(side * units));
        apply(*this, opening);
        return opening;
    }

    no::Request close(Way way, double units, const char* label = "close") {
        if (way == Way::AtCall) return reduce(units, label);
        auto& terms = answers[label];
        terms.units = units;
        if (way == Way::Explicit) terms.grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
        if (way != Way::OtherSide) return host_close(label);
        terms.shape = no::OpeningShape::CloseOpposite;
        return host_open(side > 0 ? no::Side::Short : no::Side::Long, label);
    }

    void sell(double units) { apply(*this, put(*this, close(Way::Explicit, units, "sold"))); }

    // The close trades `units` at once and leaves `left`. Its preview says the same.
    void trades(const no::Request& request, double units, double left) {
        const auto close = put(*this, request);
        const auto view = inspect_current_execution(command(close));
        CHECK(!view.terms_rejection && view.settlement_readiness == ex::Status::Applied);
        CHECK(view.account.closed_units == units && side * view.account.signed_units_after == left);
        const auto fill = apply(*this, close);
        CHECK(fill.closed_units == units && fill.opened_units == 0);
        CHECK(fill.terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
        CHECK(held() == left);
    }
};

// Runs the calls of one bar.
template<class Calls>
void play(double side, double step, Calls calls) {
    Program host(side);
    host.calculation = [&](Host&) { if (host.calculations == 1) calls(host); };
    auto setup = spec("names-all-held");
    if (step) setup.quantity_grid = step;
    run(host, setup, {100, 100});
    completed(host);
}

struct Holding {
    const char* name;
    std::vector<double> sizes;
    double sold;    // and this much sold again
    double number;  // what the program then says it holds
};

void ends_flat(Way way, double side, double step, const Holding& holding) {
    play(side, step, [&](Program& host) {
        for (const double size : holding.sizes) host.open(size);
        if (holding.sold) host.sell(holding.sold);
        host.trades(host.close(way, holding.number), host.held(), 0);
        CHECK(host.lots().empty());
    });
}

// A close that names its openings is measured against their lots alone.
void ends_named_lots(double side) {
    play(side, 0, [&](Program& host) {
        const auto a = host.open(third), b = host.open(third), c = host.open(third);
        host.open(0.5);
        auto one = host.close(Way::Explicit, third, "one");
        one.owner = no::BindOpening{a, host.cycle()};
        host.trades(one, 0.33333333, 1.16666666);
        auto two = host.close(Way::Explicit, third + third, "two");
        two.owner = no::BindOpenings{{b, c}, host.cycle()};
        host.trades(two, 0.66666666, 0.5);
        CHECK(host.lots().size() == 1);
    });
}

// All of the first lot, named at the call: it closes whole, and the next lot stays.
void ends_at_a_lot(double side) {
    play(side, 0.5, [&](Program& host) {
        host.open(3);
        host.open(1);
        host.sell(third);
        host.trades(host.close(Way::AtCall, 3 - third), 2.66666666, 1);
        CHECK(host.lots().size() == 1);
    });
}

// A size between two steps sells itself, or the next whole unit above it. The rest that the
// program works out ends flat.
void sells_a_part(double side, double step, double size, double sold, const no::Trigger& trigger) {
    Program host(side);
    const auto wait = [&](double units, const char* label) {
        auto close = host.close(Way::Explicit, units, label);
        close.trigger = trigger;
        put(host, close);
    };
    host.calculation = [&](Host&) {
        if (host.calculations == 1) {
            host.open(3);
            wait(size, "part");
        } else if (host.calculations == 2) {
            wait(3 - size, "rest");
        }
    };
    auto setup = spec("names-a-part");
    setup.quantity_grid = step;
    run(host, setup, {100, 100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].closed_units == sold);
    CHECK(fills[2].closed_units == (300'000'000 - std::round(sold / unit)) / 1e8);
    CHECK(host.lots().empty());
}

void leaves_one_unit(Way way, double side, double step) {
    play(side, step, [&](Program& host) {
        host.open(step ? 3 : 2.00000001);
        if (step) host.sell(0.99999999);
        host.trades(host.close(way, 2), 2, unit);
    });
}

void refuses_one_unit_more(Way way, double side, double step) {
    play(side, step, [&](Program& host) {
        host.open(2);
        const auto request = host.close(way, 2.00000001);
        if (way == Way::AtCall) {
            CHECK(host.submit(request).reason == no::RequestRejectReason::OffGrid);
        } else {
            const auto close = put(host, request);
            CHECK(host.inspect_current_execution(command(close)).terms_rejection
                  == no::MatchRejectReason::InvalidTerms);
            const auto result = host.execute_current(command(close));
            const auto* refused = std::get_if<no::MatchRejectedEvent>(&result);
            CHECK(refused && refused->reason == no::MatchRejectReason::InvalidTerms);
        }
        CHECK(host.held() == 2);
    });
}
} // namespace

int main() {
    const std::vector<Holding> sums{
        {"two thirds", {third, third}, 0, third + third},
        {"three thirds", {third, third, third}, 0, third + third + third},
    };
    const Holding less_a_third{"three less a third", {3}, third, 3 - third};
    const struct { const char* name; no::Trigger trigger; } waits[] = {
        {"market", no::Market{}}, {"limit", no::Limit{100}}, {"stop", no::Stop{100}}};
    const struct { double size, sold; } parts[] = {
        {third, 0.33333334}, {0.35, 0.35}, {0.7, 0.7}, {1.15, 1.15}, {1.4, 1.4}, {2.3, 2.3}};

    for (const double side : {1.0, -1.0}) {
        const std::string held = side > 0 ? "long, " : "short, ";
        const auto row = [&](const std::string& text, auto body) { test((held + text).c_str(), body); };
        for (const Way way : {Way::OtherSide, Way::Explicit})
            for (const auto& sum : sums)
                row(std::string(name(way)) + ", " + sum.name, [&] { ends_flat(way, side, 0, sum); });
        for (const Way way : {Way::OtherSide, Way::Explicit, Way::Ordinary, Way::AtCall}) {
            row(std::string(name(way)) + ", " + less_a_third.name, [&] { ends_flat(way, side, 0.5, less_a_third); });
            for (const double step : {0.0, 0.5}) {
                const std::string on = std::string(name(way)) + ", step " + std::to_string(step);
                row(on + ", one unit left", [&] { leaves_one_unit(way, side, step); });
                // Without a step these two have no size to refuse: they close what is there.
                if (step || way == Way::OtherSide || way == Way::Explicit)
                    row(on + ", one unit more", [&] { refuses_one_unit_more(way, side, step); });
            }
        }
        row("named lots", [&] { ends_named_lots(side); });
        row("up to a lot", [&] { ends_at_a_lot(side); });
        for (const auto& wait : waits)
            for (const double step : {0.1, 0.5, 1.0})
                for (const auto& part : parts)
                    if (!no::quantity_on_grid(part.size, step))
                        row(std::string(wait.name) + ", " + std::to_string(part.size) + " on " + std::to_string(step),
                            [&] { sells_a_part(side, step, part.size, part.sold, wait.trigger); });
    }
    std::printf("%s test_native_names_all_held: %d checks, %d failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
