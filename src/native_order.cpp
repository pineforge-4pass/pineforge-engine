#include <pineforge/native_order.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/detail/disk_id_table.hpp>
#include <pineforge/detail/native_rows.hpp>
#include <pineforge/detail/scratch_errors.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/scratch_slab.hpp>
#include <pineforge/detail/journal_codec.hpp>
#include "native_journal_codec.hpp"
#include "native_opening_membership.hpp"
#include "run_results_errors.hpp"

#include "optional_window.hpp"
#include "read_through_window.hpp"
#include <pineforge/native_host.hpp>
#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include "native_matching.hpp" // Price grids share the matcher's value-only geometry.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <variant>
namespace pineforge::native_order {
inline namespace native_order_v9 {

namespace {
using ReadStatus = detail::ScratchStatus;

// A synchronous throwing consumer owns the slot. No failure survives outside
// that operation; nested operations restore the previous slot on every exit.
// The noexcept readers never publish a thread-wide remembered failure.
class OpeningFailureScope {
public:
    OpeningFailureScope() noexcept : previous_(current_) { current_ = this; }
    ~OpeningFailureScope() { current_ = previous_; }
    OpeningFailureScope(const OpeningFailureScope&) = delete;
    OpeningFailureScope& operator=(const OpeningFailureScope&) = delete;

    static void remember(const std::exception& error) noexcept {
        if (!current_) return;
        const auto* typed = dynamic_cast<const RunFailureInfo*>(&error);
        if (dynamic_cast<const std::bad_alloc*>(&error)
            || (typed && typed->run_failure_code() == RunFailureCode::out_of_memory))
            current_->allocation_failed_ = true;
    }
    void rethrow_if_failed() const {
        if (allocation_failed_) throw detail::scratch_out_of_memory_failure();
    }
private:
    inline static thread_local OpeningFailureScope* current_ = nullptr;
    OpeningFailureScope* const previous_;
    bool allocation_failed_ = false;
};

template<class Operation>
auto with_opening_failure(Operation operation) -> decltype(operation()) {
    OpeningFailureScope failure;
    try {
        auto result = operation();
        // Consult the operation's cause before interpreting its bare status.
        failure.rethrow_if_failed();
        return result;
    } catch (const std::bad_alloc&) {
        throw detail::scratch_out_of_memory_failure();
    }
}

struct OpeningFile {
    detail::ScratchFile storage;
    OpeningFile() = default;
    OpeningFile(const OpeningFile&) = delete;
    OpeningFile& operator=(const OpeningFile&) = delete;
    ReadStatus open(const std::string& directory) noexcept {
        try {
            storage.set_directory(directory);
            storage.open("pineforge-openings");
            return ReadStatus::ok;
        } catch (const std::exception& error) {
            OpeningFailureScope::remember(error);
            return ReadStatus::io_error;
        } catch (...) {
            return ReadStatus::io_error;
        }
    }
};

ReadStatus write_opening_word(detail::ScratchFile& file, std::uint64_t index,
                             std::uint64_t value) noexcept {
    if (index > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) / 8)
        return ReadStatus::programming_error;
    std::array<unsigned char, 8> bytes{};
    for (unsigned i = 0; i != 8; ++i)
        bytes[i] = static_cast<unsigned char>(value >> (i * 8));
    try {
        file.write(index * 8, bytes.data(), bytes.size());
    } catch (const std::exception& error) {
        OpeningFailureScope::remember(error);
        return ReadStatus::io_error;
    } catch (...) {
        return ReadStatus::io_error;
    }
    return ReadStatus::ok;
}

ReadStatus read_opening_word(const detail::ScratchFile& file, std::uint64_t index,
                            std::uint64_t& value) noexcept {
    if (index > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) / 8)
        return ReadStatus::programming_error;
    std::array<unsigned char, 8> bytes{};
    try {
        file.read(index * 8, bytes.data(), bytes.size());
    } catch (const std::exception& error) {
        OpeningFailureScope::remember(error);
        return ReadStatus::io_error;
    } catch (...) {
        return ReadStatus::io_error;
    }
    value = 0;
    for (unsigned i = 0; i != 8; ++i)
        value |= static_cast<std::uint64_t>(bytes[i]) << (i * 8);
    return ReadStatus::ok;
}

class FrozenOpenings final : public OpeningReadback {
public:
    FrozenOpenings(RunIdentity run, std::uint64_t count) noexcept
        : run_(run), count_(count) {}
    std::uint64_t count() const noexcept override { return count_; }
    ReadStatus opening_at(std::uint64_t index, RequestHandle& out) const noexcept override {
        if (index >= count_) return ReadStatus::not_found;
        std::uint64_t incarnation = 0;
        const auto status = read_opening_word(file.storage, index, incarnation);
        if (status == ReadStatus::ok) out = RequestHandle{run_, incarnation};
        return status;
    }
    OpeningFile file;
private:
    RunIdentity run_;
    std::uint64_t count_;
};
} // namespace

StoredOpeningRange::StoredOpeningRange() = default;
StoredOpeningRange::~StoredOpeningRange() = default;

void StoredOpeningRange::append(const RequestHandle& handle) {
    static_assert(std::is_trivially_copyable_v<RequestHandle>);
    if (!size_) first_ = handle;
    else {
        if (size_ > std::numeric_limits<std::uint64_t>::max() / sizeof(handle))
            throw detail::ScratchIoError(EFBIG, "native opening extent exhausted");
        if (!file_) {
            auto file = std::make_unique<detail::ScratchFile>();
            file->bound_cache();
            file->open("pineforge-opening-range");
            file_ = std::move(file);
        }
        file_->write((size_ - 1) * sizeof(handle), &handle, sizeof(handle));
    }
    ++size_;
}

ReadStatus StoredOpeningRange::opening_at(std::uint64_t index, RequestHandle& out) const noexcept {
    if (index >= size_) return ReadStatus::not_found;
    if (!index) out = first_;
    else {
        RequestHandle row;
        try {
            file_->read((index - 1) * sizeof(row), &row, sizeof(row));
        } catch (const std::exception& error) {
            OpeningFailureScope::remember(error);
            return ReadStatus::io_error;
        } catch (...) {
            return ReadStatus::io_error;
        }
        out = row;
    }
    return ReadStatus::ok;
}

ReadStatus OpeningInputCursor::opening_at(
        std::uint64_t index, RequestHandle& out) const noexcept {
    if (index >= count_) return ReadStatus::not_found;
    if (!reader_) return ReadStatus::programming_error;
    RequestHandle value;
    try {
        const auto status = reader_(context_, index, value);
        if (status == ReadStatus::ok) out = value;
        return status;
    } catch (const std::exception& error) {
        OpeningFailureScope::remember(error);
        return ReadStatus::programming_error;
    } catch (...) {
        return ReadStatus::programming_error;
    }
}

static ReadStatus freeze_openings_in_directory(
        const RunIdentity& run, const OpeningReadback& input,
        std::shared_ptr<const OpeningReadback>& out, const std::string& directory) {
    if (input.count() == 0
        || input.count() > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) / 8)
        return ReadStatus::programming_error;
    // The owner is fixed size; only the anonymous file grows with membership.
    auto frozen = std::make_shared<FrozenOpenings>(run, input.count());
    auto status = frozen->file.open(directory);
    if (status != ReadStatus::ok) return status;
    OpeningFile work;
    status = work.open(directory);
    if (status != ReadStatus::ok) return status;
    for (std::uint64_t i = 0; i != input.count(); ++i) {
        RequestHandle handle;
        status = input.opening_at(i, handle);
        if (status != ReadStatus::ok) return status;
        if (!handle.incarnation || handle.run != run) return ReadStatus::programming_error;
        status = write_opening_word(frozen->file.storage, i, handle.incarnation);
        if (status != ReadStatus::ok) return status;
    }
    // Bottom-up external merge sort. Two words of merge state, no population
    // sized array, recursive stack, or source callback during a write.
    const auto count = input.count();
    for (std::uint64_t width = 1; width < count;) {
        for (std::uint64_t start = 0; start < count;) {
            const auto middle = start + std::min(width, count - start);
            const auto end = middle + std::min(width, count - middle);
            auto left = start;
            auto right = middle;
            for (auto dest = start; dest != end; ++dest) {
                std::uint64_t a = 0, b = 0;
                if (left < middle) {
                    status = read_opening_word(frozen->file.storage, left, a);
                    if (status != ReadStatus::ok) return status;
                }
                if (right < end) {
                    status = read_opening_word(frozen->file.storage, right, b);
                    if (status != ReadStatus::ok) return status;
                }
                const bool take_left = right == end || (left < middle && a <= b);
                auto value = take_left ? a : b;
                if (take_left) ++left;
                else ++right;
                status = write_opening_word(work.storage, dest, value);
                if (status != ReadStatus::ok) return status;
            }
            start = end;
        }
        std::swap(work.storage, frozen->file.storage);
        width = width > count / 2 ? count : width * 2;
    }
    std::uint64_t previous = 0;
    for (std::uint64_t i = 0; i != count; ++i) {
        std::uint64_t value = 0;
        status = read_opening_word(frozen->file.storage, i, value);
        if (status != ReadStatus::ok) return status;
        if (i && value == previous) return ReadStatus::programming_error;
        previous = value;
    }
    out = std::move(frozen);
    return ReadStatus::ok;
}

ReadStatus freeze_openings(const RunIdentity& run, const OpeningReadback& input,
                           std::shared_ptr<const OpeningReadback>& out,
                           const std::string& directory) {
    return with_opening_failure([&] {
        return freeze_openings_in_directory(run, input, out, directory);
    });
}

std::uint64_t opening_count(const std::vector<RequestHandle>& owned,
                            const OpeningReadback* external) noexcept {
    return external ? external->count() : owned.size();
}

ReadStatus opening_at(const std::vector<RequestHandle>& owned,
                      const OpeningReadback* external, std::uint64_t index,
                      RequestHandle& out) noexcept {
    if (external) return external->opening_at(index, out);
    if (index >= owned.size()) return ReadStatus::not_found;
    out = owned[static_cast<std::size_t>(index)];
    return ReadStatus::ok;
}

namespace {

uint64_t event_ordinal(const CommandEvent& event) {
    return std::visit([](const auto& payload) { return payload.ordinal; }, event);
}

// The place of an event's type in CommandEvent.
template <class Event, std::size_t Kind = 0>
constexpr std::size_t kind_of() noexcept {
    if constexpr (std::is_same_v<Event, std::variant_alternative_t<Kind, CommandEvent>>) return Kind;
    else return kind_of<Event, Kind + 1>();
}

uint64_t fill_reason(bool over, const std::optional<AppliedTerminalReason>& reason) noexcept {
    return uint64_t{over} | (reason ? (static_cast<uint64_t>(*reason) + 1) << 8 : 0);
}

// The one thing an event says that leaves no trace in the book, the counters or the
// receipts: why it ended an order, or why a call was refused.
template <class Event>
uint64_t event_reason(const Event& event) noexcept {
    if constexpr (std::is_same_v<Event, RejectedEvent> || std::is_same_v<Event, ReplaceRejectedEvent>
                  || std::is_same_v<Event, MatchRejectedEvent>) {
        return static_cast<uint64_t>(event.reason);
    } else if constexpr (std::is_same_v<Event, CancelledEvent>) {
        return static_cast<uint64_t>(event.reason) | uint64_t{event.cause.has_value()} << 32;
    } else if constexpr (std::is_same_v<Event, ExecutionAppliedEvent>) {
        return fill_reason(event.terminal, event.terminal_reason);
    } else if constexpr (std::is_same_v<Event, ActivatedEvent> || std::is_same_v<Event, NativeRiskEvent>) {
        return static_cast<uint64_t>(event.kind);
    } else {
        return 0;
    }
}

bool finite_positive(double value) noexcept {
    return std::isfinite(value) && value > 0.0;
}

bool finite_non_negative(double value) noexcept {
    return std::isfinite(value) && value >= 0.0;
}

bool finite_nonzero(double value) noexcept {
    return std::isfinite(value) && value != 0.0;
}

const Flatten* as_flatten(const OrderIntent& intent) noexcept {
    return std::get_if<Flatten>(&intent);
}
const Reduce* as_reduce(const OrderIntent& intent) noexcept {
    return std::get_if<Reduce>(&intent);
}
const Transact* as_transact(const OrderIntent& intent) noexcept {
    return std::get_if<Transact>(&intent);
}
const ReverseTo* as_reverse_to(const OrderIntent& intent) noexcept {
    return std::get_if<ReverseTo>(&intent);
}
const HostSized* as_host_sized(const OrderIntent& intent) noexcept {
    return std::get_if<HostSized>(&intent);
}
const Sized* as_sized(const OrderIntent& intent) noexcept {
    return std::get_if<Sized>(&intent);
}

const ExplicitUnits* explicit_size(const Reduce& reduce) noexcept {
    return std::get_if<ExplicitUnits>(&reduce.size);
}

bool is_owner_opened(const Reduce& reduce) noexcept {
    return std::holds_alternative<OwnerOpenedUnits>(reduce.size);
}

const ScopeFraction* fraction_size(const Reduce& reduce) noexcept {
    return std::get_if<ScopeFraction>(&reduce.size);
}

// A scope fraction is the only reduction size whose units are unknown at the
// command boundary: like a host-sized close it stays deferred until the
// matching candidate resolves the bound scope.
const ScopeFraction* deferred_reduction(const OrderIntent& intent) noexcept {
    const auto* reduce = as_reduce(intent);
    return reduce ? fraction_size(*reduce) : nullptr;
}

bool basis_fraction_ok(double fraction) noexcept {
    return std::isfinite(fraction) && fraction > 0.0 && fraction <= 1.0;
}

double working_units(const Remaining& remaining) noexcept {
    if (const auto* units = std::get_if<RemainingUnits>(&remaining)) return units->q;
    return 0.0;
}

RemainingProjection project_remaining(const Remaining& remaining) {
    if (std::holds_alternative<RemainingUnbound>(remaining)) return RemainingProjectionUnbound{};
    if (std::holds_alternative<RemainingFlattenAll>(remaining)) {
        return RemainingProjectionFlattenAll{};
    }
    if (std::holds_alternative<RemainingDeferred>(remaining)) {
        return RemainingProjectionDeferred{};
    }
    if (std::holds_alternative<NoTarget>(remaining)) {
        return RemainingProjectionNoTarget{};
    }
    if (const auto* units = std::get_if<RemainingUnits>(&remaining)) {
        return RemainingProjectionUnits{units->q, units->roundoff};
    }
    return RemainingProjectionUnits{working_units(remaining)};
}

// Group reductions and partial executions both consume the front of the
// working quantity. Its rounding remainder belongs to the unspent tail.
RemainingUnits remaining_tail(const Remaining& before, double after, double deducted = 0.0,
                              const order_action::SizeStep& step = {}) noexcept {
    const auto* units = std::get_if<RemainingUnits>(&before);
    if (!units || after == 0.0 || units->roundoff == 0.0
        || order_action::StepBalance::count_pair(units->q, deducted,
                                                 internal::counted_step(step, units->q, deducted)))
        return {after};
    const auto difference = Transact::sum(units->q, -deducted);
    const auto tail = Transact::sum(after, units->roundoff + difference.roundoff);
    return {tail.signed_units, tail.roundoff};
}

// Spend the transaction slice once. Its opening is the unspent part after
// closing, not another quantity to add back to the close. A fill of
// less than the slice is charged only for the legs it actually booked.
double transact_filled_units(Transact action, double closed, double opened, bool counts_lots,
                             bool spent, const order_action::SizeStep& step) noexcept {
    const double units = std::abs(action.signed_units);
    // An order that only opens or only closes, all of it: there are no two parts to count.
    if (closed == 0.0 ? opened == units : opened == 0.0 && closed == units) return units;
    // A book on its declared steps counts these, and any other book its units.
    const auto grid = counts_lots ? step
        : order_action::SizeStep{order_action::quantity_unit, step.arithmetic()};
    // The machine can book both legs as whole steps. Compare the
    // remaining steps before adding two separately rounded quantities:
    // that sum can exceed the transaction by one binary64 unit.
    if (closed > units || (internal::transaction_opening(action, closed, grid) != opened
        && (!order_action::StepBalance::count_pair(units, closed, grid)
            || order_action::StepBalance::difference(units, closed, grid) != opened))) {
        // An order that is spent here traded whole counts on both sides.
        return spent ? order_action::StepBalance::sum(closed, opened, grid) : closed + opened;
    }
    return units;
}

using internal::balance_after;

// Accumulate deferred deductions in commit order, counting whole steps
// when both quantities are on the grid. A larger count can print as the
// same total. The two are then added as they are.
bool pending_sum(double total, double delta, double* out,
                 const order_action::SizeStep& step) noexcept {
    if (!std::isfinite(total) || !std::isfinite(delta) || total < 0.0 || !(delta > 0.0)) {
        return false;
    }
    const double counted = order_action::StepBalance::sum(total, delta,
                                                          internal::counted_step(step, total, delta));
    const double sum = counted > total ? counted : total + delta;
    if (!std::isfinite(sum)) return false;
    *out = sum;
    return true;
}

// The journal records every cause, but only changes to the pending total
// become links in the chain replayed when the recipient gets its size.
std::optional<DeferredGroupAdjustmentEvent> deferred_reduction_event(
        const LiveRequest& live, const EventId& cause, uint64_t ordinal,
        double filled, const order_action::SizeStep& step) {
    const auto* previous = std::get_if<PendingDeferred>(&live.pending);
    const double before = previous ? previous->total : 0.0;
    double total = 0.0;
    if (!pending_sum(before, filled, &total, step)) return std::nullopt;

    DeferredGroupAdjustmentEvent event;
    event.ordinal = ordinal;
    event.definition = live.definition;
    event.cause = cause;
    event.recipient = live.handle();
    event.pending_before = live.pending;
    if (previous) event.pending_after = *previous;
    if (total > before) {
        event.deferred_delta = filled;
        if (previous) event.previous_pending_receipt = previous->tail_receipt;
        event.pending_after.total = total;
        ++event.pending_after.count;
        event.pending_after.tail_receipt = EventId{cause.run, ordinal};
    }
    return event;
}

Side side_from_opened(double opened_units) noexcept {
    return opened_units < 0.0 ? Side::Short : Side::Long;
}

// The side of an amount is known at submission. A close without a side
// gets it from its owner instead, when the binding is available.
std::optional<Side> declared_side(const OrderIntent& intent) noexcept {
    if (const auto* tx = as_transact(intent)) return side_from_opened(tx->signed_units);
    if (const auto* turn = as_reverse_to(intent)) return side_from_opened(turn->signed_units);
    if (const auto* sized = as_host_sized(intent)) return sized->side;
    if (const auto* sized = as_sized(intent)) return sized->side;
    return std::nullopt;
}

TriggerState trigger_state_from(const Trigger& trigger) {
    if (std::holds_alternative<Market>(trigger)) return MarketReady{};
    if (std::holds_alternative<Limit>(trigger)) return LimitReady{};
    if (std::holds_alternative<Stop>(trigger)) return StopIdle{};
    if (std::holds_alternative<StopLimit>(trigger)) return StopLimitPending{};
    return TrailWaitArm{};
}

bool position_matches(const PositionIdentity& position, int64_t cycle, Side side) noexcept {
    const auto* nonflat = std::get_if<PositionNonflat>(&position);
    return nonflat && nonflat->cycle == cycle && nonflat->side == side && cycle > 0;
}

bool opening_alive(const OpeningObservation& observation,
                   const RequestHandle& opening,
                   int64_t cycle) noexcept {
    if (observation.queried_opening != opening || observation.queried_cycle != cycle) return false;
    if (!observation.has_live_matching_lot || cycle <= 0) return false;
    const auto* nonflat = std::get_if<PositionNonflat>(&observation.current_position);
    return nonflat && nonflat->cycle == cycle;
}

bool handle_less(const RequestHandle& a, const RequestHandle& b) noexcept {
    return a.incarnation < b.incarnation; // Accepted cohorts are run-homogeneous.
}

void canonicalize_owner(Request& request, const RunIdentity& run, const std::string& directory) {
    if (auto* bind = std::get_if<BindOpenings>(&request.owner)) {
        if (bind->external_openings) {
            if (!dynamic_cast<const FrozenOpenings*>(bind->external_openings.get())) {
                std::shared_ptr<const OpeningReadback> frozen;
                const auto status = freeze_openings(
                    run, *bind->external_openings, frozen, directory);
                if (status != ReadStatus::ok)
                    throw detail::ScratchIoError(EIO, "native opening freeze");
                bind->external_openings = std::move(frozen);
            }
            return;
        }
        std::sort(bind->openings.begin(), bind->openings.end(), handle_less);
    }
}

bool valid_anchor_rounding(NativeAnchorRounding rounding) noexcept {
    switch (rounding) {
    case NativeAnchorRounding::Raw:
    case NativeAnchorRounding::HalfUp:
    case NativeAnchorRounding::Directional:
        return true;
    }
    return false;
}

// Writes an anchored level into the trigger it was deferred for and retires
// the anchor, so a stored definition always reads as the absolute level it
// now is and can never be resolved a second time. False means the level is
// no finite number, or has no place there; the request is left untouched.
bool install_anchored_level(Request& request, double level) noexcept {
    if (!std::holds_alternative<FromOwnerFill>(request.anchor)) return false;
    if (auto* limit = std::get_if<Limit>(&request.trigger)) {
        if (!std::isfinite(level)) return false;
        limit->price = level;
    } else if (auto* stop = std::get_if<Stop>(&request.trigger)) {
        if (!std::isfinite(level)) return false;
        stop->price = level;
    } else if (auto* trail = std::get_if<Trail>(&request.trigger)) {
        if (!std::isfinite(level)) return false;
        trail->arm_price = level;
    } else {
        return false;
    }
    request.anchor = Absolute{};
    return true;
}

bool valid_position(const PositionIdentity& position) noexcept {
    if (std::holds_alternative<PositionFlat>(position)) return true;
    const auto* nonflat = std::get_if<PositionNonflat>(&position);
    return nonflat && nonflat->cycle > 0
        && (nonflat->side == Side::Long || nonflat->side == Side::Short);
}

bool same_position(const PositionIdentity& a, const PositionIdentity& b) noexcept {
    if (std::holds_alternative<PositionFlat>(a)) {
        return std::holds_alternative<PositionFlat>(b);
    }
    const auto* left = std::get_if<PositionNonflat>(&a);
    return left && position_matches(b, left->cycle, left->side);
}

// No allocation. Canonical observations take O(M log M); unordered complete
// observations are also legal and use a duplicate check without a persistent
// membership store.
std::optional<CoreFailure> observe_openings(
        const std::vector<RequestHandle>& cohort, int64_t cycle, Side side,
        const PositionIdentity& position, const std::vector<OpeningObservation>& observations,
        std::size_t* live_count, const OpeningReadback* external_cohort = nullptr,
        const OpeningObservationReadback* external_observations = nullptr) noexcept {
    *live_count = 0;
    const auto members = opening_count(cohort, external_cohort);
    const auto count = external_observations ? external_observations->count() : observations.size();
    if (count < members) return CoreFailure::MissingObservation;
    if (!members || count != members || !valid_position(position)) {
        return CoreFailure::ObservationMismatch;
    }
    auto read = [&](std::uint64_t i, OpeningObservation& out) noexcept {
        if (external_observations) return external_observations->observation_at(i, out);
        out = observations[static_cast<std::size_t>(i)];
        return ReadStatus::ok;
    };
    // Accepted membership is canonical. The enrollment validator also permits
    // an unordered borrowed input, before canonicalize_owner freezes it.
    bool canonical = true;
    RequestHandle previous_member;
    for (std::uint64_t i = 0; i < members; ++i) {
        RequestHandle member;
        if (opening_at(cohort, external_cohort, i, member) != ReadStatus::ok)
            return CoreFailure::MissingObservation;
        if (i && !handle_less(previous_member, member)) canonical = false;
        previous_member = member;
    }
    bool ordered = true;
    OpeningObservation previous;
    for (std::uint64_t i = 0; i < count; ++i) {
        OpeningObservation observation;
        if (read(i, observation) != ReadStatus::ok) return CoreFailure::MissingObservation;
        if (observation.queried_cycle != cycle
            || !same_position(observation.current_position, position)) {
            return CoreFailure::ObservationMismatch;
        }
        bool found = false;
        if (canonical) {
            std::uint64_t low = 0, high = members;
            while (low < high) {
                const auto middle = low + (high - low) / 2;
                RequestHandle member;
                if (opening_at(cohort, external_cohort, middle, member) != ReadStatus::ok)
                    return CoreFailure::MissingObservation;
                if (handle_less(member, observation.queried_opening)) low = middle + 1;
                else high = middle;
            }
            RequestHandle member;
            if (low < members) {
                if (opening_at(cohort, external_cohort, low, member) != ReadStatus::ok)
                    return CoreFailure::MissingObservation;
                found = member == observation.queried_opening;
            }
        } else {
            for (std::uint64_t j = 0; j < members; ++j) {
                RequestHandle member;
                if (opening_at(cohort, external_cohort, j, member) != ReadStatus::ok)
                    return CoreFailure::MissingObservation;
                found = found || member == observation.queried_opening;
            }
        }
        if (!found) return CoreFailure::ObservationMismatch;
        if (i && !handle_less(previous.queried_opening, observation.queried_opening))
            ordered = false;
        previous = observation;
        if (observation.has_live_matching_lot) {
            if (!position_matches(position, cycle, side)) return CoreFailure::ObservationMismatch;
            ++*live_count;
        }
    }
    if (!ordered) {
        for (std::uint64_t i = 0; i < count; ++i) {
            OpeningObservation a;
            if (read(i, a) != ReadStatus::ok) return CoreFailure::MissingObservation;
            for (std::uint64_t j = 0; j < i; ++j) {
                OpeningObservation b;
                if (read(j, b) != ReadStatus::ok) return CoreFailure::MissingObservation;
                if (a.queried_opening == b.queried_opening) {
                    return CoreFailure::ObservationMismatch;
                }
            }
        }
    }
    return std::nullopt;
}

// The activation grid as the matcher spells it. A default ActivationGrid is
// an inactive threshold, under which every helper below gives the raw print,
// bit for bit.
native_matching::GridThreshold matcher_grid(const ActivationGrid& grid) noexcept {
    return {grid.price_tick, grid.half_up};
}

const ExecutionAppliedEvent* as_applied(const CommandEvent& event) noexcept {
    return std::get_if<ExecutionAppliedEvent>(&event);
}

// Whatever ends an order keeps its definition. Null for an event that ends none.
template <class Event>
constexpr bool ends_order = std::is_same_v<Event, ExecutionAppliedEvent> || std::is_same_v<Event, CancelledEvent>
    || std::is_same_v<Event, NoEffectEvent> || std::is_same_v<Event, MatchRejectedEvent>;
const DefinitionRef* kept_definition(const CommandEvent& event) noexcept {
    return std::visit([](const auto& row) -> const DefinitionRef* {
        if constexpr (ends_order<std::decay_t<decltype(row)>>) return &row.definition;
        else return nullptr;
    }, event);
}

// A level is a price, and a price is any finite number, below zero too. An
// anchored one is supplied by the owner's fill, so the trigger leaves it
// unwritten until then; any other written level would be silently overwritten
// at arm time. "Unwritten" is each field's own absence: the 0.0 Limit::price and
// Stop::price already default to, and the absent or 0.0 start of a Trail.
std::optional<RequestRejectReason> validate_levels(const Trigger& trigger, bool anchored) {
    if (const auto* limit = std::get_if<Limit>(&trigger)) {
        if (!std::isfinite(limit->price)) return RequestRejectReason::InvalidTrigger;
        if (anchored && limit->price != 0.0) return RequestRejectReason::InvalidTrigger;
        return std::nullopt;
    }
    if (const auto* stop = std::get_if<Stop>(&trigger)) {
        if (!std::isfinite(stop->price)) return RequestRejectReason::InvalidTrigger;
        if (anchored && stop->price != 0.0) return RequestRejectReason::InvalidTrigger;
        return std::nullopt;
    }
    if (const auto* stop_limit = std::get_if<StopLimit>(&trigger)) {
        if (!std::isfinite(stop_limit->stop) || !std::isfinite(stop_limit->limit)) {
            return RequestRejectReason::InvalidTrigger;
        }
        // One signed distance cannot describe two levels.
        if (anchored) return RequestRejectReason::InvalidTrigger;
        return std::nullopt;
    }
    if (const auto* trail = std::get_if<Trail>(&trigger)) {
        // Without a distance the stop rides the best price: only a price beyond
        // that one trades.
        if (!finite_non_negative(trail->ticks ? trail->ticks->ticks : trail->offset)
            || (trail->ticks && trail->offset != 0.0)) {
            return RequestRejectReason::InvalidTrigger;
        }
        // The seeded start of the running best is an absolute price level,
        // whatever the anchor does to the arm threshold, so it is checked
        // before the anchored shape returns.
        if (trail->best_seed && !std::isfinite(*trail->best_seed)) {
            return RequestRejectReason::InvalidTrigger;
        }
        // An anchored trail's arm threshold comes from the owner's fill, so
        // omitting it is the spelling: install_anchored_level assigns the
        // resolved level unconditionally and a waiting request never reaches
        // the matcher, so the field is unread until the arm. A WRITTEN level
        // stays refused for the same reason a written Limit/Stop price is --
        // the arm would silently overwrite it. The placeholder remains legal
        // so every host that already spells it keeps its meaning.
        if (anchored) {
            if (trail->arm_price && *trail->arm_price != 0.0) {
                return RequestRejectReason::InvalidTrigger;
            }
            return std::nullopt;
        }
        if (trail->arm_price && !std::isfinite(*trail->arm_price)) {
            return RequestRejectReason::InvalidTrigger;
        }
    }
    if (anchored && std::holds_alternative<Market>(trigger)) {
        return RequestRejectReason::InvalidTrigger;
    }
    return std::nullopt;
}

// An order that is moved here leaves the event what it had.
template <class Order>
CancelledEvent make_cancelled(uint64_t ordinal, Order&& live, CancelReason reason,
                              std::optional<EventId> cause,
                              int64_t decision_time_ms = 0,
                              int decision_bar_index = -1) {
    return {ordinal, std::forward<Order>(live).definition, reason, std::move(cause),
            std::forward<Order>(live).authority, project_remaining(live.remaining),
            std::forward<Order>(live).pending, decision_bar_index, decision_time_ms};
}

// Whether a handle can name a request of this run at all.
inline bool names_run(const RequestHandle& handle, const RunIdentity& run) noexcept {
    return handle.incarnation != 0 && handle.run.run_number != 0
        && !handle.run.session_key.empty() && handle.run == run;
}

// Where the live row standing at this priority is, or the one with this
// incarnation; live.size() when there is none. The working book is in strictly
// increasing priority order (LiveRequest::priority). Every step of the core
// keeps that order: a submit and a replace append a row born under a fresh
// number of the request sequence, which usable_incarnation makes larger than
// every one the run took before; a keep_handle re-price takes such a number too
// and moves its row to the back; an erase keeps the rest in order; an update
// rewrites a row in place under its own priority.
template <bool ByPriority, class Live>
inline std::size_t book_position(const Live& live, uint64_t key) noexcept {
    return ByPriority ? live.at_priority(key) : live.position(key);
}

}  // namespace

// ---------------------------------------------------------------------------
// The command journal, the group-effect keys and the long
// deferred chains' id lists keep a fixed resident part and write the rest to
// run-owned scratch files: detail::ScratchFile, an unlinked close-on-exec file
// read and written by position. A store that outgrows its resident part spills;
// a failed write/read or a journal page that does not read back as written
// is a ScratchIoError. One event can span several transfers. Preparation can
// open the journal files before the first spill; a run whose reservation stays
// resident never touches them. Every spill is made where the caller may still
// throw (seal_direct), never in commit.
namespace {

class ExtFile {
public:
    ExtFile() = default;
    ExtFile(const ExtFile&) = delete;
    ExtFile& operator=(const ExtFile&) = delete;
    ExtFile(ExtFile&&) noexcept = default;
    ExtFile& operator=(ExtFile&&) noexcept = default;

    void set_directory(const std::string& directory) {
        // A reservation may have opened an otherwise empty file. It has no
        // records to preserve when the caller selects its spill directory.
        if (end_ == 0) file_.clear();
        file_.set_directory(directory);
    }
    uint64_t size() const noexcept { return end_; }
    void rewind(uint64_t end) noexcept { end_ = end; }
    uint64_t read_count() const noexcept { return reads_; }
    uint64_t read_bytes() const noexcept { return read_bytes_; }
    // Physical backing only: do not publish any logical records. In arena mode
    // this also claims the first chunk/table entry before a bounded operation.
    void prepare(uint64_t bytes) {
        file_.open("pineforge-o1e2");
        file_.ensure_size(bytes);
    }
    // Positional write; the logical size moves only after the whole write.
    void write(uint64_t offset, const void* data, std::size_t length) {
        if (length == 0) return;
        file_.open("pineforge-o1e2");
        file_.write_positional(offset, data, length);
        end_ = std::max(end_, offset + static_cast<uint64_t>(length));
    }
    uint64_t append(const void* data, std::size_t length) {
        const uint64_t at = end_;
        write(at, data, length);
        return at;
    }
    // A failed series of writes leaves its physical prefix available for a
    // retry at the same offset. No reader sees it until the whole append lands.
    template<class Emit>
    uint64_t append(Emit&& emit) {
        file_.open("pineforge-o1e2");
        const uint64_t start = end_;
        uint64_t offset = start;
        emit([&](const void* bytes, std::size_t length) {
            file_.write_positional(offset, bytes, length);
            offset += length;
        });
        end_ = offset;
        return start;
    }
    // Forgets everything written and closes the file; the next write opens a
    // fresh one (in the same directory).
    void reset() noexcept {
        file_.clear();
        end_ = 0;
    }
    // Reserves `length` bytes at the end for positional writes made later.
    uint64_t extend(uint64_t length) {
        file_.open("pineforge-o1e2");
        const uint64_t at = end_;
        end_ += length;
        return at;
    }
    void read(uint64_t offset, void* out, std::size_t length) const {
        if (length == 0) return;
        if (offset > end_ || length > end_ - offset) {
            throw detail::ScratchIoError(EIO, "native o1 store read past its end");
        }
        ++reads_;
        file_.read(offset, out, length);
        read_bytes_ += length;
    }

private:
    detail::ScratchFile file_;
    uint64_t end_ = 0;
    mutable uint64_t reads_ = 0;
    mutable uint64_t read_bytes_ = 0;
};

// Group complete rows without rounding a caller's payload allowance up or
// losing a trailing slot. A single-row or bypass policy needs no read-ahead.
constexpr std::size_t kTailReadRows = 8;
std::size_t tail_line_bytes(CacheCapacity capacity, std::size_t width) noexcept {
    const auto rows = capacity.lines(width);
    for (auto group = std::min(rows, kTailReadRows); group > 1; --group)
        if (rows % group == 0) return group * width;
    return width;
}

template<class Record>
Record read_tail_row(detail::ReadThroughWindow& cache, uint64_t index, uint64_t end) {
    const auto rows = cache.page_size() / sizeof(Record);
    const auto first = index - index % rows;
    const auto count = std::min<uint64_t>(rows, end - first);
    std::array<Record, kTailReadRows> block;
    cache.get(first / rows, block.data(), count * sizeof(Record));
    return block[index - first];
}

// Fixed-width records addressed by absolute index. The newest records stay in
// a small resident tail; once the tail is full its older half is written to the
// file at (index - origin) * sizeof(Record), so a record retired before that
// never touches the file. Retiring a prefix moves `base` and drops the tail
// records below it; once every record is retired the file behind them is
// closed and the next record starts a fresh one (a new origin), so a log that
// is pinned, drained and pinned again leaves no dead file. Only prepare() and
// make_room() do I/O: push() cannot fail after make_room().
template <class Record, std::size_t kTail>
class TailLog {
    static_assert(std::is_trivially_copyable_v<Record>, "log records are raw bytes");

public:
    explicit TailLog(std::size_t rows = kTail, bool cache_reads = false)
        : tail_(rows), cache_(sizeof(Record),
              cache_reads ? detail::window_payload_bytes(rows, sizeof(Record)) : 0,
              this, read_backing) {}
    TailLog(std::size_t rows, CacheCapacity capacity, detail::Store id,
            detail::ReadThroughCacheAllocator allocator)
        : tail_(rows, id), cache_(tail_line_bytes(capacity, sizeof(Record)),
              capacity.payload_bytes(sizeof(Record)), this, read_backing, allocator) {}
    void set_directory(const std::string& directory) { file_.set_directory(directory); }
    uint64_t base() const noexcept { return base_; }
    uint64_t size() const noexcept { return flushed_ + tail_size_; }
    // The number of records not yet retired.
    uint64_t retained() const noexcept { return size() - base_; }
    // How many records the process holds in memory.
    std::size_t resident() const noexcept { return tail_size_; }
    std::size_t capacity() const noexcept { return tail_.size(); }
    uint64_t read_count() const noexcept { return file_.read_count(); }
    uint64_t read_bytes() const noexcept { return file_.read_bytes(); }
    std::size_t pending_bytes() const noexcept { return tail_.cache_bytes() + sizeof(Record); }
    detail::ReadThroughCacheStats cache_stats() const noexcept { return cache_.stats(); }
    void prepare() {
        file_.prepare((flushed_ - origin_ + flush_rows()) * sizeof(Record));
    }
    void make_room() {
        if (tail_size_ < tail_.size()) return;
        const std::size_t half = flush_rows();
        cache_.invalidate();
        file_.write((flushed_ - origin_) * sizeof(Record), tail_.data(), half * sizeof(Record));
        drop_front(half);
        flushed_ += half;
    }
    void push(const Record& record) noexcept {
        assert(tail_size_ < tail_.size());
        tail_[tail_size_++] = record;
    }
    // Forget an unpublished suffix even if its writes flushed some of the
    // preceding tail. The next append overwrites those directory positions.
    void rewind(uint64_t count) noexcept {
        assert(base_ <= count && count <= size());
        flushed_ = std::min(flushed_, count);
        tail_size_ = static_cast<std::size_t>(count - flushed_);
        cache_.invalidate();
    }
    Record get(uint64_t index) const {
        // Explicit retirement changes the valid index domain. It is a caller
        // error to read below base; an evicted but retained row reads the file.
        if (index < base_ || index >= size()) {
            throw std::out_of_range("native o1 log index is not retained");
        }
        if (index >= flushed_) return tail_[static_cast<std::size_t>(index - flushed_)];
        return read_tail_row<Record>(cache_, index - origin_, flushed_ - origin_);
    }
    void retire_to(uint64_t new_base) noexcept {
        if (new_base <= base_) return;
        base_ = new_base;
        if (base_ > flushed_) {
            const uint64_t drop = std::min<uint64_t>(base_ - flushed_, tail_size_);
            drop_front(static_cast<std::size_t>(drop));
            flushed_ += drop;
        }
        if (tail_size_ == 0 && base_ == flushed_) {
            // Every record is retired: nothing in the file is read again.
            origin_ = flushed_;
            cache_.invalidate();
            file_.reset();
        }
    }
    // Forgets every record, retired or not, and the file behind them; the
    // next record is index 0 again.
    void reset() noexcept {
        tail_size_ = 0;
        flushed_ = 0;
        base_ = 0;
        origin_ = 0;
        cache_.invalidate();
        file_.reset();
    }
    // Also close a preallocated file with no published rows.
    void release() noexcept {
        base_ = flushed_ = origin_ = size();
        tail_size_ = 0;
        cache_.invalidate();
        file_.reset();
    }

private:
    static void read_backing(void* context, uint64_t offset, void* out, std::size_t bytes) {
        static_cast<TailLog*>(context)->file_.read(offset, out, bytes);
    }
    std::size_t flush_rows() const noexcept { return std::max<std::size_t>(1, tail_.size() / 2); }
    void drop_front(std::size_t count) noexcept {
        tail_size_ -= count;
        if (tail_size_ != 0)
            std::memmove(tail_.data(), tail_.data() + count, tail_size_ * sizeof(Record));
    }
    detail::TailWindowStorage<Record> tail_;
    std::size_t tail_size_ = 0;
    uint64_t flushed_ = 0;   // records before the tail: written to the file or retired
    uint64_t base_ = 0;      // the first record not retired
    uint64_t origin_ = 0;    // the index the file's first record has
    ExtFile file_;
    mutable detail::ReadThroughWindow cache_;
};

class ByteWriter {
public:
    struct CapacityExceeded {};

    ByteWriter(unsigned char* buffer, std::size_t capacity) noexcept
        : fixed_(buffer), capacity_(capacity) {}
    void raw(const void* data, std::size_t length) {
        if (length > capacity_ - used_) throw CapacityExceeded{};
        if (length != 0) std::memcpy(fixed_ + used_, data, length);
        used_ += length;
    }
    const unsigned char* data() const noexcept { return fixed_; }
    std::size_t size() const noexcept { return used_; }
    // Only the fixed journal writer rewinds, to the last complete event.
    void rewind(std::size_t size) noexcept { used_ = size; }

private:
    unsigned char* fixed_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t used_ = 0;
};

class ByteReader {
public:
    ByteReader(const unsigned char* data, std::size_t length) noexcept
        : cursor_(data), end_(data + length) {}
    using Refill = std::size_t (*)(void*);
    ByteReader(const unsigned char* window, uint64_t length, void* source, Refill refill) noexcept
        : cursor_(window), end_(window), transfer_(window), unread_(length),
          source_(source), refill_(refill) {}
    void raw(void* out, std::size_t length) {
        if (length > remaining()) {
            throw detail::ScratchIoError(EIO, "native o1 store record is truncated");
        }
        auto* dest = static_cast<unsigned char*>(out);
        while (length != 0) {
            if (cursor_ == end_) {
                const std::size_t next = refill_(source_);
                unread_ -= next;
                cursor_ = transfer_;
                end_ = transfer_ + next;
            }
            const auto n = std::min(length, static_cast<std::size_t>(end_ - cursor_));
            std::memcpy(dest, cursor_, n);
            dest += n;
            cursor_ += n;
            length -= n;
        }
    }
    uint64_t remaining() const noexcept {
        return unread_ + static_cast<std::size_t>(end_ - cursor_);
    }

private:
    const unsigned char* cursor_;
    const unsigned char* end_;
    const unsigned char* transfer_ = nullptr;
    uint64_t unread_ = 0;
    void* source_ = nullptr;
    Refill refill_ = nullptr;
};

// One field list per type serves both directions, so what a spill writes and
// what a reload reads cannot drift apart. SaveAr reads the object it is given
// (it is handed a const one and writes it out unchanged); LoadAr assigns it.
// Leaves are raw bytes (a handle's session key is an interned process-local
// pointer, and the scratch file never outlives the process), so every
// trivially copyable type is one raw copy; the types that own a string, a
// vector, an optional, a variant or a definition are walked field by field.
struct SaveAr {
    static constexpr bool saving = true;
    ByteWriter& out;
    void raw(const void* data, std::size_t length) { out.raw(data, length); }
    template <class T>
    void operator()(const T& item);
};

struct LoadAr {
    static constexpr bool saving = false;
    ByteReader& in;
    // Set while a request the core refused is read (archive_refused): its
    // external openings come back as they were journaled, never frozen.
    bool openings_as_stored = false;
    const PayloadCursor* payload = nullptr;
    void raw(void* data, std::size_t length) { in.raw(data, length); }
    uint64_t remaining() const noexcept { return in.remaining(); }
    template <class T>
    void operator()(T& item);
};

template <class T> struct IsVariant : std::false_type {};
template <class... Alternatives>
struct IsVariant<std::variant<Alternatives...>> : std::true_type {};
template <class T> struct IsOptional : std::false_type {};
template <class Item> struct IsOptional<std::optional<Item>> : std::true_type {};
template <class T> struct IsVector : std::false_type {};
template <class Item, class Allocator>
struct IsVector<std::vector<Item, Allocator>> : std::true_type {};

template <class Ar, class T> void archive_value(Ar& ar, T& item);

// The journal has always stored a word for this now empty marker.
template <class Ar> void archive_value(Ar& ar, Market&) {
    uint64_t reserved = 0;
    ar(reserved);
}

template <class Ar> void archive_io(Ar& ar, BindOpenings& item);
template <class Ar> void archive_io(Ar& ar, OpeningsClose& item);
template <class Ar> void archive_io(Ar& ar, SelectedExposure& item);
template <class Ar> void archive_io(Ar& ar, Request& item);
template <class Ar> void archive_io(Ar& ar, RequestDefinition& item);
template <class Ar> void archive_io(Ar& ar, LiveRequest& item);
template <class Ar> void archive_io(Ar& ar, AcceptedEvent& item);
template <class Ar> void archive_io(Ar& ar, RejectedEvent& item);
template <class Ar> void archive_io(Ar& ar, ReplacedEvent& item);
template <class Ar> void archive_io(Ar& ar, ReplaceRejectedEvent& item);
template <class Ar> void archive_io(Ar& ar, CancelledEvent& item);
template <class Ar> void archive_io(Ar& ar, NotWorkingEvent& item);
template <class Ar> void archive_io(Ar& ar, InvalidHandleEvent& item);
template <class Ar> void archive_io(Ar& ar, NoEffectEvent& item);
template <class Ar> void archive_io(Ar& ar, MatchRejectedEvent& item);
template <class Ar> void archive_io(Ar& ar, CloseBoundEvent& item);
template <class Ar> void archive_io(Ar& ar, ActivatedEvent& item);
template <class Ar> void archive_io(Ar& ar, ExecutionAppliedEvent& item);
template <class Ar> void archive_io(Ar& ar, ReservationReducedEvent& item);
template <class Ar> void archive_io(Ar& ar, DeferredGroupAdjustmentEvent& item);
template <class Ar> void archive_io(Ar& ar, QuantityBoundEvent& item);
template <class Ar> void archive_io(Ar& ar, ArmedEvent& item);
template <class Ar> void archive_io(Ar& ar, TermsResolvedEvent& item);
template <class Ar> void archive_io(Ar& ar, MarginCallEvent& item);

template <class Ar>
void archive_string(Ar& ar, std::string& text) {
    uint64_t length = text.size();
    ar.raw(&length, sizeof length);
    if constexpr (Ar::saving) {
        ar.raw(text.data(), text.size());
    } else {
        if (length > ar.remaining() || length > text.max_size()) {
            throw detail::ScratchIoError(EIO, "native o1 store string is truncated");
        }
        if (ar.payload) {
            ar.payload->text(PayloadCursor::Kind::Text, length, [&](char* p, std::size_t n) {
                ar.raw(p, n);
                return true;
            });
            return;
        }
        text.resize(static_cast<std::size_t>(length));
        ar.raw(text.data(), text.size());
    }
}

template <class Ar, class Item>
void archive_optional(Ar& ar, std::optional<Item>& item) {
    unsigned char present = item.has_value() ? 1 : 0;
    ar.raw(&present, 1);
    if constexpr (Ar::saving) {
        if (present) archive_value(ar, *item);
    } else {
        if (present) {
            item.emplace();
            archive_value(ar, *item);
        } else {
            item.reset();
        }
    }
}

template <class Ar, class Item>
void archive_vector(Ar& ar, std::vector<Item>& items) {
    uint64_t count = items.size();
    ar.raw(&count, sizeof count);
    if constexpr (!Ar::saving) {
        constexpr std::size_t min_bytes = std::is_trivially_copyable_v<Item> ? sizeof(Item) : 1;
        if (count > ar.remaining() / min_bytes || count > items.max_size()) {
            throw detail::ScratchIoError(EIO, "native o1 store vector is truncated");
        }
        if (ar.payload) {
            if (!count) ar.payload->emit({PayloadCursor::kind<Item>(), 0, 0});
            for (std::uint64_t i = 0; i < count; ++i) {
                Item row{};
                archive_value(ar, row);
                ar.payload->row(row, i, count);
            }
            return;
        }
        items.clear();
        items.resize(static_cast<std::size_t>(count));
    }
    for (auto& element : items) archive_value(ar, element);
}

template <std::size_t Index, class Ar, class Variant>
void archive_variant_load(Ar& ar, Variant& variant, std::size_t index) {
    if constexpr (Index < std::variant_size_v<Variant>) {
        if (index == Index) {
            variant.template emplace<Index>();
            archive_value(ar, std::get<Index>(variant));
        } else {
            archive_variant_load<Index + 1>(ar, variant, index);
        }
    } else {
        (void) ar;
        (void) variant;
        (void) index;
        throw detail::ScratchIoError(EIO, "native o1 store variant index is out of range");
    }
}

template <class Ar, class... Alternatives>
void archive_variant(Ar& ar, std::variant<Alternatives...>& variant) {
    uint32_t index = static_cast<uint32_t>(variant.index());
    ar.raw(&index, sizeof index);
    if constexpr (Ar::saving) {
        std::visit([&ar](auto& alternative) { archive_value(ar, alternative); }, variant);
    } else {
        archive_variant_load<0>(ar, variant, index);
    }
}

template <class Ar>
void archive_definition(Ar& ar, DefinitionRef& definition) {
    unsigned char present = definition ? 1 : 0;
    ar.raw(&present, 1);
    if constexpr (Ar::saving) {
        if (present) archive_io(ar, const_cast<RequestDefinition&>(*definition));
    } else {
        if (present) {
            auto created = std::make_shared<RequestDefinition>();
            archive_io(ar, *created);
            definition = std::move(created);
        } else {
            definition.reset();
        }
    }
}

template <class Ar, class T>
void archive_value(Ar& ar, T& item) {
    if constexpr (std::is_same_v<T, std::string>) {
        archive_string(ar, item);
    } else if constexpr (std::is_same_v<T, DefinitionRef>) {
        archive_definition(ar, item);
    } else if constexpr (IsOptional<T>::value) {
        archive_optional(ar, item);
    } else if constexpr (IsVector<T>::value) {
        archive_vector(ar, item);
    } else if constexpr (IsVariant<T>::value) {
        archive_variant(ar, item);
    } else if constexpr (std::is_trivially_copyable_v<T>) {
        ar.raw(&item, sizeof(T));
    } else {
        archive_io(ar, item);
    }
}

template <class T>
void SaveAr::operator()(const T& item) {
    archive_value(*this, const_cast<T&>(item));
}

template <class T>
void LoadAr::operator()(T& item) {
    archive_value(*this, item);
}

// Stream book rows and events that span a journal page through the same
// archive field lists, including nested collections.
template<class Write>
struct SpanningSaveAr {
    static constexpr bool saving = true;
    Write& write;
    unsigned char* window;
    std::size_t capacity;
    std::size_t used = 0;

    template<class T>
    void operator()(const T& item) { archive_value(*this, const_cast<T&>(item)); }
    void raw(const void* data, std::size_t length) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        while (length != 0) {
            const auto n = std::min(length, capacity - used);
            std::memcpy(window + used, bytes, n);
            used += n;
            bytes += n;
            length -= n;
            if (used == capacity) flush();
        }
    }
    void flush() {
        if (used != 0) write(window, used);
        used = 0;
    }
};

// The seal starts with the complete page record, including its physical length.
// Only a spanning event needs a size pass; count its archive fields without
// copying them or treating the in-memory sizeof(CommandEvent) as a wire size.
struct JournalSizeAr {
    static constexpr bool saving = true;
    uint64_t length = 0;

    template<class T>
    void operator()(const T& item) { archive_value(*this, const_cast<T&>(item)); }
    void raw(const void*, std::size_t n) {
        if (n > std::numeric_limits<uint64_t>::max() - length)
            throw detail::ScratchIoError(EFBIG, "native o1 journal extent exhausted");
        length += n;
    }
};

// A refused request's external openings, copied out of the caller's readback
// while the command that refuses it still runs. That readback (an
// OpeningInputCursor, say) is call-local and never retained (native_order.hpp,
// OpeningInputCursor), yet the journal keeps the request and reads its list
// again whenever it pages the event, long after the call. The copy is the
// list as the readback answered it, in its order, up to the first index it
// could not read, and never validated (a refusal can be for those very
// handles); the event pages and reloads as that same list (archive_refused).
// A list the core itself froze or stored is immutable and owned by the core,
// so it is kept as it is. Finish the copy before the command's no-throw point.
void snapshot_refused_openings(Request& request, const Request& submitted) {
    // Refusal records the attempted size, including a sub-unit request.
    request.intent = submitted.intent;
    request.capacity = submitted.capacity;
    auto* bind = std::get_if<BindOpenings>(&request.owner);
    if (!bind || !bind->external_openings) return;
    const OpeningReadback& given = *bind->external_openings;
    if (dynamic_cast<const FrozenOpenings*>(&given)
        || dynamic_cast<const StoredOpeningRange*>(&given)) {
        return;
    }
    auto rows = std::make_shared<StoredOpeningRange>();
    const std::uint64_t count = given.count();
    for (std::uint64_t index = 0; index != count; ++index) {
        RequestHandle opening;
        if (with_opening_failure([&] { return given.opening_at(index, opening); })
            != ReadStatus::ok) break;
        rows->append(opening);
    }
    bind->external_openings = std::move(rows);
}

// A request the core refused (RejectedEvent, ReplaceRejectedEvent,
// NotWorkingEvent, InvalidHandleEvent) is journaled as it was given, before
// any freeze: a reload reads its external openings back as stored.
template <class Ar, class T>
void archive_refused(Ar& ar, T& item) {
    if constexpr (Ar::saving) {
        ar(item);
    } else {
        const bool outer = ar.openings_as_stored;
        ar.openings_as_stored = true;
        try {
            ar(item);
        } catch (...) {
            ar.openings_as_stored = outer;
            throw;
        }
        ar.openings_as_stored = outer;
    }
}

// Follow the archive schema without reading external ranges or walking
// their elements. A commit cannot allocate or do I/O to measure its row.
// Charge each retained definition reference conservatively, even if the
// working book or a neighbouring event also holds it.
struct JournalPayloadBytes {
    static constexpr bool saving = true;
    std::size_t bytes = 0;
    void raw(const void*, std::size_t) noexcept {}
    template<class T>
    void operator()(const T& item) noexcept {
        if constexpr (std::is_same_v<T, std::string>) {
            const auto address = reinterpret_cast<std::uintptr_t>(item.data());
            const auto object = reinterpret_cast<std::uintptr_t>(&item);
            if (address < object || address - object >= sizeof(item)) bytes += item.capacity() + 1;
        } else if constexpr (std::is_same_v<T, DefinitionRef>) {
            if (item) {
                bytes += sizeof(RequestDefinition);
                (*this)(item->request);
            }
        } else if constexpr (IsVector<T>::value) {
            bytes += item.capacity() * sizeof(typename T::value_type);
        } else if constexpr (IsOptional<T>::value) {
            if (item) (*this)(*item);
        } else if constexpr (IsVariant<T>::value) {
            std::visit([this](const auto& value) { (*this)(value); }, item);
        } else if constexpr (!std::is_trivially_copyable_v<T>) {
            archive_io(*this, const_cast<T&>(item));
        }
    }
};

// The external openings of a bound close (BindOpenings, OpeningsClose): how
// many, then each opening's handle in the readback's order. A reload freezes
// the list again, so a spilled row or a paged event keeps its membership
// rather than coming back with none; DefinitionMatchAr compares the same
// bytes, so a resident definition is reused only when its list is this one.
// A refused request's list was never frozen and is read back as stored; it
// was copied when its event was built (snapshot_refused_openings), so what is
// written here is never read through a caller's cursor. The handles are
// written inline even when the list crosses a journal transfer boundary.
template <class Ar>
void archive_external_openings(Ar& ar, std::shared_ptr<const OpeningReadback>& external) {
    if constexpr (std::is_same_v<Ar, JournalPayloadBytes>) return;
    std::uint64_t count = 0;
    if constexpr (Ar::saving) {
        count = external ? external->count() : 0;
        ar.raw(&count, sizeof count);
        for (std::uint64_t index = 0; index != count; ++index) {
            RequestHandle opening;
            if (with_opening_failure([&] { return external->opening_at(index, opening); })
                != ReadStatus::ok) {
                throw detail::ScratchIoError(EIO, "native opening readback");
            }
            ar(opening);
        }
    } else {
        ar.raw(&count, sizeof count);
        if (count == 0) {
            external.reset();
            return;
        }
        // The archive copies each handle as a fixed-width leaf.
        if (count > ar.remaining() / sizeof(RequestHandle)) {
            throw detail::ScratchIoError(EIO, "native o1 store record is truncated");
        }
        if (ar.payload) {
            for (std::uint64_t i = 0; i < count; ++i) {
                RequestHandle row{};
                ar(row);
                ar.payload->row(row, i, count);
            }
            return;
        }
        auto openings = std::make_shared<StoredOpeningRange>();
        RunIdentity run;
        for (std::uint64_t i = 0; i < count; ++i) {
            RequestHandle opening;
            ar(opening);
            if (!i) run = opening.run;
            openings->append(opening);
        }
        if (ar.openings_as_stored) {
            external = std::move(openings);
            return;
        }
        std::shared_ptr<const OpeningReadback> frozen;
        if (freeze_openings(run, *openings, frozen) != ReadStatus::ok) {
            throw detail::ScratchIoError(EIO, "native opening freeze");
        }
        external = std::move(frozen);
    }
}

template <class Ar> void archive_io(Ar& ar, BindOpenings& item) {
    ar(item.openings); ar(item.cycle);
    archive_external_openings(ar, item.external_openings);
}
template <class Ar> void archive_io(Ar& ar, OpeningsClose& item) {
    ar(item.openings); ar(item.cycle); ar(item.side); ar(item.enrollment);
    archive_external_openings(ar, item.external_openings);
}
template <class Ar> void archive_io(Ar& ar, SelectedExposure& item) {
    ar(item.cycle); ar(item.incarnations);
}
template <class Ar> void archive_io(Ar& ar, Request& item) {
    ar(item.intent); ar(item.label); ar(item.comment);
    // Only numbered requests prefix the ordinary trigger with a call.
    constexpr uint32_t numbered = std::variant_size_v<Trigger>;
    if constexpr (Ar::saving) {
        if (item.call_ordinal) { ar(numbered); ar(item.call_ordinal); }
        ar(item.trigger);
    } else {
        uint32_t index = 0;
        ar(index);
        item.call_ordinal = 0;
        if (index == numbered) { ar(item.call_ordinal); ar(index); }
        archive_variant_load<0>(ar, item.trigger, index);
    }
    ar(item.capacity); ar(item.owner); ar(item.group);
    // With its bit clear, the two priorities still follow the anchor directly.
    constexpr uint32_t batch_bit = uint32_t{1} << 30;
    uint32_t tag = 0;
    if constexpr (Ar::saving) {
        tag = static_cast<uint32_t>(item.anchor.index());
        if (item.batch) tag |= batch_bit;
        ar(tag);
        std::visit([&](auto& anchor) { ar(anchor); }, item.anchor);
        if (item.batch) ar(item.batch);
    } else {
        ar(tag);
        archive_variant_load<0>(ar, item.anchor, tag & ~batch_bit);
        item.batch = 0;
        if (tag & batch_bit) ar(item.batch);
    }
    ar(item.fill_priority.open); ar(item.fill_priority.path);
}
template <class Ar> void archive_io(Ar& ar, RequestDefinition& item) {
    ar(item.handle); ar(item.request); ar(item.birth); ar(item.predecessor);
    ar(item.origin); ar(item.root); ar(item.priority); ar(item.kept_binding);
}
template <class Ar> void archive_io(Ar& ar, LiveRequest& item) {
    // Keep the definition at the front for the journal's prefix comparison.
    ar(item.definition); ar(item.remaining); ar(item.authority); ar(item.trigger_state);
    ar(item.pending);
    ar(item.sizing_units); ar(item.sizing_scope); ar(item.sizing_price); ar(item.asked_units);
}
template <class Ar> void archive_io(Ar& ar, AcceptedEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.surface);
}
template <class Ar> void archive_io(Ar& ar, RejectedEvent& item) {
    ar(item.ordinal); archive_refused(ar, item.request); ar(item.reason); ar(item.surface);
    ar(item.decision_bar_index); ar(item.decision_time_ms);
}
template <class Ar> void archive_io(Ar& ar, ReplacedEvent& item) {
    ar(item.ordinal); ar(item.predecessor_definition); ar(item.successor_definition);
    ar(item.surface);
}
template <class Ar> void archive_io(Ar& ar, ReplaceRejectedEvent& item) {
    ar(item.ordinal); ar(item.live_definition); archive_refused(ar, item.attempted);
    ar(item.reason); ar(item.surface);
    ar(item.decision_bar_index); ar(item.decision_time_ms);
}
template <class Ar> void archive_io(Ar& ar, CancelledEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.reason); ar(item.cause);
    ar(item.prior_authority); ar(item.unexecuted); ar(item.pending);
    ar(item.decision_bar_index); ar(item.decision_time_ms);
}
template <class Ar> void archive_io(Ar& ar, NotWorkingEvent& item) {
    ar(item.ordinal); ar(item.target); archive_refused(ar, item.attempted); ar(item.surface);
}
template <class Ar> void archive_io(Ar& ar, InvalidHandleEvent& item) {
    ar(item.ordinal); ar(item.target); archive_refused(ar, item.attempted); ar(item.surface);
}
template <class Ar> void archive_io(Ar& ar, NoEffectEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.remaining); ar(item.authority);
    ar(item.cursor);
}
template <class Ar> void archive_io(Ar& ar, MatchRejectedEvent& item) {
    ar(item.ordinal); ar(item.reason); ar(item.definition); ar(item.remaining);
    ar(item.authority); ar(item.cursor); ar(item.attempted_terms);
}
template <class Ar> void archive_io(Ar& ar, CloseBoundEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.cycle); ar(item.side);
    ar(item.cursor); ar(item.before); ar(item.after);
}
template <class Ar> void archive_io(Ar& ar, ActivatedEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.kind); ar(item.before);
    ar(item.after); ar(item.reached_price); ar(item.cursor);
}
template <class Ar> void archive_io(Ar& ar, ExecutionAppliedEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.raw_price); ar(item.resolved_price);
    ar(item.current_ticket); ar(item.first_trade_index); ar(item.closed_trade_count);
    ar(item.opened_lot_incarnation); ar(item.closed_units); ar(item.opened_units);
    ar(item.filled_working); ar(item.remaining_before); ar(item.remaining_after);
    ar(item.allowance_before); ar(item.allowance_after); ar(item.terminal);
    ar(item.terminal_reason); ar(item.cycle_before); ar(item.cycle_after);
    ar(item.scope); ar(item.cursor);
}
template <class Ar> void archive_io(Ar& ar, ReservationReducedEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.cause); ar(item.recipient);
    ar(item.effect); ar(item.requested_delta); ar(item.actual_deduction);
    ar(item.before); ar(item.after);
}
template <class Ar> void archive_io(Ar& ar, DeferredGroupAdjustmentEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.cause); ar(item.recipient);
    ar(item.effect); ar(item.deferred_delta); ar(item.pending_before);
    ar(item.pending_after); ar(item.previous_pending_receipt);
}
template <class Ar> void archive_io(Ar& ar, QuantityBoundEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.source); ar(item.source_units);
    ar(item.prior_adjustment_ids); ar(item.pending_total); ar(item.effective_deduction);
    ar(item.remaining);
}
template <class Ar> void archive_io(Ar& ar, ArmedEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.before); ar(item.after);
    ar(item.enrollment); ar(item.quantity_resolution);
}
template <class Ar> void archive_io(Ar& ar, TermsResolvedEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.cursor); ar(item.input);
    ar(item.prior_adjustment_ids); ar(item.pending_total); ar(item.effective_deduction);
    ar(item.remaining_before); ar(item.remaining_after); ar(item.allowance_after);
}
template <class Ar> void archive_io(Ar& ar, MarginCallEvent& item) {
    ar(item.ordinal); ar(item.definition); ar(item.applied); ar(item.cursor); ar(item.side);
    ar(item.mark); ar(item.equity); ar(item.required); ar(item.liquidation_price);
    ar(item.units); ar(item.position_before); ar(item.position_after);
    ar(item.id); ar(item.bar_time_ms); ar(item.fill_price); ar(item.ticket);
}

// One page of spilled journal events: the absolute positions and ordinals it
// covers (both ascend from page to page) and where its serialized events are.
struct JournalPage {
    uint64_t first_position = 0;
    uint64_t count = 0;
    uint64_t first_ordinal = 0;
    uint64_t last_ordinal = 0;
    uint64_t offset = 0;
    uint64_t length = 0;
};

// A group-effect key without its run: both handles of a receipt are the
// core's own run (event_at and classify refuse any other).
struct ReceiptRec {
    uint64_t cause = 0;
    uint64_t recipient = 0;
    uint64_t outcome = 0;
    uint64_t effect = 0;
};

// Where the id list of one long chain starts, keyed by the ordinal of the
// resolution event that spent it.
struct ChainSegmentRec {
    uint64_t event_ordinal = 0;
    uint64_t offset = 0;
    uint64_t count = 0;
};

// Rows the working book keeps in live_. The others are spilled (BookSpill::leaves).
constexpr std::size_t kBookMax = 4096;

using native_matching::own_price;

[[gnu::noinline]] unsigned copy_texts(Request& at, const Request& asked, bool named, bool noted) {
    if (!named) at.label = asked.label;
    if (!noted) at.comment = asked.comment;
    return !named + !noted;
}

// Writes the texts of a call over those of another one, and says how many that took: one that
// is the same stays. Mostly both are, so only the look at them stands in the callers.
[[gnu::always_inline]] inline unsigned write_texts(Request& at, const Request& asked) {
    const bool named = internal::same_text(at.label, asked.label);
    const bool noted = internal::same_text(at.comment, asked.comment);
    return named && noted ? 0 : copy_texts(at, asked, named, noted);
}

// The same for all that a call asks for. What is no text is sooner written than compared.
unsigned write_request(Request& at, const Request& asked) {
    auto& [intent, label, comment, trigger, capacity, owner, group, anchor, fill_priority,
           call_ordinal, batch] = at;
    intent = asked.intent;
    trigger = asked.trigger;
    capacity = asked.capacity;
    // An owner can hold a list, so to write one is a call. Mostly there is none on either side.
    if (owner.index() || asked.owner.index()) owner = asked.owner;
    group = asked.group;
    anchor = asked.anchor;
    fill_priority = asked.fill_priority;
    call_ordinal = asked.call_ordinal;
    batch = asked.batch;
    return write_texts(at, asked);
}

// The same where the two calls differ in nothing that the queue knows but the price
// (same_but_price). They can still name other units, texts and numbers for the report.
unsigned write_again(Request& at, const Request& asked) {
    static_assert(std::variant_size_v<Capacity> == 1, "the calls have not been compared by it");
    assert(at.trigger.index() == asked.trigger.index() && at.intent.index() == asked.intent.index());
    at.intent = asked.intent;
    *own_price(at.trigger) = *own_price(asked.trigger);
    at.call_ordinal = asked.call_ordinal;
    return write_texts(at, asked);
}

// The number that an order keeps through all its replaces: that of its chain's first handle.
std::uint64_t first_number(const RequestDefinition& words) noexcept {
    return (words.root ? *words.root : words.handle).incarnation;
}

// The number that no other definition of the run has: the last one issued for its order.
std::uint64_t own_number(const RequestDefinition& words) noexcept {
    return words.priority ? words.priority : words.handle.incarnation;
}

// Room for a run's definitions. One that has gone leaves its words there, and a later one is
// written over them: nothing is taken apart and built anew, and a text finds its memory. The
// later one has a count of its own, so a weak pointer to the old one stays empty. Only the run
// takes room, and what it gives back itself stands ready at once. A program can keep a
// definition longer than the run, and drop it on any thread.
class DefinitionRoom {
    struct Free {
        Free* next = nullptr;
    };
    struct Place final : Free {
        RequestDefinition words;
        // What the library counts their holders with.
        alignas(std::max_align_t) std::byte count[48];
    };
    // Nobody has the words any more. A list of lots goes at once, and so does a long text.
    struct Gone {
        void operator()(RequestDefinition* words) const noexcept {
            auto& request = words->request;
            if (std::holds_alternative<BindOpenings>(request.owner)) request.owner = Independent{};
            for (auto* text : {&request.label, &request.comment})
                if (text->capacity() > 256) std::string().swap(*text);
        }
    };
    // Hands the library the memory of the count. When the count has gone, the place is free.
    template <class T>
    struct Count {
        using value_type = T;
        DefinitionRoom* room;
        Place* place;

        Count(DefinitionRoom* of, Place* at) noexcept : room(of), place(at) {}
        template <class U>
        Count(const Count<U>& other) noexcept : room(other.room), place(other.place) {}
        T* allocate(std::size_t) noexcept {
            static_assert(sizeof(T) <= sizeof(Place::count) && alignof(T) <= alignof(std::max_align_t));
            return reinterpret_cast<T*>(place->count);
        }
        void deallocate(T*, std::size_t) noexcept { room->give(place); }
        template <class U>
        bool operator==(const Count<U>& other) const noexcept { return place == other.place; }
        template <class U>
        bool operator!=(const Count<U>& other) const noexcept { return place != other.place; }
    };
    static constexpr std::size_t most = 64;   // no more stand ready
    // An order that is sent anew finds here what it said before: in the column of its number,
    // if that was empty.
    std::array<Place*, most> ready_{};
    // The last two definitions of the column's order, if the newer one asked for nothing new
    // but a price. Each stands here with its own number, and 0 is none.
    struct Alike {
        std::uint64_t older = 0, newer = 0;
    };
    std::array<Alike, most> alike_{};
    std::uint64_t full_ = 0;                  // the columns with a place
    std::size_t out_ = 0;                     // how many are in use
    std::uint64_t collected_ = 0;             // how many have come back by way of back_
    std::uint64_t taken_ = 0;                 // how many were ever in use
    std::atomic<Free*> back_{nullptr};        // given back elsewhere since the run last looked
    Free ended_;                              // stands in back_ once the run has ended
    std::atomic<std::ptrdiff_t> left_{0};     // in use behind that

    DefinitionRoom() = default;
    // The column of this order. If that is empty, a program that makes the same calls again and
    // again finds its words in the next one: there stood the order that has been gone longest.
    // Its label tells at a glance, and is compared whole when the words are written. With
    // another one it is the last order before this, whose place is sooner at hand.
    std::size_t likely(std::uint64_t order, const std::string& label) const noexcept {
        const std::size_t at = order % most;
        // Turned so that this column comes first and the one before it last.
        const std::uint64_t turned = full_ >> at | full_ << (-at % most);
        const std::size_t oldest = (at + __builtin_ctzll(turned)) % most;
        const std::string& had = ready_[oldest]->words.request.label;
        if (oldest == at || (!label.empty() && had.size() == label.size() && had.front() == label.front()))
            return oldest;
        return (at + most - 1 - __builtin_clzll(turned)) % most;
    }
    void put(std::size_t at, Place* place) noexcept {
        ready_[at] = place;
        full_ |= std::uint64_t{1} << at;
    }
    void keep(Place* place) noexcept {
        --out_;
        if (!~full_) return delete place;
        std::size_t at = first_number(place->words) % most;
        if (full_ >> at & 1) at = __builtin_ctzll(~full_);
        put(at, place);
    }
    void collect(Free* list) noexcept {
        for (; list; ++collected_) keep(static_cast<Place*>(std::exchange(list, list->next)));
    }
    // None stands ready. Most calls find one, so this stands beside their way.
    [[gnu::noinline]] void refill() {
        if (back_.load(std::memory_order_relaxed))
            collect(back_.exchange(nullptr, std::memory_order_acquire));
        if (!full_) put(0, new Place);
    }
    void leave() noexcept {
        this->~DefinitionRoom();
        detail::LiveMemory::give(this);
    }

public:
    // It is a block of the run itself, which says whether a thread works on that run.
    static DefinitionRoom* make() {
        return ::new (detail::LiveMemory::take(sizeof(DefinitionRoom))) DefinitionRoom;
    }
    std::uint64_t collected() const noexcept { return collected_; }
    std::uint64_t taken() const noexcept { return taken_; }
    Alike& alike(std::uint64_t order) noexcept { return alike_[order % most]; }
    // A definition that nobody else has yet, for the order whose chain began with this number.
    // It has the words of another one, mostly those that this order had before, or one with
    // this label. They are written over now, so nothing is like them any more.
    std::shared_ptr<RequestDefinition> take(std::uint64_t order, const std::string& label) {
        if (!full_) refill();
        const std::size_t at = likely(order, label);
        full_ ^= std::uint64_t{1} << at;
        ++out_;
        ++taken_;
        Place* const place = ready_[at];
        alike(first_number(place->words)) = {};
        return std::shared_ptr<RequestDefinition>(&place->words, Gone{},
                                                  Count<RequestDefinition>(this, place));
    }
    void give(Place* room) noexcept {
        auto* next = back_.load(std::memory_order_relaxed);
        if (next != &ended_ && detail::LiveMemory::works_on(this)) return keep(room);
        while (next != &ended_) {
            room->next = next;
            if (back_.compare_exchange_weak(next, room, std::memory_order_release,
                                            std::memory_order_relaxed)) return;
        }
        delete room;
        // The last one of a run that has ended. Below 1 the run is still counting them.
        if (left_.fetch_sub(1, std::memory_order_acq_rel) == 1) leave();
    }
    // The run has ended. The last definition takes the rest with it.
    struct End {
        void operator()(DefinitionRoom* room) const noexcept {
            room->collect(room->back_.exchange(&room->ended_, std::memory_order_acq_rel));
            for (; room->full_; room->full_ &= room->full_ - 1)
                delete room->ready_[__builtin_ctzll(room->full_)];
            const auto left = static_cast<std::ptrdiff_t>(room->out_);
            if (room->left_.fetch_add(left, std::memory_order_acq_rel) + left == 0) room->leave();
        }
    };
    using Owner = std::unique_ptr<DefinitionRoom, End>;
};

}  // namespace

// The command journal: the newest events resident in fixed chunks, the older
// ones written as pages to a scratch file and read back through a small cache.
// Chunks never move, so a reference to a resident event survives appends and
// retirements of other events; a spill writes the oldest events and frees
// their chunk. Positions are absolute (the core's history_base()..
// history_end()), ordinals ascend with positions.
struct WorkingRequestCore::JournalStore {
    std::size_t cohort_bytes = 0;
    detail::StoreLease cohort_charge;
    std::unique_ptr<detail::DiskIdTable<std::uint64_t>> cohort_index;
    std::string cohort_directory;
    std::shared_ptr<detail::ScratchRun> cohort_run = detail::ScratchRun::current();
    detail::NativeRowPrefix cohort_prefix;
    std::size_t cohort_retired = 0;
    bool released = false;
    // Construction policy for the three lazy tail stores. Keeping physical
    // policy in this existing opaque owner preserves the public core layout.
    TailWindowConfig tail_windows;
    std::optional<std::array<CacheCapacity, 3>> tail_cache_capacities;
    // The open range occupies one slot in the core. Completed ranges survive
    // journal retirement and share the run's scratch directory.
    using IssuedRow = std::array<uint64_t, 2>;
    using IssuedLog = TailLog<IssuedRow, CacheDefaults::id_window_bytes / sizeof(IssuedRow) - 1>;
    std::unique_ptr<IssuedLog> issued;
    detail::CommandScratchStore* codec = nullptr; // borrowed, run-owned backing
    mutable std::vector<std::byte> codec_page; // allocated once from store geometry
    mutable std::array<std::optional<CommandEvent>, 4> codec_values;
    mutable std::array<uint64_t, 4> codec_positions{};
    mutable std::size_t codec_next = 0;
    std::size_t payload_bytes = CacheDefaults::NativeWindows{}.event_payload_bytes;
    SessionKey session;
    DefinitionRoom::Owner definitions; // made with the first call
    CallWork work;

    DefinitionRoom& room() {
        if (!definitions) open_room();
        return *definitions;
    }
    [[gnu::noinline]] void open_room() { definitions.reset(DefinitionRoom::make()); }
    // What a call asks for, in a definition that nobody else has yet. The order's chain began
    // with this number.
    std::shared_ptr<RequestDefinition> define(std::uint64_t order, const Request& asked) {
        auto definition = room().take(order, asked.label);
        work.texts += write_request(definition->request, asked);
        ++work.whole;
        return definition;
    }
    // The same for an order at market for itself, with its units as they were counted. Of all
    // that it doesn't have the old words are only taken out.
    std::shared_ptr<RequestDefinition> define_alone(std::uint64_t order, const Request& asked,
                                                    double units) {
        auto definition = room().take(order, asked.label);
        auto& [intent, label, comment, trigger, capacity, owner, group, anchor, fill_priority,
               call_ordinal, batch] = definition->request;
        static_assert(std::variant_size_v<Capacity> == 1, "this order would have to say which");
        if (const auto* flow = as_transact(asked.intent)) intent = Transact{units, flow->roundoff};
        else if (as_flatten(asked.intent)) intent = Flatten{};
        else intent = Reduce{ExplicitUnits{units}};
        trigger = Market{};
        if (owner.index()) owner = Independent{};
        group = NoGroup{};
        anchor = Absolute{};
        fill_priority = {};
        call_ordinal = asked.call_ordinal;
        batch = 0;
        work.texts += write_texts(definition->request, asked);
        ++work.whole;
        return definition;
    }
    // The same for an order that asks for nothing new but a price. `number` is the one it gets.
    // If its last call was such a one too, it mostly gets the words back that it had before
    // that call, and they are the same but for the price.
    std::shared_ptr<RequestDefinition> define_again(const RequestDefinition& before,
                                                    std::uint64_t number, const Request& asked) {
        const std::uint64_t order = first_number(before), last = own_number(before);
        auto& alike = room().alike(order);
        const auto known = alike;
        auto definition = room().take(order, asked.label);
        if (known.newer == last && known.older == own_number(*definition)) {
            work.texts += write_again(definition->request, asked);
        } else {
            work.texts += write_request(definition->request, asked);
            ++work.whole;
        }
        alike = {last, number};
        return definition;
    }
    void bind(detail::CommandScratchStore& store) {
        if (store.status() == ReadStatus::io_error)
            detail::rethrow_carried_scratch_failure(store.carried_failure());
        if (codec || end != 0 || store.status() != ReadStatus::ok || store.record_count() != 0
            || store.transaction_active())
            throw std::invalid_argument("journal codec requires an empty committed store");
        codec_page.resize(store.page_size());
        codec = &store;
        fits = 0;
    }
    void check(ReadStatus status) const {
        if (status == ReadStatus::ok) return;
        if (status == ReadStatus::io_error) {
            if (codec) detail::rethrow_carried_scratch_failure(codec->carried_failure());
            throw detail::ScratchIoError(EIO, "native journal codec I/O");
        }
        throw std::logic_error("native journal codec invalid storage");
    }
    const CommandEvent& codec_at(uint64_t position, std::optional<CommandEvent>* transfer = nullptr) const {
        for (std::size_t i = 0; i != codec_values.size(); ++i)
            if (codec_values[i] && codec_positions[i] == position) return *codec_values[i];
        detail::ScratchRecordInfo info;
        check(detail::journal_codec::find(*codec, position, info));
        const detail::journal_codec::StoreSource source(*codec, info.handle, info.value_bytes);
        const auto slot = codec_next % codec_values.size();
        const bool transient = transfer && info.value_bytes > payload_bytes;
        if (!transient) prepare_reload(slot, info.value_bytes);
        else if (extra_frames.limited() && info.value_bytes > kSpillPageBytes) release_large_slots();
        CommandEvent value;
        try {
            check(read_stored_journal_event(source, {codec_page.data(), codec_page.size()}, value, &session));
        } catch (...) {
            if (!transient && extra_frames.limited()) { evict(slot); charge(); }
            throw;
        }
        // A visitor needs the decoded value only until its callback returns.
        if (transient) return transfer->emplace(std::move(value));
        ++codec_next;
        codec_values[slot] = std::move(value);
        codec_positions[slot] = position;
        if (extra_frames.limited()) {
            reload_excess[slot] = excess(payload(*codec_values[slot]));
            charge(slot);
        }
        return *codec_values[slot];
    }
    // A page holds a contiguous prefix of one chunk, up to kChunk events.
    // Bound decoded events by complete transaction chunks.
    static constexpr std::size_t kChunk = 32;
    static constexpr std::size_t kMaxResident = 2048;
    std::size_t limit = kMaxResident;
    // Each event starts with a uint32_t alternative and a uint64_t ordinal.
    // Pack whole events into one transfer. An event larger than an empty
    // transfer gets its own page record covering as many transfers as it needs.
    static constexpr std::size_t kSpillPageBytes = 32768;
    static_assert(sizeof(uint32_t) == 4 && sizeof(uint64_t) == 8,
                  "journal event tag/ordinal byte widths");
    // Every page ends with a seal: one uint64_t after its last event, folded
    // from the page's record (the positions and ordinals it covers, its
    // offset and its length) and from every byte of its events. load folds it
    // again, from the record it is given and the bytes it has just read,
    // before it decodes any of them, and refuses the page when the two
    // differ. So a page that reads back zeroed, partly overwritten, from
    // another place in the file, or under a record that no longer describes
    // it is a typed read failure, never events. The seal is counted in
    // JournalPage::length, not in kSpillPageBytes. A spanning page also
    // stores a seal at each transfer boundary so the decoder can recheck
    // the exact bytes in its buffer after the full-page check.
    static constexpr std::size_t kPageSealBytes = sizeof(uint64_t);
    static constexpr std::size_t kSealedPageBytes = kSpillPageBytes + kPageSealBytes;
    // FNV-1a's offset and prime, one word at a time: a bijection of the
    // accumulator for a fixed word and of the word for a fixed accumulator,
    // so a change confined to one word always changes the accumulator.
    static constexpr uint64_t kSealSeed = 14695981039346656037ULL;
    static constexpr uint64_t kSealPrime = 1099511628211ULL;
    static constexpr uint64_t seal_word(uint64_t accumulator, uint64_t word) noexcept {
        accumulator ^= word;
        accumulator *= kSealPrime;
        accumulator ^= accumulator >> 29;
        return accumulator;
    }
    // One pass over bytes that are already in memory: no I/O, no allocation.
    // The events are folded as native words, a short last one padded with
    // zeros (the length is folded with the record). Bit 0 of a seal is always
    // set: no seal is zero, so bytes that read back as zeros never hold the
    // seal of any page.
    static uint64_t page_seal(const JournalPage& page) noexcept {
        uint64_t seal = kSealSeed;
        seal = seal_word(seal, page.first_position);
        seal = seal_word(seal, page.count);
        seal = seal_word(seal, page.first_ordinal);
        seal = seal_word(seal, page.last_ordinal);
        seal = seal_word(seal, page.offset);
        return seal_word(seal, page.length);
    }
    static uint64_t seal_events(uint64_t seal, const unsigned char* events,
                                std::size_t length) noexcept {
        std::size_t at = 0;
        for (; length - at >= sizeof(uint64_t); at += sizeof(uint64_t)) {
            uint64_t word = 0;
            std::memcpy(&word, events + at, sizeof word);
            seal = seal_word(seal, word);
        }
        if (at != length) {
            uint64_t word = 0;
            std::memcpy(&word, events + at, length - at);
            seal = seal_word(seal, word);
        }
        return seal;
    }
    static_assert(kSpillPageBytes % sizeof(uint64_t) == 0, "only the last word needs padding");
    [[noreturn]] static void refuse_seal() {
        throw detail::ScratchIoError(EIO, "native o1 journal page does not read back as written");
    }
    // Each checkpoint is also a word in the next fold. The last seal covers
    // the directory record and every preceding physical byte of the page.
    struct SealedPageReader {
        const ExtFile& data;
        unsigned char* bytes;
        uint64_t offset;
        uint64_t left;
        uint64_t seal;

        std::size_t read() {
            const auto length = static_cast<std::size_t>(std::min<uint64_t>(left, kSealedPageBytes));
            if (length <= kPageSealBytes) refuse_seal();
            data.read(offset, bytes, length);
            const auto payload = length - kPageSealBytes;
            seal = seal_events(seal, bytes, payload);
            uint64_t stored;
            std::memcpy(&stored, bytes + payload, kPageSealBytes);
            if (stored != (seal | 1u)) refuse_seal();
            if (length < left) seal = seal_word(seal, stored);
            offset += length;
            left -= length;
            return payload;
        }
    };
    struct Chunk {
        std::array<std::optional<CommandEvent>, kChunk> slot;
    };
    static_assert(sizeof(Chunk) == kChunk * sizeof(std::optional<CommandEvent>),
                  "resident journal chunk contains exactly kChunk event slots");
    static_assert(sizeof(Chunk) + kSpillPageBytes <= detail::StoreMemory::journal_frame);
    detail::StoreLease commit_frames, reload_frames;
    mutable detail::StoreLease extra_frames;
    std::size_t chunk_charge = 0;
    std::size_t commit_payload = 0;
    // The page journal and the bound codec are alternative backings.
    mutable std::array<std::size_t, 4> reload_excess{};
    struct Cached {
        bool valid = false;
        uint64_t page_no = 0;
        uint64_t first_position = 0;   // the absolute positions the page covers
        uint64_t count = 0;
        std::vector<CommandEvent> events;
    };
    // One lazy fixed allocation per journal. A writer never aliases a reload,
    // and each cache slot keeps its own input bytes. Owning payload decoding
    // below the event vector (definitions, strings, nested vectors) is separate.
    struct SpillStorage {
        std::array<unsigned char, kSealedPageBytes> write;
        std::array<std::array<unsigned char, kSealedPageBytes>, 4> read;
    };
    static_assert(sizeof(SpillStorage) == 5 * kSealedPageBytes,
                  "one spill buffer and four distinct reload buffers");

    std::vector<std::unique_ptr<Chunk>> chunks;
    // The most recent chunk a retirement or a spill emptied, kept for the next
    // append, so a journal that is retired as it grows cycles one chunk
    // through the heap instead of allocating and freeing one per page of events.
    std::unique_ptr<Chunk> spare;
    uint64_t chunk0_base = 0;   // absolute position held by chunks[0].slot[0]
    uint64_t first = 0;         // first resident absolute position
    uint64_t end = 0;           // one past the newest event
    // Every position below this has its slot already. Appending and retiring rows only raise
    // the true number, which has_room looks up again; whatever lowers it sets this to 0.
    uint64_t fits = 0;
    // A fill has a place from ahead of its trade until its row is there. A row that comes in between takes
    // that place, so whoever asks for room meanwhile gets one place more.
    std::size_t owed = 0;
    EventDigest digest;         // of every event up to there

    // The row of an accepted or replaced order, of a close's binding and of a child's arming goes
    // with its window before anybody has read it, mostly. So it is only noted, and its slot stays
    // empty until make_events makes the event: for whoever reads such a row, or before the
    // definition that it names goes where make_events doesn't look. A note takes over the
    // definition that a replaced order had or a child without its price, or the words of it that
    // the call or the fill has written over. So a window of notes counts no reference and closes
    // without touching a row.
    struct Note {
        uint64_t position = 0, ordinal = 0;
        uint64_t order = 0;     // the order's number behind this
        // What a replaced order was, none if it has kept its definition. Or a child without its price.
        DefinitionRef before;
        native_matching::CallWords said; // which said this then
        uint64_t cause = 0;     // where the fill stands that has armed the child
        FromOwnerFill hung;     // how far from that fill the child was to stand,
        bool priced = false;    // if its price was written into its definition
        std::size_t kind = 0;   // the event's, as kind_of counts them
        CommandSurface surface = CommandSurface::General;
    };
    static constexpr bool arms(std::size_t kind) noexcept {
        return kind == kind_of<QuantityBoundEvent>() || kind == kind_of<ArmedEvent>();
    }
    static constexpr bool notable(std::size_t kind) noexcept {
        return kind == kind_of<AcceptedEvent>() || kind == kind_of<ReplacedEvent>()
            || kind == kind_of<CloseBoundEvent>() || arms(kind);
    }
    // The same for a fill that ends its order: the numbers that its event is made of. It has the
    // order's definition, so no other row has to be there for it.
    struct FillNote {
        uint64_t position = 0, ordinal = 0;
        DefinitionRef definition;
        double raw_price = 0, price = 0, ticket = 0;
        std::size_t first_trade = 0, closed_trades = 0;
        uint64_t opened_lot = 0;
        double closed = 0, opened = 0, filled = 0;
        Remaining before;       // what the order had left, and has behind it
        RemainingUnits left;
        AppliedTerminalReason reason = AppliedTerminalReason::WorkingUnitsSatisfied;
        int64_t cycle_before = 0, cycle_after = 0;
        execution::CloseScope scope;
        MatchCursor cursor;
        // The event takes the definition over.
        ExecutionAppliedEvent make(ExecutionScope&& lots, bool goes_on);
    };
    uint64_t filled = 0;        // where the newest fill stands
    std::size_t noted = 0;      // without the fills
    std::size_t fills_noted = 0;
    // The last window closed as a whole and nobody had read a notable row in it. Behind a
    // reader, also one of this window, they are made at once.
    bool unread = false;
    bool was_read = false;
    // Fills have readers of their own, and the last window that had one counts.
    bool fills_unread = false;
    bool fill_read = false;
    bool has_fill = false;
    // The closes among the notes were all bound by one opening, to one position.
    bool bound = false;
    bool lent = false; // a note can hold a definition
    // An event of this window can have the definition of an order up to this number that lives
    // on. A fill has that of its own order alone. Behind any other such event it is each number.
    uint64_t named = 0;
    static constexpr uint64_t each_number = std::numeric_limits<uint64_t>::max();
    // Whoever stands outside the run can have any definition up to this number. Such a one
    // stays as it is.
    uint64_t shown = 0;
    PositionNonflat opening;
    MatchCursor bound_at;
    std::array<Note, 32> notes;
    std::array<FillNote, 8> fills;

    TailLog<JournalPage, 16> pages;
    ExtFile data;
    mutable std::array<Cached, 4> cache{};
    mutable std::size_t cache_next = 0;
    std::unique_ptr<SpillStorage> spill;
    // The directory this core's stores spill into ("": TMPDIR, then /tmp), set
    // beside the successor roots'. The journal exists for the whole life of a
    // bound core, so it is where the core keeps it (scratch_directory): the
    // core itself holds no string for it.
    std::string where;

    explicit JournalStore(const RunIdentity& identity) : session(identity.session_key) {
        cohort_prefix.configure({}, {});
        if (detail::StoreMemory::current() && detail::StoreMemory::current()->limited())
            extra_frames.resize(detail::Store::events, 0);
        chunks.reserve(kMaxResident / kChunk + 4);
    }
    static std::size_t payload(const CommandEvent& event) noexcept {
        JournalPayloadBytes size;
        size(event);
        return size.bytes;
    }
    static std::size_t excess(std::size_t bytes) noexcept {
        return bytes - std::min(bytes, kSpillPageBytes);
    }
    void evict(std::size_t i) const noexcept {
        cache[i].valid = false;
        cache[i].events.clear();
        codec_values[i].reset();
        reload_excess[i] = 0;
    }
    // Frames already pay for their first payload. Lease only the excess,
    // alongside optional chunks. Never evict the row being returned. If it
    // alone exceeds the grant, it is the one working row until the next miss.
    void charge(std::size_t keep = 4) const noexcept {
        if (!extra_frames.limited()) return;
        auto wanted = chunk_charge + excess(commit_payload);
        for (auto bytes : reload_excess) wanted += bytes;
        for (std::size_t i = 0; i < reload_excess.size(); ++i) {
            if (extra_frames.resize(detail::Store::events, wanted) == wanted) return;
            if (i != keep) {
                wanted -= reload_excess[i];
                evict(i);
            }
        }
        extra_frames.resize(detail::Store::events, wanted);
    }
    void prepare_reload(std::size_t slot, std::uint64_t bytes) const noexcept {
        if (!extra_frames.limited()) return;
        evict(slot);
        reload_excess[slot] = excess(bytes);
        charge(slot);
    }
    void release_large_slots() const noexcept {
        for (std::size_t i = 0; i < reload_excess.size(); ++i)
            if (reload_excess[i]) evict(i);
        charge();
    }
    void release() noexcept {
        released = true;
        first = end;
        forget_notes();
        issued.reset();
        // No more cohorts can be written. Any surviving rows hold their
        // own backing; the writer must not keep the entire run alive.
        cohort_run.reset();
        pages.reset();
        data.reset();
        decltype(chunks){}.swap(chunks);
        fits = 0;
        spare.reset();
        definitions.reset();
        cache = {};
        spill.reset();
        commit_frames.reset();
        reload_frames.reset();
        extra_frames.reset();
        // The codec is borrowed. Drop its readback cache and the borrow.
        codec = nullptr;
        decltype(codec_page){}.swap(codec_page);
        codec_values = {};
    }
    // Called by a beyond-resident reserve before the operation it provisions,
    // or lazily by the first unreserved spill. No added page/cache allocation
    // is charged to a core whose reservations and history stay resident.
    void prepare_spill() {
        if (!spill) {
            reload_frames.resize(detail::Store::journal,
                                 cache.size() * detail::StoreMemory::journal_frame);
            auto storage = std::make_unique<SpillStorage>();
            for (Cached& slot : cache) slot.events.reserve(kChunk);
            spill = std::move(storage);
        }
        data.prepare(data.size() + kSealedPageBytes);
        pages.prepare();
    }
    void set_directory(const std::string& directory) {
        pages.set_directory(directory);
        data.set_directory(directory);
        if (issued) issued->set_directory(directory);
        where = directory;
        if (spill) prepare_spill();
    }
    std::size_t resident_count() const noexcept { return static_cast<std::size_t>(end - first); }
    // Every spilled event has been retired: the page table, the file behind
    // it and the decoded pages are dropped, so a journal that is pinned,
    // spills and is released again leaves no dead pages on disk.
    void release_pages() noexcept {
        pages.reset();
        data.reset();
        for (std::size_t i = 0; i < cache.size(); ++i) evict(i);
        charge();
        cache_next = 0;
    }
    std::optional<CommandEvent>& slot_at(uint64_t position) const noexcept {
        const uint64_t relative = position - chunk0_base;
        return chunks[static_cast<std::size_t>(relative / kChunk)]
                   ->slot[static_cast<std::size_t>(relative % kChunk)];
    }
    const CommandEvent& resident_at(uint64_t position) const {
        if (codec) return codec_at(position);
        const auto& event = slot_at(position);
        assert(event && "a noted row is made before it is read");
        return *event;
    }
    std::size_t all_noted() const noexcept { return noted + fills_noted; }
    bool is_note(uint64_t position) const noexcept {
        return all_noted() && position >= first && !slot_at(position);
    }
    // The number of a row in memory, which its note has too.
    uint64_t number_at(uint64_t position) const noexcept {
        if (const auto& event = slot_at(position)) return event_ordinal(*event);
        for (std::size_t i = 0; i != fills_noted; ++i)
            if (fills[i].position == position) return fills[i].ordinal;
        const Note* note = notes.data();
        while (note->position != position) ++note;
        return note->ordinal;
    }
    bool takes_notes(std::size_t count) const noexcept {
        return unread && !was_read && count <= notes.size() - noted;
    }
    // A call that asks for nothing new but a price (same_but_price): can it be written over
    // what its order says? Not where somebody needs the old words as they stand: a program
    // that has seen them, or an event, also one that is made to have room for this note. The
    // last report point has a copy of what changes.
    bool writes_over(const RequestDefinition& words, const Request& asked,
                     const ReplaceOptions& options) noexcept {
        const auto* flow = as_transact(asked.intent);
        return free_to_write(words) && !options.keep_handle && !options.keep_binding
            && !words.priority && !words.kept_binding && words.origin == RequestOrigin::Host
            && (!flow || native_matching::double_bits(flow->roundoff)
                    == native_matching::double_bits(as_transact(words.request.intent)->roundoff))
            && internal::same_text(words.request.label, asked.label)
            && internal::same_text(words.request.comment, asked.comment);
    }
    // Does so. The next note keeps what stood there.
    void write_over(RequestDefinition& words, const Request& asked, uint64_t number,
                    Birth birth) noexcept {
        notes[noted].said = native_matching::call_words(words);
        if (words.predecessor) words.predecessor->incarnation = words.handle.incarnation;
        else words.root = words.predecessor = words.handle;
        words.handle.incarnation = number;
        words.birth = birth;
        words.request.call_ordinal = asked.call_ordinal;
        *own_price(words.request.trigger) = *own_price(asked.trigger);
        take_root(words);
    }
    bool free_to_write(const RequestDefinition& words) noexcept {
        const uint64_t number = own_number(words);
        return takes_notes(1) && has_room(1) && number > named && number > shown;
    }
    // The fill of its parent gives a child the price that it was sent without. Can that be
    // written into what the child says? The start of a trail is no price of its own.
    bool prices_child(const RequestDefinition& words, double level) noexcept {
        return free_to_write(words) && std::isfinite(level) && own_price(words.request.trigger)
            && std::holds_alternative<FromOwnerFill>(words.request.anchor);
    }
    void price_child(RequestDefinition& words, double level) noexcept {
        auto& row = notes[noted];
        row.said = native_matching::call_words(words);
        row.hung = std::get<FromOwnerFill>(words.request.anchor);
        [[maybe_unused]] const bool priced = install_anchored_level(words.request, level);
        assert(priced && "prices_child has said yes");
    }
    // The same for a call that names an order and its price alone (move_price). The order keeps
    // its handle, so the number of such a call is its priority. The last report point reads in
    // the definition whether there is one, and which binding is carried. So both stand there
    // already: with its first new price an order gets another definition.
    bool prices_over(const RequestDefinition& words, const std::optional<PositionNonflat>& carried) noexcept {
        const auto& kept = words.kept_binding;
        return free_to_write(words) && words.priority && kept.has_value() == carried.has_value()
            && (!kept || (kept->cycle == carried->cycle && kept->side == carried->side));
    }
    void write_price(RequestDefinition& words, double price, uint64_t number, Birth birth) noexcept {
        notes[noted].said = native_matching::call_words(words);
        words.priority = number;
        words.birth = birth;
        *own_price(words.request.trigger) = price;
    }
    // What an order said before such a call, or a child before that fill, for an event that
    // somebody reads.
    DefinitionRef as_before(const RequestDefinition& now, const Note& note) {
        const auto& said = note.said;
        auto then = room().take(first_number(now), now.request.label);
        *then = now;
        if (arms(note.kind)) then->request.anchor = note.hung;
        (then->priority ? then->priority : then->handle.incarnation) = said.number;
        then->birth = said.birth;
        then->request.call_ordinal = said.call_ordinal;
        *own_price(then->request.trigger) = said.price;
        if (said.predecessor) {
            then->predecessor->incarnation = said.predecessor;
        } else {
            then->predecessor.reset();
            then->root.reset();
        }
        return then;
    }
    // Can so many closes that are bound now stay notes? They keep one opening, so behind
    // others of this window they have to be bound at the same point to the same position.
    bool notes_binding(std::size_t closes, const PositionNonflat& book, const MatchCursor& at) noexcept {
        if (!takes_notes(closes)) return false;
        if (bound)
            return opening.cycle == book.cycle && opening.side == book.side && bound_at == at;
        opening = book;
        bound_at = at;
        return true;
    }
    // It adds to the digest what its event would, but for an order's new number (take_root).
    // This stands in its callers: each knows the kind, and most leave no definition.
    [[gnu::always_inline]] void note(std::size_t kind, uint64_t ordinal, uint64_t order,
                                     DefinitionRef&& before, CommandSurface surface) noexcept {
        take_kind(kind, ordinal, 0);
        if (kind == kind_of<CloseBoundEvent>()) bound = true;
        // Written at its place, field by field. No definition is left there (forget_notes).
        auto& row = notes[noted++];
        row.position = end++;
        row.ordinal = ordinal;
        row.order = order;
        assert((!before || (kind != kind_of<AcceptedEvent>() && kind != kind_of<CloseBoundEvent>()))
               && "only a replaced order and a child with its price leave a definition");
        assert(!row.before && "a note has left its definition here");
        if (before) {
            row.before.swap(before);
            lent = true;
        }
        row.kind = kind;
        row.surface = surface;
    }
    bool takes_fill() const noexcept {
        return fills_unread && !fill_read && fills_noted != fills.size();
    }
    // The next fill's note has been written.
    void note_fill() noexcept {
        auto& row = fills[fills_noted++];
        take_kind(kind_of<ExecutionAppliedEvent>(), row.ordinal, fill_reason(true, row.reason));
        ++digest.fills;
        has_fill = true;
        filled = row.position = end++;
    }
    // Where this fill stands, if it is the newest one and its row is still here.
    std::optional<uint64_t> fill_row(uint64_t ordinal) const noexcept {
        if (filled < first || filled >= end) return std::nullopt;
        const auto& row = slot_at(filled);
        const auto* const fill = row ? as_applied(*row) : nullptr;
        if (!fill || fill->ordinal != ordinal) return std::nullopt;
        return filled;
    }
    // The same for so many closes that one step binds, each under the next number. `bind` binds
    // the i-th of them under its number and answers which order it is. What all of them only
    // raise is written once.
    template <class Bind>
    [[gnu::always_inline]] void note_closes(std::size_t count, uint64_t ordinal, const Bind& bind) noexcept {
        constexpr auto kind = kind_of<CloseBoundEvent>();
#ifndef NDEBUG
        const auto before = digest;
        for (std::size_t i = 0; i != count; ++i) take_kind(kind, ordinal + i, 0);
        const auto one_by_one = std::exchange(digest, before);
#endif
        auto sum = digest.events;
        for (auto left = count; left; --left) {
            EventDigest::add(sum, kind);
            EventDigest::add(sum, 0);
        }
        digest.events = sum;
        digest.count += count;
        digest.newest = ordinal + count - 1;
        const auto position = end;
        auto* const rows = notes.data() + noted;
        for (std::size_t i = 0; i != count; ++i) {
            auto& row = rows[i];
            row.position = position + i;
            row.ordinal = ordinal + i;
            row.order = bind(i, ordinal + i);
            assert(!row.before && "a note has left its definition here");
            row.kind = kind;
            row.surface = CommandSurface::General;
        }
        end = position + count;
        noted += count;
        bound = true;
        assert(digest.events == one_by_one.events && digest.count == one_by_one.count
               && digest.newest == one_by_one.newest && "several closes add something else than one by one");
    }
    void forget_notes() noexcept {
        if (std::exchange(lent, false))
            while (noted) notes[--noted].before.reset();
        noted = 0;
        while (fills_noted) fills[--fills_noted].definition.reset();
        bound = false;
    }
    // Every row of the window has gone.
    void window_closed() noexcept {
        const bool in_memory = !codec && !extra_frames.limited();
        unread = !was_read && in_memory;
        if (has_fill) fills_unread = !fill_read && in_memory;
        was_read = fill_read = has_fill = false;
        named = 0;
    }
    // Does the whole window lie in the first chunk, and does nobody count its bytes?
    bool at_hand(uint64_t window) const noexcept {
        return window == first && end - chunk0_base <= kChunk && !codec && !extra_frames.limited();
    }
    // Lets such a window go. The next event begins the chunk again, in memory that is still at
    // hand. A note has left its slot empty.
    void drop_window() noexcept {
        if (all_noted() != end - first) {
            auto* slot = chunks.front()->slot.data() + (first - chunk0_base);
            for (const auto* const last = slot + (end - first); slot != last; ++slot) slot->reset();
        }
        forget_notes();
        first = chunk0_base = end;
        window_closed();
    }
    // Appends one event into storage make_room set aside. It is made in its slot, of itself
    // or of words that turn into it.
    template <class Event, class Words>
    void push(Words&& words) {
        static_assert(!std::is_lvalue_reference_v<Words>, "an event is appended by move");
        if (codec) {
            if constexpr (std::is_same_v<Event, CommandEvent>) return publish(std::move(words));
            else return publish(CommandEvent(std::in_place_type<Event>, std::move(words)));
        }
        // A cancelled or refused order is gone behind its event. Behind any other one an order
        // can live on, also with what a fill has left of it.
        if constexpr (!ends_order<Event>) named = each_number;
        auto& slot = slot_at(end);
        if constexpr (std::is_same_v<Event, CommandEvent>) {
            slot.emplace(std::move(words));
            take(*slot);
        } else {
            slot.emplace(std::in_place_type<Event>, std::move(words));
            const auto& event = *std::get_if<Event>(&*slot);
            if constexpr (std::is_same_v<Event, ExecutionAppliedEvent>) {
                filled = end;
                has_fill = true;
                named = std::max(named, own_number(*event.definition));
            }
            take(slot->index(), event);
        }
        if (extra_frames.limited()) {
            commit_payload += payload(*slot);
            charge();
        }
        ++end;
    }
    // A new event's share of the digest.
    template <class Event>
    void take(std::size_t kind, const Event& event) noexcept {
        take_kind(kind, event.ordinal, event_reason(event));
        if constexpr (std::is_same_v<Event, ExecutionAppliedEvent>) ++digest.fills;
        if constexpr (std::is_same_v<Event, ReplacedEvent>)
            if (event.successor_definition) take_root(*event.successor_definition);
    }
    void take_kind(std::size_t kind, uint64_t ordinal, uint64_t reason) noexcept {
        ++digest.count;
        digest.newest = ordinal;
        EventDigest::add(digest.events, kind);
        EventDigest::add(digest.events, reason);
    }
    // An order that keeps its number is in the chain already.
    void take_root(const RequestDefinition& next) noexcept {
        if (!next.root || next.priority != 0) return;
        EventDigest::add(digest.roots, next.handle.incarnation);
        EventDigest::add(digest.roots, next.root->incarnation);
        ++digest.chained;
    }
    void take(const CommandEvent& event) noexcept {
        std::visit([&](const auto& row) { take(event.index(), row); }, event);
    }
    void publish(CommandEvent&& event) {
        const auto source = encode_journal_record(event);
        check(detail::journal_codec::put(*codec, end, source));
        take(event);
        // Only preload small events. A streaming reader never populates
        // these legacy reference slots for an oversized command.
        if (source.size() <= payload_bytes) {
            const auto slot = codec_next++ % codec_values.size();
            if (extra_frames.limited()) prepare_reload(slot, payload(event));
            codec_values[slot] = std::move(event);
            codec_positions[slot] = end;
        }
        ++end;
    }
    // Destroys the resident events below `new_first` and frees every chunk
    // they emptied. No I/O.
    void drop_front(uint64_t new_first) {
        if (codec) {
            auto status = codec->begin();
            if (status != ReadStatus::ok) { check(status); return; }
            for (auto position = first; position != new_first; ++position) {
                detail::ScratchRecordInfo info;
                status = detail::journal_codec::find(*codec, position, info);
                if (status != ReadStatus::ok) break;
                status = codec->erase(info.handle);
                if (status != ReadStatus::ok) break;
            }
            check(detail::journal_codec::finish(*codec, status));
            first = new_first;
            for (std::size_t i = 0; i != codec_values.size(); ++i)
                if (codec_values[i] && codec_positions[i] < first) evict(i);
            charge();
            return;
        }
        if (new_first == end) forget_notes();
        assert(!all_noted() && "the rows that stay are made before others go");
        if (extra_frames.limited())
            for (auto position = first; position < new_first; ++position)
                commit_payload -= payload(resident_at(position));
        // A chunk's events lie side by side.
        while (first < new_first) {
            const uint64_t relative = first - chunk0_base;
            const auto from = static_cast<std::size_t>(relative % kChunk);
            const auto taken = static_cast<std::size_t>(std::min<uint64_t>(kChunk - from, new_first - first));
            auto* slot = chunks[static_cast<std::size_t>(relative / kChunk)]->slot.data() + from;
            for (auto* const last = slot + taken; slot != last; ++slot) slot->reset();
            first += taken;
        }
        while (!chunks.empty() && first >= chunk0_base + kChunk) {
            if (!spare) spare = std::move(chunks.front());
            chunks.erase(chunks.begin());
            chunk0_base += kChunk;
        }
        // With nothing left the next event begins the first chunk again, in memory that is
        // still at hand.
        if (chunks.empty() || first == end) chunk0_base = first;
        charge();
    }
    // Writes the oldest resident events that fit, up to their chunk's end,
    // as one sealed page and drops exactly that prefix. Everything that can
    // throw comes before publishing the page or changing the resident prefix.
    void spill_front_chunk(uint64_t stop = std::numeric_limits<uint64_t>::max()) {
        const uint64_t chunk_end = std::min({end, chunk0_base + kChunk, stop});
        if (chunk_end <= first) return;
        if (!spill) prepare_spill();
        // Try packing complete events first, leaving space for the seal.
        ByteWriter out(spill->write.data(), kSpillPageBytes);
        SaveAr ar{out};
        uint64_t page_end = first;
        for (; page_end < chunk_end; ++page_end) {
            const std::size_t event_start = out.size();
            try {
                ar(resident_at(page_end));
            } catch (const ByteWriter::CapacityExceeded&) {
                out.rewind(event_start);
                break;
            }
        }
        const bool spanning = page_end == first;
        if (spanning) ++page_end; // the first event needs the whole extent to itself
        JournalPage page;
        page.first_position = first;
        page.count = page_end - first;
        page.first_ordinal = event_ordinal(resident_at(first));
        page.last_ordinal = event_ordinal(resident_at(page_end - 1));
        page.offset = data.size();
        uint64_t payload = out.size();
        if (spanning) {
            JournalSizeAr size;
            size(resident_at(first));
            payload = size.length;
        }
        const uint64_t transfers = payload / kSpillPageBytes + (payload % kSpillPageBytes != 0);
        if (transfers > (std::numeric_limits<uint64_t>::max() - payload) / kPageSealBytes)
            throw detail::ScratchIoError(EFBIG, "native o1 journal extent exhausted");
        page.length = payload + transfers * kPageSealBytes;
        uint64_t seal = page_seal(page);
        auto seal_transfer = [&](unsigned char* bytes, std::size_t n, bool last) {
            seal = seal_events(seal, bytes, n);
            const uint64_t stored = seal | 1u;
            std::memcpy(bytes + n, &stored, kPageSealBytes);
            if (!last) seal = seal_word(seal, stored);
        };
        pages.make_room();
        if (spanning) {
            data.append([&](auto write) {
                uint64_t left = payload;
                auto flush = [&](unsigned char* bytes, std::size_t n) {
                    if (n > left)
                        throw detail::ScratchIoError(EIO, "native o1 journal size changed");
                    seal_transfer(bytes, n, n == left);
                    write(bytes, n + kPageSealBytes);
                    left -= n;
                };
                SpanningSaveAr<decltype(flush)> stream{flush, spill->write.data(), kSpillPageBytes};
                stream(resident_at(first));
                stream.flush();
                if (left != 0)
                    throw detail::ScratchIoError(EIO, "native o1 journal size changed");
            });
        } else {
            seal_transfer(spill->write.data(), out.size(), true);
            data.append(out.data(), static_cast<std::size_t>(page.length));
        }
        pages.push(page);
        // drop_front keeps a partly occupied chunk and its original slot base;
        // the next spill starts at page_end, even when it is not aligned.
        drop_front(page_end);
    }
    bool payload_full() const noexcept {
        return extra_frames.limited() && commit_payload >= kSpillPageBytes;
    }
    // Can so many more events stay in memory, with all that are there?
    bool keeps(std::size_t incoming) const noexcept {
        return !codec && !extra_frames.limited() && incoming <= limit - resident_count();
    }
    // Do they fit in as it is? Then make_room has nothing to do.
    [[gnu::always_inline]] bool has_room(std::size_t incoming) noexcept {
        incoming += owed;
        if (end + incoming <= fits) return true;
        if (codec || extra_frames.limited()) return false;
        fits = std::min<uint64_t>(first + limit, chunk0_base + chunks.size() * kChunk);
        return end + incoming <= fits;
    }
    // Room for `incoming` more events: spill while the resident part would
    // pass its bound, then make sure the chunks that will hold them exist.
    void make_room(std::size_t incoming) {
        if (codec) return;
        incoming += owed;
        // An append itself must not throw. Move a full payload to the
        // journal at the next reservation, before another command commits.
        if (incoming && payload_full())
            while (resident_count()) spill_front_chunk();
        while (incoming > limit - resident_count() && resident_count()) {
            spill_front_chunk();
        }
        if (chunks.empty()) chunk0_base = end;
        const uint64_t need = end + incoming;
        uint64_t have = chunk0_base + static_cast<uint64_t>(chunks.size()) * kChunk;
        while (have < need) {
            if (detail::StoreMemory::current() && !detail::StoreMemory::current()->limited())
                commit_frames.resize(detail::Store::journal, (chunks.size() + 1) * sizeof(Chunk));
            else commit_frames.resize(detail::Store::journal, std::min<std::size_t>(2, chunks.size() + 1)
                                                             * detail::StoreMemory::journal_frame);
            // A recycled chunk is empty: drop_front reset every slot it held.
            std::unique_ptr<Chunk> chunk = spare ? std::move(spare) : std::make_unique<Chunk>();
            chunks.reserve(chunks.size() + 1);
            chunks.push_back(std::move(chunk));
            have += kChunk;
        }
    }
    // The last successful pivot is the predecessor. Keep its row through
    // the search so a cold directory never has to fetch it a second time.
    template<class Key>
    bool preceding_page(uint64_t value, Key key, uint64_t& number, JournalPage& found) const {
        uint64_t low = pages.base();
        uint64_t high = pages.size();
        while (low < high) {
            const uint64_t middle = low + (high - low) / 2;
            const auto row = pages.get(middle);
            if (row.*key <= value) {
                found = row;
                number = middle;
                low = middle + 1;
            }
            else high = middle;
        }
        return low != pages.base();
    }
    bool page_for_position(uint64_t position, uint64_t* page_no, JournalPage* page) const {
        return preceding_page(position, &JournalPage::first_position, *page_no, *page)
            && position - page->first_position < page->count;
    }
    template<class Decode>
    void read_page(const JournalPage& page, unsigned char* bytes, Decode decode) const {
        if (!spill || page.count > kChunk || (page.length > kSealedPageBytes && page.count != 1)) {
            throw detail::ScratchIoError(EFBIG, "native o1 journal page exceeds byte bound");
        }
        if (page.count == 0 || page.length == 0 || page.offset > data.size()
            || page.length > data.size() - page.offset) {
            throw detail::ScratchIoError(EIO, "native o1 journal page has invalid extent");
        }
        SealedPageReader source{data, bytes, page.offset, page.length, page_seal(page)};
        auto verify = source;
        uint64_t payload = 0;
        while (verify.left != 0) payload += verify.read();
        // A normal page is still in this slot's buffer. For a spanning page
        // recheck every refill before exposing its event bytes to the archive.
        ByteReader in = page.length <= kSealedPageBytes
            ? ByteReader(bytes, static_cast<std::size_t>(payload))
            : ByteReader(bytes, payload, &source, [](void* state) {
                  return static_cast<SealedPageReader*>(state)->read();
              });
        decode(in);
        if (in.remaining() != 0) {
            throw detail::ScratchIoError(EIO, "native o1 journal page has trailing bytes");
        }
    }
    ReadStatus visit_payload(uint64_t position, const PayloadCursor& cursor) const {
        if (codec) {
            detail::ScratchRecordInfo info;
            check(detail::journal_codec::find(*codec, position, info));
            const detail::journal_codec::StoreSource source(*codec, info.handle, info.value_bytes);
            return visit_stored_payload(source, {codec_page.data(), codec_page.size()}, cursor);
        }
        if (position >= first) {
            const auto source = encode_journal_record(resident_at(position));
            std::array<std::byte, 4096> page;
            return visit_stored_payload(source, {page.data(), page.size()}, cursor);
        }
        uint64_t page_no = 0;
        JournalPage page;
        if (!page_for_position(position, &page_no, &page) || !spill)
            throw detail::ScratchIoError(EIO, "native o1 journal page is missing");
        const PayloadCursor skip{4096, nullptr, nullptr};
        try {
            read_page(page, spill->read[cache_next].data(), [&](ByteReader& in) {
                for (uint64_t i = 0; i < page.count; ++i) {
                    CommandEvent frame;
                    LoadAr ar{in, false, page.first_position + i == position ? &cursor : &skip};
                    ar(frame);
                }
            });
        } catch (const PayloadCursor::Cancelled&) {
            return ReadStatus::cancelled;
        }
        return ReadStatus::ok;
    }
    // Reading a cold row may have to give up the commit payload too.
    // Its absolute positions survive this spill. Finish it before decoding,
    // while no reference into the new slot has been published.
    void make_reload_room() {
        if (extra_frames.limited() && commit_payload > kSpillPageBytes)
            while (resident_count()) spill_front_chunk();
    }
    const std::vector<CommandEvent>& load(uint64_t page_no, const JournalPage& page) {
        for (const Cached& slot : cache) {
            if (slot.valid && slot.page_no == page_no) return slot.events;
        }
        if (!spill) throw detail::ScratchIoError(EIO, "native o1 journal page is missing");
        make_reload_room();
        Cached& slot = cache[cache_next];
        // Invalidate before replacing a page: a failed read/decode must never
        // leave a partially replaced event vector under its old cache key.
        slot.valid = false;
        slot.events.clear();
        if (extra_frames.limited()) {
            const auto transfers = page.length / kSealedPageBytes + (page.length % kSealedPageBytes != 0);
            const auto seals = transfers * kPageSealBytes;
            prepare_reload(cache_next, page.length - std::min(page.length, seals));
        }
        try {
            read_page(page, spill->read[cache_next].data(), [&](ByteReader& in) {
                LoadAr ar{in};
                slot.events.resize(static_cast<std::size_t>(page.count));
                for (CommandEvent& event : slot.events) ar(event);
            });
        } catch (...) {
            evict(cache_next);
            charge();
            throw;
        }
        if (extra_frames.limited()) {
            std::size_t bytes = 0;
            for (const auto& event : slot.events) bytes += payload(event);
            reload_excess[cache_next] = excess(bytes);
            charge(cache_next);
        }
        cache_next = (cache_next + 1) % cache.size();
        slot.page_no = page_no;
        slot.first_position = page.first_position;
        slot.count = page.count;
        slot.valid = true;
        return slot.events;
    }
    // Behind the run's end several threads can read. Both marks stand then, and nobody writes them.
    static void note_reader(bool& mark) noexcept {
        if (!mark) mark = true;
    }
    // The retained event at an absolute position.
    const CommandEvent& at(uint64_t position, std::optional<CommandEvent>* transfer = nullptr) {
        order_action::count_work(&order_action::TradeWork::events_read);
        if (codec) return codec_at(position, transfer);
        if (position >= first) {
            const auto& event = resident_at(position);
            if (notable(event.index())) note_reader(was_read);
            if (event.index() == kind_of<ExecutionAppliedEvent>()) note_reader(fill_read);
            return event;
        }
        // A page already decoded answers without a look at the page table.
        for (const Cached& slot : cache) {
            if (slot.valid && position >= slot.first_position
                && position - slot.first_position < slot.count) {
                return slot.events[static_cast<std::size_t>(position - slot.first_position)];
            }
        }
        uint64_t page_no = 0;
        JournalPage page;
        if (!page_for_position(position, &page_no, &page)) {
            throw detail::ScratchIoError(EIO, "native o1 journal page is missing");
        }
        // A spanning page holds just one event. Keep ordinary pages cached
        // for the next row, but do not pin a spanning value for a visitor.
        if (transfer && page.length > kSealedPageBytes && spill) {
            make_reload_room();
            if (extra_frames.limited()) release_large_slots();
            read_page(page, spill->read[cache_next].data(), [&](ByteReader& in) {
                LoadAr ar{in};
                ar(transfer->emplace());
            });
            return **transfer;
        }
        return load(page_no, page).at(static_cast<std::size_t>(position - page.first_position));
    }
    uint64_t ordinal_at(uint64_t position) {
        if (!codec && position + 1 == end) return digest.newest;
        if (!codec) return position >= first ? number_at(position) : event_ordinal(at(position));
        detail::ScratchRecordInfo info;
        check(detail::journal_codec::find(*codec, position, info));
        const detail::journal_codec::StoreSource source(*codec, info.handle, info.value_bytes);
        detail::journal_codec::Reader reader{source, {codec_page.data(), codec_page.size()}};
        (void)reader.word(); // event alternative
        const auto ordinal = reader.word();
        check(reader.status);
        return ordinal;
    }
    // The first absolute position in [low, end) whose ordinal is above
    // `ordinal` (end when none); `low` is the window's first position and the
    // journal's ordinals ascend with positions. The resident part is bisected
    // directly; for a target before it the page table is bisected by ordinal
    // and exactly one page is read.
    uint64_t upper_bound_position(uint64_t ordinal, uint64_t low) {
        if (codec) {
            uint64_t high = end;
            while (low < high) {
                const auto middle = low + (high - low) / 2;
                if (ordinal_at(middle) <= ordinal) low = middle + 1;
                else high = middle;
            }
            return low;
        }
        // A window that closes lets everything go, and a turn looks for its newest event.
        if (first < end && ordinal >= digest.newest) return end;
        if (first < end && ordinal >= number_at(first)) {
            uint64_t lo = first;
            uint64_t hi = end;
            while (lo < hi) {
                const uint64_t middle = lo + (hi - lo) / 2;
                if (number_at(middle) <= ordinal) lo = middle + 1;
                else hi = middle;
            }
            return lo;
        }
        // Every resident event is above the target; only spilled ones can be
        // at or below it, and only those from `low` on are retained.
        if (low >= first) return first;
        uint64_t page_no = 0;
        JournalPage page{};
        if (!preceding_page(ordinal, &JournalPage::first_ordinal, page_no, page)) return low;
        const std::vector<CommandEvent>& events = load(page_no, page);
        std::size_t a = 0;
        std::size_t b = events.size();
        while (a < b) {
            const std::size_t middle = a + (b - a) / 2;
            if (event_ordinal(events[middle]) <= ordinal) a = middle + 1;
            else b = middle;
        }
        return std::max<uint64_t>(low, page.first_position + a);
    }
    std::optional<uint64_t> find_ordinal(uint64_t ordinal, uint64_t low) {
        const uint64_t above = upper_bound_position(ordinal, low);
        if (above == low || ordinal_at(above - 1) != ordinal) return std::nullopt;
        return above - 1;
    }
};

ReadStatus WorkingRequestCore::visit_journal_payload(std::size_t absolute, std::size_t bytes,
        void* context, JournalPayloadVisitor visitor) const {
    if (!visitor) return ReadStatus::programming_error;
    check_history_available();
    if (absolute < history_base() || absolute >= history_end()) return ReadStatus::not_found;
    if (journal_->is_note(absolute)) make_events();
    JournalStore::note_reader(journal_->was_read);
    JournalStore::note_reader(journal_->fill_read);
    return journal_->visit_payload(absolute, {bytes, context, visitor});
}

void WorkingRequestCore::set_journal_cache_bytes(std::size_t bytes) noexcept {
    journal_->payload_bytes = instance_->policy.event_payload_bytes;
    auto chunks = bytes / sizeof(JournalStore::Chunk);
    if (detail::StoreMemory::current() && detail::StoreMemory::current()->limited()) {
        constexpr auto frame = detail::StoreMemory::journal_frame;
        constexpr auto extra = JournalStore::kMaxResident / JournalStore::kChunk - 1;
        const auto request = std::min(extra, (bytes - detail::StoreMemory::journal_minimum) / frame);
        chunks = 1 + journal_->extra_frames.resize(detail::Store::events, request * frame) / frame;
        journal_->chunk_charge = (chunks - 1) * frame;
        journal_->extra_frames.resize(detail::Store::events, journal_->chunk_charge);
    }
    journal_->limit = JournalStore::kChunk * std::clamp<std::size_t>(
        chunks, 1, JournalStore::kMaxResident / JournalStore::kChunk);
    journal_->fits = 0;
}

void bind_journal_codec(WorkingRequestCore& core, detail::CommandScratchStore& store) {
    if (!core.journal_) throw std::invalid_argument("journal codec requires a bound run");
    core.journal_->bind(store);
    core.prepare_codec_frames();
}

ReadStatus append_journal_record(WorkingRequestCore& core,
                                const detail::ScratchByteSource& source) noexcept {
    namespace jc = detail::journal_codec;
    if (!core.journal_ || !core.journal_->codec) return ReadStatus::programming_error;
    auto& journal = *core.journal_;
    if (journal.end == std::numeric_limits<uint64_t>::max())
        return ReadStatus::programming_error;
    uint64_t ordinal = 0;
    const auto validate = [&](const detail::ScratchByteSource& record) noexcept {
        const auto status = scan_journal_record(record,
            {journal.codec_page.data(), journal.codec_page.size()}, core.identity(), ordinal);
        if (status != ReadStatus::ok) return status;
        return ordinal > core.last_ordinal_ ? ReadStatus::ok : ReadStatus::corrupt;
    };
    auto status = validate(source);
    if (status != ReadStatus::ok) return status;
    status = journal.codec->begin();
    if (status != ReadStatus::ok) return status;
    status = jc::put_checked(*journal.codec, journal.end, source, validate);
    status = jc::finish(*journal.codec, status);
    if (status == ReadStatus::ok) {
        ++journal.end;
        core.last_ordinal_ = ordinal;
    }
    return status;
}

const detail::ScratchReadback& journal_readback(const WorkingRequestCore& core) {
    if (!core.journal_ || !core.journal_->codec)
        throw std::logic_error("journal codec is not bound");
    return *core.journal_->codec;
}

// The group-effect keys: a resident tail over an external fixed-record log.
struct WorkingRequestCore::ReceiptStore {
    TailLog<ReceiptRec, 64> log;
    ReceiptStore(std::size_t rows, CacheCapacity capacity)
        : log(rows, capacity, detail::Store::receipts,
              detail::ReadThroughCacheAllocator::shared<detail::Store::receipts>()) {}
};

// The id lists of resolutions that spent a long chain, and the index that
// finds a list by the ordinal of its resolution event.
struct WorkingRequestCore::ChainSegments {
    ExtFile ids;
    TailLog<ChainSegmentRec, 16> index;
    ChainSegments(std::size_t rows, CacheCapacity capacity)
        : index(rows, capacity, detail::Store::segments,
                detail::ReadThroughCacheAllocator::shared<detail::Store::segments>()) {}
    void set_directory(const std::string& directory) {
        ids.set_directory(directory);
        index.set_directory(directory);
    }
    bool find(uint64_t event_ordinal, ChainSegmentRec* out) const {
        uint64_t low = index.base();
        uint64_t high = index.size();
        while (low < high) {
            const uint64_t middle = low + (high - low) / 2;
            if (index.get(middle).event_ordinal < event_ordinal) low = middle + 1;
            else high = middle;
        }
        if (low == index.size()) return false;
        const ChainSegmentRec found = index.get(low);
        if (found.event_ordinal != event_ordinal) return false;
        *out = found;
        return true;
    }
};

// Whoever hands out a row or an event says so here. Behind the run's end, where several threads
// can read it, the number stands there already (leave_to_readers) and nobody writes.
void WorkingRequestCore::shows() const noexcept {
    if (journal_ && journal_->shown != last_incarnation_) journal_->shown = last_incarnation_;
}
uint64_t WorkingRequestCore::shown() const noexcept {
    return journal_ ? journal_->shown : 0;
}
void WorkingRequestCore::shown(uint64_t newest) const noexcept {
    if (journal_) journal_->shown = newest;
}

void WorkingRequestCore::leave_to_readers() const noexcept {
    shows();
    if (!journal_ || journal_->released || journal_->first == journal_->end) return;
    try {
        if (journal_->all_noted()) make_events();
    } catch (const std::exception&) {
        return; // without memory for them the first reader makes them
    }
    JournalStore::note_reader(journal_->was_read);
    JournalStore::note_reader(journal_->fill_read);
}

#include "native_order_book.hpp"

// What the stores know about the core. The core keeps no copy of
// it: the spilled count is the book spill's, the journal's length the
// journal's, the keys' base and count the key log's.
std::size_t WorkingRequestCore::spilled_count() const noexcept {
    return book_spill_ ? static_cast<std::size_t>(book_spill_->alive) : 0;
}

std::size_t WorkingRequestCore::live_size() const noexcept {
    return live_.size() + spilled_count();
}

std::size_t WorkingRequestCore::history_end() const noexcept {
    return journal_ ? static_cast<std::size_t>(journal_->end) : 0;
}

const WorkingRequestCore::EventDigest& WorkingRequestCore::event_digest() const noexcept {
    static constexpr EventDigest none{};
    return journal_ ? journal_->digest : none;
}

std::size_t WorkingRequestCore::group_effect_receipt_base() const noexcept {
    return receipt_store_ ? static_cast<std::size_t>(receipt_store_->log.base()) : 0;
}

std::size_t WorkingRequestCore::group_effect_receipt_count() const noexcept {
    return receipt_store_ ? static_cast<std::size_t>(receipt_store_->log.size()) : 0;
}

void WorkingRequestCore::release_run_history() noexcept {
    if (!journal_ || journal_->released) return;
    journal_->release();
    history_base_ = history_end();
    // Keep the receipt count used by the continuation fold. The result
    // window is empty, as after retirement, and the backing is closed.
    if (receipt_store_) receipt_store_->log.release();
    chain_segments_.reset();
    successor_roots_.reset();
}

void WorkingRequestCore::check_history_available() const {
    if (journal_ && journal_->released) throw detail::ReleasedNativeJournalRead();
}

// Room for one more resident row: spills resident rows, one by one, until live_
// is below its bound. Every spill writes before it drops, and everything that
// can throw comes before the row leaves live_, so a refusal leaves the book
// intact; a re-priced row's priority moves to incarnation links. Whoever holds a
// row in memory holds it until the next command only, so any of them can leave.
// A spill moves rows in live_, so it raises the epoch.
void WorkingRequestCore::make_book_room() {
    if (live_.size() < kBookMax) return;
    if (journal_->noted) make_events();
    if (book_spill_) book_spill_->check();
    if (!book_spill_) {
        auto created = std::make_shared<BookSpill>(instance_->order_transfer_bytes);
        const std::string& directory = scratch_directory();
        if (!directory.empty()) created->set_directory(directory);
        book_spill_ = std::move(created);
    }
    BookSpill& spill = *book_spill_;
    if (spill.worth_compacting()) spill.compact();
    while (live_.size() >= kBookMax) {
        const std::size_t at = BookSpill::leaves(*this);
        spill.spill(live_[at]);
        live_.erase(at);
        ++spill.alive;
        bump_epoch();
    }
}

// Brings the spilled request `incarnation` back into live_, at its place in
// priority order, and answers where. False, with the book untouched, when no
// spilled row stands under that incarnation. A table that is mostly dead
// entries is rebuilt first and a full live_ is made room for; both can move
// every table offset (never a row), so the entry is looked up again after
// them. Everything that can throw -- the rebuild, the room, the read, the
// reservations, the entry's tombstone -- comes before live_ changes; the
// insert and the counters after it cannot. The epoch rises: rows move in
// live_.
bool WorkingRequestCore::promote_book_row(uint64_t incarnation, std::size_t* index) {
    BookSpill& spill = *book_spill_;
    spill.check();
    const uint64_t priority = spill.priority_of(incarnation);
    BookSlot slot;
    uint64_t at = 0;
    if (!spill.find(priority, &slot, &at) || slot.incarnation != incarnation) return false;
    const bool rebuild = spill.worth_compacting();
    if (rebuild || live_.size() >= kBookMax) {
        if (rebuild) spill.compact();
        make_book_room();
        if (!spill.find(priority, &slot, &at)) {
            throw std::logic_error("native live book lost a spilled row");
        }
    }
    LiveRequest row = spill.read(*this, slot);
    live_.room(incarnation);
    spill.retire_row(at, slot);
    spill.retired(slot, priority);
    --spill.alive;
    const std::size_t where = live_.place(priority);
    live_.insert(where, std::move(row));
    bump_epoch();
    *index = where;
    return true;
}

const LiveRequest* WorkingRequestCore::spilled_row(uint64_t incarnation) const {
    return spilled_held(incarnation).get();
}

// The spilled row `incarnation`, read back and kept in the ring as
// spilled_row keeps it; the answer holds the copy too, so it outlives the
// ring for a reader that keeps it (hold_live).
std::shared_ptr<LiveRequest> WorkingRequestCore::spilled_held(uint64_t incarnation) const {
    BookSpill& spill = *book_spill_;
    spill.check();
    const uint64_t priority = spill.priority_of(incarnation);
    BookSlot slot;
    uint64_t at = 0;
    if (!spill.find(priority, &slot, &at) || slot.incarnation != incarnation) return nullptr;
    ++spill.lookup_rows;
    return spill.keep(spill.read(*this, slot));
}

namespace {
// A resident row in the held form hold_live answers: it owns nothing and is
// valid, as a pointer find_live answers, until the next command.
std::shared_ptr<const LiveRequest> unowned_live(const LiveRequest& row) noexcept {
    return std::shared_ptr<const LiveRequest>(std::shared_ptr<const LiveRequest>(), &row);
}
}  // namespace

std::shared_ptr<const LiveRequest> WorkingRequestCore::hold_live(
        const RequestHandle& handle) const {
    shows();
    return look_up_held(handle);
}

std::shared_ptr<const LiveRequest> WorkingRequestCore::look_up_held(const RequestHandle& handle) const {
    return names_run(handle, identity_) ? look_up_held(handle.incarnation) : nullptr;
}

std::shared_ptr<const LiveRequest> WorkingRequestCore::look_up_spilled(uint64_t incarnation) const {
    if (spilled_count() == 0) return nullptr;
    return spilled_held(incarnation);
}

bool WorkingRequestCore::carry_book_read_failure(std::exception_ptr failure) const noexcept {
    if (!book_spill_ || !failure) return false;
    if (!book_spill_->failure) book_spill_->failure = std::move(failure);
    return true;
}

void WorkingRequestCore::rethrow_book_read_failure() const {
    if (instance_ && instance_->resident_read_failure) std::rethrow_exception(instance_->resident_read_failure);
    if (book_spill_) book_spill_->check();
}

bool WorkingRequestCore::book_whole() const noexcept {
    return !(instance_ && instance_->resident_read_failure) && !book_failed() && spilled_count() == 0;
}

bool WorkingRequestCore::book_failed() const noexcept { return book_spill_ && book_spill_->failure; }

void WorkingRequestCore::keep_spilled_rows(PointReader read, const void* reader) const noexcept {
    book_spill_->keep_point(read, reader);
}

void WorkingRequestCore::let_spilled_rows_go() const noexcept {
    if (book_spill_) book_spill_->let_point_go();
}

std::uint64_t WorkingRequestCore::left_rows_bytes() noexcept {
    return BookSpill::kMostGone * sizeof(BookSpill::Gone);
}

std::uint64_t WorkingRequestCore::head_bytes() noexcept {
    return sizeof(JournalStore) + sizeof(InstanceBinding);
}

WorkingRequestCore::PastCursor WorkingRequestCore::past_rows() const {
    book_spill_->check();
    PastCursor cursor;
    cursor.at = book_spill_->first_alive();
    book_spill_->find_past(cursor);
    return cursor;
}

LiveRequest WorkingRequestCore::next_past_row(PastCursor& cursor) const {
    const auto& spill = *book_spill_;
    auto row = spill.read_written(cursor.has_left ? spill.point.gone[cursor.gone].slot
                                                  : spill.rows.get(cursor.at));
    if (cursor.has_left) ++cursor.gone;
    else cursor.at = spill.next_alive(cursor.at);
    spill.find_past(cursor);
    return row;
}

WorkingRequestCore::BookLookupReads WorkingRequestCore::book_lookup_reads() const noexcept {
    BookLookupReads reads;
    reads.moved = live_.moved();
    if (book_spill_) {
        reads.rows = book_spill_->lookup_rows;
        reads.steps = book_spill_->lookup_steps;
    }
    return reads;
}

WorkingRequestCore::CallWork WorkingRequestCore::call_work() const noexcept {
    CallWork work;
    if (journal_) work = journal_->work;
    if (journal_ && journal_->definitions) {
        work.collected = journal_->definitions->collected();
        work.places = journal_->definitions->taken();
    }
    work.carried += live_.carried();
    work.searched = live_.searched();
    return work;
}

WorkingRequestCore::BookCursor WorkingRequestCore::book_begin() const {
    BookCursor cursor;
    if (spilled_count() != 0) {
        book_spill_->check();
        cursor.at = book_spill_->first_alive();
        if (cursor.at != 0) cursor.spilled_priority = book_spill_->priority_at(cursor.at);
    }
    return cursor;
}

bool WorkingRequestCore::book_done(const BookCursor& cursor) const noexcept {
    return cursor.r == live_.size() && cursor.at == 0;
}

bool WorkingRequestCore::book_next_spilled(const BookCursor& cursor) const noexcept {
    return cursor.at != 0
        && (cursor.r == live_.size() || cursor.spilled_priority < live_[cursor.r].priority());
}

void WorkingRequestCore::book_step(BookCursor& cursor) const {
    if (book_next_spilled(cursor)) {
        cursor.at = book_spill_->next_alive(cursor.at);
        cursor.spilled_priority = cursor.at != 0 ? book_spill_->priority_at(cursor.at) : 0;
    } else {
        ++cursor.r;
    }
}

template <class Visit>
void WorkingRequestCore::visit_book(Visit&& visit) const {
    auto* const work = order_action::TradeWork::active;
    if (spilled_count() == 0) {
        for (std::size_t i = 0; i < live_.size(); ++i) {
            if (work) ++work->book_rows;
            if (!visit(live_[i])) return;
        }
        return;
    }
    BookCursor cursor = book_begin();
    while (!book_done(cursor)) {
        if (work) ++work->book_rows;
        if (book_next_spilled(cursor)) {
            LiveRequest row = book_spill_->read(*this, cursor.at);
            if (!visit(row)) return;
        } else if (!visit(live_[cursor.r])) {
            return;
        }
        book_step(cursor);
    }
}

const LiveRequest& WorkingRequestCore::live_at(std::size_t rank) const {
    if (rank >= live_size()) throw std::out_of_range("native live book rank is not live");
    shows();
    if (spilled_count() == 0) return live_[rank];
    BookCursor cursor = book_begin();
    for (std::size_t skipped = 0; skipped != rank; ++skipped) {
        if (book_next_spilled(cursor)) ++book_spill_->lookup_steps;
        book_step(cursor);
    }
    if (book_next_spilled(cursor)) {
        ++book_spill_->lookup_rows;
        return *book_spill_->stash(book_spill_->read(*this, cursor.at));
    }
    return live_[cursor.r];
}

const LiveRequest& WorkingRequestCore::live_back() const {
    shows();
    if (spilled_count() == 0) {
        if (live_.empty()) throw std::out_of_range("native live book is empty");
        return live_.back();
    }
    book_spill_->check();
    uint64_t last = 0;
    for (uint64_t at = book_spill_->first_alive(); at != 0; at = book_spill_->next_alive(at)) {
        ++book_spill_->lookup_steps;
        last = at;
    }
    if (live_.empty() || live_.back().priority() < book_spill_->priority_at(last)) {
        ++book_spill_->lookup_rows;
        return *book_spill_->stash(book_spill_->read(*this, last));
    }
    return live_.back();
}

WorkingRequestCore::LiveView WorkingRequestCore::live() const noexcept {
    return LiveView(this);
}

void WorkingRequestCore::LiveView::const_iterator::settle() {
    held_.reset();
    if (core_->book_done(cursor_)) return;
    if (auto* const work = order_action::TradeWork::active) ++work->book_rows;
    if (core_->book_next_spilled(cursor_)) {
        // Through the ring, so a reference the view handed out stays valid
        // for the next few spilled rows it reads, as the header promises.
        held_ = core_->book_spill_->keep(core_->book_spill_->read(*core_, cursor_.at));
    }
}

const LiveRequest& WorkingRequestCore::LiveView::const_iterator::operator*() const {
    core_->shows();
    return held_ ? *held_ : core_->live_[cursor_.r];
}

std::shared_ptr<const LiveRequest> WorkingRequestCore::LiveView::const_iterator::hold() const {
    core_->shows();
    if (held_) return held_;
    return unowned_live(core_->live_[cursor_.r]);
}

WorkingRequestCore::LiveView::const_iterator&
WorkingRequestCore::LiveView::const_iterator::operator++() {
    core_->book_step(cursor_);
    settle();
    return *this;
}

WorkingRequestCore::LiveView::const_iterator WorkingRequestCore::LiveView::begin() const {
    const_iterator first(core_, core_->book_begin());
    first.settle();
    return first;
}

WorkingRequestCore::LiveView::const_iterator WorkingRequestCore::LiveView::end() const {
    BookCursor cursor;
    cursor.r = core_->live_.size();
    return const_iterator(core_, cursor);
}

WorkingRequestCore::LiveView::operator std::vector<LiveRequest>() const {
    std::vector<LiveRequest> rows;
    rows.reserve(core_->live_size());
    core_->shows();
    core_->visit_book([&](const LiveRequest& row) {
        rows.push_back(row);
        return true;
    });
    return rows;
}

WorkingRequestCore::JournalView::operator std::vector<CommandEvent>() const {
    std::vector<CommandEvent> rows;
    rows.reserve(size());
    visit([&](const auto& event) { rows.push_back(event); return true; });
    return rows;
}

// The throws stand apart. Every change of the journal asks these questions, and without a
// throw in it each of them is a few comparisons in its caller and no call.
[[noreturn, gnu::cold, gnu::noinline]] static void refuse_argument(const char* why) {
    throw std::invalid_argument(why);
}

[[noreturn, gnu::cold, gnu::noinline]] static void refuse_number(uint64_t next, const char* name) {
    const std::string number(name);
    if (next == 0) throw std::invalid_argument(number + " must be nonzero");
    if (next == std::numeric_limits<uint64_t>::max()) throw std::overflow_error(number + " exhausted");
    throw std::invalid_argument(number + " reused or regressed");
}

[[noreturn, gnu::cold, gnu::noinline]] static void refuse_epoch() {
    throw std::overflow_error("native working-request epoch exhausted");
}

[[gnu::always_inline]] inline void WorkingRequestCore::require_identity(const RunIdentity& identity) {
    if (identity.session_key.empty() || identity.run_number == 0)
        refuse_argument("native run identity requires a nonempty session key and positive run number");
}

void WorkingRequestCore::require_distinct_counters(uint64_t& next_order_incarnation,
                                                   uint64_t& next_timeline_ordinal) {
    if (&next_order_incarnation == &next_timeline_ordinal)
        refuse_argument("native order incarnation and timeline counters must be distinct");
}

[[gnu::always_inline]] inline void WorkingRequestCore::require_grid(std::optional<double> quantity_grid) {
    if (!quantity_grid) return;
    if (!std::isfinite(*quantity_grid) || *quantity_grid <= 0.0)
        refuse_argument("quantity grid requires a finite positive step");
}

// The next number is above the last one, so it is not 0 either.
uint64_t WorkingRequestCore::usable_ordinal(uint64_t next) const {
    if (next <= last_ordinal_ || next == std::numeric_limits<uint64_t>::max())
        refuse_number(next, "native timeline ordinal");
    return next;
}

uint64_t WorkingRequestCore::usable_incarnation(uint64_t next) const {
    if (next <= last_incarnation_ || next == std::numeric_limits<uint64_t>::max())
        refuse_number(next, "native order incarnation");
    return next;
}

bool WorkingRequestCore::bump_epoch() noexcept {
    if (epoch_ == std::numeric_limits<uint64_t>::max()) return false;
    ++epoch_;
    return true;
}

void WorkingRequestCore::require_epoch_room() const {
    if (epoch_ >= std::numeric_limits<uint64_t>::max() - 1) refuse_epoch();
}

void WorkingRequestCore::clear_unbound() noexcept {
    identity_.session_key.clear();
    identity_.run_number = 0;
    live_.clear();
    book_spill_.reset();
    journal_.reset();
    last_ordinal_ = 0;
    last_incarnation_ = 0;
    history_base_ = 0;
    retired_through_ = 0;
    chain_floor_ = kNoChainFloor;
    chain_floor_exact_ = true;
    chain_segments_.reset();
    issued_open_ = {};
    issued_count_ = 0;
    successor_roots_.reset();
    receipt_store_.reset();
    next_cohort_handle_ = 1;
    cohorts_.clear();
    cohort_receipts_.clear();
    cohort_receipts_base_ = 0;
    epoch_ = 0;
    instance_.reset();
}

// The journal is no longer one vector a caller can presize: its resident part
// has a fixed bound and the rest is external. Still reserve the requested
// retained-window capacity while it fits, so preallocated command output does
// not allocate chunks during the bounded operation. A beyond-resident
// reservation also prepares the fixed page buffers and initial scratch extents;
// it does not raise the resident event bound.
void WorkingRequestCore::reserve(std::size_t expected_events) {
    if (journal_ && !journal_->codec && expected_events > journal_->limit) {
        journal_->prepare_spill();
    }
    if (journal_ && expected_events > journal_->end - history_base_) {
        const auto resident = journal_->resident_count();
        if (resident < journal_->limit) {
            const auto available = journal_->limit - resident;
            const auto incoming = std::min<std::size_t>(
                expected_events - (static_cast<std::size_t>(journal_->end) - history_base_),
                available);
            if (journal_->all_noted()) make_events();
            journal_->make_room(incoming);
        }
    }
    if (live_.capacity() < 8) live_.reserve(8);
}

// The checks of a step come first, then its event is built, then seal_direct
// sets the room aside and raises the epoch, then the event is appended and the
// row, the receipt and the counters move, then the epoch rises again. Whatever
// can throw has thrown before anything is written, so a step that throws
// leaves the core as it was.
[[gnu::always_inline]] inline void WorkingRequestCore::begin_direct() const {
    // A core has its state as long as it has its identity.
    if (!instance_)
        refuse_argument("native run identity requires a nonempty session key and positive run number");
    require_epoch_room();
}

// The one place an event enters the journal. Storage was set aside by
// seal_direct. A bound codec publishes through its borrowed store.
template <class Event, class Words>
void WorkingRequestCore::append_event(Words&& words) {
    // A fill that comes finished has been written elsewhere before.
    if constexpr (std::is_same_v<Words, ExecutionAppliedEvent>) ++instance_->execution_moves;
    if constexpr (std::is_same_v<Words, AcceptedEvent> || std::is_same_v<Words, ReplacedEvent>)
        ++journal_->work.carried;
    order_action::count_work(&order_action::TradeWork::events_made);
    journal_->push<Event>(std::forward<Words>(words));
    if (!journal_->codec)
        instance_->peaks.journal.observe(journal_->resident_count(), sizeof(std::optional<CommandEvent>));
    if constexpr (std::is_same_v<Event, CommandEvent> || std::is_same_v<Event, DeferredGroupAdjustmentEvent>)
        note_chain_birth(journal_->resident_at(journal_->end - 1));
}

WorkingRequestCore::EventBatch::EventBatch(WorkingRequestCore& core, std::size_t expected)
    : core_(core), first_(core.history_end()), expected_(expected),
      ordinal_(core.last_ordinal_), chain_floor_(core.chain_floor_) {
    core.begin_direct();
    if (expected > std::numeric_limits<std::size_t>::max() - first_)
        throw std::length_error("native journal position exhausted");
    auto& journal = *core.journal_;
    // Evict the old prefix before taking the checkpoint. A batch larger
    // than the cache starts at a page boundary so no page straddles it.
    if (journal.all_noted() && !journal.has_room(expected)) core.make_events();
    journal.make_room(std::min(expected, journal.limit));
    pages_ = journal.pages.size();
    extent_ = journal.data.size();
    digest_ = journal.digest;
    if (journal.codec) journal.check(journal.codec->begin());
}

WorkingRequestCore::EventBatch::~EventBatch() noexcept {
    if (committed_) return;
    auto& journal = *core_.journal_;
    core_.chain_floor_ = chain_floor_;
    journal.digest = digest_;
    if (journal.codec) {
        if (journal.codec->transaction_active()) journal.codec->rollback();
        return;
    }
    if (journal.first > first_) {
        journal.chunks.clear();
        journal.fits = 0;
        journal.first = journal.chunk0_base = first_;
        journal.commit_payload = 0;
    } else {
        for (auto pos = first_; pos < journal.end; ++pos) {
            if (journal.extra_frames.limited())
                journal.commit_payload -= JournalStore::payload(journal.resident_at(pos));
            const auto relative = pos - journal.chunk0_base;
            journal.chunks[relative / JournalStore::kChunk]
                ->slot[relative % JournalStore::kChunk].reset();
        }
    }
    journal.end = first_;
    journal.charge();
    journal.pages.rewind(pages_);
    journal.data.rewind(extent_);
}

void WorkingRequestCore::EventBatch::push(CommandEvent event) {
    if (count_ >= expected_) throw std::logic_error("native journal batch exceeded its size");
    auto& journal = *core_.journal_;
    ordinal_ = event_ordinal(event);
    if (journal.codec) {
        detail::ScratchHandle handle = detail::scratch_no_handle;
        const detail::journal_codec::WordSource key(first_ + count_);
        const auto source = encode_journal_record(event);
        journal.check(journal.codec->put(key, source, handle));
        journal.take(event);
        core_.note_chain_birth(event);
    } else {
        // The reservation already fits the entire batch by count, or
        // emptied the old tail if the batch is longer than the window.
        // Bytes are known only as rows arrive. Seal the committed prefix
        // separately, checkpointing every successful page in case the
        // next write throws. Only pages after this checkpoint may rewind.
        if (journal.extra_frames.limited() && journal.first < first_ &&
            (journal.payload_full() || journal.resident_count() >= journal.limit)) {
            while (journal.first < first_) {
                journal.spill_front_chunk(first_);
                pages_ = journal.pages.size();
                extent_ = journal.data.size();
            }
        }
        journal.make_room(1);
        core_.append_event<CommandEvent>(std::move(event));
    }
    ++count_;
}

EventRange WorkingRequestCore::EventBatch::publish() {
    if (count_ != expected_) throw std::logic_error("native journal batch is incomplete");
    auto& journal = *core_.journal_;
    if (journal.codec) {
        journal.check(detail::journal_codec::finish(*journal.codec, ReadStatus::ok));
        journal.end += count_;
    }
    core_.bump_epoch();
    core_.last_ordinal_ = ordinal_;
    core_.bump_epoch();
    committed_ = true;
    return EventRange{first_, count_};
}

void WorkingRequestCore::note_chain_birth(const CommandEvent& event) noexcept {
    // A deferred link with no predecessor and a positive delta opens a chain
    // (an absorbed delta carries no predecessor either but joins none, and
    // there is then an older head already).
    const auto* deferred = std::get_if<DeferredGroupAdjustmentEvent>(&event);
    if (!deferred || deferred->previous_pending_receipt || !(deferred->deferred_delta > 0.0)) {
        return;
    }
    if (!chain_floor_exact_) return;
    if (deferred->ordinal < chain_floor_) chain_floor_ = deferred->ordinal;
}

void WorkingRequestCore::note_chain_loss(const LiveRequest& row) noexcept {
    // While there is no chain at all, nobody has to look into the order for one.
    if (chain_floor_ == kNoChainFloor) {
        assert(!chain_floor_exact_ || !std::holds_alternative<PendingDeferred>(row.pending)
               || !std::get<PendingDeferred>(row.pending).count);
        return;
    }
    if (std::holds_alternative<PendingDeferred>(row.pending)) chain_floor_exact_ = false;
}

// The event that ends the order is there already and keeps its definition, where make_events
// finds it.
void WorkingRequestCore::erase_live(std::size_t index) noexcept {
    erase_live(index, live_[index].handle().incarnation);
}

// For an order whose definition may have gone into that event.
void WorkingRequestCore::erase_live(std::size_t index, uint64_t incarnation) noexcept {
    note_chain_loss(live_[index]);
    live_.erase(index, incarnation);
}

template <class Event>
void WorkingRequestCore::append_direct(Event&& event, bool consume_incarnation) {
    static_assert(!std::is_lvalue_reference_v<Event>, "an event is appended by move");
    const uint64_t ordinal = event.ordinal;
    const RequestDefinition* issued = nullptr;
    if constexpr (std::is_same_v<Event, AcceptedEvent>) issued = event.definition.get();
    if constexpr (std::is_same_v<Event, ReplacedEvent>) issued = event.successor_definition.get();
    append_event<Event>(std::forward<Event>(event));
    if (consume_incarnation) index_committed(*issued);
    last_ordinal_ = ordinal;
}

// A large event is written once: `make` gives it where it stays.
template <class Event, class Make>
void WorkingRequestCore::append_made(uint64_t ordinal, const Make& make) {
    struct Words {
        const Make& make;
        operator Event() const { return make(); }
    };
    append_event<Event>(Words{make});
    last_ordinal_ = ordinal;
}

// append_made() for a row that waits for a reader (JournalStore::Note). This stands in its
// callers: each knows the kind, and mostly there was no order before.
[[gnu::always_inline]] inline void WorkingRequestCore::append_note(
        std::size_t kind, uint64_t ordinal, uint64_t order,
        DefinitionRef&& before, CommandSurface surface) noexcept {
    journal_->note(kind, ordinal, order, std::move(before), surface);
    instance_->peaks.journal.observe(journal_->resident_count(), sizeof(std::optional<CommandEvent>));
    last_ordinal_ = ordinal;
}

// The row of a replaced order takes over the definition that the order had. Mostly it is only
// noted, so that way stands in the caller.
[[gnu::always_inline]] inline void WorkingRequestCore::append_replaced(
        LiveRequest& live, const NewDefinition& next, uint64_t ordinal, CommandSurface surface) {
    if (!journal_->takes_notes(1)) return write_replaced(live, next, ordinal, surface);
    journal_->take_root(*next);
    append_note(kind_of<ReplacedEvent>(), ordinal, next->handle.incarnation,
                std::move(live.definition), surface);
}

// The same for a row that somebody reads.
[[gnu::noinline]] void WorkingRequestCore::write_replaced(
        LiveRequest& live, const NewDefinition& next, uint64_t ordinal, CommandSurface surface) {
    assert(!journal_->noted && "a note can name the definition that goes");
    append_made<ReplacedEvent>(ordinal, [&] {
        return ReplacedEvent{ordinal, std::move(live.definition), next, surface};
    });
}

// What a child may close once the fill of its parent has armed it: the position that this fill
// left, bound at its cursor, or only what it opened.
static Authority armed_authority(const ExecutionAppliedEvent& fill, const Request& child,
                                 const EventId& armed) noexcept {
    const Side side = side_from_opened(fill.opened_units);
    const auto* const waits = std::get_if<WaitForApplied>(&child.owner);
    if (waits && waits->scope == NativeArmScope::Book)
        return BookClose{fill.cycle_after, side, armed, fill.cursor};
    return OpeningClose{fill.handle(), fill.cycle_after, side,
                        EnrollmentFromApplied{EventId{armed.run, fill.ordinal}, fill.cursor}};
}

// Its two rows: how many units that are, if the fill says it, and right behind it the arming.
static QuantityBoundEvent bound_quantity(uint64_t ordinal, const DefinitionRef& child, const EventId& fill,
                                         double units, double held) {
    return {ordinal, child, fill, units, {}, 0.0, 0.0, RemainingProjectionUnits{held}};
}
static ArmedEvent armed_child(const EventId& armed, const DefinitionRef& child, const Authority& before,
                              const ExecutionAppliedEvent& fill, bool counted) {
    return {armed.ordinal, child, before, armed_authority(fill, child->request, armed),
            EnrollmentFromApplied{EventId{armed.run, fill.ordinal}, fill.cursor},
            counted ? std::optional<EventId>(EventId{armed.run, armed.ordinal - 1}) : std::nullopt};
}

// The events of all rows that are only noted, each at its place, the newest first.
void WorkingRequestCore::make_events() const {
    auto& journal = *journal_;
    // The fills come first: one of the others can need the definition that a fill has taken.
    while (journal.fills_noted) {
        auto& fill = journal.fills[--journal.fills_noted];
        order_action::count_work(&order_action::TradeWork::events_made);
        journal.slot_at(fill.position).emplace(
            std::in_place_type<ExecutionAppliedEvent>,
            fill.make(std::visit([](const auto& lots) { return ExecutionScope(lots); }, fill.scope), false));
    }
    if (!journal.noted) return;
    auto* const notes = journal.notes.data();
    const auto* const end = notes + journal.noted;
    // What the order was behind a note: what the next note took from it, what it is now, or what
    // the event has that ended it.
    const auto definition = [&](const JournalStore::Note& note) -> const DefinitionRef& {
        const auto* const next = std::find_if(&note + 1, end, [&](const auto& later) {
            return later.before && later.before->handle.incarnation == note.order;
        });
        if (next != end) return next->before;
        if (const LiveRequest* const live = live_.find(note.order)) return live->definition;
        for (auto position = journal.end; --position > note.position;) {
            const auto& event = journal.slot_at(position);
            const auto* const last = event ? kept_definition(*event) : nullptr;
            if (last && (*last)->handle.incarnation == note.order) return *last;
        }
        std::terminate(); // no order ends without such an event
    };
    // A definition that a call or a fill has written over is put together again. That can fail,
    // so it comes before the first row.
    journal.lent = true;
    for (auto* note = notes + journal.noted; note != notes;) {
        --note;
        if (JournalStore::arms(note->kind) ? note->priced
                                           : note->kind == kind_of<ReplacedEvent>() && !note->before)
            note->before = journal.as_before(*definition(*note), *note);
    }
    journal.named = JournalStore::each_number;
    for (const auto* note = end; note != notes;) {
        const DefinitionRef& order = definition(*--note);
        auto& row = journal.slot_at(note->position);
        order_action::count_work(&order_action::TradeWork::events_made);
        if (note->kind == kind_of<AcceptedEvent>()) {
            row.emplace(std::in_place_type<AcceptedEvent>, AcceptedEvent{note->ordinal, order, note->surface});
        } else if (note->kind == kind_of<ReplacedEvent>()) {
            row.emplace(std::in_place_type<ReplacedEvent>,
                        ReplacedEvent{note->ordinal, note->before, order, note->surface});
        } else if (note->kind == kind_of<CloseBoundEvent>()) {
            const auto& book = journal.opening;
            row.emplace(std::in_place_type<CloseBoundEvent>,
                        CloseBoundEvent{note->ordinal, order, book.cycle, book.side, journal.bound_at,
                                        UnboundBookClose{},
                                        BookClose{book.cycle, book.side, EventId{identity_, note->ordinal},
                                                  journal.bound_at}});
        } else {
            const auto& fill = std::get<ExecutionAppliedEvent>(*journal.slot_at(note->cause));
            if (note->kind == kind_of<QuantityBoundEvent>()) {
                const double units = std::abs(fill.opened_units);
                const auto counted = balance_after(units, 0.0, instance_->quantity_step);
                row.emplace(std::in_place_type<QuantityBoundEvent>,
                            bound_quantity(note->ordinal, note->before ? note->before : order,
                                           EventId{identity_, fill.ordinal}, units, counted->left));
            } else {
                const bool counted = note != notes && note[-1].order == note->order
                    && note[-1].kind == kind_of<QuantityBoundEvent>();
                row.emplace(std::in_place_type<ArmedEvent>,
                            armed_child(EventId{identity_, note->ordinal}, order,
                                        Wait{std::get<WaitForApplied>(order->request.owner).parent},
                                        fill, counted));
            }
        }
    }
    journal.forget_notes();
}

[[gnu::always_inline]] inline EventRange WorkingRequestCore::finish_direct(std::size_t first) noexcept {
    order_action::count_work(&order_action::TradeWork::journal_steps);
    ++epoch_;
    return EventRange{first, history_end() - first};
}

// One event that ends a live request: sealed, appended, the row erased.
template <class Event>
Installed WorkingRequestCore::end_direct(std::size_t live_index, Event&& event) {
    static_assert(ends_order<Event>);
    seal_direct(1, false, false);
    const std::size_t first = history_end();
    append_direct(std::forward<Event>(event), false);
    erase_live(live_index);
    return Installed{finish_direct(first)};
}

// Each call finds its order this way, so this and the next one stand in their callers.
[[gnu::always_inline]] inline WorkingRequestCore::TargetKind WorkingRequestCore::classify_resident(
        const RequestHandle& handle, std::size_t* live_index) const {
    const std::size_t index = book_position<false>(live_, handle.incarnation);
    if (index == live_.size()) return TargetKind::NotWorking;
    if (live_index) *live_index = index;
    return TargetKind::Live;
}

[[gnu::always_inline]] inline WorkingRequestCore::TargetKind WorkingRequestCore::classify(
        const RequestHandle& handle, std::size_t* live_index) {
    order_action::count_work(&order_action::TradeWork::order_searches);
    if (!names_run(handle, identity_)) return TargetKind::InvalidHandle;
    const TargetKind resident = classify_resident(handle, live_index);
    if (resident == TargetKind::Live || spilled_count() == 0) return resident;
    std::size_t index = 0;
    if (!promote_book_row(handle.incarnation, &index)) return TargetKind::NotWorking;
    if (live_index) *live_index = index;
    return TargetKind::Live;
}

WorkingRequestCore::TargetKind WorkingRequestCore::working_target(
        const RequestHandle& handle, std::size_t* live_index) {
    order_action::count_work(&order_action::TradeWork::turns_sought);
    return due(handle) ? TargetKind::NotWorking : classify(handle, live_index);
}

const LiveRequest* WorkingRequestCore::find_live(const RequestHandle& handle) const {
    shows();
    return look_up(handle);
}

// classify's lookup without the call to classify.
const LiveRequest* WorkingRequestCore::look_up(const RequestHandle& handle) const {
    if (!names_run(handle, identity_)) return nullptr;
    const LiveRequest* resident = live_.find(handle.incarnation);
    if (resident || spilled_count() == 0) return resident;
    // A read cannot bring a row back: a copy of the spilled row is kept for
    // the caller (see BookSpill::stash).
    return spilled_row(handle.incarnation);
}

uint64_t WorkingRequestCore::place_in_book(const RequestHandle& handle) const {
    if (!names_run(handle, identity_)) return 0;
    if (const LiveRequest* resident = live_.find(handle.incarnation)) return resident->priority();
    if (spilled_count() == 0) return 0;
    book_spill_->check();
    const uint64_t priority = book_spill_->priority_of(handle.incarnation);
    BookSlot slot;
    uint64_t at = 0;
    return book_spill_->find(priority, &slot, &at) && slot.incarnation == handle.incarnation ? priority : 0;
}

// The journal's ordinals ascend with its positions, so the lookup is a bisection
// over the retained window: its resident events directly, its older ones
// through the page table and one page read.
const CommandEvent* WorkingRequestCore::event_at(const EventId& id) const {
    check_history_available();
    if (id.run != identity_ || id.ordinal == 0 || !journal_) return nullptr;
    const auto position = journal_->find_ordinal(id.ordinal, history_base_);
    if (!position) return nullptr;
    if (journal_->is_note(*position)) make_events();
    shows();
    return &journal_->at(*position);
}

const CommandEvent& WorkingRequestCore::history_at(std::size_t absolute) const {
    return history_row(absolute, nullptr);
}

const CommandEvent& WorkingRequestCore::history_row(
        std::size_t absolute, std::optional<CommandEvent>* transfer) const {
    check_history_available();
    if (!journal_ || absolute < history_base_ || absolute >= history_end())
        throw coded<std::out_of_range>(RunFailureCode::engine_invariant, {},
                                       "native journal position is not retained");
    if (journal_->is_note(absolute)) make_events();
    shows();
    return journal_->at(absolute, transfer);
}

const ExecutionAppliedEvent& WorkingRequestCore::look_up_fill(std::size_t absolute) const {
    // Mostly it has just been written and stands in memory. One that is only noted is made below.
    if (journal_ && !journal_->codec && absolute >= history_base_ && absolute >= journal_->first
        && absolute < journal_->end) {
        const auto& row = journal_->slot_at(absolute);
        if (const auto* const fill = row ? as_applied(*row) : nullptr) return *fill;
    }
    const uint64_t known = shown();
    const CommandEvent& row = history_at(absolute);
    shown(known);
    return std::get<ExecutionAppliedEvent>(row);
}

WorkingRequestCore::JournalView WorkingRequestCore::history() const noexcept {
    return JournalView(this);
}

// A live deferred group-adjustment chain is re-read event by event whenever
// its request resolves terms (collect_pending_chain), so its head is the
// oldest event retire_history must keep. The receipts link back through
// previous_pending_receipt with strictly decreasing ordinals. The head is
// cached: a chain's first link raises no floor above an older head
// (note_chain_birth) and only a chain that left its row makes the cache a
// lower bound that is walked again (note_chain_loss), so a long chain is not
// re-walked at every retirement.
std::optional<uint64_t> WorkingRequestCore::pending_chain_floor() const {
    if (chain_floor_exact_) {
        if (chain_floor_ == kNoChainFloor) return std::nullopt;
        return chain_floor_;
    }
    std::optional<uint64_t> floor;
    // Every live request, a spilled one read back for its visit.
    visit_book([&](const LiveRequest& live) {
        const auto* deferred = std::get_if<PendingDeferred>(&live.pending);
        if (!deferred || deferred->count == 0) return true;
        EventId cursor = deferred->tail_receipt;
        uint64_t head = cursor.ordinal;
        for (uint64_t i = 1; i < deferred->count; ++i) {
            const CommandEvent* event = event_at(cursor);
            const auto* payload = event ? std::get_if<DeferredGroupAdjustmentEvent>(event) : nullptr;
            if (!payload || !payload->previous_pending_receipt
                || payload->previous_pending_receipt->ordinal >= cursor.ordinal) {
                break;
            }
            cursor = *payload->previous_pending_receipt;
            head = cursor.ordinal;
        }
        if (!floor || head < *floor) floor = head;
        return true;
    });
    chain_floor_ = floor ? *floor : kNoChainFloor;
    chain_floor_exact_ = true;
    return floor;
}

// Everything that reads an external page happens before the first change, so
// a failed read leaves the window as it was: the consumer calls this from a
// noexcept boundary, and a retirement that cannot read just retires nothing
// this time (the window stays longer, no evidence is dropped).
std::size_t WorkingRequestCore::retire_history(uint64_t through_ordinal) {
    if (!journal_ || journal_->released || history_base_ == history_end()) return 0;
    const bool chained = !chain_floor_exact_ || chain_floor_ != kNoChainFloor;
    // Mostly nobody needs a row, and there is no page and no receipt to give back.
    if (through_ordinal >= journal_->digest.newest && !chained && journal_->at_hand(history_base_)
        && group_effect_receipt_base() == group_effect_receipt_count()) {
        const std::size_t count = history_end() - history_base_;
        journal_->drop_window();
        retired_through_ = journal_->digest.newest;
        history_base_ = history_end();
        return count;
    }
    try {
        uint64_t limit = through_ordinal;
        if (chained)
            if (const auto floor = pending_chain_floor()) {
                if (*floor == 0) return 0;
                limit = std::min(limit, *floor - 1);
            }
        // The rows that stay are for somebody.
        if (limit < journal_->digest.newest) {
            if (journal_->all_noted()) make_events();
            journal_->unread = journal_->fills_unread = false;
        }
        const uint64_t cut = journal_->upper_bound_position(limit, history_base_);
        const std::size_t count = static_cast<std::size_t>(cut - history_base_);
        if (count == 0) return 0;
        const uint64_t newest = journal_->ordinal_at(cut - 1);
        const std::size_t receipts_base = receipts_first_above(newest);
        // Only a bound codec's erase can throw here, and one that throws has
        // changed nothing: the store rolls its transaction back and the
        // journal's first position moves only after the commit. So
        // retired_through_ and the window move after it, never ahead of it.
        if (cut > journal_->first) journal_->drop_front(cut);
        // Nothing below can throw.
        retired_through_ = newest;
        if (cut >= journal_->first && journal_->pages.size() != 0) journal_->release_pages();
        if (cut == journal_->end) journal_->window_closed();
        history_base_ = static_cast<std::size_t>(cut);
        apply_receipt_base(receipts_base);
        return count;
    } catch (...) {
        return 0;
    }
}

std::size_t WorkingRequestCore::receipts_first_above(uint64_t retired) const {
    uint64_t low = group_effect_receipt_base();
    uint64_t high = group_effect_receipt_count();
    while (low < high) {
        const uint64_t middle = low + (high - low) / 2;
        if (receipt_store_->log.get(middle).cause <= retired) low = middle + 1;
        else high = middle;
    }
    return static_cast<std::size_t>(low);
}

void WorkingRequestCore::apply_receipt_base(std::size_t base) noexcept {
    if (!receipt_store_ || base <= receipt_store_->log.base()) return;
    receipt_store_->log.retire_to(base);
}

void WorkingRequestCore::ensure_receipt_store() {
    if (receipt_store_) return;
    auto store = std::make_shared<ReceiptStore>(
        tail_window_config().receipt_rows, tail_cache_capacity(TailWindowKind::receipts));
    const std::string& directory = scratch_directory();
    if (!directory.empty()) store->log.set_directory(directory);
    receipt_store_ = std::move(store);
}

void WorkingRequestCore::prepare_codec_frames() {
    // Fixed construction frames for ordinary commands and their bounded tails.
    // Larger working books continue through the existing book spill path.
    live_.reserve(4);
    ensure_receipt_store();
    ensure_chain_segments();
    reserve_successor_root();
}

void WorkingRequestCore::ensure_chain_segments() {
    if (chain_segments_) return;
    auto segments = std::make_shared<ChainSegments>(
        tail_window_config().chain_segment_rows, tail_cache_capacity(TailWindowKind::chain_segments));
    const std::string& directory = scratch_directory();
    if (!directory.empty()) segments->set_directory(directory);
    chain_segments_ = std::move(segments);
}

void WorkingRequestCore::note_chain_segment(uint64_t event_ordinal, uint64_t offset,
                                            uint64_t count) noexcept {
    chain_segments_->index.push(ChainSegmentRec{event_ordinal, offset, count});
}

std::size_t WorkingRequestCore::IssuedView::capacity() const noexcept {
    const auto& journal = core_->journal_;
    return 1 + (journal && journal->issued ? journal->issued->capacity() : 0);
}

WorkingRequestCore::IssuedView::value_type
WorkingRequestCore::IssuedView::operator[](std::size_t index) const {
    assert(index < size());
    if (index == size() - 1) return back();
    core_->check_history_available();
    const auto row = core_->journal_->issued->get(index);
    return {row[0], row[1]};
}

// Make room before the event is written, only when a new handle ends the open
// range. This can spill older rows but cannot publish a range.
void WorkingRequestCore::reserve_issued(uint64_t incarnation) {
    if (issued_count_ && issued_open_.second + 1 != incarnation) make_issued_room();
}

void WorkingRequestCore::make_issued_room() {
    if (!journal_->issued) {
        auto log = std::make_unique<JournalStore::IssuedLog>();
        if (!scratch_directory().empty()) log->set_directory(scratch_directory());
        journal_->issued = std::move(log);
    }
    journal_->issued->make_room();
}

// A run's first number, or one that doesn't follow the last.
[[gnu::noinline]] void WorkingRequestCore::begin_issued(uint64_t incarnation) noexcept {
    if (issued_count_) journal_->issued->push({issued_open_.first, issued_open_.second});
    issued_open_.first = incarnation;
    ++issued_count_;
}

// This and the small ones that write an order's row stand in their callers.
[[gnu::always_inline]] inline uint64_t WorkingRequestCore::note_issued(uint64_t incarnation) noexcept {
    const uint64_t newest = issued_open_.second;
    if (!issued_count_ || newest + 1 != incarnation) begin_issued(incarnation);
    issued_open_.second = incarnation;
    return newest;
}

[[gnu::always_inline]] inline void WorkingRequestCore::index_committed(
        const RequestDefinition& issued) noexcept {
    index_successor_root(issued, note_issued(issued.handle.incarnation));
}

bool WorkingRequestCore::issued(const RequestHandle& handle) const {
    if (handle.incarnation == 0 || handle.run != identity_) return false;
    const auto ranges = issued_incarnations();
    std::size_t low = 0, high = ranges.size();
    while (low < high) {
        const auto mid = low + (high - low) / 2;
        const auto range = ranges[mid];
        if (handle.incarnation < range.first) high = mid;
        else if (handle.incarnation > range.second) low = mid + 1;
        else return true;
    }
    return false;
}

// A request's chain root, without its predecessors' definitions: the live
// row carries RequestDefinition::root, and the chain index keeps the root of
// every replace successor that is no longer working. A request that replaced
// nothing is its own root. Rosters hold roots only (cohort_add inserts this
// answer), so a membership test needs nothing but it.
std::optional<RequestHandle> WorkingRequestCore::canonical_cohort_origin(
        const RequestHandle& origin) const {
    if (!issued(origin)) return std::nullopt;
    if (const auto* live = find_live(origin)) {
        const auto& root = live->definition->root;
        return root ? *root : live->handle();
    }
    // Only a terminal origin reaches this read. The bounded tail is tried
    // before the sorted file's pread search; no caller reads a file cursor.
    // The consumer hashes roots at commit, independently of their storage.
    // I/O errors propagate rather than treating a successor as its own root.
    const auto root = successor_root(origin.incarnation);
    if (!root) return origin;
    return RequestHandle{identity_, *root};
}

namespace {
// Short keys hold the member count. Their longer keys follow in root order.
// A removed root has value zero, so re-adding it reuses its original slot.
std::string cohort_key(std::uint64_t handle, std::uint64_t root = 0) {
    std::string key(root ? 16 : 8, '\0');
    for (unsigned i = 0; i < 8; ++i) {
        key[7 - i] = static_cast<char>(handle >> (8 * i));
        if (root) key[15 - i] = static_cast<char>(root >> (8 * i));
    }
    return key;
}
} // namespace

void CohortOrigins::advance(const_iterator& it) const {
    const auto& table = *core_->journal_->cohort_index;
    do {
        it.offset = table.next_sorted(it.offset);
        it.current.incarnation = table.get(it.offset);
    } while (!it.current.incarnation);
    it.current.run = core_->identity();
}

CohortOrigins::const_iterator CohortOrigins::begin() const {
    const_iterator it{this, 0, header_};
    if (header_ && count_) advance(it);
    return it;
}

CohortOrigins::const_iterator& CohortOrigins::const_iterator::operator++() {
    if (++index < range->count_ && offset) range->advance(*this);
    return *this;
}

CohortOrigins WorkingRequestCore::cohort_origins(CohortHandle handle) const {
    CohortOrigins origins;
    if (journal_ && journal_->cohort_index) {
        const auto& table = *journal_->cohort_index;
        if (const auto at = table.find(cohort_key(handle.value))) {
            origins.core_ = this;
            origins.header_ = *at;
            origins.count_ = table.get(*at);
        }
    } else if (const auto found = cohorts_.find(handle.value); found != cohorts_.end()) {
        origins.resident_ = &found->second;
        origins.count_ = found->second.size();
    }
    return origins;
}

bool WorkingRequestCore::cohort_exists(CohortHandle cohort) const noexcept {
    return cohort.value > 0 && cohort.value < next_cohort_handle_;
}

CohortHandle WorkingRequestCore::cohort_open() {
    require_identity(identity_);
    require_epoch_room();
    if (next_cohort_handle_ == 0 || next_cohort_handle_ == std::numeric_limits<uint64_t>::max()) {
        throw std::overflow_error("native cohort handle exhausted");
    }
    const CohortHandle handle{next_cohort_handle_};
    ++next_cohort_handle_;
    if (!bump_epoch()) throw std::overflow_error("native working-request epoch exhausted");
    return handle;
}

void WorkingRequestCore::edit_cohort(
        CohortHandle handle, RequestHandle root, CohortReceiptOperation operation) {
    const bool add = operation == CohortReceiptOperation::Add;
    auto& index = journal_->cohort_index;
    if (!index) {
        // Charge the key and vector, the three tree links and colour, and
        // every reserved member slot, including unused capacity.
        constexpr auto node = sizeof(decltype(cohorts_)::value_type) + 4 * sizeof(void*);
        auto& used = journal_->cohort_bytes;
        const auto available = instance_->policy.order_cache_bytes - used;
        const auto found = cohorts_.find(handle.value);
        if (found == cohorts_.end()) {
            if (!add) return;
            const auto next = used + node + sizeof(root);
            if (available >= node + sizeof(root) &&
                journal_->cohort_charge.resize(detail::Store::order, next, false) == next) {
                cohorts_.emplace(handle.value, std::vector<RequestHandle>{root});
                used += node + sizeof(root);
                return;
            }
        } else {
            auto& members = found->second;
            const auto where = std::lower_bound(members.begin(), members.end(), root, handle_less);
            const bool present = where != members.end() && *where == root;
            if (add == present) return;
            if (!add) {
                members.erase(where);
                if (members.empty()) {
                    used -= node + members.capacity() * sizeof(root);
                    cohorts_.erase(found);
                    journal_->cohort_charge.resize(detail::Store::order, used);
                }
                return;
            }
            if (members.size() < members.capacity()) {
                members.insert(where, root);
                return;
            }
            const auto extra = std::min(members.capacity(), available / sizeof(root));
            const auto next = used + extra * sizeof(root);
            if (extra && journal_->cohort_charge.resize(detail::Store::order, next, false) == next) {
                const auto position = where - members.begin();
                const auto old = members.capacity();
                members.reserve(old + extra);
                used += (members.capacity() - old) * sizeof(root);
                members.insert(members.begin() + position, root);
                return;
            }
        }

        // Publish the table only after the complete resident set is readable.
        const detail::ScratchRun::Scope scratch(journal_->cohort_run);
        // A standalone walk reuses one journal line, including its tag, from
        // the vacated order allowance. A run gets tree pages below.
        constexpr auto page = CacheDefaults::journal_window_bytes;
        const CacheCapacity budget{instance_->policy.order_cache_bytes};
        const detail::IdTableReadCache::Policy cache{
            page, journal_->cohort_run ? 0 : std::min<std::size_t>(1, budget.lines(page))};
        auto table = std::make_unique<detail::DiskIdTable<std::uint64_t>>(cache);
        table->set_directory(journal_->cohort_directory);
        // The first member can itself exceed the allowance. Bind the file
        // under the run's scope even when there are no old rows to copy.
        table->open_for_insert();
        for (const auto& group : cohorts_) {
            table->insert(cohort_key(group.first), group.second.size());
            for (const auto& member : group.second)
                table->insert(cohort_key(group.first, member.incarnation), member.incarnation);
        }
        index = std::move(table);
        cohorts_.clear();
        used = 0;
        // Reuse the released roster allowance for tree pages. Nearby targets
        // share the same path even when the run has no shared scratch pages.
        // A core without a run would keep the pages after its rosters empty.
        journal_->cohort_charge.reset();
        if (journal_->cohort_run)
            index->set_cache_capacity({journal_->cohort_charge.resize(detail::Store::order,
                std::min(instance_->policy.order_cache_bytes, detail::IdTableReadCache::kCacheBytes))});
    }

    const auto key = cohort_key(handle.value, root.incarnation);
    const auto header = cohort_key(handle.value);
    if (add) {
        const auto group = index->insert(header, 0).first;
        const auto [at, inserted] = index->insert(key, root.incarnation);
        if (!inserted) {
            if (index->get(at)) return;
            index->set(at, root.incarnation);
        }
        index->set(group, index->get(group) + 1);
    } else if (const auto at = index->find(key); at && index->get(*at)) {
        const auto group = index->find(header).value();
        const auto count = index->get(group);
        index->set(*at, 0);
        index->set(group, count - 1);
    }
}

void WorkingRequestCore::cohort_add(CohortHandle cohort, RequestHandle origin) {
    require_identity(identity_);
    require_epoch_room();
    CohortReceipt receipt;
    receipt.operation = CohortReceiptOperation::Add;
    receipt.cohort = cohort;
    receipt.origin = origin;
    std::optional<RequestHandle> canonical;
    if (!cohort_exists(cohort)) {
        receipt.status = CohortReceiptStatus::InvalidHandle;
    } else if (!issued(origin)) {
        receipt.status = CohortReceiptStatus::UnknownOrigin;
    } else if (!find_live(origin)) {
        receipt.status = CohortReceiptStatus::TerminalOrigin;
    } else if ((canonical = canonical_cohort_origin(origin))) {
        receipt.status = CohortReceiptStatus::Applied;
    } else {
        receipt.status = CohortReceiptStatus::UnknownOrigin;
    }
    commit_cohort_receipt(receipt, canonical);
}

void WorkingRequestCore::cohort_remove(CohortHandle cohort, RequestHandle origin) {
    require_identity(identity_);
    require_epoch_room();
    CohortReceipt receipt;
    receipt.operation = CohortReceiptOperation::Remove;
    receipt.cohort = cohort;
    receipt.origin = origin;
    std::optional<RequestHandle> canonical;
    if (!cohort_exists(cohort)) {
        receipt.status = CohortReceiptStatus::InvalidHandle;
    } else if ((canonical = canonical_cohort_origin(origin))) {
        receipt.status = CohortReceiptStatus::Applied;
    } else {
        receipt.status = CohortReceiptStatus::UnknownOrigin;
    }
    commit_cohort_receipt(receipt, canonical);
}

void WorkingRequestCore::configure_cohort_storage(
        const std::string& directory, ScratchIoPolicy io) {
    journal_->cohort_directory = directory;
    journal_->cohort_prefix.configure(directory, io, detail::Store::requests);
}

void WorkingRequestCore::commit_cohort_receipt(
        const CohortReceipt& receipt, const std::optional<RequestHandle>& canonical) {
    // Reserve or flush before changing membership. The just-committed
    // receipt always stays in the tail for the immediate digest read.
    if (cohort_receipts_.size() == cohort_receipts_.capacity()) {
        const detail::ScratchRun::Scope scratch(journal_->cohort_run);
        auto& prefix = journal_->cohort_prefix;
        const auto bytes = instance_->policy.request_window_bytes;
        // Before the first spill there is no page to read. Lend that line
        // to the tail, then give it back before the first read can use it.
        const auto line = prefix.count ? 0 : bytes - prefix.tail_bytes(bytes);
        prefix.prepare(cohort_receipts_, bytes + std::min(line, SIZE_MAX - bytes));
        if (line && prefix.count) {
            std::vector<CohortReceipt>().swap(cohort_receipts_);
            prefix.prepare(cohort_receipts_, bytes);
        }
    }
    if (canonical) edit_cohort(receipt.cohort, *canonical, receipt.operation);
    cohort_receipts_.push_back(receipt);
    if (!bump_epoch()) throw std::overflow_error("native working-request epoch exhausted");
}

bool WorkingRequestCore::cohort_contains(
        CohortHandle cohort, const RequestHandle& opening) const {
    if (!cohort_exists(cohort)) return false;
    const auto root = canonical_cohort_origin(opening);
    if (!root) return false;
    if (const auto& table = journal_->cohort_index) {
        const auto at = table->find(cohort_key(cohort.value, root->incarnation));
        return at && table->get(*at) != 0;
    }
    const auto found = cohorts_.find(cohort.value);
    if (found == cohorts_.end()) return false;
    const auto& origins = found->second;
    return std::binary_search(origins.begin(), origins.end(), *root, handle_less);
}

std::size_t WorkingRequestCore::cohort_receipt_count() const noexcept {
    const auto cold = journal_ ? journal_->cohort_prefix.count - journal_->cohort_retired : 0;
    return cohort_receipts_base_ + cold + cohort_receipts_.size();
}

CohortReceipt WorkingRequestCore::cohort_receipt_at(std::size_t index) const {
    const auto& prefix = journal_->cohort_prefix;
    return prefix.at(cohort_receipts_, journal_->cohort_retired + index);
}

std::size_t WorkingRequestCore::retire_cohort_receipts(std::size_t through) noexcept {
    if (through <= cohort_receipts_base_ || !journal_) return 0;
    const auto count = std::min(through, cohort_receipt_count()) - cohort_receipts_base_;
    auto& prefix = journal_->cohort_prefix;
    auto& retired = journal_->cohort_retired;
    const auto cold = std::min(count, prefix.count - retired);
    retired += cold;
    if (cold && retired == prefix.count) {
        prefix.release();
        retired = 0;
    }
    if (count > cold)
        cohort_receipts_.erase(cohort_receipts_.begin(),
            cohort_receipts_.begin() + static_cast<std::ptrdiff_t>(count - cold));
    cohort_receipts_base_ += count;
    // Keep room for the ordinary batch, not the largest one ever drained.
    if (cohort_receipts_.empty() && cohort_receipts_.capacity() > tail_window_config().receipt_rows)
        std::vector<CohortReceipt>().swap(cohort_receipts_);
    return count;
}

// The chain walk of a request that resolves its units. Two passes and
// no vector of every id: back from the tail the receipts are checked link by
// link (their ids go inline for a short chain; for a longer one they are
// written in blocks into an external list, backward into their final places so
// it ends up in chain order), then the chain is replayed forward through
// those ids to reproduce the total's exact accumulation.
bool WorkingRequestCore::collect_pending_chain(const PendingAdjustments& pending,
                                               const RequestHandle& recipient,
                                               ChainIds* ids,
                                               double* total) {
    ids->inline_ids.clear();
    ids->count = 0;
    ids->external = false;
    ids->offset = 0;
    *total = 0.0;
    const auto* deferred = std::get_if<PendingDeferred>(&pending);
    if (!deferred) return true;
    if (deferred->count == 0 || deferred->tail_receipt.ordinal == 0
        || deferred->tail_receipt.run != identity_) {
        return false;
    }
    const uint64_t count = deferred->count;
    const bool external = count > kInlineAdjustmentIds;
    if (external && count > std::numeric_limits<uint64_t>::max() / sizeof(uint64_t)) return false;
    constexpr std::size_t kBlock = 512;
    uint64_t region = 0;
    std::array<uint64_t, kBlock> block{};
    std::size_t block_size = 0;
    std::vector<EventId> local;
    if (external) {
        ensure_chain_segments();
        region = chain_segments_->ids.extend(count * sizeof(uint64_t));
    } else {
        local.reserve(static_cast<std::size_t>(count));
    }
    uint64_t written = 0;
    // `block` holds the ids discovered since the last flush, tail first: the
    // k-th id found from the tail is the (count - 1 - k)-th of the chain.
    const auto flush = [&]() {
        if (block_size == 0) return;
        std::reverse(block.begin(), block.begin() + block_size);
        const uint64_t first_forward = count - written - block_size;
        chain_segments_->ids.write(region + first_forward * sizeof(uint64_t), block.data(),
                                   block_size * sizeof(uint64_t));
        written += block_size;
        block_size = 0;
    };
    EventId cursor = deferred->tail_receipt;
    for (uint64_t i = 0; i < count; ++i) {
        const CommandEvent* event = event_at(cursor);
        const auto* payload = event ? std::get_if<DeferredGroupAdjustmentEvent>(event) : nullptr;
        if (!payload || payload->recipient != recipient || payload->effect != GroupEffect::Reduce
            || !payload->definition || payload->definition->handle != recipient) {
            return false;
        }
        if (external) {
            block[block_size++] = cursor.ordinal;
            if (block_size == kBlock) flush();
        } else {
            local.push_back(cursor);
        }
        if (i + 1 < count) {
            if (!payload->previous_pending_receipt
                || payload->previous_pending_receipt->ordinal >= cursor.ordinal) return false;
            cursor = *payload->previous_pending_receipt;
        } else if (payload->previous_pending_receipt) {
            return false;
        }
    }
    if (external) flush();
    else std::reverse(local.begin(), local.end());
    // Reproduce the exact accumulation order used when each receipt was
    // committed. Reassociating these additions tail-first changes binary64
    // totals for valid chains such as 0.1, 0.2, 0.3. An absorbed delta joined
    // no chain, so every link here moved the total (pending_sum).
    double sum = 0.0;
    std::array<uint64_t, kBlock> window{};
    std::size_t window_size = 0;
    uint64_t window_first = 0;
    EventId previous;
    for (uint64_t i = 0; i < count; ++i) {
        EventId id;
        if (external) {
            if (i >= window_first + window_size) {
                const uint64_t n = std::min<uint64_t>(kBlock, count - i);
                window_size = static_cast<std::size_t>(n);
                chain_segments_->ids.read(region + i * sizeof(uint64_t), window.data(),
                                          window_size * sizeof(uint64_t));
                window_first = i;
            }
            id = EventId{identity_, window[static_cast<std::size_t>(i - window_first)]};
        } else {
            id = local[static_cast<std::size_t>(i)];
        }
        const CommandEvent* event = event_at(id);
        const auto* payload = event ? std::get_if<DeferredGroupAdjustmentEvent>(event) : nullptr;
        if (!payload || !finite_positive(payload->deferred_delta)) return false;
        if (i == 0) {
            if (!std::holds_alternative<PendingNone>(payload->pending_before)) return false;
        } else {
            const auto* before = std::get_if<PendingDeferred>(&payload->pending_before);
            if (!before || before->total != sum || before->count != i
                || before->tail_receipt != previous) return false;
        }
        const double before = sum;
        if (!pending_sum(before, payload->deferred_delta, &sum, instance_->quantity_step)
            || sum == before) return false;
        if (payload->pending_after.total != sum || payload->pending_after.count != i + 1
            || payload->pending_after.tail_receipt != id) return false;
        previous = id;
    }
    if (sum != deferred->total) return false;
    *total = sum;
    ids->count = count;
    ids->external = external;
    ids->offset = region;
    if (!external) ids->inline_ids = std::move(local);
    return true;
}

bool WorkingRequestCore::visit_prior_adjustments(
        const EventId& resolution, const std::function<bool(const EventId&)>& visit) const {
    const CommandEvent* event = event_at(resolution);
    if (!event) return false;
    // Copied first: the event may sit in a cached page that the visitor's own
    // reads evict.
    std::vector<EventId> inline_ids;
    if (const auto* terms = std::get_if<TermsResolvedEvent>(event)) {
        inline_ids = terms->prior_adjustment_ids;
    } else if (const auto* bound = std::get_if<QuantityBoundEvent>(event)) {
        inline_ids = bound->prior_adjustment_ids;
    } else {
        return false;
    }
    if (!inline_ids.empty()) {
        for (const EventId& id : inline_ids) {
            if (!visit(id)) break;
        }
        return true;
    }
    ChainSegmentRec segment;
    if (!chain_segments_ || !chain_segments_->find(resolution.ordinal, &segment)) return true;
    constexpr std::size_t kBlock = 512;
    std::array<uint64_t, kBlock> window{};
    for (uint64_t at = 0; at < segment.count;) {
        const uint64_t n = std::min<uint64_t>(kBlock, segment.count - at);
        chain_segments_->ids.read(segment.offset + at * sizeof(uint64_t), window.data(),
                                  static_cast<std::size_t>(n) * sizeof(uint64_t));
        for (std::size_t i = 0; i != n; ++i) {
            if (!visit(EventId{identity_, window[i]})) return true;
        }
        at += n;
    }
    return true;
}

std::size_t WorkingRequestCore::prior_adjustment_count(const EventId& resolution) const {
    const CommandEvent* event = event_at(resolution);
    if (!event) return 0;
    if (const auto* terms = std::get_if<TermsResolvedEvent>(event)) {
        if (!terms->prior_adjustment_ids.empty()) return terms->prior_adjustment_ids.size();
    } else if (const auto* bound = std::get_if<QuantityBoundEvent>(event)) {
        if (!bound->prior_adjustment_ids.empty()) return bound->prior_adjustment_ids.size();
    } else {
        return 0;
    }
    ChainSegmentRec segment;
    if (!chain_segments_ || !chain_segments_->find(resolution.ordinal, &segment)) return 0;
    return static_cast<std::size_t>(segment.count);
}

GroupEffectReceipt WorkingRequestCore::group_effect_receipt(std::size_t index) const {
    check_history_available();
    const std::size_t base = group_effect_receipt_base();
    assert(index >= base && "native group receipt index is below the retained base");
    if (index < base || index >= group_effect_receipt_count()) {
        throw std::out_of_range("native group receipt index is not retained");
    }
    const ReceiptRec key = receipt_store_->log.get(index);
    return GroupEffectReceipt{EventId{identity_, key.cause},
                              RequestHandle{identity_, key.recipient},
                              static_cast<GroupEffect>(key.effect), key.outcome};
}

bool WorkingRequestCore::trail_level_ok(double best, double offset, bool is_buy,
                                        double* stop, double ladder_tick) const noexcept {
    if (!finite_non_negative(offset) || !std::isfinite(best)) return false;
    // Shared with the matcher: finite, and a whole tick count from a best on
    // the run's ladder names that ladder point.
    double level = 0.0;
    if (!native_matching::checked_trail_stop(best, offset, is_buy, &level, ladder_tick)) {
        return false;
    }
    if (stop) *stop = level;
    return true;
}

WorkingRequestCore::WorkingRequestCore(RunIdentity identity)
    : WorkingRequestCore(std::move(identity), TailWindowConfig{}) {}

WorkingRequestCore::WorkingRequestCore(RunIdentity identity, TailWindowConfig windows) {
    require_identity(identity);
    identity_ = std::move(identity);
    instance_ = std::make_shared<InstanceBinding>();
    journal_ = std::make_shared<JournalStore>(identity_);
    journal_->tail_windows = windows;
}

WorkingRequestCore::WorkingRequestCore(RunIdentity identity, CacheCapacity successor_roots,
                                      CacheCapacity receipts, CacheCapacity chain_segments)
    : WorkingRequestCore(std::move(identity), TailWindowConfig{}) {
    journal_->tail_cache_capacities =
        std::array<CacheCapacity, 3>{{successor_roots, receipts, chain_segments}};
}

TailWindowConfig WorkingRequestCore::tail_window_config() const noexcept {
    return journal_ ? journal_->tail_windows : TailWindowConfig{};
}

CacheCapacity WorkingRequestCore::tail_cache_capacity(TailWindowKind kind) const noexcept {
    const auto windows = tail_window_config();
    std::size_t index = 0, rows = 0, width = 0;
    switch (kind) {
    case TailWindowKind::successor_roots:
        index = 0;
        rows = windows.successor_root_rows;
        width = 2 * sizeof(uint64_t);
        break;
    case TailWindowKind::receipts:
        index = 1;
        rows = windows.receipt_rows;
        width = sizeof(ReceiptRec);
        break;
    case TailWindowKind::chain_segments:
        index = 2;
        rows = windows.chain_segment_rows;
        width = sizeof(ChainSegmentRec);
        break;
    default:
        return {};
    }
    if (journal_ && journal_->tail_cache_capacities)
        return (*journal_->tail_cache_capacities)[index];
    return CacheCapacity::from_payload(width, detail::window_payload_bytes(rows, width));
}

WorkingRequestCore::WorkingRequestCore(WorkingRequestCore&& other) noexcept {
    *this = std::move(other);
}
WorkingRequestCore& WorkingRequestCore::operator=(WorkingRequestCore&& other) noexcept {
    if (this == &other) return *this;
    identity_ = std::move(other.identity_);
    live_ = std::move(other.live_);
    book_spill_ = std::move(other.book_spill_);
    journal_ = std::move(other.journal_);
    last_ordinal_ = other.last_ordinal_;
    last_incarnation_ = other.last_incarnation_;
    epoch_ = other.epoch_;
    history_base_ = std::exchange(other.history_base_, 0);
    retired_through_ = other.retired_through_;
    chain_floor_ = other.chain_floor_;
    chain_floor_exact_ = other.chain_floor_exact_;
    chain_segments_ = std::move(other.chain_segments_);
    issued_open_ = std::exchange(other.issued_open_, {});
    issued_count_ = std::exchange(other.issued_count_, 0);
    successor_roots_ = std::move(other.successor_roots_);
    receipt_store_ = std::move(other.receipt_store_);
    next_cohort_handle_ = other.next_cohort_handle_;
    cohorts_ = std::move(other.cohorts_);
    cohort_receipts_ = std::move(other.cohort_receipts_);
    cohort_receipts_base_ = other.cohort_receipts_base_;
    instance_ = std::move(other.instance_);
    other.identity_.session_key.clear();
    other.identity_.run_number = 0;
    other.live_.clear();
    other.last_ordinal_ = 0;
    other.last_incarnation_ = 0;
    other.epoch_ = 0;
    other.retired_through_ = 0;
    other.chain_floor_ = kNoChainFloor;
    other.chain_floor_exact_ = true;
    other.successor_roots_.reset();
    other.next_cohort_handle_ = 1;
    other.cohorts_.clear();
    other.cohort_receipts_.clear();
    other.cohort_receipts_base_ = 0;
    other.instance_.reset();
    return *this;
}

void WorkingRequestCore::reset(RunIdentity identity) {
    require_identity(identity);
    if (journal_ && journal_->codec) {
        auto instance = std::make_shared<InstanceBinding>();
        journal_->check(detail::journal_codec::clear(*journal_->codec));
        auto journal = std::move(journal_);
        for (auto& value : journal->codec_values) value.reset();
        journal->reload_excess = {};
        journal->charge();
        journal->first = journal->end = 0;
        journal->digest = {};
        journal->issued.reset();
        journal->codec_next = 0;
        journal->session = identity.session_key;
        journal->cohort_index.reset();
        journal->cohort_bytes = 0;
        journal->cohort_charge.reset();
        journal->cohort_prefix.release();
        journal->cohort_retired = 0;
        journal->cohort_run = detail::ScratchRun::current();
        std::vector<CohortReceipt>().swap(cohort_receipts_);
        clear_unbound();
        identity_ = std::move(identity);
        instance_ = std::move(instance);
        journal_ = std::move(journal);
        prepare_codec_frames();
        return;
    }
    WorkingRequestCore next(std::move(identity), tail_window_config());
    if (journal_) next.journal_->tail_cache_capacities = journal_->tail_cache_capacities;
    *this = std::move(next);
}

bool WorkingRequestCore::valid_size_basis(const SizeBasis& basis) noexcept {
    if (const auto* cash = std::get_if<CashValue>(&basis)) return finite_positive(cash->cash);
    return basis_fraction_ok(std::get<EquityFraction>(basis).fraction);
}

// The machine of a run has counted the units. A journal on its own does it here.
[[gnu::cold, gnu::noinline]] static std::optional<double> count_alone(
        double units, const std::optional<double>& declared, order_action::Arithmetic how) noexcept {
    return order_machine::named_units(units, declared, 0, how);
}

std::optional<RequestRejectReason> WorkingRequestCore::validate_request(
        Request& request,
        const CommandContext& context,
        const RequestDefinition* replace_target) const {
    require_grid(context.quantity_grid);
    const auto counted = [&](double& units) {
        const auto whole = context.sizing_units ? context.sizing_units
            : count_alone(units, context.quantity_grid, instance_->quantity_step.arithmetic());
        if (whole) units = std::copysign(*whole, units);
        return whole.has_value();
    };
    auto* reverse_to = std::get_if<ReverseTo>(&request.intent);
    const auto* host_sized = as_host_sized(request.intent);
    const auto* sized = as_sized(request.intent);
    const auto* scope_fraction = deferred_reduction(request.intent);
    // Only a close can attach a trailing stop to a lot. With one, an order that
    // names units is a close too (native_matching::closes_only).
    if (std::holds_alternative<Trail>(request.trigger)
        && (reverse_to || sized || (host_sized && host_sized->kind == HostSizedKind::Open)))
        return RequestRejectReason::InvalidTrigger;
    if (as_flatten(request.intent)) {
    } else if (auto* reduce = std::get_if<Reduce>(&request.intent)) {
        if (auto* units = std::get_if<ExplicitUnits>(&reduce->size)) {
            const bool whole = counted(units->units);
            if (!finite_positive(units->units)) return RequestRejectReason::InvalidQuantity;
            if (!whole) return RequestRejectReason::OffGrid;
        } else if (const auto* fraction = fraction_size(*reduce)) {
            if (fraction->claim != ScopeClaim::Gross
                && fraction->claim != ScopeClaim::NetOfSiblings) {
                return RequestRejectReason::InvalidQuantity;
            }
            if (fraction->basis != ScopeBasis::AtMatch
                && fraction->basis != ScopeBasis::AtAcceptance) {
                return RequestRejectReason::InvalidQuantity;
            }
            if (!basis_fraction_ok(fraction->fraction)) {
                return RequestRejectReason::InvalidQuantityBasis;
            }
        }
    } else if (sized) {
        if ((sized->side != Side::Long && sized->side != Side::Short)
            || (sized->time != SizeTime::AtMatch && sized->time != SizeTime::AtAcceptance)
            || (sized->price != SizePrice::Resolved && sized->price != SizePrice::Signal
                && sized->price != SizePrice::SignalOnTick)
            || (sized->grid_policy != ExecutionGridPolicy::SnapToGrid
                && sized->grid_policy != ExecutionGridPolicy::ExplicitUnits)) {
            return RequestRejectReason::InvalidQuantity;
        }
        if (!valid_size_basis(sized->basis)) {
            return RequestRejectReason::InvalidQuantityBasis;
        }
    } else if (auto* transact = std::get_if<Transact>(&request.intent)) {
        const bool whole = counted(transact->signed_units);
        if (!finite_nonzero(transact->signed_units)) return RequestRejectReason::InvalidQuantity;
        if (!whole) return RequestRejectReason::OffGrid;
    } else if (reverse_to) {
        const bool whole = counted(reverse_to->signed_units);
        if (!finite_nonzero(reverse_to->signed_units)) return RequestRejectReason::InvalidQuantity;
        if (!whole) return RequestRejectReason::OffGrid;
    } else if (host_sized) {
        if ((host_sized->kind != HostSizedKind::Open && host_sized->kind != HostSizedKind::Close)
            || (host_sized->kind == HostSizedKind::Open && !host_sized->side)
            || (host_sized->kind == HostSizedKind::Close && host_sized->side)
            || (host_sized->side && *host_sized->side != Side::Long
                && *host_sized->side != Side::Short)) {
            return RequestRejectReason::InvalidQuantity;
        }
    } else {
        return RequestRejectReason::InvalidQuantity;
    }

    if (!context.sizing_admissible) return context.sizing_refusal;

    const bool market_only = context.surface == CommandSurface::MarketOnly;
    // The market-only surface mirrors execution::Action, which cannot carry
    // any of the late-resolution request forms.
    if (market_only && (reverse_to || host_sized || sized || scope_fraction)) {
        return RequestRejectReason::InvalidQuantity;
    }
    if (market_only && !std::holds_alternative<Market>(request.trigger)) {
        return RequestRejectReason::InvalidTrigger;
    }
    const auto* anchor = std::get_if<FromOwnerFill>(&request.anchor);
    if (market_only && anchor) return RequestRejectReason::InvalidTrigger;
    if (anchor && (!std::isfinite(anchor->offset)
                   || (anchor->ticks && !context.price_tick))) {
        return RequestRejectReason::InvalidTrigger;
    }
    // The non-Raw spellings require a positive tick at acceptance.
    if (anchor && !valid_anchor_rounding(anchor->rounding)) {
        return RequestRejectReason::InvalidTrigger;
    }
    if (anchor && anchor->rounding != NativeAnchorRounding::Raw
        && !(context.price_tick && finite_positive(*context.price_tick))) {
        return RequestRejectReason::InvalidTrigger;
    }
    if (const auto reason = validate_levels(request.trigger, anchor != nullptr)) return reason;
    // The anchor is delivered by the owner's fill through the arming path,
    // and WaitForApplied is the only relation that arms. A cohort or an
    // already enrolled opening has no later fill event to read a level from.
    if (anchor && !std::holds_alternative<WaitForApplied>(request.owner)) {
        return RequestRejectReason::InvalidOwner;
    }

    const bool owner_opened =
            as_reduce(request.intent) && is_owner_opened(*as_reduce(request.intent));
    // An order that hangs on no other and stands in no group has nothing more to be asked.
    if (!owner_opened && std::holds_alternative<Independent>(request.owner)
        && std::holds_alternative<NoGroup>(request.group)) return std::nullopt;
    return validate_ties(request, context, replace_target);
}

// It needs a large frame, so it stands apart from what every order is asked.
[[gnu::noinline]] std::optional<RequestRejectReason> WorkingRequestCore::validate_ties(
        const Request& request,
        const CommandContext& context,
        const RequestDefinition* replace_target) const {
    const auto* reverse_to = as_reverse_to(request.intent);
    const auto* host_sized = as_host_sized(request.intent);
    const auto* sized = as_sized(request.intent);
    const bool owner_opened =
            as_reduce(request.intent) && is_owner_opened(*as_reduce(request.intent));
    const bool market_only = context.surface == CommandSurface::MarketOnly;
    const auto* waits = std::get_if<WaitForApplied>(&request.owner);
    // Openings are ordinary calls, including those submitted in an applied callback.
    // A trail that names units only closes, so it can wait for its owner.
    if ((as_transact(request.intent) || reverse_to || sized)
        && !std::holds_alternative<Independent>(request.owner)
        && !(waits && native_matching::closes_only(request))) {
        return RequestRejectReason::InvalidOwner;
    }
    // A HostSized close may wait for its owner only as a book close: the
    // owner-lot relation has no host-sized quantity.
    if (host_sized
        && ((host_sized->kind == HostSizedKind::Open
             && !std::holds_alternative<Independent>(request.owner))
            || (host_sized->kind == HostSizedKind::Close && waits
                && waits->scope != NativeArmScope::Book))) {
        return RequestRejectReason::InvalidOwner;
    }

    if (market_only && !std::holds_alternative<Independent>(request.owner)) {
        return RequestRejectReason::InvalidOwner;
    }
    if (std::holds_alternative<Independent>(request.owner)) {
    } else if (const auto* wait = std::get_if<WaitForApplied>(&request.owner)) {
        if (replace_target && wait->parent == replace_target->handle) {
            return RequestRejectReason::InvalidOwner;
        }
        // The machine of a run has said it. A journal on its own looks into its list.
        if (!(context.parent_stands ? *context.parent_stands : place_in_book(wait->parent) != 0))
            return RequestRejectReason::InvalidOwner;
        // An unknown visibility is refused rather than read as Working.
        if (wait->visibility != NativeArmVisibility::Working
            && wait->visibility != NativeArmVisibility::PendingUntilArmed) {
            return RequestRejectReason::InvalidOwner;
        }
        // Likewise an unknown first-match rule is refused, never AtArmPrint.
        if (wait->first_match != NativeArmFirstMatch::AtArmPrint
            && wait->first_match != NativeArmFirstMatch::AfterArmPrint) {
            return RequestRejectReason::InvalidOwner;
        }
        if (wait->scope != NativeArmScope::OwnerLot && wait->scope != NativeArmScope::Book) {
            return RequestRejectReason::InvalidOwner;
        }
    } else if (const auto* bind = std::get_if<BindOpening>(&request.owner)) {
        if (bind->cycle <= 0 || bind->opening.incarnation == 0 || bind->opening.run != identity_) {
            return RequestRejectReason::InvalidOwner;
        }
        if (!context.opening) return RequestRejectReason::InvalidOwner;
        const auto& observation = *context.opening;
        if (!opening_alive(observation, bind->opening, bind->cycle)) {
            return RequestRejectReason::InvalidOwner;
        }
        if (std::holds_alternative<PositionFlat>(observation.current_position)) {
            return RequestRejectReason::InvalidOwner;
        }
    } else if (const auto* bind = std::get_if<BindOpenings>(&request.owner)) {
        const auto count = opening_count(bind->openings, bind->external_openings.get());
        if (as_transact(request.intent) || bind->cycle <= 0 || !count
            || (bind->external_openings && !bind->openings.empty())) {
            return RequestRejectReason::InvalidOwner;
        }
        // The observation check accepts unordered inputs and checks each
        // member exactly once for admission. Only the accepted owner needs
        // canonical ordering, which canonicalize_owner supplies.
        for (std::uint64_t i = 0; i < count; ++i) {
            RequestHandle member;
            if (with_opening_failure([&] {
                    return opening_at(bind->openings, bind->external_openings.get(), i, member);
                })
                    != ReadStatus::ok
                || !member.incarnation || member.run != identity_)
                return RequestRejectReason::InvalidOwner;
        }
        OpeningObservation first;
        if (context.external_openings) {
            if (context.external_openings->observation_at(0, first) != ReadStatus::ok)
                return RequestRejectReason::InvalidOwner;
        } else {
            if (context.openings.empty()) return RequestRejectReason::InvalidOwner;
            first = context.openings.front();
        }
        const auto& position = first.current_position;
        const auto* nonflat = std::get_if<PositionNonflat>(&position);
        if (!nonflat || nonflat->cycle != bind->cycle) return RequestRejectReason::InvalidOwner;
        std::size_t live_count = 0;
        if (with_opening_failure([&] {
                return observe_openings(bind->openings, bind->cycle, nonflat->side, position,
                                        context.openings, &live_count,
                                        bind->external_openings.get(), context.external_openings);
            })
            || live_count != count) return RequestRejectReason::InvalidOwner;
    } else if (const auto* bind = std::get_if<BindCohort>(&request.owner)) {
        if (!host_sized || host_sized->kind != HostSizedKind::Close
            || !cohort_exists(bind->cohort)) {
            return RequestRejectReason::InvalidOwner;
        }
    } else {
        return RequestRejectReason::InvalidOwner;
    }

    if (owner_opened) {
        const bool wait_reduce = std::holds_alternative<WaitForApplied>(request.owner)
                && as_reduce(request.intent);
        if (!wait_reduce) return RequestRejectReason::InvalidQuantityBasis;
    }

    if (market_only && !std::holds_alternative<NoGroup>(request.group)) {
        return RequestRejectReason::InvalidGroup;
    }
    if (reverse_to && !std::holds_alternative<NoGroup>(request.group)) {
        return RequestRejectReason::InvalidGroup;
    }
    if (const auto* member = std::get_if<Member>(&request.group)) {
        if (member->group == 0) return RequestRejectReason::InvalidGroup;
        if (member->effect != GroupEffect::Cancel && member->effect != GroupEffect::Reduce) {
            return RequestRejectReason::InvalidGroup;
        }
    }
    return std::nullopt;
}

std::optional<RequestRejectReason> WorkingRequestCore::resolve_tick_spellings(
        Request& request, const CommandContext& context) {
    auto* trail = std::get_if<Trail>(&request.trigger);
    auto* anchor = std::get_if<FromOwnerFill>(&request.anchor);
    const bool trail_ticks = trail != nullptr && trail->ticks.has_value();
    const bool anchor_ticks = anchor != nullptr && anchor->ticks;
    if (!trail_ticks && !anchor_ticks) return std::nullopt;
    const double tick = context.price_tick ? *context.price_tick : 0.0;
    if (!finite_positive(tick)) return RequestRejectReason::InvalidTrigger;
    double trail_offset = 0.0;
    double anchor_offset = 0.0;
    if (trail_ticks) {
        // A part of a tick counts, as in an offset written as a price.
        trail_offset = trail->ticks->ticks * tick;
        if (!finite_non_negative(trail_offset)) return RequestRejectReason::InvalidTrigger;
    }
    if (anchor_ticks) {
        anchor_offset = anchor->offset * tick;
        if (!std::isfinite(anchor_offset)) return RequestRejectReason::InvalidTrigger;
    }
    // Every check is done: nothing below can leave a half-resolved request.
    if (trail_ticks) {
        trail->offset = trail_offset;
        trail->ticks.reset();
    }
    if (anchor_ticks) {
        anchor->offset = anchor_offset;
        anchor->ticks = false;
    }
    return std::nullopt;
}

namespace {
// Whether a request starts as an unbound book close (begin_live's Independent
// branch): the only authority a carried binding can be given to. A
// keep_binding replace of any other request carries nothing.
bool starts_unbound_close(const Request& request) noexcept {
    return std::holds_alternative<Independent>(request.owner) && native_matching::closes_only(request.intent);
}

// The binding a keep_binding replace (ReplaceOptions::keep_binding) carries to a
// successor that starts unbound, the only authority a book binding can later be
// given to: the predecessor's book binding, or the one it still carries itself
// while it is unbound. Nothing otherwise.
std::optional<PositionNonflat> carried_binding(const LiveRequest& predecessor) noexcept {
    if (const auto* close = std::get_if<BookClose>(&predecessor.authority)) {
        return PositionNonflat{close->cycle, close->side};
    }
    if (std::holds_alternative<UnboundBookClose>(predecessor.authority)) {
        return predecessor.definition->kept_binding;
    }
    return std::nullopt;
}

// Whether an unbound close whose definition carries a binding
// (ReplaceOptions::keep_binding) is evaluated against a book that still has
// that cycle and side. Such a close binds with no event: to the BookClose a
// CloseBoundEvent would install -- this cycle and side, this cursor, and the
// ordinal that event would take, which the bind takes and leaves unrecorded
// (kept_book_close) -- so the book, every later ordinal and a same-point
// continuation read exactly as after the event.
bool binds_kept(const LiveRequest& live, const PositionNonflat& book) noexcept {
    const auto& kept = live.definition->kept_binding;
    return kept && kept->cycle == book.cycle && kept->side == book.side;
}

BookClose kept_book_close(const PositionNonflat& book, const MatchCursor& at,
                          const RunIdentity& run, uint64_t ordinal) {
    return BookClose{book.cycle, book.side, EventId{run, ordinal}, at};
}

// Who an order is stands beside what it asks for. The words there were another one's, so all of
// it is written. This is an order that replaces none:
[[gnu::always_inline]] inline void name_first(
        RequestDefinition& next, RequestHandle issued, Birth birth, RequestOrigin origin) noexcept {
    next.handle = std::move(issued);
    next.birth = birth;
    next.predecessor.reset();
    next.origin = origin;
    next.root.reset();
    next.priority = 0;
    next.kept_binding.reset();
}
// And this is one that takes the place of a living order. If it keeps the handle, it stands in
// the queue under a number no handle is issued for. Any other is a request of its own, and a
// cohort names the chain it belongs to by the chain's first handle.
[[gnu::always_inline]] inline void name_successor(
        RequestDefinition& next, const LiveRequest& before, RequestHandle issued, Birth birth,
        ReplaceOptions options) {
    const RequestDefinition& old = *before.definition;
    next.birth = birth;
    next.origin = RequestOrigin::Host;
    if (options.keep_handle) {
        next.handle = old.handle;
        next.predecessor = old.predecessor;
        next.root = old.root;
        next.priority = issued.incarnation;
    } else {
        next.root = old.root ? *old.root : old.handle;
        next.predecessor = old.handle;
        next.handle = std::move(issued);
        next.priority = 0;
    }
    if (options.keep_binding && starts_unbound_close(next.request))
        next.kept_binding = carried_binding(before);
    else
        next.kept_binding.reset();
}

// The ride of a trigger that a replace retains. A successor has armed nothing of its own,
// which is what its ordinal of the arming says; one that kept the handle is the same request.
void retain_ride(LiveRequest& live, const TriggerState& ridden, bool same_request) noexcept {
    live.trigger_state = ridden;
    if (same_request) return;
    if (auto* track = std::get_if<TrailTrack>(&live.trigger_state)) track->activation_ordinal = 0;
    if (auto* active = std::get_if<TrailActive>(&live.trigger_state)) active->activation_ordinal = 0;
}

// The lots a close of several names. Reading them can fail, so they are asked for before
// anything is written.
OpeningsClose lots_of(const BindOpenings& group, const CommandContext& context, const EventId& accepted) {
    OpeningObservation first;
    if (context.external_openings) {
        if (context.external_openings->observation_at(0, first) != ReadStatus::ok)
            throw detail::ScratchIoError(EIO, "native opening observation");
    } else {
        first = context.openings.front();
    }
    const auto& nonflat = std::get<PositionNonflat>(first.current_position);
    return OpeningsClose{group.openings, group.cycle, nonflat.side,
                         EnrollmentFromCommand{accepted}, group.external_openings};
}

// They stand here until the order has its row. Any other order has none: for it no more is
// written than that, while an empty std::optional would be cleared whole.
class SeveralLots {
    union {
        OpeningsClose lots_;
    };
    bool any_;
public:
    SeveralLots(const Request& request, const CommandContext& context, const EventId& accepted) {
        const auto* group = std::get_if<BindOpenings>(&request.owner);
        if (group) ::new (static_cast<void*>(&lots_)) OpeningsClose(lots_of(*group, context, accepted));
        any_ = group != nullptr;
    }
    SeveralLots(const SeveralLots&) = delete;
    SeveralLots& operator=(const SeveralLots&) = delete;
    ~SeveralLots() {
        if (any_) lots_.~OpeningsClose();
    }
    OpeningsClose* get() noexcept { return any_ ? &lots_ : nullptr; }
};

// Ends a value whose place is written next. Of all that an order can trade against, only lots
// of its own have something to give back, so nothing else needs a call.
template <class T>
[[gnu::always_inline]] inline void end_at(T& place) noexcept { std::destroy_at(&place); }
template <class... Kinds>
constexpr bool only_lots_give_back(const std::variant<Kinds...>*) noexcept {
    return ((std::is_same_v<Kinds, OpeningsClose> || std::is_trivially_destructible_v<Kinds>) && ...);
}
[[gnu::always_inline]] inline void end_at(Authority& place) noexcept {
    static_assert(only_lots_give_back(static_cast<const Authority*>(nullptr)));
    if (std::holds_alternative<OpeningsClose>(place)) std::destroy_at(&place);
}

// Makes a value where it stays. Put together elsewhere and then copied whole, it would wait
// for its own parts.
template <class T, class Make>
[[gnu::always_inline]] inline void make_at(T& place, const Make& make) noexcept {
    end_at(place);
    ::new (static_cast<void*>(&place)) T(make());
}

// A request that has just been accepted begins with what its own words and the measurements of
// its call say. What is left of it to trade:
[[gnu::always_inline]] inline Remaining first_remaining(const Request& request) noexcept {
    const auto cut = [](const Reduce& reduce) -> Remaining {
        if (fraction_size(reduce)) return RemainingDeferred{};
        return RemainingUnits{explicit_size(reduce)->units};
    };
    if (std::holds_alternative<Independent>(request.owner)) {
        if (const auto* transact = as_transact(request.intent))
            return RemainingUnits{std::abs(transact->signed_units),
                transact->signed_units < 0.0 ? -transact->roundoff : transact->roundoff};
        if (const auto* reverse_to = as_reverse_to(request.intent))
            return RemainingUnits{std::abs(reverse_to->signed_units)};
        // Units frozen at the call wait in sizing_units. The host answers
        // at the fill whenever they were worked out.
        if (as_host_sized(request.intent) || as_sized(request.intent)) return RemainingDeferred{};
        if (const auto* reduce = as_reduce(request.intent)) return cut(*reduce);
        return RemainingFlattenAll{};
    }
    if (std::holds_alternative<WaitForApplied>(request.owner)) {
        if (const auto* reduce = as_reduce(request.intent)) {
            if (is_owner_opened(*reduce)) return RemainingUnbound{};
            return cut(*reduce);
        }
        if (const auto* transact = as_transact(request.intent))
            return RemainingUnits{std::abs(transact->signed_units)};
        // Validated as a Book-scoped close: deferred to the host's terms
        // exactly like an Independent HostSized close.
        if (as_host_sized(request.intent)) return RemainingDeferred{};
        return RemainingFlattenAll{};
    }
    if (std::holds_alternative<BindCohort>(request.owner)) return NoTarget{};
    if (const auto* sized = as_host_sized(request.intent)) {
        if (sized->kind == HostSizedKind::Close) return RemainingDeferred{};
        return RemainingUnbound{};
    }
    if (const auto* reduce = as_reduce(request.intent)) return cut(*reduce);
    return RemainingFlattenAll{};
}

// What it may trade against. One that waits for no other and names no lot has the book:
Authority authority_on_book(const OrderIntent& intent) noexcept {
    if (native_matching::closes_only(intent)) return UnboundBookClose{};
    return BookTransaction{};
}
// Any other has what it waits for or names:
[[gnu::always_inline]] inline Authority first_authority(
        const Request& request, const CommandContext& context, const EventId& accepted,
        OpeningsClose* lots) noexcept {
    if (std::holds_alternative<Independent>(request.owner)) return authority_on_book(request.intent);
    if (const auto* wait = std::get_if<WaitForApplied>(&request.owner)) return Wait{wait->parent};
    if (const auto* cohort = std::get_if<BindCohort>(&request.owner)) return CohortClose{cohort->cohort};
    if (const auto* bind = std::get_if<BindOpening>(&request.owner)) {
        const auto& nonflat = std::get<PositionNonflat>(context.opening->current_position);
        return OpeningClose{bind->opening, bind->cycle, nonflat.side, EnrollmentFromCommand{accepted}};
    }
    return std::move(*lots);
}

// And the size worked out at its call, with the price it was worked out at. The number alone
// is handed on: an optional made in two halves waits for both when it is copied whole.
std::optional<double> first_units(const Request& request, const CommandContext& context) noexcept {
    const auto* sized = as_sized(request.intent);
    if (!sized || sized->time != SizeTime::AtAcceptance || !context.sizing_units) return {};
    return *context.sizing_units;
}
std::optional<double> first_price(const Request& request, const CommandContext& context) noexcept {
    const auto* sized = as_sized(request.intent);
    if (!sized || sized->price == SizePrice::Resolved || !context.sizing_price) return {};
    return *context.sizing_price;
}

// For an empty constant between its braces the compiler clears the whole row first.
PendingAdjustments first_pending() noexcept { return PendingNone{}; }
TriggerState first_state() noexcept { return MarketReady{}; }
std::optional<double> no_size() noexcept { return {}; }

// Its row, made of all this where it stays.
LiveRequest first_row(DefinitionRef&& definition, const CommandContext& context,
                      const EventId& accepted, OpeningsClose* lots) noexcept {
    const RequestDefinition& words = *definition;
    const Request& request = words.request;
    return LiveRequest{std::move(definition), first_remaining(request),
                       first_authority(request, context, accepted, lots),
                       trigger_state_from(request.trigger), first_pending(),
                       first_units(request, context), context.sizing_scope,
                       first_price(request, context), context.asked_units,
                       native_matching::order_traits(words)};
}

// The same in the row of its predecessor. First what trading can have changed there:
[[gnu::always_inline]] inline void begin_row(LiveRequest& live, double asked_units) noexcept {
    const Request& request = live.request();
    make_at(live.remaining, [&]() __attribute__((always_inline)) { return first_remaining(request); });
    make_at(live.trigger_state, [&]() __attribute__((always_inline)) { return trigger_state_from(request.trigger); });
    live.pending = PendingNone{};
    live.asked_units = asked_units;
}
// Then what another order has of its own, with the measurements of its own call.
void begin_live(LiveRequest& live, const CommandContext& context, const EventId& accepted,
                OpeningsClose* lots) noexcept {
    const Request& request = live.request();
    begin_row(live, context.asked_units);
    make_at(live.authority, [&] { return first_authority(request, context, accepted, lots); });
    live.traits = native_matching::order_traits(*live.definition);
    live.sizing_units = first_units(request, context);
    live.sizing_scope = context.sizing_scope;
    live.sizing_price = first_price(request, context);
}

// The row of an order at market for itself (native_matching::alone_at_market): a trade, or a
// close of so many units or of everything. Its own words say all that it begins with.
LiveRequest first_row(DefinitionRef&& definition, double asked_units) noexcept {
    const OrderIntent& intent = definition->request.intent;
    const auto* flow = as_transact(intent);
    const auto* part = flow ? nullptr : native_matching::named_units(intent);
    const auto remaining = [&]() -> Remaining {
        if (flow)
            return RemainingUnits{std::abs(flow->signed_units),
                                  flow->signed_units < 0.0 ? -flow->roundoff : flow->roundoff};
        if (part) return RemainingUnits{*part};
        return RemainingFlattenAll{};
    };
    const auto authority = [&]() -> Authority {
        if (flow) return BookTransaction{};
        return UnboundBookClose{};
    };
    std::uint8_t traits = 0;
    if (!flow) traits = part ? order_trait::closes | order_trait::names_cut : order_trait::closes;
    return LiveRequest{std::move(definition), remaining(), authority(), first_state(),
                       first_pending(), no_size(), no_size(), no_size(), asked_units, traits};
}

#ifndef NDEBUG
// Does the general way make the same row of this one's definition?
bool begins_alike(const LiveRequest& row) {
    CommandContext context;
    context.asked_units = row.asked_units;
    const LiveRequest other = first_row(DefinitionRef(row.definition), context, {}, nullptr);
    const auto* left = std::get_if<RemainingUnits>(&row.remaining);
    const auto* units = std::get_if<RemainingUnits>(&other.remaining);
    return row.remaining.index() == other.remaining.index()
        && (!left || (left->q == units->q && left->roundoff == units->roundoff))
        && row.authority.index() == other.authority.index()
        && row.trigger_state.index() == other.trigger_state.index()
        && row.pending.index() == other.pending.index()
        && row.sizing_units == other.sizing_units && row.sizing_scope == other.sizing_scope
        && row.sizing_price == other.sizing_price && row.traits == other.traits;
}
#endif
}  // namespace

// A close trades against the position that it is bound to. Before that, and on a roster,
// only the order machine can tell its side.
std::optional<Side> WorkingRequestCore::known_side(const LiveRequest& live) noexcept {
    if (const auto side = declared_side(live.request().intent)) return side;
    const auto against = [](Side held) { return held == Side::Short ? Side::Long : Side::Short; };
    if (const auto* close = std::get_if<BookClose>(&live.authority)) return against(close->side);
    if (const auto* close = std::get_if<OpeningClose>(&live.authority)) return against(close->side);
    if (const auto* close = std::get_if<OpeningsClose>(&live.authority)) return against(close->side);
    return std::nullopt;
}

static void require_command_surface(CommandSurface surface) {
    if (surface != CommandSurface::General && surface != CommandSurface::MarketOnly)
        refuse_argument("invalid native command surface");
}

static void require_request_origin(RequestOrigin origin) {
    if (origin != RequestOrigin::Host && origin != RequestOrigin::KernelLiquidation
        && origin != RequestOrigin::KernelRisk)
        refuse_argument("invalid native request origin");
}

CommandInstalled<SubmitResult> WorkingRequestCore::apply_submit(
        const Request& request, const CommandContext& context,
        uint64_t& next_order_incarnation, uint64_t& next_timeline_ordinal,
        RequestOrigin origin) {
    require_identity(identity_);
    require_distinct_counters(next_order_incarnation, next_timeline_ordinal);
    require_command_surface(context.surface);
    require_request_origin(origin);
    begin_direct();
    auto definition = journal_->define(next_order_incarnation, request);
    RequestDefinition& words = *definition;
    Request& staged = words.request;
    ++journal_->work.checked;
    auto reason = validate_request(staged, context, nullptr);
    if (!reason) reason = resolve_tick_spellings(staged, context);
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    if (reason) return refuse_submit(staged, request, context, ordinal, *reason);
    // Only a close of several lots has a list to put in order.
    const bool several = std::holds_alternative<BindOpenings>(staged.owner);
    if (several) canonicalize_owner(staged, identity_, scratch_directory());
    const uint64_t incarnation = usable_incarnation(next_order_incarnation);
    const EventId accepted{identity_, ordinal};
    name_first(words, RequestHandle{identity_, incarnation},
               Birth{ordinal, context.decision_time_ms}, origin);
    SeveralLots lots(staged, context, accepted);
    const EventRange events = accept(std::move(definition), context.surface, [&](DefinitionRef&& own) {
        return first_row(std::move(own), context, accepted, lots.get());
    });
    return CommandInstalled<SubmitResult>{
            SubmitResult{SubmitStatus::Accepted, ordinal, words.handle, std::nullopt}, events};
}

uint64_t WorkingRequestCore::apply_alone(
        const Request& request, double units, double asked_units, CommandSurface surface,
        int64_t decision_time_ms, uint64_t& next_order_incarnation,
        uint64_t& next_timeline_ordinal) {
    assert(native_matching::alone_at_market(request));
    require_distinct_counters(next_order_incarnation, next_timeline_ordinal);
    begin_direct();
    NewDefinition definition = journal_->define_alone(next_order_incarnation, request, units);
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    name_first(*definition, RequestHandle{identity_, usable_incarnation(next_order_incarnation)},
               Birth{ordinal, decision_time_ms}, RequestOrigin::Host);
    accept(std::move(definition), surface, [&](DefinitionRef&& own) {
        return first_row(std::move(own), asked_units);
    });
    assert(begins_alike(live_.back()));
    return ordinal;
}

// It stands in its callers, so nothing is handed over and taken back on the way.
template <class Row>
[[gnu::always_inline]] inline EventRange WorkingRequestCore::accept(
        NewDefinition&& definition, CommandSurface surface, const Row& row) {
    const RequestDefinition& words = *definition;
    const uint64_t incarnation = words.handle.incarnation, ordinal = words.birth.acceptance_ordinal;
    seal_direct(1, true, false, incarnation);
    const std::size_t first = history_end();
    if (journal_->takes_notes(1)) {
        append_note(kind_of<AcceptedEvent>(), ordinal, incarnation, {}, surface);
    } else {
        write_accepted(definition, ordinal, surface);
    }
    // index_committed() for an order that replaces none.
    assert(!words.root);
    end_successor_turn(note_issued(incarnation));
    live_.push_back(incarnation, incarnation, [&] { return row(std::move(definition)); });
    last_incarnation_ = incarnation;
    return finish_direct(first);
}

// The event where a note won't do, because somebody reads it.
[[gnu::noinline]] void WorkingRequestCore::write_accepted(
        const NewDefinition& definition, uint64_t ordinal, CommandSurface surface) {
    append_made<AcceptedEvent>(ordinal, [&] { return AcceptedEvent{ordinal, definition, surface}; });
}

// The call leaves everything as it was. Only its refusal goes into the journal.
[[gnu::cold, gnu::noinline]] CommandInstalled<SubmitResult> WorkingRequestCore::refuse_submit(
        Request& staged, const Request& request, const CommandContext& context,
        uint64_t ordinal, RequestRejectReason reason) {
    snapshot_refused_openings(staged, request);
    RejectedEvent rejected;
    rejected.ordinal = ordinal;
    rejected.request = std::move(staged);
    rejected.reason = reason;
    rejected.surface = context.surface;
    rejected.decision_bar_index = context.decision_bar_index;
    rejected.decision_time_ms =
            context.decision_event_time_ms.value_or(context.decision_time_ms);
    seal_direct(1, false, false);
    const std::size_t first = history_end();
    append_direct(std::move(rejected), false);
    return CommandInstalled<SubmitResult>{
            SubmitResult{SubmitStatus::Rejected, ordinal, std::nullopt, reason},
            finish_direct(first)};
}

CommandInstalled<ReplaceResult> WorkingRequestCore::apply_replace(
        const RequestHandle& target, const Request& request, const CommandContext& context,
        uint64_t& next_order_incarnation, uint64_t& next_timeline_ordinal,
        ReplaceOptions options, const std::optional<TriggerState>& retained) {
    require_identity(identity_);
    require_distinct_counters(next_order_incarnation, next_timeline_ordinal);
    require_command_surface(context.surface);
    RequestHandle staged_target = target;
    std::size_t live_index = 0;
    const TargetKind kind = working_target(staged_target, &live_index);
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    begin_direct();
    auto definition = journal_->define(
            kind == TargetKind::Live ? first_number(*live_[live_index].definition)
                                     : next_order_incarnation, request);
    Request& staged = definition->request;
    if (kind != TargetKind::Live) {
        const ReplaceStatus status = kind == TargetKind::InvalidHandle
                ? ReplaceStatus::InvalidHandle
                : ReplaceStatus::NotWorking;
        // The refused request's openings are copied before the seal; both
        // events are then built by moves alone, so the seal may come first.
        snapshot_refused_openings(staged, request);
        seal_direct(1, false, false);
        const std::size_t first = history_end();
        if (kind == TargetKind::InvalidHandle) {
            append_direct(InvalidHandleEvent{ordinal, std::move(staged_target), std::move(staged),
                                             context.surface},
                          false);
        } else {
            append_direct(NotWorkingEvent{ordinal, std::move(staged_target), std::move(staged),
                                          context.surface},
                          false);
        }
        return CommandInstalled<ReplaceResult>{
                ReplaceResult{status, ordinal, std::nullopt, std::nullopt}, finish_direct(first)};
    }
    ++journal_->work.checked;
    auto reason = validate_request(staged, context, live_[live_index].definition.get());
    if (!reason) reason = resolve_tick_spellings(staged, context);
    // A retained trigger state only describes the trigger alternative it came
    // from, and a retained trail best must still produce a representable
    // level for the successor's offset on either side.
    if (!reason && options.retain_trigger_state) {
        const LiveRequest& predecessor = live_[live_index];
        if (predecessor.request().trigger.index() != staged.trigger.index()) {
            reason = RequestRejectReason::InvalidTrigger;
        } else {
            const TriggerState& state = retained ? *retained : predecessor.trigger_state;
            std::optional<double> best;
            if (const auto* track = std::get_if<TrailTrack>(&state)) {
                best = track->best;
            } else if (const auto* active = std::get_if<TrailActive>(&state)) {
                best = active->best_at_trigger;
            }
            const auto* trail = std::get_if<Trail>(&staged.trigger);
            if (best && (!trail || !trail_level_ok(*best, trail->offset, true, nullptr)
                         || !trail_level_ok(*best, trail->offset, false, nullptr))) {
                reason = RequestRejectReason::InvalidTrigger;
            }
        }
    }
    if (reason) {
        snapshot_refused_openings(staged, request);
        return refuse_replace(live_index, std::move(staged), context, ordinal, *reason);
    }
    canonicalize_owner(staged, identity_, scratch_directory());
    const EventId accepted{identity_, ordinal};
    SeveralLots lots(staged, context, accepted);
    const EventRange events = succeed(live_[live_index], live_index, std::move(definition),
                                      context.surface, context.decision_time_ms, ordinal,
                                      next_order_incarnation, options, [&](LiveRequest& live) {
        const TriggerState ridden = retained ? *retained : live.trigger_state;
        begin_live(live, context, accepted, lots.get());
        if (options.retain_trigger_state) retain_ride(live, ridden, options.keep_handle);
    });
    return CommandInstalled<ReplaceResult>{
            ReplaceResult{ReplaceStatus::Replaced, ordinal, live_.back().handle(), std::nullopt}, events};
}

// The order works on as it is. Only the refusal goes into the journal.
[[gnu::cold, gnu::noinline]] CommandInstalled<ReplaceResult> WorkingRequestCore::refuse_replace(
        std::size_t live_index, Request&& attempted, const CommandContext& context,
        uint64_t ordinal, RequestRejectReason reason) {
    ReplaceRejectedEvent rejected;
    rejected.ordinal = ordinal;
    rejected.live_definition = live_[live_index].definition;
    rejected.attempted = std::move(attempted);
    rejected.reason = reason;
    rejected.surface = context.surface;
    rejected.decision_bar_index = context.decision_bar_index;
    rejected.decision_time_ms =
            context.decision_event_time_ms.value_or(context.decision_time_ms);
    seal_direct(1, false, false);
    const std::size_t first = history_end();
    append_direct(std::move(rejected), false);
    return CommandInstalled<ReplaceResult>{
            ReplaceResult{ReplaceStatus::ReplaceRejected, ordinal, std::nullopt, reason},
            finish_direct(first)};
}

// An order for itself: a close of everything or of so many units, or a trade in units of its
// own. No other order and no lot has a say in whether it's a good one.
static bool stands_alone(const Request& request) noexcept {
    return (as_flatten(request.intent) || native_matching::named_units(request.intent))
        && std::holds_alternative<Independent>(request.owner)
        && std::holds_alternative<Absolute>(request.anchor);
}

// Do two such orders differ in nothing the queue knows but the price? Labels and the
// numbers for the report are the journal's alone.
static bool differ_in_price(const Request& a, const Request& b) noexcept {
    if (a.trigger.index() != b.trigger.index() || a.intent.index() != b.intent.index()
        || a.group.index() != b.group.index() || a.batch != b.batch
        || a.fill_priority.open != b.fill_priority.open
        || a.fill_priority.path != b.fill_priority.path) return false;
    const auto* limit = std::get_if<Limit>(&a.trigger);
    const auto* other = std::get_if<Limit>(&b.trigger);
    if (limit && (limit->fill_through != other->fill_through
                  || limit->ignore_penetration != other->ignore_penetration)) return false;
    const auto* member = a.group_member();
    const auto* peer = b.group_member();
    return !member || (member->group == peer->group && member->cohort == peer->cohort
                       && member->effect == peer->effect);
}

LiveRequest* WorkingRequestCore::same_but_price(
        const RequestHandle& target, const Request& request, const ReplaceOptions& options,
        std::size_t& live_index) {
    const double* price = own_price(request.trigger);
    if (!price || !std::isfinite(*price) || !stands_alone(request)
        || options.retain_trigger_state) return nullptr;
    assert(!due(target));
    if (classify(target, &live_index) != TargetKind::Live) return nullptr;
    LiveRequest& order = live_[live_index];
    const Request& before = order.request();
    return stands_alone(before) && differ_in_price(request, before) ? &order : nullptr;
}

uint64_t WorkingRequestCore::apply_reprice(
        LiveRequest& order, std::size_t live_index, const Request& request,
        int64_t decision_time_ms, double asked_units, uint64_t& next_order_incarnation,
        uint64_t& next_timeline_ordinal, const ReplaceOptions& options) {
    require_distinct_counters(next_order_incarnation, next_timeline_ordinal);
    const RequestDefinition& before = *order.definition;
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    begin_direct();
    // Mostly the order keeps its definition, and the call is written over it. One that somebody
    // needs as it is stays until its successor stands, which has the units as they were counted.
    const Request* const over = journal_->writes_over(before, request, options) ? &request : nullptr;
    NewDefinition definition;
    if (!over) {
        definition = journal_->define_again(before, next_order_incarnation, request);
        if (const double* units = native_matching::named_units(before.request.intent))
            *native_matching::named_units(definition->request.intent) = *units;
    }
    succeed(order, live_index, std::move(definition), CommandSurface::General, decision_time_ms,
            ordinal, next_order_incarnation, options, [&](LiveRequest& live) {
        // At another price it is the same kind of order, so its traits stand. Only an order for
        // money or for a share of the position has measurements. The lots it had met are gone.
        assert(live.traits == native_matching::order_traits(*live.definition));
        assert(!live.sizing_scope && !live.sizing_units && !live.sizing_price);
        make_at(live.authority, [&] { return authority_on_book(live.request().intent); });
        begin_row(live, asked_units);
    }, over);
    return ordinal;
}

// It stands in its callers, so nothing is handed over and taken back on the way.
template <class Begin>
[[gnu::always_inline]] inline EventRange WorkingRequestCore::succeed(
        LiveRequest& live, std::size_t live_index, NewDefinition&& definition,
        CommandSurface surface, int64_t decision_time_ms, uint64_t ordinal,
        uint64_t& next_order_incarnation, const ReplaceOptions& options, const Begin& begin,
        const Request* over) {
    assert(&live == &live_[live_index] && definition.use_count() == (over ? 0 : 1));
    const uint64_t incarnation = usable_incarnation(next_order_incarnation);
    const uint64_t replaced = live.handle().incarnation;
    const Birth birth{ordinal, decision_time_ms};
    if (!over) {
        name_successor(*definition, live, RequestHandle{identity_, incarnation}, birth, options);
        if (journal_->noted && !journal_->takes_notes(1)) make_events(); // that can fail
    }
    seal_direct(1, false, false, options.keep_handle ? 0 : incarnation);
    const std::size_t first = history_end();
    if (over) {
        // Nobody else has this definition, and no definition of a run is a constant.
        journal_->write_over(const_cast<RequestDefinition&>(*live.definition), *over, incarnation, birth);
        append_note(kind_of<ReplacedEvent>(), ordinal, incarnation, {}, surface);
    } else {
        append_replaced(live, definition, ordinal, surface);
        live.definition = std::move(definition);
    }
    if (!options.keep_handle) index_committed(*live.definition);
    // The successor is written over its predecessor, and a number later than any
    // other moves it to the back of the queue.
    note_chain_loss(live);
    begin(live);
    live_.to_back(live_index, replaced);
    last_incarnation_ = incarnation;
    return finish_direct(first);
}

// What an order has seen of its old price counts no more.
[[gnu::always_inline]] static inline void begin_price(LiveRequest& live) noexcept {
    make_at(live.trigger_state, [&] { return trigger_state_from(live.request().trigger); });
}

uint64_t WorkingRequestCore::move_price(
        const RequestHandle& target, TargetKind& kind, std::size_t& live_index, double price,
        int64_t decision_time_ms, uint64_t& next_order_incarnation, uint64_t& next_timeline_ordinal) {
    assert(!due(target));
    kind = classify(target, &live_index);
    if (kind != TargetKind::Live || !std::isfinite(price)) return 0;
    LiveRequest& order = live_[live_index];
    auto& words = const_cast<RequestDefinition&>(*order.definition); // no definition of a run is a constant
    if (!own_price(words.request.trigger) || !std::holds_alternative<Absolute>(words.request.anchor)
        || !journal_->prices_over(words, starts_unbound_close(words.request) ? carried_binding(order)
                                                                             : std::nullopt)) return 0;
    require_distinct_counters(next_order_incarnation, next_timeline_ordinal);
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    const uint64_t number = usable_incarnation(next_order_incarnation);
    const uint64_t handle = words.handle.incarnation;
    begin_direct();
    seal_direct(1, false, false);
    journal_->write_price(words, price, number, Birth{ordinal, decision_time_ms});
    append_note(kind_of<ReplacedEvent>(), ordinal, handle, {}, CommandSurface::General);
    note_chain_loss(order);
    begin_price(order);
    live_.to_back(live_index, handle);
    last_incarnation_ = number;
    finish_direct(0);
    return ordinal;
}

CommandInstalled<ReplaceResult> WorkingRequestCore::apply_price(
        TargetKind kind, std::size_t live_index, const RequestHandle& target, double price,
        const CommandContext& context, uint64_t& next_order_incarnation,
        uint64_t& next_timeline_ordinal) {
    require_identity(identity_);
    require_distinct_counters(next_order_incarnation, next_timeline_ordinal);
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    begin_direct();
    if (kind != TargetKind::Live) {
        const ReplaceStatus status = kind == TargetKind::InvalidHandle
                ? ReplaceStatus::InvalidHandle
                : ReplaceStatus::NotWorking;
        return CommandInstalled<ReplaceResult>{
                ReplaceResult{status, ordinal, std::nullopt, std::nullopt},
                refuse_target(kind, RequestHandle(target), ordinal)};
    }
    const RequestDefinition& before = *live_[live_index].definition;
    auto definition = journal_->define(first_number(before), before.request);
    double* const own = own_price(definition->request.trigger);
    if (own) *own = price;
    // A level that hangs on another order's fill has no price before that fill.
    if (!own || !std::isfinite(price) || !std::holds_alternative<Absolute>(before.request.anchor))
        return refuse_replace(live_index, std::move(definition->request), context, ordinal,
                              RequestRejectReason::InvalidTrigger);
    ReplaceOptions options;
    options.keep_handle = options.keep_binding = true;
    const EventRange events = succeed(live_[live_index], live_index, std::move(definition),
                                      context.surface, context.decision_time_ms, ordinal,
                                      next_order_incarnation, options,
                                      [](LiveRequest& live) { begin_price(live); });
    return CommandInstalled<ReplaceResult>{
            ReplaceResult{ReplaceStatus::Replaced, ordinal, live_.back().handle(), std::nullopt}, events};
}

// The event of a call that names no request of its own and has met no working order.
EventRange WorkingRequestCore::refuse_target(TargetKind kind, RequestHandle&& target, uint64_t ordinal) {
    seal_direct(1, false, false);
    const std::size_t first = history_end();
    if (kind == TargetKind::InvalidHandle) {
        append_direct(InvalidHandleEvent{ordinal, std::move(target), std::nullopt}, false);
    } else {
        append_direct(NotWorkingEvent{ordinal, std::move(target), std::nullopt}, false);
    }
    return finish_direct(first);
}

CommandInstalled<CancelResult> WorkingRequestCore::apply_cancel(
        const RequestHandle& target, uint64_t& next_timeline_ordinal, CancelReason reason,
        int64_t decision_time_ms, int decision_bar_index) {
    require_identity(identity_);
    RequestHandle staged_target = target;
    std::size_t live_index = 0;
    const TargetKind kind = working_target(staged_target, &live_index);
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    begin_direct();
    if (kind != TargetKind::Live) {
        const CancelStatus status = kind == TargetKind::InvalidHandle
                ? CancelStatus::InvalidHandle
                : CancelStatus::NotWorking;
        return CommandInstalled<CancelResult>{
                CancelResult{status, ordinal},
                refuse_target(kind, std::move(staged_target), ordinal)};
    }
    LiveRequest& live = live_[live_index];
    const uint64_t number = live.handle().incarnation;
    seal_direct(1, false, false);
    const std::size_t first = history_end();
    // The event is made where it stays, of what the order had. Only a bound codec can still
    // refuse it, so there the order keeps its own.
    append_made<CancelledEvent>(ordinal, [&] {
        const EventId cause{identity_, ordinal};
        return journal_->codec
                ? make_cancelled(ordinal, live, reason, cause, decision_time_ms, decision_bar_index)
                : make_cancelled(ordinal, std::move(live), reason, cause, decision_time_ms, decision_bar_index);
    });
    erase_live(live_index, number);
    return CommandInstalled<CancelResult>{CancelResult{CancelStatus::Cancelled, ordinal}, finish_direct(first)};
}

SubmitResult WorkingRequestCore::submit(const Request& request,
                                        int64_t decision_time_ms,
                                        uint64_t& next_order_incarnation,
                                        uint64_t& next_timeline_ordinal,
                                        std::optional<double> quantity_grid) {
    auto done = apply_submit(request, CommandContext{decision_time_ms, quantity_grid,
                                                     std::nullopt, CommandSurface::General, {}},
                             next_order_incarnation, next_timeline_ordinal);
    ++next_timeline_ordinal;
    if (done.result.status == SubmitStatus::Accepted) ++next_order_incarnation;
    return std::move(done.result);
}

ReplaceResult WorkingRequestCore::replace(const RequestHandle& target,
                                          const Request& request,
                                          int64_t decision_time_ms,
                                          uint64_t& next_order_incarnation,
                                          uint64_t& next_timeline_ordinal,
                                          std::optional<double> quantity_grid,
                                          ReplaceOptions options) {
    auto done = apply_replace(target, request,
                              CommandContext{decision_time_ms, quantity_grid, std::nullopt,
                                             CommandSurface::General, {}},
                              next_order_incarnation, next_timeline_ordinal, options);
    ++next_timeline_ordinal;
    if (done.result.status == ReplaceStatus::Replaced) ++next_order_incarnation;
    return std::move(done.result);
}

CancelResult WorkingRequestCore::cancel(const RequestHandle& target,
                                        uint64_t& next_timeline_ordinal) {
    auto done = apply_cancel(target, next_timeline_ordinal);
    ++next_timeline_ordinal;
    return std::move(done.result);
}

// `left` says what is left of units that are known. It stands in its callers, so that the
// answer is made where it stays: a copy waits for the words just written.
template <class Left>
[[gnu::always_inline]] static inline Allowance allowance_at(
        const Remaining& remaining, uint64_t point, const Left& left) noexcept {
    if (const auto* units = std::get_if<RemainingUnits>(&remaining))
        return AllowanceUnits{point, units->q, left(units->q)};
    if (std::holds_alternative<RemainingFlattenAll>(remaining)) return AllowanceAllScope{point};
    if (std::holds_alternative<RemainingUnbound>(remaining)) return AllowanceUnset{};
    return AllowanceDeferred{point}; // its size comes with its lots, or at its turn
}

Allowance WorkingRequestCore::evaluated_allowance(const LiveRequest& live,
                                                  uint64_t point) noexcept {
    return allowance_at(live.remaining, point, [](double units) { return units; });
}

// A working order where it stands in the book, to be changed. A spilled one comes
// back to the book first.
LiveRequest* WorkingRequestCore::change_live(const RequestHandle& target) {
    std::size_t live_index = 0;
    return classify(target, &live_index) == TargetKind::Live ? &live_[live_index] : nullptr;
}

LiveRequest* WorkingRequestCore::change_copied(HeldRow& row) {
    LiveRequest* const live = change_live(row->handle());
    if (live) row = unowned_live(*live);
    return live;
}

Preparation<Installed> WorkingRequestCore::apply_book_binding(
        const RequestHandle& target, const EvaluationContext& context,
        const PositionIdentity& position, uint64_t& next_timeline_ordinal) {
    LiveRequest* const live = change_live(target);
    if (!live) return NoChange{NoChangeReason::NotWorking};
    if (!std::holds_alternative<UnboundBookClose>(live->authority))
        return NoChange{NoChangeReason::NoTransition};
    return bind_close(*live, context.cursor, position, next_timeline_ordinal);
}

// Whether a close has lots, and what becomes of it without them, is the order machine's to say.
Preparation<Installed> WorkingRequestCore::bind_close(
        LiveRequest& live, const MatchCursor& at, const PositionIdentity& position,
        uint64_t next_ordinal) {
    const auto* book = std::get_if<PositionNonflat>(&position);
    if (!book || book->cycle <= 0)
        return PreparationError{CoreFailure::MissingObservation, EventId{identity_, 0}, live.handle()};
    return Installed{bind_row(live, at, *book, next_ordinal)};
}

EventRange WorkingRequestCore::bind_row(
        LiveRequest& live, const MatchCursor& at, const PositionNonflat& book,
        uint64_t next_ordinal) {
    const uint64_t ordinal = usable_ordinal(next_ordinal);
    begin_direct();
    const bool kept = binds_kept(live, book);
    seal_direct(kept ? 0 : 1, false, false);
    const std::size_t first = history_end();
    write_binding(live, at, book, ordinal, kept, !kept && journal_->notes_binding(1, book, at));
    return finish_direct(first);
}

namespace {
// What a close is bound to. The event and the row each have it made where it stays.
struct Bound {
    const PositionNonflat& book;
    const MatchCursor& at;
    const RunIdentity& run;
    uint64_t ordinal;
    operator BookClose() const noexcept { return kept_book_close(book, at, run, ordinal); }
};

// It is made in the row: a copy waits until the words it is made of have been written.
// What stood there holds nothing that would have to be given back.
[[gnu::always_inline]] inline void bind_in_place(LiveRequest& live, const Bound& bound) noexcept {
    assert(std::holds_alternative<UnboundBookClose>(live.authority));
    static_assert(std::is_trivially_destructible_v<UnboundBookClose>);
    ::new (&live.authority) Authority(std::in_place_type<BookClose>, bound);
}
}  // namespace

// This stands in its callers.
[[gnu::always_inline]] inline void WorkingRequestCore::write_binding(
        LiveRequest& live, const MatchCursor& at, const PositionNonflat& book,
        uint64_t ordinal, bool kept, bool noted) {
    const Bound bound{book, at, identity_, ordinal};
    // A carried binding the book still has binds to the BookClose the
    // CloseBoundEvent would install and takes its ordinal, unrecorded
    // (binds_kept); any other binds with the event.
    if (kept) last_ordinal_ = ordinal;
    else if (noted) append_note(kind_of<CloseBoundEvent>(), ordinal, live.handle().incarnation, {},
                                CommandSurface::General);
    else append_made<CloseBoundEvent>(ordinal, [&] {
        return CloseBoundEvent{ordinal, live.definition, book.cycle, book.side, at,
                               UnboundBookClose{}, Authority(std::in_place_type<BookClose>, bound)};
    });
    bind_in_place(live, bound);
}

std::optional<EventRange> WorkingRequestCore::bind_held(
        std::size_t count,
        const MatchCursor& at,
        const PositionIdentity& position,
        uint64_t next_ordinal) {
    const auto* book = std::get_if<PositionNonflat>(&position);
    if (!book || book->cycle <= 0
        || at.point.provenance == NativePriceProvenance::CurrentExecution) return {};
    const auto waits = [](const LiveRequest& live) {
        return std::holds_alternative<UnboundBookClose>(live.authority);
    };
    // Those that wait were sent last, so the search begins at the back of the queue. As many as
    // can stay notes are kept at hand in their order, so nobody looks for them again.
    std::array<LiveRequest*, std::tuple_size_v<decltype(JournalStore::notes)>> found;
    std::size_t index = live_.size(), events = 0;
    for (auto left = count; left;) {
        if (!index) return {};
        LiveRequest& live = live_[--index];
        if (!waits(live)) continue;
        assert(point_eligible(live, at.point.ordinal, at.point.effective_time_ms));
        events += !binds_kept(live, *book);
        if (--left < found.size()) found[left] = &live;
    }
    const std::size_t first = history_end();
    // As long as their events stay in memory they are one step of the journal. A number that is
    // no good is refused on the other way.
    if (count && !book_spill_ && next_ordinal > last_ordinal_
        && count < std::numeric_limits<uint64_t>::max() - next_ordinal
        && (journal_->has_room(events) || journal_->keeps(events))) {
        begin_direct();
        seal_direct(events, false, false);
        const bool noted = events && journal_->notes_binding(events, *book, at);
        if (noted && events == count) { // mostly: each of them is a note, and at hand
            journal_->note_closes(count, next_ordinal, [&](std::size_t i, uint64_t ordinal) noexcept {
                bind_in_place(*found[i], {*book, at, identity_, ordinal});
                return found[i]->handle().incarnation;
            });
            instance_->peaks.journal.observe(journal_->resident_count(), sizeof(std::optional<CommandEvent>));
            last_ordinal_ = next_ordinal + count - 1;
            return finish_direct(first);
        }
        for (; count; ++index) {
            LiveRequest& live = live_[index];
            if (!waits(live)) continue;
            write_binding(live, at, *book, next_ordinal++, binds_kept(live, *book), noted);
            --count;
        }
        return finish_direct(first);
    }
    for (; count; ++index) {
        if (!waits(live_[index])) continue;
        bind_row(live_[index], at, *book, next_ordinal++);
        --count;
    }
    return EventRange{first, history_end() - first};
}

Preparation<Installed> WorkingRequestCore::apply_trigger(
        const RequestHandle& target,
        const TriggerTransition& transition,
        uint64_t& next_timeline_ordinal,
        std::optional<bool> buys,
        const ActivationGrid& activation_grid) {
    require_identity(identity_);
    std::size_t live_index = 0;
    if (classify(target, &live_index) != TargetKind::Live) {
        return NoChange{NoChangeReason::NotWorking};
    }
    LiveRequest& live = live_[live_index];
    // A replacement that kept its trail's state follows no price until a
    // position has bound it again.
    if (std::holds_alternative<UnboundBookClose>(live.authority)) {
        return NoChange{NoChangeReason::NotEligible};
    }
    // A close has the side that the queue says. The position can have turned since its call.
    const auto named = declared_side(live.request().intent);
    const bool is_buy = named || !buys ? known_side(live) == Side::Long : *buys;
    const native_matching::GridThreshold grid = matcher_grid(activation_grid);
    begin_direct();

    TriggerState before = live.trigger_state;
    auto emit_activated = [&](ActivationKind kind, TriggerState after, const MatchCursor& at,
                              double price) -> Preparation<Installed> {
        const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
        // A trail's arm is the event its tracking state names from then on
        // (NativeTrailState::activation_ordinal), so the state outlives the
        // journal window that holds the event.
        if (kind == ActivationKind::TrailArm) {
            if (auto* track = std::get_if<TrailTrack>(&after)) track->activation_ordinal = ordinal;
        }
        ActivatedEvent activated;
        activated.ordinal = ordinal;
        activated.definition = live.definition;
        activated.kind = kind;
        activated.before = before;
        activated.after = after;
        activated.reached_price = price;
        activated.cursor = at;
        seal_direct(1, false, false);
        const std::size_t first = history_end();
        append_direct(std::move(activated), false);
        live.trigger_state = after;
        return Installed{finish_direct(first)};
    };

    if (const auto* begin = std::get_if<BeginTrailTracking>(&transition)) {
        if (!std::holds_alternative<TrailWaitArm>(live.trigger_state)) {
            if (std::holds_alternative<TrailTrack>(live.trigger_state)) {
                return NoChange{NoChangeReason::NoTransition};
            }
            return PreparationError{CoreFailure::UnsupportedTransition, EventId{identity_, 0},
                                    target};
        }
        if (!std::isfinite(begin->reached_price)) {
            return PreparationError{CoreFailure::NonrepresentableQuantity, EventId{identity_, 0},
                                    target};
        }
        const auto* trail = std::get_if<Trail>(&live.request().trigger);
        if (!trail || !trail_level_ok(begin->reached_price, trail->offset, is_buy, nullptr,
                                      activation_grid.ladder_tick)) {
            return PreparationError{CoreFailure::NonrepresentableQuantity, EventId{identity_, 0},
                                    target};
        }
        // The activation reports the print it happened at, not a better seed.
        const double arm_print =
            native_matching::trail_start_print(*trail, begin->reached_price, is_buy, grid);
        const double best = begin->best ? *begin->best
            : native_matching::first_trail_best(*trail, arm_print, is_buy, grid);
        if (best != begin->reached_price
            && !trail_level_ok(best, trail->offset, is_buy, nullptr, activation_grid.ladder_tick)) {
            return PreparationError{CoreFailure::NonrepresentableQuantity, EventId{identity_, 0},
                                    target};
        }
        return emit_activated(ActivationKind::TrailArm, TrailTrack{best}, begin->cursor, arm_print);
    }
    if (const auto* stop = std::get_if<ActivateStop>(&transition)) {
        if (!std::holds_alternative<StopIdle>(live.trigger_state)) {
            if (std::holds_alternative<StopActive>(live.trigger_state)) {
                return NoChange{NoChangeReason::NoTransition};
            }
            return PreparationError{CoreFailure::UnsupportedTransition, EventId{identity_, 0},
                                    target};
        }
        const auto* stop_px = std::get_if<Stop>(&live.request().trigger);
        if (!stop_px) {
            return PreparationError{CoreFailure::UnsupportedTransition, EventId{identity_, 0},
                                    target};
        }
        return emit_activated(ActivationKind::Stop, StopActive{}, stop->cursor,
                              native_matching::grid_reached_print(
                                  stop->reached_price, stop_px->price, /*le=*/!is_buy, grid));
    }
    if (const auto* stop_limit = std::get_if<ActivateStopLimit>(&transition)) {
        if (!std::holds_alternative<StopLimitPending>(live.trigger_state)) {
            if (std::holds_alternative<StopLimitLive>(live.trigger_state)) {
                return NoChange{NoChangeReason::NoTransition};
            }
            return PreparationError{CoreFailure::UnsupportedTransition, EventId{identity_, 0},
                                    target};
        }
        const auto* stop_limit_px = std::get_if<StopLimit>(&live.request().trigger);
        if (!stop_limit_px) {
            return PreparationError{CoreFailure::UnsupportedTransition, EventId{identity_, 0},
                                    target};
        }
        return emit_activated(ActivationKind::StopLimit, StopLimitLive{}, stop_limit->cursor,
                              native_matching::grid_reached_print(
                                  stop_limit->reached_price, stop_limit_px->stop, /*le=*/!is_buy, grid));
    }
    const auto& trail_hit = std::get<ActivateTrail>(transition);
    auto* track = std::get_if<TrailTrack>(&before);
    if (!track) {
        if (std::holds_alternative<TrailActive>(live.trigger_state)) {
            return NoChange{NoChangeReason::NoTransition};
        }
        return PreparationError{CoreFailure::UnsupportedTransition, EventId{identity_, 0}, target};
    }
    // The machine has moved the trail since the row was written.
    if (trail_hit.best) track->best = *trail_hit.best;
    const auto* trail = std::get_if<Trail>(&live.request().trigger);
    double level = 0.0;
    if (!trail || !native_matching::checked_trail_stop(
            track->best, trail->offset, is_buy, &level, activation_grid.ladder_tick)) {
        return PreparationError{CoreFailure::UnsupportedTransition, EventId{identity_, 0}, target};
    }
    return emit_activated(ActivationKind::TrailTrigger,
                          TrailActive{track->best, track->activation_ordinal}, trail_hit.cursor,
                          native_matching::grid_reached_print(
                              trail_hit.reached_price, level, /*le=*/!is_buy, grid));
}

Preparation<Installed> WorkingRequestCore::apply_no_effect(
        const RequestHandle& target,
        const EvaluationContext& context,
        uint64_t& next_timeline_ordinal) {
    require_identity(identity_);
    std::size_t live_index = 0;
    if (classify(target, &live_index) != TargetKind::Live) {
        return NoChange{NoChangeReason::NotWorking};
    }
    const LiveRequest& live = live_[live_index];
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    begin_direct();
    NoEffectEvent none;
    none.ordinal = ordinal;
    none.definition = live.definition;
    none.remaining = project_remaining(live.remaining);
    none.authority = live.authority;
    none.cursor = context.cursor;
    journal_->owed = 0; // no fill comes any more
    return end_direct(live_index, std::move(none));
}

Preparation<Installed> WorkingRequestCore::apply_match_rejected(
        const RequestHandle& target,
        const EvaluationContext& context,
        MatchRejectReason reason,
        std::optional<ExecutionTerms> attempted_terms,
        uint64_t& next_timeline_ordinal) {
    require_identity(identity_);
    std::size_t live_index = 0;
    if (classify(target, &live_index) != TargetKind::Live) {
        return NoChange{NoChangeReason::NotWorking};
    }
    const LiveRequest& live = live_[live_index];
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    begin_direct();
    MatchRejectedEvent rejected;
    rejected.ordinal = ordinal;
    rejected.reason = reason;
    rejected.definition = live.definition;
    rejected.remaining = project_remaining(live.remaining);
    rejected.authority = live.authority;
    rejected.cursor = context.cursor;
    rejected.attempted_terms = std::move(attempted_terms);
    journal_->owed = 0; // no fill comes any more
    return end_direct(live_index, std::move(rejected));
}

Preparation<Installed> WorkingRequestCore::apply_margin_call(
        const MarginCallEvent& event, uint64_t& next_timeline_ordinal) {
    require_identity(identity_);
    if (!event.definition || event.definition->handle.run != identity_) {
        return PreparationError{CoreFailure::InvalidProposal, event.applied,
                                event.definition ? event.definition->handle : RequestHandle{}};
    }
    if (event.definition->origin != RequestOrigin::KernelLiquidation) {
        return PreparationError{CoreFailure::InvalidProposal, event.applied,
                                event.definition->handle};
    }
    MarginCallEvent receipt = event;
    receipt.ordinal = usable_ordinal(next_timeline_ordinal);
    return record(std::move(receipt));
}

Preparation<Installed> WorkingRequestCore::apply_risk_event(
        const NativeRiskEvent& event, uint64_t& next_timeline_ordinal) {
    require_identity(identity_);
    NativeRiskEvent receipt = event;
    receipt.ordinal = usable_ordinal(next_timeline_ordinal);
    return record(std::move(receipt));
}

Installed WorkingRequestCore::record(CommandEvent&& event) {
    begin_direct();
    const uint64_t ordinal = event_ordinal(event);
    seal_direct(1, false, false);
    const std::size_t first = history_end();
    append_event<CommandEvent>(std::move(event));
    last_ordinal_ = ordinal;
    return Installed{finish_direct(first)};
}

namespace {
void bind_terms(LiveRequest& live, double remaining) {
    live.remaining = RemainingUnits{remaining};
    live.pending = PendingNone{};
}
} // namespace

Preparation<Installed> WorkingRequestCore::apply_terms(
        const RequestHandle& target,
        const EvaluationContext& context,
        const TermsResolvedInput& input,
        uint64_t& next_timeline_ordinal,
        std::optional<double> lowered) {
    require_identity(identity_);
    std::size_t live_index = 0;
    if (classify(target, &live_index) != TargetKind::Live) {
        return NoChange{NoChangeReason::NotWorking};
    }
    LiveRequest& live = live_[live_index];
    const bool deferred = std::holds_alternative<RemainingDeferred>(live.remaining)
        || std::holds_alternative<NoTarget>(live.remaining);
    const bool has_units = input.terms.units.has_value();

    // A price-only receipt is meaningful only after a target has a concrete
    // remaining quantity. It deliberately does not authenticate an unrelated
    // pending chain or rewrite any live state.
    if (!deferred) {
        if (has_units || input.terms.shape != OpeningShape::Transact) {
            return PreparationError{CoreFailure::InvalidProposal, EventId{identity_, 0}, target};
        }
        const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
        begin_direct();
        TermsResolvedEvent receipt;
        receipt.ordinal = ordinal;
        receipt.definition = live.definition;
        receipt.cursor = context.cursor;
        receipt.input = input;
        receipt.remaining_before = project_remaining(live.remaining);
        receipt.remaining_after = project_remaining(live.remaining);
        receipt.allowance_after = evaluated_allowance(live, context.cursor.point.ordinal);
        seal_direct(1, false, false);
        const std::size_t first = history_end();
        append_direct(std::move(receipt), false);
        return Installed{finish_direct(first)};
    }

    if (!has_units || !std::isfinite(*input.terms.units) || *input.terms.units < 0.0) {
        return PreparationError{CoreFailure::InvalidProposal, EventId{identity_, 0}, target};
    }
    const auto* sized = as_host_sized(live.request().intent);
    const auto* native_sized = as_sized(live.request().intent);
    const auto* scope_fraction = deferred_reduction(live.request().intent);
    // Only an OPENING may name a nondefault physical shape. A host-sized close
    // and a scope fraction both settle through the ordinary Transact/Reduce
    // plan; a kernel-sized opening serves the same reversal shapes a
    // HostSized{Open} does, with the kernel's own units on the declared side.
    const bool opening_shapes = (sized && sized->kind == HostSizedKind::Open)
        || native_sized != nullptr;
    if ((!sized && !native_sized && !scope_fraction)
        || (input.terms.shape != OpeningShape::Transact
            && input.terms.shape != OpeningShape::ReverseTo
            && input.terms.shape != OpeningShape::CloseOpposite)
        || (!opening_shapes && input.terms.shape != OpeningShape::Transact)) {
        return PreparationError{CoreFailure::InvalidProposal, EventId{identity_, 0}, target};
    }

    ChainIds chain;
    double pending_total = 0.0;
    if (!collect_pending_chain(live.pending, target, &chain, &pending_total)) {
        return PreparationError{CoreFailure::ConflictingReceipt, EventId{identity_, 0}, target};
    }
    if (lowered) pending_total = *lowered;

    const auto open = balance_after(*input.terms.units, pending_total, instance_->quantity_step);
    if (!open) {
        return PreparationError{CoreFailure::UnrepresentableReservation, EventId{identity_, 0},
                                target};
    }
    const double after = open->left;

    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    TermsResolvedEvent receipt;
    receipt.ordinal = ordinal;
    receipt.definition = live.definition;
    receipt.cursor = context.cursor;
    receipt.input = input;
    receipt.prior_adjustment_ids = std::move(chain.inline_ids);
    receipt.pending_total = pending_total;
    receipt.effective_deduction = open->deducted;
    receipt.remaining_before = project_remaining(live.remaining);
    receipt.remaining_after = project_remaining(Remaining{RemainingUnits{after}});
    receipt.allowance_after = AllowanceUnits{context.cursor.point.ordinal, after, after};
    begin_direct();

    if (after == 0.0) {
        const uint64_t terminal_ordinal = ordinal + 1;
        if (terminal_ordinal == 0 || terminal_ordinal == std::numeric_limits<uint64_t>::max()
            || terminal_ordinal <= last_ordinal_) {
            throw std::invalid_argument("native timeline ordinal reused or regressed");
        }
        // The terminal reads the row as the receipt left it: bound to `after`
        // units, the pending chain spent.
        LiveRequest updated = live;
        bind_terms(updated, after);
        std::optional<NoEffectEvent> none;
        std::optional<CancelledEvent> cancelled;
        if (*input.terms.units == 0.0) {
            none.emplace();
            none->ordinal = terminal_ordinal;
            none->definition = live.definition;
            none->remaining = project_remaining(updated.remaining);
            none->authority = updated.authority;
            none->cursor = context.cursor;
        } else {
            cancelled.emplace(make_cancelled(
                    terminal_ordinal, updated, CancelReason::Group, EventId{identity_, ordinal},
                    context.cursor.point.effective_time_ms, context.cursor.point.interval_index));
        }
        seal_direct(2, false, false, 0, chain.external);
        const std::size_t first = history_end();
        append_direct(std::move(receipt), false);
        if (chain.external) note_chain_segment(ordinal, chain.offset, chain.count);
        if (none) {
            append_direct(std::move(*none), false);
        } else {
            append_direct(std::move(*cancelled), false);
        }
        erase_live(live_index);
        return Installed{finish_direct(first)};
    }

    seal_direct(1, false, false, 0, chain.external);
    const std::size_t first = history_end();
    append_direct(std::move(receipt), false);
    if (chain.external) note_chain_segment(ordinal, chain.offset, chain.count);
    note_chain_loss(live);
    bind_terms(live, after);
    return Installed{finish_direct(first)};
}

InstallResult WorkingRequestCore::apply_execution(
        const RequestHandle& target,
        const ExecutionProposal& proposal,
        const CommittedExecutionFacts& facts,
        uint64_t& next_timeline_ordinal) {
    require_identity(identity_);
    const LiveRequest* const live = change_live(target);
    if (!live) return InstallError::StalePreparation;
    // The settlement has to have booked what was proposed.
    const auto& booked = facts.result;
    if (booked.status != execution::Status::Applied
        || booked.closed_units != proposal.inspected_closed_units
        || booked.opened_units != proposal.inspected_opened_units
        || !internal::same_quote(booked.current_ticket, proposal.inspected_current_ticket))
        return InstallError::WrongCoreOrRun;
    HeldRow row = unowned_live(*live);
    make_room_for_fill(row);
    ExecutionScope scope = proposal.scope;
    const FillProposal parts{proposal.cursor, proposal.physical_action, scope, proposal.raw_price,
                             proposal.resolved_price, proposal.inspected_book_steps.has_value(),
                             proposal.request_left == 0, proposal.request_left.value_or(0), false};
    const std::size_t first = history_end();
    book_fill(row, parts, facts, next_timeline_ordinal);
    return Installed{EventRange{first, history_end() - first}};
}

void WorkingRequestCore::make_room_for_fill(HeldRow& row) {
    change_held(row);
    require_epoch_room();
    journal_->owed = 0;
    seal_direct(1, false, false);
    journal_->owed = 1;
}

// What an order could not spend, with its rounding remainder. Few orders find less than
// they ask for.
[[gnu::cold, gnu::noinline]] static RemainingUnits unspent_tail(
        const Remaining& before, double spent, const order_action::SizeStep& step) {
    const double units = working_units(before);
    const auto unit = internal::counted_step(step, units, spent);
    const double left = internal::working_remainder(units, spent, unit);
    return remaining_tail(before, left, spent, unit);
}

void WorkingRequestCore::book_fill(
        HeldRow& row,
        const FillProposal& proposal,
        const CommittedExecutionFacts& facts,
        uint64_t next_timeline_ordinal) {
    // It lies in the book since make_room_for_fill.
    assert(row && !row.use_count());
    LiveRequest& live = const_cast<LiveRequest&>(*row);
    const auto& traded = facts.result;
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    const auto& step = instance_->quantity_step;
    ++instance_->execution_checks;

    // A collected close keeps its size through an earlier cut. The machine
    // spends the whole turn, including any new lot it opens. Two parts are added as counts.
    // One alone is the size that it is.
    const auto* plan_transact = std::get_if<order_action::Transact>(&proposal.physical_action);
    const auto* plan_reverse = std::get_if<execution::ReverseTo>(&proposal.physical_action);
    const double closed = traded.closed_units;
    const double opened = std::abs(traded.opened_units);
    const double filled = plan_transact
            ? transact_filled_units(*plan_transact, closed, opened, proposal.counts_lots, proposal.spent, step)
        : closed == 0.0 || opened == 0.0 ? closed + opened
        : order_action::StepBalance::sum(closed, opened, internal::counted_step(step));

    // The machine says whether the order goes on: only a close on a roster waits with what
    // its lots did not give, for the next one. Every other order is over with its fill.
    const bool goes_on = proposal.waits != 0;
    const bool flatten = as_flatten(live.request().intent) != nullptr;
    RemainingUnits left;
    auto reason = flatten ? AppliedTerminalReason::Flattened
                          : AppliedTerminalReason::WorkingUnitsSatisfied;
    // An order that ended at a lot can have spent a unit more or less.
    if (!flatten && !proposal.spent) {
        const double spent = plan_reverse ? std::abs(plan_reverse->signed_units) : filled;
        if (order_action::compare_quantity(spent, working_units(live.remaining)) < 0) {
            // The receipt tells what is left of the request, with its rounding remainder.
            reason = AppliedTerminalReason::TargetExhausted;
            left = unspent_tail(live.remaining, spent, step);
        }
    }

    const std::size_t place = live_.at_priority(live.priority());
    const uint64_t number = live.handle().incarnation;
    // The numbers of the receipt are written once, where they stay if nobody reads them now.
    auto& journal = *journal_;
    journal.owed = 0;
    const bool noted = !proposal.read && !goes_on && journal.takes_fill()
        && !std::holds_alternative<SelectedExposure>(proposal.scope);
    detail::Room<JournalStore::FillNote, /*apart=*/true> read;
    auto& note = noted ? journal.fills[journal.fills_noted] : read.emplace();
    assert(!note.definition && "a note has left its definition here");
    note.ordinal = ordinal;
    // An order that ends leaves it its definition.
    if (goes_on) note.definition = live.definition;
    else note.definition.swap(live.definition);
    note.raw_price = proposal.raw_price;
    note.price = proposal.resolved_price;
    note.ticket = traded.current_ticket;
    note.first_trade = traded.first_trade_index;
    note.closed_trades = traded.closed_trade_count;
    note.opened_lot = traded.opened_lot_incarnation;
    note.closed = closed;
    note.opened = traded.opened_units;
    note.filled = filled;
    note.before = live.remaining;
    note.left = left;
    note.reason = reason;
    note.cycle_before = facts.cycle_before;
    note.cycle_after = facts.cycle_after;
    note.cursor = proposal.cursor;
    if (noted) {
        if (const auto* lot = std::get_if<execution::OpeningExposure>(&proposal.scope)) note.scope = *lot;
        else note.scope = execution::Book{};
        journal.note_fill();
        instance_->peaks.journal.observe(journal.resident_count(), sizeof(std::optional<CommandEvent>));
        last_ordinal_ = ordinal;
    } else {
        [this, &note, goes_on, &lots = proposal.scope]() __attribute__((noinline)) {
            append_made<ExecutionAppliedEvent>(note.ordinal, [&] {
                return note.make(std::move(lots), goes_on);
            });
        }();
    }
    if (goes_on) live.remaining = left;
    else erase_live(place, number);
    finish_direct(0);
}

// An order that goes on has `left`, and keeps its definition as well.
ExecutionAppliedEvent WorkingRequestCore::JournalStore::FillNote::make(ExecutionScope&& lots, bool goes_on) {
    const bool flatten = as_flatten(definition->request.intent) != nullptr;
    // The allowance counts the working request: the plan and filled_working have the collected
    // slice when the target is smaller.
    const uint64_t point = cursor.point.ordinal;
    ExecutionAppliedEvent event{
        ordinal, std::move(definition), raw_price, price, ticket, first_trade, closed_trades, opened_lot,
        closed, opened, filled,
        project_remaining(before), RemainingProjectionUnits{left.q, left.roundoff},
        allowance_at(before, point, [](double units) { return units; }),
        allowance_at(before, point, [&](double units) { return flatten ? units : goes_on ? left.q : 0.0; }),
        !goes_on, goes_on ? std::nullopt : std::optional<AppliedTerminalReason>(reason),
        cycle_before, cycle_after, std::move(lots), cursor};
    if (flatten) event.remaining_after = RemainingProjectionFlattenAll{};
    // The receipt lists the selected lots by their number.
    if (auto* chosen = std::get_if<SelectedExposure>(&event.scope))
        std::sort(chosen->incarnations.begin(), chosen->incarnations.end());
    return event;
}

bool WorkingRequestCore::nothing_to_lower(const LiveRequest& live, GroupEffect effect) noexcept {
    return effect == GroupEffect::Reduce && std::holds_alternative<RemainingFlattenAll>(live.remaining);
}

Preparation<Installed> WorkingRequestCore::apply_group_effect(
        const EventId& applied,
        const RequestHandle& recipient,
        uint64_t& next_timeline_ordinal, bool whole, bool ends, bool stop_again) {
    require_identity(identity_);
    // Nothing below reads an old page of the journal, so the event stands until the seal.
    const CommandEvent* cause = event_at(applied);
    const auto* payload = cause ? as_applied(*cause) : nullptr;
    if (!payload || !payload->definition) {
        return PreparationError{CoreFailure::InvalidCause, applied, recipient};
    }
    const auto* member = payload->definition->request.group_member();
    if (!member) return NoChange{NoChangeReason::NoTransition};
    // Receipts commit in cause order, and retire_history finds its place by it;
    // one cause's in the order they are applied, whatever the recipients' incarnations.
    const std::size_t receipt_count = group_effect_receipt_count();
    if (receipt_count > group_effect_receipt_base()
        && applied.ordinal < receipt_store_->log.get(receipt_count - 1).cause) {
        return PreparationError{CoreFailure::InvalidCause, applied, recipient};
    }
    std::size_t live_index = 0;
    if (classify(recipient, &live_index) != TargetKind::Live) {
        return NoChange{NoChangeReason::NotWorking};
    }
    LiveRequest& live = live_[live_index];
    const GroupEffect effect = ends ? GroupEffect::Cancel : member->effect;
    // In the queue a stop that was met waits for its price again. A trail stays started.
    const auto goes_on = [&] {
        if (!stop_again) return;
        if (std::holds_alternative<StopLimitLive>(live.trigger_state)) live.trigger_state = StopLimitPending{};
        if (std::holds_alternative<StopActive>(live.trigger_state)) live.trigger_state = StopIdle{};
    };
    if (nothing_to_lower(live, effect)) {
        goes_on();
        return NoChange{NoChangeReason::NoTransition};
    }
    begin_direct();
    const double filled_working = payload->filled_working;
    // The receipt comes after the events and the row change.
    auto receipt = [&](uint64_t outcome) {
        receipt_store_->log.push(ReceiptRec{applied.ordinal, recipient.incarnation, outcome,
                                            static_cast<uint64_t>(effect)});
    };
    // One event that ends the recipient, with its receipt.
    auto end_with_receipt = [&](auto&& ending, uint64_t outcome) -> Preparation<Installed> {
        seal_direct(1, false, true);
        const std::size_t first = history_end();
        append_direct(std::move(ending), false);
        erase_live(live_index);
        receipt(outcome);
        return Installed{finish_direct(first)};
    };

    if (effect == GroupEffect::Cancel) {
        const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
        return end_with_receipt(make_cancelled(
                ordinal, live, CancelReason::Group, applied,
                payload->cursor.point.effective_time_ms, payload->cursor.point.interval_index),
                                ordinal);
    }

    if (std::holds_alternative<RemainingUnbound>(live.remaining)
        || std::holds_alternative<RemainingDeferred>(live.remaining)
        || std::holds_alternative<NoTarget>(live.remaining)) {
        const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
        auto event = deferred_reduction_event(live, applied, ordinal, filled_working,
                                              instance_->quantity_step);
        if (!event) return PreparationError{CoreFailure::UnrepresentableReservation, applied, recipient};
        const auto after = event->pending_after;
        seal_direct(1, false, true);
        const std::size_t first = history_end();
        append_direct(std::move(*event), false);
        live.pending = after;
        goes_on();
        receipt(ordinal);
        return Installed{finish_direct(first)};
    }

    const double before_q = working_units(live.remaining);
    const auto balance = balance_after(before_q, filled_working, instance_->quantity_step);
    if (!balance) {
        return PreparationError{CoreFailure::UnrepresentableReservation, applied, recipient};
    }
    // The book has counted. The difference of two sizes can lie beside it.
    const double left = whole ? 0.0 : balance->left;
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    ReservationReducedEvent reduced;
    reduced.ordinal = ordinal;
    reduced.definition = live.definition;
    reduced.cause = applied;
    reduced.recipient = recipient;
    reduced.effect = GroupEffect::Reduce;
    reduced.requested_delta = filled_working;
    reduced.actual_deduction = balance->deducted;
    reduced.before = remaining_tail(live.remaining, before_q);
    const auto tail = remaining_tail(live.remaining, left, balance->deducted, instance_->quantity_step);
    reduced.after = project_remaining(tail);
    if (left == 0.0) {
        uint64_t cancel_ord = ordinal + 1;
        if (cancel_ord == 0 || cancel_ord == std::numeric_limits<uint64_t>::max()
            || cancel_ord <= last_ordinal_) {
            throw std::invalid_argument("native timeline ordinal reused or regressed");
        }
        LiveRequest snapshot = live;
        snapshot.remaining = remaining_tail(live.remaining, before_q);
        CancelledEvent cancelled = make_cancelled(
                cancel_ord, snapshot, CancelReason::Group, applied,
                payload->cursor.point.effective_time_ms, payload->cursor.point.interval_index);
        seal_direct(2, false, true);
        const std::size_t first = history_end();
        append_direct(std::move(reduced), false);
        append_direct(std::move(cancelled), false);
        erase_live(live_index);
        receipt(ordinal);
        return Installed{finish_direct(first)};
    }
    seal_direct(1, false, true);
    const std::size_t first = history_end();
    append_direct(std::move(reduced), false);
    live.remaining = tail;
    goes_on();
    receipt(ordinal);
    return Installed{finish_direct(first)};
}

Preparation<Installed> WorkingRequestCore::arm_child(
        const ExecutionAppliedEvent& given, HeldRow& child,
        std::optional<double> units, std::optional<double> level,
        uint64_t& next_timeline_ordinal) {
    require_identity(identity_);
    // The fill can be a row of the journal. While that has a place for the two rows of this
    // child, no row leaves its own. Otherwise the fill is copied before anything can move it.
    const bool stays = journal_ && journal_->takes_notes(2) && journal_->has_room(2);
    detail::Room<ExecutionAppliedEvent> copy;
    const ExecutionAppliedEvent& fill = stays ? given : copy.emplace(given);
    const EventId applied{identity_, fill.ordinal};
    LiveRequest* const found = change_held(child);
    if (!found) return NoChange{NoChangeReason::NotWorking};
    LiveRequest& live = *found;
    begin_direct();
    // Its rows are only noted where the row of the fill says all that they do.
    std::optional<uint64_t> cause;
    const auto* const waits = std::get_if<WaitForApplied>(&live.request().owner);
    const auto* const waiting = std::get_if<Wait>(&live.authority);
    if (stays && waits && waiting && waiting->parent == waits->parent
        && (!units || *units == std::abs(fill.opened_units)) && journal_->takes_notes(2))
        cause = journal_->fill_row(fill.ordinal);
    // The event, the live request and the match read one price. Mostly nobody else has the
    // child's definition, and the price is written into it. Otherwise the child gets another one.
    bool in_place = level && cause && journal_->prices_child(*live.definition, *level);
    DefinitionRef priced;
    if (level && !in_place) {
        auto words = journal_->room().take(first_number(*live.definition), live.request().label);
        *words = *live.definition;
        if (!install_anchored_level(words->request, *level)) {
            return PreparationError{CoreFailure::NonrepresentableQuantity, applied, live.handle()};
        }
        priced = std::move(words);
    }
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    double held = 0.0;
    if (units) {
        // The book counts whole steps, and so does the child.
        const auto counted = balance_after(*units, 0.0, instance_->quantity_step);
        if (!counted) return PreparationError{CoreFailure::UnrepresentableReservation, applied, live.handle()};
        held = counted->left;
    }

    // A noted row can name the definition that goes. Unless a note takes that over, the row is
    // made before anything changes.
    if (priced && !cause && journal_->noted) make_events();
    seal_direct(units ? 2 : 1, false, false);
    const std::size_t first = history_end();
    DefinitionRef before; // the one without the price, where the child gets another one
    if (priced) before = std::exchange(live.definition, std::move(priced));
    // No definition of a run is a constant.
    if (in_place) journal_->price_child(const_cast<RequestDefinition&>(*live.definition), *level);
    const EventId armed{identity_, units ? ordinal + 1 : ordinal};
    if (cause) {
        const auto note = [&](std::size_t kind, uint64_t number) {
            append_note(kind, number, live.handle().incarnation, std::move(before), CommandSurface::General);
            auto& row = journal_->notes[journal_->noted - 1];
            row.cause = *cause;
            row.priced = std::exchange(in_place, false); // only the first one has the words
        };
        if (units) note(kind_of<QuantityBoundEvent>(), ordinal);
        note(kind_of<ArmedEvent>(), armed.ordinal);
    } else {
        if (units)
            append_made<QuantityBoundEvent>(ordinal, [&] {
                return bound_quantity(ordinal, before ? before : live.definition, applied, *units, held);
            });
        append_made<ArmedEvent>(armed.ordinal, [&] {
            return armed_child(armed, live.definition, live.authority, fill, units.has_value());
        });
    }
    if (units) live.remaining = RemainingUnits{held};
    make_at(live.authority, [&] { return armed_authority(fill, live.request(), armed); });
    return Installed{finish_direct(first)};
}

Preparation<Installed> WorkingRequestCore::end_child(
        const RequestHandle& child, CancelReason reason, const EventId& cause,
        uint64_t& next_timeline_ordinal, int64_t decision_time_ms, int decision_bar_index) {
    require_identity(identity_);
    std::size_t live_index = 0;
    if (classify(child, &live_index) != TargetKind::Live) {
        return NoChange{NoChangeReason::NotWorking};
    }
    const uint64_t ordinal = usable_ordinal(next_timeline_ordinal);
    begin_direct();
    return end_direct(live_index,
                      make_cancelled(ordinal, live_[live_index], reason, cause,
                                     decision_time_ms, decision_bar_index));
}

// Authority/scope classification above must be reviewed when an alternative
// is introduced; an unhandled value must never acquire Book authority.
static_assert(std::variant_size_v<Owner> == 5);
static_assert(std::variant_size_v<Authority> == 8);
static_assert(std::variant_size_v<ExecutionScope> == 3);

// This helper stays in the core's owning epoch and translation
// unit. Its shared_ptr permits an incomplete private type in the public
// header; WorkingRequestCore is noncopyable, so the file has one owner.
// Only physical storage changes: the journal adds every (successor, root) pair
// and its total to the run's digest as it is written, in the same order.
struct WorkingRequestCore::SuccessorRootIndex {
    // A pair: the root is the older order, so it is the smaller number. In a file a larger
    // `root` makes the row a count: the pairs before it, `root - successor` of them, came
    // again in the same turn, without a gap between the orders, up to `successor`.
    struct Row {
        uint64_t successor = 0;
        uint64_t root = 0;
    };
    static_assert(sizeof(Row) == 16, "successor root scratch rows are 16 bytes");

    // These are storage metadata, not additional broker state: the prefix
    // and tail partition the root sequence that the journal has added up. The slab,
    // backing, directory and partition boundary do not enter its digest.
    detail::TailWindowStorage<Row> tail;
    std::size_t tail_size = 0;
    // The newest turn in the tail: where it begins, and how many pairs it has, 0 as long as it
    // has not come again. From then on it lies open: it reaches to the newest number that was
    // issued, and an order that takes the place of the one `turn` numbers before it leaves
    // nothing to write. The count is written down when somebody reads (settle) and when an
    // order comes that doesn't go on with the turn.
    std::size_t turn_begin = 0, turn = 0;
    uint64_t disk_rows = 0;
    detail::ScratchFile file{detail::ScratchFile::IoRaiser::auxiliary};
    std::string directory;
    std::shared_ptr<detail::ScratchSlab> slab;
    // Transient input for one bounded-memory preparation, never a root count.
    bool next_adds_root = true;
    mutable std::uint64_t reads = 0;
    mutable std::uint64_t read_bytes = 0;
    mutable detail::ReadThroughWindow cache;

    SuccessorRootIndex(std::size_t rows, CacheCapacity capacity)
        : tail(rows, detail::Store::roots), cache(tail_line_bytes(capacity, sizeof(Row)),
              capacity.payload_bytes(sizeof(Row)), this, read_backing,
              detail::ReadThroughCacheAllocator::shared<detail::Store::roots>()) {
        file.set_store(detail::ScratchStore::successor_roots);
    }
    explicit SuccessorRootIndex(const std::shared_ptr<detail::ScratchSlab>& owner,
                                std::size_t rows, CacheCapacity capacity) noexcept
        : SuccessorRootIndex(rows, capacity) { slab = owner; }
    SuccessorRootIndex(const SuccessorRootIndex&) = delete;
    SuccessorRootIndex& operator=(const SuccessorRootIndex&) = delete;

    void set_directory(const std::string& value) {
        if (file.opened() && directory != value) {
            throw std::logic_error("native successor roots directory changed after spill");
        }
        file.set_directory(value);
        directory = value;
    }

    void open_file() {
        assert(!slab);
        try {
            file.open("pineforge-roots");
        } catch (const detail::AuxiliaryScratchIoError& error) {
            // Preserve the roots diagnostic without catching arena resource failures.
            throw detail::AuxiliaryScratchIoError(error.code().value(), detail::scratch_with_detail("native successor roots create", error.what(), error.code().value()).c_str());
        }
    }

    // Does one more row fit in as it is? Then prepare_append has nothing to do.
    bool has_room() const noexcept { return !slab && tail_size < tail.size(); }

    void prepare_append(uint64_t newest) {
        if (slab) {
            const bool adds_root = next_adds_root;
            next_adds_root = true; // Also reset before a refused ticket throws.
            // One read-only ticket covers BOTH the inline rows and the full
            // future prefix, even before the first 64-row flush. Rootless
            // preparations can flush a full tail without consuming a row.
            const auto limit = slab->manifest().R;
            const auto pending = static_cast<uint64_t>(tail_size);
            if (disk_rows > limit || pending > limit - disk_rows
                || (adds_root && disk_rows + pending == limit)) {
                throw detail::ScratchCapacityError(detail::ScratchResource::successor_roots);
            }
            const auto rows = disk_rows + pending + (adds_root ? uint64_t{1} : uint64_t{0});
            // compute_layout already proved 16*R representable before bind.
            slab->require_extend(detail::ScratchResource::successor_roots, rows * sizeof(Row));
        }
        if (tail_size < tail.size()) return;
        settle(newest);
        const std::size_t length = tail_size * sizeof(Row);
        cache.invalidate();
        if (slab) {
            slab->write_at(detail::ScratchResource::successor_roots,
                           disk_rows * sizeof(Row), tail.data(), length);
        } else {
            const auto maximum_rows = static_cast<uint64_t>(std::numeric_limits<off_t>::max()) / sizeof(Row);
            if (disk_rows > maximum_rows - tail_size) {
                throw coded<std::overflow_error>(RunFailureCode::scratch_io_failed, {},
                        "native successor roots file offset exhausted");
            }
            open_file();
            try {
                file.write(disk_rows * sizeof(Row), tail.data(), length);
            } catch (const detail::AuxiliaryScratchIoError& error) {
                throw detail::AuxiliaryScratchIoError(error.code().value(), "native successor roots write");
            }
        }
        // Publish only a complete batch. A short/error write leaves the
        // authoritative tail intact; retry overwrites the same file offset.
        disk_rows += tail_size;
        tail_size = turn_begin = turn = 0;
    }

    // An order takes the place of `replaced`, whose first one was `root`. `newest` is the last
    // number that was issued before.
    void append(uint64_t successor, uint64_t replaced, uint64_t root, uint64_t newest) noexcept {
        assert(root != 0 && root <= replaced && replaced < successor);
        // The turn has a pair for `replaced`, and so it has the same one for this order.
        if (successor - replaced == turn) {
            assert(newest + 1 == successor && pair_of(successor).root == root);
            return;
        }
        write(successor, root, newest);
    }

    void write(uint64_t successor, uint64_t root, uint64_t newest) noexcept {
        assert(tail_size < tail.size());
        settle(newest);
        assert(tail_size == 0 || tail[tail_size - 1].successor < successor);
        // The first batch stays as it is: a short run has nothing to save. A slab was
        // sized for one row each, so it keeps them.
        if (disk_rows != 0 && !slab && comes_again(successor, root)) return;
        tail[tail_size++] = Row{successor, root};
    }

    // The open turn has gone as far as this number.
    void settle(uint64_t newest) noexcept {
        if (turn != 0) tail[tail_size - 1] = Row{newest, newest + turn};
    }

    // And no further: an order comes that has no part in it.
    void end_turn(uint64_t newest) noexcept {
        if (turn == 0) return;
        settle(newest);
        turn_begin = tail_size;
        turn = 0;
    }

    // Which pair of the open turn is this order's?
    const Row& pair_of(uint64_t successor) const noexcept {
        return tail[turn_begin + (successor - tail[turn_begin].successor) % turn];
    }

    // Does this order go on with the newest turn? Then only the turn's count moves on. No turn
    // begins so far up that its count could run out of numbers.
    bool comes_again(uint64_t successor, uint64_t root) noexcept {
        const bool no_gap = tail_size > turn_begin && tail[tail_size - 1].successor + 1 == successor;
        if (no_gap && (turn != 0 ? pair_of(successor) : tail[turn_begin]).root == root
            && successor < std::numeric_limits<uint64_t>::max() / 2) {
            if (turn == 0) turn = tail_size++ - turn_begin;
            settle(successor);
            return true;
        }
        if (!no_gap || turn != 0) {
            turn_begin = tail_size;
            turn = 0;
        }
        return false;
    }

    // A turn and its count stand in one batch.
    bool valid(const Row& row) const noexcept {
        if (row.root < row.successor) return row.root != 0;
        return !slab && row.root != row.successor && row.root - row.successor < tail.size();
    }

    [[noreturn]] static void refuse_row() {
        throw detail::AuxiliaryScratchIoError(EIO, "native successor roots invalid row");
    }

    void read_uncached(uint64_t offset, void* out, std::size_t bytes) const {
        assert((slab || file.opened()) && offset + bytes <= disk_rows * sizeof(Row));
        ++reads;
        if (slab) {
            slab->read_at(detail::ScratchResource::successor_roots, offset, out, bytes);
        } else {
            try {
                file.read(offset, out, bytes);
            } catch (const detail::AuxiliaryScratchIoError& error) {
                throw detail::AuxiliaryScratchIoError(error.code().value(), "native successor roots read");
            }
        }
        read_bytes += bytes;
        // A cache line can now contain several roots. Reject corrupt rows
        // in the reader, before the cache records and publishes a good line.
        assert(bytes % sizeof(Row) == 0);
        for (std::size_t at = 0; at < bytes; at += sizeof(Row)) {
            Row row;
            std::memcpy(&row, static_cast<const std::byte*>(out) + at, sizeof(row));
            if (!valid(row)) refuse_row();
        }
    }

    static void read_backing(void* context, uint64_t offset, void* out, std::size_t bytes) {
        static_cast<SuccessorRootIndex*>(context)->read_uncached(offset, out, bytes);
    }

    Row read(uint64_t index) const {
        return read_tail_row<Row>(cache, index, disk_rows);
    }

    std::optional<uint64_t> find(uint64_t successor) const {
        if (tail_size != 0 && successor >= tail[0].successor)
            return find(successor, tail_size, [&](uint64_t index) { return tail[index]; });
        return find(successor, disk_rows, [&](uint64_t index) { return read(index); });
    }

    // The first row that is not before `successor` is its pair, or counts its turn, or the
    // order replaced none.
    template <class At>
    static std::optional<uint64_t> find(uint64_t successor, uint64_t rows, const At& at) {
        uint64_t first = 0;
        uint64_t last = rows;
        Row found;
        while (first < last) {
            const uint64_t middle = first + (last - first) / 2;
            const Row row = at(middle);
            if (row.successor < successor) {
                first = middle + 1;
                continue;
            }
            found = row;
            last = middle;
            if (row.successor == successor) break;
        }
        if (last == rows) return std::nullopt;
        if (found.root < found.successor)
            return found.successor == successor ? std::optional<uint64_t>{found.root} : std::nullopt;
        // The turn's pairs stand right before its count, the newest of them last.
        const uint64_t pairs = found.root - found.successor;
        if (pairs > last) refuse_row();
        const uint64_t since = successor - at(last - 1).successor - 1;
        const Row pair = at(last - pairs + since % pairs);
        if (pair.root >= pair.successor) refuse_row();
        return pair.root;
    }
};

TailWindowStats WorkingRequestCore::tail_window_stats() const noexcept {
    TailWindowStats stats;
    if (successor_roots_) {
        stats.successor_root_capacity_rows = successor_roots_->tail.size();
        stats.successor_root_reads = successor_roots_->reads;
        stats.successor_root_read_bytes = successor_roots_->read_bytes;
        stats.successor_root_pending_bytes = successor_roots_->tail.cache_bytes()
            + sizeof(SuccessorRootIndex::Row);
        stats.successor_root_control_bytes = sizeof(SuccessorRootIndex) - sizeof(SuccessorRootIndex::Row);
    }
    if (receipt_store_) {
        stats.receipt_capacity_rows = receipt_store_->log.capacity();
        stats.receipt_reads = receipt_store_->log.read_count();
        stats.receipt_read_bytes = receipt_store_->log.read_bytes();
        stats.receipt_pending_bytes = receipt_store_->log.pending_bytes();
        stats.receipt_control_bytes = sizeof(ReceiptStore) - sizeof(ReceiptRec);
    }
    if (chain_segments_) {
        stats.chain_index_capacity_rows = chain_segments_->index.capacity();
        stats.chain_index_reads = chain_segments_->index.read_count();
        stats.chain_id_reads = chain_segments_->ids.read_count();
        stats.chain_index_read_bytes = chain_segments_->index.read_bytes();
        stats.chain_index_pending_bytes = chain_segments_->index.pending_bytes();
        stats.chain_index_control_bytes = sizeof(ChainSegments) - sizeof(ChainSegmentRec);
    }
    return stats;
}

detail::ReadThroughCacheStats WorkingRequestCore::tail_read_cache_stats(
        TailWindowKind kind) const noexcept {
    switch (kind) {
    case TailWindowKind::successor_roots:
        return successor_roots_ ? successor_roots_->cache.stats() : detail::ReadThroughCacheStats{};
    case TailWindowKind::receipts:
        return receipt_store_ ? receipt_store_->log.cache_stats() : detail::ReadThroughCacheStats{};
    case TailWindowKind::chain_segments:
        return chain_segments_ ? chain_segments_->index.cache_stats() : detail::ReadThroughCacheStats{};
    }
    return {};
}

// Mostly there is room already. This stands in its callers, so what a change doesn't need
// costs it nothing.
[[gnu::always_inline]] inline void WorkingRequestCore::seal_direct(
        std::size_t events, bool push_live, bool add_receipt,
        uint64_t issued_incarnation, bool chain_segment) {
    assert(epoch_ < std::numeric_limits<uint64_t>::max() - 1 && "the step has asked for both of its epochs");
    // The journal's room first: it may write its oldest resident events to an
    // external page, which is a logical no-op, so a later refusal below leaves
    // the core as it was. Mostly there is room for everything already.
    if (!journal_->has_room(events)) {
        if (journal_->all_noted()) make_events();
        journal_->make_room(events);
    }
    if (add_receipt) {
        ensure_receipt_store();
        receipt_store_->log.make_room();
    }
    if (chain_segment) {
        ensure_chain_segments();
        chain_segments_->index.make_room();
    }
    // index_committed's two rows: an incarnation opens at most one issued
    // range and names at most one successor root.
    if (issued_incarnation) {
        if (issued_open_.second + 1 != issued_incarnation) reserve_issued(issued_incarnation);
        if (successor_roots_ && successor_roots_->slab) {
            // Only replacements root a newly issued incarnation.
            successor_roots_->next_adds_root = !push_live;
        }
        if (!successor_roots_ || !successor_roots_->has_room()) reserve_successor_root();
    }
    // The book's own room, last: when live_ is at its bound resident rows
    // move to the external table, so a refusal above leaves the book and the
    // epoch as they were.
    if (push_live) {
        if (live_.size() >= kBookMax) make_book_room();
        live_.room(issued_incarnation);
    } else if (issued_incarnation) {
        live_.room_to_renumber(issued_incarnation);
    }
    ++epoch_;
}

// Called after reset and before the first callback. Construct the fixed tail
// here, so bounded operations neither allocate a helper nor create a file.
void WorkingRequestCore::bind_scratch_slab(
        const std::shared_ptr<::pineforge::detail::ScratchSlab>& slab) {
    if (slab) {
        successor_roots_ = std::make_shared<SuccessorRootIndex>(
            slab, tail_window_config().successor_root_rows,
            tail_cache_capacity(TailWindowKind::successor_roots));
    } else if (successor_roots_ && successor_roots_->slab) {
        successor_roots_.reset();
    }
}

void WorkingRequestCore::set_successor_roots_directory(const std::string& directory) {
    if (!successor_roots_)
        successor_roots_ = std::make_shared<SuccessorRootIndex>(
            tail_window_config().successor_root_rows,
            tail_cache_capacity(TailWindowKind::successor_roots));
    successor_roots_->set_directory(directory);
    // The journal's pages, the group-effect keys, the long chains' id lists
    // and the working book's spilled rows spill beside the successor roots;
    // the journal store keeps the name for the stores created later.
    if (journal_) {
        journal_->set_directory(directory);
        if (journal_->cohort_index) journal_->cohort_index->set_directory(directory);
        journal_->cohort_prefix.file.set_directory(directory);
        journal_->cohort_directory = directory;
    }
    if (receipt_store_) receipt_store_->log.set_directory(directory);
    if (chain_segments_) chain_segments_->set_directory(directory);
    if (book_spill_) book_spill_->set_directory(directory);
}

// Where a store created now spills: the directory set_successor_roots_directory
// named (empty: TMPDIR, then /tmp). The journal store keeps it, so that the
// core itself holds no string for it and binding a scratch slab (which swaps
// the successor-root index) cannot lose it.
const std::string& WorkingRequestCore::scratch_directory() const noexcept {
    static const std::string none;
    return journal_ ? journal_->where : none;
}

void WorkingRequestCore::reserve_successor_root() {
    if (!successor_roots_)
        successor_roots_ = std::make_shared<SuccessorRootIndex>(
            tail_window_config().successor_root_rows,
            tail_cache_capacity(TailWindowKind::successor_roots));
    successor_roots_->prepare_append(issued_open_.second);
}

// An order that replaces none has no part in the turns of those that do.
[[gnu::always_inline]] inline void WorkingRequestCore::end_successor_turn(uint64_t newest) noexcept {
    assert(successor_roots_ && "seal_direct makes it before a number is issued");
    successor_roots_->end_turn(newest);
}

[[gnu::always_inline]] inline void WorkingRequestCore::index_successor_root(
        const RequestDefinition& issued, uint64_t newest) noexcept {
    assert(successor_roots_ && "seal_direct makes it before a number is issued");
    auto& roots = *successor_roots_;
    const uint64_t incarnation = issued.handle.incarnation;
    if (!issued.root || newest + 1 != incarnation) roots.end_turn(newest);
    if (issued.root)
        roots.append(incarnation, issued.predecessor->incarnation, issued.root->incarnation, newest);
}

std::optional<uint64_t> WorkingRequestCore::successor_root(uint64_t incarnation) const {
    if (!successor_roots_) return std::nullopt;
    successor_roots_->settle(issued_open_.second);
    return successor_roots_->find(incarnation);
}

// The consumer folds at commit and pins every queued cause before retiring the
// journal. Its actual watermark also respects deferred chains, so only the
// cause-sorted prefix at or below retired_through_ is no longer askable
// (receipts_first_above / apply_receipt_base, called by retire_history). The
// base preserves absolute receipt indices and the already-folded total; RAM
// holds only the resident tail, and a pinned journal's older keys sit in the
// external log.

RequestHandle OpeningMembership::read_external(const OpeningReadback& external, std::uint64_t i) {
    RequestHandle handle;
    if (with_opening_failure([&] { return external.opening_at(i, handle); }) != ReadStatus::ok)
        detail::raise_scratch_io_error(EIO, "native opening membership read");
    return handle;
}

void WorkingRequestCore::carry_live_read_failure(std::exception_ptr failure) const noexcept {
    if (carry_book_read_failure(failure)) return;
    // Frozen openings can require a backing read even on a resident row.
    // The instance binding keeps the first failure until the core is reset.
    if (!instance_ || !failure) std::terminate();
    if (!instance_->resident_read_failure) instance_->resident_read_failure = std::move(failure);
}

// One call for both, because a host asks at the end of every bar.
bool WorkingRequestCore::history_exceeds(std::size_t rows) const noexcept {
    return journal_ && (journal_->end - history_base_ > rows || journal_->pages.size() != 0);
}

}  // inline namespace native_order_v9
}  // namespace pineforge::native_order

namespace pineforge {
inline namespace engine_script_run_v23 {
namespace {
bool reader_visible(const native_order::LiveRequest& live) noexcept {
    const auto* wait = std::get_if<native_order::WaitForApplied>(&live.request().owner);
    return !wait || wait->visibility != native_order::NativeArmVisibility::PendingUntilArmed
        || !std::holds_alternative<native_order::Wait>(live.authority);
}
}

detail::ScratchStatus NativeStrategyHost::visit_native_working_requests(
        void* context, bool (*visitor)(void*, const NativeWorkingRequest&)) const {
    if (!visitor) return detail::ScratchStatus::programming_error;
    // A fresh host has no book. Do not instantiate its lazy consumer merely
    // to answer an empty read.
    if (!execution_consumer_slot_.ptr) return detail::ScratchStatus::ok;
    const auto& consumer = as_native_consumer(*execution_consumer_slot_.ptr);
    std::size_t queued = 0;
    // What stands beside the requests in their queue comes in between, by its number.
    std::vector<NativeWorkingRequest> others;
    consumer.list_others(others);
    auto next = others.cbegin();
    const auto visit_others = [&](std::uint64_t before) {
        while (next != others.cend() && next->definition->handle.incarnation < before)
            if (!visitor(context, *next++)) return false;
        return true;
    };
    for (const auto& live : consumer.request_core().live()) {
        const auto ahead = queued;
        queued += NativeExecutionConsumer::in_queue(live);
        if (!reader_visible(live)) continue;
        if (!visit_others(live.priority())) return detail::ScratchStatus::cancelled;
        const NativeWorkingRequest row{live.definition, consumer.remaining_now(live, ahead),
                                       consumer.trail_now(live, ahead)};
        if (!visitor(context, row)) return detail::ScratchStatus::cancelled;
    }
    return visit_others(std::numeric_limits<std::uint64_t>::max()) ? detail::ScratchStatus::ok
                                                                   : detail::ScratchStatus::cancelled;
}

void NativeStrategyHost::native_visit_working_requests(
        void* context, void (*visitor)(void*, const NativeWorkingRequest&)) const {
    if (!visitor) throw std::invalid_argument("null native working visitor");
    struct Call { void* context; void (*visitor)(void*, const NativeWorkingRequest&); };
    Call call{context, visitor};
    visit_native_working_requests(&call, [](void* context, const NativeWorkingRequest& row) {
        const auto& call = *static_cast<Call*>(context);
        call.visitor(call.context, row);
        return true;
    });
}

std::optional<NativeWorkingRequest> NativeStrategyHost::native_working_request(
        const native_order::RequestHandle& handle) const {
    if (!execution_consumer_slot_.ptr) return std::nullopt;
    const auto& consumer = as_native_consumer(*execution_consumer_slot_.ptr);
    const auto live = consumer.request_core().hold_live(handle);
    if (live) {
        if (!reader_visible(*live)) return std::nullopt;
        return NativeWorkingRequest{live->definition, consumer.remaining_now(*live), consumer.trail_now(*live)};
    }
    std::vector<NativeWorkingRequest> others;
    consumer.list_others(others);
    for (auto& row : others)
        if (row.definition->handle == handle) return std::move(row);
    return std::nullopt;
}

detail::ScratchStatus NativeStrategyHost::visit_native_open_lots(
        double mark, void* context, bool (*visitor)(void*, const NativeOpenLotView&)) const {
    if (!visitor) return detail::ScratchStatus::programming_error;
    if (pyramid_entries_.empty()) return detail::ScratchStatus::ok;
    NativeExecutionConsumer::note_question(*this);
    mark = position_mark(mark);
    const bool is_long = position_side_ != PositionSide::SHORT;
    const double point_value = syminfo_.pointvalue;
    const double fx = active_account_currency_fx();
    for (std::size_t i = 0; i < pyramid_entries_.size(); ++i) {
        const auto& lot = pyramid_entries_[i];
        NativeOpenLotView row;
        row.ordinal = i;
        row.entry_incarnation = lot.entry_incarnation;
        row.cycle = position_cycle_seq_;
        row.side = is_long ? native_order::Side::Long : native_order::Side::Short;
        row.entry_label = lot.entry_id;
        row.entry_comment = lot.entry_comment;
        row.entry_time_ms = lot.time;
        row.entry_bar_index = lot.entry_bar_index;
        row.entry_price = lot.price;
        row.signed_units = is_long ? lot.qty : -lot.qty;
        row.entry_commission = open_entry_commission(lot);
        row.mark = mark;
        double favorable = lot.max_runup;
        double adverse = lot.max_drawdown;
        if (std::isfinite(mark)) {
            const double move = (is_long ? (mark - lot.price) : (lot.price - mark)) * lot.qty;
            row.unrealized_pnl = lot_profit(lot.price, mark, lot.qty, is_long, fx)
                - row.entry_commission;
            favorable = std::max(favorable, move);
            adverse = std::max(adverse, -move);
        }
        row.favorable_excursion = favorable * point_value * fx;
        row.adverse_excursion = adverse * point_value * fx;
        if (!visitor(context, row)) return detail::ScratchStatus::cancelled;
    }
    return detail::ScratchStatus::ok;
}

void NativeStrategyHost::native_visit_open_lots(
        double mark, void* context, void (*visitor)(void*, const NativeOpenLotView&)) const {
    if (!visitor) throw std::invalid_argument("null native lot visitor");
    struct Call { void* context; void (*visitor)(void*, const NativeOpenLotView&); };
    Call call{context, visitor};
    visit_native_open_lots(mark, &call, [](void* context, const NativeOpenLotView& row) {
        const auto& call = *static_cast<Call*>(context);
        call.visitor(call.context, row);
        return true;
    });
}

detail::ScratchStatus NativeStrategyHost::visit_native_open_lot_values(
        void* context, bool (*visitor)(void*, std::uint64_t, double, double)) const {
    if (!visitor) return detail::ScratchStatus::programming_error;
    const bool is_long = position_side_ != PositionSide::SHORT;
    for (const auto& lot : pyramid_entries_.raw()) {
        if (!visitor(context, lot.entry_incarnation, lot.price, is_long ? lot.qty : -lot.qty))
            return detail::ScratchStatus::cancelled;
    }
    return detail::ScratchStatus::ok;
}
} // inline namespace engine_script_run_v23
} // namespace pineforge

// How the journal of requests is saved: its state is known here only.
#include "save_journal.hpp"
