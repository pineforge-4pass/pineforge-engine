#include "engine_internal.hpp"
#include "engine_settlement_stage.hpp"
#include "engine_value_invalid.hpp"
#include "native_execution_consumer.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace pineforge {
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
namespace internal {
namespace {
thread_local double (*execution_value_fixture)(const char*, double) = nullptr;
thread_local std::int64_t (*execution_counter_fixture)(const char*, std::int64_t) = nullptr;
}
void fixture_execution_values(double (*fixture)(const char*, double)) noexcept {
    execution_value_fixture = fixture;
}
void fixture_execution_counters(
        std::int64_t (*fixture)(const char*, std::int64_t)) noexcept {
    execution_counter_fixture = fixture;
}
}
#endif
namespace {
// The fused settlement's test switch and probe (internal::set_fused_settlement,
// internal::count_settlement_paths; the compact context reads). A run only reads the
// mode: the shipped one is 0, fused and uncounted.
constexpr unsigned kSettlementStagedOnly = 1u;
constexpr unsigned kSettlementCounting = 2u;
std::atomic<unsigned> settlement_path_mode{0u};
std::atomic<std::uint64_t> settlement_path_fused[internal::kSettlementEntries];
std::atomic<std::uint64_t> settlement_path_staged[internal::kSettlementEntries];

// Both admission and the projected account value the resolved quote itself.
double settlement_notional(double units, double price, double point_value, double fx) noexcept {
    return units * std::abs(price) * point_value * fx;
}

double checked_modeled_execution_commission(double value) {
    if (!std::isfinite(value)) {
        engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                              EngineValueReason::numeric_overflow);
    }
    return value;
}

#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
double fixture_execution_value(const char* site, double value) {
    return internal::execution_value_fixture
        ? internal::execution_value_fixture(site, value) : value;
}
std::int64_t fixture_execution_counter(const char* site, std::int64_t value) {
    return internal::execution_counter_fixture
        ? internal::execution_counter_fixture(site, value) : value;
}
#endif

template<class T>
void reserve_effects(std::vector<T>& values, size_t extra) {
    if (extra > values.max_size() - values.size())
        throw std::length_error("execution effect capacity exhausted");
    const size_t required = values.size() + extra;
    if (required <= values.capacity()) return;
    const size_t grown = values.capacity() > values.max_size() / 2
        ? values.max_size() : values.capacity() * 2;
    values.reserve(std::max(required, grown));
}

void reserve_effects(TradeLedger& values, size_t extra) {
    if (extra > std::numeric_limits<size_t>::max() - values.size())
        throw std::length_error("execution effect capacity exhausted");
    const size_t resident = values.size() - values.base();
    values.reserve(resident + extra);
}

struct CloseScopeInspection {
    execution::Status status = execution::Status::Applied;
    double held = 0.0;
};

// Called only after ordinary price/quantity/book validation. This value is
// local to the synchronous call and grants no saved allocation authority.
CloseScopeInspection inspect_close_scope(
        const execution::CloseScope& scope, const execution::Action& action,
        int64_t current_cycle, const std::vector<PyramidEntry>& lots,
        double whole_book_held) {
    if (std::holds_alternative<execution::Book>(scope))
        return {execution::Status::Applied, whole_book_held};
    const auto* exposure = std::get_if<execution::OpeningExposure>(&scope);
    if (!exposure || exposure->incarnation == 0 || exposure->cycle <= 0
        || exposure->cycle != current_cycle
        || (!std::holds_alternative<execution::Flatten>(action)
            && !std::holds_alternative<order_action::Reduce>(action)))
        return {execution::Status::InvalidCloseTarget};
    double held = 0.0;
    for (const auto& lot : lots) {
        if (lot.entry_incarnation == exposure->incarnation) held += lot.qty;
    }
    if (held == 0.0) return {execution::Status::InvalidCloseTarget};
    if (!std::isfinite(held)) return {execution::Status::InvalidBook};
    return {execution::Status::Applied, held};
}

CloseScopeInspection inspect_selected_opening_set(
        const execution::SelectedOpeningSet& selection,
        const execution::Action& action,
        int64_t current_cycle, const std::vector<PyramidEntry>& lots,
        std::unordered_set<std::uint64_t>& ids_out) {
    ids_out.clear();
    if (std::holds_alternative<order_action::Transact>(action)
        || selection.cycle <= 0 || selection.cycle != current_cycle
        || selection.incarnations.empty())
        return {execution::Status::InvalidCloseTarget};
    std::unordered_set<std::uint64_t> live;
    live.reserve(lots.size());
    for (const auto& lot : lots) live.insert(lot.entry_incarnation);
    ids_out.reserve(selection.incarnations.size());
    for (const auto id : selection.incarnations) {
        if (id == 0 || !ids_out.insert(id).second
            || live.find(id) == live.end()) {
            ids_out.clear();
            return {execution::Status::InvalidCloseTarget};
        }
    }
    double held = 0.0;
    for (const auto& lot : lots) {
        if (ids_out.count(lot.entry_incarnation) == 0) continue;
        held += lot.qty;
        if (!std::isfinite(held)) {
            ids_out.clear();
            return {execution::Status::InvalidBook};
        }
    }
    if (held == 0.0) {
        ids_out.clear();
        return {execution::Status::InvalidCloseTarget};
    }
    return {execution::Status::Applied, held};
}

bool selected_for_close(const execution::CloseScope& scope,
                        const PyramidEntry& lot) {
    if (std::holds_alternative<execution::Book>(scope)) return true;
    const auto* exposure = std::get_if<execution::OpeningExposure>(&scope);
    return exposure && lot.entry_incarnation == exposure->incarnation;
}

struct CloseSplit {
    execution::Status status = execution::Status::Applied;
    double amount = 0.0;
    double kept = 0.0;
};

// Identical FIFO arithmetic for inspection and commit. Book callers pass
// their original request unchanged; selected reductions pass the request
// capped to selected exposure, independently of unrelated physical lots.
//
// A reduction closes whole every lot its rest exceeds, and recomputes the rest
// from the binary64 sum closed so far, C. The lot it ends in -- the first lot
// its rest r = fl(requested - C) does not exceed, or a whole lot whose sum
// reaches the request -- closes r and keeps fl(qty - r) > 0, or closes whole
// when r is its full size. The close is then charged exactly the request:
// closed is `requested`, not fl(C + r). That sum can land one ulp either side
// of the request, and then no binary64 r' has fl(C + r') == requested either
// (C + r is a tie on the request's grid that rounds to an even neighbour), so
// no row can be chosen to add up to it; above, the split was refused, and
// below, a 2^-51 rest was left over. A sum that is the request is unchanged.
// A whole lot whose sum falls short is not where the request ends: the rest
// beyond it is real, and the walk goes on (the exact-sum opening rule).
//
// One exception to closing r: when the lot's full size brings the sum exactly
// to the request, fl(C + qty) == requested -- the request is the binary64 sum
// of the lots through this one, as a close of the book's own held total or of
// a FIFO prefix of it is -- the lot closes whole even if r comes out below its
// size. A binary64 then brings C to the request, so fl(C + r) does too (the
// tie above is the only way it misses): both splits add up to the request and
// differ only by fl(qty - r), at most one ulp of it -- the rounding of
// requested - C or of the request itself, not a quantity the request asked to
// keep. Kept, it was a dust lot, and a dust position after a close of the
// whole book. The rows are now the whole lots and add up to the request;
// closed, remaining and every other lot are what the walk gave before
// (the exact-sum closing rule).
CloseSplit next_close_split(const PyramidEntry& lot, bool closes, bool flatten,
                            double requested, double& closed, double& remaining) {
    const double amount = !closes ? 0.0
        : flatten ? lot.qty : std::min(lot.qty, remaining);
    if (amount == 0.0) return {execution::Status::Applied, 0.0, lot.qty};
    const double kept = lot.qty - amount;
    const double next_closed = closed + amount;
    if (!std::isfinite(next_closed) || kept == lot.qty
        || (!flatten && closed != 0.0
            && (next_closed == closed || next_closed == amount)))
        return {execution::Status::UnrepresentableQuantity};
    if (!flatten) {
        if (next_closed > requested || (next_closed < requested && kept != 0.0)) {
            closed = requested;
            remaining = 0.0;
            return {execution::Status::Applied, amount, kept};
        }
        // Here a kept part means next_closed == requested.
        if (kept != 0.0 && closed + lot.qty == requested) {
            closed = requested;
            remaining = 0.0;
            return {execution::Status::Applied, lot.qty, 0.0};
        }
        const double next_remaining = requested - next_closed;
        if (next_remaining == remaining)
            return {execution::Status::UnrepresentableQuantity};
        remaining = next_remaining;
    }
    closed = next_closed;
    return {execution::Status::Applied, amount, kept};
}

// The same walk under a declared quantity tolerance t > 0
// (NativeRunSpec::quantity_tolerance): two quantities within t of each other
// are one quantity. A close that comes within t of a FIFO boundary -- the
// binary64 sum of the scope's lots through one of them -- ends at that
// boundary, and a lot of at most t that binary64 cannot take off the rest or
// the running sum closes whole with the close that reaches it. Each such end
// is charged the request, as a split its rows cannot add up to is (above):
//   - the lot the request ends in would keep at most t: it closes whole;
//   - a rest above zero and at most t is left after a whole lot, and the next
//     member lot is larger than t: the walk ends before it, untouched; a next
//     lot of at most t closes whole instead (the rule above), so a dust lot
//     behind the boundary is taken, not left; after the scope's last lot the
//     caller ends the walk the same way (LotRemainder::finish);
//   - a whole lot of at most t that cannot move the rest or the running sum,
//     or a running sum of at most t that this lot's close absorbs -- the dust
//     lot a close meets at the head of a book -- closes whole, and the walk
//     goes on.
// What stays refused is what no tolerance turns into a quantity: a rest below
// half an ulp of the first lot it meets (a request of at most t, or a lot far
// larger than the rest), and a rest or running sum above t that a lot absorbs.
// Zero is not a boundary to snap to: a request of at most t closes what it
// asks of a larger lot, or is refused (the representable-quantity refusal change).
CloseSplit tolerant_close_split(const PyramidEntry& lot, double requested,
                                double tolerance, double& closed, double& remaining) {
    if (remaining == 0.0) return {execution::Status::Applied, 0.0, lot.qty};
    if (closed != 0.0 && remaining <= tolerance && lot.qty > tolerance) {
        closed = requested;
        remaining = 0.0;
        return {execution::Status::Applied, 0.0, lot.qty};
    }
    double amount = std::min(lot.qty, remaining);
    double kept = lot.qty - amount;
    const bool snaps_whole = kept != 0.0 && kept <= tolerance;
    if (snaps_whole) {
        amount = lot.qty;
        kept = 0.0;
    }
    const bool dust_lot = amount == lot.qty && lot.qty <= tolerance;
    const double next_closed = closed + amount;
    if (!std::isfinite(next_closed) || kept == lot.qty
        || (closed != 0.0 && next_closed == closed && !dust_lot)
        || (closed != 0.0 && next_closed == amount && closed > tolerance))
        return {execution::Status::UnrepresentableQuantity};
    if (snaps_whole) {
        closed = requested;
        remaining = 0.0;
        return {execution::Status::Applied, amount, kept};
    }
    if (next_closed > requested || (next_closed < requested && kept != 0.0)) {
        closed = requested;
        remaining = 0.0;
        return {execution::Status::Applied, amount, kept};
    }
    if (kept != 0.0 && closed + lot.qty == requested) {
        closed = requested;
        remaining = 0.0;
        return {execution::Status::Applied, lot.qty, 0.0};
    }
    const double next_remaining = requested - next_closed;
    if (next_remaining == remaining && !dust_lot)
        return {execution::Status::UnrepresentableQuantity};
    remaining = next_remaining;
    closed = next_closed;
    return {execution::Status::Applied, amount, kept};
}

// Count the order once and spend its steps in FIFO order. Whole lots keep
// their booked quantities. Counts determine which lots survive. A reversal
// opens only the part of the order left after the booked closes.
// Only an order on the step grid is counted; rounding noise within the grid
// test still counts as on it. An order really off the grid (a whole off-grid
// lot, or a size the terms admit off the grid) takes the exact walk. So
// does a book with any fractional lot, from the start of the walk.
class LotRemainder {
public:
    static double step(const IExecutionConsumer* consumer) {
        const auto* spec = consumer ? as_native_consumer(*consumer).state_spec() : nullptr;
        return spec ? spec->quantity_grid.value_or(0.0) : 0.0;
    }

    static order_action::BookSteps counts(double requested, double step,
            const std::vector<PyramidEntry>& lots, const execution::CloseScope& scope,
            const std::unordered_set<std::uint64_t>* selected = nullptr) {
        if (!order_action::on_quantity_grid(requested, step)) return {};
        return order_action::BookSteps::from(lots, step, [&](const PyramidEntry& lot) {
            return selected ? selected->count(lot.entry_incarnation) != 0
                            : selected_for_close(scope, lot);
        });
    }

    LotRemainder(double requested, order_action::BookSteps book)
        : balance_(requested, book.step()) {}

    CloseSplit take(const PyramidEntry& lot, bool closes, bool flatten, double requested,
                    double tolerance, double& closed, double& remaining) {
        if (!closes || flatten)
            return next_close_split(lot, closes, flatten, requested, closed, remaining);
        if (!balance_.counted()) {
            if (tolerance > 0.0)
                return tolerant_close_split(lot, requested, tolerance, closed, remaining);
            return next_close_split(lot, closes, flatten, requested, closed, remaining);
        }
        if (!balance_.unspent()) return {execution::Status::Applied, 0.0, lot.qty};
        const double amount = balance_.take(lot.qty, requested, closed);
        return {execution::Status::Applied, amount, balance_.kept()};
    }

    void finish(double tolerance, bool closes, bool flatten, double requested,
                double& closed, double& remaining) const {
        if (!closes || flatten) return;
        if (balance_.counted()) {
            remaining = order_action::StepBalance::uncharged(requested, closed);
        } else if (tolerance > 0.0 && closed != 0.0 && remaining > 0.0
                   && remaining <= tolerance) {
            closed = requested;
            remaining = 0.0;
        }
    }

    // Only continuous units carry the low part of the original addition.
    static double opening(const order_action::Transact& flow, double remaining, bool counted) {
        return counted ? remaining : flow.opening_magnitude(remaining);
    }

private:
    order_action::StepBalance balance_;
};

execution::AccountEffectProjection invalid_projection(execution::Status status) {
    execution::AccountEffectProjection out;
    out.status = status;
    return out;
}

// ab9714be:src/engine_execution.cpp:264/:355 — native default of
// validate_source_lifecycle: a non-empty lifecycle is InvalidLifecycle,
// checked after book validation and before selection/allocation.
bool nonempty_lifecycle_refused(const execution::LifecycleEffects* lifecycle) {
    return lifecycle && (lifecycle->pre_close || !lifecycle->removals.empty());
}
} // namespace

namespace internal {
void set_fused_settlement(bool enabled) noexcept {
    if (enabled) {
        settlement_path_mode.fetch_and(~kSettlementStagedOnly, std::memory_order_relaxed);
    } else {
        settlement_path_mode.fetch_or(kSettlementStagedOnly, std::memory_order_relaxed);
    }
}

void count_settlement_paths(bool enabled) noexcept {
    if (!enabled) {
        settlement_path_mode.fetch_and(~kSettlementCounting, std::memory_order_relaxed);
        return;
    }
    for (int entry = 0; entry < kSettlementEntries; ++entry) {
        settlement_path_fused[entry].store(0, std::memory_order_relaxed);
        settlement_path_staged[entry].store(0, std::memory_order_relaxed);
    }
    settlement_path_mode.fetch_or(kSettlementCounting, std::memory_order_relaxed);
}

SettlementPathCounts settlement_path_counts() noexcept {
    SettlementPathCounts counts;
    for (int entry = 0; entry < kSettlementEntries; ++entry) {
        counts.fused[entry] = settlement_path_fused[entry].load(std::memory_order_relaxed);
        counts.staged[entry] = settlement_path_staged[entry].load(std::memory_order_relaxed);
    }
    return counts;
}
} // namespace internal


// Only this synchronous call's prospective closes; never stored on the engine
// or returned as authority to apply an earlier inspection/projection.
struct BacktestEngine::NativeSettlementRows {
    std::vector<Trade> closed_trades;
};


bool BacktestEngine::NativeSettlementStage::OneLot::admit(
        const BacktestEngine& engine, internal::SettlementEntry entry,
        const execution::Action& action, const execution::Fill& fill,
        const execution::CloseScope& book_or_opening,
        const execution::SelectedOpeningSet* selected,
        const execution::LifecycleEffects* lifecycle, double quote_fx) {
    const unsigned mode = settlement_path_mode.load(std::memory_order_relaxed);
    const bool fused = (mode & kSettlementStagedOnly) == 0 && !selected
        && stage(engine, action, fill, book_or_opening, lifecycle, quote_fx);
    if (mode & kSettlementCounting) count(entry, fused);
    return fused;
}

bool BacktestEngine::NativeSettlementStage::OneLot::admit(
        const BacktestEngine& engine, internal::SettlementEntry entry,
        const execution::ReverseTo& reversal, const execution::Fill& fill,
        const execution::LifecycleEffects* lifecycle, double quote_fx) {
    const unsigned mode = settlement_path_mode.load(std::memory_order_relaxed);
    const bool fused = (mode & kSettlementStagedOnly) == 0
        && stage(engine, reversal, fill, lifecycle, quote_fx);
    if (mode & kSettlementCounting) count(entry, fused);
    return fused;
}

void BacktestEngine::NativeSettlementStage::OneLot::count(
        internal::SettlementEntry entry, bool fused) noexcept {
    auto& counts = fused ? settlement_path_fused : settlement_path_staged;
    counts[static_cast<int>(entry)].fetch_add(1, std::memory_order_relaxed);
}

bool BacktestEngine::NativeSettlementStage::OneLot::stage(
        const BacktestEngine& engine, const execution::Action& action,
        const execution::Fill& fill, const execution::CloseScope& book_or_opening,
        const execution::LifecycleEffects* lifecycle, double quote_fx) {
    using execution::Status;
    const auto& lots = engine.pyramid_entries_;
    if (lots.size() > 1) return false;
    if (!std::isfinite(fill.price)) return false;
    if (fill.commission_account && !std::isfinite(*fill.commission_account)) return false;
    const bool flatten = std::holds_alternative<execution::Flatten>(action);
    const auto* reduce = std::get_if<order_action::Reduce>(&action);
    const auto* transact = std::get_if<order_action::Transact>(&action);
    const double requested = reduce ? reduce->units
        : transact ? std::abs(transact->signed_units) : 0.0;
    if (!std::isfinite(requested) || (reduce && requested < 0.0)) return false;
    double held = 0.0;
    if (engine.validate_native_settlement_book(held) != Status::Applied) return false;
    if (nonempty_lifecycle_refused(lifecycle)) return false;
    // An opening scope holds what its lot holds, and a scoped reduction asks
    // for no more than that; the Book scope holds the whole book.
    const auto selection = inspect_close_scope(
        book_or_opening, action, engine.position_cycle_seq_, lots, held);
    if (selection.status != Status::Applied) return false;
    const bool scoped = std::holds_alternative<execution::OpeningExposure>(book_or_opening);
    const double allocation_requested = scoped && reduce
        ? std::min(requested, selection.held) : requested;
    const double signed_held = engine.position_side_ == PositionSide::SHORT
        ? -selection.held : selection.held;
    if (!flatten && requested == 0.0) return false;
    if ((flatten || reduce) && lots.empty()) return false;
    const double step = LotRemainder::step(engine.execution_consumer_slot_.ptr.get());
    const auto book = LotRemainder::counts(requested, step, lots, book_or_opening);
    if (reduce && !order_action::plan(signed_held, order_action::Reduce{allocation_requested}, book))
        return false;
    if (transact && !order_action::plan(signed_held, *transact, book)) return false;

    incoming = transact && transact->signed_units < 0.0
        ? PositionSide::SHORT : PositionSide::LONG;
    const bool opposite = transact && engine.position_side_ != PositionSide::FLAT
        && engine.position_side_ != incoming;
    was_long = engine.position_side_ == PositionSide::LONG;
    double remaining = allocation_requested;
    if (!lots.empty()) {
        const bool closes_member = (flatten || reduce || opposite)
            && selected_for_close(book_or_opening, lots.front());
        const double tolerance = engine.native_quantity_tolerance_;
        LotRemainder rest(allocation_requested, book);
        const auto split = rest.take(lots.front(), closes_member, flatten,
                                     allocation_requested, tolerance, closed, remaining);
        // An addition keeps the lot whole and a partial close keeps a part of
        // it: both leave a survivor, which is the chain's.
        if (split.status != Status::Applied || split.amount == 0.0 || split.kept != 0.0)
            return false;
        rest.finish(tolerance, closes_member, flatten, allocation_requested, closed, remaining);
        closes = true;
        closing = split.amount;
    }
    // A Ready stage of this shape closes the lot or opens: it has an effect.
    opening = !transact ? 0.0 : opposite
        ? LotRemainder::opening(*transact, remaining, book.step() > 0.0)
        : requested;
    return finish(engine, fill, quote_fx);
}

bool BacktestEngine::NativeSettlementStage::OneLot::stage(
        const BacktestEngine& engine, const execution::ReverseTo& reversal,
        const execution::Fill& fill, const execution::LifecycleEffects* lifecycle,
        double quote_fx) {
    using execution::Status;
    const auto& lots = engine.pyramid_entries_;
    if (lots.size() != 1) return false;
    if (!std::isfinite(fill.price)) return false;
    if (fill.commission_account && !std::isfinite(*fill.commission_account)) return false;
    if (!std::isfinite(reversal.signed_units) || reversal.signed_units == 0.0) return false;
    double held = 0.0;
    if (engine.validate_native_settlement_book(held) != Status::Applied) return false;
    if (nonempty_lifecycle_refused(lifecycle)) return false;
    incoming = reversal.signed_units < 0.0 ? PositionSide::SHORT : PositionSide::LONG;
    if (engine.position_side_ == PositionSide::FLAT || engine.position_side_ == incoming)
        return false;
    was_long = engine.position_side_ == PositionSide::LONG;
    // Whole-lot Flatten allocation of the opposite lot; the opening is the
    // exact target, independently of it.
    double remaining = 0.0;
    const auto split = next_close_split(lots.front(), true, true, 0.0, closed, remaining);
    if (split.status != Status::Applied) return false;
    closes = true;
    closing = split.amount;
    opening = std::abs(reversal.signed_units);
    if (!std::isfinite(closed + opening)) return false;
    return finish(engine, fill, quote_fx);
}

bool BacktestEngine::NativeSettlementStage::OneLot::finish(
        const BacktestEngine& engine, const execution::Fill& fill, double quote_fx) {
    fx = quote_fx;
    quote(engine, fill);
    ticket = 0.0;
    const double costs[2] = {close_cost, open_cost};
    for (int index = closes ? 0 : 1; index < 2; ++index) {
        double cost = costs[index];
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        cost = fixture_execution_value("fee.one_lot.cost", cost);
#endif
        if (!std::isfinite(cost)) {
            engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                                  EngineValueReason::nonfinite);
            return false;
        }
        ticket += costs[index];
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        ticket = fixture_execution_value("fee.one_lot.sum", ticket);
#endif
        if (!std::isfinite(ticket)) {
            engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                                  EngineValueReason::numeric_overflow);
            return false;
        }
    }
    if (fill.commission_account) ticket = *fill.commission_account;
    // Nothing survives: the resulting book is the opening alone.
    after_qty = 0.0;
    if (opening > 0.0) {
        const double next = after_qty + opening;
        if (!std::isfinite(next)) return false;
        after_qty = next;
    }
    after_price = opening > 0.0 ? fill.price : 0.0;
    return true;
}

// quote_execution_commissions(closing_quantities, opening, fill, fx) for at
// most one closed quantity, into {close_cost, open_cost}.
void BacktestEngine::NativeSettlementStage::OneLot::quote(
        const BacktestEngine& engine, const execution::Fill& fill) {
    close_cost = 0.0;
    open_cost = 0.0;
    const auto native_modeled_commission = [&](double quantity) {
        if (engine.commission_type_ == CommissionType::PERCENT) {
            return checked_modeled_execution_commission(
                std::abs(fill.price) * quantity * engine.syminfo_.pointvalue
                * fx * (engine.commission_value_ / 100.0));
        }
        return checked_modeled_execution_commission(engine.calc_commission(fill.price, quantity));
    };
    if (!fill.commission_account && engine.commission_type_ != CommissionType::CASH_PER_ORDER) {
        if (closes) close_cost = native_modeled_commission(closing);
        open_cost = opening > 0.0 ? native_modeled_commission(opening) : 0.0;
        return;
    }
    double units = opening;
    if (closes) units += closing;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    units = fixture_execution_value("fee.one_lot.units", units);
#endif
    if (units == 0.0) return;
    if (!std::isfinite(units)) {
        engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                              EngineValueReason::numeric_overflow);
        open_cost = std::numeric_limits<double>::quiet_NaN();
        return;
    }
    double quoted = fill.commission_account
        ? *fill.commission_account : engine.calc_commission(fill.price, units);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    quoted = fixture_execution_value("fee.one_lot.ticket", quoted);
#endif
    if (!std::isfinite(quoted)) {
        engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
            fill.commission_account ? EngineValueReason::nonfinite
                                    : EngineValueReason::numeric_overflow);
        open_cost = std::numeric_limits<double>::quiet_NaN();
        return;
    }
    double remaining_fee = quoted;
    if (closes) {
        double share = opening == 0.0 ? remaining_fee : quoted * (closing / units);
        share = quoted >= 0.0 ? std::clamp(share, 0.0, remaining_fee)
                              : std::clamp(share, remaining_fee, 0.0);
        remaining_fee -= share;
        close_cost = share;
    }
    open_cost = opening > 0.0 ? remaining_fee : 0.0;
}

// build_native_settlement_close_rows' one row, before its exit id, comment
// and cause.
Trade BacktestEngine::NativeSettlementStage::OneLot::close_row(
        const BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context) const {
    const PyramidEntry& lot = engine.pyramid_entries_.front();
    return engine.build_close_trade_with_costs(lot, closing, fill.price, was_long,
        engine.allocated_entry_commission(lot, closing), close_cost, context);
}

execution::SettlementInspection BacktestEngine::NativeSettlementStage::OneLot::inspect(
        const BacktestEngine& engine, const execution::Fill& fill) const {
    execution::SettlementInspection out;
    out.status = execution::Status::Applied;
    out.closed_units = closed;
    out.opened_units = incoming == PositionSide::SHORT ? -opening : opening;
    out.resulting_abs_units = after_qty;
    out.resulting_lot_count = opening > 0.0 ? 1 : 0;
    out.resulting_abs_notional = settlement_notional(after_qty, fill.price,
                                                    engine.syminfo_.pointvalue, fx);
    out.current_ticket = ticket;
    out.would_open = opening > 0.0;
    out.incoming_short = incoming == PositionSide::SHORT;
    return out;
}

execution::AccountEffectProjection BacktestEngine::NativeSettlementStage::OneLot::project(
        const BacktestEngine& engine, const execution::Fill& fill, const Trade* row) const {
    using execution::Status;
    std::int64_t next_cycle = engine.next_position_cycle_seq_;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    next_cycle = fixture_execution_counter("counter.one_lot.project", next_cycle);
#endif
    if (opening > 0.0
        && (next_cycle <= 0 || next_cycle == std::numeric_limits<int64_t>::max()))
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position cycle sequence exhausted");

    std::optional<Trade> built;
    if (closes && !row) {
        execution::PhysicalExecutionContext at_rate;
        at_rate.account_fx = fx;
        built.emplace(close_row(engine, fill, at_rate));
        row = &*built;
    }
    auto sums = engine.closed_profit_sums();
    if (row) {
        // The preview stage keeps its money-only check: the staged route has no
        // full-row check before its commit stage either, and the fused and staged
        // transcripts must fail at the same step. The full-row settlement safety
        // guard (an invariant, not Pine parity) sits in OneLot::prepare below.
        if (!std::isfinite(row->pnl) || !std::isfinite(row->commission))
            return invalid_projection(Status::InvalidAccounting);
        sums.add(row->pnl);
    }
    const double realized = engine.initial_capital_ + sums.net();
    if (!std::isfinite(realized))
        return invalid_projection(Status::InvalidAccounting);

    const double account_fx = fx;
    const double pv = engine.syminfo_.pointvalue;
    // The new lot is marked at its own entry, so only its fee is open.
    const double remaining = opening > 0.0 ? open_cost : 0.0;
    const double equity = realized - remaining;
    if (!std::isfinite(remaining) || !std::isfinite(equity)
        || !std::isfinite(after_qty)
        || !std::isfinite(ticket))
        return invalid_projection(Status::InvalidAccounting);

    execution::AccountEffectProjection out;
    out.status = Status::Applied;
    out.closed_units = closed;
    out.opened_units = incoming == PositionSide::SHORT ? -opening : opening;
    out.resulting_abs_units = after_qty;
    out.resulting_lot_count = opening > 0.0 ? 1 : 0;
    out.resulting_abs_notional = settlement_notional(after_qty, fill.price, pv, account_fx);
    out.current_ticket = ticket;
    out.would_open = opening > 0.0;
    out.incoming_short = incoming == PositionSide::SHORT;
    out.realized_balance = realized;
    out.remaining_entry_cost = remaining;
    out.marked_equity = equity;
    if (out.resulting_lot_count == 0) {
        out.cycle_after = 0;
        out.signed_units_after = 0.0;
    } else {
        out.cycle_after = engine.next_position_cycle_seq_;
        out.signed_units_after = incoming == PositionSide::SHORT ? -after_qty : after_qty;
    }
    if (!std::isfinite(out.resulting_abs_notional)
        || !std::isfinite(out.signed_units_after))
        return invalid_projection(Status::InvalidAccounting);
    return out;
}

execution::Status BacktestEngine::NativeSettlementStage::OneLot::prepare(
        const BacktestEngine& engine, const Trade* row) const {
    using execution::Status;
    std::int64_t next_cycle = engine.next_position_cycle_seq_;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    next_cycle = fixture_execution_counter("counter.one_lot.prepare", next_cycle);
#endif
    if (opening > 0.0
        && (next_cycle <= 0 || next_cycle == std::numeric_limits<int64_t>::max()))
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position cycle sequence exhausted");
    if (!std::isfinite(after_qty) || !std::isfinite(after_price))
        return Status::InvalidAccounting;

    auto sums = engine.closed_profit_sums();
    if (row) {
        if (!internal::closed_row_all_finite(*row))
            return Status::InvalidAccounting;
        sums.add(row->pnl);
    }
    return sums.finite() ? Status::Applied : Status::InvalidAccounting;
}

execution::Status BacktestEngine::NativeSettlementStage::OneLot::preview(
        const BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        execution::AccountEffectProjection& account, std::vector<double>& row_pnl,
        bool reserve_rows) const {
    std::optional<Trade> row;
    if (closes) row.emplace(close_row(engine, fill, context));
    const auto readiness = prepare(engine, row ? &*row : nullptr);
    account = project(engine, fill, row && !engine.lot_excursion_hook_ ? &*row : nullptr);
    row_pnl.clear();
    if (readiness == execution::Status::Applied) {
        if (reserve_rows) row_pnl.reserve(row ? 1 : 0);
        if (row) row_pnl.push_back(row->pnl);
    }
    return readiness;
}

execution::Result BacktestEngine::NativeSettlementStage::OneLot::settle(
        BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context) const {
    std::optional<Trade> row;
    if (closes) {
        row.emplace(close_row(engine, fill, context));
        row->exit_id = fill.id;
        row->exit_comment = fill.comment;
        row->close_cause = fill.close_cause;
    }
    const Trade* rows = row ? &*row : nullptr;
    const size_t count = row ? 1 : 0;
    if (const auto status = prepare(engine, rows); status != execution::Status::Applied)
        return {status};

    // preflight_native_settlement_effects: nothing survives, so the entry
    // counter is never asked for another lot.
    engine.validate_close_trade_counters(rows, count);
    const size_t events = count + (opening > 0.0 ? 1 : 0);
    if (engine.stream_observe_actions_) {
        if (events > std::numeric_limits<uint64_t>::max() - engine.stream_action_sequence_)
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                             "stream action sequence overflow");
        reserve_effects(engine.stream_order_actions_, events);
    }
    reserve_effects(engine.trades_, count);
    if (opening > 0.0) reserve_effects(engine.pyramid_entries_, 1);

    // commit_prepared_native_settlement_stage.
    const size_t first_trade = engine.trades_.size();
    const size_t first_action = engine.stream_order_actions_.size();
    if (row) engine.record_close_trade(std::move(*row));
    if (closed > 0.0) engine.reset_position_state_to_flat();
    if (opening > 0.0) {
        PyramidEntry lot{fill.price, context.effective_time_ms, opening, fill.id,
                         context.interval_index};
        lot.entry_incarnation = fill.incarnation;
        lot.entry_comment = fill.comment;
        lot.entry_commission_account = open_cost;
        if (engine.position_side_ == PositionSide::FLAT) {
            engine.open_quoted_position(incoming, std::move(lot));
        } else {
            engine.append_quoted_lot(std::move(lot), after_qty, after_price);
        }
    }
    if (engine.stream_observe_actions_)
        engine.stream_refresh_action_metadata(first_action, first_trade);
    execution::Result applied;
    applied.status = execution::Status::Applied;
    applied.closed_units = closed;
    applied.opened_units = incoming == PositionSide::SHORT ? -opening : opening;
    applied.current_ticket = ticket;
    applied.first_trade_index = first_trade;
    applied.closed_trade_count = count;
    applied.opened_lot_incarnation = opening > 0.0 ? fill.incarnation : 0;
    return applied;
}

execution::Status BacktestEngine::validate_native_settlement_book(double& held) const {
    using execution::Status;
    held = 0.0;
    if (position_side_ != PositionSide::FLAT
        && position_side_ != PositionSide::LONG
        && position_side_ != PositionSide::SHORT)
        return Status::InvalidBook;
    if ((position_side_ == PositionSide::FLAT) != pyramid_entries_.empty())
        return Status::InvalidBook;
    for (const auto& lot : pyramid_entries_) {
        if (!std::isfinite(lot.qty) || lot.qty <= 0.0 || !std::isfinite(lot.price))
            return Status::InvalidBook;
        held += lot.qty;
        if (!std::isfinite(held)) return Status::InvalidBook;
    }
    return Status::Applied;
}

execution::Status BacktestEngine::allocate_native_settlement_closes(
        NativeSettlementStage& stage,
        const execution::CloseScope& book_or_opening,
        double& remaining) const {
    using execution::Status;
    const bool consume_selected_exactly = stage.use_selected
        && !stage.flatten
        && stage.allocation_requested == stage.selected_held;
    if (!stage.flatten || stage.scoped)
        stage.survivors.reserve(pyramid_entries_.size());
    stage.closing_indices.reserve(stage.closes ? pyramid_entries_.size() : 0);
    stage.closing_quantities.reserve(stage.closes ? pyramid_entries_.size() : 0);
    const auto book = LotRemainder::counts(stage.requested,
        LotRemainder::step(execution_consumer_slot_.ptr.get()), pyramid_entries_,
        book_or_opening, stage.use_selected ? &stage.selected_ids : nullptr);
    LotRemainder rest(stage.allocation_requested, book);
    double closed = 0.0;
    for (size_t index = 0; index < pyramid_entries_.size(); ++index) {
        const auto& lot = pyramid_entries_[index];
        const bool member = stage.use_selected
            ? stage.selected_ids.count(lot.entry_incarnation) != 0
            : selected_for_close(book_or_opening, lot);
        const auto split = rest.take(
            lot, stage.closes && member,
            stage.flatten || consume_selected_exactly,
            stage.allocation_requested, native_quantity_tolerance_, closed, remaining);
        if (split.status != Status::Applied) return split.status;
        if (split.amount == 0.0) {
            stage.survivors.push_back(lot);
            continue;
        }
        stage.closing_indices.push_back(index);
        stage.closing_quantities.push_back(split.amount);
        if (split.kept > 0.0) {
            auto survivor = lot;
            const double scale = split.kept / lot.qty;
            survivor.qty = split.kept;
            survivor.max_runup *= scale;
            survivor.max_drawdown *= scale;
            // A sampled copy (NaN when there is none) scales with it.
            survivor.sampled_max_runup *= scale;
            survivor.sampled_max_drawdown *= scale;
            survivor.entry_commission_account = open_entry_commission(lot)
                - allocated_entry_commission(lot, split.amount);
            stage.survivors.push_back(std::move(survivor));
        }
    }
    rest.finish(native_quantity_tolerance_, stage.closes, stage.flatten || consume_selected_exactly,
                stage.allocation_requested, closed, remaining);
    stage.closed = closed;
    return Status::Applied;
}

void BacktestEngine::stage_native_settlement(
        NativeSettlementStage& stage,
        const execution::Action& action,
        const execution::Fill& fill,
        execution::CloseScope book_or_opening,
        const execution::SelectedOpeningSet* selected,
        const execution::LifecycleEffects* lifecycle, double fx) const {
    using execution::Status;
    stage = NativeSettlementStage{};
    stage.fx = fx;
    auto fail = [&](Status status) {
        stage.phase = NativeSettlementStage::Phase::Invalid;
        stage.status = status;
    };
    auto no_effect = [&]() {
        stage.phase = NativeSettlementStage::Phase::NoEffect;
        stage.status = fill.commission_account && *fill.commission_account != 0.0
            ? Status::InvalidAccounting : Status::NoEffect;
    };

    if (!std::isfinite(fill.price)) { fail(Status::InvalidPrice); return; }
    if (fill.commission_account && !std::isfinite(*fill.commission_account)) {
        fail(Status::InvalidAccounting);
        return;
    }

    stage.flatten = std::holds_alternative<execution::Flatten>(action);
    const auto* reduce = std::get_if<order_action::Reduce>(&action);
    const auto* transact = std::get_if<order_action::Transact>(&action);
    stage.requested = reduce ? reduce->units
        : transact ? std::abs(transact->signed_units) : 0.0;
    if (!std::isfinite(stage.requested) || (reduce && stage.requested < 0.0)) {
        fail(Status::InvalidQuantity);
        return;
    }
    double held = 0.0;
    if (const auto status = validate_native_settlement_book(held);
        status != Status::Applied) {
        fail(status);
        return;
    }
    if (nonempty_lifecycle_refused(lifecycle)) {
        fail(Status::InvalidLifecycle);
        return;
    }
    CloseScopeInspection selection;
    if (selected) {
        selection = inspect_selected_opening_set(
            *selected, action, position_cycle_seq_, pyramid_entries_,
            stage.selected_ids);
        stage.use_selected = true;
        stage.scoped = true;
    } else {
        selection = inspect_close_scope(
            book_or_opening, action, position_cycle_seq_, pyramid_entries_, held);
        stage.scoped = std::holds_alternative<execution::OpeningExposure>(
            book_or_opening);
    }
    if (selection.status != Status::Applied) {
        fail(selection.status);
        return;
    }
    const double signed_held = position_side_ == PositionSide::SHORT
        ? -selection.held : selection.held;
    if (!stage.flatten && stage.requested == 0.0) { no_effect(); return; }
    if ((stage.flatten || reduce) && pyramid_entries_.empty()) {
        no_effect();
        return;
    }
    const double step = LotRemainder::step(execution_consumer_slot_.ptr.get());
    const auto book = LotRemainder::counts(stage.requested, step, pyramid_entries_,
        book_or_opening, stage.use_selected ? &stage.selected_ids : nullptr);
    stage.selected_held = selection.held;
    stage.allocation_requested = stage.scoped && reduce
        ? std::min(stage.requested, book.units(selection.held)) : stage.requested;
    if (reduce && !order_action::plan(signed_held,
            order_action::Reduce{stage.allocation_requested}, book)) {
        fail(Status::UnrepresentableQuantity);
        return;
    }
    if (transact && !order_action::plan(signed_held, *transact, book)) {
        fail(Status::UnrepresentableQuantity);
        return;
    }

    stage.incoming = transact && transact->signed_units < 0.0
        ? PositionSide::SHORT : PositionSide::LONG;
    stage.opposite = transact && position_side_ != PositionSide::FLAT
        && position_side_ != stage.incoming;
    stage.closes = stage.flatten || reduce || stage.opposite;
    stage.was_long = position_side_ == PositionSide::LONG;

    double remaining = stage.allocation_requested;
    if (const auto status = allocate_native_settlement_closes(
            stage, book_or_opening, remaining); status != Status::Applied) {
        fail(status);
        return;
    }
    stage.opening = !transact ? 0.0 : !stage.opposite ? stage.requested
        : stage.survivors.empty() ? LotRemainder::opening(*transact, remaining, book.step() > 0.0)
        : remaining;
    if (stage.opening > 0.0 && stage.opposite && !stage.survivors.empty()) {
        fail(Status::UnrepresentableQuantity);
        return;
    }
    finish_native_settlement_stage(stage, fill);
}

void BacktestEngine::stage_native_settlement(
        NativeSettlementStage& stage,
        const execution::ReverseTo& reversal,
        const execution::Fill& fill,
        const execution::LifecycleEffects* lifecycle, double fx) const {
    using execution::Status;
    stage = NativeSettlementStage{};
    stage.fx = fx;
    auto fail = [&](Status status) {
        stage.phase = NativeSettlementStage::Phase::Invalid;
        stage.status = status;
    };
    if (!std::isfinite(fill.price)) { fail(Status::InvalidPrice); return; }
    if (fill.commission_account && !std::isfinite(*fill.commission_account)) {
        fail(Status::InvalidAccounting);
        return;
    }
    if (!std::isfinite(reversal.signed_units) || reversal.signed_units == 0.0) {
        fail(Status::InvalidQuantity);
        return;
    }
    double held = 0.0;
    if (const auto status = validate_native_settlement_book(held);
        status != Status::Applied) {
        fail(status);
        return;
    }
    if (nonempty_lifecycle_refused(lifecycle)) {
        fail(Status::InvalidLifecycle);
        return;
    }
    stage.incoming = reversal.signed_units < 0.0
        ? PositionSide::SHORT : PositionSide::LONG;
    if (position_side_ == PositionSide::FLAT || position_side_ == stage.incoming) {
        fail(Status::InvalidCloseTarget);
        return;
    }
    stage.flatten = true;
    stage.opposite = true;
    stage.closes = true;
    stage.was_long = position_side_ == PositionSide::LONG;
    stage.selected_held = held;
    double remaining = 0.0;
    if (const auto status = allocate_native_settlement_closes(
            stage, execution::Book{}, remaining); status != Status::Applied) {
        fail(status);
        return;
    }
    // ReverseTo carries the exact new exposure independently of all closing
    // lots. Neither transaction-flow subtraction nor absorption applies here.
    stage.opening = std::abs(reversal.signed_units);
    if (!std::isfinite(stage.closed + stage.opening)) {
        fail(Status::UnrepresentableQuantity);
        return;
    }
    finish_native_settlement_stage(stage, fill);
}

void BacktestEngine::finish_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill) const {
    using execution::Status;
    auto fail = [&](Status status) {
        stage.phase = NativeSettlementStage::Phase::Invalid;
        stage.status = status;
    };
    stage.current_costs = quote_execution_commissions(
        stage.closing_quantities, stage.opening, fill, stage.fx);
    stage.ticket = 0.0;
    for (double cost : stage.current_costs) {
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        cost = fixture_execution_value("fee.staged.cost", cost);
#endif
        if (!std::isfinite(cost)) {
            engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                                  EngineValueReason::nonfinite);
            fail(Status::InvalidAccounting);
            return;
        }
        stage.ticket += cost;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        stage.ticket = fixture_execution_value("fee.staged.sum", stage.ticket);
#endif
        if (!std::isfinite(stage.ticket)) {
            engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                                  EngineValueReason::numeric_overflow);
            fail(Status::InvalidAccounting);
            return;
        }
    }
    // A caller-pinned ticket is the canonical inspected value. Allocation
    // shares may sum one ULP away after proportional division; settlement
    // installs the inspected ticket, while the shares retain its residue.
    if (fill.commission_account) stage.ticket = *fill.commission_account;
    double after_qty = 0.0;
    double weighted = 0.0;
    for (const auto& lot : stage.survivors) {
        after_qty += lot.qty;
        weighted += lot.price * lot.qty;
    }
    if (stage.opening > 0.0) {
        const double next = after_qty + stage.opening;
        // Under a quantity tolerance t, a surviving book of at most t that the
        // opening absorbs stays as it is -- dust beside the new lot, which
        // the next close takes whole (tolerant_close_split) -- and is not a
        // refusal (the representable-quantity refusal change). An opening the book absorbs still is.
        const bool dust_book = native_quantity_tolerance_ > 0.0
            && after_qty <= native_quantity_tolerance_;
        if (!std::isfinite(next) || (after_qty > 0.0
            && (next == after_qty || (next == stage.opening && !dust_book)))) {
            fail(Status::UnrepresentableQuantity);
            return;
        }
        after_qty = next;
        weighted += fill.price * stage.opening;
    }
    const size_t after_lots = stage.survivors.size() + (stage.opening > 0.0 ? 1 : 0);
    stage.after_qty = after_qty;
    stage.after_price = after_lots == 1
        ? (stage.opening > 0.0 ? fill.price : stage.survivors.front().price)
        : after_qty > 0.0 ? weighted / after_qty : 0.0;
    stage.phase = NativeSettlementStage::Phase::Ready;
    stage.status = Status::Applied;
}

execution::SettlementInspection BacktestEngine::inspect_native_reversal_v1(
        const execution::ReverseTo& reversal, const execution::Fill& fill) const {
    return inspect_native_reversal_at(reversal, fill, active_account_currency_fx());
}

execution::SettlementInspection BacktestEngine::inspect_native_reversal_at(
        const execution::ReverseTo& reversal, const execution::Fill& fill, double fx) const {
    NativeSettlementStage::OneLot one;
    if (one.admit(*this, internal::SettlementEntry::Inspect, reversal, fill, nullptr, fx))
        return one.inspect(*this, fill);
    NativeSettlementStage stage;
    stage_native_settlement(stage, reversal, fill, nullptr, fx);
    return inspect_native_settlement_stage(stage, fill);
}

execution::AccountEffectProjection BacktestEngine::project_native_reversal_v1(
        const execution::ReverseTo& reversal, const execution::Fill& fill) const {
    NativeSettlementStage::OneLot one;
    if (one.admit(*this, internal::SettlementEntry::Project, reversal, fill, nullptr,
                  active_account_currency_fx()))
        return one.project(*this, fill, nullptr);
    NativeSettlementStage stage;
    stage_native_settlement(stage, reversal, fill, nullptr, active_account_currency_fx());
    return project_native_settlement_stage(stage, fill);
}

execution::Result BacktestEngine::settle_native_reversal_at_v1(
        const execution::ReverseTo& reversal, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context) {
    const execution::LifecycleEffects lifecycle;
    const double fx = context.account_fx ? *context.account_fx : active_account_currency_fx();
    NativeSettlementStage::OneLot one;
    if (one.admit(*this, internal::SettlementEntry::Settle, reversal, fill, &lifecycle, fx))
        return one.settle(*this, fill, context);
    NativeSettlementStage stage;
    stage_native_settlement(stage, reversal, fill, &lifecycle, fx);
    return commit_native_settlement_stage(stage, fill, lifecycle, context);
}







execution::Result BacktestEngine::settle_reversal_with_lifecycle_v1(
        const execution::ReverseTo& reversal, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle) {
    execution::PhysicalExecutionContext context;
    context.effective_time_ms = current_bar_.timestamp;
    context.interval_index = bar_index_;
    if (!std::isnan(fold_exit_trail_peak_)) {
        context.preceding_exit_trail_peak = fold_exit_trail_peak_;
    }
    NativeSettlementStage stage;
    stage_native_settlement(stage, reversal, fill, &lifecycle, active_account_currency_fx());
    return settle_source_staged_execution(stage, fill, lifecycle, context);
}

execution::Result BacktestEngine::settle_execution_selected_with_lifecycle(
        const execution::Action& action, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::SelectedOpeningSet& selection) {
    execution::PhysicalExecutionContext context;
    context.effective_time_ms = current_bar_.timestamp;
    context.interval_index = bar_index_;
    if (!std::isnan(fold_exit_trail_peak_)) {
        context.preceding_exit_trail_peak = fold_exit_trail_peak_;
    }
    NativeSettlementStage stage;
    stage_native_settlement(stage, action, fill, execution::Book{}, &selection, &lifecycle,
                            active_account_currency_fx());
    return settle_source_staged_execution(stage, fill, lifecycle, context);
}


execution::Result BacktestEngine::settle_native_execution_at(
        const execution::Action& action, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context) {
    return settle_native_execution_scoped_at(action, fill, context, execution::Book{});
}

execution::Result BacktestEngine::settle_native_execution_scoped_at(
        const execution::Action& action, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        execution::CloseScope scope) {
    return settle_with_context_scoped(action, fill, {}, context, scope);
}

execution::Result BacktestEngine::settle_with_context(
        const execution::Action& action, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context) {
    return settle_with_context_scoped(action, fill, lifecycle, context, execution::Book{});
}

execution::Result BacktestEngine::settle_native_execution_selected_at(
        const execution::Action& action, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        const execution::SelectedOpeningSet& selection) {
    return settle_with_context_selected(action, fill, {}, context, selection);
}



execution::Result BacktestEngine::settle_with_context_scoped(
        const execution::Action& action, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context,
        execution::CloseScope scope) {
    return settle_with_membership(action, fill, lifecycle, context, scope, nullptr);
}

execution::Result BacktestEngine::settle_with_context_selected(
        const execution::Action& action, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context,
        const execution::SelectedOpeningSet& selection) {
    return settle_with_membership(
        action, fill, lifecycle, context, execution::Book{}, &selection);
}

execution::Result BacktestEngine::settle_with_membership(
        const execution::Action& action, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context,
        execution::CloseScope book_or_opening,
        const execution::SelectedOpeningSet* selected) {
    const double fx = context.account_fx ? *context.account_fx : active_account_currency_fx();
    NativeSettlementStage::OneLot one;
    if (one.admit(*this, internal::SettlementEntry::Settle, action, fill, book_or_opening,
                  selected, &lifecycle, fx))
        return one.settle(*this, fill, context);
    NativeSettlementStage stage;
    stage_native_settlement(stage, action, fill, book_or_opening, selected, &lifecycle, fx);
    return commit_native_settlement_stage(stage, fill, lifecycle, context);
}

execution::Result BacktestEngine::commit_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context) {
    NativeSettlementRows rows;
    if (const auto status = prepare_native_settlement_commit(stage, fill, context, rows);
        status != execution::Status::Applied)
        return {status};
    if (const auto status = preflight_native_settlement_effects(stage, lifecycle, rows);
        status != execution::Status::Applied)
        return {status};
    return commit_prepared_native_settlement_stage(stage, fill, lifecycle, context, rows);
}

execution::Result BacktestEngine::settle_source_staged_execution(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context) {
    NativeSettlementRows rows;
    if (const auto status = prepare_native_settlement_commit(stage, fill, context, rows);
        status != execution::Status::Applied)
        return {status};
    if (const auto status = preflight_native_settlement_effects(stage, lifecycle, rows);
        status != execution::Status::Applied)
        return {status};
    return commit_prepared_native_settlement_stage(stage, fill, lifecycle, context, rows);
}

void BacktestEngine::build_native_settlement_close_rows(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const {
    auto& closed_trades = rows.closed_trades;
    closed_trades.reserve(stage.closing_indices.size());
    for (size_t i = 0; i < stage.closing_indices.size(); ++i) {
        const auto& lot = pyramid_entries_[stage.closing_indices[i]];
        auto trade = build_close_trade_with_costs(lot, stage.closing_quantities[i],
            fill.price, stage.was_long,
            allocated_entry_commission(lot, stage.closing_quantities[i]),
            stage.current_costs[i], context);
        trade.exit_id = fill.id;
        trade.exit_comment = fill.comment;
        trade.close_cause = fill.close_cause;
        closed_trades.push_back(std::move(trade));
    }
}

execution::Status BacktestEngine::prepare_native_settlement_commit(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const {
    using execution::Status;
    if (stage.phase != NativeSettlementStage::Phase::Ready)
        return stage.status;
    if (stage.scoped && stage.closed == 0.0)
        return fill.commission_account && *fill.commission_account != 0.0
            ? Status::InvalidAccounting : Status::NoEffect;

    build_native_settlement_close_rows(stage, fill, context, rows);
    if (stage.opening > 0.0
        && (position_side_ == PositionSide::FLAT || stage.survivors.empty())
        && (next_position_cycle_seq_ <= 0
            || next_position_cycle_seq_ == std::numeric_limits<int64_t>::max()))
        throw std::overflow_error("position cycle sequence exhausted");
    if (!std::isfinite(stage.after_qty) || !std::isfinite(stage.after_price))
        return Status::InvalidAccounting;

    auto sums = closed_profit_sums();
    for (const auto& trade : rows.closed_trades) {
        if (!internal::closed_row_all_finite(trade))
            return Status::InvalidAccounting;
        sums.add(trade.pnl);
    }
    return sums.finite() ? Status::Applied : Status::InvalidAccounting;
}

execution::Status BacktestEngine::preview_native_settlement_commit(
        const execution::Action& action, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        execution::CloseScope scope, const execution::SelectedOpeningSet* selected,
        execution::AccountEffectProjection& account, std::vector<double>& row_pnl) const {
    return NativeSettlementStage::OneLot::preview_keeping(
        *this, action, fill, context, scope, selected, account, row_pnl, nullptr);
}

execution::Status BacktestEngine::preview_native_settlement_commit(
        const execution::ReverseTo& reversal, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        execution::AccountEffectProjection& account, std::vector<double>& row_pnl) const {
    return NativeSettlementStage::OneLot::preview_keeping(
        *this, reversal, fill, context, account, row_pnl, nullptr);
}

execution::Status BacktestEngine::NativeSettlementStage::OneLot::preview_keeping(
        const BacktestEngine& engine, const execution::Action& action,
        const execution::Fill& fill, const execution::PhysicalExecutionContext& context,
        execution::CloseScope scope, const execution::SelectedOpeningSet* selected,
        execution::AccountEffectProjection& account, std::vector<double>& row_pnl,
        std::optional<OneLot>* kept) {
    const double fx = context.account_fx ? *context.account_fx
                                         : engine.active_account_currency_fx();
    OneLot one;
    if (one.admit(engine, internal::SettlementEntry::Preview, action, fill, scope, selected,
                  nullptr, fx)) {
        const auto readiness =
            one.preview(engine, fill, context, account, row_pnl, /*reserve_rows=*/true);
        if (kept) kept->emplace(one);
        return readiness;
    }
    NativeSettlementStage stage;
    engine.stage_native_settlement(stage, action, fill, scope, selected, nullptr, fx);
    NativeSettlementRows rows;
    const auto readiness = engine.prepare_native_settlement_commit(stage, fill, context, rows);
    account = engine.project_native_settlement_stage(stage, fill);
    row_pnl.clear();
    if (readiness == execution::Status::Applied) {
        row_pnl.reserve(rows.closed_trades.size());
        for (const auto& row : rows.closed_trades) row_pnl.push_back(row.pnl);
    }
    return readiness;
}

execution::Status BacktestEngine::NativeSettlementStage::OneLot::preview_keeping(
        const BacktestEngine& engine, const execution::ReverseTo& reversal,
        const execution::Fill& fill, const execution::PhysicalExecutionContext& context,
        execution::AccountEffectProjection& account, std::vector<double>& row_pnl,
        std::optional<OneLot>* kept) {
    const double fx = context.account_fx ? *context.account_fx
                                         : engine.active_account_currency_fx();
    OneLot one;
    if (one.admit(engine, internal::SettlementEntry::Preview, reversal, fill, nullptr, fx)) {
        const auto readiness =
            one.preview(engine, fill, context, account, row_pnl, /*reserve_rows=*/false);
        if (kept) kept->emplace(one);
        return readiness;
    }
    NativeSettlementStage stage;
    engine.stage_native_settlement(stage, reversal, fill, nullptr, fx);
    NativeSettlementRows rows;
    const auto readiness = engine.prepare_native_settlement_commit(stage, fill, context, rows);
    account = engine.project_native_settlement_stage(stage, fill);
    row_pnl.clear();
    if (readiness == execution::Status::Applied) {
        for (const auto& row : rows.closed_trades) row_pnl.push_back(row.pnl);
    }
    return readiness;
}

std::optional<execution::Result> BacktestEngine::NativeSettlementStage::OneLot::settle_kept(
        BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context) const {
    const unsigned mode = settlement_path_mode.load(std::memory_order_relaxed);
    if (mode & kSettlementStagedOnly) return std::nullopt;
    if (mode & kSettlementCounting) count(internal::SettlementEntry::Settle, true);
    return settle(engine, fill, context);
}

execution::Status BacktestEngine::preflight_native_settlement_effects(
        const NativeSettlementStage& stage,
        const execution::LifecycleEffects& lifecycle,
        const NativeSettlementRows& rows) {
    // Non-empty lifecycle is refused in stage_native_settlement (A41(4) /
    // ab9714be order). Ready stages that reach here carry an empty batch.
    (void)lifecycle;
    const auto& closed_trades = rows.closed_trades;
    validate_close_trade_counters(closed_trades.data(), closed_trades.size());
    std::int64_t entry_count = position_entry_count_;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    entry_count = fixture_execution_counter("counter.staged.entry", entry_count);
#endif
    if (stage.opening > 0.0 && !stage.survivors.empty()
        && entry_count == std::numeric_limits<int>::max())
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position entry counter exhausted");

    const size_t events = closed_trades.size() + (stage.opening > 0.0 ? 1 : 0);
    if (stream_observe_actions_) {
        if (events > std::numeric_limits<uint64_t>::max() - stream_action_sequence_)
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                             "stream action sequence overflow");
        reserve_effects(stream_order_actions_, events);
    }
    reserve_effects(trades_, closed_trades.size());
    if (stage.opening > 0.0) reserve_effects(pyramid_entries_, 1);
    return execution::Status::Applied;
}

execution::Result BacktestEngine::commit_prepared_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) {
    auto& closed_trades = rows.closed_trades;
    const size_t first_trade = trades_.size();
    const size_t first_action = stream_order_actions_.size();

    // Commit through the existing accounting/observation sinks. Allocation or
    // lifecycle exceptions still abort the owning engine run; this internal
    // synchronous kernel does not promise recovery/replay of a failed commit.
    // Lifecycle effects are already reflected by the native request core.
    for (auto& trade : closed_trades) record_close_trade(std::move(trade));
    if (stage.closed > 0.0) {
        if (stage.survivors.empty()) {
            reset_position_state_to_flat();
        } else {
            if (execution_consumer_slot_.ptr) {
                auto& consumer = as_native_consumer(*execution_consumer_slot_.ptr);
                for (std::size_t i = stage.closing_indices.size(); i-- > 0;) {
                    const auto index = stage.closing_indices[i];
                    if (stage.closing_quantities[i] == pyramid_entries_[index].qty)
                        consumer.forget_fee_marks(index);
                }
            }
            pyramid_entries_ = std::move(stage.survivors);
            position_qty_ = stage.after_qty;
            position_entry_price_ = stage.after_price;
            position_entry_count_ = static_cast<int>(pyramid_entries_.size());
        }
    }
    if (stage.opening > 0.0) {
        const double opening_commission = stage.current_costs.back();
        PyramidEntry lot{fill.price, context.effective_time_ms, stage.opening, fill.id,
                         context.interval_index};
        lot.entry_incarnation = fill.incarnation;
        lot.entry_comment = fill.comment;
        lot.entry_commission_account = opening_commission;
        if (position_side_ == PositionSide::FLAT) {
            open_quoted_position(stage.incoming, std::move(lot));
        } else {
            append_quoted_lot(std::move(lot), stage.after_qty, stage.after_price);
        }
    }
    if (stream_observe_actions_) stream_refresh_action_metadata(first_action, first_trade);
    execution::Result applied;
    applied.status = execution::Status::Applied;
    applied.closed_units = stage.closed;
    applied.opened_units = stage.incoming == PositionSide::SHORT
        ? -stage.opening : stage.opening;
    applied.current_ticket = stage.ticket;
    applied.first_trade_index = first_trade;
    applied.closed_trade_count = closed_trades.size();
    applied.opened_lot_incarnation = stage.opening > 0.0 ? fill.incarnation : 0;
    return applied;
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement(
        const execution::Action& action, const execution::Fill& fill) const {
    return inspect_native_settlement_scoped(action, fill, execution::Book{});
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_scoped(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope) const {
    return inspect_with_membership(action, fill, scope, nullptr, active_account_currency_fx());
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_scoped_at(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope, double fx) const {
    return inspect_with_membership(action, fill, scope, nullptr, fx);
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_selected(
        const execution::Action& action, const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection) const {
    return inspect_with_membership(action, fill, execution::Book{}, &selection,
                                   active_account_currency_fx());
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_selected_at(
        const execution::Action& action, const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection, double fx) const {
    return inspect_with_membership(action, fill, execution::Book{}, &selection, fx);
}

execution::SettlementInspection BacktestEngine::inspect_with_membership(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope book_or_opening,
        const execution::SelectedOpeningSet* selected, double fx) const {
    NativeSettlementStage::OneLot one;
    if (one.admit(*this, internal::SettlementEntry::Inspect, action, fill, book_or_opening,
                  selected, nullptr, fx))
        return one.inspect(*this, fill);
    NativeSettlementStage stage;
    stage_native_settlement(stage, action, fill, book_or_opening, selected, nullptr, fx);
    return inspect_native_settlement_stage(stage, fill);
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_stage(
        const NativeSettlementStage& stage, const execution::Fill& fill) const {
    using execution::Status;
    execution::SettlementInspection out;
    if (stage.phase != NativeSettlementStage::Phase::Ready) {
        out.status = stage.status;
        return out;
    }
    const double fx = stage.fx;
    out.status = Status::Applied;
    out.closed_units = stage.closed;
    out.opened_units = stage.incoming == PositionSide::SHORT
        ? -stage.opening : stage.opening;
    out.resulting_abs_units = stage.after_qty;
    out.resulting_lot_count = stage.survivors.size() + (stage.opening > 0.0 ? 1 : 0);
    out.resulting_abs_notional = settlement_notional(stage.after_qty, fill.price,
                                                    syminfo_.pointvalue, fx);
    out.current_ticket = stage.ticket;
    out.would_open = stage.opening > 0.0;
    out.incoming_short = stage.incoming == PositionSide::SHORT;
    if (stage.closed == 0.0 && stage.opening == 0.0) {
        out.status = fill.commission_account && *fill.commission_account != 0.0
            ? Status::InvalidAccounting : Status::NoEffect;
        out.would_open = false;
    }
    return out;
}

execution::AccountEffectProjection BacktestEngine::project_native_settlement_v1(
        const execution::Action& action, const execution::Fill& fill) const {
    return project_native_settlement_scoped_v1(action, fill, execution::Book{});
}

execution::AccountEffectProjection BacktestEngine::project_native_settlement_at(
        const execution::Action& action, const execution::Fill& fill, double fx) const {
    return project_with_membership(action, fill, execution::Book{}, nullptr, fx);
}

execution::AccountEffectProjection BacktestEngine::project_native_settlement_scoped_v1(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope) const {
    return project_with_membership(action, fill, scope, nullptr, active_account_currency_fx());
}

execution::AccountEffectProjection BacktestEngine::project_native_settlement_selected_v1(
        const execution::Action& action, const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection) const {
    return project_with_membership(action, fill, execution::Book{}, &selection,
                                   active_account_currency_fx());
}

execution::AccountEffectProjection BacktestEngine::project_with_membership(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope book_or_opening,
        const execution::SelectedOpeningSet* selected, double fx) const {
    NativeSettlementStage::OneLot one;
    if (one.admit(*this, internal::SettlementEntry::Project, action, fill, book_or_opening,
                  selected, nullptr, fx))
        return one.project(*this, fill, nullptr);
    NativeSettlementStage stage;
    stage_native_settlement(stage, action, fill, book_or_opening, selected, nullptr, fx);
    return project_native_settlement_stage(stage, fill);
}

execution::AccountEffectProjection BacktestEngine::project_native_settlement_stage(
        const NativeSettlementStage& stage, const execution::Fill& fill) const {
    using execution::Status;
    if (stage.phase == NativeSettlementStage::Phase::Invalid)
        return invalid_projection(stage.status);

    const auto unchanged_account = [&]() -> execution::AccountEffectProjection {
        execution::AccountEffectProjection out;
        out.status = Status::NoEffect;
        const double fx = stage.fx;
        const double pv = syminfo_.pointvalue;
        double abs_units = 0.0;
        for (const auto& lot : pyramid_entries_) abs_units += lot.qty;
        out.resulting_abs_units = abs_units;
        out.resulting_lot_count = pyramid_entries_.size();
        out.resulting_abs_notional = settlement_notional(abs_units, fill.price, pv, fx);
        double remaining = 0.0;
        for (const auto& lot : pyramid_entries_)
            remaining += open_entry_commission(lot);
        out.realized_balance = current_equity();
        out.remaining_entry_cost = remaining;
        out.marked_equity = marked_equity_at(fill.price, stage.fx);
        out.cycle_after = pyramid_entries_.empty() ? 0 : position_cycle_seq_;
        out.signed_units_after = position_side_ == PositionSide::SHORT
            ? -abs_units
            : position_side_ == PositionSide::LONG ? abs_units : 0.0;
        if (!std::isfinite(out.resulting_abs_units)
            || !std::isfinite(out.resulting_abs_notional)
            || !std::isfinite(out.realized_balance)
            || !std::isfinite(out.remaining_entry_cost)
            || !std::isfinite(out.marked_equity)
            || !std::isfinite(out.signed_units_after))
            return invalid_projection(Status::InvalidAccounting);
        return out;
    };

    if (stage.phase == NativeSettlementStage::Phase::NoEffect) {
        if (stage.status != Status::NoEffect)
            return invalid_projection(stage.status);
        return unchanged_account();
    }
    if (stage.closed == 0.0 && stage.opening == 0.0) {
        if (fill.commission_account && *fill.commission_account != 0.0)
            return invalid_projection(Status::InvalidAccounting);
        return unchanged_account();
    }

    std::int64_t next_cycle = next_position_cycle_seq_;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    next_cycle = fixture_execution_counter("counter.staged.project", next_cycle);
#endif
    if (stage.opening > 0.0
        && (position_side_ == PositionSide::FLAT || stage.survivors.empty())
        && (next_cycle <= 0 || next_cycle == std::numeric_limits<int64_t>::max()))
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position cycle sequence exhausted");

    execution::PhysicalExecutionContext context;
    context.account_fx = stage.fx;
    NativeSettlementRows rows;
    build_native_settlement_close_rows(stage, fill, context, rows);

    auto sums = closed_profit_sums();
    for (const auto& trade : rows.closed_trades) {
        if (!std::isfinite(trade.pnl) || !std::isfinite(trade.commission))
            return invalid_projection(Status::InvalidAccounting);
        sums.add(trade.pnl);
    }
    const double realized = initial_capital_ + sums.net();
    if (!std::isfinite(realized))
        return invalid_projection(Status::InvalidAccounting);

    const double fx = stage.fx;
    const double pv = syminfo_.pointvalue;
    const PositionSide resulting_side = !stage.survivors.empty()
        ? position_side_
        : stage.opening > 0.0 ? stage.incoming : PositionSide::FLAT;
    double remaining = 0.0;
    double open = 0.0;
    for (const auto& lot : stage.survivors) {
        if (!std::isfinite(lot.qty) || lot.qty <= 0.0 || !std::isfinite(lot.price))
            return invalid_projection(Status::InvalidAccounting);
        const double paid = open_entry_commission(lot);
        remaining += paid;
        open += lot_profit(lot.price, fill.price, lot.qty, resulting_side == PositionSide::LONG, fx)
            - paid;
    }
    if (stage.opening > 0.0) {
        const double paid = stage.current_costs.back();
        remaining += paid;
        open -= paid;
    }
    const double equity = realized + open;
    if (!std::isfinite(remaining) || !std::isfinite(equity)
        || !std::isfinite(stage.after_qty)
        || !std::isfinite(stage.ticket))
        return invalid_projection(Status::InvalidAccounting);

    execution::AccountEffectProjection out;
    out.status = Status::Applied;
    out.closed_units = stage.closed;
    out.opened_units = stage.incoming == PositionSide::SHORT
        ? -stage.opening : stage.opening;
    out.resulting_abs_units = stage.after_qty;
    out.resulting_lot_count = stage.survivors.size() + (stage.opening > 0.0 ? 1 : 0);
    out.resulting_abs_notional = settlement_notional(stage.after_qty, fill.price, pv, fx);
    out.current_ticket = stage.ticket;
    out.would_open = stage.opening > 0.0;
    out.incoming_short = stage.incoming == PositionSide::SHORT;
    out.realized_balance = realized;
    out.remaining_entry_cost = remaining;
    out.marked_equity = equity;
    if (out.resulting_lot_count == 0) {
        out.cycle_after = 0;
        out.signed_units_after = 0.0;
    } else if (!stage.survivors.empty()) {
        out.cycle_after = position_cycle_seq_;
        out.signed_units_after = position_side_ == PositionSide::SHORT
            ? -stage.after_qty : stage.after_qty;
    } else {
        out.cycle_after = next_position_cycle_seq_;
        out.signed_units_after = stage.incoming == PositionSide::SHORT
            ? -stage.after_qty : stage.after_qty;
    }
    if (!std::isfinite(out.resulting_abs_notional)
        || !std::isfinite(out.signed_units_after))
        return invalid_projection(Status::InvalidAccounting);
    return out;
}

std::vector<double> BacktestEngine::quote_execution_commissions(
        const std::vector<double>& closed_units, double opening_units,
        const execution::Fill& fill, double fx) const {
    // Unit/notional schedules are quoted at each physical allocation. A flat
    // ticket charge is shared across the entire execution, including a flip's
    // opening remainder. Row count must not multiply a per-order fee.
    std::vector<double> costs(closed_units.size() + 1, 0.0);
    const auto native_modeled_commission = [&](double quantity) {
        // Native resolved executions charge a positive percentage against
        // absolute resolved notional. Keep calc_commission's signed-price
        // behavior unchanged for all legacy Pine paths.
        if (commission_type_ == CommissionType::PERCENT) {
            return checked_modeled_execution_commission(
                std::abs(fill.price) * quantity * syminfo_.pointvalue
                * fx * (commission_value_ / 100.0));
        }
        return checked_modeled_execution_commission(calc_commission(fill.price, quantity));
    };
    if (!fill.commission_account && commission_type_ != CommissionType::CASH_PER_ORDER) {
        for (size_t i = 0; i < closed_units.size(); ++i)
            costs[i] = native_modeled_commission(closed_units[i]);
        costs.back() = opening_units > 0.0 ? native_modeled_commission(opening_units) : 0.0;
        return costs;
    }
    double units = opening_units;
    for (double quantity : closed_units) units += quantity;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    units = fixture_execution_value("fee.staged.units", units);
#endif
    if (units == 0.0) return costs;
    if (!std::isfinite(units)) {
        engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                              EngineValueReason::numeric_overflow);
        costs.back() = std::numeric_limits<double>::quiet_NaN();
        return costs;
    }
    double ticket = fill.commission_account
        ? *fill.commission_account : calc_commission(fill.price, units);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    ticket = fixture_execution_value("fee.staged.ticket", ticket);
#endif
    if (!std::isfinite(ticket)) {
        engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
            fill.commission_account ? EngineValueReason::nonfinite
                                    : EngineValueReason::numeric_overflow);
        costs.back() = std::numeric_limits<double>::quiet_NaN();
        return costs;
    }
    double remaining_fee = ticket;
    for (size_t i = 0; i < closed_units.size(); ++i) {
        double share = opening_units == 0.0 && i + 1 == closed_units.size()
            ? remaining_fee : ticket * (closed_units[i] / units);
        // Floating allocation must not invent a negative charge from a
        // positive ticket (or vice versa); the final effect owns the residue.
        share = ticket >= 0.0 ? std::clamp(share, 0.0, remaining_fee)
                              : std::clamp(share, remaining_fee, 0.0);
        remaining_fee -= share;
        costs[i] = share;
    }
    costs.back() = opening_units > 0.0 ? remaining_fee : 0.0;
    return costs;
}

double BacktestEngine::marked_equity(double price) const {
    return marked_equity_at(price, active_account_currency_fx());
}

double BacktestEngine::marked_equity_at(double price, double fx) const {
    if (!std::isfinite(price) || !std::isfinite(fx)
        || (position_side_ != PositionSide::FLAT && position_side_ != PositionSide::LONG
            && position_side_ != PositionSide::SHORT)
        || (position_side_ == PositionSide::FLAT) != pyramid_entries_.empty())
        return std::numeric_limits<double>::quiet_NaN();
    double open = 0.0;
    for (const auto& lot : pyramid_entries_) {
        if (!std::isfinite(lot.qty) || lot.qty <= 0.0 || !std::isfinite(lot.price))
            return std::numeric_limits<double>::quiet_NaN();
        open += lot_profit(lot.price, price, lot.qty, position_side_ == PositionSide::LONG, fx)
            - open_entry_commission(lot);
    }
    return current_equity() + open;
}

} // namespace pineforge
