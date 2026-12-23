// The order journal kept in a CommandScratchStore (docs/scratch-store.md, stages
// 2.1 and 2.3): its records, windows, digests, readback and backing. Decode into
// an owning event is a diagnostic oracle only, never the production reader.
//
// Define PINEFORGE_O1S3_CLAUSE=1..6 to compile just one clause body, in the
// order of the case table at the end. Zero selects all six. There is no
// skipped-case success.
//
// Oracle vectors/strings and test_memory's provisioned backing are test
// infrastructure. They are prepared outside a measured interval and are never
// adopted by a consumer. Shared definitions, their control blocks, unused
// container capacity and transient allocations made INSIDE that interval are
// all counted by the real global replacements.
// W is already in that heap census and is never added a second time. Backing
// extent is reported separately; it is NOT physical-memory evidence for B_p.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/scratch_store.hpp>
#include <pineforge/native_order.hpp>
#include "../src/native_execution_consumer.hpp"
#include "../src/source/pine_command_scratch_production.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include <unistd.h>

#ifndef PINEFORGE_O1S3_CLAUSE
#define PINEFORGE_O1S3_CLAUSE 0
#endif

namespace {
namespace no = pineforge::native_order;
namespace pd = pineforge::detail;
using pd::ScratchBuffer;
using pd::ScratchBytes;
using pd::ScratchStatus;
using pd::CommandScratchStore;
using Bytes = std::vector<std::byte>;
constexpr std::uint64_t seed = 1469598103934665603ULL;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void status_is(ScratchStatus actual, ScratchStatus expected, const char* message) {
    if (actual != expected) {
        std::fprintf(stderr, "%s: got %u, expected %u\n", message,
                     static_cast<unsigned>(actual), static_cast<unsigned>(expected));
        throw std::runtime_error(message);
    }
}

std::uint64_t bits(double value) {
    std::uint64_t result = 0;
    std::memcpy(&result, &value, sizeof result);
    return result;
}
double binary64(std::uint64_t value) {
    double result = 0;
    std::memcpy(&result, &value, sizeof result);
    return result;
}
std::string text(std::size_t length, unsigned salt) {
    std::string result(length, '\0');
    for (std::size_t i = 0; i < length; ++i)
        result[i] = static_cast<char>((i * 37 + salt * 19) & 255);
    return result; // Includes NULs; the final byte need not be a terminator.
}
ScratchBytes view(const Bytes& bytes) { return {bytes.data(), bytes.size()}; }

// Test-written storage model. No production encoder, reflection, hash, object
// representation, padding, intern address or shared_ptr control block is used.
struct Wire {
    Bytes bytes;
    void u(std::uint64_t value) {
        for (unsigned i = 0; i != 8; ++i)
            bytes.push_back(static_cast<std::byte>((value >> (8 * i)) & 255));
    }
    void add(bool value) { bytes.push_back(value ? std::byte{1} : std::byte{0}); }
    template<class T, std::enable_if_t<std::is_integral_v<T>
                                     && !std::is_same_v<T, bool>, int> = 0>
    void add(T value) { u(static_cast<std::uint64_t>(value)); }
    template<class T, std::enable_if_t<std::is_enum_v<T>, int> = 0>
    void add(T value) { add(static_cast<std::underlying_type_t<T>>(value)); }
    void add(double value) { u(bits(value)); }
    void add(const std::string& value) {
        u(value.size());
        for (const unsigned char byte : value) bytes.push_back(static_cast<std::byte>(byte));
    }
    void add(const no::SessionKey& value) { add(value.string()); }
    template<class... T> void fields(const T&... values) { (add(values), ...); }
    template<class T> void add(const std::optional<T>& value) {
        add(value.has_value());
        if (value) add(*value);
    }
    template<class T> void add(const std::shared_ptr<T>& value) {
        add(static_cast<bool>(value));
        if (value) add(*value);
    }
    template<class T> void add(const std::vector<T>& values) {
        u(values.size());
        for (const auto& value : values) add(value);
    }
    template<class... T> void add(const std::variant<T...>& value) {
        u(value.index());
        std::visit([&](const auto& active) { add(active); }, value);
    }

#define EMPTY(T) void add(const T&) {}
#define VALUE(T, ...) void add(const T& x) { fields(__VA_ARGS__); }
    EMPTY(no::Flatten)
    EMPTY(no::OwnerOpenedUnits)
    EMPTY(no::Market)
    EMPTY(no::Absolute)
    EMPTY(no::ImmediateRemaining)
    EMPTY(no::Independent)
    EMPTY(no::NoGroup)
    EMPTY(no::RemainingUnbound)
    EMPTY(no::RemainingFlattenAll)
    EMPTY(no::RemainingDeferred)
    EMPTY(no::NoTarget)
    EMPTY(no::RemainingProjectionUnbound)
    EMPTY(no::RemainingProjectionFlattenAll)
    EMPTY(no::RemainingProjectionDeferred)
    EMPTY(no::RemainingProjectionNoTarget)
    EMPTY(no::BookTransaction)
    EMPTY(no::UnboundBookClose)
    EMPTY(no::MarketReady)
    EMPTY(no::LimitReady)
    EMPTY(no::StopIdle)
    EMPTY(no::StopActive)
    EMPTY(no::StopLimitPending)
    EMPTY(no::StopLimitLive)
    EMPTY(no::TrailWaitArm)
    EMPTY(no::AllowanceUnset)
    EMPTY(no::PendingNone)
    EMPTY(no::PositionFlat)
    EMPTY(pineforge::execution::Book)
    VALUE(no::RunIdentity, x.session_key, x.run_number)
    VALUE(no::RequestHandle, x.run, x.incarnation)
    VALUE(no::EventId, x.run, x.ordinal)
    VALUE(no::Birth, x.acceptance_ordinal, x.decision_time_lower_bound)
    VALUE(no::CohortHandle, x.value)
    VALUE(no::Transact, x.signed_units, x.roundoff)
    VALUE(no::ReverseTo, x.signed_units)
    VALUE(no::HostSized, x.kind, x.side)
    VALUE(no::CashValue, x.cash)
    VALUE(no::EquityFraction, x.fraction)
    VALUE(no::Sized, x.side, x.basis, x.time, x.price, x.grid_policy, x.reserve_percent_fee)
    VALUE(no::ExplicitUnits, x.units)
    VALUE(no::ScopeFraction, x.fraction, x.claim, x.basis)
    VALUE(no::Reduce, x.size)
    VALUE(no::Limit, x.price, x.fill_through, x.ignore_penetration)
    VALUE(no::Stop, x.price)
    VALUE(no::StopLimit, x.stop, x.limit)
    VALUE(no::TrailTicks, x.ticks)
    VALUE(no::Trail, x.offset, x.arm_price, x.ticks, x.best_seed)
    VALUE(no::FromOwnerFill, x.offset, x.ticks, x.rounding)
    VALUE(no::WaitForApplied, x.parent, x.visibility, x.first_match, x.scope)
    VALUE(no::BindOpening, x.opening, x.cycle)
    VALUE(no::BindOpenings, x.openings, x.cycle, x.external_openings)
    VALUE(no::BindCohort, x.cohort)
    VALUE(no::Member, x.group, x.cohort, x.effect)
    VALUE(no::Request, x.intent, x.label, x.comment, x.trigger, x.capacity,
          x.owner, x.group, x.anchor, x.fill_priority.open, x.fill_priority.path)
    VALUE(pineforge::NativeCoordinate, x.ordinal, x.interval_index, x.input_interval_index,
          x.open_ms, x.eligible_open_ms, x.last_traded_close_ms, x.next_period_open_ms,
          x.next_input_open_ms, x.effective_time_ms, x.source_price_time_ms,
          x.provenance, x.path_phase, x.completion)
    VALUE(no::MatchCursor, x.point, x.t)
    VALUE(no::RemainingUnits, x.q, x.roundoff)
    VALUE(no::RemainingProjectionUnits, x.q, x.roundoff)
    VALUE(no::Wait, x.parent)
    VALUE(no::ArmedTransaction, x.parent, x.cause, x.cause_cursor)
    VALUE(no::BookClose, x.cycle, x.side, x.binding_event, x.binding_cursor)
    VALUE(no::EnrollmentFromCommand, x.accepted)
    VALUE(no::EnrollmentFromApplied, x.cause, x.cursor)
    VALUE(no::OpeningClose, x.opening, x.cycle, x.side, x.enrollment)
    VALUE(no::OpeningsClose, x.openings, x.cycle, x.side, x.enrollment, x.external_openings)
    VALUE(no::CohortClose, x.cohort)
    VALUE(no::SelectedExposure, x.cycle, x.incarnations)
    VALUE(pineforge::execution::OpeningExposure, x.incarnation, x.cycle)
    VALUE(no::TrailTrack, x.best, x.activation_ordinal)
    VALUE(no::TrailActive, x.best_at_trigger, x.activation_ordinal)
    VALUE(no::AllowanceUnits, x.point_ordinal, x.initial, x.left)
    VALUE(no::AllowanceAllScope, x.point_ordinal)
    VALUE(no::AllowanceDeferred, x.point_ordinal)
    VALUE(no::PendingDeferred, x.total, x.count, x.tail_receipt)
    VALUE(no::PositionNonflat, x.cycle, x.side)
    VALUE(no::RequestDefinition, x.handle, x.request, x.birth, x.predecessor,
          x.origin, x.root, x.priority, x.kept_binding)
    VALUE(no::ExecutionTerms, x.resolved_price, x.units, x.shape, x.grid_policy)
    VALUE(no::TermsResolvedInput, x.price_kind, x.shared_cursor_collision, x.raw_price,
          x.default_resolved_price, x.terms)
    VALUE(no::AcceptedEvent, x.ordinal, x.definition, x.surface)
    VALUE(no::RejectedEvent, x.ordinal, x.request, x.reason, x.surface,
          x.decision_bar_index, x.decision_time_ms)
    VALUE(no::ReplacedEvent, x.ordinal, x.predecessor_definition, x.successor_definition, x.surface)
    VALUE(no::ReplaceRejectedEvent, x.ordinal, x.live_definition, x.attempted, x.reason, x.surface,
          x.decision_bar_index, x.decision_time_ms)
    VALUE(no::CancelledEvent, x.ordinal, x.definition, x.reason, x.cause,
          x.prior_authority, x.unexecuted, x.pending, x.decision_bar_index, x.decision_time_ms)
    VALUE(no::NotWorkingEvent, x.ordinal, x.target, x.attempted, x.surface)
    VALUE(no::InvalidHandleEvent, x.ordinal, x.target, x.attempted, x.surface)
    VALUE(no::NoEffectEvent, x.ordinal, x.definition, x.remaining, x.authority, x.cursor)
    VALUE(no::MatchRejectedEvent, x.ordinal, x.reason, x.definition, x.remaining,
          x.authority, x.cursor, x.attempted_terms)
    VALUE(no::ExecutionAppliedEvent, x.ordinal, x.definition, x.raw_price, x.resolved_price,
          x.current_ticket, x.first_trade_index, x.closed_trade_count, x.opened_lot_incarnation,
          x.closed_units, x.opened_units, x.filled_working, x.remaining_before, x.remaining_after,
          x.allowance_before, x.allowance_after, x.terminal, x.terminal_reason, x.cycle_before,
          x.cycle_after, x.scope, x.cursor)
    VALUE(no::CloseBoundEvent, x.ordinal, x.definition, x.cycle, x.side, x.cursor, x.before, x.after)
    VALUE(no::ActivatedEvent, x.ordinal, x.definition, x.kind, x.before, x.after,
          x.reached_price, x.cursor)
    VALUE(no::ReservationReducedEvent, x.ordinal, x.definition, x.cause, x.recipient,
          x.effect, x.requested_delta, x.actual_deduction, x.before, x.after)
    VALUE(no::DeferredGroupAdjustmentEvent, x.ordinal, x.definition, x.cause, x.recipient,
          x.effect, x.deferred_delta, x.pending_before, x.pending_after, x.previous_pending_receipt)
    VALUE(no::QuantityBoundEvent, x.ordinal, x.definition, x.source, x.source_units,
          x.prior_adjustment_ids, x.pending_total, x.effective_deduction, x.remaining)
    VALUE(no::ArmedEvent, x.ordinal, x.definition, x.before, x.after,
          x.enrollment, x.quantity_resolution)
    VALUE(no::TermsResolvedEvent, x.ordinal, x.definition, x.cursor, x.input,
          x.prior_adjustment_ids, x.pending_total, x.effective_deduction,
          x.remaining_before, x.remaining_after, x.allowance_after)
    VALUE(no::MarginCallEvent, x.ordinal, x.definition, x.applied, x.cursor, x.side,
          x.mark, x.equity, x.required, x.liquidation_price, x.units, x.position_before,
          x.position_after, x.id, x.bar_time_ms, x.fill_price, x.ticket)
    VALUE(no::NativeRiskEvent, x.ordinal, x.kind, x.limit, x.observed, x.day_ordinal, x.cursor)
#undef VALUE
#undef EMPTY

    void add(const no::OpeningReadback& openings) {
        u(openings.count());
        for (std::uint64_t i = 0; i != openings.count(); ++i) {
            no::RequestHandle handle;
            status_is(openings.opening_at(i, handle), ScratchStatus::ok, "oracle opening input");
            add(handle);
        }
    }
};
Bytes native_value(const no::CommandEvent& event) {
    Wire result;
    result.add(event);
    return std::move(result.bytes);
}

struct NativeFold {
    std::uint64_t h = seed;
    std::uint64_t count = 0;
    void word(std::uint64_t value) {
        h = (h ^ value) * 0x9e3779b97f4a7c15ULL;
        h ^= h >> 32;
    }
    void s(const std::string& value) {
        word(value.size());
        for (std::size_t at = 0; at < value.size(); at += 8) {
            std::uint64_t packed = 0;
            for (std::size_t i = 0; i != 8 && at + i < value.size(); ++i)
                packed |= std::uint64_t(static_cast<unsigned char>(value[at + i])) << (8 * i);
            word(packed);
        }
    }
    void event(std::uint64_t alternative, std::uint64_t compact_outcome) {
        word(alternative); word(compact_outcome); ++count;
    }
    void handle(const no::RequestHandle& value) {
        s(value.run.session_key.string()); word(0); word(value.incarnation);
    }
    void id(const no::EventId& value) {
        s(value.run.session_key.string()); word(0); word(value.ordinal);
    }
};

// Test-only private-member access, the pattern already used by the window
// tests. These observe existing folds/cursors; they add no production state.
template<class Tag, auto Member> struct Access {
    friend auto access(Tag) { return Member; }
};
#define MEMBER(Tag, Owner, member) \
    struct Tag { friend auto access(Tag); }; \
    template struct Access<Tag, &Owner::member>
MEMBER(NativeCore, pineforge::NativeExecutionConsumer, requests_);
MEMBER(NativeNote, pineforge::NativeExecutionConsumer, note_committed_events);
MEMBER(NativeNoteCohorts, pineforge::NativeExecutionConsumer, note_cohort_receipts);
MEMBER(NativeRetire, pineforge::NativeExecutionConsumer, retire_journal);
MEMBER(NativeSums, no::WorkingRequestCore, event_digest);
MEMBER(NativeGroups, pineforge::NativeExecutionConsumer, group_receipts_);
MEMBER(NativeCohorts, pineforge::NativeExecutionConsumer, cohort_receipts_);
MEMBER(NativeNotifications, pineforge::NativeExecutionConsumer, applied_notifications_);
MEMBER(NativePolicy, pineforge::NativeExecutionConsumer, retention_override_);
MEMBER(NativeLifecycleState, pineforge::NativeExecutionConsumer, state_);
MEMBER(NativeRunningCache, pineforge::NativeExecutionConsumer, cache_running_policy);
#undef MEMBER

void running_consumer(pineforge::NativeExecutionConsumer& consumer, const no::RunIdentity& run) {
    // This is a journal unit fixture, not a host/backtest. Give the existing
    // lifecycle its actual Running alternative and derived policy cache BEFORE
    // calling acknowledge_events: that method correctly ignores idle consumers.
    auto& running = (consumer.*access(NativeLifecycleState{})).emplace<pineforge::NativeRunning>();
    running.spec.identity = run;
    running.spec.event_retention = pineforge::NativeEventRetention::Window;
    (consumer.*access(NativeRunningCache{}))();
    (consumer.*access(NativeCore{})).reset(run);
    require(consumer.running(), "acknowledgement fixture has a real Running lifecycle alternative");
}

// Observer accounting uses fixed counters, not an allocation per operation.
struct Charges {
    explicit Charges(pd::ScratchBackingKind kind = pd::ScratchBackingKind::test_memory)
        : expected_kind(kind) {}
    pd::ScratchBackingKind expected_kind;
    std::uint64_t reads = 0, writes = 0, syncs = 0, bytes = 0, errors = 0;
    std::uint64_t malformed = 0;
    static void charge(void* self, const pd::ScratchIoCharge& value) noexcept {
        auto& c = *static_cast<Charges*>(self);
        c.bytes += value.bytes;
        c.errors += value.status != ScratchStatus::ok;
        c.malformed += value.kind != c.expected_kind;
        if (value.operation == pd::ScratchIoOperation::read_page) ++c.reads;
        else if (value.operation == pd::ScratchIoOperation::write_page) ++c.writes;
        else ++c.syncs;
    }
    pd::ScratchIoObserver observer() { return {this, &charge}; }
};
class FaultBacking final : public pd::ScratchBacking {
public:
    FaultBacking(pd::ScratchBacking& inner, Charges& observer)
        : ScratchBacking(inner.kind(), inner.page_size(), observer.observer()), inner_(inner) {}
    std::uint64_t page_count() const noexcept override { return inner_.page_count(); }
    bool fail_reads = false, fail_writes = false, fail_syncs = false;
    std::uint64_t cap = std::numeric_limits<std::uint64_t>::max();
    mutable std::uint64_t read_calls = 0, read_faults = 0;
    std::uint64_t write_calls = 0, write_faults = 0, sync_calls = 0, sync_faults = 0;
protected:
    ScratchStatus do_read_page(pd::ScratchPageId id, ScratchBuffer out) const noexcept override {
        ++read_calls;
        if (fail_reads) { ++read_faults; return ScratchStatus::io_error; }
        return inner_.read_page(id, out);
    }
    ScratchStatus do_write_page(pd::ScratchPageId id, ScratchBytes in) noexcept override {
        ++write_calls;
        if (fail_writes || id >= cap) { ++write_faults; return ScratchStatus::io_error; }
        return inner_.write_page(id, in);
    }
    ScratchStatus do_sync(pd::ScratchDurability durability) noexcept override {
        ++sync_calls;
        if (fail_syncs) { ++sync_faults; return ScratchStatus::io_error; }
        return inner_.sync(durability);
    }
private:
    pd::ScratchBacking& inner_;
};
std::unique_ptr<pd::ScratchBacking> disk_backing(std::size_t page) {
    // The outer FaultBacking is the one observed boundary, including attempts
    // it refuses before reaching the medium. Avoid double-charging its inner
    // real disk provider; restore any previous thread registration on unwind.
    struct Registration {
        pd::ScratchIoObserver prior =
            pineforge::source::detail::set_command_scratch_io_observer({});
        ~Registration() { pineforge::source::detail::set_command_scratch_io_observer(prior); }
    } registration;
    return pineforge::source::detail::make_command_scratch_backing(page);
}
ScratchStatus numeric_order(void*, const pd::ScratchByteSource& a,
                            const pd::ScratchByteSource& b, int& order) noexcept {
    if (a.size() != 8 || b.size() != 8) return ScratchStatus::programming_error;
    std::array<std::byte, 8> left{}, right{};
    auto status = a.read(0, {left.data(), left.size()});
    if (status != ScratchStatus::ok) return status;
    status = b.read(0, {right.data(), right.size()});
    if (status != ScratchStatus::ok) return status;
    order = 0;
    for (std::size_t i = 8; i-- != 0;)
        if (left[i] != right[i]) {
            order = std::to_integer<unsigned>(left[i]) < std::to_integer<unsigned>(right[i]) ? -1 : 1;
            break;
        }
    return ScratchStatus::ok;
}
struct Rig {
    explicit Rig(std::size_t page_size = 512, bool use_disk = false, Bytes* provision = nullptr)
        : storage(use_disk || provision ? 0 : 32 * 1024 * 1024),
          charges(use_disk ? pd::ScratchBackingKind::disk : pd::ScratchBackingKind::test_memory),
          memory(provision ? ScratchBuffer{provision->data(), provision->size()}
                           : ScratchBuffer{storage.data(), storage.size()}, page_size),
          disk(use_disk ? disk_backing(page_size) : std::unique_ptr<pd::ScratchBacking>{}),
          backing(disk ? *disk : static_cast<pd::ScratchBacking&>(memory), charges), page(page_size) {}
    Bytes storage; // Fixture-only medium capacity, fixed BEFORE the heap census.
    Charges charges;
    pd::FixedMemoryScratchBacking memory;
    std::unique_ptr<pd::ScratchBacking> disk;
    FaultBacking backing;
    std::size_t page;
    pd::ScratchStoreConfig config(pd::ScratchOpenMode mode = pd::ScratchOpenMode::create_empty,
                                  std::size_t slots = 2) const {
        return {slots, page, 1, 1, {0x73336a6f75726e01ULL, nullptr, &numeric_order}, mode};
    }
    void audit(const CommandScratchStore& store) const {
        const auto s = store.stats();
        require(s.page_reads == charges.reads && s.page_writes == charges.writes
                && s.syncs == charges.syncs, "store counters equal every observed attempt");
        require(charges.reads == backing.read_calls && charges.writes == backing.write_calls
                && charges.syncs == backing.sync_calls, "one observer charge per actual attempt");
        require(charges.bytes == (charges.reads + charges.writes) * page,
                "requested page bytes, not logical payload bytes or cumulative extent");
        require(charges.malformed == 0, "observer reports the explicitly chosen real medium");
        require(s.backing_pages == backing.page_count()
                && s.backing_bytes == s.backing_pages * page, "actual backing extent proxy");
    }
};
struct StoreValue final : pd::ScratchByteSource {
    StoreValue(const pd::ScratchReadback& store, pd::ScratchHandle handle, std::uint64_t size)
        : store(store), handle(handle), length(size) {}
    const pd::ScratchReadback& store;
    pd::ScratchHandle handle;
    std::uint64_t length;
    std::uint64_t size() const noexcept override { return length; }
    ScratchStatus read(std::uint64_t offset, ScratchBuffer out) const noexcept override {
        return store.read(handle, pd::ScratchField::value, offset, out);
    }
};
// An arbitrarily long, independently spelled rejected attempt. Only its 56-byte
// prefix and 88-byte suffix exist in memory. The comment is a byte formula,
// so neither the producer nor its oracle owns a maximum-record-sized string.
// expectation corrected (#1186): the record carries decision_bar_index and decision_time_ms.
// The amount carries its roundoff word, and the request ends with its open and
// path fill-point priorities after the anchor.
class LongNativeAttempt final : public pd::ScratchByteSource {
public:
    LongNativeAttempt(std::uint64_t ordinal, std::uint64_t length) : length_(length) {
        require(length <= std::numeric_limits<std::uint64_t>::max() - 144,
                "procedural input length is representable");
        const std::array<std::uint64_t, 7> words{{1, ordinal, 2, bits(-0.0), 0, 0, length}};
        for (std::size_t j = 0; j != words.size(); ++j)
            for (unsigned i = 0; i != 8; ++i)
                prefix_[8 * j + i] = static_cast<std::byte>((words[j] >> (8 * i)) & 255);
    }
    std::uint64_t size() const noexcept override { return 144 + length_; }
    ScratchStatus read(std::uint64_t offset, ScratchBuffer out) const noexcept override {
        if (offset > size() || out.size > size() - offset || (out.size && !out.data))
            return ScratchStatus::programming_error;
        for (std::size_t i = 0; i != out.size; ++i) {
            const auto at = offset + i;
            out.data[i] = at < prefix_.size() ? prefix_[static_cast<std::size_t>(at)]
                : at - prefix_.size() < length_
                    ? static_cast<std::byte>(((at - prefix_.size()) * 37 + 19) & 255)
                    : std::byte{0};
        }
        return ScratchStatus::ok;
    }
private:
    std::array<std::byte, 56> prefix_{};
    std::uint64_t length_;
};
void equals_bytes(const pd::ScratchByteSource& source, const Bytes& model) {
    require(source.size() == model.size(), "encoded logical length agrees with independent model");
    std::array<std::byte, 97> chunk{};
    for (std::size_t at = 0; at < model.size();) {
        const auto n = std::min(chunk.size(), model.size() - at);
        status_is(source.read(at, {chunk.data(), n}), ScratchStatus::ok, "cross-page value read");
        require(std::equal(chunk.begin(), chunk.begin() + n, model.begin() + at),
                "all active payload bytes, including exact zero/NaN bits and ordered arrays");
        at += n;
    }
}
pd::ScratchHandle put(CommandScratchStore& store, std::uint64_t position,
                      const pd::ScratchByteSource& value) {
    std::array<std::byte, 8> key{};
    for (unsigned i = 0; i != 8; ++i)
        key[i] = static_cast<std::byte>((position >> (8 * i)) & 255);
    const pd::ScratchSpanSource key_source({key.data(), key.size()});
    pd::ScratchHandle handle = pd::scratch_no_handle;
    status_is(store.begin(), ScratchStatus::ok, "begin record");
    status_is(store.put(key_source, value, handle), ScratchStatus::ok, "put codec record");
    status_is(store.commit(pd::ScratchDurability::buffered), ScratchStatus::ok, "buffered record commit");
    return handle;
}

std::size_t heap_peak = 0, heap_calls = 0, heap_requested = 0;
void record_bytes(std::size_t size) {
    heap_peak = std::max(heap_peak, global_allocation::live_bytes);
    ++heap_calls;
    heap_requested += size;
}
struct HeapCensus {
    HeapCensus() {
        require(!global_allocation::recording, "heap census windows must not overlap");
        global_allocation::live_bytes = 0;
        heap_peak = heap_calls = heap_requested = 0;
        global_allocation::on_recorded = &record_bytes;
        global_allocation::recording = true;
    }
    ~HeapCensus() {
        global_allocation::on_recorded = nullptr;
        global_allocation::recording = false;
    }
    std::size_t fixed = 0;
    void constructed() {
        fixed = global_allocation::live_bytes;
        heap_peak = std::max(heap_peak, fixed); // Never discard construction's transient peak.
    }
    void flat(const CommandScratchStore& store, std::size_t initial_w, std::size_t fixed_frames) const {
        require(store.stats().resident_bytes == initial_w,
                "the CommandScratchStore's resident workspace stays fixed");
        require(initial_w <= fixed, "W is included once in the measured construction heap");
        require(global_allocation::live_bytes <= fixed + fixed_frames
                && heap_peak <= fixed + fixed_frames,
                "every retained island and every transient fits the fixed byte census");
    }
};

no::Request limit(double quantity = 1, double price = 75) {
    no::Request request{no::Transact{quantity}, "order", "input"};
    request.trigger = no::Limit{price};
    return request;
}
no::DefinitionRef definition(no::RunIdentity run, std::uint64_t incarnation,
                             no::Request request, std::uint64_t ordinal) {
    return std::make_shared<const no::RequestDefinition>(
        no::RequestDefinition{{run, incarnation}, std::move(request), {ordinal, -37},
                              std::nullopt, no::RequestOrigin::Host, std::nullopt, 0, std::nullopt});
}
std::vector<no::CommandEvent> native_examples(const no::RunIdentity& run) {
    no::Request request = limit();
    request.label = text(8209, 3);
    request.comment = text(12307, 5);
    auto before = definition(run, 17, request, 91);
    auto changed = std::make_shared<no::RequestDefinition>(*before);
    changed->request.intent = no::Flatten{};
    changed->request.trigger = no::Trail{0.0, -0.0, no::TrailTicks{3.25}, 102.5};
    changed->request.comment = text(12299, 7);
    changed->predecessor = no::RequestHandle{run, 9};
    changed->root = no::RequestHandle{run, 3};
    changed->priority = 29; // Two definition VALUES, with the SAME kept handle.
    changed->origin = no::RequestOrigin::KernelRisk;
    changed->kept_binding = no::PositionNonflat{-91, no::Side::Short};
    const no::DefinitionRef after = changed;
    const no::EventId cause{run, 83};
    const no::RequestHandle parent{run, 7};
    no::MatchCursor cursor;
    cursor.point = {997, -7, -3, -9000, -8999, 5001, 6007, 7009, 5000, 4999,
                    pineforge::NativePriceProvenance::ObservedPrint,
                    pineforge::NativePathPhase::None, pineforge::NativeCompletionKind::Confirmed};
    cursor.t = -0.0;
    const no::Authority book = no::BookClose{-8, no::Side::Short, cause, cursor};
    const no::PendingDeferred pending{12.5, 4099, {run, 79}};
    std::vector<no::EventId> adjustments;
    for (std::uint64_t i = 0; i != 1031; ++i) adjustments.push_back({run, 10000 + i * 3});

    std::vector<no::CommandEvent> events;
    events.emplace_back(no::AcceptedEvent{0, before, no::CommandSurface::MarketOnly});
    request.intent = no::Transact{binary64(0x7ff8000000000041ULL)};
    events.emplace_back(no::RejectedEvent{0, request,
        no::RequestRejectReason::InvalidQuantity, no::CommandSurface::General, 3, 180000});
    events.emplace_back(no::ReplacedEvent{0, before, after, no::CommandSurface::MarketOnly});
    request.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt};
    events.emplace_back(no::ReplaceRejectedEvent{0, before, request,
        no::RequestRejectReason::InvalidOwner, no::CommandSurface::General, 4, 240000});
    events.emplace_back(no::CancelledEvent{0, after, no::CancelReason::Group, cause, book,
                                         no::RemainingProjectionUnits{-0.0}, pending, 5, 300000});
    events.emplace_back(no::NotWorkingEvent{0, parent, std::nullopt, no::CommandSurface::MarketOnly});
    events.emplace_back(no::InvalidHandleEvent{0, {{text(9001, 13), 999}, 17}, request,
                                             no::CommandSurface::General});
    events.emplace_back(no::NoEffectEvent{0, before, no::RemainingProjectionNoTarget{}, book, cursor});
    events.emplace_back(no::MatchRejectedEvent{0, no::MatchRejectReason::HostPrecommit, before,
        no::RemainingProjectionDeferred{}, no::Wait{parent}, cursor,
        no::ExecutionTerms{binary64(0x7ff8000000000083ULL), -0.0, no::OpeningShape::ReverseTo,
                           no::ExecutionGridPolicy::ExplicitUnits}});
    no::ExecutionAppliedEvent applied;
    applied.definition = after; applied.raw_price = -0.0; applied.resolved_price = 0.0;
    applied.current_ticket = 717.25; applied.first_trade_index = 9003;
    applied.closed_trade_count = 4097; applied.opened_lot_incarnation = 8193;
    applied.closed_units = 3.5; applied.opened_units = 1.25; applied.filled_working = 4.75;
    applied.remaining_before = no::RemainingProjectionUnits{91.5};
    applied.remaining_after = no::RemainingProjectionUnits{86.75};
    applied.allowance_before = no::AllowanceUnits{997, 12, 7.25};
    applied.allowance_after = no::AllowanceAllScope{998}; applied.terminal = false;
    applied.terminal_reason = no::AppliedTerminalReason::TargetExhausted;
    applied.cycle_before = -33; applied.cycle_after = 35;
    applied.scope = no::SelectedExposure{37, {31, 7, 901, 3}}; applied.cursor = cursor;
    events.emplace_back(applied);
    events.emplace_back(no::CloseBoundEvent{0, before, -71, no::Side::Short, cursor,
        no::UnboundBookClose{}, no::OpeningClose{parent, -71, no::Side::Short,
                                               no::EnrollmentFromCommand{cause}}});
    events.emplace_back(no::ActivatedEvent{0, after, no::ActivationKind::TrailTrigger,
        no::TrailTrack{201.75, 901}, no::TrailActive{199.5, 901}, 197.25, cursor});
    events.emplace_back(no::ReservationReducedEvent{0, before, cause, parent,
        no::GroupEffect::Reduce, 7.5, 6.25, {17.5}, no::RemainingProjectionUnits{11.25}});
    events.emplace_back(no::DeferredGroupAdjustmentEvent{0, after, cause, parent,
        no::GroupEffect::Reduce, 2.5, pending, {15, 4100, {run, 999}}, no::EventId{run, 79}});
    events.emplace_back(no::QuantityBoundEvent{0, after, cause, 100, adjustments, 12.5, 12.5,
                                              no::RemainingProjectionUnits{87.5}});
    events.emplace_back(no::ArmedEvent{0, before, no::Wait{parent},
        no::ArmedTransaction{parent, cause, cursor}, no::EnrollmentFromApplied{cause, cursor},
        no::EventId{run, 991}});
    events.emplace_back(no::TermsResolvedEvent{0, after, cursor,
        {no::NativeCandidatePriceKind::CurrentQuote, true, -0.0, 199.5,
         {201.75, 31.25, no::OpeningShape::CloseOpposite, no::ExecutionGridPolicy::ExplicitUnits}},
        adjustments, 12.5, 7.25, no::RemainingProjectionDeferred{},
        no::RemainingProjectionUnits{24}, no::AllowanceDeferred{997}});
    events.emplace_back(no::MarginCallEvent{0, after, cause, cursor, no::Side::Short,
        51.25, -77.5, 81.75, 57, 3.25, -11, -7.75, text(33, 41), 1700000123000, 51.25, 4093});
    events.emplace_back(no::NativeRiskEvent{0, no::RiskLimitKind::MaxIntradayLoss,
        binary64(0x7ff8000000000041ULL), binary64(0xfff8000000000083ULL), -917, cursor});

    // Nested alternatives and optional absences are values too.
    no::Sized unreserved{no::Side::Short, no::EquityFraction{0.125}};
    unreserved.reserve_percent_fee = false;
    const std::vector<no::OrderIntent> intents{
        no::Transact{-0.0}, no::Reduce{no::OwnerOpenedUnits{}}, no::Reduce{no::ExplicitUnits{9}},
        no::Reduce{no::ScopeFraction{0.25, no::ScopeClaim::NetOfSiblings, no::ScopeBasis::AtAcceptance}},
        no::Flatten{}, no::ReverseTo{-5},
        no::HostSized{no::HostSizedKind::Open, no::Side::Short},
        no::Sized{no::Side::Long, no::CashValue{321}, no::SizeTime::AtAcceptance,
                  no::SizePrice::SignalOnTick, no::ExecutionGridPolicy::ExplicitUnits, true},
        unreserved};
    const std::vector<no::Trigger> triggers{no::Market{}, no::Limit{31.5, true, true},
        no::Stop{33.75}, no::StopLimit{35, 34}, no::Trail{1.5, std::nullopt}};
    const std::vector<no::Owner> owners{no::Independent{},
        no::WaitForApplied{parent, no::NativeArmVisibility::PendingUntilArmed,
            no::NativeArmFirstMatch::AfterArmPrint, no::NativeArmScope::Book},
        no::BindOpening{parent, -3}, no::BindOpenings{{parent, {run, 19}}, -4, {}},
        no::BindCohort{{72}}};
    for (std::size_t i = 0; i != intents.size(); ++i) {
        auto attempted = request;
        attempted.intent = intents[i]; attempted.trigger = triggers[i % triggers.size()];
        attempted.owner = owners[i % owners.size()];
        attempted.group = i % 2 ? no::Group{no::Member{41, -7, no::GroupEffect::Reduce}}
                                : no::Group{no::NoGroup{}};
        attempted.anchor = i % 2 ? no::TriggerAnchor{no::FromOwnerFill{-2.75, true,
                                                        no::NativeAnchorRounding::Directional}}
                                 : no::TriggerAnchor{no::Absolute{}};
        events.emplace_back(no::RejectedEvent{0, attempted,
            no::RequestRejectReason::InvalidOwner, no::CommandSurface::General});
    }
    const std::vector<no::Authority> authorities{no::BookTransaction{}, no::Wait{parent},
        no::ArmedTransaction{parent, cause, cursor}, no::UnboundBookClose{}, book,
        no::OpeningClose{parent, -11, no::Side::Long, no::EnrollmentFromApplied{cause, cursor}},
        no::OpeningsClose{{parent, {run, 33}}, -12, no::Side::Short,
                           no::EnrollmentFromCommand{cause}, {}}, no::CohortClose{{73}}};
    const std::vector<no::RemainingProjection> remaining{no::RemainingProjectionUnbound{},
        no::RemainingProjectionFlattenAll{}, no::RemainingProjectionUnits{-0.0},
        no::RemainingProjectionDeferred{}, no::RemainingProjectionNoTarget{}};
    for (std::size_t i = 0; i != authorities.size(); ++i)
        events.emplace_back(no::CancelledEvent{0, before, no::CancelReason::OwnerGone,
            i % 2 ? std::optional<no::EventId>{cause} : std::nullopt, authorities[i],
            remaining[i % remaining.size()], i % 2 ? no::PendingAdjustments{pending}
                                                  : no::PendingAdjustments{no::PendingNone{}}});
    const std::vector<no::TriggerState> states{no::MarketReady{}, no::LimitReady{}, no::StopIdle{},
        no::StopActive{}, no::StopLimitPending{}, no::StopLimitLive{}, no::TrailWaitArm{},
        no::TrailTrack{101.5, 71}, no::TrailActive{103.75, 73}};
    for (std::size_t i = 0; i != states.size(); ++i)
        events.emplace_back(no::ActivatedEvent{0, before, no::ActivationKind::StopLimit,
            states[i], states[(i + 1) % states.size()], 97 + double(i), cursor});
    // The terminal reason is optional; both applied scopes require the definition.
    applied.terminal = true; applied.terminal_reason.reset();
    applied.allowance_before = no::AllowanceUnset{};
    applied.scope = pineforge::execution::OpeningExposure{17, -71};
    events.emplace_back(applied);
    applied.scope = pineforge::execution::Book{};
    events.emplace_back(applied);
    for (std::size_t i = 0; i != events.size(); ++i)
        std::visit([&](auto& event) { event.ordinal = 101 + 3 * i; }, events[i]);
    return events;
}

struct NativeDriver {
    no::WorkingRequestCore& core;
    no::RunIdentity run;
    std::uint64_t incarnation = 1, ordinal = 1;
    no::RequestHandle submit(const no::Request& request) {
        const auto expected = no::RequestHandle{run, incarnation};
        const auto at = ordinal;
        const auto result = core.submit(request, 0, incarnation, ordinal);
        require(result.status == no::SubmitStatus::Accepted && result.handle
                && *result.handle == expected && result.event_ordinal == at,
                "submit preserves input identity and ordinal");
        return expected;
    }
    void install(const no::Preparation<no::Installed>& step) {
        require(std::holds_alternative<no::Installed>(step), "installed mutation");
        ordinal += std::get<no::Installed>(step).events.count;
    }
    no::EventId fill(const no::RequestHandle& handle, double units) {
        no::ExecutionProposal proposal;
        proposal.cursor.point.ordinal = ordinal + 1;
        proposal.cursor.point.effective_time_ms = 1000;
        proposal.cursor.point.provenance = pineforge::NativePriceProvenance::ObservedPrint;
        proposal.raw_price = proposal.resolved_price = 100;
        proposal.physical_action = no::Transact{units};
        proposal.pre_fill = no::PositionNonflat{1, no::Side::Long};
        proposal.inspected_opened_units = units; proposal.inspected_current_ticket = 1;
        // Every core this driver fills keeps its journal in a store: the fill
        // writes its one event there before it publishes.
        no::CommittedExecutionFacts facts;
        facts.result.status = pineforge::execution::Status::Applied;
        facts.result.opened_units = units; facts.result.current_ticket = 1;
        facts.cycle_after = 1;
        auto installed = core.apply_execution(handle, proposal, facts, ordinal);
        require(std::holds_alternative<no::Installed>(installed), "installed fill");
        const auto range = std::get<no::Installed>(installed).events;
        ordinal += range.count;
        const auto& event = std::get<no::ExecutionAppliedEvent>(core.history_at(range.first_index));
        require(event.handle() == handle && event.filled_working == units
                && event.raw_price == 100 && event.resolved_price == 100 && event.terminal,
                "filled event agrees with submitted units and committed facts");
        return {run, event.ordinal};
    }
    std::uint64_t effect(const no::EventId& cause, const no::RequestHandle& recipient) {
        const auto at = ordinal;
        install(core.apply_group_effect(cause, recipient, ordinal));
        require(ordinal == at + 1, "one ordered deferred receipt per effect");
        return at;
    }
    // Children still waiting for their owner are not standing group
    // members. A priced fraction stands now, with its size
    // deferred until matching. Keep the owner's bind/arm events separate.
    no::RequestHandle deferred_member() {
        no::Request request{no::Reduce{no::ScopeFraction{1.0}}, "fraction", ""};
        request.trigger = no::Limit{100};
        request.group = no::Member{1, 2, no::GroupEffect::Reduce};
        return submit(request);
    }
    no::RequestHandle waiting_child(const no::RequestHandle& parent) {
        no::Request request{no::Reduce{no::OwnerOpenedUnits{}}, "child", ""};
        request.owner = no::WaitForApplied{parent};
        return submit(request);
    }
    void resolve_member(const no::RequestHandle& member, std::size_t links) {
        no::EvaluationContext context;
        context.cursor.point.ordinal = ordinal + 1;
        no::TermsResolvedInput input;
        input.raw_price = input.default_resolved_price = input.terms.resolved_price = 100;
        input.terms.units = 4096;
        const auto at = ordinal;
        install(core.apply_terms(member, context, input, ordinal));
        const auto* event = std::get_if<no::TermsResolvedEvent>(core.event_at({run, at}));
        require(ordinal == at + 1 && event && event->pending_total == 0.5 * links
                && event->effective_deduction == event->pending_total,
                "one resolution deducts the entire deferred chain");
    }
    // The parent's fill arms its child, which closes as many units as it opened.
    void arm(const no::EventId& cause, const no::RequestHandle& child) {
        const auto opened = std::get<no::ExecutionAppliedEvent>(*core.event_at(cause));
        install(core.arm_child(opened, child, opened.opened_units, std::nullopt, ordinal));
    }
};

struct SourceWalk {
    const pd::ScratchByteSource& expected;
    std::size_t calls = 0;
    bool bad = false;
    ScratchStatus error = ScratchStatus::ok;
    static bool record(void* self, const pd::ScratchRecordView& row) noexcept {
        auto& c = *static_cast<SourceWalk*>(self);
        ++c.calls;
        if (c.calls != 1 || row.value.size() != c.expected.size()) { c.bad = true; return false; }
        std::array<std::byte, 97> actual{}, want{};
        for (std::uint64_t at = 0; at != c.expected.size();) {
            const auto n = static_cast<std::size_t>(
                std::min<std::uint64_t>(actual.size(), c.expected.size() - at));
            c.error = row.value.read(at, {actual.data(), n});
            if (c.error != ScratchStatus::ok) return false;
            c.error = c.expected.read(at, {want.data(), n});
            if (c.error != ScratchStatus::ok) return false;
            if (!std::equal(actual.begin(), actual.begin() + n, want.begin())) {
                c.bad = true; return false;
            }
            at += n;
        }
        return true;
    }
};
void note(pineforge::NativeExecutionConsumer& consumer, std::size_t first);

#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 2
// Spec: docs/scratch-store.md stage 2.3 (ecbc4d175e), LAB-O1SEAMS clause S3-M, PINEFORGE_O1S3_CLAUSE=2 — fixed heap/workspace bounds hold as the pinned journal and record lengths grow.
void s3_journal_islands_fixed_under_pins_red() {
    // Fixed memory / S3-M. Input: a fixed two-slot store, separately increasing
    // J and text length, delayed acknowledgement and a live deferred chain.
    // Assertion: EVERY allocation peak, including cleared peak capacity, stays
    // within the enumerated fixed owners/frames while stats report backing spill.
    constexpr std::size_t population = 1025;
    const no::RunIdentity run{"s3-islands", 71}; // Intern before measuring.
    const auto parent_input = limit(4096, 50);
    Rig native_rig;
    HeapCensus heap; // Starts before construction of EVERY consumer owner/store.
    {
        CommandScratchStore native_store(native_rig.config(), &native_rig.backing);
        pineforge::NativeExecutionConsumer consumer;
        auto& core = consumer.*access(NativeCore{});
        running_consumer(consumer, run);
        bind_journal_codec(core, native_store);
        consumer.acknowledge_events(0);
        NativeDriver driver{core, run};
        std::array<std::byte, 512> page{};
        // Requested-byte B_u ledger (allocator A and physical M are deliberately
        // NOT guessed): the observed construction blocks, plus these fixed
        // simultaneous frames. The shared definitions of four live requests and
        // of the four events that the journal keeps decoded, with their control
        // blocks, four command/live frames and fixed short-text staging. No term
        // uses J, a maximum record length or a retained peak.
        constexpr std::size_t frames =
            8 * (sizeof(no::RequestDefinition) + 2 * sizeof(void*))
            + 4 * (sizeof(no::CommandEvent) + sizeof(no::LiveRequest)) + 512;
        // expectation corrected: one tag per receipt -> one per eight receipts,
        // because the default tail groups eight four-word records per read.
        constexpr auto receipt_bytes = 4 * sizeof(std::uint64_t);
        const auto payload = pineforge::CacheDefaults{}.receipt_tail_pages.payload_bytes(receipt_bytes);
        const auto receipt_cache_bytes =
            pineforge::CacheCapacity::from_payload(8 * receipt_bytes, payload).capacity_bytes;
        const auto w = native_store.stats().resident_bytes;
        heap.constructed();
        const auto census = [&] {
            const auto receipts = core.tail_read_cache_stats(no::TailWindowKind::receipts);
            require(receipts.current_bytes == 0 || receipts.current_bytes == receipt_cache_bytes,
                    "receipt reads own at most their one complete fixed slab");
            require(core.tail_read_cache_stats(no::TailWindowKind::successor_roots).current_bytes == 0
                    && core.tail_read_cache_stats(no::TailWindowKind::chain_segments).current_bytes == 0,
                    "this journal fixture allocates no other native tail read slab");
            heap.flat(native_store, w, frames + receipt_cache_bytes);
        };
        const auto parent = driver.submit(parent_input);
        const auto child = driver.deferred_member();
        std::optional<no::EventId> previous;
        std::size_t noted = 0;
        for (std::size_t i = 0; i != population; ++i) {
            auto source = limit(0.5, 60);
            source.group = no::Member{1, 1, no::GroupEffect::Reduce};
            const auto filler = driver.submit(source);
            const auto cause = driver.fill(filler, 0.5);
            const auto receipt = driver.effect(cause, child);
            const auto* event = std::get_if<no::DeferredGroupAdjustmentEvent>(
                core.event_at({run, receipt}));
            require(event && event->cause == cause && event->recipient == child
                    && event->previous_pending_receipt == previous
                    && event->pending_after.count == i + 1
                    && event->pending_after.total == 0.5 * double(i + 1),
                    "independent chain link, order, count and sum model");
            previous = no::EventId{run, receipt};
            note(consumer, noted); noted = core.history_end();
            (consumer.*access(NativeRetire{}))();
            require(core.history_base() == 0 && core.history_end() == 2 + 3 * (i + 1),
                    "delayed acknowledgement pins the exact growing native population");
            if (i == 16 || i == 256 || i + 1 == population) census();
        }
        require(core.history_end() - core.history_base() >= population
                && core.group_effect_receipt_count() == population,
                "a long pinned native suffix really exists");
        // The oldest receipt lies outside the resident tail, so its read brings the slab.
        (void)core.group_effect_receipt(core.group_effect_receipt_base());
        require(core.tail_read_cache_stats(no::TailWindowKind::receipts).current_bytes
                    == receipt_cache_bytes,
                "the spilled receipt witness actually allocates its counted slab");
        census();
        consumer.acknowledge_events(std::numeric_limits<std::uint64_t>::max());
        (consumer.*access(NativeRetire{}))();
        require(core.history_base() == 4, "acknowledgement releases only the prefix before the chain");
        census(); // Includes retained vector capacity after clear, not just size.
        const auto waiting = driver.waiting_child(parent);
        const auto parent_fill = driver.fill(parent, 4096);
        driver.arm(parent_fill, waiting);
        driver.resolve_member(child, population);
        note(consumer, noted);
        consumer.acknowledge_events(std::numeric_limits<std::uint64_t>::max());
        (consumer.*access(NativeRetire{}))();
        require(core.history_base() == core.history_end(), "resolved native suffix drains completely");
        census();
        std::uint64_t new_run = run.run_number;
        for (std::size_t length : {std::size_t{17}, std::size_t{4099}, std::size_t{65539}}) {
            core.reset({run.session_key, ++new_run});
            const LongNativeAttempt native_input(1, length);
            status_is(append_journal_record(core, native_input), ScratchStatus::ok,
                      "stream native text independently of J");
            SourceWalk native_one{native_input};
            status_is(journal_readback(core).for_each({page.data(), page.size()},
                          &SourceWalk::record, &native_one),
                      ScratchStatus::ok, "stream native long value without a resident string");
            require(!native_one.bad && native_one.calls == 1 && core.history_end() == 1,
                    "native record-length axis preserves its independent value");
            census();
        }
        native_rig.audit(native_store);
        require(native_store.stats().backing_pages > 2,
                "fixed slots spill the population to observed backing");
    }
}
#endif

#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 1
// Spec: docs/scratch-store.md stage 2.3 (ecbc4d175e), LAB-O1SEAMS clause S3-NR, PINEFORGE_O1S3_CLAUSE=1 — native values round-trip fieldwise in absolute order after eviction and malformed framing is corrupt.
void s3_native_codec_all_values_cross_page_red() {
    // Records and ordering / S3-NR. Input: all 19 alternatives, every nested
    // request/authority/state alternative, independent kept-handle definitions,
    // >cache arrays/text, NULs, declared reasons, zeros and NaN payloads.
    // Assertion: storage equals Wire and diagnostic decode equals every active
    // value in absolute order after eviction; malformed framing is corrupt.
    const no::RunIdentity run{text(2053, 23), 83};
    const auto events = native_examples(run);
    std::array<bool, 19> witnessed{};
    for (const auto& event : events) witnessed[event.index()] = true;
    require(std::all_of(witnessed.begin(), witnessed.end(), [](bool x) { return x; }),
            "fixture populates every native alternative");
    for (const auto page : {std::size_t{512}, std::size_t{2048}}) {
        Rig rig(page);
        CommandScratchStore store(rig.config(), &rig.backing);
        status_is(store.status(), ScratchStatus::ok, "native codec store");
        std::vector<pd::ScratchHandle> handles;
        std::vector<Bytes> model;
        for (std::size_t i = 0; i != events.size(); ++i) {
            model.push_back(native_value(events[i]));
            auto encoded = encode_journal_record(events[i]);
            equals_bytes(encoded, model.back());
            handles.push_back(put(store, 37 + i, encoded));
        }
        std::array<std::byte, 2048> page_bytes{};
        for (std::size_t i = 0; i != events.size(); ++i) {
            pd::ScratchRecordInfo info;
            status_is(store.point(handles[i], info), ScratchStatus::ok, "evicted native record");
            StoreValue bytes(store, handles[i], info.value_bytes);
            equals_bytes(bytes, model[i]);
            no::CommandEvent decoded;
            status_is(decode_journal_record(bytes, {page_bytes.data(), page}, decoded),
                      ScratchStatus::ok, "explicit diagnostic native decode");
            require(native_value(decoded) == model[i], "decoded native active values, not a compact digest");
            require(std::visit([](const auto& x) { return x.ordinal; }, decoded) == 101 + 3 * i,
                    "absolute journal order preserves gapped command ordinals");
        }
        // Changing sharing/control blocks cannot change a replacement's bytes.
        auto replacement = std::get<no::ReplacedEvent>(events[2]);
        replacement.predecessor_definition =
            std::make_shared<const no::RequestDefinition>(*replacement.predecessor_definition);
        replacement.successor_definition =
            std::make_shared<const no::RequestDefinition>(*replacement.successor_definition);
        const no::CommandEvent unshared = replacement;
        auto unshared_source = encode_journal_record(unshared);
        equals_bytes(unshared_source, model[2]);
        require(replacement.predecessor_definition->handle == replacement.successor_definition->handle
                && replacement.predecessor_definition->request.comment
                    != replacement.successor_definition->request.comment,
                "kept-handle definitions have distinct complete values");

        // Invalid structural tag, presence, truncation and overflowing length.
        std::vector<Bytes> corrupt;
        corrupt.push_back(Bytes(8, std::byte{0xff}));
        auto bad_presence = native_value(no::AcceptedEvent{71, {}, no::CommandSurface::General});
        bad_presence[16] = std::byte{2};
        corrupt.push_back(std::move(bad_presence));
        auto truncated = model[2]; truncated.pop_back(); corrupt.push_back(std::move(truncated));
        no::RejectedEvent simple{73, limit(), no::RequestRejectReason::InvalidTrigger,
                                 no::CommandSurface::General};
        auto impossible_length = native_value(simple);
        Wire prefix;
        prefix.u(1); prefix.u(simple.ordinal); prefix.add(simple.request.intent);
        std::fill_n(impossible_length.begin() + prefix.bytes.size(), 8, std::byte{0xff});
        corrupt.push_back(std::move(impossible_length));
        auto bad_bool = native_value(simple);
        Wire through_limit;
        through_limit.u(1); through_limit.u(simple.ordinal); through_limit.add(simple.request.intent);
        through_limit.fields(simple.request.label, simple.request.comment);
        through_limit.u(1); through_limit.add(std::get<no::Limit>(simple.request.trigger).price);
        bad_bool[through_limit.bytes.size()] = std::byte{3};
        corrupt.push_back(std::move(bad_bool));
        auto narrow_enum = native_value(simple);
        // Reason, surface, decision_bar_index and decision_time_ms are the final
        // four LE64 fields. 256 cannot be represented in RequestRejectReason's uint8_t.
        std::fill_n(narrow_enum.end() - 32, 8, std::byte{0});
        narrow_enum[narrow_enum.size() - 31] = std::byte{1};
        corrupt.push_back(std::move(narrow_enum));
        // expectation corrected: ok -> corrupt, because these numbers fit
        // uint8_t but do not name a declared rejection reason (#944).
        for (const auto raw : {233, 199, 200, 201, 202, 203, 204, 205, 206, 207}) {
            simple.reason = static_cast<no::RequestRejectReason>(raw);
            corrupt.push_back(native_value(simple));
        }
        for (const auto& invalid : corrupt) {
            const pd::ScratchSpanSource bytes(view(invalid));
            no::CommandEvent output;
            status_is(decode_journal_record(bytes, {page_bytes.data(), page}, output),
                      ScratchStatus::corrupt, "invalid stored native framing");
        }
        const pd::ScratchSpanSource valid(view(model[0]));
        no::CommandEvent output;
        status_is(decode_journal_record(valid, {nullptr, page}, output),
                  ScratchStatus::programming_error, "null codec caller page is misuse");
        require(store.stats().backing_pages > 2 && store.stats().page_reads != 0,
                "records and eviction exceed the resident cache");
        rig.audit(store);
    }
}
#endif

void note(pineforge::NativeExecutionConsumer& consumer, std::size_t first) {
    const auto& core = consumer.*access(NativeCore{});
    (consumer.*access(NativeNote{}))({first, core.history_end() - first});
}

#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 3
// Spec: docs/scratch-store.md stage 2.3 (ecbc4d175e), LAB-O1SEAMS clause S3-NW, PINEFORGE_O1S3_CLAUSE=3 — Window retirement respects acknowledgements, queued causes and pending chains without renumbering retained positions or totals.
void s3_native_window_dependency_frontier_red() {
    // Transactions and retain windows / S3-NW. Input: ack zero, above/below
    // high water, a queued applied cause, and an unresolved then resolved
    // chain, under all three policies. Assertion: Window's base is exactly
    // min(ack, queued-cause-1, chain-head-1); absolute order/totals and pinned
    // values survive each boundary.
    const no::RunIdentity run{"s3-native-window", 97};
    constexpr std::size_t links = 257;
    for (auto policy : {pineforge::NativeEventRetention::Full,
                        pineforge::NativeEventRetention::Commands,
                        pineforge::NativeEventRetention::Window}) {
        Rig rig;
        CommandScratchStore store(rig.config(), &rig.backing);
        pineforge::NativeExecutionConsumer consumer;
        consumer.set_retention_override(policy);
        auto& core = consumer.*access(NativeCore{});
        running_consumer(consumer, run);
        bind_journal_codec(core, store);
        NativeDriver driver{core, run};
        // Independent absolute row model: command inputs, not a captured copy
        // of history(). Every source commits Accepted, Applied, Deferred.
        std::vector<std::pair<std::uint64_t, unsigned>> rows;
        std::vector<no::EventId> receipts;
        const auto parent = driver.submit(limit(4096, 50)); rows.emplace_back(1, 0);
        const auto child = driver.deferred_member(); rows.emplace_back(2, 0);
        no::EventId first_cause;
        for (std::size_t i = 0; i != links; ++i) {
            auto source = limit(0.5, 60);
            source.group = no::Member{1, 1, no::GroupEffect::Reduce};
            const auto accepted = driver.ordinal;
            const auto filler = driver.submit(source); rows.emplace_back(accepted, 0);
            const auto expected_cause = driver.ordinal;
            const auto cause = driver.fill(filler, 0.5);
            require(cause.ordinal == expected_cause, "one applied event per explicit complete fill");
            rows.emplace_back(expected_cause, 9);
            const auto receipt = driver.effect(cause, child);
            rows.emplace_back(receipt, 13); receipts.push_back({run, receipt});
            if (i == 0) first_cause = cause;
        }
        note(consumer, 0);
        require(core.history_end() == rows.size(), "independent absolute event population");
        const auto verify = [&](std::size_t expected_base) {
            require(core.history_base() == expected_base && core.history_end() == rows.size(),
                    "only the dependency-free absolute prefix retires");
            for (std::size_t i = expected_base; i != rows.size(); ++i) {
                const auto& event = core.history_at(i);
                require(event.index() == rows[i].second
                        && std::visit([](const auto& x) { return x.ordinal; }, event) == rows[i].first,
                        "retained absolute positions do not become vector offsets");
            }
            if (expected_base != 0) {
                bool absent = false;
                try { (void)core.history_at(expected_base - 1); }
                catch (const std::out_of_range&) { absent = true; }
                require(absent && core.event_at({run, rows[expected_base - 1].first}) == nullptr,
                        "retired position throws and retired event lookup returns null");
            }
            const auto* head = core.event_at(receipts.front());
            if (expected_base <= 4) {
                require(head && std::get<no::DeferredGroupAdjustmentEvent>(*head).pending_after.total == 0.5,
                        "pinned chain head retains its original value");
            }
        };
        consumer.acknowledge_events(0); // Polling reader has read nothing.
        (consumer.*access(NativeRetire{}))();
        verify(0);
        auto& notifications = consumer.*access(NativeNotifications{});
        notifications.emplace_back();
        notifications.back().ordinal = first_cause.ordinal;
        notifications.back().history_index = 3;
        consumer.acknowledge_events(std::numeric_limits<std::uint64_t>::max());
        consumer.acknowledge_events(1); // Must not lower the acknowledged high water.
        (consumer.*access(NativeRetire{}))();
        verify(policy == pineforge::NativeEventRetention::Window ? 3 : 0);
        notifications.clear();
        (consumer.*access(NativeRetire{}))();
        verify(policy == pineforge::NativeEventRetention::Window ? 4 : 0);
        const auto before_resolution = core.history_end();
        rows.emplace_back(driver.ordinal, 0);
        const auto waiting = driver.waiting_child(parent);
        const auto expected_parent_fill = driver.ordinal;
        const auto cause = driver.fill(parent, 4096);
        rows.emplace_back(expected_parent_fill, 9);
        const auto bound_ordinal = driver.ordinal;
        driver.arm(cause, waiting);
        rows.emplace_back(bound_ordinal, 14); rows.emplace_back(bound_ordinal + 1, 15);
        const auto resolution = driver.ordinal;
        driver.resolve_member(child, links);
        rows.emplace_back(resolution, 16);
        note(consumer, before_resolution);
        require(core.prior_adjustment_count({run, resolution}) == receipts.size(),
                "resolved chain has every original receipt");
        std::size_t visited = 0;
        const bool found = core.visit_prior_adjustments({run, resolution}, [&](const no::EventId& id) {
            require(visited < receipts.size() && id == receipts[visited],
                    "resolved adjustment ids retain original chain order");
            ++visited; return true;
        });
        require(found && visited == receipts.size(), "all pinned values remain readable until resolution");
        consumer.acknowledge_events(std::numeric_limits<std::uint64_t>::max());
        (consumer.*access(NativeRetire{}))();
        verify(policy == pineforge::NativeEventRetention::Window ? rows.size() : 0);
        require(core.last_ordinal() == rows.back().first
                && core.group_effect_receipt_count() == links, "retirement never renumbers lifetime totals");
        rig.audit(store);
    }
}
#endif

#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 4
// Spec: docs/scratch-store.md stage 2.3 (ecbc4d175e), LAB-O1SEAMS clause S3-ND, PINEFORGE_O1S3_CLAUSE=4 — native continuation folds and lifetime counts match the independent model through nonzero-base retirement.
void s3_native_digest_survives_nonzero_base_red() {
    // Digests / S3-ND. Input: identical commands under two page/cache
    // geometries and three retire schedules, a replace root, cohort receipts,
    // and a deferred chain resolved after a nonzero base. Assertion: existing
    // event/root/group/cohort folds and lifetime counts equal the independent
    // word model AFTER EVERY commit; retirement adds no bytes.
    const no::RunIdentity run{"s3-native-digest", 101};
    for (std::size_t page : {std::size_t{512}, std::size_t{2048}})
        for (unsigned schedule = 0; schedule != 3; ++schedule) {
            Rig rig(page);
            CommandScratchStore store(rig.config(pd::ScratchOpenMode::create_empty, schedule + 2), &rig.backing);
            pineforge::NativeExecutionConsumer consumer;
            auto& core = consumer.*access(NativeCore{});
            running_consumer(consumer, run); bind_journal_codec(core, store);
            NativeDriver driver{core, run};
            NativeFold events, roots, groups, cohorts;
            std::size_t noted = 0;
            const auto check = [&] {
                note(consumer, noted); noted = core.history_end();
                (consumer.*access(NativeNoteCohorts{}))();
                const auto equal = [](const auto& actual, const NativeFold& expected) {
                    require(actual.h == expected.h && actual.count == expected.count,
                            "independent native continuation leaf and lifetime count");
                };
                // The journal keeps the sums of its events itself.
                const auto sums = [&] { return (core.*access(NativeSums{}))(); };
                equal(NativeFold{sums().events, sums().count}, events);
                equal(NativeFold{sums().roots, sums().chained}, roots);
                equal(consumer.*access(NativeGroups{}), groups);
                equal(consumer.*access(NativeCohorts{}), cohorts);
                if (schedule == 1 || (schedule == 2 && events.count % 3 == 0)
                    || (schedule == 0 && events.count % 7 == 0)) {
                    const auto before = sums().events;
                    (consumer.*access(NativeRetire{}))();
                    equal(NativeFold{sums().events, sums().count}, events);
                    require(sums().events == before,
                            "retirement folds no new base, prefix, or storage bytes");
                }
            };
            auto root = driver.submit(limit()); events.event(0, 0); check();
            const auto cohort = core.cohort_open();
            core.cohort_add(cohort, root);
            cohorts.word(0); cohorts.word(0); cohorts.word(cohort.value);
            cohorts.handle(root); ++cohorts.count; check();
            const auto replacement = core.replace(root, limit(2, 73), 0, driver.incarnation, driver.ordinal);
            require(replacement.status == no::ReplaceStatus::Replaced && replacement.successor,
                    "normal replacement creates one successor-root row");
            roots.word(replacement.successor->incarnation); roots.word(root.incarnation); ++roots.count;
            events.event(2, 0); check();
            root = *replacement.successor;
            core.cohort_remove(cohort, root);
            cohorts.word(1); cohorts.word(0); cohorts.word(cohort.value);
            cohorts.handle(root); ++cohorts.count; check();
            require(core.cancel(root, driver.ordinal).status == no::CancelStatus::Cancelled,
                    "cancel the replaced request");
            // An explicit withdrawal's cancelled event folds its EXISTING compact
            // record: CancelReason::User (0) with the cause-present bit (1 << 32).
            // S3-ND (docs/scratch-store.md :411, :678) keeps those bytes; a digest
            // that does not survive a nonzero base still differs from this model.
            events.event(4, std::uint64_t{1} << 32); check();
            (void)core.retire_history(core.last_ordinal());
            require(core.history_base() != 0, "fixture establishes a real unavailable prefix");
            const auto parent = driver.submit(limit(4096, 50)); events.event(0, 0); check();
            const auto child = driver.deferred_member(); events.event(0, 0); check();
            for (std::size_t i = 0; i != 33; ++i) {
                auto source = limit(0.5, 60);
                source.group = no::Member{1, 1, no::GroupEffect::Reduce};
                const auto filler = driver.submit(source); events.event(0, 0); check();
                const auto cause_position = core.history_end();
                const auto cause = driver.fill(filler, 0.5);
                auto& notifications = consumer.*access(NativeNotifications{});
                notifications.emplace_back();
                notifications.back().ordinal = cause.ordinal;
                notifications.back().history_index = cause_position;
                events.event(9, 1 | (std::uint64_t{1} << 8)); check();
                const auto receipt = driver.effect(cause, child);
                events.event(13, 0);
                groups.id(cause); groups.handle(child);
                groups.word(1); groups.word(receipt); ++groups.count;
                check();
                notifications.clear();
            }
            const auto waiting = driver.waiting_child(parent); events.event(0, 0); check();
            const auto parent_position = core.history_end();
            const auto cause = driver.fill(parent, 4096);
            auto& notifications = consumer.*access(NativeNotifications{});
            notifications.emplace_back();
            notifications.back().ordinal = cause.ordinal;
            notifications.back().history_index = parent_position;
            events.event(9, 1 | (std::uint64_t{1} << 8)); check();
            driver.arm(cause, waiting);
            events.event(14, 0); events.event(15, 0); check();
            driver.resolve_member(child, 33);
            events.event(16, 0); check();
            notifications.clear();
            (consumer.*access(NativeRetire{}))();
            require(core.group_effect_receipt_count() == groups.count
                    && core.history_end() == events.count, "absolute counters survive every retention schedule");
            rig.audit(store);
        }
}
#endif

struct NestedWalk {
    const pd::ScratchReadback& reader;
    const std::vector<Bytes>& expected;
    ScratchBuffer inner;
    std::size_t index = 0, stop_after = std::numeric_limits<std::size_t>::max();
    std::size_t calls = 0, chunks = 0;
    std::uint64_t value_offset = 0;
    pd::ScratchHandle first = 0, last = 0;
    bool bad = false;
    ScratchStatus nested = ScratchStatus::ok;
    static bool chunk(void* self, const pd::ScratchChunkView& view) noexcept {
        auto& c = *static_cast<NestedWalk*>(self);
        ++c.chunks;
        if (view.field == pd::ScratchField::key) return true;
        const auto& want = c.expected[c.index];
        if (view.offset != c.value_offset || c.value_offset > want.size()
            || view.bytes.size > want.size() - c.value_offset) {
            c.bad = true; return false;
        }
        for (std::size_t i = 0; i != view.bytes.size; ++i)
            if (view.bytes.data[i] != want[c.value_offset + i]) { c.bad = true; return false; }
        c.value_offset += view.bytes.size;
        if (view.final != (c.value_offset == want.size())) { c.bad = true; return false; }
        return true;
    }
    static bool record(void* self, const pd::ScratchRecordView& row) noexcept {
        auto& c = *static_cast<NestedWalk*>(self);
        ++c.calls;
        if (c.index >= c.expected.size()) { c.bad = true; return false; }
        if (c.first == 0) c.first = row.info.handle;
        c.last = row.info.handle;
        pd::ScratchRecordInfo point;
        c.nested = c.reader.point(row.info.handle, point);
        if (c.nested != ScratchStatus::ok) return false;
        if (point.value_bytes != c.expected[c.index].size()) { c.bad = true; return false; }
        c.value_offset = 0;
        c.nested = c.reader.visit(row.info.handle, c.inner, &chunk, &c);
        if (c.nested != ScratchStatus::ok || c.bad) return false;
        if (c.value_offset != c.expected[c.index].size()) { c.bad = true; return false; }
        // Use the OUTER source AFTER a nested walk has evicted its pages.
        std::array<std::byte, 97> bytes{};
        for (std::size_t at = 0; at < c.expected[c.index].size();) {
            const auto n = std::min(bytes.size(), c.expected[c.index].size() - at);
            c.nested = row.value.read(at, {bytes.data(), n});
            if (c.nested != ScratchStatus::ok) return false;
            if (!std::equal(bytes.begin(), bytes.begin() + n, c.expected[c.index].begin() + at)) {
                c.bad = true; return false;
            }
            at += n;
        }
        ++c.index;
        return c.calls != c.stop_after;
    }
};
struct CountWalk {
    std::size_t calls = 0;
    static bool record(void* self, const pd::ScratchRecordView&) noexcept {
        ++static_cast<CountWalk*>(self)->calls;
        return true;
    }
};

#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 5
// Spec: docs/scratch-store.md stages 2.1 (f2c2fbb370) / 2.3 (ecbc4d175e) §Readback (S34-R), PINEFORGE_O1S3_CLAUSE=5 — nested streaming preserves exact values, status distinctions and fixed memory.
void s34_readback_never_collects_population_red() {
    // Readback / S34-R. Input: >cache records, eviction, nested
    // disjoint-page callbacks, retired positions, cancellation and backing read
    // faults. Assertion: ordered logical bytes and status distinctions remain
    // exact with a heap census over streaming reads; no owning collection or
    // callback/page address survives a call.
    const no::RunIdentity run{"s34-readback", 107};
    std::vector<Bytes> native_values;
    constexpr std::size_t count = 33;
    for (std::size_t i = 0; i != count; ++i) {
        auto request = limit();
        request.label = text(4099 + i, unsigned(i));
        request.intent = no::Transact{-0.0}; // A valid recorded rejected attempt.
        native_values.push_back(native_value(no::RejectedEvent{101 + 3 * i, request,
            no::RequestRejectReason::InvalidQuantity, no::CommandSurface::General}));
    }
    Rig native_rig;
    HeapCensus heap;
    {
        CommandScratchStore native_store(native_rig.config(), &native_rig.backing);
        no::WorkingRequestCore core(run);
        bind_journal_codec(core, native_store);
        std::array<std::byte, 512> outer{}, inner{};
        heap.constructed();
        const auto w = native_store.stats().resident_bytes;
        constexpr std::size_t frames = 4 * sizeof(no::CommandEvent) + sizeof(NestedWalk) + 2 * 97;
        for (std::size_t i = 0; i != count; ++i) {
            const pd::ScratchSpanSource native_input(view(native_values[i]));
            status_is(append_journal_record(core, native_input), ScratchStatus::ok, "stream native input");
        }
        heap.flat(native_store, w, frames);
        const pd::ScratchReadback& native = journal_readback(core);
        const auto exercise = [&](const pd::ScratchReadback& reader, const std::vector<Bytes>& model,
                                  Rig& rig) {
            NestedWalk walk{reader, model, {inner.data(), inner.size()}};
            status_is(reader.for_each({outer.data(), outer.size()}, &NestedWalk::record, &walk),
                      ScratchStatus::ok, "nested production walk");
            require(!walk.bad && walk.index == model.size() && walk.chunks > model.size(),
                    "all requested values were streamed across cache/page boundaries");
            const auto first = walk.first, last = walk.last;
            NestedWalk cancelled{reader, model, {inner.data(), inner.size()}};
            cancelled.stop_after = model.size() / 2;
            status_is(reader.for_each({outer.data(), outer.size()}, &NestedWalk::record, &cancelled),
                      ScratchStatus::cancelled, "visitor cancellation is not end or error");
            require(cancelled.calls == cancelled.stop_after && !cancelled.bad,
                    "no callback follows cancellation");
            std::fill(outer.begin(), outer.end(), std::byte{0xa7});
            std::fill(inner.begin(), inner.end(), std::byte{0x3d});
            StoreValue last_value(reader, last, model.back().size());
            equals_bytes(last_value, model.back()); // Old callback buffers were NOT retained.
            pd::ScratchRecordInfo absent{71, 73, 79};
            status_is(reader.point(pd::scratch_no_handle, absent), ScratchStatus::not_found, "proved absence");
            require(absent.handle == 71 && absent.key_bytes == 73 && absent.value_bytes == 79,
                    "not_found leaves caller information untouched");
            const auto fault_hits = rig.backing.read_faults;
            rig.backing.fail_reads = true;
            CountWalk faulted;
            status_is(reader.for_each({outer.data(), outer.size()}, &CountWalk::record, &faulted),
                      ScratchStatus::io_error, "read fault never becomes an empty/cancelled answer");
            rig.backing.fail_reads = false;
            require(rig.backing.read_faults > fault_hits, "injected read fault was actually hit");
            heap.flat(native_store, w, frames);
            return first;
        };
        const auto retired_handle = exercise(native, native_values, native_rig);
        // Store seeks distinguish end from absence; this scan holds one opaque
        // handle only and makes no assumption about codec index records.
        pd::ScratchHandle handle = 0;
        auto seek = native_store.first(handle);
        std::uint64_t walked = 0;
        while (seek == ScratchStatus::ok) {
            ++walked; seek = native_store.next(handle, handle);
        }
        status_is(seek, ScratchStatus::end, "ordered store exhaustion is end");
        require(handle == pd::scratch_no_handle && walked == native_store.record_count(),
                "streaming seek visited the entire backing relation");
        const auto removed = count / 2;
        (void)core.retire_history(101 + 3 * (removed - 1));
        require(core.history_base() == removed && core.history_end() == count,
                "native codec retirement preserves absolute end");
        bool below_base = false;
        try { (void)core.history_at(removed - 1); }
        catch (const std::out_of_range&) { below_base = true; }
        require(below_base && core.event_at({run, 101}) == nullptr, "retired native reader policy");
        pd::ScratchRecordInfo old;
        status_is(native.point(retired_handle, old), ScratchStatus::not_found, "retired logical record");
        (void)core.retire_history(core.last_ordinal());
        NestedWalk empty{native, native_values, {inner.data(), inner.size()}};
        status_is(native.for_each({outer.data(), outer.size()}, &NestedWalk::record, &empty),
                  ScratchStatus::ok, "proved empty window is successful, not a fault");
        require(empty.calls == 0, "no callback for the retired tail");
        heap.flat(native_store, w, frames);
        native_rig.audit(native_store);
    }
}
#endif

#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 6
// Spec: docs/scratch-store.md stages 2.1 (f2c2fbb370) / 2.3 (ecbc4d175e) §Backing and charged I/O (S34-B), PINEFORGE_O1S3_CLAUSE=6 — disk/test_memory charge every attempt, preserve committed reopen state and release borrowed owners; extent is a proxy.
void s34_backing_physical_charge_and_lifetime_red() {
    // Backing / S34-B. Input: identical large journal populations on explicitly
    // chosen test_memory AND the existing CommandScratchFile disk provider,
    // repeated I/O, an extent cap/medium fault, rollback,
    // buffered same-backing reopen, then backing-owner destruction. Assertion:
    // one real-kind charge per attempt, accurate extent separate from fixed
    // userspace, io_error on cap/fault, no adopted/global backing lifetime.
    // There is no memfd/tmpfs provider in this tree.
    const no::RunIdentity run{"s34-backing", 109};
    std::vector<Bytes> native_values;
    constexpr std::size_t count = 65;
    constexpr std::size_t frames = 4 * sizeof(no::CommandEvent) + sizeof(NestedWalk) + 2 * 97;
    for (std::size_t i = 0; i != count + 1; ++i) {
        auto attempted = limit(); attempted.comment = text(8209 + i, unsigned(i + 11));
        attempted.intent = no::Transact{-0.0};
        native_values.push_back(native_value(no::RejectedEvent{1 + i, attempted,
            no::RequestRejectReason::InvalidQuantity, no::CommandSurface::General}));
    }
    const long platform_page = ::sysconf(_SC_PAGESIZE);
    require(platform_page > 0, "disk provider requires the real platform page geometry");
    const auto page_size = static_cast<std::size_t>(platform_page);
    const auto exercise = [&](bool use_disk) {
        // Only the test_memory byte provision is outside the census. Real disk
        // objects, shared run owners and all store/codec allocations are recorded
        // from construction. Both media use IDENTICAL geometry and logical inputs.
        Bytes native_provision(use_disk ? 0 : 32 * 1024 * 1024);
        Bytes fresh_provision(use_disk ? 0 : 32 * 1024 * 1024);
        HeapCensus heap;
        // The byte owner, extent and observer outlive the codec and the store.
        auto native_owner = std::make_shared<Rig>(page_size, use_disk, &native_provision);
        const std::weak_ptr<Rig> native_lifetime = native_owner;
        pd::ScratchHandle native_first = 0;
        std::uint64_t native_digest = 0, native_extent = 0;
        std::size_t total_w = 0;
        Rig fresh(page_size, use_disk, &fresh_provision);
        {
            CommandScratchStore native_store(native_owner->config(), &native_owner->backing);
            no::WorkingRequestCore core(run);
            bind_journal_codec(core, native_store);
            require(native_owner.use_count() == 1,
                    "codec/store borrow backing rather than adopting the run owner");
            Bytes outer(page_size), inner(page_size); // Fixed caller pages, already in the heap census.
            heap.constructed();
            const auto w = native_store.stats().resident_bytes;
            total_w = w;
            for (std::size_t i = 0; i != count; ++i) {
                const pd::ScratchSpanSource native_input(view(native_values[i]));
                status_is(append_journal_record(core, native_input), ScratchStatus::ok, "backed native population");
                heap.flat(native_store, w, frames);
            }
            // The expected walk excludes the extra fault input without constructing
            // another owning sequence inside the heap census.
            NestedWalk native_walk{journal_readback(core), native_values, {inner.data(), inner.size()}};
            status_is(journal_readback(core).for_each({outer.data(), outer.size()},
                      &NestedWalk::record, &native_walk), ScratchStatus::ok, "charged native readback");
            require(!native_walk.bad && native_walk.index == count,
                    "a large population retains independent values and order");
            native_first = native_walk.first;
            status_is(native_store.state_digest({outer.data(), outer.size()}, native_digest),
                      ScratchStatus::ok, "committed native storage digest");
            const auto native_faults = native_owner->backing.write_faults;
            native_owner->backing.cap = native_owner->backing.page_count();
            const LongNativeAttempt native_over_cap(count + 1,
                native_owner->backing.page_count() * native_owner->page + native_owner->page);
            status_is(append_journal_record(core, native_over_cap), ScratchStatus::io_error,
                      "run backing extent cap is an I/O failure, not success or a workload limit");
            require(native_owner->backing.write_faults > native_faults, "extent cap was reached");
            native_owner->backing.cap = std::numeric_limits<std::uint64_t>::max();
            if (native_store.transaction_active())
                status_is(native_store.rollback(), ScratchStatus::ok, "explicit successful native rollback");
            std::uint64_t after = 0;
            status_is(native_store.state_digest({outer.data(), outer.size()}, after),
                      ScratchStatus::ok, "native digest after cap failure cleanup");
            require(after == native_digest, "cap failure cannot publish a different committed relation");
            const auto medium_faults = native_owner->backing.write_faults;
            native_owner->backing.fail_writes = true;
            const pd::ScratchSpanSource native_fault(view(native_values.back()));
            status_is(append_journal_record(core, native_fault), ScratchStatus::io_error,
                      "medium failure has its own I/O result");
            native_owner->backing.fail_writes = false;
            require(native_owner->backing.write_faults > medium_faults, "medium write fault was hit");
            if (native_store.transaction_active())
                status_is(native_store.rollback(), ScratchStatus::ok, "rollback after the medium fault");
            status_is(native_store.state_digest({outer.data(), outer.size()}, after),
                      ScratchStatus::ok, "native digest after medium failure cleanup");
            require(after == native_digest, "failed medium cannot publish a different committed relation");
            heap.flat(native_store, w, frames);
            native_owner->audit(native_store);
            native_extent = native_store.stats().backing_bytes;
            require(native_extent > w,
                    "extent grows independently of fixed resident allocation; this is only the B_p proxy");
            require(native_owner->charges.errors != 0,
                    "observer includes failed attempts, not just successful traffic");
        }
        // End the accounting epoch only after all consumer/store destructors.
        // No operation uses a destroyed owner or a dangling borrowed readback.
        native_owner->charges = Charges(native_owner->backing.kind());
        native_owner->backing.read_calls = native_owner->backing.write_calls = native_owner->backing.sync_calls = 0;
        {
            CommandScratchStore native(native_owner->config(pd::ScratchOpenMode::reopen), &native_owner->backing);
            status_is(native.status(), ScratchStatus::ok, "buffered native same-backing reopen");
            Bytes page(page_size);
            std::uint64_t reopened = 0;
            status_is(native.state_digest({page.data(), page.size()}, reopened),
                      ScratchStatus::ok, "reopened native relation");
            require(reopened == native_digest, "native buffered committed state survives orderly close");
            StoreValue native_value_source(native, native_first, native_values.front().size());
            equals_bytes(native_value_source, native_values.front());
            require(native.stats().backing_bytes == native_extent,
                    "reopen reports actual existing extent, not write traffic or a fresh allowance");
            native_owner->audit(native);
            heap.flat(native, total_w, frames);
        }
        require(native_owner.use_count() == 1,
                "owner lifetime is still exclusive after the reopen reader closes");
        native_owner.reset();
        require(native_lifetime.expired(),
                "no codec, observer or global cache keeps the backing owner alive");
        CommandScratchStore no_persistence(fresh.config(pd::ScratchOpenMode::reopen), &fresh.backing);
        status_is(no_persistence.status(), ScratchStatus::not_found,
                  "a fresh run-owned medium cannot reopen another owner's discarded state");
        require(heap_peak <= heap.fixed + frames,
                "reopen, failure cleanup and owner destruction stay in the same fixed heap census");
    };
    exercise(false);
    exercise(true);
}
#endif

struct Case { const char* name; void (*run)(); };
const Case cases[] = {
#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 1
    {"s3_native_codec_all_values_cross_page_red", &s3_native_codec_all_values_cross_page_red},
#endif
#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 2
    {"s3_journal_islands_fixed_under_pins_red", &s3_journal_islands_fixed_under_pins_red},
#endif
#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 3
    {"s3_native_window_dependency_frontier_red", &s3_native_window_dependency_frontier_red},
#endif
#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 4
    {"s3_native_digest_survives_nonzero_base_red", &s3_native_digest_survives_nonzero_base_red},
#endif
#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 5
    {"s34_readback_never_collects_population_red", &s34_readback_never_collects_population_red},
#endif
#if PINEFORGE_O1S3_CLAUSE == 0 || PINEFORGE_O1S3_CLAUSE == 6
    {"s34_backing_physical_charge_and_lifetime_red", &s34_backing_physical_charge_and_lifetime_red},
#endif
};
static_assert(PINEFORGE_O1S3_CLAUSE >= 0 && PINEFORGE_O1S3_CLAUSE <= 6,
              "select a real clause, never an empty/disabled test");
} // namespace

int main(int argc, char** argv) {
    unsigned executed = 0, failures = 0;
    for (const auto& test : cases) {
        if (argc == 2 && std::strcmp(argv[1], test.name) != 0) continue;
        ++executed;
        try { test.run(); }
        catch (const std::exception& error) {
            ++failures;
            std::fprintf(stderr, "FAIL %s: %s\n", test.name, error.what());
        }
    }
    if (argc > 2 || executed == 0) {
        std::fprintf(stderr, "select one compiled clause by its exact name, or run all\n");
        return 2;
    }
    std::printf("o1s3 journal red: %u cases, %u failures\n", executed, failures);
    return failures == 0 ? 0 : 1;
}

// The supervisor handoff for this file (spec citation resolution, CMake registration lines,
// interface assumptions) is kept outside the source, in lab-o1s3.handoff.txt beside the brief.

