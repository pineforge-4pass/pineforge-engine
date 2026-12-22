#include "exit_scratch_versions_production.hpp"

#include <pineforge/source/pine_adapter.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge::source::detail {
namespace {

// This positional schema writes logical fields, never object images, padding,
// SessionKey pointers or shared_ptr control blocks.
// All scalars are LE64, doubles preserve their bits, and variable values have
// lengths/tags. Output borrows the caller only during put; input constructs the
// returned value using a fixed byte window. Neither is retained by the provider.
// Version 2 adds the placement admission fact, version 3 Limit::ignore_penetration
// and version 4 pooc_old_exit_cancel_flip. Use fresh per-run scratch; earlier
// positional records are rejected before their fields are decoded.
constexpr std::uint64_t payload_schema = 4;
// Only placements issued by a history execution carry the suffix. Ordinary
// requests, placements, sequence counters and their scratch digests stay v4.
constexpr std::uint64_t history_placement_schema = 5;
// A request or placement that carries a later optional field is a flagged record:
// schema 6, then one flags word with one bit per optional field. No other id
// is used, so no id has two meanings.
//
// Field order of a placement or pending record, fixed:
//   1. the schema word: 4 with no optional field, 5 with the history suffix
//      alone (both keep their earlier bytes), 6 for a flagged record;
//   2. schema 6 only: the flags word;
//   3. the positional fields, with requested_qty_percent after qty_percent and
//      coplaced_stop_over_pyramiding after projection_opposite_market_predecessor
//      only when their respective bits are set; a request's destination
//      follows its anchor only when the destination bit is set;
//   4. history_flag or schema 5: placement_evaluation, history_cancel_close,
//      history_whole_lot_close.
// A flagged record sets at least one of the later bits and no unknown
// bit, and every field it announces holds a set value, so a record has
// exactly one byte form.
constexpr std::uint64_t flagged_placement_schema = 6;
constexpr std::uint64_t history_flag = 1;        // the history suffix
constexpr std::uint64_t coplaced_stop_flag = 2;  // coplaced_stop_over_pyramiding
// Bit 4 named a field that no longer exists; no later field takes it.
constexpr std::uint64_t requested_percent_flag = 8;
constexpr std::uint64_t request_amount_flag = 16;
constexpr std::uint64_t destination_flag = 32;
constexpr std::uint64_t placement_flags = coplaced_stop_flag | requested_percent_flag;
constexpr std::uint64_t later_flags = placement_flags | request_amount_flag | destination_flag;
enum : std::uint64_t {
    sequence_kind = 2, placement_kind = 3, request_kind = 4, pending_kind = 5
};

// These value types expose their complete state for hashing but have no
// restoration API. C++17 explicit instantiation permits naming these members
// without changing their headers/ABI. Keep the typed access local to this codec;
// no layout casts or public mutators that fabricate lifecycle actions.
template<class Tag, auto Member> struct PayloadMember {
    friend auto payload_member(Tag) { return Member; }
};
#define PF_EXIT_PAYLOAD_MEMBER(Tag, Owner, Name) \
    struct Tag { friend auto payload_member(Tag); }; \
    template struct PayloadMember<Tag, &Owner::Name>
PF_EXIT_PAYLOAD_MEMBER(LifecycleDefinition, exit_legs::Lifecycle, definition_);
PF_EXIT_PAYLOAD_MEMBER(LifecycleTarget, exit_legs::Lifecycle, target_);
PF_EXIT_PAYLOAD_MEMBER(LifecycleRevision, exit_legs::Lifecycle, revision_);
PF_EXIT_PAYLOAD_MEMBER(LifecycleGenerations, exit_legs::Lifecycle, generations_);
PF_EXIT_PAYLOAD_MEMBER(LifecycleRetirements, exit_legs::Lifecycle, retired_);
PF_EXIT_PAYLOAD_MEMBER(LifecycleSuspension, exit_legs::Lifecycle, suspension_);
PF_EXIT_PAYLOAD_MEMBER(LifecycleReplay, exit_legs::Lifecycle, last_);
PF_EXIT_PAYLOAD_MEMBER(DefinitionIncarnation, exit_legs::Definition, incarnation_);
PF_EXIT_PAYLOAD_MEMBER(DefinitionRevision, exit_legs::Definition, revision_);
PF_EXIT_PAYLOAD_MEMBER(DefinitionPrices, exit_legs::Definition, value_);
PF_EXIT_PAYLOAD_MEMBER(ExpansionCapture, ReservationExpansion, capture_);
PF_EXIT_PAYLOAD_MEMBER(GrowthOwner, ReservationGrowthSource, reservation_owner_);
#undef PF_EXIT_PAYLOAD_MEMBER

template<class T, class Tag> decltype(auto) member(T& value, Tag tag) {
    return (value.*payload_member(tag));
}

template<class T> struct IsOptional : std::false_type {};
template<class T> struct IsOptional<std::optional<T>> : std::true_type {};
template<class T> struct IsVector : std::false_type {};
template<class T> struct IsVector<std::vector<T>> : std::true_type {};
template<class T> struct IsArray : std::false_type {};
template<class T, std::size_t N> struct IsArray<std::array<T, N>> : std::true_type {};
template<class T> struct IsVariant : std::false_type {};
template<class... T> struct IsVariant<std::variant<T...>> : std::true_type {};
template<class T> struct IsShared : std::false_type {};
template<class T> struct IsShared<std::shared_ptr<T>> : std::true_type {};
template<class T> inline constexpr bool unsupported_payload = false;

template<class Archive, class T> void payload_fields(Archive&, T&);

struct SnapshotRequest {
    const native_order::Request& request;
    const MemlinkRows<std::byte>& openings;
};

class PayloadOutput {
public:
    static constexpr bool reading = false;
    bool has_request_amount = false;
    bool has_requested_percent = false;
    bool has_destination = false;
    const MemlinkRows<std::byte>* openings = nullptr;
    std::optional<pineforge::detail::ReportScratchIoError> failure;
    explicit PayloadOutput(std::uint64_t offset = 0, ScratchBuffer destination = {}) noexcept
        : skip_(offset), destination_(destination) {}

    template<class... T> void operator()(const T&... value) noexcept {
        (payload_fields(*this, value), ...);
    }
    void invalid() noexcept { status = ScratchStatus::programming_error; }
    void opening_bytes() noexcept {
        if (status != ScratchStatus::ok) return;
        const auto count = openings->size();
        if (count > std::numeric_limits<std::uint64_t>::max() - size) return invalid();
        size += count;
        if (skip_ >= count) { skip_ -= count; return; }
        const auto first = static_cast<std::size_t>(skip_);
        const auto copied = std::min(destination_.size, count - first);
        if (copied) {
            try {
                openings->read(first, destination_.data, copied);
            } catch (const pineforge::detail::ReportScratchIoError& error) {
                failure = error;
                status = ScratchStatus::io_error;
                return;
            } catch (...) {
                status = ScratchStatus::io_error;
                return;
            }
            destination_.data += copied;
            destination_.size -= copied;
        }
        skip_ = 0;
    }
    void bytes(const char* data, std::size_t count) noexcept {
        if (status != ScratchStatus::ok) return;
        if (count > std::numeric_limits<std::uint64_t>::max() - size) {
            invalid();
            return;
        }
        size += count;
        if (skip_ >= count) { skip_ -= count; return; }
        const auto copied = std::min<std::size_t>(
            destination_.size, count - static_cast<std::size_t>(skip_));
        if (copied) {
            std::memcpy(destination_.data, data + static_cast<std::size_t>(skip_), copied);
            destination_.data += copied;
            destination_.size -= copied;
        }
        skip_ = 0;
    }
    template<class T> void scalar(const T& value) noexcept {
        if constexpr (std::is_enum_v<T>) {
            scalar(static_cast<std::underlying_type_t<T>>(value));
        } else {
            std::uint64_t word = 0;
            if constexpr (std::is_same_v<T, double>)
                std::memcpy(&word, &value, sizeof(word));
            else
                word = static_cast<std::uint64_t>(value);
            std::array<unsigned char, 8> encoded{};
            for (unsigned i = 0; i < encoded.size(); ++i)
                encoded[i] = static_cast<unsigned char>((word >> (i * 8)) & 0xff);
            bytes(reinterpret_cast<const char*>(encoded.data()), encoded.size());
        }
    }

    std::uint64_t size = 0;
    ScratchStatus status = ScratchStatus::ok;
    bool has_coplaced_field = false;
private:
    std::uint64_t skip_;
    ScratchBuffer destination_;
};

struct PayloadVisit {
    void* context;
    ExitPayloadVisitor emit;
    std::size_t bytes;
};

class PayloadInput {
public:
    static constexpr bool reading = true;
    bool has_request_amount = false;
    bool has_requested_percent = false;
    bool has_destination = false;
    PayloadInput(const CommandScratchStore& store, ScratchHandle handle, std::uint64_t size,
                 const PayloadVisit* visit) noexcept
        : store_(store), handle_(handle), size_(size), visit_(visit) {}
    bool streaming() const noexcept { return visit_ != nullptr; }
    std::optional<std::uint64_t> element;

    template<class... T> void operator()(T&... value) {
        (payload_fields(*this, value), ...);
    }
    [[noreturn]] void invalid() const {
        exit_scratch_failure(ScratchStatus::corrupt);
    }
    // A factory argument here came from storage. Preserve its diagnostic
    // while giving scratch readers the same status as an unknown birth tag.
    template<class Factory, class... Args>
    static auto restore_birth(Factory factory, const Args&... args) {
        try {
            return factory(args...);
        } catch (const std::invalid_argument& error) {
            throw ExitScratchError(error);
        }
    }
    std::uint64_t remaining() const noexcept { return size_ - offset_; }
    bool has_coplaced_field = false;
    void bytes(char* destination, std::size_t count) {
        if (count > remaining()) invalid();
        while (count) {
            if (begin_ == end_) {
                const auto limit = visit_ ? std::clamp<std::size_t>(visit_->bytes, 1, buffer_.size())
                                          : buffer_.size();
                const auto available = static_cast<std::size_t>(
                    std::min<std::uint64_t>(limit, remaining()));
                exit_scratch_check(store_.read(handle_, ScratchField::value, offset_,
                    {buffer_.data(), available}), store_);
                begin_ = 0;
                end_ = available;
            }
            const auto copied = std::min(count, end_ - begin_);
            const auto* data = buffer_.data() + begin_;
            if (visit_) visit_->emit(visit_->context, {offset_, {data, copied}, !destination, element});
            if (destination) {
                std::memcpy(destination, data, copied);
                destination += copied;
            }
            count -= copied;
            begin_ += copied;
            offset_ += copied;
        }
    }
    template<class T> void scalar(T& value) {
        static_assert(std::is_arithmetic_v<T>);
        std::array<unsigned char, 8> encoded{};
        bytes(reinterpret_cast<char*>(encoded.data()), encoded.size());
        std::uint64_t word = 0;
        for (unsigned i = 0; i < encoded.size(); ++i)
            word |= static_cast<std::uint64_t>(encoded[i]) << (i * 8);
        if constexpr (std::is_same_v<T, double>) {
            std::memcpy(&value, &word, sizeof(word));
        } else if constexpr (std::is_signed_v<T>) {
            std::int64_t signed_word = 0;
            std::memcpy(&signed_word, &word, sizeof(word));
            if (signed_word < std::numeric_limits<T>::min()
                || signed_word > std::numeric_limits<T>::max()) invalid();
            value = static_cast<T>(signed_word);
        } else {
            if (word > std::numeric_limits<T>::max()) invalid();
            value = static_cast<T>(word);
        }
    }
    template<class E, class... Values> void enumerated(E& result, Values... allowed) {
        using Raw = std::underlying_type_t<E>;
        static_assert(sizeof...(Values) > 0 && (std::is_same_v<E, Values> && ...));
        Raw raw{};
        scalar(raw);
        if (!((raw == static_cast<Raw>(allowed)) || ...)) invalid();
        result = static_cast<E>(raw);
    }
private:
    const CommandScratchStore& store_;
    ScratchHandle handle_;
    std::uint64_t size_;
    const PayloadVisit* visit_;
    std::uint64_t offset_ = 0;
    std::array<std::byte, 512> buffer_{};
    std::size_t begin_ = 0, end_ = 0;
};

template<std::size_t I = 0, class Archive, class Variant>
void read_variant(Archive& archive, Variant& value, std::uint64_t index) {
    if constexpr (I < std::variant_size_v<Variant>) {
        if (index == I) archive(value.template emplace<I>());
        else read_variant<I + 1>(archive, value, index);
    } else {
        archive.invalid();
    }
}

template<class Archive, class T> void payload_fields(Archive& a, T& v) {
    using V = std::remove_const_t<T>;
    if constexpr (std::is_enum_v<V> && Archive::reading) {
        // This is the stored vocabulary. A new enum field needs its own
        // decoder, even when its underlying integer type is already supported.
        if constexpr (std::is_same_v<V, PineOrderFamily>)
            a.enumerated(v, V::Entry, V::Close, V::CloseAll, V::ExitLimit, V::ExitStop,
                         V::ExitTrail, V::Order, V::Margin, V::Risk);
        else if constexpr (std::is_same_v<V, PineCancellationCause>)
            a.enumerated(v, V::None, V::Replacement, V::Dependency, V::Admission, V::Explicit);
        else if constexpr (std::is_same_v<V, PositionSide>)
            a.enumerated(v, V::FLAT, V::LONG, V::SHORT);
        else if constexpr (std::is_same_v<V, OrderBirthCause>)
            a.enumerated(v, V::Unattributed, V::DirectCommand, V::ChartEvaluation, V::FillEvaluation);
        else if constexpr (std::is_same_v<V, BirthCursorDomain>)
            a.enumerated(v, V::None, V::HistoricalPath, V::MagnifierTicks);
        else if constexpr (std::is_same_v<V, BirthCursorPosition>)
            a.enumerated(v, V::None, V::Point, V::Segment);
        else if constexpr (std::is_same_v<V, compat::pine::HistoricalBirthReach>)
            a.enumerated(v, V::Standard, V::ExtremeWaypoints);
        else if constexpr (std::is_same_v<V, compat::pine::LimitContinuationCause>)
            a.enumerated(v, V::LaterSameOpen, V::FirstHighRecross);
        else if constexpr (std::is_same_v<V, admission::CommandKind>)
            a.enumerated(v, V::Entry, V::Raw, V::Cancel, V::CancelAll);
        else if constexpr (std::is_same_v<V, admission::Checkpoint>)
            a.enumerated(v, V::DefaultGross, V::ExplicitPair, V::TerminalGross);
        else if constexpr (std::is_same_v<V, exit_legs::Leg>)
            a.enumerated(v, V::Stop, V::Limit, V::Trail);
        else if constexpr (std::is_same_v<V, exit_legs::Domain>)
            a.enumerated(v, V::Ordinary, V::FillRecalc, V::Magnifier, V::MagnifierFillRecalc, V::RawTicks);
        else if constexpr (std::is_same_v<V, exit_legs::Phase>)
            a.enumerated(v, V::Observation, V::AfterMargin);
        else if constexpr (std::is_same_v<V, exit_legs::Fold>)
            a.enumerated(v, V::Prefix, V::Continue);
        else if constexpr (std::is_same_v<V, native_order::HostSizedKind>)
            a.enumerated(v, V::Open, V::Close);
        else if constexpr (std::is_same_v<V, native_order::Side>)
            a.enumerated(v, V::Long, V::Short);
        else if constexpr (std::is_same_v<V, native_order::SizeTime>)
            a.enumerated(v, V::AtMatch, V::AtAcceptance);
        else if constexpr (std::is_same_v<V, native_order::SizePrice>)
            a.enumerated(v, V::Resolved, V::Signal, V::SignalOnTick);
        else if constexpr (std::is_same_v<V, native_order::ExecutionGridPolicy>)
            a.enumerated(v, V::SnapToGrid, V::ExplicitUnits);
        else if constexpr (std::is_same_v<V, native_order::ScopeClaim>)
            a.enumerated(v, V::Gross, V::NetOfSiblings);
        else if constexpr (std::is_same_v<V, native_order::ScopeBasis>)
            a.enumerated(v, V::AtMatch, V::AtAcceptance);
        else if constexpr (std::is_same_v<V, native_order::NativeAnchorRounding>)
            a.enumerated(v, V::Raw, V::HalfUp, V::Directional);
        else if constexpr (std::is_same_v<V, native_order::NativeArmVisibility>)
            a.enumerated(v, V::Working, V::PendingUntilArmed);
        else if constexpr (std::is_same_v<V, native_order::NativeArmFirstMatch>)
            a.enumerated(v, V::AtArmPrint, V::AfterArmPrint);
        else if constexpr (std::is_same_v<V, native_order::NativeArmScope>)
            a.enumerated(v, V::OwnerLot, V::Book);
        else if constexpr (std::is_same_v<V, native_order::GroupEffect>)
            a.enumerated(v, V::Cancel, V::Reduce);
        else
            static_assert(unsupported_payload<V>, "exit payload enum values must be enumerated");
    } else if constexpr (std::is_arithmetic_v<V> || std::is_enum_v<V>) {
        static_assert(!std::is_floating_point_v<V> || std::is_same_v<V, double>);
        a.scalar(v);
    } else if constexpr (std::is_same_v<V, std::string>) {
        std::uint64_t size = v.size();
        a(size);
        if constexpr (Archive::reading) {
            if (size > a.remaining() || size > v.max_size()) a.invalid();
            if (a.streaming()) {
                a.bytes(nullptr, static_cast<std::size_t>(size));
                return;
            }
            v.resize(static_cast<std::size_t>(size));
        }
        a.bytes(v.data(), v.size());
    } else if constexpr (IsOptional<V>::value) {
        bool present = v.has_value();
        a(present);
        if constexpr (Archive::reading) {
            if (present) a(v.emplace());
            else v.reset();
        } else if (present) a(*v);
    } else if constexpr (IsShared<V>::value) {
        bool present = static_cast<bool>(v);
        a(present);
        if constexpr (Archive::reading) {
            if (present) {
                auto value = std::make_shared<std::remove_const_t<typename V::element_type>>();
                a(*value);
                v = std::move(value);
            } else v.reset();
        } else if (present) a(*v);
    } else if constexpr (IsVector<V>::value) {
        std::uint64_t size = v.size();
        a(size);
        if constexpr (Archive::reading) {
            // Every supported element has at least one scalar. Bound allocation
            // by the stored bytes before constructing any owning return value.
            if (size > v.max_size() || size > a.remaining() / 8) a.invalid();
            if (a.streaming()) {
                const auto enclosing = a.element;
                for (std::uint64_t index = 0; index < size; ++index) {
                    a.element = index;
                    typename V::value_type value{};
                    a(value);
                }
                a.element = enclosing;
                return;
            }
            v.resize(static_cast<std::size_t>(size));
        }
        for (auto& value : v) a(value);
    } else if constexpr (IsArray<V>::value) {
        for (auto& value : v) a(value);
    } else if constexpr (IsVariant<V>::value) {
        std::uint64_t index = v.index();
        a(index);
        if constexpr (Archive::reading) read_variant(a, v, index);
        else {
            if (v.valueless_by_exception()) { a.invalid(); return; }
            std::visit([&](const auto& value) { a(value); }, v);
        }
    } else if constexpr (std::is_same_v<V, native_order::SessionKey>) {
        if constexpr (Archive::reading) {
            std::string value;
            a(value);
            if (!a.streaming()) v = value;
        } else a(v.string());
    } else if constexpr (std::is_same_v<V, native_order::RunIdentity>) {
        a(v.session_key, v.run_number);
    } else if constexpr (std::is_same_v<V, native_order::RequestHandle>) {
        a(v.run, v.incarnation);
    } else if constexpr (std::is_same_v<V, SnapshotRequest>) {
        a.openings = &v.openings;
        a(v.request);
        a.openings = nullptr;
    } else if constexpr (std::is_same_v<V, native_order::Request>) {
        a(v.intent, v.label, v.comment);
        // A numbered request prefixes its trigger with a call. Without
        // that prefix the trigger and all subsequent fields stay in place.
        constexpr std::uint64_t numbered = std::variant_size_v<native_order::Trigger>;
        if constexpr (Archive::reading) {
            std::uint64_t index = 0;
            a(index);
            if (index == numbered) a(v.call_ordinal, index);
            read_variant(a, v.trigger, index);
        } else {
            if (v.call_ordinal) a(numbered, v.call_ordinal);
            a(v.trigger);
        }
        a(v.capacity, v.owner, v.group, v.anchor);
        if (a.has_destination) {
            if constexpr (Archive::reading) v.destination = native_order::PathPoint{};
            a(*v.destination);
        } else if constexpr (Archive::reading) {
            v.destination.reset();
        }
        if (a.has_request_amount) a(v.fill_priority.open, v.fill_priority.path);
    } else if constexpr (std::is_same_v<V, native_order::PathPoint>) {
        a(v.interval_index, v.sub_index, v.slot);
    } else if constexpr (std::is_same_v<V, native_order::Transact>) {
        a(v.signed_units);
        if (a.has_request_amount) a(v.roundoff);
    } else if constexpr (std::is_same_v<V, native_order::Market>) {
        // Preserve the old empty marker's word in amount records.
        std::uint64_t reserved = 0;
        if (a.has_request_amount) a(reserved);
    } else if constexpr (std::is_same_v<V, native_order::ReverseTo>) {
        a(v.signed_units);
    } else if constexpr (std::is_same_v<V, native_order::Reduce>) {
        a(v.size);
    } else if constexpr (std::is_same_v<V, native_order::ExplicitUnits>) {
        a(v.units);
    } else if constexpr (std::is_same_v<V, native_order::ScopeFraction>) {
        a(v.fraction, v.claim, v.basis);
    } else if constexpr (std::is_same_v<V, native_order::HostSized>) {
        a(v.kind, v.side);
    } else if constexpr (std::is_same_v<V, native_order::Sized>) {
        a(v.side, v.basis, v.time, v.price, v.grid_policy, v.reserve_percent_fee);
    } else if constexpr (std::is_same_v<V, native_order::CashValue>) {
        a(v.cash);
    } else if constexpr (std::is_same_v<V, native_order::EquityFraction>) {
        a(v.fraction);
    } else if constexpr (std::is_same_v<V, native_order::Limit>) {
        a(v.price, v.fill_through, v.ignore_penetration);
    } else if constexpr (std::is_same_v<V, native_order::Stop>) {
        a(v.price);
    } else if constexpr (std::is_same_v<V, native_order::StopLimit>) {
        a(v.stop, v.limit);
    } else if constexpr (std::is_same_v<V, native_order::Trail>) {
        a(v.offset, v.arm_price, v.ticks, v.best_seed);
    } else if constexpr (std::is_same_v<V, native_order::TrailTicks>) {
        a(v.ticks);
    } else if constexpr (std::is_same_v<V, native_order::FromOwnerFill>) {
        a(v.offset, v.ticks, v.rounding);
    } else if constexpr (std::is_same_v<V, native_order::WaitForApplied>) {
        a(v.parent, v.visibility, v.first_match, v.scope);
    } else if constexpr (std::is_same_v<V, native_order::BindOpening>) {
        a(v.opening, v.cycle);
    } else if constexpr (std::is_same_v<V, native_order::BindOpenings>) {
        if constexpr (Archive::reading) {
            a(v.openings);
        } else {
            if (a.openings) a.opening_bytes();
            else a(v.openings);
        }
        a(v.cycle);
    } else if constexpr (std::is_same_v<V, native_order::BindCohort>) {
        a(v.cohort.value);
    } else if constexpr (std::is_same_v<V, native_order::Member>) {
        a(v.group, v.cohort, v.effect);
    } else if constexpr (std::is_same_v<V, PlacementSnapshot>) {
        a(v.family, v.source_id, v.from_entry, v.comment, v.oca_name, v.oca_type, v.qty_type,
          v.requested_qty, v.projection_remaining_qty, v.qty_percent);
        if (a.has_requested_percent) {
            a(v.requested_qty_percent);
            if (std::isnan(v.requested_qty_percent)) a.invalid();
        }
        a(v.is_long, v.immediately, v.opening, v.filled_exit, v.deferred_cohort, v.reservation_deferred_to_pending_entry,
          v.void_issue, v.void_global_issue, v.pending_bound_exit);
        // Keep the offsets of later fields in existing scratch records.
        bool retired_close_word = false;
        bool retired_reservation_word = false;
        a(v.per_entry_origin, v.per_entry_units, v.crosses_zero, v.follow_up_fill, v.waypoint_margin_call,
          v.fixed_exit_reservation, v.frozen_market_instruction, v.frozen_market_own_units,
          v.frozen_market_transaction_units, v.frozen_market_targeted_close,
          v.frozen_market_target_was_long, v.direction_gate, v.affordability_policy_active,
          v.affordability_close_only, v.rounded_signal_cost_close_only,
          retired_close_word, v.reverse_to, v.replaced_opening,
          v.replacement_predecessor_market, v.terms_priced_reverse, v.frozen_reversal_transaction,
          v.opening_at_placement, v.sequential_group, v.sequential_rank, v.has_full_entry_bracket,
          v.paired_reversal_parent, v.preserved_by_close_all, v.preserved_close_all_bar,
          v.bracket_origin, v.fresh_origin_bypass, v.source_sequence, v.command_ordinal, v.placement_open_epoch,
          v.command_sequence, v.close_callsite_token, v.close_batch_calls, v.close_first_id,
          v.send_close, v.short_margin_per_price_unit, retired_reservation_word,
          v.send_close_equity, v.close_retire_ledger_whole, v.long_margin_per_price_unit,
          v.placement_script_open_ms, v.placement_sub_open_ms, v.projection_created_bar,
          v.projection_created_bar_pinned, v.projection_position_side, v.projection_after_close,
          v.pooc_old_exit_cancel_flip, v.close_first_entry, v.signal_price_refused, v.projection_over_pyramiding,
          v.projection_opposite_market_predecessor);
        if (a.has_coplaced_field) {
            a(v.coplaced_stop_over_pyramiding);
            if (!v.coplaced_stop_over_pyramiding) a.invalid();
        }
        a(v.projection_predecessor,
          v.chain_origin_sequence, v.recreated_after_named_cancelled_entry_incarnation,
          v.named_cancel_surviving_exit_incarnation, v.retained_parent_topology,
          v.defer_until_post_parent_calculation, v.projection_predecessor_market,
          v.projection_predecessor_exit, v.projection_created_during_coof,
          v.projection_coof_at_terminal, v.projection_coof_mid_bar, v.forced_execution_price,
          v.forced_waypoint_print, v.coof_open_stop_next_waypoint,
          v.projection_default_stop_equity, v.projection_default_stop_signal_close,
          v.projection_explicit_equity, v.projection_explicit_signal_close,
          v.projection_affordability_equity, v.projection_affordability_signal_price,
          v.projection_affordability_held_qty, v.sizing, v.exit_levels, v.trail_activation_level,
          v.retained_trail_best, v.market_admission, v.birth, v.birth_reach, v.leg_activation,
          v.exit_activation, v.legs, v.restored_after_margin, v.reservation_expansion,
          v.reservation_growth_source, v.reservation_growth_owner_incarnation,
          v.stop_limit_activated, v.coof_cascade_seg_i, v.coof_cascade_inflight_fires,
          v.paired_flat_market_candidate, v.paired_flat_market_own_qty,
          v.paired_flat_market_signal_close, v.paired_flat_market_signal_equity,
          v.paired_flat_market_signal_margin_pct, v.paired_flat_market_signal_pointvalue,
          v.paired_flat_market_signal_fx, v.paired_flat_market_peer_seq,
          v.paired_flat_market_transaction_qty, v.signal_close_mc_bar,
          v.signal_close_mc_entry_incarnation, v.signal_close_mc_fill_seq,
          v.signal_close_mc_remaining_qty, v.pooc_global_full_exit_dynamic_qty,
          v.pooc_global_full_exit_tracks_bound_adds, v.pooc_global_full_exit_bound_add,
          v.cancellation);
    } else if constexpr (std::is_same_v<V, PineExitLevels>) {
        a(v.limit, v.stop, v.trail_points, v.trail_offset, v.trail_price,
          v.profit_ticks, v.loss_ticks);
    } else if constexpr (std::is_same_v<V, PineSizingSnapshot>) {
        a(v.equity, v.price, v.fx, v.mark, v.frozen_units, v.at_fill, v.strategy_equity);
    } else if constexpr (std::is_same_v<V, PineCancellationReceipt>) {
        a(v.cause, v.state, v.close_claim_release, v.source_incarnation, v.source_sequence,
          v.target_incarnation, v.target_owner, v.target_revision,
          v.close_claim_consumed, v.close_claim_retired);
    } else if constexpr (std::is_same_v<V, OrderBirth>) {
        auto cause = v.cause();
        auto bar = v.bar();
        auto timestamp = v.timestamp();
        auto domain = v.cursor().domain();
        auto position = v.cursor().position();
        auto index = v.cursor().index();
        auto count = v.cursor().count();
        auto price = v.cursor_price();
        auto first = v.first_fill();
        auto last = v.last_fill();
        auto evaluation = v.evaluation_ordinal();
        a(cause, bar, timestamp, domain, position, index, count, price, first, last, evaluation);
        if constexpr (Archive::reading) {
            if (cause != OrderBirthCause::FillEvaluation) {
                // A non-fill factory discards these fields. Check the exact bytes it would write.
                const OrderBirth empty;
                const auto empty_price = empty.cursor_price();
                if (domain != empty.cursor().domain() || position != empty.cursor().position()
                    || index != empty.cursor().index() || count != empty.cursor().count()
                    || std::memcmp(&price, &empty_price, sizeof(price)) != 0
                    || first != 0 || last != 0 || evaluation != 0
                    || (cause == OrderBirthCause::Unattributed
                        && (bar != empty.bar() || timestamp != empty.timestamp()))) a.invalid();
            }
            switch (cause) {
            case OrderBirthCause::Unattributed: v = {}; break;
            case OrderBirthCause::DirectCommand:
                v = OrderBirth::direct_command(bar, timestamp); break;
            case OrderBirthCause::ChartEvaluation:
                v = OrderBirth::chart_evaluation(bar, timestamp); break;
            case OrderBirthCause::FillEvaluation: {
                BirthCursor cursor;
                if (position == BirthCursorPosition::None) {
                    if (domain != BirthCursorDomain::None || index != -1 || count != 0) a.invalid();
                } else if (position == BirthCursorPosition::Point) {
                    cursor = a.restore_birth(BirthCursor::point, domain, index, count);
                } else if (position == BirthCursorPosition::Segment) {
                    cursor = a.restore_birth(BirthCursor::segment, domain, index, count);
                } else a.invalid();
                v = a.restore_birth(OrderBirth::fill_evaluation,
                    bar, timestamp, cursor, price, first, last, evaluation); break;
            }
            default: a.invalid();
            }
        }
    } else if constexpr (std::is_same_v<V, ExitLegActivation>) {
        if constexpr (Archive::reading) {
            std::optional<ExitLegActivationBounds> bounds;
            a(bounds);
            try {
                if (bounds) v.bind(*bounds);
                else v.unbind();
            } catch (const std::invalid_argument&) {
                a.invalid();
            }
        } else a(v.bounds());
    } else if constexpr (std::is_same_v<V, ExitLegActivationBounds>) {
        a(v.position_cycle, v.stop_first_bar, v.limit_first_bar);
    } else if constexpr (std::is_same_v<V, compat::pine::ExitActivationPolicy>) {
        if constexpr (Archive::reading) {
            std::optional<compat::pine::ExitPlacementEvidence> evidence;
            a(evidence);
            try {
                v = evidence ? V(*evidence) : V{};
            } catch (const std::invalid_argument&) {
                a.invalid();
            }
        } else a(v.evidence());
    } else if constexpr (std::is_same_v<V, compat::pine::ExitPlacementEvidence>) {
        a(v.position_cycle, v.entry_bar, v.direction, v.cursor_price,
          v.stop_level, v.limit_level, v.limit_continuation);
    } else if constexpr (std::is_same_v<V, compat::pine::LimitContinuation>) {
        a(v.cause, v.observed_fill_sequence);
    } else if constexpr (std::is_same_v<V, ReservationExpansion>) {
        a(member(v, ExpansionCapture{}));
    } else if constexpr (std::is_same_v<V, ReservationExpansionCapture>) {
        a(v.position_cycle, v.side, v.first_later_admission);
        if constexpr (Archive::reading) {
            // The capture retains neither the receiver nor the original capacity.
            if (v.position_cycle <= 0
                || (v.side != PositionSide::LONG && v.side != PositionSide::SHORT)
                || v.first_later_admission == 0) a.invalid();
        }
    } else if constexpr (std::is_same_v<V, ReservationGrowthSource>) {
        a(member(v, GrowthOwner{}));
        if constexpr (Archive::reading) {
            // Only the receiver of assign_capture(source, receiver) is stored.
            if (v.reservation_owner() == 0) a.invalid();
        }
    } else if constexpr (std::is_same_v<V, admission::Draft>) {
        if constexpr (Archive::reading) {
            std::shared_ptr<const admission::CommandObservation> observation;
            std::optional<admission::ReviewReceipt> review;
            std::optional<admission::SizingRevision> sizing;
            a(observation, review, sizing);
            try {
                if (observation) v.bind(std::move(observation));
                if (review) v.reviewed(*review);
                if (sizing) v.sizing_revised(*sizing);
            } catch (const std::logic_error&) {
                a.invalid();
            }
        } else {
            a(v.observation(), v.review(), v.sizing_revision());
        }
    } else if constexpr (std::is_same_v<V, admission::CommandObservation>) {
        a(v.command, v.kind, v.birth, v.id, v.requested_quantity, v.quantity_type,
          v.buy, v.prices, v.oca_name, v.oca_type, v.configuration, v.bar,
          v.placement_side, v.placement_cycle, v.prior_close_quantity, v.held_quantity,
          v.held_entries, v.realized_equity, v.placement_equity, v.signal_close,
          v.quantized_fixed_quantity, v.original_sizing, v.explicit_equity, v.explicit_price);
    } else if constexpr (std::is_same_v<V, admission::Configuration>) {
        a(v.process_on_close, v.calc_on_fills, v.magnifier, v.fill_recalculation, v.scheduler,
          v.slippage, v.pyramiding, v.default_quantity_type, v.default_quantity_value,
          v.long_margin, v.short_margin, v.commission_value, v.commission_type,
          v.pointvalue, v.fx, v.quantity_step, v.mintick, v.risk_direction, v.loss_days_limit,
          v.drawdown_limit, v.intraday_loss_limit, v.position_limit, v.fill_cap_active, v.risk_halted);
    } else if constexpr (std::is_same_v<V, admission::PriceRequest>) {
        a(v.limit, v.stop);
    } else if constexpr (std::is_same_v<V, admission::SizingObservation>) {
        a(v.quantity, v.equity, v.price, v.mark, v.fx);
    } else if constexpr (std::is_same_v<V, admission::ReviewReceipt>) {
        a(v.sequence, v.checkpoint, v.bar, v.target_command);
    } else if constexpr (std::is_same_v<V, admission::SizingRevision>) {
        a(v.sequence, v.cause_fill, v.bar, v.target_command);
    } else if constexpr (std::is_same_v<V, exit_legs::Lifecycle>) {
        a(member(v, LifecycleTarget{}), member(v, LifecycleRevision{}),
          member(v, LifecycleDefinition{}));
        if constexpr (Archive::reading) {
            const auto target = v.target();
            if (target.owner < 0 || target.incarnation != v.current_definition().incarnation())
                a.invalid();
        }
        a(member(v, LifecycleGenerations{}), member(v, LifecycleRetirements{}),
          member(v, LifecycleSuspension{}), member(v, LifecycleReplay{}));
    } else if constexpr (std::is_same_v<V, exit_legs::Definition>) {
        a(member(v, DefinitionIncarnation{}), member(v, DefinitionRevision{}),
          member(v, DefinitionPrices{}));
    } else if constexpr (std::is_same_v<V, exit_legs::Prices>) {
        a(v.limit_price, v.stop_price, v.trail_points, v.trail_price,
          v.trail_offset, v.profit_ticks, v.loss_ticks);
    } else if constexpr (std::is_same_v<V, exit_legs::Target>) {
        a(v.incarnation, v.owner);
    } else if constexpr (std::is_same_v<V, exit_legs::Frame>) {
        a(v.event, v.bar, v.domain, v.phase);
    } else if constexpr (std::is_same_v<V, exit_legs::Retirement>) {
        a(v.generation, v.cause);
    } else if constexpr (std::is_same_v<V, exit_legs::Barrier>) {
        a(v.requested, v.target, v.revision);
    } else if constexpr (std::is_same_v<V, exit_legs::ObservationWindow>) {
        a(v.excluded, v.best, v.prefix);
    } else if constexpr (std::is_same_v<V, exit_legs::Replacement>) {
        a(v.queue_predecessor, v.revival_definition, v.release);
    } else if constexpr (std::is_same_v<V, exit_legs::Suspension>) {
        a(v.cause, v.legs, v.hold, v.revival_definition, v.replacement, v.window);
    } else if constexpr (std::is_same_v<V, exit_legs::Action>) {
        a(v.target, v.expected_revision, v.cause, v.operation);
    } else if constexpr (std::is_same_v<V, exit_legs::BindOwner>) {
        a(v.owner);
    } else if constexpr (std::is_same_v<V, exit_legs::Suspend>) {
        a(v.legs, v.hold, v.window, v.retire);
    } else if constexpr (std::is_same_v<V, exit_legs::StageReplacement>) {
        a(v.relation);
    } else if constexpr (std::is_same_v<V, exit_legs::Restore>
                      || std::is_same_v<V, exit_legs::Cancel>) {
        a(v.legs);
    } else if constexpr (std::is_same_v<V, exit_legs::CompleteBarrier>) {
        a(v.completed, v.requested);
    } else if constexpr (std::is_same_v<V, exit_legs::Observe>) {
        a(v.high, v.low, v.direction, v.fold);
    } else if constexpr (std::is_empty_v<V>) {
        // Quantity-free intents and marker alternatives have no fields.
    } else {
        static_assert(unsupported_payload<V>, "exit payload fields must be enumerated");
    }
}

template<class T> bool has_history_placement(const T&) noexcept { return false; }
bool has_history_placement(const PlacementSnapshot& v) noexcept {
    return v.sizing.placement_evaluation != 0;
}
template<class T> bool has_coplaced_stop(const T&) noexcept { return false; }
bool has_coplaced_stop(const PlacementSnapshot& v) noexcept {
    return v.coplaced_stop_over_pyramiding;
}
template<class Archive, class T> void history_placement_fields(Archive& a, T& v) {
    if constexpr (std::is_same_v<std::remove_const_t<T>, PlacementSnapshot>) {
        a(v.sizing.placement_evaluation, v.history_cancel_close, v.history_whole_lot_close);
        if (!v.sizing.placement_evaluation) a.invalid();
    }
}

template<class T> bool has_requested_percent(const T&) noexcept { return false; }
bool has_requested_percent(const PlacementSnapshot& v) noexcept {
    return !std::isnan(v.requested_qty_percent);
}
// One bit per optional field the value carries; zero for every other value.
template<class T> std::uint64_t optional_field_flags(const T& v) noexcept {
    return (has_history_placement(v) ? history_flag : 0)
        | (has_coplaced_stop(v) ? coplaced_stop_flag : 0)
        | (has_requested_percent(v) ? requested_percent_flag : 0);
}
std::uint64_t optional_field_flags(const native_order::Request& v) noexcept {
    const auto* amount = std::get_if<native_order::Transact>(&v.intent);
    const auto amount_flag = (v.fill_priority.open || v.fill_priority.path || (amount && amount->roundoff != 0.0))
        ? request_amount_flag : 0;
    return amount_flag | (v.destination ? destination_flag : 0);
}
std::uint64_t optional_field_flags(const SnapshotRequest& v) noexcept {
    return optional_field_flags(v.request);
}

template<class... T> class PayloadSource final : public ScratchByteSource {
public:
    explicit PayloadSource(const T&... values) : values_(values...) {
        PayloadOutput output;
        emit(output);
        exit_scratch_check(output.status);
        size_ = output.size;
    }
    std::uint64_t size() const noexcept override { return size_; }
    const pineforge::detail::ReportScratchIoError* carried_failure() const noexcept override {
        return failure_ ? &*failure_ : nullptr;
    }
    ScratchStatus read(std::uint64_t offset, ScratchBuffer destination) const noexcept override {
        if (offset > size_ || destination.size > size_ - offset
            || (destination.size && !destination.data))
            return ScratchStatus::programming_error;
        PayloadOutput output(offset, destination);
        emit(output);
        failure_ = output.failure;
        return output.status;
    }
private:
    void emit(PayloadOutput& output) const noexcept {
        std::apply([&](const auto&... value) {
            const std::uint64_t flags = (std::uint64_t{0} | ... | optional_field_flags(value));
            const bool history = (flags & history_flag) != 0;
            output.has_coplaced_field = (flags & coplaced_stop_flag) != 0;
            output.has_requested_percent = (flags & requested_percent_flag) != 0;
            output.has_request_amount = (flags & request_amount_flag) != 0;
            output.has_destination = (flags & destination_flag) != 0;
            // Schema 4 and 5 records keep their earlier bytes; only a later
            // field makes a flagged record.
            if (flags & later_flags) output(flagged_placement_schema, flags);
            else output(history ? history_placement_schema : payload_schema);
            output(value...);
            if (history) (history_placement_fields(output, value), ...);
        }, values_);
    }
    std::tuple<const T&...> values_;
    std::uint64_t size_ = 0;
    mutable std::optional<pineforge::detail::ReportScratchIoError> failure_;
};

template<class... T> void decode_payload(const CommandScratchStore& store, ScratchHandle version,
        std::uint64_t kind, const PayloadVisit* visit, T&... values) {
    ScratchRecordInfo info{};
    exit_scratch_check(store.point(version, info), store);
    ExitScratchKeyWords words{};
    if (info.key_bytes != sizeof(words))
        exit_scratch_failure(ScratchStatus::programming_error);
    exit_scratch_check(store.read(version, ScratchField::key, 0,
        {reinterpret_cast<std::byte*>(words.data()), sizeof(words)}), store);
    if (words[0] == 0 || words[1] != kind || words[3] != 0
        || (kind == sequence_kind ? words[2] != 0 : words[2] == 0))
        exit_scratch_failure(ScratchStatus::programming_error);
    PayloadInput input(store, version, info.value_bytes, visit);
    std::uint64_t schema = 0;
    input(schema);
    const bool placement_record = kind == placement_kind || kind == pending_kind;
    std::uint64_t flags = 0;
    const bool has_request = kind == request_kind || kind == pending_kind;
    if ((placement_record || has_request) && schema == flagged_placement_schema) {
        input(flags);
        const auto allowed = (placement_record ? history_flag | placement_flags : 0)
            | (has_request ? request_amount_flag | destination_flag : 0);
        if (!(flags & later_flags) || (flags & ~allowed)) input.invalid();
    } else if (placement_record && schema == history_placement_schema) {
        flags = history_flag;
    } else if (schema != payload_schema) {
        input.invalid();
    }
    const bool history = (flags & history_flag) != 0;
    input.has_coplaced_field = (flags & coplaced_stop_flag) != 0;
    input.has_requested_percent = (flags & requested_percent_flag) != 0;
    input.has_request_amount = (flags & request_amount_flag) != 0;
    input.has_destination = (flags & destination_flag) != 0;
    input(values...);
    if (history) (history_placement_fields(input, values), ...);
    if (input.remaining()) input.invalid();
}

template<class... T> void read_payload(const CommandScratchStore& store, ScratchHandle version,
                                      std::uint64_t kind, T&... values) {
    decode_payload(store, version, kind, nullptr, values...);
}

template<class... T> std::uint64_t put_version(CommandScratchStore& store,
        std::uint64_t scope, std::uint64_t kind, const T&... values) {
    if (!scope) exit_scratch_failure(ScratchStatus::programming_error);
    ExitScratchContext context{store, {}};
    const ExitScratchKey counter_key(scope, sequence_kind);
    const auto counter = exit_scratch_seek(context, counter_key);
    std::uint64_t sequence = 0;
    if (counter && exit_scratch_words(context, counter)
            == ExitScratchKeyWords{scope, sequence_kind, 0, 0})
        read_payload(store, counter, sequence_kind, sequence);
    if (sequence == std::numeric_limits<std::uint64_t>::max())
        exit_scratch_failure(ScratchStatus::programming_error);
    ++sequence;
    const PayloadSource<std::uint64_t> counter_value(sequence);
    const PayloadSource<T...> payload(values...);
    const ExitScratchKey key(scope, kind, sequence);
    ScratchHandle version = 0;
    exit_scratch_edit(context, [&] {
        ScratchHandle ignored = 0;
        auto status = store.put(counter_key, counter_value, ignored);
        if (status == ScratchStatus::ok) status = store.put(key, payload, version);
        return status;
    });
    return version;
}

template<class... T> std::uint64_t put_request_version(CommandScratchStore& store,
        std::size_t owner_bytes, std::size_t& peak, std::uint64_t scope, std::uint64_t kind,
        const native_order::Request& request,
        const T&... rest) {
    const auto* owner = std::get_if<native_order::BindOpenings>(&request.owner);
    if (!owner || !owner->external_openings)
        return put_version(store, scope, kind, request, rest...);

    // put's byte source may not read its own store. Snapshot the external
    // handles before put; the positional codec already round-trips inline ones.
    const auto count = owner->external_openings->count();
    if (!owner->openings.empty() || count > owner->openings.max_size())
        exit_scratch_failure(ScratchStatus::programming_error);
    MemlinkRows<std::byte> snapshot(owner_bytes, ::pineforge::detail::Store::owners);
    const auto word = [&](std::uint64_t value) {
        std::array<std::byte, 8> bytes;
        PayloadOutput out(0, {bytes.data(), bytes.size()});
        out.scalar(value);
        snapshot.append(bytes.data(), bytes.size());
    };
    word(count);
    for (std::uint64_t i = 0; i < count; ++i) {
        native_order::RequestHandle handle;
        exit_scratch_check(owner->external_openings->opening_at(i, handle));
        const auto& key = handle.run.session_key.string();
        word(key.size());
        snapshot.append(reinterpret_cast<const std::byte*>(key.data()), key.size());
        word(handle.run.run_number);
        word(handle.incarnation);
    }
    peak = std::max(peak, snapshot.resident_bytes());
    return put_version(store, scope, kind, SnapshotRequest{request, snapshot}, rest...);
}

} // namespace

void charge_snapshot(std::size_t& remaining, const native_order::Request* request,
                     const PlacementSnapshot* placement, const std::string* key) {
    const auto size = key
        ? PayloadSource(*request, *placement, *key).size()
        : request ? PayloadSource(*request).size() : PayloadSource(*placement).size();
    if (size > remaining)
        throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
            {{"resource", "sequence_data"}}, "pending snapshot payload too large");
    remaining -= static_cast<std::size_t>(size);
}

void visit_exit_payload(ExitScratchContext& context, ScratchHandle version,
                        const CacheDefaults::LinkWindows& policy, void* opaque, ExitPayloadVisitor visitor) {
    exit_scratch_check_teardown(context);
    if (!visitor) exit_scratch_failure(ScratchStatus::programming_error);
    const PayloadVisit visit{opaque, visitor, policy.exit_window_bytes};
    const auto kind = exit_scratch_words(context, version)[1];
    native_order::Request request;
    PlacementSnapshot placement;
    std::string key;
    switch (kind) {
    case request_kind:
        return decode_payload(context.store, version, kind, &visit, request);
    case placement_kind:
        return decode_payload(context.store, version, kind, &visit, placement);
    case pending_kind:
        return decode_payload(context.store, version, kind, &visit, request, placement, key);
    default:
        exit_scratch_failure(ScratchStatus::programming_error);
    }
}

std::uint64_t ExitScratchVersionsProduction::placement(
        std::uint64_t scope, const PlacementSnapshot& value) {
    check_teardown_failure();
    return put_version(store_, scope, placement_kind, value);
}

PlacementSnapshot ExitScratchVersionsProduction::placement(std::uint64_t version) const {
    check_teardown_failure();
    PlacementSnapshot value;
    read_payload(store_, version, placement_kind, value);
    return value;
}

std::uint64_t ExitScratchVersionsProduction::request(
        std::uint64_t scope, const native_order::Request& value) {
    check_teardown_failure();
    return put_request_version(store_, owner_bytes_, binding_peak_, scope, request_kind, value);
}

native_order::Request ExitScratchVersionsProduction::request(std::uint64_t version) const {
    check_teardown_failure();
    native_order::Request value;
    read_payload(store_, version, request_kind, value);
    return value;
}

std::uint64_t ExitScratchVersionsProduction::pending(std::uint64_t scope,
        const native_order::Request& request, const PlacementSnapshot& placement,
        const std::string& key) {
    check_teardown_failure();
    return put_request_version(store_, owner_bytes_, binding_peak_, scope, pending_kind,
                               request, placement, key);
}

void ExitScratchVersionsProduction::pending(std::uint64_t version,
        native_order::Request& request, PlacementSnapshot& placement, std::string& key) const {
    check_teardown_failure();
    native_order::Request saved_request;
    PlacementSnapshot saved_placement;
    std::string saved_key;
    read_payload(store_, version, pending_kind, saved_request, saved_placement, saved_key);
    request = std::move(saved_request);
    placement = std::move(saved_placement);
    key = std::move(saved_key);
}

native_order::Owner ExitScratchVersionsProduction::freeze_openings(
        const native_order::RunIdentity& run, std::int64_t cycle, std::uint64_t count,
        void* context, OpeningReader read) {
    check_teardown_failure();
    if (!read || cycle <= 0)
        exit_scratch_failure(ScratchStatus::programming_error);
    // Both representations are immutable snapshots independent of the
    // scratch scope. StoredOpeningRange preserves input order and duplicates.
    native_order::BindOpenings owner;
    owner.cycle = cycle;
    if (count > owner.openings.max_size())
        exit_scratch_failure(ScratchStatus::programming_error);
    std::shared_ptr<native_order::StoredOpeningRange> external;
    if (count > owner_bytes_ / sizeof(native_order::RequestHandle))
        external = std::make_shared<native_order::StoredOpeningRange>();
    else
        owner.openings.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t index = 0; index < count; ++index) {
        native_order::RequestHandle handle;
        exit_scratch_check(read(context, index, handle), store_);
        if (handle.run != run || !handle.incarnation)
            exit_scratch_failure(ScratchStatus::programming_error);
        if (external) external->append(handle);
        else owner.openings.push_back(handle);
    }
    owner.external_openings = std::move(external);
    return native_order::Owner{std::move(owner)};
}

void ExitScratchVersionsProduction::release_scope(std::uint64_t scope) noexcept {
    exit_scratch_erase_scope_noexcept(
        store_, scope, sequence_kind, pending_kind, teardown_failure_);
}

} // namespace pineforge::source::detail
