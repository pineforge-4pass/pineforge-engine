#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/query_refusal.hpp>
#include <pineforge/source/exit_scratch.hpp>
#include <pineforge/source/pine_policy_support.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>
#include "multi_day_periods.hpp"
#include "../engine_internal.hpp"
#include "../native_feed_period.hpp"
#include "../report_replay.hpp"
#include "../session_grid_policy.hpp"
#include "../timezone.hpp"
#include "../native_execution_consumer.hpp"
#include "../canonical_json.hpp"
#include "../scratch_table_binders.hpp"
#include "pine_account_currency.hpp"
#include "pine_host_reads.hpp"
#include "pine_intent_state.hpp"
#include "pine_quiet_bar.hpp"
#include "pine_value_admit_doors.hpp"
#include "pine_run_failure.hpp"
#include "pine_value_admit_decl.hpp"
#include "pine_value_admit_risk.hpp"
#include "command_scratch_run.hpp"
#include "pine_command_scratch_production.hpp"
#include "exit_scratch_versions_production.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <unistd.h>

namespace pineforge {
using namespace source;

namespace {
constexpr std::string_view kClosePrefix = "__close__";
constexpr std::string_view kCloseExitTextPrefix = "Close entry(s) order ";

bool currency_code_valid(const std::string& code) noexcept;
::pineforge::detail::ScratchStoreConfig command_scratch_config(
        std::size_t page_size, ::pineforge::detail::ScratchKeyOrder order) noexcept {
    return {2, page_size, 1, 1, order,
            ::pineforge::detail::ScratchOpenMode::create_empty};
}

std::size_t command_scratch_page_size() {
    errno = 0;
    const long size = ::sysconf(_SC_PAGESIZE);
    if (size <= 0)
        throw coded<std::system_error>(RunFailureCode::scratch_io_failed, {},
            std::system_error(errno ? errno : EINVAL, std::generic_category(),
                              "command scratch platform page size"));
    return static_cast<std::size_t>(size);
}

struct SourceExitScratchRun {
    // Backings precede their stores/context, so borrowers die first.
    // The native consumer retains this run through source-adapter destruction.
    // Geometry is fixed independently of the bar and order populations.
    const std::size_t page_size = command_scratch_page_size();
    std::unique_ptr<::pineforge::detail::ScratchBacking> exit_backing;
    ::pineforge::detail::CommandScratchStore exit{
        command_scratch_config(page_size, source::detail::exit_scratch_key_order()),
        exit_backing.get()};
    source::detail::ExitScratchContext exit_context{exit, {}};
    source::detail::ExitScratchVersionsProduction exit_versions{exit};

    explicit SourceExitScratchRun(CacheCapacity capacity)
        : exit_backing(source::detail::make_command_scratch_backing(page_size, capacity)) {
        if (exit.status() != ::pineforge::detail::ScratchStatus::ok) {
            if (exit.status() == ::pineforge::detail::ScratchStatus::io_error) // the store carries a refused workspace allocation
                ::pineforge::detail::rethrow_carried_scratch_failure(exit.carried_failure() ? exit.carried_failure() : exit_backing->carried_failure());
            const auto code = exit.status() == ::pineforge::detail::ScratchStatus::io_error
                ? RunFailureCode::scratch_io_failed
                : RunFailureCode::engine_invariant;
            throw coded<std::logic_error>(code, {},
                "run command scratch store failed to open");
        }
        // This head exposes owning NativeOpenLot rows and snapshot readers,
        // rather than the reference tree's NativeOpenLotView visitor API.
        exit_context.versions = &exit_versions;
        exit_context.lots = [](const NativeStrategyHost& host, double mark, void* context,
                               bool (*visit)(void*, const NativeOpenLot&)) {
            for (const auto& lot : host.native_open_lots(mark))
                if (!visit(context, lot)) return ::pineforge::detail::ScratchStatus::cancelled;
            return ::pineforge::detail::ScratchStatus::ok;
        };
        exit_context.working = [](const NativeStrategyHost& host, void* context,
                                  bool (*visit)(void*, const NativeWorkingRequest&)) {
            for (const auto& request : host.native_working_requests())
                if (!visit(context, request)) return ::pineforge::detail::ScratchStatus::cancelled;
            return ::pineforge::detail::ScratchStatus::ok;
        };
    }
};

using TradeScratchKey = std::array<std::uint64_t, 4>;
using TradeScratchHeader = std::array<std::uint64_t, 23>;
enum : std::uint64_t {
    scratch_incarnation, scratch_row, scratch_sort, scratch_permutation
};

::pineforge::detail::ScratchBytes scratch_bytes(const void* data, std::size_t size) noexcept {
    return {static_cast<const std::byte*>(data), size};
}

::pineforge::detail::ScratchBuffer scratch_buffer(void* data, std::size_t size) noexcept {
    return {static_cast<std::byte*>(data), size};
}

::pineforge::detail::ScratchStatus compare_trade_scratch(
        void*, const ::pineforge::detail::ScratchByteSource& a, const ::pineforge::detail::ScratchByteSource& b,
        int& order) noexcept {
    TradeScratchKey ka{}, kb{};
    if (a.size() != sizeof ka || b.size() != sizeof kb)
        return ::pineforge::detail::ScratchStatus::programming_error;
    auto status = a.read(0, scratch_buffer(ka.data(), sizeof ka));
    if (status != ::pineforge::detail::ScratchStatus::ok) return status;
    status = b.read(0, scratch_buffer(kb.data(), sizeof kb));
    if (status != ::pineforge::detail::ScratchStatus::ok) return status;
    order = ka < kb ? -1 : kb < ka ? 1 : 0;
    return ::pineforge::detail::ScratchStatus::ok;
}

void require_trade_scratch(::pineforge::detail::ScratchStatus status,
                           const ::pineforge::detail::ScratchReadback& store) {
    if (status == ::pineforge::detail::ScratchStatus::ok) return;
    if (status == ::pineforge::detail::ScratchStatus::io_error)
        ::pineforge::detail::rethrow_carried_scratch_failure(store.carried_failure());
    const auto code = status == ::pineforge::detail::ScratchStatus::io_error
        ? RunFailureCode::scratch_io_failed
        : RunFailureCode::engine_invariant;
    throw coded<std::logic_error>(code, {},
        "trade scratch contract operation failed");
}

// These records are temporary, including on success. Rollback restores the
// empty store and its handle counter; no scratch state survives a callback.
class TradeScratchTransaction {
public:
    explicit TradeScratchTransaction(::pineforge::detail::CommandScratchStore& store) : store_(store) {
        require_trade_scratch(store_.begin(), store_);
    }
    ~TradeScratchTransaction() {
        if (store_.transaction_active()) (void)store_.rollback();
    }
    void finish() { require_trade_scratch(store_.rollback(), store_); }
private:
    ::pineforge::detail::CommandScratchStore& store_;
};

::pineforge::detail::ScratchHandle scratch_seek(const ::pineforge::detail::CommandScratchStore& store,
                                  const TradeScratchKey& key) {
    ::pineforge::detail::ScratchSpanSource probe(scratch_bytes(key.data(), sizeof key));
    ::pineforge::detail::ScratchHandle handle = ::pineforge::detail::scratch_no_handle;
    const auto status = store.lower_bound(probe, handle);
    if (status != ::pineforge::detail::ScratchStatus::end) require_trade_scratch(status, store);
    return handle;
}

TradeScratchKey scratch_key(const ::pineforge::detail::ScratchReadback& store,
                           ::pineforge::detail::ScratchHandle handle) {
    TradeScratchKey key{};
    require_trade_scratch(store.read(handle, ::pineforge::detail::ScratchField::key, 0,
                                     scratch_buffer(key.data(), sizeof key)), store);
    return key;
}

::pineforge::detail::ScratchHandle scratch_find(const ::pineforge::detail::CommandScratchStore& store,
                                  const TradeScratchKey& key) {
    const auto handle = scratch_seek(store, key);
    return handle != ::pineforge::detail::scratch_no_handle && scratch_key(store, handle) == key
        ? handle : ::pineforge::detail::scratch_no_handle;
}

void scratch_put(::pineforge::detail::CommandScratchStore& store, const TradeScratchKey& key,
                 const ::pineforge::detail::ScratchByteSource& value) {
    ::pineforge::detail::ScratchSpanSource source(scratch_bytes(key.data(), sizeof key));
    ::pineforge::detail::ScratchHandle handle = ::pineforge::detail::scratch_no_handle;
    require_trade_scratch(store.put(source, value, handle), store);
}

void scratch_put(::pineforge::detail::CommandScratchStore& store, const TradeScratchKey& key,
                 ::pineforge::detail::ScratchBytes value = {}) {
    ::pineforge::detail::ScratchSpanSource source(value);
    scratch_put(store, key, source);
}

template<class Visit>
void scratch_walk(const ::pineforge::detail::CommandScratchStore& store, std::uint64_t kind, Visit&& visit) {
    auto handle = scratch_seek(store, {kind, 0, 0, 0});
    while (handle != ::pineforge::detail::scratch_no_handle) {
        const auto key = scratch_key(store, handle);
        if (key[0] != kind) break;
        visit(handle, key);
        ::pineforge::detail::ScratchHandle next = ::pineforge::detail::scratch_no_handle;
        const auto status = store.next(handle, next);
        if (status != ::pineforge::detail::ScratchStatus::end) require_trade_scratch(status, store);
        handle = next;
    }
}

template<class T>
std::uint64_t scratch_word(const T& value) noexcept {
    static_assert(sizeof(T) <= sizeof(std::uint64_t), "trade scratch scalar");
    std::uint64_t word = 0;
    std::memcpy(&word, &value, sizeof value);
    return word;
}

template<class T>
void scratch_scalar(std::uint64_t word, T& value) noexcept {
    static_assert(sizeof(T) <= sizeof word, "trade scratch scalar");
    std::memcpy(&value, &word, sizeof value);
}

TradeScratchHeader scratch_trade_header(const Trade& row, std::size_t source,
                                       std::uint8_t phase) noexcept {
    return {source, phase, scratch_word(row.entry_time), scratch_word(row.exit_time),
            scratch_word(row.entry_price), scratch_word(row.exit_price), scratch_word(row.qty),
            scratch_word(row.pnl), scratch_word(row.pnl_pct), scratch_word(row.is_long),
            scratch_word(row.entry_bar_index), scratch_word(row.exit_bar_index),
            scratch_word(row.exit_from_bracket), scratch_word(row.max_runup),
            scratch_word(row.max_drawdown), scratch_word(row.commission),
            row.entry_incarnation, scratch_word(row.open_at_end), scratch_word(row.close_cause),
            row.entry_id.size(), row.entry_comment.size(), row.exit_comment.size(),
            row.exit_id.size()};
}

void scratch_trade_scalars(const TradeScratchHeader& header, Trade& row) noexcept {
    scratch_scalar(header[2], row.entry_time);
    scratch_scalar(header[3], row.exit_time);
    scratch_scalar(header[4], row.entry_price);
    scratch_scalar(header[5], row.exit_price);
    scratch_scalar(header[6], row.qty);
    scratch_scalar(header[7], row.pnl);
    scratch_scalar(header[8], row.pnl_pct);
    scratch_scalar(header[9], row.is_long);
    scratch_scalar(header[10], row.entry_bar_index);
    scratch_scalar(header[11], row.exit_bar_index);
    scratch_scalar(header[12], row.exit_from_bracket);
    scratch_scalar(header[13], row.max_runup);
    scratch_scalar(header[14], row.max_drawdown);
    scratch_scalar(header[15], row.commission);
    row.entry_incarnation = header[16];
    scratch_scalar(header[17], row.open_at_end);
    scratch_scalar(header[18], row.close_cause);
}

// Scalar amendments plus text borrowed from one ledger value. put streams
// all five spans without retaining the replacement population in RAM.
class TradeScratchSource final : public ::pineforge::detail::ScratchByteSource {
public:
    TradeScratchSource(TradeScratchHeader header, const Trade& text) noexcept
        : header_(header), parts_{scratch_bytes(header_.data(), sizeof header_),
            scratch_bytes(text.entry_id.data(), text.entry_id.size()),
            scratch_bytes(text.entry_comment.data(), text.entry_comment.size()),
            scratch_bytes(text.exit_comment.data(), text.exit_comment.size()),
            scratch_bytes(text.exit_id.data(), text.exit_id.size())} {}
    std::uint64_t size() const noexcept override {
        std::uint64_t result = 0;
        for (const auto part : parts_) result += part.size;
        return result;
    }
    ::pineforge::detail::ScratchStatus read(std::uint64_t offset,
                              ::pineforge::detail::ScratchBuffer destination) const noexcept override {
        if (offset > size() || destination.size > size() - offset
            || (destination.size && !destination.data))
            return ::pineforge::detail::ScratchStatus::programming_error;
        if (!destination.size) return ::pineforge::detail::ScratchStatus::ok;
        for (const auto part : parts_) {
            if (offset >= part.size) { offset -= part.size; continue; }
            const auto count = std::min(destination.size,
                                        part.size - static_cast<std::size_t>(offset));
            if (count) std::memcpy(destination.data, part.data + offset, count);
            destination.data += count;
            destination.size -= count;
            offset = 0;
            if (!destination.size) break;
        }
        return ::pineforge::detail::ScratchStatus::ok;
    }
private:
    const TradeScratchHeader header_;
    const std::array<::pineforge::detail::ScratchBytes, 5> parts_;
};

TradeScratchHeader scratch_read_trade(const ::pineforge::detail::ScratchReadback& store,
                                     ::pineforge::detail::ScratchHandle handle) {
    TradeScratchHeader header{};
    require_trade_scratch(store.read(handle, ::pineforge::detail::ScratchField::value, 0,
                                     scratch_buffer(header.data(), sizeof header)), store);
    return header;
}

void scratch_trade_text(const ::pineforge::detail::ScratchReadback& store, ::pineforge::detail::ScratchHandle handle,
                        const TradeScratchHeader& header, Trade& row) {
    const std::array<std::string*, 4> text{
        &row.entry_id, &row.entry_comment, &row.exit_comment, &row.exit_id};
    std::uint64_t offset = sizeof header;
    for (std::size_t index = 0; index < text.size(); ++index) {
        text[index]->resize(static_cast<std::size_t>(header[19 + index]));
        require_trade_scratch(store.read(handle, ::pineforge::detail::ScratchField::value, offset,
            scratch_buffer(text[index]->data(), text[index]->size())), store);
        offset += text[index]->size();
    }
}

[[noreturn]] void reject_begin_bar(int index, const char* field, const char* detail,
                                   const char* reason) {
    throw coded<std::invalid_argument>(
        RunFailureCode::chart_bars_rejected,
        {{"index", index}, {"field", field}, {"reason", reason}},
        "bar[" + std::to_string(index) + "]." + field + (detail ? detail : ""));
}

// Validate the borrowed public begin array before the source provider stages
// syminfo, inputs, adapter state, or a native run spec.  This mirrors the
// legacy chart/stream shape checks and deliberately does not impose native
// calendar or slot-label policy; those remain the generic preflight's job.
void validate_source_begin_bars(const NativeBeginArgs& args) {
    if (args.n < 0) {
        throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                           "bar count must be non-negative");
    }
    if (args.n > 0 && args.bars == nullptr) {
        throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                           "bars must be non-null for a nonempty array");
    }
    for (int i = 0; i < args.n; ++i) {
        const Bar& bar = args.bars[i];
        if (!std::isfinite(bar.open)) reject_begin_bar(i, "open", " must be finite", "not_finite");
        if (!std::isfinite(bar.high)) reject_begin_bar(i, "high", " must be finite", "not_finite");
        if (!std::isfinite(bar.low)) reject_begin_bar(i, "low", " must be finite", "not_finite");
        if (!std::isfinite(bar.close)) reject_begin_bar(i, "close", " must be finite", "not_finite");
        if (args.is_stream) {
            if (bar.timestamp < 0)
                reject_begin_bar(i, "timestamp", " must be non-negative", "negative");
            if (bar.open < 0.0) reject_begin_bar(i, "open", " must be non-negative", "negative");
            if (bar.high < 0.0) reject_begin_bar(i, "high", " must be non-negative", "negative");
            if (bar.low < 0.0) reject_begin_bar(i, "low", " must be non-negative", "negative");
            if (bar.close < 0.0) reject_begin_bar(i, "close", " must be non-negative", "negative");
            if (!std::isfinite(bar.volume) || bar.volume < 0.0)
                reject_begin_bar(i, "volume", " must be non-negative finite", "volume_invalid");
        } else if (!std::isnan(bar.volume)
                   && (!std::isfinite(bar.volume) || bar.volume < 0.0)) {
            reject_begin_bar(i, "volume", " must be non-negative finite or NaN (unavailable)",
                             "volume_invalid");
        }
        if (bar.low > std::min(bar.open, bar.close))
            reject_begin_bar(i, "low", " must not exceed open or close", "low_above_body");
        if (bar.high < std::max(bar.open, bar.close))
            reject_begin_bar(i, "high", " must not be below open or close", "high_below_body");
        if (i > 0) {
            const std::int64_t previous = args.bars[i - 1].timestamp;
            if (bar.timestamp <= previous)
                reject_begin_bar(i, "timestamp", " must be strictly increasing", "not_increasing");
            if (previous < 0
                && bar.timestamp > std::numeric_limits<std::int64_t>::max() + previous) {
                reject_begin_bar(i, "timestamp", " delta exceeds int64 range", "delta_overflow");
            }
        }
    }
    if (args.is_stream && args.n > 0
        && (!std::isfinite(args.bars[args.n - 1].close)
            || args.bars[args.n - 1].close <= 0.0)) {
        throw coded<std::invalid_argument>(RunFailureCode::stream_input_rejected, {},
                                           "stream warmup final close must be finite and positive");
    }
}

// AR-R4: each installed feed lent to a projected spec. The lent entry holds
// the bars, closes and column values; the store keeps the instrument, tf and
// column names. Every allocation happens before the first byte moves, and the
// moves are swaps, so a throw leaves the store whole.
std::vector<NativeInstrumentFeed> lend_feed_bytes(std::vector<NativeInstrumentFeed>& store) {
    std::vector<NativeInstrumentFeed> lent(store.size());
    for (std::size_t i = 0; i < store.size(); ++i) {
        lent[i].instrument = store[i].instrument;
        lent[i].tf = store[i].tf;
        lent[i].columns.resize(store[i].columns.size());
        for (std::size_t c = 0; c < store[i].columns.size(); ++c)
            lent[i].columns[c].name = store[i].columns[c].name;
    }
    for (std::size_t i = 0; i < store.size(); ++i) {
        lent[i].bars.swap(store[i].bars);
        lent[i].close_ms.swap(store[i].close_ms);
        for (std::size_t c = 0; c < store[i].columns.size(); ++c)
            lent[i].columns[c].values.swap(store[i].columns[c].values);
    }
    return lent;
}

// The bytes of a configure that did not apply go back where they came from.
void return_feed_bytes(std::vector<NativeInstrumentFeed>& store,
                       std::vector<NativeInstrumentFeed>& lent) noexcept {
    for (std::size_t i = 0; i < store.size() && i < lent.size(); ++i) {
        store[i].bars.swap(lent[i].bars);
        store[i].close_ms.swap(lent[i].close_ms);
        for (std::size_t c = 0; c < store[i].columns.size() && c < lent[i].columns.size(); ++c)
            store[i].columns[c].values.swap(lent[i].columns[c].values);
    }
}

// A legacy setter the generated strategy latched (a request's input or
// override it could not take) surfaces at the run's begin: the same type and
// text, coded setting_rejected unless it already carries a code.
[[noreturn]] void rethrow_latched_setting(const checked_settings::LatchedSettingsFailure& error) {
    if (dynamic_cast<const RunFailureInfo*>(&error) != nullptr) throw;
    throw coded<checked_settings::LatchedSettingsFailure>(RunFailureCode::setting_rejected, {},
                                                          error.what());
}

}  // namespace

::pineforge::detail::ScratchKeyOrder source::PineStrategyHost::trade_scratch_order() noexcept {
    return {0x5830365830370001ULL, nullptr, compare_trade_scratch};
}

void source::PineStrategyHost::set_trade_scratch(::pineforge::detail::CommandScratchStore& store) {
    require_trade_scratch(store.status(), store);
    if (store.transaction_active() || store.record_count() != 0
        || (trade_scratch_ && trade_scratch_->transaction_active()))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "trade scratch must be exclusively owned and empty");
    trade_scratch_ = &store;
}

::pineforge::detail::CommandScratchStore& source::PineStrategyHost::trade_scratch() {
    if (!trade_scratch_)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "run owner did not provision trade scratch");
    return *trade_scratch_;
}

source::PineStrategyHost::PineStrategyHost(compat::pine::CapAttachment cap)
    : NativeStrategyHost(),
      adapter_(*this, cap),
      _src_series_active_(scheduler_.language()._src_series_active_),
      _src_open_(scheduler_.language()._src_open_),
      _src_high_(scheduler_.language()._src_high_),
      _src_low_(scheduler_.language()._src_low_),
      _src_close_(scheduler_.language()._src_close_),
      _src_volume_(scheduler_.language()._src_volume_),
      _src_hl2_(scheduler_.language()._src_hl2_),
      _src_hlc3_(scheduler_.language()._src_hlc3_),
      _src_ohlc4_(scheduler_.language()._src_ohlc4_),
      _src_hlcc4_(scheduler_.language()._src_hlcc4_),
      is_last_tick_(scheduler_.language().is_last_tick_) {
    // ab9714be LegacyCompatibilityConsumer::refuse was a no-op on this handle.
    host_mutation_guard_inert_ = true;
    NativeExecutionConsumer::bound(*this).set_host_cleanup(
        this, [](void* owner) noexcept {
            static_cast<PineStrategyHost*>(owner)->scheduler_.release_batch_input();
        }, [](void* owner) noexcept {
            static_cast<PineStrategyHost*>(owner)->adapter_.release_run_results();
        });
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // A fresh host folds its empty feed as one cleared at a run's end does.
    refresh_aux_security_digest();
#endif
}

std::uint64_t source::PineStrategyHost::broker_state_hash_projection() const {
    // Fold current source/generic state with the last script-point
    // continuation. Recording only controls whether the per-bar array is
    // retained; the continuation snapshot keeps the scalar independent of
    // that switch and of NativeCompleted teardown.
    if (last_script_continuation_valid_) {
        return broker_state_hash_from_execution_hash(last_script_continuation_hash_);
    }
    const std::uint64_t execution = execution_consumer().continuation_hash();
    // The fold cannot throw: a read of the spilled book that failed inside it
    // was carried by the core and is thrown here, never folded as a hash it
    // cut short.
    as_native_consumer(execution_consumer()).request_core().rethrow_book_read_failure();
    return broker_state_hash_from_execution_hash(execution);
}

std::optional<double> source::PineStrategyHost::native_liquidation_price() const {
    if constexpr (order_machine_decides) return link_.liquidation_price();
    return NativeStrategyHost::native_liquidation_price();
}

double source::PineStrategyHost::margin_liquidation_price() const {
    // TradingView rounds away from the position: down for a long, up for a short.
    const std::optional<double> level = native_liquidation_price();
    if (!level) return na<double>();
    double liquidation = *level;
    if (syminfo_mintick_ > 0.0) {
        liquidation = position_side_ == PositionSide::SHORT
            ? std::ceil(liquidation / syminfo_mintick_) * syminfo_mintick_
            : std::floor(liquidation / syminfo_mintick_) * syminfo_mintick_;
    }
    return liquidation;
}

PineStrategyConfig source::PineStrategyHost::apply_overrides(
        PineStrategyConfig config, const StrategyOverrides& overrides) {
    if (std::isinf(overrides.default_qty_value)) {
        throw coded<std::invalid_argument>(
            RunFailureCode::setting_rejected,
            {{"entrypoint", "strategy_set_override"},
             {"reason", "number_out_of_finite_range"}},
            "default_qty_value: number out of finite range");
    }
    if (!std::isnan(overrides.initial_capital)) config.initial_capital = overrides.initial_capital;
    if (!std::isnan(overrides.commission_value)) config.commission_value = overrides.commission_value;
    if (!std::isnan(overrides.default_qty_value)) config.default_qty_value = overrides.default_qty_value;
    if (overrides.pyramiding >= 0) config.pyramiding = overrides.pyramiding;
    if (overrides.slippage >= 0) config.slippage = overrides.slippage;
    if (overrides.commission_type >= 0) config.commission_type = overrides.commission_type;
    if (overrides.default_qty_type >= 0) config.default_qty_type = overrides.default_qty_type;
    if (overrides.process_orders_on_close >= 0)
        config.process_orders_on_close = overrides.process_orders_on_close != 0;
    if (overrides.calc_on_order_fills >= 0)
        config.calc_on_order_fills = overrides.calc_on_order_fills != 0;
    if (overrides.close_entries_rule >= 0)
        config.close_entries_rule_any = overrides.close_entries_rule != 0;
    return config;
}

StagedConfiguration source::PineStrategyHost::staged_configuration() const {
    StagedConfiguration staged;
    staged.syminfo = syminfo_;
    staged.syminfo.mintick = syminfo_mintick_;
    staged.inputs = inputs_;
    staged.chart_timezone = chart_timezone_;
    if (!account_fx_identity_) {
        staged.account_fx = account_currency_fx_;
        staged.account_fx_effective_from_ms = account_currency_fx_timestamps_;
        staged.account_fx_per_quote = account_currency_fx_rates_;
    }
    if (std::isfinite(qty_step_) && qty_step_ > 0.0) staged.quantity_grid = qty_step_;
    staged.instrument_feeds.reserve(symbol_feeds_.size());
    for (std::size_t i = 0; i < symbol_feeds_.size(); ++i) {
        const NativeInstrumentFeed& feed = installed_symbol_feed(i);
        const auto views = NativeExecutionConsumer::bound(*this).bar_views();
        const auto* slot = views.instrument_feed_count == 0
            ? nullptr : views.instrument_feeds[i];
        const auto data = native_instrument_feed_view(feed, slot);
        const std::size_t count = i < symbol_feed_views_.size() && symbol_feed_views_[i].present
            ? symbol_feed_views_[i].size : data.bars.size;
        staged.instrument_feeds.push_back(
            {feed.instrument, feed.tf, count, feed.columns.size()});
    }
    return staged;
}

void source::PineStrategyHost::prepare_native_begin(const NativeBeginArgs& args) {
    // Consume an idle abort even on refusal; validate before changing provider state.
    abort_requested_.store(false, std::memory_order_relaxed);
    validate_source_begin_bars(args);
    // Admission refuses reentry; preserve the outer call's source state.
    if (native_state().kind == NativeLifecycleKind::Running) return;
    // The caller's own timestamped series, before anything below reads it.
    restore_caller_fx_series();
    if (args.syminfo) {
        syminfo_ = *args.syminfo;
        syminfo_mintick_ = syminfo_.mintick;
        if (std::isfinite(syminfo_.qty_step) && syminfo_.qty_step > 0.0)
            qty_step_ = syminfo_.qty_step;
    }
    if (!syminfo_.tick_table.empty()) {
        // The tick the run begins with is the first bar's band when the bars
        // are known here, else the finest tick: never the last run's.
        const double begin_tick = args.bars != nullptr && args.n > 0
            ? syminfo_.tick_table.tick_at(tick_band_reference_price(args.bars[0]))
            : syminfo_.tick_table.finest_tick();
        syminfo_.mintick = begin_tick;
        syminfo_mintick_ = begin_tick;
    }
    if (args.inputs) inputs_ = *args.inputs;
    if (args.is_stream && native_security_feed_enabled()) {
        throw coded<std::runtime_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "stream_native_security_feed"}},
            "native request.security feed supports historical runs only");
    }
    // Other symbols' feeds and recorded series have no realtime ingress either.
    if (args.is_stream && (!symbol_feeds_.empty() || !recorded_series_.empty())) {
        throw coded<std::runtime_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "stream_symbol_feeds"}},
            "request.security symbol feeds and recorded request series support historical "
            "runs only");
    }

    if (!(args.n < 2 && !args.is_stream)) {
        std::string effective_input = args.input_tf;
        if (effective_input.empty() && args.n >= 2 && args.bars != nullptr)
            effective_input = detect_timeframe(args.bars, args.n);
        const std::string effective_script = args.script_tf.empty()
            ? effective_input : args.script_tf;
        try {
            if (!effective_input.empty() && !effective_script.empty()
                && tf_ratio(effective_input, effective_script) == -2) {
                throw coded<std::runtime_error>(
                    RunFailureCode::run_options_rejected,
                    {{"option", "script_timeframe"}, {"script_tf", effective_script},
                     {"input_tf", effective_input}},
                    "script timeframe must be coarser than or equal to input timeframe: requested script_tf "
                    + effective_script + " from input timeframe " + effective_input);
            }
        } catch (const std::runtime_error&) {
            throw;
        } catch (...) {
            // The native specification validator owns malformed literals.
        }
    }

    PineStrategyConfig effective = config_;
    if (source_configuration_.history_tick_fallback) {
        effective.calc_on_every_history_tick = true;
        effective.process_orders_on_close = source_configuration_.declared_close_processing;
        effective.calc_on_order_fills = source_configuration_.declared_fill_recalculation;
        effective = apply_overrides(effective, override_);
    }
    if (args.is_stream && effective.calc_on_every_history_tick)
        throw coded<std::runtime_error>(RunFailureCode::run_mode_unsupported,
            {{"feature", "calc_on_every_history_tick"}},
            "close-only stream cannot honour compiled declaration: calc_on_every_history_tick");
    if (args.is_stream && effective.calc_on_order_fills) {
        throw coded<std::runtime_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "stream_calc_on_order_fills"}},
            "native stream requires close-only calculation; calc_on_order_fills is unsupported");
    }
    if (args.is_stream && historical_tail_enabled()) {
        throw coded<std::runtime_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "stream_probe_overrides"}},
            "native stream cannot use historical probe/tail overrides");
    }
    if (args.overrides_opaque) {
        const auto* overrides = static_cast<const StrategyOverrides*>(args.overrides_opaque);
        effective = apply_overrides(effective, *overrides);
    }
    account_fx_identity_ = (account_currency_fx_ != 1.0 || !account_currency_fx_rates_.empty())
        && currency_code_valid(syminfo_.currency)
        && detail::compiled_account_uses_quote(*this, syminfo_.currency);
    const StagedConfiguration staged = staged_configuration();
    const bool fallback = adapter_.history_tick_falls_back(effective, staged, args, this);
    if (fallback) effective.calc_on_every_history_tick = false;
    if (!effective.calc_on_every_history_tick && !staged.account_fx_effective_from_ms.empty()
        && effective.calc_on_order_fills)
        throw coded<std::logic_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "fx_series_calc_on_order_fills"}},
            "timestamped account-currency FX does not support calc_on_order_fills");
    // A magnified run converts with a timestamped series too. Each chart bar
    // has one factor, the rate in force at its open, whichever intrabar a fill
    // or a margin check falls in (stage_chart_bar_fx_series, at the end).

    adapter_.reset_for_run();
    lot_excursion_fx_ = std::numeric_limits<double>::quiet_NaN();
    adapter_.set_cache_policy_for_run(cache_policy_for_run());
    for (auto& tape : recorded_series_)
        tape.second.rows.set_capacity_bytes(tape.second.cache_capacity_override.value_or(
            cache_policy_for_run().recorded_series_pages.capacity_bytes));
    const auto& scratch = scratch_tables_for_run();
    ::pineforge::detail::bind_tree_scratch_tables(adapter_, scratch);
    ::pineforge::detail::bind_id_pair_scratch_tables(adapter_, scratch);
    auto command_scratch = std::make_shared<SourceExitScratchRun>(cache_policy_for_run().exit_pages);
    auto& consumer = NativeExecutionConsumer::bound(*this);
    using ScratchBinding = NativeExecutionConsumer::CommandScratchBinding;
    // Reserve placement evidence by incarnation once for the disclosed batch:
    // two legs per bar, including re-issued brackets' historical projections.
    if (args.n > 0 && static_cast<std::size_t>(args.n)
        <= adapter_.placement_.max_size() / 2U) {
        adapter_.placement_.reserve(static_cast<std::size_t>(args.n) * 2U);
    }
    adapter_.set_configuration(effective);
    adapter_.set_staged_configuration(staged);
    adapter_.set_begin_mode(args.is_stream, args.bar_magnifier);
    adapter_.set_margin_call_enabled(margin_call_enabled_);
    scheduler_.capture_begin(args);
    scheduler_.set_source_series_active(effective.src_series_active);
    const NativePathOrder path_order = path_order_mode_ == 1
        ? NativePathOrder::HighFirst
        : (path_order_mode_ == 2 ? NativePathOrder::LowFirst
                                 : NativePathOrder::Auto);
    // The installed feeds' bytes move into the projected spec (project()
    // moves them in, and back out if it throws), which the kernel keeps as its
    // own when it applies it: one copy, read through installed_symbol_feed()
    // while it is lent (AR-R4). A refusal, or an exception, hands them back.
    // Nothing of this host or of the script runs inside configure.
    restore_symbol_feeds();
    std::vector<NativeInstrumentFeed> lent = lend_feed_bytes(symbol_feeds_);
    NativeRunSpec spec = [&] {
        try {
            const bool has_borrowed_feed = std::any_of(
                symbol_feed_views_.begin(), symbol_feed_views_.end(),
                [](const BorrowedFeedSlot& slot) { return slot.present; });
            if (has_borrowed_feed) {
                stage_symbol_feed_views();
            } else {
                NativeExecutionConsumer::bound(*this).stage_instrument_feed_views(nullptr, 0);
            }
            return adapter_.project(effective, staged, args, path_order, &lent);
        } catch (...) {
            return_feed_bytes(symbol_feeds_, lent);
            throw;
        }
    }();
    // Whether the magnifier walks lower-timeframe bars at their own instants
    // (a synthesized path walks its chart bar at the bar's own open).
    const bool lower_intrabar_path = args.bar_magnifier && spec.intrabar.lower() != nullptr;
    const bool failed_before = native_state().kind == NativeLifecycleKind::Failed;
    NativeSetupResult setup;
    try {
        // project() establishes the actual run identity and installs a
        // standalone store. Replace it with the host's service afterwards,
        // before configure or any run/bar callback can read the adapter.
        // Keeping this in the feed-return guard also covers binding failure.
        command_scratch->exit_context.run = spec.identity;
        adapter_.bind_exit_scratch(command_scratch->exit_context);
        consumer.retain_command_scratch_owner(ScratchBinding::Exit, command_scratch);
        setup = NativeExecutionConsumer::bound(*this).configure(*this, std::move(spec));
    } catch (...) {
        return_feed_bytes(symbol_feeds_, spec.instrument_feeds);
        throw;
    }
    if (setup.status == NativeSetupStatus::Applied) {
        symbol_feeds_lent_ = !symbol_feeds_.empty();
    } else {
        return_feed_bytes(symbol_feeds_, spec.instrument_feeds);
    }
    if (setup.status != NativeSetupStatus::Applied) {
        // configure() recorded the cause (its own text and code): the refusal
        // below keeps its text and carries that code.
        RunFailureValue cause = run_failure_value_of(*this);
        if (cause.code == RunFailureCode::none)
            cause = RunFailureValue{RunFailureCode::engine_invariant, nullptr};
        if (failed_before) {
            try { prepare_script_run(nullptr, 0, false); }
            catch (const checked_settings::LatchedSettingsFailure& error) {
                rethrow_latched_setting(error);
            }
            catch (...) {}
        }
        throw coded<std::logic_error>(std::move(cause),
                                      "Pine native adapter failed to configure projected run spec");
    }
    if (!source_configuration_.configured)
        source_configuration_ = {true, false, config_.process_orders_on_close, config_.calc_on_order_fills};
    source_configuration_.history_tick_fallback = fallback;
    config_ = effective;
    if (lower_intrabar_path && !effective.calc_on_every_history_tick && !account_fx_identity_)
        stage_chart_bar_fx_series();
}

// A magnified run walks a chart bar's lower-timeframe bars at their own
// instants, and the kernel converts each fill and each check at the instant
// it falls at. The chart has one factor per bar: the rate in force at the
// bar's open, whichever of its intrabars a fill or a margin check falls in.
// So the run converts with a copy of the series in which every step that
// falls inside a chart bar takes effect at the next chart bar's open, and a
// step at an open stays where it is; several steps inside one bar leave the
// last of them. The copy becomes the engine's series, which the consumer
// stages right after this begin; restore_caller_fx_series puts the caller's
// series back at the next begin. A rate read at a chart bar's open or close
// is the same in both series.
void source::PineStrategyHost::stage_chart_bar_fx_series() {
    const std::size_t count = account_currency_fx_timestamps_.size();
    if (count == 0 || count != account_currency_fx_rates_.size()) return;
    const auto& consumer = NativeExecutionConsumer::bound(*this);
    std::vector<std::int64_t> stamps;
    std::vector<double> rates;
    stamps.reserve(count);
    rates.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::int64_t at = account_currency_fx_timestamps_[i];
        const auto interval = consumer.script_calendar_interval(at);
        if (interval && interval->open_ms < at && interval->next_period_open_ms > at)
            at = interval->next_period_open_ms;
        if (!stamps.empty() && at <= stamps.back()) {
            rates.back() = account_currency_fx_rates_[i];
            continue;
        }
        stamps.push_back(at);
        rates.push_back(account_currency_fx_rates_[i]);
    }
    // Every step already at an open: the run converts with the caller's series.
    if (stamps == account_currency_fx_timestamps_) return;
    std::vector<std::int64_t> caller_stamps = account_currency_fx_timestamps_;
    std::vector<double> caller_rates = account_currency_fx_rates_;
    std::vector<std::int64_t> held_stamps = stamps;
    std::vector<double> held_rates = rates;
    account_currency_fx_timestamps_.swap(stamps);
    account_currency_fx_rates_.swap(rates);
    caller_fx_timestamps_.swap(caller_stamps);
    caller_fx_rates_.swap(caller_rates);
    chart_bar_fx_timestamps_.swap(held_stamps);
    chart_bar_fx_rates_.swap(held_rates);
    chart_bar_fx_staged_ = true;
}

// The caller's series back in place of the chart-bar copy the last magnified
// run converted with, unless the caller has set another series since.
void source::PineStrategyHost::restore_caller_fx_series() noexcept {
    if (!chart_bar_fx_staged_) return;
    if (account_currency_fx_timestamps_ == chart_bar_fx_timestamps_
        && account_currency_fx_rates_ == chart_bar_fx_rates_) {
        account_currency_fx_timestamps_.swap(caller_fx_timestamps_);
        account_currency_fx_rates_.swap(caller_fx_rates_);
    }
    caller_fx_timestamps_.clear();
    caller_fx_rates_.clear();
    chart_bar_fx_timestamps_.clear();
    chart_bar_fx_rates_.clear();
    chart_bar_fx_staged_ = false;
}

namespace {

// Risk limits can be declared before a run, when there is no book yet.
// A replay restores the declarations, never the counts already consumed.
void apply_link_risk(OrderLink& link, const PineReplayRiskConfig& risk,
                     const PineReplayRiskConfig& previous = {}) {
    if (risk.direction != previous.direction)
        link.allow(risk.direction >= 0, risk.direction <= 0);
    if (risk.max_cons_loss_days != previous.max_cons_loss_days)
        link.most_losing_days(risk.max_cons_loss_days);
    if (risk.max_drawdown != previous.max_drawdown
        || risk.max_drawdown_percent != previous.max_drawdown_percent)
        link.most_drawdown(risk.max_drawdown, risk.max_drawdown_percent);
    if (risk.max_intraday_loss != previous.max_intraday_loss
        || risk.max_intraday_loss_percent != previous.max_intraday_loss_percent)
        link.most_loss_per_day(risk.max_intraday_loss, risk.max_intraday_loss_percent);
    if (risk.cap_configuration.limit != previous.cap_configuration.limit)
        link.most_fills_per_day(risk.cap_configuration.limit);
    if (risk.max_position_size != previous.max_position_size)
        link.most_units(risk.max_position_size);
}

} // namespace

void source::PineStrategyHost::on_native_run_begin() {
    // The projected run has one price grid, the table's finest tick
    // (PineExecutionAdapter::project), so every band's tick must be a whole
    // multiple of it; throwing here lets begin_ready latch status 1 before any bar.
    if (!syminfo_.tick_table.empty() && !syminfo_.tick_table.on_finest_grid()) {
        throw coded<std::runtime_error>(
            RunFailureCode::symbol_metadata_rejected, {{"field", "price_tick_table"}},
            "price tick table: every tick must be a whole multiple of the smallest one");
    }
    NativeExecutionConsumer::bound(*this).provision_run_command_scratch(
        NativeExecutionConsumer::CommandScratchBinding::Trade,
        trade_scratch_order(), trade_scratch_);
    // The adapter reads the command journal with its receipt cursor and
    // acknowledges it as it moves (observe_terminal_receipts); acknowledging
    // "nothing read yet" here marks this host as one that polls, so the
    // kernel keeps every event above the cursor until the adapter has seen it.
    native_acknowledge_events(0);
    // The order machine already calculates at the end of each stretch.
    if (!order_machine_decides && scheduler_coof_enabled() && !scheduler_.bar_magnifier_enabled())
        collect_fill_stretches(detail::run_consumer(*this));
    // The spec facts the per-bar callbacks read, once for the run (the
    // per-pump state cache, pine_host_reads.hpp).
    detail::take_run_facts(detail::run_consumer(*this), adapter_, adapter_.run_counter_);
    // A selected window's pre-roll capture state is parked for this run alone
    // (pine_intent_state.hpp). It sits outside the try below on purpose: an
    // allocation failure fails the begin instead of becoming a script preparation
    // failure, and nothing is dropped silently.
    detail::adopt_selected_intents(*this);
    source_bar_index_ = -1;
    source_last_bar_index_ = -1;
    source_callback_count_ = 0;
    session_ismarket_ = false;
    session_isfirstbar_ = false;
    session_islastbar_ = false;
    session_isfirstbar_regular_ = false;
    session_islastbar_regular_ = false;
    source_prepare_failed_ = false;
    // run_begin registers this run's foreign sites in configure_security_evaluators().
    foreign_security_sites_.clear();
    foreign_security_series_.clear();
    foreign_input_index_ = -1;
    reset_request_delivery_state();
    try {
        // The run spec has installed both syminfo fields. Replace the
        // previous run's calendar before the first session flag is read.
        session_flag_calendar_ =
            native_calendar::parse_session(syminfo_.session, syminfo_.timezone);
        install_symbol_calendar_metadata();
        scheduler_.run_begin(*this);
        if (source_configuration_.history_tick_fallback) {
            try {
                detail::run_consumer(*this).record_live_run_warning(0, "PF-W1554", "{}");
            } catch (...) {
                NativeExecutionConsumer::mark_run_warnings_unavailable(*this);
            }
        }
    } catch (const checked_settings::LatchedSettingsFailure& error) {
        rethrow_latched_setting(error);
    } catch (const std::exception& error) {
        const auto failure = classify_run_failure(error);
        if (adapter_.stream_mode_ || failure.code == RunFailureCode::setting_rejected
            || failure.code == RunFailureCode::window_mode_unsupported
            || failure.code == RunFailureCode::window_calendar_unsupported
            || failure.code == RunFailureCode::window_boundary_unaligned) throw;
        source_prepare_failed_ = true;
        note_run_failure(*this, std::string(error.what()), failure);
    } catch (...) {
        if (adapter_.stream_mode_)
            throw coded<std::runtime_error>(RunFailureCode::engine_unclassified_error, {},
                                            "unknown error during Pine script preparation");
        source_prepare_failed_ = true;
        note_run_failure(*this, "unknown error during Pine script preparation",
                         RunFailureCode::engine_unclassified_error);
    }
    if constexpr (order_machine_decides) {
        if (source_prepare_failed_) return;
        link_.begin();
        apply_link_risk(link_, adapter_.capture_replay_risk_config());
    }
}

namespace {

using SymbolCalendarLegs = std::vector<std::pair<std::int64_t, std::int64_t>>;

// #1452: use the session day holding the calendar day's last instant to
// lay out the legs, and clip them to the calendar day. Each leg's grid
// starts at the resulting leg open. If the calendar day opens before
// the first leg, move that leg's start and grid to the calendar open.
// Keep its length if the new start plus that length is at or before the
// old start. Otherwise keep its old end, stretching the leg. The other
// legs are only clipped to the calendar day.
// If the session holds no day at the last instant, use the calendar
// day's own steps.
SymbolCalendarLegs symbol_calendar_legs(const native_calendar::SessionCalendar& session,
                                        std::int64_t open, std::int64_t close) {
    SymbolCalendarLegs legs;
    const auto day = native_calendar::session_day_at(session, close - 1);
    if (!day) return legs;
    for (std::size_t i = 0; i < day->spans.size(); ++i) {
        std::int64_t start = day->spans[i].first;
        std::int64_t end = day->spans[i].second;
        if (i == 0 && open < start) {
            if (open + (end - start) <= start) end = open + (end - start);
            start = open;
        }
        start = std::max(start, open);
        end = std::min(end, close);
        if (start < end) legs.emplace_back(start, end);
    }
    return legs;
}

}  // namespace

std::int64_t source::PineStrategyHost::symbol_calendar_open_before(std::int64_t before) const {
    if (symbol_calendar_.empty() || before <= symbol_calendar_.front().first
        || before > symbol_calendar_.back().second) {
        return na<std::int64_t>();
    }
    const bool daily = calendar_period_for(script_tf_) != CalendarPeriod::NONE;
    const std::int64_t step = daily ? 0 : static_cast<std::int64_t>(script_tf_seconds_) * 1000;
    // The last day opening before `before`, and its last instant before it.
    const auto it = std::lower_bound(
        symbol_calendar_.begin(), symbol_calendar_.end(), before,
        [](const std::pair<std::int64_t, std::int64_t>& day, std::int64_t value) {
            return day.first < value;
        });
    const auto& day = *std::prev(it);
    const std::int64_t last = std::min(before, day.second) - 1;
    if (step <= 0) return day.first;
    // A session of several windows: the last slot of the last leg that opens
    // by `last`, on that leg's grid (#1452).
    if (session_flag_calendar_ && session_flag_calendar_->windows().size() > 1) {
        const SymbolCalendarLegs legs =
            symbol_calendar_legs(*session_flag_calendar_, day.first, day.second);
        for (auto leg = legs.rbegin(); leg != legs.rend(); ++leg) {
            if (last < leg->first) continue;
            return leg->first + (std::min(last, leg->second - 1) - leg->first) / step * step;
        }
    }
    return day.first + (last - day.first) / step * step;
}

// The symbol calendar the C ABI named day by day (set_syminfo_metadata): every
// day of the count it announced, or the run fails naming what is missing.
void source::PineStrategyHost::install_symbol_calendar_metadata() {
    if (symbol_calendar_days_ < 0) return;
    // The announced days are this run's: taken whole, so a later run's
    // announcement starts from none (a day it leaves out is missing, never
    // an earlier run's).
    const long long count = symbol_calendar_days_;
    const std::map<long long, double> opens = std::move(symbol_calendar_opens_);
    const std::map<long long, double> closes = std::move(symbol_calendar_closes_);
    symbol_calendar_opens_.clear();
    symbol_calendar_closes_.clear();
    symbol_calendar_days_ = -1;
    // The announcement replaces the calendar: one it cannot install leaves
    // none behind for a later run to read.
    symbol_calendar_.clear();
    std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
    for (long long i = 0; i < count; ++i) {
        const auto open = opens.find(i);
        const auto close = closes.find(i);
        if (open == opens.end() || close == closes.end()
            || !std::isfinite(open->second) || !std::isfinite(close->second)) {
            throw coded<std::runtime_error>(
                RunFailureCode::symbol_metadata_rejected, {{"field", "session_calendar"}},
                "symbol calendar: session day " + std::to_string(i) + " of "
                    + std::to_string(count) + " is missing");
        }
        sessions.emplace_back(std::llround(open->second), std::llround(close->second));
    }
    if (!set_symbol_calendar(std::move(sessions))) {
        throw coded<std::runtime_error>(RunFailureCode::symbol_metadata_rejected,
                                        {{"field", "session_calendar"}},
                                        "symbol calendar: session days out of order");
    }
}

bool source::PineStrategyHost::set_symbol_calendar(
        std::vector<std::pair<std::int64_t, std::int64_t>> sessions) {
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        if (sessions[i].first >= sessions[i].second) return false;
        if (i + 1 < sessions.size() && sessions[i].second > sessions[i + 1].first) return false;
    }
    symbol_calendar_ = std::move(sessions);
    return true;
}

const std::pair<std::int64_t, std::int64_t>* source::PineStrategyHost::symbol_calendar_day(
        std::int64_t ms) const {
    return dated_session(symbol_calendar_, ms);
}

std::int64_t source::PineStrategyHost::symbol_calendar_open_from(std::int64_t at) const {
    if (symbol_calendar_.empty() || at < symbol_calendar_.front().first)
        return na<std::int64_t>();
    const bool daily = calendar_period_for(script_tf_) != CalendarPeriod::NONE;
    const std::int64_t step = daily ? 0 : static_cast<std::int64_t>(script_tf_seconds_) * 1000;
    auto it = std::upper_bound(
        symbol_calendar_.begin(), symbol_calendar_.end(), at,
        [](std::int64_t value, const std::pair<std::int64_t, std::int64_t>& day) {
            return value < day.second;
        });
    // A session of several windows: a day's slots are its legs' (#1452), so
    // the slot after a leg's last is the next leg's open, in this day or a
    // later one; the break between them holds none.
    const bool legs = step > 0 && session_flag_calendar_
        && session_flag_calendar_->windows().size() > 1;
    for (; it != symbol_calendar_.end(); ++it) {
        if (at <= it->first) return it->first;
        if (step <= 0) continue;
        const SymbolCalendarLegs day_legs = legs
            ? symbol_calendar_legs(*session_flag_calendar_, it->first, it->second)
            : SymbolCalendarLegs{};
        if (!day_legs.empty()) {
            for (const auto& leg : day_legs) {
                if (at <= leg.first) return leg.first;
                if (at >= leg.second) continue;
                const std::int64_t slot = leg.first + (at - leg.first + step - 1) / step * step;
                if (slot < leg.second) return slot;
            }
            continue;
        }
        const std::int64_t slot = it->first + (at - it->first + step - 1) / step * step;
        if (slot < it->second) return slot;
    }
    return na<std::int64_t>();
}

void source::PineStrategyHost::capture_script_continuation_hash() {
    // Taken at once: since v19 the fold is the live state alone, which is what
    // a deferred view would have recorded word for word (the v19 live-state hash change).
    const std::uint64_t execution = execution_consumer().continuation_hash();
    // A read of the spilled book that failed inside the noexcept fold is
    // thrown here, before the hash it cut short is latched as valid; the
    // latch keeps what it held.
    as_native_consumer(execution_consumer()).request_core().rethrow_book_read_failure();
    last_script_continuation_hash_ = execution;
    last_script_continuation_valid_ = true;
    if (broker_state_hash_recording_ && !broker_state_hashes_.empty()) {
        broker_state_hashes_.back() = broker_state_hash();
    }
}

void source::PineStrategyHost::on_native_input(
        const Bar& bar, const NativeInputContext& context) {
    if (source_prepare_failed_) return;
    if (detail::run_phase(*this) == NativeRunPhase::Realtime)
        stream_warmup_mode_ = false;
    const std::uint64_t input_caller = request_input_caller(context);
    const std::uint64_t chart_caller = input_caller != 0
        ? request_chart_caller_for(context.script_interval.open_ms) : 0;
    PineRequestCallerScope caller_scope(*this, input_caller, chart_caller);
    foreign_input_index_ = context.input_index;
    scheduler_.input(bar, context, *this);
    // Aggregation can deliver leftover input after the last script callback.
    // Refresh the last recorded row (and the continuation snapshot) so the
    // scalar stays the same fold with or without recording.
    if (scheduler_.terminal_source_bar()) capture_script_continuation_hash();
}

void source::PineStrategyHost::on_native_tick(
        const Bar& tick, const NativeTickContext& context) {
    if (source_prepare_failed_) return;
    const bool realtime = detail::run_phase(*this) == NativeRunPhase::Realtime;
    if (realtime) stream_warmup_mode_ = false;
    const std::uint64_t input_caller = request_input_caller(context.decision);
    const std::uint64_t chart_caller = input_caller != 0
        ? request_chart_caller_for(context.decision.script_interval.open_ms) : 0;
    PineRequestCallerScope caller_scope(*this, input_caller, chart_caller);
    scheduler_.tick(tick, context, *this);
    // The request feed takes only the first trade of an input interval.
    // Orders see every trade, even when the feed has nothing more to do.
    if constexpr (order_machine_decides) {
        if (realtime) scheduler_.trade(tick.close, context.decision, *this);
    } else {
        adapter_.on_tick(tick, context);
    }
}

void source::PineStrategyHost::on_native_bar_open(
        const Bar& bar, const NativeDecisionContext& context) {
    if (source_prepare_failed_) return;
    // Before anything fills or samples at this open. The order machine's
    // account converts each price at its own bar's rate anyway.
    if constexpr (!order_machine_decides) carry_lot_excursions_to_bar_factor(context);
    // A price-banded tick table stages this bar's tick before anything reads
    // it; with no table this is one branch.
    stage_tick_band(bar);
    // Foreign sites, after the input's deliveries and before the bar's
    // calc_on_order_fills checkpoint (PineScheduler::bar_open), so every
    // calculation of the bar reads the same values: on a calendar chart the
    // bars TradingView's merge rule makes visible at this bar that the kernel
    // has not handed over yet run first; then a gaps_on site that ran on no
    // new bar reads na.
    if (!foreign_security_sites_.empty()) {
        read_ahead_foreign_security_sites(bar);
        clear_gapped_foreign_security_sites();
    }
    bar_magnifier_enabled_ = scheduler_.bar_magnifier_enabled();
    diag_magnifier_sub_bars_processed_ = bar_magnifier_enabled_
        ? static_cast<std::int64_t>(context.driver_statistics.sub_bars_processed) : 0;
    diag_magnifier_sample_ticks_processed_ = bar_magnifier_enabled_
        ? static_cast<std::int64_t>(context.driver_statistics.sample_ticks_processed) : 0;
    // Replay the last pre-roll orders once, before the first open in the window.
    selected_replay_at_open(bar, context);
    if constexpr (!order_machine_decides) adapter_.on_bar_open(bar, context);
    scheduler_.bar_open(bar, context, *this);
}

// Each bar's excursion of an open lot converts at that bar's factor, and the
// lot's row reports the largest of them. The kernel carries a lot's extremes
// in quote units and converts them once, at the rate of the fill that closes
// the lot (or of the range-end mark). So when a bar opens at another factor
// while lots are open, their carried extremes are re-expressed in the new
// factor's units: an extreme reached under the old factor keeps the account
// value it had there, and the closing conversion yields the largest per-bar
// value. Nothing moves on a run whose factor never changes under an open lot.
//
// The percent reads keep the ratio of a lot's extreme, as the kernel sampled
// it, to its entry cost. So before a lot's first re-expression, its never
// re-expressed copy (PyramidEntry::sampled_max_runup and sampled_max_drawdown)
// is taken from the pair as it stands; from then on the kernel samples, scales
// and closes the copy beside the pair, and only the pair is re-expressed.
void source::PineStrategyHost::carry_lot_excursions_to_bar_factor(
        const NativeDecisionContext& context) {
    if (account_fx_identity_ || account_currency_fx_timestamps_.empty()) return;
    const double factor = account_currency_fx_at(context.sub_bar_open_ms);
    const double carried = lot_excursion_fx_;
    lot_excursion_fx_ = factor;
    if (!std::isfinite(carried) || !std::isfinite(factor) || !(factor > 0.0)
        || carried == factor)
        return;
    const double scale = carried / factor;
    for (auto& lot : pyramid_entries_) {
        if (std::isnan(lot.sampled_max_runup)) lot.sampled_max_runup = lot.max_runup;
        if (std::isnan(lot.sampled_max_drawdown)) lot.sampled_max_drawdown = lot.max_drawdown;
        lot.max_runup *= scale;
        lot.max_drawdown *= scale;
    }
}

// The kernel's percent reads, taken on the never re-expressed copy of the
// extremes: an open lot's copy over its entry cost, and a closed row's copy
// (converted once, at the exit factor, as the row's own magnitudes are) over
// its entry cost times the point value. A lot or row without a copy never had
// its extremes re-expressed, so it reads exactly the kernel's value.
double source::PineStrategyHost::open_trade_max_runup_percent(int idx) const {
    if (position_side_ == PositionSide::FLAT || idx < 0
        || idx >= static_cast<int>(pyramid_entries_.size()))
        return BacktestEngine::open_trade_max_runup_percent(idx);
    const PyramidEntry& lot = pyramid_entries_[static_cast<std::size_t>(idx)];
    if (std::isnan(lot.sampled_max_runup))
        return BacktestEngine::open_trade_max_runup_percent(idx);
    const double cost = lot.price * lot.qty;
    return (cost > 0.0) ? (lot.sampled_max_runup / cost) * 100.0 : 0.0;
}

double source::PineStrategyHost::open_trade_max_drawdown_percent(int idx) const {
    if (position_side_ == PositionSide::FLAT || idx < 0
        || idx >= static_cast<int>(pyramid_entries_.size()))
        return BacktestEngine::open_trade_max_drawdown_percent(idx);
    const PyramidEntry& lot = pyramid_entries_[static_cast<std::size_t>(idx)];
    if (std::isnan(lot.sampled_max_drawdown))
        return BacktestEngine::open_trade_max_drawdown_percent(idx);
    const double cost = lot.price * lot.qty;
    return (cost > 0.0) ? (lot.sampled_max_drawdown / cost) * 100.0 : 0.0;
}

double source::PineStrategyHost::closed_trade_max_runup_percent(int idx) const {
    const double value = BacktestEngine::closed_trade_max_runup_percent(idx);
    if (idx < 0 || static_cast<std::size_t>(idx) >= trades_.size()) return value;
    const double sampled = trades_.sampled_max_runup_at(static_cast<std::size_t>(idx));
    if (std::isnan(sampled)) return value;
    const double cost = trades_.entry_price_at(idx) * trades_.qty_at(idx) * syminfo_.pointvalue;
    return (cost > 0.0) ? (sampled / cost) * 100.0 : 0.0;
}

double source::PineStrategyHost::closed_trade_max_drawdown_percent(int idx) const {
    const double value = BacktestEngine::closed_trade_max_drawdown_percent(idx);
    if (idx < 0 || static_cast<std::size_t>(idx) >= trades_.size()) return value;
    const double sampled = trades_.sampled_max_drawdown_at(static_cast<std::size_t>(idx));
    if (std::isnan(sampled)) return value;
    const double cost = trades_.entry_price_at(idx) * trades_.qty_at(idx) * syminfo_.pointvalue;
    return (cost > 0.0) ? (sampled / cost) * 100.0 : 0.0;
}

void source::PineStrategyHost::on_native_sub_bar(
        const Bar&, const NativeDecisionContext&) {
    if (source_prepare_failed_) return;
    scheduler_.sub_bar_complete();
}

void source::PineStrategyHost::on_native_bar(
        const Bar& bar, const NativeDecisionContext& context) {
    if (source_prepare_failed_) return;
    const std::uint64_t body_caller = request_body_caller(context);
    PineRequestCallerScope caller_scope(*this, body_caller, body_caller);
    bar_magnifier_enabled_ = scheduler_.bar_magnifier_enabled();
    diag_magnifier_sub_bars_processed_ = bar_magnifier_enabled_
        ? static_cast<std::int64_t>(context.driver_statistics.sub_bars_processed) : 0;
    diag_magnifier_sample_ticks_processed_ = bar_magnifier_enabled_
        ? static_cast<std::int64_t>(context.driver_statistics.sample_ticks_processed) : 0;
    if constexpr (!order_machine_decides) {
        adapter_.observe_terminal_receipts();
        adapter_.on_bar_close_before_script(bar, context);
    }
    scheduler_.bar(bar, context, *this);
    if constexpr (!order_machine_decides) adapter_.on_bar_close(bar, context);
    const int chart_index = context.coordinate.interval_index - scheduler_.chart_prefix_bars();
    if (context.is_terminal_sub_bar
        && chart_index == source_last_bar_index_) {
        scheduler_record_range_end(bar);
        if (config_.calc_on_every_history_tick) {
            // One structured run diagnostic, after the terminal observation.
            // The same rows travel in the coded arguments on an admission refusal.
            detail::run_consumer(*this).record_live_run_warning(
                0, "history_tick_coverage", "{\"rows\":" +
                history_tick_coverage_json(adapter_.history_tick_coverage()) + "}");
        }
    }
    const bool recording = broker_state_hash_recording_ && !broker_state_hashes_.empty();
    const bool last_batch = context.is_terminal_sub_bar
        && chart_index == source_last_bar_index_;
    const bool stream_script = context.is_terminal_sub_bar
        && stream_phase_ == StreamPhase::REALTIME;
    if (recording || last_batch || stream_script) {
        // Include the final state of this bar in the continuation and its row.
        capture_script_continuation_hash();
    }
}

void source::PineStrategyHost::count_broker_fill() {
    if (broker_fill_event_seq_ == std::numeric_limits<std::uint64_t>::max()) {
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "source broker fill sequence exhausted");
    }
    ++broker_fill_event_seq_;
}

void source::PineStrategyHost::on_native_applied(
        const native_order::ExecutionAppliedEvent& event,
        const NativeDecisionContext& context) {
    if (source_prepare_failed_) return;
    if constexpr (order_machine_decides) {
        // The link already counted the fill and named its rows at settlement.
        if (event.closed_trade_count) {
            const auto phase = static_cast<std::uint8_t>(event.cursor.point.path_phase);
            for (std::size_t i = 0; i < event.closed_trade_count; ++i)
                adapter_.set_exit_phase(event.first_trade_index + i, phase);
            adapter_.finish_retirement_phases();
        }
    } else {
        apply_adapter_execution(event, context);
    }
    scheduler_.applied(event);
    if constexpr (!order_machine_decides) finish_applied_admission(event, context);
    on_native_applied_event(event, context);
    if constexpr (order_machine_decides) native_acknowledge_events(event.ordinal);
}

void source::PineStrategyHost::apply_adapter_execution(
        const native_order::ExecutionAppliedEvent& event,
        const NativeDecisionContext& context) {
    adapter_.invalidate_exit_group(event.first_trade_index, event.closed_trade_count); // Covers later close_cause, exit_time and exit_id writes; no exit-group sort intervenes.
    // The host excursion and bracket-cause integration: the kernel records CloseCause::Bracket for a close its
    // owner's fill armed (WaitForApplied). A Pine row keeps the cause this host
    // has always given it -- a strategy.exit leg by its order family
    // (exit_from_bracket), a strategy.close armed on a reversal parent as a
    // script close -- so the kernel's reading is not taken on these rows.
    for (std::size_t i = 0; i < event.closed_trade_count; ++i) {
        const std::size_t index = event.first_trade_index + i;
        if (index < trades_.size()
            && trades_[index].close_cause == execution::CloseCause::Bracket) {
            trades_.modify(index, [](Trade& row) {
                row.close_cause = execution::CloseCause::Unspecified;
            });
        }
    }
    const bool aggregated = detail::run_aggregates_input_bars(
        detail::run_consumer(*this), &adapter_, adapter_.run_counter_);
    // TradingView dates every fill of a chart bar at the bar's open, a
    // process_orders_on_close fill included (the e25-f-islastbar tape, lane
    // E27). The chart timeframe's zero-width interval gives exactly that:
    // every point of a confirmed bar's modeled path (its open, the segments,
    // the calculation, the close after it) sits at the bar's label. On an
    // aggregated chart the kernel dates a close point at the bucket's close,
    // and books a fill the host executes at such a point (a
    // calc_on_order_fills first-open chain, a same-bar cover) at its decision
    // floor, which the bucket's inputs have already carried to the close on
    // the no-path route. The adapter dates the rows it presents at the chart
    // bar's open: every modeled point of an aggregated chart, as ab9714be's
    // aggregation loop did, and under the magnifier too -- each sub-bar's
    // open, path and close (ModeledOHLCClose, which only a magnified run
    // presents). TradingView dates every magnified fill at its chart bar's
    // open, 218 of 218 on H-MEASURE's sixteen tapes; ab9714be kept a sub-bar
    // fill's own instant, and so did this adapter for all but the close
    // points until the order-schedule correction. A completed bar's closing
    // match can also fall after its label on the chart timeframe. Use the
    // same chart date there. Actual prints and carried opens keep their
    // own instants, as does the kernel for matching and conversion.
    const auto provenance = context.coordinate.provenance;
    const bool modeled_point = provenance == NativePriceProvenance::Confirmed
        || provenance == NativePriceProvenance::ModeledOHLCOpen
        || provenance == NativePriceProvenance::ModeledOHLCClose
        || provenance == NativePriceProvenance::Calculation
        || provenance == NativePriceProvenance::AfterCalculationClose;
    if ((aggregated && modeled_point) || (provenance == NativePriceProvenance::AfterCalculationClose
        && context.coordinate.completion == NativeCompletionKind::Confirmed
        && context.coordinate.effective_time_ms != context.script_bar_open_ms)) {
        const std::int64_t script_open = context.script_bar_open_ms;
        if (event.opened_units != 0.0) {
            for (auto& lot : pyramid_entries_) {
                if (lot.entry_incarnation == event.handle().incarnation)
                    lot.time = script_open;
            }
            // A later execution of the same pass can close this fill's lot
            // before this notification arrives (the reversing second call
            // of a process_orders_on_close pair): the rows it booked after
            // this event's own still carry the kernel's instant (lane
            // FIX-E1E2, tests/fixtures/aggregated_admission_receipt).
            for (std::size_t index = event.first_trade_index + event.closed_trade_count;
                 index < trades_.size(); ++index) {
                if (trades_[index].entry_incarnation == event.handle().incarnation)
                    { adapter_.invalidate_exit_group(index); trades_.modify(index, [&](Trade& row) { row.entry_time = script_open; }); }
            }
        }
        for (std::size_t i = 0; i < event.closed_trade_count; ++i) {
            const std::size_t index = event.first_trade_index + i;
            if (index >= trades_.size()) continue;
            trades_.modify(index, [&](Trade& row) { row.exit_time = script_open; });
        }
    }
    const auto p = adapter_.placement_.find(event.handle().incarnation);
    const bool pine_priced = p != adapter_.placement_.end()
        && ((std::isfinite(p->second.exit_levels.stop) && p->second.exit_levels.stop > 0.0)
            || (std::isfinite(p->second.exit_levels.limit) && p->second.exit_levels.limit > 0.0));
    if (event.opened_units != 0.0) {
        // ab9714be pine_orders.cpp:750-753 and pine_fills.cpp:7189-7193
        // A MARKET entry that adds to a live same-side position is
        // flagged so a same-bar from_entry bracket exit covers it.
        const bool market_add = !pine_priced && event.closed_units == 0.0
            && p != adapter_.placement_.end()
            && (p->second.family == PineOrderFamily::Entry
                || p->second.family == PineOrderFamily::Order)
            && std::any_of(pyramid_entries_.begin(), pyramid_entries_.end(),
                [&](const PyramidEntry& lot) {
                    return lot.entry_incarnation != event.handle().incarnation;
                });
        if (market_add) adapter_.mark_market_pyramid_add(event.handle().incarnation);
    }
    count_broker_fill();
    if (position_side_ != PositionSide::FLAT) {
        // ab9714be engine_orders.cpp:531-541: settle_position_after_partial_exit resets to flat when position_qty_ <= kQtyEpsilon or empty
        bool changed = false;
        for (auto it = pyramid_entries_.begin(); it != pyramid_entries_.end(); ) {
            if (it->qty <= internal::kQtyEpsilon) {
                detail::run_consumer(*this).forget_fee_marks(
                    static_cast<std::size_t>(it - pyramid_entries_.begin()));
                it = pyramid_entries_.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        if (pyramid_entries_.empty() || position_qty_ <= internal::kQtyEpsilon) {
            reset_position_state_to_flat();
        } else if (changed) {
            double total_qty = 0.0;
            double weighted_price = 0.0;
            for (const auto& pe : pyramid_entries_) {
                total_qty += pe.qty;
                weighted_price += pe.price * pe.qty;
            }
            position_qty_ = total_qty;
            position_entry_price_ = weighted_price / total_qty;
            position_entry_count_ = static_cast<int>(pyramid_entries_.size());
        }
    }
    // Read before the adapter retires the legs this fill leaves without a lot.
    bool other_exit_here = false;
    if (event.closed_trade_count >= 2 && event.first_trade_index < trades_.size()) {
        const auto own = adapter_.placement_.find(event.handle().incarnation);
        other_exit_here = own == adapter_.placement_.end()
            || adapter_.other_exit_reaches(trades_[event.first_trade_index].exit_price,
                                           trades_[event.first_trade_index].is_long,
                                           own->second.source_id, event.handle());
    }
    adapter_.on_applied(event, context);
    precommit_held_units_ = std::numeric_limits<double>::quiet_NaN();
    if (adapter_.take_intraday_loss_relabel(event.ordinal)) {
        for (std::size_t i = 0; i < event.closed_trade_count; ++i) {
            const std::size_t index = event.first_trade_index + i;
            if (index >= trades_.size()) continue;
            trades_.modify(index, [](Trade& row) {
                row.exit_id.clear();
                row.exit_comment = source::kIntradayLossComment;
            });
        }
    }
    // The kernel/source boundary extraction (2.ii l): the kernel used to read these strings back out of
    // the row to answer strategy_closed_trade_close_cause. They are the
    // adapter's, so the adapter's host states the cause instead, on the rows
    // this event produced and after the relabel above has settled them. The
    // predicates are the retired kernel branches verbatim, including the
    // empty-exit-id gate and the filled-orders PREFIX match.
    for (std::size_t i = 0; i < event.closed_trade_count; ++i) {
        const std::size_t index = event.first_trade_index + i;
        if (index >= trades_.size()) continue;
        Trade row = trades_[index]; const auto previous_cause = row.close_cause;
        if (row.exit_id == source::kMarginCallLabel) {
            row.close_cause = execution::CloseCause::Liquidation;
        } else if (row.exit_id.empty()) {
            if (row.exit_comment.rfind(source::kFillCapCommentPrefix, 0) == 0)
                row.close_cause = execution::CloseCause::FillCap;
            else if (row.exit_comment.rfind(source::kIntradayLossComment, 0) == 0)
                row.close_cause = execution::CloseCause::RiskLimit;
            else if (row.exit_comment.rfind(source::kMaxDrawdownComment, 0) == 0)
                row.close_cause = execution::CloseCause::RiskLimit;
        }
        adapter_.invalidate_exit_group(index); if (row.close_cause != previous_cause || index < trades_.base()) trades_.replace(index, row);
    }
    project_short_seed_report_rows(event);
    if (!other_exit_here) order_global_exit_children(event);
}

void source::PineStrategyHost::on_native_print_end(const NativeDecisionContext& context) {
    if constexpr (!order_machine_decides)
        if (!source_prepare_failed_) adapter_.on_print_end(context);
}

ClosedLotExcursion source::PineStrategyHost::closed_lot_excursion(
        const ClosedLotExcursionFacts& facts) const {
    return link_.excursion(facts.entry_incarnation, facts.closed_qty, facts.entry_commission);
}

void source::PineStrategyHost::record_applied_range_end() {
    if (scheduler_.terminal_source_bar() || barstate_islast_) {
        const Bar terminal = scheduler_.current_script_bar()
            ? *scheduler_.current_script_bar() : current_bar_;
        scheduler_record_range_end(terminal);
    }
}

void source::PineStrategyHost::on_native_recalculate(
        const Bar& bar, const NativeDecisionContext& context,
        NativeCalculationReason reason,
        const native_order::ExecutionAppliedEvent* cause) {
    if (reason == NativeCalculationReason::Tick && config_.calc_on_every_history_tick) {
        if (source_prepare_failed_) return;
        const auto body_caller = request_body_caller(context);
        PineRequestCallerScope scope(*this, body_caller, body_caller);
        scheduler_.history_tick(context, *this);
        return;
    }
    if (reason != NativeCalculationReason::OrderFill) {
        on_native_bar(bar, context);
        return;
    }
    if (source_prepare_failed_ || cause == nullptr) return;
    // The cause is the last receipt. The decision frame carries the quote.
    if (!scheduler_.coof_recalculation_due(*cause, context, *this)) return;
    const std::uint64_t body_caller = request_body_caller(context);
    PineRequestCallerScope caller_scope(*this, body_caller, body_caller);
    scheduler_.recalculate(*cause, context, *this);
    record_applied_range_end();
}

native_order::ExecutionTerms source::PineStrategyHost::resolve_execution_terms(
        const NativeExecutionTermsFacts& facts) const {
    return adapter_.resolve_terms(facts);
}

bool source::PineStrategyHost::margin_check_allowed(
        const NativeMarginCheckPoint& point) const {
    return adapter_.margin_check_allowed(point);
}

std::optional<NativeMarginDecision> source::PineStrategyHost::resolve_margin_requirement(
        const NativeMarginRequirementView& view) const {
    return adapter_.resolve_margin_requirement(view);
}

std::optional<double> source::PineStrategyHost::resolve_anchored_level(
        const NativeAnchoredLevelView& view) const {
    return adapter_.resolve_anchored_level(view);
}

NativePrecommitVerdict source::PineStrategyHost::validate_execution_precommit(
        const NativePrecommitView& view) const {
    const auto verdict = adapter_.validate_precommit(view);
    precommit_held_units_ = std::abs(detail::run_position(*this).signed_units);
    return verdict;
}

void source::PineStrategyHost::configure_pine_strategy(const PineStrategyConfig& config) {
    guard_native_mutation("configure_pine_strategy");
    admit_strategy_declaration(config);
    const bool fallback = source_configuration_.history_tick_fallback
        && native_state().kind == NativeLifecycleKind::Running;
    if (!fallback)
        source_configuration_ = {true, false, config.process_orders_on_close, config.calc_on_order_fills};
    config_ = config;
    if (fallback) config_.calc_on_every_history_tick = false;
    if (config_.backtest_fill_limits_assumption < 0) {
        std::fprintf(stderr,
                     "pineforge: warning: backtest_fill_limits_assumption=%d clamped to 0\n",
                     config_.backtest_fill_limits_assumption);
        config_.backtest_fill_limits_assumption = 0;
    }
    adapter_.set_configuration(config_);
    scheduler_.set_source_series_active(config_.src_series_active);
}

void source::PineStrategyHost::set_strategy_override(const StrategyOverrides& overrides) {
    guard_native_mutation("set_strategy_override");
    if (!source_configuration_.configured)
        source_configuration_ = {true, false, config_.process_orders_on_close, config_.calc_on_order_fills};
    override_ = overrides;
    config_ = apply_overrides(config_, override_);
    adapter_.set_configuration(config_);
    scheduler_.set_source_series_active(config_.src_series_active);
}

void source::PineStrategyHost::set_syminfo_session(const std::string& session) {
    BacktestEngine::set_syminfo_session(session);
}

// Keep the configuration for declarations before begin and for the two
// snapshots around a selected window's pre-roll. Only the order machine
// applies the limits to orders when it owns the book.
void source::PineStrategyHost::set_pine_risk_direction(int direction) {
    detail::capture_risk_row(*this, config_, detail::IntentRiskDirection{direction});
    adapter_.set_risk_direction(direction);
    if (order_machine_decides && detail::live_callback_point(*this))
        link_.allow(direction >= 0, direction <= 0);
}

void source::PineStrategyHost::set_pine_risk_max_cons_loss_days(int value) {
    detail::capture_risk_row(*this, config_, detail::IntentRiskMaxConsLossDays{value});
    adapter_.set_risk_max_cons_loss_days(value);
    if (order_machine_decides && detail::live_callback_point(*this))
        link_.most_losing_days(value);
}

void source::PineStrategyHost::set_pine_risk_max_drawdown(double value, bool percent) {
    admit_pine_risk_max_drawdown(value, percent);
    detail::capture_risk_row(*this, config_, detail::IntentRiskMaxDrawdown{value, percent});
    adapter_.set_risk_max_drawdown(value, percent);
    if (order_machine_decides && detail::live_callback_point(*this))
        link_.most_drawdown(value, percent);
}

void source::PineStrategyHost::set_pine_risk_max_intraday_loss(double value, bool percent) {
    admit_pine_risk_max_intraday_loss(value, percent);
    detail::capture_risk_row(*this, config_, detail::IntentRiskMaxIntradayLoss{value, percent});
    adapter_.set_risk_max_intraday_loss(value, percent);
    if (order_machine_decides && detail::live_callback_point(*this))
        link_.most_loss_per_day(value, percent);
}

void source::PineStrategyHost::set_pine_risk_max_intraday_filled_orders(int limit) {
    detail::capture_risk_row(*this, config_, detail::IntentRiskMaxIntradayFilledOrders{limit});
    if (limit > 0) adapter_.cap.adopt_script_count();
    adapter_.cap = limit;
    if (order_machine_decides && detail::live_callback_point(*this))
        link_.most_fills_per_day(limit);
}

void source::PineStrategyHost::set_pine_risk_max_position_size(double value) {
    admit_pine_risk_max_position_size(value);
    detail::capture_risk_row(*this, config_, detail::IntentRiskMaxPositionSize{value});
    adapter_.set_risk_max_position_size(value);
    if (order_machine_decides && detail::live_callback_point(*this))
        link_.most_units(value);
}

int source::PineStrategyHost::pine_bar_index() const {
    // Inside a foreign site's payload, bar_index is the requested context's.
    if (foreign_context_ != nullptr) return static_cast<int>(foreign_context_->delivered - 1);
    return source_bar_index_ + scheduler_.bar_index_offset();
}

int source::PineStrategyHost::pine_last_bar_index() const {
    return source_last_bar_index_ + scheduler_.bar_index_offset();
}

int source::PineStrategyHost::open_trade_entry_bar_index(int idx) const {
    const int index = BacktestEngine::open_trade_entry_bar_index(idx);
    return is_na(index) ? index : index - scheduler_.chart_prefix_bars();
}

int source::PineStrategyHost::closed_trade_entry_bar_index(int idx) const {
    const int index = BacktestEngine::closed_trade_entry_bar_index(idx);
    return is_na(index) ? index : index - scheduler_.chart_prefix_bars();
}

int source::PineStrategyHost::closed_trade_exit_bar_index(int idx) const {
    const int index = BacktestEngine::closed_trade_exit_bar_index(idx);
    return is_na(index) ? index : index - scheduler_.chart_prefix_bars();
}

bool source::PineStrategyHost::is_first_tick() const noexcept {
    return scheduler_.is_first_tick();
}

bool source::PineStrategyHost::is_last_tick() const noexcept {
    return scheduler_.is_last_tick();
}

compat::pine::CapClock source::PineStrategyHost::fixture_cap_clock() const {
    NativeDecisionContext context;
    if (const auto point = current_execution_point()) {
        context = point->decision;
    } else {
        context.coordinate.interval_index = bar_index_;
        context.sub_bar_open_ms = current_bar_.timestamp;
        context.script_bar_open_ms = current_bar_.timestamp;
    }
    const BarTime time = fixture_chart_time(context.sub_bar_open_ms);
    return {context.sub_bar_open_ms,
            syminfo_.session.empty() ? "24x7" : syminfo_.session,
            syminfo_.timezone.empty() ? "UTC" : syminfo_.timezone,
            time.dayofmonth, time.month};
}

compat::pine::Calculation source::PineStrategyHost::fixture_cap_calculation() const {
    NativeDecisionContext context;
    if (const auto point = current_execution_point()) {
        context = point->decision;
    } else {
        context.coordinate.interval_index = bar_index_;
        context.sub_bar_open_ms = current_bar_.timestamp;
        context.script_bar_open_ms = current_bar_.timestamp;
    }
    return adapter_.cap_calculation(context);
}

bool source::PineStrategyHost::fixture_intraday_cap_latched() {
    return adapter_.cap.placement(fixture_cap_clock())
        == compat::pine::Placement::Deny;
}

source::PineStrategyHost::BarTime source::PineStrategyHost::fixture_chart_time(
        std::int64_t timestamp_ms) const {
    const std::time_t seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    std::tm tm{};
    const auto utc = [&]() {
        return ::gmtime_r(&seconds, &tm) != nullptr;
    };
    if (chart_timezone_.empty() || chart_timezone_ == "UTC"
        || chart_timezone_ == "Etc/UTC") {
        (void)utc();
    } else {
        bool local = false;
        try {
            tz_util::ScopedTimezone guard(chart_timezone_);
            local = ::localtime_r(&seconds, &tm) != nullptr;
        } catch (const std::exception& error) {
            if (tz_util::timezone_failure_is_resource(error)) throw;
        } catch (...) {  // Non-standard errors retain the UTC fallback.
        }
        if (!local) (void)utc();
    }
    BarTime result;
    result.year = tm.tm_year + 1900;
    result.month = tm.tm_mon + 1;
    result.dayofmonth = tm.tm_mday;
    result.hour = tm.tm_hour;
    result.minute = tm.tm_min;
    result.second = tm.tm_sec;
    result.dayofweek = tm.tm_wday + 1;
    result.weekofyear = (tm.tm_yday + 7 - ((tm.tm_wday + 6) % 7)) / 7;
    return result;
}

void source::PineStrategyHost::fixture_retain_all_events() {
    as_native_consumer(execution_consumer()).set_retention_override(NativeEventRetention::Full);
}

std::uint64_t source::PineStrategyHost::fixture_applied_receipt_count() const {
    // Every ExecutionAppliedEvent the run committed. The adapter acknowledges
    // the journal as it reads it, so the window no longer holds the whole
    // run; the kernel's own count of the events it committed is the same
    // number the journal scan made when it did.
    return as_native_consumer(execution_consumer()).applied_event_count();
}

bool source::PineStrategyHost::history_advances_new_bar() const noexcept {
    return scheduler_.history_advances_new_bar();
}


double source::PineStrategyHost::prev_chart_close() const {
    return scheduler_.previous_chart_close();
}

int source::PineStrategyHost::last_bar_dual_entry_path() const {
    return adapter_.pending_intent_view().last_bar_dual_entry_path();
}

std::string source::PineStrategyHost::closed_trade_exit_id(int idx) const {
    auto id = BacktestEngine::closed_trade_exit_id(idx);
    if (id.size() > kClosePrefix.size() && id.compare(0, kClosePrefix.size(), kClosePrefix) == 0)
        id.replace(0, kClosePrefix.size(), kCloseExitTextPrefix);
    return id;
}

bool source::PineStrategyHost::closed_trade_exit_id_equals(int idx, std::string_view rhs) const {
    const auto suffix = rhs.compare(0, kCloseExitTextPrefix.size(), kCloseExitTextPrefix) == 0
        ? rhs.substr(kCloseExitTextPrefix.size()) : std::string_view{};
    if (const auto match = trades_.exit_id_suffix_matches(idx, kClosePrefix, suffix))
        return *match;
    return BacktestEngine::closed_trade_exit_id_equals(idx, rhs);
}

double source::PineStrategyHost::open_entry_fees_paid() const {
    if (position_side_ == PositionSide::FLAT) return 0.0;
    double paid = 0.0;
    for (const auto& lot : pyramid_entries_) {
        if (lot.qty > internal::kQtyEpsilon) paid += open_entry_commission(lot);
    }
    return paid;
}

double source::PineStrategyHost::signed_position_size() const {
    // A close that fills at its call can keep the script's view of the position
    // at its value from before the close for the rest of that bar's calculation.
    // That view is for the run's own calculations. Once the run has finished,
    // none of them is left to read it, so a read then gets the real book.
    if (order_machine_decides || detail::run_kind(*this) == NativeLifecycleKind::Completed)
        return BacktestEngine::live_position_size();
    return scheduler_.script_position_view(bar_index_, position_side_, position_qty_);
}

double source::PineStrategyHost::script_mark_price(double price) const {
    const double tick = syminfo_mintick_;
    if (!std::isfinite(price) || !std::isfinite(tick) || !(tick > 0.0)) {
        return price;
    }
    const double ticks = price / tick;
    const double nearest = std::floor(ticks + 0.5);
    // On the grid up to the quotient's own rounding: the close itself.
    if (std::abs(ticks - nearest) <= 1e-9 * std::max(1.0, std::abs(ticks))) return price;
    return nearest * tick;
}

// The ONE reference price of a price-banded tick table (issue #1189): the
// price whose band gives a chart bar its syminfo.mintick and the tick of its
// tick-denominated offsets. It is the chart bar's open: the first price of the
// bar, the one its market orders fill at, and known at the bar's first
// callback in a batch run and in a stream alike. Change the choice here and
// nowhere else.
double source::PineStrategyHost::tick_band_reference_price(const Bar& bar) noexcept {
    return bar.open;
}

void source::PineStrategyHost::stage_tick_band(const Bar& bar) {
    if (syminfo_.tick_table.empty()) return;
    const double tick = syminfo_.tick_table.tick_at(tick_band_reference_price(bar));
    if (!(tick > 0.0) || tick == syminfo_mintick_) return;
    // The band moved: the one tick follows it, in the host and in the copy
    // the adapter's tick arithmetic reads.
    syminfo_.mintick = tick;
    syminfo_mintick_ = tick;
    adapter_.set_staged_configuration(staged_configuration());
}

void source::PineStrategyHost::freeze_script_position_view() {
    if constexpr (order_machine_decides) return;
    scheduler_.freeze_script_position_view(
        bar_index_, position_side_, position_qty_, pyramid_entries_);
}

void source::PineStrategyHost::clear_script_position_view() {
    scheduler_.clear_script_position_view();
}

void source::PineStrategyHost::hold_script_average_price(double average) {
    if constexpr (order_machine_decides) return;
    // Only a book the call left flat: any open lot keeps its own average.
    if (position_side_ != PositionSide::FLAT || !std::isfinite(average) || !(average > 0.0))
        return;
    position_entry_price_ = average;
    script_average_held_ = true;
}

void source::PineStrategyHost::release_script_average_price() noexcept {
    if (!script_average_held_) return;
    script_average_held_ = false;
    // reset_position_state_to_flat's value; a fill since the hold that
    // opened a position set its own average.
    if (position_side_ == PositionSide::FLAT) position_entry_price_ = 0.0;
}

const Series<double>& source::PineStrategyHost::source_series(const std::string& key) const {
    return scheduler_.source_series(key);
}

const Series<double>& source::PineStrategyHost::source_input_series(
        const std::string& key, const Series<double>& fallback) const {
    const auto found = inputs_.find(key);
    if (found == inputs_.end() || found->second.empty()) return fallback;
    try {
        return scheduler_.source_series(found->second);
    } catch (const std::invalid_argument&) {
        return fallback;
    }
}

double source::PineStrategyHost::live_position_size() const {
    if constexpr (order_machine_decides) return BacktestEngine::live_position_size();
    return detail::run_position(*this).signed_units;
}

NativePhysicalPosition source::PineStrategyHost::physical_position() const {
    // The link has already priced and counted the position. Summing the
    // displayed lot sizes here would give the script a second balance.
    if constexpr (order_machine_decides)
        return {BacktestEngine::live_position_size(), position_entry_price_, pyramid_entries_.size()};
    return NativeStrategyHost::physical_position();
}

int source::PineStrategyHost::pending_order_count() const {
    return pending_intent_view().size();
}

MarketAdmissionJournal& source::PineStrategyHost::market_admission_journal() {
    return adapter_.admission_journal;
}

const MarketAdmissionJournal& source::PineStrategyHost::market_admission_journal() const {
    return adapter_.admission_journal;
}

std::vector<admission::Field> source::PineStrategyHost::market_admission_fields() const {
    std::vector<admission::Field> fields;
    adapter_.admission_journal.reflect("journal", [&](const admission::Field& field) {
        fields.push_back(field);
    });
    return fields;
}

int source::PineStrategyHost::probe_fill_qty(
        int index, double fill_price, double* qty, int* close_only, int* partition) const {
    return pending_intent_view().probe_fill_qty(index, fill_price, qty, close_only, partition);
}

int source::PineStrategyHost::pending_order_level_resolved(int index) const {
    return pending_intent_view().level_resolved(index);
}

int source::PineStrategyHost::pending_order_effective_levels(
        int index, double* stop, double* limit, double* trail_activation) const {
    return pending_intent_view().effective_levels(index, stop, limit, trail_activation);
}

const PendingIntentView& source::PineStrategyHost::pending_intent_view() const noexcept {
    return adapter_.pending_intent_view();
}

int source::PineStrategyHost::short_seed_collision_role_v1(
        native_order::RequestHandle handle) const noexcept {
    return adapter_.short_seed_collision_role_v1(std::move(handle));
}

void source::PineStrategyHost::enable_pine_intraday_cap() {
    adapter_.enable_intraday_cap();
}

void source::PineStrategyHost::attach_pine_execution_adapter() {
    adapter_.attach_execution_adapter();
    // Generated constructors attach the source execution bridge before their
    // risk statements and metadata arrive.  The intraday-cap configuration is
    // part of that same source-policy attachment; leaving it detached makes a
    // later max_intraday_filled_orders declaration silently inert.
    adapter_.enable_intraday_cap();
}

void source::PineStrategyHost::set_syminfo_metadata(
        const std::string& key, double value) {
    if (key == "session_legs") {
        guard_native_mutation("set_syminfo_metadata");
        adapter_.session_flags_per_leg_ = value == 1.0;
        return;
    }
    if (key == "report_terminal_quote_time_ms") {
        if (NativeExecutionConsumer::selected_query_closed(*this)) {
            throw SelectedWindowQueryAfterSeal();
        }
        report_quote_time_ms_ = std::isfinite(value) && value >= 0.0
            && value <= 9007199254740991.0 && std::floor(value) == value
            ? static_cast<std::int64_t>(value) : -1;
        return;
    }
    if (key == "report_terminal_quote_close") {
        if (NativeExecutionConsumer::selected_query_closed(*this)) {
            throw SelectedWindowQueryAfterSeal();
        }
        report_quote_close_ = std::isfinite(value) && value > 0.0
            ? value : std::numeric_limits<double>::quiet_NaN();
        return;
    }
    // Malformed origins are a no-op even for the generic metadata store.
    if (key == "series_origin_ms" && (!std::isfinite(value) || value <= 0.0))
        return;
    BacktestEngine::set_syminfo_metadata(key, value);
    // TradingView's symbol calendar (set_symbol_calendar) over the C ABI:
    // "symbol_calendar_days" = N, then "symbol_calendar_open:<i>" and
    // "symbol_calendar_close:<i>" for i < N, installed (and the days consumed)
    // when the run begins. A count that is not a number >= 0 removes the
    // calendar; a day key whose index is not a decimal number is no day.
    if (key.compare(0, 16, "symbol_calendar_") == 0) {
        if (key == "symbol_calendar_days") {
            if (std::isfinite(value) && value >= 0.0 && value <= 1e9) {
                symbol_calendar_days_ = std::llround(value);
            } else {
                symbol_calendar_days_ = -1;
                symbol_calendar_opens_.clear();
                symbol_calendar_closes_.clear();
                symbol_calendar_.clear();
            }
        }
        for (const auto& [prefix, days] : {std::pair<const char*, std::map<long long, double>*>{
                                               "symbol_calendar_open:", &symbol_calendar_opens_},
                                           {"symbol_calendar_close:", &symbol_calendar_closes_}}) {
            const std::size_t n = std::char_traits<char>::length(prefix);
            if (key.size() <= n || key.size() - n > 9 || key.compare(0, n, prefix) != 0) continue;
            long long index = 0;
            bool digits = true;
            for (std::size_t i = n; i < key.size(); ++i) {
                if (key[i] < '0' || key[i] > '9') {
                    digits = false;
                    break;
                }
                index = index * 10 + (key[i] - '0');
            }
            if (digits) (*days)[index] = value;
        }
        return;
    }
    if (key == "bar_index_offset") {
        scheduler_.set_bar_index_offset(std::isfinite(value)
            ? static_cast<int>(std::llround(value)) : 0);
    }
    // The scheduler reads the origin from metadata when a run starts.
    // Its declaration also enables both warmup contexts until a raw key overrides one.
    if (key == "series_origin_ms" && std::isfinite(value) && value > 0.0) {
        chart_ema_na_warmup_ = true;
        security_range_start_na_warmup_ = true;
        security_range_start_ms_ = static_cast<int64_t>(std::llround(value));
    }
    if (key == "security_range_start_na_warmup") {
        if (std::isfinite(value) && value > 0.0) {
            security_range_start_na_warmup_ = true;
            security_range_start_ms_ = static_cast<int64_t>(std::llround(value));
        } else {
            security_range_start_na_warmup_ = false;
            security_range_start_ms_ = 0;
        }
    }
    if (key == "chart_ema_na_warmup")
        chart_ema_na_warmup_ = std::isfinite(value) && value > 0.0;
    if (key == "security_chart_only_range")
        security_chart_only_range_ = std::isfinite(value) && value > 0.0;
    if (key == "historical_security_lookahead_projection") {
        if (std::isfinite(value)) {
            historical_security_lookahead_projection_ = value > 0.0;
            historical_security_lookahead_projection_explicit_ = true;
        } else {
            historical_security_lookahead_projection_ = true;
            historical_security_lookahead_projection_explicit_ = false;
        }
    }
    if (key == "margin_long" && config_.margin_long == 100.0)
        config_.margin_long = (std::isfinite(value) && value > 0.0) ? value : 100.0;
    if (key == "margin_short" && config_.margin_short == 100.0)
        config_.margin_short = (std::isfinite(value) && value > 0.0) ? value : 100.0;
    if (key == "backtest_fill_limits_assumption") {
        if (std::isfinite(value) && value >= 0.0) {
            const double max_int = static_cast<double>(std::numeric_limits<int>::max());
            config_.backtest_fill_limits_assumption = value >= max_int
                ? std::numeric_limits<int>::max()
                : static_cast<int>(std::llround(value));
        } else {
            std::fprintf(stderr,
                         "pineforge: warning: backtest_fill_limits_assumption=%.17g clamped to 0\n",
                         value);
            config_.backtest_fill_limits_assumption = 0;
        }
    }
    adapter_.set_configuration(config_);
    adapter_.priority.metadata(key, value);
    adapter_.cap.metadata(key, value);
}

bool source::PineStrategyHost::set_report_terminal_quote(std::int64_t time_ms, double close) {
    if (NativeExecutionConsumer::selected_query_closed(*this) || time_ms < 0
        || time_ms > 9007199254740991LL || !std::isfinite(close) || close <= 0.0) return false;
    report_quote_time_ms_ = time_ms;
    report_quote_close_ = close;
    return true;
}

void source::PineStrategyHost::clear_report_terminal_quote() {
    if (NativeExecutionConsumer::selected_query_closed(*this)) {
        throw SelectedWindowQueryAfterSeal();
    }
    report_quote_time_ms_ = -1;
    report_quote_close_ = std::numeric_limits<double>::quiet_NaN();
}

int source::PineStrategyHost::observe_last_bar_dual_entry_path_v1() const {
    return pending_intent_view().last_bar_dual_entry_path();
}

int source::PineStrategyHost::observe_pending_count_v1() const {
    return pending_intent_view().size();
}

int source::PineStrategyHost::observe_pending_copy_v1(
        int index, pf_pending_order_v1_t* out) const {
    return pending_intent_view().copy_v1(index, out);
}

int source::PineStrategyHost::observe_probe_fill_qty(
        int index, double fill_price, double* qty, int* close_only, int* partition) const {
    return pending_intent_view().probe_fill_qty(index, fill_price, qty, close_only, partition);
}

int source::PineStrategyHost::observe_pending_level_resolved(int index) const {
    return pending_intent_view().level_resolved(index);
}

int source::PineStrategyHost::observe_pending_effective_levels(
        int index, double* stop, double* limit, double* trail_activation) const {
    return pending_intent_view().effective_levels(index, stop, limit, trail_activation);
}

double source::PineStrategyHost::observe_trail_best_price_v1() const {
    return adapter_.pending_intent_view().trail_best_price();
}

void source::PineStrategyHost::adapter_label_bracket_trades(
        const native_order::ExecutionAppliedEvent& event, bool from_bracket) {
    // ab9714be pine_fills.cpp:6232-6252: every trade row emitted by a real
    // strategy.exit leg carries the bracket cause; strategy.close and
    // close_all requests remain script closes.
    for (std::size_t offset = 0; offset < event.closed_trade_count; ++offset) {
        const std::size_t index = event.first_trade_index + offset;
        if (index >= trades_.size()) continue;
        adapter_.invalidate_exit_group(index); trades_.modify(index, [&](Trade& trade) { trade.exit_from_bracket = from_bracket; });
    }
}

bool source::PineStrategyHost::adapter_has_open_entry_id(
        const std::string& id) const {
    return std::any_of(pyramid_entries_.begin(), pyramid_entries_.end(),
        [&](const PyramidEntry& row) { return row.entry_id == id && row.qty > 0.0; });
}

const std::vector<source::PineStrategyHost::FixtureIntentRow>&
source::PineStrategyHost::source_pending_view() const {
    source_pending_view_cache_.clear();
    source_pending_view_cache_.reserve(adapter_.pending_same_bar_commands_.size()
        + adapter_.pending_entries_.size() + adapter_.pending_bracket_legs_.size()
        + adapter_.pending_coof_requests_.size()
        + adapter_.delayed_market_orders_.size()
        + adapter_.source_shadow_pending_.size() + adapter_.live_handles_.size());
    const auto append = [&](const PlacementSnapshot& snapshot, const std::string& label) {
        FixtureIntentKind type = FixtureIntentKind::MARKET;
        switch (snapshot.family) {
        case PineOrderFamily::Close:
        case PineOrderFamily::CloseAll:
        case PineOrderFamily::ExitLimit:
        case PineOrderFamily::ExitStop:
        case PineOrderFamily::ExitTrail:
        case PineOrderFamily::Margin:
        case PineOrderFamily::Risk:
            type = FixtureIntentKind::EXIT;
            break;
        case PineOrderFamily::Order:
            type = FixtureIntentKind::RAW_ORDER;
            break;
        case PineOrderFamily::Entry:
            break;
        }
        FixtureIntentRow row;
        row.id = snapshot.family == PineOrderFamily::Close
            ? "__close__" + snapshot.source_id
            : (snapshot.frozen_market_targeted_close ? label : snapshot.source_id);
        row.type = type;
        const bool default_stop = snapshot.family == PineOrderFamily::Entry
            && !std::isfinite(snapshot.exit_levels.limit)
            && std::isfinite(snapshot.exit_levels.stop)
            && std::isnan(snapshot.requested_qty)
            && config_.default_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
            && config_.default_qty_value <= 100.0;
        const double absent = std::numeric_limits<double>::quiet_NaN();
        row.default_stop_placement_qty = default_stop ? snapshot.sizing.frozen_units : absent;
        row.default_stop_sizing_price = snapshot.sizing.price;
        row.frozen_market_own_units = snapshot.frozen_market_own_units;
        row.frozen_market_transaction_units = snapshot.frozen_market_transaction_units;
        row.from_entry = snapshot.from_entry;
        row.is_long = snapshot.is_long;
        row.qty = snapshot.family == PineOrderFamily::Close
            ? snapshot.requested_qty
            : (std::isfinite(snapshot.projection_remaining_qty)
                ? snapshot.projection_remaining_qty : snapshot.requested_qty);
        row.qty_percent = snapshot.qty_percent;
        row.created_bar = snapshot.projection_created_bar;
        row.created_seq = static_cast<std::int64_t>(snapshot.source_sequence);
        row.incarnation = snapshot.source_sequence;
        row.over_pyramiding_cap_at_placement = snapshot.projection_over_pyramiding;
        row.paired_flat_market_peer_seq = 0;
        row.paired_flat_market_transaction_qty = std::numeric_limits<double>::quiet_NaN();
        row.frozen_default_qty = default_stop ? absent : snapshot.sizing.frozen_units;
        row.default_stop_placement_equity = default_stop
            ? snapshot.projection_default_stop_equity : absent;
        row.default_stop_placement_signal_close = default_stop
            ? snapshot.projection_default_stop_signal_close : absent;
        row.affordability_placement_equity = snapshot.projection_affordability_equity;
        row.market_admission = snapshot.market_admission;
        if (!row.market_admission.observation()
            && snapshot.family == PineOrderFamily::Entry
            && snapshot.frozen_market_instruction
            && std::isfinite(snapshot.requested_qty)) {
            auto observation = std::make_shared<admission::CommandObservation>();
            observation->command = snapshot.command_ordinal;
            observation->kind = admission::CommandKind::Entry;
            observation->birth = snapshot.birth.cause() == OrderBirthCause::Unattributed
                ? OrderBirth::chart_evaluation(source_bar_index_, current_bar_.timestamp)
                : snapshot.birth;
            observation->id = snapshot.source_id;
            observation->requested_quantity = snapshot.requested_qty;
            observation->quantity_type = snapshot.qty_type;
            observation->buy = snapshot.is_long;
            observation->prices = {snapshot.exit_levels.limit, snapshot.exit_levels.stop};
            observation->oca_name = snapshot.oca_name;
            observation->oca_type = snapshot.oca_type;
            auto& configuration = observation->configuration;
            configuration.process_on_close = config_.process_orders_on_close;
            configuration.calc_on_fills = config_.calc_on_order_fills;
            configuration.slippage = config_.slippage;
            configuration.pyramiding = config_.pyramiding;
            configuration.default_quantity_type = config_.default_qty_type;
            configuration.default_quantity_value = config_.default_qty_value;
            configuration.long_margin = config_.margin_long;
            configuration.short_margin = config_.margin_short;
            configuration.commission_value = config_.commission_value;
            configuration.commission_type = config_.commission_type;
            configuration.pointvalue = staged_configuration().syminfo.pointvalue;
            configuration.fx = snapshot.sizing.fx;
            configuration.quantity_step = staged_configuration().quantity_grid
                ? *staged_configuration().quantity_grid : 0.0;
            configuration.mintick = staged_configuration().syminfo.mintick;
            observation->bar = source_bar_index_;
            observation->placement_side = static_cast<int>(PositionSide::FLAT);
            observation->placement_cycle = snapshot.placement_cycle();
            observation->held_quantity = 0.0;
            observation->held_entries = 0;
            observation->realized_equity = snapshot.sizing.equity;
            observation->placement_equity = snapshot.sizing.equity;
            observation->signal_close = snapshot.sizing.price;
            observation->quantized_fixed_quantity =
                snapshot.frozen_market_own_units;
            observation->original_sizing = admission::SizingObservation{
                snapshot.requested_qty, snapshot.sizing.equity,
                snapshot.sizing.price, snapshot.sizing.mark, snapshot.sizing.fx};
            row.market_admission.bind(std::move(observation));
        }
        source_pending_view_cache_.push_back(std::move(row));
    };
    for (const auto& command : adapter_.pending_same_bar_commands_) {
        // ab9714be strategy.close under process_orders_on_close is held in the
        // same-bar close accumulator until the callback returns; the legacy
        // pending_orders_ observer therefore sees the two entry commands but
        // not that staged close during the source body.
        if (adapter_.process_orders_on_close()
            && command.snapshot.family == PineOrderFamily::Close
            && !command.snapshot.birth.at_terminal_fill()) {
            continue;
        }
        append(command.snapshot, command.request.label);
    }
    for (const auto& pending : adapter_.pending_entries_)
        append(pending.snapshot, pending.request.label);
    for (const auto& delayed : adapter_.delayed_market_orders_)
        append(delayed.snapshot, delayed.request.label);
    for (const auto& leg : adapter_.pending_bracket_legs_)
        append(leg.snapshot, leg.request.label);
    for (const auto& pending : adapter_.pending_coof_requests_)
        append(pending.snapshot, pending.request.label);
    for (const auto& shadow : adapter_.source_shadow_pending_)
        append(shadow.snapshot, shadow.label);
    for (const auto& handle : adapter_.live_handles_) {
        const auto found = adapter_.placement_.find(handle.incarnation);
        if (found == adapter_.placement_.end()) continue;
        if (adapter_.process_orders_on_close()
            && found->second.family == PineOrderFamily::Close
            && found->second.projection_created_bar
                == source_bar_index_ + scheduler_.chart_prefix_bars()
            && !found->second.birth.at_terminal_fill()) {
            continue;
        }
        append(found->second, found->second.source_id);
    }
    return source_pending_view_cache_;
}

void source::PineStrategyHost::source_stream_entry_comment(
        const PyramidEntry&, std::string&) const {}

void source::PineStrategyHost::project_short_seed_report_rows(
        const native_order::ExecutionAppliedEvent& event) {
    const ShortSeedPlan plan = adapter_.short_seed_;
    if (!plan.report_swap_pending || event.closed_trade_count == 0
        || event.handle() == plan.final_short) {
        return;
    }
    std::optional<PlacementSnapshot> placement_snapshot;
    if (const auto placement = adapter_.placement_.find(event.handle().incarnation);
        placement != adapter_.placement_.end()) {
        placement_snapshot = placement->second;
    }
    if (!placement_snapshot || placement_snapshot->family != PineOrderFamily::Close
        || (placement_snapshot->from_entry != plan.seed_id
            && placement_snapshot->source_id != plan.seed_id)) {
        return;
    }
    for (std::size_t index = trades_.base(); index < trades_.size(); ++index) {
        Trade trade = trades_[index];
        if (trade.entry_incarnation == plan.materialize_long.incarnation
            && trade.entry_id == plan.materialize_label) {
            trade.entry_incarnation = plan.final_short.incarnation;
            adapter_.invalidate_exit_group(index); trades_.replace(index, trade);
        }
    }
    const std::size_t begin = event.first_trade_index;
    const std::size_t end = begin + event.closed_trade_count;
    for (std::size_t index = begin; index < end && index < trades_.size(); ++index) {
        if (trades_[index].entry_incarnation == plan.final_short.incarnation
            && trades_[index].entry_id == plan.final_short_id) {
            adapter_.invalidate_exit_group(index); trades_.modify(index, [&](Trade& row) {
                row.entry_incarnation = plan.materialize_long.incarnation;
            });
        }
    }
    adapter_.short_seed_.report_swap_pending = false;
}

void source::PineStrategyHost::scheduler_prepare_script_run(
        PineScheduler::InputView bars, bool static_eligible,
        int expected_script_bars, bool script_bar_geometry) {
    if (const auto state = native_state(); state.spec) {
        input_tf_ = state.spec->timeframe_undetected ? "" : state.spec->input_tf;
        script_tf_ = state.spec->timeframe_undetected ? "" : state.spec->script_tf;
        script_tf_seconds_ = internal::tf_to_clock_seconds(script_tf_);
    }
    const Bar* const data = bars.empty() ? nullptr : bars.data();
    // A batch preparation fills the script's static TA cache: it seeds as the bar callback does.
    const bool seeding = static_eligible ? chart_ema_na_warmup_ : ta::ema_na_warmup_flag();
    internal::AmbientEmaSeedingScope preparation_seeding(nullptr, seeding);
    prepare_script_run(data, static_cast<int>(bars.size()), static_eligible);
    last_bar_index_ = expected_script_bars - 1; last_bar_time_ = bars.empty() ? 0 : bars.back().timestamp;
    apply_realtime_tail_horizon(data, static_cast<int>(bars.size()), script_bar_geometry);
    source_last_bar_index_ = last_bar_index_;
}

thread_local const source::PineStrategyHost* source::PineRuntimeSecurityScope::owner_ = nullptr;
thread_local source::PineStrategyHost* source::PineRuntimeSecurityScope::mutable_owner_ = nullptr;
thread_local source::PineRuntimeSecurityCursor* source::PineRuntimeSecurityScope::cursor_ = nullptr;

source::PineRuntimeSecurityScope::PineRuntimeSecurityScope(
        const PineStrategyHost& owner, PineRuntimeSecurityCursor& cursor) noexcept
    : previous_owner_(owner_), previous_mutable_owner_(mutable_owner_),
      previous_cursor_(cursor_) {
    owner_ = &owner;
    mutable_owner_ = const_cast<PineStrategyHost*>(&owner);
    cursor_ = &cursor;
}
source::PineRuntimeSecurityScope::~PineRuntimeSecurityScope() {
    owner_ = previous_owner_;
    mutable_owner_ = previous_mutable_owner_;
    cursor_ = previous_cursor_;
}
const source::PineRuntimeSecurityCursor* source::PineRuntimeSecurityScope::current(
        const PineStrategyHost& owner) noexcept {
    return owner_ == &owner ? cursor_ : nullptr;
}
source::PineStrategyHost* source::PineRuntimeSecurityScope::current_owner() noexcept {
    return mutable_owner_;
}

source::PineRequestCallerScope::PineRequestCallerScope(
        PineStrategyHost& host, std::uint64_t caller,
        std::uint64_t chart_caller) noexcept
    : host_(host), previous_caller_(host.request_active_caller_),
      previous_chart_caller_(host.request_active_chart_caller_) {
    host_.set_request_caller_scope(caller, chart_caller);
}

source::PineRequestCallerScope::~PineRequestCallerScope() {
    host_.set_request_caller_scope(previous_caller_, previous_chart_caller_);
}

source::PineRequestDeliveryScope::PineRequestDeliveryScope(
        PineStrategyHost& host, int sec_id,
        const PineRequestDelivery& delivery, std::int64_t body_open_ms)
    : host_(host) {
    PineStrategyHost::RequestDeliveryFrame frame;
    host_.set_static_request_delivery(frame, sec_id, delivery, body_open_ms);
    host_.request_delivery_stack_.push_back(frame);
}

source::PineRequestDeliveryScope::PineRequestDeliveryScope(
        PineStrategyHost& host, const PineRuntimeSecurityCursor& cursor,
        const PineRequestDelivery& delivery, std::int64_t body_open_ms)
    : host_(host) {
    host_.push_request_delivery(cursor, delivery, body_open_ms);
}

source::PineRequestDeliveryScope::~PineRequestDeliveryScope() {
    host_.pop_request_delivery();
}

#ifndef NDEBUG
// Declared in pine_host_reads.hpp for the control that reads them.
thread_local std::uint64_t source::detail::request_caller_lookups_for_test = 0;
thread_local std::uint64_t source::detail::request_caller_insertions_for_test = 0;
thread_local std::uint64_t source::detail::static_delivery_sets_for_test = 0;
thread_local std::uint64_t source::detail::static_caller_appends_for_test = 0;
thread_local bool source::detail::force_static_delivery_setter_for_test = false;
#endif

bool source::PineStrategyHost::RequestCallerIds::same_series(
        const RequestCallerKey& a, const RequestCallerKey& b) noexcept {
    return a.kind == b.kind && a.first == b.first && a.third == b.third
        && a.occurrence == b.occurrence && a.text == b.text;
}

std::uint64_t source::PineStrategyHost::RequestCallerIds::caller_at(
        const RequestCallerKey& first, const Run& run, std::int64_t second) noexcept {
    const std::uint64_t offset = static_cast<std::uint64_t>(second)
        - static_cast<std::uint64_t>(first.second);
    return run.caller + offset * run.stride;
}

// Counts the catalogs built and cleared on any thread. A hint taken under an
// earlier count may name released rows, so it is never read again.
// (<atomic> comes with pineforge/engine.hpp.)
std::atomic<std::uint64_t> source::PineStrategyHost::RequestCallerIds::generation_{1};

// Per entry: the row at or before the last key this thread placed (`at`), the
// row after it (`next`), and the row count at which the two were neighbours.
// A catalog releases rows only all at once and never changes a key, so `at`
// stays one of its rows for the whole generation.
struct source::PineStrategyHost::RequestCallerIds::Hint {
    static constexpr std::size_t entries = 13;
    // One entry per key kind below 5; the requested bodies (kinds 5 and 6)
    // spread over the other eight by site or instance. Two keys that share
    // an entry only cost a search.
    static std::size_t entry(std::uint8_t kind, std::int64_t first) noexcept {
        return kind < 5 ? kind : 5 + (static_cast<std::uint64_t>(first) & 7);
    }
    using Position = decltype(RequestCallerIds::runs_)::iterator;
    const RequestCallerIds* owner = nullptr;
    std::uint64_t generation = 0;
    bool known[entries] = {};
    std::size_t rows[entries] = {};
    Position at[entries], next[entries];
};

source::PineStrategyHost::RequestCallerIds::Hint&
source::PineStrategyHost::RequestCallerIds::hint() noexcept {
    static thread_local Hint mine;
    return mine;
}

void source::PineStrategyHost::RequestCallerIds::retire() noexcept {
    generation_.fetch_add(1, std::memory_order_relaxed);
}

// This thread's hint when its two rows are neighbours with `key` between
// them (at <= key < next), so `next` is upper_bound(key) and `at` is the row
// before it. Null when the ordinary search has to run.
source::PineStrategyHost::RequestCallerIds::Hint*
source::PineStrategyHost::RequestCallerIds::bracket(
        const RequestCallerKey& key) const noexcept {
    Hint& mine = hint();
    const std::size_t index = Hint::entry(key.kind, key.first);
    if (mine.owner != this || !mine.known[index]
        || mine.generation != generation_.load(std::memory_order_relaxed))
        return nullptr;
    if (mine.rows[index] != runs_.size()) {
        // A row was added since: read the row after `at` again.
        mine.next[index] = std::next(mine.at[index]);
        mine.rows[index] = runs_.size();
    }
    const auto following = mine.next[index];
    if (key < mine.at[index]->first
        || (following != runs_.end() && !(key < following->first)))
        return nullptr;
    return &mine;
}

std::optional<std::uint64_t> source::PineStrategyHost::RequestCallerIds::find(
        const RequestCallerKey& key) const noexcept {
    auto covering = runs_.end();
    if (const Hint* placed = bracket(key)) {
        covering = placed->at[Hint::entry(key.kind, key.first)];
    } else {
#ifndef NDEBUG
        ++detail::request_caller_lookups_for_test;
#endif
        auto next = runs_.upper_bound(key);
        if (next == runs_.begin()) return std::nullopt;
        covering = std::prev(next);
    }
    if (!same_series(covering->first, key) || key.second > covering->second.last)
        return std::nullopt;
    return caller_at(covering->first, covering->second, key.second);
}

bool source::PineStrategyHost::RequestCallerIds::append_static_next(
        int sec_id, std::int64_t slot, std::int64_t phase,
        std::uint64_t caller) noexcept {
#ifndef NDEBUG
    ++detail::static_caller_appends_for_test;
#endif
    // The rightmost run needs no hint: no later key can overlap it.
    if (runs_.empty()) return false;
    auto row = std::prev(runs_.end());
    constexpr std::uint8_t kind = 5;
    if (row->first.kind != kind || row->first.first != sec_id) {
        Hint& mine = hint();
        const auto index = Hint::entry(kind, sec_id);
        if (mine.owner != this || !mine.known[index] || mine.rows[index] != runs_.size()
            || mine.generation != generation_.load(std::memory_order_relaxed))
            return false;
        const auto next = mine.next[index];
        if (next != runs_.end() && next->first.kind == kind && next->first.first == sec_id)
            return false;
        row = mine.at[index];
    }
    const RequestCallerKey& first = row->first;
    Run& run = row->second;
    if (first.kind != kind || first.first != sec_id || first.third != phase
        || first.occurrence != 0 || !first.text.empty() || slot - 1 != run.last
        || (run.stride != 1 && first.second != run.last)
        || caller != caller_at(first, run, run.last) + 1)
        return false;
    run.last = slot;
    run.stride = 1;
    return true;
}

source::PineStrategyHost::RequestCallerIds::StaticTail
source::PineStrategyHost::RequestCallerIds::static_run_tail(
        int site, std::int64_t slot, std::int64_t phase, std::uint64_t caller) noexcept {
    if (runs_.empty()) return {};
    auto row = std::prev(runs_.end());
    if (row->first.kind != 5 || row->first.first != site) {
        const auto* placed = bracket({5, site, slot, phase, 0, {}});
        if (!placed) return {};
        const auto index = Hint::entry(5, site);
        const auto next = placed->next[index];
        if (next != runs_.end() && next->first.kind == 5 && next->first.first == site)
            return {};
        row = placed->at[index];
    }
    const auto& first = row->first;
    auto& run = row->second;
    if (first.kind != 5 || first.first != site || first.third != phase ||
        first.occurrence != 0 || !first.text.empty() || run.last != slot ||
        (run.stride != 1 && first.second != slot) || caller_at(first, run, slot) != caller)
        return {};
    return {&run.last, &run.stride, generation_.load(std::memory_order_relaxed)};
}

void source::PineStrategyHost::RequestCallerIds::emplace(
        const RequestCallerKey& key, std::uint64_t caller) {
#ifndef NDEBUG
    ++detail::request_caller_insertions_for_test;
#endif
    Hint* const placed = bracket(key);
#ifndef NDEBUG
    if (placed == nullptr) ++detail::request_caller_lookups_for_test;
#endif
    const std::size_t index = Hint::entry(key.kind, key.first);
    auto next = placed ? placed->next[index] : runs_.upper_bound(key);
    // `at` now holds or precedes `key`, and `next` is the row after it.
    const auto remember = [&](decltype(next) at) {
        Hint& mine = hint();
        const auto generation =
            generation_.load(std::memory_order_relaxed);
        if (mine.owner != this || mine.generation != generation) {
            mine = Hint{};
            mine.owner = this;
            mine.generation = generation;
        }
        mine.known[index] = true;
        mine.at[index] = at;
        mine.next[index] = next;
        mine.rows[index] = runs_.size();
    };
    if (next != runs_.begin()) {
        const auto prior = placed ? placed->at[index] : std::prev(next);
        auto& entry = *prior;
        const RequestCallerKey& first = entry.first;
        Run& run = entry.second;
        if (same_series(first, key)) {
            if (key.second <= run.last) return;
            if (run.last != std::numeric_limits<std::int64_t>::max()
                && key.second == run.last + 1) {
                const std::uint64_t stride = first.second == run.last
                    ? caller - run.caller : run.stride;
                if (caller == caller_at(first, run, run.last) + stride) {
                    run.last = key.second;
                    run.stride = stride;
                    remember(prior);
                    return;
                }
            }
        } else if (first.kind == key.kind && first.first == key.first
                   && key.second <= run.last) {
            // A different suffix can sort between two occurrences of this
            // run. Split before inserting it, so logical traversal still has
            // exactly the original dictionary's key order.
            RequestCallerKey right = first;
            right.second = key.second;
            bool split = true;
            if (right < key) {
                if (right.second == run.last) split = false;
                else ++right.second;
            }
            if (split) {
                const Run tail{caller_at(first, run, right.second), run.last, run.stride};
                const std::int64_t left_last = right.second - 1;
                // Allocate the tail before changing the old run. A failed
                // insertion must retain every previously assigned identity.
                // The tail is now the row after `key`.
                next = runs_.emplace(std::move(right), tail).first;
                run.last = left_last;
            }
        }
    }
    // `next` is upper_bound(key), so the new row goes in without a search.
    const auto rows = runs_.size();
    const auto added = runs_.emplace_hint(next, key, Run{caller, key.second, 0});
    if (runs_.size() != rows) remember(added);
}

std::uint64_t source::PineStrategyHost::request_caller_id(
        const RequestCallerKey& key) {
    const auto found = request_caller_ids_.find(key);
    if (found) return *found;
    const std::uint64_t caller = request_next_caller_++;
    request_caller_ids_.emplace(key, caller);
    return caller;
}

// find(open_ms), answered from the last row when that settles it: a forward
// run asks for its newest chart bar or for a later one.
template <typename Rows>
static auto newest_or_find(Rows& rows, std::int64_t open_ms) {
    if (!rows.empty()) {
        const auto newest = std::prev(rows.end());
        if (newest->first == open_ms) return newest;
        if (newest->first < open_ms) return rows.end();
    }
    return rows.find(open_ms);
}

std::uint64_t source::PineStrategyHost::request_chart_caller_for(
        std::int64_t script_open_ms) {
    if (script_open_ms == std::numeric_limits<std::int64_t>::min()) return 0;
    auto found = newest_or_find(request_chart_callers_, script_open_ms);
    return found == request_chart_callers_.end() ? 0 : found->second.caller;
}

std::uint64_t source::PineStrategyHost::request_input_caller(
        const NativeInputContext& context) {
    if (pine_security_states_.empty() && foreign_security_sites_.empty()
        && !runtime_contexts().history_enabled()) return 0;
    auto chart_row = newest_or_find(
        request_chart_callers_, context.script_interval.open_ms);
    if (chart_row == request_chart_callers_.end()) {
        RequestCallerKey chart_key;
        chart_key.kind = 2; // chart caller admitted from a real input
        chart_key.first = context.script_interval.open_ms;
        chart_key.second = context.input_index;
        chart_key.third = context.input_interval.open_ms;
        RequestChartCaller record;
        record.caller = request_caller_id(chart_key);
        record.input_interval_index = context.input_index;
        record.close_ms = context.script_interval.last_traded_close_ms;
        chart_row = request_chart_callers_.emplace(
            context.script_interval.open_ms, record).first;
    } else {
        chart_row->second.input_interval_index = context.input_index;
        chart_row->second.close_ms = context.script_interval.last_traded_close_ms;
    }
    RequestCallerKey key;
    key.kind = 1; // accepted native input occurrence
    key.first = context.input_index;
    key.second = context.input_interval.open_ms;
    key.third = context.script_interval.open_ms;
    return request_caller_id(key);
}

std::uint64_t source::PineStrategyHost::request_input_caller(
        const NativeDecisionContext& context) {
    if (pine_security_states_.empty() && foreign_security_sites_.empty()
        && !runtime_contexts().history_enabled()) return 0;
    auto chart_row = newest_or_find(
        request_chart_callers_, context.script_interval.open_ms);
    if (chart_row == request_chart_callers_.end()) {
        RequestCallerKey chart_key;
        chart_key.kind = 2;
        chart_key.first = context.script_interval.open_ms;
        chart_key.second = context.coordinate.interval_index;
        chart_key.third = context.coordinate.input_interval_index;
        RequestChartCaller record;
        record.caller = request_caller_id(chart_key);
        record.interval_index = context.coordinate.interval_index;
        record.input_interval_index = context.coordinate.input_interval_index;
        record.close_ms = context.script_interval.last_traded_close_ms;
        chart_row = request_chart_callers_.emplace(
            context.script_interval.open_ms, record).first;
    } else {
        chart_row->second.input_interval_index =
            context.coordinate.input_interval_index;
        chart_row->second.close_ms = context.script_interval.last_traded_close_ms;
    }
    RequestCallerKey key;
    key.kind = 1;
    key.first = context.coordinate.input_interval_index;
    key.second = context.input_interval.open_ms;
    key.third = context.script_interval.open_ms;
    return request_caller_id(key);
}

std::uint64_t source::PineStrategyHost::request_body_caller(
        const NativeDecisionContext& context) {
    if (pine_security_states_.empty() && foreign_security_sites_.empty()
        && !runtime_contexts().history_enabled()) return 0;
    auto chart_row = newest_or_find(
        request_chart_callers_, context.script_interval.open_ms);
    if (chart_row == request_chart_callers_.end()) {
        RequestCallerKey chart_key;
        chart_key.kind = 2; // quiet/body caller with an actual coordinate
        chart_key.first = context.script_interval.open_ms;
        chart_key.second = context.coordinate.interval_index;
        chart_key.third = context.coordinate.input_interval_index;
        RequestChartCaller record;
        record.caller = request_caller_id(chart_key);
        record.interval_index = context.coordinate.interval_index;
        record.input_interval_index = context.coordinate.input_interval_index;
        record.close_ms = context.script_interval.last_traded_close_ms;
        chart_row = request_chart_callers_.emplace(
            context.script_interval.open_ms, record).first;
    } else {
        chart_row->second.interval_index = context.coordinate.interval_index;
        chart_row->second.input_interval_index =
            context.coordinate.input_interval_index;
        chart_row->second.close_ms = context.script_interval.last_traded_close_ms;
    }
    return chart_row->second.caller;
}

std::uint64_t source::PineStrategyHost::request_foreign_caller(
        int sec_id, std::int64_t delivered) {
    RequestCallerKey key;
    key.kind = 3; // foreign feed occurrence
    key.first = sec_id;
    key.second = delivered;
    return request_caller_id(key);
}

std::uint64_t source::PineStrategyHost::request_runtime_caller(
        std::uint64_t instance, std::uint64_t parent_caller) {
    return request_caller_id(request_runtime_caller_key(instance, parent_caller));
}

source::PineStrategyHost::RequestCallerKey
source::PineStrategyHost::request_runtime_caller_key(
        std::uint64_t instance, std::uint64_t parent_caller) const noexcept {
    RequestCallerKey key;
    key.kind = 4; // actual runtime instance in an actual enclosing body
    key.first = static_cast<std::int64_t>(instance);
    key.second = static_cast<std::int64_t>(parent_caller);
    const auto phase = detail::run_phase(*this);
    key.third = static_cast<std::int64_t>(phase);
    if (phase == NativeRunPhase::Realtime) {
        if (const auto* point = detail::callback_point(*this))
            key.occurrence = point->decision.coordinate.ordinal;
    }
    return key;
}

source::PineStrategyHost::RequestParentBinding
source::PineStrategyHost::request_runtime_parent(
        const PineRuntimeSecurityCursor& cursor) const noexcept {
    // A callback's requested slot is its nested body's identity, even if its
    // outer chart caller has not changed. Do not freeze this at construction.
    for (auto it = request_delivery_stack_.rbegin();
         it != request_delivery_stack_.rend(); ++it) {
        if (it->runtime_cursor == &cursor) continue;
        const std::string* timeframe = nullptr;
        if (it->runtime_cursor) {
            timeframe = &it->runtime_cursor->timeframe;
        } else {
            for (const auto& state : security_eval_states_) {
                if (state.sec_id == it->sec_id) {
                    timeframe = state.tf.empty() ? &script_tf_ : &state.tf;
                    break;
                }
            }
            if (timeframe == nullptr) {
                const auto foreign = foreign_security_sites_.find(it->sec_id);
                if (foreign != foreign_security_sites_.end())
                    timeframe = &foreign->second.tf;
            }
        }
        return {it->body_caller, it->body_open_ms, 0, true,
                it->delivery.replay || security_history_publication_replay_,
                timeframe};
    }
    const auto current = request_chart_callers_.find(current_bar_.timestamp);
    if (current != request_chart_callers_.end()
        && current->second.caller == request_active_chart_caller_
        && request_active_chart_caller_ != 0) {
        return {current->second.caller, current->first, current->second.close_ms,
                false, security_history_publication_replay_, &script_tf_};
    }
    for (const auto& entry : request_chart_callers_) {
        if (entry.second.caller == request_active_chart_caller_
            && request_active_chart_caller_ != 0) {
            return {entry.second.caller, entry.first, entry.second.close_ms,
                    false, security_history_publication_replay_, &script_tf_};
        }
    }
    return {};
}

bool source::PineStrategyHost::request_cursor_is_current(
        const PineRuntimeSecurityCursor& cursor) const noexcept {
    return cursor.request_owner_ == this
        && cursor.request_run_ == adapter_.run_counter_
        && cursor.request_instance != 0;
}

bool source::PineStrategyHost::request_historical_selection_allowed() const noexcept {
    return detail::run_phase(*this) != NativeRunPhase::Realtime;
}

bool source::PineStrategyHost::request_runtime_selection_allowed(
        const PineRuntimeSecurityCursor& cursor,
        const RequestParentBinding& parent) const noexcept {
    if (!cursor.request_selection_enabled || parent.caller == 0
        || parent.timeframe == nullptr || !request_historical_selection_allowed())
        return false;
    // These are the source-validated clocks. Keep malformed/undetected clocks
    // outside selection without changing their existing BASE validation.
    try {
        const int requested_seconds = internal::tf_to_clock_seconds(cursor.timeframe);
        const int calling_seconds = internal::tf_to_clock_seconds(*parent.timeframe);
        return requested_seconds > 0 && calling_seconds > requested_seconds
            && calling_seconds % requested_seconds == 0;
    } catch (const std::invalid_argument&) {
        return false;
    } catch (const std::out_of_range&) {
        return false;
    }
}

void source::PineStrategyHost::set_request_caller_scope(
        std::uint64_t caller, std::uint64_t chart_caller) noexcept {
    request_active_caller_ = caller;
    request_active_chart_caller_ = chart_caller;
}

void source::PineStrategyHost::set_static_request_delivery(RequestDeliveryFrame& frame,
        int sec_id, const PineRequestDelivery& delivery, std::int64_t body_open_ms) {
#ifndef NDEBUG
    ++detail::static_delivery_sets_for_test;
#endif
    std::uint64_t body_caller = 0;
    if (const auto slot = delivery.requested_slot; delivery.caller_valid && slot >= 0) {
        const auto phase = static_cast<std::int64_t>(detail::run_phase(*this));
        if (!delivery.replay && request_caller_ids_.append_static_next(sec_id, slot, phase, request_next_caller_)) {
            body_caller = request_next_caller_++;
        } else {
            body_caller = request_caller_id({5, sec_id, slot, phase, 0, {}}); // static body
        }
    }
    frame = {sec_id, nullptr, delivery, body_caller, body_open_ms};
}

void source::PineStrategyHost::push_request_delivery(
        const PineRuntimeSecurityCursor& cursor,
        const PineRequestDelivery& delivery, std::int64_t body_open_ms) {
    RequestDeliveryFrame frame;
    frame.runtime_cursor = &cursor;
    frame.delivery = delivery;
    frame.body_open_ms = body_open_ms;
    if (delivery.caller_valid && delivery.requested_slot >= 0) {
        RequestCallerKey key;
        key.kind = 6; // a live runtime instance's real requested body/phase
        key.first = static_cast<std::int64_t>(cursor.request_instance);
        key.second = delivery.requested_slot;
        key.third = static_cast<std::int64_t>(detail::run_phase(*this));
        frame.body_caller = request_caller_id(key);
    }
    request_delivery_stack_.push_back(frame);
}

void source::PineStrategyHost::pop_request_delivery() noexcept {
    if (!request_delivery_stack_.empty()) request_delivery_stack_.pop_back();
}

void source::PineStrategyHost::reset_request_delivery_state() noexcept {
    request_caller_ids_.clear();
    request_chart_callers_.clear();
    request_delivery_stack_.clear();
    request_next_caller_ = 1;
    request_next_runtime_instance_ = 1;
    request_active_caller_ = 0;
    request_active_chart_caller_ = 0;
    for (auto& entry : pine_security_states_) {
        PineSecurityEvalState& pine = entry.second;
        pine.selected_request_available = false;
        pine.last_request_delivery = {};
        pine.selected_request_delivery = {};
    }
}

std::string source::PineStrategyHost::runtime_security_timeframe(
        const std::string& selected) const {
    if (!selected.empty()) return selected;
    const auto* parent = PineRuntimeSecurityScope::current(*this);
    return parent ? parent->timeframe : script_tf_;
}

source::PineRuntimeSecurityCursor source::PineStrategyHost::make_runtime_security_cursor(
        const std::string& selected, bool lookahead, bool gaps, bool lower_array,
        bool heikinashi) const {
    if (input_tf_.empty())
        throw coded<std::runtime_error>(
            RunFailureCode::run_options_rejected, {{"option", "input_timeframe"}},
            "request.security cannot infer input timeframe; pass input_tf explicitly");
    const std::string timeframe = runtime_security_timeframe(selected);
    if (!native_calendar::parse_timeframe(timeframe)) {
        const char* api = lower_array ? "request.security_lower_tf" : "request.security";
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_invalid, {{"api", api}},
            std::string(api) + ": invalid timeframe literal '" + timeframe + "'");
    }
    PineRuntimeSecurityCursor cursor;
    cursor.timeframe = timeframe;
    const auto* parent = PineRuntimeSecurityScope::current(*this);
    cursor.chart_timeframe = parent ? parent->timeframe : script_tf_;
    cursor.timezone = syminfo_.timezone;
    cursor.session = syminfo_.session;
    cursor.lookahead_on = lookahead;
    cursor.gaps_on = gaps;
    cursor.lower_array = lower_array;
    cursor.heikinashi = heikinashi;
    const int requested_seconds = internal::tf_to_clock_seconds(timeframe);
    const int input_seconds = internal::tf_to_clock_seconds(input_tf_);
    const int chart_seconds = internal::tf_to_clock_seconds(cursor.chart_timeframe);
    if (lower_array && chart_seconds <= 0)
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_unsupported,
            {{"reason", "lower_tf_script_unknown"}},
            "request.security_lower_tf: script timeframe is unknown");
    if (lower_array && (requested_seconds <= 0 || requested_seconds >= chart_seconds))
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_unsupported,
            {{"reason", "lower_tf_not_finer_than_script"}, {"script_tf", script_tf_}},
            "request.security_lower_tf: requested timeframe must be finer than the chart timeframe");
    if (lower_array && chart_seconds % requested_seconds != 0)
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_unsupported,
            {{"reason", "lower_tf_not_divisor_of_script"}, {"script_tf", script_tf_}},
            "request.security_lower_tf: requested timeframe must evenly divide the chart timeframe");
    if (requested_seconds > 0 && input_seconds > 0 && requested_seconds < input_seconds) {
        if (lower_array) {
            cursor.subdivision = runtime_subdivision(input_tf_, timeframe);
            if (!cursor.subdivision)
                throw coded<std::runtime_error>(
                    RunFailureCode::request_timeframe_unsupported,
                    {{"reason", "lower_tf_not_divisor_of_input"}, {"input_tf", input_tf_}},
                    "request.security_lower_tf: requested timeframe is not an integer divisor of input");
        } else if (chart_seconds == -1 || input_seconds < chart_seconds) {
            cursor.no_loaded_bars = true;
        } else {
            throw coded<std::runtime_error>(
                RunFailureCode::request_timeframe_unsupported,
                {{"reason", "finer_than_input"}, {"input_tf", input_tf_}},
                "request.security: requested timeframe is finer than input; supply finer bars");
        }
    }
    cursor.aggregator = TimeframeAggregator(timeframe, input_tf_, cursor.timezone, cursor.session);
    apply_request_calendar(cursor.aggregator, timeframe);
    cursor.request_selection_enabled = lookahead && !gaps && !lower_array
        && !heikinashi && !cursor.no_loaded_bars && !cursor.subdivision;
    // The generated evaluator invokes feed before opening its callback's TLS
    // scope. Bind the real owner for the entire cursor/feed/read lifetime.
    cursor.request_owner_ = const_cast<PineStrategyHost*>(this);
    cursor.request_run_ = adapter_.run_counter_;
    cursor.request_instance = request_next_runtime_instance_++;
    return cursor;
}

std::uint64_t source::PineStrategyHost::runtime_security_frontier() const {
    const auto& service = runtime_contexts();
    if (service.active_context().serial) return service.callback_frontier();
    // A lazy seal may calculate the preceding chart bar after the next input
    // was admitted. Its timestamp is not part of that chart bar's frontier.
    return service.frontier_before(chart_time_close());
}

namespace source {
int64_t requested_range_start_ms(const std::string& chart_tf, int chart_seconds,
        const std::string& requested_tf, int64_t first_chart_ms, int64_t declared_ms);
}

void source::PineRuntimeSecurityCursor::feed(
        const RuntimeContextEvent& event, const Delivery& deliver,
        const std::function<void()>& begin_chart) {
    PineStrategyHost* const owner = request_owner_
        && request_owner_->request_cursor_is_current(*this) ? request_owner_ : nullptr;
    // A cursor with no host keeps the chart-start rules.
    const bool chart_start = request_owner_ == nullptr
        || request_owner_->chart_takes_pre_chart_rules();
    if (owner && chart_start && event.bar.timestamp < owner->security_first_chart_bar_ms_) return;
    const auto range_warmup = [&] {
        return owner && owner->security_range_start_na_warmup_ && !series_selected_timeframe;
    };
    // The enclosing body may change while the cursor survives. In particular,
    // nested requested slots and COOF re-entry are not construction metadata.
    const auto parent = owner ? owner->request_runtime_parent(*this)
                              : PineStrategyHost::RequestParentBinding{};
    parent_caller = parent.caller;
    caller = owner && parent.caller != 0
        ? owner->request_runtime_caller(request_instance, parent.caller) : 0;
    chart_caller = caller;
    const auto begin = [&] {
        if (owner == nullptr) {
            begin_chart();
            return;
        }
        PineRequestCallerScope caller_scope(*owner, caller, chart_caller);
        begin_chart();
    };
    const auto deliver_one = [&](const Bar& bar, bool complete) {
        if (owner == nullptr) {
            if (!chart_start) {
                deliver(bar, complete);
                return;
            }
            internal::AmbientEmaSeedingScope warmup(nullptr,
                PineStrategyHost::security_ema_na_warmup(series_selected_timeframe) || ta::ema_na_warmup_flag());
            deliver(bar, complete);
            return;
        }
        PineRequestCallerScope caller_scope(*owner, caller, chart_caller);
        PineRequestDelivery facts;
        facts.caller_valid = parent.caller != 0;
        facts.actual_complete = complete;
        facts.caller = caller;
        facts.requested_slot = requested_index;
        facts.replay = parent.replay;
        if (facts.replay) {
            facts.actual_complete = false;
            facts.replay_caller = facts.caller;
            facts.replay_slot = facts.requested_slot;
        }
        // Timestamps only check that this real completed slot belongs to the
        // active body; identity comes from instance + source parent/body/phase.
        // Catch-up from older bodies and a previous bucket's boundary tail
        // still execute CURRENT/TA/history, but cannot replace SELECTED.
        const bool belongs_to_parent = facts.caller_valid
            && (parent.requested_body
                ? parent.timeframe != nullptr
                    && !tf_change(parent.open_ms, bar.timestamp, *parent.timeframe,
                                  timezone, session)
                : bar.timestamp >= parent.open_ms && bar.timestamp < parent.close_ms);
        facts.eligible = owner->request_runtime_selection_allowed(*this, parent)
            && facts.caller_valid
            && facts.actual_complete && facts.requested_slot >= 0 && !facts.replay
            && belongs_to_parent
            && (!selected_request_available
                || selected_request_delivery.caller != facts.caller);
        // The runtime cursor has no BASE publication producer.
        const bool previous_selected = selected_request_available;
        const PineRequestDelivery previous_delivery = selected_request_delivery;
        if (facts.eligible) {
            selected_request_available = true;
            selected_request_delivery = facts;
        }
        try {
            PineRequestDeliveryScope delivery_scope(*owner, *this, facts, bar.timestamp);
            internal::AmbientEmaSeedingScope warmup(
                NativeExecutionConsumer::bound(*owner).pump_ambient(),
                chart_start ? PineStrategyHost::security_ema_na_warmup(series_selected_timeframe)
                    : range_warmup());
            deliver(bar, complete);
        } catch (...) {
            selected_request_available = previous_selected;
            selected_request_delivery = previous_delivery;
            throw;
        }
        last_request_delivery = facts;
    };
    if (prior_input == std::numeric_limits<std::int64_t>::min()
        || tf_change(prior_input, event.bar.timestamp, chart_timeframe, timezone, session)) {
        chart_open = event.bar.timestamp;
        sub_bar_index = 0;
        begin();
    }
    prior_input = event.bar.timestamp;
    if (no_loaded_bars) return;
    if (range_warmup()
        && aggregator.bucket_open_ms(event.bar.timestamp)
            < requested_range_start_ms(owner->script_tf_, owner->script_tf_seconds_,
                  timeframe, owner->security_first_chart_bar_ms_, owner->security_range_start_ms_))
        return;
    if (subdivision) {
        for (const auto& sub_bar : runtime_subdivide(event.bar, *subdivision)) {
            slot_new = true;
            ++requested_index;
            ta::BarContextScope context(requested_index, 0);
            deliver_one(sub_bar, true);
            ++sub_bar_index;
        }
        return;
    }
    const bool has_dates = owner && !owner->foreign_context_ && !owner->symbol_calendar().empty();
    const auto aggregate = [&] {
        if (!has_dates) return aggregator.feed(event.bar);
        const auto trading_days = owner->scoped_trading_days();
        return owner->aggregate_request_input(aggregator, event.bar, owner->input_tf_, timeframe,
            0, 0, !lookahead_on, owner->symbol_calendar(), timezone, session);
    }();
    const auto publish = [&](Bar bar, bool complete) {
        if (!complete && (lower_array || !lookahead_on)) return;
        slot_new = bar.timestamp != slot_open;
        slot_open = bar.timestamp;
        if (slot_new) ++requested_index;
        if (heikinashi) {
            const double close = (bar.open + bar.high + bar.low + bar.close) / 4.0;
            const double open = ha_seeded ? (ha_open + ha_close) / 2.0 : (bar.open + bar.close) / 2.0;
            bar.high = std::max(bar.high, std::max(open, close));
            bar.low = std::min(bar.low, std::min(open, close));
            bar.open = open; bar.close = close;
            if (complete) { ha_open = open; ha_close = close; ha_seeded = true; }
        }
        ta::BarContextScope context(requested_index, 0);
        deliver_one(bar, complete);
        if (lower_array) ++sub_bar_index;
    };
    if (aggregate.earlier_completion) publish(aggregate.earlier_completion->bar, true);
    publish(aggregate.bar, aggregate.is_complete);
}

// Live-runtime tail (spec §3.1): the horizon freeze of last_bar_index_ /
// last_bar_time_. Moved verbatim from src/engine_run.cpp (the source-runtime extraction); the
// geometry rules are documented on the declaration.
void source::PineStrategyHost::apply_realtime_tail_horizon(const Bar* bars, int n,
                                                  bool script_bar_geometry) {
    if (!realtime_tail_ || realtime_tail_horizon_bars_ <= 0 || n <= 0 || bars == nullptr) return;
    const int horizon = realtime_tail_horizon_bars_;
    last_bar_index_ = horizon - 1;
    const int64_t script_tf_ms =
        static_cast<int64_t>(script_tf_seconds_ > 0 ? script_tf_seconds_ : 0) * 1000;
    if (script_bar_geometry) {
        if (horizon <= n) {
            last_bar_time_ = bars[horizon - 1].timestamp;
        } else {
            last_bar_time_ = bars[n - 1].timestamp
                + static_cast<int64_t>(horizon - n) * script_tf_ms;
        }
    } else {
        last_bar_time_ = bars[0].timestamp
            + static_cast<int64_t>(horizon - 1) * script_tf_ms;
    }
}

void source::PineStrategyHost::scheduler_configure_security_evaluators() {
    configure_security_evaluators();
    prune_pine_security_states();
}

bool source::PineStrategyHost::scheduler_uses_aux_security_feed() const noexcept {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    return aux_security_feed_enabled();
#else
    return false;
#endif
}

namespace {

// N of an N-day timeframe ("2D", "8D"), 0 for any other.
int multi_day_count(const std::string& tf) {
    const auto parsed = native_calendar::parse_timeframe(tf);
    if (!parsed || parsed->unit() != native_calendar::TimeframeUnit::Day) return 0;
    return parsed->count() >= 2 ? parsed->count() : 0;
}

template <typename SecurityStates>
void capture_security_timeframe_warnings(
        BacktestEngine& host, const std::string& input_tf,
        const SecurityStates& states,
        const std::map<int, source::PineSecurityEvalState>& pine_states) noexcept {
    try {
        const auto input = native_calendar::parse_timeframe(input_tf);
        if (!input) return;
        auto& consumer = NativeExecutionConsumer::bound(host);
        for (const auto& state : states) {
            if (state.tf.empty()) continue;
            const auto pine = pine_states.find(state.sec_id);
            if (pine != pine_states.end()
                && (pine->second.lower_tf_array_requested || pine->second.lower_tf_requested
                    || pine->second.no_loaded_bars || pine->second.finer_feed_served)) {
                continue;
            }
            const auto requested = native_calendar::parse_timeframe(state.tf);
            if (!requested
                || native_calendar::compatibility(*input, *requested).pairing
                    != native_calendar::TimeframePairing::IndivisibleFixed) {
                continue;
            }
            std::string args = "{\"input_tf\":";
            internal::canonical_json::append_json_string(args, input_tf);
            args += ",\"requested_tf\":";
            internal::canonical_json::append_json_string(args, state.tf);
            args += ",\"sec_id\":";
            args += std::to_string(state.sec_id);
            args.push_back('}');
            consumer.record_run_warning(
                state.sec_id, "request_timeframe_not_multiple", std::move(args));
        }
        consumer.finish_run_warnings();
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(host);
    }
}

}  // namespace

std::shared_ptr<TimeframeAggregator::PeriodSource> source::PineStrategyHost::counted_date_source(
        MultiDayFeeds& feeds, const std::string& timeframe) const {
    // Beyond the dated roster the existing generator supplies the run's
    // partition. Inside it, a scheduled date counts even without a print.
    auto fallback = make_multi_day_period_source(feeds);
    const auto tf = native_calendar::parse_timeframe(timeframe);
    if (!fallback || symbol_calendar_.empty() || !session_flag_calendar_ || !tf) return fallback;
    using Source = TimeframeAggregator::PeriodSource;
    class CountedDates final : public Source {
    public:
        CountedDates(const OwnedAllocator<CountedDates>& allocation, const PineStrategyHost& host,
                     native_calendar::Timeframe tf, std::shared_ptr<Source> ordinary)
            : allocation_(allocation), host_(host), tf_(std::move(tf)), ordinary_(std::move(ordinary)) {}
        bool stamp_at(int64_t ms, int64_t& stamp, bool& last) override {
            int64_t next = 0;
            if (!listed(ms, stamp, next)) return ordinary_->stamp_at(ms, stamp, last);
            last = false;
            return true;
        }
        bool period_bounds(int64_t ms, int64_t& open, int64_t& next) override {
            return listed(ms, open, next) || ordinary_->period_bounds(ms, open, next);
        }
        int64_t last_stamp() const override { return ordinary_->last_stamp(); }
        std::size_t stamps_held() const override { return ordinary_->stamps_held(); }
        void observe_owned_storage(OwnedStorage& out) const override {
            if (!out.visit(*this)) return;
            allocation_.observe_owned_storage(out);
            if (!allocation_.contains(this, sizeof(*this)))
                out.incomplete(OwnedStorageUnsupported::allocator);
            observe_owned_members(out, tf_.literal());
            pineforge::observe_owned_storage(out, *ordinary_);
        }
    private:
        bool listed(int64_t ms, int64_t& open, int64_t& next) const {
            const auto& dates = host_.symbol_calendar();
            const auto it = std::upper_bound(dates.begin(), dates.end(), ms,
                [](int64_t t, const auto& row) { return t < row.first; });
            if (it == dates.begin()) return false;
            const auto& calendar = *host_.session_flag_calendar_;
            const auto bounds = dated_period(dates, (it - 1)->first, tf_,
                                             calendar.timezone(), calendar.literal());
            if (!bounds) return false;
            const auto after = std::lower_bound(it, dates.end(), bounds->close,
                [](const auto& row, int64_t end) { return row.first < end; });
            if (after == dates.end()) return false;
            open = bounds->open;
            next = after->first;
            return true;
        }
        OwnedAllocator<CountedDates> allocation_;
        const PineStrategyHost& host_;
        native_calendar::Timeframe tf_;
        std::shared_ptr<Source> ordinary_;
    };
    return multi_day_detail::make_owned<CountedDates>(*this, *tf, std::move(fallback));
}

void source::PineStrategyHost::scheduler_prepare_security_sequence(
        PineScheduler::InputView bars) {
    security_input_tf_ = input_tf_;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) security_input_tf_ = aux_security_input_tf_;
#endif
    validate_security_timeframes(security_input_tf_);
    capture_security_timeframe_warnings(
        *this, security_input_tf_, security_eval_states_, pine_security_states_);
    security_first_chart_bar_ms_ = bars.empty() ? 0 : bars.front().timestamp;
    // The installed calendar, if any, goes to the kernel on every run: it dates
    // the trading day of a "D" feed's final stamp, whatever the session (#1533).
    daily_stamp_calendar_ = symbol_calendar_;
    if (!bars.empty() && !symbol_calendar_.empty()
        && calendar_period_for(input_tf_) == CalendarPeriod::NONE
        && session_grid_policy::night_leg_first(syminfo_.session)
        && std::none_of(native_security_feeds_.begin(), native_security_feeds_.end(),
            [](const auto& feed) {
                return !feed.bars.empty()
                    && internal::native_feed_period(feed.tf) == internal::daily_feed_period;
            })) {
        internal::build_calendar_day_partition(
            chart_day_partition_, syminfo_.timezone, syminfo_.session, symbol_calendar_,
            cache_policy_for_run().feed_calendar_pages.capacity_bytes, report_scratch_directory());
    } else {
        prepare_chart_day_partition(
            bars.empty() ? nullptr : bars.data(), static_cast<int>(bars.size()));
    }
    const auto trading_days = scoped_trading_days();
    if (declare_security_sites_to_kernel()) {
        // The kernel registers the declared sites after this callback returns
        // and prepares their feeds itself (begin_timeframe_subscriptions).
        // The chart's day partition is the chart's, not a site's, and stays.
        security_next_input_ms_ = 0;
        security_calling_close_ms_ = 0;
        clear_historical_security_lookahead_projections();
        return;
    }
    init_security_eval_states_for_run(security_input_tf_);
    reset_request_delivery_state();
    prepare_native_security_feeds(
        bars.empty() ? nullptr : bars.data(), static_cast<int>(bars.size()),
        chart_takes_pre_chart_rules() ? std::optional<int64_t>(security_first_chart_bar_ms_)
                                      : std::nullopt);
    // An N-day request counts the calendar's trading dates. Without dates,
    // a listed feed gives the sessions and a quote stream counts weekdays.
    // The generator borrows the chart and auxiliary bars until the next
    // prepare rebuilds this aggregator.
    for (auto& state : security_eval_states_) {
        const int days = multi_day_count(state.tf);
        if (days == 0 || state.aggregator.calendar_period() != CalendarPeriod::DAY
            || state.aggregator.has_native_periods()) {
            continue;
        }
        MultiDayFeeds feeds;
        feeds.days = days;
        feeds.chart = bars.data();
        feeds.n_chart = static_cast<int>(bars.size());
        feeds.daily_chart = internal::tf_to_clock_seconds(input_tf_) == 86400;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (aux_security_feed_enabled()) {
            feeds.aux = aux_security_bars_.data();
            feeds.n_aux = aux_security_bars_.size();
        }
#endif
        feeds.tz = syminfo_.timezone;
        feeds.session = syminfo_.session;
        feeds.exchange_calendar = feed_defines_sessions(symbol_calendar_);
        if (auto partition = counted_date_source(feeds, state.tf))
            state.aggregator.set_native_period_source(std::move(partition));
    }
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) {
        prepare_aux_security_feed_ranges(
            bars.empty() ? nullptr : bars.data(), static_cast<int>(bars.size()), script_tf_);
    }
#endif
    prepare_historical_security_lookahead_projections(
        bars.empty() ? nullptr : bars.data(), static_cast<int>(bars.size()), input_tf_);
}

bool source::PineStrategyHost::security_sites_kernel_routed() const noexcept {
    // A foreign site's InstrumentFeed series is always the kernel's; the
    // same-symbol sites are routed exactly when the running spec names one of
    // theirs.
    const NativeRunSpec* spec = detail::run_spec(*this);
    if (spec == nullptr) return false;
    for (const auto& series : spec->subscriptions) {
        if (series.source != NativeSeriesSource::InstrumentFeed) return true;
    }
    return false;
}

bool source::PineStrategyHost::declare_security_sites_to_kernel() {
    std::vector<NativeTimeframeSubscription> declared;
    bool routed = same_symbol_sites_routable(declared);
    const std::size_t same_symbol = declared.size();
    // Lane XSYM-D: every foreign site that reads a feed is the kernel's,
    // declared after the same-symbol ones so theirs keep sec_id = index.
    prepare_foreign_security_sites(declared);
    if (declared.empty()) return false;
    if (declared.size() == same_symbol) {
        if (!declare_timeframe_subscriptions(std::move(declared))) return false;
    } else {
        auto result = declare_timeframe_subscriptions_result(declared);
        if (result.status != NativeSetupStatus::Applied && routed) {
            // The same-symbol sites stay on this host's own drive; the
            // foreign series have no other drive, so only their refusal is
            // final.
            declared.erase(declared.begin(),
                           declared.begin() + static_cast<std::ptrdiff_t>(same_symbol));
            foreign_security_series_.erase(
                foreign_security_series_.begin(),
                foreign_security_series_.begin() + static_cast<std::ptrdiff_t>(same_symbol));
            for (auto& entry : foreign_security_sites_) {
                if (entry.second.subscription >= 0)
                    entry.second.subscription -= static_cast<std::int64_t>(same_symbol);
            }
            routed = false;
            result = declare_timeframe_subscriptions_result(declared);
        }
        if (result.status != NativeSetupStatus::Applied) {
            RunFailureArgs refused{{"reason", "kernel_refused_series"}};
            if (const char* field = instrument_feed_field_name(result.validation.field))
                refused.emplace_back("field", field);
            throw coded<std::runtime_error>(
                RunFailureCode::symbol_feeds_refused, refused,
                "request.security: the kernel refused the symbol feed series (NativeRunSpecError "
                + std::to_string(static_cast<int>(result.validation.error)) + ", field "
                + std::to_string(static_cast<int>(result.validation.field)) + ")");
        }
    }
    // The kernel registers the routed sites, sec_id by index, after this
    // callback returns; the per-site table keeps their Pine semantics.
    if (routed) security_eval_states_.clear();
    return routed;
}

bool source::PineStrategyHost::same_symbol_sites_routable(
        std::vector<NativeTimeframeSubscription>& out) {
    // A request with a dated schedule runs in the source host's delivery
    // scope: its expression can read that interval's time_close().
    if (security_eval_states_.empty() || !symbol_calendar_.empty()) return false;
    // Run shapes with a Pine-only rule around the step: a stream feeds its
    // sites from realtime prints (the kernel takes confirmed bars only); an
    // aggregated chart or the bar magnifier can hold an input back until the
    // calling bar's callback has run (PineScheduler::input's deferrals); the
    // auxiliary slice is fed per chart bar. The range-start cut, a requested
    // bucket opening before the first chart bar, and explicit or active
    // default historical lookahead projections can skip or reshape inputs.
    // An unset default projection does not veto runs with no eligible site
    // (lookahead_on sites are also kept on the adapter by the per-site check below).
    if (stream_warmup_mode_ || scheduler_.bar_magnifier_enabled()) return false;
    // A declared chart-only range window seeds its requested ta.ema in the adapter's own step.
    if (security_range_start_na_warmup_
        || (historical_security_lookahead_projection_explicit_
            && historical_security_lookahead_projection_)
        || historical_security_lookahead_projection_active_
        || (security_chart_only_range_ && !has_native_daily_feed()))
        return false;
    // A run with a chart day partition keeps its sites on this host's own
    // drive: the partition is in force while a site of the chart's own symbol
    // runs (dispatch_pine_request), and the kernel's step opens no such scope.
    if (!chart_day_partition_.empty()
        || (chart_takes_pre_chart_rules() && request_feed_precedes_chart())) return false;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) return false;
#endif
    if (input_tf_.empty() || input_tf_ != script_tf_ || security_input_tf_ != input_tf_)
        return false;
    const auto view = native_state();
    if (view.spec == nullptr || view.spec->timeframe_undetected
        || view.spec->input_tf != input_tf_) {
        return false;
    }
    std::vector<NativeTimeframeSubscription> declared;
    declared.reserve(security_eval_states_.size());
    for (std::size_t i = 0; i < security_eval_states_.size(); ++i) {
        const SecurityEvalState& state = security_eval_states_[i];
        const bool minute_day = calendar_period_for(state.tf) == CalendarPeriod::NONE
            && internal::tf_to_clock_seconds(state.tf) == 86400;
        if (minute_day && !pine_security_state(state.sec_id).lookahead_on
            && script_tf_seconds_ > 0 && script_tf_seconds_ < 86400) {
            return false;
        }
        // The kernel registers sec_id = index, which is what generated code
        // dispatches on.
        if (state.sec_id != static_cast<int>(i) || state.tf.empty()) return false;
        const PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        // Site rules inside the step: the lookahead_on peeks and merge latch
        // (and the publication gate they arm), ticker.heikinashi, both
        // lower-timeframe paths, the auxiliary-slice completions.
        if (pine.lookahead_on || pine.heikinashi || pine.lower_tf_requested
            || pine.lower_tf_emulation || pine.lower_tf_use_input
            || pine.lower_tf_array_requested || pine.publish_gate_tf_seconds > 0
            || pine.calling_close_completes_partial || pine.calling_open_latches_first) {
            return false;
        }
        // The host applies the range cut and counts trading dates.
        if (security_input_precedes_range_start(state, security_first_chart_bar_ms_, true))
            return false;
        if (multi_day_count(state.tf) != 0) return false;
        NativeTimeframeSubscription subscription;
        subscription.tf = state.tf;
        subscription.gaps = pine.gaps_on;
        declared.push_back(std::move(subscription));
    }
    out = std::move(declared);
    return true;
}

bool source::PineStrategyHost::scheduler_feed_security_input(
        const Bar& bar, std::int64_t next_input_ms, bool calling_bar_complete,
        bool defer_boundary_gate) {
    security_next_input_ms_ = next_input_ms;
    security_calling_close_ms_ = 0;
    bool deferred = false;
    for (auto& state : security_eval_states_) {
        if (defer_boundary_gate
            && pine_security_state(state.sec_id).publish_gate_tf_seconds > 0) {
            deferred = true;
            continue;
        }
        pine_feed_security_eval_state(state, bar, calling_bar_complete);
    }
    return deferred;
}

void source::PineStrategyHost::scheduler_publish_security_boundary() {
    for (auto& state : security_eval_states_) {
        if (pine_security_state(state.sec_id).publish_gate_tf_seconds > 0)
            publish_security_eval_state_at_calling_boundary(state);
    }
}

void source::PineStrategyHost::scheduler_feed_deferred_security_input(
        const Bar& bar, std::int64_t next_input_ms) {
    security_next_input_ms_ = next_input_ms;
    security_calling_close_ms_ = 0;
    for (auto& state : security_eval_states_) {
        if (pine_security_state(state.sec_id).publish_gate_tf_seconds > 0)
            pine_feed_security_eval_state(state, bar, false);
    }
}

void source::PineStrategyHost::scheduler_feed_aux_security(int chart_index, bool evaluates_chart) {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled() && evaluates_chart && scheduler_coof_enabled()) {
        // ab9714be pine_scheduler.cpp:1705-1708 feeds the auxiliary slice
        // before dispatch_bar, whose COOF bar takes its script checkpoint
        // only afterwards (pine_scheduler.cpp:467).  The native scheduler
        // checkpoints at the script-bar open and restores that checkpoint
        // after this feed, which would discard the fed request.security
        // values every bar.  Rebase the checkpoint on the open state plus
        // this feed so the restore keeps them.
        restore_script_state();
        feed_aux_security_feeds_for_chart_bar(chart_index);
        snapshot_script_state();
        return;
    }
    if (aux_security_feed_enabled()) feed_aux_security_feeds_for_chart_bar(chart_index);
#else
    (void)chart_index;
    (void)evaluates_chart;
#endif
}

void source::PineStrategyHost::scheduler_feed_deferred_aux_security(int chart_index) {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) feed_deferred_aux_security_for_chart_bar(chart_index);
#else
    (void)chart_index;
#endif
}

void source::PineStrategyHost::scheduler_finish_security_sequence() {
    clear_historical_security_lookahead_projections();
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    release_aux_security_feed_ranges();
#endif
}

// sort_same_bar_exit_trades' first test, asked before the call (the UTC chart-day memo):
// its group grows past the last row only when the row before it is a bracket
// exit of the same entry at the same exit time, as the last row is. Otherwise
// the group is one row, the sort moves nothing and the call answers nullopt.
// A quiet-bar gate (pine_quiet_bar.hpp): the ungated reference calls the sort
// at every publication.
static bool same_bar_exit_group_possible(const TradeLedger& trades) {
#if PINEFORGE_PINE_QUIET_BAR_GATES
    if (trades.size() < 2) return false;
    const auto last_index = trades.size() - 1;
    const auto previous_index = last_index - 1;
    const Trade last = trades.numeric_at(last_index);
    const Trade previous = trades.numeric_at(previous_index);
    if (!previous.exit_from_bracket || !last.exit_from_bracket
        || previous.exit_time != last.exit_time || previous.entry_time != last.entry_time)
        return false;
    // Entry identity is still exact, but comments and exit IDs are irrelevant
    // here. Do not decode even the entry IDs unless the numeric test matches.
    const auto last_entry_id = trades.entry_id_at(last_index);
    return trades.entry_id_at(previous_index) == last_entry_id;
#else
    (void)trades;
    return true;
#endif
}

bool source::PineStrategyHost::report_terminal_quote_eligible() const {
    if (!last_equity_point() || range_end_trades_.empty() || !native_bound()) return false;
    const auto state = as_native_consumer(execution_consumer()).view();
    const auto interval = static_cast<std::int64_t>(script_tf_seconds_) * 1000;
    const auto last_time = last_equity_point()->time_ms;
    return state.spec && state.spec->report_policy == NativeReportPolicy::KernelRecordedAtHostMarks
        && state.kind == NativeLifecycleKind::Completed && bar_magnifier_enabled_
        && script_tf_seconds_ > 60 && script_tf_seconds_ < 86400
        && report_quote_time_ms_ >= last_time && report_quote_time_ms_ - last_time <= interval
        && (report_quote_time_ms_ - last_time) % interval == 0
        && std::isfinite(report_quote_close_)
        && range_end_trades_.size() == pyramid_entries_.size();
}

bool source::PineStrategyHost::report_terminal_quote_applied(const ReportC& report) const {
    if (!report_terminal_quote_eligible() || report.equity_curve_len == 0
        || report.equity_curve[report.equity_curve_len - 1].time_ms != report_quote_time_ms_) return false;
    std::size_t rows = 0;
    for (int index = 0; index < report.trades_len; ++index) {
        const auto& row = report.trades[index];
        if (!row.open_at_end) continue;
        if (row.exit_time != report_quote_time_ms_ || row.exit_price != bar_fill_price(report_quote_close_))
            return false;
        ++rows;
    }
    return rows == pyramid_entries_.size();
}

void source::PineStrategyHost::present_report(ReportC* out) const {
    if (out->equity_curve_len == 0 || !native_bound()) return;
    const auto state = as_native_consumer(execution_consumer()).view();
    if (!state.spec
        || state.spec->report_policy != NativeReportPolicy::KernelRecordedAtHostMarks) return;
    const auto position = physical_position();
    auto& last = out->equity_curve[out->equity_curve_len - 1];
    if ((stream_phase_ == StreamPhase::REALTIME
         || state.completion == NativeCompletion::StreamEnded)
        && (!range_end_trades_.empty()
            || (position.signed_units == 0.0 && position.lot_count == 0
                && last.open_profit != 0.0))) {
        last.open_profit = 0.0;
        if (!range_end_trades_.empty()) {
            const double range_end_pnl = range_end_trades_.pnl();
            last.equity = initial_capital_ + net_profit_sum_ + range_end_pnl;
            amend_report_replay_point(last.time_ms, report::EquityBasis::range_end, range_end_pnl);
        }
    }
    if (!report_terminal_quote_eligible()) return;
    const double price = bar_fill_price(report_quote_close_);
    const double fx = account_currency_fx_at(report_quote_time_ms_);
    std::size_t lot_index = 0;
    for (int index = 0; index < out->trades_len; ++index) {
        auto& row = out->trades[index];
        if (!row.open_at_end) continue;
        const auto& lot = pyramid_entries_[lot_index++];
        execution::PhysicalExecutionContext context;
        context.effective_time_ms = report_quote_time_ms_;
        context.interval_index = row.exit_bar_index;
        context.account_fx = fx;
        const auto mark = build_close_trade_with_costs(lot, row.qty, price, row.is_long != 0,
            allocated_entry_commission(lot, row.qty), calc_commission_at(price, row.qty, fx), context);
        // settlement safety guard (an invariant), not Pine parity. The price
        // test is implied by the predicate (the mark carries it as exit_price);
        // no mutant can kill it alone.
        if (!internal::closed_row_all_finite(mark) || !std::isfinite(price))
            throw std::logic_error("non-finite terminal-quote report row");
        row.exit_time = report_quote_time_ms_;
        row.exit_price = price;
        row.pnl = mark.pnl;
        row.pnl_pct = mark.pnl_pct;
        row.commission = mark.commission;
    }
    auto sums = out->total_trades == out->trades_len
        ? internal::ProfitSums{} : report_closed_profit_sums();
    for (int index = 0; index < out->trades_len; ++index) sums.add(out->trades[index].pnl);
    out->net_profit = sums.net();
    last.time_ms = report_quote_time_ms_;
    last.equity = initial_capital_ + out->net_profit;
    amend_report_replay_point(last.time_ms, report::EquityBasis::terminal_quote, out->net_profit);
}

void source::PineStrategyHost::scheduler_record_range_end(const Bar& terminal_bar) {
    range_end_trades_.clear();
    // On the chart timeframe a probe's suppressed tail is the array's last bar and keeps the rows
    // ab9714be wrote (pine_scheduler.cpp:796); an aggregated run keeps its pending bars: no rows.
    if (stream_warmup_mode_ || realtime_tail_
        || (probe_suppress_tail_logic_ && native_aggregates_input_bars())
        || position_side_ == PositionSide::FLAT || !last_equity_point()
        || !std::isfinite(terminal_bar.close)) return;
    const double fill_price = bar_fill_price(terminal_bar.close);
    // R5 audit lane Q6 (duplicate D5): the row loop itself is the kernel's
    // generic producer, called here at TradingView's own mark instead of
    // being restated. What stays below is the part that is report SHAPE and
    // not a mark-to-market row — the reason the kernel's run-end producer is
    // gated out of every Pine run (pine_adapter.cpp project()). The rows are
    // dated on the curve's last point and convert at that instant's rate,
    // handed to the producer: the presented clock is never rewritten (R5
    // lane B-ADAPTER; E21's rule -- thread the rate, never the clock).
    const std::int64_t mark_time = last_equity_point()->time_ms;
    const double range_end_pnl = as_native_consumer(execution_consumer())
        .append_open_position_report_rows(*this, fill_price, mark_time,
            bar_index_ + scheduler_.chart_prefix_bars(), account_currency_fx_at(mark_time));
    if (stream_phase_ != StreamPhase::REALTIME) {
        auto& last = *last_equity_point();
        last.open_profit = 0.0;
        last.equity = initial_capital_ + net_profit_sum_ + range_end_pnl;
        amend_report_replay_point(last.time_ms, report::EquityBasis::range_end, range_end_pnl);
        // Restore the fold before the held point, then fold its replacement.
        // Debug checks all four resulting doubles against a complete walk.
        // The sink-off helper keeps the existing walk and initial seed.
        // Presentation later receives its own copy of this editable tail.
        refold_equity_tail();
    }
    if (same_bar_exit_group_possible(trades_)) {
        if (const auto moved = sort_same_bar_exit_trades(trades_, adapter_))
            native_closed_rows_amended(*moved);
    }
}

// TradingView keeps one child of a strategy.exit that names no entry for every
// open entry. When one path point triggers several, it fills them one at a
// time: the children of the entry id that comes first in its entry-id table
// first (PineExecutionAdapter::global_exit_child_ranks), and an older entry's
// child before a newer one's of the same id. Each child is a transaction of
// its entry's quantity, settled against its own entry under
// close_entries_rule = "ANY" and against the oldest lots first otherwise. Each
// settled slice is a row of its own, and its fee is its share of its lot's
// entry fee plus its share of its transaction's exit fee, each on
// TradingView's ten-significant-digit money (127 TradingView tapes,
// tests/fixtures/global_exit_children).
// The kernel fills such a leg once for the whole position, oldest lots first,
// one row per lot. Its rows are still the last ones and not final until this
// notification returns, so they are re-cut here into the children's rows.
// Every shape the pin does not reach keeps the kernel's rows:
//   - a fill that leaves part of the position open;
//   - a trailing leg;
//   - an exit filled at the same point before it, or a leg of any other
//     exit live at the fill that its price also reaches (the order of a
//     named child, or another exit's, against these; on_native_applied reads
//     it before the adapter retires that leg);
//   - a table the pin does not size (global_exit_child_ranks);
//   - calc_on_order_fills, process_orders_on_close or an intrabar feed;
//   - a non-unit account rate, a cash-per-order fee or a negative fee;
//   - a lot quantity off TradingView's ten significant digits.
void source::PineStrategyHost::order_global_exit_children(
        const native_order::ExecutionAppliedEvent& event) {
    const std::size_t first = event.first_trade_index;
    const std::size_t count = event.closed_trade_count;
    if (count < 2 || event.opened_units != 0.0 || first + count != trades_.size()
        || !pyramid_entries_.empty()) {
        return;
    }
    const auto& run = adapter_.config_;
    if (run.calc_on_order_fills || run.process_orders_on_close || bar_magnifier_enabled_
        || active_account_currency_fx() != 1.0 || commission_value_ < 0.0
        || (commission_value_ != 0.0 && commission_type_ == CommissionType::CASH_PER_ORDER)) {
        return;
    }
    const auto placement = adapter_.placement_.find(event.handle().incarnation);
    if (placement == adapter_.placement_.end()) return;
    const auto& cause = placement->second;
    if ((cause.family != PineOrderFamily::ExitLimit && cause.family != PineOrderFamily::ExitStop)
        || !cause.from_entry.empty()) {
        return;
    }
    // Ledger reads own their strings. Retain only the group keys so a wide
    // comment does not stay resident while another row is being read.
    Trade head{};
    {
        Trade row = trades_[first];
        head.exit_time = row.exit_time;
        head.exit_price = row.exit_price;
        head.exit_id = std::move(row.exit_id);
        head.is_long = row.is_long;
        head.entry_id = std::move(row.entry_id);
    }
    auto& scratch = trade_scratch();
    TradeScratchTransaction transaction(scratch);
    bool different_ids = false;
    for (std::size_t index = first; index < first + count; ++index) {
        const Trade& row = trades_[index];
        if (row.exit_time != head.exit_time || row.exit_price != head.exit_price
            || row.exit_id != head.exit_id || row.is_long != head.is_long
            || !(row.qty > 0.0) || row.open_at_end) {
            return;
        }
        const TradeScratchKey incarnation{scratch_incarnation, row.entry_incarnation, 0, 0};
        if (scratch_find(scratch, incarnation) != ::pineforge::detail::scratch_no_handle) return;
        scratch_put(scratch, incarnation);
        different_ids = different_ids || row.entry_id != head.entry_id;
    }
    if (!different_ids) return;
    if (first > 0 && trades_[first - 1].exit_time == head.exit_time
        && trades_[first - 1].exit_price == head.exit_price) {
        return;
    }
    // Validate one id and each distinct pair through the existing table rule:
    // a grown table rejects shared buckets, while the original table does
    // not. Each query owns at most two ids, irrespective of the lot count.
    // note_exit_rank_key retains at most 27 keys (the existing parity pin),
    // so distinct-id work is fixed even when one id owns arbitrarily many lots.
    std::array<std::size_t, 27> ages{};
    std::array<std::uint32_t, 27> ranks{};
    std::size_t age_count = 0;
    const auto age_of = [&](std::size_t lot) {
        const auto& keys = adapter_.exit_rank_keys_;
        const auto found = keys.find(trades_[first + lot].entry_id);
        return found ? static_cast<std::size_t>(keys.get(*found))
                     : static_cast<std::size_t>(keys.size());
    };
    const auto key_of = [&](std::size_t age) {
        SourceId id;
        adapter_.exit_rank_keys_.for_each_inserted([&](SourceId key, std::uint32_t key_age) {
            if (key_age == age) id = std::move(key);
        });
        return id;
    };
    std::vector<SourceId> ids;
    for (std::size_t lot = 0; lot < count; ++lot) {
        const auto age = age_of(lot);
        if (age == adapter_.exit_rank_keys_.size()) return;
        if (std::find(ages.begin(), ages.begin() + age_count, age) != ages.begin() + age_count)
            continue;
        ids.assign(1, trades_[first + lot].entry_id);
        const auto rank = adapter_.global_exit_child_ranks(ids);
        if (!rank) return;
        ranks[age] = rank->front();
        for (std::size_t earlier = 0; earlier < age_count; ++earlier) {
            ids.resize(1);
            ids.push_back(key_of(ages[earlier]));
            if (!adapter_.global_exit_child_ranks(ids)) return;
        }
        ages[age_count++] = age;
    }
    const auto rank_of = [&](std::size_t lot) {
        return ranks[age_of(lot)];
    };
    // Children in lot order settle exactly as the kernel's one fill did.
    bool ordered = true;
    auto previous_rank = rank_of(0);
    for (std::size_t lot = 1; lot < count; ++lot) {
        const auto rank = rank_of(lot);
        if (rank < previous_rank) ordered = false;
        previous_rank = rank;
    }
    if (ordered) return;
    auto* const replay = report_replay_state();
    std::unique_ptr<::pineforge::detail::ScratchSequence<report::ReplayTrade>> replay_rows;
    if (replay) {
        replay_rows = std::make_unique<::pineforge::detail::ScratchSequence<report::ReplayTrade>>();
        replay_rows->set_directory(replay->scratch_directory());
    }
    const auto visit_children = [&](const auto& visit) {
        for (std::size_t rank = 0; rank < adapter_.exit_rank_keys_.size(); ++rank)
            for (std::size_t child = 0; child < count; ++child)
                if (rank_of(child) == rank && !visit(child)) return false;
        return true;
    };
    std::size_t row_count = 0;
    const auto emit_row = [&](TradeScratchHeader header, const Trade& text) {
        const TradeScratchSource row(header, text);
        scratch_put(scratch, {scratch_row, row_count++, 0, 0}, row);
    };
    const auto header_for = [&](std::size_t source, const Trade& row) {
        const auto phase = adapter_.exit_phase_value(source);
        return scratch_trade_header(row, source, phase);
    };
    const auto annotate = [&](std::size_t lot, std::size_t child, double transaction_qty,
                              bool fifo, bool fees, double exit_fee, double transaction_fee) {
        if (!replay) return;
        const Trade whole = trades_.numeric_at(first + lot);
        auto row = replay->trade(first + lot);
        row.parent = event.ordinal;
        row.slice = row_count - 1;
        row.child = child;
        row.transaction_qty = transaction_qty;
        row.whole_qty = whole.qty;
        row.whole_pnl = whole.pnl;
        row.whole_commission = whole.commission;
        row.whole_runup = whole.max_runup;
        row.whole_drawdown = whole.max_drawdown;
        row.whole_exit_fee = exit_fee;
        row.transaction_fee = transaction_fee;
        row.marked = true;
        row.fifo = fifo;
        row.fees = fees;
        replay_rows->push_back(row);
    };
    // The rule the adapter runs under, not the host's live copy a body writes.
    if (run.close_entries_rule_any) {
        visit_children([&](std::size_t lot) {
            const Trade row = trades_[first + lot];
            emit_row(header_for(first + lot, row), row);
            if (replay) annotate(lot, lot, row.qty, false, false, 0.0, 0.0);
            return true;
        });
    } else {
        const bool fees = commission_value_ != 0.0;
        for (std::size_t lot = 0; lot < count; ++lot) {
            const double qty = trades_[first + lot].qty;
            if (tv_money_round(qty) != qty) return;
        }
        const auto visit_slices = [&](const auto& visit) {
            std::size_t lot = 0;
            double left = trades_[first].qty;
            if (!visit_children([&](std::size_t child) {
                    const double transaction = trades_[first + child].qty;
                    double wanted = transaction;
                    while (wanted > internal::kQtyEpsilon && lot < count) {
                        const double taken = std::min(left, wanted);
                        visit(lot, child, taken, transaction);
                        left = tv_money_round(left - taken);
                        wanted = tv_money_round(wanted - taken);
                        if (left <= internal::kQtyEpsilon) {
                            ++lot;
                            if (lot < count) left = trades_[first + lot].qty;
                        }
                    }
                    return !(wanted > internal::kQtyEpsilon);
                })) return false;
            return lot == count;
        };
        // Complete the exact quantity pass before calculating any replacement
        // money, as the old slice-vector pass did.
        if (!visit_slices([](std::size_t, std::size_t, double, double) {})) return;
        visit_slices([&](std::size_t lot, std::size_t child, double qty, double transaction) {
            const Trade& whole = trades_[first + lot];
            const double share = qty / whole.qty;
            double commission = 0.0;
            double replay_exit_fee = 0.0, replay_transaction_fee = 0.0;
            if (fees) {
                const double exit_fee = calc_commission_at(whole.exit_price, whole.qty, 1.0);
                const double entry_part =
                    tv_money_round(std::max(0.0, whole.commission - exit_fee) * share);
                const double transaction_fee =
                    tv_money_round(calc_commission_at(whole.exit_price, transaction, 1.0));
                const double exit_part = tv_money_round(transaction_fee * qty / transaction);
                commission = tv_money_round(entry_part + exit_part);
                if (replay) {
                    replay_exit_fee = exit_fee;
                    replay_transaction_fee = transaction_fee;
                }
            }
            auto header = header_for(first + lot, whole);
            Trade row{};
            scratch_trade_scalars(header, row);
            row.qty = qty;
            row.commission = commission;
            row.pnl = tv_money_round((whole.pnl + whole.commission) * share) - commission;
            const double cost = whole.entry_price * qty * syminfo_.pointvalue;
            row.pnl_pct = cost > 0.0 ? row.pnl / cost * 100.0 : 0.0;
            // The lot's excursions taken by share: an approximation where the
            // slice's lot is not its child's own (excursions are not graded).
            row.max_runup = whole.max_runup * share;
            row.max_drawdown = whole.max_drawdown * share;
            header[6] = scratch_word(row.qty);
            header[7] = scratch_word(row.pnl);
            header[8] = scratch_word(row.pnl_pct);
            header[13] = scratch_word(row.max_runup);
            header[14] = scratch_word(row.max_drawdown);
            header[15] = scratch_word(row.commission);
            emit_row(header, whole);
            if (replay) annotate(lot, child, transaction, true, fees,
                                 replay_exit_fee, replay_transaction_fee);
        });
    }
    // settlement safety guard (an invariant), not Pine parity. Validate all
    // replacements before changing the committed rows or their tallies.
    scratch_walk(scratch, scratch_row, [&](::pineforge::detail::ScratchHandle handle, const TradeScratchKey&) {
        Trade row{};
        scratch_trade_scalars(scratch_read_trade(scratch, handle), row);
        if (!internal::closed_row_all_finite(row))
            throw std::logic_error("non-finite amended trade row");
    });
    // Only integer counts are reversible. The kernel refolds the money
    // from the final rows when notified of the amendment below.
    const auto tally = [this](double pnl, int sign) {
        if (pnl > 0.0) { win_trades_count_ += sign; }
        else if (pnl < 0.0) { loss_trades_count_ += sign; }
        else { eventrades_count_ += sign; }
    };
    if (replay) {
        if (replay_rows->size() != row_count)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "recut replay rows differ from replacement rows");
        replay->resize_trades(first + row_count);
        for (std::size_t i = 0; i < row_count; ++i) {
            auto annotation = replay_rows->at(i);
            annotation.slices = row_count;
            replay->replace(first + i, annotation);
        }
    }
    for (std::size_t index = first; index < first + count; ++index) tally(trades_.pnl_at(index), -1);
    adapter_.invalidate_exit_group(first, trades_.size() - first); trades_.resize(first);
    scratch_walk(scratch, scratch_row, [&](::pineforge::detail::ScratchHandle handle, const TradeScratchKey&) {
        const auto header = scratch_read_trade(scratch, handle);
        Trade row{};
        scratch_trade_scalars(header, row);
        scratch_trade_text(scratch, handle, header, row);
        tally(row.pnl, 1);
        trades_.push_back(std::move(row));
    });
    const auto none = static_cast<std::uint8_t>(NativePathPhase::None);
    scratch_walk(scratch, scratch_row, [&](::pineforge::detail::ScratchHandle handle, const TradeScratchKey& key) {
        const auto header = scratch_read_trade(scratch, handle);
        const auto target = first + static_cast<std::size_t>(key[1]);
        const auto phase = static_cast<std::uint8_t>(header[1]);
        if (phase == none && adapter_.exit_phase_value(target) == none) return;
        adapter_.set_exit_phase(target, phase);
    });
    transaction.finish();
    native_closed_rows_amended(first);
}

// ab9714be pine_fills.cpp:664-670: same-bar bracket exit trades sort by script command sequence created_seq
// The rows are final kernel rows by now (their applied notifications have
// returned), so a sort that moves one answers the first row it moved, which
// the caller hands to the kernel before the next hash read
// (NativeStrategyHost::native_closed_rows_amended).
std::optional<std::size_t> source::PineStrategyHost::sort_same_bar_exit_trades(
        TradeLedger& trades, source::PineExecutionAdapter& adapter) {
    ++adapter.exit_group_work_.publications; if (adapter.exit_group_certified(trades) || trades.size() < 2) return std::nullopt;
    const std::size_t end = trades.size();
    std::size_t start = end - 1;
    while (start > 0
           && trades[start - 1].exit_time == trades[end - 1].exit_time
           && trades[start - 1].entry_time == trades[end - 1].entry_time
           && trades[start - 1].entry_id == trades[end - 1].entry_id
           && trades[start - 1].exit_from_bracket
           && trades[end - 1].exit_from_bracket) {
        --start; ++adapter.exit_group_work_.tail_rows;
    }
    if (end - start > 1) {
        // ab9714be pine_scheduler.cpp:262-283 and pine_fills.cpp:3710-3730:
        // fills on the bar OPEN precede intrabar fills. Keep the fill order of
        // limit legs of one entry at one opening print (#1366). Other points
        // still use command sequence, including intrabar exits in this group.
        const auto* fills = adapter.trade_scratch_run_
            ? &adapter.trade_scratch_run_->open_limits : nullptr;
        bool keep_open_fill_order = fills && fills->first <= start && start + 1 < fills->end
            && adapter.is_open_phase_exit(start);
        if (keep_open_fill_order) {
            const auto first = trades.numeric_at(start);
            for (std::size_t i = start + 1; i < end; ++i) {
                if (!adapter.is_open_phase_exit(i)) continue;
                const auto row = trades.numeric_at(i);
                if (i >= fills->end || row.entry_incarnation != first.entry_incarnation
                    || row.exit_price != first.exit_price) {
                    keep_open_fill_order = false;
                    break;
                }
            }
        }
        const auto sort_key = [&](std::size_t source, std::uint8_t phase) -> TradeScratchKey {
            const bool open = phase == static_cast<std::uint8_t>(NativePathPhase::Open);
            std::uint64_t sequence = 0;
            if (!open || !keep_open_fill_order) {
                const auto row = trades[source];
                sequence = adapter.command_sequence_for_exit(row.exit_id, row.entry_id);
            }
            return {scratch_sort, open ? 0U : 1U, sequence, source};
        };
        const auto none = static_cast<std::uint8_t>(NativePathPhase::None);
        bool ordered = true;
        auto previous = sort_key(start, adapter.exit_phase_value(start));
        for (std::size_t index = start + 1; index < end; ++index) {
            const auto key = sort_key(index, adapter.exit_phase_value(index));
            ++adapter.exit_group_work_.comparisons;
            if (key < previous) { ordered = false; break; }
            previous = key;
        }
        if (ordered) { adapter.certify_exit_group(trades, start); return std::nullopt; }
        auto& scratch = trade_scratch(); adapter.certify_exit_group(trades, start, false);
        const auto scratch_before = scratch.stats(); TradeScratchTransaction transaction(scratch);
        for (std::size_t source = start; source < end; ++source) {
            const auto phase = adapter.exit_phase_value(source);
            scratch_put(scratch, sort_key(source, phase), scratch_bytes(&phase, sizeof phase));
        }
        std::size_t target = start;
        // source is the last key word, so ties retain their original order.
        // This is a seek walk, not a store callback: the fixed mapping value
        // is read out before put, and its source never reads the same store.
        scratch_walk(scratch, scratch_sort,
            [&](::pineforge::detail::ScratchHandle handle, const TradeScratchKey& key) {
                std::uint8_t phase = none;
                require_trade_scratch(scratch.read(handle, ::pineforge::detail::ScratchField::value, 0,
                                                   scratch_buffer(&phase, sizeof phase)), scratch);
                const std::array<std::uint64_t, 2> mapping{key[3], phase};
                scratch_put(scratch, {scratch_permutation, target++, 0, 0},
                            scratch_bytes(mapping.data(), sizeof mapping));
            });
        // One saved Trade carries each cycle; erasing a mapping marks its target visited.
        for (std::size_t cycle = start; cycle < end; ++cycle) {
            auto handle = scratch_find(scratch, {scratch_permutation, cycle, 0, 0});
            if (handle == ::pineforge::detail::scratch_no_handle) continue;
            const Trade row = trades[cycle];
            auto* const replay = report_replay_state();
            const auto saved_replay = replay ? replay->trade(cycle) : report::ReplayTrade{};
            std::size_t current = cycle;
            for (;;) {
                std::array<std::uint64_t, 2> mapping{};
                require_trade_scratch(scratch.read(handle, ::pineforge::detail::ScratchField::value, 0,
                    scratch_buffer(mapping.data(), sizeof mapping)), scratch);
                const auto source = static_cast<std::size_t>(mapping[0]);
                const auto phase = static_cast<std::uint8_t>(mapping[1]);
                // The indices are global. Clear an existing phase when None
                // moves here without extending an absent all-None tail.
                if (phase != none || adapter.exit_phase_value(current) != none)
                    adapter.set_exit_phase(current, phase);
                ++adapter.exit_group_work_.replacements;
                if (source == cycle) trades.replace_deferred(current, row);
                else trades.replace_deferred(current, trades[source]);
                if (replay)
                    replay->replace(current, source == cycle ? saved_replay : replay->trade(source));
                require_trade_scratch(scratch.erase(handle), scratch);
                if (source == cycle) break;
                current = source;
                handle = scratch_find(scratch, {scratch_permutation, current, 0, 0});
                if (handle == ::pineforge::detail::scratch_no_handle)
                    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                                  "incomplete trade scratch permutation");
            }
        }
        trades.finish_replacements();
        transaction.finish(); adapter.finish_exit_group_sort(scratch, scratch_before);
        return start;
    }
    return std::nullopt;
}

namespace {

std::optional<Bar> next_session_input(const PineScheduler& scheduler,
                                     const NativeDecisionContext& facts) {
    // The next script bar opens at or after this one's interval end: an
    // aggregated bucket's, or -- a FeedTolerant chart bar's interval being its
    // label alone -- the instant after the label.
    const auto at = facts.script_bar_open_ms;
    const auto next_open = std::max(at + 1, facts.script_interval.next_period_open_ms);
    return scheduler.retained_input_from(facts.coordinate.input_interval_index, next_open);
}

bool skipped_scheduled_last_slot(const native_calendar::NativeInterval& slot,
                                 const NativeDecisionContext& facts, std::int64_t step,
                                 const native_calendar::SessionCalendar& calendar,
                                 std::int64_t next_input) {
    const auto at = facts.script_bar_open_ms;
    const auto close = slot.last_traded_close_ms;
    if (close <= at) return false;

    // A raw chart can have its own grid: an hourly extended-hours chart,
    // for example, prints at 15:00 on a regular session anchored at 09:30.
    const bool raw_off_grid = facts.script_interval.next_period_open_ms == at
        && at != slot.open_ms && at != slot.eligible_open_ms;
    // A fixed input's next eligible instant skips a scheduled break.
    if (!raw_off_grid && slot.next_input_open_ms > close) return false;

    // At a 24-hour session boundary trading can continue straight into the
    // next day. Read the scheduled span even when there is no gap. For a
    // raw chart off the regular grid, the bar's own open + step is its end.
    const auto instant = raw_off_grid ? at : close - 1;
    const auto day = native_calendar::session_day_at(calendar, instant);
    return day && std::any_of(day->spans.begin(), day->spans.end(), [&](const auto& span) {
        return span.first <= instant && instant < span.second && next_input >= span.second
            && (raw_off_grid ? span.second - at > step : close < span.second);
    });
}

}  // namespace

void source::PineStrategyHost::scheduler_update_session_state() {
    // session_ismarket_ and the _regular pair start from the kernel's session-day
    // facts of this script bar, selected before the source callback reads
    // them (the kernel session-day integration). The session-day rule gives
    // the starting answer -- TradingView ends a session at the session DAY,
    // the flag belonging to the last chart bar whose successor is out of
    // session or on another session day, isfirstbar its dual; the `lab tv`
    // tapes in tests/fixtures/session_islastbar give it bar for bar. This is
    // the kernel's generic reading of the run's calendar and input
    // (NativeDecisionContext, market_driver.hpp), so every driving path reads
    // the same regular day by construction. The plain pair starts from it;
    // the chart's day an extended-hours chart widens it to is Pine's own,
    // below (update_extended_session_day).
    //
    // Pine's live-probe protocol (set_realtime_tail) stays too: its batch's
    // final bar is the still-forming realtime bar, so that bar closes its
    // session day where the calendar does, not by the batch's run-end
    // convention -- the kernel's open-ended reading, which equals the ordinary
    // one on every other bar.
    //
    // A fill recalculation can publish the script bar before its close.
    // For the chart's session flags, next_session_input therefore uses the
    // callback's input index to look for the first later input at or after
    // the script interval's end, strictly after its open.
    // It does not use the number of published bars as an input cursor.
    const NativeCurrentPointView* point = detail::callback_point(*this);
    if (!point) return;
    const NativeDecisionContext& facts = point->decision;
    session_ismarket_ = facts.in_session;
    session_isfirstbar_regular_ = facts.opens_session_day;
    session_islastbar_regular_ = realtime_tail_ ? facts.closes_session_day_open_ended
                                                : facts.closes_session_day;
    session_isfirstbar_ = session_isfirstbar_regular_;
    session_islastbar_ = session_islastbar_regular_;
    // TradingView's symbol calendar, where the run holds one: a regular
    // intraday bar ends its session day when the calendar's next slot does not
    // lie in it -- OANDA:XAUUSD's 16:45 ET bar (the next slot, 17:00, opens the
    // next day), not its 12:45 ET bar of 2025-07-04, where the feed stops and
    // the calendar goes on (te_session_calendar_xau15-jul4). The first bar of a
    // day stays the one the run holds (isfirstbar is the bar after a bar of
    // another day, on the calendar and off it).
    // With several windows, a leg that ends on schedule before a break keeps
    // its flag (#1452). Before the calendar close, a later print in the same
    // calendar day can show that a leg's scheduled last slot was skipped (#1468).
    if (facts.in_session && calendar_period_for(script_tf_) == CalendarPeriod::NONE
        && script_tf_seconds_ > 0) {
        const auto* day = symbol_calendar_day(facts.script_bar_open_ms);
        const auto step = static_cast<std::int64_t>(script_tf_seconds_) * 1000;
        const bool last = day && facts.script_bar_open_ms + step >= day->second;
        const bool several_windows = session_flag_calendar_
            && session_flag_calendar_->windows().size() > 1;
        if (last || (day && !several_windows)) {
            session_islastbar_regular_ = last;
            session_islastbar_ = last;
        } else if (session_islastbar_regular_ && several_windows) {
            if (const auto after = next_session_input(scheduler_, facts);
                after && (!day || after->timestamp < day->second)) {
                const auto slot = detail::run_consumer(*this).script_calendar_interval(
                    facts.script_bar_open_ms);
                if (slot && skipped_scheduled_last_slot(
                        *slot, facts, step, *session_flag_calendar_, after->timestamp)) {
                    session_islastbar_regular_ = false;
                    session_islastbar_ = false;
                }
            }
        }
    }
    // session_legs is a run setting. By default the flags mark the trading
    // day's edges, as TradingView did on intraday split sessions (2026-12-11).
    // "leg" selects flags for each range, as TradingView did for a session
    // with a night range that crosses midnight (2026-12-07). Which symbol
    // data distinguishes the two cases is not known, except that a session
    // whose legs each start their own bar grid marks each leg's first and
    // last bars under either setting.
    if (facts.in_session && session_flag_calendar_ && session_flag_calendar_->windows().size() > 1
        && (adapter_.session_flags_per_leg_ || session_grid_policy::windows_anchor_own_grid(syminfo_.session))) {
        const auto span_index = [](const native_calendar::NativeSessionDay& day,
                                   std::int64_t at) -> std::optional<std::size_t> {
            for (std::size_t i = 0; i < day.spans.size(); ++i) {
                if (day.spans[i].first <= at && at < day.spans[i].second) return i;
            }
            return std::nullopt;
        };
        const auto day = native_calendar::session_day_at(
            *session_flag_calendar_, facts.script_interval.eligible_open_ms);
        if (day) {
            const auto current = span_index(*day, facts.script_interval.eligible_open_ms);
            if (current) {
                const auto& span = day->spans[*current];
                bool opens_leg = facts.opens_session_day
                    || facts.script_interval.eligible_open_ms == span.first;
                if (!opens_leg) {
                    if (const auto before = scheduler_.last_published_script_open()) {
                        const auto before_day =
                            native_calendar::session_day_at(*session_flag_calendar_, *before);
                        const auto previous = before_day
                            ? span_index(*before_day, *before) : std::nullopt;
                        opens_leg = before_day && before_day->ordinal == day->ordinal
                            && (!previous || *previous != *current);
                    }
                }
                if (opens_leg) {
                    session_isfirstbar_regular_ = true;
                    session_isfirstbar_ = true;
                }
                // A chart passthrough's bar interval is its stamp alone, so
                // the bar's close is read from its calendar slot.
                const auto slot = detail::run_consumer(*this).script_calendar_interval(
                    facts.script_bar_open_ms);
                if (slot && slot->last_traded_close_ms == span.second) {
                    session_islastbar_regular_ = true;
                    session_islastbar_ = true;
                }
            }
        }
    }
    update_extended_session_day(facts);
}

// session.isfirstbar / session.islastbar mark the CHART's session day (R5
// lane K-SESSION-WINDOWS F2). With extended hours TradingView's chart holds
// the regular day's pre- and post-market bars too, and the plain pair spans
// them while the _regular pair keeps the regular day: on NASDAQ:AAPL 60 with
// extended hours isfirstbar is the 04:00 bar and islastbar the 19:00 one,
// isfirstbar_regular 10:00 and islastbar_regular 15:00
// (tests/fixtures/session_windows). A chart without extended hours holds no
// pre- or post-market bar, so there the pairs are one. The regular day starts
// from the kernel's session-day facts; pre- and post-market are session.ispremarket /
// ispostmarket's windows (session_time.hpp), which exist only on a session
// day that opens and closes on one date, the date the chart's day is keyed
// to. A bar neither in session nor pre- or post-market is in no chart day.
//
// The bar before is the script bar published last. The bar after is the
// first input the run holds -- a batch's, or a stream's warmup
// (PineScheduler::retained_input_from) -- past this script bar's interval,
// so the chart, magnified and aggregated paths read one answer for the same
// bars; a batch's final bar closes its day as the kernel's does unless the
// live probe tail is still forming it. Without such a bar a pre- or
// post-market bar reads the chart timeframe's next slot, while a regular bar
// keeps the kernel's close: nothing says whether the post-market bars that
// slot names will come.
void source::PineStrategyHost::update_extended_session_day(const NativeDecisionContext& facts) {
    const std::string& session = syminfo_.session;
    const std::string& tz = syminfo_.timezone;
    const std::int64_t at = facts.script_bar_open_ms;
    const bool regular = facts.in_session;
    // A regular bar that neither opens nor closes the regular day is inside
    // it, and so inside the chart's: its regular flags stand.
    if (regular && !facts.opens_session_day && !session_islastbar_regular_) return;
    const auto pre = [&](std::int64_t ms) {
        return pineforge::session_in_premarket(session, tz, ms, script_tf_);
    };
    const auto post = [&](std::int64_t ms) {
        return pineforge::session_in_postmarket(session, tz, ms, script_tf_);
    };
    const bool premarket = !regular && pre(at);
    const bool postmarket = !regular && !premarket && post(at);
    if (!regular && !premarket && !postmarket) return;

    const std::int64_t day = pineforge::calendar_day_open_local_ms(at, tz);
    const auto same_day = [&](std::int64_t ms) {
        return pineforge::calendar_day_open_local_ms(ms, tz) == day;
    };
    const auto in_chart_day = [&](std::int64_t ms) {
        return (pineforge::session_in_market(session, tz, ms) || pre(ms) || post(ms))
            && same_day(ms);
    };
    const std::optional<std::int64_t> before = scheduler_.last_published_script_open();
    std::optional<std::int64_t> after;
    bool known_after = false;
    if (const auto bar = next_session_input(scheduler_, facts)) {
        after = bar->timestamp;
        known_after = true;
    }
    const bool run_end = !known_after && !scheduler_.retains_stream() && !realtime_tail_;
    if (!known_after && !run_end && !regular && script_tf_seconds_ > 0)
        after = at + static_cast<std::int64_t>(script_tf_seconds_) * 1000;

    if (regular) {
        // The regular day's first bar opens the chart's unless pre-market
        // bars of its date precede it; its last closes the chart's unless
        // post-market bars of its date follow.
        if (facts.opens_session_day)
            session_isfirstbar_ = !(before && pre(*before) && same_day(*before));
        if (session_islastbar_regular_)
            session_islastbar_ = !(known_after && post(*after) && same_day(*after));
        return;
    }
    if (premarket) {
        session_isfirstbar_ = !(before && pre(*before) && same_day(*before));
        session_islastbar_ = after ? !in_chart_day(*after) : run_end;
        return;
    }
    session_isfirstbar_ = !(before && in_chart_day(*before));
    session_islastbar_ = after ? !(post(*after) && same_day(*after)) : run_end;
}

void source::PineStrategyHost::scheduler_publish_source_bar(
        const Bar& bar, bool, bool advance_source_index) {
    current_bar_ = bar;
    const bool chart_commit = config_.calc_on_every_history_tick
        ? scheduler_.is_last_tick() : advance_source_index;
    const bool temporary_index = !advance_source_index
        && (!scheduler_.current_script_bar()
            || scheduler_.current_script_bar()->timestamp != bar.timestamp);
    const int previous_bar_index = bar_index_;
    const bool previous_barstate_islast = barstate_islast_;
    if (advance_source_index || temporary_index) ++source_bar_index_;
    ++source_callback_count_;
    bar_index_ = source_bar_index_;
    const NativeLifecycleKind lifecycle = detail::run_kind(*this);
    const NativeRunPhase phase = detail::run_phase(*this);
    if (lifecycle == NativeLifecycleKind::Running && phase == NativeRunPhase::Warmup) {
        barstate_islast_ = false;
    } else if (lifecycle == NativeLifecycleKind::Running
               && phase == NativeRunPhase::Realtime) {
        barstate_islast_ = true;
    } else {
        barstate_islast_ = source_bar_index_ == source_last_bar_index_;
    }
    // The chart day partition, the EMA seeding default and the TA bar context
    // this publication runs under, written on the pump's runtime block (R5
    // lane D2-C: no thread-local WRITE per bar; runtime_ambient.hpp). The
    // readers still reach the block through the thread's pointer, one
    // thread-local access per call: every extremum ring behind ta.highest /
    // lowest / highestbars / lowestbars / stoch / wpr / range, and the day
    // partition behind the default-anchored ta.vwap, crosses_boundary(DAY) and
    // the session-period helpers (docs/native-refactor-progress.md, "Deferred
    // performance work").
    const auto trading_days = scoped_trading_days();
    internal::RuntimeAmbient* const ambient = NativeExecutionConsumer::bound(*this).pump_ambient();
    internal::AmbientDayPartitionScope chart_day_partition(
        ambient, chart_day_partition_.empty() ? nullptr : &chart_day_partition_);
    // A named-entry cancellation token has source-evaluation scope.  Clear a
    // prior callback before publishing receipts and entering this body.
    adapter_.begin_source_evaluation();
    // A selected window's pre-roll evaluation records its commands and risk
    // statements instead of placing them: the buffer is this evaluation's alone,
    // reset here even if the body calls nothing, and the scope closes the bracket
    // on every exit (pine_intent_state.hpp).
    const bool capturing = selected_begin_evaluation(bar.timestamp);
    const detail::IntentCaptureScope capture_scope(*this, capturing);
    // Publish terminal and group-adjustment receipts before the source body
    // reads its public pending projection at this decision boundary.
    if (same_bar_exit_group_possible(trades_)) {
        if (const auto moved = sort_same_bar_exit_trades(trades_, adapter_))
            native_closed_rows_amended(*moved);
    }
    // Publish only the immutable prefix, once at this script-bar
    // boundary. Keep the last exit-time block AND its predecessor: sorting
    // and global-child re-cutting both inspect that predecessor.
    auto& consumer = detail::run_consumer(*this);
    if ((!config_.calc_on_every_history_tick || chart_commit)
        && consumer.streams_closed_rows(*this) && consumer.begin_closed_row_seal(bar.timestamp)) {
        const std::size_t base = trades_.base();
        auto prefix = consumer.closed_trade_prefix();
        if (prefix.base != base)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                           "source trade seal has a mismatched base");
        const bool can_swap = adapter_.short_seed_.final_short.incarnation != 0
            && adapter_.config_.default_qty_type != static_cast<int>(QtyType::FIXED);
        const std::size_t next = consumer.closed_rows_sealable(trades_,
            adapter_.exit_phase_final_, trades_.size(), bar.timestamp,
            can_swap ? std::optional<std::uint64_t>(adapter_.short_seed_.materialize_long.incarnation)
                     : std::nullopt);
        if (next - base > adapter_.trade_exit_phase_.size())
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                           "source trade seal exceeds resident exit phases");
        for (std::size_t index = base; index < next; ++index) {
            prefix.exit_phase_digest = PineExecutionAdapter::fold_exit_phase(
                prefix.exit_phase_digest, adapter_.trade_exit_phase_[index - base]);
        }
        if (next > base) {
            // L18: spill the position tail of the whole prefix, in forward row
            // order, before the seal retires its storage; a throw seals nothing.
            adapter_.preserve_position_tail_before_seal(
                next, consumer.report_scratch_directory(*this));
            consumer.seal_closed_rows(*this, next, prefix.exit_phase_digest);
            for (std::size_t offset = 0; offset < next - base; ++offset)
                consumer.fold_sealed_exit_phase(adapter_.trade_exit_phase_[offset]);
            adapter_.trade_exit_phase_.erase(adapter_.trade_exit_phase_.begin(),
                adapter_.trade_exit_phase_.begin() + (next - base));
        }
    }
    adapter_.observe_terminal_receipts();
    // ab9714be src/source/pine_scheduler.cpp:242,258: under
    // process_orders_on_close the orders that were already resting fill at step 1
    // (process_pending_orders(before_pooc_script=true)) BEFORE the strategy body
    // runs at step 3, so a bracket leg this route parked while its parent entry
    // was pending settles on the touch bar ahead of this bar's source
    // evaluation. Draining it here keeps the body's position state, and the
    // levels it re-prices, on the same side of the fill as the owner; a leg that
    // carries a predecessor receipt stays staged for the flush below the body.
    // Quiet-bar gates (pine_quiet_bar.hpp): a drain with nothing staged or
    // queued is not called.
    using detail::QuietHook;
    using detail::skip_quiet;
    if (!skip_quiet(QuietHook::BracketLegs, adapter_.pending_bracket_legs_.empty())) {
        adapter_.flush_pending_bracket_legs({}, /*post_calculation=*/false,
                                           /*pre_script_drain=*/true);
    }
    internal::AmbientEmaSeedingScope ema_scope(ambient, chart_ema_na_warmup_);
    internal::AmbientBarContextScope bar_scope(ambient, pine_bar_index(),
                                               scheduler_.bar_index_offset());
    position_entry_count_ = live_position_size() == 0.0
        ? 0 : adapter_.source_entry_slot_count();
    on_source_bar(bar);
    // The pass is over: a pre-fill average it held for the script goes
    // before the orders it placed settle (hold_script_average_price).
    release_script_average_price();
    // Handwritten/source-generated callbacks historically read and could
    // update the live Pine configuration fields directly.  Keep the adapter's
    // source policy view synchronized at the callback boundary; the generic
    // NativeRunSpec remains immutable for the run.
    adapter_.set_configuration(config_);
    if (capturing) selected_finish_evaluation();
    if (temporary_index) {
        --source_bar_index_;
        bar_index_ = previous_bar_index;
        barstate_islast_ = previous_barstate_islast;
    }
    finish_adapter_evaluation();
    if (chart_commit) {
        scheduler_mark_report_point(bar.timestamp);
        prev_bar_timestamp_ = bar.timestamp;
    }
}

// The drains that close one source evaluation once its body has run, in the
// order they always ran in. The replay of a selected window's pre-roll rows ends
// its evaluation with this same list (selected_replay_at_open).
void source::PineStrategyHost::finish_adapter_evaluation() {
    // Quiet-bar gates (pine_quiet_bar.hpp), as at the publication.
    using detail::QuietHook;
    using detail::skip_quiet;
    if (!skip_quiet(QuietHook::PendingCloses, adapter_.close_batch_callsites_.empty()))
        adapter_.flush_pending_closes();
#if PINEFORGE_PINE_QUIET_BAR_GATES
    // flush_pending_entries' own quiet gate, asked here instead of behind the
    // call (the UTC chart-day memo): with nothing delayed, batched or held, the flush
    // only resets the batch's close total. The gate is asked once either way,
    // so the probe counts what it always counted.
    if (adapter_.host_ != nullptr && adapter_.delayed_market_orders_.empty()
        && adapter_.pending_same_bar_commands_.empty() && adapter_.pending_entries_.empty()) {
        (void)skip_quiet(QuietHook::PendingEntries, true);
        adapter_.pending_same_bar_close_qty_ = 0.0;
    } else {
        adapter_.flush_pending_entries();
    }
#else
    adapter_.flush_pending_entries();
#endif
    if (!skip_quiet(QuietHook::BracketLegs, adapter_.pending_bracket_legs_.empty()))
        adapter_.flush_pending_bracket_legs();
    // After every command of this evaluation is in the kernel: a queued
    // relative strategy.exit whose parent entry is now a live request becomes
    // that parent's anchored bracket child.
    if (!skip_quiet(QuietHook::RelativeExits, adapter_.anchored_relative_legs_.empty()
                                              && adapter_.pending_relative_exits_.empty())) {
        adapter_.anchor_relative_exits();
    }
    adapter_.order_same_point_entries();
    adapter_.order_same_bar_limit_levels();
}

void source::PineStrategyHost::scheduler_publish_suppressed_tail(const Bar& bar) {
    // ab9714be pine_scheduler.cpp:222-231: the forming probe tail advances
    // source history and settles the already-matched broker book, but does
    // not invoke generated code or synthesize a range-end close.
    current_bar_ = bar;
    ++source_bar_index_;
    bar_index_ = source_bar_index_;
    barstate_islast_ = false;
    internal::AmbientDayPartitionScope chart_day_partition(
        NativeExecutionConsumer::bound(*this).pump_ambient(),
        chart_day_partition_.empty() ? nullptr : &chart_day_partition_);
    adapter_.begin_source_evaluation();
    // A selected pre-roll tail runs no body: it leaves an empty last-present
    // evaluation, so no earlier bar's signal outlives it.
    selected_clear_suppressed_evaluation(bar.timestamp);
    adapter_.observe_terminal_receipts();
    scheduler_mark_report_point(bar.timestamp);
    prev_bar_timestamp_ = bar.timestamp;
}

// The selected window's pre-roll capture hooks (pine_intent_state.hpp).
bool source::PineStrategyHost::selected_begin_evaluation(std::int64_t label_ms) {
    const detail::PreRollEvaluation pre_roll = detail::selected_pre_roll_evaluation(*this, label_ms);
    if (pre_roll.state == nullptr) return false;
    detail::reset_intent_evaluation(*pre_roll.state, label_ms, config_,
                                    adapter_.capture_replay_risk_config(), *pre_roll.point);
    pre_roll.state->capturing = true;
    return true;
}

void source::PineStrategyHost::selected_finish_evaluation() noexcept {
    detail::PineIntentState* const state = detail::selected_intents(*this);
    if (state == nullptr || !state->capturing) return;
    state->end_config = config_;
    state->end_risk = adapter_.capture_replay_risk_config();
    if (const NativeCurrentPointView* const point = detail::intent_live_point(*this))
        state->terminal_point = *point;
    state->capturing = false;
}

void source::PineStrategyHost::selected_clear_suppressed_evaluation(std::int64_t label_ms) {
    const detail::PreRollEvaluation pre_roll = detail::selected_pre_roll_evaluation(*this, label_ms);
    if (pre_roll.state == nullptr) return;
    detail::reset_intent_evaluation(*pre_roll.state, label_ms, config_,
                                    adapter_.capture_replay_risk_config(), *pre_roll.point);
}

// Commands keep the saved configuration and skip the trading-window gate.
// Risk setters have no time gate and capture is already closed.
struct source::PineStrategyHost::ReplayIntent {
    PineStrategyHost& host;

    void operator()(const detail::IntentEntry& row) const {
        admit_strategy_entry(row.id, row.is_long, row.limit_price, row.stop_price, row.qty,
                             row.comment, row.oca_name, row.oca_type, row.qty_type);
        host.send_entry(row.id, row.is_long, row.limit_price, row.stop_price, row.qty,
                        row.comment, row.oca_name, row.oca_type, row.qty_type);
    }
    void operator()(const detail::IntentClose& row) const {
        admit_strategy_close(row.id, row.comment, row.qty, row.qty_percent, row.immediately);
        host.orders().close(row.id, row.comment, row.qty, row.qty_percent, row.immediately, 0);
    }
    void operator()(const detail::IntentCloseToken& row) const {
        admit_strategy_close_token(row.id, row.comment, row.qty, row.qty_percent,
                                   row.immediately, row.callsite_token);
        host.orders().close(row.id, row.comment, row.qty, row.qty_percent, row.immediately,
                            row.callsite_token);
    }
    void operator()(const detail::IntentCloseAll&) const {
        admit_strategy_close_all();
        host.orders().close_all();
    }
    void operator()(const detail::IntentExit& row) const {
        admit_strategy_exit(row.id, row.from_entry, row.limit_price, row.stop_price,
                            row.trail_points, row.trail_offset, row.trail_price, row.qty_percent,
                            row.comment, row.qty, row.oca_name, row.profit_ticks, row.loss_ticks,
                            row.comment_profit, row.comment_loss, row.comment_trailing);
        host.send_exit(row.id, row.from_entry, row.limit_price, row.stop_price,
                       row.trail_points, row.trail_offset, row.trail_price, row.qty_percent,
                       row.comment, row.qty, row.oca_name, row.profit_ticks, row.loss_ticks,
                       row.comment_profit, row.comment_loss, row.comment_trailing);
    }
    void operator()(const detail::IntentExitCancelBracket& row) const {
        admit_strategy_exit_cancel_bracket(row.exit_id, row.from_entry, row.comment);
        host.withdraw_exit(row.exit_id, row.from_entry, row.comment);
    }
    void operator()(const detail::IntentCancel& row) const {
        admit_strategy_cancel(row.id);
        host.orders().cancel(row.id);
    }
    void operator()(const detail::IntentCancelAll&) const {
        admit_strategy_cancel_all();
        host.orders().cancel_all();
    }
    void operator()(const detail::IntentOrder& row) const {
        admit_strategy_order(row.id, row.is_long, row.qty, row.limit_price, row.stop_price,
                             row.oca_name, row.oca_type, row.comment);
        host.send_order(row.id, row.is_long, row.qty, row.limit_price, row.stop_price,
                        row.oca_name, row.oca_type, row.comment);
    }
    void operator()(const detail::IntentRiskDirection& row) const {
        host.set_pine_risk_direction(row.direction);
    }
    void operator()(const detail::IntentRiskMaxConsLossDays& row) const {
        host.set_pine_risk_max_cons_loss_days(row.value);
    }
    void operator()(const detail::IntentRiskMaxDrawdown& row) const {
        host.set_pine_risk_max_drawdown(row.value, row.percent);
    }
    void operator()(const detail::IntentRiskMaxIntradayLoss& row) const {
        host.set_pine_risk_max_intraday_loss(row.value, row.percent);
    }
    void operator()(const detail::IntentRiskMaxIntradayFilledOrders& row) const {
        host.set_pine_risk_max_intraday_filled_orders(row.limit);
    }
    void operator()(const detail::IntentRiskMaxPositionSize& row) const {
        host.set_pine_risk_max_position_size(row.value);
    }
};

namespace {

// A selected replay the engine cannot take, or that a native failure cut short,
// is the engine's fault and fails the run: it is never skipped quietly. After a
// native failure the consumer already holds the first cause and keeps it (its
// bar-open catch records only when nothing failed before).
[[noreturn]] void replay_invariant(const char* what) {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {}, what);
}

// Restore the live point and configuration even if a saved call throws.
// Only orders in the native book need a grant to trade at this open.
class ReplayBracket {
public:
    ReplayBracket(source::detail::PineIntentState& state, source::PineStrategyHost& host,
                  source::PineExecutionAdapter& adapter,
                  const source::PineStrategyConfig& config)
        : state_(&state), adapter_(&adapter), config_(&config) {
        if constexpr (!order_machine_decides) {
            consumer_ = &NativeExecutionConsumer::bound(host);
            if (!consumer_->begin_open_activation(host))
                replay_invariant("selected replay without an open activation scope");
        }
    }
    ReplayBracket(const ReplayBracket&) = delete;
    ReplayBracket& operator=(const ReplayBracket&) = delete;
    ~ReplayBracket() noexcept {
        state_->replay_point = nullptr;
        if (consumer_) consumer_->end_open_activation();
        adapter_->set_configuration(*config_);
    }

private:
    source::detail::PineIntentState* state_;
    NativeExecutionConsumer* consumer_ = nullptr;
    source::PineExecutionAdapter* adapter_;
    const source::PineStrategyConfig* config_;
};

}  // namespace

// Place the last pre-roll evaluation's rows once, before matching the
// first open in the window. The script itself does not run again.
void source::PineStrategyHost::selected_replay_at_open(const Bar& bar,
                                                      const NativeDecisionContext&) {
    pf_selected_window_config_v1 window{};
    if (!NativeExecutionConsumer::selected_window_admitted(*this, &window)
        || bar.timestamp < window.start_ms) {
        return;
    }
    detail::PineIntentState* const state = detail::selected_intents(*this);
    if (state == nullptr) replay_invariant("selected replay without its intent state");
    if (state->replayed) return;
    if (!state->has_evaluation) {
        state->replayed = true;
        return;
    }
    // The bar before the window left the book as it was: nothing held, nothing
    // working or queued in the source layer, no recalculation open.
    if (state->capturing) replay_invariant("selected replay inside a pre-roll capture bracket");
    if (state->label_ms >= window.start_ms)
        replay_invariant("selected replay of an evaluation labelled inside the window");
    if (live_position_size() != 0.0)
        replay_invariant("selected replay over a held position");
    if (adapter_.coof_recalc_active_)
        replay_invariant("selected replay inside a calc_on_order_fills recalculation");
    if (!adapter_.live_handles_.empty() || !adapter_.delayed_market_orders_.empty()
        || !adapter_.pending_same_bar_commands_.empty() || !adapter_.pending_entries_.empty()
        || !adapter_.close_batch_callsites_.empty() || !adapter_.pending_bracket_legs_.empty()
        || !adapter_.anchored_relative_legs_.empty()
        || !adapter_.pending_relative_exits_.empty()) {
        replay_invariant("selected replay over live requests or queued source commands");
    }
    // Marked before the bracket opens: a failure inside it never retries.
    state->replayed = true;
    const ReplayBracket bracket(*state, *this, adapter_, config_);
    const auto stop_if_failed = [this] {
        if (detail::run_kind(*this) == NativeLifecycleKind::Failed)
            replay_invariant("selected replay stopped by a native failure");
    };
    using detail::QuietHook;
    using detail::skip_quiet;

    // Restore the starting settings before sending the saved calls.
    state->replay_point = &state->terminal_point;
    assert_admitted_pine_replay_risk_config(state->start_risk);
    adapter_.restore_replay_risk_config(state->start_risk);
    adapter_.set_configuration(state->start_config);
    if constexpr (order_machine_decides) {
        apply_link_risk(link_, state->start_risk, state->end_risk);
    } else {
        adapter_.begin_source_evaluation();
        adapter_.observe_terminal_receipts();
        stop_if_failed();
        if (!skip_quiet(QuietHook::BracketLegs, adapter_.pending_bracket_legs_.empty())) {
            adapter_.flush_pending_bracket_legs({}, /*post_calculation=*/false,
                                               /*pre_script_drain=*/true);
        }
    }
    stop_if_failed();

    // Its statements, in the order the script made them.
    for (detail::PineIntentRow& row : state->rows) {
        state->replay_point = &row.point;
        adapter_.set_configuration(row.config);
        std::visit(ReplayIntent{*this}, row.payload);
        stop_if_failed();
    }

    // Restore the final settings without replaying any risk counters.
    state->replay_point = &state->terminal_point;
    adapter_.set_configuration(state->end_config);
    assert_admitted_pine_replay_risk_config(state->end_risk);
    adapter_.restore_replay_risk_config(state->end_risk);
    if constexpr (order_machine_decides) {
        // The link has already received each call, including the final limits.
        state->rows.clear();
        return;
    }
    finish_adapter_evaluation();
    stop_if_failed();

    // The terminal explicit-market policy of a process_orders_on_close pass,
    // which the close of that bar would have run: submit-only here, so the
    // reconciled entries stay working for the open matcher. The caller's own
    // quiet and count gate, as PineExecutionAdapter::on_bar_close asks it; the
    // policy keeps its own filters.
    const NativeDecisionContext& terminal = state->terminal_point.decision;
    const bool bound = adapter_.host_ != nullptr;
    const int bar_index = adapter_.projection_bar_index(terminal);
    std::size_t explicit_entries = 0;
    if (adapter_.config_.process_orders_on_close && adapter_.config_.pyramiding == 0
        && adapter_.modeled_input()) {
        for (const auto& handle : adapter_.live_handles_) {
            const auto found = adapter_.placement_.find(handle.incarnation);
            if (found != adapter_.placement_.end() && found->second.opening
                && found->second.family == PineOrderFamily::Entry
                && found->second.projection_created_bar == bar_index
                && std::isfinite(found->second.requested_qty)
                && found->second.requested_qty > 0.0) {
                ++explicit_entries;
            }
        }
    }
    if (!skip_quiet(QuietHook::TerminalExplicitMarket, bound && explicit_entries < 2))
        adapter_.apply_terminal_explicit_market_policy(terminal, false);
    stop_if_failed();

    // Spent only once it all succeeded. The retained configurations, the terminal
    // point and the replayed flag stay as the hash reads them.
    state->rows.clear();
}

// The Pine report series has one point per SOURCE slot this host published,
// which is not the kernel's per-calculation cadence: a calc_on_order_fills
// re-entry marks the slot it opened at the fill, the ordinary close
// calculation then marks nothing, and the probe's suppressed tail marks a
// slot generated code never calculated. The point also has to land inside
// this callback, before scheduler_record_broker_hash() folds the extremes it
// just moved and before scheduler_record_range_end() re-marks the curve's
// last point. So the cadence stays here and the recording does not: the
// kernel owns what a report point is — the extremes fold and the curve
// append in engine.hpp — reached through the run spec's report policy.
void source::PineStrategyHost::scheduler_mark_report_point(std::int64_t script_bar_ts) {
    detail::run_consumer(*this).mark_script_report_point(*this, script_bar_ts);
}

void source::PineStrategyHost::scheduler_record_broker_hash() {
    if (!broker_state_hash_recording_) return;
    const std::uint64_t execution = execution_consumer().continuation_hash();
    // As capture_script_continuation_hash: a carried read failure is thrown
    // before the cut hash is latched or recorded as a row.
    as_native_consumer(execution_consumer()).request_core().rethrow_book_read_failure();
    last_script_continuation_hash_ = execution;
    last_script_continuation_valid_ = true;
    broker_state_hashes_.push_back(broker_state_hash());
}

bool source::PineStrategyHost::adapter_core_sizes_default_opening(bool is_long) const {
    return adapter_.core_sizes_default_opening(is_long);
}

// A request reads the closing time of the bar whose expression is running.
int64_t source::PineStrategyHost::time_close() const {
    if (foreign_context_) return foreign_context_->close_ms;
    if (!request_delivery_stack_.empty()) {
        const auto& body = request_delivery_stack_.back();
        const std::string* tf = nullptr;
        if (body.runtime_cursor) tf = &body.runtime_cursor->timeframe;
        else {
            for (const auto& state : security_eval_states_) {
                if (state.sec_id == body.sec_id) {
                    tf = &state.tf;
                    break;
                }
            }
        }
        if (tf && !tf->empty()) {
            if (!symbol_calendar_.empty()) {
                const auto requested = native_calendar::parse_timeframe(*tf);
                if (requested) {
                    const auto period = dated_period(symbol_calendar_, body.body_open_ms, *requested,
                                                     syminfo_.timezone, syminfo_.session);
                    if (period) return period->close;
                }
            }
            return pine_time_close(body.body_open_ms, *tf, "", "", *tf,
                                   syminfo_.timezone, syminfo_.session);
        }
    }
    return chart_time_close();
}

int64_t source::PineStrategyHost::chart_time_close() const {
    return chart_bar_close_ms(current_bar_.timestamp);
}

int64_t source::PineStrategyHost::chart_bar_close_ms(int64_t stamp) const {
    const auto& consumer = detail::run_consumer(*this);
    if (const auto interval = consumer.script_period_interval(stamp))
        return interval->last_traded_close_ms;
    const auto timeframe = native_calendar::parse_timeframe(script_tf_);
    if (timeframe && timeframe->is_calendar() && timeframe->count() > 1) {
        // The enum-only compatibility projection below describes one period.
        // Use the run's full parsed interval for a calendar multiple, even
        // when the supplied chart aggregate is still developing.
        const auto interval = consumer.script_calendar_interval(stamp);
        return interval ? interval->last_traded_close_ms : na<int64_t>();
    }
    if (calendar_period_for(script_tf_) != CalendarPeriod::NONE) {
        return pine_time_close(stamp, script_tf_, "", "", script_tf_,
                               syminfo_.timezone, syminfo_.session);
    }
    return pineforge::detail::symbol_session_time_close(stamp, script_tf_, syminfo_.session,
                                                        syminfo_.timezone, script_tf_);
}

// TradingView's time(tf, session, tz, bars_back, timeframe_bars_back) (lab tv
// tapes te_time_bb_chart and te_time_bb_tf, tests/fixtures/time_bars_back):
// the chart bar bars_back names -- a past one from the chart's history, na
// before its first -- then the tf bar holding it, stepped timeframe_bars_back
// of its own bars. TradingView steps forward, and steps tf bars, on its
// symbol calendar, closed days included: NASDAQ:AAPL's Thursday 2025-04-17
// 15:45 bar reads its next bar at Monday 04-21 09:30 over Good Friday, its
// daily bar of 01-08 the next at 01-10 over the 01-09 closure, time("D", 0,
// -1) on 04-17 reads 04-21 and time("60", 0, 1) on Monday's 09:30 bar
// Thursday's 15:30. The host holds no calendar of closed days; the chart's
// history holds exactly the calendar's bars on every tape but one, whose
// history lacks bars TradingView's calendar holds (OANDA:XAUUSD's 17:00-18:00
// ET slot and Good Friday, the test's no-bar slots). So the host reads the
// bars from the input it retains (a batch's, or a stream's warmup); past its
// edges it walks the symbol's session calendar (session_trades_at): a batch's
// final bar asks the calendar for the bar after it, as a live bar does. One slot the input does
// not hold is read forward all the same: a session slot between two bars the input holds in one
// session day, or in any days of a session that never closes (unprinted_slot below).
namespace {

constexpr std::int64_t kTimeOffsetMinuteMs = 60'000;
// The farthest the calendar walk looks for a traded minute: past any
// weekend and any run of closed days.
constexpr int kTimeOffsetCalendarMinutes = 16 * 24 * 60;
// The most chart bars a step inside a tf bar may pass before it leaves it.
constexpr int kTimeOffsetBarsPerStep = 100'000;

}  // namespace

int64_t source::PineStrategyHost::pine_time_offset(int64_t bar_open_ms, int bars_back,
                                                   const std::string& tf,
                                                   const std::string& session,
                                                   const std::string& tz,
                                                   int timeframe_bars_back,
                                                   bool close) const {
    if (is_na(bar_open_ms) || is_na(bars_back) || is_na(timeframe_bars_back))
        return na<int64_t>();
    const std::string& sym_tz = syminfo_.timezone;
    const std::string& sym_session = syminfo_.session;
    const auto input = scheduler_.retained_input();
    const bool input_is_chart = scheduler_.retained_input_is_chart();
    const bool daily_chart = calendar_period_for(script_tf_) != CalendarPeriod::NONE;
    // A chart bar's own open (the input's stamp) and close, as the chart's
    // time and time_close read them (chart_time_close).
    const auto chart_open_of = [&](std::int64_t input_ms) -> std::int64_t {
        if (const auto interval = detail::run_consumer(*this).script_period_interval(input_ms))
            return interval->open_ms;
        return input_is_chart ? input_ms
                              : pine_time(input_ms, script_tf_, "", "", script_tf_, sym_tz,
                                          sym_session);
    };
    // Where the run holds TradingView's symbol calendar (set_symbol_calendar),
    // the chart bars ahead are its slots: the chart's next bar, the first bar
    // from an instant, a chart bar's close and a day's open and close are the
    // calendar's inside its days, whatever bars the history holds there
    // (OANDA:XAUUSD's 17:00 ET slot, Good Friday's session). Bars behind stay
    // the history's. The calendar's slots are an intraday chart's bars and a
    // 1D chart's days; a W, M or multi-day chart's bars are no calendar day,
    // so it reads its history.
    const std::int64_t chart_step_ms = static_cast<std::int64_t>(script_tf_seconds_) * 1000;
    const bool calendar_chart = !symbol_calendar_.empty()
        && (!daily_chart || (calendar_period_for(script_tf_) == CalendarPeriod::DAY
                             && script_tf_seconds_ == 86400));
    const auto chart_close_of = [&](std::int64_t open_ms) -> std::int64_t {
        if (const auto interval = detail::run_consumer(*this).script_period_interval(open_ms))
            return interval->last_traded_close_ms;
        if (const auto* day = calendar_chart ? symbol_calendar_day(open_ms) : nullptr) {
            return daily_chart || chart_step_ms <= 0 ? day->second
                                                     : std::min(open_ms + chart_step_ms, day->second);
        }
        return daily_chart ? pine_time_close(open_ms, script_tf_, "", "", script_tf_, sym_tz,
                                             sym_session)
                           : pineforge::detail::symbol_session_time_close(
                                 open_ms, script_tf_, sym_session, sym_tz, script_tf_);
    };
    const auto chart_slot_of = [&](std::int64_t ms) -> std::int64_t {
        if (const auto interval = detail::run_consumer(*this).script_period_interval(ms))
            return interval->open_ms;
        return pine_time(ms, script_tf_, "", "", script_tf_, sym_tz, sym_session);
    };
    // The first chart bar opening at or after `at`: the retained input's, else
    // the calendar's first traded chart slot.
    const auto chart_open_from = [&](std::int64_t at) -> std::int64_t {
        if (calendar_chart) {
            if (const std::int64_t slot = symbol_calendar_open_from(at); !is_na(slot)) return slot;
        }
        auto it = std::lower_bound(input.begin(), input.end(), at,
                                   [](const Bar& bar, std::int64_t value) {
                                       return bar.timestamp < value;
                                   });
        while (!input_is_chart && it != input.end() && chart_open_of(it->timestamp) < at)
            ++it;
        if (it != input.end()) return chart_open_of(it->timestamp);
        std::int64_t t = at;
        for (int k = 0; k < kTimeOffsetCalendarMinutes; ++k, t += kTimeOffsetMinuteMs) {
            if (session_trades_at(sym_session, sym_tz, t)) {
                const std::int64_t slot = chart_slot_of(t);
                return is_na(slot) || slot < at ? t : slot;
            }
        }
        return na<int64_t>();
    };
    // The last chart bar opening before `before`: the retained input's while
    // it holds the instant (a stream's warmup ends where its live bars
    // begin), else the calendar's last traded chart slot.
    const auto chart_open_before = [&](std::int64_t before) -> std::int64_t {
        if (calendar_chart) {
            if (const std::int64_t slot = symbol_calendar_open_before(before); !is_na(slot))
                return slot;
        }
        auto it = std::lower_bound(input.begin(), input.end(), before,
                                   [](const Bar& bar, std::int64_t value) {
                                       return bar.timestamp < value;
                                   });
        const bool held = !scheduler_.retains_stream() || it != input.end();
        if (held && it != input.begin()) return chart_open_of(std::prev(it)->timestamp);
        std::int64_t t = before - kTimeOffsetMinuteMs;
        for (int k = 0; k < kTimeOffsetCalendarMinutes; ++k, t -= kTimeOffsetMinuteMs) {
            if (session_trades_at(sym_session, sym_tz, t)) {
                const std::int64_t slot = chart_slot_of(t);
                return is_na(slot) || slot >= before ? t : slot;
            }
        }
        return na<int64_t>();
    };
    // A slot of the symbol's session that the input holds no bar for: the first one at or after
    // `from` and before `held`, the input's next chart bar past the bar or slot `after`.
    // TradingView reads the bar after a chart bar from its calendar for the symbol, not from the
    // chart's bars (tests/test_symbol_calendar_tapes.cpp, its opening note), and a calendar day
    // runs from its open to its close (set_symbol_calendar). A later bar of the same session day
    // therefore puts every session slot before it inside that day, with no calendar installed too:
    // the 09:05 bar of a 5-minute chart whose input goes on at 09:15 reads 09:10 next. Only the
    // calendar says whether a day went on past its last bar (an early close) or whether a day
    // without bars is one of its days (a holiday): there, on a D, W or M chart, and where no
    // session slot lies between, this is na and the input's next bar stands. A session that never
    // closes ("24x7" or none) has neither, so its slots are read across the trading-day roll and
    // at a day's edge too (observed on TradingView with a synthetic script).
    const auto unprinted_slot = [&](std::int64_t after, std::int64_t from,
                                    std::int64_t held) -> std::int64_t {
        if (daily_chart || chart_step_ms <= 0 || is_na(from) || is_na(held) || from <= after
            || from >= held
            || (!(sym_session.empty() || sym_session == "24x7")
                && pineforge::internal::session_trading_day_index(after, sym_tz, sym_session)
                    != pineforge::internal::session_trading_day_index(held, sym_tz, sym_session))) {
            return na<std::int64_t>();
        }
        for (std::int64_t t = from; t < held; t += kTimeOffsetMinuteMs) {
            if (!session_trades_at(sym_session, sym_tz, t)) continue;
            const std::int64_t slot = chart_slot_of(t);
            return is_na(slot) || slot < from ? t : slot;
        }
        return na<std::int64_t>();
    };
    // The chart bar after the one opening at `open_ms`: the retained input's
    // next bar, or the session slot before it that the input holds no bar for
    // (unprinted_slot); past the input, the calendar's first traded slot past
    // its close.
    const auto next_chart_open = [&](std::int64_t open_ms) -> std::int64_t {
        if (calendar_chart && symbol_calendar_day(open_ms) != nullptr) {
            if (const std::int64_t slot = symbol_calendar_open_from(open_ms + 1); !is_na(slot))
                return slot;
        }
        auto it = std::upper_bound(input.begin(), input.end(), open_ms,
                                   [](std::int64_t value, const Bar& bar) {
                                       return value < bar.timestamp;
                                   });
        while (!input_is_chart && it != input.end() && chart_open_of(it->timestamp) <= open_ms)
            ++it;
        if (it != input.end()) {
            const std::int64_t held = chart_open_of(it->timestamp);
            // A chart bar is at most one step long: nothing fits before a bar
            // that opens within one step of this one.
            if (is_na(held) || daily_chart || chart_step_ms <= 0
                || held - open_ms <= chart_step_ms) {
                return held;
            }
            const std::int64_t slot = unprinted_slot(open_ms, chart_close_of(open_ms), held);
            return is_na(slot) ? held : slot;
        }
        const std::int64_t end = chart_close_of(open_ms);
        return chart_open_from(is_na(end) || end <= open_ms ? open_ms + 1 : end);
    };
    // The first chart bar opening at or after `at`, stepping on from the bar
    // or slot `after`: chart_open_from's, or the session slot before it that
    // the input holds no bar for. The calendar's own slot stands as it is.
    const auto chart_open_past = [&](std::int64_t after, std::int64_t at) -> std::int64_t {
        const std::int64_t held = chart_open_from(at);
        if (calendar_chart && !is_na(symbol_calendar_open_from(at))) return held;
        const std::int64_t slot = unprinted_slot(after, at, held);
        return is_na(slot) ? held : slot;
    };

    // A chart bar before the current one is one the run has had: the
    // retained input's, na before its first (time[bars_back]). A stream's
    // live bars are past its warmup: the calendar's.
    const auto prior_chart_open = [&](std::int64_t open_ms) -> std::int64_t {
        auto it = std::lower_bound(input.begin(), input.end(), open_ms,
                                   [](const Bar& bar, std::int64_t value) {
                                       return bar.timestamp < value;
                                   });
        if (scheduler_.retains_stream() && it == input.end())
            return chart_open_before(open_ms);
        while (it != input.begin()) {
            --it;
            const std::int64_t prior = chart_open_of(it->timestamp);
            if (prior < open_ms) return prior;
        }
        return na<int64_t>();
    };

    std::int64_t chart_open = bar_open_ms;
    for (int k = 0; k < -bars_back && !is_na(chart_open); ++k)
        chart_open = next_chart_open(chart_open);
    for (int k = 0; k < bars_back && !is_na(chart_open); ++k)
        chart_open = prior_chart_open(chart_open);
    if (is_na(chart_open)) return na<int64_t>();

    // The chart's own timeframe without a session: the chart bars themselves.
    if ((tf.empty() || tf == script_tf_) && session.empty()) {
        for (int k = 0; k < -timeframe_bars_back && !is_na(chart_open); ++k)
            chart_open = next_chart_open(chart_open);
        for (int k = 0; k < timeframe_bars_back && !is_na(chart_open); ++k)
            chart_open = chart_open_before(chart_open);
        if (is_na(chart_open)) return na<int64_t>();
        return close ? chart_close_of(chart_open) : chart_open;
    }

    // A week or a month opens at its first traded day: the week of Martin
    // Luther King Day 2025 at Tuesday 01-21 on NASDAQ:AAPL, where the
    // calendar reads Monday (te-time-bb-tf-aapl1d). The day the chart's
    // history first trades in the period, when it trades later than the
    // calendar's first session day.
    const CalendarPeriod tf_period = calendar_period_for(tf.empty() ? script_tf_ : tf);
    // A day of the symbol calendar is its "D" bar.
    const bool calendar_days = session.empty() && tf_period == CalendarPeriod::DAY
        && internal::tf_to_clock_seconds(tf.empty() ? script_tf_ : tf) == 86400;
    const auto calendar_open_of = [&](std::int64_t ms) -> std::int64_t {
        if (session.empty() && (tz.empty() || tz == sym_tz)
            && (tf.empty() || tf == script_tf_)) {
            if (const auto interval = detail::run_consumer(*this).script_period_interval(ms))
                return interval->open_ms;
        }
        if (calendar_days) {
            if (const auto* day = symbol_calendar_day(ms)) return day->first;
        }
        return pine_time(ms, tf, session, tz, script_tf_, sym_tz, sym_session);
    };
    const auto tf_close_of = [&](std::int64_t open_ms) -> std::int64_t {
        if (session.empty() && (tz.empty() || tz == sym_tz)
            && (tf.empty() || tf == script_tf_)) {
            if (const auto interval = detail::run_consumer(*this).script_period_interval(open_ms))
                return interval->last_traded_close_ms;
        }
        if (calendar_days) {
            if (const auto* day = symbol_calendar_day(open_ms)) return day->second;
        }
        return pine_time_close(open_ms, tf, session, tz, script_tf_, sym_tz, sym_session);
    };
    const auto tf_open_of = [&](std::int64_t ms) -> std::int64_t {
        const std::int64_t open = calendar_open_of(ms);
        if (is_na(open) || !session.empty()
            || (tf_period != CalendarPeriod::WEEK && tf_period != CalendarPeriod::MONTH)) {
            return open;
        }
        if (internal::TradingPeriod::at(ms, sym_tz, sym_session, tf_period, tf_multiplier(tf)))
            return open;
        const std::int64_t first = chart_open_from(open);
        if (is_na(first) || calendar_open_of(first) != open) return open;
        const std::int64_t day = pine_time(first, "D", "", "", script_tf_, sym_tz, sym_session);
        return !is_na(day) && day > open ? day : open;
    };
    std::int64_t open = tf_open_of(chart_open);
    if (is_na(open)) return na<int64_t>();
    // A timeframe finer than the chart's steps by its own length and reads
    // the chart bar holding the instant it reaches: time("60", 0, -1) on a
    // daily bar is that bar, time("60", 0, 1) the bar before
    // (te-time-bb-tf-aapl1d / -btc1d / -eurusd1d).
    const int tf_seconds = internal::tf_to_clock_seconds(tf.empty() ? script_tf_ : tf);
    const int chart_seconds = internal::tf_to_clock_seconds(script_tf_);
    if (timeframe_bars_back != 0 && tf_seconds > 0 && chart_seconds > 0
        && tf_seconds < chart_seconds) {
        const std::int64_t at = open - static_cast<std::int64_t>(timeframe_bars_back)
                                           * tf_seconds * 1000;
        const std::int64_t held = chart_open_before(at + 1);
        if (is_na(held)) return na<int64_t>();
        return close ? chart_close_of(held) : held;
    }
    for (int k = 0; k < -timeframe_bars_back && !is_na(open); ++k) {
        // The first chart bar past this tf bar's end that a tf bar holds.
        const std::int64_t end = tf_close_of(open);
        std::int64_t at = chart_open_past(open, is_na(end) || end <= open ? open + 1 : end);
        std::int64_t next = na<int64_t>();
        for (int guard = 0; guard < kTimeOffsetBarsPerStep && !is_na(at); ++guard) {
            next = tf_open_of(at);
            if (!is_na(next) && next > open) break;
            next = na<int64_t>();
            at = next_chart_open(at);
        }
        open = next;
    }
    for (int k = 0; k < timeframe_bars_back && !is_na(open); ++k) {
        // The last chart bar before this tf bar's open that a tf bar holds.
        std::int64_t at = chart_open_before(open);
        std::int64_t prev = na<int64_t>();
        for (int guard = 0; guard < kTimeOffsetBarsPerStep && !is_na(at); ++guard) {
            prev = tf_open_of(at);
            if (!is_na(prev) && prev < open) break;
            prev = na<int64_t>();
            at = chart_open_before(at);
        }
        open = prev;
    }
    if (is_na(open)) return na<int64_t>();
    return close ? tf_close_of(open) : open;
}

void source::PineStrategyHost::finish_applied_admission(
        const native_order::ExecutionAppliedEvent& event,
        const NativeDecisionContext& context) {
    const bool recalculation_due = scheduler_.coof_recalculation_due(event, context, *this);
    if (!recalculation_due && !config_.calc_on_every_history_tick) record_applied_range_end();
    // A process-on-close fill can append admission events after on_native_bar.
    // Retire that completed tail without recapturing the broker-state row:
    // F0a preserves the existing recording and continuation boundaries.
    // A synchronous fill inside an unfinished command is folded by the
    // enclosing on_bar_close instead.
    if (!recalculation_due && context.is_terminal_sub_bar
        && context.coordinate.provenance == NativePriceProvenance::AfterCalculationClose
        && !adapter_.admission_journal.has_unfinished_events()) {
        adapter_.finish_admission_bar();
    }
}

} // namespace pineforge

namespace pineforge {

void source::PineStrategyHost::stage_symbol_feed_views() {
    if (symbol_feed_views_.size() != symbol_feeds_.size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "request data: symbol feed view table is out of sync");
    std::vector<NativeInstrumentFeedView> descriptors(symbol_feed_views_.size());
    std::vector<const NativeInstrumentFeedView*> slots(symbol_feed_views_.size(), nullptr);
    for (std::size_t i = 0; i < symbol_feed_views_.size(); ++i) {
        const BorrowedFeedSlot& slot = symbol_feed_views_[i];
        if (!slot.present) continue;
        descriptors[i] = {{slot.bars, slot.size}, slot.close_ms};
        slots[i] = &descriptors[i];
    }
    NativeExecutionConsumer::bound(*this).stage_instrument_feed_views(
        slots.empty() ? nullptr : slots.data(), slots.size());
}

}  // namespace pineforge

// ---- the script's account-currency conversions ------------------------------
// strategy.convert_to_account, strategy.convert_to_symbol and
// request.currency_rate (pine_strategy_host.hpp states the rule). The rate is a
// host input: these read what the host supplied, and where it supplied nothing
// they refuse. Nothing here guesses a rate, and the ledger's 1.0 fallback is
// never taken for one.

namespace pineforge {

namespace {

// Why a conversion has no answer: the failure's closed `reason` value and the
// clause that ends its English text.
struct CurrencyRefusal {
    const char* reason;
    const char* detail;
};
constexpr CurrencyRefusal kCurrencyInvalid{
    "invalid_currency", "a currency is missing or invalid"};
constexpr CurrencyRefusal kCurrencyRateUnavailable{
    "rate_unavailable", "the host supplied no rate in effect at that time"};
constexpr CurrencyRefusal kCurrencyPairUnsupported{
    "unsupported_pair",
    "the host-supplied rate converts only between the symbol currency and the account currency"};

// request.currency_rate carries no request site of its own: the generated call
// passes none. Its warnings share this one site identity, below every
// request.security site (those count from 0), so a run records the first
// refused request and a repeat adds nothing.
constexpr int kCurrencyRateWarningSite = -1;

// strategy.convert_to_account / convert_to_symbol call sites lowered to
// strategy_convert_identity_or_warn: site n records under -2 - n, below both
// request.security sites (>= 0) and request.currency_rate (-1), so each
// conversion call site warns once per run and never hides another's record.
constexpr int kConvertIdentityWarningSiteBase = -2;

// A currency code two sides can be compared by: letters and digits, as
// TradingView spells its codes. An empty code, any other text and Pine's
// currency.NONE name no currency, so they never prove two sides equal.
bool currency_code_valid(const std::string& code) noexcept {
    if (code.empty() || code.size() > 32 || code == "NONE") return false;
    for (const char c : code) {
        const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!letter && !(c >= '0' && c <= '9')) return false;
    }
    return true;
}

}  // namespace

struct source::PineStrategyHost::CurrencyConversion {
    // The request, as a refusal names it: the failure's closed `function`
    // value, the Pine spelling for the English text, and the evaluation.
    const char* function;
    const char* spelling;
    const std::string& from;
    const std::string& to;
    const std::string& account_currency;
    const std::string& symbol_currency;
    std::int64_t at_ms;
    // The answer. `reason` is null when there is one: the same currency on
    // both sides (`identity`), or the supplied rate r(t), in account-currency
    // units per one unit of the symbol's currency; `to_account` says whether
    // the request runs symbol -> account, the direction r(t) is quoted in.
    // Otherwise `reason` and `detail` are the refusal's.
    const char* reason;
    const char* detail;
    bool identity;
    bool to_account;
    double account_per_symbol;

    // The coded failure of the refusal: its code and canonical arguments.
    RunFailureValue failure() const {
        return make_run_failure(
            RunFailureCode::currency_conversion_rate_unavailable,
            {{"function", function}, {"reason", reason}, {"from", from}, {"to", to},
             {"account_currency", account_currency}, {"symbol_currency", symbol_currency},
             {"time_ms", at_ms}});
    }

    // Stops the run: the transport every coded source failure takes.
    [[noreturn]] void refuse() const {
        throw coded<std::runtime_error>(
            failure(),
            std::string(spelling) + ": no account-currency conversion rate for \"" + from
                + "\" to \"" + to + "\" at time " + std::to_string(at_ms)
                + " (symbol currency \"" + symbol_currency + "\", account currency \""
                + account_currency + "\"): " + detail);
    }

    // The same code and arguments as a run warning, for the request that was
    // told to answer na instead of stopping. A warning that cannot be
    // recorded marks the run's warnings unavailable: it is never dropped.
    void warn(BacktestEngine& host, int site_id = kCurrencyRateWarningSite) const noexcept {
        try {
            const RunFailureValue value = failure();
            if (value.code == RunFailureCode::currency_conversion_rate_unavailable
                && value.args) {
                NativeExecutionConsumer::bound(host).record_live_run_warning(
                    site_id, run_failure_code_name(value.code),
                    std::string(*value.args));
                return;
            }
        } catch (...) {
            NativeExecutionConsumer::mark_run_warnings_unavailable(host);
            return;
        }
        NativeExecutionConsumer::mark_run_warnings_unavailable(host);
    }
};

source::PineStrategyHost::CurrencyConversion source::PineStrategyHost::currency_conversion(
        const char* function, const char* spelling, const std::string& from,
        const std::string& to, const std::string& account_currency,
        std::int64_t at_ms) const {
    // Q is the currency of the symbol being evaluated. While a foreign request
    // site's payload runs, syminfo_ is that site's symbol (run_foreign_site_bar
    // swaps it in) and the chart's own facts wait in the site. The host's rate
    // is quoted against the chart symbol's currency, whichever symbol is being
    // evaluated.
    const std::string& symbol_currency = syminfo_.currency;
    const std::string& chart_currency =
        foreign_context_ != nullptr ? foreign_context_->syminfo.currency : symbol_currency;
    CurrencyConversion conversion{function, spelling, from, to, account_currency,
                                  symbol_currency, at_ms, nullptr, nullptr, false, false,
                                  std::numeric_limits<double>::quiet_NaN()};
    const auto no_answer = [&conversion](const CurrencyRefusal& why) {
        conversion.reason = why.reason;
        conversion.detail = why.detail;
        return conversion;
    };
    if (!currency_code_valid(from) || !currency_code_valid(to)
        || !currency_code_valid(account_currency) || !currency_code_valid(symbol_currency)) {
        return no_answer(kCurrencyInvalid);
    }
    if (from == to) {
        conversion.identity = true;
        return conversion;
    }
    // The two directions the host's rate answers: symbol -> account and back.
    conversion.to_account = from == symbol_currency && to == account_currency;
    const bool to_symbol = from == account_currency && to == symbol_currency;
    if (!conversion.to_account && !to_symbol) return no_answer(kCurrencyPairUnsupported);
    // The same currency on both sides, decided by the codes alone: no rate is
    // read, and a supplied rate of 1 for two different currencies is not this.
    if (account_currency == symbol_currency) {
        conversion.identity = true;
        return conversion;
    }
    // A foreign symbol quoted in another currency has no supplied rate.
    if (symbol_currency != chart_currency) return no_answer(kCurrencyPairUnsupported);
    // Host data only: an explicit scalar, or a curve point in effect at at_ms.
    // The ledger's 1.0 fallback answers neither question.
    if (!has_account_currency_fx_at(at_ms)) return no_answer(kCurrencyRateUnavailable);
    conversion.account_per_symbol = supplied_account_currency_fx_at(at_ms);
    return conversion;
}

double source::PineStrategyHost::strategy_convert_to_account(
        double value, const std::string& account_currency, std::int64_t at_ms) {
    // An amount in the symbol's currency, wanted in the account's.
    const CurrencyConversion conversion = currency_conversion(
        "convert_to_account", "strategy.convert_to_account", syminfo_.currency,
        account_currency, account_currency, at_ms);
    if (conversion.reason != nullptr) conversion.refuse();
    return conversion.identity ? value : value * conversion.account_per_symbol;
}

double source::PineStrategyHost::strategy_convert_to_symbol(
        double value, const std::string& account_currency, std::int64_t at_ms) {
    // An amount in the account's currency, wanted in the symbol's.
    const CurrencyConversion conversion = currency_conversion(
        "convert_to_symbol", "strategy.convert_to_symbol", account_currency,
        syminfo_.currency, account_currency, at_ms);
    if (conversion.reason != nullptr) conversion.refuse();
    return conversion.identity ? value : value / conversion.account_per_symbol;
}

double source::PineStrategyHost::strategy_convert_identity_or_warn(
        double value, CurrencyConversionDirection direction, int call_site,
        const std::string& account_currency, std::int64_t at_ms) {
    // The value comes back as it came in on every path. Only the decision of
    // the rule above is read, to say whether this executed call lacked a rate.
    const bool to_account = direction == CurrencyConversionDirection::to_account;
    const CurrencyConversion conversion =
        to_account ? currency_conversion("convert_to_account", "strategy.convert_to_account",
                                         syminfo_.currency, account_currency,
                                         account_currency, at_ms)
                   : currency_conversion("convert_to_symbol", "strategy.convert_to_symbol",
                                         account_currency, syminfo_.currency,
                                         account_currency, at_ms);
    if (conversion.reason != nullptr) {
        // A negative ordinal is not a generated site: it shares site 0's
        // identity rather than colliding with request.currency_rate's. The
        // upper clamp keeps -2 - n inside int.
        const int ordinal = call_site < 0 ? 0
            : std::min(call_site, std::numeric_limits<int>::max() + kConvertIdentityWarningSiteBase);
        const int site = kConvertIdentityWarningSiteBase - ordinal;
        conversion.warn(*this, site);
    }
    return value;
}

double source::PineStrategyHost::request_currency_rate(
        const std::string& from, const std::string& to, const std::string& account_currency,
        std::int64_t at_ms, bool ignore_invalid_currency) {
    const CurrencyConversion conversion = currency_conversion(
        "currency_rate", "request.currency_rate", from, to, account_currency, at_ms);
    if (conversion.reason != nullptr) {
        if (!ignore_invalid_currency) conversion.refuse();
        // na instead of a stop, and never silently: the run's warnings name the
        // request that had no rate.
        conversion.warn(*this);
        return std::numeric_limits<double>::quiet_NaN();
    }
    if (conversion.identity) return 1.0;
    return conversion.to_account ? conversion.account_per_symbol
                                 : 1.0 / conversion.account_per_symbol;
}

// Pine's timeframe.change(tf) behind the generated class-scope call. The
// namespace-level tf_change takes a calendar timeframe's unit from its last
// character and drops the count, so "2D" answered as "D" does: true on every
// trading day. TradingView reports the opening of a new requested period, and
// its N-day periods are N trading dates counted from the year's first
// (multi_day_periods.hpp). The two bars are therefore compared by the open of
// the period of that partition holding each: the partition an N-day
// request.security reads (scheduler_prepare_security_sequence), from the same
// feeds and symbol facts. The zero-stamp guard, a single-unit or intraday
// timeframe, a W or M multiple, another symbol's requested context and a
// partition the rule does not yield stay the namespace-level answer.
//
// The run's partitions are parked in the consumer's host-state slot for this
// host and run (detail::TimeframeChangeState, pine_host_reads.hpp), never in
// this object, whose layout is the generated script's ABI. Each is planned on
// the first call naming its timeframe -- a timeframe the rule yields no
// partition for is kept as that answer -- and read until the consumer drops
// the state as the next run begins, before that run's prepare: it reads the
// bars of the run that planned it. Planning walks the run's feeds, so no call
// repeats it: the slot has no switch, unlike the consumer's host cache, and
// keeps a row for every N-day timeframe the script names. Outside a running
// run the namespace-level answer applies without planning a partition.
bool source::PineStrategyHost::tf_change(std::int64_t prev_ms, std::int64_t curr_ms,
                                         const std::string& tf, const std::string& tz,
                                         const std::string& session) const {
    if (prev_ms == 0 || curr_ms == 0) return false;
    const int days = multi_day_count(tf);
    if (days == 0 || foreign_context_ != nullptr || tz != syminfo_.timezone
        || session != syminfo_.session) {
        return pineforge::tf_change(prev_ms, curr_ms, tf, tz, session);
    }
    const auto build_partition = [&] {
        const auto bars = scheduler_.retained_input();
        MultiDayFeeds feeds;
        feeds.days = days;
        feeds.chart = bars.data();
        feeds.n_chart = static_cast<int>(bars.size());
        feeds.daily_chart = internal::tf_to_clock_seconds(input_tf_) == 86400;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (aux_security_feed_enabled()) {
            feeds.aux = aux_security_bars_.data();
            feeds.n_aux = aux_security_bars_.size();
        }
#endif
        feeds.tz = syminfo_.timezone;
        feeds.session = syminfo_.session;
        feeds.exchange_calendar = feed_defines_sessions(symbol_calendar_);
        return counted_date_source(feeds, tf);
    };
    detail::TimeframeChangeState* const change_state = detail::timeframe_change_state(*this);
    TimeframeAggregator::PeriodSource* const periods = change_state == nullptr
        ? nullptr
        : detail::timeframe_change_periods(*change_state, days, build_partition);
    std::int64_t prev_open = 0;
    std::int64_t curr_open = 0;
    bool last = false;
    if (periods == nullptr || !periods->stamp_at(prev_ms, prev_open, last)
        || !periods->stamp_at(curr_ms, curr_open, last)) {
        return pineforge::tf_change(prev_ms, curr_ms, tf, tz, session);
    }
    return prev_open != curr_open;
}

internal::TradingCalendarScope source::PineStrategyHost::scoped_trading_days() const {
    const bool own = foreign_context_ == nullptr;
    return {own && has_native_daily_feed() ? &chart_day_partition_ : nullptr,
            own ? &symbol_calendar_ : nullptr, syminfo_.timezone, syminfo_.session};
}

std::int64_t source::PineStrategyHost::pine_time_tradingday_calendar(std::int64_t bar_ms) const {
    return scoped_trading_days().trading_day_ms(bar_ms);
}

}  // namespace pineforge
