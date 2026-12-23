#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/query_refusal.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/exit_scratch.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>
#include "counted_dates.hpp"
#include "multi_day_periods.hpp"
#include "order_link_hash_prefix.hpp"
#include "order_link_run.hpp"
#include "../engine_internal.hpp"
#include "../native_feed_period.hpp"
#include "../report_replay.hpp"
#include "../report_value_invalid.hpp"
#include "../session_grid_policy.hpp"
#include "../strategy_module_symbol.hpp"
#include "../timezone.hpp"
#include "../native_execution_consumer.hpp"
#include "../canonical_json.hpp"
#include "pine_account_currency.hpp"
#include "pine_host_reads.hpp"
#include "pine_intent_state.hpp"
#include "pine_position_tail.hpp"
#include "pine_run_failure.hpp"
#include "pine_value_admission.hpp"
#include "pine_value_admit_decl.hpp"
#include "pine_value_admit_risk.hpp"
#include "pine_command_scratch_production.hpp"
#include "exit_scratch_versions_production.hpp"
#include "pine_memory_plan.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <sys/mman.h>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <unistd.h>

extern "C" int strategy_declares_bar_magnifier() PF_WEAK_STRATEGY_EXPORT;

namespace pineforge {
using namespace source;

namespace {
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
    ::pineforge::detail::StoreLease lease;
    std::unique_ptr<::pineforge::detail::ScratchBacking> exit_backing;
    ::pineforge::detail::CommandScratchStore exit{
        command_scratch_config(page_size, source::detail::exit_scratch_key_order()),
        exit_backing.get()};
    source::detail::ExitScratchContext exit_context{exit, {}};
    source::detail::ExitScratchVersionsProduction exit_versions;

    SourceExitScratchRun(CacheCapacity capacity, const CacheDefaults::LinkWindows& policy)
        : exit_backing(source::detail::make_command_scratch_backing(page_size,
              capacity.reserve_lines(lease, ::pineforge::detail::Store::exit, page_size))),
          exit_versions(exit, policy) {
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

[[noreturn]] void reject_begin_bar(int index, const char* field, const char* detail,
                                   const char* reason) {
    throw coded<std::invalid_argument>(
        RunFailureCode::chart_bars_rejected,
        {{"index", index}, {"field", field}, {"reason", reason}},
        "bar[" + std::to_string(index) + "]." + field + (detail ? detail : ""));
}

// Validate the borrowed public begin array before the source provider stages
// syminfo, inputs, adapter state, or a native run spec.  This mirrors the
// chart and stream shape checks. The run's feed declaration sets the price
// range at preflight, along with the calendar and slot-label checks.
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
        if (!std::isnan(bar.volume) && (!std::isfinite(bar.volume) || bar.volume < 0.0)) {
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

namespace {
TradeLedger::TextProjection project_trade_text(const TradeLedger&, std::size_t, TradeLedger::ReportText);
}

source::PineStrategyHost::PineStrategyHost()
    : NativeStrategyHost(),
      adapter_(*this),
      _src_series_active_(scheduler_.language()._src_series_active_),
      _src_open_(scheduler_.language()._src_open_),
      _src_high_(scheduler_.language()._src_high_),
      _src_low_(scheduler_.language()._src_low_),
      _src_close_(scheduler_.language()._src_close_),
      _src_volume_(scheduler_.language()._src_volume_),
      _src_hl2_(scheduler_.language()._src_hl2_),
      _src_hlc3_(scheduler_.language()._src_hlc3_),
      _src_ohlc4_(scheduler_.language()._src_ohlc4_),
      _src_hlcc4_(scheduler_.language()._src_hlcc4_) {
    // ab9714be LegacyCompatibilityConsumer::refuse was a no-op on this handle.
    host_mutation_guard_inert_ = true;
    trades_.set_text_projection(project_trade_text);
    static constexpr NativeExecutionConsumer::InputHooks hooks{
        [](void* owner) noexcept {
            auto& host = *static_cast<PineStrategyHost*>(owner);
            host.scheduler_.release_batch_input();
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
            // The batch input is gone, so the finer feed must not keep
            // pointing at it, even when the run ended before its last bar.
            if (host.aux_security_finer_feed_ && !host.scheduler_.retains_stream())
                host.aux_security_finer_feed_->release_chart();
#endif
            const auto failed = [&host](const char* operation, const std::exception& error) {
                // Cleanup cannot throw or replace the original run failure.
                if (host.last_run_status_) return;
                host.last_run_status_ = 1;
                try {
                    note_run_failure(host, operation, error);
                } catch (...) {}
            };
            // A stream or an interrupted batch can end without another
            // calculation. Retire only what its writer has already accepted.
            try {
                if (detail::run_consumer(host).streams_closed_rows(host)) {
                    pf_report_sink_receipt_v1 receipt{};
                    receipt.struct_size = sizeof receipt;
                    receipt.version = 1;
                    host.report_sink_receipt_v1(&receipt);
                    if (!receipt.complete && receipt.count_t > static_cast<std::int64_t>(host.trades_.base()))
                        host.scheduler_seal_closed_rows(receipt.count_t, host.position_side_ == PositionSide::FLAT
                            ? std::numeric_limits<std::int64_t>::min() : host.position_entry_time_);
                }
                if (host.scheduler_.retains_stream()
                    && host.native_state().completion == NativeCompletion::StreamEnded)
                    host.link_.end();
            } catch (const std::exception& error) {
                failed("stream end", error);
            }
            // Finish the last seal using the running terms, then publish
            // accepted host edits even if the run failed.
            try {
                host.finish_settings();
            } catch (const std::exception& error) {
                failed("install settings", error);
            }
        },
        [](void* owner) -> SettingEdits* {
            auto& host = *static_cast<PineStrategyHost*>(owner);
            if (host.settings_in_use()) return &detail::timeframe_change_state(host)->next;
            host.restore_host_limits();
            return nullptr;
        }, &PineMemoryPlan::count
    };
    NativeExecutionConsumer::bound(*this).set_host_cleanup(
        this, hooks, [](void* owner) noexcept {
            static_cast<PineStrategyHost*>(owner)->adapter_.release_run_results();
        });
}

struct source::PineStrategyHost::RequestedSession {
    explicit RequestedSession(const SymInfo& symbol)
        : calendar(native_calendar::parse_session(symbol.session, symbol.timezone)) {}
    void read_in(const std::string& tf) {
        if (frame.literal() == tf) return;
        frame = native_calendar::parse_timeframe(tf).value_or(native_calendar::Timeframe{});
        seconds = request_clock_seconds(tf);
        at.reset();
    }
    std::optional<native_calendar::SessionCalendar> calendar;
    native_calendar::Timeframe frame;  // not valid in a run of one bar that names no timeframe
    int seconds = 0;
    native_calendar::SessionDayMemo memo;
    // The last looks for a bar that the input lacks (pine_time_offset), as every bar of a day asks
    // the same again. `open` is na where no bar was missing.
    struct MissingBar {
        int seconds = 0;  // of the timeframe; 0: not used yet
        std::int64_t last = 0, from = 0, held = 0, open = 0;
    };
    std::array<MissingBar, 8> missing;
    std::size_t next_missing = 0;
    // What the symbol's bars tell about openings that the hours leave open.
    std::optional<internal::EarlyOpenings> openings;

    // A registered site has an id. Requests made during a run share id -1
    // but each cursor has its own instance, even in the same timeframe.
    using Site = std::pair<int, std::uint64_t>;
    static Site site_of(const RequestDeliveryFrame& delivery) {
        return {delivery.sec_id, delivery.runtime_cursor ? delivery.runtime_cursor->request_instance : 0};
    }
    struct Neighbours {
        std::int64_t current;
        std::optional<std::int64_t> before;
    };
    std::map<Site, Neighbours> delivered;

    void publish(const RequestDeliveryFrame& delivery) {
        const auto open = delivery.body_open_ms;
        auto& bars = delivered.try_emplace(site_of(delivery), Neighbours{open, {}}).first->second;
        // A forming bar can be delivered many times, including at its close.
        if (bars.current != open) bars = {open, bars.current};
    }

    // The request and the opening `flags` belong to.
    Site site{};
    std::optional<std::int64_t> at;
    SessionFlags flags;
};

std::uint64_t source::PineStrategyHost::broker_state_hash_projection() const {
    // Fold current source/generic state with the last script-point
    // continuation. Recording only controls whether the per-bar array is
    // retained; the continuation snapshot keeps the scalar independent of
    // that switch and of NativeCompleted teardown.
    auto execution = last_script_continuation_hash_;
    if (!last_script_continuation_valid_) {
        execution = execution_consumer().continuation_hash();
        // A read failure carried out of the fold is thrown before using its result.
        as_native_consumer(execution_consumer()).request_core().rethrow_book_read_failure();
    }
    if (const auto& request = chart_clock_.request; request && !request->delivered.empty()) {
        BrokerStateHashSink f;
        f.h = execution;
        f.s("pineforge-stream-request-openings/v1");
        f.u(request->delivered.size());
        for (const auto& [site, bars] : request->delivered) {
            f.i(site.first);
            f.u(site.second);
            f.i(bars.current);
            f.b(bars.before.has_value());
            if (bars.before) f.i(*bars.before);
        }
        execution = f.h;
    }
    return broker_state_hash_from_execution_hash(execution);
}

std::optional<double> source::PineStrategyHost::native_liquidation_price() const {
    return link_.liquidation_price();
}

double source::PineStrategyHost::margin_liquidation_price() const {
    return link_.liquidation_tick().value_or(na<double>());
}

namespace {
void admit_overrides(const StrategyOverrides& overrides) {
    if (std::isinf(overrides.default_qty_value)) {
        throw coded<std::invalid_argument>(
            RunFailureCode::setting_rejected,
            {{"entrypoint", "strategy_set_override"},
             {"reason", "number_out_of_finite_range"}},
            "default_qty_value: number out of finite range");
    }
}

// Generated setters send one field per call. Keep the same precedence
// when accumulating those calls and when applying them to a declaration.
template<class Settings>
Settings apply_overrides(Settings config, const StrategyOverrides& overrides) {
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
    if (overrides.close_entries_rule >= 0) {
        if constexpr (std::is_same_v<Settings, StrategyOverrides>)
            config.close_entries_rule = overrides.close_entries_rule;
        else
            config.close_entries_rule_any = overrides.close_entries_rule != 0;
    }
    if (overrides.max_unfilled_orders >= 0)
        config.max_unfilled_orders = static_cast<decltype(config.max_unfilled_orders)>(
            overrides.max_unfilled_orders);
    if (overrides.backtest_fill_limits_assumption >= 0)
        config.backtest_fill_limits_assumption = overrides.backtest_fill_limits_assumption;
    return config;
}

// An earlier patch must stay in place while it still supplies any field.
// The empty patch also configures the host, even without a supplied field.
std::uint64_t override_fields(const StrategyOverrides& value) {
    const bool supplied[] = {
        !std::isnan(value.initial_capital), !std::isnan(value.commission_value),
        !std::isnan(value.default_qty_value), value.pyramiding >= 0, value.slippage >= 0,
        value.commission_type >= 0, value.default_qty_type >= 0,
        value.process_orders_on_close >= 0, value.calc_on_order_fills >= 0,
        value.close_entries_rule >= 0, value.max_unfilled_orders >= 0,
        value.backtest_fill_limits_assumption >= 0
    };
    std::uint64_t fields = 1;
    for (bool field : supplied) fields = (fields << 1) | field;
    return fields;
}
} // namespace

StagedConfiguration source::PineStrategyHost::staged_configuration() const {
    StagedConfiguration staged;
    staged.syminfo = syminfo_;
    staged.syminfo.mintick = syminfo_mintick_;
    staged.syminfo.qty_step = symbol_grid(syminfo_mintick_, qty_step_).step;
    if (std::isfinite(qty_step_) && qty_step_ > 0.0) staged.quantity_grid = qty_step_;
    staged.chart_timezone = chart_timezone_;
    if (!account_fx_identity_) staged.account_fx = account_currency_fx_;
    staged.instrument_feeds.reserve(symbol_feed_views_.size());
    for (std::size_t i = 0; i < symbol_feed_views_.size(); ++i) {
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
    if (settings_in_use()) return;
    // Script statements last one run. Restore the host's starting limits
    // before projecting the next run, including its explicit arguments.
    restore_host_limits();
    if (::pineforge::detail::StoreMemory::current()) {
        const auto& windows = NativeExecutionConsumer::bound(*this).host_windows();
        symbol_feed_views_.admit(::pineforge::detail::Store::instruments, windows.feed_window_bytes,
                                report_scratch_directory(), scratch_io_policy_for_run());
        for (auto* field : {symbol_calendar_opens_.get(), symbol_calendar_closes_.get()})
            if (field) field->admit(::pineforge::detail::Store::days, windows.calendar_window_bytes,
                                    report_scratch_directory(), scratch_io_policy_for_run());
    }
    if (args.syminfo) {
        syminfo_ = *args.syminfo;
        // A missing declaration uses the handle's step for this call.
        double step = syminfo_.qty_step;
        if (!std::isfinite(step) || step <= 0.0) {
            const auto declared = syminfo_metadata_.find("qty_step");
            step = declared != syminfo_metadata_.end()
                ? declared->second : get_syminfo_metadata("mincontract");
        }
        if (std::isfinite(step) && step > 0.0) qty_step_ = step;
    }
    if (args.inputs) inputs_ = *args.inputs;
    if (args.is_stream && native_security_feed_enabled()) {
        throw coded<std::runtime_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "stream_native_security_feed"}},
            "native request.security feed supports historical runs only");
    }
    // Other symbols' feeds and recorded series have no realtime ingress either.
    if (args.is_stream && (!symbol_feed_views_.empty() || !recorded_series_.empty())) {
        throw coded<std::runtime_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "stream_symbol_feeds"}},
            "request.security symbol feeds and recorded request series support historical "
            "runs only");
    }
    // Nor have the chart's own bars.
    if (args.is_stream && !chart_bars_.empty()) {
        throw coded<std::runtime_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "stream_symbol_feeds"}},
            "the chart's own bars support historical runs only");
    }

    std::string effective_input = args.input_tf;
    if (effective_input.empty() && args.n >= 2 && args.bars != nullptr) {
        effective_input = detail::timeframe_of_rows(args.bars, args.n, args.script_tf);
    }
    // "1D" and "D" are the same timeframe. Bars of the chart's own timeframe
    // take the chart's text here, whether theirs was stated or found out.
    // Nothing behind this place can tell the two apart, and the driver
    // keeps the labels of the supplied bars.
    if (internal::same_timeframe(effective_input, args.script_tf)) {
        effective_input = args.script_tf;
    }
    if (!(args.n < 2 && !args.is_stream)) {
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

    PineStrategyConfig effective = apply_overrides(config_, override_);
    if (args.overrides_opaque) {
        const auto* overrides = static_cast<const StrategyOverrides*>(args.overrides_opaque);
        admit_overrides(*overrides);
        effective = apply_overrides(effective, *overrides);
    }
    // A live run sets history ticks aside where its live bars begin. The next run starts with them again.
    if (source_configuration_.history_ticks_set_aside) effective.calc_on_every_history_tick = true;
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
    NativeBeginArgs projected = args;  // The declaration counts only when no switch was given.
    if (const auto declares = args.bar_magnifier_not_given ? ::pineforge::detail::strategy_module_symbol(
            *this, "strategy_declares_bar_magnifier", PF_LINKED(strategy_declares_bar_magnifier)) : nullptr)
        projected.bar_magnifier = declares() == 1;

    // The supplied rate is account currency per unit of the chart quote.
    // Only an account already in that quote needs no conversion.
    take_account_rates();
    account_fx_identity_ = (account_currency_fx_ != 1.0 || !account_currency_fx_rates_.empty())
        && detail::compiled_account_uses_quote(*this, syminfo_.currency);
    const StagedConfiguration staged = staged_configuration();

    adapter_.reset_for_run();
    lot_excursion_fx_ = std::numeric_limits<double>::quiet_NaN();
    for (auto& tape : recorded_series_) {
        auto& rows = tape.second.rows;
        const auto bytes = tape.second.cache_capacity_override.value_or(
            cache_policy_for_run().recorded_series_pages.capacity_bytes);
        const auto& memory = ::pineforge::detail::StoreMemory::current();
        using Resident = ::pineforge::detail::ResidentFeedReader<RecordedSeriesRow>;
        if (memory && dynamic_cast<const Resident*>(rows.reader().get()) &&
            !memory->take(::pineforge::detail::Store::recorded, rows.transfer_workspace_bytes(), false)) {
            // A tape supplied before the limit was known may be a short
            // resident input. Migrate its single page on admission.
            using Tape = ::pineforge::detail::FeedProjection<RecordedSeriesRow>;
            std::array<RecordedSeriesRow, Tape::rows_per_page()> page;
            rows.reader()->read(0, page.data(), rows.size());
            ::pineforge::detail::FeedProjectionBuilder<RecordedSeriesRow> builder(
                report_scratch_directory(), false, scratch_io_policy_for_run());
            for (std::size_t i = 0; i < rows.size(); ++i) builder.append(page[i]);
            rows = builder.finish(bytes);
        } else rows.set_capacity_bytes(bytes);
    }
    auto& consumer = NativeExecutionConsumer::bound(*this);
    auto command_scratch = std::make_shared<SourceExitScratchRun>(
        cache_policy_for_run().exit_pages, consumer.link_windows());
    using ScratchBinding = NativeExecutionConsumer::CommandScratchBinding;
    adapter_.set_configuration(effective);
    // Capture straight from the installed columns. Identity conversion
    // omits both FX columns, just as in the owning configuration.
    adapter_.stage_values(staged, inputs_,
        account_fx_identity_ ? staged.account_fx_effective_from_ms : account_currency_fx_timestamps_,
        account_fx_identity_ ? staged.account_fx_per_quote : account_currency_fx_rates_,
        consumer.link_windows(), report_scratch_directory(), scratch_io_policy_for_run());
    adapter_.set_begin_mode(args.is_stream);
    // The scheduler keeps no text for an interval that only the price path infers.
    if (!projected.input_tf.empty()) projected.input_tf = effective_input;
    scheduler_.capture_begin(projected);
    projected.input_tf = std::move(effective_input);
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
    // The whole directory travels with the feed bytes. Save just the
    // restore witness, with the same ordering and exact names, on scratch.
    std::unique_ptr<FeedNames> names;
    if (!symbol_feeds_.empty()) {
        names = std::make_unique<FeedNames>(scratch_io_policy_for_run());
        names->set_directory(report_scratch_directory());
        visit_feed_names(symbol_feeds_, *names, true);
    }
    if (symbol_feed_views_.any([](const BorrowedFeedSlot& slot) { return slot.present; }))
        stage_symbol_feed_views();
    else
        consumer.stage_instrument_feed_views(nullptr, 0);
    NativeRunSpec spec = adapter_.project(effective, staged, projected, path_order, &symbol_feeds_);
    const bool failed_before = native_state().kind == NativeLifecycleKind::Failed;
    NativeSetupResult setup;
    try {
        // Only request history extends to the UTC day. The selected report
        // starts exactly at T, even when the feed includes earlier warm-up.
        if (args.n > 0) {
            auto origin = args.bars[0].timestamp;
            pf_selected_window_config_v1 window{};
            if (NativeExecutionConsumer::selected_window_pending(*this, &window))
                origin = std::min(origin, window.start_ms);
            set_request_data_start(origin);
        } else {
            security_data_start_ms_ = std::numeric_limits<int64_t>::min();
        }
        // project() establishes the actual run identity and installs a
        // standalone store. Replace it with the host's service afterwards,
        // before configure or any run/bar callback can read the adapter.
        // Keeping this in the feed-return guard also covers binding failure.
        command_scratch->exit_context.run = spec.identity;
        adapter_.bind_exit_scratch(command_scratch->exit_context);
        consumer.retain_command_scratch_owner(ScratchBinding::Exit, command_scratch);
        setup = NativeExecutionConsumer::bound(*this).configure(*this, std::move(spec));
    } catch (...) {
        symbol_feeds_.swap(spec.instrument_feeds);
        throw;
    }
    if (setup.status == NativeSetupStatus::Applied) {
        symbol_feeds_lent_ = static_cast<bool>(names);
        lent_names_ = std::move(names);
    } else {
        symbol_feeds_.swap(spec.instrument_feeds);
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
    source_configuration_.configured = true;
    source_configuration_.history_ticks_set_aside = false;
    config_ = effective;
}

namespace {

// Risk limits can be declared before a run, when there is no book yet.
void apply_link_risk(OrderLink& link, const PineReplayRiskConfig& risk) {
    link.allow(allows_long(risk.direction), allows_short(risk.direction));
    link.most_losing_days(risk.max_cons_loss_days);
    for (bool percent : {false, true}) {
        if (const auto& amount = risk.drawdown.amounts[percent])
            link.most_drawdown(*amount, percent);
        if (const auto& amount = risk.intraday_loss.amounts[percent])
            link.most_loss_per_day(*amount, percent);
    }
    link.most_fills_per_day(risk.cap_configuration.limit);
    link.most_units(risk.max_position_size);
}

} // namespace

void source::PineStrategyHost::on_native_run_begin() {
    NativeExecutionConsumer::bound(*this).provision_run_command_scratch(
        NativeExecutionConsumer::CommandScratchBinding::Trade,
        trade_scratch_order(), trade_scratch_);
    // Keep the journal window and the driver's chart timing. The driver
    // advances its clock at each stretch instead of at input completion.
    native_acknowledge_events(0);
    // Round the clock, too, a requested period with bars of its own waits for its close.
    detail::run_consumer(*this).set_type_ends_short_periods(false);
    // A requested week or month is dated by the day on which it opens.
    detail::run_consumer(*this).set_first_bar_dates_periods(false);
    // The largest position of a script counts every fill, also between two marks.
    detail::run_consumer(*this).set_fills_raise_position_peaks(true);
    // The spec facts the per-bar callbacks read, once for the run (the
    // per-pump state cache, pine_host_reads.hpp).
    detail::take_run_facts(detail::run_consumer(*this), adapter_, adapter_.run_counter_);
    // A requested bar within the day holds every bar of its cell, also behind the close.
    detail::run_consumer(*this).set_hours_end_series_bars(false);
    // A selected window's pre-roll capture state is parked for this run alone
    // (pine_intent_state.hpp). It sits outside the try below on purpose: an
    // allocation failure fails the begin instead of becoming a script preparation
    // failure, and nothing is dropped silently.
    detail::adopt_selected_intents(*this, report_scratch_directory());
    source_bar_index_ = -1;
    source_last_bar_index_ = -1;
    source_callback_count_ = 0;
    chart_clock_ = ChartClock{};
    chart_flags_ = ChartFlags{};
    source_prepare_failed_ = false;
    // run_begin registers this run's foreign sites in configure_security_evaluators().
    foreign_security_sites_.clear();
    reset_request_delivery_state();
    // Start with the host's limits so preparation can tighten them before the first bar.
    link_.begin();
    apply_link_risk(link_, adapter_.capture_replay_risk_config());
    try {
        // The run spec has installed both syminfo fields. Replace the
        // previous run's calendar before the first session flag is read.
        session_flag_calendar_ =
            native_calendar::parse_session(syminfo_.session, syminfo_.timezone);
        install_symbol_calendar_metadata();
        scheduler_.run_begin(*this);
    } catch (const checked_settings::LatchedSettingsFailure& error) {
        rethrow_latched_setting(error);
    } catch (const std::exception& error) {
        const auto failure = classify_run_failure(error);
        if (adapter_.stream_mode_ || failure.code == RunFailureCode::setting_rejected
            || failure.code == RunFailureCode::pine_invalid_argument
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
}

namespace {

// The legs say when trading resumes. The dated period says whether that
// starts a new bar or continues one that opened before the break.
// Use the session day holding the calendar day's last instant to lay
// out the legs, and clip them to the calendar day. If the day opens before
// the first leg, move that leg's start and grid to the calendar open.
// Keep its length if the new start plus that length is at or before the
// old start. Otherwise keep its old end, stretching the leg. The other
// legs are only clipped to the calendar day.
// If the session holds no day at the last instant, use the calendar
// day's own steps.
template<class Visit>
bool visit_symbol_calendar_legs(
        const std::optional<native_calendar::SessionCalendar>& session,
        std::int64_t open, std::int64_t close, Visit visit) {
    if (!session || native_calendar::schedule_at(*session, close - 1).windows().size() <= 1) return false;
    const auto day = native_calendar::session_day_at(*session, close - 1);
    if (!day) return false;
    bool any = false;
    for (std::size_t i = 0; i < day->spans.size(); ++i) {
        std::int64_t start = day->spans[i].first;
        std::int64_t end = day->spans[i].second;
        if (i == 0 && open < start) {
            if (open + (end - start) <= start) end = open + (end - start);
            start = open;
        }
        start = std::max(start, open);
        end = std::min(end, close);
        if (start < end) {
            any = true;
            if (!visit(std::make_pair(start, end))) break;
        }
    }
    return any;
}

}  // namespace

std::int64_t source::PineStrategyHost::symbol_calendar_open_before(std::int64_t before) const {
    const auto& dates = symbol_calendar();
    if (dates.empty() || before <= dates.front().first || before > dates.back().second) {
        return na<std::int64_t>();
    }
    const auto frame = calendar_frame();
    // The last day opening before `before`, and its last instant before it.
    const auto it = std::lower_bound(
        dates.begin(), dates.end(), before,
        [](const std::pair<std::int64_t, std::int64_t>& day, std::int64_t value) {
            return day.first < value;
        });
    const auto& day = *std::prev(it);
    const std::int64_t last = std::min(before, day.second) - 1;
    if (!frame || !frame->is_fixed()) return day.first;
    auto grid = day;
    visit_symbol_calendar_legs(calendar_hours(), day.first, day.second, [&](auto leg) {
        if (leg.first > last) return false;
        grid = leg;
        return true;
    });
    const auto slot = dated_period(dates, std::min(last, grid.second - 1),
                                   *frame, syminfo_.timezone, syminfo_.session);
    return slot ? slot->open : na<std::int64_t>();
}

bool source::PineStrategyHost::ordered_sessions(const internal::TradingSessions& sessions) {
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        if (sessions[i].first >= sessions[i].second) return false;
        if (i + 1 < sessions.size() && sessions[i].second > sessions[i + 1].first) return false;
    }
    return true;
}

// The symbol calendar the C ABI named day by day (set_syminfo_metadata): every
// day of the count it announced, or the run fails naming what is missing.
void source::PineStrategyHost::install_symbol_calendar_metadata() {
    if (symbol_calendar_days_ < 0) {
        // A direct setting can predate the budget, or outlive a prior run.
        symbol_calendar_.admit(report_scratch_directory(), scratch_io_policy_for_run());
        symbol_calendar_.discard_pages();
        return;
    }
    // The announced days are this run's: taken whole, so a later run's
    // announcement starts from none (a day it leaves out is missing, never
    // an earlier run's).
    const long long count = symbol_calendar_days_;
    const auto opens = std::move(symbol_calendar_opens_);
    const auto closes = std::move(symbol_calendar_closes_);
    symbol_calendar_days_ = -1;
    // The announcement replaces the calendar: one it cannot install leaves
    // none behind for a later run to read.
    symbol_calendar_.clear();
    SessionDates sessions;
    // Do not size scratch from an unfulfilled announcement. The missing
    // index still wins over any ordering error earlier in the sequence.
    const auto supplied = opens && closes ? std::min(opens->size(), closes->size()) : 0;
    sessions.prepare(std::min<std::size_t>(count, supplied),
                     report_scratch_directory(), scratch_io_policy_for_run());
    for (long long i = 0; i < count; ++i) {
        // Indices are nonnegative and sorted. The first missing index
        // ends the walk, so every index up to it equals its ordinal.
        const auto field = [i](const auto& rows) {
            if (rows && static_cast<std::size_t>(i) < rows->size()) {
                const auto row = (*rows)[static_cast<std::size_t>(i)];
                if (row.index == i) return row.value;
            }
            return std::numeric_limits<double>::quiet_NaN();
        };
        const double open = field(opens), close = field(closes);
        if (!std::isfinite(open) || !std::isfinite(close)) {
            throw coded<std::runtime_error>(
                RunFailureCode::symbol_metadata_rejected, {{"field", "session_calendar"}},
                "symbol calendar: session day " + std::to_string(i) + " of "
                    + std::to_string(count) + " is missing");
        }
        sessions.emplace_back(std::llround(open), std::llround(close));
    }
    if (!ordered_sessions(sessions)) {
        throw coded<std::runtime_error>(RunFailureCode::symbol_metadata_rejected,
                                        {{"field", "session_calendar"}},
                                        "symbol calendar: session days out of order");
    }
    sessions.discard_pages();
    symbol_calendar_ = std::move(sessions);
}

bool source::PineStrategyHost::set_symbol_calendar(SessionDates sessions) {
    if (!ordered_sessions(sessions)) return false;
    // Pending edits keep the vector wire format and its original hash.
    assign_setting("calendar", symbol_calendar_, std::move(sessions).take_values());
    return true;
}

const std::pair<std::int64_t, std::int64_t>* source::PineStrategyHost::symbol_calendar_day(
        std::int64_t ms) const {
    return dated_session(symbol_calendar(), ms);
}

std::int64_t source::PineStrategyHost::symbol_calendar_open_from(std::int64_t at) const {
    const auto& dates = symbol_calendar();
    if (dates.empty() || at < dates.front().first)
        return na<std::int64_t>();
    const auto frame = calendar_frame();
    auto it = std::upper_bound(
        dates.begin(), dates.end(), at,
        [](std::int64_t value, const std::pair<std::int64_t, std::int64_t>& day) {
            return value < day.second;
        });
    const auto slot_from = [&](const auto& grid) -> std::optional<std::int64_t> {
        if (at >= grid.second) return std::nullopt;
        const auto cell = dated_period(dates, std::max(at, grid.first),
                                       *frame, syminfo_.timezone, syminfo_.session);
        if (!cell) return std::nullopt;
        const auto slot = cell->open >= at ? cell->open : cell->close;
        if (slot >= at && slot < grid.second) return slot;
        return std::nullopt;
    };
    for (; it != dates.end(); ++it) {
        if (at <= it->first) return it->first;
        if (!frame || !frame->is_fixed()) continue;
        std::optional<std::int64_t> slot;
        const bool any = visit_symbol_calendar_legs(calendar_hours(), it->first, it->second,
            [&](auto leg) { slot = slot_from(leg); return !slot; });
        if (!any) slot = slot_from(*it);
        if (slot) return *slot;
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
    // The earliest instant is also a valid lower bound. Later bars cannot move it.
    if (context.input_index == 0 && security_data_start_ms_ == std::numeric_limits<int64_t>::min())
        set_request_data_start(bar.timestamp);
    if (detail::run_phase(*this) == NativeRunPhase::Realtime)
        stream_warmup_mode_ = false;
    advance_chart_callers(context.script_interval.open_ms);
    const std::uint64_t input_caller = request_input_caller(context);
    const std::uint64_t chart_caller = input_caller != 0
        ? request_chart_caller_for(context.script_interval.open_ms) : 0;
    PineRequestCallerScope caller_scope(*this, input_caller, chart_caller);
    scheduler_.input(bar, context, *this);
    // Aggregation can deliver leftover input after the last script callback.
    // Refresh the last recorded row (and the continuation snapshot) so the
    // scalar stays the same fold with or without recording.
    if (scheduler_.terminal_source_bar()) capture_script_continuation_hash();
}

bool source::PineStrategyHost::accepts_running_calculation() {
    // The driver asks once, after the warmup and before the first live price. History ticks end here.
    if (config_.calc_on_every_history_tick) {
        config_.calc_on_every_history_tick = false;
        source_configuration_.history_ticks_set_aside = true;
        scheduler_.end_history_ticks();
        adapter_.set_configuration(config_);
    }
    // A missing or unreadable optional declaration cannot enable a
    // different cadence for a stream that already began successfully.
    try {
        const auto declaration = detail::compiled_declaration(*this, "calc_on_every_tick");
        return declaration && declaration->kind == live::Json::Kind::Bool && declaration->value == "true";
    } catch (const std::runtime_error&) {
        return false;
    }
}

void source::PineStrategyHost::on_native_tick(
        const Bar& tick, const NativeTickContext& context) {
    if (source_prepare_failed_) return;
    const bool realtime = detail::run_phase(*this) == NativeRunPhase::Realtime;
    if (realtime) stream_warmup_mode_ = false;
    // Prints in one slot can have different labels. Keep them all until
    // the first print in a later slot.
    if (context.decision.coordinate.input_interval_index > request_caller_ids_.last_input())
        advance_chart_callers(context.decision.script_interval.open_ms);
    const std::uint64_t input_caller = request_input_caller(context.decision);
    const std::uint64_t chart_caller = input_caller != 0
        ? request_chart_caller_for(context.decision.script_interval.open_ms) : 0;
    PineRequestCallerScope caller_scope(*this, input_caller, chart_caller);
    scheduler_.tick(tick, context, *this);
    // Requests count each input once. The chart takes every trade in order.
    if (realtime) scheduler_.trade(tick.close, context.decision, *this);
}

void source::PineStrategyHost::on_native_bar_open(
        const Bar& bar, const NativeDecisionContext& context) {
    if (source_prepare_failed_) return;
    // Foreign sites, before the bar's calc_on_order_fills checkpoint
    // (PineScheduler::bar_open), so every calculation of the bar reads the
    // same values. The chart bar's own time counts: `bar` carries the time of
    // its first input, which lies later where the chart bar begins to trade late.
    if (!foreign_security_sites_.empty())
        merge_foreign_security_sites(
            detail::run_consumer(*this).chart_open_for(context.coordinate.open_ms));
    bar_magnifier_enabled_ = scheduler_.bar_magnifier_enabled();
    diag_magnifier_sub_bars_processed_ = bar_magnifier_enabled_
        ? static_cast<std::int64_t>(context.driver_statistics.sub_bars_processed) : 0;
    diag_magnifier_sample_ticks_processed_ = bar_magnifier_enabled_
        ? static_cast<std::int64_t>(context.driver_statistics.sample_ticks_processed) : 0;
    // A paused run can hash the last evaluation. Its calls expire at the next open.
    if (auto* const state = detail::selected_intents(*this)) state->rows.clear();
    scheduler_.bar_open(bar, context, *this);
}

bool source::PineStrategyHost::set_chart_bars(const Bar* bars, int n) {
    guard_native_mutation("set_chart_bars");
    if (native_state().kind == NativeLifecycleKind::Running) {
        note_run_failure(*this, "strategy_set_chart_bars: a run is in progress; "
                                "the chart's bars are installed before a run begins",
                         RunFailureCode::recorded_request_refused, {{"reason", "run_in_progress"}});
        return false;
    }
    // Each bar is judged as a bar of the run is.
    try {
        validate_source_begin_bars({bars, n, {}, {}});
    } catch (const std::exception& error) {
        note_run_failure(*this, "strategy_set_chart_bars", error);
        return false;
    }
    chart_bars_ = {bars, static_cast<std::size_t>(n), true};
    clear_run_failure(*this);
    return true;
}

std::optional<Bar> source::PineStrategyHost::recorded_chart_bar(std::int64_t stamp) const {
    const auto at = chart_bars_.lower_bound_time(stamp);
    if (at == chart_bars_.size() || chart_bars_.timestamp(at) != stamp) return std::nullopt;
    return chart_bars_[at];
}

std::optional<Bar> source::PineStrategyHost::own_chart_bar(std::int64_t open) const {
    auto bar = recorded_chart_bar(detail::run_consumer(*this).chart_open_for(open));
    if (bar) bar->timestamp = open;
    return bar;
}

void source::PineStrategyHost::on_native_bar(
        const Bar& bar, const NativeDecisionContext& context) {
    on_native_recalculate(bar, context, NativeCalculationReason::BarClose, nullptr);
}

void source::PineStrategyHost::on_native_recalculate(
        const Bar& bar, const NativeDecisionContext& context,
        NativeCalculationReason reason,
        const native_order::ExecutionAppliedEvent*) {
    if (source_prepare_failed_ || reason == NativeCalculationReason::OrderFill) return;
    if (reason == NativeCalculationReason::Tick && scheduler_.retains_stream()
        && !detail::run_consumer(*this).running_calculations()) {
        scheduler_.play_chart_bar(bar, context, false, *this, reason);
        return;
    }
    // A chart without input has no input callback to advance the window.
    if (context.coordinate.input_interval_index < 0)
        advance_chart_callers(context.script_interval.open_ms);
    const std::uint64_t body_caller = request_body_caller(context);
    PineRequestCallerScope caller_scope(*this, body_caller, body_caller);
    if (reason == NativeCalculationReason::Tick && config_.calc_on_every_history_tick) {
        scheduler_.history_tick(context, *this);
        return;
    }
    if (reason == NativeCalculationReason::Tick) stream_warmup_mode_ = false;
    bar_magnifier_enabled_ = scheduler_.bar_magnifier_enabled();
    diag_magnifier_sub_bars_processed_ = bar_magnifier_enabled_
        ? static_cast<std::int64_t>(context.driver_statistics.sub_bars_processed) : 0;
    diag_magnifier_sample_ticks_processed_ = bar_magnifier_enabled_
        ? static_cast<std::int64_t>(context.driver_statistics.sample_ticks_processed) : 0;
    scheduler_.bar(bar, context, *this, reason);
    if (reason == NativeCalculationReason::Tick) {
        capture_script_continuation_hash();
        return;
    }
    const int chart_index = context.coordinate.interval_index - scheduler_.chart_prefix_bars();
    const bool last_batch = context.is_terminal_sub_bar
        && chart_index == source_last_bar_index_;
    if (last_batch) {
        const auto* chart = scheduler_.current_script_bar();
        scheduler_record_range_end(chart ? *chart : bar);
    }
    // A forming tail can display a later horizon. Report the calculations
    // when this input ends, independently of that display index.
    if (context.is_terminal_sub_bar && config_.calc_on_every_history_tick
        && scheduler_.terminal_source_bar()) {
        detail::run_consumer(*this).record_live_run_warning(0, "history_tick_coverage", [&](const auto& write) {
            write("{\"rows\":"); visit_history_tick_coverage_json(adapter_.history_tick_coverage(), write); write("}");
        });
    }
    const bool recording = broker_state_hash_recording_ && !broker_state_hashes_.empty();
    const bool stream_script = context.is_terminal_sub_bar
        && stream_phase_ == StreamPhase::REALTIME;
    if (recording || last_batch || stream_script) {
        // Include the final state of this bar in the continuation and its row.
        capture_script_continuation_hash();
    }
    // Each fill lets go of the rows before it. Orders that never fill would
    // leave theirs for the whole run. No decision needs them after this point.
    const auto& journal = detail::run_consumer(*this).request_core();
    if (journal.history_end() - journal.history_base() > kept_journal_rows)
        native_acknowledge_events(std::numeric_limits<std::uint64_t>::max());
}

void source::PineStrategyHost::count_broker_fill() {
    if (broker_fill_event_seq_ == std::numeric_limits<std::uint64_t>::max()) {
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "source broker fill sequence exhausted");
    }
    ++broker_fill_event_seq_;
}

native_order::ExecutionTerms source::PineStrategyHost::resolve_execution_terms(
        const NativeExecutionTermsFacts& facts) const {
    auto terms = NativeStrategyHost::resolve_execution_terms(facts);
    const bool limit = std::holds_alternative<native_order::LimitReady>(facts.trigger_state)
                    || std::holds_alternative<native_order::StopLimitLive>(facts.trigger_state);
    const double slip = limit || facts.quote_kind == NativeCurrentQuoteKind::ExecutionAnchor
        ? 0 : (facts.is_buy ? config_.slippage : -config_.slippage);
    terms.resolved_price = order_action::nearest_tick(
        facts.raw_price, price_tick_at(facts.raw_price), slip).slipped;
    return terms;
}

namespace {
void present_close_orders(const native_order::ExecutionAppliedEvent& event,
                          const TradeLedger& trades, ::pineforge::detail::StreamActions& actions);
}

void source::PineStrategyHost::record_settlement(
        const native_order::ExecutionAppliedEvent& event,
        const NativeDecisionContext& context) {
    if (source_prepare_failed_) return;
    // A flat, fresh opening or reversal ends the preceding position's
    // spill, even if the next opening has the same chart timestamp.
    if (event.cycle_before != event.cycle_after && adapter_.position_tail_spill_)
        adapter_.position_tail_spill_->clear();
    // The opening follows this fill's exits. Its ticket is now in the
    // trade list, so the action can use the same name as the open lot.
    if (stream_observe_actions_ && event.opened_lot_incarnation) {
        const auto& lot = pyramid_entries_.back();
        if (lot.entry_comment.empty()) {
            const auto text = open_trade_entry_comment(position_entry_count_ - 1);
            if (text != lot.entry_id)
                stream_order_actions_.comment(stream_order_actions_.size() - 1, text);
        }
    }
    // The link already counted the fill and named its rows at settlement.
    if (event.closed_trade_count) {
        if (stream_observe_actions_)
            present_close_orders(event, trades_, stream_order_actions_);
        const auto phase = static_cast<std::uint8_t>(event.cursor.point.path_phase);
        for (std::size_t i = 0; i < event.closed_trade_count; ++i)
            adapter_.set_exit_phase(event.first_trade_index + i, phase);
        adapter_.finish_retirement_phases();
    }
    // Without a lower path the driver's single bar keeps its own open.
    Bar chart{};
    chart.timestamp = context.sub_bar_open_ms;
    const Bar* first = link_.first_source_bar(context, &chart);
    auto at_fill = context;
    at_fill.sub_index = link_.source_index();
    at_fill.sub_bar_open_ms = first[at_fill.sub_index].timestamp;
    at_fill.is_terminal_sub_bar = at_fill.sub_index + 1 == context.sub_count;
    on_native_applied_event(event, at_fill);
    native_acknowledge_events(event.ordinal);
}

ClosedLotExcursion source::PineStrategyHost::closed_lot_excursion(
        const ClosedLotExcursionFacts& facts) const {
    return link_.excursion(facts.entry_incarnation, facts.closed_qty, facts.entry_commission);
}

// Metadata retains the supplied number. Only the order terms are rounded.
// Reuse this conversion when a new declaration supplies fresh defaults.
namespace {
bool clamped_term(const std::unordered_map<std::string, double>& metadata) {
    const auto term = metadata.find("backtest_fill_limits_assumption");
    return term != metadata.end() && (!std::isfinite(term->second) || term->second < 0);
}

void set_order_term(PineStrategyConfig& config, const std::string& key, double value) {
    if (key != "backtest_fill_limits_assumption") return;
    if (std::isfinite(value) && value >= 0.0) {
        const double max_int = static_cast<double>(std::numeric_limits<int>::max());
        config.backtest_fill_limits_assumption = value >= max_int
            ? std::numeric_limits<int>::max()
            : static_cast<int>(std::llround(value));
    } else {
        std::fprintf(stderr,
                     "pineforge: warning: backtest_fill_limits_assumption=%.17g clamped to 0\n",
                     value);
        config.backtest_fill_limits_assumption = 0;
    }
}
} // namespace

bool source::PineStrategyHost::settings_in_use() const {
    return detail::run_consumer(*this).running();
}

void source::PineStrategyHost::finish_settings() {
    auto* held = detail::held_host_run(*this);
    if (!held || held->next.empty() || settings_in_use()) return;
    restore_host_limits();
    auto next = std::move(held->next);
    held->pending_clamp = false;
    for (const auto& edit : next) edit(nullptr);
}

void source::PineStrategyHost::restore_host_limits() {
    auto* held = detail::held_host_run(*this);
    if (!held || !held->initial_limits) return;
    // Replay still targets the finished link until the callback count resets.
    // Keep its two loss limits for the report. Only the other four settings
    // were ever changed in the adapter by a script statement.
    auto& initial = *held->initial_limits;
    const auto current = adapter_.capture_replay_risk_config();
    initial.drawdown = current.drawdown;
    initial.intraday_loss = current.intraday_loss;
    adapter_.restore_replay_risk_config(initial);
    held->initial_limits.reset();
}

void source::PineStrategyHost::configure_pine_strategy(const PineStrategyConfig& config) {
    guard_native_mutation("configure_pine_strategy");
    admit_strategy_declaration(config);
    auto value = config;
    if (value.backtest_fill_limits_assumption < 0) {
        std::fprintf(stderr,
                     "pineforge: warning: backtest_fill_limits_assumption=%d clamped to 0\n",
                     value.backtest_fill_limits_assumption);
        value.backtest_fill_limits_assumption = 0;
    }
    const auto* held = detail::held_host_run(*this);
    const bool diagnostic = (held && held->pending_clamp) || clamped_term(syminfo_metadata_);
    write_setting({"declaration", diagnostic ? 0u : 1u}, [this](const PineStrategyConfig& declaration) {
        source_configuration_.configured = true;
        source_configuration_.history_ticks_set_aside = false;
        config_ = apply_overrides(declaration, override_);
        for (const auto& [key, number] : syminfo_metadata_)
            set_order_term(config_, key, number);
        adapter_.set_configuration(config_);
        scheduler_.set_source_series_active(config_.src_series_active);
    }, value);
}

void source::PineStrategyHost::set_strategy_override(const StrategyOverrides& overrides) {
    guard_native_mutation("set_strategy_override");
    admit_overrides(overrides);
    write_setting({"override", override_fields(overrides)}, [this](const StrategyOverrides& value) {
        source_configuration_.configured = true;
        override_ = apply_overrides(override_, value);
        config_ = apply_overrides(config_, value);
        adapter_.set_configuration(config_);
        scheduler_.set_source_series_active(config_.src_series_active);
    }, overrides);
}

void source::PineStrategyHost::set_syminfo_session(const std::string& session) {
    BacktestEngine::set_syminfo_session(session);
}

// A limit declared during preparation or calculation belongs to this run only.
template<class Row, class Set, class Forward>
void source::PineStrategyHost::declare_risk(Row row, Set set, Forward forward) {
    const auto& run = detail::run_consumer(*this);
    if (!run.in_run_begin() && !run.calculating()) {
        const auto kind = detail::PineIntentPayload{row}.index();
        return write_setting({"risk", std::uint64_t{1} << kind}, set, row);
    }
    auto& initial = detail::timeframe_change_state(*this)->initial_limits;
    if (!initial) initial = adapter_.capture_replay_risk_config();
    detail::capture_risk_row(*this, config_, row);
    // The link owns effective losses. Tightening the adapter as well would
    // turn a script's loss limit into a permanent host declaration.
    if constexpr (!std::is_same_v<Row, detail::IntentRiskMaxDrawdown> &&
                  !std::is_same_v<Row, detail::IntentRiskMaxIntradayLoss>)
        set(row);
    forward();
}

void source::PineStrategyHost::set_pine_risk_direction(int direction) {
    declare_risk(detail::IntentRiskDirection{direction},
        [this](const auto& row) { adapter_.set_risk_direction(row.direction); },
        [this] {
            const auto sides = adapter_.risk_.direction;
            link_.allow(allows_long(sides), allows_short(sides));
        });
}

void source::PineStrategyHost::set_pine_risk_max_cons_loss_days(int value) {
    admit_pine_risk_max_cons_loss_days(value);
    declare_risk(detail::IntentRiskMaxConsLossDays{value},
        [this](const auto& row) { adapter_.set_risk_max_cons_loss_days(row.value); },
        [this, value] { link_.most_losing_days(value); });
}

void source::PineStrategyHost::set_pine_risk_max_drawdown(double value, bool percent) {
    admit_pine_risk_max_drawdown(value, percent);
    declare_risk(detail::IntentRiskMaxDrawdown{value, percent},
        [this](const auto& row) { adapter_.set_risk_max_drawdown(row.value, row.percent); },
        [this, value, percent] { link_.most_drawdown(value, percent); });
}

void source::PineStrategyHost::set_pine_risk_max_intraday_loss(double value, bool percent) {
    admit_pine_risk_max_intraday_loss(value, percent);
    declare_risk(detail::IntentRiskMaxIntradayLoss{value, percent},
        [this](const auto& row) { adapter_.set_risk_max_intraday_loss(row.value, row.percent); },
        [this, value, percent] { link_.most_loss_per_day(value, percent); });
}

void source::PineStrategyHost::set_pine_risk_max_intraday_filled_orders(int count) {
    const int limit = admit_pine_risk_max_intraday_filled_orders(count);
    declare_risk(detail::IntentRiskMaxIntradayFilledOrders{limit},
        [this](const auto& row) { adapter_.cap = row.limit; },
        [this, limit] { link_.most_fills_per_day(limit); });
}

void source::PineStrategyHost::set_pine_risk_max_position_size(double value) {
    admit_pine_risk_max_position_size(value);
    declare_risk(detail::IntentRiskMaxPositionSize{value},
        [this](const auto& row) { adapter_.set_risk_max_position_size(row.value); },
        [this, value] { link_.most_units(value); });
}

namespace {
[[noreturn, gnu::noinline, gnu::cold]] void refuse_bar_index() {
    throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
        {{"input", "bar_index_offset"}, {"reason", "integer_out_of_range"}}, "integer out of range");
}
// One addition. The index before the first bar can cross the lower limit, too.
int shifted_bar_index(int index, int offset) {
    if (int shifted; !__builtin_add_overflow(index, offset, &shifted)) return shifted;
    refuse_bar_index();
}
} // namespace

int source::PineStrategyHost::pine_bar_index() const {
    // Inside a foreign site's payload, bar_index is the requested context's.
    if (foreign_context_ != nullptr) return static_cast<int>(foreign_context_->eval.ta_bar_index);
    return shifted_bar_index(source_bar_index_, scheduler_.bar_index_offset());
}

int source::PineStrategyHost::pine_last_bar_index() const {
    return shifted_bar_index(source_last_bar_index_, scheduler_.bar_index_offset());
}

namespace {
// With three trades, an na index read the first id and entry time on
// TradingView. With no trades the same index had no entry time.
int sample_index(int index) {
    return is_na(index) ? 0 : index;
}

double trade_mean(double total, std::size_t count) {
    return count ? total / static_cast<double>(count) : na<double>();
}

template<class Sample, class Value, class Read>
Value read_sample(const Sample& sample, Value missing, Read read) {
    return sample ? read(*sample) : missing;
}

template<class Sample, class Read>
std::string trade_text(const Sample& sample, Read read) {
    return read_sample(sample, std::string{}, read);
}

// For an existing trade, a blank comment means the entry id. Select
// either the strings themselves or the ledger operations that read them.
template<class Field>
const Field& entry_comment_field(bool blank, const Field& id, const Field& comment) {
    return blank ? id : comment;
}

template<class Entry>
const std::string& entry_text(const Entry& entry) {
    return entry_comment_field(entry.entry_comment.empty(), entry.entry_id, entry.entry_comment);
}

template<class Read, class... Args>
auto read_entry_text(const TradeLedger& trades, std::size_t i, Read id, Read comment, Args... args) {
    const auto read = entry_comment_field(trades.entry_comment_equals(i, {}), id, comment);
    return (trades.*read)(i, args...);
}

// Only the filled orders list needs the order's own id.
enum class OrderField { Fill, Request, Reason };

OrderField order_field(const Trade& row) {
    using Cause = execution::CloseCause;
    using Intent = Trade::ExitIntent;
    using Kind = std::variant<Cause, Intent>;
    struct Row { Kind kind; OrderField order_id; };
    static constexpr Row table[] = {
        {Cause::Liquidation,    OrderField::Request},
        {Cause::RiskLimit,      OrderField::Reason}, // Daily loss, drawdown and losing days: the same reason text as the Pine route.
        {Cause::FillCap,        OrderField::Reason}, // The filled order cap shows its reason as the order id.
        {Intent::CloseEntry,    OrderField::Request},
        {Intent::ClosePosition, OrderField::Request},
        {Intent::Transact,      OrderField::Fill},
        {Intent::Unspecified,   OrderField::Fill},
    };
    for (const auto& item : table)
        if (item.kind == Kind{row.close_cause} || item.kind == Kind{row.exit_intent})
            return item.order_id;
    return OrderField::Fill;
}

void present_close_orders(const native_order::ExecutionAppliedEvent& event,
                          const TradeLedger& trades, ::pineforge::detail::StreamActions& actions) {
    const auto first = event.first_trade_index;
    const auto source = order_field(trades.numeric_at(first));
    if (source == OrderField::Fill) return;
    const auto& request = event.request().label;
    // Settlement appended this fill's exits, then any opening on a turn.
    for (auto i = actions.size(); i != 0; --i) {
        const auto trade = actions.exit_trade(i - 1);
        if (!trade) continue;
        if (*trade < first) break;
        actions.order_id(i - 1, source == OrderField::Reason ? nullptr : &request);
    }
}

template<class Sample, class Read>
std::int64_t trade_time(const Sample& sample, Read read) {
    return read_sample(sample, na<std::int64_t>(), read);
}

TradeLedger::TextProjection project_trade_text(const TradeLedger& ledger, std::size_t i,
                                               TradeLedger::ReportText field) {
    using Text = TradeLedger::ReportText;
    if (field == Text::EntryId) return {field};
    if (field == Text::EntryComment)
        return {entry_comment_field(ledger.entry_comment_equals(i, {}), Text::EntryId, field)};
    // Settlement has already applied the close name and reason to the
    // ledger. The request label belongs only to the filled orders view.
    return {field};
}

// A lot supplied without a separate percentage has only its carried
// amounts. On a negative cost its loss is the rise and its gain the fall.
template<class Sample>
ClosedLotExcursion excursion_percent(const Sample& lot, double cost, double scale) {
    const double gain = internal::return_percent(lot.max_runup * scale, cost, 0.0);
    const double loss = internal::return_percent(-lot.max_drawdown * scale, cost, 0.0);
    const auto read = [](double percent, double carried) { return std::isnan(percent) ? carried : percent; };
    return {read(lot.sampled_max_runup, std::max({0.0, gain, loss})),
            read(lot.sampled_max_drawdown, std::max({0.0, -gain, -loss}))};
}

} // namespace

void source::PineStrategyHost::visit_presented_closed_text(std::size_t index,
        report::TradeTextV1 field, const std::function<void(std::string_view)>& emit,
        std::size_t window) const {
    if (!window) throw std::invalid_argument("empty trade text window");
    using Field = report::TradeTextV1;
    auto source = closed_text_source();
    // Settlement stores both exit fields as displayed. Only a blank
    // entry comment on a closed row needs a different field.
    if (field == Field::EntryComment && !source->text_size(index, field)
        && !trades_.numeric_at(index).open_at_end)
        field = Field::EntryId;
    const auto length = source->text_size(index, field);
    char buffer[CacheDefaults::TextWindows::chunk_bytes];
    window = std::min(window, sizeof buffer);
    for (std::uint64_t offset = 0; offset < length;) {
        const auto read = source->read_text(index, field, offset, buffer, window);
        if (!read || read > window) throw std::runtime_error("trade text source made invalid progress");
        emit({buffer, read});
        offset += read;
    }
}

Trade source::PineStrategyHost::prepare_sink_trade(std::size_t index,
        report_sink::TradeFieldReader& fields) const {
    auto row = trades_.numeric_at(index);
    row.entry_bar_index -= scheduler_.chart_prefix_bars();
    row.exit_bar_index -= scheduler_.chart_prefix_bars();
    fields = [this, index](report::TradeTextV1 field, const auto& emit) {
        visit_presented_closed_text(index, field, emit, CacheDefaults::TextWindows::chunk_bytes);
    };
    return row;
}

Trade source::PineStrategyHost::presented_closed_trade(std::size_t index) const {
    Trade row = BacktestEngine::presented_closed_trade(index);
    if (row.open_at_end)
        link_.label_opening(index - trades_.size(), row.entry_id);
    else
        internal::set_report_text(row, entry_text(row), std::move(row.exit_id), std::move(row.exit_comment));
    row.entry_bar_index -= scheduler_.chart_prefix_bars();
    row.exit_bar_index -= scheduler_.chart_prefix_bars();
    return row;
}

const PyramidEntry* source::PineStrategyHost::open_sample(int idx) const {
    return open_trade_lot(sample_index(idx));
}

std::optional<std::size_t> source::PineStrategyHost::closed_sample(int idx) const {
    return closed_trade_index(sample_index(idx));
}

double source::PineStrategyHost::avg_trade() const {
    return trade_mean(report_closed_profit_sums().net(), closed_trade_count());
}

double source::PineStrategyHost::avg_winning_trade() const {
    return trade_mean(gross_profit(), win_trades_count_);
}

double source::PineStrategyHost::avg_losing_trade() const {
    return trade_mean(-report_closed_profit_sums().losses, loss_trades_count_);
}

double source::PineStrategyHost::avg_trade_percent() const {
    const auto& totals = trade_percent_totals();
    return trade_mean(totals.all_sum, totals.all_count);
}

double source::PineStrategyHost::avg_winning_trade_percent() const {
    const auto& totals = trade_percent_totals();
    return trade_mean(totals.win_sum, totals.win_count);
}

double source::PineStrategyHost::avg_losing_trade_percent() const {
    const auto& totals = trade_percent_totals();
    return trade_mean(totals.loss_sum, totals.loss_count);
}

double source::PineStrategyHost::open_trade_profit(int idx) const {
    return BacktestEngine::open_trade_profit(sample_index(idx)) - lot_closing_fee(open_sample(idx));
}

double source::PineStrategyHost::closed_trade_profit(int idx) const {
    return BacktestEngine::closed_trade_profit(sample_index(idx));
}

double source::PineStrategyHost::open_trade_commission(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry&) {
        return BacktestEngine::open_trade_commission(sample_index(idx));
    });
}

double source::PineStrategyHost::closed_trade_commission(int idx) const {
    return BacktestEngine::closed_trade_commission(sample_index(idx));
}

double source::PineStrategyHost::open_trade_entry_price(int idx) const {
    return BacktestEngine::open_trade_entry_price(sample_index(idx));
}

double source::PineStrategyHost::closed_trade_entry_price(int idx) const {
    return BacktestEngine::closed_trade_entry_price(sample_index(idx));
}

double source::PineStrategyHost::closed_trade_exit_price(int idx) const {
    return BacktestEngine::closed_trade_exit_price(sample_index(idx));
}

double source::PineStrategyHost::open_trade_size(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry&) {
        return BacktestEngine::open_trade_size(sample_index(idx)); // a long lot of -2 gives -2 (derived)
    });
}

double source::PineStrategyHost::closed_trade_size(int idx) const {
    return read_sample(closed_sample(idx), 0.0, [&](auto i) {
        return BacktestEngine::closed_trade_size(static_cast<int>(i));
    });
}

double source::PineStrategyHost::open_trade_profit_percent(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry& lot) {
        const double cost = lot.price * lot.qty * syminfo_.pointvalue * active_account_currency_fx()
                          + open_entry_commission(lot);
        return internal::return_percent(open_trade_profit(idx), cost, na<double>());
    });
}

double source::PineStrategyHost::closed_trade_profit_percent(int idx) const {
    return read_sample(closed_sample(idx), 0.0, [&](auto i) {
        const auto row = trades_.numeric_at(i);
        // The report already used the fill's rate. Only a zero return can
        // stand for a missing divisor, which the script reports as missing.
        if (row.pnl_pct != 0) return row.pnl_pct;
        return internal::closed_trade_return_percent(row, syminfo_.pointvalue,
                                                     account_currency_fx_at(row.exit_time), na<double>());
    });
}

double source::PineStrategyHost::open_trade_max_runup(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry& lot) {
        return order_action::runup_after_fee(
            lot.max_runup / lot.qty * syminfo_.pointvalue * active_account_currency_fx(),
            lot.unit_fee(), lot.qty);
    });
}

double source::PineStrategyHost::open_trade_max_drawdown(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry& lot) {
        return order_action::drawdown_after_fee(
            lot.max_drawdown / lot.qty * syminfo_.pointvalue * active_account_currency_fx(),
            lot.unit_fee(), lot.qty);
    });
}

double source::PineStrategyHost::closed_trade_max_runup(int idx) const {
    return BacktestEngine::closed_trade_max_runup(sample_index(idx));
}

double source::PineStrategyHost::closed_trade_max_drawdown(int idx) const {
    return BacktestEngine::closed_trade_max_drawdown(sample_index(idx));
}

ClosedLotExcursion source::PineStrategyHost::open_excursion_percent(int idx) const {
    return read_sample(open_sample(idx), ClosedLotExcursion{}, [&](const PyramidEntry& lot) {
        const double scale = syminfo_.pointvalue * active_account_currency_fx();
        return excursion_percent(lot, lot.price * lot.qty * scale + open_entry_commission(lot), scale);
    });
}

ClosedLotExcursion source::PineStrategyHost::closed_excursion_percent(int idx) const {
    return read_sample(closed_sample(idx), ClosedLotExcursion{}, [&](auto i) {
        const auto row = trades_.numeric_at(i);
        const double cost = row.entry_price * row.qty * syminfo_.pointvalue
                          * account_currency_fx_at(row.exit_time) + row.entry_commission;
        return excursion_percent(row, cost, 1.0);
    });
}

double source::PineStrategyHost::open_trade_max_runup_percent(int idx) const {
    return open_excursion_percent(idx).favorable;
}

double source::PineStrategyHost::open_trade_max_drawdown_percent(int idx) const {
    return open_excursion_percent(idx).adverse;
}

double source::PineStrategyHost::closed_trade_max_runup_percent(int idx) const {
    return closed_excursion_percent(idx).favorable;
}

double source::PineStrategyHost::closed_trade_max_drawdown_percent(int idx) const {
    return closed_excursion_percent(idx).adverse;
}

std::string source::PineStrategyHost::open_trade_entry_id(int idx) const {
    return BacktestEngine::open_trade_entry_id(sample_index(idx));
}

std::string source::PineStrategyHost::open_trade_entry_comment(int idx) const {
    return trade_text(open_sample(idx), [&](const PyramidEntry& lot) {
        if (!lot.entry_comment.empty()) return lot.entry_comment;
        auto name = lot.entry_id;
        link_.label_opening(sample_index(idx), name);
        return name;
    });
}

std::string source::PineStrategyHost::closed_trade_entry_id(int idx) const {
    return trade_text(closed_sample(idx), [&](auto i) { return trades_.entry_id_at(i); });
}

std::string source::PineStrategyHost::closed_trade_entry_comment(int idx) const {
    return trade_text(closed_sample(idx), [&](auto i) {
        return read_entry_text(trades_, i, &TradeLedger::entry_id_at, &TradeLedger::entry_comment_at);
    });
}

std::string source::PineStrategyHost::closed_trade_exit_comment(int idx) const {
    return BacktestEngine::closed_trade_exit_comment(sample_index(idx));
}

bool source::PineStrategyHost::closed_trade_entry_id_equals(int idx, std::string_view rhs) const {
    return BacktestEngine::closed_trade_entry_id_equals(sample_index(idx), rhs);
}

bool source::PineStrategyHost::closed_trade_entry_comment_equals(int idx, std::string_view rhs) const {
    return read_sample(closed_sample(idx), rhs.empty(), [&](auto i) {
        return read_entry_text(trades_, i, &TradeLedger::entry_id_equals,
                               &TradeLedger::entry_comment_equals, rhs);
    });
}

bool source::PineStrategyHost::closed_trade_exit_comment_equals(int idx, std::string_view rhs) const {
    return BacktestEngine::closed_trade_exit_comment_equals(sample_index(idx), rhs);
}

int source::PineStrategyHost::open_trade_entry_bar_index(int idx) const {
    const int index = BacktestEngine::open_trade_entry_bar_index(sample_index(idx));
    return is_na(index) ? index : index - scheduler_.chart_prefix_bars();
}

int source::PineStrategyHost::closed_trade_entry_bar_index(int idx) const {
    const int index = BacktestEngine::closed_trade_entry_bar_index(sample_index(idx));
    return is_na(index) ? index : index - scheduler_.chart_prefix_bars();
}

int source::PineStrategyHost::closed_trade_exit_bar_index(int idx) const {
    const int index = BacktestEngine::closed_trade_exit_bar_index(sample_index(idx));
    return is_na(index) ? index : index - scheduler_.chart_prefix_bars();
}

// Use the ledger indices before the chart origin adjustment. An observed
// print can be later than the open even for the first fill of a bar.
std::int64_t source::PineStrategyHost::open_trade_entry_time(int idx) const {
    return trade_time(open_sample(idx), [&](const PyramidEntry& lot) {
        return link_.fill_bar_open(lot.entry_bar_index);
    });
}

std::int64_t source::PineStrategyHost::closed_trade_entry_time(int idx) const {
    return trade_time(closed_sample(idx), [&](auto i) {
        return link_.fill_bar_open(trades_.entry_bar_index_at(i));
    });
}

std::int64_t source::PineStrategyHost::closed_trade_exit_time(int idx) const {
    return trade_time(closed_sample(idx), [&](auto i) {
        return link_.fill_bar_open(trades_.exit_bar_index_at(i));
    });
}

// Every run on a historical bar sees a new, confirmed bar. Only realtime
// scripts use the scheduler's tick boundaries for these two values.
bool source::PineStrategyHost::is_first_tick() const noexcept {
    return !stream_is_realtime() || scheduler_.is_first_tick();
}

bool source::PineStrategyHost::is_last_tick() const noexcept {
    return !stream_is_realtime() || scheduler_.is_last_tick();
}

compat::pine::CapClock source::PineStrategyHost::fixture_cap_clock() const {
    const auto* point = detail::live_callback_point(*this);
    const auto stamp = point ? point->decision.sub_bar_open_ms : current_bar_.timestamp;
    return {stamp,
            syminfo_.session.empty() ? "24x7" : syminfo_.session,
            syminfo_.timezone.empty() ? "UTC" : syminfo_.timezone};
}

compat::pine::Calculation source::PineStrategyHost::fixture_cap_calculation() const {
    if (const auto* point = detail::live_callback_point(*this))
        return adapter_.cap_calculation(point->decision);
    NativeDecisionContext context;
    context.coordinate.interval_index = bar_index_;
    return adapter_.cap_calculation(context);
}

bool source::PineStrategyHost::fixture_intraday_cap_latched() {
    return adapter_.cap.placement(fixture_cap_clock())
        == compat::pine::Placement::Deny;
}

void source::PineStrategyHost::fixture_retain_all_events() {
    as_native_consumer(execution_consumer()).set_retention_override(NativeEventRetention::Full);
}

std::uint64_t source::PineStrategyHost::fixture_applied_receipt_count() const {
    // Count committed native events independently of the journal window.
    return as_native_consumer(execution_consumer()).applied_event_count();
}

bool source::PineStrategyHost::history_advances_new_bar() const noexcept {
    return scheduler_.history_advances_new_bar();
}

double source::PineStrategyHost::prev_chart_close() const {
    if (const auto* site = foreign_context_)
        return site->eval.ta_bar_index > 0 ? site->eval.current_bar.close : na<double>();
    return scheduler_.previous_chart_close();
}

int source::PineStrategyHost::last_bar_dual_entry_path() const {
    return pending_intent_view().last_bar_dual_entry_path();
}

std::string source::PineStrategyHost::closed_trade_exit_id(int idx) const {
    return BacktestEngine::closed_trade_exit_id(sample_index(idx));
}

bool source::PineStrategyHost::closed_trade_exit_id_equals(int idx, std::string_view rhs) const {
    return BacktestEngine::closed_trade_exit_id_equals(sample_index(idx), rhs);
}

double source::PineStrategyHost::open_entry_fees_paid() const {
    // After every fill this is the sum over the open lots, added in their order.
    // It is minus zero after a first fee of that sign; added to zero it isn't.
    return 0.0 + open_entry_fee_total_;
}

double source::PineStrategyHost::signed_position_size() const {
    return BacktestEngine::live_position_size();
}

double source::PineStrategyHost::script_mark_price(double price) const {
    return calculation_mark(price);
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
    return BacktestEngine::live_position_size();
}

NativePhysicalPosition source::PineStrategyHost::physical_position() const {
    // The link has already priced and counted the position. Summing the
    // displayed lot sizes here would give the script a second balance.
    return {BacktestEngine::live_position_size(), position_entry_price_, pyramid_entries_.size()};
}

int source::PineStrategyHost::pending_order_count() const {
    return pending_intent_view().size();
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
    // The facade borrows this host's link on each read, including during a call.
    return adapter_.pending_intent_view();
}

void source::PineStrategyHost::attach_pine_execution_adapter() {
    adapter_.attach_execution_adapter();
}

namespace {
// Quote timestamps cross the metadata boundary as binary64. Keep
// consecutive integer milliseconds distinguishable on both input paths.
constexpr std::int64_t max_quote_time_ms =
    (std::int64_t{1} << std::numeric_limits<double>::digits) - 1;

bool valid_quote_time(double value) {
    return value >= 0 && value <= max_quote_time_ms && std::floor(value) == value;
}

bool valid_quote_close(double value) {
    return std::isfinite(value) && value > 0.0;
}

// The settings of earlier versions.
struct OldSetting {
    std::string_view name;
    const char* advice;
};

constexpr OldSetting old_settings[] = {
    {"session_legs",
     "It said whether each part of a session is a day of its own for the daily limits. "
     "The session text says that: a comma begins a day, U continues it. Leave it out."},
    {"chart_ema_na_warmup",
     "It said whether an average on the chart is empty until it has its full length. It "
     "is, in every run. For earlier values start the data earlier, and leave it out."},
    {"intraday_cap_skip_noop_market_fills",
     "It said whether a market order that fills nothing counts for the daily limit of "
     "filled orders. Only fills count. Leave it out."},
    {"intraday_cap_defer_pooc_close",
     "It said whether the close at the daily limit of filled orders waits for the next "
     "open. The order rules decide that. Leave it out."},
    {"intraday_cap_count_pooc_full_close_fills",
     "It said whether a full close at the bar's close counts for the daily limit of "
     "filled orders. Every fill counts. Leave it out."},
    {"flat_retained_child_fresh_parent_order",
     "It said which of two waiting orders fills first. "
     "Their price, side and place decide that. Leave it out."},
    {"security_range_start_na_warmup",
     "It gave the date from which a requested series has bars. "
     "Give security_range_start_ms instead."},
    {"historical_security_lookahead_projection",
     "It said whether a request with look-ahead shows a period's final value on past "
     "bars. The request itself decides that. Leave it out."},
    {"security_chart_only_range",
     "It said that the run has no bars from before the chart. A requested average is "
     "empty until it has its full length, in every run. Leave it out."},
    {"margin_zero_cover_full_liquidation",
     "It changed how much a margin call closes. The margin rules decide that. "
     "Leave it out."},
    {"day_starts_before_first_trade",
     "It said whether a day starts before its first trade. For a day that starts at 17:00 "
     "give the hours 1700-1700; for one that starts with the first trade leave it out."},
};

} // namespace

// Passed over in silence, an old setting could change a result without
// anybody seeing why. So the run stops before its first bar.
void source::refuse_old_setting(const std::string& name) {
    for (const auto& setting : old_settings) {
        if (setting.name != name) continue;
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
            {{"input", name}, {"reason", "removed"}},
            name + " is no longer a setting. " + setting.advice);
    }
}

void source::PineStrategyHost::set_syminfo_metadata(
        const std::string& key, double value) {
    // Terminal quotes belong to the report being sealed, not a later run.
    if (key == "report_terminal_quote_time_ms") {
        if (NativeExecutionConsumer::selected_query_closed(*this)) {
            throw SelectedWindowQueryAfterSeal();
        }
        report_quote_time_ms_ = valid_quote_time(value)
            ? static_cast<std::int64_t>(value) : -1;
        return;
    }
    if (key == "report_terminal_quote_close") {
        if (NativeExecutionConsumer::selected_query_closed(*this)) {
            throw SelectedWindowQueryAfterSeal();
        }
        report_quote_close_ = valid_quote_close(value)
            ? value : std::numeric_limits<double>::quiet_NaN();
        return;
    }
    guard_native_mutation("set_syminfo_metadata");
    refuse_old_setting(key);
    // Malformed origins and ends are a no-op even for the generic metadata store.
    if ((key == "series_origin_ms" || key == "series_end_ms") && (!std::isfinite(value) || value <= 0.0))
        return;
    using Range = std::pair<double, double>;
    constexpr Range finite_values{std::numeric_limits<double>::lowest(),
                                  std::numeric_limits<double>::infinity()};
    static constexpr std::pair<std::string_view, Range> domains[] = {
        PF_INSTRUMENT_METADATA_DOMAINS(finite_values, Range)
    };
    for (const auto& [name, range] : domains) {
        if (name == key && !(range.first <= value && value < range.second))
            throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                {{"input", key}, {"reason", "integer_out_of_range"}}, "integer out of range");
    }
    auto* held = key == "backtest_fill_limits_assumption" && settings_in_use()
        ? detail::timeframe_change_state(*this) : nullptr;
    const bool diagnostic = held && (held->pending_clamp || clamped_term(syminfo_metadata_)
                                      || !std::isfinite(value) || value < 0);
    write_setting({"metadata", diagnostic ? 0u : 1u}, [this](const std::string& name, double number) {
        install_metadata(name, number);
    }, key, value);
    if (diagnostic) held->pending_clamp = true;
}

void source::PineStrategyHost::install_metadata(const std::string& key, double value) {
    install_instrument_metadata(key, value);
    // TradingView's symbol calendar (set_symbol_calendar) over the C ABI:
    // "symbol_calendar_days" = N, then "symbol_calendar_open:<i>" and
    // "symbol_calendar_close:<i>" for i < N, installed (and the days consumed)
    // when the run begins. Counts and decimal day keys must fit the
    // installer's nonnegative long long indices.
    if (key.compare(0, 16, "symbol_calendar_") == 0) {
        if (key == "symbol_calendar_days") {
            symbol_calendar_days_ = std::llround(value);
        }
        for (const auto& [prefix, days] : {std::pair<const char*, std::unique_ptr<CalendarFields>*>{
                                               "symbol_calendar_open:", &symbol_calendar_opens_},
                                           {"symbol_calendar_close:", &symbol_calendar_closes_}}) {
            const std::size_t n = std::char_traits<char>::length(prefix);
            if (key.compare(0, n, prefix) != 0) continue;
            unsigned long long index = 0;
            const auto end = key.data() + key.size();
            const auto parsed = std::from_chars(key.data() + n, end, index);
            if (parsed.ec == std::errc{} && parsed.ptr == end
                && index <= std::numeric_limits<long long>::max()) {
                if (!*days) {
                    const auto& consumer = NativeExecutionConsumer::bound(*this);
                    *days = std::make_unique<CalendarFields>(consumer.host_windows().calendar_window_bytes,
                        consumer.report_scratch_directory(*this), scratch_io_policy_config());
                }
                auto& fields = **days;
                const CalendarField row{static_cast<long long>(index), value};
                const auto pos = fields.lower_bound(row);
                if (pos < fields.size() && fields[pos] == row) fields.set(pos, row);
                else fields.insert_sorted(row, true);
            }
        }
        return;
    }
    if (key == "bar_index_offset") {
        scheduler_.set_bar_index_offset(static_cast<int>(std::llround(value)));
    }
    // Chart execution uses the precise series origin. For requests it
    // supplies the date unless security_range_start_ms gives one.
    if (key == "series_origin_ms")
        security_range_start_ms_ = value > 0 && value < 0x1p63 ? std::llround(value) : 0;
    set_order_term(config_, key, value);
    adapter_.set_configuration(config_);
}

bool source::PineStrategyHost::set_report_terminal_quote(std::int64_t time_ms, double close) {
    if (NativeExecutionConsumer::selected_query_closed(*this)
        || !valid_quote_time(static_cast<double>(time_ms)) || !valid_quote_close(close)) return false;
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
    return pending_intent_view().trail_best_price();
}

const std::vector<source::PineStrategyHost::FixtureIntentRow>&
source::PineStrategyHost::source_pending_view() const {
    source_pending_view_cache_.clear();
    // The reference return needs a buffer. Only the caller reads it; even
    // another read within this calculation starts again from the link.
    link_.pending_orders([&](const OrderLink::StandingOrder& order) {
        auto& row = source_pending_view_cache_.emplace_back();
        row.id.assign(order.prefix);
        row.id.append(order.id);
        row.from_entry = order.from_entry;
        row.is_long = order.buy;
        row.qty = order.units;
        row.qty_percent = order.percent;
        row.created_bar = order.created_bar;
        // The units made at the call stand in one field for every order.
        // Only a default percent stop also shows the equity and the close
        // of that call.
        const bool default_stop = order.family == PineOrderFamily::Entry
            && std::isfinite(order.stop) && !std::isfinite(order.limit)
            && std::isfinite(order.frozen_units)
            && config_.default_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
            && config_.default_qty_value <= 100.0;
        constexpr double absent = OrderLink::StandingOrder::absent;
        row.frozen_default_qty = order.frozen_units;
        row.default_stop_placement_equity = default_stop ? order.sizing_equity : absent;
        row.default_stop_placement_signal_close = default_stop ? order.sizing_mark : absent;
        row.default_stop_sizing_price = order.sizing_price;
        row.frozen_market_transaction_units = order.market_units;
        row.type = FixtureIntentKind::EXIT;
        if (order.family == PineOrderFamily::Entry)
            row.type = std::isfinite(order.market_units)
                ? FixtureIntentKind::MARKET : FixtureIntentKind::ENTRY;
        if (order.family == PineOrderFamily::Order) row.type = FixtureIntentKind::RAW_ORDER;
        return true;
    });
    return source_pending_view_cache_;
}

void source::PineStrategyHost::source_stream_entry_comment(
        const PyramidEntry& lot, std::string& text) const {
    // The opening ticket is not listed yet. Start with the lot's own
    // text; record_settlement can look up the trade name after the fill.
    text = entry_text(lot);
}

void source::PineStrategyHost::scheduler_name_timeframes() {
    if (const auto state = native_state(); state.spec) {
        input_tf_ = state.spec->timeframe_undetected ? "" : state.spec->input_tf;
        script_tf_ = state.spec->timeframe_undetected ? "" : state.spec->script_tf;
        script_tf_seconds_ = internal::tf_to_clock_seconds(script_tf_);
        // The input can name the chart's timeframe in another word.
        if (internal::same_timeframe(input_tf_, script_tf_)) input_tf_ = script_tf_;
    }
    chart_clock_.frame = native_calendar::parse_timeframe(script_tf_);
    chart_clock_.period = calendar_period_for(script_tf_);
}

void source::PineStrategyHost::scheduler_prepare_script_run(
        PineScheduler::InputView bars, bool static_eligible,
        int expected_script_bars, bool script_bar_geometry) {
    const Bar* const data = bars.empty() ? nullptr : bars.data();
    // A batch preparation fills the script's static TA cache: it seeds as the bar callback does.
    const auto seeding = internal::AmbientEmaSeedingScope::raise(nullptr, static_eligible);
    prepare_script_run(data, static_cast<int>(bars.size()), static_eligible);
    last_bar_index_ = expected_script_bars - 1;
    // The value that time has on the chart's last bar, never a finer input's.
    last_bar_time_ = 0;
    const auto& consumer = detail::run_consumer(*this);
    if (const auto open = consumer.last_script_open(data, bars.size()))
        last_bar_time_ = NativeExecutionConsumer::chart_label(
            consumer.run_day_labels(*this, data, static_cast<int>(bars.size())), *open);
    apply_realtime_tail_horizon(data, static_cast<int>(bars.size()), script_bar_geometry);
    source_last_bar_index_ = last_bar_index_;
}

// The request that runs on this thread, in one record: in a library that is
// loaded at run time, every variable of the thread that a function reads costs
// a call of its own.
thread_local source::PineRuntimeSecurityScope::Running source::PineRuntimeSecurityScope::running_{};

source::PineRuntimeSecurityScope::PineRuntimeSecurityScope(
        const PineStrategyHost& owner, PineRuntimeSecurityCursor& cursor) noexcept
    : previous_(running_) {
    running_ = {&owner, const_cast<PineStrategyHost*>(&owner), &cursor};
}

source::PineRuntimeSecurityScope::~PineRuntimeSecurityScope() {
    running_ = previous_;
}

const source::PineRuntimeSecurityCursor* source::PineRuntimeSecurityScope::current(
        const PineStrategyHost& owner) noexcept {
    const Running& running = running_;
    return running.owner == &owner ? running.cursor : nullptr;
}

source::PineStrategyHost* source::PineRuntimeSecurityScope::current_owner() noexcept {
    return running_.mutable_owner;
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

// A pop runs in a destructor and older-frame reads are noexcept. Establish
// the scratch mapping on push, when backing failure can still be raised.
// Each stored pointer is borrowed from a still-active enclosing callback.
struct source::PineStrategyHost::DeliveryStack::Spill {
    static_assert(std::is_trivially_copyable_v<RequestDeliveryFrame>);
    ::pineforge::detail::ScratchFile file{::pineforge::detail::ScratchFile::IoRaiser::auxiliary};
    unsigned char* data = nullptr;
    std::size_t bytes;
    Spill(PineStrategyHost& host, const Spill* old)
        : bytes(old ? 2 * old->bytes : 4096) {
        if (old && bytes <= old->bytes)
            throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                                           {{"resource", "layout"}}, "delivery stack extent");
        file.set_scratch_io_policy(host.scratch_io_policy_for_run());
        file.set_directory(host.report_scratch_directory());
        file.bound_cache();
        file.open("pineforge-delivery");
        if (old) {
            unsigned char block[4096];
            for (std::size_t at = 0; at < old->bytes; at += sizeof(block)) {
                old->file.read(at, block, sizeof(block));
                file.write(at, block, sizeof(block));
            }
        }
        file.write(bytes - 1, "", 1);
        data = static_cast<unsigned char*>(file.map_report_rows(bytes));
    }
    ~Spill() { if (data) ::munmap(data, bytes); }
    RequestDeliveryFrame read(std::size_t index) const noexcept {
        RequestDeliveryFrame frame;
        std::memcpy(&frame, data + index * sizeof(frame), sizeof(frame));
        ::pineforge::detail::give_back_pages(data, bytes);
        return frame;
    }
};

void source::PineStrategyHost::DeliveryStack::push(PineStrategyHost& host,
                                                   const RequestDeliveryFrame& frame) {
    // A stream retains only the warmup rows. Remember each delivery from
    // warmup on, even if the expression doesn't ask for flags on this bar.
    if (host.scheduler_.retains_stream() && !frame.delivery.replay) {
        auto& session = host.chart_clock_.request;
        if (!session) session = std::make_shared<RequestedSession>(host.syminfo_);
        session->publish(frame);
    }
    const auto bytes = NativeExecutionConsumer::bound(host).host_windows().delivery_window_bytes;
    const auto limit = std::max<std::size_t>(1, bytes / sizeof(frame));
    if (frames_.size() < limit) {
        if (frames_.size() == frames_.capacity())
            frames_.reserve(std::min(limit, 2 * frames_.size() + 1));
        if (auto& memory = ::pineforge::detail::StoreMemory::current())
            memory->hold(::pineforge::detail::Store::delivery, frames_.capacity() * sizeof(frame));
        frames_.push_back(frame);
    } else {
        const auto index = depth_ - frames_.size();
        if (!older_ || index >= older_->bytes / sizeof(frame))
            older_ = std::make_shared<Spill>(host, older_.get());
        older_->file.write(index * sizeof(frame), &frames_.back(), sizeof(frame));
        frames_.back() = frame;
    }
    ++depth_;
}

auto source::PineStrategyHost::DeliveryStack::at(std::size_t index) const noexcept
    -> RequestDeliveryFrame {
    if (index + 1 == depth_) return frames_.back();
    if (index + 1 < frames_.size()) return frames_[index];
    return older_->read(index + 1 - frames_.size());
}

void source::PineStrategyHost::DeliveryStack::pop_back() noexcept {
    if (depth_ > frames_.size()) frames_.back() = at(depth_ - 2);
    else frames_.pop_back();
    --depth_;
}

void source::PineStrategyHost::DeliveryStack::clear() noexcept {
    if (auto& memory = ::pineforge::detail::StoreMemory::current())
        memory->hold(::pineforge::detail::Store::delivery, 0);
    older_.reset();
    std::vector<RequestDeliveryFrame>().swap(frames_);
    depth_ = 0;
}

source::PineRequestDeliveryScope::PineRequestDeliveryScope(
        PineStrategyHost& host, int sec_id,
        const PineRequestDelivery& delivery, std::int64_t body_open_ms)
    : host_(host) {
    PineStrategyHost::RequestDeliveryFrame frame;
    host_.set_static_request_delivery(frame, sec_id, delivery, body_open_ms);
    host_.request_delivery_stack_.push(host_, frame);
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

auto source::PineStrategyHost::BarCallers::Stretch::at(std::size_t offset) const noexcept -> Row {
    auto row = first;
    const auto elapsed = static_cast<std::int64_t>(offset) * time_step;
    row.chart.open_ms += elapsed;
    row.chart.close_ms += elapsed;
    row.input_ms += elapsed;
    row.chart.caller += offset * id_step;
    const auto inputs = static_cast<int>(offset * input_step);
    row.input += inputs;
    row.chart.input_interval_index += inputs;
    if (row.tick) row.interval += static_cast<int>(offset);
    if (row.chart.interval_index >= 0) row.chart.interval_index += static_cast<int>(offset);
    return row;
}

bool source::PineStrategyHost::BarCallers::Stretch::extend(
        const Row& row, std::size_t offset) noexcept {
    const auto& a = first.chart;
    const auto& b = row.chart;
    const auto elapsed = static_cast<std::uint64_t>(b.open_ms) - a.open_ms;
    const auto inputs = static_cast<std::int64_t>(row.input) - first.input;
    // Compare differences first. Every product and sum in at() must fit
    // for every point between these endpoints, even across the epoch.
    if (elapsed > std::numeric_limits<std::int64_t>::max()
        || b.close_ms < a.close_ms || static_cast<std::uint64_t>(b.close_ms) - a.close_ms != elapsed
        || row.input_ms < first.input_ms || static_cast<std::uint64_t>(row.input_ms) - first.input_ms != elapsed
        || inputs > std::numeric_limits<int>::max()
        || static_cast<std::int64_t>(b.input_interval_index) - a.input_interval_index != inputs
        || row.tick != first.tick
        || (row.tick && static_cast<std::int64_t>(row.interval) - first.interval != static_cast<std::int64_t>(offset))
        || static_cast<std::int64_t>(b.interval_index) - a.interval_index !=
           (a.interval_index < 0 ? 0 : static_cast<std::int64_t>(offset))) return false;
    if (offset == 1) {
        time_step = static_cast<std::int64_t>(elapsed);
        id_step = b.caller - a.caller;
        input_step = static_cast<int>(inputs);
        return true;
    }
    return elapsed / offset == static_cast<std::uint64_t>(time_step) && elapsed % offset == 0
        && static_cast<std::uint64_t>(inputs) == offset * input_step
        && b.caller - a.caller == offset * id_step;
}

void source::PineStrategyHost::BarCallers::append(
        PineStrategyHost& host, Row next, const RequestChartCaller* prior) {
    if (prior) {
        auto row = latest;
        row.chart = *prior;
        const auto position = count - 1;
        if (!used || !runs[used - 1].extend(row, position - runs[used - 1].begin)) {
            const auto limit = std::max<std::size_t>(1,
                NativeExecutionConsumer::bound(host).host_windows().caller_window_runs);
            if (used == runs.size()) {
                const auto capacity = std::max<std::size_t>(1, 2 * used);
                ::pineforge::detail::ScratchArray<Stretch> more(
                    capacity, capacity <= limit ? capacity * sizeof(Stretch) : 0,
                    host.report_scratch_directory(), host.scratch_io_policy_for_run(),
                    ::pineforge::detail::Store::callers);
                if (used) std::copy_n(runs.data(), used, more.data());
                more.discard_pages();
                runs = std::move(more);
            }
            runs[used++] = {row, position, 0, 0, 0};
            if (used % limit == 0) runs.discard_pages();
#ifndef NDEBUG
            ++detail::request_caller_insertions_for_test;
#endif
        }
    }
    latest = next;
    ++count;
}

auto source::PineStrategyHost::BarCallers::at(std::size_t position) const noexcept -> Row {
    if (position == count - 1) return latest;
    const auto& span = *std::prev(std::upper_bound(runs.begin(), runs.begin() + used, position,
        [](std::size_t pos, const Stretch& run) { return pos < run.begin; }));
    return span.at(position - span.begin);
}

std::optional<std::uint64_t> source::PineStrategyHost::BarCallers::find(
        const RequestCallerKey& key) const noexcept {
    const auto coordinate = [&](const Row& row) {
        return key.kind == 1 ? row.input : row.chart.open_ms;
    };
    auto row = latest;
    if (key.first < coordinate(row)) {
        if (!used || key.first < coordinate(runs[0].first)) return std::nullopt;
#ifndef NDEBUG
        ++detail::request_caller_lookups_for_test;
#endif
        const auto next = std::upper_bound(runs.begin(), runs.begin() + used, key.first,
            [&](auto pos, const Stretch& run) { return pos < coordinate(run.first); });
        const auto& run = *std::prev(next);
        const auto end = next == runs.begin() + used ? count - 1 : next->begin;
        const auto step = key.kind == 1 ? run.input_step : run.time_step;
        const auto distance = static_cast<std::uint64_t>(key.first) - coordinate(run.first);
        const auto offset = step ? distance / step : 0;
        if (offset >= end - run.begin) return std::nullopt;
        row = run.at(offset);
    }
    const auto actual = row.key(key.kind);
    if (actual < key || key < actual) return std::nullopt;
    return row.chart.caller + (key.kind == 1);
}

bool source::PineStrategyHost::RequestCallerIds::append_bar(
        PineStrategyHost& host, BarCallers::Row row, const RequestChartCaller* prior) {
    if (row.input <= last_input_ || row.chart.open_ms <= last_open_) return false;
    if (!bars_) bars_ = std::make_shared<BarCallers>();
    bars_->append(host, row, prior);
    last_input_ = row.input;
    last_open_ = row.chart.open_ms;
    return true;
}

bool source::PineStrategyHost::RequestCallerIds::same_series(
        const RequestCallerKey& a, const RequestCallerKey& b) noexcept {
    return a.kind == b.kind && a.first == b.first && a.third == b.third
        && a.occurrence == b.occurrence && a.text == b.text;
}

std::uint64_t source::PineStrategyHost::RequestCallerIds::caller_at(
        const RequestCallerKey& first, const Run& run, std::int64_t second) noexcept {
    const auto slots = static_cast<std::uint64_t>(second) - static_cast<std::uint64_t>(first.second);
    if (!run.size()) return run.caller + slots;
    const auto n = slots + run.place();
    return run.caller + n / run.size() * run.step() + n % run.size() - run.place();
}

bool source::PineStrategyHost::RequestCallerIds::extend(
        const RequestCallerKey& first, Run& run, std::int64_t second, std::uint64_t caller) noexcept {
    if (run.last == std::numeric_limits<std::int64_t>::max() || second != run.last + 1) return false;
    if (caller != caller_at(first, run, second)) {
        const auto slots = static_cast<std::uint64_t>(second) - static_cast<std::uint64_t>(first.second);
        auto step = run.step(), size = run.size(), place = run.place();
        if (!size) {
            // The first group ends here.
            step = caller - run.caller;
            size = slots;
        } else if (slots + place == 2 * size && caller == caller_at(first, run, run.last) + 1) {
            // The second group has more slots than the first, so the row began inside its first one.
            ++step, ++size, ++place;
        } else {
            return false;
        }
        if (step > Run::most_step || size > Run::most_slots) return false;
        run.set_groups(step, size, place);
    }
    run.last = second;
    return true;
}

// The catalog's hint when its two rows are neighbours with `key` between them (at <= key < next),
// so `next` is upper_bound(key) and `at` is the row before it. With rows on disk, a site's hint
// holds for that site only. Null when the ordinary search has to run.
source::PineStrategyHost::RequestCallerIds::Hint*
source::PineStrategyHost::RequestCallerIds::bracket(
        const RequestCallerKey& key) const noexcept {
    Hint& mine = hint_;
    const std::size_t index = Hint::entry(key.kind, key.first);
    if (!mine.known[index]) return nullptr;
    if (mine.rows[index] != runs_.size()) {
        // A row was added since: read the row after `at` again.
        mine.next[index] = std::next(mine.at[index]);
        mine.rows[index] = runs_.size();
    }
    const auto following = mine.next[index];
    const auto& at = mine.at[index]->first;
    if (at.kind != key.kind || key < at || (following != runs_.end() && !(key < following->first))
        || (frozen_ && at.first != key.first && detail::LastSlots::counted(key))) return nullptr;
    return &mine;
}

// The cold rows are sorted in power-of-two blocks by the full logical
// coordinate, and no key of a block lies inside another row of it. Text is
// length delimited in a second extent, so lookup needs no owning decode.
struct source::PineStrategyHost::RequestCallerIds::Frozen {
    struct Row { // a closed run
        std::int64_t first, second, third;
        std::uint64_t occurrence, caller;
        std::int64_t last;    // a key with a text has one number,
        std::uint64_t stride; // so these two then hold the place and the length of the text
        std::uint8_t kind;
        bool text;
    };
    ::pineforge::detail::ScratchFile file{::pineforge::detail::ScratchFile::IoRaiser::auxiliary};
    ::pineforge::detail::ScratchFile suffixes{::pineforge::detail::ScratchFile::IoRaiser::auxiliary};
    std::size_t text_bytes = 0, count = 0, numbers = 0;
    char* text = nullptr;
    detail::LastSlots slots;
    // Every reader goes through this buffer. The rows are never mapped.
    std::unique_ptr<detail::RowBuffer<Row>> buffer;
    // The next doubling replaces the whole table. Until then a merge
    // replaces only complete trailing blocks, within this extent.
    static std::size_t extent(std::size_t rows) noexcept {
        std::size_t capacity = 1;
        while (capacity <= rows) capacity *= 2;
        return capacity * sizeof(Row);
    }
    ~Frozen() { if (text) ::munmap(text, text_bytes); }
    void append_text(std::string_view value) {
        if (value.empty()) return;
        if (value.size() > std::numeric_limits<std::size_t>::max() - text_bytes)
            throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                                           {{"resource", "layout"}}, "request caller text extent");
        if (!text_bytes) {
            suffixes.bound_cache();
            suffixes.open("pineforge-caller-text");
        }
        suffixes.write(text_bytes, value.data(), value.size());
        text_bytes += value.size();
    }
    Row read(std::size_t index) const {
        return buffer->at(index, [&](std::size_t first, std::size_t rows, Row* out) {
            file.read(first * sizeof(Row), out, std::min(rows, count - first) * sizeof(Row));
        });
    }
    // Can a forward search from this position stay entirely in the live
    // window? In each sorted block, rule out the interval from this key
    // through the end of its kind. Equal prefixes need the full search.
    bool precedes(const RequestCallerKey& key) const {
        for (auto end = count; end;) {
            auto hi = end;
            end &= end - 1;
            auto lo = end;
            while (lo < hi) {
                const auto mid = lo + (hi - lo) / 2;
                const auto row = read(mid);
                if (row.kind > key.kind) hi = mid;
                else if (row.kind < key.kind || row.first < key.first
                         || (row.first == key.first && (row.text ? row.second : row.last) < key.second))
                    lo = mid + 1;
                else return false;
            }
        }
        return true;
    }
};

std::size_t source::PineStrategyHost::RequestCallerIds::frozen_size() const noexcept { return frozen_ ? frozen_->count : 0; }

// Reading a text maps the pages around it too, so give back all of them.
void source::PineStrategyHost::RequestCallerIds::release_frozen_text() const noexcept {
    ::pineforge::detail::give_back_pages(frozen_->text, frozen_->text_bytes);
}

auto source::PineStrategyHost::RequestCallerIds::frozen_row(std::size_t i) const -> std::pair<RequestCallerKey, Run> {
    const auto row = frozen_->read(i);
    RequestCallerKey key{row.kind, row.first, row.second, row.third, row.occurrence, {}};
    if (!row.text) return {key, {row.caller, row.last, row.stride}};
    key.text = {frozen_->text + row.last, row.stride};
    return {key, {row.caller, row.second, 0}};
}

std::optional<std::uint64_t> source::PineStrategyHost::RequestCallerIds::frozen_lookup(
        const RequestCallerKey& key) const noexcept {
    std::optional<std::uint64_t> found;
    for (auto end = frozen_size(); end && !found;) {
        auto hi = end;
        end &= end - 1;
        auto lo = end;
        if (key < frozen_row(lo).first) continue;
        // Of each block only the last row that starts at or before the key can hold it.
        while (hi - lo > 1) {
            const auto mid = lo + (hi - lo) / 2;
            (key < frozen_row(mid).first ? hi : lo) = mid;
        }
        const auto [first, run] = frozen_row(lo);
        if (same_series(first, key) && key.second <= run.last) found = caller_at(first, run, key.second);
    }
    if (!key.text.empty()) release_frozen_text();
    return found;
}

bool source::PineStrategyHost::RequestCallerIds::merge(
        std::size_t& total, const RequestCallerKey* insert, std::uint64_t caller) {
    if (!total || total >= std::numeric_limits<std::size_t>::max() / sizeof(Frozen::Row) / 2)
        throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                                       {{"resource", "layout"}}, "request caller extent");
    // Keep the blocks common to both counts. The remaining blocks and the new rows form a sorted
    // suffix. A text insertion also rebuilds the string extent, whose offsets are then relative to its new base.
    auto kept = insert ? 0 : frozen_size();
    while (kept && (kept ^ total) >= (kept & -kept)) kept &= kept - 1;
    std::array<Frozen::Row, 64> block{};
    if (kept && kept < frozen_size() && !frozen_->text_bytes && !runs_.empty()) {
        // The first block of the merge already occupies its destination.
        // Everything below the least key of the other cursors stays put.
        auto least = runs_.begin()->first;
        auto hi = frozen_size();
        while ((hi & (hi - 1)) > kept) {
            hi &= hi - 1;
            least = std::min(least, frozen_row(hi).first);
        }
        auto lo = kept;
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            auto row = frozen_row(mid);
            row.first.second = row.second.last;
            if (row.first < least) lo = mid + 1;
            else hi = mid;
        }
        kept += (lo - kept) / block.size() * block.size();
    }
    const auto overlap = frozen_size() - kept;
    auto next = std::make_shared<Frozen>();
    next->file.bound_cache();
    next->file.open("pineforge-request-callers");
    std::size_t used = 0, rows = kept;
    const auto flush = [&] {
        if (!used) return;
        if (next->count > std::numeric_limits<std::size_t>::max() / sizeof(Frozen::Row) - used)
            throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                                           {{"resource", "layout"}}, "request caller extent");
        // The retained extent already covers total. Blocks wholly beyond the old count cannot overwrite a
        // merge input and remain invisible until count is published. Stage a straddling block as a unit.
        if (kept && next->count >= overlap)
            frozen_->file.write((kept + next->count) * sizeof(Frozen::Row), block.data(), used * sizeof(Frozen::Row));
        else
            next->file.write(next->count * sizeof(Frozen::Row), block.data(), used * sizeof(Frozen::Row));
        next->count += used;
        used = 0;
    };
    const auto emit = [&](const RequestCallerKey& key, const Run& run) {
        if (++rows > total && kept) return; // only count the rest, for the next pass
        const bool text = !key.text.empty();
        const auto place = kept && text ? static_cast<std::size_t>(key.text.data() - frozen_->text) : next->text_bytes;
        (kept ? *frozen_ : *next).slots.note(RequestCallerKey{key.kind, key.first, run.last});
        block[used++] = {key.first, key.second, key.third, key.occurrence, run.caller,
                         text ? static_cast<std::int64_t>(place) : run.last, text ? key.text.size() : run.stride, key.kind, text};
        if (!kept) next->append_text(key.text);
        if (used == block.size()) flush();
    };
    const auto add = [&] { emit(*insert, Run{caller, insert->second, 0}); insert = nullptr; };
    walk_rows([&](RequestCallerKey key, Run run) {
        if (insert && *insert < key) add();
        if (const auto last = last_before(key, run.last, insert); last != run.last) {
            emit(key, Run{run.caller, last, run.stride}); // the new key lies inside this row
            add();
            cut(key, run, last);
        }
        emit(key, run);
    }, kept);
    if (insert) add();
    flush();
    if (kept && std::exchange(total, rows) != rows) return false;
    if (kept) {
        // Only blocks starting inside the old extent were staged.
        frozen_->buffer->clear();
        for (std::size_t i = 0; i < overlap; i += block.size()) {
            const auto length = std::min(next->count - i, block.size()) * sizeof(Frozen::Row);
            next->file.read(i * sizeof(Frozen::Row), block.data(), length);
            frozen_->file.write((kept + i) * sizeof(Frozen::Row), block.data(), length);
        }
        frozen_->count = total;
    } else {
        const auto bytes = Frozen::extent(next->count);
        next->file.ensure_size(bytes);
        // Mapping the extent once takes it out of the run's page pool. So a
        // lookup only reads, and never writes another owner's page for room.
        if (next->file.shared_disk()) ::munmap(next->file.map_report_rows(bytes), bytes);
        if (next->text_bytes)
            next->text = static_cast<char*>(next->suffixes.map_report_rows(next->text_bytes));
        next->buffer = frozen_ ? std::move(frozen_->buffer) : std::make_unique<detail::RowBuffer<Frozen::Row>>();
        next->buffer->clear();
        frozen_ = std::move(next);
    }
    return true;
}

std::optional<std::uint64_t> source::PineStrategyHost::RequestCallerIds::find(
        const RequestCallerKey& key) const noexcept {
    if (bars_ && (key.kind == 1 || key.kind == 2)) {
        if (const auto caller = bars_->retired_id(key)) return caller;
        if (bars_->count) {
            if (const auto caller = bars_->find(key)) return caller;
        }
        return bars_->unpaired ? bars_->unpaired->find(key) : std::nullopt;
    }
    auto covering = runs_.end();
    if (const Hint* placed = bracket(key)) {
        covering = placed->at[Hint::entry(key.kind, key.first)];
    } else {
        if (frozen_ && !frozen_->slots.before(key)) {
            if (const auto id = frozen_lookup(key)) return id;
        }
#ifndef NDEBUG
        ++detail::request_caller_lookups_for_test;
#endif
        auto next = runs_.upper_bound(key);
        if (next == runs_.begin()) return std::nullopt;
        covering = std::prev(next);
    }
    if (key.kind == input_kind) {
        const auto& first = covering->first;
        const auto& run = covering->second;
        if (first.kind != input_kind || key.first > run.last
            || key.second != run.input_time(first, key.first) || key.third != first.third
            || key.occurrence != first.occurrence || key.text != first.text)
            return std::nullopt;
        return run.caller + (static_cast<std::uint64_t>(key.first) - static_cast<std::uint64_t>(first.first));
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
    if (runs_.empty()) return false;
    if (frozen_) {
        const RequestCallerKey key{5, sec_id, slot, phase, 0, {}};
        if (!bracket(key) && !frozen_->slots.before(key) && frozen_lookup(key)) return false;
    }
    auto row = std::prev(runs_.end());
    constexpr std::uint8_t kind = 5;
    if (row->first.kind != kind || row->first.first != sec_id) {
        Hint& mine = hint_;
        const auto index = Hint::entry(kind, sec_id);
        if (!mine.known[index] || mine.rows[index] != runs_.size())
            return false;
        const auto next = mine.next[index];
        if (next != runs_.end() && next->first.kind == kind && next->first.first == sec_id)
            return false;
        row = mine.at[index];
    }
    const RequestCallerKey& first = row->first;
    Run& run = row->second;
    return first.kind == kind && first.first == sec_id && first.third == phase
        && first.occurrence == 0 && first.text.empty() && extend(first, run, slot, caller);
}

source::PineStrategyHost::RequestCallerIds::StaticTail
source::PineStrategyHost::RequestCallerIds::static_run_tail(
        int site, std::int64_t slot, std::int64_t phase, std::uint64_t caller) noexcept {
    // Every frozen key of this site must lie before this slot.
    const RequestCallerKey key{5, site, slot, phase, 0, {}};
    if (runs_.empty() || (frozen_ && !bracket(key) && !frozen_->slots.before(key))) return StaticTail{};
    auto row = std::prev(runs_.end());
    if (row->first.kind != 5 || row->first.first != site) {
        const auto* placed = bracket(key);
        if (!placed) return StaticTail{};
        const auto index = Hint::entry(5, site);
        const auto next = placed->next[index];
        if (next != runs_.end() && next->first.kind == 5 && next->first.first == site)
            return StaticTail{};
        row = placed->at[index];
    }
    const auto& first = row->first;
    auto& run = row->second;
    if (first.kind != 5 || first.first != site || first.third != phase ||
        first.occurrence != 0 || !first.text.empty() || run.last != slot ||
        caller_at(first, run, slot) != caller)
        return StaticTail{};
    const auto slots = static_cast<std::uint64_t>(slot) - static_cast<std::uint64_t>(first.second);
    const auto left = run.size() ? run.size() - 1 - (slots + run.place()) % run.size()
                                 : std::numeric_limits<std::uint64_t>::max();
    return {&run.last, left, generation_};
}

void source::PineStrategyHost::RequestCallerIds::emplace(
        const RequestCallerKey& key, std::uint64_t caller, std::size_t beside) {
    if (key.kind == 1 || key.kind == 2) {
        auto& last = key.kind == 1 ? last_input_ : last_open_;
        last = std::max(last, key.first);
        if (!bars_) bars_ = std::make_shared<BarCallers>();
        if (!bars_->unpaired) {
            bars_->unpaired = std::make_unique<RequestCallerIds>();
            bars_->unpaired->set_limit(limit_);
        }
        return bars_->unpaired->emplace_other(key, caller, merge_rows);
    }
    emplace_other(key, caller, beside);
}

void source::PineStrategyHost::RequestCallerIds::emplace_other(
        const RequestCallerKey& key, std::uint64_t caller, std::size_t beside) {
    // Only fixed coordinates belong in the run-count window. Insert a
    // variable-length key directly into the ordered scratch merge.
    if (!key.text.empty()) return freeze(beside, &key, caller);
    // A split may insert both a tail and the requested row. The window
    // counts only the rows above the ones that stay beside it.
    const auto counted = runs_.size() - std::min(runs_.size(), beside);
    auto limit = limit_;
    if (auto& memory = ::pineforge::detail::StoreMemory::current()) {
        constexpr auto width = ::pineforge::detail::StoreMemory::caller_bytes;
        static_assert(sizeof(decltype(runs_)::value_type) + 4 * sizeof(void*) <= width);
        const auto room = memory->hold(::pineforge::detail::Store::callers,
                                       std::min(limit, counted + 2) * width);
        limit = std::max<std::size_t>(2, room / width);
    }
    if (counted > limit - 2) freeze(beside);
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
        // The frozen blocks are immutable until retire(). Extending a
        // bracket or advancing within it preserves its lower bound.
        if (!placed && frozen_ && !frozen_->slots.before(at->first) && !frozen_->precedes(at->first)) return;
        Hint& mine = hint_;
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
        if (first.kind == input_kind && key.kind == input_kind) {
            const auto offset = static_cast<std::uint64_t>(key.first) - static_cast<std::uint64_t>(first.first);
            if (key.first <= run.last) {
                // A revision can sort on either side of the original input.
                // Keep the map in logical key order even inside a packed run.
                auto right = first;
                right.first = key.first;
                right.second = run.input_time(first, key.first);
                if (right < key) {
                    if (right.first < run.last) {
                        ++right.first;
                        right.second = run.input_time(first, right.first);
                    }
                } else if (!(key < right)) {
                    return;
                }
                if (key < right) {
                    const auto split = right.first;
                    const Run tail{run.caller + offset + (split != key.first), run.last, run.stride};
                    next = runs_.emplace(std::move(right), tail).first;
                    run.last = split - 1;
                }
            } else if (key.first == run.last + 1 && key.third == first.third
                       && key.occurrence == first.occurrence && key.text == first.text
                       && caller == run.caller + offset) {
                const auto elapsed = static_cast<std::uint64_t>(key.second)
                                   - static_cast<std::uint64_t>(first.second);
                // Bound the whole span, so every reconstructed time fits.
                if (key.second >= first.second && elapsed <= std::numeric_limits<std::int64_t>::max()
                    && (offset == 1 || (elapsed / offset == run.stride && elapsed % offset == 0))) {
                    run.stride = elapsed / offset;
                    run.last = key.first;
                    remember(prior);
                    return;
                }
            }
        } else if (same_series(first, key)) {
            if (key.second <= run.last) return;
            if (extend(first, run, key.second, caller)) {
                remember(prior);
                return;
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
                const std::int64_t left_last = right.second - 1;
                Run tail = run;
                right.second = first.second;
                cut(right, tail, left_last);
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
    const auto added = runs_.emplace_hint(next, key,
        Run{caller, key.kind == input_kind ? key.first : key.second, 0});
    if (runs_.size() != rows) remember(added);
}

// Inputs, chart keys and chart rows have different positions in the hash.
// Each prefix must accept the seed left by all preceding fields. It is made
// only for a run that is asked for its digest again and again: a row costs
// one hash per possible seed there, and most runs never ask while they run.
struct source::PineStrategyHost::BarCallers::Retired {
    using Prefix = ::pineforge::detail::HashPrefix;

    // The two kinds of key and the editable chart have independent order.
    // Repeated blocks cover both alternating offsets and periodic callers.
    // Store signed coordinates as words so differences wrap without overflow.
    using Words = std::array<std::uint64_t, 5>;
    static std::int64_t number(std::uint64_t word) noexcept {
        std::int64_t value;
        std::memcpy(&value, &word, sizeof(value));
        return value;
    }
    static Words pack(const RequestCallerKey& key, std::int64_t second, std::uint64_t caller) {
        return {std::uint64_t(key.first), std::uint64_t(second), std::uint64_t(key.third),
                key.occurrence, caller};
    }
    static RequestCallerKey unpack(const Words& row, std::uint8_t kind) {
        return {kind, number(row[0]), number(row[1]), number(row[2]), row[3], {}};
    }
    static Words pack(const RequestChartCaller& row) {
        return {std::uint64_t(row.open_ms), row.caller, std::uint64_t(row.interval_index),
                std::uint64_t(row.input_interval_index), std::uint64_t(row.close_ms)};
    }
    static RequestChartCaller chart(const Words& row) {
        return {number(row[0]), row[1], int(number(row[2])), int(number(row[3])), number(row[4])};
    }

    // No default member values: ScratchArray needs a type that is complete
    // inside this class. append() below clears each span before its first row.
    struct Span {
        std::array<Words, 8> first;
        Words step;
        std::size_t count, period;
        Words at(std::size_t i) const noexcept {
            if (!period) return first[i];
            auto row = first[i % period];
            for (std::size_t j = 0; j < row.size(); ++j) row[j] += (i / period) * step[j];
            return row;
        }
        bool append(const Words& row) {
            if (count < first.size()) first[count] = row;
            else if (count == first.size()) {
                // A shorter period is valid only if it regenerates every
                // previously admitted word and the incoming row exactly.
                for (period = 1; period <= count; ++period) {
                    const auto& next = period == count ? row : first[period];
                    for (std::size_t j = 0; j < row.size(); ++j) step[j] = next[j] - first[0][j];
                    if (at(count) != row) continue;
                    std::size_t i = period;
                    while (i < count && at(i) == first[i]) ++i;
                    if (i == count) break;
                }
            } else if (at(count) != row) return false;
            ++count;
            return true;
        }
    };
    struct History {
        ::pineforge::detail::ScratchArray<Span> spans;
        std::size_t used = 0, rows = 0;
        // The first `prefix.folded` rows are in the prefix; the next one is
        // row `offset` of span `span`. `walked` counts the rows hashed
        // directly since the last fold.
        Prefix prefix;
        std::size_t span = 0, offset = 0, walked = 0;
        void append(PineStrategyHost& host, const Words& row) {
            ++rows;
            if (used && spans[used - 1].append(row)) return;
            if (used == spans.size()) {
                const auto capacity = std::max<std::size_t>(8, 2 * used);
                ::pineforge::detail::ScratchArray<Span> more(capacity, 8 * sizeof(Span),
                    host.report_scratch_directory(), host.scratch_io_policy_for_run());
                for (std::size_t i = 0; i < used; i += 256, more.discard_pages(), spans.discard_pages())
                    std::copy_n(spans.data() + i, std::min<std::size_t>(256, used - i), more.data() + i);
                spans = std::move(more); // moved in steps: never two whole lists in memory
            }
            (spans[used++] = Span{}).append(row);
            if (used % 256 == 0) spans.discard_pages();
        }
        template<class Less>
        std::optional<Words> lower_bound(Less less) const noexcept {
            if (!used || less(spans[used - 1].at(spans[used - 1].count - 1))) return {};
            std::size_t lo = 0, hi = used;
            while (lo < hi) {
                const auto mid = lo + (hi - lo) / 2;
                const auto& span = spans[mid];
                if (less(span.at(span.count - 1))) lo = mid + 1;
                else hi = mid;
            }
            const auto& span = spans[lo];
            lo = 0;
            hi = span.count;
            while (lo < hi) {
                const auto mid = lo + (hi - lo) / 2;
                if (less(span.at(mid))) lo = mid + 1;
                else hi = mid;
            }
            return span.at(lo);
        }
        template<class Visit> void walk(Visit visit) const {
            for (std::size_t i = 0; i < used; ++i)
                for (std::size_t j = 0; j < spans[i].count; ++j) visit(spans[i].at(j));
        }
        // Continue `sink` over every row, as one hash per row would. Walking
        // the rows behind the prefix costs one hash each, folding them one
        // per seed. Fold once the walks have cost as much as that.
        template<class Write> void apply(BrokerStateHashSink& sink, Write write) noexcept {
            const auto pending = rows - prefix.folded;
            const bool fold = walked / prefix.basis.size() >= pending;
            if (fold) {
                for (; span < used; ++span, offset = 0) {
                    for (; offset < spans[span].count; ++offset) {
                        const auto row = spans[span].at(offset);
                        for (auto& seed : prefix.basis) write(seed, row);
                    }
                    if (span + 1 == used) break;
                }
                prefix.folded = rows;
                walked = 0;
            }
            // Use the same seed expansion as HashPrefix::apply. The caller
            // already wrote the count for the entire sequence.
            const auto h = sink.h;
            const auto& basis = prefix.basis;
            sink.h = basis[h % 256].h + (h / 256) * (basis[256].h - basis[0].h);
            if (fold) return;
            for (auto i = span; i < used; ++i)
                for (auto j = i == span ? offset : 0; j < spans[i].count; ++j) write(sink, spans[i].at(j));
            walked += pending;
            if (used - span > 256) spans.discard_pages();
        }
        // Only a late edit needs to replay the rows. Stream them in sorted
        // order into new spans, never a flat copy of the chart history.
        template<class Less>
        void edit(PineStrategyHost& host, const Words& value, Less less) {
            History next;
            const auto emit = [&](const Words& row) { next.append(host, row); };
            bool pending = true;
            walk([&](const Words& row) {
                if (pending && !less(row, value)) {
                    emit(value);
                    pending = false;
                    if (!less(value, row)) return;
                }
                emit(row);
            });
            if (pending) emit(value);
            *this = std::move(next);
        }
    };
    History input_rows, open_rows, chart_rows;
    mutable RequestChartCaller read{};

    const RequestChartCaller* find(std::int64_t open) const noexcept {
        const auto row = chart_rows.lower_bound([&](const Words& r) { return number(r[0]) < open; });
        if (!row || number((*row)[0]) != open) return nullptr;
        read = chart(*row);
        return &read;
    }
    static void apply_keys(BrokerStateHashSink& sink, History& history, std::uint8_t kind) noexcept {
        history.apply(sink, [kind](BrokerStateHashSink& f, const Words& row) {
            const auto key = unpack(row, kind);
            hash_caller_key(f, key, key.second, row[4]);
        });
    }
    bool insert(PineStrategyHost& host, const RequestCallerKey& key, std::uint64_t caller) {
        auto& history = key.kind == 1 ? input_rows : open_rows;
        const auto less = [&](const Words& a, const Words& b) {
            return unpack(a, key.kind) < unpack(b, key.kind);
        };
        const auto value = pack(key, key.second, caller);
        if (!history.lower_bound([&](const Words& row) { return less(row, value); })) return false;
        history.edit(host, value, less);
        return true;
    }
    void revise(PineStrategyHost& host, const RequestChartCaller& row) {
        chart_rows.edit(host, pack(row),
            [](const Words& a, const Words& b) { return number(a[0]) < number(b[0]); });
        read = row;
    }
};
std::uint64_t source::PineMemoryPlan::past_caller_row() noexcept { return sizeof(PineStrategyHost::BarCallers::Retired::Span); }

std::uint64_t source::PineStrategyHost::request_caller_id(
        const RequestCallerKey& key) {
    const auto found = request_caller_ids_.find(key);
    if (found) return *found;
    const std::uint64_t caller = request_next_caller_++;
    const auto& bars = request_caller_ids_.bars();
    if ((key.kind == 1 || key.kind == 2) && bars && bars->retired
        && bars->retired->insert(*this, key, caller)) return caller;
    // The request places and runtime instances whose last rows can still grow.
    const auto sites = pine_security_states_.size() + foreign_security_sites_.size() + request_next_runtime_instance_ - 1;
    request_caller_ids_.emplace(key, caller, RequestCallerIds::beside_window(sites));
    return caller;
}

std::optional<std::uint64_t> source::PineStrategyHost::BarCallers::retired_id(
        const RequestCallerKey& key) const noexcept {
    if (!retired) return {};
    const auto& history = key.kind == 1 ? retired->input_rows : retired->open_rows;
    const auto row = history.lower_bound([&](const auto& r) { return Retired::unpack(r, key.kind) < key; });
    if (!row || key < Retired::unpack(*row, key.kind)) return {};
    return (*row)[4];
}

std::size_t source::PineStrategyHost::BarCallers::retired_keys() const noexcept {
    return retired ? retired->input_rows.rows + retired->open_rows.rows : 0;
}

std::size_t source::PineStrategyHost::BarCallers::retired_charts() const noexcept {
    return retired ? retired->chart_rows.rows : 0;
}

void source::PineStrategyHost::BarCallers::apply_charts(BrokerStateHashSink& sink) const noexcept {
    if (retired) retired->chart_rows.apply(sink, [](BrokerStateHashSink& f, const Retired::Words& row) {
        hash_chart_caller(f, Retired::chart(row));
    });
}

std::size_t source::PineStrategyHost::RequestCallerIds::chart_bytes_for_test() const noexcept {
    if (!bars_) return 0;
    std::size_t bytes = bars_->retired ? sizeof(*bars_->retired) : 0;
    if (const auto& history = bars_->retired) {
        bytes += (history->input_rows.spans.size() + history->open_rows.spans.size()
                  + history->chart_rows.spans.size()) * sizeof(BarCallers::Retired::Span);
    }
    if (const auto& keys = bars_->unpaired) {
        bytes += sizeof(*keys) + keys->runs_.size() * sizeof(decltype(runs_)::value_type);
        if (keys->frozen_)
            bytes += sizeof(Frozen) + Frozen::extent(keys->frozen_size()) + keys->frozen_->text_bytes;
    }
    return bytes;
}

void source::PineStrategyHost::hash_caller_key(
        BrokerStateHashSink& f, const RequestCallerKey& key, std::int64_t second,
        std::uint64_t caller) {
    f.i(key.kind);
    f.i(key.first);
    f.i(second);
    f.i(key.third);
    f.u(key.occurrence);
    f.s(key.text);
    f.u(caller);
}

void source::PineStrategyHost::hash_chart_caller(
        BrokerStateHashSink& f, const RequestChartCaller& row) {
    f.i(row.open_ms);
    f.u(row.caller);
    f.i(row.interval_index);
    f.i(row.input_interval_index);
    f.i(row.close_ms);
}

void source::PineStrategyHost::RequestCallerIds::hash(BrokerStateHashSink& f) const {
    f.u(size());
    auto* retired = bars_ ? bars_->retired.get() : nullptr;
    if (retired) BarCallers::Retired::apply_keys(f, retired->input_rows, 1);
    for_each([&](const RequestCallerKey& key, std::int64_t second, std::uint64_t caller) {
        if (retired && key.kind > input_kind) {
            BarCallers::Retired::apply_keys(f, retired->open_rows, 2);
            retired = nullptr;
        }
        hash_caller_key(f, key, second, caller);
    });
    if (retired) BarCallers::Retired::apply_keys(f, retired->open_rows, 2);
}

void source::PineStrategyHost::RequestCallerIds::retire_before(
        PineStrategyHost& host, const RequestChartCaller& live, bool paired, BarCallers::Retired& next) {
    // A chart revision changes neither original key. Keep every key at
    // the latest input index because a print can still reuse it.
    std::unique_ptr<RequestCallerIds> remaining;
    walk_bars([&](const RequestCallerKey& key, std::int64_t second, std::uint64_t caller) {
        const bool input = key.kind == input_kind;
        if (key.first < (input ? last_input_ : live.open_ms)) {
            auto& history = input ? next.input_rows : next.open_rows;
            history.append(host, BarCallers::Retired::pack(key, second, caller));
        } else if (!paired || caller != live.caller + input) {
            if (!remaining) {
                remaining = std::make_unique<RequestCallerIds>();
                remaining->set_limit(limit_);
            }
            remaining->emplace_other(key, caller, merge_rows);
        }
    });
    bars_->unpaired = std::move(remaining);
    bars_->count = paired ? 1 : 0;
    bars_->used = 0;
    if (!paired) bars_->runs.clear();
}

void source::PineStrategyHost::advance_chart_callers(std::int64_t open_ms) {
    auto& tail = request_chart_callers_;
    if (tail.empty() || open_ms < tail.back().open_ms) return;
    const auto& bars = request_caller_ids_.bars();
    if (!bars) return;
    auto& prefix = request_chart_prefix_;
    const auto window = std::max<std::size_t>(1,
        NativeExecutionConsumer::bound(*this).host_windows().caller_window_runs);
    if (prefix.bars && prefix.bars != bars) return;
    const bool full = bars->unpaired && bars->unpaired->full();
    if (open_ms == tail.back().open_ms) {
        // A long chart can fill the input window before its next open.
        if (!full) return;
    } else if (prefix.bars) {
        if (tail.size() == 1 && bars->used < window && prefix.changed < window && !full) return;
    } else if (prefix.count < window) {
        return;
    }
    const bool paired = prefix.bars && tail.size() == 1
        && bars->latest.input == request_caller_ids_.last_input();

    // The next input can still deliver the preceding chart's body.
    // Keep that chart and its caller until the following advance.
    auto next = bars->retired ? bars->retired : std::make_shared<BarCallers::Retired>();
    const auto fold = [&](const RequestChartCaller& row) {
        next->chart_rows.append(*this, BarCallers::Retired::pack(row));
    };
    prefix.walk([&](const auto* rows, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) fold(rows[i]);
        return true;
    });
    for (std::size_t i = 0; i + 1 < tail.size(); ++i) fold(tail[i]);
    request_caller_ids_.retire_before(*this, tail.back(), paired, *next);
    bars->retired = std::move(next);
    prefix.count = prefix.changed = 0;
    if (!paired) {
        prefix.bars.reset();
        prefix.edits.clear();
        tail.erase(tail.begin(), tail.end() - 1);
    }
}

void source::PineStrategyHost::ChartCallerPrefix::discard(
        const RequestChartCaller* first, std::size_t n) noexcept {
    ::pineforge::detail::give_back_pages(const_cast<RequestChartCaller*>(first), n * sizeof(*first));
}

// Keep the newest opens in memory. A replay can revise an older row, and
// the digest still needs every open in order. Map the prefix before publishing
// it so a parent lookup inside a callback never has to open or read a file.
void source::PineStrategyHost::ChartCallerPrefix::reserve(
        PineStrategyHost& host, std::size_t needed) {
    if (needed <= rows.size()) return;
    const auto capacity = std::max(needed, 2 * rows.size());
    ::pineforge::detail::ScratchArray<RequestChartCaller> next(
        capacity, 0, host.report_scratch_directory(), host.scratch_io_policy_for_run());
    auto* dst = next.data();
    walk([&](const auto* first, std::size_t n) {
        std::copy_n(first, n, dst);
        discard(dst, n);
        dst += n;
        return true;
    });
    rows = std::move(next);
    bars.reset();
    edits = ::pineforge::detail::ScratchArray<Edit>{};
    changed = 0;
}

auto source::PineStrategyHost::ChartCallerPrefix::edit(
        PineStrategyHost& host, std::size_t pos, const RequestChartCaller& value, bool replaces)
        -> RequestChartCaller& {
    const auto before = edits_before(pos);
    if (replaces && before != changed && edits[before].position == pos)
        return edits[before].row;
    const Edit entry{pos, original(pos, before), replaces, value};
    const auto limit = std::max<std::size_t>(1,
        NativeExecutionConsumer::bound(host).host_windows().caller_window_runs);
    if (changed == edits.size()) {
        const auto capacity = std::max<std::size_t>(1, 2 * changed);
        ::pineforge::detail::ScratchArray<Edit> next(
            capacity, capacity <= limit ? capacity * sizeof(Edit) : 0,
            host.report_scratch_directory(), host.scratch_io_policy_for_run(),
            ::pineforge::detail::Store::callers);
        if (changed) std::copy_n(edits.data(), changed, next.data());
        next.discard_pages();
        edits = std::move(next);
    }
    for (auto i = changed; i > before; --i) {
        edits[i] = edits[i - 1];
        if (!replaces) ++edits[i].position;
    }
    ++changed;
    if (!replaces) ++count;
    edits[before] = entry;
    if (changed % limit == 0) edits.discard_pages();
    return edits[before].row;
}

std::size_t source::PineStrategyHost::chart_caller_position(std::int64_t open_ms) const noexcept {
    const auto& prefix = request_chart_prefix_;
    const auto& tail = request_chart_callers_;
    const auto end = prefix.count + tail.size();
    if (tail.empty() || tail.back().open_ms < open_ms) return end;
    if (tail.back().open_ms == open_ms) return end - 1;
    std::size_t lo = 0, hi = end;
    while (lo < hi) {
        const auto mid = lo + (hi - lo) / 2;
        const auto& row = mid < prefix.count ? prefix.at(mid) : tail[mid - prefix.count];
        if (row.open_ms < open_ms) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

auto source::PineStrategyHost::find_chart_caller(std::int64_t open_ms) const noexcept
        -> const RequestChartCaller* {
    const auto& bars = request_caller_ids_.bars();
    if (bars && bars->retired) {
        if (const auto* row = bars->retired->find(open_ms)) return row;
    }
    const auto& prefix = request_chart_prefix_;
    const auto pos = chart_caller_position(open_ms);
    if (pos == prefix.count + request_chart_callers_.size()) return nullptr;
    const auto& row = pos < prefix.count ? prefix.at(pos) : request_chart_callers_[pos - prefix.count];
    return row.open_ms == open_ms ? &row : nullptr;
}

auto source::PineStrategyHost::record_chart_caller(
        const RequestCallerKey& key, int interval, int input, std::int64_t close_ms)
        -> RequestChartCaller& {
    const auto& bars = request_caller_ids_.bars();
    if (bars && bars->retired) {
        auto& past = *bars->retired;
        const auto at = past.chart_rows.lower_bound([&](const auto& row) {
            return BarCallers::Retired::number(row[0]) < key.first;
        });
        if (at) {
            auto row = BarCallers::Retired::chart(*at);
            if (row.open_ms != key.first) {
                row = {key.first, request_caller_id(key), interval, input, close_ms};
            } else {
                row.input_interval_index = input;
                row.close_ms = close_ms;
            }
            if (BarCallers::Retired::pack(row) != *at) past.revise(*this, row);
            else past.read = row;
            return past.read;
        }
    }
    auto& prefix = request_chart_prefix_;
    auto& tail = request_chart_callers_;
    const auto pos = chart_caller_position(key.first);
    if (prefix.bars && pos <= prefix.count && key.first < tail.front().open_ms) {
        if (pos < prefix.count) {
            const auto& prior = prefix.at(pos);
            if (prior.open_ms == key.first) {
                auto& row = prefix.edit(*this, pos, prior, true);
                row.input_interval_index = input;
                row.close_ms = close_ms;
                return row;
            }
        }
        return prefix.edit(*this, pos,
            {key.first, request_caller_id(key), interval, input, close_ms}, false);
    }
    if (pos < prefix.count + tail.size()) {
        auto& row = pos < prefix.count ? prefix.rows[pos] : tail[pos - prefix.count];
        if (row.open_ms == key.first) {
            row.input_interval_index = input;
            row.close_ms = close_ms;
            return row;
        }
    }

    const RequestChartCaller row{key.first, request_caller_id(key), interval, input, close_ms};
    const auto& memory = ::pineforge::detail::StoreMemory::current();
    const auto limit = memory && memory->limited() ? std::size_t{1} : std::max<std::size_t>(1,
        NativeExecutionConsumer::bound(*this).host_windows().caller_window_runs);
    if (pos < prefix.count || (pos == prefix.count && tail.size() == limit)) {
        // An earlier open belongs before the resident window.
        prefix.reserve(*this, prefix.count + 1);
        auto* data = prefix.rows.data();
        std::move_backward(data + pos, data + prefix.count, data + prefix.count + 1);
        ++prefix.count;
        data[pos] = row;
        prefix.rows.discard_pages();
        return data[pos];
    }
    if (tail.size() == limit) {
        // A forward append releases the whole window. For an insertion
        // inside it, keep every later open in the resident suffix.
        const auto n = pos - prefix.count;
        prefix.reserve(*this, pos);
        std::copy_n(tail.begin(), n, prefix.rows.data() + prefix.count);
        prefix.count = pos;
        prefix.rows.discard_pages();
        tail.erase(tail.begin(), tail.begin() + n);
    }
    if (tail.size() == tail.capacity()) tail.reserve(std::min(limit, 2 * tail.size() + 1));
    return *tail.insert(tail.begin() + (pos - prefix.count), row);
}

std::uint64_t source::PineStrategyHost::request_chart_caller_for(
        std::int64_t script_open_ms) {
    if (script_open_ms == std::numeric_limits<std::int64_t>::min()) return 0;
    const auto* row = find_chart_caller(script_open_ms);
    return row ? row->caller : 0;
}

std::uint64_t source::PineStrategyHost::input_and_chart(
        int index, std::int64_t input_ms, std::int64_t open, std::int64_t end,
        int interval, bool tick) {
    auto& prefix = request_chart_prefix_;
    auto& tail = request_chart_callers_;
    const BarCallers::Row row{{open, request_next_caller_, interval, index, end},
                              input_ms, index, interval, tick};
    const bool first = tail.empty() && !prefix.count && !request_caller_ids_.bars();
    if (first || (prefix.bars && prefix.bars == request_caller_ids_.bars()
                  && tail.size() == 1 && tail.back().open_ms < open)) {
        if (first) tail.reserve(1);
        if (request_caller_ids_.append_bar(*this, row, first ? nullptr : &tail.back())) {
            if (first) {
                prefix.bars = request_caller_ids_.bars();
                tail.push_back(row.chart);
            } else {
                ++prefix.count;
                tail.back() = row.chart;
            }
            request_next_caller_ += 2;
            return row.chart.caller + 1;
        }
    }
    record_chart_caller(row.key(2), interval, index, end);
    return request_caller_id(row.key(1));
}

std::uint64_t source::PineStrategyHost::request_input_caller(
        const NativeInputContext& context) {
    if (pine_security_states_.empty() && foreign_security_sites_.empty()
        && !runtime_contexts().history_enabled()) return 0;
    return input_and_chart(context.input_index, context.input_interval.open_ms,
                           context.script_interval.open_ms, context.script_interval.last_traded_close_ms,
                           -1, false);
}

std::uint64_t source::PineStrategyHost::request_input_caller(
        const NativeDecisionContext& context) {
    if (pine_security_states_.empty() && foreign_security_sites_.empty()
        && !runtime_contexts().history_enabled()) return 0;
    const auto& at = context.coordinate;
    // A passthrough stream can label the script interval with the trade time.
    // Its interval index stays with the input through all of its revisions.
    return input_and_chart(at.input_interval_index, context.input_interval.open_ms,
                           context.script_interval.open_ms, context.script_interval.last_traded_close_ms,
                           at.interval_index, true);
}

std::uint64_t source::PineStrategyHost::request_body_caller(
        const NativeDecisionContext& context) {
    if (pine_security_states_.empty() && foreign_security_sites_.empty()
        && !runtime_contexts().history_enabled()) return 0;
    const auto& at = context.coordinate;
    auto& row = record_chart_caller({2, context.script_interval.open_ms, at.interval_index,
                                     at.input_interval_index, 0, {}},
                                    at.interval_index, at.input_interval_index,
                                    context.script_interval.last_traded_close_ms);
    if (row.interval_index != at.interval_index) {
        row.interval_index = at.interval_index;
        const auto& bars = request_caller_ids_.bars();
        if (bars && bars->retired && &row == &bars->retired->read)
            bars->retired->revise(*this, row);
    }
    return row.caller;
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
        return {it->body_caller, it->body_open_ms, 0, true, timeframe};
    }
    if (!request_active_chart_caller_) return {};
    const auto binding = [&](const RequestChartCaller& row) -> RequestParentBinding {
        return {row.caller, row.open_ms, row.close_ms, false, &script_tf_};
    };
    if (const auto* row = find_chart_caller(current_bar_.timestamp);
        row && row->caller == request_active_chart_caller_) return binding(*row);
    for (const auto& row : request_chart_callers_)
        if (row.caller == request_active_chart_caller_) return binding(row);
    RequestParentBinding parent;
    request_chart_prefix_.walk([&](const auto* rows, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            if (rows[i].caller != request_active_chart_caller_) continue;
            parent = binding(rows[i]);
            return false;
        }
        return true;
    });
    // An earlier body can be active at a different execution timestamp.
    const auto& bars = request_caller_ids_.bars();
    if (!parent.caller && bars && bars->retired) {
        bars->retired->chart_rows.walk([&](const auto& row) {
            if (row[1] == request_active_chart_caller_) parent = binding(BarCallers::Retired::chart(row));
        });
    }
    return parent;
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
        const int requested_seconds = cursor.requested_ ? cursor.seconds_
            : internal::tf_to_clock_seconds(cursor.timeframe);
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
    request_delivery_stack_.push(*this, frame);
}

void source::PineStrategyHost::pop_request_delivery() noexcept {
    if (!request_delivery_stack_.empty()) request_delivery_stack_.pop_back();
}

void source::PineStrategyHost::reset_request_delivery_state() noexcept {
    request_caller_ids_.clear();
    if (auto& memory = ::pineforge::detail::StoreMemory::current())
        memory->hold(::pineforge::detail::Store::callers, 2 * ::pineforge::detail::StoreMemory::caller_bytes);
    request_caller_ids_.set_limit(NativeExecutionConsumer::bound(*this).host_windows().caller_window_runs);
    request_chart_prefix_ = ChartCallerPrefix{};
    std::vector<RequestChartCaller>().swap(request_chart_callers_);
    request_delivery_stack_.clear();
    request_next_caller_ = 1;
    request_next_runtime_instance_ = 1;
    request_active_caller_ = 0;
    request_active_chart_caller_ = 0;
    for (auto& entry : pine_security_states_) {
        entry.second.last_request_delivery = {};
    }
}

namespace {

// The arguments of request_timeframe_not_multiple, for a registered request and
// for one chosen during the run.
std::string not_multiple_args(const std::string& input_tf, const std::string& requested_tf, int sec_id) {
    std::string args = "{\"input_tf\":";
    internal::canonical_json::append_json_string(args, input_tf);
    args += ",\"requested_tf\":";
    internal::canonical_json::append_json_string(args, requested_tf);
    args += ",\"sec_id\":" + std::to_string(sec_id) + '}';
    return args;
}

// Nobody handed in bars as fine as a request asks for. Its value is na, its
// array is empty, and the run says so once with this code.
constexpr char kRequestBarsNotLoaded[] = "request_bars_not_loaded";

std::string not_loaded_args(const std::string& input_tf, const std::string& requested_tf,
                            const std::string& symbol, int sec_id) {
    std::string args = "{\"hint\":\"hand in bars of the requested timeframe or finer: as the input of the"
                       " run, or beside the chart's bars with strategy_set_aux_security_feed\",\"input_tf\":";
    internal::canonical_json::append_json_string(args, input_tf);
    args += ",\"requested_tf\":";
    internal::canonical_json::append_json_string(args, requested_tf);
    args += ",\"sec_id\":" + std::to_string(sec_id) + ",\"symbol\":";
    internal::canonical_json::append_json_string(args, symbol);
    return args + '}';
}

}  // namespace

std::string source::PineStrategyHost::runtime_security_timeframe(
        const std::string& selected) const {
    return selected.empty() ? calling_timeframe() : selected;
}

bool source::PineStrategyHost::lower_timeframe_fits(const std::string& timeframe) const {
    require_security_timeframe(timeframe, "security_lower_tf");
    return !larger_timeframe(runtime_security_timeframe(timeframe), calling_timeframe());
}

source::PineRuntimeSecurityCursor source::PineStrategyHost::make_runtime_security_cursor(
        const std::string& selected, bool lookahead, bool gaps, bool lower_array,
        bool heikinashi, double count) const {
    if (input_tf_.empty())
        throw coded<std::runtime_error>(
            RunFailureCode::run_options_rejected, {{"option", "input_timeframe"}},
            "request.security cannot infer input timeframe; pass input_tf explicitly");
    require_security_timeframe(selected, lower_array ? "security_lower_tf" : "security");
    const std::string timeframe = runtime_security_timeframe(selected);
    auto requested = native_calendar::parse_timeframe(timeframe);
    if (!requested) {
        const char* api = lower_array ? "request.security_lower_tf" : "request.security";
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_invalid, {{"api", api}},
            std::string(api) + ": invalid timeframe literal '" + timeframe + "'");
    }
    PineRuntimeSecurityCursor cursor;
    cursor.timeframe = timeframe;
    const bool inside = calling_request() != nullptr;  // in a registered request's expression
    cursor.chart_timeframe = calling_timeframe();
    cursor.timezone = syminfo_.timezone;
    cursor.session = syminfo_.session;
    cursor.lookahead_on = lookahead;
    cursor.gaps_on = gaps;
    cursor.lower_array = lower_array;
    cursor.heikinashi = heikinashi;
    const int requested_seconds = internal::tf_to_clock_seconds(timeframe);
    cursor.requested_ = std::move(requested);
    cursor.seconds_ = requested_seconds;
    cursor.period_ = calendar_period_for(timeframe);
    // A calling month has its nominal width, as timeframe.in_seconds gives it.
    const int chart_seconds = tf_to_seconds(cursor.chart_timeframe);
    const bool beside_chart = !inside && reads_feed_beside_chart(timeframe);
    const std::string& rows_tf = inside ? runtime_request_rows(timeframe, lookahead)
        : beside_chart ? security_input_tf_ : input_tf_;
    const int row_seconds = internal::tf_to_clock_seconds(rows_tf);
    cursor.no_loaded_bars = finer_timeframe(timeframe, rows_tf);
    // Inside a registered request an array takes the bars that end in the outer one, also
    // those that last longer. Everywhere else the rows of a chart bar are counted.
    if (lower_array && (larger_timeframe(timeframe, cursor.chart_timeframe)
                        || (!inside && finer_timeframe(cursor.chart_timeframe, timeframe))))
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_unsupported,
            {{"reason", "lower_tf_not_finer_than_script"}, {"script_tf", script_tf_}},
            "request.security_lower_tf: requested timeframe must be finer than the chart timeframe");
    // Rows of the requested timeframe itself need no grouping. Days, weeks and
    // months take rows in minutes by the calendar all the same.
    if (!cursor.no_loaded_bars && !internal::same_timeframe(timeframe, rows_tf)
        && (requested_seconds <= 0 || requested_seconds != row_seconds
            || (!lower_array && internal::joined_by_calendar(timeframe, rows_tf))))
        cursor.aggregator = {timeframe,
                             inside || beside_chart ? rows_tf : runtime_request_rows(timeframe, lookahead),
                             cursor.timezone, cursor.session};
    if (inside && rows_tf != input_tf_) cursor.finer_rows_ = &rows_tf;
    // A row can end behind the calling bar when it lasts longer or, within a day, does not
    // divide it. A request that the rows do not divide either keeps them whole, as that bar does.
    const int width = tf_to_seconds(rows_tf);
    const bool exact = row_seconds > 0 && requested_seconds % row_seconds == 0;
    cursor.rows_outlast_ = inside && width > 0 && chart_seconds > 0
        && (width > chart_seconds || (exact && chart_seconds < kSecPerDay && chart_seconds % width != 0));
    cursor.aggregator.set_week_count(internal::WeekCount::each_year);
    apply_request_calendar(cursor.aggregator);
    install_trading_periods(cursor.aggregator, timeframe);
    // The chart's own bars are those that the script runs on (chart_bars_asked_for).
    const bool chart_bars = is_chart_timeframe(timeframe) && !heikinashi && !lower_array && !foreign_context_;
    cursor.first_bar_ms = first_of_last_bars({*this, -1, timeframe, cursor.aggregator, 0, 0}, chart_bars ? 0 : count);
    cursor.request_selection_enabled = lookahead && !gaps && !lower_array
        && !heikinashi && !cursor.no_loaded_bars;
    // The generated evaluator invokes feed before opening its callback's TLS
    // scope. Bind the real owner for the entire cursor/feed/read lifetime.
    cursor.request_owner_ = const_cast<PineStrategyHost*>(this);
    cursor.request_run_ = adapter_.run_counter_;
    cursor.request_instance = request_next_runtime_instance_++;
    // Generated code builds the cursor inside the context service, which knows the
    // site. It gets the warnings a registered request gets when the run starts.
    const auto site = runtime_contexts().creating_template();
    if (site && (cursor.no_loaded_bars || (!lower_array && !foreign_context_))) {
        // Inside another request the bars aren't the chart's.
        if (!PineRuntimeSecurityScope::current(*this) && !cursor.no_loaded_bars)
            cursor.warned_site_ = static_cast<int>(*site);
        try {
            const int sec_id = static_cast<int>(*site);
            const std::string& finest = inside ? rows_tf : security_input_tf_;
            const auto input = native_calendar::parse_timeframe(finest);
            if (cursor.no_loaded_bars) {
                NativeExecutionConsumer::bound(*this).record_live_run_warning(sec_id, kRequestBarsNotLoaded,
                    not_loaded_args(rows_tf, timeframe, syminfo_.tickerid, sec_id));
            } else if (input && native_calendar::compatibility(*input, *cursor.requested_).pairing
                           == native_calendar::TimeframePairing::IndivisibleFixed) {
                NativeExecutionConsumer::bound(*this).record_live_run_warning(sec_id,
                    "request_timeframe_not_multiple", not_multiple_args(finest, timeframe, sec_id));
            }
        } catch (...) {
            NativeExecutionConsumer::mark_run_warnings_unavailable(*const_cast<PineStrategyHost*>(this));
        }
    }
    return cursor;
}

std::uint64_t source::PineStrategyHost::runtime_security_frontier() const {
    const auto& service = runtime_contexts();
    if (service.active_context().serial) return service.callback_frontier();
    // A lazy seal may calculate the preceding chart bar after the next input
    // was admitted. Its timestamp is not part of that chart bar's frontier.
    auto end = calling_bar_end();
    if (!calling_request()) return service.frontier_before(end);
    // A request inside a registered one reads the rows of that one's bar. With lookahead some
    // of them come later. A chart bar before the forming one does not know the forming one's.
    const auto input = scheduler_.retained_input();
    const auto accepted = service.accepted_frontier();
    if (historical_tail_enabled() && accepted && accepted < input.size()) {
        const auto forming = detail::run_consumer(*this).script_calendar_interval(input.back().timestamp);
        if (forming && input[accepted - 1].timestamp < forming->open_ms) end = std::min(end, forming->open_ms);
    }
    return service.frontier_before(end);
}

void source::PineRuntimeSecurityCursor::feed(
        const RuntimeContextEvent& event, const Delivery& deliver,
        const std::function<void()>& begin_chart) {
    const native_calendar::CalendarUse use(calendar_, session, timezone);
    PineStrategyHost* const owner = request_owner_
        && request_owner_->request_cursor_is_current(*this) ? request_owner_ : nullptr;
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
            internal::AmbientEmaSeedingScope warmup(nullptr, true);
            deliver(bar, complete);
            return;
        }
        PineRequestCallerScope caller_scope(*owner, caller, chart_caller);
        PineRequestDelivery facts;
        facts.caller_valid = parent.caller != 0;
        facts.actual_complete = complete;
        facts.caller = caller;
        facts.requested_slot = requested_index;
        // Timestamps only check that this real completed slot belongs to the
        // active body; identity comes from instance + source parent/body/phase.
        // Catch-up from older bodies and a previous bucket's boundary tail
        // still execute CURRENT/TA/history, but cannot replace SELECTED.
        const bool belongs_to_parent = facts.caller_valid
            && (parent.requested_body
                ? parent.timeframe != nullptr
                    && !pineforge::tf_change(parent.open_ms, bar.timestamp, *parent.timeframe,
                                             timezone, session)
                : bar.timestamp >= parent.open_ms && bar.timestamp < parent.close_ms);
        facts.eligible = owner->request_runtime_selection_allowed(*this, parent)
            && facts.caller_valid
            && facts.actual_complete && facts.requested_slot >= 0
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
                NativeExecutionConsumer::bound(*owner).pump_ambient(), true);
            owner->evaluate_runtime_request(*this, bar, complete, deliver);
        } catch (...) {
            selected_request_available = previous_selected;
            selected_request_delivery = previous_delivery;
            throw;
        }
        last_request_delivery = facts;
    };
    const bool completed_only = lower_array || !lookahead_on;
    const auto longer = [&] {
        return lookahead_on && PineStrategyHost::longer_timeframe(timeframe, chart_timeframe);
    };
    const auto* const calling = owner ? owner->calling_request() : nullptr;
    // A longer bar that opens behind this is left to the next chart bar (last_period_open).
    auto last_opening = std::numeric_limits<std::int64_t>::max();
    const auto publish = [&](Bar bar, bool complete, bool shown = true) {
        if ((!complete && completed_only) || bar.timestamp > last_opening) return;
        // While trades come for a running bar, the one before it can come again with each.
        if (calling && bar.timestamp < slot_open) return;
        slot_new = bar.timestamp != slot_open;
        // The warmup of a live run can have read this period to its end already.
        if (!slot_new && complete && last_request_delivery.actual_complete) return;
        slot_open = bar.timestamp;  // also of a bar before the first one it reads
        if (heikinashi)
            PineStrategyHost::apply_heikin_ashi(bar, complete, ha_seeded, ha_open, ha_close);
        if (bar.timestamp < first_bar_ms || (owner && owner->behind_last_bars(bar.timestamp, first_bar_ms))) return;
        if (slot_new) { ++requested_index; previous_close = latest_close; slot_chart = chart_open; }
        latest_close = bar.close;
        ta::BarContextScope context(requested_index, 0, previous_close);
        deliver_one(bar, complete && shown);
        if (lower_array && shown) ++sub_bar_index;
        // With gaps on only the chart bar that takes a longer period first has its value.
        if (gaps_on && slot_chart != chart_open && longer()) begin();
    };
    if (other_) {
        // Every bar of another symbol's feed is complete. Of an array, those before
        // the chart bar only move the expression's history on.
        if (owner && event.has_row) owner->feed_other_symbol(*this, event.bar.timestamp, begin,
            [&](const Bar& bar, bool shown) { publish(bar, true, shown); });
        return;
    }
    const auto previous_input = prior_input;
    if (!event.has_row && !calling) return;
    // Whether rows at these times lie in different bars of the chart.
    const auto leaves_chart_bar = [&](std::int64_t from, std::int64_t to) {
        if (owner && !parent.requested_body && chart_timeframe == owner->script_tf_) {
            // Each input is a chart bar, or the run cuts them. An input can start a new day or
            // week inside one that holds several days or a holiday's trading and the next day.
            const auto& frame = owner->chart_clock_.frame;
            if (frame && frame->is_calendar()) {
                const auto& run = NativeExecutionConsumer::bound(*owner);
                if (!run.joins_input()) return true;
                const auto before = run.script_calendar_interval(from);
                const auto now = run.script_calendar_interval(to);
                if (before && now) return before->open_ms != now->open_ms;
                return owner->tf_change(from, to, chart_timeframe, timezone, session);
            }
        }
        return pineforge::tf_change(from, to, chart_timeframe, timezone, session);
    };
    // The bar of a registered request calls the ones inside it. It can hold several days,
    // begin inside a row or bring none. The event behind the rows opens it then.
    const bool opens = calling
        ? chart_open < calling->open_ms && (!event.has_row
            || session_covered_instant_ms(event.bar.timestamp, timezone, session) >= calling->open_ms)
        : prior_input == std::numeric_limits<std::int64_t>::min()
            || leaves_chart_bar(prior_input, event.bar.timestamp);
    if (opens) {
        chart_open = event.has_row ? event.bar.timestamp : calling->open_ms;
        if (calling) chart_open = std::max(chart_open, calling->open_ms);
        sub_bar_index = 0;
        begin();
    }
    if (event.has_row) prior_input = event.bar.timestamp;
    if (no_loaded_bars) return;
    if (calling) return owner->feed_inner_request(*this, event, publish);
    const bool beside_chart = owner && owner->reads_feed_beside_chart(timeframe);
    if (owner && !beside_chart && owner->request_input_excluded(timeframe, event.bar.timestamp,
                                                                &aggregator, requested_index >= 0)) return;
    if (beside_chart) {
        // The rows lie by chart bar. An input brings those of every chart bar that opened
        // since the input before it: a chart bar can have no finer input of its own.
        const auto chart = owner->request_chart().rows;
        const auto first = std::upper_bound(chart.begin(), chart.end(), previous_input,
            [](std::int64_t at, const Bar& row) { return at < row.timestamp; });
        for (auto bar = first; bar != chart.end() && bar->timestamp <= event.bar.timestamp; ++bar) {
            if (bar != first) { sub_bar_index = 0; begin(); }
            owner->feed_rows_beside_chart(*this, static_cast<std::uint64_t>(bar - chart.begin()), publish);
        }
        return;
    }
    std::optional<std::int64_t> next;
    bool read_ahead = false;
    if (owner && !parent.requested_body && !owner->foreign_context_) {
        const auto limit = lookahead_on ? owner->last_period_open(timeframe, chart_open) : std::nullopt;
        if (limit) last_opening = *limit;
        read_ahead = owner->feed_historical_request(*this, event, publish);
        // The live bars go on from those of the warmup, so these are put together all the same.
        if (read_ahead && !owner->scheduler_.retains_stream()) return;
        // The chart bar before can have left a bar that was over with it. It comes first.
        if (limit && opens && !read_ahead && aggregator.merged_bars() && !aggregator.has_pending_partial()
            && aggregator.current().timestamp > slot_open) publish(aggregator.current(), true);
        // Like the other requests, this one knows the next input that the run holds.
        const auto held = owner->scheduler_.retained_input();
        if (held.size() > 1 && event.index < held.size() - 1
            && held[event.index].timestamp == event.bar.timestamp)
            next = held[event.index + 1].timestamp;
        // A live run keeps only the rows of its warmup. An array of the chart's own timeframe
        // needs none of them there: it takes the chart bar itself as soon as that is over.
        // Earlier chart bars caught up by this call still build their own prices below.
        const auto* const chart = owner->scheduler_.current_script_bar();
        if (lower_array && owner->scheduler_.retains_stream() && owner->native_aggregates_input_bars()
            && owner->is_chart_timeframe(timeframe) && chart && chart->timestamp <= event.bar.timestamp) {
            const auto known = owner->chart_bar_known_until(chart->timestamp);
            if (known && known >= owner->chart_bar_end(chart->timestamp)) publish(*chart, true);
            return;
        }
    }

    const auto* dates = owner ? owner->trading_dates() : nullptr;
    const auto aggregate = [&] {
        if (!dates || dates->empty()) {
            if (owner && period_ == CalendarPeriod::DAY && internal::tf_is_shorter_than_day(chart_timeframe)) {
                const auto days = owner->scoped_trading_days();
                if (!days.holds_chart_open(chart_open, timezone, session))
                    return AggregatedBar{aggregator.current(), false, 0};
                // One day ends as for the other requests, which know the next input too. A row
                // behind the close in the same chart bar, such as a print at that close, comes
                // only with the next chart bar. It doesn't keep the day open until then.
                const auto confirmation = aggregator.native_period_confirmation(
                    timeframe, owner->input_tf_, completed_only);
                if (next && confirmation.confirm
                    && (days.holds_chart_open(*next, timezone, session)
                        || pineforge::tf_change(event.bar.timestamp, *next, chart_timeframe,
                                                timezone, session)))
                    return owner->aggregate_request_input(aggregator, event.bar, owner->input_tf_, timeframe,
                        next, std::nullopt, true, owner->symbol_calendar_, timezone, session);
                return aggregator.feed(event.bar, std::nullopt, std::nullopt, confirmation);
            }
            // A requested week or month is dated by the day on which it opens.
            NativeCloseConfirmation confirmation{completed_only && aggregator.supports_fixed_completion()};
            confirmation.dated_by_first_bar = false;
            // Only with the texts does the aggregator count several months.
            if (owner && period_ == CalendarPeriod::MONTH && tf_multiplier(timeframe) > 1)
                return aggregator.feed(event.bar, std::nullopt, std::nullopt, owner->input_tf_, timeframe,
                                       confirmation);
            return aggregator.feed(event.bar, std::nullopt, std::nullopt, confirmation);
        }
        const auto trading_days = owner->scoped_trading_days();
        return owner->aggregate_request_input(aggregator, event.bar, owner->input_tf_, timeframe,
            next, std::nullopt, completed_only, *dates, timezone, session);
    }();
    // What was read ahead has been counted there.
    if (!read_ahead && owner && warned_site_ >= 0 && completed_only
        && (aggregate.earlier_completion || aggregate.is_complete)) {
        const auto trading_days = owner->scoped_trading_days();
        NativeExecutionConsumer::bound(*owner).note_late_end(*owner, warned_site_, timeframe, aggregator,
                                                             aggregate, event.bar.timestamp, previous_input);
    }
    if (read_ahead || (!aggregate.sub_bar_count && period_ == CalendarPeriod::DAY)) return;
    const auto deliver_group = [&](const Bar& bar, bool complete, int count) {
        if (owner && lower_array && complete && !parent.requested_body && !owner->foreign_context_
            && aggregator.calendar_period() != CalendarPeriod::NONE && aggregator.input_seconds() < kSecPerDay) {
            const auto inputs = owner->scheduler_.retained_input();
            if (event.index < inputs.size() && inputs[event.index].timestamp == event.bar.timestamp) {
                // A boundary input can complete the preceding period too.
                const auto end = event.index + (bar.timestamp == aggregator.current().timestamp);
                if (count > 1 && static_cast<std::size_t>(count) <= end
                    && owner->missing_lower_tf_input(aggregator, timeframe, owner->input_tf_,
                        inputs.data() + end - count, inputs.data() + end)) return;
            }
        }
        publish(bar, complete);
    };
    if (aggregate.earlier_completion)
        deliver_group(aggregate.earlier_completion->bar, true, aggregate.earlier_completion->sub_bar_count);
    deliver_group(aggregate.bar, aggregate.is_complete, aggregate.sub_bar_count);
    // An input can end a longer period only by opening the next one, which it shows too.
    if (aggregate.is_complete && aggregator.is_active()
        && aggregate.bar.timestamp != aggregator.current().timestamp && longer())
        publish(aggregator.current(), false);
    // The last rows of a chart bar can be missing. A requested bar that is over by the chart
    // bar's end ends with this row then (PineStrategyHost::request_ends_without_row).
    if (next && completed_only && !lower_array && aggregator.has_pending_bucket()
        && *next - aggregator.input_seconds() * 1000 > event.bar.timestamp
        && leaves_chart_bar(event.bar.timestamp, *next)) {
        const auto trading_days = owner->scoped_trading_days();
        const auto close = owner->chart_bar_close_ms(event.bar.timestamp);
        if (!is_na(close) && !aggregator.close_ahead(event.bar.timestamp, close))
            publish(aggregator.complete_pending_bucket().bar, true);
    }
}

namespace {
// Count whole seconds from the first millisecond. The product of two int
// values fits here, even when the distance in milliseconds would not.
int64_t projected_bar_time(int64_t base, int count, int seconds, bool exclusive = false) {
    constexpr auto first = std::numeric_limits<int64_t>::min();
    constexpr auto span = std::numeric_limits<uint64_t>::max();
    const auto elapsed = static_cast<uint64_t>(base) - static_cast<uint64_t>(first);
    const auto shift = static_cast<int64_t>(count) * seconds;
    const auto whole = static_cast<int64_t>(elapsed / 1000) + shift;
    if (static_cast<uint64_t>(whole) > (span - elapsed % 1000 - exclusive) / 1000)
        return calendar_day_open_local_ms(first, "UTC");
    // The endpoints fit, so the midpoint and each half of the trip fit too.
    const auto half = shift * 500;
    return base + half + half + exclusive;
}
} // namespace

// A known chart bar supplies its actual time. Project missing chart bars
// from the last known one, or from the first input when aggregating.
void source::PineStrategyHost::apply_realtime_tail_horizon(const Bar* bars, int n,
                                                  bool script_bar_geometry) {
    if (!realtime_tail_ || realtime_tail_horizon_bars_ <= 0 || n <= 0 || bars == nullptr) return;
    const int horizon = realtime_tail_horizon_bars_;
    last_bar_index_ = horizon - 1;
    if (script_bar_geometry && horizon <= n) {
        last_bar_time_ = bars[horizon - 1].timestamp;
        return;
    }
    const int anchor = script_bar_geometry ? n : 1;
    const auto start = bars[anchor - 1].timestamp;
    const int missing = horizon - anchor;
    // Skip whole runs of equal steps only on an uninterrupted UTC grid.
    // Intraday slots restart at the day boundary, even on a 24-hour chart.
    const bool uniform = script_tf_seconds_ > 0 && !lists_trading_days()
        && syminfo_.timezone == "UTC" && continuous_symbol_session(syminfo_.session)
        && (calendar_period_for(script_tf_) != CalendarPeriod::NONE
            || kSecPerDay % script_tf_seconds_ == 0);
    if (script_tf_.empty() || uniform) {
        last_bar_time_ = projected_bar_time(start, missing, script_tf_seconds_);
        return;
    }
    // Use the same future chart opens as time("", bars_back = -missing).
    const auto trading_days = scoped_trading_days();
    last_bar_time_ = pine_time_offset(start, -missing, "", "", "", 0, false);
}

void source::PineStrategyHost::scheduler_configure_security_evaluators() {
    // Generated registration walks the host's directory directly. Return
    // the feeds to the run before it judges the registered subscriptions.
    const auto exchange_feeds = [this] {
        auto& feeds = const_cast<NativeRunSpec&>(*native_state().spec).instrument_feeds;
        symbol_feeds_.swap(feeds);
        symbol_feeds_lent_ = !feeds.empty();
    };
    exchange_feeds();
    try {
        configure_security_evaluators();
    } catch (...) {
        exchange_feeds();
        throw;
    }
    exchange_feeds();
    prune_pine_security_states();
    pine_security_states_.prepare();
    foreign_security_sites_.prepare();
}

bool source::PineStrategyHost::scheduler_uses_aux_security_feed() const noexcept {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    return aux_security_feed_enabled();
#else
    return false;
#endif
}

namespace {

// N of an N-day timeframe ("2D", "8D"), 0 for any other. Most leave by their text.
int multi_day_count(const std::string& tf) {
    if (tf.size() < 2 || tf.back() != 'D' || tf == "1D") return 0;
    const auto parsed = native_calendar::parse_timeframe(tf);
    return parsed ? parsed->count() : 0;
}

template <typename SecurityStates, typename Sites>
void capture_run_warnings(
        BacktestEngine& host, const std::string& symbol, const std::string& input_tf,
        const SecurityStates& states, const Sites& pine_states, bool live, bool history_ticks,
        QtyType default_qty_type) noexcept {
    try {
        auto& consumer = NativeExecutionConsumer::bound(host);
        // The run's grid includes a declared step of one. The book's fallback
        // unit is not a declaration. Site -1 sorts before every request.
        const auto* spec = consumer.state_spec();
        if (spec && !spec->quantity_grid) {
            if (default_qty_type == QtyType::PERCENT_OF_EQUITY)
                consumer.record_run_warning(-1, "quantity_step_missing",
                                            R"({"default_qty_type":"percent_of_equity"})");
            else if (default_qty_type == QtyType::CASH)
                consumer.record_run_warning(-1, "quantity_step_missing", R"({"default_qty_type":"cash"})");
        }
        const auto input = native_calendar::parse_timeframe(input_tf);
        if (!input) return consumer.finish_run_warnings();
        // Both switches work on history only.
        const auto declares = live ? ::pineforge::detail::strategy_module_symbol(
            host, "strategy_declares_bar_magnifier", PF_LINKED(strategy_declares_bar_magnifier)) : nullptr;
        if (declares && declares() == 1) consumer.record_run_warning(-1, "bar_magnifier_not_live", "{}");
        if (live && history_ticks) consumer.record_run_warning(-1, "PF-W1554", "{}");
        for (const auto& state : states) {
            if (state.tf.empty()) continue;
            const auto pine = pine_states.find(state.sec_id);
            if (pine != pine_states.end() && pine->second.no_loaded_bars) {
                consumer.record_run_warning(state.sec_id, kRequestBarsNotLoaded,
                                            not_loaded_args(input_tf, state.tf, symbol, state.sec_id));
                continue;
            }
            if (pine != pine_states.end()
                && (pine->second.lower_tf_array_requested || pine->second.lower_tf_requested
                    || pine->second.finer_feed_served)) {
                continue;
            }
            const auto requested = native_calendar::parse_timeframe(state.tf);
            if (!requested
                || native_calendar::compatibility(*input, *requested).pairing
                    != native_calendar::TimeframePairing::IndivisibleFixed) {
                continue;
            }
            consumer.record_run_warning(state.sec_id, "request_timeframe_not_multiple",
                                        not_multiple_args(input_tf, state.tf, state.sec_id));
        }
        consumer.finish_run_warnings();
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(host);
    }
}

// Several days are counted by the hours here, so a weekday counts without a bar, too. The run
// says so once: the bars alone don't show whether the market was closed.
void warn_of_counted_weekdays(const BacktestEngine& host, const std::string& timeframe,
                              const source::WeekdaysWithoutBars& without) noexcept {
    try {
        const auto day = native_calendar::native_civil_date(without.first);
        char first[48];
        std::snprintf(first, sizeof first, "%04lld-%02d-%02d", static_cast<long long>(day.year),
                      day.month, day.day);
        std::string args = "{\"days\":" + std::to_string(without.count) + ",\"first_day\":\"" + first
            + "\",\"hint\":\"if the market was closed on it, name it in session_holidays\",\"requested_tf\":";
        internal::canonical_json::append_json_string(args, timeframe);
        NativeExecutionConsumer::bound(host).record_live_run_warning(
            -1, "weekday_without_bars_counted", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

}  // namespace

std::shared_ptr<TimeframeAggregator::PeriodSource> source::PineStrategyHost::counted_date_source(
        MultiDayFeeds& feeds, const std::string& timeframe) const {
    feeds.exchange_calendar = feeds.exchange_calendar
        && held_dates_count(feeds, syminfo_, foreign_context_ ? foreign_context_->tf : input_tf_);
    if (scheduler_.retains_stream() && !foreign_context_ && !feeds.scheduled_from) {
        if (auto* run = detail::timeframe_change_state(*this)) feeds.live = &run->live_days;
    }
    const auto trading_days = scoped_trading_days();
    WeekdaysWithoutBars without;
    auto fallback = feeds.by_hours ? feeds.by_hours : make_multi_day_period_source(feeds, {}, &without);
    // A list of all trading days counts by itself, and so do the days of another symbol.
    if (without.count && feeds.days > 1 && symbol_calendar_.empty() && !foreign_context_
        && !scheduler_.retains_stream()) warn_of_counted_weekdays(*this, timeframe, without);
    const auto tf = native_calendar::parse_timeframe(timeframe);
    if (!fallback || !tf) return fallback;
    using Source = TimeframeAggregator::PeriodSource;
    struct Market {
        const PineStrategyHost& host;
        auto scope() const { return host.scoped_trading_days(); }
        const SymInfo& symbol() const { return host.syminfo_; }
        const SessionDates& trading_days() const { return host.symbol_calendar(); }
        const native_calendar::SessionCalendar* hours() const {
            const auto& hours = host.calendar_hours();
            return hours ? &*hours : nullptr;
        }
        int64_t last_bar() const {
            const auto bars = host.calendar_input();
            return bars.empty() ? std::numeric_limits<int64_t>::max() : bars.back().timestamp;
        }
    };
    std::shared_ptr<Source> dates = multi_day_detail::make_owned<CountedDates<Market>>(
        Market{*this}, *tf, std::move(fallback));
    const auto* run = detail::run_spec(*this);
    if (!run || foreign_context_ || feeds.scheduled_from || chart_bars_.empty()
        || !internal::same_timeframe(timeframe, run->script_tf)) return dates;
    // Each of the chart's own bars opens a period, whatever the count says: the
    // input need not have a price on every trading date. The last period goes
    // on to the end of the data. The count tells what comes before the first.
    class ChartBars final : public Source {
    public:
        ChartBars(const OwnedAllocator<ChartBars>& allocation, const ::pineforge::detail::AuxBars& bars,
                  std::shared_ptr<Source> counted, int64_t last_time)
            : allocation_(allocation), bars_(bars), dates_(std::move(counted)) {
            int64_t open = 0;
            (void)dates_->period_bounds(last_time, open, end_);
        }
        bool stamp_at(int64_t ms, int64_t& stamp, bool& last) override {
            const auto after = bars_.lower_bound_time(ms + 1);
            if (after == 0) return dates_->stamp_at(ms, stamp, last);
            stamp = bars_.timestamp(after - 1);
            last = false;
            return true;
        }
        bool period_bounds(int64_t ms, int64_t& open, int64_t& next) override {
            const auto after = bars_.lower_bound_time(ms + 1);
            if (after == 0) {
                if (!dates_->period_bounds(ms, open, next)) return false;
                next = std::min(next, bars_.timestamp(0));
                return true;
            }
            open = bars_.timestamp(after - 1);
            next = after < bars_.size() ? bars_.timestamp(after) : end_;
            return ms < next;
        }
        int64_t last_stamp() const override { return bars_.timestamp(bars_.size() - 1); }
        std::size_t stamps_held() const override { return dates_->stamps_held(); }
        void observe_owned_storage(OwnedStorage& out) const override {
            if (!out.visit(*this)) return;
            allocation_.observe_owned_storage(out);
            if (!allocation_.contains(this, sizeof(*this)))
                out.incomplete(OwnedStorageUnsupported::allocator);
            pineforge::observe_owned_storage(out, *dates_); // the host owns the bars
        }
    private:
        OwnedAllocator<ChartBars> allocation_;
        ::pineforge::detail::AuxBars bars_;
        std::shared_ptr<Source> dates_;
        int64_t end_ = 0;
    };
    int64_t last_time = chart_bars_.timestamp(chart_bars_.size() - 1);
    if (feeds.n_chart > 0) last_time = std::max(last_time, feeds.chart[feeds.n_chart - 1].timestamp);
    return multi_day_detail::make_owned<ChartBars>(chart_bars_, std::move(dates), last_time);
}

// Both registered sites and runtime cursors borrow the same trading dates.
// The count starts on the first trading date of each year.
void source::PineStrategyHost::install_trading_periods(
        TimeframeAggregator& aggregator, const std::string& timeframe) const {
    const int days = multi_day_count(timeframe);
    if (!days || aggregator.calendar_period() != CalendarPeriod::DAY
        || aggregator.has_native_periods() || foreign_context_) return;
    const auto chart = request_chart();
    MultiDayFeeds feeds;
    feeds.days = days;
    feeds.chart = chart.rows.data();
    feeds.n_chart = static_cast<int>(chart.rows.size());
    feeds.daily_chart = internal::native_feed_period(chart.timeframe) == internal::daily_feed_period;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    feeds.aux = aux_security_bars_;
    feeds.n_aux = aux_security_bars_.size();
#endif
    feeds.tz = syminfo_.timezone;
    feeds.session = syminfo_.session;
    feeds.exchange_calendar = !hours_end_requests();
    if (auto partition = counted_date_source(feeds, timeframe))
        aggregator.set_native_period_source(std::move(partition));
}

void source::PineStrategyHost::set_request_data_start(std::int64_t origin) {
    // History starts at midnight or, for a partial first day, the first instant.
    constexpr auto first = std::numeric_limits<std::int64_t>::min();
    constexpr std::int64_t day = 86'400'000;
    security_data_start_ms_ = origin < first / day * day ? first : calendar_day_open_local_ms(origin, "UTC");
}

void source::PineStrategyHost::scheduler_prepare_security_sequence(
        PineScheduler::InputView bars) {
    security_input_tf_ = input_tf_;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) security_input_tf_ = aux_security_input_tf_;
#endif
    validate_security_timeframes(security_input_tf_);
    capture_run_warnings(*this, syminfo_.tickerid, security_input_tf_, security_eval_states_,
                         pine_security_states_, scheduler_.retains_stream(),
                         config_.calc_on_every_history_tick, static_cast<QtyType>(config_.default_qty_type));
    // An explicit request origin overrides the one set from the full feed.
    std::optional<int64_t> start;
    const double stated = get_syminfo_metadata("security_range_start_ms");
    if (stated >= -0x1p63 && stated < 0x1p63) start = std::llround(stated);
    if (!start && security_range_start_ms_ > 0) start = security_range_start_ms_;
    pf_selected_window_config_v1 window{};
    const bool chosen = start || NativeExecutionConsumer::selected_window_admitted(*this, &window);
    // The chart can begin before its first finer input.
    if (!start && cuts_requests_by_chart_bars() && !chart_bars_.empty()
        && chart_bars_.timestamp(0) < security_data_start_ms_) start = chart_bars_.timestamp(0);
    if (start) set_request_data_start(*start);
    // The installed calendar, if any, goes to the kernel on every run: it dates
    // the trading day of a "D" feed's final stamp, whatever the session (#1533).
    daily_stamp_calendar_ = symbol_calendar_;
    if (!bars.empty() && !symbol_calendar_.empty()
        && calendar_period_for(input_tf_) == CalendarPeriod::NONE
        && session_grid_policy::night_leg_first(syminfo_.session, syminfo_.timezone,
                                                bars.front().timestamp)
        && !has_native_daily_feed()) {
        internal::build_calendar_day_partition(
            chart_day_partition_, syminfo_.timezone, syminfo_.session, symbol_calendar_,
            cache_policy_for_run().feed_calendar_pages.capacity_bytes, report_scratch_directory());
    } else {
        prepare_chart_day_partition(
            bars.empty() ? nullptr : bars.data(), static_cast<int>(bars.size()));
    }
    const auto trading_days = scoped_trading_days();
    // The data begin where the period of the first chart bar opens, which can be days before
    // its first row. A week or a month can carry a later day, the first one that traded. A bar
    // of several counted days that began before the rows is no chart bar: there they begin with
    // the first row. An opening before the earliest time that a bar can have leaves them at the
    // bar itself.
    if (!chosen && !bars.empty()) {
        const auto row = bars.front().timestamp;
        const bool counted = chart_clock_.frame && chart_clock_.frame->count() > 1
            && detail::run_consumer(*this).script_period_interval(row);
        const auto& timeframe = counted ? input_tf_ : script_tf_;
        try {
            set_request_data_start(std::min(
                security_data_start_ms_, requested_open_ms(timeframe, start.value_or(row), nullptr)));
        } catch (const std::system_error& error) {
            if (error.code() != std::errc::value_too_large) throw;
        }
    }
    if (declare_security_sites_to_kernel()) {
        // The kernel registers the declared sites after this callback returns
        // and prepares their feeds itself (begin_timeframe_subscriptions).
        // The chart's day partition is the chart's, not a site's, and stays.
        clear_historical_security_lookahead_projections();
        begin_requests_at_last_bars();
        return;
    }
    init_security_eval_states_for_run(security_input_tf_);
    reset_request_delivery_state();
    const auto chart = request_chart();
    const Bar* const rows = chart.rows.empty() ? nullptr : chart.rows.data();
    const int count = static_cast<int>(chart.rows.size());
    prepare_native_security_feeds(rows, count, security_data_start_ms_);
    for (auto& state : security_eval_states_)
        install_trading_periods(state.aggregator, state.tf);
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) prepare_aux_security_feed_ranges(rows, count, script_tf_);
#endif
    prepare_historical_security_lookahead_projections();
    begin_requests_at_last_bars();
}

bool source::PineStrategyHost::security_sites_kernel_routed() const noexcept {
    // Only same-symbol sites are ever declared to the kernel, all of them or none.
    const NativeRunSpec* spec = detail::run_spec(*this);
    return spec != nullptr && !spec->subscriptions.empty();
}

bool source::PineStrategyHost::declare_security_sites_to_kernel() {
    // A site of another symbol stays with this host, which merges its rows.
    prepare_foreign_security_sites();
    std::vector<NativeTimeframeSubscription> declared;
    if (!same_symbol_sites_routable(declared)
        || !declare_timeframe_subscriptions(std::move(declared))) return false;
    // The kernel registers the routed sites, sec_id by index, after this
    // callback returns; the per-site table keeps their Pine semantics.
    security_eval_states_.clear();
    return true;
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
    // auxiliary slice is fed per chart bar. The request window and
    // historical lookahead projections can skip or reshape inputs.
    // A run with no eligible site has no projection (lookahead_on sites are
    // also kept on the adapter by the per-site check below). On the chart's
    // last bars alone a request of its own bars leaves out the earlier inputs.
    if (stream_warmup_mode_ || scheduler_.bar_magnifier_enabled()
        || scheduler_.before_last_bars()) return false;
    if (historical_security_lookahead_projection_active_) return false;
    // A run with a chart day partition keeps its sites on this host's own
    // drive: the partition is in force while a site of the chart's own symbol
    // runs (dispatch_pine_request), and the kernel's step opens no such scope.
    if (!chart_day_partition_.empty()) return false;
    // So does a run with requests known only during it: one of them can stand in
    // a site's expression and then belongs to that site (dispatch_requested_slot).
    if (runtime_contexts().history_enabled()) return false;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) return false;
#endif
    if (input_tf_.empty() || native_aggregates_input_bars() || security_input_tf_ != input_tf_)
        return false;
    const auto view = native_state();
    if (view.spec == nullptr || view.spec->timeframe_undetected
        || view.spec->input_tf != input_tf_) {
        return false;
    }
    const auto inputs = scheduler_.retained_input();
    if (!inputs.empty() && outside_request_data(inputs.back().timestamp)) return false;
    for (const auto& feed : native_security_feeds_)
        if (!feed.bars.empty() && outside_request_data(feed.bars.front().timestamp)) return false;
    std::vector<NativeTimeframeSubscription> declared;
    declared.reserve(security_eval_states_.size());
    for (std::size_t i = 0; i < security_eval_states_.size(); ++i) {
        const SecurityEvalState& state = security_eval_states_[i];
        // The kernel registers sec_id = index, which is what generated code
        // dispatches on.
        if (state.sec_id != static_cast<int>(i) || state.tf.empty()) return false;
        const PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        // Site rules inside the step: the lookahead_on peeks and merge latch,
        // ticker.heikinashi, the lower-timeframe path, the completions at the
        // chart bar's end, a request without a loaded bar, the start at the
        // last bars that calc_bars_count asks for.
        if (pine.lookahead_on || pine.heikinashi || pine.lower_tf_requested || pine.bar_limit > 0
            || pine.no_loaded_bars || pine.lower_tf_use_input
            || pine.lower_tf_array_requested
            || pine.calling_close_completes_partial || pine.calling_open_latches_first
            // The kernel's own request passes on a chart bar that covers more than half of it.
            || (finer_timeframe(input_tf_, state.tf) && tf_ratio(input_tf_, state.tf) == 1)
            // A bar that opens in a break can need the rows behind the break.
            || (!straddles_chart_bars(state.tf) && reads_request_periods(state.tf, false))) return false;
        if (multi_day_count(state.tf) != 0) return false;
        // The kernel's own requests do not begin their count of weeks or months anew in each year.
        if (!internal::counts_agree(state.tf)) return false;
        if (!inputs.empty()) {
            // The aggregator still belongs to the previous run. The kernel
            // substitutes prices but cannot deliver earlier requested periods.
            const auto open = requested_open_ms(state.tf, inputs.front().timestamp, nullptr);
            if (outside_request_data(open)) return false;
            for (const auto& feed : native_security_feeds_)
                if (!feed.bars.empty() && feed.bars.front().timestamp < open
                    && internal::native_feed_period(feed.tf) == internal::native_feed_period(state.tf))
                    return false;
        }
        NativeTimeframeSubscription subscription;
        subscription.tf = state.tf;
        subscription.gaps = pine.gaps_on;
        declared.push_back(std::move(subscription));
    }
    out = std::move(declared);
    return true;
}

bool source::PineStrategyHost::scheduler_feed_security_input(
        const Bar& bar, std::int64_t chart_open_ms, bool begins_chart_bar,
        std::optional<std::int64_t> next_input_ms, bool calling_bar_complete,
        bool defer_boundary_input) {
    // The requests read a live bar before the script does: note first which day it opens.
    if (auto* openings = scheduler_.retains_stream() ? early_openings() : nullptr)
        internal::TradingCalendarScope::note_early_opening(bar.timestamp, syminfo_, *openings);
    // Only an actual input can extend the default week. Register it before
    // the first request, even if only the chart's time() will read the date.
    if (stream_is_realtime() && session_flag_calendar_) {
        const auto& calendar = *session_flag_calendar_;
        if (calendar.dated() || (!calendar.declared_days() && !calendar.all_day())) {
            const auto trading_days = scoped_trading_days(true);
            NativeDayPartitionScope nominal(nullptr);
            auto* run = detail::timeframe_change_state(*this);
            multi_day_detail::HeldDay day;
            const bool daily = internal::native_feed_period(input_tf_) == internal::daily_feed_period;
            if (run && run->live_reader.read(bar.timestamp, daily, calendar, syminfo_.timezone,
                                              syminfo_.session, day)
                && run->live_days.add(calendar, day)) {
                // A cached interval can contain the new opening. Drop the
                // predictions, leaving already delivered bars alone.
                run->answers = {};
            }
        }
    }
    // Publish the old caller's slice before staging any input for the next.
    if (defer_boundary_input && !security_eval_states_.empty()) return true;
    // A live bar knows only the period so far, also of one that the warmup read to its end.
    if (historical_security_lookahead_projection_active_ && scheduler_.retains_stream() && !stream_warmup_mode_)
        clear_historical_security_lookahead_projections();
    // Nearly every bar only joins the bucket of a request, or is only counted. The last
    // whole step said how far that goes, and it stands as long as the calendar can't
    // answer otherwise. One look at that serves all the requests, so what they have
    // settled rests on one mark.
    const auto rests_on = [&](const internal::CalendarMark& calendar) {
        if (calendar.generation && calendar == slice_calendar_) return;
        slice_calendar_ = calendar;
        for (auto& request : request_inputs_) request.stepped = false;
    };
    bool looked = false;  // a request's expression can change what the calendar reads
    for (auto& state : security_eval_states_) {
        const auto* const pine = begins_chart_bar ? &pine_security_state(state.sec_id) : nullptr;
        if (pine) begin_request_chart_bar(state, bar.timestamp);
        if (pine && (pine->calling_open_latches_first || pine->calling_close_completes_partial)) {
            // The chart's own bar can be stamped before its session opens.
            chart_open_ms = detail::run_consumer(*this).chart_open_for(chart_open_ms);
            // A chart bar of several days is dated by the first of them that traded.
            if (calendar_period_for(script_tf_) != CalendarPeriod::NONE && script_tf_seconds_ != kSecPerDay)
                chart_open_ms = std::max(chart_open_ms, session_period_open_ms(
                    bar.timestamp, syminfo_.timezone, syminfo_.session, CalendarPeriod::DAY));
            // A live chart bar can take more rows after the script has read it.
            release_held_request_rows(state);
            begin_request_slice(state, state.aggregator.bucket_open_ms(bar.timestamp), chart_open_ms);
            looked = false;
        }
        auto& request = request_inputs(state);
        if (request.stepped && bar.timestamp < request.settled_until()) {
            if (!std::exchange(looked, true)) {
                const auto trading_days = scoped_trading_days();
                const detail::RequestedDayPartitionScope chart_days(
                    NativeExecutionConsumer::bound(*this).pump_ambient(), chart_day_partition_,
                    chart_dates_requests(trading_days, bar.timestamp));
                rests_on(internal::TradingCalendarScope::mark(symbol_calendar_));
            }
            if (request.stepped
                && feed_settled_input(state, request, bar, calling_bar_complete, next_input_ms)) continue;
        }
        feed_request_row(state, bar, calling_bar_complete, next_input_ms);
        looked = false;
        if (!request.stepped) continue;
        rests_on(request.periods.mark);
        request.stepped = true;
    }
    return false;
}

void source::PineStrategyHost::scheduler_feed_chart_security(
        int chart_index, bool evaluates_chart, bool last_row_missing) {
    // Only a chart bar that the run joins from finer rows can lack one.
    last_row_missing = last_row_missing && !scheduler_uses_aux_security_feed()
        && NativeExecutionConsumer::bound(*this).joins_input();
    // A requested bar can be over by the chart bar's end without the input that
    // would have ended it.
    const auto ended = [&](const SecurityEvalState& state) {
        const bool finer = pine_security_state(state.sec_id).calling_close_completes_partial;
        if (!finer && !last_row_missing) return false;
        auto chart_open = scheduler_.current_script_bar()->timestamp;
        if (finer && request_bar_ended(state.aggregator, state.tf, chart_open)) return true;
        if (!last_row_missing) return false;
        // Beside the exchange's daily bars a joined day has the stamp of one, and that can lie at
        // the close of the day before. It names its own day all the same.
        if (has_native_daily_feed() && calendar_period_for(script_tf_) != CalendarPeriod::NONE)
            chart_open = internal::official_bar_day_ms(chart_open, syminfo_.timezone, syminfo_.session, nullptr, 0,
                                                       report_scratch_directory());
        return request_ends_without_row(state, chart_open);
    };
    if (!scheduler_uses_aux_security_feed()
        && std::none_of(security_eval_states_.begin(), security_eval_states_.end(),
            [&](const SecurityEvalState& state) {
                return pine_security_state(state.sec_id).lower_tf_use_input || ended(state);
            })) return;
    // Rebase the opening checkpoint once so every calculation of this
    // chart bar sees the same requested values, starting with the first.
    const bool checkpoint = evaluates_chart &&
        (config_.calc_on_order_fills || config_.calc_on_every_history_tick);
    if (checkpoint) restore_script_state();
    publish_native_intrabar_requests(*scheduler_.current_script_bar());
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) feed_aux_security_feeds_for_chart_bar(chart_index);
#else
    (void)chart_index;
#endif
    for (auto& state : security_eval_states_) {
        if (!ended(state)) continue;
        state.aggregator.complete_pending_bucket();
        finish_pending_request_bar(state, true);
    }
    if (!scheduler_uses_aux_security_feed()) publish_lower_tf_arrays();
    if (checkpoint) snapshot_script_state();
}

void source::PineStrategyHost::scheduler_release_held_requests(bool body_has_run) {
    for (auto& state : security_eval_states_) {
        // The rows held back can open a bar that only the next chart bar reads.
        if (body_has_run && shows_bar_once(state)) {
            auto& pine = pine_security_state(state.sec_id);
            pine.slot_before_chart = pine.last_request_delivery.requested_slot;
        }
        release_held_request_rows(state, body_has_run);
    }
}

void source::PineStrategyHost::scheduler_finish_security_sequence() {
    clear_historical_security_lookahead_projections();
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    release_aux_security_feed_ranges();
#endif
}

bool source::PineStrategyHost::report_terminal_quote_eligible() const {
    if (!last_equity_point() || range_end_trades_.empty() || !native_bound()) return false;
    const auto state = as_native_consumer(execution_consumer()).view();
    const auto last_time = last_equity_point()->time_ms;
    // A month has no fixed length, so only the last mark's own time fits there.
    const auto interval = static_cast<std::int64_t>(script_tf_seconds_) * 1000;
    const bool fits = report_quote_time_ms_ == last_time
        || (interval > 0 && report_quote_time_ms_ - interval == last_time);
    return state.spec && state.spec->report_policy == NativeReportPolicy::KernelRecordedAtHostMarks
        && state.kind == NativeLifecycleKind::Completed && fits
        && std::isfinite(report_quote_close_)
        && range_end_trades_.size() == pyramid_entries_.size();
}

bool source::PineStrategyHost::report_terminal_quote_applied(const ReportC& report) const {
    if (!report_terminal_quote_eligible() || report.equity_curve_len == 0
        || report.equity_curve[report.equity_curve_len - 1].time_ms != report_quote_time_ms_) return false;
    const double quote = pineforge::report::number(round_to_mintick(report_quote_close_));
    std::size_t rows = 0;
    for (int index = 0; index < report.trades_len; ++index) {
        const auto& row = report.trades[index];
        if (!row.open_at_end) continue;
        if (row.exit_time != report_quote_time_ms_ || !internal::same_quote(row.exit_price, quote))
            return false;
        ++rows;
    }
    return rows == pyramid_entries_.size();
}

void source::PineStrategyHost::present_report(ReportC* out) const {
    // The chart begins at the first open admitted by series_origin_ms.
    // Keep the physical indices in the ledger and the full curve on its
    // original clock; only the displayed trade coordinates start at zero.
    const auto prefix = scheduler_.chart_prefix_bars();
    if (prefix) {
        for (int i = 0; i < out->trades_len; ++i) {
            out->trades[i].entry_bar_index -= prefix;
            out->trades[i].exit_bar_index -= prefix;
        }
    }
    if (out->equity_curve_len == 0 || !native_bound()) return;
    const auto state = as_native_consumer(execution_consumer()).view();
    if (!state.spec
        || state.spec->report_policy != NativeReportPolicy::KernelRecordedAtHostMarks) return;
    auto& last = out->equity_curve[out->equity_curve_len - 1];
    if (stream_phase_ == StreamPhase::REALTIME || state.completion == NativeCompletion::StreamEnded) {
        // Presentation borrows a copy. A later stream input still needs
        // the original point, including a mark taken before a closing fill.
        if (!range_end_trades_.empty())
            mark_range_end_equity(last, report::EquityBasis::range_end);
        else if (position_side_ == PositionSide::FLAT && last.open_profit != 0.0)
            last.open_profit = 0.0;
    }
    if (!report_terminal_quote_eligible()) return;
    const double price = round_to_mintick(report_quote_close_);
    const double fx = account_currency_fx_at(report_quote_time_ms_);
    std::size_t lot_index = 0;
    internal::ReportTradeRows::visit(out->trades, out->trades_len, [&](TradeC& row) {
        if (!row.open_at_end) return;
        const auto& lot = pyramid_entries_[lot_index++];
        execution::PhysicalExecutionContext context;
        context.effective_time_ms = report_quote_time_ms_;
        context.interval_index = row.exit_bar_index;
        context.account_fx = fx;
        const auto mark = build_close_trade_with_costs(lot, row.qty, price, row.is_long != 0,
            allocated_entry_commission(lot, row.qty), calc_commission_at(price, row.qty, fx), context);
        row.exit_time = report_quote_time_ms_;
        row.exit_price = price;
        // A new quote changes the estimated exit cost, not the paid entry fee.
        row.pnl = mark.pnl;
        row.pnl_pct = mark.pnl_pct;
    });
    // The quote dates the presentation. Preserve the presenter's grouping
    // for the closing account as well as the replay term, using the chart
    // mark and its original rate, never the price or rate of the quote.
    auto marks = curve_marks();
    if (marks.sampled_lot) {
        const double gross = terminal_open_profit();
        marks.closing_equity = initial_capital_ + (net_profit_sum_ + net_open_profit(gross));
        set_curve_marks(marks);
    }
    last.time_ms = report_quote_time_ms_;
    const double result = net_profit_sum_ + net_open_profit(last.open_profit);
    last.equity = initial_capital_ + result;
    amend_report_replay_point(last.time_ms, report::EquityBasis::terminal_quote, result);
}

void source::PineStrategyHost::record_applied_range_end() {
    if (scheduler_.at_or_after_source_end() || barstate_islast_) {
        const Bar terminal = scheduler_.current_script_bar()
            ? *scheduler_.current_script_bar() : current_bar_;
        scheduler_record_range_end(terminal);
    }
}

void source::PineStrategyHost::scheduler_record_range_end(const Bar& terminal_bar) {
    // A last bar whose calculation is left out ends the run too, so what is open there gets its
    // rows, whether the chart's bars were handed in or are joined from smaller ones.
    if (stream_warmup_mode_ || realtime_tail_
        || position_side_ == PositionSide::FLAT || !last_equity_point()
        || !std::isfinite(terminal_bar.close)) return range_end_trades_.clear();
    const double fill_price = round_to_mintick(terminal_bar.close);
    // Price the open rows at the final close without trading another lot.
    const std::int64_t mark_time = last_equity_point()->time_ms;
    as_native_consumer(execution_consumer())
        .append_open_position_report_rows(*this, fill_price, mark_time,
            bar_index_ + scheduler_.chart_prefix_bars(), account_currency_fx_at(mark_time));
    if (stream_phase_ != StreamPhase::REALTIME)
        mark_range_end_equity(*last_equity_point(), report::EquityBasis::range_end);
}

namespace {

std::optional<Bar> next_session_input(const PineScheduler& scheduler,
                                     const NativeDecisionContext& facts,
                                     const NativeExecutionConsumer& run) {
    // The next script bar opens at or after this one's interval end: an
    // aggregated bucket's, or -- a FeedTolerant chart bar's interval being its
    // label alone -- the instant after the label.
    const auto at = facts.script_bar_open_ms;
    const auto next_open = std::max(at + 1, facts.script_interval.next_period_open_ms);
    const auto index = facts.coordinate.input_interval_index;
    const auto next = scheduler.retained_input_from(index, next_open);
    // A print at a clipped close can still belong to this chart bar.
    // Resume at its grid end so a later post-market bar still counts.
    if (next && next->timestamp < facts.script_interval.next_input_open_ms && run.aggregates_input()) {
        const auto owner = run.script_calendar_interval(next->timestamp);
        if (owner && owner->open_ms == at)
            return scheduler.retained_input_from(index, owner->next_period_open_ms);
    }
    return next;
}

// A clipped opening cell can share the day's first flag with the next
// cell even when the two opens fall in different windows of the day.
bool same_session_day(const native_calendar::SessionCalendar& calendar,
                      std::int64_t before, std::int64_t current) {
    const auto day = native_calendar::session_day_at(calendar, current);
    return day && day->in_session_at(before);
}

// After a comma each window is a session of its own. U and S go on with the
// one before.
bool has_comma(const native_calendar::SessionCalendar& hours) {
    const auto& windows = hours.windows();
    return std::any_of(windows.begin(), windows.end(),
        [](const auto& window) { return window.separator_before() == ','; });
}

// The default week dates periods without a bar. A bar at hand that only this
// default leaves out trades on a day of its own. The day keeps the usual
// hours: return them open on every day.
std::optional<native_calendar::SessionCalendar> hours_at_hand(
        const std::string& session, const std::string& tz,
        const native_calendar::SessionCalendar& calendar, std::int64_t at) {
    const auto own = native_calendar::day_at_hand(calendar, at);
    const auto& usual = own ? *own->hours : native_calendar::schedule_at(calendar, at);
    if (usual.declared_days() || !passes_session_filter(session, tz, at)) return std::nullopt;
    auto hours = usual.without_day_mask();
    const auto day = native_calendar::session_day_at(hours, at);
    if (!day || !day->in_session_at(at)) return std::nullopt;
    return hours;
}

// A closed weekday is not a gap in the hours. A session that spans midnight
// can also be closed by the next day's mask even though its hours cover the bar.
bool outside_named_hours(const native_calendar::SessionCalendar& calendar, std::int64_t at) {
    std::tm local{};
    decompose_ms_local(at, calendar.timezone(), local);
    const auto date = native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const auto& hours = calendar.on_day(date);
    if (!(hours.trading_days() & (1u << (local.tm_wday + 1)))) return false;
    return !native_calendar::in_session(hours.without_day_mask(), at);
}

}  // namespace

void source::PineStrategyHost::scheduler_update_session_state() {
    const NativeCurrentPointView* point = detail::callback_point(*this);
    if (!point) return;
    const auto& bar = point->decision;
    chart_flags_ = {bar, scheduler_.last_published_script_open(), true, {}};
    // An early or late bar makes the chart an extended one for the bars after
    // it, also when no script reads its flags. Its label is out of session.
    if (!chart_clock_.extended && (!bar.in_session || bar.script_interval.eligible_open_ms > bar.script_bar_open_ms))
        (void)chart_session_flags();

    // The chart has the first say: an eligible opening can be later than its
    // label. A break between two windows counts even without early or late bars.
    if (bar.in_session || chart_clock_.warned_outside_hours || !session_flag_calendar_
        || script_tf_seconds_ <= 0 || script_tf_seconds_ >= kSecPerDay) return;
    try {
        if (chart_session_flags().market
            || !outside_named_hours(*session_flag_calendar_, bar.script_bar_open_ms)) return;
        chart_clock_.warned_outside_hours = true;
        std::string args = "{\"session\":";
        internal::canonical_json::append_json_string(args, syminfo_.session);
        args.push_back('}');
        detail::run_consumer(*this).record_live_run_warning(-1, "bars_outside_named_hours", std::move(args));
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(*this);
    }
}

const source::PineStrategyHost::SessionFlags& source::PineStrategyHost::chart_session_flags() const {
    auto& chart = chart_flags_;
    if (!chart.unread) return chart.flags;
    auto& run = detail::run_consumer(*this);
    // Wherever the read stands, the bar is judged as it was published. A fill
    // can publish it before its close, so look on from its own input index.
    const NativeDayPartitionScope partition(nullptr);
    const auto next = [&]() -> std::optional<std::int64_t> {
        const auto bar = next_session_input(scheduler_, chart.bar, run);
        // A bar of the chart that has no input can come before the next input.
        const auto own = run.chart_only_after(chart.bar.script_bar_open_ms);
        if (bar && (!own || bar->timestamp < *own)) return bar->timestamp;
        return own;
    };
    const auto slot = [&](std::int64_t ms) { return run.script_calendar_interval(ms); };
    const auto edges = [&] { return run.script_clipped_day_edges(chart.bar.script_bar_open_ms); };
    chart.flags.update(*this, chart.bar, session_flag_calendar_ ? &*session_flag_calendar_ : nullptr,
                       script_tf_seconds_, chart.before, next, slot, edges);
    chart.unread = false;
    return chart.flags;
}

// Whether a bar opens its session and whether it ends it. The chart and every
// request ask here, in a batch and live.
//
// The first bar is the first one that came. The last bar goes by the timetable:
// it is the one that reaches the end of its session, and a session that brings
// no bar there has none. A list of trading days or hours gives that end, and the
// usual hours give it on a day that the list does not name. A run without any
// list has no timetable of a single day, so its data tell: the last bar before
// the next session is then the last one. They also tell where trading on a listed
// holiday ends. After the run's own final bar no bar tells, and the usual hours
// decide.
//
// The _regular pair keeps to the regular hours. On a chart with early and late
// bars the plain pair reads the whole day, up to the end of the late trading.
template<class Next, class Slot, class Edges>
void source::PineStrategyHost::SessionFlags::update(
        const PineStrategyHost& host, const NativeDecisionContext& facts,
        const native_calendar::SessionCalendar* calendar, int seconds,
        std::optional<std::int64_t> before, Next next, Slot usual_slot, Edges usual_edges) {
    auto& clock = host.chart_clock_;
    const bool chart = !host.running_request() && clock.period.has_value();
    const bool fixed = (chart ? *clock.period : calendar_period_for(host.session_timeframe()))
        == CalendarPeriod::NONE;
    const auto& symbol = host.syminfo_;
    const auto &session = symbol.session, &tz = symbol.timezone;
    const auto stamp = facts.script_bar_open_ms;
    const auto step = static_cast<std::int64_t>(seconds) * 1000;

    std::optional<native_calendar::SessionCalendar> extra_day;
    if (fixed && calendar && !facts.in_session) extra_day = hours_at_hand(session, tz, *calendar, stamp);
    // The market flag reads the recurring regular hours, never a dated entry.
    market = facts.in_session || extra_day;
    first = first_regular = facts.opens_session_day;
    last = last_regular = facts.closes_session_day_open_ended;
    // A bar of days, weeks or months holds whole days.
    if (!fixed || !calendar || seconds <= 0) return;

    // Chart flags are published before the script callback opens its clock.
    const auto trading_days = host.scoped_trading_days();
    const auto filed = internal::TradingCalendarScope::corrected_day(stamp, tz, session);
    // The print at the close of a day beside the usual ones has that day's hours.
    if (!market && !filed) {
        extra_day = hours_at_hand(session, tz, *calendar, stamp - 1);
        if (extra_day && native_calendar::in_session(*calendar, stamp - 1)) extra_day.reset();
    }
    std::optional<native_calendar::CalendarUse> use;
    if (chart && !filed) use.emplace(clock.flags, session, tz);
    // Trading on a listed holiday is filed under a later date and keeps the
    // usual hours. A date with hours of its own has only those, and they can
    // name windows days before it.
    const auto* own = filed && !filed->carried ? &*filed : nullptr;
    const bool regular = own ? own->trades_at(stamp, tz)
                             : market || (filed && filed->held.value_or(false));
    const auto* hours = own ? native_calendar::kept_calendar(own->hours, tz)
                            : extra_day ? &*extra_day : calendar;
    const auto frame = hours == calendar ? std::nullopt : host.calendar_frame();
    native_calendar::SessionDayMemo extra_memo;
    auto& memo = own ? native_calendar::window_calendar_memo(*hours) : extra_memo;
    const auto cell_at = [&](std::int64_t ms) -> std::optional<native_calendar::NativeInterval> {
        if (hours == calendar) return usual_slot(ms);
        return native_calendar::interval_containing(*hours, *frame, ms, memo);
    };

    const auto pre = [&](std::int64_t ms) { return host.pine_session_ispremarket(session, tz, ms); };
    const auto post = [&](std::int64_t ms) { return host.pine_session_ispostmarket(session, tz, ms); };
    // Comparing civil dates needs no timestamp for either midnight.
    const auto same_date = [&](std::int64_t ms) {
        return local_dayofmonth(ms, tz) == local_dayofmonth(stamp, tz)
            && local_month(ms, tz) == local_month(stamp, tz)
            && local_year(ms, tz) == local_year(stamp, tz);
    };
    const auto late = [&](std::int64_t ms) { return post(ms) && same_date(ms); };
    // The usual close on an extended chart. The late trading begins there, also
    // on a short day. The host names such a chart, or the chart has shown an
    // early or a late bar. Only hours within one date have these.
    const auto extended_close = [&]() -> std::optional<std::int64_t> {
        if (symbol.session_kind != "extended" && !(chart && clock.extended)) return std::nullopt;
        const auto usual = native_calendar::session_day_at(own ? *calendar : *hours, stamp);
        if (!usual || usual->spans.empty() || !same_date(usual->spans.front().first)
            || !same_date(usual->spans.back().second)) return std::nullopt;
        return usual->spans.back().second;
    };
    // Whether a calendar ended the day of this bar before `ms`.
    const auto cut_before = [&](std::int64_t ms) {
        if (own) return false;
        const auto day = native_calendar::session_day_at(*hours, stamp);
        const auto* listed = day && !day->spans.empty()
            ? host.symbol_calendar_day(day->spans.front().first) : nullptr;
        return listed && listed->second < ms;
    };
    // A print exactly at the final span's end can open its own chart bar.
    // Without extended trading it owns both last flags. A break ends only
    // an inner span, and a continuous session's next open owns its own day.
    const auto closing_print = [&](std::int64_t ms) {
        const auto day = native_calendar::session_day_at(*hours, stamp);
        if (!day || day->spans.empty() || day->spans.back().second != ms || !day->holds(ms))
            return false;
        // The usual close ends no day that a calendar ends earlier.
        const auto usual_close = extended_close();
        if ((usual_close && late(std::max(ms, *usual_close))) || cut_before(ms)) return false;
        const auto bars = host.calendar_input();
        const auto opening = std::lower_bound(bars.begin(), bars.end(), day->spans.front().first,
            [](const Bar& bar, std::int64_t open) { return bar.timestamp < open; });
        if (opening != bars.begin() && same_date(opening[-1].timestamp) && pre(opening[-1].timestamp))
            return false;
        const auto later = std::upper_bound(opening, bars.end(), ms,
            [](std::int64_t close, const Bar& bar) { return close < bar.timestamp; });
        // More bars before the next session mean the feed continues through
        // the break, even on overnight markets with no post-market flag.
        return later != opening && later[-1].timestamp == ms
            && (later == bars.end() || !day->holds(later->timestamp) || pre(later->timestamp));
    };
    // The key of the daily limits names the session of an instant.
    const auto& text = extra_day ? extra_day->literal() : session;
    const auto day_key = [&](std::int64_t ms) {
        return compat::pine::IntradayCap::session_day_key(ms, text, tz,
            chart && !extra_day ? &clock.flag_day : nullptr);
    };

    if (!regular) {
        const bool early = pre(stamp);
        // A print exactly at the close does not make the chart an extended one.
        if (chart && (early || (post(stamp) && post(stamp - 1)))) clock.extended = true;
        const auto in_chart_day = [&](std::int64_t ms) {
            return (pineforge::session_in_market(session, tz, ms) || pre(ms) || post(ms)) && same_date(ms);
        };
        last_regular = closing_print(stamp);
        // The print also opens its session when no other bar of it came.
        first_regular = last_regular && !(before && day_key(*before) == day_key(stamp));
        first = first_regular
            || ((early || post(stamp)) && !last_regular && !(before && in_chart_day(*before)));
        // Only the bar that reaches the end of the late trading ends its day.
        last = last_regular || (late(stamp) && !late(stamp + step));
        return;
    }

    const auto& schedule = native_calendar::schedule_at(*hours, stamp);
    const bool several = schedule.windows().size() > 1;
    const auto cell = cell_at(stamp);
    const auto edges = hours == calendar ? usual_edges()
        : native_calendar::clipped_day_edges(*hours, *frame, stamp, memo);
    const auto at = cell ? std::max(stamp, cell->eligible_open_ms) : stamp;
    // A grid cell ends where it last trades. A raw bar off the grid has the
    // timeframe's width from its own open.
    const auto end = cell && (stamp == cell->open_ms || stamp == cell->eligible_open_ms)
            && cell->last_traded_close_ms > stamp ? cell->last_traded_close_ms : stamp + step;

    std::optional<std::int64_t> listed_end;
    if (own) {
        listed_end = own->bounds.close;
    } else if (!filed) {
        const auto* days = host.foreign_context_ ? active_native_day_partition() : nullptr;
        if (days && !days->empty()) listed_end = days->last_bound;
        else if (const auto* day = host.symbol_calendar_day(stamp)) listed_end = day->second;
    }
    // After a comma each window ends on schedule, with a list or without one.
    const bool learns = !has_comma(schedule)
        && (!host.lists_trading_days() || (!listed_end && (filed || extra_day)));

    // The first instant from `ms` on at which the hours trade.
    const auto next_trade = [&](std::int64_t ms) {
        const auto slot = cell_at(ms);
        if (!slot) return ms;
        return slot->last_traded_close_ms > ms ? std::max(ms, slot->eligible_open_ms)
                                               : slot->next_input_open_ms;
    };
    // Whether the session of this bar is over at `ms`.
    const auto over = [&](std::int64_t ms) {
        if (listed_end && (!several || ms >= *listed_end)) return ms >= *listed_end;
        const auto open = next_trade(ms);
        return (listed_end && open >= *listed_end) || day_key(open) != day_key(at);
    };

    const auto begins = [&] {
        // The kernel knows an input before the chart's first bar, but neither
        // the sessions that a comma splits nor a day beside the usual hours.
        if (!before) return has_comma(schedule) || !facts.in_session || facts.opens_session_day;
        if (edges.opens && same_session_day(*hours, *before, at)) return true;
        if (filed && filed->session_open) return *before < *filed->session_open;
        // Two days on file have two trading dates. Trading on a holiday has the
        // date of a later day, but a first bar of its own.
        const bool on_file = !several && !filed
            && !internal::TradingCalendarScope::corrected_day(*before, tz, session);
        const auto previous = on_file ? trading_days.held_trading_date(*before) : std::nullopt;
        const auto current = previous ? trading_days.held_trading_date(stamp) : std::nullopt;
        if (current ? *previous != *current : day_key(*before) != day_key(at)) return true;
        // A bar outside the hours belongs to the session only inside a break.
        const auto slot = cell_at(*before);
        if (slot && slot->last_traded_close_ms > *before) return false;
        const auto day = native_calendar::session_day_at(*hours, at);
        return day && !day->spans.empty() && *before < day->spans.front().first;
    };
    const auto ends = [&](bool data_tell) {
        // No weekly calendar places a window that a date names days before it:
        // ask the date itself whether it trades on.
        if (filed && filed->held.value_or(false)) {
            const auto later = internal::TradingCalendarScope::corrected_day(end, tz, session, filed->date);
            const auto* dated = later ? native_calendar::kept_calendar(later->hours, tz) : nullptr;
            return end >= filed->bounds.close
                || (dated && !later->held.value_or(true) && has_comma(dated->on_day(filed->date)));
        }
        if (edges.closes && cell && same_session_day(*hours, at, cell->next_input_open_ms)) return true;
        const std::optional<std::int64_t> after = data_tell ? next() : std::nullopt;
        return over(after.value_or(end));
    };

    first_regular = begins();
    first = first_regular && !(before && pre(*before) && same_date(*before));
    last = last_regular = ends(learns);
    if (!last) return;
    // After a comma the print at the close and the late trading belong to the
    // last session of the day.
    const auto day = native_calendar::session_day_at(*hours, at);
    const bool more = day && !day->spans.empty() && day_key(day->spans.back().first) != day_key(at);
    const auto after = more ? std::nullopt : next();
    // A bar behind the listed end is a late one, also where the usual hours end.
    if (cut_before(stamp + 1) || (after && closing_print(*after))) {
        last = last_regular = false;
        return;
    }
    // No stop of the data ends the whole day of an extended chart. On any other
    // chart the next bar can still be its first late one.
    const auto usual_close = more ? std::nullopt : extended_close();
    last = usual_close ? ends(false) && !late(std::max(end, *usual_close)) : !(after && late(*after));
}

// A site of another symbol keeps its own hours. Requests of the chart's own
// symbol share the chart's and read them in their timeframe in turn.
source::PineStrategyHost::RequestedSession& source::PineStrategyHost::requested_session() const {
    const auto* site = foreign_context_;
    auto& session = site ? site->session : chart_clock_.request;
    if (!session) session = std::make_shared<RequestedSession>(syminfo_);
    session->read_in(site ? site->tf : session_timeframe());
    return *session;
}

source::PineScheduler::InputView source::PineStrategyHost::calendar_input() const {
    if (!foreign_context_) return scheduler_.retained_input();
    const auto feed = foreign_context_->feed;
    const auto views = NativeExecutionConsumer::bound(*this).bar_views();
    const auto* view = views.instrument_feed_count ? views.instrument_feeds[feed] : nullptr;
    const auto bars = native_instrument_feed_view(installed_symbol_feed(feed), view).bars;
    return {bars.data, bars.size};
}

bool source::PineStrategyHost::cuts_requests_by_chart_bars() const {
    return scheduler_uses_aux_security_feed() && native_aggregates_input_bars();
}

source::PineStrategyHost::RequestChart source::PineStrategyHost::request_chart() const {
    if (!cuts_requests_by_chart_bars()) return {scheduler_.retained_input(), input_tf_};
    return {{chart_bars_.data(), chart_bars_.size()}, script_tf_};
}

int source::PineStrategyHost::request_chart_index(const NativeDecisionContext& context) const {
    if (!cuts_requests_by_chart_bars()) return context.coordinate.input_interval_index;
    const auto open = detail::run_consumer(*this).chart_open_for(context.script_bar_open_ms);
    const auto at = chart_bars_.lower_bound_time(open);
    if (at < chart_bars_.size() && chart_bars_.timestamp(at) == open) return static_cast<int>(at);
    throw coded<std::runtime_error>(
        RunFailureCode::security_feed_refused, {{"reason", "aux_feed_no_chart"}},
        "auxiliary request.security feed requires the chart's own bar that opens at "
            + std::to_string(open));
}

source::PineScheduler::InputView
source::PineStrategyHost::requested_input(const ForeignSecuritySite& site) const {
    const auto bars = calendar_input();
    // Only the prefix before the request origin was delivered but not admitted.
    const auto first = static_cast<std::size_t>(site.delivered - site.eval.feed_count);
    return {bars.data() + first, bars.size() - first};
}

const std::optional<native_calendar::SessionCalendar>&
source::PineStrategyHost::calendar_hours() const {
    return foreign_context_ ? requested_session().calendar : session_flag_calendar_;
}

std::optional<native_calendar::Timeframe> source::PineStrategyHost::calendar_frame() const {
    if (running_request()) return requested_session().frame;
    return chart_clock_.period ? chart_clock_.frame : native_calendar::parse_timeframe(script_tf_);
}

// Only its hours tell when a market is open. The chart always has some; the record
// of a requested symbol can leave them out. A bar of whole days needs none.
void source::PineStrategyHost::require_session_hours() const {
    if (!foreign_context_ || !syminfo_.session.empty() || requested_session().frame.is_calendar()) return;
    throw coded<std::runtime_error>(
        RunFailureCode::symbol_metadata_rejected, {{"field", "session"}},
        "request.security: session.ismarket and the other session flags need the hours of symbol '"
            + foreign_context_->symbol + "': set \"session\" in its record, such as 0930-1600 or 24x7");
}

const source::PineStrategyHost::SessionFlags&
source::PineStrategyHost::requested_session_flags(const internal::RequestedBar& bar) const {
    auto& cache = requested_session();
    const auto at = bar.open_ms;
    const auto site = request_delivery_stack_.empty() ? RequestedSession::Site{bar.sec_id, 0}
        : RequestedSession::site_of(request_delivery_stack_.back());
    if (cache.at == at && cache.site == site) return cache.flags;
    require_session_hours();

    std::optional<std::int64_t> before;
    // Like the chart, a live request knows its preceding bar even when
    // the hours would put another one in between. Only the next bar can
    // lie beyond the available data.
    const auto delivered = cache.delivered.find(site);
    if (delivered != cache.delivered.end() && delivered->second.current == at) {
        before = delivered->second.before;
    } else if (const auto open = pine_time_offset(at, 1, "", "", "", 0, false); !is_na(open)) {
        before = open;
    }
    const auto next = [&] { return requested_row_after(bar); };

    // A request supplies prints, not decision callbacks: read the facts of a
    // chart decision from the requested hours.
    NativeDecisionContext facts{};
    facts.script_bar_open_ms = at;
    const auto* calendar = cache.calendar ? &*cache.calendar : nullptr;
    const auto slot = [&](std::int64_t ms) {
        return native_calendar::interval_containing(*calendar, cache.frame, ms, cache.memo);
    };
    const auto edges = [&] {
        return native_calendar::clipped_day_edges(*calendar, cache.frame, at, cache.memo);
    };
    if (cache.frame.is_calendar()) {
        facts.in_session = facts.opens_session_day = facts.closes_session_day_open_ended = true;
    } else if (calendar) {
        const auto cell = slot(at);
        facts.in_session = native_calendar::in_session(
            *calendar, cell ? std::max(at, cell->eligible_open_ms) : at, cache.memo);
        facts.opens_session_day = facts.in_session && !before;
    }
    cache.flags.update(*this, facts, calendar, cache.seconds, before, next, slot, edges);
    cache.site = site;
    cache.at = at;
    return cache.flags;
}

void source::PineStrategyHost::scheduler_seal_closed_rows(
        std::int64_t global_end, std::int64_t position_open) {
    // Retire only the immutable prefix at this script-bar boundary.
    // Sorting and global-child re-cutting need the last exit-time block
    // and its predecessor.
    auto& consumer = detail::run_consumer(*this);
    const std::size_t base = trades_.base();
    auto prefix = consumer.closed_trade_prefix();
    if (prefix.base != base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "source trade seal has a mismatched base");
    const auto next = static_cast<std::size_t>(global_end);
    if (next == base) return;
    if (next - base > adapter_.trade_exit_phase_.size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "source trade seal exceeds resident exit phases");
    for (std::size_t index = base; index < next; ++index) {
        prefix.exit_phase_digest = PineExecutionAdapter::fold_exit_phase(
            prefix.exit_phase_digest, adapter_.trade_exit_phase_[index - base]);
    }
    // The adapter reads its own opening mark for the spill. Supply the
    // book's mark only for that call: the adapter hashes its own state.
    {
        struct RestoreOpen {
            std::int64_t& mark;
            std::int64_t previous;
            ~RestoreOpen() { mark = previous; }
        };
        auto& mark = adapter_.position_open_script_bar_;
        const RestoreOpen restore{mark, std::exchange(mark, position_open)};
        adapter_.preserve_position_tail_before_seal(
            next, consumer.report_scratch_directory(*this));
    }
    consumer.seal_closed_rows(*this, next, prefix.exit_phase_digest);
    for (std::size_t offset = 0; offset < next - base; ++offset)
        consumer.fold_sealed_exit_phase(adapter_.trade_exit_phase_[offset]);
    adapter_.trade_exit_phase_.erase(adapter_.trade_exit_phase_.begin(),
        adapter_.trade_exit_phase_.begin() + (next - base));
}

// The selected window's pre-roll capture hooks (pine_intent_state.hpp).
bool source::PineStrategyHost::selected_begin_evaluation(std::int64_t label_ms) {
    const detail::PreRollEvaluation pre_roll = detail::selected_pre_roll_evaluation(*this, label_ms);
    if (pre_roll.state == nullptr) return false;
    detail::reset_intent_evaluation(*pre_roll.state, label_ms, order_configuration(config_),
                                    adapter_.capture_replay_risk_config(), *pre_roll.point);
    pre_roll.state->capturing = true;
    return true;
}

void source::PineStrategyHost::selected_finish_evaluation() noexcept {
    detail::PineIntentState* const state = detail::selected_intents(*this);
    if (state == nullptr || !state->capturing) return;
    state->end_config = order_configuration(config_);
    state->end_risk = adapter_.capture_replay_risk_config();
    if (const NativeCurrentPointView* const point = detail::intent_live_point(*this))
        state->terminal_point = *point;
    state->capturing = false;
}

void source::PineStrategyHost::selected_clear_suppressed_evaluation(std::int64_t label_ms) {
    const detail::PreRollEvaluation pre_roll = detail::selected_pre_roll_evaluation(*this, label_ms);
    if (pre_roll.state == nullptr) return;
    detail::reset_intent_evaluation(*pre_roll.state, label_ms, order_configuration(config_),
                                    adapter_.capture_replay_risk_config(), *pre_roll.point);
}

// The Pine report series has one point per SOURCE slot this host published,
// at the closing calculation, after any fill replies. The probe's suppressed
// tail still marks a slot generated code never calculated. The point lands inside
// this callback, before scheduler_record_broker_hash() takes the current
// extremes and scheduler_record_range_end() marks the open trade rows.
// The account has already sampled both extremes during execution.
void source::PineStrategyHost::scheduler_mark_report_point(std::int64_t script_bar_ts) {
    detail::run_consumer(*this).mark_script_report_point(*this, script_bar_ts);
    // The loaded prefix has report slots but no admitted chart open.
    first_bar_open_ = std::numeric_limits<double>::quiet_NaN();
}

void source::PineStrategyHost::scheduler_mark_curve_point(std::int64_t script_bar_ts) {
    if (source_bar_index_ == 0) first_bar_open_ = current_bar_.open;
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
    prepare_recorded_hash();
    broker_state_hashes_.push_back(broker_state_hash());
}

// Every clock and session word in a request speaks of the requested bar, for any
// symbol and timeframe, with lookahead too and on a chart with extended hours.
const internal::RequestedBar* source::PineStrategyHost::running_request() const noexcept {
    const auto* bar = internal::tl_requested_bar;
    return bar && &bar->engine == this ? bar : nullptr;
}

const internal::RequestedBar* source::PineStrategyHost::calling_request() const noexcept {
    const auto* bar = running_request();
    return bar && bar->sec_id >= 0 && !foreign_context_ && !PineRuntimeSecurityScope::current(*this)
        ? bar : nullptr;
}

const std::string& source::PineStrategyHost::calling_timeframe() const noexcept {
    if (const auto* parent = PineRuntimeSecurityScope::current(*this)) return parent->timeframe;
    const auto* bar = calling_request();
    return bar && !bar->timeframe.empty() ? bar->timeframe : script_tf_;
}

const std::string& source::PineStrategyHost::session_timeframe() const {
    const auto* bar = running_request();
    // A request that names no timeframe has the chart's.
    return bar && !bar->timeframe.empty() ? bar->timeframe : script_tf_;
}

bool source::PineStrategyHost::reads_requested_bar(std::int64_t open_ms) const {
    const auto* bar = running_request();
    return bar && bar->open_ms == open_ms;
}

bool source::PineStrategyHost::on_first_bar() const {
    const auto* bar = running_request();
    return (bar ? bar->index : source_bar_index_) == 0;
}

void source::PineStrategyHost::evaluate_runtime_request(
        const PineRuntimeSecurityCursor& cursor, const Bar& bar, bool complete,
        const PineRuntimeSecurityCursor::Delivery& deliver) const {
    // Inside a request of another symbol, that symbol's bar keeps the clock.
    if (foreign_context_ != (cursor.other_ ? &cursor.other_->site : nullptr)) return deliver(bar, complete);
    const internal::RequestedBarScope requested(internal::RequestedBar{
        *this, -1, cursor.timeframe, cursor.aggregator, cursor.requested_index, bar.timestamp});
    deliver(bar, complete);
}

// A request reads the closing time of the bar whose expression is running: what
// time_close gives there for that bar's own timeframe.
int64_t source::PineStrategyHost::time_close() const {
    if (foreign_context_) return foreign_context_->close_ms;
    const auto* bar = running_request();
    if (!bar || bar->timeframe.empty()) return chart_time_close();
    return pine_time_close(bar->open_ms, bar->timeframe, "", "", bar->timeframe,
                           syminfo_.timezone, syminfo_.session);
}

int64_t source::PineStrategyHost::chart_time_close() const {
    return chart_bar_close_ms(current_bar_.timestamp);
}

// A minute chart keeps its own bars and name. Its clock reads a full
// day's worth of minutes on the same session boundaries as one day, and
// in a day of several parts as the part that trades (part_open).
static const std::string& clock_frame(const std::string& tf) {
    static const std::string day = "1D";
    return tf == "1440" ? day : tf;
}

int64_t source::PineStrategyHost::chart_bar_close_ms(int64_t stamp) const {
    auto& clock = chart_clock_;
    const auto& timeframe = clock.period ? clock.frame : native_calendar::parse_timeframe(script_tf_);
    const auto period = clock.period ? *clock.period : calendar_period_for(script_tf_);
    if (timeframe && timeframe->is_calendar() && timeframe->count() > 1) {
        // Several days, weeks or months close with their last session that takes place, as
        // time_close() tells for the chart's own timeframe.
        if (period != CalendarPeriod::DAY)
            return pine_time_close(stamp, script_tf_, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
        // A run that joins the days from shorter bars can have no bar yet to count from: then
        // the interval of the chart bar itself tells.
        const auto& consumer = detail::run_consumer(*this);
        if (!consumer.aggregates_input() || consumer.script_period_interval(stamp)) {
            if (const auto close = counted_time(stamp, script_tf_, "", "", script_tf_, 0, true)) return *close;
        }
        const auto interval = consumer.script_calendar_interval(stamp);
        return interval ? interval->last_traded_close_ms : na<int64_t>();
    }
    std::optional<native_calendar::CalendarUse> use;
    if (!foreign_context_) use.emplace(clock.symbol, syminfo_.session, syminfo_.timezone);
    if (period != CalendarPeriod::NONE || clock_frame(script_tf_) != script_tf_) {
        return pine_time_close(stamp, script_tf_, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
    }
    return pineforge::detail::symbol_session_time_close(stamp, script_tf_, syminfo_.session,
                                                        syminfo_.timezone, script_tf_);
}

// As recorded on TradingView, time(tf, session, tz, bars_back, timeframe_bars_back)
// applies the two offsets in order. First, bars_back selects a chart bar
// (na before the start of the chart's history). Then timeframe_bars_back
// counts bars of tf from the one containing that chart bar.
// Forward steps and steps in tf use the symbol calendar, including holidays.
// For regular equity hours, the next bar after Thursday 2025-04-17 15:45
// opens on Monday 04-21 at 09:30, after Good Friday. The daily bar after
// 01-08 is 01-10 because 01-09 is closed. On 04-17, time("D", 0, -1)
// reads 04-21. On Monday's 09:30 bar, time("60", 0, 1) reads Thursday's
// 15:30. The host needs a list to identify closed days. Chart history
// can also lack bars that the calendar includes, such as the 17:00-18:00
// ET break before an evening session or the bars on Good Friday.
// Within the available history the host therefore reads the
// bars from the input it retains (a batch's, or a stream's warmup); past its
// edges it walks the symbol's session calendar (session_trades_at): a batch's
// final bar asks the calendar for the bar after it, as a live bar does. One slot the input does
// not hold is read forward all the same: a session slot between two bars the input holds in one
// session day, or in any days of a session that never closes (unprinted_slot below). A run that
// lists its days off tells every closed day. There each bar that the input lacks is read, forward
// and back (missing_slot below).
namespace {

constexpr std::int64_t kTimeOffsetMinuteMs = 60'000;

}  // namespace

int64_t source::PineStrategyHost::pine_time_offset(int64_t bar_open_ms, int bars_back,
                                                   const std::string& timeframe,
                                                   const std::string& session,
                                                   const std::string& tz,
                                                   int timeframe_bars_back,
                                                   bool close) const {
    internal::require_timeframe(timeframe);
    if (is_na(bar_open_ms) || is_na(bars_back) || is_na(timeframe_bars_back))
        return na<int64_t>();
    const auto& tf = clock_frame(timeframe);
    const std::string& sym_tz = syminfo_.timezone;
    const std::string& sym_session = syminfo_.session;
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return pine_time_offset(bar_open_ms, bars_back, tf, session, tz, timeframe_bars_back, close);
    }
    const auto* site = foreign_context_;
    const auto* requested = running_request();
    // Beside a second feed the chart's own bars stand for a finer input.
    const auto input = site ? requested_input(*site) : request_chart().rows;
    // A request in the chart's own timeframe has the chart's bars.
    const bool input_is_chart = site || ((!requested || is_chart_timeframe(requested->timeframe))
        && (cuts_requests_by_chart_bars() || scheduler_.retained_input_is_chart()));
    const auto& clock_tf = clock_frame(session_timeframe());
    const int clock_seconds = requested ? requested_session().seconds : script_tf_seconds_;
    const bool daily_chart = calendar_period_for(clock_tf) != CalendarPeriod::NONE;
    const auto chart_interval = [&](std::int64_t ms) {
        return requested ? std::nullopt : detail::run_consumer(*this).script_period_interval(ms);
    };
    // The chart's own timeframe without a session: the chart bars themselves.
    const bool own_timeframe = session.empty() && (tf.empty() || internal::same_timeframe(tf, clock_tf));
    // There a day, a week or a month that was handed in shows the time of its own row, also where its
    // hours open at another time.
    const auto row_time = [&](std::int64_t ms) -> std::optional<std::int64_t> {
        if (chart_bars_.empty() || !own_timeframe || !daily_chart || input_is_chart || requested)
            return std::nullopt;
        const auto interval = detail::run_consumer(*this).script_calendar_interval(ms);
        const auto row = interval ? own_chart_bar(interval->open_ms) : std::nullopt;
        if (!row) return std::nullopt;
        return row->timestamp;
    };
    // A chart bar's own open (the input's stamp) and close, as the chart's
    // time and time_close read them (chart_time_close).
    const auto chart_open_of = [&](std::int64_t input_ms) -> std::int64_t {
        if (const auto interval = chart_interval(input_ms))
            return interval->open_ms;
        if (const auto row = row_time(input_ms)) return *row;
        return input_is_chart ? input_ms : pine_time(
            input_ms, clock_tf, "", "", clock_tf, sym_tz, sym_session);
    };
    // Where the run holds TradingView's symbol calendar (set_symbol_calendar),
    // the chart bars ahead are its slots: the chart's next bar, the first bar
    // from an instant, a chart bar's close and a day's open and close are the
    // calendar's inside its days, whatever bars the history holds there
    // (OANDA:XAUUSD's 17:00 ET slot, Good Friday's session). Bars behind stay
    // the history's. The calendar's slots are an intraday chart's bars and a
    // 1D chart's days; a W, M or multi-day chart's bars are no calendar day,
    // so it reads its history.
    const auto& dates = symbol_calendar();
    const std::int64_t chart_step_ms = static_cast<std::int64_t>(clock_seconds) * 1000;
    const bool dated_slots = !daily_chart || (calendar_period_for(clock_tf) == CalendarPeriod::DAY
                                              && clock_seconds == 86400);
    const bool calendar_chart = !dates.empty() && dated_slots;
    // The days off, of which a run lists all or none, tell the same days by the usual hours.
    const bool listed_chart = !syminfo_.session_holidays.empty() && dated_slots && chart_step_ms > 0;
    const auto chart_close_of = [&](std::int64_t open_ms) -> std::int64_t {
        if (!requested && !site) return chart_bar_close_ms(open_ms);
        return daily_chart ? pine_time_close(open_ms, clock_tf, "", "", clock_tf,
                                             sym_tz, sym_session)
                           : pineforge::detail::symbol_session_time_close(
                                 open_ms, clock_tf, sym_session, sym_tz, clock_tf);
    };
    const auto chart_slot_of = [&](std::int64_t ms) -> std::int64_t {
        if (const auto interval = chart_interval(ms))
            return interval->open_ms;
        if (const auto row = row_time(ms)) return *row;
        return pine_time(ms, clock_tf, "", "", clock_tf, sym_tz, sym_session);
    };
    // Whether the chart bar that opened at `slot` still trades at the minute `t` of the usual hours, as
    // far as the list of all trading days says so. These hours also hold a date that it leaves out, and
    // the time behind an early close. A chart of weeks or months gives such a minute the close of its
    // next bar. Without the list the hours alone answer.
    const auto still_trades = [&](std::int64_t slot, std::int64_t t) {
        const bool listed = !dates.empty() && t >= dates.front().first && t < dates.back().second;
        return !listed
            || (symbol_calendar_day(t) != nullptr && chart_close_of(t) > t
                && (is_na(slot) || chart_close_of(slot) > t));
    };
    // Forward includes the boundary; backward starts one minute before it.
    // A slot on the wrong side leaves the traded minute itself as the answer. Forward its bar must
    // not be over by then where that list says so, and each step ends behind the whole bar before it.
    const auto traded_slot = [&](std::int64_t boundary, std::int64_t stride,
                                 auto within) -> std::int64_t {
        std::int64_t t = stride > 0 ? boundary : boundary + stride;
        for (; within(t) && std::llabs(t - boundary) <= 800LL * 1440 * kTimeOffsetMinuteMs; t += stride) {
            if (!session_trades_at(sym_session, sym_tz, t)
                || internal::TradingCalendarScope::day_off(t, sym_tz, sym_session)) continue;
            const auto slot = chart_slot_of(t);
            if (!is_na(slot) && (stride > 0 ? slot >= boundary : slot < boundary)) return slot;
            if (stride < 0 || still_trades(slot, t)) return t;
        }
        return na<std::int64_t>();
    };
    // The symbol's session repeats on its local week. Walk actual
    // minutes, including over a clock change that skips a window.
    const auto within_calendar = [](std::int64_t) { return true; };
    const auto input_from = [&](std::int64_t at) {
        return std::lower_bound(input.begin(), input.end(), at,
            [](const Bar& bar, std::int64_t value) { return bar.timestamp < value; });
    };
    // A chart bar that has no finer input stands in the chart's own rows alone.
    const auto own_from = [&](std::int64_t at) {
        return site || requested ? std::nullopt : detail::run_consumer(*this).chart_only_after(at - 1);
    };
    const auto own_before = [&](std::int64_t before) {
        const auto own = site || requested ? std::nullopt
                                           : detail::run_consumer(*this).chart_only_before(before);
        return own.value_or(na<std::int64_t>());
    };
    // The first chart bar at hand that opens at or after `at`.
    const auto held_open_from = [&](std::int64_t at) -> std::optional<std::int64_t> {
        auto it = input_from(at);
        while (!input_is_chart && it != input.end() && chart_open_of(it->timestamp) < at)
            ++it;
        const auto own = own_from(at);
        if (it == input.end()) return own;
        const auto held = chart_open_of(it->timestamp);
        return std::min(held, own.value_or(held));
    };
    // The first chart bar opening at or after `at` outside the dated calendar.
    const auto undated_open_from = [&](std::int64_t at) -> std::int64_t {
        const auto held = held_open_from(at);
        return held ? *held : traded_slot(at, kTimeOffsetMinuteMs, within_calendar);
    };
    const auto chart_open_from = [&](std::int64_t at) -> std::int64_t {
        if (calendar_chart) {
            if (const auto slot = symbol_calendar_open_from(at); !is_na(slot)) return slot;
        }
        return undated_open_from(at);
    };
    // A chart bar that the input lacks between its bars at `last` and `held`, by the usual hours and
    // the listed days: the first one from `from` on, or the last one where `from` is na. Na where
    // none is missing. A live run judges a bar that does not come by the same questions. The bars of
    // a daily chart name their days only if they open them.
    const auto missing_slot = [&](std::int64_t last, std::int64_t from,
                                  std::int64_t held) -> std::int64_t {
        if (!listed_chart || is_na(last) || is_na(held) || held - last <= chart_step_ms)
            return na<std::int64_t>();
        auto& own = requested_session();
        if (!own.calendar || own.calendar->literal() != sym_session) return na<std::int64_t>();
        for (const auto& kept : own.missing) {
            if (kept.seconds == clock_seconds && kept.last == last && kept.from == from
                && kept.held == held) return kept.open;
        }
        const auto& hours = *own.calendar;
        const auto slot_at = [&](std::int64_t ms) {
            return native_calendar::interval_containing(hours, own.frame, ms, own.memo);
        };
        // The bar at hand can have its label behind the opening of its slot.
        std::int64_t end = held;
        if (const auto it = input_from(held); it != input.end() && chart_open_of(it->timestamp) == held) {
            const auto slot = slot_at(held);
            if (slot && held < slot->last_traded_close_ms) end = std::min(held, slot->open_ms);
        }
        auto open = na<std::int64_t>();
        const auto after = native_calendar::labelled_period(hours, own.frame, last, own.memo);
        const auto before = is_na(from) ? after : slot_at(from - 1);
        if (after && before
            && (!daily_chart || native_calendar::opens_a_day(hours, syminfo_, last, own.memo))) {
            auto due = native_calendar::next_open_with_bars(
                hours, syminfo_, own.frame,
                std::max(after->next_input_open_ms, before->next_input_open_ms), last, end, own.memo);
            // The last one: back from the end, minute by minute.
            for (auto t = end - 1; is_na(from) && t > due; t -= kTimeOffsetMinuteMs) {
                if (native_calendar::closed_until(hours, syminfo_, t, last, end, own.memo)) continue;
                if (const auto slot = slot_at(t)) due = slot->eligible_open_ms;
                break;
            }
            if (due < end) {
                open = chart_slot_of(due);
                if (is_na(open) || open < from || open <= last || open >= end) open = due;
            }
        }
        own.missing[own.next_missing++ % own.missing.size()] = {clock_seconds, last, from, held, open};
        return open;
    };
    // Beyond the retained range the preceding bar can itself be a
    // projection. Use the session grid there, just as for a forward step.
    const auto chart_open_before = [&](std::int64_t before) -> std::int64_t {
        if (calendar_chart) {
            if (const std::int64_t slot = symbol_calendar_open_before(before); !is_na(slot))
                return slot;
        }
        auto it = input_from(before);
        if (it != input.end() || own_from(before)) {
            auto prior = own_before(before);
            // Behind a listed day off the stamp of a row can lie before the opening of its bar.
            while (it != input.begin()) {
                const auto opening = chart_open_of((--it)->timestamp);
                if (opening >= before) continue;
                prior = std::max(prior, opening);
                break;
            }
            if (!is_na(prior)) {
                const std::int64_t slot = missing_slot(prior, na<std::int64_t>(), before);
                return is_na(slot) ? prior : slot;
            }
        }
        return traded_slot(before, -kTimeOffsetMinuteMs, within_calendar);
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
    // session slot lies between, this is na and the input's next bar stands, unless the run lists
    // its days off (missing_slot). A session that never closes has neither, so its slots are read
    // across the trading-day roll and at a day's edge too (observed on TradingView with a
    // synthetic script).
    const auto unprinted_slot = [&](std::int64_t after, std::int64_t from,
                                    std::int64_t held) -> std::int64_t {
        if (daily_chart || chart_step_ms <= 0 || is_na(from) || is_na(held) || from <= after
            || from >= held
            || (!continuous_symbol_session(sym_session)
                && pineforge::internal::session_trading_day_index(after, sym_tz, sym_session)
                    != pineforge::internal::session_trading_day_index(held, sym_tz, sym_session))) {
            return na<std::int64_t>();
        }
        return traded_slot(from, kTimeOffsetMinuteMs,
                           [held](std::int64_t t) { return t < held; });
    };
    const auto past_close = [](std::int64_t open, std::int64_t end) {
        return is_na(end) || end <= open ? open + 1 : end;
    };
    // The chart bar after the one opening at `open_ms`: the next one at hand,
    // or the session slot before it that the input holds no bar for
    // (unprinted_slot, missing_slot); past the input, the calendar's first
    // traded slot past its close.
    const auto next_chart_open = [&](std::int64_t open_ms) -> std::int64_t {
        if (calendar_chart && symbol_calendar_day(open_ms) != nullptr) {
            if (const std::int64_t slot = symbol_calendar_open_from(open_ms + 1); !is_na(slot))
                return slot;
        }
        if (const auto next = held_open_from(open_ms + 1)) {
            const std::int64_t held = *next;
            // A chart bar is at most one step long: nothing fits before a bar
            // that opens within one step of this one.
            if (is_na(held) || (daily_chart && !listed_chart) || chart_step_ms <= 0
                || held - open_ms <= chart_step_ms) {
                return held;
            }
            std::int64_t slot = unprinted_slot(open_ms, chart_close_of(open_ms), held);
            if (is_na(slot)) slot = missing_slot(open_ms, open_ms + 1, held);
            return is_na(slot) ? held : slot;
        }
        return chart_open_from(past_close(open_ms, chart_close_of(open_ms)));
    };
    // The first chart bar opening at or after `at`, stepping on from the bar
    // or slot `after`: chart_open_from's, or the session slot before it that
    // the input holds no bar for. The calendar's own slot stands as it is.
    const auto chart_open_past = [&](std::int64_t after, std::int64_t at) -> std::int64_t {
        if (calendar_chart) {
            if (const auto slot = symbol_calendar_open_from(at); !is_na(slot)) return slot;
        }
        const std::int64_t held = undated_open_from(at);
        std::int64_t slot = unprinted_slot(after, at, held);
        if (is_na(slot) && listed_chart) {
            const auto it = input_from(at);
            slot = missing_slot(it == input.begin() ? after
                : std::max(after, chart_open_of(std::prev(it)->timestamp)), at, held);
        }
        return is_na(slot) ? held : slot;
    };

    // Read chart history within the retained range, na before its first
    // bar (time[bars_back]). Past its end, step on the calendar.
    const auto prior_chart_open = [&](std::int64_t open_ms) -> std::int64_t {
        if (requested) {
            // A request steps through its own bars, not the chart's rows.
            const auto prior = requested_open_before(*requested, open_ms);
            return prior ? *prior : chart_open_before(open_ms);
        }
        auto it = input_from(open_ms);
        if (it == input.end() && !own_from(open_ms)) return chart_open_before(open_ms);
        const auto own = own_before(open_ms);
        while (it != input.begin()) {
            --it;
            const std::int64_t prior = chart_open_of(it->timestamp);
            if (prior < open_ms) return std::max(prior, own);
        }
        return own;
    };

    std::int64_t chart_open = bar_open_ms;
    for (int k = 0; k < -bars_back && !is_na(chart_open); ++k)
        chart_open = next_chart_open(chart_open);
    for (int k = 0; k < bars_back && !is_na(chart_open); ++k)
        chart_open = prior_chart_open(chart_open);
    if (is_na(chart_open)) return na<int64_t>();

    if (own_timeframe) {
        for (int k = 0; k < -timeframe_bars_back && !is_na(chart_open); ++k)
            chart_open = next_chart_open(chart_open);
        for (int k = 0; k < timeframe_bars_back && !is_na(chart_open); ++k)
            chart_open = chart_open_before(chart_open);
        if (is_na(chart_open)) return na<int64_t>();
        return close ? chart_close_of(chart_open) : chart_open;
    }

    // A week or a month opens at its first traded day: the week of Martin
    // Luther King Day 2025 at Tuesday 01-21 on NASDAQ:US_EQ_A, where the
    // calendar reads Monday (te-time-bb-tf-us_eq_a1d). The day the chart's
    // history first trades in the period, when it trades later than the
    // calendar's first session day.
    const auto& requested_tf = tf.empty() ? clock_tf : tf;
    const CalendarPeriod tf_period = calendar_period_for(requested_tf);
    const int tf_seconds = internal::tf_to_clock_seconds(requested_tf);
    const auto calendar_open_of = [&](std::int64_t ms) -> std::int64_t {
        if (tf_period == CalendarPeriod::MONTH && session.empty())
            return pine_time(ms, tf, session, tz, clock_tf, sym_tz, sym_session);
        return timeframe_time(ms, tf, session, tz, clock_tf, sym_tz, sym_session);
    };
    const auto tf_close_of = [&](std::int64_t open_ms) -> std::int64_t {
        return timeframe_time_close(open_ms, tf, session, tz, clock_tf, sym_tz, sym_session);
    };
    const auto tf_open_of = [&](std::int64_t ms) -> std::int64_t {
        const std::int64_t open = calendar_open_of(ms);
        if (is_na(open) || !session.empty()
            || (tf_period != CalendarPeriod::WEEK && tf_period != CalendarPeriod::MONTH)) {
            return open;
        }
        // By a list it is the first session that takes place, with a bar or without.
        if (!syminfo_.session_holidays.empty()
            || internal::TradingPeriod::at(ms, sym_tz, sym_session, tf_period, tf_multiplier(tf)))
            return open;
        const std::int64_t first = chart_open_from(open);
        if (is_na(first) || calendar_open_of(first) != open) return open;
        const std::int64_t day = pineforge::pine_time(first, "D", "", "", clock_tf, sym_tz, sym_session);
        return !is_na(day) && day > open ? day : open;
    };
    std::int64_t open = tf_open_of(chart_open);
    if (is_na(open) || !shows_text_period(chart_open, requested_tf, session, tz)) return na<int64_t>();
    // A timeframe finer than the chart's steps by its own length and reads
    // the chart bar holding the instant it reaches: time("60", 0, -1) on a
    // daily bar is that bar, time("60", 0, 1) the bar before
    // (te-time-bb-tf-us_eq_a1d / -btc1d / -eurusd1d).
    const int chart_seconds = internal::tf_to_clock_seconds(clock_tf);
    if (timeframe_bars_back != 0 && tf_seconds > 0 && chart_seconds > 0
        && tf_seconds < chart_seconds) {
        const auto before = projected_bar_time(open, -timeframe_bars_back, tf_seconds, true);
        const std::int64_t held = chart_open_before(before);
        if (is_na(held)) return na<int64_t>();
        return close ? chart_close_of(held) : held;
    }
    // Several days step along the counted periods that timeframe.change compares,
    // also over dates without a bar and past both ends of the bars.
    if (const auto value = counted_time(chart_open, requested_tf, session, tz, clock_tf, -timeframe_bars_back, close))
        return *value;
    // A step ends at the next distinct requested open, however many chart
    // slots intervene. Stop if the chart itself can no longer advance.
    // Recorded on TradingView (clock reading).
    // A period's close is asked at a chart bar inside it: the usual opening can
    // lie before the trading of a day that a list lets begin later.
    std::int64_t inside = chart_open;
    const auto adjacent_open = [&](std::int64_t at, const auto& advance, const auto& beyond) {
        std::int64_t previous = open;
        while (!is_na(at) && beyond(at, previous)) {
            const auto candidate = tf_open_of(at);
            if (!is_na(candidate) && beyond(candidate, open)) {
                inside = at;
                return candidate;
            }
            previous = at;
            at = std::llabs(at - open) <= 800LL * 1440 * kTimeOffsetMinuteMs ? advance(at) : na<std::int64_t>();
        }
        return na<std::int64_t>();
    };
    for (int k = 0; k < -timeframe_bars_back && !is_na(open); ++k) {
        const auto at = chart_open_past(open, past_close(open, tf_close_of(inside)));
        open = adjacent_open(at, next_chart_open, std::greater<>{});
    }
    if (close && daily_chart && timeframe_bars_back > 0 && tf_period >= CalendarPeriod::WEEK
        && tf_multiplier(requested_tf) == 1) {
        // The first daily bar of a week or a month can be stamped before that period opens, as at
        // midnight. Its instant lies in the period before then, but it has the close of its own.
        // So the period before is the one of the nearest chart bar with another close. Several weeks
        // or months go by their openings below: beside the exchange's own days, chart bars in the
        // same one can show different closes.
        for (int k = 0; k < timeframe_bars_back; ++k) {
            const auto later_close = tf_close_of(inside), opening = tf_open_of(inside);
            if (is_na(later_close)) return later_close;
            // The opening of the same period leads past most of its bars at once.
            if (!is_na(opening) && tf_close_of(opening) == later_close) inside = opening;
            for (auto end = later_close; is_na(end) || end == later_close; end = tf_close_of(inside)) {
                inside = chart_open_before(inside);
                if (is_na(inside) || later_close - inside > 800LL * 1440 * kTimeOffsetMinuteMs) return na<int64_t>();
            }
        }
        return tf_close_of(inside);
    }
    for (int k = 0; k < timeframe_bars_back && !is_na(open); ++k)
        open = adjacent_open(chart_open_before(open), chart_open_before, std::less<>{});
    if (is_na(open)) return na<int64_t>();
    return close ? tf_close_of(inside) : open;
}

void source::PineStrategyHost::stage_symbol_feed_views() {
    if (symbol_feed_views_.size() != symbol_feeds_.size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "request data: symbol feed view table is out of sync");
    NativeExecutionConsumer::bound(*this).stage_instrument_feed_rows(symbol_feed_views_.size(),
        [this](std::size_t i) -> std::optional<NativeInstrumentFeedView> {
            const auto slot = symbol_feed_views_[i];
            if (!slot.present) return std::nullopt;
            return NativeInstrumentFeedView{{slot.bars, slot.size}, slot.close_ms};
        });
}

}  // namespace pineforge

// ---- the script's currency conversions --------------------------------------
// strategy.convert_to_account, strategy.convert_to_symbol,
// request.currency_rate and a request with `currency =`
// (pine_strategy_host.hpp states the rule). The rates are a host input: these
// read what the host supplied, and where it supplied nothing they refuse.
// Nothing here guesses a rate, and the ledger's 1.0 fallback is never taken for
// one.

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
    "rate_unavailable",
    "the host supplied no rate in effect at that time; strategy_set_currency_rate_series takes "
    "the rates of a pair, and the programs read them as currency_rates"};
constexpr CurrencyRefusal kCurrencyPairUnsupported{
    "unsupported_pair",
    "the host supplied no rate for this pair; strategy_set_currency_rate_series takes "
    "the rates of a pair, and the programs read them as currency_rates"};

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

// How much one unit of a currency is in another. An amount is divided by the
// rate of a pair that was handed in the other way round.
struct CurrencyRate {
    double number = 1.0;
    bool turned = false;
    double of(double amount) const { return turned ? amount / number : amount * number; }
};

}  // namespace

// The rates of one pair, read in one of its two directions.
struct source::PineStrategyHost::PairRates {
    const std::int64_t* times = nullptr;
    const double* rates = nullptr;
    std::size_t count = 0;
    bool turned = false;
    std::optional<double> without_time = {};  // the rate ahead of the first time

    std::optional<CurrencyRate> at(std::int64_t ms) const {
        const auto* next = std::upper_bound(times, times + count, ms);
        if (next != times) return CurrencyRate{rates[next - times - 1], turned};
        if (without_time) return CurrencyRate{*without_time, turned};
        return std::nullopt;
    }
};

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
    // The answer is `rate` where `reason` is null; the same currency on both
    // sides leaves it at 1. Otherwise `reason` and `detail` are the refusal's,
    // and `handed_in` says that the host has rates for the pair, which all
    // begin later.
    const char* reason = nullptr;
    const char* detail = nullptr;
    bool handed_in = false;
    CurrencyRate rate = {};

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

bool source::PineStrategyHost::set_currency_rate_series(
        const std::string& from, const std::string& to, const std::int64_t* times,
        const double* rates, std::int64_t count) {
    guard_native_mutation("set_currency_rate_series");
    if (settings_in_use() || !currency_code_valid(from) || !currency_code_valid(to)
        || from == to || count < 0 || (count > 0 && (!times || !rates)))
        return false;
    const auto rows = static_cast<std::size_t>(count);
    if (rows && validate_native_fx_pairs(times, rates, rows).error != NativeFxCurveError::None)
        return false;
    const auto held = std::find_if(currency_pairs_.begin(), currency_pairs_.end(),
        [&](const CurrencyPair& pair) { return pair.from == from && pair.to == to; });
    if (!rows) {
        if (held != currency_pairs_.end()) currency_pairs_.erase(held);
        return true;
    }
    CurrencyPair pair{from, to, {{times, times + rows}, {rates, rates + rows}}};
    pair.digest = native_fx_curve_digest(pair.rates);
    if (held != currency_pairs_.end()) *held = std::move(pair);
    else currency_pairs_.push_back(std::move(pair));
    return true;
}

// The rate without names, unless what stands there was worked out of the pairs.
std::optional<source::PineStrategyHost::PairRates>
source::PineStrategyHost::rates_without_names() const {
    PairRates pair;
    if (!account_rates_from_pairs_ || detail::run_consumer(*this).caller_rate_series()) {
        pair.times = account_currency_fx_timestamps_.data();
        pair.rates = account_currency_fx_rates_.data();
        pair.count = account_currency_fx_timestamps_.size();
    }
    if (account_currency_fx_scalar_supplied_) pair.without_time = account_currency_fx_;
    if (!pair.count && !pair.without_time) return std::nullopt;
    return pair;
}

// The one answer to "how much is one unit of `from` in `to`", for two different
// currencies: the pair that was handed in, else the same pair turned round. The
// rate without names goes first: the chart symbol's currency to the account's. A
// pair that was found decides, also where its rates begin later.
std::optional<source::PineStrategyHost::PairRates> source::PineStrategyHost::pair_rates(
        const std::string& from, const std::string& to,
        const std::string& account_currency) const {
    for (const bool turned : {false, true}) {
        const std::string& one = turned ? to : from;
        const std::string& other = turned ? from : to;
        if (one == chart_currency() && other == account_currency) {
            if (auto pair = rates_without_names()) {
                pair->turned = turned;
                return pair;
            }
        }
        for (const auto& pair : currency_pairs_) {
            if (pair.from == one && pair.to == other)
                return PairRates{pair.rates.effective_from_ms.data(),
                                 pair.rates.account_per_quote.data(),
                                 pair.rates.effective_from_ms.size(), turned};
        }
    }
    return std::nullopt;
}

// Null where the script doesn't say, or leaves the account in the chart's currency.
std::optional<source::PineStrategyHost::PairRates>
source::PineStrategyHost::account_rates() const {
    const auto account = detail::compiled_account_currency(*this);
    if (!account || detail::account_uses_quote(*account, chart_currency())) return std::nullopt;
    return pair_rates(chart_currency(), *account, *account);
}

// The broker counts in the account's currency and reads one series for it. When
// that rate was handed in by name, the run takes it here, ahead of its first bar.
void source::PineStrategyHost::take_account_rates() {
    const bool from_pairs = std::exchange(account_rates_from_pairs_, false);
    if (from_pairs && !detail::run_consumer(*this).caller_rate_series()) {
        account_currency_fx_timestamps_.clear();
        account_currency_fx_rates_.clear();
    }
    if (currency_pairs_.empty() || rates_without_names()) return;
    const auto pair = account_rates();
    if (!pair) return;
    account_currency_fx_timestamps_.assign(pair->times, pair->times + pair->count);
    for (std::size_t i = 0; i < pair->count; ++i)
        account_currency_fx_rates_.push_back(CurrencyRate{pair->rates[i], pair->turned}.of(1.0));
    account_rates_from_pairs_ = true;
}

bool source::PineStrategyHost::has_account_currency_fx_at(std::int64_t at_ms) const noexcept {
    // A run took its rates at its start. Ahead of one the pairs are asked.
    if (settings_in_use()) return BacktestEngine::has_account_currency_fx_at(at_ms);
    if (const auto given = rates_without_names()) return given->at(at_ms).has_value();
    if (currency_pairs_.empty()) return false;
    try {
        const auto pair = account_rates();
        return pair && pair->at(at_ms);
    } catch (...) {
        return false;  // the run itself reports a declaration that can't be read
    }
}

source::PineStrategyHost::CurrencyConversion source::PineStrategyHost::currency_conversion(
        const char* function, const char* spelling, const std::string& from,
        const std::string& to, const std::string& account_currency,
        std::int64_t at_ms, std::optional<std::int64_t> rate_ms) const {
    // The currency of the symbol being evaluated. While a foreign request
    // site's payload runs, syminfo_ is that site's symbol (run_foreign_site_bar
    // swaps it in) and the chart's own facts wait in the site.
    const std::string& symbol_currency = syminfo_.currency;
    CurrencyConversion conversion{function, spelling, from, to, account_currency,
                                  symbol_currency, at_ms};
    const auto no_answer = [&conversion](const CurrencyRefusal& why) {
        conversion.reason = why.reason;
        conversion.detail = why.detail;
        return conversion;
    };
    if (!currency_code_valid(from) || !currency_code_valid(to))
        return no_answer(kCurrencyInvalid);
    // A currency is worth one unit of itself, even on a chart with no currency.
    if (from == to) return conversion;
    if (!currency_code_valid(account_currency) || !currency_code_valid(symbol_currency))
        return no_answer(kCurrencyInvalid);
    if (const auto pair = pair_rates(from, to, account_currency)) {
        // The chart's opening quote, without the ledger's fallback for a rate
        // the host never supplied.
        const auto rate = pair->at(
            rate_ms ? *rate_ms : detail::run_consumer(*this).active_fx_time(at_ms));
        if (rate) {
            conversion.rate = *rate;
            return conversion;
        }
        conversion.handed_in = true;
        return no_answer(kCurrencyRateUnavailable);
    }
    // Every run can be asked for the chart's currency and the account's: their
    // rate is missing, where another pair is one that the host never named.
    const bool chart_pair = (from == chart_currency() && to == account_currency)
        || (from == account_currency && to == chart_currency());
    return no_answer(chart_pair ? kCurrencyRateUnavailable : kCurrencyPairUnsupported);
}

double source::PineStrategyHost::strategy_convert_to_account(
        double value, const std::string& account_currency, std::int64_t at_ms) {
    // An amount in the symbol's currency, wanted in the account's.
    const CurrencyConversion conversion = currency_conversion(
        "convert_to_account", "strategy.convert_to_account", syminfo_.currency,
        account_currency, account_currency, at_ms);
    if (conversion.reason != nullptr) conversion.refuse();
    return conversion.rate.of(value);
}

double source::PineStrategyHost::strategy_convert_to_symbol(
        double value, const std::string& account_currency, std::int64_t at_ms) {
    // An amount in the account's currency, wanted in the symbol's.
    const CurrencyConversion conversion = currency_conversion(
        "convert_to_symbol", "strategy.convert_to_symbol", account_currency,
        syminfo_.currency, account_currency, at_ms);
    if (conversion.reason != nullptr) conversion.refuse();
    return conversion.rate.of(value);
}

double source::PineStrategyHost::strategy_convert_identity_or_warn(
        double value, CurrencyConversionDirection direction, int call_site,
        const std::string& account_currency, std::int64_t at_ms) {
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
        // The pair's rates begin after this bar: the amount is unknown.
        return conversion.handed_in ? na<double>() : value;
    }
    return conversion.rate.of(value);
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
    return conversion.rate.of(1.0);
}

Bar source::PineStrategyHost::request_bar_in_currency(
        const Bar& bar, const std::string& wanted, const std::string& account_currency) {
    if (wanted.empty() || wanted == "NONE" || wanted == syminfo_.currency) return bar;
    const CurrencyConversion conversion = currency_conversion(
        "currency_rate", "request.security", syminfo_.currency, wanted, account_currency,
        bar.timestamp, bar.timestamp);
    Bar converted = bar;
    if (conversion.reason != nullptr) {
        if (!conversion.handed_in) conversion.refuse();
        // The pair's rates begin after this bar: its prices are unknown.
        conversion.warn(*this);
        converted.open = converted.high = converted.low = converted.close = na<double>();
    } else {
        for (double* price : {&converted.open, &converted.high, &converted.low, &converted.close})
            *price = conversion.rate.of(*price);
    }

    // Keep the close the expression sees, including na. Only a new requested
    // bar promotes it to the previous close, so a rewrite keeps its predecessor.
    // Another symbol also exposes that predecessor through prev_chart_close()
    // until run_foreign_site_bar commits the current bar.
    const auto* cursor = request_delivery_stack_.empty()
        ? nullptr : request_delivery_stack_.back().runtime_cursor;
    if (cursor) {
        // The delivery borrows the mutable cursor running feed().
        const_cast<PineRuntimeSecurityCursor*>(cursor)->latest_close = converted.close;
        if (cursor->other_) cursor->other_->site.eval.current_bar.close = cursor->previous_close;
    } else if (const auto* request = running_request()) {
        if (foreign_context_) {
            auto& state = foreign_security_sites_.at(request->sec_id).eval;
            state.latest_close = converted.close;
            state.current_bar.close = state.previous_close;
        } else {
            for (auto& state : security_eval_states_) {
                if (state.sec_id != request->sec_id) continue;
                state.latest_close = converted.close;
                break;
            }
        }
    }
    return converted;
}

// Pine's timeframe.change(tf) behind the generated class-scope call. A day, or
// several, begins where time(tf) shows a new opening: both bars are compared by
// what it gives them. The namespace-level tf_change can't tell that. It knows no
// bar outside the hours, and it takes a calendar timeframe's unit from its last
// character and drops the count, so "2D" answers as "D" does: true on every
// trading day. N-day periods are N trading dates counted from the year's first
// (multi_day_periods.hpp), by the partition an N-day request.security reads
// (scheduler_prepare_security_sequence), from the same feeds and symbol facts.
// Weeks and months can be grouped directly by trading date, including in a
// requested symbol's context, without a chart partition.
//
// The run's partitions are parked in the consumer's host-state slot for this
// host and run (detail::TimeframeChangeState, pine_host_reads.hpp), never in
// this object, whose layout is the generated script's ABI. Evicted plans
// are reconstructed from the same run's inputs. Outside a running
// run the namespace-level answer applies without planning a partition.
bool source::PineStrategyHost::tf_change(std::int64_t prev_ms, std::int64_t curr_ms,
                                         const std::string& tf, const std::string& tz,
                                         const std::string& session) const {
    internal::require_timeframe(tf);
    // Several requested bars can arrive on one chart bar, with or without a day list.
    if (is_na(prev_ms) || on_first_bar()) return false;
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return tf_change(prev_ms, curr_ms, tf, tz, session);
    }
    using Unit = native_calendar::TimeframeUnit;
    const auto& frame = clock_frame(tf);
    if (frame != tf) {
        // A day in minutes also begins where a later part of the same day opens.
        if (tf_change(prev_ms, curr_ms, frame, tz, session)) return true;
        const auto day = pine_time(curr_ms, frame, "", "", session_timeframe(), tz, session);
        const auto part = internal::TradingCalendarScope::part_open(curr_ms, day, tz, session);
        return part > day && part > prev_ms;
    }
    const auto period = native_calendar::parse_timeframe(frame);
    // Most bars follow another one of the same day, and so of the same week and month.
    if (period && period->is_calendar() && (period->unit() != Unit::Day || period->count() == 1)) {
        const auto* day = internal::TradingCalendarScope::kept_day(curr_ms, tz, session);
        if (day && day->time.holds(prev_ms) && (period->unit() == Unit::Day || day->longer)) return false;
    }
    if (period && period->unit() == Unit::Day
        && tz == syminfo_.timezone && session == syminfo_.session) {
        const auto days = scoped_trading_days(true);
        if (period->count() == 1) {
            // Most bars follow another one of the same day.
            if (days.within_one_day(prev_ms, curr_ms)) return false;
            // Days on file, from a daily feed or a trading calendar, are told apart by
            // their dates. A bar outside the hours is in none of them.
            const bool whole_days = tf_is_daily_or_higher(clock_frame(session_timeframe()));
            const auto in_hours = [&](std::int64_t ms) {
                return whole_days || days.holds_chart_open(ms, tz, session);
            };
            const auto date = [&](std::int64_t ms) {
                return in_hours(ms) ? days.held_trading_date(ms) : std::nullopt;
            };
            const auto before = date(prev_ms), now = date(curr_ms);
            if (before && now) return *before != *now;
            // The list says when its own days open. A bar inside the hours that none of
            // them holds has the usual opening, so the dates tell the two apart, too. A
            // bar of a day or longer can be stamped beside its day, as at midnight.
            if ((before || now) && !whole_days && !symbol_calendar().empty()
                && in_hours(before ? curr_ms : prev_ms))
                return days.date_in_force(prev_ms, tz, session) != days.date_in_force(curr_ms, tz, session);
        }
        static const std::string none;
        const auto opening = [&](std::int64_t ms) {
            return pine_time(ms, frame, none, none, clock_frame(session_timeframe()), tz, session);
        };
        const auto before = opening(prev_ms), now = opening(curr_ms);
        // A bar outside the hours has no opening and begins nothing. Behind it a
        // day is new if it opened since. Behind a bar that came after an early
        // close the next day opens without a change. Recorded on TradingView.
        if (is_na(before) && days.behind_early_close(prev_ms, tz, session)) return false;
        return !is_na(now) && (is_na(before) ? prev_ms < now : before != now);
    }
    if (period && (period->unit() == Unit::Week || period->unit() == Unit::Month)) {
        // Each year counts its weeks from its first Monday and its months from January.
        // Recorded on TradingView (clock reading).
        const auto unit = period->unit() == Unit::Week ? CalendarPeriod::WEEK : CalendarPeriod::MONTH;
        const auto first = [&](std::int64_t ms) {
            return internal::joined_period(internal::session_period_key(ms, tz, session, unit), unit,
                                           period->count()).first;
        };
        return first(prev_ms) != first(curr_ms);
    }
    return pineforge::tf_change(prev_ms, curr_ms, frame, tz, session);
}

std::shared_ptr<TimeframeAggregator::PeriodSource> source::PineStrategyHost::counted_periods(
        const std::string& tf, int days, std::optional<std::int64_t> scheduled_from) const {
    const auto build_partition = [&] {
        const auto* request = foreign_context_ ? &requested_session() : nullptr;
        MultiDayFeeds feeds;
        feeds.days = days;
        feeds.single_dates = days == 1;
        feeds.scheduled_from = scheduled_from;
        if (!scheduled_from) {
            const auto bars = calendar_input();
            feeds.chart = bars.data();
            feeds.n_chart = static_cast<int>(bars.size());
            // Only a daily row supplies its own trading date's opening.
            feeds.daily_chart = internal::native_feed_period(foreign_context_ ? foreign_context_->tf : input_tf_)
                == internal::daily_feed_period;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
            if (!request && aux_security_feed_enabled()) {
                feeds.aux = aux_security_bars_;
                feeds.n_aux = aux_security_bars_.size();
            }
#endif
            feeds.exchange_calendar = !hours_end_requests();
        }
        feeds.tz = syminfo_.timezone;
        feeds.session = request && request->calendar ? request->calendar->literal() : syminfo_.session;
        return counted_date_source(feeds, tf);
    };
    detail::TimeframeChangeState* const change_state = detail::timeframe_change_state(*this);
    if (change_state == nullptr) return nullptr;
    if (scheduled_from) return build_partition();
    const auto series = foreign_context_ ? foreign_context_->feed + 1 : 0;
    return detail::timeframe_change_periods(*change_state, days, build_partition, series);
}

// The periods of one timeframe, each up to where the next one opens. The run's
// partition begins with the period of its first bar. Before that the schedule
// counts, and its plan stays for the next question.
struct source::PineStrategyHost::CountedPeriods {
    const PineStrategyHost& host;
    const std::string& tf;
    int days;
    std::shared_ptr<TimeframeAggregator::PeriodSource> run, schedule;

    std::optional<SessionPeriod> at(std::int64_t ms) {
        SessionPeriod period{};
        if (run->period_bounds(ms, period.open, period.close)
            || (schedule && schedule->period_bounds(ms, period.open, period.close))) return period;
        schedule = host.counted_periods(tf, days, ms);
        if (schedule && schedule->period_bounds(ms, period.open, period.close)) return period;
        return std::nullopt;
    }
    // The last one that opens before `next`. Trading on a holiday belongs to a
    // later date, so an instant before `next` can still answer with `next`. Days
    // further back it can lie before that day's opening: go on from the answer.
    std::optional<SessionPeriod> before(std::int64_t next) {
        auto ms = next - 1;
        auto period = at(ms);
        while (period && period->open >= next) period = at(ms -= 86'400'000);
        while (period && period->close < next) period = at(period->close);
        return period;
    }
};

bool source::PineStrategyHost::reads_own_days(std::int64_t ms, const std::string& session,
                                              const std::string& tz) const {
    // Hours written in the call never get here. Any other text is no session.
    const bool regular = session == "regular";
    if (!regular && session != "extended") return true;
    const auto& symbol = syminfo_;
    const auto& hours = !regular ? symbol.extended_hours
        : symbol.regular_hours.empty() ? symbol.session : symbol.regular_hours;
    const bool own_zone = tz.empty() || tz == symbol.timezone;
    // Neither are the chart's own hours under one of the two words.
    if (hours.empty() || !native_calendar::kept_calendar(hours, {})
        || (own_zone && hours == symbol.session)) return true;
    // Always-open hours on a symbol that never closes, if both days begin
    // at the same instant.
    if (!own_zone || !continuous_symbol_session(hours) || !continuous_symbol_session(symbol.session))
        return false;
    const auto day = [&](const std::string& argument) {
        return timeframe_time(ms, "D", argument, "", script_tf_, symbol.timezone, symbol.session);
    };
    return day(session) == day("");
}

std::optional<std::int64_t> source::PineStrategyHost::counted_time(
        std::int64_t ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart_tf, std::int64_t steps, bool close) const {
    const int days = multi_day_count(tf);
    if (!days || internal::writes_own_hours(session, tz)) return std::nullopt;
    const auto trading_days = scoped_trading_days(true);
    auto* const state = detail::timeframe_change_state(*this);
    if (!state) return std::nullopt;
    // The hours behind "extended" move both ends of a period, not its dates.
    const bool own = reads_own_days(ms, session, tz);
    if (!own && !(session == "extended" && (tz.empty() || tz == syminfo_.timezone))) return std::nullopt;
    const auto filed = internal::TradingCalendarScope::corrected_day(ms, syminfo_.timezone, syminfo_.session);
    const auto at = filed && filed->carried ? filed->filed_at : ms;
    const auto series = foreign_context_ ? foreign_context_->feed + 1 : 0;
    auto& answers = state->answers;
    auto kept = std::find_if(answers.begin(), answers.end(), [&](const auto& row) {
        return row.series == series && row.days == days && row.steps == steps;
    });
    if (kept == answers.end() || at < kept->asked.open || at >= kept->asked.close) {
        CountedPeriods periods{*this, tf, days, counted_periods(tf, days), nullptr};
        if (!periods.run) return std::nullopt;
        const auto asked = periods.at(at);
        if (!asked) return std::nullopt;
        auto reached = asked;
        if (kept != answers.end() && kept->reached && kept->asked.close == asked->open) {
            reached = periods.at(kept->reached->close);  // one on from the last answer
        } else {
            for (auto k = steps; k > 0 && reached; --k) reached = periods.at(reached->close);
            for (auto k = steps; k < 0 && reached; ++k) reached = periods.before(reached->open);
        }
        if (kept == answers.end()) kept = answers.begin() + state->next_answer++ % answers.size();
        *kept = {series, days, steps, *asked, reached, std::nullopt};
    }
    if (!kept->reached) return na<std::int64_t>();
    static const std::string date = "1D", none;
    const auto opening = [&](std::int64_t open) {
        return own ? open : timeframe_time(open, date, session, tz, date, syminfo_.timezone, syminfo_.session);
    };
    if (!close) return opening(kept->reached->open);
    // On a chart shorter than a day a period closes where the next one opens.
    if (!tf_is_daily_or_higher(chart_tf)) return opening(kept->reached->close);
    if (!kept->last) {
        // The last trading date opens before the next period does.
        CountedPeriods dates{*this, date, 1, counted_periods(date, 1), nullptr};
        const auto last = dates.run ? dates.before(kept->reached->close) : std::nullopt;
        if (!last) return std::nullopt;
        kept->last = last->open;
    }
    return timeframe_time_close(*kept->last, date, own ? none : session, own ? none : tz, date,
                                syminfo_.timezone, syminfo_.session);
}

// A call that wrote its hours itself skips a period of several days, a week or a month if
// no bar opens in it before the hours of its last day end. It is na until the next period
// opens, and shows that one on every bar, with or without such a bar.
// Recorded on TradingView (clock reading).
bool source::PineStrategyHost::shows_text_period(std::int64_t ms, const std::string& tf,
                                                 const std::string& session, const std::string& tz) const {
    const auto unit = session.empty() ? CalendarPeriod::NONE : calendar_period_for(tf);
    if (unit == CalendarPeriod::NONE || (unit == CalendarPeriod::DAY && !multi_day_count(tf))
        || !internal::writes_own_hours(session, tz)) return true;
    auto* const state = detail::timeframe_change_state(*this);
    if (!state) return true;
    const auto series = foreign_context_ ? foreign_context_->feed + 1 : 0;
    const auto& chart = session_timeframe();
    auto& rows = state->text_periods;
    auto kept = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
        return row.series == series && row.chart == chart && row.timeframe == tf
            && row.session == session && row.zone == tz;
    });
    const bool known = kept != rows.end();
    if (known && ms >= kept->period.open && ms < kept->period.close) return kept->shown;
    const auto opening = [&](std::int64_t at) {
        return timeframe_time(at, tf, session, tz, "1", syminfo_.timezone, syminfo_.session);
    };
    const auto next_opening = [&](std::int64_t at) {
        return timeframe_time_close(at, tf, session, tz, "1", syminfo_.timezone, syminfo_.session);
    };
    const auto last_hours_end = [&](std::int64_t at) {
        return timeframe_time_close(at, tf, session, tz, "1D", syminfo_.timezone, syminfo_.session);
    };
    // A live run without a history begins with its own first bar.
    const bool history = !calendar_input().empty();
    // Back to a period whose answer doesn't depend on the one before it. The answers
    // turn with each period on the way there, as no bar opens in any of them.
    bool shown = true, turned = false;
    for (auto bar = ms;; turned = !turned) {
        const auto open = opening(bar), end = last_hours_end(bar);
        const auto latest = bar < end ? bar
            : history ? pine_time_offset(end, 1, "", "", "", 0, false) : na<std::int64_t>();
        shown = !is_na(latest) && latest >= open;
        if (shown) break;
        if (known && kept->period.close == open) {
            shown = !kept->shown;
            break;
        }
        if (is_na(latest) || next_opening(latest) != open) break;
        bar = latest;
    }
    if (turned) shown = !shown;
    if (!known) {
        constexpr auto limit = detail::TimeframeChangeState::kTextPeriods;
        if (rows.size() < limit) rows.emplace_back();
        kept = rows.begin() + state->next_text_period++ % limit;
    }
    *kept = {series, chart, tf, session, tz, {opening(ms), next_opening(ms)}, shown};
    return shown;
}

std::int64_t source::PineStrategyHost::pine_time(
        std::int64_t bar_ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart_tf, const std::string& sym_tz, const std::string& sym_session) const {
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return pine_time(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
    }
    const auto& text = tf.empty() ? chart_tf : tf;
    if (session.empty() && clock_frame(text) != text)
        return internal::TradingCalendarScope::part_open(
            bar_ms, pine_time(bar_ms, clock_frame(text), session, tz, chart_tf, sym_tz, sym_session),
            sym_tz, sym_session);
    // It reads the arguments' errors, and na outside their hours.
    const auto& chart = clock_frame(chart_tf);
    const auto own = pineforge::pine_time(bar_ms, tf, session, tz, chart, sym_tz, sym_session);
    const auto& asked = tf.empty() ? chart : clock_frame(tf);
    if (is_na(own) || sym_tz != syminfo_.timezone || sym_session != syminfo_.session) return own;
    if (!shows_text_period(bar_ms, asked, session, tz)) return na<std::int64_t>();
    // The list of all trading days also says when a daily bar opens that came as one. A bar
    // that the run joins from shorter ones keeps its own opening.
    if (session.empty() && calendar_period_for(asked) == CalendarPeriod::DAY && tf_is_daily_or_higher(chart)
        && !native_aggregates_input_bars()
        && !internal::TradingCalendarScope::corrected_day(bar_ms, sym_tz, sym_session))
        if (const auto day = internal::TradingCalendarScope::listed_bar(bar_ms, asked, sym_tz, sym_session))
            return day->open;
    if (session.empty() && tf_is_monthly(asked) && tf_multiplier(asked) == 1) {
        const auto& hours = calendar_hours();
        if (!hours || hours->dated() || hours->declared_days() || hours->all_day()
            || internal::TradingPeriod::around(bar_ms, sym_tz, sym_session, CalendarPeriod::MONTH, 1))
            return own;

        // Use the same month as timeframe.change. A session before the
        // first scheduled one can trade even when the hours name no days.
        const auto first = internal::session_period_key(bar_ms, sym_tz, sym_session, CalendarPeriod::MONTH);
        const auto mask = hours->trading_days();
        if (!mask || multi_day_detail::includes_date(mask, first)) return own;
        const auto nominal = session_period_open_ms(bar_ms, sym_tz, sym_session, CalendarPeriod::MONTH);
        const auto bars = calendar_input();
        const auto seen = std::lower_bound(bars.begin(), bars.end(), nominal,
            [](const Bar& bar, std::int64_t t) { return bar.timestamp < t; });
        const auto held = seen != bars.end() && seen->timestamp <= bar_ms
            ? internal::session_period_key(seen->timestamp, sym_tz, sym_session, CalendarPeriod::DAY) : first - 1;
        // A stream retains its warmup and the extra dates it has seen since.
        const auto* run = !foreign_context_ && scheduler_.retains_stream() ? detail::held_host_run(*this) : nullptr;
        for (auto date = first; !multi_day_detail::includes_date(mask, date); ++date) {
            if (date == held)
                return session_period_open_ms(seen->timestamp, sym_tz, sym_session, CalendarPeriod::DAY);
            std::int64_t open;
            if (run && run->live_days.find(date, open) && open <= bar_ms) return open;
        }
        return own;
    }
    return counted_time(bar_ms, asked, session, tz, chart, 0, false).value_or(own);
}

std::int64_t source::PineStrategyHost::pine_time_close(
        std::int64_t bar_ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart_tf, const std::string& sym_tz, const std::string& sym_session) const {
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return pine_time_close(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
    }
    const auto& text = tf.empty() ? chart_tf : tf;
    if (session.empty() && clock_frame(text) != text)
        return internal::TradingCalendarScope::part_close(
            bar_ms, pine_time_close(bar_ms, clock_frame(text), session, tz, chart_tf, sym_tz, sym_session),
            sym_tz, sym_session);
    const auto& chart = clock_frame(chart_tf);
    const auto own = pineforge::pine_time_close(bar_ms, tf, session, tz, chart, sym_tz, sym_session);
    const auto& asked = tf.empty() ? chart : clock_frame(tf);
    if (is_na(own) || sym_tz != syminfo_.timezone || sym_session != syminfo_.session) return own;
    if (!shows_text_period(bar_ms, asked, session, tz)) return na<std::int64_t>();
    // Only the hours and the lists end a day. Where its last bars are missing, it ends at the
    // usual time all the same, as recorded on TradingView.
    return counted_time(bar_ms, asked, session, tz, chart, 0, true).value_or(own);
}

// The bars show which listed holidays were traded, and which evening beside a
// weekend where the hours open on both. They are searched once for each symbol
// of a run; a live run adds the days that begin later. The calendar's last
// answers lie beside them. Without a listed date and without two evenings only
// a caller that asks the calendar on every bar (`keep`) needs any of it.
internal::EarlyOpenings* source::PineStrategyHost::early_openings(bool keep) const {
    // Only a comma can leave the evening open. Every bar asks: look for one first.
    if (!keep && syminfo_.session_holidays.empty() && syminfo_.session_corrections.empty()
        && syminfo_.session.find(',') == std::string::npos) return nullptr;
    std::optional<internal::EarlyOpenings>* kept = nullptr;
    if (foreign_context_) kept = &requested_session().openings;
    else if (auto* run = detail::timeframe_change_state(*this)) kept = &run->openings;
    if (!kept) return nullptr;
    if (!*kept) {
        const auto bars = calendar_input();
        const auto& hours = calendar_hours();
        auto& openings = kept->emplace();
        openings.hours = hours ? &*hours : nullptr;
        openings.evenings = hours && native_calendar::opens_both_evenings(*hours)
            && internal::tf_is_shorter_than_day(foreign_context_ ? foreign_context_->tf : input_tf_);
        internal::TradingCalendarScope::find_early_openings(syminfo_, bars.data(), bars.size(), openings);
    }
    return &**kept;
}

internal::TradingCalendarScope source::PineStrategyHost::scoped_trading_days(bool keep) const {
    if (foreign_context_)
        return {nullptr, foreign_context_->dates.get(), &syminfo_, early_openings(keep)};
    return {has_native_daily_feed() ? &chart_day_partition_ : nullptr,
            &symbol_calendar_, &syminfo_, early_openings(keep)};
}

std::optional<std::int64_t> source::PineStrategyHost::due_after(std::int64_t open_ms) const {
    // A trading calendar gives the ends of its days without a next input.
    if (!symbol_calendar_.empty()
        || (syminfo_.session_corrections.empty() && syminfo_.session_holidays.empty())) return std::nullopt;
    const auto* hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
    const auto input = native_calendar::parse_timeframe(input_tf_);
    if (!hours || !input) return std::nullopt;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    // A daily bar can carry a stamp from the break before its session.
    const auto trading_days = scoped_trading_days();
    const auto at = input->is_fixed() ? open_ms
        : session_covered_instant_ms(open_ms, syminfo_.timezone, syminfo_.session);
    const auto slot = native_calendar::interval_containing(*hours, *input, at, memo);
    if (!slot) return std::nullopt;
    constexpr auto any_time = std::numeric_limits<std::int64_t>::max();
    // A listed date can trade on after the usual hours.
    const auto behind = open_ms + native_calendar::fixed_bucket_ms(*input);
    if (behind > open_ms && behind < slot->next_input_open_ms
        && !native_calendar::closed_until(*hours, syminfo_, behind, open_ms, any_time, memo)) return behind;
    return native_calendar::next_open_with_bars(*hours, syminfo_, *input, slot->next_input_open_ms,
                                                open_ms, any_time, memo);
}

std::int64_t source::PineStrategyHost::pine_time_tradingday_calendar(std::int64_t bar_ms) const {
    const auto days = scoped_trading_days();
    // Behind an early close a bar has no trading day, as it has no time("D"). Recorded
    // on TradingView. A bar of a day or longer has one, whatever time it shows.
    if (!tf_is_daily_or_higher(clock_frame(session_timeframe()))
        && days.behind_early_close(bar_ms, syminfo_.timezone, syminfo_.session)) return na<std::int64_t>();
    return days.trading_day_ms(bar_ms);
}

std::size_t source::PineStrategyHost::RequestCallerIds::frozen_numbers() const noexcept {
    return frozen_ ? frozen_->numbers : 0;
}

void source::PineStrategyHost::RequestCallerIds::freeze(
        std::size_t beside, const RequestCallerKey* insert, std::uint64_t caller) {
    retire();
    // Only rows that can no longer grow go to disk.
    const detail::GrowingRows<decltype(runs_)> growing(runs_, beside);
    const auto numbers = other_size() + (insert != nullptr);
    auto total = frozen_size() + (insert != nullptr);
    for (const auto& [first, run] : runs_)
        total += first.kind != input_kind ? 1
            : static_cast<std::uint64_t>(run.last) - static_cast<std::uint64_t>(first.first) + 1;
    while (!merge(total, insert, caller)) {}
    frozen_->numbers = numbers;
    runs_.clear();
}

std::int64_t source::PineStrategyHost::RequestCallerIds::last_before(
        const RequestCallerKey& key, std::int64_t last, const RequestCallerKey* stop) noexcept {
    if (!stop || stop->kind != key.kind || stop->first != key.first || stop->second > last) return last;
    auto same = key;
    same.second = stop->second;
    return same < *stop ? stop->second : stop->second - 1;
}

void source::PineStrategyHost::RequestCallerIds::cut(
        RequestCallerKey& key, Run& run, std::int64_t last) noexcept {
    run.caller = caller_at(key, run, last + 1);
    if (const auto size = run.size()) {
        const auto slots = static_cast<std::uint64_t>(last) + 1 - static_cast<std::uint64_t>(key.second);
        run.set_groups(run.step(), size, (slots + run.place()) % size);
    }
    key.second = last + 1;
}

std::size_t source::PineStrategyHost::adopt_list_limits() {
    auto& consumer = NativeExecutionConsumer::bound(*this);
    consumer.set_usual_list_limits(kScriptListLimits.array_elements,
                                   kScriptListLimits.matrix_elements, kScriptListLimits.map_pairs);
    ::pineforge::detail::show_list_defaults(consumer.list_limits());
    const auto most = consumer.list_limits().array.maximum();
    return most ? most : std::numeric_limits<std::size_t>::max();
}

std::string source::PineStrategyHost::list_limits_receipt() const {
    std::string members;
    const auto name = [&members](const char* kind, const ::pineforge::detail::ListLimit& limit) {
        if (!limit.named()) return;
        members += members.empty() ? "\"" : ",\"";
        members += kind;
        members += "\":" + std::to_string(limit.maximum());
    };
    const auto& limits = NativeExecutionConsumer::bound(*this).list_limits();
    name("array_elements", limits.array);
    name("matrix_elements", limits.matrix);
    name("map_pairs", limits.map);
    return members.empty() ? members : "\"list_limits\":{" + members + "},";
}

}  // namespace pineforge
