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
#include "room.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pineforge {

namespace detail {
// What several lots hold together. Their prices and fees are the account's.
struct LotTotals {
    // Count whole book units together, then add what each lot holds
    // beyond its count. The declared order step does not size the book.
    struct Balance {
        order_machine::Steps count = 0;
        double extra = 0;
        // PyramidEntry::uncounted of the lots, where they are added as lots.
        double uncounted = 0;

        order_machine::OrderSize try_add(double qty, const order_action::SizeStep& unit) {
            order_action::count_work(&order_action::TradeWork::lot_counts);
            const auto size = order_machine::lot_step_size(qty, unit);
            const auto total = order_machine::trade_steps(size.steps, count);
            if (!total) return {size.units, std::nullopt};
            count = *total;
            extra += qty - size.units;
            return size;
        }

        void add(double qty, const order_action::SizeStep& unit) {
            if (!try_add(qty, unit).steps) throw order_machine::StepCountOverflow(qty);
        }

        void add(const PyramidEntry& lot, const order_action::SizeStep& unit) {
            add(lot.qty, unit);
            uncounted += lot.uncounted;
        }

        double units(const order_action::SizeStep& unit) const {
            return order_machine::book_units(count, unit) + extra;
        }

        // Is a size that a program names less than what is held here (-1), all of it (0) or more
        // (1)? The lots have their count, and the sizes they were asked for with have a sum. To
        // be all of either is enough, as it is where an order ends at a lot.
        int compare(double named, const order_action::SizeStep& unit) const {
            const double held = units(unit);
            if (!(held > 0)) return named > 0;
            const int counted = order_action::compare_quantity(named, held);
            const double asked = held + uncounted * order_action::quantity_unit;
            return counted == order_action::compare_quantity(named, asked) ? counted : 0;
        }
    };
};

// A cut carries the booked price, remaining quantity and scaled excursions.
// Identity, text, time and fee basis stay in the original lot at `index`.
struct StagedLot {
    std::size_t index;
    double price, qty;
    double max_runup, max_drawdown, sampled_max_runup_pct, sampled_max_drawdown_pct;
    double uncounted;

    static StagedLot capture(std::size_t i, const PyramidEntry& lot) {
        return {i, lot.price, lot.qty, lot.max_runup, lot.max_drawdown,
                lot.sampled_max_runup_pct, lot.sampled_max_drawdown_pct, lot.uncounted};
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
        lot.sampled_max_runup_pct = sampled_max_runup_pct;
        lot.sampled_max_drawdown_pct = sampled_max_drawdown_pct;
        lot.uncounted = uncounted;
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
    // Takes the places in the stage itself, if so many fit there.
    bool keep(std::size_t capacity, std::size_t& bytes) {
        if (capacity > Inline || capacity > bytes / sizeof(T)) return false;
        if (!storage_.empty()) storage_.clear();
        bytes -= capacity * sizeof(T);
        capacity_ = capacity;
        size_ = 0;
        return true;
    }
    void prepare(std::size_t capacity, std::size_t& bytes, const std::string& directory,
                 const ScratchIoPolicy& io) {
        if (keep(capacity, bytes)) return;
        storage_ = ScratchArray<T>(capacity, bytes, directory, io, Store::lots);
        bytes -= storage_.resident_bytes();
        capacity_ = capacity;
        size_ = 0;
    }
    void push_back(T row) {
        if (size_ == capacity_) throw std::length_error("settlement stage extent");
        (*this)[size_++] = row;
    }
    const T* data() const { return storage_.empty() ? local_.data() : storage_.data(); }
    const T* begin() const { return data(); }
    const T* end() const { return data() + size_; }
    T* begin() { return storage_.empty() ? local_.data() : storage_.data(); }
    T* end() { return begin() + size_; }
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
    void prepare(std::size_t count) {
        values_.clear();
        if (span_) *span_ = ScratchArray<double>(count, bytes_);
        else values_.reserve(count);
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

// A fill as the one-lot pass books it. The texts stay with their order until the lot or
// the closed row takes them.
struct FillView {
    double price;
    const std::string& id;
    const std::string& comment;
    std::uint64_t incarnation;
    execution::CloseCause close_cause;

    FillView(double at, const std::string& order_id, const std::string& text,
             std::uint64_t number, execution::CloseCause cause)
        : price(at), id(order_id), comment(text), incarnation(number), close_cause(cause) {}
    FillView(const execution::Fill& fill)
        : FillView(fill.price, fill.id, fill.comment, fill.incarnation, fill.close_cause) {}
};
} // namespace detail

struct BacktestEngine::NativeSettlementStage {
    enum class Phase { Invalid, NoEffect, Ready };
    Phase phase = Phase::Invalid;
    execution::Status status = execution::Status::NoEffect;
    bool closes = false;
    PositionSide incoming = PositionSide::LONG;
    bool was_long = false;
    bool exit_from_bracket = false;
    Trade::ExitIntent exit_intent = Trade::ExitIntent::Unspecified;
    // The close can name a different target from the fill's opening lot.
    std::string_view exit_id;
    // A host can name the closed row by the original lot index without
    // changing the ID of a surviving lot or its opening action.
    std::function<void(std::size_t, std::string&)> label_entry;
    // What the balance has got for a cut, and the opening fees that stay open behind it.
    struct Booked { double result, open_fees; };
    // The row of a cut as the account has booked it, with those two numbers beside it.
    struct Slice { Trade row; Booked booked; };
    // Borrowed for this settlement only. These slices share one close.
    Slice* close_slices = nullptr;
    std::size_t close_slice_count = 0;
    // What the account has booked for each cut, borrowed as well. A preview has none of it and
    // works these numbers out from the lots. No fill settles without one of the two lists.
    const order_machine::CutRows<order_machine::Account::Posted>* booked_cuts = nullptr;
    // The account's two numbers of a cut, from either list.
    Booked booked(std::size_t cut) const {
        if (cut < close_slice_count) return close_slices[cut].booked;
        assert(booked_cuts);
        const auto row = (*booked_cuts)[cut];
        return {row.booked, row.open_fees};
    }
    double closed = 0.0;
    double opening = 0.0;
    double uncounted = 0.0;  // PyramidEntry::uncounted of the lot it opens
    order_action::CommissionBasis ticket;
    double after_qty = 0.0;
    double after_price = 0.0;
    // What the open lots have paid at their entries, behind a fill that opens one. A preview
    // leaves it out.
    double after_fees = 0.0;
    // The account that has booked the fill, borrowed too. Its youngest lot is the one that the
    // fill opens and has its share of the fee. Without it that lot takes its share by size.
    const order_machine::Account* booked_by = nullptr;
    // The account-currency rate this stage's quoted charges and inspected
    // notional convert at, handed in by whoever staged it.
    double fx = 0.0;
    detail::StageRows<std::size_t> closing_indices;
    detail::StageRows<double, 2> closing_quantities;
    // The lots that the fill cuts, in the order of the book and as it leaves them. One that is
    // gone has no units. So many of them keep a rest, and so many others stay as they are.
    detail::StageRows<detail::StagedLot> cut_lots;
    std::size_t rests = 0, untouched = 0;
    std::size_t survivor_count() const { return untouched + rests; }
    // The fill only adds to the book of a run, so what the run has added up of its lots stands.
    bool adds = false;
    // Does the lot that it opens, or one that it leaves cut, hold more or less than its
    // count, or end between two declared steps?
    bool uneven = false;
    // A staged fill can open a lot with units below zero.
    bool opens() const { return opening > 0.0 || opening < 0.0; }

    // The fee of a fill at this price, to be shared out among its lots as its account will do it. A
    // question and a preview ask for it, see order_action::order_fee() for `named` and the lots.
    static order_action::OrderFee order_fee(const BacktestEngine&, const order_action::CommissionBasis& ticket,
                                            double price, double fx, bool named, double opening,
                                            const double* closing, std::size_t closes);
    order_action::OrderFee order_fee(const BacktestEngine& engine, const execution::Fill& fill) const {
        return order_fee(engine, ticket, fill.price, fx, fill.commission_account.has_value(), opening,
                         closing_quantities.data(), closing_quantities.size());
    }

    void prepare(const BacktestEngine& engine, std::size_t cuts) {
        prepare(engine, cuts, engine.cache_policy_for_run().lot_cache_bytes);
    }
    // `limit`: what the run keeps in memory for the lots of a settlement. The rows of a
    // single lot fit in the stage. Only longer ones need to know where the run's files go.
    void prepare(const BacktestEngine& engine, std::size_t cuts, std::size_t limit) {
        if (cuts == std::numeric_limits<std::size_t>::max())
            throw std::length_error("settlement cut count");
        auto* usage = order_machine::storage::SettlementUsage::active;
        auto bytes = limit;
        if (!closing_indices.keep(cuts, bytes) || !closing_quantities.keep(cuts + 1, bytes)
            || !cut_lots.keep(cuts, bytes)) {
            if (usage) ++usage->file_questions;
            const auto& dir = engine.report_scratch_directory();
            const auto& io = engine.scratch_io_policy_for_run();
            bytes = limit;
            closing_indices.prepare(cuts, bytes, dir, io);
            closing_quantities.prepare(cuts + 1, bytes, dir, io);
            cut_lots.prepare(cuts, bytes, dir, io);
        }
        rests = untouched = 0;
        if (usage) usage->stage_bytes = std::max(usage->stage_bytes, limit - bytes);
    }

    // A machine can take the lots in another order than the book's.
    void order_cuts() {
        const auto before = [](const detail::StagedLot& a, const detail::StagedLot& b) {
            return a.index < b.index;
        };
        if (!std::is_sorted(cut_lots.begin(), cut_lots.end(), before))
            std::sort(cut_lots.begin(), cut_lots.end(), before);
        // A fill cuts each lot once.
        assert(std::adjacent_find(cut_lots.begin(), cut_lots.end(),
            [&](const auto& a, const auto& b) { return !before(a, b); }) == cut_lots.end());
    }
    // What the fill leaves of the lot at this place of the book, if it cuts it.
    const detail::StagedLot* cut_at(std::size_t index) const {
        const auto* lot = std::lower_bound(cut_lots.begin(), cut_lots.end(), index,
            [](const detail::StagedLot& cut, std::size_t i) { return cut.index < i; });
        return lot != cut_lots.end() && lot->index == index ? lot : nullptr;
    }
    // Each lot that stays, in the order of the book, at its price and with its units. Only a
    // preview reads them all: behind the trade the account has added them up.
    template<class Visit>
    void each_survivor(const detail::LotBook& lots, Visit visit) const {
        const auto* cut = cut_lots.begin();
        for (std::size_t i = 0; i < lots.size(); ++i) {
            const bool is_cut = cut != cut_lots.end() && cut->index == i;
            const double price = is_cut ? cut->price : lots[i].price;
            const double units = is_cut ? cut->qty : lots[i].qty;
            cut += is_cut;
            if (units != 0) visit(i, price, units);
        }
    }

    // Project already allocated cuts. No action is sized here.
    struct OneLot;
    execution::SettlementInspection inspect(const BacktestEngine&, const execution::Fill&) const;
    execution::Status preview(const BacktestEngine&, const execution::Fill&,
                              const execution::PhysicalExecutionContext&,
                              execution::AccountEffectProjection&, detail::PreviewProfits,
                              detail::Room<OneLot>* kept = nullptr) const;
    // Book the stage whatever its shape: the closing rows, the surviving
    // lots and the opening. It borrows the stage's rows.
    execution::Result commit_staged(BacktestEngine&, const execution::Fill&,
                                    const execution::PhysicalExecutionContext&);
};

// The fused settlement (compact context reads): the common case, in one pass
// and on the stack.
//
// A stage settles in one pass when the book holds at most one lot and none of
// it survives: an opening from flat, the whole lot closing, or that close and
// the opposite opening. read() takes the stage's scalars, closing_indices {0}
// and closing_quantities {closing}, and declines every other shape. Each
// function below is the chain function it names, on those values, with the
// chain's tests in the chain's order:
//   inspect  inspect_native_settlement_stage.
//   project  project_native_settlement_stage.
//   prepare  prepare_native_settlement_commit, after the close row is built.
//   preview  NativeSettlementStage::preview: prepare, then project.
//   settle   commit_native_settlement_stage: prepare, preflight, commit.
// The numbers of the close row are built as often, at the
// same context, as the chain builds them, so a host that owns lot excursions is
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
    double uncounted = 0.0;
    const order_machine::CutRows<order_machine::Account::Posted>* booked_cuts = nullptr;
    double after_fees = 0.0;
    const order_machine::Account* booked_by = nullptr;

    // Whether this stage takes the one pass: the test switch, then the shape.
    // The probe counts the answer.
    static std::optional<OneLot> read(const NativeSettlementStage&, internal::SettlementEntry);
    // The test switch alone, for a caller that has the numbers of the pass without a stage.
    static bool enabled() noexcept;

    execution::SettlementInspection inspect(const BacktestEngine& engine,
                                            const execution::Fill& fill) const;
    execution::AccountEffectProjection project(const BacktestEngine& engine,
                                               const execution::Fill& fill,
                                               const TradeLedger::Numbers* row) const;
    execution::Status preview(const BacktestEngine& engine, const execution::Fill& fill,
                              const execution::PhysicalExecutionContext& context,
                              execution::AccountEffectProjection& account,
                              detail::PreviewProfits row_pnl) const;
    execution::Result settle(BacktestEngine& engine, const detail::FillView& fill,
                             const execution::PhysicalExecutionContext& context,
                             std::string_view exit_id) const;

    // The per-pump state cache: one stage per fill. A host with a precommit hook (and a
    // host that owns lot excursions) is shown the settlement's preview before
    // the fill settles. The preview hands back the one-lot stage it read, and
    // the consumer settles from it (settle_kept) when no fill has settled
    // since -- its generation stamp, NativeExecutionConsumer::consume_matched_request.
    // The book is the only input of the stage the precommit call could see
    // move: the stage holds the fee and the account rate of its fill. The close
    // row is still built at the settlement, so a host that owns lot excursions
    // is asked as before.
    // settle() for a stage kept from this fill's preview, counted as the
    // Settle entry's one pass. Whoever made the stage has asked the test switch.
    // The closed row names the fill's own order as its exit.
    execution::Result settle_kept(BacktestEngine& engine, const detail::FillView& fill,
                                  const execution::PhysicalExecutionContext& context) const;

private:
    static void count(internal::SettlementEntry entry, bool fused) noexcept;
    // `named`: the program has named the fee of its question.
    TradeLedger::Numbers close_row(const BacktestEngine& engine, const detail::FillView& fill,
                                   const execution::PhysicalExecutionContext& context,
                                   bool named = false) const;
    execution::Status prepare(const BacktestEngine& engine) const;
    // settle() behind its closed row, which the ledger reads where it stands.
    execution::Result book(BacktestEngine& engine, const detail::FillView& fill,
                           const execution::PhysicalExecutionContext& context,
                           TradeLedger::Numbers* row, std::string_view exit_id) const;
};

}  // namespace pineforge
