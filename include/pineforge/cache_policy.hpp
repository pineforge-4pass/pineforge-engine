#pragma once

#include <pineforge/detail/cache_capacity.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/trade_ledger.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>

namespace pineforge {
inline namespace engine_script_run_v23 { class BacktestEngine; }

// Successful write traffic per batch for independent bounded disk files.
// Run scratch is temporary: its pooled spill has no durability barrier.
// All uint64_t values are supported. This is not a history or RAM limit.
struct ScratchIoPolicy {
    std::uint64_t write_batch_bytes = 65536;
};

namespace detail {
constexpr std::size_t default_order_calculations = 13892;
// Size a finite window in complete 8 KiB frames, including four LP64
// bookkeeping words per frame and a quarter above the peak working set.
constexpr std::size_t default_window_bytes(std::size_t payload) noexcept {
    constexpr std::size_t page = 8192;
    const auto pages = (payload + page - 1) / page;
    return (pages + (pages + 3) / 4) * (page + 32);
}
} // namespace detail

// Independent byte allowances for the two fill indexes and the numeric
// trade output. Separate from CacheDefaults to preserve its public layout.
struct TradeCachePolicy {
    CacheCapacity fill_bar_pages{64 * 1024};
    CacheCapacity opening_pages{64 * 1024};
    // Two openings per calculation, 112-byte numeric trade rows.
    CacheCapacity report_trade_pages{detail::default_window_bytes(detail::default_order_calculations * 2 * 112)};
};

// Physical windows only. In particular these are neither Pine limits nor
// additions to the published layout of CacheDefaults.
struct ScriptCachePolicy {
    std::size_t string_chars = 40960;
    // Counts and resident bytes are provisional; the final default is set from the speed box.
    std::size_t matrix_rows = 100000;
    std::size_t matrix_cells = 100000;
    std::size_t array_elements = 100000;
    std::size_t resident_bytes = 64 * 1024 * 1024;
};

namespace detail {
struct ScriptCacheBudget {
    explicit ScriptCacheBudget(ScriptCachePolicy value,
                               std::shared_ptr<StoreMemory> owner = {}, std::size_t minimum = 0)
        : policy(value), memory(std::move(owner)), pending_store(minimum) {}
    const ScriptCachePolicy policy;
    const std::shared_ptr<StoreMemory> memory;
    std::atomic<std::size_t> pending_store;
    std::atomic<std::size_t> used{0}, peak{0}, charged_peak{0};
    std::atomic_flag updating = ATOMIC_FLAG_INIT;
    std::size_t resident = 0;

    void account() noexcept {
        if (!memory) return;
        while (updating.test_and_set(std::memory_order_acquire)) {}
        // Mandatory pins can consume all remaining space, but their
        // additional live value bytes belong only to charged_peak.
        const auto now = std::min(used.load(std::memory_order_relaxed), policy.resident_bytes);
        if (now > resident) memory->take(Store::script, now - resident, false);
        else memory->give(Store::script, resident - now);
        resident = now;
        updating.clear(std::memory_order_release);
    }

    static void record(std::atomic<std::size_t>& peak, std::size_t value) noexcept {
        auto previous = peak.load(std::memory_order_relaxed);
        while (previous < value &&
               !peak.compare_exchange_weak(previous, value, std::memory_order_relaxed)) {}
    }
};

inline std::shared_ptr<ScriptCacheBudget>& script_cache_slot() {
    static thread_local auto slot = std::make_shared<ScriptCacheBudget>(ScriptCachePolicy{});
    return slot;
}

// Charge before allocating. Copies made for rollback or replacement have
// to fit while the old image is still live. An owner can outlive its scope.
class ScriptCacheCharge {
public:
    ScriptCacheCharge() = default;
    ScriptCacheCharge(const ScriptCacheCharge&) = delete;
    ScriptCacheCharge& operator=(const ScriptCacheCharge&) = delete;
    ScriptCacheCharge(ScriptCacheCharge&& other) noexcept
        : budget_(std::move(other.budget_)), bytes_(std::exchange(other.bytes_, 0)) {}
    ScriptCacheCharge& operator=(ScriptCacheCharge&& other) noexcept {
        if (this != &other) {
            reset();
            budget_ = std::move(other.budget_);
            bytes_ = std::exchange(other.bytes_, 0);
        }
        return *this;
    }
    ~ScriptCacheCharge() { reset(); }

    bool acquire(const std::shared_ptr<ScriptCacheBudget>& budget, std::size_t bytes) {
        auto used = budget->used.load(std::memory_order_relaxed);
        do {
            const auto capacity = budget->policy.resident_bytes
                - budget->pending_store.load(std::memory_order_relaxed);
            if (used > capacity || bytes > capacity - used) return false;
        } while (!budget->used.compare_exchange_weak(used, used + bytes,
                                                     std::memory_order_relaxed));
        ScriptCacheBudget::record(budget->peak, used + bytes);
        ScriptCacheBudget::record(budget->charged_peak, used + bytes);
        budget->account();
        budget_ = budget;
        bytes_ += bytes;
        return true;
    }
    // Mandatory contiguous borrows and one-call workspace estimates cannot
    // be refused. While they exceed the allowance, all optional reads bypass.
    // A reservation already covering the same allocation is not charged twice.
    void pin(const std::shared_ptr<ScriptCacheBudget>& budget, std::size_t bytes) noexcept {
        if (budget_ != budget) reset();
        budget_ = budget;
        if (bytes <= bytes_) {
            budget->used.fetch_sub(bytes_ - bytes, std::memory_order_relaxed);
            budget->account();
            bytes_ = bytes;
            return;
        }
        auto used = budget->used.load(std::memory_order_relaxed);
        std::size_t extra;
        do {
            extra = std::min(bytes - bytes_, std::numeric_limits<std::size_t>::max() - used);
        } while (!budget->used.compare_exchange_weak(used, used + extra,
                                                     std::memory_order_relaxed));
        bytes_ += extra;
        budget->account();
        ScriptCacheBudget::record(budget->charged_peak, used + extra);
    }
    void reset() noexcept {
        if (budget_) {
            budget_->used.fetch_sub(bytes_, std::memory_order_relaxed);
            budget_->account();
        }
        budget_.reset();
        bytes_ = 0;
    }
    std::size_t bytes() const noexcept { return bytes_; }
private:
    std::shared_ptr<ScriptCacheBudget> budget_;
    std::size_t bytes_ = 0;
};
} // namespace detail

// Bind a host's allowances for construction and exports on this thread.
// Nested callbacks restore the previous budget on every exit path.
class ScriptCacheScope {
public:
    explicit ScriptCacheScope(std::shared_ptr<detail::ScriptCacheBudget> budget, std::in_place_t)
        : budget_(std::move(budget)),
          previous_(std::exchange(detail::script_cache_slot(), budget_)) {}
    explicit ScriptCacheScope(ScriptCachePolicy policy)
        : budget_(std::make_shared<detail::ScriptCacheBudget>(policy)),
          previous_(std::exchange(detail::script_cache_slot(), budget_)) {}
    ScriptCacheScope(const ScriptCacheScope&) = delete;
    ScriptCacheScope& operator=(const ScriptCacheScope&) = delete;
    ~ScriptCacheScope() { detail::script_cache_slot() = std::move(previous_); }
    std::size_t resident_bytes() const noexcept { return budget_->used.load(); }
    // Peak at optional admissions, and the inclusive peak including pins
    // and transient workspace estimates, respectively.
    std::size_t peak_bytes() const noexcept { return budget_->peak.load(); }
    std::size_t peak_charged_bytes() const noexcept { return budget_->charged_peak.load(); }
private:
    std::shared_ptr<detail::ScriptCacheBudget> budget_, previous_;
};

// Presence is policy, not a special byte value. Keep the familiar byte
// assignment spelling while recording an explicit finite allowance even
// when it equals the initial AUTO geometry (or is zero).
class LedgerCachePolicy {
public:
    class CapacityBytes {
    public:
        CapacityBytes() = default;
        explicit CapacityBytes(std::size_t bytes) noexcept
            : bytes_(bytes), automatic_(false) {}
        CapacityBytes& operator=(std::size_t bytes) noexcept {
            bytes_ = bytes;
            automatic_ = false;
            return *this;
        }
        operator std::size_t() const noexcept { return bytes_; }
        bool automatic() const noexcept { return automatic_; }
    private:
        std::size_t bytes_ = TradeLedger::cache_capacity_bytes(TradeLedger::kDefaultCacheRows);
        bool automatic_ = true;
    };

    LedgerCachePolicy() = default;
    LedgerCachePolicy(CacheCapacity capacity) noexcept : capacity_bytes(capacity.capacity_bytes) {}
    operator CacheCapacity() const noexcept { return {static_cast<std::size_t>(capacity_bytes)}; }
    bool automatic() const noexcept { return capacity_bytes.automatic(); }

    CapacityBytes capacity_bytes;
};

// Per-owner physical policy, copied at admission and never folded into
// continuation state. Zero bypasses the optional cache. Except for the ledger
// setting below, sub-line allowances also bypass. Allowances include metadata.
// Defaults preserve the old payload line counts and add their exact common
// cache tag/pin/replacement charge. Fixed workspace is accounted separately.
struct CacheDefaults {
    // Transfer and workspace sizes, not limits on the length of a value.
    struct TextWindows {
        static constexpr std::size_t chunk_bytes = 4096;
        static constexpr std::size_t time_work_bytes = 4096;
        static constexpr std::size_t path_bytes = 4096;
        // A longer primary cannot equal any accepted replay path.
        static constexpr std::size_t sink_path_bytes = 64 * 1024 + 1;
        // One full line already fails the raw string check.
        static constexpr std::size_t run_name_bytes = 1024 * 1024;
    };

    static constexpr std::size_t record_window_bytes = 64 * 1024;
    static constexpr std::size_t calendar_text_bytes = 64 * 1024;
    static constexpr std::size_t calendar_context_bytes = 64 * 1024;
    static constexpr std::size_t calendar_argument_bytes = 64 * 1024;
    static constexpr std::size_t calendar_span_limit = 720;
    static CacheCapacity lines(std::size_t page_size, std::size_t count) {
        if (count == 0) return {};
        const auto charged = detail::ReadThroughCache::line_bytes(page_size);
        if (charged == 0 || count > std::numeric_limits<std::size_t>::max() / charged)
            throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                {{"input", "cache_policy"}, {"reason", "value_above_maximum"}},
                "cache policy line geometry is not representable");
        return {charged * count};
    }
    static CacheCapacity platform_command_pages() noexcept;

    // The host ledger setting includes entries and the private page table.
    // It shares the standalone conversion and retains the existing row range.
    static std::size_t ledger_cache_rows(CacheCapacity capacity) {
        const auto rows = TradeLedger::cache_rows_for_capacity(capacity);
        if (capacity.capacity_bytes != 0 && rows == 0)
            throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                {{"input", "cache_policy"}, {"reason", "value_below_minimum"}},
                "ledger cache capacity is below one decoded entry and page pointer");
        if (rows > TradeLedger::kMaxCacheRows)
            throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                {{"input", "cache_policy"}, {"reason", "value_above_maximum"}},
                "ledger cache capacity exceeds the existing row setting range");
        return rows;
    }

    // Omission selects ledger_cache_max_bytes. Assigning CacheCapacity or
    // capacity_bytes selects the existing explicit finite row-policy route.
    LedgerCachePolicy ledger_rows;
    CacheCapacity trade_pages = lines(512, 128);
    CacheCapacity dependency_pages = lines(512, 128);
    CacheCapacity exit_pages = platform_command_pages();
    CacheCapacity book_pages = lines(512, 128);
    CacheCapacity retained_sequence_pages = lines(512, 128);

    CacheCapacity cohort_id_pages = lines(4096, 16);
    CacheCapacity exit_rank_pages = lines(4096, 16);
    CacheCapacity erased_minima_pages = lines(4096, 8);
    CacheCapacity consumed_cycle_pages = lines(4096, 8);

    CacheCapacity position_tail_pages = lines(4096, 64 * 1024 / 4096);
    CacheCapacity successor_root_pages = lines(16, 64);
    CacheCapacity receipt_tail_pages = lines(32, 64);
    CacheCapacity chain_segment_pages = lines(24, 16);
    CacheCapacity equity_curve_pages = lines(24, 64 * 1024 / 24);

    // History keeps its existing semantic lookback. These are cache bytes,
    // never lengths, max_bars_back, bars of input or a number of feed records.
    static constexpr std::size_t ta_page_bytes = 1024 * sizeof(double);
    // Three equal private shares, allowing a 128-page ring to grow while
    // its old half is still live. The run pool is shared by all stores.
    static constexpr std::size_t default_history_owner_bytes =
        detail::default_window_bytes(3 * (128 + 64) * ta_page_bytes);
    static constexpr std::size_t default_history_pool_bytes =
        detail::default_window_bytes((128 + 64 + 128) * ta_page_bytes);
    // Two order streams: journal, ledger and fill indexes per calculation.
    static constexpr std::size_t default_spill_bytes = std::max(
        default_history_pool_bytes, detail::default_window_bytes(detail::default_order_calculations * 2 * 2048));
    static constexpr std::size_t default_history_bytes = default_history_owner_bytes + default_spill_bytes;
    inline static const std::size_t ta_default_pages = CacheCapacity{default_history_bytes}.lines(ta_page_bytes);
    CacheCapacity ta_history_pages{default_history_bytes};
    CacheCapacity feed_calendar_pages{256 * 1024};
    // Run default for tapes installed without an explicit C++ capacity.
    CacheCapacity recorded_series_pages{256 * 1024};
    CacheCapacity projection_exit_pages = lines(512, 128);

    // Inclusive optional ledger hot-cache bytes, including all tags, packed
    // replacement ranks and page pointers. Provisional source default: 64 MiB;
    // not measurement-selected/frozen. Valid [0,SIZE_MAX]; tiny values bypass.
    // Explicit ledger_rows takes precedence, preserving its installed range.
    std::size_t ledger_cache_max_bytes = TradeLedger::kDefaultLedgerCacheMaxBytes;

    // Each allowance is shared by the tables in that part of the book.
    // Zero puts the entire payload on scratch, including the indexes.
    static constexpr std::size_t default_order_bytes = 64 * 1024;
    // Append-only book storage: working legs and ticket indexes, then
    // ranking, cancellation, live/target tables and settlement turns.
    static constexpr std::size_t default_order_pool_bytes =
        detail::default_window_bytes(detail::default_order_calculations * 6144);
    static constexpr std::size_t default_match_pool_bytes =
        detail::default_window_bytes(detail::default_order_calculations * 12288);
    // Independent scratch users, outside the published object layout.
    static constexpr std::size_t admission_cache_bytes = default_order_bytes;
    static constexpr std::size_t capture_payload_bytes = 64 * 1024 * 1024;
    static constexpr std::size_t journal_window_bytes = 512;
    static constexpr std::size_t id_window_bytes = default_order_bytes;
    static constexpr std::size_t accounting_window_bytes = default_order_bytes;
    static constexpr std::size_t resident_id_bytes = 64 * 1024 * 1024;
    static constexpr std::size_t endpoint_slots = 4096;
    static constexpr std::size_t replay_handle_limit = 4096;
    static constexpr std::size_t borrowed_output_bytes = 64 * 1024 * 1024;
    static constexpr std::size_t hash_cache_bytes = default_order_bytes;
    std::size_t order_cache_bytes = default_order_pool_bytes;
    std::size_t name_cache_bytes = default_order_bytes;
    std::size_t match_cache_bytes = default_match_pool_bytes;
    std::size_t output_cache_bytes = default_order_bytes;
    std::size_t lot_cache_bytes = default_order_bytes;

    // Borrowed closed rows, separate from the decoded ledger pages.
    std::size_t materialized_cache_bytes = TradeLedger::kDefaultMaterializedCacheBytes;

    // One allowance for the desk's non-evictable owners, including all
    // outstanding copies. Keep it outside the installed engine layout.
    struct DeskWindows {
        std::size_t desk_owned_bytes = 64 * 1024 * 1024;
    };

    // Like the numeric trade settings, the native portion is stored outside
    // the published CacheDefaults layout. Apply both through the same setter.
    struct NativeWindows {
        std::size_t event_cache_bytes = TradeLedger::kDefaultLedgerCacheMaxBytes;
        std::size_t match_cache_bytes = 64 * 1024;
        std::size_t order_cache_bytes = 64 * 1024;
        std::size_t lot_cache_bytes = 64 * 1024;
        std::size_t subscription_cache_bytes = 64 * 1024;
        std::size_t calendar_cache_bytes = 64 * 1024;
        std::size_t diagnostic_cache_bytes = 64 * 1024;
        std::size_t feed_cache_bytes = 64 * 1024;
        std::size_t event_payload_bytes = 4096;
        std::size_t tick_chunk_bytes = 64 * 1024;
        std::size_t snapshot_window_bytes = 64 * 1024;
        std::size_t output_chunk_bytes = 64 * 1024;
        std::size_t request_window_bytes = 64 * 1024;
        std::size_t feed_window_bytes = 64 * 1024;
        std::size_t site_window_bytes = 64 * 1024;
        std::size_t delivery_window_bytes = 64 * 1024;
        std::size_t caller_window_runs = 1024;
        std::size_t calendar_window_bytes = 64 * 1024;
    };
    void apply_native(BacktestEngine& engine, const NativeWindows& windows) const;

    // Per-run source link windows. As for NativeWindows, keep the settings
    // outside the published CacheDefaults layout and freeze them at begin.
    struct LinkWindows {
        std::size_t note_window_bytes = default_order_bytes;
        // Two eight-slot ticket indexes and up to two accepted definitions.
        std::size_t order_window_bytes = detail::default_window_bytes(detail::default_order_calculations * 2048);
        std::size_t lot_window_bytes = default_order_bytes;
        std::size_t settlement_window_bytes = default_order_bytes;
        std::size_t input_window_bytes = default_order_bytes;
        std::size_t fx_window_bytes = default_order_bytes;
        std::size_t snapshot_window_bytes = default_order_bytes;
        std::size_t roster_window_bytes = default_order_bytes;
        std::size_t intent_window_bytes = default_order_bytes;
        std::size_t partition_cache_bytes = 256 * 1024;
        std::size_t exit_window_bytes = 512;
        std::size_t owner_window_bytes = default_order_bytes;
        std::size_t snapshot_payload_bytes = 1024 * 1024;

        // The owning API may require more than the optional window. Report
        // the entire live charge, including that excess, without clipping it.
        struct RosterBudget {
            explicit RosterBudget(std::size_t window) : window_bytes(window) {}
            const std::size_t window_bytes;
            std::size_t current_bytes = 0;
            std::size_t peak_bytes = 0;

            std::size_t available_bytes() const noexcept {
                return current_bytes < window_bytes ? window_bytes - current_bytes : 0;
            }
            void acquire(std::size_t bytes) noexcept {
                current_bytes += bytes;
                if (current_bytes > peak_bytes) peak_bytes = current_bytes;
            }
            void release(std::size_t bytes) noexcept { current_bytes -= bytes; }
        };
        mutable std::shared_ptr<RosterBudget> roster_usage;
        std::shared_ptr<RosterBudget> roster_budget() const {
            if (!roster_usage || roster_usage->window_bytes != roster_window_bytes)
                roster_usage = std::make_shared<RosterBudget>(roster_window_bytes);
            return roster_usage;
        }
    };
    void apply_link(BacktestEngine& engine, const LinkWindows& windows) const;

    // Native admission must invoke this on its frozen per-run policy copy.
    // No conversion of an omitted LedgerCachePolicy into a finite row cap.
    void apply_ledger_cache(TradeLedger& ledger) const {
        if (ledger_rows.automatic())
            ledger.set_ledger_cache_max_bytes(ledger_cache_max_bytes);
        else
            ledger.set_cache_rows(ledger_cache_rows(ledger_rows));
        ledger.set_materialized_cache_bytes(materialized_cache_bytes);
    }
};

} // namespace pineforge
