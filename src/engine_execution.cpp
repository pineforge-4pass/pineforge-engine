#include "engine_internal.hpp"
#include "engine_settlement_stage.hpp"
#include "native_execution_consumer.hpp"
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <utility>

namespace pineforge {
namespace order_machine {
order_action::CommissionBasis order_ticket(const Terms&, double, double, double);
double booked_average(EntryValue, double, std::size_t,
    const std::function<std::pair<double, double>(std::size_t)>&, double, double,
    order_action::Arithmetic);
}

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

// The fees that stay open are in the losses, or come off the open profit.
double projected_equity(double capital, const internal::ProfitSums& closed, double fees, double open,
                        bool in_losses) noexcept {
    return in_losses ? capital + closed.net(fees) + open : capital + closed.net() + (open - fees);
}

// What one closing row shows of its lot's opening, of both fees and of its profit: what the
// account has booked for its cut. A preview comes before that. It reads the lot, takes the
// same shares of the two fees itself and leaves the profit to be worked out from them.
struct RowTerms {
    double entry_price, entry_fee, exit_fee;
    std::optional<double> profit;
};
template<class Share>
RowTerms row_terms(
        const order_machine::CutRows<order_machine::Account::Posted>* booked_cuts, std::size_t i,
        const PyramidEntry& lot, double units, order_action::Arithmetic how, Share exit_share) {
    if (!booked_cuts) return {lot.price, lot.entry_fee(units, how), exit_share().amount, {}};
    const auto cut = (*booked_cuts)[i];
    return {cut.entry, cut.entry_fee, cut.exit_fee, cut.profit};
}

template<class T, class Allocator>
void reserve_effects(std::vector<T, Allocator>& values, size_t extra) {
    if (extra > values.max_size() - values.size())
        throw std::length_error("execution effect capacity exhausted");
    const size_t required = values.size() + extra;
    if (required <= values.capacity()) return;
    const size_t grown = values.capacity() > values.max_size() / 2
        ? values.max_size() : values.capacity() * 2;
    values.reserve(std::max(required, grown));
}

// The place of a lot that has left in front is room too.
template<class T, class Allocator>
void reserve_effects(detail::RowList<T, Allocator>& values, size_t extra) {
    if (values.capacity() - values.size() < extra) reserve_effects(values.vector(), extra);
}

// The ledger finds room row by row. It only has to be able to number them all.
void reserve_effects(const TradeLedger& values, size_t extra) {
    if (extra > std::numeric_limits<size_t>::max() - values.size())
        throw std::length_error("execution effect capacity exhausted");
}

using Balance = detail::LotTotals::Balance;

// The openings that a scope names: one, or none for the whole book.
std::optional<execution::SelectedOpeningSet> named_openings(const execution::CloseScope& scope) {
    const auto* one = std::get_if<execution::OpeningExposure>(&scope);
    if (!one) return std::nullopt;
    return execution::SelectedOpeningSet{one->cycle, {one->incarnation}};
}

double declared_step(const IExecutionConsumer* consumer) {
    const auto* spec = consumer ? as_native_consumer(*consumer).state_spec() : nullptr;
    return spec ? spec->quantity_grid.value_or(0.0) : 0.0;
}

execution::AccountEffectProjection invalid_projection(execution::Status status) {
    execution::AccountEffectProjection out;
    out.status = status;
    return out;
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
        detail::StageRows<TradeLedger::Numbers> records;
        const TradeLedger::Numbers* begin() const { return records.begin(); }
        const TradeLedger::Numbers* end() const { return records.end(); }
        std::size_t size() const { return records.size(); }
        bool empty() const { return !size(); }
        std::size_t cache_bytes() const { return records.resident_bytes(); }
    } closed_trades;
    std::int64_t wins = 0, losses = 0, evens = 0;
};

bool BacktestEngine::NativeSettlementStage::OneLot::enabled() noexcept {
    return !(settlement_path_mode.load(std::memory_order_relaxed) & kSettlementStagedOnly);
}

void BacktestEngine::NativeSettlementStage::OneLot::count(
        internal::SettlementEntry entry, bool fused) noexcept {
    auto& counts = fused ? settlement_path_fused : settlement_path_staged;
    counts[static_cast<int>(entry)].fetch_add(1, std::memory_order_relaxed);
}

order_action::OrderFee BacktestEngine::NativeSettlementStage::order_fee(
        const BacktestEngine& engine, const order_action::CommissionBasis& ticket, double price, double fx,
        bool named, double opening, const double* closing, std::size_t closes) {
    return order_action::order_fee(ticket, named, engine.commission_type_, engine.commission_value_, price,
                                   engine.syminfo_.pointvalue, fx, opening, closes,
                                   [closing](std::size_t i) { return closing[i]; });
}

// The numbers of build_native_settlement_close_rows' one row, before its
// cause. The texts stay with the lot and the fill until the ledger packs them.
TradeLedger::Numbers BacktestEngine::NativeSettlementStage::OneLot::close_row(
        const BacktestEngine& engine, const detail::FillView& fill,
        const execution::PhysicalExecutionContext& context, bool named) const {
    const PyramidEntry& lot = engine.pyramid_entries_.front();
    const auto terms = row_terms(booked_cuts, 0, lot, closing, ticket.how, [&] {
        return order_fee(engine, ticket, fill.price, fx, named, opening, &closing, 1).next(closing, !opening);
    });
    return engine.build_close_numbers(lot, terms.entry_price, closing, fill.price, was_long,
        terms.entry_fee, terms.exit_fee, context, terms.profit);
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
        const BacktestEngine& engine, const execution::Fill& fill,
        const TradeLedger::Numbers* row) const {
    using execution::Status;
    if (opening > 0.0
        && (engine.next_position_cycle_seq_ <= 0
            || engine.next_position_cycle_seq_ == std::numeric_limits<int64_t>::max()))
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position cycle sequence exhausted");

    std::optional<TradeLedger::Numbers> built;
    if (closes && !row) {
        execution::PhysicalExecutionContext at_rate;
        at_rate.account_fx = fx;
        built.emplace(close_row(engine, fill, at_rate, fill.commission_account.has_value()));
        row = &*built;
    }
    auto sums = engine.closed_profit_sums();
    if (row) sums.add(row->pnl);
    const double realized = engine.initial_capital_ + sums.net();

    const double account_fx = fx;
    const double pv = engine.syminfo_.pointvalue;
    const bool in_losses = engine.losses_hold_open_fees();
    double carried = in_losses ? engine.open_entry_fee_total_ : 0.0;
    if (in_losses && row) carried -= row->entry_commission;
    // The mark takes the average of the book, for one entry as for several. In an account
    // that adds lot by lot the entry stands at its own price.
    const auto* account = engine.trade_account();
    const double entry = account && account->lot_by_lot() ? fill.price : after_price;
    double remaining = carried;
    if (opening) {
        auto shares = order_fee(engine, ticket, fill.price, fx, fill.commission_account.has_value(), opening,
                                &closing, closes);
        if (row) shares.left -= row->exit_commission;
        remaining += shares.next(opening, true).amount;
    }
    const double open = engine.position_profit_at(
        opening > 0.0 ? incoming : PositionSide::FLAT, entry, after_qty, fill.price, fx);
    const double equity = projected_equity(engine.initial_capital_, sums, remaining, open, in_losses);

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
    if (!std::isfinite(out.signed_units_after))
        return invalid_projection(Status::InvalidAccounting);
    return out;
}

execution::Status BacktestEngine::NativeSettlementStage::OneLot::prepare(
        const BacktestEngine& engine) const {
    using execution::Status;
    if (opening > 0.0
        && (engine.next_position_cycle_seq_ <= 0
            || engine.next_position_cycle_seq_ == std::numeric_limits<int64_t>::max()))
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position cycle sequence exhausted");
    return std::isfinite(after_qty) ? Status::Applied : Status::InvalidAccounting;
}

execution::Status BacktestEngine::NativeSettlementStage::OneLot::preview(
        const BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        execution::AccountEffectProjection& account, detail::PreviewProfits row_pnl) const {
    std::optional<TradeLedger::Numbers> row;
    if (closes) row.emplace(close_row(engine, fill, context, fill.commission_account.has_value()));
    const auto readiness = prepare(engine);
    account = project(engine, fill, row && !engine.lot_excursion_hook_ ? &*row : nullptr);
    row_pnl.prepare(readiness == execution::Status::Applied && row ? 1 : 0);
    if (readiness == execution::Status::Applied) {
        if (row) row_pnl.push_back(row->pnl);
    }
    return readiness;
}

execution::Result BacktestEngine::NativeSettlementStage::OneLot::settle(
        BacktestEngine& engine, const detail::FillView& fill,
        const execution::PhysicalExecutionContext& context, std::string_view exit_id) const {
    if (!closes) return book(engine, fill, context, nullptr, {});
    const auto& lot = engine.pyramid_entries_.front();
    // Built in the ledger's window, or beside it where the row goes straight to its files.
    TradeLedger::Numbers beside;
    auto* place = engine.trades_.room({lot.entry_id, lot.entry_comment, fill.comment, exit_id});
    if (!place) place = &beside;
    auto& row = *::new (static_cast<void*>(place)) TradeLedger::Numbers(close_row(engine, fill, context));
    row.close.cause = static_cast<std::uint64_t>(fill.close_cause);
    return book(engine, fill, context, &row, exit_id);
}

execution::Result BacktestEngine::NativeSettlementStage::OneLot::book(
        BacktestEngine& engine, const detail::FillView& fill,
        const execution::PhysicalExecutionContext& context, TradeLedger::Numbers* row,
        std::string_view exit_id) const {
    const size_t count = row ? 1 : 0;
    if (const auto status = prepare(engine); status != execution::Status::Applied)
        return {status};

    // preflight_native_settlement_effects: append_closed_trade asks the
    // trade counters for the one row before it changes anything, and the
    // ledger refuses a row that it can't number. Nothing survives, so the
    // entry counter is never asked for another lot.
    const size_t events = count + (opening > 0.0 ? 1 : 0);
    if (engine.stream_observe_actions_) {
        if (events > std::numeric_limits<uint64_t>::max() - engine.stream_action_sequence_)
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                             "stream action sequence overflow");
        engine.stream_order_actions_.prepare(events,engine.cache_policy_for_run().output_cache_bytes,
            engine.report_scratch_directory(),engine.scratch_io_policy_for_run());
    }
    if (opening > 0.0) reserve_effects(engine.pyramid_entries_.room(), 1);

    // commit_prepared_native_settlement_stage.
    const size_t first_trade = engine.trades_.size();
    const size_t first_action = engine.stream_order_actions_.size();
    if (row) {
        // The total behind a lone row. Where the losses hold the open fees, the account says
        // what is left of them. Otherwise nothing is left to charge. The ledger adds the row
        // to its own totals.
        const auto cut = (*booked_cuts)[0];
        auto prefix = engine.trade_list_fold();
        const bool in_losses = engine.losses_hold_open_fees();
        if (in_losses) engine.open_entry_fee_total_ = row->outstanding = cut.open_fees;
        internal::set_close_total(*row, prefix, row->outstanding, in_losses);
        // The trade names the exit; the order keeps its own id.
        const auto& lot = engine.pyramid_entries_.front();
        engine.append_closed_trade(*row, {lot.entry_id, lot.entry_comment, fill.comment, exit_id},
                                   cut.booked, fill.id);
    }
    if (closed > 0.0) {
        engine.reset_position_state_to_flat();
        engine.range_end_trades_.retain_survivors(nullptr, 0);
    }
    if (opening > 0.0) {
        // Built where the call takes it, so that its texts move only once.
        const auto opened = [&] {
            PyramidEntry lot{fill.price, context.effective_time_ms, opening, fill.id,
                             context.interval_index, fill.comment};
            lot.entry_incarnation = fill.incarnation;
            lot.set_entry_commission(booked_by ? booked_by->state().lots.back().fee : ticket);
            lot.uncounted = uncounted;
            return lot;
        };
        // No lot survives this pass, so the position is flat here.
        engine.open_quoted_position(incoming, opened(), after_price);
        engine.open_entry_fee_total_ = after_fees;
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

void BacktestEngine::finish_native_settlement_stage(NativeSettlementStage& stage,
        const execution::Fill& fill, const order_action::SizeStep& unit) const {
    using execution::Status;
    auto fail = [&](Status status) {
        stage.phase = NativeSettlementStage::Phase::Invalid;
        stage.status = status;
    };
    stage.ticket = quote_execution_commissions(fill, stage.fx, stage.closing_quantities.data(),
        stage.closing_quantities.size(), stage.opening);
    Balance balance;
    order_machine::EntryValue entries;
    bool counted = true;
    stage.each_survivor(pyramid_entries_, [&](std::size_t, double price, double units) {
        counted = counted && balance.try_add(units, unit).steps;
        entries.add(price, units);
    });
    if (!counted || (stage.opening && !balance.try_add(stage.opening, unit).steps)) {
        fail(Status::UnrepresentableQuantity);
        return;
    }
    stage.after_qty = balance.units(unit);
    stage.after_price = order_machine::booked_average(entries, stage.after_qty, 0, {}, fill.price,
                                                      stage.opening, arithmetic());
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
    return inspect_native_settlement_stage(
        NativeExecutionConsumer::what_if(*this, reversal, nullptr, fill, fx), fill);
}

execution::AccountEffectProjection BacktestEngine::project_native_reversal_v1(
        const execution::ReverseTo& reversal, const execution::Fill& fill) const {
    return project_native_settlement_stage(NativeExecutionConsumer::what_if(
        *this, reversal, nullptr, fill, active_account_currency_fx()), fill);
}

execution::Result BacktestEngine::commit_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context) {
    // Machine allocations have already selected the lots. Use exactly the
    // same one-lot decision as their inspection and preview, without sizing
    // the order again.
    if (const auto one = NativeSettlementStage::OneLot::read(stage, internal::SettlementEntry::Settle))
        return one->settle(*this, fill, context, stage.exit_id);
    return stage.commit_staged(*this, fill, context);
}

execution::Result BacktestEngine::NativeSettlementStage::commit_staged(
        BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context) {
    NativeSettlementRows rows;
    if (const auto status = engine.prepare_native_settlement_commit(*this, fill, context, rows);
        status != execution::Status::Applied)
        return {status};
    engine.preflight_native_settlement_effects(*this, rows);
    return engine.commit_prepared_native_settlement_stage(*this, fill, context, rows);
}

void BacktestEngine::build_native_settlement_close_rows(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const {
    if (stage.closing_indices.empty()) return;
    // Validate the complete fill before recording any close. The rows'
    // numbers can spill as one bounded array, without a second
    // index/payload pair or another call to the lot excursion provider.
    auto& records = rows.closed_trades.records;
    auto bytes = cache_policy_for_run().lot_cache_bytes;
    records.prepare(stage.closing_indices.size(), bytes,
                    report_scratch_directory(), scratch_io_policy_for_run());
    std::optional<order_action::OrderFee> shares; // of a fill that no account has booked yet
    for (size_t i = 0; i < stage.closing_indices.size(); ++i) {
        const auto& lot = pyramid_entries_[stage.closing_indices[i]];
        const auto units = stage.closing_quantities[i];
        // The texts join the row when it is booked.
        TradeLedger::Numbers row;
        if (i < stage.close_slice_count) {
            row = TradeLedger::numbers_of(stage.close_slices[i].row);
            row.entry_time = lot.time;
            row.exit_time = context.effective_time_ms;
            row.entry_bar_index = lot.entry_bar_index;
            row.exit_bar_index = context.interval_index;
            row.entry_incarnation = lot.entry_incarnation;
            row.close.closes_before_entry = lot.closes_before_entry;
        } else {
            const auto terms = row_terms(stage.booked_cuts, i, lot, units, stage.ticket.how, [&] {
                if (!shares) shares.emplace(stage.order_fee(*this, fill));
                return shares->next(units, !stage.opening && i + 1 == stage.closing_indices.size());
            });
            row = build_close_numbers(lot, terms.entry_price, units, fill.price, stage.was_long,
                terms.entry_fee, terms.exit_fee, context, terms.profit);
        }
        row.close.exit_from_bracket = stage.exit_from_bracket;
        row.close.exit_intent = static_cast<std::uint64_t>(stage.exit_intent);
        row.close.cause = static_cast<std::uint64_t>(fill.close_cause);
        if (row.pnl > 0) ++rows.wins;
        else if (row.pnl < 0) ++rows.losses;
        else ++rows.evens;
        records.push_back(row);
    }
}

execution::Status BacktestEngine::prepare_native_settlement_commit(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const {
    using execution::Status;
    if (stage.phase != NativeSettlementStage::Phase::Ready)
        return stage.status;

    build_native_settlement_close_rows(stage, fill, context, rows);
    if (stage.opens()
        && (position_side_ == PositionSide::FLAT || !stage.survivor_count())
        && (next_position_cycle_seq_ <= 0
            || next_position_cycle_seq_ == std::numeric_limits<int64_t>::max()))
        throw std::overflow_error("position cycle sequence exhausted");
    if (!std::isfinite(stage.after_qty))
        return Status::InvalidAccounting;

    // Money stays in the book as computed, including infinities and NaNs.
    // Only a published report turns those numbers into absent values.
    if (auto* sample = order_machine::storage::SettlementUsage::active) {
        sample->closes = std::max(sample->closes, rows.closed_trades.size());
        sample->ledger_bytes = std::max(sample->ledger_bytes, rows.closed_trades.cache_bytes());
    }
    return Status::Applied;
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
                  stage.opening, stage.ticket, stage.after_qty, stage.after_price, stage.fx,
                  stage.uncounted, stage.booked_cuts, stage.after_fees, stage.booked_by};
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
        detail::Room<OneLot>* kept) const {
    if (const auto one = OneLot::read(*this, internal::SettlementEntry::Preview)) {
        if (kept) kept->emplace() = *one;
        return one->preview(engine, fill, context, account, row_pnl);
    }
    NativeSettlementRows rows;
    const auto readiness = engine.prepare_native_settlement_commit(*this, fill, context, rows);
    account = engine.project_native_settlement_stage(*this, fill);
    row_pnl.prepare(readiness == execution::Status::Applied ? rows.closed_trades.size() : 0);
    if (readiness == execution::Status::Applied)
        for (const auto& row : rows.closed_trades) row_pnl.push_back(row.pnl);
    return readiness;
}

execution::Result BacktestEngine::NativeSettlementStage::OneLot::settle_kept(
        BacktestEngine& engine, const detail::FillView& fill,
        const execution::PhysicalExecutionContext& context) const {
    if (settlement_path_mode.load(std::memory_order_relaxed) & kSettlementCounting)
        count(internal::SettlementEntry::Settle, true);
    return settle(engine, fill, context, fill.id);
}

void BacktestEngine::preflight_native_settlement_effects(
        const NativeSettlementStage& stage, const NativeSettlementRows& rows) {
    const auto& closed_trades = rows.closed_trades;
    check_closed_counts(rows.wins, rows.losses, rows.evens);
    if (stage.opens() && stage.survivor_count()
        && position_entry_count_ == std::numeric_limits<int>::max())
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position entry counter exhausted");

    const size_t events = closed_trades.size() + (stage.opens() ? 1 : 0);
    if (stream_observe_actions_) {
        if (events > std::numeric_limits<uint64_t>::max() - stream_action_sequence_)
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                             "stream action sequence overflow");
        stream_order_actions_.prepare(events,cache_policy_for_run().output_cache_bytes,
            report_scratch_directory(),scratch_io_policy_for_run());
    }
    reserve_effects(trades_, closed_trades.size());
    if (stage.opens()) reserve_effects(pyramid_entries_.room(), 1);
}

execution::Result BacktestEngine::commit_prepared_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) {
    auto& closed_trades = rows.closed_trades;
    const size_t first_trade = trades_.size();
    const size_t first_action = stream_order_actions_.size();

    // Commit through the existing accounting/observation sinks. Allocation
    // exceptions still abort the owning engine run; this internal synchronous
    // kernel does not promise recovery/replay of a failed commit.
    const bool in_losses = losses_hold_open_fees();
    // Of a fill that leaves a rest of a lot, that lot stays and is another one from here on.
    const auto closed_lot = [&](size_t index) -> PyramidEntry& {
        return stage.rests ? pyramid_entries_[index] : pyramid_entries_.taken(index);
    };
    if (!closed_trades.empty()) {
        const bool by_script = stage.exit_from_bracket
            || stage.exit_intent != Trade::ExitIntent::Unspecified;
        const auto exit_comment = internal::closed_row_comment(by_script, fill.comment, stage.exit_id);
        auto prefix = trade_list_fold();
        for (size_t i = 0; i < closed_trades.size(); ++i) {
            const auto index = stage.closing_indices[i];
            // A partial cut can precede the last row of a per-lot exit.
            const bool last = i + 1 == closed_trades.size();
            auto& row = closed_trades.records[i];
            const auto cut = stage.booked(i);
            // Reservation can move the lot vector, but compaction follows
            // the last close. Take the lot by its original index.
            auto& lot = closed_lot(index);
            lot.qty = stage.closing_quantities[i] >= lot.qty ? 0 : stage.cut_at(index)->qty;
            // Only this lot bears less of its fee. The account says what stays open behind the cut.
            if (in_losses || arithmetic() != order_action::Arithmetic::Plain)
                lot.entry_commission_account = open_entry_commission(lot);
            else lot.set_entry_commission(lot.entry_commission(order_action::Arithmetic::Plain)
                                              .behind_cut(row.entry_commission, lot.qty));
            row.outstanding = cut.open_fees;
            if (last || in_losses) open_entry_fee_total_ = row.outstanding;
            internal::set_close_total(row, prefix, row.outstanding, in_losses);
            TradeLedger::Texts texts{lot.entry_id, lot.entry_comment, exit_comment, stage.exit_id};
            std::string label;
            if (stage.label_entry) {
                label = lot.entry_id;
                stage.label_entry(index, label);
                texts.entry_id = label;
            }
            append_closed_trade(row, texts, cut.result, fill.id);
        }
    }
    if (!stage.closing_indices.empty()) {
        if (!stage.survivor_count()) {
            reset_position_state_to_flat();
        } else {
            const auto& cuts = stage.cut_lots;
            for (const auto& lot : cuts) lot.apply(closed_lot(lot.index));
            // The lots that this fill has emptied leave. The others keep their order and texts.
            if (stage.rests < cuts.size())
                pyramid_entries_.drop_empty(cuts[0].index, cuts[cuts.size() - 1].index + 1);
            position_qty_ = stage.after_qty;
            position_entry_price_ = stage.after_price;
            position_entry_count_ = static_cast<int>(pyramid_entries_.size());
            if (stage.closed < 0.0 || position_qty_ < 0.0) count_filled_position();
        }
        // A new opening can notify a reader as soon as it enters the book.
        range_end_trades_.retain_survivors(stage.cut_lots.data(), stage.cut_lots.size());
    }
    if (stage.opens()) {
        PyramidEntry lot{fill.price, context.effective_time_ms, stage.opening, fill.id,
                         context.interval_index, fill.comment};
        lot.entry_incarnation = fill.incarnation;
        lot.set_entry_commission(stage.booked_by ? stage.booked_by->state().lots.back().fee : stage.ticket);
        lot.uncounted = stage.uncounted;
        if (position_side_ == PositionSide::FLAT) {
            open_quoted_position(stage.incoming, std::move(lot), stage.after_price, stage.after_qty);
        } else {
            append_quoted_lot(std::move(lot), stage.after_qty, stage.after_price);
        }
        open_entry_fee_total_ = stage.after_fees;
    }
    if (stream_observe_actions_) stream_refresh_action_metadata(first_action, first_trade);
    execution::Result applied;
    applied.status = execution::Status::Applied;
    applied.closed_units = stage.closed;
    applied.opened_units = signed_opening(stage.incoming, stage.opening);
    applied.current_ticket = stage.ticket.amount;
    applied.first_trade_index = first_trade;
    applied.closed_trade_count = closed_trades.size();
    applied.opened_lot_incarnation = stage.opens() ? fill.incarnation : 0;
    return applied;
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement(
        const execution::Action& action, const execution::Fill& fill) const {
    return inspect_native_settlement_scoped(action, fill, execution::Book{});
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_scoped(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope) const {
    return inspect_native_settlement_scoped_at(action, fill, scope, active_account_currency_fx());
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_scoped_at(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope, double fx) const {
    const auto named = named_openings(scope);
    return inspect_native_settlement_stage(NativeExecutionConsumer::what_if(*this,
        native_order::to_execution_plan(action), named ? &*named : nullptr, fill, fx), fill);
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_selected(
        const execution::Action& action, const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection) const {
    return inspect_native_settlement_selected_at(action, fill, selection, active_account_currency_fx());
}

execution::SettlementInspection BacktestEngine::inspect_native_settlement_selected_at(
        const execution::Action& action, const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection, double fx) const {
    return inspect_native_settlement_stage(NativeExecutionConsumer::what_if(
        *this, native_order::to_execution_plan(action), &selection, fill, fx), fill);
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
    return project_native_settlement_stage(NativeExecutionConsumer::what_if(
        *this, native_order::to_execution_plan(action), nullptr, fill, fx), fill);
}

execution::AccountEffectProjection BacktestEngine::project_native_settlement_scoped_v1(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope) const {
    const auto named = named_openings(scope);
    return project_native_settlement_stage(NativeExecutionConsumer::what_if(*this,
        native_order::to_execution_plan(action), named ? &*named : nullptr, fill,
        active_account_currency_fx()), fill);
}

execution::AccountEffectProjection BacktestEngine::project_native_settlement_selected_v1(
        const execution::Action& action, const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection) const {
    return project_native_settlement_stage(NativeExecutionConsumer::what_if(*this,
        native_order::to_execution_plan(action), &selection, fill, active_account_currency_fx()), fill);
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
        const auto* book = trade_book();
        const auto unit = book ? book->quantity_step() : order_action::SizeStep{order_action::quantity_unit};
        Balance balance;
        for (const auto& lot : pyramid_entries_) balance.add(lot.qty, unit);
        const double abs_units = balance.units(unit);
        out.resulting_abs_units = abs_units;
        out.resulting_lot_count = pyramid_entries_.size();
        out.resulting_abs_notional = settlement_notional(abs_units, fill.price, pv, fx);
        out.realized_balance = current_equity();
        out.remaining_entry_cost = paid_entry_fees();
        out.marked_equity = marked_equity_at(fill.price, stage.fx);
        out.cycle_after = pyramid_entries_.empty() ? 0 : position_cycle_seq_;
        out.signed_units_after = position_side_ == PositionSide::SHORT
            ? -abs_units
            : position_side_ == PositionSide::LONG ? abs_units : 0.0;
        if (!std::isfinite(out.resulting_abs_units)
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

    if (stage.opening > 0.0
        && (position_side_ == PositionSide::FLAT || !stage.survivor_count())
        && (next_position_cycle_seq_ <= 0
            || next_position_cycle_seq_ == std::numeric_limits<int64_t>::max()))
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "position cycle sequence exhausted");

    execution::PhysicalExecutionContext context;
    context.account_fx = stage.fx;
    NativeSettlementRows rows;
    build_native_settlement_close_rows(stage, fill, context, rows);

    const bool in_losses = losses_hold_open_fees();
    double remaining = in_losses || stage.adds ? open_entry_fee_total_ : 0.0;
    auto sums = closed_profit_sums();
    auto shares = stage.order_fee(*this, fill);
    for (const auto& trade : rows.closed_trades) {
        sums.add(trade.pnl);
        shares.left -= trade.exit_commission;
        if (in_losses) remaining -= trade.entry_commission;
    }
    const double realized = initial_capital_ + sums.net();

    const double fx = stage.fx;
    const double pv = syminfo_.pointvalue;
    const PositionSide resulting_side = stage.survivor_count()
        ? position_side_
        : stage.opening > 0.0 ? stage.incoming : PositionSide::FLAT;
    // An account that adds lot by lot gives the sum of its lots where a fill only adds one.
    // Behind a cut they are added anew. The new lot follows with its own result and fee.
    const auto* account = trade_account();
    const bool lot_by_lot = account && account->lot_by_lot();
    const double mark = position_mark(fill.price);
    double equity = realized;
    const auto add = [&](double entry, double units, double paid) {
        equity = order_machine::Account::with_lot(equity, entry, mark,
            resulting_side == PositionSide::SHORT ? -units : units, paid, pv, fx);
    };
    if (stage.adds && lot_by_lot) equity = account->equity_at(fill.price, fx);
    bool sound = true;
    if (!stage.adds) stage.each_survivor(pyramid_entries_, [&](std::size_t at, double entry, double units) {
        sound = sound && std::isfinite(units) && units > 0.0;
        if (in_losses) return;
        auto fee = pyramid_entries_[at].entry_commission(arithmetic());
        if (stage.cut_at(at)) {
            const auto& cuts = stage.closing_indices;
            const auto row = rows.closed_trades.begin() + (std::find(cuts.begin(), cuts.end(), at) - cuts.begin());
            fee = fee.behind_cut(row->entry_commission, units);
        }
        const double paid = order_action::commission_share(fee, units);
        remaining += paid;
        if (lot_by_lot) add(entry, units, paid);
    });
    if (!sound) return invalid_projection(Status::InvalidAccounting);
    if (stage.opening) {
        const double paid = shares.next(stage.opening, true).amount;
        remaining += paid;
        if (lot_by_lot) add(fill.price, stage.opening, paid);
    }
    if (!lot_by_lot) {
        const double open = position_profit_at(
            resulting_side, stage.after_price, stage.after_qty, fill.price, fx);
        equity = projected_equity(initial_capital_, sums, remaining, open, in_losses);
    }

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
    if (!std::isfinite(out.signed_units_after))
        return invalid_projection(Status::InvalidAccounting);
    return out;
}

double BacktestEngine::execution_ticket(const execution::Fill& fill, double units, double fx) const {
    if (fill.commission_account) return *fill.commission_account;
    order_machine::Terms terms;
    terms.point_value = syminfo_.pointvalue;
    terms.fee_kind = static_cast<order_machine::Terms::Fee>(commission_type_);
    terms.fee = commission_value_;
    terms.arithmetic = arithmetic();
    return order_machine::order_ticket(terms, fx, fill.price, units).amount;
}

order_action::CommissionBasis BacktestEngine::quote_execution_commissions(
        const execution::Fill& fill, double fx,
        const double* closed_units, size_t count, double opening_units) const {
    order_action::BookSteps book{{declared_step(execution_consumer_slot_.ptr.get()), arithmetic()}};
    double units = opening_units;
    if (opening_units > 0.0) book.add(opening_units);
    for (size_t i = 0; i < count; ++i) {
        units += closed_units[i];
        book.add(closed_units[i]);
    }
    units = book.units(units);
    if (units == 0.0) return {};
    return order_action::commission_basis(execution_ticket(fill, units, fx), units, arithmetic());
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
    // Where each fill is written before the next one trades, the account stands where the engine
    // does. One that leads can be a whole round of fills ahead.
    const auto* account = trade_account();
    if (account && !account_leads()) return account->equity_at(price, fx);
    return closed_equity() + net_open_profit(open_profit_at(price, fx));
}

} // namespace pineforge
