#include "native_journal_codec.hpp"
#include <pineforge/detail/journal_codec.hpp>
#include <new>

namespace pineforge::native_order {
inline namespace native_order_v9 {
namespace {
namespace jc = detail::journal_codec;
using Status = detail::ScratchStatus;

// Switch on the enum itself so -Wswitch diagnoses a missing schema member.
// No fallback overload: a new enum field needs its own list to compile.
#define MEMBER(name) case E::name:
#define MEMBERS(type, cases) constexpr bool declared(type value) noexcept { \
    using E = type; switch (value) { cases return true; } return false; }
MEMBERS(HostSizedKind, MEMBER(Open) MEMBER(Close))
MEMBERS(Side, MEMBER(Long) MEMBER(Short))
MEMBERS(ExecutionGridPolicy, MEMBER(SnapToGrid) MEMBER(ExplicitUnits))
MEMBERS(SizeTime, MEMBER(AtMatch) MEMBER(AtAcceptance))
MEMBERS(SizePrice, MEMBER(Resolved) MEMBER(Signal) MEMBER(SignalOnTick))
MEMBERS(ScopeClaim, MEMBER(Gross) MEMBER(NetOfSiblings))
MEMBERS(ScopeBasis, MEMBER(AtMatch) MEMBER(AtAcceptance))
MEMBERS(NativeAnchorRounding, MEMBER(Raw) MEMBER(HalfUp) MEMBER(Directional))
MEMBERS(NativeArmVisibility, MEMBER(Working) MEMBER(PendingUntilArmed))
MEMBERS(NativeArmFirstMatch, MEMBER(AtArmPrint) MEMBER(AfterArmPrint))
MEMBERS(NativeArmScope, MEMBER(OwnerLot) MEMBER(Book))
MEMBERS(GroupEffect, MEMBER(Cancel) MEMBER(Reduce))
MEMBERS(NativePriceProvenance, MEMBER(Confirmed) MEMBER(ObservedPrint) MEMBER(ModeledOHLCOpen)
        MEMBER(ModeledOHLCClose) MEMBER(CarriedOpen) MEMBER(AfterCalculationClose)
        MEMBER(PartialFinalized) MEMBER(Calculation) MEMBER(CurrentExecution))
MEMBERS(NativePathPhase, MEMBER(None) MEMBER(Open) MEMBER(High) MEMBER(Low) MEMBER(Close))
MEMBERS(NativeCompletionKind, MEMBER(Confirmed) MEMBER(LazyComplete) MEMBER(SessionShortened)
        MEMBER(PartialFinalized))
MEMBERS(RequestOrigin, MEMBER(Host) MEMBER(KernelLiquidation) MEMBER(KernelRisk))
MEMBERS(NativeCandidatePriceKind, MEMBER(PointPrice) MEMBER(TriggerLevel) MEMBER(CurrentQuote))
MEMBERS(OpeningShape, MEMBER(Transact) MEMBER(ReverseTo) MEMBER(CloseOpposite))
MEMBERS(CommandSurface, MEMBER(General) MEMBER(MarketOnly))
MEMBERS(RequestRejectReason, MEMBER(InvalidQuantity) MEMBER(OffGrid) MEMBER(InvalidTrigger)
        MEMBER(InvalidCapacity) MEMBER(InvalidOwner) MEMBER(InvalidQuantityBasis)
        MEMBER(InvalidGroup) MEMBER(PlacementAdmission))
MEMBERS(CancelReason, MEMBER(User) MEMBER(Group) MEMBER(OwnerGone) MEMBER(UnsupportedRelation)
        MEMBER(Superseded))
MEMBERS(MatchRejectReason, MEMBER(NonpositivePrice) MEMBER(OpeningDirection) MEMBER(MaxAbsUnits)
        MEMBER(MaxOpenLots) MEMBER(InitialMargin) MEMBER(TermsUnresolved) MEMBER(InvalidTerms)
        MEMBER(NoOppositeExposure) MEMBER(HostPrecommit) MEMBER(RiskLimit) MEMBER(UnrepresentableQuantity))
MEMBERS(AppliedTerminalReason, MEMBER(WorkingUnitsSatisfied) MEMBER(Flattened) MEMBER(TargetExhausted))
MEMBERS(ActivationKind, MEMBER(Stop) MEMBER(StopLimit) MEMBER(TrailArm) MEMBER(TrailTrigger))
MEMBERS(RiskLimitKind, MEMBER(MaxDrawdown) MEMBER(MaxIntradayLoss) MEMBER(MaxConsecutiveLossDays)
        MEMBER(MaxFillsPerDay))
#undef MEMBERS
#undef MEMBER

template<class T> struct Optional : std::false_type {};
template<class T> struct Optional<std::optional<T>> : std::true_type {};
template<class T> struct Vector : std::false_type {};
template<class T, class A> struct Vector<std::vector<T, A>> : std::true_type {};
template<class T> struct Variant : std::false_type {};
template<class... T> struct Variant<std::variant<T...>> : std::true_type {};
template<class T> struct Shared : std::false_type {};
template<class T> struct Shared<std::shared_ptr<T>> : std::true_type {};

// The same declared field order is used for counting, slicing, validation and
// diagnostic decode. Scalars are never copied as object representations.
#define EMPTY(T) template<class A> void fields(A&, T&) {}
#define VALUE(T, ...) template<class A> void fields(A& a, T& x) { a(__VA_ARGS__); }
EMPTY(Flatten) EMPTY(OwnerOpenedUnits) EMPTY(Market) EMPTY(Absolute)
EMPTY(ImmediateRemaining) EMPTY(Independent) EMPTY(NoGroup)
EMPTY(RemainingUnbound) EMPTY(RemainingFlattenAll) EMPTY(RemainingDeferred) EMPTY(NoTarget)
EMPTY(RemainingProjectionUnbound) EMPTY(RemainingProjectionFlattenAll)
EMPTY(RemainingProjectionDeferred) EMPTY(RemainingProjectionNoTarget)
EMPTY(BookTransaction) EMPTY(UnboundBookClose) EMPTY(MarketReady) EMPTY(LimitReady)
EMPTY(StopIdle) EMPTY(StopActive) EMPTY(StopLimitPending) EMPTY(StopLimitLive)
EMPTY(TrailWaitArm) EMPTY(AllowanceUnset) EMPTY(PendingNone) EMPTY(PositionFlat)
EMPTY(execution::Book)
VALUE(RunIdentity, x.session_key, x.run_number)
VALUE(RequestHandle, x.run, x.incarnation)
VALUE(EventId, x.run, x.ordinal)
VALUE(Birth, x.acceptance_ordinal, x.decision_time_lower_bound)
VALUE(CohortHandle, x.value)
VALUE(Transact, x.signed_units, x.roundoff)
VALUE(ReverseTo, x.signed_units)
VALUE(HostSized, x.kind, x.side)
VALUE(CashValue, x.cash)
VALUE(EquityFraction, x.fraction)
VALUE(Sized, x.side, x.basis, x.time, x.price, x.grid_policy, x.reserve_percent_fee)
VALUE(ExplicitUnits, x.units)
VALUE(ScopeFraction, x.fraction, x.claim, x.basis)
VALUE(Reduce, x.size)
VALUE(Limit, x.price, x.fill_through, x.ignore_penetration)
VALUE(Stop, x.price)
VALUE(StopLimit, x.stop, x.limit)
VALUE(TrailTicks, x.ticks)
VALUE(Trail, x.offset, x.arm_price, x.ticks, x.best_seed)
VALUE(FromOwnerFill, x.offset, x.ticks, x.rounding)
VALUE(WaitForApplied, x.parent, x.visibility, x.first_match, x.scope)
VALUE(BindOpening, x.opening, x.cycle)
VALUE(BindOpenings, x.openings, x.cycle, x.external_openings)
VALUE(BindCohort, x.cohort)
VALUE(Member, x.group, x.cohort, x.effect)
VALUE(PathPoint, x.interval_index, x.sub_index, x.slot)
// The anchor tag describes this request alone, even when an event carries two.
constexpr std::uint64_t destination_bit = std::uint64_t{1} << 63;
template<class A> void fields(A& a, Request& x) {
    a(x.intent, x.label, x.comment, x.trigger, x.capacity, x.owner, x.group);
    a.anchor_and_destination(x);
    a(x.fill_priority.open, x.fill_priority.path);
}
VALUE(NativeCoordinate, x.ordinal, x.interval_index, x.input_interval_index,
      x.open_ms, x.eligible_open_ms, x.last_traded_close_ms, x.next_period_open_ms,
      x.next_input_open_ms, x.effective_time_ms, x.source_price_time_ms,
      x.provenance, x.path_phase, x.completion)
VALUE(MatchCursor, x.point, x.t)
VALUE(RemainingUnits, x.q, x.roundoff)
VALUE(RemainingProjectionUnits, x.q, x.roundoff)
VALUE(Wait, x.parent)
VALUE(ArmedTransaction, x.parent, x.cause, x.cause_cursor)
VALUE(BookClose, x.cycle, x.side, x.binding_event, x.binding_cursor)
VALUE(EnrollmentFromCommand, x.accepted)
VALUE(EnrollmentFromApplied, x.cause, x.cursor)
VALUE(OpeningClose, x.opening, x.cycle, x.side, x.enrollment)
VALUE(OpeningsClose, x.openings, x.cycle, x.side, x.enrollment, x.external_openings)
VALUE(CohortClose, x.cohort)
VALUE(SelectedExposure, x.cycle, x.incarnations)
VALUE(execution::OpeningExposure, x.incarnation, x.cycle)
VALUE(TrailTrack, x.best, x.activation_ordinal)
VALUE(TrailActive, x.best_at_trigger, x.activation_ordinal)
VALUE(AllowanceUnits, x.point_ordinal, x.initial, x.left)
VALUE(AllowanceAllScope, x.point_ordinal)
VALUE(AllowanceDeferred, x.point_ordinal)
VALUE(PendingDeferred, x.total, x.count, x.tail_receipt)
VALUE(PositionNonflat, x.cycle, x.side)
VALUE(RequestDefinition, x.handle, x.request, x.birth, x.predecessor, x.origin,
      x.root, x.priority, x.kept_binding)
VALUE(ExecutionTerms, x.resolved_price, x.units, x.shape, x.grid_policy)
VALUE(TermsResolvedInput, x.price_kind, x.shared_cursor_collision, x.raw_price,
      x.default_resolved_price, x.terms)
VALUE(AcceptedEvent, x.ordinal, x.definition, x.surface)
VALUE(ReplacedEvent, x.ordinal, x.predecessor_definition, x.successor_definition, x.surface)
VALUE(CancelledEvent, x.ordinal, x.definition, x.reason, x.cause,
      x.prior_authority, x.unexecuted, x.pending, x.decision_bar_index, x.decision_time_ms)
template<class A> void fields(A& a, RejectedEvent& x) {
    a(x.ordinal); a.attempt(x.request);
    a(x.reason, x.surface, x.decision_bar_index, x.decision_time_ms);
}
template<class A> void fields(A& a, ReplaceRejectedEvent& x) {
    a(x.ordinal, x.live_definition); a.attempt(x.attempted);
    a(x.reason, x.surface, x.decision_bar_index, x.decision_time_ms);
}
template<class A> void fields(A& a, NotWorkingEvent& x) {
    a(x.ordinal, x.target); a.attempt(x.attempted); a(x.surface);
}
template<class A> void fields(A& a, InvalidHandleEvent& x) {
    a(x.ordinal, x.target); a.attempt(x.attempted); a(x.surface);
}
VALUE(NoEffectEvent, x.ordinal, x.definition, x.remaining, x.authority, x.cursor)
VALUE(MatchRejectedEvent, x.ordinal, x.reason, x.definition, x.remaining,
      x.authority, x.cursor, x.attempted_terms)
VALUE(ExecutionAppliedEvent, x.ordinal, x.definition, x.raw_price, x.resolved_price,
      x.current_ticket, x.first_trade_index, x.closed_trade_count, x.opened_lot_incarnation,
      x.closed_units, x.opened_units, x.filled_working, x.remaining_before, x.remaining_after,
      x.allowance_before, x.allowance_after, x.terminal, x.terminal_reason, x.cycle_before,
      x.cycle_after, x.scope, x.cursor)
VALUE(CloseBoundEvent, x.ordinal, x.definition, x.cycle, x.side, x.cursor, x.before, x.after)
VALUE(ActivatedEvent, x.ordinal, x.definition, x.kind, x.before, x.after, x.reached_price, x.cursor)
VALUE(ReservationReducedEvent, x.ordinal, x.definition, x.cause, x.recipient,
      x.effect, x.requested_delta, x.actual_deduction, x.before, x.after)
VALUE(DeferredGroupAdjustmentEvent, x.ordinal, x.definition, x.cause, x.recipient,
      x.effect, x.deferred_delta, x.pending_before, x.pending_after, x.previous_pending_receipt)
VALUE(QuantityBoundEvent, x.ordinal, x.definition, x.source, x.source_units,
      x.prior_adjustment_ids, x.pending_total, x.effective_deduction, x.remaining)
VALUE(ArmedEvent, x.ordinal, x.definition, x.before, x.after, x.enrollment, x.quantity_resolution)
VALUE(TermsResolvedEvent, x.ordinal, x.definition, x.cursor, x.input,
      x.prior_adjustment_ids, x.pending_total, x.effective_deduction,
      x.remaining_before, x.remaining_after, x.allowance_after)
VALUE(MarginCallEvent, x.id, x.bar_time_ms, x.units, x.fill_price, x.equity, x.required, x.ticket)
VALUE(MarginCallReceipt, x.ordinal, x.definition, x.applied, x.cursor, x.call)
VALUE(NativeRiskEvent, x.ordinal, x.kind, x.limit, x.observed, x.day_ordinal, x.cursor)
#undef EMPTY
#undef VALUE

struct Save {
    jc::Writer& out;
    template<class... T> void operator()(const T&... values) { (value(values), ...); }
    template<class T> void attempt(const T& x) { value(x); }
    void anchor_and_destination(const Request& request) {
        out.word(request.anchor.index() | (request.destination ? destination_bit : 0));
        std::visit([&](const auto& anchor) { value(anchor); }, request.anchor);
        if (request.destination) value(*request.destination);
    }
    template<class T> void value(const T& x) {
        if (out.status != Status::ok) return;
        if constexpr (std::is_same_v<T, bool>) {
            const std::byte byte = x ? std::byte{1} : std::byte{0};
            out.bytes(&byte, 1);
        } else if constexpr (std::is_integral_v<T>) {
            out.word(static_cast<std::uint64_t>(x));
        } else if constexpr (std::is_enum_v<T>) {
            value(static_cast<std::underlying_type_t<T>>(x));
        } else if constexpr (std::is_same_v<T, double>) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &x, sizeof bits);
            out.word(bits);
        } else if constexpr (std::is_same_v<T, std::string>) {
            out.text(x);
        } else if constexpr (std::is_same_v<T, SessionKey>) {
            out.text(x.string());
        } else if constexpr (Optional<T>::value || Shared<T>::value) {
            value(bool(x));
            if (x) value(*x);
        } else if constexpr (Vector<T>::value) {
            out.word(x.size());
            for (const auto& item : x) value(item);
        } else if constexpr (Variant<T>::value) {
            out.word(x.index());
            std::visit([&](const auto& item) { value(item); }, x);
        } else if constexpr (std::is_base_of_v<OpeningReadback, T>) {
            out.word(x.count());
            for (std::uint64_t i = 0; i != x.count() && out.status == Status::ok; ++i) {
                RequestHandle handle;
                out.status = x.opening_at(i, handle);
                if (out.status != Status::ok) return;
                value(handle);
            }
        } else {
            fields(*this, const_cast<T&>(x));
        }
    }
};

// Compare the wire text without allocating or interning a key from the record.
void match_session_key(jc::Reader& in, const SessionKey& expected) noexcept {
    const auto length = in.word();
    if (in.status != Status::ok) return;
    if (length != expected.size()) { in.status = Status::corrupt; return; }
    std::array<char, 256> chunk;
    for (std::size_t at = 0; at < expected.size();) {
        const auto count = std::min(chunk.size(), expected.size() - at);
        in.bytes(chunk.data(), count);
        if (in.status != Status::ok) return;
        if (std::memcmp(chunk.data(), expected.data() + at, count) != 0) {
            in.status = Status::corrupt;
            return;
        }
        at += count;
    }
}

template<bool Owning> struct Load {
    jc::Reader& in;
    const RunIdentity* expected_run;
    bool stored_refusal;
    const SessionKey* definition_key = nullptr;
    bool reading_attempt = false;
    const PayloadCursor* payload = nullptr;
    const SessionKey* session = nullptr;
    void stream_text(JournalPayloadPart::Kind kind) {
        const auto n = in.word();
        if (in.status != Status::ok) return;
        if (n > in.remaining()) { in.status = Status::corrupt; return; }
        payload->text(kind, n, [&](char* p, std::size_t bytes) {
            in.bytes(p, bytes);
            return in.status == Status::ok;
        });
    }
    template<class Item>
    void stream_rows(std::uint64_t count) {
        const auto kind = PayloadCursor::kind<Item>();
        if (!count) payload->emit({kind, 0, 0});
        for (std::uint64_t i = 0; i < count && in.status == Status::ok; ++i) {
            std::uint64_t run = 0;
            if constexpr (!std::is_same_v<Item, std::uint64_t>) {
                stream_text(JournalPayloadPart::Kind::Session);
                run = in.word();
            }
            const auto id = in.word();
            if (in.status == Status::ok) payload->emit({kind, i, count, {}, run, id});
        }
    }
    void anchor_and_destination(Request& request) {
        const auto tag = in.word();
        if (in.status != Status::ok) return;
        variant(request.anchor, tag & ~destination_bit);
        if (tag & destination_bit) {
            request.destination = PathPoint{};
            value(*request.destination);
        } else request.destination.reset();
    }
    template<class... T> void operator()(T&... values) { (value(values), ...); }
    template<class T> void attempt(T& x) {
        // Only an internal history read can restore the caller's refused
        // input verbatim. A public import/decode validates even that input.
        reading_attempt = stored_refusal;
        value(x);
        reading_attempt = false;
    }
    template<std::size_t I = 0, class T> void variant(T& x, std::uint64_t index) {
        if constexpr (I < std::variant_size_v<T>) {
            if (index == I) {
                x.template emplace<I>();
                value(std::get<I>(x));
            } else variant<I + 1>(x, index);
        } else in.status = Status::corrupt;
    }
    template<class T> void value(T& x) {
        if (in.status != Status::ok) return;
        if constexpr (std::is_same_v<T, bool>) x = in.presence();
        else if constexpr (std::is_integral_v<T>) in.integer(x);
        else if constexpr (std::is_enum_v<T>) {
            in.enumeration(x, [this](T e) { return reading_attempt || declared(e); });
        } else if constexpr (std::is_same_v<T, double>) in.real(x);
        else if constexpr (std::is_same_v<T, std::string>) {
            if (payload) stream_text(JournalPayloadPart::Kind::Text);
            else in.text(x, Owning);
        }
        else if constexpr (std::is_same_v<T, SessionKey>) {
            if constexpr (!Owning) {
                if (expected_run && &x == definition_key) {
                    match_session_key(in, expected_run->session_key);
                    return;
                }
            }
            std::string text;
            in.text(text, Owning);
            if constexpr (Owning) {
                if (in.status == Status::ok) {
                    if (session && *session == text) x = *session;
                    else x = text;
                }
            }
        } else if constexpr (Optional<T>::value) {
            if (in.presence()) {
                x.emplace();
                value(*x);
            } else x.reset();
        } else if constexpr (Shared<T>::value) {
            using Item = std::remove_const_t<typename T::element_type>;
            if (!in.presence()) {
                if constexpr (std::is_same_v<T, DefinitionRef>) {
                    if (in.status == Status::ok) in.status = Status::corrupt;
                } else x.reset();
                return;
            }
            if constexpr (std::is_same_v<Item, OpeningReadback>) {
                const auto count = in.word();
                if (in.status != Status::ok) return;
                if (count > in.remaining() / 24) { in.status = Status::corrupt; return; }
                if (payload) return stream_rows<RequestHandle>(count);
                if constexpr (Owning) {
                    auto created = std::make_shared<StoredOpeningRange>();
                    for (std::uint64_t i = 0; i != count; ++i) {
                        RequestHandle row;
                        value(row);
                        if (in.status != Status::ok) return;
                        created->append(row);
                    }
                    x = std::move(created);
                } else {
                    for (std::uint64_t i = 0; i != count && in.status == Status::ok; ++i) {
                        RequestHandle row;
                        value(row);
                    }
                }
            } else if constexpr (Owning) {
                auto created = std::make_shared<Item>();
                value(*created);
                x = std::move(created);
            } else {
                Item local{};
                value(local);
            }
        } else if constexpr (Vector<T>::value) {
            const auto count = in.word();
            if (in.status != Status::ok) return;
            using Item = typename T::value_type;
            constexpr std::uint64_t minimum =
                std::is_same_v<Item,RequestHandle> || std::is_same_v<Item,EventId> ? 24 : 8;
            if (count > in.remaining() / minimum || count > x.max_size()) {
                in.status = Status::corrupt;
                return;
            }
            if (payload) return stream_rows<Item>(count);
            if constexpr (Owning) {
                x.resize(static_cast<std::size_t>(count));
                for (auto& row : x) value(row);
            } else {
                for (std::uint64_t i = 0; i != count && in.status == Status::ok; ++i) {
                    typename T::value_type row{};
                    value(row);
                }
            }
        } else if constexpr (Variant<T>::value) {
            const auto index = in.word();
            if (in.status == Status::ok) variant(x, index);
        } else if constexpr (!Owning && std::is_same_v<T, RequestDefinition>) {
            // Mark exactly this field for comparison while walking the same wire
            // schema as the encoder. Other handles, including root, are references.
            auto definition = *this;
            definition.definition_key = &x.handle.run.session_key;
            fields(definition, x);
            if (expected_run && in.status == Status::ok && x.handle.run.run_number != expected_run->run_number)
                in.status = Status::corrupt;
        } else fields(*this, x);
    }
};

template<bool Owning> Status decode(const detail::ScratchByteSource& source,
                                   detail::ScratchBuffer page, CommandEvent& event,
                                   const detail::ReportScratchIoError*& failure,
                                   const RunIdentity* expected_run, bool stored_refusal,
                                   const SessionKey* session = nullptr) noexcept(!Owning) {
    failure = nullptr;
    if (!page.data || !page.size) return Status::programming_error;
    try {
        jc::Reader in{source, page};
        Load<Owning> reader{in, expected_run, stored_refusal};
        reader.session = session;
        reader(event);
        return in.finish();
    } catch (const std::bad_alloc&) {
        if constexpr (Owning) failure = &detail::scratch_out_of_memory_failure();
        return Status::programming_error;
    }
    catch (const detail::ReportScratchIoError&) {
        if constexpr (Owning) throw;
        return Status::io_error;
    }
    catch (...) { return Status::corrupt; }
}
} // namespace

JournalRecordSource::JournalRecordSource(const CommandEvent& event) noexcept : event_(&event) {
    jc::Writer out;
    Save{out}(event);
    length_ = out.position;
    status_ = out.status;
}
detail::ScratchStatus JournalRecordSource::read(std::uint64_t offset,
                                              detail::ScratchBuffer buffer) const noexcept {
    if (status_ != Status::ok) return status_;
    if (offset > length_ || buffer.size > length_ - offset || (buffer.size && !buffer.data))
        return Status::programming_error;
    jc::Writer out{0, offset, buffer};
    Save{out}(*event_);
    return out.status;
}
JournalRecordSource encode_journal_record(const CommandEvent& event) noexcept {
    return JournalRecordSource(event);
}
static Status decode_owning(const detail::ScratchByteSource& source,
    detail::ScratchBuffer page, CommandEvent& event, bool stored_refusal,
    const SessionKey* session = nullptr) {
    try {
        CommandEvent result;
        const detail::ReportScratchIoError* failure = nullptr;
        const auto status = decode<true>(source, page, result, failure, nullptr, stored_refusal, session);
        // Owning diagnostics can allocate. Raise their cause before a caller
        // maps programming_error to invalid storage.
        detail::rethrow_carried_scratch_failure(failure);
        if (status == Status::ok) event = std::move(result);
        return status;
    } catch (const std::bad_alloc&) {
        throw detail::scratch_out_of_memory_failure();
    }
}
detail::ScratchStatus decode_journal_record(const detail::ScratchByteSource& source,
    detail::ScratchBuffer page, CommandEvent& event) {
    return decode_owning(source, page, event, false);
}
static Status stream_payload(const detail::ScratchByteSource& source, detail::ScratchBuffer page,
                             const PayloadCursor& cursor, bool stored_refusal) {
    if (!cursor.visitor || !page.size || !page.data) return Status::programming_error;
    jc::Reader reader{source, page};
    Load<false> load{reader, nullptr, stored_refusal};
    load.payload = &cursor;
    CommandEvent frame;
    try {
        load(frame);
        return reader.finish();
    } catch (const PayloadCursor::Cancelled&) {
        return Status::cancelled;
    }
}
Status visit_stored_payload(const detail::ScratchByteSource& source, detail::ScratchBuffer page,
                            const PayloadCursor& cursor) {
    return stream_payload(source, page, cursor, true);
}
Status visit_journal_payload(const detail::ScratchByteSource& source, detail::ScratchBuffer page,
                            std::size_t bytes, void* context, JournalPayloadVisitor visitor) {
    return stream_payload(source, page, {bytes, context, visitor}, false);
}
detail::ScratchStatus read_stored_journal_event(const detail::ScratchByteSource& source,
    detail::ScratchBuffer page, CommandEvent& event, const SessionKey* session) {
    return decode_owning(source, page, event, true, session);
}
detail::ScratchStatus scan_journal_record(const detail::ScratchByteSource& source,
    detail::ScratchBuffer page, const RunIdentity& run, std::uint64_t& ordinal) noexcept {
    CommandEvent result;
    const detail::ReportScratchIoError* failure = nullptr;
    const auto status = decode<false>(source, page, result, failure, &run, false);
    if (status == Status::ok)
        ordinal = std::visit([](const auto& event) { return event.ordinal; }, result);
    return status;
}
} // inline namespace native_order_v9
} // namespace pineforge::native_order
