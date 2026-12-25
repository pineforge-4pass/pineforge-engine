// R5 lane B-ENGINE (K-ULP1): a Transact that crosses a fractional position is
// charged exactly its units.
//
// The settlement closes the opposite book and opens the rest on the request's
// side, computed in binary64 as units - closed (next_close_split's
// `requested - closed`, taken as the opening). closed + |opened| need not
// recombine to the units. When the sum rounded one ulp above them, the request
// core (WorkingRequestCore::execution_values) refused the fill as
// larger than the working units, and the run stopped with "native
// working-request preparation failed" (code 6, discriminator 9). When it
// rounded one ulp below, the request kept a 2^-49-unit remainder, and a second
// fill opened it as a dust lot.
//
// Every case crosses once and must complete with one lot, whose units are the
// settlement's own opening, and one fill of the crossing request: terminal,
// filled_working equal to the units, remaining_after 0.
//
// The original up/down names describe the inputs before admission. With
// whole 1e-8 units those crossings recombine exactly; sized-up-after-cut
// exercises the one-ulp excess on the quantities actually traded.
//
//   up-explicit     short c = fl(800/80.25) - 5 met by Transact{+fl(1990/84.5)}
//   up-sized        the same short met by 1990 cash at 84.5 (2355029585 units of 1e-8)
//   sized-up-after-cut  1342 cash at 84.5 against that short (1588165680 units of 1e-8)
//   down-explicit   short 2.896242212933992 met by Transact{+15.864594529433946}
//   exact-control   the short c met by Transact{+fl(1990/85.25)}, which
//                   recombines exactly (it passed before the fix)
//   host-sized      HostSized{Open, Long}, the host sizing the same 1990 cash
//                   at the resolved price with the Transact shape
//   two-lot-up      two short lots whose own sum rounds, met by a crossing
//   two-lot-down    Transact that rounds up / down (the chain settlement)
//   mirrored-up     the up case from long to short
//   c-host-up       the up and down cases through strategy_native_submit_v1
//   c-host-down
//   declared-step-up    0.15 of a lot of 0.5, left by a close between two steps
//   declared-step-down  of 0.1, met by 0.7
//
// Fail-before: on 8cf3be58 the up cases stop Failed with code 6 and
// discriminator 9, and the down cases complete with two lots and a second fill
// of 2^-49 units; the lane report records the first failing check.
// The cases with a declared step were charged 0.7000000000000001.
// Source-free: the kernel-only profile registers the row.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_c_api.h>
#include <pineforge/native_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace pineforge;
namespace no = pineforge::native_order;

int checks = 0;
int failures = 0;
std::string scenario = "setup";

#define CHECK(condition) do {                                                    \
    ++checks;                                                                    \
    if (!(condition)) {                                                          \
        ++failures;                                                              \
        std::printf("FAIL [%s] line %d: %s\n", scenario.c_str(), __LINE__,      \
                    #condition);                                                 \
    }                                                                            \
} while (0)

constexpr double kPrice = 84.5;
constexpr int kBars = 6;

enum class Cross { Explicit, Sized, HostSized };

struct Case {
    const char* name;
    std::vector<double> lots;  // units of each opening lot, all on the side the cross leaves
    double units;              // what the crossing request trades
    Cross cross = Cross::Explicit;
    bool buys = true;          // the cross buys (the book is short) or sells
    std::vector<std::uint64_t> lot_counts;
    std::uint64_t cross_count; // Whole units of 1e-8, including the host's answer.
    double cash = 0.0;         // Cash basis for either sizing path.
    double cut = 0.0;          // What a close takes of the lots before the cross.
    std::optional<double> step = {};
};

// derived from rule 18 and the 1e-8 unit
// expectation corrected, here and in every size below: the count times 1e-8 -> the count
// divided by 1e8, because a size reads as the double next to its decimal
// (docs/pages/native-engine.md, "How the account reckons").
Case admitted(Case c) {
    for (std::size_t i = 0; i < c.lots.size(); ++i)
        c.lots[i] = c.lot_counts.at(i) / 1e8;
    c.units = c.cross_count / 1e8;
    return c;
}

// Keep the binary arithmetic controls separate from the booked quantities.
double closed_of(const Case& c) {
    double closed = 0.0;
    for (double lot : c.lots) closed += lot;
    return closed;
}
double opened_of(const Case& c) { return c.units - closed_of(c); }

// Rule 18: subtract whole lots from the order before reporting either
// side of the crossing. Each remaining step is worth 1e-8 units.
std::uint64_t closed_steps(const Case& c) {
    std::uint64_t count = 0;
    for (auto lot : c.lot_counts) count += lot;
    return count;
}

double booked_opening(const Case& c) {
    return (c.cross_count - closed_steps(c)) / 1e8;
}

const char* recombination(const Case& c) {
    const double sum = closed_of(c) + opened_of(c);
    return sum > c.units ? "one ulp ABOVE" : sum < c.units ? "one ulp BELOW" : "exact";
}

NativeRunSpec spec_for(const char* key) {
    NativeRunSpec s;
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.tickerid = "B-ENGINE:K-ULP1";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 10'000'000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.25;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    return s;
}

std::vector<Bar> flat_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i < kBars; ++i) {
        bars.push_back(Bar{kPrice, kPrice, kPrice, kPrice, 10.0, 60'000LL * (i + 1)});
    }
    return bars;
}

// What one run left: the lifecycle, the book, and every fill of the crossing
// request.
struct Fill {
    double closed = 0.0, opened = 0.0, filled_working = 0.0, remaining_after = -1.0;
    bool terminal = false;
};
struct Outcome {
    bool completed = false;
    unsigned failure_code = 0, discriminator = 0;
    double signed_units = 0.0;
    std::size_t lots = 0;
    int trades = 0;
    std::size_t working = 0;
    std::vector<Fill> fills;
};

class Host final : public NativeStrategyHost {
public:
    explicit Host(const Case& c) : case_(c) {}

    void on_native_run_begin() override {
        bar_ = 0;
        for (double lot : case_.lots) {
            no::Request open{no::Transact{case_.buys ? -lot : lot}, "open", ""};
            submit(open);
        }
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const int bar = bar_++, crosses = case_.cut > 0.0 ? 1 : 0;
        if (bar < crosses) submit({no::HostSized{no::HostSizedKind::Close, std::nullopt}, "cut", ""});
        if (bar != crosses) return;
        const no::Side side = case_.buys ? no::Side::Long : no::Side::Short;
        if (case_.cross == Cross::Explicit) {
            no::Request cross{no::Transact{case_.buys ? case_.units : -case_.units}, "cross", ""};
            submit(cross);
        } else if (case_.cross == Cross::Sized) {
            no::Sized sized;
            sized.side = side;
            sized.basis = no::CashValue{case_.cash};
            no::Request cross{sized, "cross", ""};
            submit(cross);
        } else {
            no::Request cross{no::HostSized{no::HostSizedKind::Open, side}, "cross", ""};
            submit(cross);
        }
    }

    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        no::ExecutionTerms terms{facts.default_resolved_price, std::nullopt,
                                 no::OpeningShape::Transact};
        if (const auto* host = std::get_if<no::HostSized>(&facts.definition->request.intent)) {
            if (host->kind == no::HostSizedKind::Close) {
                terms.units = case_.cut;
                terms.grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
                return terms;
            }
            const no::Sized sized{*host->side, no::CashValue{case_.cash}, no::SizeTime::AtMatch};
            const double price = facts.default_resolved_price;
            terms.units = native_sized_units(sized, price, native_marked_equity(price), facts.active_fx);
        }
        return terms;
    }

private:
    Case case_;
    int bar_ = 0;
};

Outcome run_cpp(const Case& c) {
    Host host(c);
    Outcome out;
    auto spec = spec_for(c.name);
    spec.quantity_grid = c.step;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    const auto bars = flat_bars();
    host.run(bars.data(), static_cast<int>(bars.size()));
    const auto state = host.native_state();
    out.completed = state.kind == NativeLifecycleKind::Completed;
    out.failure_code = static_cast<unsigned>(state.failure.code);
    out.discriminator = static_cast<unsigned>(state.failure.discriminator);
    const auto position = host.physical_position();
    out.signed_units = position.signed_units;
    out.lots = position.lot_count;
    out.trades = host.trade_count();
    out.working = host.native_working_requests().size();
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        const auto* e = std::get_if<no::ExecutionAppliedEvent>(&*row.command);
        if (!e || e->request().label != "cross") continue;
        Fill f;
        f.closed = e->closed_units;
        f.opened = e->opened_units;
        f.filled_working = e->filled_working;
        f.terminal = e->terminal;
        if (const auto* after = std::get_if<no::RemainingProjectionUnits>(&e->remaining_after)) {
            f.remaining_after = after->q;
        }
        out.fills.push_back(f);
    }
    return out;
}

void print_outcome(const Outcome& o) {
    std::printf("  completed=%d code=%u discriminator=%u position=%a lots=%zu trades=%d "
                "working=%zu\n", o.completed ? 1 : 0, o.failure_code, o.discriminator,
                o.signed_units, o.lots, o.trades, o.working);
    for (const auto& f : o.fills) {
        std::printf("         cross fill: closed=%a opened=%a filled_working=%a terminal=%d "
                    "remaining_after=%a\n", f.closed, f.opened, f.filled_working,
                    f.terminal ? 1 : 0, f.remaining_after);
    }
}

// The outcome every crossing case must reach.
void judge(const Case& c, const Outcome& o) {
    const double opened = booked_opening(c);
    CHECK(o.completed);
    CHECK(o.failure_code == 0);
    CHECK(o.lots == 1);
    CHECK(o.signed_units == (c.buys ? opened : -opened));
    CHECK(o.trades == static_cast<int>(c.lots.size() + (c.cut > 0.0)));
    CHECK(o.working == 0);
    CHECK(o.fills.size() == 1);
    if (o.fills.size() != 1) return;
    const Fill& f = o.fills.front();
    CHECK(f.closed == closed_steps(c) / 1e8);
    CHECK(f.opened == (c.buys ? opened : -opened));
    CHECK(f.filled_working == c.units);
    CHECK(f.terminal);
    CHECK(f.remaining_after == 0.0);
}

void print_case(const Case& c) {
    const double closed = closed_of(c);
    const double opened = opened_of(c);
    std::printf("%s: closed=%a units=%a fl(units-closed)=%a fl(closed+opened)=%a (%s)\n",
                c.name, closed, c.units, opened, closed + opened, recombination(c));
}

void run_cpp_case(const Case& c) {
    scenario = c.name;
    // derived from rule 18 and the 1e-8 unit
    const Case expected = admitted(c);
    print_case(expected);
    const Outcome outcome = run_cpp(c);
    print_outcome(outcome);
    judge(expected, outcome);
}

// ---- The C host ------------------------------------------------------------

struct CHost {
    pf_strategy_t host = nullptr;
    const Case* c = nullptr;
    int bar = 0;
    int error = 0;
    std::uint64_t cross = 0;
    std::vector<pf_native_applied_v1> fills;
};

pf_native_request_v1 transact(double signed_units, const char* label) {
    pf_native_request_v1 request;
    std::memset(&request, 0, sizeof(request));
    request.struct_size = static_cast<std::uint32_t>(sizeof(request));
    request.version = PF_NATIVE_API_VERSION;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = signed_units;
    request.label = label;
    return request;
}

int c_on_run_begin(void* user) {
    auto& s = *static_cast<CHost*>(user);
    for (double lot : s.c->lots) {
        const auto request = transact(s.c->buys ? -lot : lot, "open");
        const int rc = strategy_native_submit_v1(s.host, &request, nullptr, nullptr);
        if (rc != PF_NATIVE_OK && s.error == 0) s.error = rc;
    }
    return 0;
}

int c_on_bar(void* user, const pf_bar_t*, const pf_native_decision_v1*) {
    auto& s = *static_cast<CHost*>(user);
    if (s.bar++ != 0) return 0;
    const auto request = transact(s.c->buys ? s.c->units : -s.c->units, "cross");
    const int rc = strategy_native_submit_v1(s.host, &request, &s.cross, nullptr);
    if (rc != PF_NATIVE_OK && s.error == 0) s.error = rc;
    return 0;
}

int c_on_applied(void* user, const pf_native_applied_v1* applied, const pf_native_decision_v1*) {
    auto& s = *static_cast<CHost*>(user);
    if (s.cross != 0 && applied->incarnation == s.cross) s.fills.push_back(*applied);
    return 0;
}

void run_c_case(const Case& c) {
    scenario = c.name;
    print_case(c);
    CHost s;
    s.c = &c;
    pf_native_callbacks_v1 table;
    std::memset(&table, 0, sizeof(table));
    table.struct_size = static_cast<std::uint32_t>(sizeof(table));
    table.version = PF_NATIVE_API_VERSION;
    table.user = &s;
    table.on_run_begin = c_on_run_begin;
    table.on_bar = c_on_bar;
    table.on_applied = c_on_applied;
    s.host = strategy_native_host_create_v1(&table);
    CHECK(s.host != nullptr);
    if (!s.host) return;

    pf_native_run_spec_v1 spec;
    std::memset(&spec, 0, sizeof(spec));
    spec.struct_size = static_cast<std::uint32_t>(sizeof(spec));
    spec.session_key = c.name;
    spec.run_number = 1;
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.ticker = "K-ULP1";
    spec.tickerid = "B-ENGINE:K-ULP1";
    spec.type = "crypto";
    spec.currency = "USD";
    spec.basecurrency = "";
    spec.description = "";
    spec.volumetype = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.chart_timezone = "";
    spec.initial_capital = 10'000'000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.25;
    spec.allowed_open_directions = 3;
    CHECK(strategy_configure_native_v1(s.host, &spec) == 0);

    std::vector<pf_bar_t> bars(kBars);
    for (int i = 0; i < kBars; ++i) {
        bars[i].open = bars[i].high = bars[i].low = bars[i].close = kPrice;
        bars[i].volume = 10.0;
        bars[i].timestamp = 60'000LL * (i + 1);
    }
    const int rc = strategy_native_run_v1(s.host, bars.data(), kBars, nullptr);
    pf_native_state_v1 state;
    std::memset(&state, 0, sizeof(state));
    state.struct_size = static_cast<std::uint32_t>(sizeof(state));
    CHECK(strategy_native_state_v1(s.host, &state) == PF_NATIVE_OK);
    double signed_units = 0.0, average = 0.0;
    std::uint64_t lots = 0;
    CHECK(strategy_native_position_v1(s.host, &signed_units, &average, &lots) == PF_NATIVE_OK);
    std::printf("  c-host completed=%d lifecycle=%u code=%u position=%a lots=%llu\n",
                rc == PF_NATIVE_OK ? 1 : 0, state.lifecycle, state.failure_code, signed_units,
                static_cast<unsigned long long>(lots));
    for (const auto& f : s.fills) {
        std::printf("         cross fill: closed=%a opened=%a filled_working=%a terminal=%d\n",
                    f.closed_units, f.opened_units, f.filled_working, f.terminal);
    }

    // derived from rule 18 and the 1e-8 unit
    const Case expected = admitted(c);
    const double opened = booked_opening(expected);
    CHECK(s.error == 0);
    CHECK(rc == PF_NATIVE_OK);
    CHECK(state.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED);
    CHECK(lots == 1);
    CHECK(signed_units == (c.buys ? opened : -opened));
    CHECK(s.fills.size() == 1);
    if (s.fills.size() == 1) {
        // derived from rule 18 and the 1e-8 unit
        CHECK(s.fills.front().closed_units == closed_steps(expected) / 1e8);
        CHECK(s.fills.front().filled_working == expected.units);
        CHECK(s.fills.front().terminal == 1);
    }
    strategy_native_host_free(s.host);
}

}  // namespace

int main() {
    // L3's seed-8 arithmetic (TRIAGE1 A1): c = fl(800/80.25) - 5, exact by
    // Sterbenz; U = fl(1990/84.5); fl(U - c) + c ties to even one ulp above U.
    const double c_up = 800.0 / 80.25 - 5.0;
    const double u_up = 1990.0 / kPrice;
    const std::vector<Case> cpp_cases = {
        // derived from rule 18 and the 1e-8 unit
        {"up-explicit", {c_up}, u_up, Cross::Explicit, true,
         {496'884'735}, 2'355'029'585},
        // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
        // expectation corrected: 23.550295857988164 -> 23.55029585, because 1990 / 84.5 buys 2355029585 units.
        {"up-sized", {c_up}, u_up, Cross::Sized, true,
         {496'884'735}, 2'355'029'585, 1990.0},
        // derived from rule 18 and the 1e-8 unit
        {"down-explicit", {2.896242212933992}, 15.864594529433946, Cross::Explicit, true,
         {289'624'221}, 1'586'459'452},
        // derived from rule 18 and the 1e-8 unit
        {"exact-control", {c_up}, 1990.0 / 85.25, Cross::Explicit, true,
         {496'884'735}, 2'334'310'850},
        // expectation corrected: 23.550295857988164 -> 23.55029585, because
        // rule 18c cuts the host's 1990 / 84.5 to whole steps as well.
        {"host-sized", {c_up}, u_up, Cross::HostSized, true,
         {496'884'735}, 2'355'029'585, 1990.0},
        // Lots of 100 and 133 (103 and 100) cash at 84.5: their closed sum
        // rounds, and so does the crossing that follows it.
        // derived from rule 18 and the 1e-8 unit
        // expectation corrected: 3486390532 -> 3486390531 units traded, because a turn "opens what it goes
        // beyond the larger sum, of the counts or of the sizes asked for, cut down"
        // (docs/pages/native-engine.md): 2946 - 100 - 133 of cash at 84.5 is 3210650887.57 units.
        {"two-lot-up", {100.0 / kPrice, 133.0 / kPrice}, 2946.0 / kPrice, Cross::Explicit, true,
         {118'343'195, 157'396'449}, 3'486'390'531},
        // derived from rule 18 and the 1e-8 unit
        // expectation corrected: 1043786982 -> 1043786981 units traded, because of the same sentence:
        // 882 - 103 - 100 of cash at 84.5 is 803550295.86 units.
        {"two-lot-down", {103.0 / kPrice, 100.0 / kPrice}, 882.0 / kPrice, Cross::Explicit, true,
         {121'893'491, 118'343'195}, 1'043'786'981},
        // derived from rule 18 and the 1e-8 unit
        {"mirrored-up", {c_up}, u_up, Cross::Explicit, false,
         {496'884'735}, 2'355'029'585},
        // 1342 / 84.5 buys 15.8816568; adding the close back gives 15.881656800000002. (1351 of cash opens
        // one unit less by the same sentence, and its two sides add up exactly.)
        {"sized-up-after-cut", {c_up}, 1342.0 / kPrice, Cross::Sized, true,
         {496'884'735}, 1'588'165'680, 1342.0},
    };
    for (const auto& c : cpp_cases) run_cpp_case(c);
    CHECK(std::string(recombination(admitted(cpp_cases[1]))) == "exact");
    const auto up = admitted(cpp_cases.back());
    CHECK(closed_of(up) + opened_of(up) == std::nextafter(up.units, up.units + 1.0));
    // The two-lot cases are the chain's arithmetic, not the one lot's: the
    // closed part is itself a rounded sum.
    CHECK(closed_of(cpp_cases[5]) - cpp_cases[5].lots[0] != cpp_cases[5].lots[1]
          || closed_of(cpp_cases[5]) - cpp_cases[5].lots[1] != cpp_cases[5].lots[0]);
    CHECK(std::string(recombination(cpp_cases[0])) == "one ulp ABOVE");
    CHECK(std::string(recombination(cpp_cases[2])) == "one ulp BELOW");
    CHECK(std::string(recombination(cpp_cases[3])) == "exact");
    CHECK(std::string(recombination(cpp_cases[5])) == "one ulp ABOVE");
    CHECK(std::string(recombination(cpp_cases[6])) == "one ulp BELOW");

    const std::vector<Case> c_cases = {
        // derived from rule 18 and the 1e-8 unit
        {"c-host-up", {c_up}, u_up, Cross::Explicit, true,
         {496'884'735}, 2'355'029'585},
        // derived from rule 18 and the 1e-8 unit
        {"c-host-down", {2.896242212933992}, 15.864594529433946, Cross::Explicit, true,
         {289'624'221}, 1'586'459'452},
    };
    for (const auto& c : c_cases) run_c_case(c);

    // A close of 0.35 leaves 0.15 of the lot, and a cross of 0.7 then opens 0.55. As doubles
    // these two add up to one ulp more than 0.7.
    for (const bool buys : {true, false})
        run_cpp_case({buys ? "declared-step-up" : "declared-step-down", {0.5}, 0.7, Cross::Explicit, buys,
                      {15'000'000}, 70'000'000, 0.0, 0.35, 0.1});
    CHECK(0.15 + 0.55 == std::nextafter(0.7, 1.0));

    std::printf("test_native_crossing_transact: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
