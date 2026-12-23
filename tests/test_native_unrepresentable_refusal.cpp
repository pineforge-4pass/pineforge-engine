// R5 lane K-ULP4 (audit X1): no ordinary quantity request stops a run.
//
// A request that the book it meets cannot count -- a size below one unit or past
// the count, or on a grid a close that would split a lot between two steps
// (Machine::allocation, src/order_machine.cpp) -- ends THAT request with a typed
// MatchRejected(MatchRejectReason::UnrepresentableQuantity), C word
// PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY; nothing moves and the run
// goes on (NativeExecutionConsumer::consume_matched_request). Until this lane
// the consumer turned the same inspection into a durable SettlementFailure:
// lifecycle Failed, code 6, discriminator 5, "native settlement inspection
// failed", on ordinary decimal quantities (AUDIT4-opus kulp NF1 / NF2).
//
// A fraction asks for at least one grid step, capped by the holding.
// An explicit reduction may also take a whole prefix of the lots.
//
//   survivor           open 1.5, Reduce 1.3, open 2.9: the first lot has
//                      exactly 20,000,000 steps, all sold by Reduce 0.2
//   survivor-transact  the same close spelled Transact{-0.2}
//   sub-unit           quantities below a unit are refused before a handle
//   cut-remainder      a close below the boundary leaves a tradable remainder
//   refused-opening    normal buys and sells after a refused sub-unit opening
//   current            preview and execute the same sale, then separately
//                      refuse a host size below a step at the match
//   c-host-*           matched and admission refusals through strategy_native_submit_v1
//   grid-fraction-*    Reduce{ScopeFraction{1}} of books seeded off a 0.1
//                      grid, below one step, below two, and across lots;
//                      each closes the holding whole
//   grid-own-lot,      a Reduce of a FIFO boundary of its scope -- the head
//   grid-boundaries,   lot's own off-grid size, a prefix, the whole book, a
//   grid-bound-*       bound opening's lot -- was OffGrid at submit and now
//                      closes whole lots; a Book-scope Reduce of a later lot's
//                      size (it would split the head lot off-grid), any
//                      Transact and any other off-grid quantity are still
//                      OffGrid
//   grid-boundary-*    the boundary is held at the candidate too: a book that
//                      changed after submit refuses it, typed
//   grid-list-boundary a list's boundary follows the order of the book, not the
//                      order the list is given in
//   scoped-dust        one sale spends both small lots exactly
//   grid-after-dust    the AUDIT4 F5b/c/d continuations: open, an oversized
//                      Reduce and a reversal after the whole-scope close
//   controls           the lot's own size and the host's total, which close
//   grid-stop-*,       scripted, on {0.5, A'}: the candidate tests what it
//   grid-oca-*         settles -- a whole-book stop fired after a partial
//                      close shrank the book closes it whole, as with no grid;
//                      an OCA-Reduce opening's fill that lowers a boundary
//                      Reduce's remaining to no boundary is a typed refusal;
//                      a take-profit's fill that lowers the stop's remaining
//                      to the book it meets closes that book whole
//   grid-fraction-*    a fraction net of a sibling's claim or after an
//                      earlier market sale uses the remaining balance
// Every run completes.
//
// Fail-before: compiled against 91d65ad6 the TU stops at its first use of
// MatchRejectReason::UnrepresentableQuantity (no such enumerator). With that
// name spelled 10 it runs there and fails 100 of 350 checks: every refusal
// case stops its run with code 6, discriminator 5 (scoped-dust with
// discriminator 2), and every grid case keeps its residual, its dust lot or
// its OffGrid refusal; only the controls pass. The scripted cases came with
// the lane's third review: linked against d2932403's execution consumer they
// fail 23 of 547 checks -- the stops are refused, the OCA-lowered close splits
// the 0.5 lot to 0.19999999999997725, and each fraction closes its unfloored
// scope instead of the floored one.
// Source-free: the kernel-only profile registers the row.
#include "../src/engine_internal.hpp"
#include "../src/native_execution_consumer.hpp"
#include "planted_lots.hpp"

#include <pineforge/native_c_api.h>
#include <pineforge/native_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

namespace {

using namespace pineforge;
namespace no = pineforge::native_order;
namespace ex = pineforge::execution;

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

constexpr double kPrice = 100.0;
constexpr unsigned kUnrepresentable =
    static_cast<unsigned>(no::MatchRejectReason::UnrepresentableQuantity);

// Keep the raw subtraction as a request just below the first lot's balance.
constexpr double kBelowLot = 1.5 - 1.3;
constexpr double kSubstep = 0x1p-54;

struct Step {
    enum Kind {
        Transact, Reduce, Fraction, Flatten, BoundReduce, Seed, HostClose,
        BoundThenReduce,  // in ONE callback: BoundReduce{value, bind}, then an
                          // Independent Reduce{value}; the step reports the second
    } kind = Transact;
    double value = 0.0;
    int bind = -1;   // BoundReduce / BoundThenReduce: the step whose opening it binds to
};

struct Case {
    const char* name;
    std::vector<Step> steps;
    std::optional<double> grid;
    bool current = false;   // the last step through execute_current
};

// What one step came to: its submit answer, its terminal outcome, its fills
// and rows, and the book two bars later.
struct StepOutcome {
    int submit = -1;              // -1 accepted, else the RequestRejectReason
    int terminal = 0;             // 0 none, 1 applied, 2 MatchRejected, 3 NoEffect
    unsigned reason = 0;          // the MatchRejectReason
    bool satisfied = false;       // applied, and nothing of its size is left over
    std::vector<double> closed, opened, filled;
    std::vector<double> rows;
    std::vector<double> book;     // signed lot units after the step
};

struct Outcome {
    bool completed = false;
    unsigned code = 0, discriminator = 0;
    std::vector<StepOutcome> steps;
    // execute_current's answer for a `current` case, and the preview before it.
    int current_kind = -1;        // index of the NativeCurrentExecutionResult alternative
    unsigned current_reason = 0;
    std::optional<ex::Status> preview_readiness;
    bool current_threw = false;
};

NativeRunSpec spec_for(const Case& c) {
    NativeRunSpec s;
    s.event_retention = NativeEventRetention::Full;
    s.identity = {std::string("k-ulp4-") + c.name, 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.tickerid = "K-ULP4:REFUSAL";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1e9;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    if (c.grid) s.quantity_grid = *c.grid;
    return s;
}

no::Request request_of(const Step& s) {
    no::Request r;
    switch (s.kind) {
    case Step::Seed: break;  // fixture input, never submitted
    case Step::Transact: r.intent = no::Transact{s.value}; break;
    case Step::HostClose: r.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt}; break;
    case Step::Reduce: r.intent = no::Reduce{no::ExplicitUnits{s.value}}; break;
    case Step::Fraction: r.intent = no::Reduce{no::ScopeFraction{s.value}}; break;
    case Step::Flatten: r.intent = no::Flatten{}; break;
    case Step::BoundReduce:
    case Step::BoundThenReduce:
        r.intent = no::Reduce{no::ExplicitUnits{s.value}};
        break;
    }
    r.label = "step";
    return r;
}

// Supply a genuinely fractional holding without a fill. Preserve the
// opening's handle for scope-bound requests and its flat-price basis.
class GridFixture : public NativeStrategyHost {
public:
    void seed(std::size_t index, double units) {
        pyramid_entries_.at(index).qty = units;
        position_qty_ = 0;
        for (const auto& lot : pyramid_entries_) position_qty_ += lot.qty;
        // The order machine owns the matching book, so it has to know.
        planted::Engine::tell(*this);
    }
};

// Places step k at bar 2k and reads the book at bar 2k + 2.
class Host final : public GridFixture {
public:
    explicit Host(const Case& c) : case_(c) {}
    void on_native_run_begin() override { bar_ = 0; }
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = NativeStrategyHost::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = kSubstep;
        return terms;
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const int b = bar_++;
        if (b % 2 != 0) return;
        const std::size_t k = static_cast<std::size_t>(b / 2);
        if (k > 0 && k - 1 < steps.size()) steps[k - 1].book = book();
        if (k >= case_.steps.size()) return;
        StepOutcome out;
        if (case_.steps[k].kind == Step::Seed) {
            seed(case_.steps[k].bind, case_.steps[k].value);
            handles.emplace_back();
            incarnations.push_back(0);
            steps.push_back(out);
            return;
        }
        auto request = request_of(case_.steps[k]);
        const int bind = case_.steps[k].bind;
        const bool bound = case_.steps[k].kind == Step::BoundReduce
            || case_.steps[k].kind == Step::BoundThenReduce;
        if (bound && bind >= 0 && static_cast<std::size_t>(bind) < handles.size()
            && handles[bind]) {
            request.owner = no::BindOpening{*handles[bind], position_cycle_seq_};
        }
        if (case_.steps[k].kind == Step::BoundThenReduce) {
            // The bound close goes first; the Independent one is the step.
            (void)submit(request);
            request.owner = no::Independent{};
        }
        const auto res = submit(request);
        handles.push_back(res.handle);
        if (res.status != no::SubmitStatus::Accepted || !res.handle) {
            out.submit = res.reason ? static_cast<int>(*res.reason) : -2;
            incarnations.push_back(0);
        } else {
            incarnations.push_back(res.handle->incarnation);
            if (case_.current && k + 1 == case_.steps.size()) {
                const NativeCurrentExecution command{*res.handle};
                preview = inspect_current_execution(command).settlement_readiness;
                try {
                    const auto result = execute_current(command);
                    current_kind = static_cast<int>(result.index());
                    if (const auto* r = std::get_if<no::MatchRejectedEvent>(&result)) {
                        current_reason = static_cast<unsigned>(r->reason);
                    }
                } catch (const std::exception&) {
                    current_threw = true;
                }
            }
        }
        steps.push_back(out);
    }
    std::vector<double> book() const {
        std::vector<double> out;
        for (const auto& lot : native_open_lots(std::numeric_limits<double>::quiet_NaN())) {
            out.push_back(lot.signed_units);
        }
        return out;
    }
    std::vector<double> row_units(std::size_t first, std::size_t n) const {
        std::vector<double> out;
        for (std::size_t i = first; i < first + n && i < trades_.size(); ++i) {
            out.push_back(trades_[i].qty);
        }
        return out;
    }

    std::vector<StepOutcome> steps;
    std::vector<std::uint64_t> incarnations;
    std::vector<std::optional<no::RequestHandle>> handles;
    std::optional<ex::Status> preview;
    int current_kind = -1;
    unsigned current_reason = 0;
    bool current_threw = false;

private:
    Case case_;
    int bar_ = 0;
};

Outcome run_cpp(const Case& c) {
    auto host = std::make_unique<Host>(c);
    Outcome out;
    CHECK(host->configure_native(spec_for(c)).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    const int n = static_cast<int>(2 * c.steps.size() + 3);
    for (int i = 0; i < n; ++i) {
        bars.push_back(Bar{kPrice, kPrice, kPrice, kPrice, 10.0, 60'000LL * (i + 1)});
    }
    host->run(bars.data(), n);
    const auto state = host->native_state();
    out.completed = state.kind == NativeLifecycleKind::Completed;
    out.code = static_cast<unsigned>(state.failure.code);
    out.discriminator = static_cast<unsigned>(state.failure.discriminator);
    out.steps = host->steps;
    for (std::size_t k = 0; k < out.steps.size(); ++k) {
        auto& step = out.steps[k];
        const std::uint64_t inc = host->incarnations[k];
        if (inc == 0) continue;
        for (const auto& row : host->native_events(0)) {
            if (!row.command) continue;
            if (const auto* a = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
                if (a->handle().incarnation != inc) continue;
                step.closed.push_back(a->closed_units);
                step.opened.push_back(a->opened_units);
                step.filled.push_back(a->filled_working);
                const auto rows = host->row_units(a->first_trade_index, a->closed_trade_count);
                step.rows.insert(step.rows.end(), rows.begin(), rows.end());
                if (a->terminal) step.terminal = 1;
                step.satisfied = a->terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied;
            } else if (const auto* r = std::get_if<no::MatchRejectedEvent>(&*row.command)) {
                if (r->handle().incarnation != inc) continue;
                step.terminal = 2;
                step.reason = static_cast<unsigned>(r->reason);
            } else if (const auto* e = std::get_if<no::NoEffectEvent>(&*row.command)) {
                if (e->handle().incarnation == inc) step.terminal = 3;
            }
        }
    }
    if (!out.steps.empty() && out.steps.back().book.empty() && !host->book().empty()) {
        out.steps.back().book = host->book();
    }
    out.preview_readiness = host->preview;
    out.current_kind = host->current_kind;
    out.current_reason = host->current_reason;
    out.current_threw = host->current_threw;
    return out;
}

void print_outcome(const Outcome& o) {
    std::printf("  completed=%d code=%u discriminator=%u\n", o.completed ? 1 : 0,
                o.code, o.discriminator);
    for (std::size_t k = 0; k < o.steps.size(); ++k) {
        const auto& s = o.steps[k];
        std::printf("    step %zu submit=%d terminal=%d reason=%u fills=%zu", k, s.submit,
                    s.terminal, s.reason, s.filled.size());
        for (std::size_t i = 0; i < s.filled.size(); ++i) {
            std::printf(" [closed=%a opened=%a filled=%a]", s.closed[i], s.opened[i], s.filled[i]);
        }
        std::printf(" book:");
        for (double lot : s.book) std::printf(" %a", lot);
        std::printf("\n");
    }
}

// Runs a case, prints it and requires it complete.
Outcome run_case(const Case& c) {
    scenario = c.name;
    const Outcome out = run_cpp(c);
    std::printf("%s\n", c.name);
    print_outcome(out);
    CHECK(out.completed);
    CHECK(out.code == 0 && out.discriminator == 0);
    CHECK(out.steps.size() == c.steps.size());
    return out;
}

void refused_at_submit(const Outcome& o, std::size_t k, const std::vector<double>& book) {
    CHECK(k < o.steps.size());
    if (k >= o.steps.size()) return;
    const auto& s = o.steps[k];
    CHECK(s.submit == static_cast<int>(no::RequestRejectReason::InvalidQuantity));
    CHECK(s.terminal == 0 && s.filled.empty() && s.rows.empty());
    CHECK(s.book == book);
}

// Step k was refused at match, moved nothing, booked no fill.
void refused(const Outcome& o, std::size_t k, const std::vector<double>& book) {
    CHECK(k < o.steps.size());
    if (k >= o.steps.size()) return;
    const auto& s = o.steps[k];
    CHECK(s.submit == -1);
    CHECK(s.terminal == 2);
    CHECK(s.reason == kUnrepresentable);
    CHECK(s.filled.empty() && s.rows.empty());
    CHECK(s.book == book);
}

// Step k filled once, terminally, and left `book`.
void filled(const Outcome& o, std::size_t k, double closed, double opened, double units,
            const std::vector<double>& book) {
    CHECK(k < o.steps.size());
    if (k >= o.steps.size()) return;
    const auto& s = o.steps[k];
    CHECK(s.submit == -1);
    CHECK(s.terminal == 1);
    CHECK(s.filled.size() == 1);
    if (s.filled.size() == 1) {
        CHECK(s.closed[0] == closed);
        CHECK(s.opened[0] == opened);
        CHECK(s.filled[0] == units);
    }
    CHECK(s.book == book);
}

// ---- A C host ------------------------------------------------------------------

struct CHost {
    const Case* c = nullptr;
    pf_strategy_t host = nullptr;
    int bar = 0;
    std::uint64_t cohort = 0;
    std::vector<std::uint64_t> incarnations;
    std::vector<int> submits;
    std::vector<std::vector<double>> books;
};

std::vector<double> c_book(pf_strategy_t h) {
    std::vector<double> out;
    const int n = strategy_native_open_lot_count_v1(h, std::numeric_limits<double>::quiet_NaN());
    for (int i = 0; i < n; ++i) {
        pf_native_open_lot_v1 row;
        std::memset(&row, 0, sizeof(row));
        row.struct_size = static_cast<std::uint32_t>(sizeof(row));
        row.version = PF_NATIVE_API_VERSION;
        if (strategy_native_open_lot_get_v1(h, i, &row) == PF_NATIVE_OK) {
            out.push_back(row.signed_units);
        }
    }
    return out;
}

int c_on_run_begin(void* user) {
    static_cast<CHost*>(user)->bar = 0;
    return 0;
}

int c_close_units(void*, const pf_native_close_view_v1*, double* units) {
    *units = kSubstep;
    return PF_NATIVE_ANSWER_PROVIDED;
}

int c_on_bar(void* user, const pf_bar_t*, const pf_native_decision_v1*) {
    auto& s = *static_cast<CHost*>(user);
    const int b = s.bar++;
    if (b % 2 != 0) return 0;
    const std::size_t k = static_cast<std::size_t>(b / 2);
    if (k > 0 && s.books.size() == k - 1) s.books.push_back(c_book(s.host));
    if (k >= s.c->steps.size()) return 0;
    const Step& step = s.c->steps[k];
    pf_native_request_v1 r;
    std::memset(&r, 0, sizeof(r));
    r.struct_size = static_cast<std::uint32_t>(sizeof(r));
    r.version = PF_NATIVE_API_VERSION;
    r.trigger = PF_NATIVE_TRIGGER_MARKET;
    r.label = "step";
    r.comment = "";
    switch (step.kind) {
    case Step::Transact: r.intent = PF_NATIVE_INTENT_TRANSACT; r.intent_value = step.value; break;
    case Step::Reduce:
        r.intent = PF_NATIVE_INTENT_REDUCE;
        r.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
        r.intent_value = step.value;
        break;
    case Step::Fraction:
        r.intent = PF_NATIVE_INTENT_REDUCE;
        r.reduce_size = PF_NATIVE_REDUCE_SCOPE_FRACTION;
        r.intent_value = step.value;
        break;
    case Step::Flatten: r.intent = PF_NATIVE_INTENT_FLATTEN; break;
    case Step::HostClose:
        r.intent = PF_NATIVE_INTENT_HOST_SIZED;
        r.owner = PF_NATIVE_OWNER_BIND_COHORT;
        r.cohort = s.cohort;
        break;
    case Step::Seed:
    case Step::BoundReduce:
    case Step::BoundThenReduce:
        return 1;   // the C cases use none of these
    }
    std::uint64_t inc = 0;
    std::uint32_t reject = 0;
    const int rc = strategy_native_submit_v1(s.host, &r, &inc, &reject);
    // Enrol the opening while it is live so the next close can size at the match.
    if (k + 1 < s.c->steps.size() && s.c->steps[k + 1].kind == Step::HostClose) {
        CHECK(strategy_native_cohort_open_v1(s.host, &s.cohort) == PF_NATIVE_OK);
        CHECK(strategy_native_cohort_add_v1(s.host, s.cohort, inc) == PF_NATIVE_OK);
    }
    s.incarnations.push_back(rc == PF_NATIVE_OK ? inc : 0);
    s.submits.push_back(rc == PF_NATIVE_OK ? -1 : static_cast<int>(reject));
    return 0;
}

// The C host's terminal outcome per step, read back from the event record.
struct CStep {
    int submit = -1;
    int terminal = 0;
    unsigned reason = 0;
    std::vector<double> filled;
    std::vector<double> book;
};

struct COutcome {
    int rc = 0;
    std::uint32_t lifecycle = 0, code = 0;
    std::vector<CStep> steps;
};

COutcome run_c(const Case& c) {
    CHost h;
    h.c = &c;
    pf_native_callbacks_v1 table;
    std::memset(&table, 0, sizeof(table));
    table.struct_size = static_cast<std::uint32_t>(sizeof(table));
    table.version = PF_NATIVE_API_VERSION;
    table.user = &h;
    table.on_run_begin = c_on_run_begin;
    table.on_bar = c_on_bar;
    table.on_close_units = c_close_units;
    h.host = strategy_native_host_create_v1(&table);
    CHECK(h.host != nullptr);
    COutcome out;
    if (!h.host) return out;
    const std::string key = std::string("k-ulp4-c-") + c.name;
    pf_native_run_spec_v1 spec;
    std::memset(&spec, 0, sizeof(spec));
    spec.struct_size = static_cast<std::uint32_t>(sizeof(spec));
    spec.session_key = key.c_str();
    spec.run_number = 1;
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.ticker = "REFUSAL";
    spec.tickerid = "K-ULP4:REFUSAL";
    spec.type = "crypto";
    spec.currency = "USD";
    spec.basecurrency = "";
    spec.description = "";
    spec.volumetype = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.chart_timezone = "";
    spec.initial_capital = 1e9;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.fee_kind = PF_NATIVE_FEE_CASH_PER_EXECUTION;
    spec.fee_value = 0.0;
    spec.allowed_open_directions = 3;
    if (c.grid) {
        spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_QUANTITY_GRID;
        spec.quantity_grid = *c.grid;
    }
    CHECK(strategy_configure_native_v1(h.host, &spec) == 0);
    const int n = static_cast<int>(2 * c.steps.size() + 3);
    std::vector<pf_bar_t> bars(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        auto& bar = bars[static_cast<std::size_t>(i)];
        bar.open = bar.high = bar.low = bar.close = kPrice;
        bar.volume = 10.0;
        bar.timestamp = 60'000LL * (i + 1);
    }
    out.rc = strategy_native_run_v1(h.host, bars.data(), n, nullptr);
    pf_native_state_v1 state;
    std::memset(&state, 0, sizeof(state));
    state.struct_size = static_cast<std::uint32_t>(sizeof(state));
    state.version = PF_NATIVE_API_VERSION;
    CHECK(strategy_native_state_v1(h.host, &state) == PF_NATIVE_OK);
    out.lifecycle = state.lifecycle;
    out.code = state.failure_code;
    std::vector<pf_native_event_v1> rows(4096);
    for (auto& row : rows) {
        std::memset(&row, 0, sizeof(row));
        row.struct_size = static_cast<std::uint32_t>(sizeof(row));
        row.version = PF_NATIVE_API_VERSION;
    }
    const int got = strategy_native_events_v1(h.host, 0, rows.data(), static_cast<int>(rows.size()));
    CHECK(got >= 0);
    for (std::size_t k = 0; k < h.incarnations.size(); ++k) {
        CStep step;
        step.submit = h.submits[k];
        if (k < h.books.size()) step.book = h.books[k];
        for (int i = 0; i < got; ++i) {
            const auto& row = rows[static_cast<std::size_t>(i)];
            if (h.incarnations[k] == 0 || row.incarnation != h.incarnations[k]) continue;
            if (row.kind == PF_NATIVE_EVENT_APPLIED) {
                step.filled.push_back(row.closed_units);
                if (row.terminal) step.terminal = 1;
            } else if (row.kind == PF_NATIVE_EVENT_MATCH_REJECTED) {
                step.terminal = 2;
                step.reason = row.reason;
            } else if (row.kind == PF_NATIVE_EVENT_NO_EFFECT) {
                step.terminal = 3;
            }
        }
        out.steps.push_back(step);
    }
    if (!out.steps.empty() && out.steps.back().book.empty()) out.steps.back().book = c_book(h.host);
    strategy_native_host_free(h.host);
    return out;
}

// The C host's run completes and its step k is the typed MATCH_REJECTED row.
void c_refused(const Case& c, std::size_t k, const std::vector<double>& book) {
    scenario = c.name;
    const COutcome o = run_c(c);
    std::printf("%s: rc=%d lifecycle=%u code=%u\n", c.name, o.rc, o.lifecycle, o.code);
    CHECK(o.rc == PF_NATIVE_OK);
    CHECK(o.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED);
    CHECK(o.code == 0);
    CHECK(k < o.steps.size());
    if (k >= o.steps.size()) return;
    const auto& s = o.steps[k];
    std::printf("  step %zu submit=%d terminal=%d reason=%u fills=%zu\n", k, s.submit, s.terminal,
                s.reason, s.filled.size());
    CHECK(s.submit == -1);
    CHECK(s.terminal == 2);
    CHECK(s.reason == PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY);
    CHECK(s.reason == kUnrepresentable);
    CHECK(s.filled.empty());
    CHECK(s.book == book);
}

// ---- Cases -----------------------------------------------------------------------

void refusal_cases() {
    const std::vector<Step> survivor_book = {
        {Step::Transact, 1.5}, {Step::Reduce, 1.3}, {Step::Transact, 2.9}};
    auto with = [&](std::vector<Step> steps, std::vector<Step> more) {
        steps.insert(steps.end(), more.begin(), more.end());
        return steps;
    };

    {
        const auto o = run_case({"survivor", with(survivor_book,
            {{Step::Reduce, 0.2}, {Step::Flatten, 0.0}})});
        // expectation corrected: 1.5 - 1.3 -> 0.2, because 150,000,000 - 130,000,000 leaves 20,000,000 steps.
        filled(o, 1, 1.3, 0.0, 1.3, {0.2});
        // expectation corrected: refused -> filled, because the sale spends exactly the first lot.
        filled(o, 3, 0.2, 0.0, 0.2, {2.9});
        CHECK(o.steps.size() == 5 && o.steps[3].rows == std::vector<double>{0.2});
        // expectation corrected: 3.1 -> 2.9, because only the second lot remains to flatten.
        filled(o, 4, 2.9, 0.0, 2.9, {});
    }
    {
        const auto o = run_case({"survivor-transact", with(survivor_book, {{Step::Transact, -0.2}})});
        // expectation corrected: refused -> filled, because the signed sale takes the same 20,000,000 steps.
        filled(o, 3, 0.2, 0.0, 0.2, {2.9});
        CHECK(o.steps.size() == 4 && o.steps[3].rows == std::vector<double>{0.2});
    }
    {
        // derived from rule 18 and the 1e-8 unit
        const auto o = run_case({"sub-unit-reduction", {{Step::Transact, 2.9}, {Step::Reduce, 0x1p-54}}});
        refused_at_submit(o, 1, {2.9});
    }
    {
        // derived from rule 18 and the 1e-8 unit
        // One whole step below the lot. A few last bits below it would close the lot whole.
        // expectation corrected, here and in the sizes below: a count times 1e-8 -> the count divided
        // by 1e8, because a size "reads as the `double` next to its decimal"
        // (docs/pages/native-engine.md, "How the account reckons").
        constexpr double cut = 0.19999999;
        const auto o = run_case({"cut-remainder", with(survivor_book,
            {{Step::Reduce, cut}, {Step::Reduce, 1.0}, {Step::Flatten, 0.0}})});
        // expectation corrected: (1.5 - 1.3) - cut -> 1e-8, because the cut leaves one whole step.
        constexpr double left = 1e-8;
        // expectation corrected: 2.9 - (1.0 - left) -> 1.90000001, because the second lot gives 99,999,999 steps.
        constexpr double last = 1.90000001;
        filled(o, 3, cut, 0.0, cut, {left, 2.9});
        filled(o, 4, 1.0, 0.0, 1.0, {last});
        filled(o, 5, last, 0.0, last, {});
    }
    {
        // derived from rule 18 and the 1e-8 unit
        const auto o = run_case({"refused-opening-then-add",
            {{Step::Transact, 0x1p-55}, {Step::Transact, 200.0}, {Step::Transact, 2.0}}});
        refused_at_submit(o, 0, {});
        filled(o, 1, 0.0, 200.0, 200.0, {200.0});
        filled(o, 2, 0.0, 2.0, 2.0, {200.0, 2.0});
    }
    {
        // derived from rule 18 and the 1e-8 unit
        const auto o = run_case({"refused-opening-then-sell",
            {{Step::Transact, 0x1p-55}, {Step::Transact, -10.0}, {Step::Flatten, 0.0}}});
        refused_at_submit(o, 0, {});
        filled(o, 1, 0.0, -10.0, 10.0, {-10.0});
        filled(o, 2, 10.0, 0.0, 10.0, {});
    }
    {
        const auto o = run_case({"scoped-dust",
            {{Step::Transact, 0.1}, {Step::Transact, 0.2}, {Step::Transact, 5.0},
             {Step::Reduce, 0.3}}});
        // expectation corrected: {dust, 5} -> {5}, because 30,000,000 steps exhaust both small lots.
        filled(o, 3, 0.3, 0.0, 0.3, {5.0});
        CHECK(o.steps.size() == 4 && o.steps[3].rows == std::vector<double>({0.1, 0.2}));
    }
    {
        Case c{"current", with(survivor_book, {{Step::Reduce, 0.2}}), std::nullopt, true};
        const auto o = run_case(c);
        CHECK(!o.current_threw);
        // expectation corrected: unrepresentable -> ready, because the first lot holds the full sale.
        CHECK(o.preview_readiness == ex::Status::Applied);
        // expectation corrected: rejected (3) -> applied (1), because the sale takes exactly 20,000,000 steps.
        CHECK(o.current_kind == 1);
        // expectation corrected: quantity refusal -> no refusal, because no second lot is needed.
        CHECK(o.current_reason == 0);
        // expectation corrected: {0.2, 2.9} -> {2.9}, because the first lot sold in full.
        filled(o, 3, 0.2, 0.0, 0.2, {2.9});
    }
    {
        // A size first supplied at execution cannot spend a fraction of a step.
        const auto o = run_case({"current-sub-step", {{Step::Transact, 2.9}, {Step::HostClose}},
                                 std::nullopt, true});
        CHECK(!o.current_threw);
        CHECK(o.current_kind == 3);
        CHECK(o.current_reason == kUnrepresentable);
        CHECK(o.preview_readiness == ex::Status::UnrepresentableQuantity);
        refused(o, 1, {2.9});
    }
    // The raw difference requests just under 20,000,000 steps.
    {
        const auto o = run_case({"control-lot", with(survivor_book, {{Step::Reduce, kBelowLot}})});
        // expectation corrected: 19,999,999 -> 20,000,000 steps sell, because "a size within four last bits
        // of a whole count is that count" (docs/pages/native-engine.md, `quantity_grid`).
        filled(o, 3, 0.2, 0.0, 0.2, {2.9});
    }
    {
        const auto o = run_case({"control-total", with(survivor_book, {{Step::Reduce, 3.1}})});
        // expectation corrected: nextafter(3.1, 0) -> 3.1, because both lots total 310,000,000 steps.
        filled(o, 3, 3.1, 0.0, 3.1, {});
        CHECK(o.steps.size() == 4 && o.steps[3].rows == std::vector<double>({0.2, 2.9}));
    }
    {
        scenario = "c-host-survivor";
        const auto o = run_c({"c-host-survivor", with(survivor_book, {{Step::Reduce, 0.2}})});
        CHECK(o.rc == PF_NATIVE_OK && o.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED && o.code == 0);
        CHECK(o.steps.size() == 4);
        if (o.steps.size() == 4) {
            const auto& sale = o.steps[3];
            // expectation corrected: refused -> filled, because 20,000,000 steps exactly exhaust the first lot.
            CHECK(sale.submit == -1 && sale.terminal == 1 && sale.reason == 0);
            CHECK(sale.filled == std::vector<double>{0.2});
            CHECK(sale.book == std::vector<double>{2.9});
        }
    }
    c_refused({"c-host-sub-step", {{Step::Transact, 2.9}, {Step::HostClose}}}, 1, {2.9});
    {
        // derived from rule 18 and the 1e-8 unit
        scenario = "c-host-refused-opening";
        const auto o = run_c({"c-host-refused-opening", {{Step::Transact, 0x1p-55}, {Step::Transact, 200.0}}});
        CHECK(o.rc == PF_NATIVE_OK && o.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED);
        CHECK(o.steps.size() == 2);
        if (o.steps.size() == 2) {
            CHECK(o.steps[0].submit == PF_NATIVE_REJECT_INVALID_QUANTITY);
            CHECK(o.steps[0].filled.empty() && o.steps[0].book.empty());
            CHECK(o.steps[1].book == std::vector<double>{200.0});
        }
    }
}

void grid_cases() {
    // A split across two lots and a split on one lot both count steps.
    filled(run_case({"grid-across", {{Step::Transact, 39.0}, {Step::Transact, 0.2},
                    {Step::Transact, -39.1}}, 0.1}), 2, 39.1, -0.0, 39.1, {0.1});
    filled(run_case({"grid-single", {{Step::Transact, 39.0}, {Step::Reduce, 38.9}}, 0.1}),
           1, 38.9, 0.0, 38.9, {0.1});
    // expectation corrected: 39.0 - 38.9 -> 0.1, because the book counts units of 1e-8 without a declared step.
    filled(run_case({"no-grid-single", {{Step::Transact, 39.0}, {Step::Reduce, 38.9}}}),
           1, 38.9, 0.0, 38.9, {0.1});
    // expectation corrected: 0.29 - 0.1 -> 0.19, because the lot keeps the whole units left in the book.
    filled(run_case({"grid-fractional-input", {{Step::Transact, 0.3}, {Step::Seed, 0.29, 0},
                    {Step::Reduce, 0.1}}, 0.1}), 2, 0.1, 0.0, 0.1, {0.19});
    const double left_a = 0.075, left_b = 0.1875, left_c = 0.125;
    CHECK(!no::quantity_on_grid(left_a, 0.1));
    CHECK(!no::quantity_on_grid(left_b, 0.1));
    CHECK(!no::quantity_on_grid(left_c, 0.1));
    // A share of one closes everything held, on the grid or not. A smaller
    // share is cut to whole steps.
    {
        const auto o = run_case({"grid-fraction-no-fill",
            {{Step::Transact, 0.1}, {Step::Seed, left_a, 0},
             {Step::Fraction, 1.0}}, 0.1});
        filled(o, 2, left_a, 0.0, left_a, {});
    }
    {
        const auto o = run_case({"grid-fraction-step",
            {{Step::Transact, 0.2}, {Step::Seed, left_b, 0},
             {Step::Fraction, 1.0}}, 0.1});
        filled(o, 2, left_b, 0.0, left_b, {});
    }
    {
        const auto o = run_case({"grid-fraction-dust",
            {{Step::Transact, 0.1}, {Step::Transact, 0.2}, {Step::Seed, left_c, 0},
             {Step::Fraction, 1.0}}, 0.1});
        filled(o, 3, left_c + 0.2, 0.0, left_c + 0.2, {});
        CHECK(o.steps.size() == 4 && o.steps[3].rows == std::vector<double>({left_c, 0.2}));
    }
    // Derived, not measured: 75% of 0.1875 is 0.140625, which rounds
    // down to one step of 0.1 and leaves 0.0875.
    // expectation corrected: 0.1875 - 0.1 -> 0.0875, because the book keeps 8,750,000 units, and a
    // size "reads as the `double` next to its decimal" (docs/pages/native-engine.md, "How the account
    // reckons").
    constexpr double rest_b = 0.0875;
    {
        const auto o = run_case({"grid-fraction-part",
            {{Step::Transact, 0.2}, {Step::Seed, left_b, 0},
             {Step::Fraction, 0.75}}, 0.1});
        filled(o, 2, 0.1, 0.0, 0.1, {rest_b});
    }
    // Derived, not measured: a reduction can close a whole lot or a
    // sequence of whole lots in FIFO order without rounding their sum.
    {
        const auto o = run_case({"grid-own-lot",
            {{Step::Transact, 0.1}, {Step::Seed, left_a, 0},
             {Step::Reduce, left_a}}, 0.1});
        filled(o, 2, left_a, 0.0, left_a, {});
    }
    // {0.125, 0.2, 0.3}: the head lot's own size, then the prefix of
    // the first two lots, each off the 0.1 grid.
    {
        const auto o = run_case({"grid-boundaries-head",
            {{Step::Transact, 0.1}, {Step::Transact, 0.2}, {Step::Seed, left_c, 0},
             {Step::Transact, 0.3}, {Step::Reduce, left_c}}, 0.1});
        filled(o, 4, left_c, 0.0, left_c, {0.2, 0.3});
        CHECK(o.steps.size() == 5 && o.steps[4].rows == std::vector<double>({left_c}));
    }
    {
        const double prefix = left_c + 0.2;
        CHECK(!no::quantity_on_grid(prefix, 0.1));
        const auto o = run_case({"grid-boundaries-prefix",
            {{Step::Transact, 0.1}, {Step::Transact, 0.2}, {Step::Seed, left_c, 0},
             {Step::Transact, 0.3}, {Step::Reduce, prefix}}, 0.1});
        filled(o, 4, prefix, 0.0, prefix, {0.3});
        CHECK(o.steps.size() == 5 && o.steps[4].rows == std::vector<double>({left_c, 0.2}));
    }
    // Derived, not measured: binding the close to the second lot lets
    // it take all 0.125 units without splitting the first lot of 0.5.
    {
        const double big = 0.125;
        CHECK(!no::quantity_on_grid(big, 0.1));
        const auto o = run_case({"grid-bound-boundary",
            {{Step::Transact, 0.5}, {Step::Transact, 0.1}, {Step::Seed, big, 1},
             {Step::BoundReduce, big, 1}}, 0.1});
        CHECK(o.steps.at(2).book == std::vector<double>({0.5, big}));
        filled(o, 3, big, 0.0, big, {0.5});
    }
    // Not a boundary: a Book-scope Reduce of the second lot's size would take
    // it FIFO from the first, on-grid lot and leave an off-grid split, so it
    // is still OffGrid; so is any Transact (it could open), and any other
    // off-grid quantity: one unit of 0.00000001 below the whole book is one.
    {
        const double big = 0.125;
        const auto o = run_case({"grid-off-grid-still-refused",
            {{Step::Transact, 0.5}, {Step::Transact, 0.1}, {Step::Seed, big, 1},
             {Step::Reduce, big}, {Step::Transact, -0.5 - big}, {Step::Reduce, 0.62499999},
             {Step::Reduce, std::nextafter(0.5 + big, 0.0)}}, 0.1});
        CHECK(o.steps.size() == 7);
        if (o.steps.size() == 7) {
            CHECK(o.steps[3].submit == static_cast<int>(no::RequestRejectReason::OffGrid));
            CHECK(o.steps[4].submit == static_cast<int>(no::RequestRejectReason::OffGrid));
            CHECK(o.steps[5].submit == static_cast<int>(no::RequestRejectReason::OffGrid));
            CHECK(o.steps[5].book == std::vector<double>({0.5, big}));
        }
        // expectation corrected: OffGrid -> filled, because "a number nearer to what is held than one unit
        // of 0.00000001 means all of it" (docs/pages/native-engine.md, "What a host gets from a quantity").
        filled(o, 6, 0.5 + big, 0.0, 0.5 + big, {});
    }
    // The boundary must still hold when the Reduce matches. {A', 0.5}, A' =
    // 0.125: a bound close of A' and an Independent Reduce{A'} in
    // one callback -- the second is the head boundary at submit, but by its
    // candidate the bound close has taken A', and on {0.5} it would split the
    // on-grid lot off the grid: typed refusal, the 0.5 lot untouched.
    {
        const double big = 0.125;
        const auto o = run_case({"grid-boundary-moved",
            {{Step::Transact, 0.1}, {Step::Seed, big, 0}, {Step::Transact, 0.5},
             {Step::BoundThenReduce, big, 0}}, 0.1});
        filled(o, 2, 0.0, 0.5, 0.5, {big, 0.5});
        refused(o, 3, {0.5});
    }
    // A host that adds the sizes it holds gets 0.42500000000000004, one bit
    // above the counted 0.425. That is still the whole book, and the whole order.
    {
        const double head = 0.125;
        const double added = head + 0.1 + 0.2;
        CHECK(added != 0.425);
        const auto o = run_case({"grid-added-by-the-host",
            {{Step::Transact, 0.1}, {Step::Seed, head, 0}, {Step::Transact, 0.1},
             {Step::Transact, 0.2}, {Step::Reduce, added}}, 0.1});
        CHECK(o.steps.size() == 5);
        if (o.steps.size() == 5) {
            CHECK(o.steps[3].book == std::vector<double>({head, 0.1, 0.2}));
            CHECK(o.steps[4].submit == -1 && o.steps[4].terminal == 1);
            CHECK(o.steps[4].satisfied);
            CHECK(o.steps[4].book.empty());
        }
    }
    // These continuations start after a whole-book close.
    const std::vector<Step> dust_book = {
        {Step::Transact, 0.1}, {Step::Transact, 0.2}, {Step::Seed, left_c, 0}, {Step::Flatten}};
    const auto after_dust = [&](const char* name, Step next) {
        auto steps = dust_book;
        steps.push_back(next);
        auto o = run_case({name, steps, 0.1});
        CHECK(o.steps.size() == 5 && o.steps[3].terminal == 1 && o.steps[3].book.empty());
        return o;
    };
    {
        const auto o = after_dust("grid-after-dust-open", {Step::Transact, 200.0});
        filled(o, 4, 0.0, 200.0, 200.0, {200.0});
    }
    {
        const auto o = after_dust("grid-after-dust-reduce", {Step::Reduce, 100.0});
        CHECK(o.steps.size() == 5 && o.steps[4].terminal == 3);
    }
    {
        const auto o = after_dust("grid-after-dust-cross", {Step::Transact, -100.0});
        filled(o, 4, 0.0, -100.0, 100.0, {-100.0});
    }
    // The C host resolves the same whole scope.
    {
        scenario = "c-host-grid-fraction";
        const Case c{"c-host-grid-fraction",
                     {{Step::Transact, 39.0}, {Step::Transact, 0.3}, {Step::Transact, -39.1},
                      {Step::Fraction, 1.0}}, 0.1};
        const COutcome o = run_c(c);
        CHECK(o.rc == PF_NATIVE_OK && o.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED);
        CHECK(o.steps.size() == 4);
        if (o.steps.size() == 4) {
            CHECK(o.steps[3].terminal == 1);
            // expectation corrected: 0.3 - (39.1 - 39) -> 0.2, two steps remain.
            // Derived, not measured: the sale takes 391 of 393 tenths,
            // leaving exactly two tenths for the final close.
            CHECK(o.steps[3].filled == std::vector<double>({0.2}));
            CHECK(o.steps[3].book.empty());
        }
    }
}

// ---- Scripted cases: resting triggers, OCA-Reduce groups, claims ------------
// Bars 0-4 build {0.5, A'} with A' seeded off the 0.1 grid.

class ScriptHost;
using Script = std::map<int, std::function<void(ScriptHost&)>>;

class ScriptHost final : public GridFixture {
public:
    explicit ScriptHost(Script script) : script_(std::move(script)) {}
    void on_native_run_begin() override { bar_ = 0; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto it = script_.find(bar_++);
        if (it != script_.end()) it->second(*this);
    }
    void put(const std::string& label, no::Request r) {
        r.label = label;
        const auto res = submit(r);
        if (res.status == no::SubmitStatus::Accepted && res.handle) handles[label] = *res.handle;
        else submits[label] = res.reason ? static_cast<int>(*res.reason) : -2;
    }
    std::vector<double> book() const {
        std::vector<double> out;
        for (const auto& lot : native_open_lots(std::numeric_limits<double>::quiet_NaN())) {
            out.push_back(lot.signed_units);
        }
        return out;
    }
    std::vector<double> row_units(std::size_t first, std::size_t n) const {
        std::vector<double> out;
        for (std::size_t i = first; i < first + n && i < trades_.size(); ++i) {
            out.push_back(trades_[i].qty);
        }
        return out;
    }
    std::int64_t cycle() const { return position_cycle_seq_; }

    std::map<std::string, no::RequestHandle> handles;
    std::map<std::string, int> submits;   // the refused submits' RequestRejectReason

private:
    Script script_;
    int bar_ = 0;
};

struct Terminal {
    int kind = 0;            // 0 none, 1 applied, 2 MatchRejected, 3 NoEffect
    unsigned reason = 0;     // the MatchRejectReason
    std::vector<double> closed, rows;
    bool operator==(const Terminal& o) const {
        return kind == o.kind && reason == o.reason && closed == o.closed && rows == o.rows;
    }
};

struct ScriptOutcome {
    bool completed = false;
    unsigned code = 0, discriminator = 0;
    std::map<std::string, int> submits;
    std::map<std::string, Terminal> terminals;
    std::vector<double> book;
};

ScriptOutcome run_script_once(const char* name, const Script& script, std::optional<double> grid,
                              const std::vector<Bar>& bars) {
    ScriptHost host(script);
    Case c{name, {}, grid};
    CHECK(host.configure_native(spec_for(c)).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    ScriptOutcome out;
    const auto state = host.native_state();
    out.completed = state.kind == NativeLifecycleKind::Completed;
    out.code = static_cast<unsigned>(state.failure.code);
    out.discriminator = static_cast<unsigned>(state.failure.discriminator);
    out.submits = host.submits;
    for (const auto& [label, handle] : host.handles) {
        Terminal t;
        for (const auto& row : host.native_events(0)) {
            if (!row.command) continue;
            if (const auto* a = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
                if (a->handle().incarnation != handle.incarnation) continue;
                t.closed.push_back(a->closed_units);
                const auto rows = host.row_units(a->first_trade_index, a->closed_trade_count);
                t.rows.insert(t.rows.end(), rows.begin(), rows.end());
                if (a->terminal) t.kind = 1;
            } else if (const auto* r = std::get_if<no::MatchRejectedEvent>(&*row.command)) {
                if (r->handle().incarnation != handle.incarnation) continue;
                t.kind = 2;
                t.reason = static_cast<unsigned>(r->reason);
            } else if (const auto* e = std::get_if<no::NoEffectEvent>(&*row.command)) {
                if (e->handle().incarnation == handle.incarnation) t.kind = 3;
            }
        }
        out.terminals[label] = t;
    }
    out.book = host.book();
    return out;
}

// Runs a script, prints it and requires it complete.
ScriptOutcome run_script(const char* name, const Script& script, std::optional<double> grid,
                         const std::vector<Bar>& bars) {
    scenario = name;
    const ScriptOutcome out = run_script_once(name, script, grid, bars);
    std::printf("%s: completed=%d code=%u book:", name, out.completed ? 1 : 0, out.code);
    for (double lot : out.book) std::printf(" %a", lot);
    std::printf("\n");
    for (const auto& [label, t] : out.terminals) {
        std::printf("  %-12s terminal=%d reason=%u closed:", label.c_str(), t.kind, t.reason);
        for (double q : t.closed) std::printf(" %a", q);
        std::printf(" rows:");
        for (double q : t.rows) std::printf(" %a", q);
        std::printf("\n");
    }
    CHECK(out.completed);
    CHECK(out.code == 0 && out.discriminator == 0);
    return out;
}

std::vector<Bar> flat_bars(int n, std::map<int, std::pair<double, double>> high_low = {}) {
    std::vector<Bar> bars;
    for (int i = 0; i < n; ++i) {
        double high = kPrice, low = kPrice;
        const auto it = high_low.find(i);
        if (it != high_low.end()) std::tie(high, low) = it->second;
        bars.push_back(Bar{kPrice, high, low, kPrice, 10.0, 60'000LL * (i + 1)});
    }
    return bars;
}

no::Request script_request(no::OrderIntent intent) {
    no::Request r;
    r.intent = std::move(intent);
    return r;
}

// Open the second lot on the grid, then set its size to 0.125 on bar 4
// so it keeps its original handle but no longer fits the 0.1 grid.
Script dust_book_script() {
    Script s;
    s[0] = [](ScriptHost& h) { h.put("open-0.5", script_request(no::Transact{0.5})); };
    s[2] = [](ScriptHost& h) { h.put("second", script_request(no::Transact{0.1})); };
    s[4] = [](ScriptHost& h) { h.seed(1, 0.125); };
    return s;
}

const Terminal& terminal_of(const ScriptOutcome& o, const char* label) {
    static const Terminal none;
    const auto it = o.terminals.find(label);
    CHECK(it != o.terminals.end());
    return it == o.terminals.end() ? none : it->second;
}

void scripted_grid_cases() {
    // The second lot holds the 0.125 set on bar 4, so both that lot
    // and the full 0.625 book fall between grid steps.
    const double a = 0.125;
    const double u = 0.5 + a;           // U, the book's own total
    const double two = 0.5 - 0.3;       // what a close of 0.3 leaves of the 0.5 lot
    CHECK(!no::quantity_on_grid(a, 0.1) && !no::quantity_on_grid(u, 0.1));
    CHECK(!no::quantity_on_grid(two + a, 0.1));
    // A whole-book stop, placed as the book's own total, fires after a partial
    // close shrank the book below it: what it settles is at least the scope's
    // whole held total, so it closes every lot whole -- as it does with no grid.
    {
        auto s = dust_book_script();
        s[6] = [u](ScriptHost& h) {
            auto stop = script_request(no::Reduce{no::ExplicitUnits{u}});
            stop.trigger = no::Stop{90.0};
            h.put("stop", stop);
        };
        s[8] = [](ScriptHost& h) { h.put("take-0.3", script_request(no::Reduce{no::ExplicitUnits{0.3}})); };
        const auto bars = flat_bars(20, {{14, {kPrice, 89.0}}});
        const auto o = run_script("grid-stop-after-partial", s, 0.1, bars);
        const auto& stop = terminal_of(o, "stop");
        CHECK(o.submits.empty());
        CHECK(stop.kind == 1);
        CHECK(stop.closed == std::vector<double>({two + a}));
        CHECK(stop.rows == std::vector<double>({two, a}));
        CHECK(o.book.empty());
        const auto free = run_script("grid-stop-after-partial-no-grid", s, std::nullopt, bars);
        CHECK(terminal_of(free, "stop") == stop);
    }
    // Two market orders of one group. The buy of 0.3 takes 0.3 off the sale,
    // and the 0.325 left ends at no lot of {0.5, A', 0.3}.
    // expectation corrected: the sale's fill of 0.625 -> refused, because "a
    // market order is a member of its group like any other order"
    // (include/pineforge/native_order.hpp, Member).
    {
        auto s = dust_book_script();
        s[6] = [u](ScriptHost& h) {
            auto open = script_request(no::Transact{0.3});
            open.group = no::Member{7, 2, no::GroupEffect::Reduce};
            h.put("oca-open", open);
            auto close = script_request(no::Reduce{no::ExplicitUnits{u}});
            close.group = no::Member{7, 1, no::GroupEffect::Reduce};
            h.put("oca-close", close);
        };
        const auto o = run_script("grid-oca-lowered", s, 0.1, flat_bars(12));
        CHECK(o.submits.empty());
        CHECK(terminal_of(o, "oca-open").kind == 1);
        const auto& close = terminal_of(o, "oca-close");
        CHECK(close.kind == 2 && close.reason == kUnrepresentable);
        CHECK(close.closed.empty() && close.rows.empty());
        CHECK(o.book == std::vector<double>({0.5, a, 0.3}));
    }
    // A take-profit in the stop's OCA-Reduce group fills first; the stop's
    // remaining, fl(U - 0.3), is the book it then meets, {0.2, A'}, and closes
    // it whole.
    {
        CHECK(u - 0.3 == two + a);
        auto s = dust_book_script();
        s[6] = [u](ScriptHost& h) {
            auto stop = script_request(no::Reduce{no::ExplicitUnits{u}});
            stop.trigger = no::Stop{90.0};
            stop.group = no::Member{5, 1, no::GroupEffect::Reduce};
            h.put("stop", stop);
            auto take = script_request(no::Reduce{no::ExplicitUnits{0.3}});
            take.trigger = no::Limit{110.0};
            take.group = no::Member{5, 2, no::GroupEffect::Reduce};
            h.put("take", take);
        };
        const auto o = run_script("grid-oca-take-then-stop", s, 0.1,
                                  flat_bars(20, {{10, {111.0, kPrice}}, {14, {kPrice, 89.0}}}));
        CHECK(o.submits.empty());
        CHECK(terminal_of(o, "take").kind == 1);
        const auto& stop = terminal_of(o, "stop");
        CHECK(stop.kind == 1);
        CHECK(stop.closed == std::vector<double>({two + a}));
        CHECK(stop.rows == std::vector<double>({two, a}));
        CHECK(o.book.empty());
    }
    // The same beside a first lot of 0.7, long and short. The stop is sent with 0.7 + 0.125, and
    // the take-profit takes 0.3 of it. As doubles that leaves 0.5249999999999999, a last bit below
    // the 0.525 that the book counts then (0.4 + 0.125). That is still the whole book.
    for (const bool is_long : {true, false}) {
        const double side = is_long ? 1.0 : -1.0, all = 0.7 + a;
        CHECK(all - 0.3 < 0.4 + a && !no::quantity_on_grid(all - 0.3, 0.1));
        Script s;
        s[0] = [side](ScriptHost& h) { h.put("open-0.7", script_request(no::Transact{side * 0.7})); };
        s[2] = [side](ScriptHost& h) { h.put("second", script_request(no::Transact{side * 0.1})); };
        s[4] = [a](ScriptHost& h) { h.seed(1, a); };
        s[6] = [all, side](ScriptHost& h) {
            auto stop = script_request(no::Reduce{no::ExplicitUnits{all}});
            stop.trigger = no::Stop{kPrice - side * 10.0};
            stop.group = no::Member{5, 1, no::GroupEffect::Reduce};
            h.put("stop", stop);
            auto take = script_request(no::Reduce{no::ExplicitUnits{0.3}});
            take.trigger = no::Limit{kPrice + side * 10.0};
            take.group = no::Member{5, 2, no::GroupEffect::Reduce};
            h.put("take", take);
        };
        const std::pair<double, double> up{111.0, kPrice}, down{kPrice, 89.0};
        const auto o = run_script(is_long ? "grid-oca-last-bit-long" : "grid-oca-last-bit-short", s, 0.1,
                                  flat_bars(20, {{10, is_long ? up : down}, {14, is_long ? down : up}}));
        CHECK(o.submits.empty());
        CHECK(terminal_of(o, "take").kind == 1);
        const auto& stop = terminal_of(o, "stop");
        CHECK(stop.kind == 1);
        CHECK(stop.closed == std::vector<double>({0.525}));
        CHECK(stop.rows == std::vector<double>({0.4, a}));
        CHECK(o.book.empty());
    }
    // A list's lots are summed in the order of the book, whatever order the list
    // is given in. The book is {0.5, 0.125, 0.075} and the list names the last
    // lot, then the middle one. 0.125 ends at the middle lot and closes it whole.
    // 0.075 ends at none.
    {
        const double last = 0.075;
        CHECK(!no::quantity_on_grid(last, 0.1));
        Script s;
        s[0] = [](ScriptHost& h) { h.put("open-0.5", script_request(no::Transact{0.5})); };
        s[2] = [](ScriptHost& h) {
            h.put("middle", script_request(no::Transact{0.1}));
            h.put("last", script_request(no::Transact{0.1}));
        };
        s[4] = [a, last](ScriptHost& h) {
            h.seed(1, a);
            h.seed(2, last);
        };
        s[6] = [a, last](ScriptHost& h) {
            const auto close = [&h](const char* label, double units) {
                auto request = script_request(no::Reduce{no::ExplicitUnits{units}});
                request.owner = no::BindOpenings{{h.handles["last"], h.handles["middle"]}, h.cycle()};
                h.put(label, request);
            };
            close("ends-at-none", last);
            close("ends-at-middle", a);
        };
        const auto o = run_script("grid-list-boundary", s, 0.1, flat_bars(10));
        const auto refusal = o.submits.find("ends-at-none");
        CHECK(o.submits.size() == 1 && refusal != o.submits.end()
              && refusal->second == static_cast<int>(no::RequestRejectReason::OffGrid));
        const auto& close = terminal_of(o, "ends-at-middle");
        CHECK(close.kind == 1);
        CHECK(close.closed == std::vector<double>({a}) && close.rows == std::vector<double>({a}));
        CHECK(o.book == std::vector<double>({0.5, last}));
    }
    // These balances lie between grid steps. Next to a sibling's claim, a
    // share of one and a share just below one ask for the same steps.
    const double below_one = std::nextafter(1.0, 0.0);
    const auto fraction = [](double f, no::ScopeClaim claim) {
        return script_request(no::Reduce{no::ScopeFraction{f, claim}});
    };
    const auto floored_like = [&](const char* name, double sibling,
                                  std::function<void(ScriptHost&, double)> place) {
        const auto script_for = [&](double f) {
            auto s = dust_book_script();
            if (sibling > 0.0) {
                s[6] = [sibling, place, f](ScriptHost& h) {
                    auto resting = script_request(no::Reduce{no::ExplicitUnits{sibling}});
                    resting.trigger = no::Limit{150.0};
                    h.put("sibling", resting);
                    place(h, f);
                };
            } else {
                s[6] = [place, f](ScriptHost& h) { place(h, f); };
            }
            return s;
        };
        const auto one = run_script(name, script_for(1.0), 0.1, flat_bars(24));
        const auto floored = run_script((std::string(name) + "-control").c_str(),
                                        script_for(below_one), 0.1, flat_bars(24));
        scenario = name;
        CHECK(one.submits == floored.submits);
        CHECK(one.terminals.count("fraction") == 1 && floored.terminals.count("fraction") == 1);
        CHECK(terminal_of(one, "fraction") == terminal_of(floored, "fraction"));
        CHECK(one.book == floored.book);
        return one;
    };
    {
        const auto o = floored_like("grid-fraction-net", 0.3, [&](ScriptHost& h, double f) {
            h.put("fraction", fraction(f, no::ScopeClaim::NetOfSiblings));
        });
        const auto& t = terminal_of(o, "fraction");
        CHECK(t.kind == 1 && t.closed.size() == 1);
        CHECK(!t.closed.empty() && no::quantity_on_grid(t.closed[0], 0.1));
    }
    {
        const auto o = floored_like("grid-fraction-net-dust", 0.6, [&](ScriptHost& h, double f) {
            h.put("fraction", fraction(f, no::ScopeClaim::NetOfSiblings));
        });
        const auto& t = terminal_of(o, "fraction");
        // The sibling leaves 0.025, less than one step, and a share net of
        // its siblings takes nothing they claim.
        CHECK(t.kind == 2
              && t.reason == static_cast<unsigned>(no::MatchRejectReason::TermsUnresolved));
        CHECK(t.closed.empty() && t.rows.empty());
        CHECK(o.book == std::vector<double>({0.5, a}));
    }
    {
        // A sibling claiming the entire book leaves no positive share to size.
        const auto o = floored_like("grid-fraction-net-empty", u, [&](ScriptHost& h, double f) {
            h.put("fraction", fraction(f, no::ScopeClaim::NetOfSiblings));
        });
        CHECK(o.submits.empty());
        const auto& t = terminal_of(o, "fraction");
        CHECK(t.kind == 2
              && t.reason == static_cast<unsigned>(no::MatchRejectReason::TermsUnresolved));
        CHECK(t.closed.empty() && t.rows.empty());
        CHECK(o.book == std::vector<double>({0.5, a}));
    }
    // The limit sale fills first and its cut waits for the share's size, so a
    // share of one is rounded like a share just below one.
    floored_like("grid-fraction-oca-pending", 0.0, [&](ScriptHost& h, double f) {
        auto take = script_request(no::Reduce{no::ExplicitUnits{0.3}});
        take.group = no::Member{9, 1, no::GroupEffect::Reduce};
        take.trigger = no::Limit{kPrice};
        h.put("take", take);
        auto all = fraction(f, no::ScopeClaim::Gross);
        all.group = no::Member{9, 2, no::GroupEffect::Reduce};
        all.trigger = no::Limit{kPrice};
        h.put("fraction", all);
    });
    // The same at market.
    // expectation corrected: a share of one closed the rest of the book whole
    // -> it is rounded like the share just below one, because the cut of the
    // first sale waits for its size here too.
    floored_like("grid-fraction-market-group", 0.0, [&](ScriptHost& h, double f) {
        auto take = script_request(no::Reduce{no::ExplicitUnits{0.3}});
        take.group = no::Member{9, 1, no::GroupEffect::Reduce};
        h.put("take", take);
        auto all = fraction(f, no::ScopeClaim::Gross);
        all.group = no::Member{9, 2, no::GroupEffect::Reduce};
        h.put("fraction", all);
    });
}

}  // namespace

int main() {
    refusal_cases();
    grid_cases();
    scripted_grid_cases();
    std::printf("test_native_unrepresentable_refusal: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
