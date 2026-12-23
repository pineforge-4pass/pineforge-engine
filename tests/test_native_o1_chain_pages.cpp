// The paged contract for the prior adjustment ids a
// resolution spent.
//
// A request whose units are deferred collects the group fills deducted into it
// as a chain of receipts, and the event that resolves it (TermsResolvedEvent
// for a host-sized request) listed every prior id in a vector: O(chain length)
// in the retained event. Now a chain of up to kInlineAdjustmentIds links is
// listed in the event exactly as before, and a longer one is kept in an
// external list that visit_prior_adjustments reads back in fixed pages, in
// chain order, with the same exact pending total.
//
// The fixtures reach both populations (a chain inside the inline bound and one
// past it), and assert: the id list, its order and count, the exact total and
// deduction, the surviving request's state, that a visitor can stop, and that
// a resolution whose external list cannot be written leaves the chain whole
// for the next attempt.
//
// Against the previous epoch this TU does not compile: the paged contract
// (visit_prior_adjustments, prior_adjustment_count, kInlineAdjustmentIds) is
// what the lane adds; the bytes it saves are measured by
// test_native_o1_request_journal.cpp, which compiles against both.
#include <pineforge/native_order.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

namespace no = pineforge::native_order;
namespace ex = pineforge::execution;

namespace {
int failures = 0;
int checks = 0;
#define CHECK(x)                                                                    \
    do {                                                                            \
        ++checks;                                                                   \
        if (!(x)) {                                                                 \
            ++failures;                                                             \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);            \
        }                                                                           \
    } while (false)
#define REQUIRE(x)                                                                  \
    do {                                                                            \
        ++checks;                                                                   \
        if (!(x)) {                                                                 \
            ++failures;                                                             \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);            \
            throw std::runtime_error(#x);                                           \
        }                                                                           \
    } while (false)

no::EvaluationContext point(std::uint64_t ordinal) {
    no::EvaluationContext context;
    context.cursor.point.ordinal = ordinal;
    context.cursor.point.effective_time_ms = 1000;
    context.driver_class = no::DriverEligibilityClass::ObservedPrint;
    return context;
}

no::TermsResolvedInput terms(double price, std::optional<double> units) {
    no::TermsResolvedInput input;
    input.price_kind = no::NativeCandidatePriceKind::PointPrice;
    input.raw_price = price;
    input.default_resolved_price = price;
    input.terms.resolved_price = price;
    input.terms.units = units;
    input.terms.shape = no::OpeningShape::Transact;
    return input;
}

no::ExecutionProposal proposal_at(const no::EvaluationContext& context, no::ExecutionPlan plan,
                                  double closed, double opened) {
    no::ExecutionProposal proposal;
    proposal.cursor = context.cursor;
    proposal.raw_price = 100.0;
    proposal.resolved_price = 100.0;
    proposal.physical_action = std::move(plan);
    proposal.scope = ex::Book{};
    proposal.pre_fill = no::PositionFlat{};
    proposal.inspected_closed_units = closed;
    proposal.inspected_opened_units = opened;
    proposal.inspected_current_ticket = 3.0;
    return proposal;
}

// The commands the fixtures drive one order core with, each the way the
// consumer (and the terms-core suite) issues it.
struct Fixture {
    no::RunIdentity run{"o1-e2-chain-pages", 1};
    no::WorkingRequestCore core{run};
    std::uint64_t incarnation = 1;
    std::uint64_t ordinal = 1;

    no::SubmitResult submit(no::Request request) {
        no::CommandContext context;
        context.decision_time_ms = 1000;
        const auto made = core.apply_submit(request, context, incarnation, ordinal);
        ordinal += made.events.count;
        if (made.result.status == no::SubmitStatus::Accepted) {
            REQUIRE(made.result.handle.has_value());
            incarnation = made.result.handle->incarnation + 1;
        }
        return made.result;
    }

    void install(const no::Preparation<no::Installed>& step) {
        REQUIRE(std::holds_alternative<no::Installed>(step));
        ordinal += std::get<no::Installed>(step).events.count;
    }

    no::ExecutionAppliedEvent apply(const no::RequestHandle& target,
                                    const no::ExecutionProposal& proposal) {
        no::CommittedExecutionFacts facts;
        facts.result.status = ex::Status::Applied;
        facts.result.closed_units = proposal.inspected_closed_units;
        facts.result.opened_units = proposal.inspected_opened_units;
        facts.result.current_ticket = proposal.inspected_current_ticket;
        facts.result.first_trade_index = 7;
        facts.result.closed_trade_count = proposal.inspected_closed_units == 0.0 ? 0 : 1;
        facts.cycle_before = 1;
        facts.cycle_after = 2;
        const auto installed = core.apply_execution(target, proposal, facts, ordinal);
        REQUIRE(std::holds_alternative<no::Installed>(installed));
        ordinal += std::get<no::Installed>(installed).events.count;
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(core.history().back()));
        return std::get<no::ExecutionAppliedEvent>(core.history().back());
    }

    // One group effect on `recipient`.
    void effect(const no::EventId& cause, const no::RequestHandle& recipient) {
        install(core.apply_group_effect(cause, recipient, ordinal));
    }
};

// The book counts units of 0.00000001 (docs/pages/native-engine.md), and so
// does a chain: 0.1, 0.2 and 0.3 are 10,000,000, 20,000,000 and 30,000,000.
struct Cuts {
    std::int64_t count = 0;
    void add(std::size_t i) { count += static_cast<std::int64_t>(i % 3 + 1) * 10'000'000; }
    // expectation corrected: a running binary sum -> the count times 1e-8, because
    // a sum of binary fractions drifts away from the sizes that the book trades.
    double total() const { return static_cast<double>(count) * 1e-8; }
    // What is left of 1,000,000 units, counted the same way.
    double left() const { return static_cast<double>(100'000'000'000'000 - count) * 1e-8; }
};

// The chain: `population` group fills deducted into one request whose units
// are deferred -- a host-sized open (resolved by terms) -- in commit order.
struct Chain {
    Fixture f;
    no::RequestHandle target{};
    std::vector<std::uint64_t> links;     // ordinal of each deferred receipt, chain order
    Cuts cuts;
    no::EvaluationContext target_context;

    explicit Chain(std::size_t population) {
        no::Request deferred{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "deferred", ""};
        deferred.trigger = no::Limit{100};
        deferred.group = no::Member{44, 2, no::GroupEffect::Reduce};
        const auto placed = f.submit(deferred);
        REQUIRE(placed.handle.has_value());
        target = *placed.handle;
        links.reserve(population);
        for (std::size_t i = 0; i != population; ++i) {
            const double delta = (i % 3 == 0 ? 0.1 : i % 3 == 1 ? 0.2 : 0.3);
            no::Request source{no::Transact{delta}, "source", ""};
            source.trigger = no::Limit{100};
            source.group = no::Member{44, 1, no::GroupEffect::Reduce};
            const auto submitted = f.submit(source);
            REQUIRE(submitted.handle.has_value());
            const auto applied = f.apply(
                    *submitted.handle,
                    proposal_at(point(f.ordinal), no::ExecutionPlan{no::Transact{delta}}, 0.0, delta));
            f.effect(no::EventId{f.run, applied.ordinal}, target);
            links.push_back(f.core.last_ordinal());
            cuts.add(i);
        }
        target_context = point(f.ordinal);
        const no::LiveRequest* live = f.core.find_live(target);
        REQUIRE(live != nullptr);
        REQUIRE(std::get<no::PendingDeferred>(live->pending).count == population);
        REQUIRE(std::holds_alternative<no::RemainingDeferred>(live->remaining));
    }
};

// The ids the paged contract answers for one resolution event.
std::vector<std::uint64_t> visited_ids(const no::WorkingRequestCore& core,
                                       const no::EventId& resolution) {
    std::vector<std::uint64_t> ids;
    std::size_t foreign = 0;
    const bool known = core.visit_prior_adjustments(resolution, [&](const no::EventId& id) {
        if (!(id.run == core.identity())) ++foreign;
        ids.push_back(id.ordinal);
        return true;
    });
    CHECK(known);
    CHECK(foreign == 0);
    return ids;
}

// What a resolution event must answer, whatever its chain length.
void check_resolution(const no::WorkingRequestCore& core, const no::EventId& resolution,
                      const std::vector<std::uint64_t>& links,
                      const std::vector<no::EventId>& inline_ids) {
    const bool inline_chain = links.size() <= no::WorkingRequestCore::kInlineAdjustmentIds;
    CHECK(inline_ids.empty() == !inline_chain);        // a long chain is not copied into the event
    if (inline_chain) {
        REQUIRE(inline_ids.size() == links.size());
        for (std::size_t i = 0; i != links.size(); ++i) CHECK(inline_ids[i].ordinal == links[i]);
    }
    CHECK(core.prior_adjustment_count(resolution) == links.size());
    CHECK(visited_ids(core, resolution) == links);       // exact ids, exact chain order
    // The visitor stops when it says so.
    std::size_t seen = 0;
    const bool stopped = core.visit_prior_adjustments(resolution, [&](const no::EventId&) {
        return ++seen < 3;
    });
    CHECK(stopped);
    CHECK(seen == std::min<std::size_t>(3, links.size()));
}

// A resolution event is the only kind that answers.
void check_non_resolutions(const no::WorkingRequestCore& core) {
    const std::uint64_t first_ordinal = std::visit(
            [](const auto& payload) { return payload.ordinal; },
            core.history_at(core.history_base()));
    const no::EventId first{core.identity(), first_ordinal};
    const bool first_known = core.visit_prior_adjustments(
            first, [](const no::EventId&) { return true; });
    CHECK(!first_known);
    CHECK(core.prior_adjustment_count(first) == 0);
    const no::EventId unknown{core.identity(), std::uint64_t{1} << 40};
    const bool unknown_known = core.visit_prior_adjustments(
            unknown, [](const no::EventId&) { return true; });
    CHECK(!unknown_known);
    CHECK(core.prior_adjustment_count(unknown) == 0);
}

// Resolution by terms: a host-sized request takes its units.
void terms_resolution(std::size_t population) {
    Chain c(population);
    constexpr double kUnits = 1000000.0;
    const std::size_t before_end = c.f.core.history_end();
    {
        const no::LiveRequest* live = c.f.core.find_live(c.target);
        REQUIRE(live != nullptr);
        CHECK(std::get<no::PendingDeferred>(live->pending).count == population);
        CHECK(std::get<no::PendingDeferred>(live->pending).total == c.cuts.total());
    }
    c.f.install(c.f.core.apply_terms(c.target, c.target_context, terms(100.0, kUnits),
                                     c.f.ordinal));
    const auto* receipt = std::get_if<no::TermsResolvedEvent>(&c.f.core.history_at(before_end));
    REQUIRE(receipt != nullptr);
    CHECK(receipt->pending_total == c.cuts.total());
    CHECK(receipt->effective_deduction == c.cuts.total());
    check_resolution(c.f.core, no::EventId{c.f.run, receipt->ordinal}, c.links,
                     receipt->prior_adjustment_ids);
    const no::LiveRequest* live = c.f.core.find_live(c.target);
    REQUIRE(live != nullptr);
    CHECK(std::holds_alternative<no::PendingNone>(live->pending));
    REQUIRE(std::holds_alternative<no::RemainingUnits>(live->remaining));
    CHECK(std::get<no::RemainingUnits>(live->remaining).q == c.cuts.left());
    check_non_resolutions(c.f.core);
}

// An external list that cannot be written fails the resolution before anything
// is committed: the chain, the journal and the keys are as they were, and the
// same resolution succeeds once the scratch directory is back.
struct TempDirectory {
    std::string saved;
    bool had = false;
    explicit TempDirectory(const char* value) {
        const char* old = std::getenv("TMPDIR");
        had = old != nullptr;
        if (had) saved = old;
        ::setenv("TMPDIR", value, 1);
    }
    ~TempDirectory() {
        if (had) ::setenv("TMPDIR", saved.c_str(), 1);
        else ::unsetenv("TMPDIR");
    }
};

void unwritable_list_fails_before_commit() {
    const std::size_t population = no::WorkingRequestCore::kInlineAdjustmentIds + 44;
    Chain c(population);
    constexpr double kUnits = 1000000.0;
    const std::size_t before_end = c.f.core.history_end();
    const std::size_t keys_before = c.f.core.group_effect_receipt_count();
    const std::uint64_t ordinal_before = c.f.ordinal;
    bool refused = false;
    {
        const TempDirectory broken("/pineforge-o1e2-no-such-directory");
        try {
            (void) c.f.core.apply_terms(c.target, c.target_context, terms(100.0, kUnits),
                                        c.f.ordinal);
        } catch (const std::system_error&) {
            refused = true;
        }
    }
    CHECK(refused);                                     // the scratch failure surfaced
    CHECK(c.f.core.history_end() == before_end);        // no partial journal row
    CHECK(c.f.core.group_effect_receipt_count() == keys_before);
    CHECK(c.f.ordinal == ordinal_before);
    const no::LiveRequest* live = c.f.core.find_live(c.target);
    REQUIRE(live != nullptr);
    CHECK(std::get<no::PendingDeferred>(live->pending).count == population);   // no lost link
    CHECK(std::get<no::PendingDeferred>(live->pending).total == c.cuts.total());
    // The same command, once the directory is back.
    c.f.install(c.f.core.apply_terms(c.target, c.target_context, terms(100.0, kUnits),
                                     c.f.ordinal));
    const auto* receipt = std::get_if<no::TermsResolvedEvent>(&c.f.core.history_at(before_end));
    REQUIRE(receipt != nullptr);
    CHECK(visited_ids(c.f.core, no::EventId{c.f.run, receipt->ordinal}) == c.links);
    CHECK(receipt->pending_total == c.cuts.total());
}
}  // namespace

int main() {
    try {
        // Inside the inline bound, at it, and past it; and a chain long
        // enough that the journal it pins has spilled pages, so the ids
        // are read back across the external list and the external pages.
        for (const std::size_t population : {std::size_t{1}, std::size_t{2}, std::size_t{48},
                                             no::WorkingRequestCore::kInlineAdjustmentIds,
                                             no::WorkingRequestCore::kInlineAdjustmentIds + 1,
                                             std::size_t{700}, std::size_t{6000}}) {
            terms_resolution(population);
        }
        unwritable_list_fails_before_commit();
    } catch (const std::exception& error) {
        ++failures;
        std::fprintf(stderr, "o1-e2 chain-pages fixtures: %s\n", error.what());
    }
    std::printf("test_native_o1_chain_pages: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
