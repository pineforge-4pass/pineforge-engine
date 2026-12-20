#include "engine_internal.hpp"
#include "engine_settlement_stage.hpp"
#include "engine_value_invalid.hpp"
#include "native_execution_consumer.hpp"
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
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
double fixture_execution_value(const char* site, double value) {
    return execution_value_fixture ? execution_value_fixture(site, value) : value;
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

// Subtracting from zero keeps a sale with no opening at positive zero.
double signed_opening(PositionSide incoming, double opening) noexcept {
    return incoming == PositionSide::SHORT ? 0.0 - opening : opening;
}

// Rule 17: fold the opening share after the surviving lots. Starting the
// sum at +0 also keeps a zero share of a rebate from becoming a -0 balance.
double projected_entry_cost(double carried, order_action::CommissionBasis ticket, double opening) noexcept {
    return carried + order_action::commission_share(ticket, opening);
}

double checked_modeled_execution_commission(double value) {
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    value = internal::fixture_execution_value("fee.modeled", value);
#endif
    if (!std::isfinite(value)) {
        engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                              EngineValueReason::numeric_overflow);
    }
    return value;
}

#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
using internal::fixture_execution_value;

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

using Balance = detail::LotTotals::Balance;

order_action::SizeStep settlement_unit(const BacktestEngine& engine) {
    const auto* orders = NativeExecutionConsumer::settlement_book(engine);
    return orders ? orders->book_unit() : order_action::SizeStep{};
}

// Called only after ordinary price/quantity/book validation. This value is
// local to the synchronous call and grants no saved allocation authority.
CloseScopeInspection inspect_close_scope(
        const execution::CloseScope& scope, const execution::Action& action,
        int64_t current_cycle, const std::vector<PyramidEntry>& lots,
        double whole_book_held, const order_action::SizeStep& unit) {
    if (std::holds_alternative<execution::Book>(scope))
        return {execution::Status::Applied, whole_book_held};
    const auto* exposure = std::get_if<execution::OpeningExposure>(&scope);
    if (!exposure || exposure->incarnation == 0 || exposure->cycle <= 0
        || exposure->cycle != current_cycle
        || (!std::holds_alternative<execution::Flatten>(action)
            && !std::holds_alternative<order_action::Reduce>(action)))
        return {execution::Status::InvalidCloseTarget};
    Balance balance;
    for (const auto& lot : lots) {
        if (lot.entry_incarnation == exposure->incarnation) balance.add(lot.qty, unit);
    }
    const double held = balance.units(unit);
    if (held == 0.0) return {execution::Status::InvalidCloseTarget};
    if (!std::isfinite(held)) return {execution::Status::InvalidBook};
    return {execution::Status::Applied, held};
}

using OpeningIndex = order_machine::storage::Index<>;

CloseScopeInspection inspect_selected_opening_set(
        const execution::SelectedOpeningSet& selection,
        const execution::Action& action,
        int64_t current_cycle, const std::vector<PyramidEntry>& lots,
        OpeningIndex& ids_out, const order_action::SizeStep& unit) {
    ids_out.clear();
    if (std::holds_alternative<order_action::Transact>(action)
        || selection.cycle <= 0 || selection.cycle != current_cycle
        || selection.incarnations.empty())
        return {execution::Status::InvalidCloseTarget};
    OpeningIndex live(ids_out.pool());
    for (const auto& lot : lots) live.insert(lot.entry_incarnation);
    for (const auto id : selection.incarnations) {
        if (id == 0 || !ids_out.insert(id) || !live.count(id)) {
            ids_out.clear();
            return {execution::Status::InvalidCloseTarget};
        }
    }
    Balance balance;
    for (const auto& lot : lots) {
        if (ids_out.count(lot.entry_incarnation)) balance.add(lot.qty, unit);
    }
    const double held = balance.units(unit);
    if (!std::isfinite(held)) {
        ids_out.clear();
        return {execution::Status::InvalidBook};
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

// A positive movement must change the balance. A prior balance within
// the host's quantity resolution can remain as individual lots even if
// it no longer changes the sum.
bool quantity_progress(double before, double amount, double sum, double resolution) {
    return std::isfinite(sum) && (sum != amount || before <= resolution);
}

CloseSplit close_whole_lot(const PyramidEntry& lot, double& closed) {
    closed += lot.qty;
    if (!std::isfinite(closed)) return {execution::Status::UnrepresentableQuantity};
    return {execution::Status::Applied, lot.qty, 0.0};
}

// Identical FIFO arithmetic for inspection and commit. Book callers pass
// their original request unchanged; selected reductions pass the request
// capped to selected exposure, independently of unrelated physical lots.
//
// Charge a cut from the order's remainder, not by adding the cut back to
// earlier rows: that addition can land on either side of the request.
// A whole FIFO prefix that sums to the request leaves no part of its last
// lot. A host may also declare nearby boundaries equal; the default is zero.
CloseSplit next_close_split(const PyramidEntry& lot, double requested,
                            double tolerance, double& closed, double& remaining) {
    if (remaining == 0.0) return {execution::Status::Applied, 0.0, lot.qty};
    if (closed != 0.0 && remaining <= tolerance && lot.qty > tolerance) {
        closed = requested;
        remaining = 0.0;
        return {execution::Status::Applied, 0.0, lot.qty};
    }
    double amount = std::min(lot.qty, remaining);
    double kept = lot.qty - amount;
    const bool ends_inside = kept != 0.0;
    if (kept <= tolerance) {
        amount = lot.qty;
        kept = 0.0;
    }
    const double next_closed = closed + amount;
    // A whole lot can disappear from a sum only within the host's
    // declared quantity resolution. A partial cut must move its lot.
    if (!order_action::can_charge(closed, lot.qty, requested, tolerance))
        return {execution::Status::UnrepresentableQuantity};
    if (kept != 0.0 && next_closed == requested && closed + lot.qty == requested) {
        amount = lot.qty;
        kept = 0.0;
    }
    const double charged = ends_inside ? requested : std::min(requested, next_closed);
    remaining = requested - charged;
    closed = charged;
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
            const OpeningIndex* selected = nullptr) {
        if (!order_action::on_quantity_grid(requested, step)) return {};
        return order_action::BookSteps::from(lots, step, [&](const PyramidEntry& lot) {
            return selected ? selected->count(lot.entry_incarnation) != 0
                            : selected_for_close(scope, lot);
        });
    }

    static double allocation(double requested, bool scoped_reduction,
                             double held, order_action::BookSteps book) {
        return scoped_reduction ? std::min(requested, book.units(held)) : requested;
    }

    LotRemainder(double requested, order_action::BookSteps book)
        : balance_(requested, book.step()) {}

    CloseSplit take(const PyramidEntry& lot, bool closes, bool flatten, double requested,
                    double tolerance, double& closed, double& remaining) {
        if (!closes) return {execution::Status::Applied, 0.0, lot.qty};
        if (flatten) return close_whole_lot(lot, closed);
        if (!balance_.counted())
            return next_close_split(lot, requested, tolerance, closed, remaining);
        if (!balance_.unspent()) return {execution::Status::Applied, 0.0, lot.qty};
        const double amount = balance_.take(lot.qty, requested, closed);
        return {execution::Status::Applied, amount, balance_.kept()};
    }

    void finish(double tolerance, bool closes, bool flatten, double requested,
                double& closed, double& remaining) const {
        if (!closes || flatten) return;
        if (balance_.counted()) {
            remaining = balance_.remaining();
        } else if (closed != 0.0 && remaining <= tolerance) {
            closed = requested;
            remaining = 0.0;
        }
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
    struct Closes {
        detail::ScratchArray<TradeLedger::StagedRecord> records;
        using Iterator = order_machine::storage::Reader<Closes, Trade>;
        Iterator begin() const { return {this, 0}; }
        Iterator end() const { return {this, size()}; }
        std::size_t size() const { return records.size(); }
        bool empty() const { return !size(); }
        Trade operator[](std::size_t index) const {
            return TradeLedger::read_staged_numeric(records[index]);
        }
        std::size_t cache_bytes() const { return records.resident_bytes(); }
    } closed_trades;
    std::int64_t wins = 0, losses = 0, evens = 0;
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
        book_or_opening, action, engine.position_cycle_seq_, lots, held, settlement_unit(engine));
    if (selection.status != Status::Applied) return false;
    const bool scoped = std::holds_alternative<execution::OpeningExposure>(book_or_opening);
    const double signed_held = engine.position_side_ == PositionSide::SHORT
        ? -selection.held : selection.held;
    if (!flatten && requested == 0.0) return false;
    if ((flatten || reduce) && lots.empty()) return false;
    const double step = LotRemainder::step(engine.execution_consumer_slot_.ptr.get());
    const auto book = LotRemainder::counts(requested, step, lots, book_or_opening);
    const double allocation_requested = LotRemainder::allocation(
        requested, scoped && reduce, selection.held, book);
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
    opening = transact ? internal::transaction_opening(*transact, closed, book.step()) : 0.0;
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
    const auto split = close_whole_lot(lots.front(), closed);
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
    double sum = 0.0;
    const double costs[2] = {order_action::commission_share(ticket, closing),
                             order_action::commission_share(ticket, opening)};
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
        sum += costs[index];
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        sum = fixture_execution_value("fee.one_lot.sum", sum);
#endif
        if (!std::isfinite(sum)) {
            engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                                  EngineValueReason::numeric_overflow);
            return false;
        }
    }
    // Leave a change of unit to the full stage, before any lot is booked.
    const auto unit = settlement_unit(engine);
    Balance balance;
    if (!balance.seed_lot(opening, unit)) return false;
    after_qty = balance.units(unit);
    if (!std::isfinite(after_qty)) return false;
    order_machine::EntryValue entries;
    entries.add(engine.accounting_price(fill.price), opening);
    after_price = entries.average(after_qty);
    return true;
}

void BacktestEngine::NativeSettlementStage::OneLot::quote(
        const BacktestEngine& engine, const execution::Fill& fill) {
    ticket = engine.quote_execution_commissions(fill, fx, &closing, closes ? 1 : 0, opening,
        "fee.one_lot.units", "fee.one_lot.ticket");
}

// build_native_settlement_close_rows' one row, before its exit id, comment
// and cause.
Trade BacktestEngine::NativeSettlementStage::OneLot::close_row(
        const BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context) const {
    const PyramidEntry& lot = engine.pyramid_entries_.front();
    return engine.build_close_trade_with_costs(lot, closing, fill.price, was_long,
        engine.allocated_entry_commission(lot, closing),
        order_action::commission_share(ticket, closing), context);
}

execution::SettlementInspection BacktestEngine::NativeSettlementStage::OneLot::inspect(
        const BacktestEngine& engine, const execution::Fill& fill) const {
    execution::SettlementInspection out;
    out.status = execution::Status::Applied;
    out.closed_units = closed;
    out.opened_units = signed_opening(incoming, opening);
    out.resulting_abs_units = after_qty;
    out.resulting_lot_count = opening > 0.0 ? 1 : 0;
    out.resulting_abs_notional = settlement_notional(after_qty, fill.price,
                                                    engine.syminfo_.pointvalue, fx);
    out.current_ticket = ticket.amount;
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
    // Even one entry goes through the weighted average before the mark.
    const double remaining = projected_entry_cost(0.0, ticket, opening);
    const double open = engine.position_profit_at(
        opening > 0.0 ? incoming : PositionSide::FLAT, after_price, after_qty, fill.price, fx);
    const double equity = realized + (open - remaining);
    if (!std::isfinite(remaining) || !std::isfinite(equity)
        || !std::isfinite(after_qty)
        || !std::isfinite(ticket.amount))
        return invalid_projection(Status::InvalidAccounting);

    execution::AccountEffectProjection out;
    out.status = Status::Applied;
    out.closed_units = closed;
    out.opened_units = signed_opening(incoming, opening);
    out.resulting_abs_units = after_qty;
    out.resulting_lot_count = opening > 0.0 ? 1 : 0;
    out.resulting_abs_notional = settlement_notional(after_qty, fill.price, pv, account_fx);
    out.current_ticket = ticket.amount;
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
        execution::AccountEffectProjection& account, detail::PreviewProfits row_pnl,
        bool reserve_rows) const {
    std::optional<Trade> row;
    if (closes) row.emplace(close_row(engine, fill, context));
    const auto readiness = prepare(engine, row ? &*row : nullptr);
    account = project(engine, fill, row && !engine.lot_excursion_hook_ ? &*row : nullptr);
    row_pnl.prepare(readiness == execution::Status::Applied && row ? 1 : 0, reserve_rows);
    if (readiness == execution::Status::Applied) {
        if (row) row_pnl.push_back(row->pnl);
    }
    return readiness;
}

execution::Result BacktestEngine::NativeSettlementStage::OneLot::settle(
        BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context, std::string_view exit_id) const {
    std::optional<Trade> row;
    if (closes) {
        row.emplace(close_row(engine, fill, context));
        // The trade names the exit; the order keeps its own id.
        row->exit_id = exit_id;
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
        engine.stream_order_actions_.prepare(events,engine.cache_policy_for_run().output_cache_bytes,
            engine.report_scratch_directory(),engine.scratch_io_policy_for_run());
    }
    reserve_effects(engine.trades_, count);
    if (opening > 0.0) reserve_effects(engine.pyramid_entries_, 1);

    // commit_prepared_native_settlement_stage.
    const size_t first_trade = engine.trades_.size();
    const size_t first_action = engine.stream_order_actions_.size();
    if (row) {
        auto prefix = engine.trade_list_fold();
        internal::set_close_total(*row, prefix, 0.0);
        if (engine.execution_consumer_slot_.ptr)
            as_native_consumer(*engine.execution_consumer_slot_.ptr)
                .observe_margin_cut(engine, nullptr, 0, 0, closing, fill.price, fx);
        const double booked = row->pnl; // The entire remaining lot closes.
        engine.record_close_trade(std::move(*row), booked, 0.0, fill.id);
        engine.observe_lot(engine.current_equity(), 0.0, 0.0);
    }
    if (closed > 0.0) {
        engine.range_end_trades_.retain_survivors(nullptr, 0);
        engine.reset_position_state_to_flat();
    }
    if (opening > 0.0) {
        PyramidEntry lot{fill.price, context.effective_time_ms, opening, fill.id,
                         context.interval_index, fill.comment};
        lot.entry_incarnation = fill.incarnation;
        lot.set_entry_commission(ticket);
        if (engine.position_side_ == PositionSide::FLAT) {
            engine.open_quoted_position(incoming, std::move(lot), after_price, fx);
        } else {
            engine.append_quoted_lot(std::move(lot), after_qty, after_price);
        }
        engine.observe_lot(engine.current_equity(), engine.open_entry_fee_total_,
                           engine.open_profit_at(fill.price, fx));
    }
    if (engine.stream_observe_actions_)
        engine.stream_refresh_action_metadata(first_action, first_trade);
    execution::Result applied;
    applied.status = execution::Status::Applied;
    applied.closed_units = closed;
    applied.opened_units = signed_opening(incoming, opening);
    applied.current_ticket = ticket.amount;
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
    const auto unit = settlement_unit(*this);
    Balance balance;
    for (const auto& lot : pyramid_entries_) {
        if (!std::isfinite(lot.qty) || lot.qty <= 0.0 || !std::isfinite(lot.price))
            return Status::InvalidBook;
        if (!balance.try_add(lot.qty, unit).steps) return Status::InvalidBook;
    }
    held = balance.units(unit);
    return std::isfinite(held) ? Status::Applied : Status::InvalidBook;
}

namespace {
template<class Stage>
execution::Status allocate_closes(
        Stage& stage, const std::vector<PyramidEntry>& lots, double step, double tolerance,
        const execution::CloseScope& book_or_opening,
        const OpeningIndex* selected, double& remaining) {
    using execution::Status;
    // A request capped to all the units of a scope takes its lots whole,
    // whether that scope names one opening or several.
    const bool whole_scope = stage.flatten
        || (stage.scoped && stage.closes && stage.allocation_requested == stage.selected_held);
    const auto book = LotRemainder::counts(stage.requested, step, lots, book_or_opening, selected);
    LotRemainder rest(stage.allocation_requested, book);
    double closed = 0.0;
    for (size_t index = 0; index < lots.size(); ++index) {
        const auto& lot = lots[index];
        const bool member = selected
            ? selected->count(lot.entry_incarnation)
            : selected_for_close(book_or_opening, lot);
        const auto split = rest.take(
            lot, stage.closes && member,
            whole_scope,
            stage.allocation_requested, tolerance, closed, remaining);
        if (split.status != Status::Applied) return split.status;
        if (split.amount == 0.0) {
            stage.survivors.push_back(detail::StagedLot::capture(index, lot));
            continue;
        }
        stage.closing_indices.push_back(index);
        stage.closing_quantities.push_back(split.amount);
        if (split.kept > 0.0) {
            auto survivor = detail::StagedLot::capture(index, lot);
            survivor.reduce(split.kept);
            stage.survivors.push_back(survivor);
        }
    }
    rest.finish(tolerance, stage.closes, whole_scope,
                stage.allocation_requested, closed, remaining);
    stage.closed = closed;
    return Status::Applied;
}
} // namespace

execution::Status BacktestEngine::allocate_native_settlement_closes(
        NativeSettlementStage& stage, const execution::CloseScope& scope, double& remaining) const {
    stage.prepare(*this, pyramid_entries_.size(), pyramid_entries_.size());
    return allocate_closes(stage, pyramid_entries_, LotRemainder::step(execution_consumer_slot_.ptr.get()),
                           native_quantity_tolerance_, scope, nullptr, remaining);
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
    std::optional<OpeningIndex> ids;
    if (selected) {
        ids.emplace(order_machine::storage::make_pool(cache_policy_for_run().lot_cache_bytes));
        ids->pool()->set_scratch(report_scratch_directory(), scratch_io_policy_for_run());
        selection = inspect_selected_opening_set(
            *selected, action, position_cycle_seq_, pyramid_entries_, *ids, settlement_unit(*this));
        if (auto* sample = order_machine::storage::SettlementUsage::active)
            sample->selection_bytes = std::max(sample->selection_bytes, ids->pool()->usage().resident_bytes);
        stage.scoped = true;
    } else {
        selection = inspect_close_scope(
            book_or_opening, action, position_cycle_seq_, pyramid_entries_, held, settlement_unit(*this));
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
        book_or_opening, ids ? &*ids : nullptr);
    stage.selected_held = selection.held;
    stage.allocation_requested = LotRemainder::allocation(
        stage.requested, stage.scoped && reduce, selection.held, book);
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
    stage.prepare(*this, stage.flatten && !stage.scoped ? 0 : pyramid_entries_.size(),
                  stage.closes ? pyramid_entries_.size() : 0);
    if (const auto status = allocate_closes(stage, pyramid_entries_, step, native_quantity_tolerance_,
            book_or_opening, ids ? &*ids : nullptr, remaining); status != Status::Applied) {
        fail(status);
        return;
    }
    if (stage.opposite && !stage.survivors.empty()) {
        if (remaining > 0.0) { fail(Status::UnrepresentableQuantity); return; }
    } else if (transact) {
        stage.opening = internal::transaction_opening(*transact, stage.closed, book.step());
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
    stage.ticket = quote_execution_commissions(fill, stage.fx, stage.closing_quantities.data(),
        stage.closing_quantities.size(), stage.opening,
        "fee.staged.units", "fee.staged.ticket");
    double sum = 0.0;
    // Check every charge in booking order, including the opening last.
    stage.closing_quantities.push_back(stage.opening);
    for (double units : stage.closing_quantities) {
        double cost = order_action::commission_share(stage.ticket, units);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        cost = fixture_execution_value("fee.staged.cost", cost);
#endif
        if (!std::isfinite(cost)) {
            engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                                  EngineValueReason::nonfinite);
            fail(Status::InvalidAccounting);
            return;
        }
        sum += cost;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        sum = fixture_execution_value("fee.staged.sum", sum);
#endif
        if (!std::isfinite(sum)) {
            engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                                  EngineValueReason::numeric_overflow);
            fail(Status::InvalidAccounting);
            return;
        }
    }
    stage.closing_quantities.pop_back();
    auto book = stage.prefix.count ? stage.prefix.steps
        : order_action::BookSteps{LotRemainder::step(execution_consumer_slot_.ptr.get())};
    const auto* orders = NativeExecutionConsumer::settlement_book(*this);
    Balance balance;
    double held = 0;
    const auto count = [&](const order_action::SizeStep& unit) {
        balance = stage.prefix.balance;
        for (const auto& lot : stage.survivors)
            if (!balance.seed_lot(lot.qty, unit)) return false;
        held = balance.units(unit);
        return !stage.opening || balance.seed_lot(stage.opening, unit).has_value();
    };
    order_action::SizeStep unit;
    if (orders) {
        const auto chosen = Balance::seed_unit(orders->book_unit(),
            book.grid ? book.grid : order_action::quantity_unit, orders->state(),
            stage.survivor_count(), count);
        if (!chosen) {
            fail(Status::UnrepresentableQuantity);
            return;
        }
        unit = *chosen;
    } else count(unit);
    auto entries = stage.prefix.accounting;
    for (const auto& lot : stage.survivors) {
        book.add(lot.qty);
        entries.add(accounting_price(lot.price), lot.qty);
    }
    if (stage.opening > 0.0) {
        const double next = balance.units(unit);
        if (!quantity_progress(held, stage.opening, next, native_quantity_tolerance_)
            || next == held) {
            fail(Status::UnrepresentableQuantity);
            return;
        }
        book.add(stage.opening);
        entries.add(accounting_price(fill.price), stage.opening);
    }
    stage.after_qty = balance.units(unit, book);
    stage.after_price = entries.average(stage.after_qty);
    stage.exit_id = fill.id;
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
        return NativeExecutionConsumer::import_settlement(*this, one.settle(*this, fill, context, fill.id));
    NativeSettlementStage stage;
    stage_native_settlement(stage, action, fill, book_or_opening, selected, &lifecycle, fx);
    return NativeExecutionConsumer::import_settlement(
        *this, stage.commit_staged(*this, fill, lifecycle, context));
}

execution::Result BacktestEngine::commit_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context) {
    // Machine allocations have already selected the lots. Use exactly the
    // same one-lot decision as their inspection and preview, without sizing
    // the order again. Direct actions already made that decision at admit().
    if (!nonempty_lifecycle_refused(&lifecycle)) {
        if (const auto one = NativeSettlementStage::OneLot::read(stage, internal::SettlementEntry::Settle))
            return one->settle(*this, fill, context, stage.exit_id);
    }
    return stage.commit_staged(*this, fill, lifecycle, context);
}

execution::Result BacktestEngine::NativeSettlementStage::commit_staged(
        BacktestEngine& engine, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context) {
    NativeSettlementRows rows;
    if (const auto status = engine.prepare_native_settlement_commit(*this, fill, context, rows);
        status != execution::Status::Applied)
        return {status};
    if (const auto status = engine.preflight_native_settlement_effects(*this, lifecycle, rows);
        status != execution::Status::Applied)
        return {status};
    const auto after_lot = [&](const auto& remaining, double outstanding,
                               std::optional<double> settled = {}) {
        // Intermediate cuts leave zero-sized slots until the surviving
        // book is installed. The opening already has its final count,
        // which may use a coarser unit than the lots being sold.
        auto entries = prefix.accounting;
        auto balance = prefix.balance;
        const auto unit = settlement_unit(engine);
        auto book = prefix.count ? prefix.steps
            : order_action::BookSteps{LotRemainder::step(engine.execution_consumer_slot_.ptr.get())};
        for (auto i = prefix.count; i < remaining.size(); ++i) {
            const auto& lot = remaining[i];
            if (lot.qty == 0.0) continue;
            if (!settled) {
                balance.add(lot.qty, unit);
                if (!unit) book.add(lot.qty);
            }
            entries.add(engine.accounting_price(lot.price), lot.qty);
        }
        const double units = settled ? *settled : balance.units(unit, book);
        const double open = engine.position_profit_at(engine.position_side_, entries.average(units),
                                                     units, fill.price, fx);
        engine.observe_lot(engine.current_equity(), outstanding, open);
    };
    return engine.commit_prepared_native_settlement_stage(*this, fill, lifecycle, context, rows, after_lot);
}

execution::Result BacktestEngine::settle_source_staged_execution(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context) {
    NativeSettlementRows rows;
    if (const auto status = prepare_native_settlement_commit(stage, fill, context, rows);
        status != execution::Status::Applied)
        return {status};
    // Each slice has the exit of the whole close it replaces.
    for (const auto& row : rows.closed_trades) {
        for (std::size_t i = 0; i < stage.close_slice_count; ++i) {
            auto& slice = stage.close_slices[i];
            slice.exit_time = row.exit_time;
            slice.exit_id = stage.exit_id;
            slice.exit_comment = fill.comment;
            slice.exit_from_bracket = row.exit_from_bracket;
            slice.exit_intent = row.exit_intent;
        }
    }
    if (const auto status = preflight_native_settlement_effects(stage, lifecycle, rows);
        status != execution::Status::Applied)
        return {status};
    // The submitting account already sampled each cut as it happened.
    return commit_prepared_native_settlement_stage(stage, fill, lifecycle, context, rows,
                                                   [](const auto&, double, auto...) {});
}

void BacktestEngine::build_native_settlement_close_rows(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const {
    if (stage.closing_indices.empty()) return;
    // Validate the complete fill before recording any close. The fixed
    // numeric images can spill as one bounded array, without a second
    // index/payload pair or another call to the lot excursion provider.
    auto& records = rows.closed_trades.records;
    records = detail::ScratchArray<TradeLedger::StagedRecord>(
        stage.closing_indices.size(), cache_policy_for_run().lot_cache_bytes,
        report_scratch_directory(), scratch_io_policy_for_run());
    // A priced close by lot pays a ticket for each opening. A single
    // transaction shares its ticket among the cuts and any new opening.
    const auto* consumer = execution_consumer_slot_.ptr
        ? &as_native_consumer(*execution_consumer_slot_.ptr) : nullptr;
    const auto request = consumer && fill.incarnation && stage.closing_indices.size() > 1
        ? consumer->request_core().hold_live({consumer->request_core().identity(), fill.incarnation})
        : nullptr;
    for (size_t i = 0; i < stage.closing_indices.size(); ++i) {
        const auto& lot = pyramid_entries_[stage.closing_indices[i]];
        const auto units = stage.closing_quantities[i];
        const auto basis = request && consumer->request_core().closes_by_lot(*request)
            ? order_action::commission_basis(execution_commission_at(fill.price, units, stage.fx), units)
            : stage.ticket;
        auto trade = build_close_trade_with_costs(lot, units, fill.price, stage.was_long,
            allocated_entry_commission(lot, units), order_action::commission_share(basis, units), context);
        trade.exit_from_bracket = stage.exit_from_bracket;
        trade.exit_intent = stage.exit_intent;
        trade.close_cause = fill.close_cause;
        if (trade.pnl > 0) ++rows.wins;
        else if (trade.pnl < 0) ++rows.losses;
        else ++rows.evens;
        records[i] = TradeLedger::stage_numeric(trade);
    }
}

double BacktestEngine::NativeSettlementStage::booked_profit(
        const BacktestEngine& engine, std::size_t cut, const Trade& row) const {
    const auto index = closing_indices[cut];
    const auto& lot = engine.pyramid_entries_[index];
    // Use the book's actual remainder, which can differ from subtracting
    // two floating quantities. A whole close releases exactly the row fee.
    const auto kept = std::lower_bound(survivors.begin(), survivors.end(), index,
        [](const detail::StagedLot& item, std::size_t i) { return item.index < i; });
    const double left = kept != survivors.end() && kept->index == index ? kept->qty : 0.0;
    const double paid = order_action::released_entry_fee(
        {lot.entry_commission_account, lot.entry_commission_count}, lot.qty, left);
    const double gross = engine.lot_profit(row.entry_price, row.exit_price, row.qty, row.is_long, fx);
    return order_action::after_fees(gross, paid, row.exit_commission);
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
        && (position_side_ == PositionSide::FLAT || !stage.survivor_count())
        && (next_position_cycle_seq_ <= 0
            || next_position_cycle_seq_ == std::numeric_limits<int64_t>::max()))
        throw std::overflow_error("position cycle sequence exhausted");
    if (!std::isfinite(stage.after_qty) || !std::isfinite(stage.after_price))
        return Status::InvalidAccounting;

    auto sums = closed_profit_sums();
    std::size_t cut = 0;
    for (const auto& trade : rows.closed_trades) {
        if (!internal::closed_row_all_finite(trade))
            return Status::InvalidAccounting;
        sums.add(stage.booked_profit(*this, cut++, trade));
    }
    if (auto* sample = order_machine::storage::SettlementUsage::active) {
        sample->closes = std::max(sample->closes, rows.closed_trades.size());
        sample->ledger_bytes = std::max(sample->ledger_bytes, rows.closed_trades.cache_bytes());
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

auto BacktestEngine::NativeSettlementStage::OneLot::read(
        const NativeSettlementStage& stage, internal::SettlementEntry entry) -> std::optional<OneLot> {
    const unsigned mode = settlement_path_mode.load(std::memory_order_relaxed);
    const bool fused = !(mode & kSettlementStagedOnly) && stage.phase == Phase::Ready
        && !stage.survivor_count() && stage.closing_indices.size() <= 1;
    if (mode & kSettlementCounting) count(entry, fused);
    if (!fused) return std::nullopt;
    // A whole lot can differ by one ulp from the quantity charged to the order.
    const double closing = stage.closing_indices.empty() ? 0.0 : stage.closing_quantities[0];
    return OneLot{stage.incoming, stage.was_long, stage.closes, closing, stage.closed,
                  stage.opening, stage.ticket, stage.after_qty, stage.after_price, stage.fx};
}

execution::SettlementInspection BacktestEngine::NativeSettlementStage::inspect(
        const BacktestEngine& engine, const execution::Fill& fill) const {
    if (const auto one = OneLot::read(*this, internal::SettlementEntry::Inspect))
        return one->inspect(engine, fill);
    return engine.inspect_native_settlement_stage(*this, fill);
}

execution::Status BacktestEngine::NativeSettlementStage::preview(
        const BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        execution::AccountEffectProjection& account, detail::PreviewProfits row_pnl,
        std::optional<OneLot>* kept) const {
    if (const auto one = OneLot::read(*this, internal::SettlementEntry::Preview)) {
        if (kept) *kept = one;
        return one->preview(engine, fill, context, account, row_pnl, true);
    }
    NativeSettlementRows rows;
    const auto readiness = engine.prepare_native_settlement_commit(*this, fill, context, rows);
    account = engine.project_native_settlement_stage(*this, fill);
    row_pnl.prepare(readiness == execution::Status::Applied ? rows.closed_trades.size() : 0);
    if (readiness == execution::Status::Applied)
        for (const auto& row : rows.closed_trades) row_pnl.push_back(row.pnl);
    return readiness;
}

execution::Status BacktestEngine::NativeSettlementStage::OneLot::preview_keeping(
        const BacktestEngine& engine, const execution::Action& action,
        const execution::Fill& fill, const execution::PhysicalExecutionContext& context,
        execution::CloseScope scope, const execution::SelectedOpeningSet* selected,
        execution::AccountEffectProjection& account, detail::PreviewProfits row_pnl,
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
    row_pnl.prepare(readiness == execution::Status::Applied ? rows.closed_trades.size() : 0);
    if (readiness == execution::Status::Applied) {
        for (const auto& row : rows.closed_trades) row_pnl.push_back(row.pnl);
    }
    return readiness;
}

execution::Status BacktestEngine::NativeSettlementStage::OneLot::preview_keeping(
        const BacktestEngine& engine, const execution::ReverseTo& reversal,
        const execution::Fill& fill, const execution::PhysicalExecutionContext& context,
        execution::AccountEffectProjection& account, detail::PreviewProfits row_pnl,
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
    row_pnl.prepare(readiness == execution::Status::Applied ? rows.closed_trades.size() : 0, false);
    if (readiness == execution::Status::Applied) {
        for (const auto& row : rows.closed_trades) row_pnl.push_back(row.pnl);
    }
    return readiness;
}

std::optional<execution::Result> BacktestEngine::NativeSettlementStage::OneLot::settle_kept(
        BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context, std::string_view exit_id) const {
    const unsigned mode = settlement_path_mode.load(std::memory_order_relaxed);
    if (mode & kSettlementStagedOnly) return std::nullopt;
    if (mode & kSettlementCounting) count(internal::SettlementEntry::Settle, true);
    return settle(engine, fill, context, exit_id);
}

execution::Status BacktestEngine::preflight_native_settlement_effects(
        const NativeSettlementStage& stage,
        const execution::LifecycleEffects& lifecycle,
        const NativeSettlementRows& rows) {
    // Non-empty lifecycle is refused in stage_native_settlement (A41(4) /
    // ab9714be order). Ready stages that reach here carry an empty batch.
    (void)lifecycle;
    const auto& closed_trades = rows.closed_trades;
    const auto maximum = std::numeric_limits<int>::max();
    if (win_trades_count_ + rows.wins > maximum || loss_trades_count_ + rows.losses > maximum
        || eventrades_count_ + rows.evens > maximum)
        throw std::overflow_error("closed trade counter exhausted");
    std::int64_t entry_count = position_entry_count_;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    entry_count = fixture_execution_counter("counter.staged.entry", entry_count);
#endif
    if (stage.opening > 0.0 && stage.survivor_count()
        && entry_count == std::numeric_limits<int>::max())
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position entry counter exhausted");

    const size_t events = closed_trades.size() + (stage.opening > 0.0 ? 1 : 0);
    if (stream_observe_actions_) {
        if (events > std::numeric_limits<uint64_t>::max() - stream_action_sequence_)
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                             "stream action sequence overflow");
        stream_order_actions_.prepare(events,cache_policy_for_run().output_cache_bytes,
            report_scratch_directory(),scratch_io_policy_for_run());
    }
    reserve_effects(trades_, closed_trades.size());
    if (stage.opening > 0.0) reserve_effects(pyramid_entries_, 1);
    return execution::Status::Applied;
}

template<class AfterLot>
execution::Result BacktestEngine::commit_prepared_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::LifecycleEffects& lifecycle,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows, AfterLot after_lot) {
    auto& closed_trades = rows.closed_trades;
    const size_t first_trade = trades_.size();
    const size_t first_action = stream_order_actions_.size();

    // Commit through the existing accounting/observation sinks. Allocation or
    // lifecycle exceptions still abort the owning engine run; this internal
    // synchronous kernel does not promise recovery/replay of a failed commit.
    // Lifecycle effects are already reflected by the native request core.
    auto* consumer = execution_consumer_slot_.ptr
        ? &as_native_consumer(*execution_consumer_slot_.ptr) : nullptr;
    if (!closed_trades.empty()) {
        auto prefix = trade_list_fold();
        std::size_t removed = 0;
        for (size_t i = 0; i < closed_trades.size(); ++i) {
            const auto index = stage.closing_indices[i];
            if (consumer && consumer->has_position_margin()) {
                const double cut = stage.closing_quantities[i];
                removed += cut == pyramid_entries_[index].qty;
                // Only earlier rows have posted to the balance.
                consumer->observe_margin_cut(*this, stage.survivors.data(), index + 1 - removed,
                                             index, cut, fill.price, stage.fx);
            }
            // A partial cut can precede the last row of a per-lot exit.
            const bool last = i + 1 == closed_trades.size();
            auto trade = closed_trades[i];
            const double booked = stage.booked_profit(*this, i, trade);
            auto& qty = pyramid_entries_[index].qty;
            if (stage.closing_quantities[i] >= qty) qty = 0;
            else {
                const auto kept = std::lower_bound(stage.survivors.begin(), stage.survivors.end(), index,
                    [](const auto& lot, std::size_t i) { return lot.index < i; });
                qty = kept != stage.survivors.end() && kept->index == index ? kept->qty : 0;
            }
            double outstanding = 0.0;
            if (last) {
                for (const auto& lot : stage.survivors)
                    outstanding += allocated_entry_commission(pyramid_entries_[lot.index], lot.qty);
                // Reuse the exact survivor fold. Subtracting cuts from the
                // previous total would change the order of floating additions.
                open_entry_fee_total_ = outstanding;
            } else outstanding = open_entry_fees(pyramid_entries_);
            // Reservation can move the lot vector, but compaction follows
            // the last close. Resolve the text by the original lot index.
            trade.entry_id = pyramid_entries_[index].entry_id;
            if (stage.label_entry) stage.label_entry(index, trade.entry_id);
            trade.entry_comment = pyramid_entries_[index].entry_comment;
            trade.exit_id = stage.exit_id;
            trade.exit_comment = fill.comment;
            internal::set_close_total(trade, prefix, outstanding);
            record_close_trade(std::move(trade), booked, outstanding, fill.id);
            if (last) after_lot(stage.survivors, outstanding);
            else after_lot(pyramid_entries_, outstanding);
        }
    }
    if (stage.closed > 0.0) {
        if (stage.survivors.empty()) {
            reset_position_state_to_flat();
        } else {
            if (consumer) {
                for (std::size_t i = stage.closing_indices.size(); i-- > 0;) {
                    const auto index = stage.closing_indices[i];
                    if (pyramid_entries_[index].qty == 0.0)
                        consumer->forget_fee_marks(index);
                }
            }
            // Survivor indices are in original book order. Compact towards
            // the front without overwriting a later source or copying text.
            std::size_t dest = 0;
            for (const auto& lot : stage.survivors) {
                if (dest != lot.index) pyramid_entries_[dest] = std::move(pyramid_entries_[lot.index]);
                lot.apply(pyramid_entries_[dest++]);
            }
            pyramid_entries_.resize(dest);
            position_qty_ = stage.after_qty;
            position_entry_price_ = stage.after_price;
            position_entry_count_ = static_cast<int>(pyramid_entries_.size());
        }
        // A new opening can notify a reader as soon as it enters the book.
        range_end_trades_.retain_survivors(stage.survivors.data(), stage.survivors.size());
    }
    if (stage.opening > 0.0) {
        PyramidEntry lot{fill.price, context.effective_time_ms, stage.opening, fill.id,
                         context.interval_index, fill.comment};
        lot.entry_incarnation = fill.incarnation;
        lot.set_entry_commission(stage.ticket);
        if (position_side_ == PositionSide::FLAT) {
            open_quoted_position(stage.incoming, std::move(lot), stage.after_price, stage.fx);
        } else {
            // An addition can follow a host edit to the quantities or fee bases.
            if (stage.prefix.count) open_entry_fee_total_ = stage.prefix.fees;
            append_quoted_lot(std::move(lot), stage.after_qty, stage.after_price);
        }
        after_lot(pyramid_entries_, open_entry_fee_total_, stage.after_qty);
    }
    if (stream_observe_actions_) stream_refresh_action_metadata(first_action, first_trade);
    execution::Result applied;
    applied.status = execution::Status::Applied;
    applied.closed_units = stage.closed;
    applied.opened_units = signed_opening(stage.incoming, stage.opening);
    applied.current_ticket = stage.ticket.amount;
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
    out.opened_units = signed_opening(stage.incoming, stage.opening);
    out.resulting_abs_units = stage.after_qty;
    out.resulting_lot_count = stage.survivor_count() + (stage.opening > 0.0 ? 1 : 0);
    out.resulting_abs_notional = settlement_notional(stage.after_qty, fill.price,
                                                    syminfo_.pointvalue, fx);
    out.current_ticket = stage.ticket.amount;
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
        const auto unit = settlement_unit(*this);
        Balance balance;
        order_action::BookSteps book{LotRemainder::step(execution_consumer_slot_.ptr.get())};
        for (const auto& lot : pyramid_entries_) {
            balance.add(lot.qty, unit);
            if (!unit) book.add(lot.qty);
        }
        const double abs_units = balance.units(unit, book);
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
        && (position_side_ == PositionSide::FLAT || !stage.survivor_count())
        && (next_cycle <= 0 || next_cycle == std::numeric_limits<int64_t>::max()))
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position cycle sequence exhausted");

    execution::PhysicalExecutionContext context;
    context.account_fx = stage.fx;
    NativeSettlementRows rows;
    build_native_settlement_close_rows(stage, fill, context, rows);

    auto sums = closed_profit_sums();
    std::size_t cut = 0;
    for (const auto& trade : rows.closed_trades) {
        if (!std::isfinite(trade.pnl) || !std::isfinite(trade.commission))
            return invalid_projection(Status::InvalidAccounting);
        sums.add(stage.booked_profit(*this, cut++, trade));
    }
    const double realized = initial_capital_ + sums.net();
    if (!std::isfinite(realized))
        return invalid_projection(Status::InvalidAccounting);

    const double fx = stage.fx;
    const double pv = syminfo_.pointvalue;
    const PositionSide resulting_side = stage.survivor_count()
        ? position_side_
        : stage.opening > 0.0 ? stage.incoming : PositionSide::FLAT;
    double remaining = stage.prefix.fees;
    for (const auto& lot : stage.survivors) {
        if (!std::isfinite(lot.qty) || lot.qty <= 0.0 || !std::isfinite(lot.price))
            return invalid_projection(Status::InvalidAccounting);
        remaining += allocated_entry_commission(pyramid_entries_[lot.index], lot.qty);
    }
    remaining = projected_entry_cost(remaining, stage.ticket, stage.opening);
    const double open = position_profit_at(
        resulting_side, stage.after_price, stage.after_qty, fill.price, fx);
    const double equity = realized + (open - remaining);
    if (!std::isfinite(remaining) || !std::isfinite(equity)
        || !std::isfinite(stage.after_qty)
        || !std::isfinite(stage.ticket.amount))
        return invalid_projection(Status::InvalidAccounting);

    execution::AccountEffectProjection out;
    out.status = Status::Applied;
    out.closed_units = stage.closed;
    out.opened_units = signed_opening(stage.incoming, stage.opening);
    out.resulting_abs_units = stage.after_qty;
    out.resulting_lot_count = stage.survivor_count() + (stage.opening > 0.0 ? 1 : 0);
    out.resulting_abs_notional = settlement_notional(stage.after_qty, fill.price, pv, fx);
    out.current_ticket = stage.ticket.amount;
    out.would_open = stage.opening > 0.0;
    out.incoming_short = stage.incoming == PositionSide::SHORT;
    out.realized_balance = realized;
    out.remaining_entry_cost = remaining;
    out.marked_equity = equity;
    if (out.resulting_lot_count == 0) {
        out.cycle_after = 0;
        out.signed_units_after = 0.0;
    } else if (stage.survivor_count()) {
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

double BacktestEngine::execution_ticket(const execution::Fill& fill, double units, double fx) const {
    if (fill.commission_account) return *fill.commission_account;
    const double ticket = execution_commission_at(fill.price, units, fx);
    return commission_type_ == CommissionType::CASH_PER_ORDER
        ? ticket : checked_modeled_execution_commission(ticket);
}

order_action::CommissionBasis BacktestEngine::quote_execution_commissions(
        const execution::Fill& fill, double fx,
        const double* closed_units, size_t count, double opening_units,
        [[maybe_unused]] const char* units_site, [[maybe_unused]] const char* ticket_site) const {
    order_action::BookSteps book{LotRemainder::step(execution_consumer_slot_.ptr.get())};
    double units = opening_units;
    if (opening_units > 0.0) book.add(opening_units);
    for (size_t i = 0; i < count; ++i) {
        units += closed_units[i];
        book.add(closed_units[i]);
    }
    units = book.units(units);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    units = fixture_execution_value(units_site, units);
#endif
    if (units == 0.0) return {};
    if (!std::isfinite(units)) {
        engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                              EngineValueReason::numeric_overflow);
        return {std::numeric_limits<double>::quiet_NaN()};
    }
    double ticket = execution_ticket(fill, units, fx);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    ticket = fixture_execution_value(ticket_site, ticket);
#endif
    if (!std::isfinite(ticket)) {
        engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
            fill.commission_account ? EngineValueReason::nonfinite
                                    : EngineValueReason::numeric_overflow);
        return {std::numeric_limits<double>::quiet_NaN()};
    }
    return order_action::commission_basis(ticket, units);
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
    double fees = 0.0;
    for (const auto& lot : pyramid_entries_) {
        if (!std::isfinite(lot.qty) || lot.qty <= 0.0 || !std::isfinite(lot.price))
            return std::numeric_limits<double>::quiet_NaN();
        fees += open_entry_commission(lot);
    }
    return current_equity() + (open_profit_at(price, fx) - fees);
}

} // namespace pineforge
