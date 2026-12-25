/*
 * engine_orders.cpp — the physical lot ledger, the close-row builder and the
 * position-state helpers every settlement path shares
 *
 * Which kernel a matched entry or exit runs through is the execution
 * consumer's choice, settled through this file's lot ledger and close-row
 * builder; the report rows a position still open when the feed ends produces
 * are the consumer's too (record_open_position_report_rows, under the spec's
 * own NativeRunSpec::report_open_position_at_end). This file keeps no entry,
 * exit or range-end helper of its own (ADR-0001 rule 5).
 */

#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include <pineforge/order_action.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/scratch_array.hpp>
#include <pineforge/detail/cache_capacity.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/report_pages.hpp>
#include "retired_trade_history_read.hpp"
#include "run_cache_diagnostics.hpp"
#ifdef PINEFORGE_READ_COUNTERS
#include <pineforge/detail/read_counters.hpp>
#endif
#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstring>
#include <exception>
#include <list>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge {
using namespace internal;

// Every step from a price to what a lot is worth there keeps the order of two prices, or
// turns it. So the two ends of the range say what all prices between them would have said.
void detail::LotBook::look_at_waiting() const noexcept {
    const double low = step_.mark(waiting_.low), high = step_.mark(waiting_.high);
    order_action::count_work(&order_action::TradeWork::lot_values, lots_.size());
    for (auto& lot : lots_) lot.look(low, high, is_long_);
    waiting_ = {};
    waits_ = false;
}

void BacktestEngine::count_filled_position() {
    const auto* consumer = execution_consumer_slot_.ptr.get();
    if (!consumer || as_native_consumer(*consumer).fills_raise_position_peaks())
        update_equity_extremes();
}

// A settlement brings the position's size and average price from the account that has booked
// the fill. Behind both of these openings it sets the sum of the open entry fees as well.
void BacktestEngine::append_quoted_lot(PyramidEntry lot, double total_qty,
                                      double average_price) {
    if (position_entry_count_ == std::numeric_limits<int>::max())
        throw std::overflow_error("position entry counter exhausted");
    position_entry_price_ = average_price;
    position_qty_ = total_qty;
    ++position_entry_count_;
    lot.closes_before_entry = trades_.size();
    pyramid_entries_.push_back(std::move(lot));
    count_filled_position();
    if (stream_observe_actions_) stream_observe_entry(pyramid_entries_.back());
}

// ────────────────────────────────────────────────────────────────────
// Shared close-side / position-state helpers
// ────────────────────────────────────────────────────────────────────
// Build a close row using the current source context and resolved price.
// This does not book cash, emit a live trade or update source-day observations;
// range-end reporting also uses this non-mutating row builder.
Trade BacktestEngine::build_close_trade_with_costs(const PyramidEntry& pe, double close_qty,
        double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context) const {
    return build_close_trade_with_costs(pe, close_qty, fill_price, was_long,
        entry_commission, exit_commission, context, nullptr, true);
}

Trade BacktestEngine::build_close_trade_with_costs(const PyramidEntry& pe, double close_qty,
        double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context,
        const ClosedLotExcursion* retained_excursion, bool consult_excursion_hook) const {
    Trade trade = TradeLedger::trade_of(build_close_numbers(pe, pe.price, close_qty, fill_price,
        was_long, entry_commission, exit_commission, context, {}, retained_excursion,
        consult_excursion_hook));
    trade.entry_id = pe.entry_id;
    trade.entry_comment = pe.entry_comment;
    return trade;
}

TradeLedger::Numbers BacktestEngine::build_close_numbers(const PyramidEntry& pe, double entry_price,
        double close_qty, double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context, std::optional<double> profit,
        const ClosedLotExcursion* retained_excursion, bool consult_excursion_hook) const {
    // Scale the price difference by quantity and point value, then convert
    // to account currency. Both commissions are already in account currency.
    const double pv = syminfo_.pointvalue;
    // The row converts at the rate its execution names, or at the presented
    // clock's when it names none (PhysicalExecutionContext::account_fx).
    const double fx = context.account_fx ? *context.account_fx
                                         : active_account_currency_fx();
    const auto how = arithmetic();
    const double pnl = profit ? *profit : order_action::after_fees(
        lot_profit(entry_price, fill_price, close_qty, was_long, fx), entry_commission, exit_commission, how);

    TradeLedger::Numbers trade{};
    trade.entry_time = pe.time;
    trade.exit_time = context.effective_time_ms;
    trade.entry_price = entry_price;
    trade.exit_price = fill_price;
    trade.qty = close_qty;
    trade.pnl = pnl;
    trade.entry_bar_index = pe.entry_bar_index;
    trade.exit_bar_index = context.interval_index;
    trade.entry_incarnation = pe.entry_incarnation;
    // The facts share one word. Written in parts, whoever reads it next would wait for them.
    TradeLedger::CloseFacts close{};
    close.closes_before_entry = pe.closes_before_entry;
    close.is_long = was_long;
    trade.close = close;
    trade.commission = entry_commission + exit_commission;
    trade.entry_commission = entry_commission;
    trade.exit_commission = exit_commission;
    // In ten digits the return starts from the two values, not from the profit.
    trade.pnl_pct = how == order_action::Arithmetic::TenDigits
        ? order_action::trade_return_percent(accounting_price(entry_price), accounting_price(fill_price), close_qty,
                                             was_long, entry_commission, exit_commission, pv, fx, 0.0)
        : internal::closed_trade_return_percent(trade, pv, fx);
    const auto move = [&](double price) {
        return was_long ? price - entry_price : entry_price - price;
    };
    // Percentages belong to the lot. Its owner supplies the final look
    // when the slice settles; neither the cut nor its rate rescales them.
    trade.sampled_max_runup_pct = pe.sampled_max_runup_pct;
    trade.sampled_max_drawdown_pct = pe.sampled_max_drawdown_pct;
    if (retained_excursion != nullptr) {
        trade.max_runup = retained_excursion->favorable;
        trade.max_drawdown = retained_excursion->adverse;
        return trade;
    }
    if (consult_excursion_hook && lot_excursion_hook_) {
        // The host owns this lot's excursion (RULING A48): it sampled the
        // lot's path itself and answers the two magnitudes of the closing
        // row, which the row records exactly as answered -- facts in,
        // magnitudes out. The kernel contributes the booking facts, the entry
        // fee share among them, and applies no reporting basis of its own.
        ClosedLotExcursionFacts facts;
        facts.entry_incarnation = pe.entry_incarnation;
        facts.entry_time_ms = pe.time;
        facts.entry_price = entry_price;
        facts.lot_qty = pe.qty;
        facts.closed_qty = close_qty;
        facts.fill_price = fill_price;
        facts.carried_favorable = pe.max_runup;
        facts.carried_adverse = pe.max_drawdown;
        facts.is_long = was_long;
        facts.entry_bar_index = pe.entry_bar_index;
        facts.exit_bar_index = context.interval_index;
        facts.entry_bar_high_masked = pe.skip_entry_bar_high;
        facts.entry_bar_low_masked = pe.skip_entry_bar_low;
        facts.entry_commission = entry_commission;
        facts.account_fx = fx;
        const ClosedLotExcursion owned = lot_excursion_hook_(facts);
        trade.max_runup = owned.favorable;
        trade.max_drawdown = owned.adverse;
        return trade;
    }
    // Every slice comes from a live lot with positive units and takes its
    // share of what that lot has seen. Its closing fill leaves the book
    // before the next path sample can see it. The lot's best and worst begin
    // with the price it was booked at, as 0.
    const double share = close_qty / pe.qty;
    const double fill = move(fill_price) * close_qty;
    double runup = std::max(pe.max_runup * share, fill);
    const double drawdown = std::max(pe.max_drawdown * share, -fill);
    if (context.preceding_exit_trail_peak)
        runup = std::max(runup, move(*context.preceding_exit_trail_peak) * close_qty);
    // Convert before applying the entry fee, the one that the row shows.
    // The exit fee affects P&L only.
    trade.max_runup = order_action::runup_after_fee(runup * pv * fx, entry_commission, 1, how);
    trade.max_drawdown = order_action::drawdown_after_fee(drawdown * pv * fx, entry_commission, 1, how);
    return trade;
}

void BacktestEngine::append_closed_trade(const TradeLedger::Numbers& numbers,
                                         const TradeLedger::Texts& texts, double booked_profit,
                                         const std::string& order_id) {
    const bool won = numbers.pnl > 0, lost = numbers.pnl < 0;
    check_closed_counts(won, lost, !won && !lost);
    if (report_replay_state()) record_report_replay_close(trades_.size());
    trades_.append(numbers, texts);
    if (stream_observe_actions_) stream_observe_exit(trades_.size() - 1, order_id);
    add_closed_profit(booked_profit);
}

void StrategyTrades::add_closed_profit(double trade_pnl) {
    auto sums = closed_profit_sums();
    sums.add(trade_pnl);
    set_closed_profit_sums(sums);
}

// Reset all per-position state after the position is fully closed: the native
// settlement commit calls it when a close leaves no surviving lot
// (commit_prepared_native_settlement_stage, engine_execution.cpp), and
// reset_run_state starts every run from it.
void BacktestEngine::reset_position_state_to_flat() {
    position_side_ = PositionSide::FLAT;
    position_cycle_seq_ = 0;
    position_entry_price_ = 0.0;
    position_entry_time_ = 0;
    position_qty_ = 0.0;
    position_entry_count_ = 0;
    position_open_bar_ = -1;
    pyramid_entries_.clear();
    // The rounded shares of a lot's trades can leave a rest in the losses.
    if (!losses_hold_open_fees()) open_entry_fee_total_ = 0.0;
}

// Establish a fresh position at fill_price/qty after a transition from FLAT
// or a same-bar close. Resets all per-position state and seeds the first
// pyramid entry. Used by every entry path that opens a brand-new position
// (FLAT entry, close-only-opposite remainder, opposite flip).
void BacktestEngine::open_quoted_position(
        PositionSide requested, PyramidEntry lot, double average_price,
        std::optional<double> total_qty) {
    if (next_position_cycle_seq_ <= 0
        || next_position_cycle_seq_ == std::numeric_limits<int64_t>::max())
        throw std::overflow_error("position cycle sequence exhausted");
    position_side_ = requested;
    position_cycle_seq_ = next_position_cycle_seq_++;
    position_entry_price_ = average_price;
    position_entry_time_ = lot.time;
    position_qty_ = total_qty.value_or(lot.qty);
    position_entry_count_ = 1;
    position_open_bar_ = lot.entry_bar_index;
    pyramid_entries_.clear();
    lot.closes_before_entry = trades_.size();
    pyramid_entries_.push_back(std::move(lot));
    count_filled_position();
    if (stream_observe_actions_) stream_observe_entry(pyramid_entries_.back());
}

// The execute_market_entry case helpers are gone: growth on a deferred flip
// survives only as a frozen pending-row field name, the opening gate is
// NativeMarginModel::initial_long / initial_short, and the order of two fills
// at one point is the consumer's acceptance and incarnation ordinals
// (ADR-0001, detached comment residue).

inline namespace engine_script_run_v23 {

struct TradeLedger::State : Front {
    // The directory is itself external: fixed-width row descriptors are
    // addressed by global index; variable strings live in the payload file.
    // Updating an old mutable row replaces its descriptor after its new
    // payload has been written. No in-memory vector of offsets is needed.
    using StringExtent = TradeLedger::StringExtent;
    using Record = TradeLedger::Record;
    using CacheEntry = TradeLedger::CacheEntry;

    metrics::FirstFill first_fill;

    // The global row index bounds the close count even after retiring a prefix.
    static constexpr std::uint64_t kMaxRowIndex = (std::uint64_t{1} << 56) - 1;
    static_assert(static_cast<unsigned>(execution::CloseCause::RangeEnd) < 8);
    static_assert(static_cast<unsigned>(Trade::ExitIntent::ClosePosition) < 4);
    static_assert(sizeof(CloseFacts) == sizeof(std::uint64_t));
    static_assert(std::is_trivially_copyable_v<Record>);
    static_assert(TradeLedger::kRecordBytes == sizeof(Record));
    static_assert(kMaxRowIndex <= std::numeric_limits<std::uint64_t>::max() / sizeof(Record));
    static_assert(sizeof(int) == sizeof(std::int32_t));
    // A supplied run-lifetime capability, separate from the optional decoded
    // cache. Descriptors grow from its start; byte-reversed payload grows from
    // its end. Thus no population-sized heap directory or fixed row partition
    // is needed. Physical byte E-1-n contains logical payload byte n.
    struct HistoryBacking {
        int fd = -1;
        std::uint64_t extent = 0, index_end = 0, text_end = 0, high_water = 0;
        dev_t device{};
        ino_t inode{};
        HistoryFactory factory;
        std::unique_ptr<detail::ScratchRun::Part> pages;
        ~HistoryBacking() { close_fd(); }
        void close_fd() noexcept {
            pages.reset();
            if (fd >= 0) ::close(std::exchange(fd, -1));
        }
        void join_run() {
            if (pages || !detail::ScratchRun::installed()) return;
            pages = std::make_unique<detail::ScratchRun::Part>();
            pages->external = true;
            pages->run = detail::ScratchRun::current();
        }
        bool bound() const noexcept { return fd >= 0; }
        void bind(HistoryFactory supplied, std::uint64_t bytes,
                  const HistoryBacking* previous = nullptr) {
            if (!supplied || bytes == 0)
                throw detail::ScratchIoError(EINVAL, "trade history capability extent");
            detail::ScratchFile::check_extent(bytes, 0);
            const int candidate = supplied(bytes);
            if (candidate < 0)
                throw detail::ScratchIoError(errno ? errno : EBADF, "trade history capability");
            // A broken supplier cannot transfer the source's very descriptor
            // to a copy/reset and then have its rejection close that source.
            if (previous && candidate == previous->fd)
                throw detail::ScratchIoError(EINVAL, "trade history capability aliases source");
            // Take ownership immediately, including every validation failure.
            struct Owner {
                int fd;
                ~Owner() { if (fd >= 0) ::close(fd); }
            } owner{candidate};
            struct stat info{};
            if (::fstat(candidate, &info) != 0)
                throw detail::ScratchIoError(errno, "trade history capability stat");
            if (previous && info.st_dev == previous->device && info.st_ino == previous->inode)
                throw detail::ScratchIoError(EINVAL, "trade history capability aliases source");
            const int flags = ::fcntl(candidate, F_GETFL);
            if (flags < 0)
                throw detail::ScratchIoError(errno, "trade history capability access");
            const int descriptor_flags = ::fcntl(candidate, F_GETFD);
            if (descriptor_flags < 0)
                throw detail::ScratchIoError(errno, "trade history capability flags");
            if (!S_ISREG(info.st_mode) || info.st_size < 0
                || static_cast<std::uint64_t>(info.st_size) != bytes
                || (flags & O_ACCMODE) != O_RDWR || (flags & O_APPEND) != 0
                || (descriptor_flags & FD_CLOEXEC) == 0)
                throw detail::ScratchIoError(EINVAL, "trade history capability geometry");
            factory = std::move(supplied);
            extent = bytes;
            device = info.st_dev;
            inode = info.st_ino;
            fd = std::exchange(owner.fd, -1);
        }
        void reserve(std::uint64_t descriptors, std::uint64_t text) {
            if (descriptors > extent || text > extent - descriptors)
                throw detail::ScratchIoError(ENOSPC, "trade history capability exhausted");
            index_end = descriptors;
            text_end = text;
            high_water = std::max(high_water, descriptors + text);
        }
        void transfer(bool write, std::uint64_t offset, void* data, size_type length) const {
            if (offset > extent || length > extent - offset)
                throw detail::ScratchIoError(EIO, "trade history capability range");
            if (pages && !write) {
                // The caller has checked the logical row or string extent.
                // Cache physical pages so reverse-packed text uses the same
                // file coordinates and never aliases a descriptor.
                pages->run->read_source(*pages, extent, offset, data, length,
                    [&](std::uint64_t at, void* out, size_type bytes) {
                        transfer_raw(false, at, out, bytes);
                    });
                return;
            }
            if (pages) pages->run->invalidate(*pages);
            transfer_raw(write, offset, data, length);
        }
        void transfer_raw(bool write, std::uint64_t offset, void* data, size_type length) const {
            auto* cursor = static_cast<unsigned char*>(data);
            for (size_type done = 0; done < length;) {
                const auto count = std::min(length - done,
                    static_cast<size_type>(std::numeric_limits<ssize_t>::max()));
                const auto result = write
                    ? ::pwrite(fd, cursor + done, count, static_cast<off_t>(offset + done))
                    : ::pread(fd, cursor + done, count, static_cast<off_t>(offset + done));
                if (result < 0 && errno == EINTR) continue;
                if (result <= 0)
                    throw detail::ScratchIoError(result < 0 ? errno : EIO,
                        write ? "trade history write" : "trade history read");
                if (detail::StoreMemory::current())
                    detail::StoreMemory::current()->transfer(write, static_cast<size_type>(result));
                done += static_cast<size_type>(result);
            }
        }
        void read(bool text, std::uint64_t offset, void* data, size_type length) const {
            const auto end = text ? text_end : index_end;
            if (offset > end || length > end - offset)
                throw detail::ScratchIoError(EIO, "trade history read extent");
            if (!text) { transfer(false, offset, data, length); return; }
            std::array<unsigned char, 4096> window{};
            auto* output = static_cast<unsigned char*>(data);
            for (size_type done = 0; done < length;) {
                const auto count = std::min(window.size(), length - done);
                transfer(false, extent - offset - done - count, window.data(), count);
                std::reverse_copy(window.data(), window.data() + count, output + done);
                done += count;
            }
        }
        void write(bool text, std::uint64_t offset, const void* data, size_type length) {
            const auto stop = offset + length; // caller checked the positional extent
            reserve(text ? index_end : std::max(index_end, stop),
                    text ? std::max(text_end, stop) : text_end);
            if (!text) {
                transfer(true, offset, const_cast<void*>(data), length);
                return;
            }
            std::array<unsigned char, 4096> window{};
            const auto* input = static_cast<const unsigned char*>(data);
            for (size_type done = 0; done < length;) {
                const auto count = std::min(window.size(), length - done);
                std::reverse_copy(input + done, input + done + count, window.data());
                transfer(true, extent - offset - done - count, window.data(), count);
                done += count;
            }
        }
    } history;
    // Preserve legacy ScratchFile behavior when no capability was supplied.
    // The supplied path never opens a file, attaches an arena or resizes E.
    struct File {
        HistoryBacking& history;
        bool text;
        detail::ScratchFile legacy;
        File(HistoryBacking& owner, bool payload) : history(owner), text(payload) {}
        void bound_cache() { legacy.bound_cache(); }
        void set_directory(const std::string& value) { legacy.set_directory(value); }
        bool opened() const {
            return history.bound() ? history.index_end != 0 || history.text_end != 0
                                   : legacy.opened();
        }
        void open(const char* prefix) {
            if (history.bound()) history.join_run();
            else legacy.open(prefix);
        }
        void read(std::uint64_t offset, void* data, size_type length) const {
            if (history.bound()) history.read(text, offset, data, length);
            else legacy.read(offset, data, length);
        }
        void write(std::uint64_t offset, const void* data, size_type length) {
            detail::ScratchFile::check_extent(offset, length);
            if (history.bound()) history.write(text, offset, data, length);
            else legacy.write_positional(offset, data, length);
        }
        std::uint64_t storage_bytes() const {
            return history.bound() ? (text ? history.text_end : history.index_end)
                                   : legacy.storage_bytes();
        }
        void truncate(std::uint64_t bytes) {
            if (history.bound()) {
                if (text) history.text_end = bytes;
                else history.index_end = bytes;
            } else legacy.truncate(bytes);
        }
        void release_prefix(std::uint64_t bytes) {
            if (history.bound())
                throw detail::ScratchIoError(EINVAL, "retained trade history prefix release");
            legacy.release_prefix(bytes);
        }
    };
    // The row window holds fixed descriptors, and a fixed byte tail keeps the
    // newest text. Inside a run both are also where the newest rows wait.
    static constexpr size_type kPayloadTailBytes = kResidentRows * sizeof(Record);
    class Window {
    public:
        Window() noexcept {}
        std::array<Record, kResidentRows> rows{};
        std::array<char, kPayloadTailBytes> text{};
    };
    // A copied ledger needs the same nonthrowing commit ring. Once the
    // run's ring allowance is taken the next one has stable mapped slots.
    detail::ScratchArray<Window> window{1, sizeof(Window), {}, {}, detail::Store::descriptors};
    size_type first = 0, resident_first = 0, count = 0;
    // The first row goes to its file alone. It takes the last place, so the
    // 64 rows that wait behind it lie in one piece.
    size_type head = kResidentRows - 1;
    File index{history, false}, payload{history, true};
    std::uint64_t payload_end = 0;
    // Rows and text from these marks on lie only in the window so far.
    size_type stored = 0;
    std::uint64_t text_stored = 0;
    // Physical origins only. Record keys, text extents, size/base, all money
    // folds and every hash remain in the original global coordinate space.
    std::uint64_t index_origin = 0, payload_origin = 0, payload_retired = 0;
    // File-relative zeroed prefixes. These watermarks move with release_prefix
    // and never claim a block until its write has completed.
    std::uint64_t index_zeroed_end = 0, payload_zeroed_end = 0;
    bool retiring = false;
    bool released = false;
    bool cache_auto = true;
    mutable bool cache_allocation_failed = false;
    bool cache_direct = true; // one cache slot per row while all rows fit
    mutable std::uint64_t at_hand_reads = 0;
    std::exception_ptr rollback_failure;
    std::string directory;
    // A report may display different text from the stored row. Both views
    // share one insertion order and one byte allowance.
    enum class View { Stored, Report };
    struct Copy {
        size_type global;
        View view;
        detail::TradeSlot slot;
        size_type bytes;
        Copy(size_type index, View kind, detail::TradeSlot&& value, size_type cost = 0) noexcept
            : global(index), view(kind), slot(std::move(value)), bytes(cost) {}
    };
    struct BorrowedRows {
        size_type limit = kDefaultMaterializedCacheBytes;
        size_type used = 0;
        std::list<Copy> rows;
        std::optional<Copy> result;

        // Charge the list links and all four capacities with terminators.
        // Counting even inline characters is conservative.
        size_type charge(const Trade& row) const {
            size_type bytes = sizeof(Copy) + 2 * sizeof(void*);
            if (bytes > limit) return 0;
            for (const auto* s : {&row.entry_id, &row.entry_comment, &row.exit_id, &row.exit_comment}) {
                if (s->capacity() >= limit - bytes) return 0;
                bytes += s->capacity() + 1;
            }
            return bytes;
        }
        auto find(size_type global, View view) {
            return std::find_if(rows.begin(), rows.end(), [&](const Copy& copy) {
                return copy.global == global && copy.view == view;
            });
        }
        void make_room(size_type bytes) {
            while (used > limit - bytes) {
                used -= rows.front().bytes;
                rows.pop_front();
            }
        }
        const Trade& insert(size_type global, View view, detail::TradeSlot slot,
                            detail::StoreLease* lease) {
            const auto bytes = charge(slot.row);
            if (bytes) {
                make_room(bytes);
                if (lease && lease->resize(detail::Store::materialized, used + bytes, false) < used + bytes)
                    return result.emplace(global, view, std::move(slot)).slot.row;
                try {
                    // Allocation precedes the nonthrowing transfer of the decoded slot.
                    rows.emplace_back(global, view, std::move(slot), bytes);
                } catch (const std::bad_alloc&) {
                    if (lease) lease->resize(detail::Store::materialized, used);
                    return result.emplace(global, view, std::move(slot)).slot.row;
                }
                used += bytes;
                return rows.back().slot.row;
            }
            return result.emplace(global, view, std::move(slot)).slot.row;
        }
        template<class Remove>
        void discard(Remove remove, detail::StoreLease* lease) {
            if (result && remove(*result)) result.reset();
            for (auto it = rows.begin(); it != rows.end();) {
                if (remove(*it)) {
                    used -= it->bytes;
                    it = rows.erase(it);
                } else ++it;
            }
            if (lease) lease->resize(detail::Store::materialized, used);
        }
        void replace(size_type global, const Trade& row, detail::StoreLease* lease) {
            // The input may itself be borrowed. Refresh the stored copy
            // before dropping a presentation that may supply its text.
            const auto stored = find(global, View::Stored);
            if (stored != rows.end()) {
                used -= stored->bytes;
                size_type bytes = 0;
                if (charge(row)) {
                    try {
                        stored->slot.row = row;
                        stored->slot.refresh();
                        // Assignment can retain the previous string capacities.
                        bytes = charge(stored->slot.row);
                    } catch (const std::bad_alloc&) {
                        // The ledger has the new value. Drop the partial copy.
                    }
                }
                if (bytes && bytes <= limit - used &&
                    (!lease || lease->resize(detail::Store::materialized, used + bytes, false) == used + bytes)) {
                    stored->bytes = bytes;
                    used += bytes;
                } else rows.erase(stored);
            }
            if (result && result->global == global) result.reset();
            discard([&](const Copy& copy) { return copy.global == global && copy.view == View::Report; }, lease);
        }
        void clear() noexcept {
            result.reset();
            rows.clear();
            used = 0;
        }
    };
    mutable BorrowedRows materialized;
    ProjectText project_text = nullptr;

    // Once a C pointer escapes we cannot move its bytes. Geometric scratch
    // extents keep the number of mappings bounded by the index width, even
    // when callers visit every trade with the row cache disabled.
    struct PublishedText {
        detail::StoreLease lease, borrowed, decoded;
        // A small, unprojected report may lend the same strings to both
        // APIs. Never evict a published row. Once the byte prefix fills,
        // further fields use the scratch extents below.
        std::list<Copy> pinned;
        size_type pinned_bytes = 0;

        const Trade* recent(size_type index, const Trade& row) const {
            if (pinned.empty() || pinned.back().global != index) return nullptr;
            const auto& prior = pinned.back().slot.row;
            const auto a = numbers_of(prior), b = numbers_of(row);
            return std::memcmp(&a, &b, sizeof(a)) == 0
                && prior.entry_id == row.entry_id && prior.exit_id == row.exit_id
                && prior.entry_comment == row.entry_comment && prior.exit_comment == row.exit_comment
                ? &prior : nullptr;
        }

        const Trade* pin(size_type index, Trade&& row, const BorrowedRows& budget) {
            if (const auto* old = recent(index, row)) return old;
            const auto bytes = budget.charge(row);
            // Published rows and subsequent text blocks share one output
            // allowance, even if borrowed rows have a larger explicit limit.
            const auto limit = std::min(budget.limit, CacheDefaults::borrowed_output_bytes);
            if (count || !bytes || bytes > limit || pinned_bytes > limit - bytes) return nullptr;
            if (lease.resize(detail::Store::output, pinned_bytes + bytes, false) < pinned_bytes + bytes)
                return nullptr;
            pinned.emplace_back(index, View::Report, detail::TradeSlot(std::move(row)), bytes);
            pinned_bytes += bytes;
            return &pinned.back().slot.row;
        }
        std::array<detail::ScratchArray<char>, std::numeric_limits<size_type>::digits> blocks;
        size_type used = 0, count = 0;
        char* allocate(size_type length, const std::string& directory) {
            if (length == std::numeric_limits<size_type>::max())
                throw std::length_error("trade text extent");
            const auto required = length + 1;
            if (!count || required > blocks[count - 1].size() - used) {
                const auto last = count ? blocks[count - 1].size() : 0;
                if (count == blocks.size() || last > std::numeric_limits<size_type>::max() / 2)
                    throw std::length_error("trade text storage exhausted");
                // Keep published text resident while the next string fits the remaining output budget.
                auto remaining = CacheDefaults::borrowed_output_bytes - pinned_bytes;
                for (size_type i = 0; i < count; ++i) remaining -= blocks[i].resident_bytes();
                const auto growth = std::max(required, last ? last * 2 : detail::ScratchFile::kCacheBytes);
                const auto capacity = required <= remaining ? std::min(remaining, growth) : growth;
                blocks[count] = detail::ScratchArray<char>(capacity, remaining, directory);
                if (count) blocks[count - 1].discard_pages();
                ++count;
                used = 0;
            }
            auto* result = blocks[count - 1].data() + used;
            result[length] = '\0';
            used += required;
            return result;
        }
    };
    std::unique_ptr<PublishedText> published;
    detail::StoreLease* borrowed_charge() const noexcept {
        return published ? &published->borrowed : nullptr;
    }
    char* publish(size_type length) {
        if (!published) published = std::make_unique<PublishedText>();
        return published->allocate(length, directory);
    }
    template<class Read>
    const Trade& materialize(size_type global, View view, Read read) const {
        check(global);
        materialized.result.reset();
        const auto found = materialized.find(global, view);
        if (found != materialized.rows.end()) return found->slot.row;
        return materialized.insert(global, view, read(global), borrowed_charge());
    }
    static_assert(sizeof(CacheEntry) == kLedgerEntryBytes);
    static_assert(std::is_trivially_copyable_v<CacheEntry>);
    static_assert(std::is_trivially_destructible_v<CacheEntry>);
    static_assert(alignof(CacheEntry) <= alignof(std::max_align_t));
    // Scalar raw allocations plus placement construction have no array
    // cookie. Directory ownership and every page release live in this State.
    using CachePage = CacheEntry*;
    static_assert(sizeof(CachePage) == sizeof(void*));
    static_assert(kCachePageSlots % kCacheWays == 0);
    size_type cache_max_bytes = kDefaultLedgerCacheMaxBytes;
    size_type cache_rows = TradeLedger::cache_rows_for_capacity(
        CacheCapacity{kDefaultLedgerCacheMaxBytes});
    mutable size_type cache_count = 0, cache_allocated_slots = 0;
    // A run whose ledger nobody has given a size keeps the newest pages of rows, a few at first. Two
    // older pages have room beside them. So a reader who passes by once needs no more, however far it
    // goes, and only one who comes back makes the ledger keep more: see visit(). Each kept page has
    // the place of its number in the table. The table goes round, but not while a row is at hand.
    static constexpr size_type kFewPages = 3;
    // So many whole pages fit into the ledger's size.
    size_type most_pages() const noexcept { return cache_rows / kCachePageSlots; }
    static constexpr size_type kNowhere = std::numeric_limits<size_type>::max() - 1;
    struct OldPage { CachePage rows; size_type page; };
    bool cache_grows = false;
    mutable size_type kept_pages = kFewPages;
    // The one that somebody came to last stands first.
    mutable std::array<OldPage, 2> old_pages{{{nullptr, kNowhere}, {nullptr, kNowhere}}};
    mutable size_type visited = kNowhere; // the page that a reader came to last
    mutable size_type crossings = 0, crossed_at = 0, lost = 0;
    mutable size_type gone_first = kNowhere, gone_last = 0; // the older pages that had to go lie between these
    static constexpr size_type kCacheGenerationStep = 1024;
    mutable size_type cache_generation = kCacheGenerationStep;
    mutable size_type cache_failed_population = 0;
    mutable CacheStats cache_stats;
    // Zero-row policy reads use fixed owner storage without allocating pages.
    mutable CacheEntry uncached;
    detail::RunCacheSource cache_diagnostics{this, [](const void* owner) noexcept {
        return static_cast<std::uint64_t>(
            static_cast<const State*>(owner)->cache_resident_bytes());
    }};

    State() {
        // Keep the ledger's fixed resident geometry independent of accounting.
        if (detail::StoreMemory::current()) published = std::make_unique<PublishedText>();
        index.bound_cache();
        payload.bound_cache();
    }
    ~State() { reset_cache(); }
    static void add_counter(std::uint64_t& value, std::uint64_t amount = 1) noexcept {
        const auto maximum = std::numeric_limits<std::uint64_t>::max();
        value += std::min(amount, maximum - value);
    }
    size_type cache_resident_bytes() const noexcept {
        return sizeof(TradeLedger) + sizeof(State) + window.resident_bytes()
            + (cache ? cache_table_size() * sizeof(CachePage) : 0)
            + cache_allocated_slots * kLedgerEntryBytes;
    }
#ifdef PINEFORGE_READ_COUNTERS
    void observe_cache_size() const {
        const auto fixed = sizeof(TradeLedger) + sizeof(State) + window.resident_bytes();
        if (detail::read_counters::observer)
            detail::read_counters::observer->cache(this, cache_resident_bytes() - fixed,
                                                  cache_max_bytes, fixed, "ledger");
    }
#endif
    static void validate_cache_rows(size_type rows) {
        if (rows > kMaxCacheRows)
            throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                                               {{"input", "resident.ledger_rows"},
                                                {"reason", "value_above_maximum"}},
                                               "trade ledger: cache rows outside [0,1048576]");
    }
    [[gnu::always_inline]] size_type cache_slot(size_type global) const {
        // A global ordinal chooses a bounded set, never a history directory.
        // Direct mode: row number == slot; an id past the end (a prefetch) maps to slot 0, which is always valid.
        if (cache_direct) return global < cache_rows ? global : size_type{0};
        const auto sets = cache_rows / kCacheWays + (cache_rows % kCacheWays != 0);
        return (global % sets) * kCacheWays;
    }
    // Ways of the set at a slot: one in direct mode, up to four otherwise.
    [[gnu::always_inline]] size_type cache_ways(size_type slot) const {
        return cache_direct ? size_type{1} : std::min(kCacheWays, cache_rows - slot);
    }
    // Called after the number of rows changed: the mapping from rows to slots depends on whether
    // the ledger still fits the cache, so every flip drops the cached rows (a generation bump).
    void sync_cache_mode() {
        const bool direct = grows() || end <= cache_rows;
        if (direct != cache_direct) {
            cache_direct = direct;
            invalidate_cache();
        }
    }
    size_type cache_table_size() const {
        return cache_rows / kCachePageSlots + (cache_rows % kCachePageSlots != 0);
    }
    size_type cache_page_slots(size_type page_index) const {
        return std::min(kCachePageSlots, cache_rows - page_index * kCachePageSlots);
    }
    // Where rows are given up the pages go with them, whoever set their number.
    bool grows() const noexcept { return cache_grows && !retiring; }
    size_type last_page() const noexcept { return (end - 1) / kCachePageSlots; }
    bool keeps(size_type page) const noexcept { return last_page() - page < kept_pages; }
    // From this page on all stay while one more page of rows is booked. The one before it goes then.
    size_type first_safe_page() const noexcept {
        const auto pages = last_page() + 2;
        return pages > kept_pages ? pages - kept_pages : 0;
    }
    size_type place_of(size_type page) const noexcept { return page < most_pages() ? page : page % most_pages(); }
    CachePage page_here(size_type page) const noexcept {
        if (keeps(page)) return cache[place_of(page)];
        for (const auto& old : old_pages)
            if (old.rows && old.page == page) return old.rows;
        return nullptr;
    }
    [[gnu::always_inline]] CacheEntry* cache_entry(size_type global) const {
        if (!cache || cache_rows == 0) return nullptr;
        if (grows()) {
            const auto rows = page_here(global / kCachePageSlots);
            return rows ? rows + global % kCachePageSlots : nullptr;
        }
        const auto slot = cache_slot(global);
        const auto& page = cache[slot >> 8];
        return page ? &page[slot & (kCachePageSlots - 1)] : nullptr;
    }
    [[gnu::always_inline]] bool current(const CacheEntry& entry) const {
        return (entry.generation & ~(kCacheGenerationStep - 1)) == cache_generation;
    }
    void touch_cache_entry(CacheEntry* entries, size_type ways, CacheEntry* selected) const noexcept {
        constexpr size_type rank_mask = size_type{3} << 8;
        for (size_type i = 0; i < ways; ++i) {
            auto& entry = entries[i];
            if (!current(entry)) continue;
            const auto rank = &entry == selected ? size_type{0}
                : std::min(size_type{3}, ((entry.generation >> 8) & size_type{3}) + 1);
            entry.generation = (entry.generation & ~rank_mask) | (rank << 8);
        }
    }
    // A hit reorders ranks like a least-recently-used list: an entry that is
    // already the most recent changes nothing; otherwise only the entries more
    // recent than it age by one and it becomes the most recent.
    [[gnu::always_inline]]
    void touch_hit(CacheEntry* entries, size_type ways, CacheEntry* selected) const noexcept {
        constexpr size_type rank_shift = 8;
        constexpr size_type rank_mask = size_type{3} << rank_shift;
        const auto old_rank = selected->generation & rank_mask;
        if (old_rank == 0) return;
        for (size_type i = 0; i < ways; ++i) {
            auto& entry = entries[i];
            if (&entry == selected || !current(entry)) continue;
            if ((entry.generation & rank_mask) < old_rank)
                entry.generation += size_type{1} << rank_shift;
        }
        selected->generation &= ~rank_mask;
    }
    [[gnu::always_inline]] CacheEntry* cached(size_type global) const {
        auto* entries = cache_entry(global);
        if (!entries) return nullptr;
        const auto ways = cache_ways(cache_slot(global));
        for (size_type i = 0; i < ways; ++i) {
            add_counter(cache_stats.lookup_probe_count);
            auto* entry = entries + i;
            if (current(*entry) && entry->global == global) {
                touch_hit(entries, ways, entry);
                return entry;
            }
        }
        return nullptr;
    }
    void invalidate(size_type global) {
        if (auto* entry = cached(global)) {
            entry->generation = 0;
            --cache_count;
        }
    }
    // Whether a row lies in the cache at its own number, and will while a page of further rows is
    // booked: they all fit there one for one, and its page is one of those that stay.
    bool in_place(size_type global) const {
        if (retiring || end + kCachePageSlots > cache_rows) return false;
        if (cache_grows && global / kCachePageSlots < first_safe_page()) return false;
        const auto* entry = cache_entry(global);
        return entry && current(*entry) && entry->global == global;
    }
    // Keep so many of the newest pages from now on, as far as the ledger's size goes.
    void keep(size_type pages) const noexcept {
        kept_pages = std::min(pages, most_pages() - old_pages.size());
        crossings = lost = 0;
        gone_first = kNowhere;
        gone_last = 0;
        for (auto& old : old_pages) {
            if (!old.rows || !keeps(old.page)) continue;
            if (auto& place = cache[place_of(old.page)]; !place) place = std::exchange(old.rows, nullptr);
        }
    }
    // A reader comes to a row. What is kept is too little for it
    // - when it goes from page to page where these had to go: it walks there once more, and all
    //   pages from the first of them on are kept;
    // - when readers cross the border of what stays again and again, or ask for pages that had to go
    //   again and again: then twice as many are kept.
    // Programs read the rows at hand without a word to the ledger. So it counts those who cross the
    // border at the last row in front of it, and each number of rows once: that is one walk.
    static constexpr size_type kOftenCrossed = 4, kOftenLost = 64;
    [[gnu::always_inline]] void visit(size_type global) const noexcept {
        if (!cache_grows || retiring) return;
        const auto page = global / kCachePageSlots;
        if (page != visited) enter(page);
        if (global % kCachePageSlots == kCachePageSlots - 1 && page + 1 == first_safe_page()) cross();
    }
    [[gnu::noinline]] void enter(size_type page) const noexcept {
        const auto from = std::exchange(visited, page);
        if (gone_first <= page && page <= gone_last && !page_here(page)) {
            if (from == page + 1 || page == from + 1) keep(std::max(2 * kept_pages, last_page() - gone_first + 3));
            else if (++lost == kOftenLost) keep(2 * kept_pages);
        } else if (old_pages[1].page == page) {
            std::swap(old_pages[0], old_pages[1]);
        }
    }
    [[gnu::noinline]] void cross() const noexcept {
        if (std::exchange(crossed_at, end) != end && ++crossings == kOftenCrossed) keep(2 * kept_pages);
    }
    void invalidate_cache() const {
        cache_count = at_hand = 0;
        visited = kNowhere;
        // Generations make publication/rewind invalidation O(1).
        // Even the wraparound fallback touches at most the configured budget.
        if (cache_generation > std::numeric_limits<size_type>::max() - kCacheGenerationStep) {
            if (cache)
                for (size_type page = 0; page < cache_table_size(); ++page)
                    if (cache[page])
                        for (size_type i = 0; i < cache_page_slots(page); ++i)
                            cache[page][i].generation = 0;
            for (auto& old : old_pages)
                if (old.rows)
                    for (size_type i = 0; i < kCachePageSlots; ++i) old.rows[i].generation = 0;
            cache_generation = kCacheGenerationStep;
        } else {
            cache_generation += kCacheGenerationStep;
        }
    }
    size_type retained_population() const noexcept {
        return end - (retiring ? first : 0);
    }
    bool allocation_blocked() const noexcept {
        return cache_allocation_failed
            && (!cache_auto || !TradeLedger::cache_retry_population_reached(
                cache_failed_population, retained_population()));
    }
    void fail_cache_allocation() const noexcept {
        cache_failed_population = retained_population();
        cache_allocation_failed = true;
        add_counter(cache_stats.allocation_bypass_count);
        cache_diagnostics.allocation_bypassed();
    }
    static bool cache_geometry_representable(size_type rows) noexcept {
        const auto pages = rows / kCachePageSlots + (rows % kCachePageSlots != 0);
        // This is not an allocation attempt. No failure is fabricated here.
        // Scalar allocations have no array cookie; each page is <= 256 slots.
        const auto maximum = static_cast<size_type>(std::numeric_limits<std::ptrdiff_t>::max());
        return pages <= maximum / sizeof(CachePage)
            && std::min(rows, kCachePageSlots) <= maximum / sizeof(CacheEntry);
    }
    void* allocate_cache_storage(size_type bytes) const noexcept {
        const auto prior = published ? published->decoded.bytes() : 0;
        if (published && published->decoded.resize(detail::Store::ledger, prior + bytes, false) != prior + bytes)
            return nullptr;
        add_counter(cache_stats.allocation_attempt_count);
        void* result = ::operator new(bytes, std::nothrow);
        if (!result) {
            if (published) published->decoded.resize(detail::Store::ledger, prior);
            fail_cache_allocation();
        }
        return result;
    }
    bool ensure_cache() const noexcept {
        // Fixed geometry, including its entire directory, is derived once
        // from the allowance. A miss never rebuilds/reindexes retained rows.
        if (cache_rows == 0 || allocation_blocked()
            || !cache_geometry_representable(cache_rows)) return false;
        if (!cache) {
            auto* storage = static_cast<CachePage*>(
                allocate_cache_storage(cache_table_size() * sizeof(CachePage)));
            if (!storage) return false;
            for (size_type i = 0; i < cache_table_size(); ++i)
                ::new (static_cast<void*>(storage + i)) CachePage(nullptr);
            cache = storage;
#ifdef PINEFORGE_READ_COUNTERS
            observe_cache_size();
#endif
        }
        return true;
    }
    // Null where there is no memory for one.
    CachePage new_page(size_type slots) const noexcept {
        auto* storage = static_cast<CachePage>(allocate_cache_storage(slots * sizeof(CacheEntry)));
        if (!storage) return nullptr;
        for (size_type i = 0; i < slots; ++i)
            ::new (static_cast<void*>(storage + i)) CacheEntry{};
        cache_allocated_slots += slots;
#ifdef PINEFORGE_READ_COUNTERS
        observe_cache_size();
#endif
        return storage;
    }
    // Other rows take this page over.
    void clear_page(CachePage rows) const noexcept {
        for (size_type i = 0; i < kCachePageSlots; ++i) {
            if (current(rows[i])) --cache_count;
            rows[i].generation = 0;
        }
    }
    // The page of a row that comes in, for a ledger that grows.
    CachePage open_page(size_type page) const noexcept {
        if (const auto here = page_here(page)) return here;
        if (keeps(page)) return cache[place_of(page)] = new_page(kCachePageSlots);
        // An older one drives out the one that somebody came to before the last.
        std::swap(old_pages[0], old_pages[1]);
        auto& old = old_pages[0];
        if (old.rows) {
            gone_first = std::min(gone_first, old.page);
            gone_last = std::max(gone_last, old.page);
            clear_page(old.rows);
        } else {
            old.rows = new_page(kCachePageSlots);
        }
        old.page = page;
        return old.rows;
    }
    // The newest row is the first of its page. The oldest page that is kept makes way for it, unless
    // readers crossed the border of what stays since the last page began: they would want it back.
    void begin_page() noexcept {
        if (crossings != 0) keep(2 * kept_pages);
        visited = kNowhere;
        if (const auto page = last_page(); page >= kept_pages) {
            auto& oldest = cache[place_of(page - kept_pages)];
            auto& place = cache[place_of(page)];
            if (oldest && !place) {
                clear_page(oldest);
                place = std::exchange(oldest, nullptr);
            }
        }
        // The rows of the page that goes next are at hand no more.
        at_hand = std::min(at_hand, end - 1 - first_safe_page() * kCachePageSlots);
    }
    CacheEntry* ensure_cache_entry(size_type global) const noexcept {
        if (!ensure_cache()) return nullptr;
        if (grows()) {
            const auto rows = open_page(global / kCachePageSlots);
            return rows ? rows + global % kCachePageSlots : nullptr;
        }
        const auto slot = cache_slot(global);
        auto& page = cache[slot >> 8];
        if (!page && !(page = new_page(cache_page_slots(slot >> 8)))) return nullptr;
        auto* entries = page + (slot & (kCachePageSlots - 1));
        const auto ways = cache_ways(slot);
        CacheEntry* victim = entries;
        for (size_type i = 0; i < ways; ++i) {
            auto* entry = entries + i;
            if (!current(*entry) || entry->global == global) return entry;
            if (((entry->generation >> 8) & size_type{3})
                > ((victim->generation >> 8) & size_type{3})) victim = entry;
        }
        return victim;
    }
    // Only after invalidation. Associative placement has no contiguous ring
    // correspondence to retired globals; release all optional pages instead.
    // This bounded directory walk is never part of a cold lookup.
    void release_cache_pages(size_type, size_type, size_type, size_type) const noexcept {
        if (!cache) return;
        for (size_type page = 0; page < cache_table_size(); ++page) {
            ::operator delete(static_cast<void*>(cache[page]));
            cache[page] = nullptr;
        }
        for (auto& old : old_pages) {
            ::operator delete(static_cast<void*>(old.rows));
            old = {nullptr, kNowhere};
        }
        gone_first = kNowhere;
        gone_last = 0;
        cache_allocated_slots = 0;
        if (published) published->decoded.resize(detail::Store::ledger, cache_table_size() * sizeof(CachePage));
#ifdef PINEFORGE_READ_COUNTERS
        observe_cache_size();
#endif
    }
    void reset_cache() const noexcept {
        release_cache_pages(0, 0, 0, 0);
#ifdef PINEFORGE_READ_COUNTERS
        if (cache && detail::read_counters::observer) detail::read_counters::observer->release(this);
#endif
        ::operator delete(static_cast<void*>(cache));
        if (published) published->decoded.reset();
        cache = nullptr;
        cache_count = at_hand = 0;
        kept_pages = kFewPages;
        crossings = crossed_at = lost = 0;
        visited = kNowhere;
    }
    static Texts texts_of(const Trade& row) noexcept {
        return {row.entry_id, row.entry_comment, row.exit_comment, row.exit_id};
    }
    CacheEntry& remember(size_type global, const Record& record,
                         const Texts* row = nullptr) const {
        auto* destination = ensure_cache_entry(global);
        if (!destination) {
            uncached.record = record;
            uncached.global = global;
            uncached.generation = 0;
            return uncached;
        }
        auto& entry = *destination;
        if (current(entry)) --cache_count;
        entry.record = record;
        entry.global = global;
        // A descriptor alone owns the same slot and rank as a complete row.
        // Appends and replacements already have the text in hand.
        entry.generation = cache_generation
            | (static_cast<size_type>(std::min<std::uint64_t>(record.entry_id.length, 127)) << 1);
        if (row) pack_strings(entry, row);
        touch_cache_entry(cache_entry(global), cache_ways(cache_slot(global)), &entry);
        ++cache_count;
        return entry;
    }
    bool pack_strings(CacheEntry& entry, const Texts* row) const {
        const auto& record = entry.record;
        const std::array<StringExtent, 4> texts{{
            record.entry_id, record.entry_comment, record.exit_comment, record.exit_id}};
        size_type bytes = 0;
        for (const auto text : texts) {
            if (text.length > kCacheStringBytes - bytes) return false;
            bytes += static_cast<size_type>(text.length);
        }
        size_type offset = 0;
        if (row) {
            for (const auto text : {row->entry_id, row->entry_comment, row->exit_comment, row->exit_id})
                offset += text.copy(entry.strings.data() + offset, text.size());
        } else {
            for (const auto text : texts) {
                read_string(text, entry.strings.data() + offset);
                offset += static_cast<size_type>(text.length);
            }
        }
        // Publish only after all four reads succeed. Preserve the lookup's rank.
        entry.generation |= size_type{1};
        return true;
    }
    bool ensure_strings(CacheEntry& entry) const {
        return entry.strings_valid() || (&entry != &uncached && pack_strings(entry, nullptr));
    }
    const CacheEntry& load(size_type global) const {
        auto& entry = entry_at(global);
        ensure_strings(entry);
        return entry;
    }
    // The part of load() after a failed lookup. A caller that has probed already
    // calls it directly, so that a miss is neither probed nor counted twice.
    CacheEntry& load_miss(size_type global) const {
        add_counter(cache_stats.cold_miss_count);
        if (cache_rows == 0 || allocation_blocked()) {
            uncached.record = uncached_descriptor(global);
            uncached.global = global;
            uncached.generation = 0;
            return uncached;
        }
        return remember(global, uncached_descriptor(global));
    }
    // The private entry of a row that may be read. The next read of the ledger may put
    // another row there. Only load() makes sure of the texts in it.
    [[gnu::always_inline]]
    CacheEntry& entry_at(size_type global) const {
        if (end - 1 - global >= at_hand) return find_entry(global);
        ++at_hand_reads;
        return cache[global >> 8][global & (kCachePageSlots - 1)];
    }
    [[gnu::noinline]] CacheEntry& find_entry(size_type global) const {
        check(global);
        visit(global);
        auto* entry = cached(global);
        if (entry) add_counter(cache_stats.hot_hit_count);
        else entry = &load_miss(global);
        // This row may be the one that the rows before it waited for.
        if (global + 1 + at_hand == end)
            while (at_hand != end && in_place(end - 1 - at_hand)) ++at_hand;
        return *entry;
    }
    template<auto Member>
    [[gnu::always_inline]]
    auto numeric_field(size_type global) const {
        // Read the private entry directly; no Trade or owning string is
        // constructed for a numeric field.
        return entry_at(global).record.*Member;
    }
    template<StringExtent Record::*Member>
    // Owning read; the compiler decides inlining of its string construction.
    std::string string_field(size_type global) const {
        const auto& entry = load(global);
        const auto text = entry.record.*Member;
        if (!entry.strings_valid()) return get_string(text);
        size_type offset = 0;
        if constexpr (Member != &Record::entry_id)
            offset += static_cast<size_type>(entry.record.entry_id.length);
        if constexpr (Member == &Record::exit_comment || Member == &Record::exit_id)
            offset += static_cast<size_type>(entry.record.entry_comment.length);
        if constexpr (Member == &Record::exit_id)
            offset += static_cast<size_type>(entry.record.exit_comment.length);
        return std::string(entry.strings.data() + offset, static_cast<size_type>(text.length));
    }
    LentText lend(size_type global, ReportText field) const {
        const auto& entry = load(global);
        if (entry.strings_valid()) {
            const auto text = text_in(entry, field);
            return end - 1 - global < at_hand ? LentText(text) : LentText::copy_of(text);
        }
        const auto& row = entry.record;
        const auto text = field == ReportText::EntryId ? row.entry_id
            : field == ReportText::EntryComment ? row.entry_comment
            : field == ReportText::ExitComment ? row.exit_comment : row.exit_id;
        validate_string(text);
        return LentText::copy_of(static_cast<size_type>(text.length),
                                 [&](char* room) { read_string(text, room); });
    }
    [[gnu::always_inline]]
    static bool packed_equals(const char* lhs, size_type n, std::string_view rhs) {
        if (n <= sizeof(std::uint64_t)) {
            if (rhs.size() != n) return false;
            std::uint64_t left = 0, right = 0;
            // Fixed-size copies read exactly n bytes, with no library call.
            if (n == sizeof(std::uint64_t)) {
                std::memcpy(&left, lhs, sizeof(std::uint64_t));
                std::memcpy(&right, rhs.data(), sizeof(std::uint64_t));
            } else {
                auto* left_bytes = reinterpret_cast<char*>(&left);
                auto* right_bytes = reinterpret_cast<char*>(&right);
                if (n & 4) {
                    std::memcpy(left_bytes, lhs, 4);
                    std::memcpy(right_bytes, rhs.data(), 4);
                }
                if (n & 2) {
                    std::memcpy(left_bytes + (n & 4), lhs + (n & 4), 2);
                    std::memcpy(right_bytes + (n & 4), rhs.data() + (n & 4), 2);
                }
                if (n & 1) {
                    std::memcpy(left_bytes + (n & 6), lhs + (n & 6), 1);
                    std::memcpy(right_bytes + (n & 6), rhs.data() + (n & 6), 1);
                }
            }
            return left == right;
        }
        return std::string_view(lhs, n) == rhs;
    }
    template<StringExtent Record::*Member>
    [[gnu::always_inline]]
    bool string_equals(size_type global, std::string_view rhs) const {
        check(global);
        visit(global);
#if defined(__GNUC__) || defined(__clang__)
        if (const auto* ahead = cache_entry(global + kSendAhead)) {
            __builtin_prefetch(&ahead->generation, 0, 3);
            __builtin_prefetch(&ahead->record.entry_id.length, 0, 3);
            __builtin_prefetch(ahead->strings.data(), 0, 3);
        }
#endif
        auto* cached_entry = cached(global);
        if constexpr (Member == &Record::entry_id) {
            if (cached_entry && cached_entry->strings_valid()) {
                const auto n = (cached_entry->generation >> 1) & size_type{127};
                if (n != 127) return packed_equals(cached_entry->strings.data(), n, rhs);
            }
        }
        if (cached_entry) ensure_strings(*cached_entry);
        const auto& entry = cached_entry ? *cached_entry : load(global);
        const auto text = entry.record.*Member;
        if (!entry.strings_valid() || text.length > kCacheStringBytes)
            return string_equals_chunks(text, rhs);
        size_type offset = 0;
        if constexpr (Member != &Record::entry_id)
            offset += static_cast<size_type>(entry.record.entry_id.length);
        if constexpr (Member == &Record::exit_comment || Member == &Record::exit_id)
            offset += static_cast<size_type>(entry.record.entry_comment.length);
        if constexpr (Member == &Record::exit_id)
            offset += static_cast<size_type>(entry.record.exit_comment.length);
        return packed_equals(entry.strings.data() + offset,
                             static_cast<size_type>(text.length), rhs);
    }
    [[noreturn, gnu::cold, gnu::noinline]]
    static void throw_row_limit() {
        throw detail::ScratchIoError(EFBIG, "trade ledger offset");
    }
    static std::uint64_t absolute_record_offset(size_type global) {
        if (global > kMaxRowIndex) throw_row_limit();
        return static_cast<std::uint64_t>(global) * sizeof(Record);
    }
    std::uint64_t record_offset(size_type global) const {
        return absolute_record_offset(global) - index_origin;
    }
    [[noreturn, gnu::cold, gnu::noinline]]
    static void throw_check_failure(bool retired) {
        if (retired) throw detail::RetiredTradeHistoryRead();
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade ledger: row outside resident window");
    }
    [[noreturn, gnu::cold, gnu::noinline]]
    static void throw_released() {
        throw detail::RetiredTradeHistoryRead(detail::RetiredTradeHistoryRead::Reason::Released);
    }
    [[gnu::always_inline]]
    void check_not_released() const {
        if (released) throw_released();
    }
    [[gnu::always_inline]]
    void check(size_type global, bool mutable_row = false) const {
        check_not_released();
        if (rollback_failure) std::rethrow_exception(rollback_failure);
        if (retiring && global < first) throw_check_failure(true);
        if (global >= end || (mutable_row && global < first)) throw_check_failure(false);
    }
    size_type slot(size_type global) const {
        return (head + global - resident_first) % kResidentRows;
    }
    struct TailSpan { size_type slot, first; };
    static TailSpan tail_span(std::uint64_t offset, size_type length) noexcept {
        const auto slot = static_cast<size_type>(offset % kPayloadTailBytes);
        return {slot, std::min(length, kPayloadTailBytes - slot)};
    }
    void remember_payload(std::uint64_t offset, std::string_view text) noexcept {
        auto& payload_tail = window[0].text;
        const auto retained = std::min(text.size(), kPayloadTailBytes);
        const auto skip = text.size() - retained;
        const auto span = tail_span(offset + skip, retained);
        std::copy_n(text.data() + skip, span.first, payload_tail.data() + span.slot);
        std::copy_n(text.data() + skip + span.first, retained - span.first, payload_tail.data());
    }
    StringExtent put_string(std::string_view text) {
        detail::ScratchFile::check_extent(payload_end, text.size());
        const StringExtent result{payload_end, static_cast<std::uint64_t>(text.size())};
        if (!text.empty()) {
            payload.write(payload_end - payload_origin, text.data(), text.size());
        }
        payload_end += text.size();
        return result;
    }
    void validate_string(StringExtent text) const {
        if (text.length > std::numeric_limits<size_type>::max()
            || text.offset > payload_end || text.length > payload_end - text.offset
            || (text.length != 0 && text.offset < payload_retired))
            throw detail::ScratchIoError(EIO, "trade ledger string extent");
    }
    void read_payload(std::uint64_t offset, void* result, size_type length) const {
        add_counter(cache_stats.string_read_count);
        payload.read(offset, result, length);
        add_counter(cache_stats.string_read_bytes, length);
    }
    void read_string(StringExtent text, char* result) const {
        const auto& payload_tail = window[0].text;
        validate_string(text);
        const auto length = static_cast<size_type>(text.length);
        if (length != 0) {
            // Validation above proves the entire extent ends at/before
            // payload_end. Its start must also be in the retained byte tail;
            // in particular, a string wider than the tail always spills.
            if (payload_end - text.offset <= kPayloadTailBytes) {
                const auto span = tail_span(text.offset, length);
                std::copy_n(payload_tail.data() + span.slot, span.first, result);
                std::copy_n(payload_tail.data(), length - span.first, result + span.first);
            } else {
                read_payload(text.offset - payload_origin, result, length);
            }
        }
    }
    [[gnu::noinline, gnu::cold]]
    bool string_equals_chunks(StringExtent text, std::string_view rhs) const {
        validate_string(text);
        const auto length = static_cast<size_type>(text.length);
        // Match the scratch transfer budget; keep this fixed buffer off the
        // cache-hit stack and independent of the requested field's length.
        std::array<char, detail::ScratchFile::kCacheBytes> chunk;
        bool equal = length == rhs.size();
        for (size_type offset = 0; offset < length;) {
            const auto count = std::min(chunk.size(), length - offset);
            if (payload_end - text.offset <= kPayloadTailBytes)
                read_string({text.offset + offset, count}, chunk.data());
            else
            read_payload(text.offset + offset - payload_origin, chunk.data(), count);
            // Never skip a read after a length/content mismatch: the owning
            // read would still surface an I/O failure later in the extent.
            if (equal && std::string_view(chunk.data(), count)
                             != std::string_view(rhs.data() + offset, count))
                equal = false;
            offset += count;
        }
        return equal;
    }
    std::string get_string(StringExtent text) const {
        validate_string(text);
        std::string result(static_cast<size_type>(text.length), '\0');
        read_string(text, result.data());
        return result;
    }
    StringExtent reuse_string(std::string_view text, StringExtent old) {
        if (text.size() == old.length && string_equals_chunks(old, text)) return old;
        return put_string(text);
    }
    bool put_append_strings(Record& record, const Texts& row) {
        const auto& entry_id = row.entry_id;
        const auto& entry_comment = row.entry_comment;
        const auto& exit_comment = row.exit_comment;
        const auto& exit_id = row.exit_id;
        size_type bytes = 0, nonempty = 0;
        // Subtraction keeps the sum within the fixed payload-tail capacity.
        if (entry_id.size() > kPayloadTailBytes - bytes) return false;
        bytes += entry_id.size();
        nonempty += !entry_id.empty();
        if (entry_comment.size() > kPayloadTailBytes - bytes) return false;
        bytes += entry_comment.size();
        nonempty += !entry_comment.empty();
        if (exit_comment.size() > kPayloadTailBytes - bytes) return false;
        bytes += exit_comment.size();
        nonempty += !exit_comment.empty();
        if (exit_id.size() > kPayloadTailBytes - bytes) return false;
        bytes += exit_id.size();
        nonempty += !exit_id.empty();
        if (nonempty <= 1) return false;
        auto offset = payload_end;
        detail::ScratchFile::check_extent(offset, entry_id.size());
        record.entry_id = {offset, static_cast<std::uint64_t>(entry_id.size())};
        offset += entry_id.size();
        detail::ScratchFile::check_extent(offset, entry_comment.size());
        record.entry_comment = {offset, static_cast<std::uint64_t>(entry_comment.size())};
        offset += entry_comment.size();
        detail::ScratchFile::check_extent(offset, exit_comment.size());
        record.exit_comment = {offset, static_cast<std::uint64_t>(exit_comment.size())};
        offset += exit_comment.size();
        detail::ScratchFile::check_extent(offset, exit_id.size());
        record.exit_id = {offset, static_cast<std::uint64_t>(exit_id.size())};
        offset += exit_id.size();
        // Capacity = kResidentRows * sizeof(Record), matching the guard above.
        char buffer[kPayloadTailBytes];
        size_type copied = 0;
        if (!entry_id.empty()) std::memcpy(buffer + copied, entry_id.data(), entry_id.size());
        copied += entry_id.size();
        if (!entry_comment.empty()) std::memcpy(buffer + copied, entry_comment.data(), entry_comment.size());
        copied += entry_comment.size();
        if (!exit_comment.empty()) std::memcpy(buffer + copied, exit_comment.data(), exit_comment.size());
        copied += exit_comment.size();
        if (!exit_id.empty()) std::memcpy(buffer + copied, exit_id.data(), exit_id.size());
        // A failed write leaves end/tail unchanged. The row's descriptor is
        // published only after all payload bytes succeed, as with put_string.
        payload.write(payload_end - payload_origin, buffer, bytes);
        payload_end = offset;
        return true;
    }
    // Relocation copies the stored representation, including string offsets.
    // Probe without touching replacement ranks or reading back through the
    // run's lock. A retired prefix may contain zeros instead of descriptors.
    bool copy_cached_index(std::uint64_t at, unsigned char* out, size_type bytes) const noexcept {
        if (retiring || !cache_direct) return false;
        while (bytes) {
            const auto global = at / sizeof(Record);
            if (global >= end) return false;
            const auto* entry = cache_entry(static_cast<size_type>(global));
            if (!entry || !current(*entry) || entry->global != global) return false;
            // A transfer boundary can split a descriptor.
            const auto within = static_cast<size_type>(at % sizeof(Record));
            const auto n = std::min(bytes, sizeof(Record) - within);
            std::memcpy(out, reinterpret_cast<const unsigned char*>(&entry->record) + within, n);
            at += n;
            out += n;
            bytes -= n;
        }
        return true;
    }
    void reserve_index(std::uint64_t stop) {
        index.legacy.reserve_from_cache(stop,
            [this](auto at, auto* out, auto bytes) { return copy_cached_index(at, out, bytes); });
    }
    // The marks move only behind a completed write. After a failure the same
    // rows are still in the window, and a later call writes them again.
    void flush() {
        flush_text();
        flush_rows();
    }
    // Text can wait here longer than its row: a reader looks for it in the
    // tail before the file.
    void flush_text() {
        if (text_stored == payload_end) return;
        const auto bytes = static_cast<size_type>(payload_end - text_stored);
        const auto text = tail_span(text_stored, bytes);
        const auto text_at = text_stored - payload_origin;
        payload.write(text_at, window[0].text.data() + text.slot, text.first);
        payload.write(text_at + text.first, window[0].text.data(), bytes - text.first);
        text_stored = payload_end;
        if (order_action::TradeWork::active) ++order_action::TradeWork::active->row_text_writes;
    }
    // The rows go in one piece: 64 of them are more than a page, so a run that
    // has its file sends them straight there and keeps its pages for others.
    void flush_rows() {
        if (stored == end) return;
        const auto from = slot(stored);
        const auto rows = std::min(end - stored, kResidentRows - from);
        const auto rest = end - stored - rows;
        reserve_index(record_offset(end));
        index.write(record_offset(stored), &window[0].rows[from], rows * sizeof(Record));
        index.write(record_offset(end - rest), window[0].rows.data(), rest * sizeof(Record));
        stored = end;
        if (order_action::TradeWork::active) ++order_action::TradeWork::active->row_writes;
    }
    // Make room in the window for one more row. Rows wait there until there are
    // 64 of them, and their text until it fills the tail. False when this row
    // has to go straight to its files. Nothing can refuse the row after this.
    bool admits(const Texts& row) {
        if (rollback_failure) std::rethrow_exception(rollback_failure);
        // A run writes its pages later anyway. The first row opens its files.
        if (retiring || !payload.legacy.shared_disk()) return false;
        const size_type in = row.entry_id.size(), note_in = row.entry_comment.size(),
                        note_out = row.exit_comment.size(), out = row.exit_id.size();
        // Sizes that all fit by themselves can be added without wrapping.
        if ((in | note_in | note_out | out) > kPayloadTailBytes) return false;
        const size_type bytes = in + note_in + note_out + out;
        if (bytes > kPayloadTailBytes) return false;
        // A row and its texts fit behind every place in the lower half of a file's range.
        const auto at = record_offset(end);
        if (std::max(at, payload_end) > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max() / 2)) {
            detail::ScratchFile::check_extent(at, sizeof(Record));
            detail::ScratchFile::check_extent(payload_end, bytes);
        }
        if (bytes > kPayloadTailBytes - static_cast<size_type>(payload_end - text_stored)) flush_text();
        if (end - stored == kResidentRows) flush_rows();
        return true;
    }
    template<class Word>
    static void copy_ends(char* to, const char* from, size_type n) noexcept {
        const auto front = internal::load_word<Word>(from), back = internal::load_word<Word>(from + n - sizeof(Word));
        std::memcpy(to, &front, sizeof(Word));
        std::memcpy(to + n - sizeof(Word), &back, sizeof(Word));
    }
    // Most names are so short that a call would take longer. The two words may overlap.
    [[gnu::always_inline]] static void copy_text(char* to, const char* from, size_type n) noexcept {
        if (n < sizeof(std::uint32_t)) {
            if (n >= sizeof(std::uint16_t)) copy_ends<std::uint16_t>(to, from, n);
            else if (n != 0) *to = *from;
        } else if (n < sizeof(std::uint64_t)) copy_ends<std::uint32_t>(to, from, n);
        else if (n <= 2 * sizeof(std::uint64_t)) copy_ends<std::uint64_t>(to, from, n);
        else std::memcpy(to, from, n);
    }
    // Put a row's next text into the tail. `at` is the end of all text so far, and `slot` is
    // its place there. A text that passes the tail's end goes on at its front.
    [[gnu::always_inline]] StringExtent keep_text(std::string_view text, char* tail, std::uint64_t& at,
                                                  size_type& slot) noexcept {
        const StringExtent extent{at, static_cast<std::uint64_t>(text.size())};
        at += text.size();
        if (text.size() <= kPayloadTailBytes - slot) {
            copy_text(tail + slot, text.data(), text.size());
            slot += text.size();
        } else {
            remember_payload(extent.offset, text);
            slot = static_cast<size_type>(at % kPayloadTailBytes);
        }
        return extent;
    }
    // Pack an admitted row in the place where it stays. Its texts lie one behind the other.
    // Every closed trade comes by here, so all of it is written into the one caller.
    [[gnu::always_inline]] void keep(Record& place, const Numbers& numbers, const Texts& row) noexcept {
        if (&place != &numbers) static_cast<Numbers&>(place) = numbers;
        char* const tail = window[0].text.data();
        auto at = payload_end;
        auto slot = static_cast<size_type>(at % kPayloadTailBytes);
        place.entry_id = keep_text(row.entry_id, tail, at, slot);
        place.entry_comment = keep_text(row.entry_comment, tail, at, slot);
        place.exit_comment = keep_text(row.exit_comment, tail, at, slot);
        place.exit_id = keep_text(row.exit_id, tail, at, slot);
        payload_end = at;
    }
    Record store(size_type global, const Numbers& numbers, const Texts& row,
                 const Record* previous = nullptr) {
        if (rollback_failure) std::rethrow_exception(rollback_failure);
        flush();
        index.open("pineforge-trade-index");
        payload.open("pineforge-trade-payload");
        const auto saved_payload_end = payload_end;
        const auto saved_index_bytes = index.storage_bytes();
        const auto saved_payload_bytes = payload.storage_bytes();
        const auto offset = record_offset(global);
        detail::ScratchFile::check_extent(offset, sizeof(Record));
        if (history.bound()) {
            // Reserve the complete transaction before the first write,
            // including changed text while its old extents remain live.
            auto pending = payload_end;
            const std::array<const std::string_view*, 4> values{{
                &row.entry_id, &row.entry_comment, &row.exit_comment, &row.exit_id}};
            const std::array<StringExtent, 4> old = previous
                ? std::array<StringExtent, 4>{{previous->entry_id, previous->entry_comment,
                                               previous->exit_comment, previous->exit_id}}
                : std::array<StringExtent, 4>{};
            for (size_type i = 0; i < values.size(); ++i) {
                if (previous && values[i]->size() == old[i].length
                    && string_equals_chunks(old[i], *values[i])) continue;
                detail::ScratchFile::check_extent(pending, values[i]->size());
                pending += values[i]->size();
            }
            history.reserve(std::max(saved_index_bytes, offset + sizeof(Record)), pending);
        }
        bool descriptor_attempted = false;
        Record record{numbers, {}, {}, {}, {}};
        try {
            // Replacements retain equal extents, including embedded NULs.
            // Payload growth follows actual string changes, not numeric updates.
            if (previous || !put_append_strings(record, row)) {
                record.entry_id = previous ? reuse_string(row.entry_id, previous->entry_id)
                                           : put_string(row.entry_id);
                record.entry_comment = previous ? reuse_string(row.entry_comment, previous->entry_comment)
                                                : put_string(row.entry_comment);
                record.exit_comment = previous ? reuse_string(row.exit_comment, previous->exit_comment)
                                               : put_string(row.exit_comment);
                record.exit_id = previous ? reuse_string(row.exit_id, previous->exit_id)
                                          : put_string(row.exit_id);
            }
            // Skip only a descriptor whose whole representation already matches.
            if (!previous || std::memcmp(previous, &record, sizeof(record)) != 0) {
                reserve_index(offset + sizeof(record));
                descriptor_attempted = true;
                index.write(offset, &record, sizeof(record));
            }
        } catch (...) {
            const auto first_failure = std::current_exception();
            try {
                // A short pwrite may already have damaged a live descriptor.
                // Restore it before exposing the old logical generation.
                if (previous && descriptor_attempted)
                    index.write(offset, previous, sizeof(*previous));
                index.truncate(saved_index_bytes);
                payload.truncate(saved_payload_bytes);
            } catch (...) {
                // An unrepairable owner cannot serve cached/resident bytes as
                // if the transaction had succeeded. Keep the first typed cause.
                rollback_failure = first_failure;
                invalidate_cache();
            }
            payload_end = saved_payload_end;
            std::rethrow_exception(first_failure);
        }
        // Publish the fixed payload tail only after the descriptor commits.
        // Reused extents must not overwrite slots belonging to newer bytes.
        if (record.entry_id.offset >= saved_payload_end)
            remember_payload(record.entry_id.offset, row.entry_id);
        if (record.entry_comment.offset >= saved_payload_end)
            remember_payload(record.entry_comment.offset, row.entry_comment);
        if (record.exit_comment.offset >= saved_payload_end)
            remember_payload(record.exit_comment.offset, row.exit_comment);
        if (record.exit_id.offset >= saved_payload_end)
            remember_payload(record.exit_id.offset, row.exit_id);
        if (!previous) stored = global + 1;
        text_stored = payload_end;
        if (order_action::TradeWork::active) ++order_action::TradeWork::active->row_writes;
        return record;
    }
    static constexpr std::uint64_t kZeroBlock = 4096;
    static_assert(detail::ScratchArena::kChunkBytes % kZeroBlock == 0);
    static void erase_bytes(File& file, std::uint64_t first,
                            std::uint64_t stop) {
        const std::array<unsigned char, kZeroBlock> zeros{};
        while (first < stop) {
            const auto count = static_cast<size_type>(
                std::min<std::uint64_t>(zeros.size(), stop - first));
            file.write(first, zeros.data(), count);
            first += count;
        }
    }
    void erase_payload(StringExtent text) {
        if (text.length == 0) return;
        validate_string(text);
        erase_bytes(payload, text.offset - payload_origin,
                    text.offset - payload_origin + text.length);
        erase_payload_tail(text);
    }
    void erase_payload_tail(StringExtent text) {
        auto& payload_tail = window[0].text;
        // Also remove the erased bytes from the fixed resident payload tail.
        const auto first = std::max(text.offset, payload_end > kPayloadTailBytes
            ? payload_end - kPayloadTailBytes : 0);
        const auto stop = text.offset + text.length;
        if (first < stop) {
            const auto count = static_cast<size_type>(stop - first);
            const auto span = tail_span(first, count);
            std::fill_n(payload_tail.data() + span.slot, span.first, '\0');
            std::fill_n(payload_tail.data(), count - span.first, '\0');
        }
    }
    static void release_head(File& file, std::uint64_t& origin,
                             std::uint64_t& zeroed_end, std::uint64_t new_end,
                             bool empty) {
        if (new_end == origin && !empty) return;
        if (empty) {
            // No suffix, including an all-empty-string payload: release the
            // final partial chunk too. Keep the configured backing open.
            if (file.opened()) file.truncate(0);
            origin = new_end;
            zeroed_end = 0;
            return;
        }
        const auto bytes = (new_end - origin) / detail::ScratchArena::kChunkBytes
            * detail::ScratchArena::kChunkBytes;
        if (bytes != 0) {
            // Rebase before zeroing: release_prefix compacts the surviving
            // suffix, so zeroing before it would clear bytes that are copied
            // or discarded. A pending range wholly below the release drops
            // with the prefix.
            file.release_prefix(bytes);
            origin += bytes;
            zeroed_end = zeroed_end > bytes ? zeroed_end - bytes : 0;
        }
        const auto dead_end = new_end - origin;
        // Everything below dead_end is dead. Start at zeroed_end, NOT at the
        // previous dead end: the bytes in between are the pending tail of the
        // earlier retirements and must be zeroed with the block they complete.
        const auto first = zeroed_end;
        const auto aligned_end = dead_end - dead_end % kZeroBlock;
        const std::array<unsigned char, kZeroBlock> zeros{};
        for (auto offset = first; offset < aligned_end;) {
            const auto count = static_cast<size_type>(
                std::min<std::uint64_t>(zeros.size(), aligned_end - offset));
            file.write(offset, zeros.data(), count);
            offset += count;
            zeroed_end = offset;
        }
        // At most one head chunk remains: completed blocks are zero-filled,
        // while the newest dead bytes below one zero-fill block remain pending.
    }
    void retire(size_type global_end) {
        if (!retiring || history.bound() || global_end == first) return;
        // Mutable rows may have been replaced out of order. The first live
        // row's text is not necessarily the first live text extent: examine
        // every surviving descriptor before selecting a payload watermark.
        std::uint64_t text_first = payload_end;
        for (size_type i = global_end; i < end; ++i) {
            const auto row = descriptor(i);
            for (const auto text : {row.entry_id, row.entry_comment,
                                    row.exit_comment, row.exit_id})
                if (text.length != 0) text_first = std::min(text_first, text.offset);
        }
        const auto index_stop = absolute_record_offset(global_end);
        const bool index_empty = global_end == end;
        const bool payload_empty = text_first == payload_end;
        // The payload plan covers everything below text_first: complete
        // chunks are released, and release_head zeroes completed blocks while
        // leaving only its newest sub-block tail pending. An empty payload is
        // truncated in full.
        // No strings are shared between rows. Erase retired text even when a
        // replacement put it AFTER a surviving row's earliest payload.
        for (size_type i = first; i < global_end; ++i) {
            const auto row = descriptor(i);
            for (const auto text : {row.entry_id, row.entry_comment,
                                    row.exit_comment, row.exit_id}) {
                if (text.length == 0) continue;
                validate_string(text);
                const auto erase_first = std::max(text.offset, text_first);
                const auto erase_stop = text.offset + text.length;
                if (erase_first < erase_stop)
                    erase_bytes(payload, erase_first - payload_origin,
                                erase_stop - payload_origin);
                erase_payload_tail(text);
            }
        }
        release_head(index, index_origin, index_zeroed_end, index_stop, index_empty);
        release_head(payload, payload_origin, payload_zeroed_end, text_first, payload_empty);
        payload_retired = text_first;
        invalidate_cache();
        release_cache_pages(first, global_end, global_end, end);
        materialized.discard([&](const Copy& copy) { return copy.global < global_end; }, borrowed_charge());
    }
    static void decode_numeric(const Numbers& record, Trade& row) {
        row.entry_time = record.entry_time; row.exit_time = record.exit_time;
        row.entry_price = record.entry_price; row.exit_price = record.exit_price;
        row.qty = record.qty; row.pnl = record.pnl; row.pnl_pct = record.pnl_pct;
        row.entry_bar_index = record.entry_bar_index; row.exit_bar_index = record.exit_bar_index;
        row.max_runup = record.max_runup; row.max_drawdown = record.max_drawdown;
        row.sampled_max_runup_pct = record.sampled_max_runup_pct;
        row.sampled_max_drawdown_pct = record.sampled_max_drawdown_pct;
        row.entry_commission = record.entry_commission;
        row.exit_commission = record.exit_commission;
        row.cumulative_pnl = record.cumulative_pnl;
        row.closes_before_entry = record.close.closes_before_entry;
        row.commission = record.commission; row.entry_incarnation = record.entry_incarnation;
        row.close_cause = static_cast<execution::CloseCause>(record.close.cause);
        row.exit_intent = static_cast<Trade::ExitIntent>(record.close.exit_intent);
        row.is_long = record.close.is_long;
        row.exit_from_bracket = record.close.exit_from_bracket;
        row.open_at_end = record.close.open_at_end;
    }
    detail::TradeSlot decode(const Record& record) const {
        return detail::TradeSlot(std::in_place, [&](Trade& row) {
            decode_numeric(record, row);
            row.entry_id = get_string(record.entry_id);
            row.entry_comment = get_string(record.entry_comment);
            row.exit_comment = get_string(record.exit_comment);
            row.exit_id = get_string(record.exit_id);
        });
    }
    static detail::TradeSlot decode_cached(const CacheEntry& entry) {
        return detail::TradeSlot(std::in_place, [&](Trade& row) {
            decode_numeric(entry.record, row);
            const std::array<std::string*, 4> texts{{
                &row.entry_id, &row.entry_comment, &row.exit_comment, &row.exit_id}};
            const std::array<std::uint64_t, 4> lengths{{
                entry.record.entry_id.length, entry.record.entry_comment.length,
                entry.record.exit_comment.length, entry.record.exit_id.length}};
            size_type offset = 0;
            for (size_type i = 0; i < texts.size(); ++i) {
                const auto length = static_cast<size_type>(lengths[i]);
                texts[i]->assign(entry.strings.data() + offset, length);
                offset += length;
            }
        });
    }
    detail::TradeSlot read_slot(size_type global) const {
        check(global);
        const auto& entry = load(global);
        return entry.strings_valid() ? decode_cached(entry) : decode(entry.record);
    }
    Record uncached_descriptor(size_type global) const {
        if (global >= resident_first) return window[0].rows[slot(global)];
        Record record{};
        add_counter(cache_stats.descriptor_read_count);
        index.read(record_offset(global), &record, sizeof(record));
        add_counter(cache_stats.descriptor_read_bytes, sizeof(record));
        return record;
    }
    Record descriptor(size_type global) const {
        if (const auto* entry = cached(global)) return entry->record;
        return uncached_descriptor(global);
    }
    void evict() {
        window[0].rows[head] = Record{};
        leave();
    }
    // The oldest row's place is free for the next row.
    void leave() {
        head = (head + 1) % kResidentRows;
        ++resident_first;
        --count;
    }
    // In a full window the oldest row, which lies in its file by now, makes way.
    void free_place() {
        if (count != kResidentRows) return;
        const auto& oldest = window[0].rows[head];
        before_resident_percent.add(oldest);
        // The report has yet to read this row. It must not come back from the file for that.
        if (retiring) remember(resident_first, oldest);
        leave();
    }
    Record& next_place() { return window[0].rows[(head + count) % kResidentRows]; }
    // Make way for a row that was built elsewhere. False when it went straight to its files:
    // then it stands in its place already.
    [[gnu::noinline]] bool let_in(const Numbers& numbers, const Texts& texts) {
        if (admits(texts)) {
            free_place();
            return true;
        }
        const auto written = store(end, numbers, texts);
        free_place();
        next_place() = written;
        return false;
    }

    // Exact left folds at first, resident_first and end. They are derived
    // solely from rows in global order and do not enter the broker hash.
    PercentFold sealed_percent, before_resident_percent, total_percent;
    size_type first_percent_replacement = std::numeric_limits<size_type>::max();

    void check_percent_replacements_finished() const {
        if (first_percent_replacement < end)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "trade ledger: unfinished percent fold");
    }

    PercentFold fold_percent_rows(PercentFold prefix, size_type from, size_type to) const {
        for (auto i = from; i < to; ++i)
            prefix.add(uncached_descriptor(i));
        return prefix;
    }

    PercentFold percent_through(size_type stop) const {
        if (stop == end) return total_percent;
        if (stop >= resident_first)
            return fold_percent_rows(before_resident_percent, resident_first, stop);
        return fold_percent_rows(sealed_percent, first, stop);
    }

    bool profit_rewritten = false; // since it was booked, in any row; travels with the rows
    // The account and the machine belong to the run that receives the rows, never to a copy.
    order_machine::Account* account = nullptr;
    const order_machine::Machine* book = nullptr;
    bool leads = false; // the account can have fills that no row says yet
    bool even_at_zero = false; // the report shows no profit for a trade that closed at 0 exactly

    bool losses_hold_open_fees() const noexcept {
        return account && account->arithmetic() == order_action::Arithmetic::TenDigits;
    }
};

inline TradeLedger::State& TradeLedger::Hidden::operator*() const noexcept {
    return static_cast<State&>(*front_);
}
inline TradeLedger::State* TradeLedger::Hidden::operator->() const noexcept { return &**this; }
TradeLedger::Hidden::Hidden(std::unique_ptr<State> state) noexcept : front_(state.release()) {}
TradeLedger::Hidden::~Hidden() { delete &**this; }

void BacktestEngine::record_first_fill(double price, double fx) {
    const auto* consumer = execution_consumer_slot_.ptr.get();
    const auto* spec = consumer ? as_native_consumer(*consumer).state_spec() : nullptr;
    trades_.state_->first_fill = {price, syminfo_.pointvalue, fx,
        spec ? spec->quantity_grid.value_or(0.0) : qty_step_, mark_step().tick, mark_step().unit};
}

const metrics::FirstFill* StrategyTrades::first_fill() const {
    const auto& fill = trades_.state_->first_fill;
    return std::isnan(fill.price) ? nullptr : &fill;
}

TradeLedger::Numbers TradeLedger::numbers_of(const Trade& row, double outstanding) noexcept {
    Numbers numbers{};
    numbers.entry_time = row.entry_time; numbers.exit_time = row.exit_time;
    numbers.entry_price = row.entry_price; numbers.exit_price = row.exit_price;
    numbers.qty = row.qty; numbers.pnl = row.pnl; numbers.pnl_pct = row.pnl_pct;
    numbers.entry_bar_index = row.entry_bar_index; numbers.exit_bar_index = row.exit_bar_index;
    numbers.max_runup = row.max_runup; numbers.max_drawdown = row.max_drawdown;
    numbers.sampled_max_runup_pct = row.sampled_max_runup_pct;
    numbers.sampled_max_drawdown_pct = row.sampled_max_drawdown_pct;
    numbers.entry_commission = row.entry_commission;
    numbers.exit_commission = row.exit_commission;
    numbers.cumulative_pnl = row.cumulative_pnl;
    numbers.outstanding = outstanding;
    numbers.close.closes_before_entry = row.closes_before_entry;
    numbers.commission = row.commission; numbers.entry_incarnation = row.entry_incarnation;
    numbers.close.cause = static_cast<std::uint64_t>(row.close_cause);
    numbers.close.exit_intent = static_cast<std::uint64_t>(row.exit_intent);
    numbers.close.is_long = row.is_long;
    numbers.close.exit_from_bracket = row.exit_from_bracket;
    numbers.close.open_at_end = row.open_at_end;
    return numbers;
}

Trade TradeLedger::trade_of(const Numbers& numbers) {
    Trade row{};
    State::decode_numeric(numbers, row);
    return row;
}

TradeLedger::TradeLedger() : state_(std::make_unique<State>()) {}
TradeLedger::TradeLedger(size_type cache_rows) : TradeLedger() {
    set_cache_rows(cache_rows);
}
TradeLedger::~TradeLedger() = default;

TradeLedger::TradeLedger(const TradeLedger& other)
    : TradeLedger() {
    if (other.state_->rollback_failure)
        std::rethrow_exception(other.state_->rollback_failure);
    other.state_->check_percent_replacements_finished();
    state_->first_fill = other.state_->first_fill;
    state_->direct_trades = other.state_->direct_trades;
    state_->profit_rewritten = other.state_->profit_rewritten;
    state_->even_at_zero = other.state_->even_at_zero;
    // The byte-policy path may exceed the legacy row setter's ceiling.
    // This fresh State copies an already validated physical allowance.
    state_->cache_rows = other.state_->cache_rows;
    state_->cache_max_bytes = other.state_->cache_max_bytes;
    state_->cache_auto = other.state_->cache_auto;
    state_->cache_grows = other.state_->cache_grows;
    state_->materialized.limit = other.state_->materialized.limit;
    state_->project_text = other.state_->project_text;
    set_scratch_directory(other.state_->directory);
    if (other.state_->released) {
        // Keep the next run's policy without acquiring storage for released results.
        state_->history.factory = other.state_->history.factory;
        state_->history.extent = other.state_->history.extent;
        state_->first = other.state_->first;
        state_->end = other.state_->end;
        state_->retiring = other.state_->retiring;
        release();
        return;
    }
    if (other.state_->history.bound()) {
        state_->history.bind(other.state_->history.factory, other.state_->history.extent,
                             &other.state_->history);
    }
    // A cold source remains unallocated. Reuse already cached source rows;
    // neither the source nor its copy allocates pages just for copying.
    if (other.state_->retiring) {
        // A copy owns the same logical window, without trying to resurrect an
        // intentionally retired prefix. Rebuild only the retained payload.
        state_->retiring = true;
        state_->first = state_->end = state_->resident_first = state_->stored = other.base();
        state_->total_percent = state_->before_resident_percent
            = state_->sealed_percent = other.state_->sealed_percent;
        state_->sync_cache_mode();
        state_->index_origin = State::absolute_record_offset(other.base());
    }
    for (size_type i = state_->end; i < other.size(); ++i) {
        auto* entry = other.state_->cached(i);
        const auto record = entry ? entry->record : other.state_->descriptor(i);
        const auto slot = entry && other.state_->ensure_strings(*entry)
            ? State::decode_cached(*entry) : other.state_->decode(record);
        push_back(slot.row, record.outstanding);
    }
    seal(other.base());
    // Fresh owner: a source's optional allocation failure is not a failure
    // of this copy. Its data/backing failures above still propagate exactly.
}

TradeLedger& TradeLedger::operator=(const TradeLedger& other) {
    if (this != &other) {
        TradeLedger next(other);
        state_.swap(next.state_);
    }
    return *this;
}

TradeLedger::TradeLedger(TradeLedger&& other) : TradeLedger() {
    // Leave an empty, usable owner with the same declared physical policy.
    state_->cache_auto = other.state_->cache_auto;
    state_->cache_grows = other.state_->cache_grows;
    state_->cache_rows = other.state_->cache_rows;
    state_->cache_max_bytes = other.state_->cache_max_bytes;
    state_->materialized.limit = other.state_->materialized.limit;
    state_->project_text = other.state_->project_text;
    state_.swap(other.state_);
    state_->account = nullptr;
    state_->book = nullptr;
}

TradeLedger& TradeLedger::operator=(TradeLedger&& other) {
    if (this != &other) {
        TradeLedger next(std::move(other));
        state_.swap(next.state_);
    }
    return *this;
}

void TradeLedger::clear() {
    Hidden next(std::make_unique<State>());
    next->cache_auto = state_->cache_auto;
    next->cache_grows = state_->cache_grows;
    next->cache_rows = state_->cache_rows;
    next->cache_max_bytes = state_->cache_max_bytes;
    next->materialized.limit = state_->materialized.limit;
    next->project_text = state_->project_text;
    next->directory = state_->directory;
    next->index.set_directory(next->directory);
    next->payload.set_directory(next->directory);
    const auto& history = state_->history;
    if (history.factory) {
        next->history.bind(history.factory, history.extent, history.bound() ? &history : nullptr);
    }
    state_.swap(next);
}

void TradeLedger::release() noexcept {
    auto& state = *state_;
    if (state.released) return;
    state.released = true;
    state.history.close_fd();
    state.index.legacy.clear();
    state.payload.legacy.clear();
    state.window[0].rows.fill(State::Record{});
    state.window[0].text.fill(0);
    state.resident_first = state.end;
    state.count = state.head = 0;
    state.reset_cache();
    state.uncached = State::CacheEntry{};
    state.materialized.clear();
    if (state.published) state.published->borrowed.reset();
    // Result release prevents new reads, but cannot withdraw a C string
    // already lent to the caller. clear() or destruction retires its storage.
    state.rollback_failure = nullptr;
}

bool TradeLedger::released() const noexcept { return state_->released; }
void TradeLedger::check_not_released() const { state_->check_not_released(); }

void TradeLedger::set_scratch_directory(const std::string& directory) {
    state_->index.set_directory(directory);
    state_->payload.set_directory(directory);
    state_->directory = directory;
}
const std::string& TradeLedger::scratch_directory() const { return state_->directory; }

void TradeLedger::set_history_retirement(bool enabled) {
    if (state_->end != 0 || state_->index.opened() || state_->payload.opened())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade ledger: retirement policy changed after append");
    state_->retiring = enabled && !state_->history.bound();
}

std::array<std::uint64_t, 2> TradeLedger::scratch_storage_bytes() const {
    if (state_->history.bound()) {
        struct stat info{};
        if (::fstat(state_->history.fd, &info) != 0)
            throw detail::ScratchIoError(errno, "trade history capability stat");
        if (info.st_size < 0)
            throw detail::ScratchIoError(EIO, "trade history capability extent");
        // One actual file extent, counted once. Not its populated frontiers,
        // resident pages, allocated blocks or memory-domain charge.
        return {static_cast<std::uint64_t>(info.st_size), 0};
    }
    return {state_->index.storage_bytes(), state_->payload.storage_bytes()};
}

void TradeLedger::bind_retained_history(HistoryFactory factory, std::uint64_t extent) {
    state_->check_not_released();
    if (state_->end != 0 || state_->index.opened() || state_->payload.opened()
        || state_->history.bound())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade history capability changed after binding or append");
    state_->history.bind(std::move(factory), extent);
    // A full retained resource never acquires no-history erasure semantics.
    state_->retiring = false;
}

std::array<std::uint64_t, 4> TradeLedger::retained_history_bytes() const {
    const auto& history = state_->history;
    return {history.extent, history.index_end, history.text_end, history.high_water};
}

TradeLedger::TradeLedger(CacheCapacity capacity) : TradeLedger(size_type{0}) {
    set_cache_capacity(capacity);
}

TradeLedger::TradeLedger(const LedgerCachePolicy& policy) : TradeLedger() {
    if (!policy.automatic())
        set_cache_capacity(CacheCapacity{static_cast<size_type>(policy.capacity_bytes)});
}

void TradeLedger::set_cache_capacity(CacheCapacity capacity) {
    if (state_->end != 0 || state_->index.opened() || state_->payload.opened())
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                                           {{"input", "cache_policy"}, {"reason", "frozen"}},
                                           "trade ledger: cache capacity changed after append");
    state_->reset_cache();
    state_->cache_max_bytes = capacity.capacity_bytes;
    state_->cache_rows = cache_rows_for_capacity(capacity);
    state_->cache_auto = state_->cache_grows = false;
}

TradeLedger::size_type TradeLedger::cache_rows_for_capacity(CacheCapacity capacity) noexcept {
    // Complete pages fund 256 entries plus one pointer. The remainder must
    // pay for another pointer before it can fund any clipped-page entries.
    constexpr auto page_bytes = kCachePageSlots * kLedgerEntryBytes
        + sizeof(State::CachePage);
    const auto complete_pages = capacity.capacity_bytes / page_bytes;
    const auto remainder = capacity.capacity_bytes % page_bytes;
    const auto partial_rows = remainder > sizeof(State::CachePage)
        ? (remainder - sizeof(State::CachePage)) / kLedgerEntryBytes : 0;
    return complete_pages * kCachePageSlots + partial_rows;
}

void TradeLedger::set_cache_auto(size_type most) {
    set_ledger_cache_max_bytes(most);
    state_->cache_grows = state_->most_pages() >= State::kFewPages + state_->old_pages.size();
}

void TradeLedger::set_ledger_cache_max_bytes(size_type bytes) {
    if (state_->end != 0 || state_->index.opened() || state_->payload.opened())
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                                           {{"input", "cache_policy"}, {"reason", "frozen"}},
                                           "trade ledger: cache policy changed after append");
    state_->reset_cache();
    state_->cache_max_bytes = bytes;
    state_->cache_rows = cache_rows_for_capacity(CacheCapacity{bytes});
    state_->cache_auto = true;
    state_->cache_grows = false;
}

TradeLedger::size_type TradeLedger::ledger_cache_max_bytes() const {
    return state_->cache_max_bytes;
}

void TradeLedger::set_materialized_cache_bytes(size_type bytes) {
    if (state_->end != 0 || state_->index.opened() || state_->payload.opened())
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                                           {{"input", "cache_policy"}, {"reason", "frozen"}},
                                           "trade ledger: cache policy changed after append");
    state_->materialized.limit = bytes;
}

void TradeLedger::set_cache_rows(size_type rows) {
    State::validate_cache_rows(rows);
    if (state_->end != 0 || state_->index.opened() || state_->payload.opened())
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                                           {{"input", "resident.ledger_rows"}, {"reason", "frozen"}},
                                           "trade ledger: cache rows changed after spill");
    state_->reset_cache();
    state_->cache_max_bytes = cache_capacity_bytes(rows);
    state_->cache_rows = rows;
    state_->cache_auto = state_->cache_grows = false;
}
TradeLedger::size_type TradeLedger::cache_rows() const { return state_->cache_rows; }
TradeLedger::size_type TradeLedger::resident_cache_bytes(size_type rows) {
    State::validate_cache_rows(rows);
    return sizeof(TradeLedger) + sizeof(State) + sizeof(State::Window) + cache_capacity_bytes(rows);
}
TradeLedger::size_type TradeLedger::cache_resident_bytes() const {
    return state_->cache_resident_bytes();
}
TradeLedger::size_type TradeLedger::cache_size() const { return state_->cache_count; }
bool TradeLedger::cache_allocation_failed() const noexcept {
    return state_->cache_allocation_failed;
}
TradeLedger::CacheStats TradeLedger::read_cache_stats() const noexcept {
    auto stats = state_->cache_stats;
    // A row at hand is a hit at the first look.
    State::add_counter(stats.lookup_probe_count, state_->at_hand_reads);
    State::add_counter(stats.hot_hit_count, state_->at_hand_reads);
    stats.bypass_reason = state_->cache_allocation_failed
        ? CacheBypassReason::allocation_failed : CacheBypassReason::none;
    stats.failed_population = state_->cache_failed_population;
    stats.allocation_retry_blocked = state_->allocation_blocked();
    return stats;
}

void TradeLedger::reserve(size_type) {}

TradeLedger::size_type TradeLedger::base() const { return state_->first; }
TradeLedger::size_type TradeLedger::resident_size() const {
    const auto& cache = state_->materialized;
    return state_->count + cache.rows.size() + cache.result.has_value()
        + (state_->published ? state_->published->pinned.size() : 0);
}
TradeLedger::size_type TradeLedger::resident_base() const { return state_->resident_first; }

Trade TradeLedger::read(size_type global) const {
    // The temporary slot releases its charge as ownership passes to the caller.
    return state_->read_slot(global).row;
}

Trade TradeLedger::operator[](size_type global) const { return at(global); }
Trade TradeLedger::at(size_type global) const {
    state_->check(global);
    return read(global);
}

Trade TradeLedger::back() const {
    state_->check_not_released();
    if (empty())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade ledger: no resident last row");
    return read(size() - 1);
}

Trade TradeLedger::numeric_at(size_type global) const {
    state_->check(global);
    return trade_of(state_->descriptor(global));
}

std::int64_t TradeLedger::seal_time(size_type global) const {
    state_->check(global);
    return state_->descriptor(global).exit_time;
}

Trade TradeLedger::report_row(size_type global) const {
    if (!state_->retiring && !state_->grows()) return shown(at(global));
    state_->check(global);
    const auto* entry = state_->cached(global);
    if (entry && entry->strings_valid()) return shown(State::decode_cached(*entry).row);
    return shown(state_->decode(entry ? entry->record : state_->uncached_descriptor(global)).row);
}

std::string TradeLedger::entry_id_at(size_type global) const {
    return state_->string_field<&State::Record::entry_id>(global);
}
std::string TradeLedger::entry_comment_at(size_type global) const {
    return state_->string_field<&State::Record::entry_comment>(global);
}
std::string TradeLedger::exit_comment_at(size_type global) const {
    return state_->string_field<&State::Record::exit_comment>(global);
}
std::string TradeLedger::exit_id_at(size_type global) const {
    return state_->string_field<&State::Record::exit_id>(global);
}
LentText TradeLedger::lend(size_type global, ReportText field) const { return state_->lend(global, field); }
bool TradeLedger::entry_id_equals(size_type global, std::string_view rhs) const {
    return state_->string_equals<&State::Record::entry_id>(global, rhs);
}
bool TradeLedger::exit_id_equals(size_type global, std::string_view rhs) const {
    return state_->string_equals<&State::Record::exit_id>(global, rhs);
}
bool TradeLedger::entry_comment_equals(size_type global, std::string_view rhs) const {
    return state_->string_equals<&State::Record::entry_comment>(global, rhs);
}
bool TradeLedger::exit_comment_equals(size_type global, std::string_view rhs) const {
    return state_->string_equals<&State::Record::exit_comment>(global, rhs);
}
bool TradeLedger::entry_id_matches(int index, std::string_view rhs) const {
    if (index < 0 || static_cast<size_type>(index) >= state_->end) {
        state_->check_not_released();
        return rhs.empty();
    }
    return state_->string_equals<&State::Record::entry_id>(static_cast<size_type>(index), rhs);
}
bool TradeLedger::exit_id_matches(int index, std::string_view rhs) const {
    if (index < 0 || static_cast<size_type>(index) >= state_->end) {
        state_->check_not_released();
        return rhs.empty();
    }
    return state_->string_equals<&State::Record::exit_id>(static_cast<size_type>(index), rhs);
}
bool TradeLedger::entry_comment_matches(int index, std::string_view rhs) const {
    if (index < 0 || static_cast<size_type>(index) >= state_->end) {
        state_->check_not_released();
        return rhs.empty();
    }
    return state_->string_equals<&State::Record::entry_comment>(static_cast<size_type>(index), rhs);
}
bool TradeLedger::exit_comment_matches(int index, std::string_view rhs) const {
    if (index < 0 || static_cast<size_type>(index) >= state_->end) {
        state_->check_not_released();
        return rhs.empty();
    }
    return state_->string_equals<&State::Record::exit_comment>(static_cast<size_type>(index), rhs);
}
double TradeLedger::pnl_at(size_type global) const {
    return state_->numeric_field<&State::Record::pnl>(global);
}
double TradeLedger::pnl_pct_at(size_type global) const {
    return state_->numeric_field<&State::Record::pnl_pct>(global);
}
double TradeLedger::commission_at(size_type global) const {
    return state_->numeric_field<&State::Record::commission>(global);
}
std::int32_t TradeLedger::entry_bar_index_at(size_type global) const {
    return state_->numeric_field<&State::Record::entry_bar_index>(global);
}
std::int32_t TradeLedger::exit_bar_index_at(size_type global) const {
    return state_->numeric_field<&State::Record::exit_bar_index>(global);
}
std::uint64_t TradeLedger::entry_incarnation_at(size_type global) const {
    return state_->numeric_field<&State::Record::entry_incarnation>(global);
}
double TradeLedger::entry_price_at(size_type global) const {
    return state_->numeric_field<&State::Record::entry_price>(global);
}
double TradeLedger::exit_price_at(size_type global) const {
    return state_->numeric_field<&State::Record::exit_price>(global);
}
std::int64_t TradeLedger::entry_time_at(size_type global) const {
    return state_->numeric_field<&State::Record::entry_time>(global);
}
std::int64_t TradeLedger::exit_time_at(size_type global) const {
    return state_->numeric_field<&State::Record::exit_time>(global);
}
double TradeLedger::qty_at(size_type global) const {
    return state_->numeric_field<&State::Record::qty>(global);
}
double TradeLedger::max_runup_at(size_type global) const {
    return state_->numeric_field<&State::Record::max_runup>(global);
}
double TradeLedger::max_drawdown_at(size_type global) const {
    return state_->numeric_field<&State::Record::max_drawdown>(global);
}
bool TradeLedger::is_long_at(size_type global) const {
    return state_->numeric_field<&State::Record::close>(global).is_long;
}
const TradeLedger::Numbers* TradeLedger::numbers(int index) const {
    // Below zero it lies far behind the last row.
    const auto global = static_cast<size_type>(index);
    if (global < state_->end) {
        const auto& row = state_->entry_at(global).record;
        send_for_next(&row);
        return &row;
    }
    state_->check_not_released();
    return nullptr;
}

void TradeLedger::replace(size_type global, const Trade& row) {
    replace_deferred(global, row);
    finish_replacements();
}

void TradeLedger::replace_deferred(size_type global, const Trade& row) {
    state_->check(global, true);
    const auto previous = state_->descriptor(global);
    const auto texts = State::texts_of(row);
    const auto record = state_->store(global, numbers_of(row, previous.outstanding), texts, &previous);
    if (order_action::TradeWork::active) ++order_action::TradeWork::active->replacements;
    // Even a change between profits of the same sign affects the list sum.
    // Metadata edits do not change either fold.
    const bool other_profit = std::memcmp(&previous.pnl, &record.pnl, sizeof(double)) != 0;
    if (other_profit || std::memcmp(&previous.pnl_pct, &record.pnl_pct, sizeof(double)) != 0)
        state_->first_percent_replacement = std::min(state_->first_percent_replacement, global);
    state_->profit_rewritten |= other_profit;
    state_->invalidate(global);
    if (state_->retiring) {
        const State::StringExtent old_texts[]{previous.entry_id, previous.entry_comment,
                                             previous.exit_comment, previous.exit_id};
        const State::StringExtent new_texts[]{record.entry_id, record.entry_comment,
                                             record.exit_comment, record.exit_id};
        for (size_type i = 0; i < 4; ++i)
            if (old_texts[i].offset != new_texts[i].offset
                || old_texts[i].length != new_texts[i].length)
                state_->erase_payload(old_texts[i]);
    }
    if (global >= state_->resident_first) state_->window[0].rows[state_->slot(global)] = record;
    // A row that nobody reads needs no page for that.
    if (state_->cache && (!state_->grows() || state_->page_here(global / kCachePageSlots)))
        state_->remember(global, record, &texts);
    // Where the cache has no room for the new row, only the ones behind it are still at hand.
    if (!state_->in_place(global)) state_->at_hand = std::min(state_->at_hand, state_->end - 1 - global);
    state_->materialized.replace(global, row, state_->borrowed_charge());
}

void TradeLedger::finish_replacements() {
    if (state_->rollback_failure) std::rethrow_exception(state_->rollback_failure);
    const auto changed = state_->first_percent_replacement;
    if (changed >= state_->end) return;
    const auto middle = state_->resident_first;
    const auto prefix = changed < middle
        ? state_->fold_percent_rows(state_->sealed_percent, state_->first, middle)
        : state_->before_resident_percent;
    state_->total_percent = state_->fold_percent_rows(prefix, middle, state_->end);
    state_->before_resident_percent = prefix;
    state_->first_percent_replacement = std::numeric_limits<size_type>::max();
}

void TradeLedger::rebuild_close_totals(size_type first_row) {
    if (first_row >= size()) return;
    // The displayed balance already deducts fees. Resume the signed profit
    // fold, including any sealed prefix, then charge each close's own fees.
    auto prefix = state_->percent_through(first_row);
    const bool in_losses = state_->losses_hold_open_fees();
    for (auto i = first_row; i < size(); ++i) {
        const double outstanding = state_->numeric_field<&State::Record::outstanding>(i);
        modify(i, [&](Trade& row) { internal::set_close_total(row, prefix, outstanding, in_losses); });
    }
}

const TradeLedger::PercentFold& TradeLedger::percent_fold() const {
    if (state_->rollback_failure && state_->first != state_->end)
        std::rethrow_exception(state_->rollback_failure);
    state_->check_percent_replacements_finished();
    return state_->total_percent;
}

void TradeLedger::modify(size_type global, const std::function<void(Trade&)>& edit) {
    state_->check(global, true);
    auto slot = state_->read_slot(global);
    edit(slot.row);
    slot.refresh();
    replace(global, slot.row);
}

void TradeLedger::push_back(const Trade& trade) { push_back(trade, 0.0); }

void TradeLedger::push_back(const Trade& trade, double outstanding) {
    append(numbers_of(trade, outstanding), State::texts_of(trade));
}

TradeLedger::Numbers* TradeLedger::room(const Texts& texts) {
    auto& state = *state_;
    // append() says what is wrong with a ledger that can't take a row.
    if (state.released || state.first_percent_replacement < state.end || !state.admits(texts)) return nullptr;
    state.free_place();
    return &state.next_place();
}

void TradeLedger::append(const Numbers& numbers, const Texts& texts) {
    state_->check_not_released();
    state_->check_percent_replacements_finished();
    if (size() == std::numeric_limits<size_type>::max())
        throw std::length_error("trade ledger: logical end exhausted");
    auto& state = *state_;
    // Copies and write-only runs keep a cold cache unallocated. Optional
    // cache fills follow backing publication and cannot refuse the append.
    // A row that was built in its room is let in already.
    const bool waits = (state.count != kResidentRows && &numbers == &state.next_place())
        || state.let_in(numbers, texts);
    auto& record = state.next_place();
    if (waits) state.keep(record, numbers, texts);
    ++state.count;
    ++state.end;
    state.total_percent.add(record);
    state.sync_cache_mode();
    // The window holds the new row. Where rows are given up, the next of them would take
    // a second copy along, with its whole page.
    if (state.cache && !state.retiring) {
        if (state.cache_grows && (state.end - 1) % kCachePageSlots == 0) state.begin_page();
        state.remember(state.end - 1, record, &texts);
        state.at_hand = state.in_place(state.end - 1) ? state.at_hand + 1 : 0;
    }
}

void TradeLedger::push_back(Trade&& trade) { push_back(static_cast<const Trade&>(trade)); }

void TradeLedger::resize(size_type global_end) {
    state_->check_not_released();
    if (state_->rollback_failure) std::rethrow_exception(state_->rollback_failure);
    state_->check_percent_replacements_finished();
    if (global_end < state_->first)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade ledger: rewind below resident window");
    state_->invalidate_cache();
    if (global_end < size()) {
        state_->flush();
        const auto percent = state_->percent_through(global_end);
        // Which pages are kept goes by the last one. No row in them is good any more.
        const bool other_last_page = global_end == 0
            || (global_end - 1) / kCachePageSlots != state_->last_page();
        if (state_->retiring || (state_->cache_grows && other_last_page))
            state_->release_cache_pages(global_end, size(), state_->first, global_end);
        // Re-cuts may rewind far below the descriptor window. All row bytes
        // are already external; discard the bounded descriptor cache.
        while (state_->count != 0) state_->evict();
        state_->end = state_->resident_first = state_->stored = global_end;
        state_->total_percent = state_->before_resident_percent = percent;
        state_->sync_cache_mode();
        state_->materialized.discard([&](const State::Copy& copy) { return copy.global >= global_end; },
                                     state_->borrowed_charge());
    } else {
        while (size() < global_end) push_back(Trade{});
        state_->invalidate_cache();
    }
}

Trade TradeLedger::const_iterator::operator*() const { return ledger_->read(index_); }
TradeLedger::const_iterator TradeLedger::begin() const { return {this, base()}; }
TradeLedger::const_iterator TradeLedger::end() const { return {this, size()}; }
void TradeLedger::visit(size_type first, size_type end, const Visitor& visitor) const {
    state_->check_not_released();
    if (first > end || end > size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade ledger: invalid visit range");
    for (size_type i = first; i < end; ++i) {
        const auto slot = state_->read_slot(i);
        if (!visitor(i, slot.row)) break;
    }
}

bool TradeLedger::previous(size_type& cursor, Trade& value) const {
    state_->check_not_released();
    if (cursor > size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade ledger: invalid backward cursor");
    if (cursor == 0) return false;
    value = read(cursor - 1);
    --cursor;
    return true;
}

Trade TradeLedger::shown(Trade row) const {
    if (state_->even_at_zero && row.exit_price == 0.0) row.pnl = row.pnl_pct = 0.0;
    return row;
}

Trade TradeLedger::shown_at(size_type global) const { return shown(numeric_at(global)); }

bool TradeLedger::hides_a_profit() const noexcept {
    return state_->even_at_zero && state_->total_percent.zero_closes != 0;
}

const Trade& TradeLedger::materialize(size_type global) const {
    return state_->materialize(global, State::View::Stored,
        [this](size_type i) { return state_->read_slot(i); });
}

const Trade& BacktestEngine::materialize_report_trade(int i) const {
    const int n_closed = static_cast<int>(trades_.size());
    trades_.check_not_released();
    const auto& state = *trades_.state_;
    const auto& row = i < n_closed
        ? state.materialize(static_cast<std::size_t>(i), TradeLedger::State::View::Report,
              [this](std::size_t index) { return detail::TradeSlot(presented_closed_trade(index)); })
        : range_end_trades_.materialize(static_cast<std::size_t>(i - n_closed));
    const auto* pinned = state.published ? state.published->recent(i, row) : nullptr;
    return pinned ? *pinned : row;
}

void TradeLedger::set_text_projection(ProjectText project) {
    state_->project_text = project;
}

const char* TradeLedger::report_text(const BacktestEngine& engine, int index, ReportText field) {
    // Use the host's presentation on the original engine. A pointer to a
    // base member preserves virtual dispatch without a cast of the handle.
    struct Access : BacktestEngine {
        static auto ledger() { return &Access::trades_; }
        static auto present() { return &Access::presented_closed_trade; }
        static auto lots() { return &Access::pyramid_entries_; }
        static auto comment() { return &Access::present_report_entry_comment; }
    };
    const auto& ledger = engine.*Access::ledger();
    const auto i = static_cast<size_type>(index);
    auto& state = *ledger.state_;
    if (i < ledger.size() && state.project_text) {
        state.check(i);
        const auto plan = state.project_text(ledger, i, field);
        const auto& record = state.load(i).record;
        const std::array<State::StringExtent, 4> fields{{
            record.entry_id, record.entry_comment, record.exit_id, record.exit_comment}};
        const auto text = fields.at(static_cast<size_type>(plan.field));
        state.validate_string(text);
        const auto skip = std::min(plan.skip, static_cast<size_type>(text.length));
        const auto length = plan.literal ? size_type{0} : static_cast<size_type>(text.length) - skip;
        const auto prefix = !length && !plan.empty_prefix.empty() ? plan.empty_prefix : plan.prefix;
        if (length > std::numeric_limits<size_type>::max() - prefix.size())
            throw std::length_error("projected trade text");
        char* dest = state.publish(prefix.size() + length);
        if (!prefix.empty()) std::memcpy(dest, prefix.data(), prefix.size());
        for (size_type offset = 0; offset < length;) {
            const auto n = std::min(length - offset, detail::ScratchFile::kCacheBytes);
            state.read_string({text.offset + skip + offset, n}, dest + prefix.size() + offset);
            offset += n;
        }
        return dest;
    }
    Trade row;
    if (i < ledger.size()) {
        // Who asks for one text of a row asks for its others next. The row alone keeps no page.
        if (state.grows()) (void)state.load(i);
        row = (engine.*Access::present())(i);
    } else {
        row = engine.get_report_trade(index);
        const auto& lots = engine.*Access::lots();
        const auto lot = i - ledger.size();
        if (lot < lots.size()) (engine.*Access::comment())(row);
    }
    static constexpr std::string Trade::*fields[] = {
        &Trade::entry_id, &Trade::entry_comment, &Trade::exit_id, &Trade::exit_comment
    };
    const auto slot = static_cast<size_type>(field);
    if (!state.published) state.published = std::make_unique<State::PublishedText>();
    if (const auto* pinned = state.published->pin(i, std::move(row), state.materialized))
        return (pinned->*fields[slot]).c_str();
    const auto& text = row.*fields[slot];
    auto* result = state.publish(text.size());
    std::memcpy(result, text.data(), text.size());
    return result;
}

void TradeLedger::seal(size_type global_end) {
    state_->check_not_released();
    if (state_->rollback_failure) std::rethrow_exception(state_->rollback_failure);
    state_->check_percent_replacements_finished();
    if (global_end < state_->first || global_end > size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade ledger: seal outside resident window");
    if (global_end == state_->first) return;
    state_->flush();
    const auto percent = state_->percent_through(global_end);
    // The consumer has already emitted T and folded all logical identities.
    // Only an explicitly admitted sink run drops its physical history.
    state_->retire(global_end);
    // Publication changes no retained row content: cached entries stay valid,
    // so sealed reads can reuse them without making a closedtrades loop cold.
    // Physical retirement invalidates its cache and refuses erased rows.
    while (state_->count != 0 && state_->resident_first < global_end) state_->evict();
    state_->first = global_end;
    state_->sealed_percent = percent;
    if (state_->resident_first == global_end) state_->before_resident_percent = percent;
}

// Both the live accessor and retained pages expose this native report value.
// A terminal mark describes an open lot. For a settled row the closer's
// stored cause takes precedence over the order family.
int StrategyTrades::classify_report_close_cause(const Trade& value) {
    const auto cause = value.open_at_end ? execution::CloseCause::RangeEnd
        : value.close_cause != execution::CloseCause::Unspecified ? value.close_cause
        : value.exit_from_bracket ? execution::CloseCause::Bracket
                                  : execution::CloseCause::Script;
    return static_cast<int>(cause);
}

// This adapter is deliberately private until P2/R compose the engine's frozen
// report generation. The existing report contract supplies all wire types.
class TradeLedger::Source final : public report::TradeSourceV1 {
    const TradeLedger& ledger_;
    using Index = report::LogicalIndexV1;
    using Row = report::TradeRowV1;
    using Text = report::TradeTextV1;
    void range(Index first, Index count) const {
        ledger_.check_not_released();
        const auto total = size();
        if (first > total || count > total - first)
            throw std::out_of_range("trade source range");
    }
    State::StringExtent text(Index index, Text field) const {
        ledger_.check_not_released();
        // Validate selectors even on an otherwise invalid/empty request.
        if (field != Text::EntryId && field != Text::EntryComment
            && field != Text::ExitId && field != Text::ExitComment)
            throw std::invalid_argument("trade source text selector");
        if (index >= size()) throw std::out_of_range("trade source index");
        ledger_.state_->check(static_cast<size_type>(index));
        const auto row = ledger_.state_->descriptor(static_cast<size_type>(index));
        switch (field) {
        case Text::EntryId: return row.entry_id;
        case Text::EntryComment: return row.entry_comment;
        case Text::ExitId: return row.exit_id;
        case Text::ExitComment: return row.exit_comment;
        }
        throw std::invalid_argument("trade source text selector");
    }
    report::VisitResultV1 visit_rows(Index from, Index count, void* context,
                                     report::TradeVisitorV1 visitor, bool backward) const {
        if (!visitor) throw std::invalid_argument("trade source null visitor");
        range(from, count);
        report::VisitResultV1 result{};
        for (Index step = 0; step < count; ++step) {
            const auto index = backward ? from + count - 1 - step : from + step;
            const Row value = at(index);
            ++result.visited;
            if (!visitor(context, index, value)) return result;
        }
        result.complete = true;
        return result;
    }
public:
    explicit Source(const TradeLedger& ledger) : ledger_(ledger) {}
    Index size() const override { return ledger_.size(); }
    Row at(Index index) const override {
        ledger_.check_not_released();
        if (index >= size()) throw std::out_of_range("trade source index");
        const Trade value = ledger_.shown_at(static_cast<size_type>(index));
        Row row{};
        auto& out = row.value;
        out.entry_time = value.entry_time; out.exit_time = value.exit_time;
        out.entry_price = value.entry_price; out.exit_price = value.exit_price;
        out.pnl = value.pnl; out.pnl_pct = value.pnl_pct;
        out.is_long = value.is_long ? 1 : 0;
        out.max_runup = value.max_runup; out.max_drawdown = value.max_drawdown;
        out.qty = value.qty; out.commission = value.commission;
        out.entry_bar_index = value.entry_bar_index; out.exit_bar_index = value.exit_bar_index;
        out.open_at_end = value.open_at_end ? 1 : 0;
        out.entry_commission = value.entry_commission;
        row.entry_incarnation = value.entry_incarnation;
        row.close_cause = StrategyTrades::classify_report_close_cause(value);
        row.exit_from_bracket = value.exit_from_bracket ? 1u : 0u;
        return row;
    }
    size_type read_page(Index from, Row* out, size_type capacity) const override {
        if (!out && capacity != 0) throw std::invalid_argument("trade source null buffer");
        range(from, 0);
        const auto count = static_cast<size_type>(std::min<Index>(capacity, size() - from));
        for (size_type i = 0; i < count; ++i) out[i] = at(from + i);
        return count;
    }
    report::VisitResultV1 visit(Index from, Index count, void* context,
                                 report::TradeVisitorV1 visitor) const override {
        return visit_rows(from, count, context, visitor, false);
    }
    report::VisitResultV1 visit_backward(Index from, Index count, void* context,
                                          report::TradeVisitorV1 visitor) const override {
        return visit_rows(from, count, context, visitor, true);
    }
    std::uint64_t text_size(Index index, Text field) const override {
        const auto extent = text(index, field);
        ledger_.state_->validate_string(extent);
        return extent.length;
    }
    size_type read_text(Index index, Text field, std::uint64_t offset,
                        char* out, size_type capacity) const override {
        if (!out && capacity != 0) throw std::invalid_argument("trade source null text buffer");
        const auto extent = text(index, field);
        ledger_.state_->validate_string(extent);
        if (offset > extent.length) throw std::out_of_range("trade source text offset");
        const auto count = static_cast<size_type>(
            std::min<std::uint64_t>(capacity, extent.length - offset));
        if (count != 0)
            ledger_.state_->read_string({extent.offset + offset, count}, out);
        return count;
    }
};

std::unique_ptr<report::TradeSourceV1> TradeLedger::retained_trade_source() const {
    if (state_->rollback_failure) std::rethrow_exception(state_->rollback_failure);
    return std::make_unique<Source>(*this);
}

void StrategyTrades::bind_trade_account(order_machine::Account& account,
                                        const order_machine::Machine& book, bool leads,
                                        bool even_at_zero) noexcept {
    trades_.state_->account = &account;
    trades_.state_->book = &book;
    trades_.state_->leads = leads;
    trades_.state_->even_at_zero = even_at_zero;
}

void StrategyTrades::unbind_trade_account(order_machine::Account& account) noexcept {
    auto& run = *trades_.state_;
    if (run.account != &account) return;
    run.account = nullptr;
    run.book = nullptr;
}

const order_machine::Machine* StrategyTrades::trade_book() const noexcept {
    return trades_.state_->book;
}

const order_machine::Account* StrategyTrades::trade_account() const noexcept {
    return trades_.state_->account;
}

order_action::Arithmetic StrategyTrades::arithmetic() const noexcept {
    const auto* account = trades_.state_->account;
    return account ? account->arithmetic() : order_action::Arithmetic::TenDigits;
}

bool StrategyTrades::losses_hold_open_fees() const noexcept {
    return trades_.state_->losses_hold_open_fees();
}

bool StrategyTrades::account_leads() const noexcept {
    return trades_.state_->leads;
}

detail::MarkStep BacktestEngine::mark_step() const {
    const auto& run = *trades_.state_;
    if (run.account && !run.account->marks_on_tick()) return {};
    return {syminfo_.mintick, run.book ? run.book->price_steps().unit : 0};
}

auto BacktestEngine::closing_mark(bool fee_when_paid, double rate) const -> ClosingMark {
    const auto step = mark_step();
    ClosingMark mark;
    mark.average = position_entry_price_;
    mark.signed_units = position_side_ == PositionSide::SHORT ? -position_qty_ : position_qty_;
    mark.point_value = syminfo_.pointvalue;
    mark.rate = rate;
    mark.tick = step.tick;
    mark.unit = step.unit;
    // The parts of reported_equity(). Losses that hold these fees have them in the base.
    mark.base = fee_when_paid ? closed_equity() : current_equity();
    mark.fees = fee_when_paid && !losses_hold_open_fees() ? open_entry_fee_total_ : 0.0;
    mark.held = position_side_ != PositionSide::FLAT;
    return mark;
}

// Every bar in which the program does something asks this once. So all of it stands here in
// one piece, with no call on the usual way.
[[gnu::flatten]] auto BacktestEngine::closing_value() const -> ClosingValue {
    const auto& driver = NativeExecutionConsumer::bound(*this);
    // A flat book has no use for the rate.
    const double rate = position_side_ == PositionSide::FLAT ? 1.0 : active_account_currency_fx();
    return closing_mark(driver.report_entry_fee_when_paid(), rate)
        .at(driver.calculation_price(current_bar_.close));
}

// A script may ask for every lot on every bar. So this stands here in one piece, too.
[[gnu::flatten]] auto BacktestEngine::marked_lot(const PyramidEntry& lot) const -> MarkedLot {
    const auto step = mark_step();
    // A fill reply publishes its own point while the chart retains its close.
    const double mark = step.mark(NativeExecutionConsumer::Unmoved(*this).calculation_price(current_bar_.close));
    // Where a tick is not several price units, a mark up to 2^50 ticks is written already.
    const bool stands = !(step.unit > 0.0 && step.unit < step.tick) && std::abs(mark) < 0x1p50 * step.tick;
    assert(!stands || step.written(mark) == mark);
    const double units = position_side_ == PositionSide::LONG ? lot.qty : -lot.qty;
    const double gross = order_machine::position_profit(
        step.written(lot.price), stands ? mark : step.written(mark), units, syminfo_.pointvalue,
        active_account_currency_fx());
    return {mark, gross - open_entry_commission(lot)};
}

double BacktestEngine::accounting_price(double price) const { return mark_step().written(price); }

bool StrategyTrades::closed_profit_rewritten() const noexcept {
    return trades_.state_->profit_rewritten;
}

void BacktestEngine::record_close_trade(Trade trade) {
    const double result = trade.pnl;
    // The running total bears the entry fees of the lots still open.
    const double outstanding = open_entry_fee_total_;
    auto prefix = trade_list_fold();
    internal::set_close_total(trade, prefix, outstanding, losses_hold_open_fees());
    const bool by_script = trade.exit_from_bracket
        || trade.exit_intent != Trade::ExitIntent::Unspecified;
    // No order of the run closed this row, so its stream action names none.
    append_closed_trade(TradeLedger::numbers_of(trade, outstanding),
                        {trade.entry_id, trade.entry_comment,
                         internal::closed_row_comment(by_script, trade.exit_comment, trade.exit_id),
                         trade.exit_id}, result, {});
    auto& ledger = *trades_.state_;
    if (ledger.account) ledger.account->book_result(result);
    ++ledger.direct_trades;
}

} // inline namespace engine_script_run_v23

}  // namespace pineforge

// How the closed trades of a run are saved: the ledger's state is known here only.
#include "save_trades.hpp"
