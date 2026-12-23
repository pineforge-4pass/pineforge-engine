// Uses only the base public API: overlay this file on the frozen base and
// execute it BEFORE applying the implementation. The optional receipt-vector
// allocation used to throw bad_alloc; the one-record fallback must complete
// the identical group adjustment.
#include "global_allocation_replacement.hpp"
#include <pineforge/native_order.hpp>

#include <cstdio>
#include <stdexcept>
#include <utility>
#include <variant>

namespace {
namespace no = pineforge::native_order;
namespace ex = pineforge::execution;

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void allocation_bypass() {
    // SessionKey is already interned before the fault; copying it cannot
    // allocate. The short request text also needs no heap on supported hosts.
    // The cause's copy shares its immutable definition.
    const no::RunIdentity run{"t", 1};
    no::WorkingRequestCore core(run);
    core.reserve(32); // reserve the one journal chunk before the fault
    std::uint64_t incarnation = 1;
    std::uint64_t ordinal = 1;
    const auto submit = [&](no::Request request) {
        const auto made = core.apply_submit(request, {}, incarnation, ordinal);
        require(made.result.handle.has_value(), "test request accepted");
        ordinal += made.events.count;
        incarnation = made.result.handle->incarnation + 1;
        return *made.result.handle;
    };
    no::Request deferred{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "d", ""};
    // Keep the recipient below the fill.
    deferred.trigger = no::Limit{90.0};
    deferred.group = no::Member{44, 2, no::GroupEffect::Reduce};
    const auto target = submit(deferred);
    no::Request request{no::Transact{0.25}, "s", ""};
    request.trigger = no::Limit{100.0};
    request.group = no::Member{44, 1, no::GroupEffect::Reduce};
    const auto source = submit(request);
    no::ExecutionProposal proposal;
    proposal.cursor.point.ordinal = ordinal;
    proposal.cursor.point.effective_time_ms = 1000;
    proposal.raw_price = proposal.resolved_price = 100.0;
    proposal.physical_action = no::Transact{0.25};
    proposal.scope = ex::Book{};
    proposal.pre_fill = no::PositionFlat{};
    proposal.inspected_opened_units = 0.25;
    proposal.inspected_current_ticket = 3.0;
    no::CommittedExecutionFacts facts;
    facts.result.status = ex::Status::Applied;
    facts.result.opened_units = 0.25;
    facts.result.current_ticket = 3.0;
    facts.cycle_before = 1;
    facts.cycle_after = 2;
    const auto installed = core.apply_execution(source, proposal, facts, ordinal);
    require(std::holds_alternative<no::Installed>(installed), "install source execution");
    ordinal += std::get<no::Installed>(installed).events.count;
    const no::EventId cause{run, std::get<no::ExecutionAppliedEvent>(core.history().back()).ordinal};
    const auto before = core.history_end();
    const auto refused = global_allocation::refused;
    // ensure_receipt_store first allocates its mandatory owner, then its
    // optional tail. Nothing is allocated before them.
    global_allocation::fail_after = 1;
    const auto effect = [&] {
        try {
            return core.apply_group_effect(cause, target, ordinal);
        } catch (const std::bad_alloc&) {
            global_allocation::fail_after = std::numeric_limits<std::size_t>::max();
            throw std::runtime_error("optional receipt tail allocation must bypass");
        }
    }();
    global_allocation::fail_after = std::numeric_limits<std::size_t>::max();
    require(global_allocation::refused == refused + 1, "the real tail allocation was refused once");
    require(std::holds_alternative<no::Installed>(effect), "allocation bypass installs group effect");
    ordinal += std::get<no::Installed>(effect).events.count;
    const auto& event = std::get<no::DeferredGroupAdjustmentEvent>(core.history_at(before));
    const auto& pending = std::get<no::PendingDeferred>(core.find_live(target)->pending);
    require(event.deferred_delta == 0.25 && pending.total == 0.25 && pending.count == 1,
            "allocation bypass preserves exact group arithmetic");
    require(core.group_effect_receipt_count() == 1, "allocation bypass retains the receipt");
    const auto receipt = core.group_effect_receipt(0);
    require(receipt.cause == cause && receipt.recipient == target
                && receipt.effect == no::GroupEffect::Reduce
                && receipt.outcome_ordinal == event.ordinal,
            "allocation bypass preserves the complete receipt identity");
}
} // namespace

int main() {
    try {
        allocation_bypass();
        std::puts("native tail allocation bypass passed");
        return 0;
    } catch (const std::exception& error) {
        global_allocation::fail_after = std::numeric_limits<std::size_t>::max();
        std::fprintf(stderr, "native tail allocation bypass: %s\n", error.what());
        return 1;
    }
}
