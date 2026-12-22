#pragma once
/*
 * engine_settlement_stage.hpp -- RUNTIME-PRIVATE header (src/, never installed).
 *
 * The native settlement's stages, BacktestEngine's private nested types that
 * engine.hpp only declares: the staged chain (NativeSettlementStage) and the
 * one-lot pass (NativeSettlementStage::OneLot, the compact context reads). Their
 * definitions live here, not in engine_execution.cpp alone, so the consumer
 * can hold a one-lot stage from a fill's precommit preview to its settlement
 * (the per-pump state cache); engine.hpp's layout is untouched.
 */

#include <pineforge/engine.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/detail/scratch_array.hpp>

#include "engine_internal.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace pineforge {

namespace detail {
// An addition extends the same totals as a walk over the physical lots.
struct LotTotals {
    std::size_t count = 0; std::uint64_t lots = 0;  // how many lots, and which: BookLinks::mark
    double fees = 0;
    order_machine::EntryValue prices, accounting;
    order_action::BookSteps steps;

    // Count whole book units together, then add what each lot holds
    // beyond its count. The declared order step does not size the book.
    struct Balance {
        order_machine::Steps count = 0;
        double extra = 0;

        order_machine::OrderSize try_add(double qty, const order_action::SizeStep& unit) {
            const auto size = unit ? order_machine::whole_step_size(qty, unit)
                                   : order_machine::OrderSize{0, 0};
            const auto total = order_machine::trade_steps(size.steps, count);
            if (!total) return {size.units, std::nullopt};
            count = *total;
            extra += qty - size.units;
            return size;
        }

        // A coarser unit must represent each imported lot exactly.
        std::optional<order_machine::Steps> seed_lot(double qty, const order_action::SizeStep& unit) {
            const auto size = try_add(qty, unit);
            if (unit && unit != order_action::quantity_unit && size.units != qty) return {};
            return size.steps;
        }

        void add(double qty, const order_action::SizeStep& unit) {
            if (!try_add(qty, unit).steps) throw order_machine::StepCountOverflow(qty);
        }

        double units(const order_action::SizeStep& unit, order_action::BookSteps fallback = {}) const {
            // Before a book starts, keep the caller's original grid or literal sum.
            return unit ? order_machine::book_units(count, unit) + extra : fallback.units(extra);
        }

        // Preview and import count the same surviving lots and opening.
        // Only a fresh book may change units. Prefer a declared step that
        // fits, then try the finest decimal place that holds every lot.
        template<class Count>
        static std::optional<order_action::SizeStep> seed_unit(
                const order_action::SizeStep& current, double grid, const order_machine::State& book,
                std::size_t kept, Count fits) {
            if (fits(current)) return current;
            if (kept || !book.orders.empty() || !book.cover.empty()
                || current != order_action::quantity_unit) return {};
            if (grid != current && fits(grid)) return order_action::SizeStep{grid};
            double scale = 1.0 / current;
            while (scale > 1) {
                scale /= 10;
                const order_action::SizeStep unit{1.0 / scale};
                if (unit != grid && fits(unit)) return unit;
            }
            return {};
        }
    } balance;

    LotTotals() = default;
    explicit LotTotals(double grid) : steps{grid} {}

    void add(const PyramidEntry& lot, double booked, const order_action::SizeStep& unit) {
        ++count;
        // The account rejects a malformed survivor even when its fee is zero.
        if (!std::isfinite(lot.qty) || lot.qty <= 0 || !std::isfinite(lot.price))
            fees = std::numeric_limits<double>::quiet_NaN();
        else
            fees += lot.entry_fee(lot.qty);
        prices.add(lot.price, lot.qty);
        accounting.add(booked, lot.qty);
        steps.add(lot.qty);
        balance.add(lot.qty, unit);
    }
};

// A cut carries the booked price, remaining quantity and scaled excursions.
// Identity, text, time and fee basis stay in the original lot at `index`.
struct StagedLot {
    std::size_t index;
    double price, qty;
    double max_runup, max_drawdown, sampled_max_runup, sampled_max_drawdown;

    static StagedLot capture(std::size_t i, const PyramidEntry& lot) {
        return {i, lot.price, lot.qty, lot.max_runup, lot.max_drawdown,
                lot.sampled_max_runup, lot.sampled_max_drawdown};
    }
    void reduce(double remaining) {
        const double scale = remaining / qty;
        qty = remaining;
        max_runup *= scale;
        max_drawdown *= scale;
    }
    void apply(PyramidEntry& lot) const {
        lot.price = price;
        lot.qty = qty;
        lot.max_runup = max_runup;
        lot.max_drawdown = max_drawdown;
        lot.sampled_max_runup = sampled_max_runup;
        lot.sampled_max_drawdown = sampled_max_drawdown;
    }
};

template<class T, std::size_t Inline = 1>
class StageRows {
    // Keep short ranges in the stage itself, charging the same resident
    // bytes. A range outside the allowance still goes to scratch.
    std::array<T, Inline> local_{};
    ScratchArray<T> storage_;
    std::size_t capacity_ = 0;
    std::size_t size_ = 0;
public:
    void prepare(std::size_t capacity, std::size_t& bytes, const std::string& directory,
                 ScratchIoPolicy io) {
        const bool local = capacity <= Inline && capacity <= bytes / sizeof(T);
        storage_ = ScratchArray<T>(local ? 0 : capacity, bytes, directory, io, Store::lots);
        bytes -= local ? capacity * sizeof(T) : storage_.resident_bytes();
        capacity_ = capacity;
        size_ = 0;
    }
    void push_back(T row) {
        if (size_ == capacity_) throw std::length_error("settlement stage extent");
        (*this)[size_++] = row;
    }
    void pop_back() { --size_; }
    void resize(std::size_t n) {
        if (n > size_) throw std::length_error("settlement stage grew during compaction");
        size_ = n;
    }
    const T* data() const { return storage_.empty() ? local_.data() : storage_.data(); }
    const T* begin() const { return data(); }
    const T* end() const { return data() + size_; }
    T& operator[](std::size_t i) { return storage_.empty() ? local_[i] : storage_[i]; }
    const T& operator[](std::size_t i) const { return data()[i]; }
    std::size_t size() const { return size_; }
    bool empty() const { return !size_; }
    std::size_t resident_bytes() const {
        return storage_.empty() ? capacity_ * sizeof(T) : storage_.resident_bytes();
    }
};

// The preview knows the exact number of closes before it emits a profit.
// A caller either requested ownership or borrows the completed extent.
class PreviewProfits {
public:
    PreviewProfits(std::vector<double>& values, ScratchArray<double>* span = nullptr,
                   std::size_t bytes = 0) : values_(values), span_(span), bytes_(bytes) {}
    void prepare(std::size_t count, bool reserve = true) {
        values_.clear();
        if (span_) *span_ = ScratchArray<double>(count, bytes_);
        else if (reserve) values_.reserve(count);
        at_ = 0;
    }
    void push_back(double value) {
        if (span_) (*span_)[at_++] = value;
        else values_.push_back(value);
    }
private:
    std::vector<double>& values_;
    ScratchArray<double>* span_;
    std::size_t bytes_, at_ = 0;
};
} // namespace detail

struct BacktestEngine::NativeSettlementStage {
    enum class Phase { Invalid, NoEffect, Ready };
    Phase phase = Phase::Invalid;
    execution::Status status = execution::Status::NoEffect;
    bool flatten = false;
    bool scoped = false;
    bool opposite = false;
    bool closes = false;
    bool use_selected = false;
    PositionSide incoming = PositionSide::LONG;
    bool was_long = false;
    bool exit_from_bracket = false;
    Trade::ExitIntent exit_intent = Trade::ExitIntent::Unspecified;
    // The close can name a different target from the fill's opening lot.
    std::string_view exit_id;
    // A host can name the closed row by the original lot index without
    // changing the ID of a surviving lot or its opening action.
    std::function<void(std::size_t, std::string&)> label_entry;
    // Borrowed for this settlement only. These slices share one close.
    Trade* close_slices = nullptr;
    std::size_t close_slice_count = 0;
    double requested = 0.0;
    double selected_held = 0.0;
    double allocation_requested = 0.0;
    double closed = 0.0;
    double opening = 0.0;
    order_action::CommissionBasis ticket;
    double after_qty = 0.0;
    double after_price = 0.0;
    // The account-currency rate this stage's quoted charges and inspected
    // notional convert at, handed in by whoever staged it.
    double fx = 0.0;
    detail::StageRows<std::size_t> closing_indices;
    detail::StageRows<double, 2> closing_quantities;
    detail::StageRows<detail::StagedLot> survivors;
    // An addition leaves the old lots in place. A cut stages the whole
    // book so each intermediate mark sees the survivors of that cut.
    detail::LotTotals prefix;
    std::size_t survivor_count() const { return prefix.count + survivors.size(); }
    // A staged fill can open a lot with units below zero.
    bool opens() const { return opening > 0.0 || opening < 0.0; }

    double booked_profit(const BacktestEngine&, std::size_t cut, const Trade&) const;

    void prepare(const BacktestEngine& engine, std::size_t lots, std::size_t cuts) {
        if (cuts == std::numeric_limits<std::size_t>::max())
            throw std::length_error("settlement cut count");
        const auto limit = engine.cache_policy_for_run().lot_cache_bytes;
        auto bytes = limit;
        const auto& dir = engine.report_scratch_directory();
        const auto io = engine.scratch_io_policy_for_run();
        closing_indices.prepare(cuts, bytes, dir, io);
        closing_quantities.prepare(cuts + 1, bytes, dir, io);
        survivors.prepare(lots, bytes, dir, io);
        if (auto* usage = order_machine::storage::SettlementUsage::active)
            usage->stage_bytes = std::max(usage->stage_bytes, limit - bytes);
    }

    // Project already allocated cuts. No action or scope is resolved here.
    struct OneLot;
    execution::SettlementInspection inspect(const BacktestEngine&, const execution::Fill&) const;
    execution::Status preview(const BacktestEngine&, const execution::Fill&,
                              const execution::PhysicalExecutionContext&,
                              execution::AccountEffectProjection&, detail::PreviewProfits,
                              std::optional<OneLot>* kept = nullptr) const;
    execution::Result commit_staged(BacktestEngine&, const execution::Fill&,
                                    const execution::LifecycleEffects&,
                                    const execution::PhysicalExecutionContext&);
};

// The fused settlement (compact context reads): the stage of
// the common case, in one pass and on the stack.
//
// A Flatten, Reduce or Transact on the Book or an opening's scope, with no
// selection and no lifecycle effect, or a ReverseTo, settles in one pass when
// the book holds at most one lot and none of it survives: an opening from
// flat, the whole lot closing, or that close and the opposite opening. Its
// stage is the chain's scalars with the vectors cut to what one closed lot and
// one opening need -- closing_indices {0}, closing_quantities {closing},
// no survivor, no selection -- and each
// function below is the chain function it names, on those values, with the
// chain's tests in the chain's order:
//   stage    stage_native_settlement, allocate_native_settlement_closes and
//            finish_native_settlement_stage. It answers false for every call
//            of another shape (a selection, two lots, an addition or a partial
//            close that leaves a survivor) and for every call the chain would
//            not stage Ready (a test it fails, or no effect). It changes
//            nothing and consults no host, so a call it declines stages
//            through the chain from scratch.
//   inspect  inspect_native_settlement_stage.
//   project  project_native_settlement_stage.
//   prepare  prepare_native_settlement_commit, after the close row is built.
//   preview  preview_native_settlement_commit: prepare, then project.
//   settle   commit_native_settlement_stage: prepare, preflight, commit.
// The close row is built by build_close_trade_with_costs as often, at the
// same context, as the chain builds it, so a host that owns lot excursions is
// consulted exactly as before. Only without such a host does preview hand its
// row to project instead of building it again at the default context: that
// row is then a function of the lot, the fill and the fee, and project reads
// its pnl and commission, which the context does not enter. The effects go
// through the chain's sinks in the chain's order: append_closed_trade,
// reset_position_state_to_flat, open_quoted_position,
// stream_refresh_action_metadata. Nothing here names a host or a language.
struct BacktestEngine::NativeSettlementStage::OneLot {
    PositionSide incoming = PositionSide::LONG;
    bool was_long = false;
    // The one lot closes, whole: closing_indices {0}.
    bool closes = false;
    double closing = 0.0;  // closing_quantities.front()
    double closed = 0.0;
    double opening = 0.0;
    order_action::CommissionBasis ticket;
    double after_qty = 0.0;
    double after_price = 0.0;
    double fx = 0.0;

    // Whether this call takes the one pass: the test switch, then the shape
    // and stage(). The probe counts the answer.
    bool admit(const BacktestEngine& engine, internal::SettlementEntry entry,
               const execution::Action& action, const execution::Fill& fill,
               const execution::CloseScope& book_or_opening,
               const execution::SelectedOpeningSet* selected,
               const execution::LifecycleEffects* lifecycle, double quote_fx);
    bool admit(const BacktestEngine& engine, internal::SettlementEntry entry,
               const execution::ReverseTo& reversal, const execution::Fill& fill,
               const execution::LifecycleEffects* lifecycle, double quote_fx);
    static std::optional<OneLot> read(const NativeSettlementStage&, internal::SettlementEntry);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    static bool fixture_fused(const NativeSettlementStage&);
#endif

    bool stage(const BacktestEngine& engine, const execution::Action& action,
               const execution::Fill& fill, const execution::CloseScope& book_or_opening,
               const execution::LifecycleEffects* lifecycle, double quote_fx);
    bool stage(const BacktestEngine& engine, const execution::ReverseTo& reversal,
               const execution::Fill& fill, const execution::LifecycleEffects* lifecycle,
               double quote_fx);
    execution::SettlementInspection inspect(const BacktestEngine& engine,
                                            const execution::Fill& fill) const;
    execution::AccountEffectProjection project(const BacktestEngine& engine,
                                               const execution::Fill& fill,
                                               const Trade* row) const;
    execution::Status preview(const BacktestEngine& engine, const execution::Fill& fill,
                              const execution::PhysicalExecutionContext& context,
                              execution::AccountEffectProjection& account,
                              detail::PreviewProfits row_pnl, bool reserve_rows) const;
    execution::Result settle(BacktestEngine& engine, const execution::Fill& fill,
                             const execution::PhysicalExecutionContext& context,
                             std::string_view exit_id) const;

    // The per-pump state cache: one stage per fill. A host with a precommit hook (and a
    // host that owns lot excursions) is shown the settlement's preview before
    // the fill settles, and the settlement then staged the same fill again:
    // the same action, fill, scope and empty lifecycle over the same book.
    // The preview now hands its stage back (preview_keeping, the body of both
    // preview_native_settlement_commit forms), and the consumer settles from
    // it (settle_kept) when no fill has settled since -- its generation stamp,
    // NativeExecutionConsumer::consume_matched_request. The book is the only
    // input of the stage the precommit call could see move: the consumer's
    // fill carries the inspection's pinned ticket (commission_account), which
    // quote() only splits by quantity, so neither the fee nor the account
    // rate enters it. The close row is still built at the settlement, so a
    // host that owns lot excursions is asked as before.
    static execution::Status preview_keeping(
        const BacktestEngine& engine, const execution::Action& action,
        const execution::Fill& fill, const execution::PhysicalExecutionContext& context,
        execution::CloseScope scope, const execution::SelectedOpeningSet* selected,
        execution::AccountEffectProjection& account, detail::PreviewProfits row_pnl,
        std::optional<OneLot>* kept);
    static execution::Status preview_keeping(
        const BacktestEngine& engine, const execution::ReverseTo& reversal,
        const execution::Fill& fill, const execution::PhysicalExecutionContext& context,
        execution::AccountEffectProjection& account, detail::PreviewProfits row_pnl,
        std::optional<OneLot>* kept);
    // settle() for a stage kept from this fill's preview, counted as the
    // Settle entry's one pass. nullopt when the test switch now declines the
    // one pass: the caller settles as before.
    std::optional<execution::Result> settle_kept(
        BacktestEngine& engine, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context, std::string_view exit_id) const;

private:
    static void count(internal::SettlementEntry entry, bool fused) noexcept;
    bool finish(const BacktestEngine& engine, const execution::Fill& fill, double quote_fx);
    void quote(const BacktestEngine& engine, const execution::Fill& fill);
    Trade close_row(const BacktestEngine& engine, const execution::Fill& fill,
                    const execution::PhysicalExecutionContext& context) const;
    execution::Status prepare(const BacktestEngine& engine, const Trade* row) const;
};

}  // namespace pineforge
