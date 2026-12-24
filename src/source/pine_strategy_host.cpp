#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/query_refusal.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/session_time.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>
#include "counted_dates.hpp"
#include "multi_day_periods.hpp"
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
#include "pine_run_failure.hpp"
#include "pine_value_admission.hpp"
#include "pine_value_admit_decl.hpp"
#include "pine_value_admit_risk.hpp"
#include "pine_command_scratch_production.hpp"
#include "pine_memory_plan.hpp"
#include <algorithm>
#include <array>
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

extern "C" int strategy_declares_bar_magnifier() PF_WEAK_STRATEGY_EXPORT;

namespace pineforge {
using namespace source;

namespace {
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
                auto& consumer = detail::run_consumer(host);
                if (consumer.streams_closed_rows(host)) {
                    pf_report_sink_receipt_v1 receipt{};
                    receipt.struct_size = sizeof receipt;
                    receipt.version = 1;
                    host.report_sink_receipt_v1(&receipt);
                    if (!receipt.complete && receipt.count_t > static_cast<std::int64_t>(host.trades_.base()))
                        consumer.seal_closed_rows(host, static_cast<std::size_t>(receipt.count_t));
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
            return host.settings_in_use() ? &detail::timeframe_change_state(host)->next : nullptr;
        }, &PineMemoryPlan::count, &PineMemoryPlan::book
    };
    NativeExecutionConsumer::bound(*this).set_host_cleanup(
        this, hooks, [](void* owner) noexcept {
            static_cast<PineStrategyHost*>(owner)->adapter_.release_run_results();
        });
}

// A symbol by its regular hours alone (has_regular_hours). Its lists name the same dates, each
// with the regular hours of that date, as time("D", "regular") tells them: a day that a list
// shortens ends as much earlier.
struct source::PineStrategyHost::RegularHours {
    RegularHours(const SymInfo& whole, const internal::TradingSessions* whole_days)
        : symbol(whole), calendar(native_calendar::parse_session(whole.regular_hours, whole.timezone,
                                                                 native_calendar::as_written)) {
        symbol.session = whole.regular_hours;
        if (symbol.extended_hours.empty()) symbol.extended_hours = whole.session;
        if (!calendar) return;
        const auto& tz = whole.timezone;
        const internal::TradingCalendarScope lists(nullptr, whole_days, &whole);
        const auto shift = internal::session_trading_date_shift_days(whole.regular_hours);
        const auto day_of = [&](std::int64_t date) -> std::optional<SessionPeriod> {
            static const std::string day = "1D", chart = "1", word = "regular", none;
            const auto at = wall_minute_ms(
                (date - shift) * 1440 + calendar->on_day(date).origin_minutes(), tz);
            const auto open = timeframe_time(at, day, word, none, chart, tz, whole.session);
            if (is_na(open)) return std::nullopt;
            return SessionPeriod{open, timeframe_time_close(at, day, word, none, chart, tz, whole.session)};
        };
        const auto clock = [&](std::int64_t ms) {
            std::tm local{};
            decompose_ms_local(ms, tz, local);
            char text[16];
            std::snprintf(text, sizeof text, "%02d%02d", local.tm_hour, local.tm_min);
            return std::string(text);
        };
        symbol.session_corrections.clear();
        for (const auto& row : whole.session_corrections) {
            const int key = row.first;
            const auto day = day_of(native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100));
            if (day) symbol.session_corrections.emplace_back(key, clock(day->open) + '-' + clock(day->close));
            else symbol.session_holidays.push_back(key);
        }
        if (whole_days)
            for (const auto& row : *whole_days)
                if (const auto day = day_of(internal::session_trading_date(row.second, tz, whole.session)))
                    days.emplace_back(day->open, day->close);
        memo.own_hours(*calendar, symbol.session_corrections);
    }
    // A bar is told by its opening: the hourly one of 09:00 is an early bar beside hours from 09:30
    // on. Behind the close of a short day the late trading begins. Recorded on TradingView.
    DayPart part(std::int64_t ms) const {
        const internal::TradingCalendarScope lists(nullptr, &days, &symbol);
        const auto &tz = symbol.timezone, &hours = symbol.session;
        std::tm local{};
        decompose_ms_local(ms, tz, local);
        const auto listed = internal::TradingCalendarScope::listed_day(
            native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday), tz, hours);
        if (listed && listed->bounds.close <= ms && ms < listed->usual_close) return DayPart::Late;
        if (session_in_market(hours, tz, ms)) return DayPart::Market;
        if (session_in_premarket(hours, tz, ms, {}, symbol.extended_hours)) return DayPart::Early;
        return session_in_postmarket(hours, tz, ms, {}, symbol.extended_hours) ? DayPart::Late : DayPart::Closed;
    }
    SymInfo symbol;
    internal::TradingSessions days;
    std::optional<native_calendar::SessionCalendar> calendar;
    native_calendar::SessionDayMemo memo;
};

struct source::PineStrategyHost::RequestedSession {
    explicit RequestedSession(const SymInfo& symbol)
        : calendar(native_calendar::parse_session(symbol.session, symbol.timezone,
                                                  native_calendar::as_written)) {
        if (calendar) memo.own_hours(*calendar, symbol.session_corrections);
    }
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
    // Where the hours hold more than the regular ones, made on first read.
    std::optional<RegularHours> regular;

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

source::PineStrategyHost::~PineStrategyHost() = default;

bool source::PineStrategyHost::set_realtime_tail(bool on, int horizon_bars) {
    guard_native_mutation("set_realtime_tail");
    write_setting("realtime_tail", [this](bool enabled, int horizon) {
        realtime_tail_ = enabled;
        realtime_tail_horizon_bars_ = horizon;
    }, on, horizon_bars);
    return true;
}

bool source::PineStrategyHost::set_probe_suppress_tail_logic(bool on) {
    guard_native_mutation("set_probe_suppress_tail_logic");
    assign_setting("suppress_tail", probe_suppress_tail_logic_, on);
    return true;
}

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
    staged.account_fx = account_currency_fx_;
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
        // Whoever hands over the whole record names every fact in it.
        supplied_symbol_facts_ = {true, true, true, true, true};
        // A missing declaration uses the handle's step for this call.
        double step = syminfo_.qty_step;
        if (!std::isfinite(step) || step <= 0.0) {
            const auto declared = syminfo_metadata_.find("qty_step");
            step = declared != syminfo_metadata_.end()
                ? declared->second : get_syminfo_metadata("mincontract");
        }
        if (std::isfinite(step) && step > 0.0) qty_step_ = step;
    } else {
        // The last run has gone without some of the days off that it was told (drop_traded_evenings,
        // drop_days_on_file).
        const auto& off = syminfo_.session_holidays;
        auto told = adapter_.staged_.syminfo.session_holidays;
        const auto lacks = [](const auto& list, std::int32_t date) {
            return std::find(list.begin(), list.end(), date) == list.end();
        };
        if (std::any_of(told.begin(), told.end(), [&](std::int32_t date) { return lacks(off, date); })) {
            for (const auto date : off)
                if (lacks(told, date)) told.push_back(date);
            syminfo_.session_holidays = std::move(told);
        }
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
    // Nor has the feed beside them: its rows are laid on the chart bars once, at the beginning.
    if (args.is_stream && aux_security_feed_enabled()) {
        throw coded<std::runtime_error>(
            RunFailureCode::run_mode_unsupported, {{"feature", "stream_symbol_feeds"}},
            "auxiliary request.security feed supports historical runs only");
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
    if (history_ticks_set_aside_) effective.calc_on_every_history_tick = true;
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

    // Only a currency the caller named can match a declared account currency.
    // A script that names no account currency uses the symbol's either way.
    take_account_rates();
    const std::string_view quote = supplied_symbol_facts_.currency
        ? std::string_view(syminfo_.currency) : std::string_view{};
    const auto supplied = supplied_rates();
    const bool unused = (supplied.scalar != 1.0 || !supplied.rates.empty())
        && detail::compiled_account_uses_quote(*this, quote);
    if (unused != unused_rates_.has_value()) {
        // They change places with the run's own rate, which is 1.
        auto other = std::exchange(unused_rates_, {}).value_or(std::pair{1.0, NativeFxCurve{}});
        std::swap(account_currency_fx_, other.first);
        account_currency_fx_timestamps_.swap(other.second.effective_from_ms);
        account_currency_fx_rates_.swap(other.second.account_per_quote);
        if (unused) unused_rates_ = std::move(other);
    }
    StagedConfiguration staged = staged_configuration();

    adapter_.reset_for_run();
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
    // Where this run's work files go, and whether there is such a place, is settled
    // before the run is configured. A refusal here leaves the host ready for another try.
    (void)detail::make_command_scratch_backing(512, CacheCapacity{0});
    adapter_.set_configuration(effective);
    // Capture straight from the installed columns.
    adapter_.stage_values(staged, inputs_,
        account_currency_fx_timestamps_, account_currency_fx_rates_,
        consumer.link_windows(), report_scratch_directory(), scratch_io_policy_for_run());
    adapter_.set_begin_mode(args.is_stream);
    // An exchange can trade in the evening of a day off, as India's do on Diwali. TradingView gives such a
    // date a daily bar of its own. A list of all trading days says itself which dates trade.
    if (!effective_input.empty() && calendar_period_for(effective_input) == CalendarPeriod::NONE
        && symbol_calendar_.empty()) {
        const auto rows = consumer.rows_so_far();
        internal::TradingCalendarScope::drop_traded_evenings(syminfo_, rows.first, rows.second);
        // It can also have a bar of its own for a day off that trades in its hours. That is a trading date then.
        for (const auto& feed : native_security_feeds_)
            if (internal::native_feed_period(feed.tf) == internal::daily_feed_period)
                internal::TradingCalendarScope::drop_days_on_file(syminfo_, feed.bars, rows.first, rows.second,
                                                                  report_scratch_directory());
        staged.syminfo.session_holidays = syminfo_.session_holidays;
    }
    // Rows of days or longer are dated by the list of all trading days. One whose days were named one by one has to
    // stand here for that. The script's run installs it once more, and fails there where a day is missing.
    if (symbol_calendar_days_ >= 0 && calendar_period_for(effective_input) != CalendarPeriod::NONE) {
        symbol_calendar_.clear();
        try {
            symbol_calendar_ = named_symbol_calendar();
        } catch (const std::runtime_error&) {
        }
    }
    // Rows of days or longer that this run joins count for the dates that they name. A chart of days,
    // weeks or months that it joins from shorter rows holds the trading in the hours alone.
    const auto read = consumer.date_rows(syminfo_, symbol_calendar_, effective_input, args.script_tf,
                                         get_syminfo_metadata("closing_prints") > 0);
    projected.bars = read.first;
    projected.n = read.second;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // A row of the feeds beside the chart joins the bar before a close as one of the chart's rows does.
    const auto joined = [this](const ::pineforge::detail::AuxBars& rows, const std::string& timeframe) {
        std::vector<Bar> own;
        const auto length = native_calendar::parse_timeframe(timeframe);
        const auto behind = length && length->is_fixed()
            ? native_calendar::rows_behind_close(rows.data(), rows.size(), *length, syminfo_) : std::nullopt;
        if (behind) {
            own.resize(behind->count);
            behind->copy(rows.data(), rows.size(), own.data());
        }
        return own;
    };
    if (aux_security_feed_enabled()) {
        if (const auto rows = joined(aux_security_bars_, aux_security_input_tf_); !rows.empty()) {
            aux_security_bars_ = {rows.data(), rows.size(), true};
            clear_aux_security_chart_ranges();
        }
    }
    if (aux_security_finer_feed_enabled()) {
        const auto& timeframe = aux_security_finer_feed_->timeframe();
        if (const auto rows = joined(aux_security_finer_feed_->rows(), timeframe); !rows.empty()) {
            auto feed = std::make_shared<AuxFinerFeed>();
            (void)feed->install(rows.data(), static_cast<int>(rows.size()), timeframe);
            aux_security_finer_feed_ = std::move(feed);
        }
    }
#endif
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
        if (projected.n > 0) {
            auto origin = projected.bars[0].timestamp;
            pf_selected_window_config_v1 window{};
            if (NativeExecutionConsumer::selected_window_pending(*this, &window))
                origin = std::min(origin, window.start_ms);
            set_request_data_start(origin);
        } else {
            security_data_start_ms_ = std::numeric_limits<int64_t>::min();
        }
        setup = NativeExecutionConsumer::bound(*this).configure(*this, std::move(spec));
    } catch (...) {
        symbol_feeds_.swap(spec.instrument_feeds);
        throw;
    }
    if (setup.status == NativeSetupStatus::Applied) {
        symbol_feeds_lent_ = static_cast<bool>(names);
        lent_names_ = std::move(names);
        // Its setter has staged the curve for this run, too.
        if (unused_rates_) configure_native_fx_curve({});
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
    history_ticks_set_aside_ = false;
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
    link.most_fills_per_day(risk.max_intraday_filled_orders);
    link.most_units(risk.max_position_size);
}

} // namespace

void source::PineStrategyHost::on_native_run_begin() {
    // Keep the journal window and the driver's chart timing. The driver
    // advances its clock at each stretch instead of at input completion.
    native_acknowledge_events(0);
    // The spec facts the per-bar callbacks read, once for the run (the
    // per-pump state cache, pine_host_reads.hpp).
    detail::take_run_facts(detail::run_consumer(*this), adapter_, adapter_.run_counter_);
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
    apply_link_risk(link_, adapter_.host_risk_config());
    try {
        // The run spec has installed both syminfo fields. Replace the
        // previous run's calendar before the first session flag is read.
        session_flag_calendar_ = native_calendar::parse_session(
            syminfo_.session, syminfo_.timezone, native_calendar::as_written);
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
    // Most runs have nothing to do at the opening of a bar and aren't called there.
    declare_native_bar_open_hook(scheduler_.works_at_opening(*this)
                                 || detail::selected_intents(*this) != nullptr);
    detail::run_consumer(*this).declare_hook(NativeExecutionConsumer::HostHook::Input, true);
    // The link's account looks at every price and measures the curve's rise and fall.
    detail::run_consumer(*this).declare_hook(NativeExecutionConsumer::HostHook::Halt, false);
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
// A listed day trades in all of its windows. Hours that name their days let
// none open on a Sunday evening: the night of a Monday opened on Friday. And
// those that name none leave a Saturday out, of which they file the evening
// ahead with Monday. So the legs are those of the same hours on any day.
// Several entries name the windows of each day themselves.
template<class Visit>
bool visit_symbol_calendar_legs(
        const std::optional<native_calendar::SessionCalendar>& session,
        std::int64_t open, std::int64_t close, Visit visit) {
    if (!session || native_calendar::schedule_at(*session, close - 1).windows().size() <= 1) return false;
    const auto* const hours = session->dated() ? nullptr
        : native_calendar::kept_calendar(session->literal(), session->timezone());
    const auto day = [&] {
        if (!hours) return native_calendar::session_day_at(*session, close - 1);
        const auto any_day = native_calendar::hours_on_any_day(
            *hours, native_calendar::window_calendar_memo(*hours));
        return native_calendar::session_day_at(any_day.calendar, close - 1, any_day.memo);
    }();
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

// The part of a listed day whose bars are counted at `ms`. A long day joins a day off that trades with
// the date behind it, and each date has its own part (date_in_long_day). But a night apart from its
// day part counts for the next date that trades, and the days off between the two make no part.
std::optional<SessionDates::value_type> counted_part(const SessionDates::value_type& day, std::int64_t ms,
                                                     const SymInfo& symbol) {
    const auto date = date_in_long_day(day, ms, symbol.timezone, symbol.session);
    if (date != day && session_grid_policy::night_leg_first(symbol.session, symbol.timezone, ms)) return day;
    return date;
}

// The opening of the next date behind `ms` within such a long day. Nothing in a day of one date.
std::optional<std::int64_t> next_date_in_day(const SessionDates::value_type& day, std::int64_t ms,
                                             const SymInfo& symbol) {
    using Days = internal::TradingCalendarScope;
    auto date = Days::usual_day(ms, symbol.timezone, symbol.session);
    while (date && date->until < day.second) {
        date = Days::usual_day(date->until, symbol.timezone, symbol.session);
        if (date && date->trades_in(day)) return date->from;
    }
    return std::nullopt;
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
    // In the pause of a long day the bars at hand show how the date before it ended.
    const auto part = counted_part(day, last, syminfo_);
    if (!part) return na<std::int64_t>();
    auto grid = *part;
    visit_symbol_calendar_legs(calendar_hours(), part->first, part->second, [&](auto leg) {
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
    struct Taken {
        PineStrategyHost& host;
        ~Taken() {
            host.symbol_calendar_opens_.reset();
            host.symbol_calendar_closes_.reset();
            host.symbol_calendar_days_ = -1;
        }
    } taken{*this};
    // The announcement replaces the calendar: one it cannot install leaves
    // none behind for a later run to read.
    symbol_calendar_.clear();
    symbol_calendar_ = named_symbol_calendar();
}

// The announced days in order, or a failure that names what is missing.
SessionDates source::PineStrategyHost::named_symbol_calendar() const {
    const long long count = symbol_calendar_days_;
    const auto &opens = symbol_calendar_opens_, &closes = symbol_calendar_closes_;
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
    return sessions;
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
        // Each date of a long day has its own bars. The next one opens behind the pause.
        const auto part = counted_part(*it, at, syminfo_);
        if (part) {
            const bool any = visit_symbol_calendar_legs(calendar_hours(), part->first, part->second,
                [&](auto leg) { slot = slot_from(leg); return !slot; });
            if (!any) slot = slot_from(*part);
        }
        if (!slot && part != *it) slot = next_date_in_day(*it, at, syminfo_);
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
    const std::uint64_t input_caller = request_input_caller(context);
    const std::uint64_t chart_caller = input_caller != 0
        ? request_chart_caller_for(context.script_interval.open_ms) : 0;
    PineRequestCallerScope caller_scope(*this, input_caller, chart_caller);
    scheduler_.input(bar, context, *this);
    // Aggregation can deliver leftover input after the last script callback.
    // Refresh the last recorded row (and the continuation snapshot) so the
    // scalar stays the same fold with or without recording.
    if (scheduler_.terminal_source_bar()) capture_script_continuation_hash();
    // Most runs have nothing to do at any other input and aren't called there.
    if (context.input_index == 0 && !scheduler_.gathers_inputs(*this) && !scheduler_.next_input_has_work(*this))
        detail::run_consumer(*this).declare_hook(NativeExecutionConsumer::HostHook::Input, false);
}

NativeStreamMarks source::PineStrategyHost::native_stream_marks() {
    // The driver asks once, after the warmup and before the first live price. History ticks end here.
    if (config_.calc_on_every_history_tick) {
        config_.calc_on_every_history_tick = false;
        history_ticks_set_aside_ = true;
        scheduler_.end_history_ticks();
        adapter_.set_configuration(config_);
    }
    return declares_every_tick() ? NativeStreamMarks::Calculation : NativeStreamMarks::Price;
}

bool source::PineStrategyHost::declares_every_tick() const {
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
            detail::run_consumer(*this).request_open_for(context.coordinate.open_ms));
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
    auto bar = recorded_chart_bar(detail::quiet_reads(*this).chart_open_for(open));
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
    // Each fill lets go of the rows before it. No decision needs the others after this point.
    // They go when they are many, and also when some lie in the journal's work file, because
    // that file goes only as a whole.
    if (detail::quiet_reads(*this).history_exceeds(kept_journal_rows))
        native_acknowledge_events(std::numeric_limits<std::uint64_t>::max());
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
    // The link already counted the fill and named its rows at settlement.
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
    auto next = std::move(held->next);
    held->pending_clamp = false;
    for (const auto& edit : next) edit(nullptr);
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
        history_ticks_set_aside_ = false;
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
// `tighten` hands it to the link, which holds the run's limits. Any other call
// is the host's own setting for the runs to come.
template<class Row, class Set, class Tighten>
void source::PineStrategyHost::declare_risk(Row row, Set set, Tighten tighten) {
    const auto run = detail::quiet_reads(*this);
    if (!run.in_run_begin() && !run.calculating()) {
        const auto kind = detail::PineIntentPayload{row}.index();
        return write_setting({"risk", std::uint64_t{1} << kind}, set, row);
    }
    detail::capture_risk_row(*this, config_, row);
    tighten();
}

void source::PineStrategyHost::set_pine_risk_direction(int direction) {
    declare_risk(detail::IntentRiskDirection{direction},
        [this](const auto& row) { adapter_.set_risk_direction(row.direction); },
        [this, direction] { link_.allow(direction >= 0, direction <= 0); });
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
        [this](const auto& row) { adapter_.set_risk_max_intraday_filled_orders(row.limit); },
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
using internal::sample_index;

double trade_mean(double total, std::size_t count) {
    return count ? total / static_cast<double>(count) : na<double>();
}

// A script reads the size of a trade in the units of its position (recorded). The report keeps
// the size as booked, the double next to its decimal. From 2^50 steps on a division can miss the count. There
// the decimal gives it, as it does for the units in a call, if the count gives the same double again. An open
// lot has its own count (OrderLink::size_at).
double script_size(double booked, const order_action::SizeStep& step) {
    const auto read = [&](order_machine::Steps count) {
        return std::copysign(order_machine::money_units(count, step, step.arithmetic()), booked);
    };
    const double steps = order_action::held_step_count(booked, step);
    if (!(steps < 0x1p50)) {
        const auto size = order_machine::whole_step_size(std::abs(booked), step);
        if (size.steps && size.units == std::abs(booked)) return read(*size.steps);
        if (!(steps <= 0x1p53)) return booked;
    }
    return read(static_cast<order_machine::Steps>(steps));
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
// Only such a lot asks what it has cost.
template<class Sample, class Cost>
ClosedLotExcursion excursion_percent(const Sample& lot, double scale, Cost cost_of) {
    const ClosedLotExcursion own{lot.sampled_max_runup_pct, lot.sampled_max_drawdown_pct};
    if (!std::isnan(own.favorable) && !std::isnan(own.adverse)) return own;
    const double cost = cost_of();
    const double gain = internal::return_percent(lot.max_runup * scale, cost, 0.0);
    const double loss = internal::return_percent(-lot.max_drawdown * scale, cost, 0.0);
    const auto read = [](double percent, double carried) { return std::isnan(percent) ? carried : percent; };
    return {read(own.favorable, std::max({0.0, gain, loss})), read(own.adverse, std::max({0.0, -gain, -loss}))};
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
    auto row = trades_.shown_at(index);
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
    // Without a comment an entry shows its name, whether its lot is closed or still open.
    internal::set_report_text(row, entry_text(row), std::move(row.exit_id), std::move(row.exit_comment));
    row.entry_bar_index -= scheduler_.chart_prefix_bars();
    row.exit_bar_index -= scheduler_.chart_prefix_bars();
    return row;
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
    return read_sample(open_sample(idx), na<double>(), [&](const PyramidEntry& lot) {
        const auto now = marked_lot(lot);
        // Less the fee of an order that would close this lot alone at the current price.
        return now.profit - calc_commission(now.mark, lot.qty);
    });
}

double source::PineStrategyHost::open_trade_size(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry& lot) {
        // A long lot of -2 gives -2 (derived).
        const bool is_long = position_side_ == PositionSide::LONG;
        if (const auto units = link_.size_at(sample_index(idx))) return is_long ? *units : -*units;
        return script_size(is_long ? lot.qty : -lot.qty, link_.sizing_settings().step);
    });
}

double source::PineStrategyHost::closed_trade_size(int idx) const {
    // The same.
    return read_sample(closed_sample_numbers(idx), 0.0, [&](const auto& row) {
        return script_size(row.close.is_long ? row.qty : -row.qty, link_.sizing_settings().step);
    });
}

double source::PineStrategyHost::open_trade_profit_percent(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry& lot) {
        const double mark = marked_lot(lot).mark;
        return order_action::trade_return_percent(
            accounting_price(lot.price), accounting_price(mark), lot.qty,
            position_side_ == PositionSide::LONG, open_entry_commission(lot), calc_commission(mark, lot.qty),
            syminfo_.pointvalue, active_account_currency_fx(), na<double>());
    });
}

double source::PineStrategyHost::closed_return_percent(int idx) const {
    return read_sample(closed_sample_numbers(idx), 0.0, [&](const auto& row) {
        // The report already used the fill's rate. Only a zero return can
        // stand for a missing divisor, which the script reports as missing.
        if (row.pnl_pct != 0) return row.pnl_pct;
        const double value = row.entry_price * row.qty * syminfo_.pointvalue * account_currency_fx_at(row.exit_time);
        return internal::return_percent(0.0, value + row.entry_commission, na<double>());
    });
}

double source::PineStrategyHost::open_trade_max_runup(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry& lot) {
        // The account has the gain of one unit. The list keeps it times the units.
        if (const auto own = link_.excursion_at(sample_index(idx), lot.qty, true)) return *own;
        return order_action::runup_after_fee(
            lot.max_runup / lot.qty * syminfo_.pointvalue * active_account_currency_fx(),
            lot.unit_fee(), lot.qty);
    });
}

double source::PineStrategyHost::open_trade_max_drawdown(int idx) const {
    return read_sample(open_sample(idx), 0.0, [&](const PyramidEntry& lot) {
        if (const auto own = link_.excursion_at(sample_index(idx), lot.qty, false)) return *own;
        return order_action::drawdown_after_fee(
            lot.max_drawdown / lot.qty * syminfo_.pointvalue * active_account_currency_fx(),
            lot.unit_fee(), lot.qty);
    });
}

ClosedLotExcursion source::PineStrategyHost::open_excursion_percent(int idx) const {
    return read_sample(open_sample(idx), ClosedLotExcursion{}, [&](const PyramidEntry& lot) {
        const double scale = syminfo_.pointvalue * active_account_currency_fx();
        return excursion_percent(lot, scale, [&] {
            return lot.price * lot.qty * scale + open_entry_commission(lot);
        });
    });
}

ClosedLotExcursion source::PineStrategyHost::closed_excursion_percent(int idx) const {
    return read_sample(closed_sample_numbers(idx), ClosedLotExcursion{}, [&](const auto& row) {
        return excursion_percent(row, 1.0, [&] {
            return row.entry_price * row.qty * syminfo_.pointvalue
                 * account_currency_fx_at(row.exit_time) + row.entry_commission;
        });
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
    return trade_text(open_sample(idx), [](const PyramidEntry& lot) { return lot.entry_id; });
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
        if (auto comment = trades_.entry_comment_at(i); !comment.empty()) return comment;
        return trades_.entry_id_at(i);
    });
}

std::string source::PineStrategyHost::closed_trade_exit_comment(int idx) const {
    return BacktestEngine::closed_trade_exit_comment(sample_index(idx));
}

LentText source::PineStrategyHost::lend_closed_text(int idx, ClosedText field) const {
    const auto row = closed_sample(idx);
    if (!row) return {};
    auto text = closed_trade_text(*row, field);
    if (field == ClosedText::EntryComment && text.empty()) return closed_trade_text(*row, ClosedText::EntryId);
    return text;
}

LentText source::PineStrategyHost::open_trade_entry_comment_text(int idx) const {
    const auto* lot = open_text_lot(idx);
    if (!lot) return {};
    if (!lot->entry_comment.empty()) return LentText(lot->entry_comment);
    // A lot that a close has opened has the name of that close. Any other leaves this empty.
    std::string name;
    link_.label_opening(sample_index(idx), name);
    return name.empty() ? LentText(lot->entry_id) : LentText::copy_of(name);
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

// Use the ledger indices before the chart origin adjustment. An observed
// print can be later than the open even for the first fill of a bar.
std::int64_t source::PineStrategyHost::open_trade_entry_time(int idx) const {
    return trade_time(open_sample(idx), [&](const PyramidEntry& lot) {
        return link_.fill_bar_open(lot.entry_bar_index, lot.time);
    });
}

std::int64_t source::PineStrategyHost::closed_entry_bar_time(int idx) const {
    return trade_time(closed_sample_numbers(idx), [&](const auto& row) {
        return link_.fill_bar_open(row.entry_bar_index, row.entry_time);
    });
}

std::int64_t source::PineStrategyHost::closed_exit_bar_time(int idx) const {
    return trade_time(closed_sample_numbers(idx), [&](const auto& row) {
        return link_.fill_bar_open(row.exit_bar_index, row.exit_time);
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
    // text; the link gives it the trade's name once that ticket is.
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

// A stream retains only the warmup rows. Remember each bar that a request takes
// from warmup on, even if the expression doesn't ask for flags on it.
void source::PineStrategyHost::note_requested_bar(const RequestDeliveryFrame& frame) {
    if (!scheduler_.retains_stream() || frame.delivery.replay) return;
    auto& session = chart_clock_.request;
    if (!session) session = std::make_shared<RequestedSession>(syminfo_);
    session->publish(frame);
}

void source::PineStrategyHost::DeliveryStack::push(PineStrategyHost& host,
                                                   const RequestDeliveryFrame& frame) {
    host.note_requested_bar(frame);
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
thread_local bool source::detail::force_static_delivery_setter_for_test = false;
#endif

// The input asks most often, and its row stands in front. A request often asks many times, and
// then the one behind it asks.
std::size_t source::PineStrategyHost::RequestCallerIds::position(
        const RequestCallerKey& key) const noexcept {
    if (rows_.empty()) return 0;
    const auto next = last_ + 1 < rows_.size() ? last_ + 1 : 1;
    for (const auto at : {std::size_t{0}, last_, next})
        if (at < rows_.size() && rows_[at].key.kind == key.kind && rows_[at].key.first == key.first) return at;
#ifndef NDEBUG
    ++detail::request_caller_lookups_for_test;
#endif
    const auto at = std::lower_bound(rows_.begin(), rows_.end(), key,
        [](const Row& row, const RequestCallerKey& sought) {
            return row.key.kind != sought.kind ? row.key.kind < sought.kind : row.key.first < sought.first;
        });
    return static_cast<std::size_t>(at - rows_.begin());
}

std::optional<std::uint64_t> source::PineStrategyHost::RequestCallerIds::find(
        const RequestCallerKey& key) const noexcept {
    const auto at = position(key);
    if (at == rows_.size() || !(rows_[at].key == key)) return std::nullopt;
    return rows_[at].caller;
}

auto source::PineStrategyHost::RequestCallerIds::row(const RequestCallerKey& key) -> Row& {
    const auto at = position(key);
    if (at == rows_.size() || rows_[at].key.kind != key.kind || rows_[at].key.first != key.first) {
#ifndef NDEBUG
        ++detail::request_caller_insertions_for_test;
#endif
        rows_.insert(rows_.begin() + static_cast<std::ptrdiff_t>(at), Row{key});
        ++generation_;
    }
    if (at != 0) last_ = at;
    return rows_[at];
}

auto source::PineStrategyHost::RequestCallerIds::place(
        const RequestCallerKey& key) const noexcept -> Place {
    const auto at = position(key);
    if (at == rows_.size() || !(rows_[at].key == key)) return {};
    return {at, generation_};
}

std::uint64_t source::PineStrategyHost::request_caller_id(
        const RequestCallerKey& key) {
    auto& row = request_caller_ids_.row(key);
    if (row.caller == 0 || !(row.key == key)) row = {key, request_next_caller_++};
    return row.caller;
}

auto source::PineStrategyHost::find_chart_caller(std::int64_t open_ms) const noexcept
        -> const RequestChartCaller* {
    for (const auto& row : request_chart_callers_)
        if (row.open_ms == open_ms) return &row;
    return nullptr;
}

// Two bars are enough for all who ask. The bar at work is asked for by its inputs, by its
// script, each time that runs, and by the requests that end a bar of theirs behind it. The
// first input of the next bar can come before that script, and it takes the number of its bar.
// So the script finds its own bar one place from the end. The list goes by time, and a bar that
// takes its number late still stands before the ones behind it.
auto source::PineStrategyHost::record_chart_caller(
        std::int64_t open_ms, int interval, int input, std::int64_t close_ms)
        -> RequestChartCaller& {
    auto& rows = request_chart_callers_;
    auto at = rows.end();
    while (at != rows.begin() && std::prev(at)->open_ms >= open_ms) --at;
    if (at != rows.end() && at->open_ms == open_ms) {
        at->input_interval_index = input;
        at->close_ms = close_ms;
        return *at;
    }
    const RequestChartCaller row{open_ms, request_next_caller_, interval, input, close_ms};
    if (rows.size() < kept_chart_callers) {
        at = rows.insert(at, row);
    } else {
        // The oldest goes. A bar older than all of them takes its place.
        if (at != rows.begin()) at = std::move(std::next(rows.begin()), at, rows.begin());
        *at = row;
    }
    ++request_next_caller_;
    return *at;
}

std::uint64_t source::PineStrategyHost::request_chart_caller_for(
        std::int64_t script_open_ms) const noexcept {
    const auto* row = find_chart_caller(script_open_ms);
    return row ? row->caller : 0;
}

std::uint64_t source::PineStrategyHost::input_and_chart(
        int index, std::int64_t input_ms, std::int64_t open, std::int64_t end,
        int interval, bool tick) {
    record_chart_caller(open, interval, index, end);
    return request_caller_id({1, 0, index, input_ms, static_cast<std::uint64_t>(tick ? interval : open)});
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
    auto& row = record_chart_caller(context.script_interval.open_ms, at.interval_index,
                                    at.input_interval_index,
                                    context.script_interval.last_traded_close_ms);
    row.interval_index = at.interval_index;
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
    for (const auto& row : request_chart_callers_)
        if (row.caller == request_active_chart_caller_)
            return {row.caller, row.open_ms, row.close_ms, false, &script_tf_};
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
    if (const auto slot = delivery.requested_slot; delivery.caller_valid && slot >= 0)
        body_caller = request_caller_id(
            {5, sec_id, slot, static_cast<std::int64_t>(detail::run_phase(*this))}); // static body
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
    request_chart_callers_.clear();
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

// Whether whole `rows` can't fill the periods of a request that isn't finer than they are. A week doesn't end with a
// month, nor do several days. And a request for several days counts trading days, of which a week with a day off holds
// fewer.
bool rows_miss_periods(const native_calendar::Timeframe& rows, const native_calendar::Timeframe& requested) {
    using Pairing = native_calendar::TimeframePairing;
    switch (native_calendar::compatibility(rows, requested).pairing) {
    case Pairing::IndivisibleFixed:
    case Pairing::ScriptFiner:
        return true;
    case Pairing::CalendarToCalendar:
        return rows.unit() != native_calendar::TimeframeUnit::Day || rows.count() > 1;
    default:
        return false;
    }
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

void source::PineStrategyHost::bind_runtime_security_cursor(
        PineRuntimeSecurityCursor& cursor, const std::string* rows) const {
    cursor.timezone = syminfo_.timezone;
    cursor.session = syminfo_.session;
    cursor.requested_ = native_calendar::parse_timeframe(cursor.timeframe);
    cursor.seconds_ = internal::tf_to_clock_seconds(cursor.timeframe);
    cursor.period_ = calendar_period_for(cursor.timeframe);
    if (calendar_period_for(cursor.chart_timeframe) == CalendarPeriod::NONE)
        cursor.chart_seconds_ = internal::tf_to_clock_seconds(cursor.chart_timeframe);
    if (rows)
        cursor.aggregator = {cursor.timeframe, *rows, cursor.timezone, cursor.session, native_calendar::as_written};
    cursor.aggregator.set_week_count(internal::WeekCount::each_year);
    const auto stamps = row_stamps();
    cursor.aggregator.set_row_stamps(stamps);
    // A chart bar of several days holds the days that end in it. A request of the same length has the same ones.
    cursor.aggregator.set_days_by_own_date(
        stamps == internal::RowStamps::own_close && is_chart_timeframe(cursor.timeframe));
    apply_request_calendar(cursor.aggregator);
    install_trading_periods(cursor.aggregator, cursor.timeframe);
    install_official_periods(cursor);
    // The generated evaluator invokes feed before opening its callback's TLS
    // scope. Bind the real owner for the entire cursor/feed/read lifetime.
    cursor.request_owner_ = const_cast<PineStrategyHost*>(this);
    cursor.request_run_ = adapter_.run_counter_;
}

source::PineRuntimeSecurityCursor source::PineStrategyHost::make_runtime_security_cursor(
        const std::string& selected, bool lookahead, bool gaps, bool lower_array,
        bool heikinashi, double count) const {
    if (foreign_context_) {
        const ChartContext chart(*const_cast<PineStrategyHost*>(this));
        return make_runtime_security_cursor(selected, lookahead, gaps, lower_array, heikinashi, count);
    }
    require_input_timeframe(input_tf_);
    require_security_timeframe(selected, lower_array ? "security_lower_tf" : "security");
    const std::string timeframe = runtime_security_timeframe(selected);
    if (!native_calendar::parse_timeframe(timeframe)) {
        const char* api = lower_array ? "request.security_lower_tf" : "request.security";
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_invalid, {{"api", api}},
            std::string(api) + ": invalid timeframe literal '" + timeframe + "'");
    }
    PineRuntimeSecurityCursor cursor;
    cursor.timeframe = timeframe;
    const auto* const calling = calling_request();
    const bool inside = calling != nullptr;  // in another request's expression
    cursor.chart_timeframe = calling_timeframe();
    cursor.lookahead_on = lookahead;
    cursor.gaps_on = gaps;
    cursor.lower_array = lower_array;
    cursor.heikinashi = heikinashi;
    const int requested_seconds = internal::tf_to_clock_seconds(timeframe);
    if (hears_of_unnamed_day(calendar_period_for(timeframe))) {
        chart_clock_.picked_days = true;
        warn_of_unnamed_day();
    }
    // A calling month has its nominal width, as timeframe.in_seconds gives it.
    const int chart_seconds = tf_to_seconds(cursor.chart_timeframe);
    const bool beside_chart = !inside && reads_feed_beside_chart(timeframe, false);
    const std::string& rows_tf = inside ? runtime_request_rows(timeframe, lookahead)
        : beside_chart ? security_input_tf_ : input_tf_;
    const int row_seconds = internal::tf_to_clock_seconds(rows_tf);
    cursor.no_loaded_bars = finer_timeframe(timeframe, rows_tf);
    // Inside another request an array takes the bars that end in the outer one, also
    // those that last longer. On the chart the rows of a chart bar are counted.
    const bool larger = lower_array && larger_timeframe(timeframe, cursor.chart_timeframe);
    if (larger || (lower_array && !inside && finer_timeframe(cursor.chart_timeframe, timeframe))) {
        const bool enclosed = larger && &calling_timeframe() != &script_tf_;
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_unsupported,
            {{"reason", "lower_tf_not_finer_than_script"}, {"script_tf", script_tf_}},
            enclosed ? "request.security_lower_tf: requested timeframe '" + timeframe + "' must not be larger than '"
                    + cursor.chart_timeframe
                    + "', the timeframe of the request around it. The unit decides before the number."
                : std::string("request.security_lower_tf: requested timeframe must be finer than the chart timeframe"));
    }
    // Rows of the requested timeframe itself need no grouping. Days, weeks and
    // months take rows in minutes by the calendar all the same.
    const bool grouped = !cursor.no_loaded_bars && !internal::same_timeframe(timeframe, rows_tf)
        && (requested_seconds <= 0 || requested_seconds != row_seconds
            || (!lower_array && internal::joined_by_calendar(timeframe, rows_tf)));
    if (inside && rows_tf != input_tf_) cursor.finer_rows_ = &rows_tf;
    // A row can end behind the calling bar when it lasts longer or, within a day, does not
    // divide it. A request that the rows do not divide either keeps them whole, as that bar does.
    // The bar of another symbol can end at any time.
    const int width = tf_to_seconds(rows_tf);
    const bool exact = row_seconds > 0 && requested_seconds % row_seconds == 0;
    const bool of_other = inside && !is_na(calling->end_ms);
    cursor.rows_outlast_ = of_other || (inside && width > 0 && chart_seconds > 0
        && (width > chart_seconds || (exact && chart_seconds < kSecPerDay && chart_seconds % width != 0)));
    bind_runtime_security_cursor(cursor, !grouped ? nullptr
        : inside || beside_chart ? &rows_tf : &runtime_request_rows(timeframe, lookahead));
    // The chart's own bars are those that the script runs on (chart_bars_asked_for).
    const bool chart_bars = is_chart_timeframe(timeframe) && !heikinashi && !lower_array;
    cursor.first_bar_ms = first_of_last_bars({*this, -1, timeframe, cursor.aggregator, 0, 0}, chart_bars ? 0 : count);
    // The chart's clock doesn't tell which of these bars lie in one of another symbol.
    cursor.request_selection_enabled = lookahead && !gaps && !lower_array
        && !heikinashi && !cursor.no_loaded_bars && !of_other;
    cursor.request_instance = request_next_runtime_instance_++;
    // Generated code builds the cursor inside the context service, which knows the
    // site. It gets the warnings a registered request gets when the run starts.
    const auto site = runtime_contexts().creating_template();
    if (site && !reads_file_alone(cursor) && (cursor.no_loaded_bars || !lower_array)) {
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
            } else if (input && rows_miss_periods(*input, *cursor.requested_)
                       && !(cursor.requested_->is_calendar() && prices_on_file(timeframe))) {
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
    const auto* const calling = calling_request();
    const bool inside = calling || foreign_context_;  // in another request's expression
    const bool replays = service.active_context().serial != 0;
    if (!inside && replays) return service.callback_frontier();
    // A lazy seal may calculate the preceding chart bar after the next input
    // was admitted. Its timestamp is not part of that chart bar's frontier.
    auto end = foreign_context_ ? time_close() : calling_inputs_end(&input_tf_);
    if (!inside) {
        // A chart bar made from shorter rows also holds those behind the close, up to where the
        // next one opens. A week holds a weekend date's.
        const auto chart = native_aggregates_input_bars() && !is_na(end)
            ? detail::run_consumer(*this).script_calendar_interval(end) : std::nullopt;
        if (chart && chart->open_ms < end) end = chart->next_period_open_ms;
        return service.frontier_before(end);
    }
    // Hours that don't hold the outer bar give it no end. One that was made during the run then goes up to the
    // row that it comes with, not to a later one that this row has waited for. Any other has its first row.
    if (calling && end <= calling_open_ms(*calling)) {
        const auto* const asks = request_delivery_stack_.empty() ? nullptr : &request_delivery_stack_.back();
        const auto* const made = asks ? asks->runtime_cursor : nullptr;
        if (replays) {
            const auto come = service.callback_frontier();
            return made ? std::min(come, service.frontier_before(made->prior_input + 1)) : come;
        }
        if (asks) end = std::max(end, asks->body_open_ms + 1);
    }
    // A request inside another one reads the rows of that one's bar. With lookahead, and in one
    // of another symbol, some of them come later. A chart bar before the forming one does not
    // know the forming one's.
    const auto input = scheduler_.retained_input();
    const auto accepted = service.accepted_frontier();
    if (historical_tail_enabled() && accepted && accepted < input.size()) {
        const auto forming = detail::run_consumer(*this).script_calendar_interval(input.back().timestamp);
        if (forming && input[accepted - 1].timestamp < forming->open_ms) end = std::min(end, forming->open_ms);
    }
    return service.frontier_before(end);
}

bool source::PineRuntimeSecurityCursor::changes_chart_cell(std::int64_t from, std::int64_t to) {
    const auto asked = [&] {
        return internal::timeframe_changes(from, to, chart_timeframe, timezone, session);
    };
    if (!request_owner_ || chart_seconds_ <= 0) return asked();
    // One answer of the hours holds the cells of all chart bars up to their next edge.
    const auto mark = internal::TradingCalendarScope::mark(request_owner_->symbol_calendar_);
    auto& cells = chart_.cells;
    if (mark.generation && chart_.mark == mark && cells.holds(from) && cells.holds(to))
        return cells.at(from).open != cells.at(to).open;
    const bool changes = asked();
    chart_.mark = mark;
    (void)session_intraday_bucket_end_ms(to, chart_seconds_, timezone, session, cells);
    return changes;
}

void source::PineRuntimeSecurityCursor::feed(
        const RuntimeContextEvent& event, const Delivery& deliver,
        const std::function<void()>& begin_chart) {
    feed_row(event, deliver, begin_chart, false);
}

void source::PineRuntimeSecurityCursor::feed_row(
        const RuntimeContextEvent& event, const Delivery& deliver,
        const std::function<void()>& begin_chart, bool waited, bool trades) {
    const native_calendar::CalendarUse use(calendar_, session, timezone);
    PineStrategyHost* const owner = request_owner_
        && request_owner_->request_cursor_is_current(*this) ? request_owner_ : nullptr;
    if (owner && owner->foreign_context_ && !other_) {
        const PineStrategyHost::ChartContext chart(*owner);
        return feed_row(event, deliver, begin_chart, waited, trades);
    }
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
    const auto deliver_one = [&](const Bar& made, bool complete) {
        if (owner == nullptr) {
            internal::AmbientEmaSeedingScope warmup(nullptr, true);
            deliver(made, complete);
            return;
        }
        PineRequestCallerScope caller_scope(*owner, caller, chart_caller);
        const auto stamp = other_ ? made.timestamp : owner->chart_stamp(timeframe, made.timestamp);
        Bar bar = made;  // as the script sees it
        bar.timestamp = owner->shown_time(timeframe, made.timestamp, stamp);
        PineRequestDelivery facts;
        facts.caller_valid = parent.caller != 0;
        facts.actual_complete = complete;
        facts.caller = caller;
        facts.requested_slot = requested_index;
        // Timestamps only check that this real completed slot belongs to the
        // active body; identity comes from instance + source parent/body/phase.
        // Catch-up from older bodies and a previous bucket's boundary tail
        // still execute CURRENT/TA/history, but cannot replace SELECTED.
        // By the hours alone the nights ahead of a Saturday and behind it can both count
        // for Monday. Where the run's list names the Saturday, the first one is its own.
        const auto in_a_listed_day_before = [&] {
            if (other_ || made.timestamp >= parent.open_ms
                || calendar_period_for(*parent.timeframe) != CalendarPeriod::DAY) return false;
            const auto* const opened = dated_session(owner->symbol_calendar_, parent.open_ms);
            const auto* const its = opened ? dated_session(owner->symbol_calendar_, made.timestamp) : nullptr;
            return its && its != opened;
        };
        const bool belongs_to_parent = facts.caller_valid
            && (parent.requested_body
                ? parent.timeframe != nullptr
                    && !internal::timeframe_changes(parent.open_ms, made.timestamp, *parent.timeframe,
                                                    timezone, session)
                    && !in_a_listed_day_before()
                : stamp >= parent.open_ms && stamp < parent.close_ms);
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
            PineRequestDeliveryScope delivery_scope(*owner, *this, facts, made.timestamp);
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
        return lookahead_on && (PineStrategyHost::longer_timeframe(timeframe, chart_timeframe)
            || (owner && chart_timeframe == owner->script_tf_ && owner->longer_than_chart(timeframe)));
    };
    const auto* const calling = owner ? owner->calling_request() : nullptr;
    // While trades come for a running bar, the one before it can come again with each.
    const bool by_trades = calling || (!completed_only && owner && owner->scheduler_.input_is_observed_ticks());
    // A longer bar that opens behind this is left to the next chart bar (last_period_open).
    auto last_opening = std::numeric_limits<std::int64_t>::max();
    // Whether an early close has ended the requested bar of this row before it came.
    const auto comes_late = [&] {
        if (!owner || lower_array || other_) return false;
        const auto its = owner->late_request_bar(aggregator, timeframe, event.bar.timestamp, lookahead_on);
        return its && its->takes(event.bar.timestamp) && its->ended_early();
    };
    std::optional<std::int64_t> asks;  // the stamp of the chart bar whose rows a feed beside it brings
    const auto publish = [&](Bar bar, bool complete, bool shown = true) {
        if (!complete && completed_only) return;
        if (owner && !other_) {
            if (!lower_array && !owner->reads_beside_file(*this, bar)) return;
            // An array keeps the prices of its rows. Those of the exchange's own bar are not known yet while
            // one of a live run or of a forming tail still trades.
            if (!lower_array && (complete || !(owner->historical_tail_enabled() || owner->scheduler_.retains_stream())))
                owner->take_official_prices(*this, bar);
            if (!complete && last_opening != std::numeric_limits<std::int64_t>::max()
                && owner->shown_while_forming(aggregator, bar.timestamp) > last_opening) return;
            bar.timestamp = owner->shown_opening(period_, bar.timestamp);
        }
        if (bar.timestamp > last_opening) return;
        if (owner && lower_array && !other_ && owner->behind_days_close(
                timeframe, bar.timestamp, asks.value_or(chart_open),
                [&](std::int64_t at) { return owner->array_row_from(timeframe, at); })) {
            // It comes before the next chart bar opens, or a script would put it into its array.
            // Inside another request one from behind an early close comes ahead of the next outer
            // bar's own elements, which begin the array anew. A print at a close comes at once.
            if (!waited && (!calling || (bar.timestamp >= owner->calling_open_ms(*calling)
                                         && owner->passed_early_close(bar.timestamp)))) return;
            shown = false;
        }
        if (by_trades && bar.timestamp < slot_open) return;
        slot_new = bar.timestamp != slot_open;
        // The warmup of a live run can have read this period to its end already. A row that comes
        // late gives the same bar out again, with the opening that its Heikin-Ashi bar had. So does a
        // bar that goes on behind its end, as a week with a Saturday that nobody told.
        if (!slot_new && last_request_delivery.actual_complete) {
            if (complete && !comes_late()) return;
            ha_close = ha_open;
        }
        // Nothing says again that such a bar is over. The next one takes it as it was shown last.
        if (slot_new && ha_seeded && requested_index >= 0 && !last_request_delivery.actual_complete && owner
            && owner->scheduler_.retains_stream()) {
            ha_open = (ha_open + ha_close) / 2;
            ha_close = latest_close;
        }
        slot_open = bar.timestamp;  // also of a bar before the first one it reads
        if (heikinashi)
            PineStrategyHost::apply_heikin_ashi(bar, complete, ha_seeded, ha_open, ha_close);
        if (bar.timestamp < first_bar_ms || (owner && owner->behind_last_bars(bar.timestamp, first_bar_ms))) return;
        if (slot_new) { ++requested_index; previous_close = latest_close; slot_chart = chart_open; }
        latest_close = bar.close;
        ta::BarContextScope context(requested_index, 0, previous_close);
        deliver_one(bar, complete && shown);
        if (lower_array && shown) ++sub_bar_index;
        // With gaps on only the chart bar that takes a longer period first has its value, also where
        // a late row gives the same bar out again.
        if (gaps_on && slot_chart != chart_open && (longer() || (completed_only && !slot_new))) begin();
    };
    // Every bar of another symbol's feed is complete. Of an array, those before
    // the bar that asks only move the expression's history on.
    const auto publish_other = [&](const Bar& bar, bool shown) { publish(bar, true, shown); };
    const bool beside_chart = owner && owner->reads_feed_beside_chart(timeframe, lookahead_on);
    // An array goes by the first row of the chart bar (behind_days_close), and so does lookahead.
    const auto held_back = [&](std::int64_t row_ms, std::int64_t opened) {
        return owner->waits_for_chart_bar(*this, row_ms,
            lower_array || lookahead_on ? std::optional(opened) : std::nullopt);
    };
    // The last rows of the chart bar before, where they have waited (waits_for_chart_bar). That one
    // opened with the row at `opened`.
    const auto feed_waiting = [&](std::int64_t opened) {
        if (waited || no_loaded_bars || beside_chart
            || prior_input == std::numeric_limits<std::int64_t>::min()
            || !held_back(prior_input, opened)) return;
        const auto& rows = owner->runtime_contexts();
        auto first = event.index;
        for (; first > 0; --first)
            if (const auto row = rows.row(first - 1); !row || !held_back(row->timestamp, opened)) break;
        for (; first < event.index; ++first)
            feed_row({*rows.row(first), first, event.frontier}, deliver, begin_chart, true);
        waited = true;
        if (lower_array && aggregator.has_pending_bucket())
            publish(aggregator.complete_pending_bucket().bar, true);
        waited = false;
    };
    // Those of the chart bar at this place in a feed beside the chart, and whether there were any.
    const auto feed_waiting_beside = [&](std::uint64_t place, const Delivery& take) {
        asks = owner->request_chart().rows[place].timestamp;
        waited = true;
        const bool came = owner->feed_rows_beside_chart(*this, place, take, true);
        waited = false;
        asks.reset();
        return came;
    };
    // Where no row serves it, the exchange's own bars of its timeframe can.
    const bool from_file = owner && owner->reads_file_alone(*this);
    // A chart bar that was handed in and has no input brings no row. It comes before the next row,
    // or with its own calculation, where the event behind the rows asks for it.
    if (owner && !calling && !parent.requested_body && !owner->foreign_context_) {
        if (!other_ && !from_file && requested_index < 0
            && prior_input == std::numeric_limits<std::int64_t>::min())
            owner->feed_earlier_official_bars(*this, publish);
        const auto& run = NativeExecutionConsumer::bound(*owner);
        const auto until = event.has_row ? event.bar.timestamp : owner->current_bar_.timestamp + 1;
        for (auto open = run.chart_only_after(chart_open); open && *open < until;
             open = run.chart_only_after(*open)) {
            if (other_) {
                owner->feed_other_symbol(*this, *open, true, begin, publish_other);
                continue;
            }
            if (from_file) {
                owner->feed_from_file(*this, *open, true, begin, publish);
                continue;
            }
            if (const auto limit = lookahead_on ? owner->last_period_open(timeframe, *open) : std::nullopt)
                last_opening = *limit;
            // What has waited on the chart bar before comes first.
            feed_waiting(chart_open);
            const auto opened = beside_chart && !no_loaded_bars ? owner->chart_bars_.lower_bound_time(*open + 1) : 0;
            if (opened > 1) feed_waiting_beside(opened - 2, publish);
            owner->feed_chart_only_bar(*this, *open, begin, publish);
            last_opening = std::numeric_limits<std::int64_t>::max();
        }
    }
    if (other_) {
        // The bar of another request can ask without a new row.
        if (owner && (event.has_row || owner->running_request()))
            owner->feed_other_symbol(*this, event.bar.timestamp, false, begin, publish_other);
        return;
    }
    if (from_file) {
        if (event.has_row) owner->feed_from_file(*this, event.bar.timestamp, false, begin, publish);
        return;
    }
    const auto previous_input = prior_input;
    if (!event.has_row && !calling) {
        // With lookahead a script reads a requested bar while it trades, so it has the running row, too.
        const auto* const row = owner && !completed_only && !beside_chart ? owner->trading_row() : nullptr;
        if (row) feed_row({*row, event.index, event.frontier}, deliver, begin_chart, false, true);
        return;
    }
    // Whether rows at these times lie in different bars of the chart.
    const auto leaves_chart_bar = [&](std::int64_t from, std::int64_t to) {
        if (owner && !parent.requested_body && chart_timeframe == owner->script_tf_) {
            // Each input is a chart bar, or the run cuts them. An input can start a new day or
            // week inside one that holds several days or a holiday's trading and the next day.
            const auto& run = NativeExecutionConsumer::bound(*owner);
            const auto& frame = owner->chart_clock_.frame;
            const bool of_days = frame && frame->is_calendar();
            // A late row can open a chart bar within the length of the one that ended with the hours.
            if (!run.joins_input() && (of_days || to == owner->current_bar_.timestamp)) return true;
            // The exchange's own bar can open a day later than the hours do. A request counts its bars from
            // there, but those of a chart that the run joins count from the hours.
            const bool opens_late = run.joins_input() && !owner->chart_day_partition_.late_opens.empty();
            if (of_days || opens_late) {
                const auto before = run.script_calendar_interval(from);
                const auto now = run.script_calendar_interval(to);
                if (before && now) return before->open_ms != now->open_ms;
                if (of_days) return owner->tf_change(from, to, chart_timeframe, timezone, session);
            }
        }
        return changes_chart_cell(from, to);
    };
    // The bar of another request calls the ones inside it. It can hold several days,
    // begin inside a row or bring none. The event behind the rows opens it then.
    const auto calling_open = calling ? owner->calling_open_ms(*calling) : 0;
    const bool opens = calling
        ? chart_open < calling_open && (!event.has_row
            || session_covered_instant_ms(event.bar.timestamp, timezone, session) >= calling_open)
        : prior_input == std::numeric_limits<std::int64_t>::min()
            || (prior_input != event.bar.timestamp && leaves_chart_bar(prior_input, event.bar.timestamp));
    const auto before = chart_open;
    const auto open_chart_bar = [&] {
        chart_open = event.has_row ? event.bar.timestamp : calling_open;
        if (calling) chart_open = std::max(chart_open, calling_open);
        sub_bar_index = 0;
        begin();
    };
    // With lookahead a chart bar that has no requested bar at its opening shows the last one before
    // it, also with gaps on. That one can be among the rows that have waited, so it is not cleared.
    if (opens && !completed_only) open_chart_bar();
    bool waits = false;
    if (owner && !calling && !waited && !no_loaded_bars && !beside_chart) {
        const auto& rows = owner->runtime_contexts();
        // It has to be there when its turn comes.
        const auto read = [&](std::uint64_t index, std::int64_t stamp) {
            const auto row = rows.row(index);
            return row && row->timestamp == stamp;
        };
        // With lookahead the rows of one chart bar are asked about before those of the next one
        // (FirstBar). Behind one that waits all the others wait, too.
        if (opens && !completed_only) feed_waiting(before);
        waits = held_back(event.bar.timestamp, opens ? event.bar.timestamp : chart_open)
            && (trades || read(event.index, event.bar.timestamp));
        // Those that have waited come before the next chart bar opens, or before a later row of
        // their own one, which can hold several days. There those of an array don't come at all.
        if (completed_only && (opens || !(waits || lower_array))) feed_waiting(before);
    }
    if (opens && completed_only) open_chart_bar();
    if (event.has_row) prior_input = event.bar.timestamp;
    // With lookahead the first row that waits shows that the requested bar before it is over, also
    // where that one lacks its last rows (feed_request_row).
    if (waits && !completed_only && aggregator.has_pending_bucket())
        publish(aggregator.complete_pending_bucket().bar, true);
    if (no_loaded_bars || waits) return;
    if (calling) return owner->feed_inner_request(*this, event, publish);
    if (owner && !beside_chart && owner->request_input_excluded(*this, event.bar.timestamp)) return;
    if (beside_chart) {
        // The rows lie by chart bar. An input brings those of every chart bar that opened
        // since the input before it: a chart bar can have no finer input of its own.
        const auto chart = owner->request_chart().rows;
        const auto first = std::upper_bound(chart.begin(), chart.end(), previous_input,
            [](std::int64_t at, const Bar& row) { return at < row.timestamp; });
        const Delivery take = publish;
        for (auto bar = first; bar != chart.end() && bar->timestamp <= event.bar.timestamp; ++bar) {
            const auto place = static_cast<std::uint64_t>(bar - chart.begin());
            if (bar != first && !completed_only) begin();
            const bool came = place > 0 && feed_waiting_beside(place - 1, take);
            asks = bar->timestamp;
            if (completed_only && (bar != first || came)) { sub_bar_index = 0; begin(); }
            const bool has_rows = owner->feed_rows_beside_chart(*this, place, take, false);
            // With gaps on a chart bar without any row shows nothing (feed_chart_bar_without_rows).
            if (!has_rows && !completed_only) begin();
        }
        return;
    }
    // The requested bar so far, which a row that still trades leaves as it was.
    struct SoFar {
        TimeframeAggregator& used;
        std::optional<TimeframeAggregator> before;
        ~SoFar() { if (before) used = std::move(*before); }
    } so_far{aggregator, trades ? std::optional(aggregator) : std::nullopt};
    std::optional<std::int64_t> next;
    bool history = false;  // `next` is a row of the history that the run holds
    bool by_print = false;  // it is the print at the close, which can still have to come
    bool read_ahead = false;
    bool newest = false;  // no later row has come, and the chart bar is calculated at its end
    bool late = false;       // the input comes behind the early close of its date
    bool own_hours = false;  // it does, or the date has hours of its own
    // Whether a requested bar that is over by the chart bar's end ends with it. With lookahead the one
    // at the chart bar's opening does.
    const bool ends_with_chart_bar = completed_only || finer_.value_or(false);
    if (owner && !parent.requested_body && !owner->foreign_context_) {
        const auto limit = lookahead_on ? owner->last_period_open(timeframe, chart_open) : std::nullopt;
        if (limit) last_opening = *limit;
        read_ahead = owner->feed_historical_request(*this, event, publish);
        // The live bars go on from those of the warmup, so these are put together all the same.
        if (read_ahead && !owner->scheduler_.retains_stream()) return;
        // The chart bar before can have left a bar that was over with it. It comes first.
        if (limit && opens && !read_ahead && aggregator.merged_bars() && !aggregator.has_pending_bucket()
            && aggregator.current().timestamp > slot_open) publish(aggregator.current(), true);
        // Like the other requests, this one knows the next input that the run holds. The rows
        // that came behind the warmup of a live run are kept for these requests alone.
        const auto held = owner->scheduler_.retained_input();
        const auto* const chart = owner->scheduler_.current_script_bar();
        if (held.size() > 1 && event.index < held.size() - 1
            && held[event.index].timestamp == event.bar.timestamp) {
            next = held[event.index + 1].timestamp;
            history = true;
        } else if (ends_with_chart_bar && owner->scheduler_.retains_stream()) {
            const auto& rows = owner->runtime_contexts();
            if (const auto row = rows.row(event.index + 1)) {
                next = row->timestamp;
            } else if (rows.accepted_frontier() == event.index + 1) {
                // A script that has passed this chart bar over can ask with the first trade of a
                // later one. That has no row yet, but it shows that this one is over.
                if (chart && chart->timestamp > event.bar.timestamp
                    && leaves_chart_bar(event.bar.timestamp, chart->timestamp)) next = chart->timestamp;
                else newest = owner->scheduler_.is_last_tick();
            }
            // The other requests know the print at the close that the feed has announced (due_after).
            // So it comes next here, too, as long as it can. One made of trades has their first time.
            const auto* const spec = detail::run_spec(*owner);
            const auto print = completed_only && spec && spec->closing_prints && !newest
                ? NativeExecutionConsumer::bound(*owner).closing_print_due(*owner, event.bar.timestamp)
                : std::nullopt;
            const auto row_ms = std::int64_t{1000} * internal::tf_to_clock_seconds(owner->input_tf_);
            if (print && (!next || (*next - *print < row_ms && !leaves_chart_bar(event.bar.timestamp, *next)))) {
                next = print;
                by_print = true;
            }
        } else if (completed_only) {
            newest = event.index + 1 == held.size();  // the data end with it
        }
        // Behind the close of such hours the next input tells whether the chart bar goes on, and
        // so where the list of all trading days ends the date early. A live run knows those that
        // have come, and which one a bar in progress can still take.
        const bool listed = !owner->symbol_calendar_.empty();
        if (listed || !owner->syminfo_.session_corrections.empty()) {
            const auto days = owner->scoped_trading_days();
            const auto day = days.corrected_day(event.bar.timestamp, timezone, session);
            late = days.passed_close(event.bar.timestamp, timezone, session).has_value();
            own_hours = late || (day && !day->carried);
            if ((own_hours || listed) && !next) {
                const auto bar = NativeExecutionConsumer::bound(*owner).script_calendar_interval(event.bar.timestamp);
                std::optional<std::int64_t> after;
                if (const auto row = owner->runtime_contexts().row(event.index + 1)) after = row->timestamp;
                else if (bar && !owner->is_last_tick())
                    after = owner->due_after(event.bar.timestamp, bar->open_ms, nullptr,
                                             owner->scheduler_.input_is_observed_ticks());
                if (own_hours || (after && days.passed_close(*after, timezone, session))) next = after;
            }
        }
        // The day of a live run can still wait for the print at its close. That one comes next then.
        const bool in_days = completed_only && period_ != CalendarPeriod::NONE;
        if (const auto print = in_days ? owner->print_behind(event.bar.timestamp) : std::nullopt) {
            next = print;
            newest = false;
            by_print = true;
        }
        // An array of the chart's own timeframe takes the chart bar itself as soon as that is over.
        // Until then its rows are put together below: a call that comes only behind the chart
        // bar's end needs all of them.
        if (lower_array && owner->scheduler_.retains_stream() && owner->native_aggregates_input_bars()
            && owner->is_chart_timeframe(timeframe) && chart && chart->timestamp <= event.bar.timestamp
            && owner->is_last_tick()) {
            const auto known = owner->chart_bar_known_until(chart->timestamp);
            if (known && known >= owner->chart_bar_end(chart->timestamp)) {
                if (aggregator.has_pending_bucket()) aggregator.complete_pending_bucket();
                publish(*chart, true);
                return;
            }
        }
    }

    Bar row = owner ? owner->up_to_early_close(event.bar, owner->input_tf_, aggregator, timeframe) : event.bar;
    const auto outside = owner
        ? owner->beside_regular_hours(aggregator, row, owner->input_tf_, timeframe,
                                      !read_ahead && completed_only ? warned_site_ : -1, previous_input)
        : std::nullopt;
    const auto* dates = owner ? owner->trading_dates() : nullptr;
    // Without a list of all trading days, no day, week or month is over while history holds a
    // later row that counts for it. That can be one of a date that the hours don't tell, such
    // as a weekend's. And a day can stop trading before the hours say so: its last row ends a
    // bar within the day, too. So all of them end as for the other requests, which know the next
    // row as well. A day with hours of its own has its rules below.
    const bool within_day = aggregator.calendar_period() == CalendarPeriod::NONE;
    const bool knows_next = (history || by_print) && completed_only
        && (!own_hours || period_ >= CalendarPeriod::WEEK);
    const bool by_rows = knows_next && (!dates || dates->empty());
    const auto by_next = [&] {
        if (!within_day) next = owner->next_request_row(aggregator, timeframe, event.bar.timestamp, next);
        return owner->aggregate_request_input(aggregator, row, owner->input_tf_, timeframe,
            next, std::nullopt, true, owner->symbol_calendar_, timezone, session);
    };
    const auto aggregate = [&] {
        if (outside) return *outside;
        if (owner && !owner->foreign_context_) {
            if (const auto day = NativeExecutionConsumer::bound(*owner).request_beside_left_out(
                    aggregator, row, timeframe, next)) return *day;
            // A row that still trades ends no bar.
            auto until = row.timestamp + (completed_only ? aggregator.input_seconds() * 1000 : 0);
            if (next && *next > row.timestamp) until = std::min(until, *next);
            if (const auto bar = owner->feed_by_usual_opening(aggregator, row, timeframe, until)) return *bar;
        }
        std::optional<NativeDayPartitionScope> by_hours;
        if (owner && owner->leaves_out_chart_days(aggregator, event.bar.timestamp)) by_hours.emplace(nullptr);
        // Behind a close the length of the requested bar says which rows it has.
        if (owner && (owner->late_request_row(aggregator, timeframe, event.bar.timestamp, lookahead_on)
                      || (next && owner->late_request_row(aggregator, timeframe, *next, lookahead_on)))) {
            const auto days = owner->scoped_trading_days();
            // A day, a week or a month goes by the next row that counts for it, as in the other
            // requests: by the clock Monday's early rows lie in the week before.
            const auto counted = history && completed_only && !within_day
                ? owner->next_request_row(aggregator, timeframe, event.bar.timestamp, next) : next;
            return owner->take_request_input(aggregator, row, owner->input_tf_, timeframe, lookahead_on, counted,
                                             std::nullopt, completed_only, owner->symbol_calendar_, timezone, session);
        }
        if (!dates || dates->empty()) {
            std::optional<std::int64_t> joins;  // the next input, where it is of the same chart bar
            if (own_hours) {
                const auto days = owner->scoped_trading_days();
                if (!NativeExecutionConsumer::bound(*owner).chart_bar_counts(
                        aggregator, event.bar.timestamp, timezone, session))
                    return owner->aggregate_request_input(aggregator, row, owner->input_tf_, timeframe,
                        next, std::nullopt, completed_only, owner->symbol_calendar_, timezone, session);
                // The print at its close belongs to the day, the week and the month that end there, also
                // from a chart bar of its own. The next row tells of it, as on any other date.
                if (next && completed_only && (days.closing_print(event.bar.timestamp, timezone, session)
                                               || days.closing_print(*next, timezone, session))) return by_next();
                if (next && !internal::timeframe_changes(event.bar.timestamp, *next, chart_timeframe, timezone,
                                                         session))
                    joins = next;
            }
            if (owner && period_ != CalendarPeriod::NONE && internal::tf_is_shorter_than_day(chart_timeframe)) {
                // A chart bar that opens outside the hours is in no day, week or month, but in the evening of a
                // date that has nothing inside them.
                const auto days = owner->scoped_trading_days();
                if (!days.takes_bar(aggregator, chart_open, internal::tf_to_clock_seconds(chart_timeframe), timezone,
                                    session, aggregator.holds_every_date()))
                    return AggregatedBar{aggregator.current(), false, 0};
                if (by_rows) return by_next();
                if (period_ == CalendarPeriod::DAY) {
                    // One day ends as for the other requests, which know the next input too. A row
                    // behind the close in the same chart bar, such as a print at that close, comes
                    // to a live run behind the chart bar's end. It doesn't keep the day open until
                    // then. On a date with hours of its own it is still the day's.
                    auto confirmation = aggregator.native_period_confirmation(
                        timeframe, owner->input_tf_, completed_only);
                    if (next && confirmation.confirm
                        && (own_hours
                            || days.takes_bar(aggregator, *next, aggregator.input_seconds(), timezone, session)
                            || internal::timeframe_changes(event.bar.timestamp, *next, chart_timeframe,
                                                           timezone, session)))
                        return owner->aggregate_request_input(aggregator, row, owner->input_tf_, timeframe,
                            next, std::nullopt, true, owner->symbol_calendar_, timezone, session);
                    confirmation.waits_behind_the_close = true;
                    return aggregator.feed(row, joins, std::nullopt, confirmation);
                }
            }
            if (by_rows) {
                const auto trading_days = owner->scoped_trading_days();
                return by_next();
            }
            // A daily bar of a day off that traded holds the next date that trades as well, and can end
            // with it. Only the list tells that, so this row is taken as for the other requests.
            if (owner && completed_only && !within_day && !internal::tf_is_shorter_than_day(owner->input_tf_)) {
                const auto days = owner->scoped_trading_days();
                const auto day = days.corrected_day(event.bar.timestamp, timezone, session);
                if (day && day->carried) return by_next();
            }
            // A requested week or month is dated by the day on which it opens.
            NativeCloseConfirmation confirmation{completed_only && aggregator.supports_fixed_completion()};
            confirmation.dated_by_first_bar = false;
            confirmation.waits_behind_the_close = true;
            // With the texts several months take their bounds from the calendar.
            if (owner && period_ == CalendarPeriod::MONTH && tf_multiplier(timeframe) > 1)
                return aggregator.feed(row, joins, std::nullopt, owner->input_tf_, timeframe,
                                       confirmation);
            return aggregator.feed(row, joins, std::nullopt, confirmation);
        }
        const auto trading_days = owner->scoped_trading_days();
        return owner->aggregate_request_input(aggregator, row, owner->input_tf_, timeframe,
            next, std::nullopt, completed_only, *dates, timezone, session);
    }();
    // What was read ahead has been counted there.
    if (!read_ahead && owner && warned_site_ >= 0 && completed_only
        && (aggregate.earlier_completion || aggregate.is_complete)) {
        const auto trading_days = owner->scoped_trading_days();
        NativeExecutionConsumer::bound(*owner).note_late_end(*owner, warned_site_, timeframe, aggregator,
                                                             aggregate, event.bar.timestamp, previous_input);
    }
    if (read_ahead) return;
    const auto feed_exchange_bars = [&] {
        if (owner && !lookahead_on) owner->feed_bars_without_rows(*this, event.bar.timestamp, publish);
    };
    if (!aggregate.sub_bar_count) {
        if (outside && !aggregator.has_pending_bucket()) feed_exchange_bars();
        return;
    }
    if (aggregate.earlier_completion) publish(aggregate.earlier_completion->bar, true);
    // An input can end a requested bar only by opening the next one, which it shows too. One that
    // still trades ends none in another way.
    const bool opens_next = aggregate.is_complete && aggregator.is_active()
        && aggregate.bar.timestamp != aggregator.current().timestamp;
    // The exchange's bars without rows come in front of the one that the input opens, and behind the one that
    // it ends (PineStrategyHost::publish_request_bars).
    const bool own = aggregator.first_input_ms() == event.bar.timestamp && !opens_next;
    if (own) feed_exchange_bars();
    publish(aggregate.bar, aggregate.is_complete && (opens_next || !trades));
    if (!own && aggregate.is_complete) feed_exchange_bars();
    if (opens_next) publish(aggregator.current(), false);
    if (trades) return;
    // With lookahead the first requested bar of a chart bar can go on behind it.
    if (owner && !completed_only && history && next && finer_.value_or(false) && aggregator.has_pending_bucket()
        && leaves_chart_bar(event.bar.timestamp, *next))
        if (const auto whole = owner->whole_bar_ahead(aggregator, timeframe, event.bar.timestamp))
            publish(*whole, false);
    // The last rows of a chart bar can be missing. A requested bar that is over by the chart
    // bar's end ends with this row then (PineStrategyHost::request_ends_without_row). A later
    // row shows that this is the chart bar's last one. Without one the chart bar's end does. On a
    // date with hours of its own the last row can be the one at the close, which waits for a later
    // one, or lie behind it. There the opening of the requested bar tells whether that is over.
    const auto width = aggregator.input_seconds() * 1000;
    const bool at_end = own_hours && !next && owner->is_last_tick();
    if ((next || newest || at_end) && ends_with_chart_bar && aggregator.has_pending_bucket()
        && (!next || ((late || *next - width > event.bar.timestamp)
                      && leaves_chart_bar(event.bar.timestamp, *next)))) {
        const auto trading_days = owner->scoped_trading_days();
        // One that a print at the close opens has no end by the hours. It is over with its chart bar.
        if (completed_only && within_day && is_na(owner->chart_bar_close_ms(event.bar.timestamp))
            && owner->request_bar_ended(aggregator, timeframe, chart_open)) {
            publish(aggregator.complete_pending_bucket().bar, true);
            return;
        }
        const auto close = owner->chart_bar_end(event.bar.timestamp).value_or(na<std::int64_t>());
        const auto* const chart = owner->scheduler_.current_script_bar();
        // Several weeks or months count a day's row that is stamped at a close for the session behind it. Its own
        // date can lie in the period before then.
        const bool counts_behind = period_ >= CalendarPeriod::WEEK && width >= 86'400'000
            && tf_multiplier(timeframe) > 1;
        const auto instant = [&](std::int64_t stamp) {
            return counts_behind ? internal::TradingCalendarScope::counted_at(stamp, timezone, session) : stamp;
        };
        const auto goes_on = [&] {
            if (!knows_next || within_day || !next) return false;
            const auto later = by_rows ? next
                : owner->next_request_row(aggregator, timeframe, event.bar.timestamp, next);
            return later && aggregator.bucket_open_ms(instant(*later))
                == aggregator.bucket_open_ms(instant(event.bar.timestamp));
        };
        const bool over = !(by_rows && goes_on()) && !is_na(close)
            && (next || (chart && (at_end || close - width > event.bar.timestamp)
                         && owner->chart_bar_known_until(chart->timestamp)
                             >= (at_end ? owner->chart_bar_end(chart->timestamp) : close)));
        const auto at = (late || at_end) && !counts_behind ? aggregator.current().timestamp
                                                           : instant(event.bar.timestamp);
        const bool print = period_ != CalendarPeriod::NONE && !is_na(close) && owner->print_follows(close);
        // One that opened behind an early close lasts to its own end.
        const auto its = owner->late_request_bar(aggregator, timeframe, aggregator.current().timestamp, lookahead_on);
        // A list of all trading days can stop inside a week or a month and not tell its end. Where
        // the usual hours give it one then, a later row of the same bar still shows that it goes on.
        if (over && !print
            && !(its ? close < its->close : owner->requested_close_ahead(aggregator, timeframe, at, close))
            && (by_rows || !goes_on()))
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

void warn_about_symbol_defaults(NativeExecutionConsumer& consumer, const SymInfo& symbol,
                                const ::pineforge::detail::SuppliedSymbolFacts& given) {
    std::string args;
    const auto add = [&](const char* name, const auto& value) {
        args += args.empty() ? R"({"facts":{)" : ",";
        args += '"';
        args += name;
        args += "\":";
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>, std::string>)
            internal::canonical_json::append_json_string(args, value);
        else if (!internal::canonical_json::append_json_number(args, value))
            args += "null";
    };
    if (!given.session) add("session", symbol.session);
    if (!given.timezone) add("timezone", symbol.timezone);
    if (!given.mintick) add("mintick", symbol.mintick);
    if (!given.pointvalue) add("pointvalue", symbol.pointvalue);
    if (!given.currency) add("currency", symbol.currency);
    if (args.empty()) return;
    args += "},\"hint\":\"give them in the --syminfo file, or before the run with the"
            " strategy_set_syminfo functions\"}";
    consumer.record_run_warning(-1, "symbol_facts_by_default", std::move(args));
}

// A chart of days, weeks or months that the run joins from shorter rows has left some of them out
// (NativeExecutionConsumer::date_rows).
void warn_about_rows_left_out(NativeExecutionConsumer& consumer, const std::string& session) {
    const auto rows = consumer.rows_left_out();
    if (!rows) return;
    std::string args = "{\"bars\":" + std::to_string(rows)
        + ",\"hint\":\"a chart of days, weeks or months takes only the bars that open inside the hours; to count"
          " the others, too, give session the hours that they cover and set session_kind to extended\","
          "\"session\":";
    internal::canonical_json::append_json_string(args, session);
    consumer.record_run_warning(-1, "bars_outside_named_hours", args + '}');
}

// The run's own bars of days, weeks or months are stamped where their session closes.
void warn_about_stamps_at_a_close(NativeExecutionConsumer& consumer, const SymInfo& symbol,
                                  const std::string& chart_tf, source::PineScheduler::InputView bars) {
    const auto unit = calendar_period_for(chart_tf);
    if (unit == CalendarPeriod::NONE) return;
    const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
    if (!internal::stamped_at_a_close(bars.data(), bars.size(), unit, symbol.timezone, symbol.session)) return;
    std::string args = "{\"hint\":\"The run's ";
    args += unit == CalendarPeriod::DAY ? "daily" : unit == CalendarPeriod::WEEK ? "weekly" : "monthly";
    args += " bars are stamped at the session's close. Stamp them at its opening; else a requested week or month"
            " can begin with its last day, come a bar late, or in a live run end without its last day.\","
            "\"session\":";
    internal::canonical_json::append_json_string(args, symbol.session);
    consumer.record_run_warning(-1, "days_stamped_at_a_close", args + '}');
}

template <typename SecurityStates, typename Sites>
void capture_run_warnings(
        BacktestEngine& host, const SymInfo& symbol, const ::pineforge::detail::SuppliedSymbolFacts& given,
        const std::string& chart_tf, source::PineScheduler::InputView bars, const std::string& input_tf,
        const SecurityStates& states, const Sites& pine_states, bool live, bool history_ticks,
        QtyType default_qty_type, const std::function<bool(const std::string&)>& on_file) noexcept {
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
        warn_about_symbol_defaults(consumer, symbol, given);
        warn_about_rows_left_out(consumer, symbol.session);
        warn_about_stamps_at_a_close(consumer, symbol, chart_tf, bars);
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
                                            not_loaded_args(input_tf, state.tf, symbol.tickerid, state.sec_id));
                continue;
            }
            if (pine != pine_states.end()
                && (pine->second.lower_tf_array_requested || pine->second.lower_tf_requested
                    || pine->second.finer_feed_served)) {
                continue;
            }
            // A feed that was installed for the request's own timeframe has whole bars.
            if (pine != pine_states.end() && pine->second.lower_tf_use_input) continue;
            const auto requested = native_calendar::parse_timeframe(state.tf);
            if (!requested || !rows_miss_periods(*input, *requested)
                || (requested->is_calendar() && on_file(state.tf))) continue;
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
    // The chart's own list has lost the days off that trade in the evening alone.
    feeds.begins_on_day_off = begin_on_one_of(
        foreign_context_ ? syminfo_.session_holidays : adapter_.staged_.syminfo.session_holidays, feeds);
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
        bool note_live(int64_t ms) const { return host.note_live_date(ms); }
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
        std::optional<int64_t> traded_behind(int64_t stamp) const override { return dates_->traded_behind(stamp); }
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
    const auto chart = request_chart(timeframe);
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

// The chart's own trading days: from the installed calendar, else from an installed daily
// feed or the chart's bars. A run that is loaded works them out of its history once more.
void source::PineStrategyHost::prepare_chart_days(PineScheduler::InputView bars) {
    // The installed calendar, if any, goes to the kernel on every run: it dates
    // the trading day of a "D" feed's final stamp, whatever the session (#1533).
    daily_stamp_calendar_ = symbol_calendar_;
    if (!native_security_feeds_.empty()) {
        const internal::TradingCalendarScope trading_days(nullptr, &symbol_calendar_, &syminfo_, early_openings());
        open_native_feeds(bars.empty() ? nullptr : bars.data(), static_cast<int>(bars.size()), true);
    }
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
}

void source::PineStrategyHost::scheduler_prepare_security_sequence(
        PineScheduler::InputView bars) {
    security_input_tf_ = input_tf_;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) security_input_tf_ = aux_security_input_tf_;
#endif
    validate_security_timeframes(security_input_tf_);
    capture_run_warnings(*this, syminfo_, supplied_symbol_facts(), input_tf_, bars, security_input_tf_,
                         security_eval_states_, pine_security_states_, scheduler_.retains_stream(),
                         config_.calc_on_every_history_tick, static_cast<QtyType>(config_.default_qty_type),
                         [this](const std::string& timeframe) { return prices_on_file(timeframe); });
    // An explicit request origin overrides the one set from the full feed.
    std::optional<int64_t> start;
    const double stated = get_syminfo_metadata("security_range_start_ms");
    if (stated >= -0x1p63 && stated < 0x1p63) start = std::llround(stated);
    if (!start && security_range_start_ms_ > 0) start = security_range_start_ms_;
    pf_selected_window_config_v1 window{};
    const bool chosen = start || NativeExecutionConsumer::selected_window_admitted(*this, &window);
    // The chart can begin before its first finer input. Without a second feed the bars count from
    // the first one that the run plays.
    if (!start) {
        std::optional<int64_t> first;
        if (!cuts_requests_by_chart_bars())
            first = detail::run_consumer(*this).chart_only_after(std::numeric_limits<int64_t>::min());
        else if (!chart_bars_.empty()) first = chart_bars_.timestamp(0);
        if (first && *first < security_data_start_ms_) start = first;
    }
    if (start) set_request_data_start(*start);
    prepare_chart_days(bars);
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
        // The chart's own days can name the date of a week's or a month's first row, such as a Saturday.
        const detail::RequestedDayPartitionScope chart_days(
            NativeExecutionConsumer::bound(*this).pump_ambient(), chart_day_partition_,
            calendar_period_for(timeframe) >= CalendarPeriod::WEEK && chart_dates_requests(trading_days, row));
        try {
            set_request_data_start(std::min(
                security_data_start_ms_, requested_open_ms(timeframe, start.value_or(row), nullptr, true)));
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
    // The kernel knows the lists of the run, not the dates that its bars alone show.
    if (shows_left_out_dates()) return false;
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
    // Nor does the kernel carry on a feed that ends before the chart (open_native_feeds), show a bar by its
    // stamp (shown_by_stamp), or give out one in whose time the run has no row.
    if (shows_by_stamps()) return false;
    for (const auto& feed : native_security_feeds_)
        if (!feed.behind.empty() || has_bars_without_rows(feed)
            || (!feed.rows().empty() && outside_request_data(feed.rows().front().timestamp))) return false;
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
        // last bars that calc_bars_count asks for, the regular hours of a chart
        // with early and late bars, and within the day the rows that come
        // behind an early close (late_request_bar).
        if (pine.lookahead_on || pine.heikinashi || pine.lower_tf_requested || pine.bar_limit > 0
            || pine.no_loaded_bars || pine.lower_tf_use_input
            || pine.lower_tf_array_requested
            || pine.calling_close_completes_partial || pine.calling_open_latches_first
            || takes_regular_hours(calendar_period_for(state.tf))
            || (calendar_period_for(state.tf) == CalendarPeriod::NONE && !is_chart_timeframe(state.tf)
                && has_late_rows(internal::tf_to_clock_seconds(state.tf) % 3600 == 0))
            // A bar that opens in a break can need the rows behind the break.
            || (!straddles_chart_bars(state.tf) && reads_request_periods(state.tf, false))) return false;
        if (multi_day_count(state.tf) != 0) return false;
        // The kernel's own requests do not begin their count of weeks or months anew in each year.
        if (!internal::counts_agree(state.tf)) return false;
        if (!inputs.empty()) {
            // The aggregator still belongs to the previous run. The kernel
            // substitutes prices but cannot deliver earlier requested periods.
            const auto open = requested_open_ms(state.tf, inputs.front().timestamp, nullptr, false);
            if (outside_request_data(open)) return false;
            for (const auto& feed : native_security_feeds_)
                if (!feed.rows().empty() && feed.rows().front().timestamp < open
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

bool source::PineStrategyHost::note_live_date(std::int64_t ms) const {
    // The run began with the whole warmup at hand (early_openings). One row of it knows less: the evening in
    // front of a day off opens a Saturday behind it, if that one trades.
    if (!stream_is_realtime()) return false;
    bool moved = false;
    if (auto* openings = early_openings()) {
        const auto known = openings->holidays.size() + openings->weekends.size();
        moved = internal::TradingCalendarScope::name_shown_date(
            ms, dated_symbol(openings), *openings, calendar_period_for(script_tf_) >= CalendarPeriod::WEEK);
        internal::TradingCalendarScope::note_early_opening(ms, dated_symbol(openings), *openings);
        moved = moved || openings->holidays.size() + openings->weekends.size() != known;
    }
    // Only an actual input can extend the default week.
    if (session_flag_calendar_) {
        const auto& calendar = *session_flag_calendar_;
        if (calendar.dated() || (!calendar.declared_days() && !calendar.all_day())) {
            const auto trading_days = scoped_trading_days(true);
            NativeDayPartitionScope nominal(nullptr);
            auto* run = detail::timeframe_change_state(*this);
            multi_day_detail::HeldDay day;
            const bool daily = internal::native_feed_period(input_tf_) == internal::daily_feed_period;
            const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
            const auto rows = calendar_input();
            const bool own = daily && !internal::stamped_at_the_close_before(rows.data(), rows.size(), zone, hours);
            if (run && run->live_reader.read(ms, daily, calendar, zone, hours, day)
                && run->live_days.add(calendar, own ? multi_day_detail::shown_day(day, zone, hours, calendar)
                                                    : day)) {
                // A cached interval can contain the new opening. Drop the
                // predictions, leaving already delivered bars alone.
                run->answers = {};
                moved = true;
            }
        }
    }
    return moved;
}

void source::PineStrategyHost::scheduler_feed_security_input(
        const Bar& bar, std::int64_t chart_open_ms, bool begins_chart_bar,
        std::optional<std::int64_t> next_input_ms, bool calling_bar_complete) {
    // The requests read a live bar before the script does: note first which day it opens.
    // Do so even if only the chart's time() will read the date.
    if (scheduler_.retains_stream()) {
        const auto* const forming = scheduler_.forming_row();  // by trades, dated by its opening
        note_live_close(forming ? forming->timestamp : bar.timestamp);
        (void)note_live_date(bar.timestamp);
    }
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
    // A bar of several days that began before the data is no chart bar, so its rows lie before the
    // chart. The array of the first chart bar doesn't hold them.
    const bool begins_chart = begins_chart_bar && source_bar_index_ < 0 && !scheduler_.chart_prefix_bars();
    const auto first_chart_open = chart_open_ms;
    bool looked = false;  // a request's expression can change what the calendar reads
    for (auto& state : security_eval_states_) {
        if (request_inputs(state).by_chart_bars) continue;  // feed_chart_bar_rows
        const auto* const pine = begins_chart_bar ? &pine_security_state(state.sec_id) : nullptr;
        if (pine) begin_request_chart_bar(state, bar.timestamp);
        if (begins_chart && !pine->lower_tf_input_buffer.empty()) pass_rows_before_chart(state, first_chart_open);
        if (pine && (pine->calling_open_latches_first || pine->calling_close_completes_partial)) {
            chart_open_ms = shown_chart_open(chart_open_ms, bar.timestamp);
            // A live chart bar can take more rows after the script has read it.
            release_held_request_rows(state);
            // A day, a week or a month has opened by the first row that it holds, unless the exchange's bar
            // is stamped behind the chart bar's opening.
            const auto opening = slice_opening(state, bar.timestamp);
            const auto stamped = stamped_opening(state, opening, chart_open_ms);
            const bool asks = state.aggregator.calendar_period() == CalendarPeriod::NONE || stamped != opening;
            begin_request_slice(state, stamped, asks ? chart_open_ms : opening);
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
}

void source::PineStrategyHost::scheduler_feed_chart_security(
        int chart_index, bool evaluates_chart, bool last_row_missing, bool no_row) {
    // Only a chart bar that the run joins from finer rows can lack one, and only one that was
    // handed in all of them. The run is asked only then: the question ends a row of quiet bars,
    // and nearly every chart bar has its rows.
    no_row = no_row && !chart_bars_.empty();
    if (last_row_missing || no_row) {
        const bool joined = !scheduler_uses_aux_security_feed()
            && NativeExecutionConsumer::bound(*this).joins_input();
        last_row_missing = last_row_missing && joined;
        no_row = no_row && joined;
    }
    // A requested bar can be over by the chart bar's end without the input that
    // would have ended it, with lookahead the one at the chart bar's opening.
    const auto ended = [&](const SecurityEvalState& state) {
        if (request_inputs(state).by_chart_bars) return false;
        const auto& pine = pine_security_state(state.sec_id);
        const bool finer = pine.calling_close_completes_partial || pine.calling_open_latches_first;
        if (!finer && !last_row_missing) return false;
        const auto chart_open = scheduler_.current_script_bar()->timestamp;
        return (finer && request_bar_ended(state.aggregator, state.tf, chart_open))
            || (last_row_missing && request_ends_without_row(state, chart_open));
    };
    if (!scheduler_uses_aux_security_feed() && !no_row
        && std::none_of(security_eval_states_.begin(), security_eval_states_.end(),
            [&](const SecurityEvalState& state) {
                return request_inputs(state).by_chart_bars
                    || pine_security_state(state.sec_id).lower_tf_use_input || ended(state);
            })) return;
    // Rebase the opening checkpoint once so every calculation of this
    // chart bar sees the same requested values, starting with the first.
    const bool checkpoint = evaluates_chart &&
        (config_.calc_on_order_fills || config_.calc_on_every_history_tick);
    if (checkpoint) restore_script_state();
    publish_native_intrabar_requests(*scheduler_.current_script_bar());
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) {
        feed_aux_security_feeds_for_chart_bar(chart_index);
    } else if (no_row) {
        const auto open = scheduler_.current_script_bar()->timestamp;
        for (auto& state : security_eval_states_)
            if (!request_inputs(state).by_chart_bars) begin_request_chart_bar(state, open);
        const auto next = pine_time_offset(open, -1, "", "", "", 0, false);
        feed_chart_bar_without_rows(is_na(next) ? std::nullopt : std::optional<int64_t>(next));
    }
#else
    (void)chart_index;
#endif
    feed_chart_bar_rows();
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

bool source::PineStrategyHost::report_presenter_supports_non_full() const noexcept {
    return detail::run_kind(*this) == NativeLifecycleKind::Running;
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
    const double quote = pineforge::report::number(position_mark(report_quote_close_));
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

void source::PineStrategyHost::present_metrics(pf_metrics_t& blocks) const {
    // The strategy tester shows zero bars where a group has no trade, and a
    // ratio of zero where losers have no winner beside them.
    for (auto* block : {&blocks.all, &blocks.longs, &blocks.shorts}) {
        if (!block->num_trades) block->avg_bars_in_trade = 0.0;
        if (!block->num_wins) block->avg_bars_in_wins = 0.0;
        if (!block->num_losses) block->avg_bars_in_losses = 0.0;
        if (!block->num_wins && block->avg_loss > 0.0) block->ratio_avg_win_avg_loss = 0.0;
    }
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
    const double price = position_mark(report_quote_close_);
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
    // The quote dates the presentation. The equity is added up as at every
    // other point, using the chart mark and its original rate, never the
    // price or rate of the quote.
    auto marks = curve_marks();
    if (marks.sampled_lot) {
        marks.closing_equity = closed_equity() + net_open_profit(terminal_open_profit());
        set_curve_marks(marks);
    }
    last.time_ms = report_quote_time_ms_;
    const double open = net_open_profit(last.open_profit);
    last.equity = closed_equity() + open;
    amend_report_replay_point(last.time_ms, report::EquityBasis::terminal_quote, open);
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
    const double fill_price = position_mark(terminal_bar.close);
    // Price the open rows at the final close without trading another lot.
    // They stand beside the totals, which count closed trades only.
    const std::int64_t mark_time = last_equity_point()->time_ms;
    as_native_consumer(execution_consumer())
        .append_open_position_report_rows(*this, fill_price, mark_time,
            bar_index_ + scheduler_.chart_prefix_bars(), account_currency_fx_at(mark_time), false);
    if (stream_phase_ != StreamPhase::REALTIME)
        mark_range_end_equity(*last_equity_point(), report::EquityBasis::range_end);
}

namespace {

std::optional<Bar> next_session_input(const PineScheduler& scheduler,
                                     const NativeDecisionContext& facts,
                                     const NativeExecutionConsumer::Unmoved& run) {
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

// Whether the hours trade again before `end` in a bar that opened in a break of theirs.
bool holds_reopening(const native_calendar::SessionCalendar& hours, std::int64_t open, std::int64_t end) {
    // Hours in one piece have no break.
    if (!hours.dated() && hours.windows().size() < 2) return false;
    const auto day = native_calendar::session_day_at(hours, open);
    if (!day) return false;
    const auto behind = std::find_if(day->spans.begin(), day->spans.end(),
                                     [&](const auto& part) { return part.first > open; });
    return behind != day->spans.begin() && behind != day->spans.end() && behind->first < end;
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
// hours: return them open on every day. The filter takes several windows for
// Monday to Friday. One that opens on a Saturday holds its bars all the same,
// unless U joins a night to the day: there no bar shows whose night it is.
std::optional<native_calendar::SessionCalendar> hours_at_hand(
        const std::string& session, const std::string& tz,
        const native_calendar::SessionCalendar& calendar, std::int64_t at) {
    const auto own = native_calendar::day_at_hand(calendar, at);
    const auto& usual = own ? *own->hours : native_calendar::schedule_at(calendar, at);
    if (usual.declared_days()) return std::nullopt;
    auto hours = usual.without_day_mask();
    const auto day = native_calendar::session_day_at(hours, at);
    if (!day || !day->in_session_at(at)) return std::nullopt;
    if (passes_session_filter(session, tz, at)) return hours;
    if ((calendar.dated() && !own) || session_grid_policy::joined_over_night(usual)) return std::nullopt;
    const auto window = std::find_if(day->spans.begin(), day->spans.end(),
                                     [&](const auto& span) { return at < span.second; });
    std::tm opens{};
    decompose_ms_local(window->first, calendar.timezone(), opens);
    const auto date = native_calendar::native_civil_days(opens.tm_year + 1900, opens.tm_mon + 1, opens.tm_mday);
    const bool saturday = (date + 5) % 7 == 0;  // 1 January 1970 was a Thursday
    return saturday ? std::optional(std::move(hours)) : std::nullopt;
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

// On a day that the list of all trading days alone opens at another time than the hours do, the chart
// bars that the run joins count from the usual opening (docs/pages/timeframes.md). `bar` is the first
// one of its day. The run says it once, where none of these bars opens at the listed time.
void note_usual_opening(const source::PineStrategyHost& host, const SymInfo& symbol,
                        const native_calendar::SessionCalendar& hours, const NativeDecisionContext& bar) {
    const auto& dates = host.symbol_calendar();
    const auto found = std::upper_bound(dates.begin(), dates.end(), bar.script_bar_open_ms,
        [](std::int64_t ms, const auto& day) { return ms < day.second; });
    if (found == dates.end()) return;
    const auto [opens, closes] = *found;
    // So far it asks the run nothing: most days open with a chart bar.
    if (opens == bar.script_bar_open_ms || opens >= bar.script_interval.next_period_open_ms) return;
    auto& run = NativeExecutionConsumer::bound(host);
    const auto chart = run.joins_input() ? run.script_calendar_interval(opens) : std::nullopt;
    // A week can also begin behind a day off, with a day that opens as usual.
    if (!chart || chart->open_ms == opens
        || native_calendar::opens_a_day(hours, symbol, opens, native_calendar::window_calendar_memo(hours))) return;
    std::tm local{};
    decompose_ms_local(closes - 1, symbol.timezone, local);
    const int date = (local.tm_year + 1900) * 10000 + (local.tm_mon + 1) * 100 + local.tm_mday;
    const auto& own_hours = symbol.session_corrections;
    if (std::any_of(own_hours.begin(), own_hours.end(), [&](const auto& row) { return row.first == date; })) return;
    char first[48];
    std::snprintf(first, sizeof first, "%04d-%02d-%02d", date / 10000, date / 100 % 100, date % 100);
    run.record_live_run_warning(-1, "chart_bars_from_usual_opening", std::string("{\"first_day\":\"") + first
        + "\",\"hint\":\"the list of all trading days opens this day at another time than the hours, but the chart's"
          " bars, which are joined from shorter ones, count from the usual opening; name the day with its hours in"
          " session_corrections, too\"}");
}

}  // namespace

void source::PineStrategyHost::scheduler_update_session_state() {
    const NativeCurrentPointView* point = detail::callback_point(*this);
    if (!point) return;
    const auto& bar = point->decision;
    chart_flags_.bar = bar;
    chart_flags_.before = scheduler_.last_published_script_open();
    chart_flags_.unread = true;
    chart_flags_.flags = {};
    // Behind another bar in a window of a date that the hours leave out, which limits_day has met before,
    // a bar is no early or late one, and the windows hold it.
    const auto& alike = chart_clock_.none_first;
    const bool left_out = !bar.in_session && alike.key && alike.from < bar.script_bar_open_ms
        && alike.holds(bar.script_bar_open_ms);
    // An early or late bar makes the chart an extended one for the bars after
    // it, also when no script reads its flags. Its label is out of session.
    if (!left_out && !chart_clock_.extended
        && (!bar.in_session || bar.script_interval.eligible_open_ms > bar.script_bar_open_ms))
        (void)chart_session_flags();

    // The chart has the first say: an eligible opening can be later than its
    // label. A break between two windows counts even without early or late bars.
    // A bar of days always lies inside the hours, also on a date that they don't name.
    const bool whole_days = script_tf_seconds_ >= kSecPerDay;
    try {
        if (!symbol_calendar_.empty() && session_flag_calendar_ && (bar.opens_session_day || !bar.in_session))
            note_usual_opening(*this, syminfo_, *session_flag_calendar_, bar);
        if ((bar.in_session && !whole_days) || !session_flag_calendar_ || script_tf_seconds_ <= 0) return;
        note_unnamed_day(bar.script_bar_open_ms);
        if (whole_days || left_out || chart_clock_.warned_outside_hours
            || chart_session_flags().market
            || !outside_named_hours(*session_flag_calendar_, bar.script_bar_open_ms)) return;
        chart_clock_.warned_outside_hours = true;
        std::string args = "{\"hint\":\"some of the chart's bars open outside these hours. If every day has a bar"
            " at the close and none at the opening, the file stamps each bar at its end: stamp it at its opening."
            " For early and late bars give session the hours that they cover and set session_kind to extended\","
            "\"session\":";
        internal::canonical_json::append_json_string(args, syminfo_.session);
        args.push_back('}');
        detail::run_consumer(*this).record_live_run_warning(-1, "bars_outside_named_hours", std::move(args));
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(*this);
    }
}

// The windows of the hours hold such a bar, so it is no early or late one, and no list names
// its date. On an extended chart every bar counts anyway.
void source::PineStrategyHost::note_unnamed_day(std::int64_t at) {
    namespace nc = native_calendar;
    if (chart_clock_.unnamed_day || syminfo_.session_kind == "extended"
        || session_flag_calendar_->every_schedule([](const auto& hours) { return !hours.declared_days(); })) return;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto trading_days = scoped_trading_days();
    // A daily bar can have a label outside the hours of its day.
    if (script_tf_seconds_ >= kSecPerDay) at = session_covered_instant_ms(at, tz, session);
    const auto* hours = nc::kept_calendar(session, tz);
    if (!hours) return;
    auto& memo = nc::window_calendar_memo(*hours);
    const auto any_day = nc::hours_on_any_day(*hours, memo);
    if (nc::in_session(*hours, at, memo) || !nc::in_session(any_day.calendar, at, any_day.memo)) return;
    const auto date = nc::session_day_ordinal(any_day.calendar, at, any_day.memo);
    // Reading a list can end the loan of the hours, so it comes last.
    using Days = internal::TradingCalendarScope;
    if (!date || symbol_calendar_day(at) || Days::corrected_day(at, tz, session)) return;
    // Nor does a bar beside the listed hours of its date tell anything new about it.
    if (const auto listed = Days::filed_day(at, *date, tz, session); listed && listed->trades) return;
    const auto civil = nc::native_civil_date(*date);
    const auto day = static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
    // An entry whose hours name no days speaks for its date all the same.
    const auto& entries = syminfo_.session_corrections;
    if (std::any_of(entries.begin(), entries.end(), [day](const auto& entry) { return entry.first == day; })) return;
    chart_clock_.unnamed_day = day;
    warn_of_unnamed_day();
}

// Such a date is a day like the others, unless the list leaves it out as well, and its week and month have its
// bars anyway. Hours of several entries can leave these out of all three.
bool source::PineStrategyHost::hears_of_unnamed_day(CalendarPeriod period) const noexcept {
    return period == CalendarPeriod::DAY
        || (period != CalendarPeriod::NONE && session_flag_calendar_ && session_flag_calendar_->dated());
}

void source::PineStrategyHost::warn_of_unnamed_day() const noexcept {
    const int date = chart_clock_.unnamed_day;
    // Only a request hears of the date.
    const auto hears = [this](const auto& state) {
        return hears_of_unnamed_day(state.aggregator.calendar_period());
    };
    if (!date || (!chart_clock_.picked_days
                  && std::none_of(security_eval_states_.begin(), security_eval_states_.end(), hears))) return;
    try {
        char first[48];
        std::snprintf(first, sizeof first, "%04d-%02d-%02d", date / 10000, date / 100 % 100, date % 100);
        // Behind a night apart from the day such a date goes on into the next one. On a chart within the day it
        // has no day where the list of all trading days leaves it out, too.
        const auto& hours = *session_flag_calendar_;
        const auto ordinal = native_calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100);
        const auto trading_days = scoped_trading_days();
        const auto listed = internal::TradingCalendarScope::filed_day(
            ordinal * kMsPerDay, ordinal, syminfo_.timezone, syminfo_.session);
        const char* hint = hours.dated()
            ? "a requested day, week or month leaves these bars out; if the market traded on that date,"
              " list it with its hours in session_corrections"
            : listed && !listed->trades && script_tf_seconds_ < kSecPerDay
            ? "neither the hours nor the list of all trading days name this date, so its bars are in no day;"
              " if the market traded on it, put it on the list"
            : native_calendar::splits_overnight(hours)
            ? "the hours don't name this date, so its bars count for the next trading day; if the market traded"
              " on it, list it with its hours in session_corrections"
            : "the hours don't name this date, but it has bars, so it was taken as a trading day;"
              " list it with its hours in session_corrections to say so for good";
        std::string args = std::string("{\"first_day\":\"") + first + "\",\"hint\":\"" + hint + "\",\"session\":";
        internal::canonical_json::append_json_string(args, syminfo_.session);
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "bars_on_unnamed_day", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

const source::PineStrategyHost::SessionFlags& source::PineStrategyHost::chart_session_flags() const {
    if (chart_flags_.unread) work_out_flags(chart_flags_);
    return chart_flags_.flags;
}

std::int64_t source::PineStrategyHost::limits_day(const NativeDecisionContext& bar) const {
    const auto last = link_.run_->bar.day;
    auto& none_first = chart_clock_.none_first;
    const auto open = bar.script_bar_open_ms;
    const auto& symbol = syminfo_;
    const auto listed = [&] {
        if (symbol.session_corrections.empty() && symbol.session_holidays.empty()) return false;
        const auto trading_days = scoped_trading_days();
        return internal::TradingCalendarScope::corrected_day(open, symbol.timezone, symbol.session).has_value();
    };
    // A bar can open on a date that the hours leave out and trade in a window that they name.
    if (none_first.holds(open) && !(none_first.key && bar.in_session) && !listed()) return last;
    ChartFlags asked;
    asked.bar = bar;
    asked.before = scheduler_.last_published_script_open();
    std::int64_t alike = open;
    work_out_flags(asked, &alike);
    none_first = {tz_util::ZoneRestoreScope::calendar_generation(), open, alike, 0};
    // On a date that the hours leave out, such as a Saturday that trades, the flags can be off all
    // day. Its sessions begin by the clock all the same.
    const auto begins_by_clock = [&] {
        if (asked.flags.market || !asked.before) return false;
        const auto trading_days = scoped_trading_days();
        // The memo keeps the days of its own calendar alone. Asked with a copy it forgets them.
        const auto* hours = native_calendar::kept_calendar(symbol.session, symbol.timezone);
        if (!hours) return false;
        const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
        std::pair<std::int64_t, std::int64_t> window{open, open};
        if (!native_calendar::in_session(any_day.calendar, open, any_day.memo, &window)) return false;
        // The rest of this window is of the same session. A listed date asks for every bar.
        if (!hours->dated() && !listed()) none_first = {none_first.generation, open, window.second, 1};
        const auto session_of = [&](std::int64_t ms) {
            return compat::pine::IntradayCap::session_day_key(ms, symbol.session, symbol.timezone);
        };
        return session_of(*asked.before) != session_of(open);
    };
    return last + (asked.flags.first || begins_by_clock() ? 1 : 0);
}

void source::PineStrategyHost::work_out_flags(ChartFlags& chart, std::int64_t* alike) const {
    const auto run = detail::quiet_reads(*this);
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
                       script_tf_seconds_, chart.before, next, slot, edges, alike);
    if (!alike && has_regular_hours()) {
        if (const auto frame = calendar_frame(); frame && frame->is_fixed())
            tell_regular_words(chart.flags, *frame, script_tf_seconds_, chart.bar.script_bar_open_ms,
                               chart.before, next(), chart.bar.opens_session_day);
    }
    chart.unread = false;
}

namespace {
// The facts that a decision of the run would have for a bar that opens at `at`, read from the hours.
NativeDecisionContext facts_by_hours(std::int64_t at, const native_calendar::SessionCalendar* calendar,
                                     const native_calendar::Timeframe& frame, bool opens,
                                     native_calendar::SessionDayMemo& memo) {
    NativeDecisionContext facts{};
    facts.script_bar_open_ms = at;
    if (frame.is_calendar()) {
        facts.in_session = facts.opens_session_day = facts.closes_session_day_open_ended = true;
    } else if (calendar) {
        const auto cell = native_calendar::interval_containing(*calendar, frame, at, memo);
        if (cell) facts.script_interval = *cell;
        facts.in_session = native_calendar::in_session(
            *calendar, cell ? std::max(at, cell->eligible_open_ms) : at, memo);
        facts.opens_session_day = facts.in_session && opens;
    }
    return facts;
}
}  // namespace

// The regular hours of the symbol judge the bar as they do on a chart whose own hours they are
// and which has early and late bars beside them.
void source::PineStrategyHost::tell_regular_words(
        SessionFlags& flags, const native_calendar::Timeframe& frame, int seconds, std::int64_t at,
        std::optional<std::int64_t> before, std::optional<std::int64_t> after, bool opens) const {
    auto& by = regular_hours();
    if (!by.calendar) return;
    const auto& hours = *by.calendar;
    // Ahead of the run's first bar can lie early input alone. That opens no regular day.
    if (!before && !opens) {
        const auto day = native_calendar::session_day_at(hours, at, by.memo);
        opens = day && !day->spans.empty() && at <= day->spans.front().first;
    }
    const auto facts = facts_by_hours(at, &hours, frame, opens && !before, by.memo);
    const auto slot = [&](std::int64_t ms) {
        return native_calendar::interval_containing(hours, frame, ms, by.memo);
    };
    const auto edges = [&] { return native_calendar::clipped_day_edges(hours, frame, at, by.memo); };
    SessionFlags regular;
    regular.update(*this, facts, &hours, seconds, before, [&] { return after; }, slot, edges, nullptr, &by);
    // A bar can open in a break of the hours and trade behind it.
    flags.market = regular.market
        && by.part(std::max(at, facts.script_interval.eligible_open_ms)) != DayPart::Late;
    flags.first_regular = regular.first_regular;
    flags.last_regular = regular.last_regular;
}

source::PineStrategyHost::RegularHours& source::PineStrategyHost::regular_hours() const {
    auto& session = foreign_context_ ? foreign_context_->session : chart_clock_.request;
    if (!session) session = std::make_shared<RequestedSession>(syminfo_);
    if (!session->regular) session->regular.emplace(syminfo_, trading_dates());
    return *session->regular;
}

std::optional<source::PineStrategyHost::DayPart> source::PineStrategyHost::day_part(std::int64_t ms) const {
    if (tf_is_daily_or_higher(session_timeframe())) return std::nullopt;
    return regular_hours().part(ms);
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
        std::optional<std::int64_t> before, Next next, Slot usual_slot, Edges usual_edges, std::int64_t* alike,
        const RegularHours* by) {
    auto& clock = host.chart_clock_;
    // What the chart's clock keeps belongs to the chart's own hours.
    const bool chart = !by && !host.running_request() && clock.period.has_value();
    const bool fixed = (chart ? *clock.period : calendar_period_for(host.session_timeframe()))
        == CalendarPeriod::NONE;
    const auto& symbol = by ? by->symbol : host.syminfo_;
    const auto &session = symbol.session, &tz = symbol.timezone;
    const auto stamp = facts.script_bar_open_ms;
    const auto step = static_cast<std::int64_t>(seconds) * 1000;

    market = facts.in_session;
    first = first_regular = facts.opens_session_day;
    last = last_regular = facts.closes_session_day_open_ended;
    // A bar of days, weeks or months holds whole days.
    if (!fixed || !calendar) return;

    // Chart flags are published before the script callback opens its clock.
    const auto trading_days = by ? internal::TradingCalendarScope(nullptr, &by->days, &by->symbol)
                                 : host.scoped_trading_days();
    const auto listed_day = [&](std::int64_t ms) {
        return by ? dated_session(by->days, ms) : host.symbol_calendar_day(ms);
    };
    const auto filed = internal::TradingCalendarScope::corrected_day(stamp, tz, session);
    // Trading on a listed holiday is filed under a later date and keeps the
    // usual hours. A date with hours of its own has only those, and they can
    // name windows days before it.
    const auto* own = filed && !filed->carried ? &*filed : nullptr;
    // The market flag reads the recurring regular hours, never a dated entry. The
    // facts of a bar go by the hours of its date.
    if (own) {
        // A bar can open in a break of these hours and trade behind it.
        const auto timeframe = host.calendar_frame();
        const auto usual = timeframe ? native_calendar::interval_containing(*calendar, *timeframe, stamp)
                                     : std::nullopt;
        market = native_calendar::in_session(*calendar, usual ? std::max(stamp, usual->eligible_open_ms) : stamp);
    }
    std::optional<native_calendar::SessionCalendar> extra_day;
    if (!market) extra_day = hours_at_hand(session, tz, *calendar, stamp);
    market = market || extra_day;
    if (seconds <= 0) return;

    // The print at the close of a day beside the usual ones has that day's hours.
    if (!market && !filed) {
        extra_day = hours_at_hand(session, tz, *calendar, stamp - 1);
        if (extra_day && native_calendar::in_session(*calendar, stamp - 1)) extra_day.reset();
    }
    std::optional<native_calendar::CalendarUse> use;
    if (chart && !filed) use.emplace(clock.flags, session, tz);
    const bool regular = own ? own->trades_at(stamp, tz)
                             : market || (filed && filed->held.value_or(false));
    // A chart bar that opens in a break and holds the reopening is in market, however the hours
    // tell the break. After a comma they count anew and name no such bar, so the run joins none. One
    // that was handed in whole can go on over the break all the same. The other flags stay with the
    // hours, and so does a requested bar.
    if (!market && !alike && !host.running_request() && !NativeExecutionConsumer::bound(host).joins_input())
        market = holds_reopening(*calendar, stamp, stamp + step);
    const auto* hours = own ? native_calendar::kept_calendar(own->hours, tz)
                            : extra_day ? &*extra_day : calendar;
    const auto frame = hours == calendar ? std::nullopt : host.calendar_frame();
    native_calendar::SessionDayMemo extra_memo;
    auto& memo = own ? native_calendar::window_calendar_memo(*hours) : extra_memo;
    const auto cell_at = [&](std::int64_t ms) -> std::optional<native_calendar::NativeInterval> {
        if (hours == calendar) return usual_slot(ms);
        return native_calendar::interval_containing(*hours, *frame, ms, memo);
    };

    const auto pre = [&](std::int64_t ms) {
        return session_in_premarket(session, tz, ms, host.session_timeframe(), symbol.extended_hours);
    };
    const auto post = [&](std::int64_t ms) {
        return session_in_postmarket(session, tz, ms, host.session_timeframe(), symbol.extended_hours);
    };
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
        const auto* listed = day && !day->spans.empty() ? listed_day(day->spans.front().first) : nullptr;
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
        if (later == opening || later[-1].timestamp != ms) return false;
        // More bars before the next session mean the feed continues through
        // the break, even on overnight markets with no post-market flag. Where
        // the data end with this bar, the day before tells it, as for a requested day.
        if (later != bars.end()) return !day->holds(later->timestamp) || pre(later->timestamp);
        return own || extra_day || internal::TradingCalendarScope::closing_print(ms, tz, session);
    };
    // The key of the daily limits names the session of an instant.
    const auto& text = extra_day ? extra_day->literal() : session;
    const auto day_key = [&](std::int64_t ms) {
        return compat::pine::IntradayCap::session_day_key(ms, text, tz,
            chart && !extra_day ? &clock.flag_day : nullptr);
    };
    // The bars behind one that opens nothing open nothing either up to `ms`, the end of
    // its window or of its early or late trading. A listed date asks for every bar.
    const auto keep = [&](std::int64_t ms) {
        if (first || first_regular || filed || extra_day) return;
        (void)day_key(stamp);
        if (clock.flag_day.holds(stamp)) *alike = std::min(ms, clock.flag_day.until);
    };

    if (!regular) {
        const bool early = pre(stamp);
        // A print exactly at the close does not make the chart an extended one.
        if (chart && !alike && (early || (post(stamp) && post(stamp - 1)))) clock.extended = true;
        const auto in_chart_day = [&](std::int64_t ms) {
            return (pineforge::session_in_market(session, tz, ms) || pre(ms) || post(ms)) && same_date(ms);
        };
        last_regular = closing_print(stamp);
        // The print also opens its session when no other bar of it came.
        first_regular = last_regular && !(before && day_key(*before) == day_key(stamp));
        first = first_regular
            || ((early || post(stamp)) && !last_regular && !(before && in_chart_day(*before)));
        if (alike) {
            const auto date = native_calendar::native_civil_days(
                local_year(stamp, tz), local_month(stamp, tz), local_dayofmonth(stamp, tz));
            if (early) keep(wall_minute_ms(date * 1440 + hours->on_day(date).origin_minutes(), tz));
            else if (post(stamp)) keep(wall_minute_ms((date + 1) * 1440, tz));
            return;
        }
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
        const auto* days = host.foreign_context_ && !by ? active_native_day_partition() : nullptr;
        if (days && !days->empty()) listed_end = days->last_bound;
        else if (const auto* day = listed_day(stamp)) listed_end = day->second;
    }
    // After a comma each window ends on schedule, with a list or without one. So does a requested
    // day: recorded on TradingView, one that stops trading ahead of its hours has no last bar.
    const bool learns = !has_comma(schedule) && !host.running_request()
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

    // Whether the hours open the session of this bar, also right at the close of the one before, as
    // from 17:00 to 17:00. Hours that never close open none.
    const auto reopens = [&] { return !continuous_symbol_session(session); };
    const auto begins = [&] {
        // The kernel knows an input before the chart's first bar, but neither
        // the sessions that a comma splits nor a day beside the usual hours.
        if (!before) return has_comma(schedule) || !facts.in_session || facts.opens_session_day;
        if (edges.opens && same_session_day(*hours, *before, at)) return true;
        if (filed && filed->session_open) return *before < *filed->session_open;
        // Two days on file have two trading dates. Trading on a holiday has the
        // date of a later day, but a first bar of its own: one day on file can hold
        // two sessions of the hours.
        const bool on_file = !several && !filed
            && !internal::TradingCalendarScope::corrected_day(*before, tz, session);
        const auto previous = on_file ? trading_days.held_trading_date(*before) : std::nullopt;
        const auto current = previous ? trading_days.held_trading_date(stamp) : std::nullopt;
        if (current && *previous != *current) return true;
        if (day_key(*before) != day_key(at) && (!current || reopens())) return true;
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
    if (alike) {
        // Two days on file can share a window of the usual hours.
        const bool on_file = trading_days.daily_feed() || !host.trading_dates()->empty();
        const auto date = on_file ? trading_days.held_trading_date(stamp) : std::nullopt;
        if (const auto day = native_calendar::session_day_at(*hours, stamp))
            for (const auto& [open, close] : day->spans)
                if (open <= stamp && stamp < close
                    && (!on_file || (date && trading_days.held_trading_date(close - 1) == date))) keep(close);
        return;
    }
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

source::PineStrategyHost::RequestChart source::PineStrategyHost::request_chart(
        const std::string& timeframe) const {
    if (!takes_whole_chart_bars(timeframe)) return request_chart();
    return {chart_bar_rows(), script_tf_};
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

    // Only the next bar can lie beyond the available data.
    const auto open = pine_time_offset(at, 1, "", "", "", 0, false);
    const auto before = is_na(open) ? std::nullopt : std::optional<std::int64_t>(open);
    const auto next = [&] { return requested_row_after(bar); };

    // A request supplies prints, not decision callbacks: read the facts of a
    // chart decision from the requested hours.
    const auto* calendar = cache.calendar ? &*cache.calendar : nullptr;
    const auto slot = [&](std::int64_t ms) {
        return native_calendar::interval_containing(*calendar, cache.frame, ms, cache.memo);
    };
    const auto edges = [&] {
        return native_calendar::clipped_day_edges(*calendar, cache.frame, at, cache.memo);
    };
    const auto facts = facts_by_hours(at, calendar, cache.frame, !before, cache.memo);
    cache.flags.update(*this, facts, calendar, cache.seconds, before, next, slot, edges);
    if (has_regular_hours() && calendar && !cache.frame.is_calendar())
        tell_regular_words(cache.flags, cache.frame, cache.seconds, at, before, next(), true);
    cache.site = site;
    cache.at = at;
    return cache.flags;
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
    detail::quiet_reads(*this).mark_script_report_point(*this, script_bar_ts);
    // The loaded prefix has report slots but no admitted chart open.
    first_bar_open_ = std::numeric_limits<double>::quiet_NaN();
}

void source::PineStrategyHost::scheduler_mark_curve_point(std::int64_t script_bar_ts) {
    if (source_bar_index_ == 0) first_bar_open_ = current_bar_.open;
    detail::quiet_reads(*this).mark_script_report_point(*this, script_bar_ts);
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
    return foreign_context_ ? nullptr : running_request();
}

const std::string& source::PineStrategyHost::calling_timeframe() const noexcept {
    if (const auto* parent = PineRuntimeSecurityScope::current(*this)) return parent->timeframe;
    const auto* bar = running_request();
    return bar && !bar->timeframe.empty() ? bar->timeframe : script_tf_;
}

const std::string& source::PineStrategyHost::asking_timeframe() const noexcept {
    const auto* const made = request_delivery_stack_.empty()
        ? nullptr : request_delivery_stack_.back().runtime_cursor;
    return made ? made->chart_timeframe : script_tf_;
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
        const PineRuntimeSecurityCursor::Delivery& deliver) {
    Bar read = bar;
    read.timestamp = read_stamp(cursor.timeframe, bar.timestamp);
    const internal::RequestedBarScope requested(internal::RequestedBar{
        *this, -1, cursor.timeframe, cursor.aggregator, cursor.requested_index, read.timestamp});
    // The requests in the expression read the rows of this bar. The row that it comes with can
    // be its first one, or already the first of the next bar, and a bar of another symbol runs as
    // the chart bar opens. A bar shorter than the chart's that goes on behind the chart bar has
    // only the rows that have come (scope_inner_requests).
    std::optional<RuntimeCallerScope> inner;
    auto& contexts = runtime_contexts();
    if (contexts.active_context().serial)
        inner.emplace(contexts, cursor.request_instance,
                      foreign_context_ || complete || !cursor.finer_.value_or(false));
    deliver(read, complete);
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

// A minute chart keeps its own bars and name. Its clock reads a full
// day's worth of minutes on the same session boundaries as one day, and
// in a day of several parts as the part that trades (part_open).
static const std::string& clock_frame(const std::string& tf) {
    static const std::string day = "1D";
    return tf == "1440" ? day : tf;
}

static bool within_day(const std::string& timeframe) {
    return calendar_period_for(clock_frame(timeframe)) == CalendarPeriod::NONE;
}

// Whether time_close() counts these minutes on over a trading date that lasts longer than a day: on a shorter
// chart 1440 of them and those that don't divide a day.
static bool counts_minutes_on(const std::string& timeframe, const std::string& chart_tf) {
    if (!within_day(chart_tf) || internal::same_timeframe(timeframe, chart_tf)) return false;
    if (!within_day(timeframe)) return clock_frame(timeframe) != timeframe;
    const auto seconds = internal::tf_to_clock_seconds(timeframe);
    return seconds > 0 && seconds < kSecPerDay && kSecPerDay % seconds != 0;
}

int64_t source::PineStrategyHost::chart_time_close() const {
    const auto stamp = current_bar_.timestamp;
    if (clock_frame(script_tf_) != script_tf_)
        return pine_time_close(stamp, script_tf_, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
    const auto close = chart_bar_close_ms(stamp);
    return within_day(script_tf_) ? shown_end(stamp, close, script_tf_) : close;
}

// Where a bar within the day ends that opens at `ms` inside the hours of a date which these leave out, such as a
// Saturday that trades: where it would on one that they name. Nothing on any other date.
static std::optional<std::int64_t> close_on_unnamed_date(std::int64_t ms, const std::string& timeframe,
                                                         const std::string& tz, const std::string& session) {
    namespace nc = native_calendar;
    const auto frame = nc::parse_timeframe(timeframe);
    const auto* const hours = frame && !frame->is_calendar() ? nc::kept_calendar(session, tz) : nullptr;
    if (!hours) return std::nullopt;
    auto& memo = nc::window_calendar_memo(*hours);
    if (nc::names_its_date(*hours, ms, memo)) return std::nullopt;
    const auto any_day = nc::hours_on_any_day(*hours, memo);
    const auto bar = nc::interval_containing(any_day.calendar, *frame, ms, any_day.memo);
    if (!bar || ms < bar->eligible_open_ms || ms >= bar->last_traded_close_ms) return std::nullopt;
    // Windows that U joins have one count of bars, so one in front of the break between them ends inside of it.
    const auto day = nc::session_day_at(any_day.calendar, ms, any_day.memo);
    const bool goes_on = day && !day->spans.empty() && bar->last_traded_close_ms < day->spans.back().second;
    return goes_on ? bar->next_period_open_ms : bar->last_traded_close_ms;
}

std::int64_t source::PineStrategyHost::shown_end(
        std::int64_t ms, std::int64_t close, const std::string& timeframe) const {
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    if (is_na(close) || close <= ms) {
        const auto* request = running_request();
        const bool own_bar = internal::same_timeframe(timeframe, session_timeframe());
        const auto chart_end = own_bar && !foreign_context_ && (!request || request->timeframe.empty())
            ? chart_bar_end(ms) : std::nullopt;
        // Any other bar opens on the grid of the hours.
        const auto open = own_bar ? ms : timeframe_time(ms, timeframe, "", "", timeframe, tz, session);
        close = chart_end ? *chart_end : end_of_bar(open, open, timeframe);
        // A list of all trading days says whether such a date is one.
        const auto end = symbol_calendar_.empty() ? close_on_unnamed_date(ms, timeframe, tz, session) : std::nullopt;
        if (end && !is_na(close)) close = std::min(close, *end);
    }
    return shown_close(ms, close, tz, session);
}

int64_t source::PineStrategyHost::chart_bar_close_ms(int64_t stamp) const {
    auto& clock = chart_clock_;
    const auto& timeframe = clock.period ? clock.frame : native_calendar::parse_timeframe(script_tf_);
    const auto period = clock.period ? *clock.period : calendar_period_for(script_tf_);
    // A bar that ends with a date which the usual hours leave out, such as a Saturday, is over with the
    // trading of that date. The run keeps these bars, and by the hours they would end at another time.
    if (!foreign_context_)
        if (const auto close = detail::quiet_reads(*this).left_out_close(stamp)) return *close;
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
    if (clock_frame(script_tf_) != script_tf_) return own_close(stamp, script_tf_);
    if (period != CalendarPeriod::NONE) {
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
        return pine_time_offset(bar_open_ms, bars_back, timeframe, session, tz, timeframe_bars_back, close);
    }
    const auto* site = foreign_context_;
    const auto* requested = running_request();
    // A request of the regular hours steps by the openings that the chart's hours give its bars.
    const auto period = requested ? calendar_period_for(requested->timeframe) : CalendarPeriod::NONE;
    if (takes_regular_hours(period, &asking_timeframe()) || shown_by_stamp(period, bar_open_ms, &asking_timeframe()))
        bar_open_ms = requested->aggregator.bar_label_ms(bar_open_ms);
    // Beside a second feed the chart's own bars stand for a finer input.
    const auto input = site ? requested_input(*site) : request_chart().rows;
    // A request in the chart's own timeframe has the chart's bars.
    const bool input_is_chart = site || ((!requested || is_chart_timeframe(requested->timeframe))
        && (cuts_requests_by_chart_bars() || scheduler_.retained_input_is_chart()));
    const auto& chart_tf = session_timeframe();
    const auto& clock_tf = clock_frame(chart_tf);
    const int clock_seconds = requested ? requested_session().seconds : script_tf_seconds_;
    const bool daily_chart = calendar_period_for(clock_tf) != CalendarPeriod::NONE;
    const auto chart_interval = [&](std::int64_t ms) {
        return requested ? std::nullopt : detail::quiet_reads(*this).script_period_interval(ms);
    };
    // The chart's own timeframe without a session: the chart bars themselves. A chart of 1440 minutes
    // has one for each part of a day, so a day is longer there.
    const bool own_timeframe = session.empty() && (tf.empty()
        || (internal::same_timeframe(tf, clock_tf) && (clock_tf == chart_tf || tf != timeframe)));
    // A longer week or month on a chart of days, weeks or months. `bars_back` counts the chart's bars
    // by the times that they show. From there on each one counts by an instant inside its session:
    // it can show a time outside, such as midnight.
    const bool longer = daily_chart && session.empty() && !own_timeframe
        && calendar_period_for(tf) >= CalendarPeriod::WEEK
        && (tf_is_monthly(tf) || internal::tf_to_clock_seconds(tf) > internal::tf_to_clock_seconds(clock_tf));
    // Whatever the timeframe is, the steps over the bars of such a chart go by these times.
    bool shown = own_timeframe || (daily_chart && session.empty());
    const auto instant_of = [&](std::int64_t stamp) {
        return longer && !shown ? dated_instant(stamp, sym_tz, sym_session, calendar_period_for(tf)) : stamp;
    };
    // There a day, a week or a month that was handed in shows the time of its own row, also where its
    // hours open at another time. One that the run joins shows the stamp of the exchange's own bar, or
    // where its hours open, as it does if that stamp lies ahead of a selected range. `at_hand` says that
    // the run has a row there. Behind the rows a stamp counts if it lies ahead of the hours: rows of that
    // day would keep a later one away.
    const auto row_time = [&](std::int64_t ms, bool at_hand) -> std::optional<std::int64_t> {
        if (!shown || !daily_chart || input_is_chart || requested) return std::nullopt;
        const auto rows = detail::quiet_reads(*this);
        const auto interval = rows.script_calendar_interval(ms);
        if (!interval) return std::nullopt;
        const auto stamp = interval->open_ms;
        if (at_hand || recorded_chart_bar(rows.chart_open_for(stamp))) return stamp;
        const auto usual = rows.calendar_open_for(stamp);
        const auto first = std::lower_bound(input.begin(), input.end(), usual,
            [](const Bar& bar, std::int64_t value) { return bar.timestamp < value; });
        const bool has_rows = first != input.end() && first->timestamp < interval->next_period_open_ms;
        if (has_rows || (stamp < usual && first != input.begin())) return stamp;
        return std::nullopt;
    };
    // So a chart bar can have two names: the time that it shows, by which the steps go, and the opening
    // by its hours, by which the list of trading days and the hours know it.
    const auto hours_open_of = [&](std::int64_t open_ms) {
        return shown && daily_chart && !input_is_chart && !requested
            ? detail::quiet_reads(*this).calendar_open_for(open_ms) : open_ms;
    };
    // A day of that list opens where the list says, unless its bar has a stamp of its own. A list can open a day
    // later than the hours. The bar that the run joins for it counts from the hours, and the run warns.
    const auto shown_open_of = [&](std::int64_t slot) {
        const auto row = row_time(slot, false);
        return row && hours_open_of(*row) != *row ? *row : slot;
    };
    // A chart bar's own open (the input's stamp) and close, as the chart's
    // time and time_close read them (chart_time_close).
    const auto chart_open_of = [&](std::int64_t input_ms) -> std::int64_t {
        if (const auto row = row_time(input_ms, true)) return *row;
        if (const auto interval = chart_interval(input_ms))
            return instant_of(interval->open_ms);
        return input_is_chart ? instant_of(input_ms) : pine_time(
            input_ms, chart_tf, "", "", chart_tf, sym_tz, sym_session);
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
        // A bar of 1440 minutes can show an end behind the one that it has for the run (own_close).
        if (!requested && !site && clock_tf == chart_tf) return chart_bar_close_ms(open_ms);
        return daily_chart ? pine_time_close(open_ms, chart_tf, "", "", chart_tf,
                                             sym_tz, sym_session)
                           : pineforge::detail::symbol_session_time_close(
                                 open_ms, clock_tf, sym_session, sym_tz, clock_tf);
    };
    const auto chart_slot_of = [&](std::int64_t ms) -> std::int64_t {
        if (const auto row = row_time(ms, false)) return *row;
        if (const auto interval = chart_interval(ms))
            return instant_of(interval->open_ms);
        return pine_time(ms, chart_tf, "", "", chart_tf, sym_tz, sym_session);
    };
    // Whether the chart bar that opened at `slot` still trades at the minute `t` of the usual hours.
    // Where the list of all trading days reaches, these also hold a date that it leaves out and the
    // time behind an early close. A chart of weeks or months gives such a minute the close of its next bar.
    const auto still_trades = [&](std::int64_t slot, std::int64_t t) {
        const bool listed = !dates.empty() && t >= dates.front().first && t < dates.back().second;
        return !listed || (symbol_calendar_day(t) != nullptr && chart_close_of(t) > t
                           && (is_na(slot) || chart_close_of(slot) > t));
    };
    // Forward includes the boundary; backward starts with the last whole minute ahead of it.
    // A slot on the wrong side leaves the traded minute itself as the answer. Forward its bar must
    // not be over by then, so each step ahead ends behind the whole bar before it.
    const auto traded_slot = [&](std::int64_t boundary, std::int64_t stride,
                                 auto within) -> std::int64_t {
        // A market with a bar at hand where a night apart has none trades its days off as well.
        using Days = internal::TradingCalendarScope;
        const auto at_hand = stride > 0 ? boundary - 1 : boundary;
        // Behind the rows of a chart of days the nights open as these rows have shown: one that trades its Mondays
        // from Sunday's evening on has each night right in front of its date, also behind a day off.
        const bool behind_rows = shown && daily_chart && boundary > newest_row_ms();
        const bool on_sunday = behind_rows && mondays_open_on_friday(boundary) == std::optional(false);
        const auto rests = on_sunday
                || (session_trades_at(sym_session, sym_tz, at_hand) && Days::rests(at_hand, sym_tz, sym_session))
            ? &Days::day_off : &Days::rests;
        const auto trades = [&](std::int64_t t) {
            return (session_trades_at(sym_session, sym_tz, t) || Days::night_behind_own_date(t, sym_tz, sym_session))
                && !rests(t, sym_tz, sym_session);
        };
        // A step of a shorter timeframe ends a millisecond behind its instant.
        const auto into = (boundary % kTimeOffsetMinuteMs + kTimeOffsetMinuteMs) % kTimeOffsetMinuteMs;
        std::int64_t t = stride > 0 ? boundary : into ? boundary - into : boundary + stride;
        while (within(t) && std::llabs(t - boundary) <= 800LL * 1440 * kTimeOffsetMinuteMs) {
            if (!trades(t)) {
                t = Days::past_closed(t, stride, sym_tz, sym_session);
                continue;
            }
            auto slot = chart_slot_of(t);
            if (behind_rows && !is_na(slot) && slot > newest_row_ms()) {
                // By the hours a night can also trade that these rows leave out, such as Friday's where Mondays
                // open on Sunday. Its bar opens later, so a step back goes on.
                const auto opens = read_opening(slot);
                if (stride < 0 && opens >= boundary) {
                    t = std::min(t, slot) + stride;
                    continue;
                }
                slot = opens;
            }
            if (!is_na(slot) && (stride > 0 ? slot >= boundary : slot < boundary)) return slot;
            if (stride < 0 || still_trades(slot, t)) return t;
            t += stride;
        }
        return na<std::int64_t>();
    };
    // The symbol's session repeats on its local week. Walk actual
    // minutes, including over a clock change that skips a window.
    const auto within_calendar = [](std::int64_t) { return true; };
    const auto input_from = [&](std::int64_t at) {
        auto it = std::lower_bound(input.begin(), input.end(), at,
            [](const Bar& bar, std::int64_t value) { return bar.timestamp < value; });
        // The stamp and the instant of a bar can lie on both sides of `at`.
        while (it != input.end() && instant_of(it->timestamp) < at) ++it;
        while (it != input.begin() && instant_of(std::prev(it)->timestamp) >= at) --it;
        return it;
    };
    // A chart bar that has no finer input stands in the chart's own rows alone.
    const auto own_from = [&](std::int64_t at) -> std::optional<std::int64_t> {
        if (site || requested) return std::nullopt;
        const auto rows = detail::quiet_reads(*this);
        auto own = rows.chart_only_before(at);
        if (!own || instant_of(*own) < at) own = rows.chart_only_after(at - 1);
        while (own && instant_of(*own) < at) own = rows.chart_only_after(*own);
        if (own) own = instant_of(*own);
        return own;
    };
    const auto own_before = [&](std::int64_t before) {
        const auto rows = detail::quiet_reads(*this);
        auto own = site || requested ? std::nullopt : rows.chart_only_before(before);
        while (own && instant_of(*own) >= before) own = rows.chart_only_before(*own);
        return own ? instant_of(*own) : na<std::int64_t>();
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
            if (const auto slot = symbol_calendar_open_from(at); !is_na(slot)) return shown_open_of(slot);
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
        // The next bar at hand can have its label behind the opening of its slot, and `held` can lie between.
        std::int64_t end = held;
        if (const auto it = input_from(held); it != input.end()) {
            const auto label = chart_open_of(it->timestamp);
            const auto slot = slot_at(label);
            if (slot && label < slot->last_traded_close_ms) end = std::min(held, slot->open_ms);
        }
        // A step back can end between two bars. On a chart of days the next one tells how far the one before
        // it goes, which can hold trading on a day off and the date behind it.
        const auto next = daily_chart ? held_open_from(held) : std::nullopt;
        const auto came = next && *next > held ? *next : end;
        auto open = na<std::int64_t>();
        const auto after = native_calendar::labelled_period(hours, own.frame, last, own.memo);
        const auto before = is_na(from) ? after : slot_at(from - 1);
        if (after && before
            && (!daily_chart || native_calendar::opens_a_day(hours, syminfo_, last, own.memo))) {
            auto due = native_calendar::next_open_with_bars(
                hours, syminfo_, own.frame,
                std::max(after->next_input_open_ms, before->next_input_open_ms), last, came, own.memo);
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
        const auto by_hours = hours_open_of(before);
        // A daily bar can show a time ahead of its hours. `before` can lie between the two.
        const auto shown_ahead = [&](std::int64_t slot) {
            const auto open = is_na(slot) ? slot : shown_open_of(slot);
            return !is_na(open) && open < before ? std::optional(open) : std::nullopt;
        };
        if (calendar_chart) {
            if (daily_chart && shown)
                if (const auto open = shown_ahead(symbol_calendar_open_from(by_hours))) return *open;
            // One that began later than its hours shows that, also where `before` lies ahead of it.
            for (auto slot = symbol_calendar_open_before(by_hours); !is_na(slot);
                 slot = symbol_calendar_open_before(slot))
                if (const auto open = shown_open_of(slot); open < before) return open;
        }
        auto it = input_from(before);
        auto prior = own_before(before);
        if (it != input.begin()) prior = std::max(prior, chart_open_of(std::prev(it)->timestamp));
        // A bar can open ahead of its first row at hand, by its stamp or because the data lack the rows before
        // that one. Behind its warmup a live run keeps no rows, but the bar at work and the one before it.
        if (it != input.end())
            if (const auto opened = chart_open_of(it->timestamp); opened < before) prior = std::max(prior, opened);
        if (shown && !requested && !site && it == input.end()) {
            for (const auto known : {chart_flags_.before.value_or(na<std::int64_t>()), current_bar_.timestamp})
                if (known < before) prior = std::max(prior, known);
        }
        if (!is_na(prior) && (it != input.end() || own_from(before))) {
            const std::int64_t slot = missing_slot(prior, na<std::int64_t>(), before);
            return is_na(slot) ? prior : slot;
        }
        // Behind the rows, too, `before` can lie between the time of a day's own bar and its hours.
        if (!is_na(prior) && hours_open_of(prior) > prior) {
            const auto behind = traded_slot(by_hours, kTimeOffsetMinuteMs, within_calendar);
            if (const auto open = shown_ahead(behind)) return *open;
        }
        const auto slot = traded_slot(by_hours, -kTimeOffsetMinuteMs, within_calendar);
        // The last bar at hand goes on up to its close, also where it is stamped ahead of its hours. On a date
        // that the hours leave out it lies behind their last one.
        return !is_na(prior) && (is_na(slot) || slot <= prior || slot < chart_close_of(prior)) ? prior : slot;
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
        if (const auto by_hours = hours_open_of(open_ms);
            calendar_chart && symbol_calendar_day(by_hours) != nullptr) {
            if (const std::int64_t slot = symbol_calendar_open_from(by_hours + 1); !is_na(slot))
                return shown_open_of(slot);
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
        auto end = chart_close_of(open_ms);
        // The usual hours have no end for a bar in the night on the evening of a Saturday that trades.
        if (!daily_chart && internal::TradingCalendarScope::night_behind_own_date(open_ms, sym_tz, sym_session))
            end = end_of_bar(open_ms, end, clock_tf);
        return chart_open_from(past_close(open_ms, end));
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
    // bar (time[bars_back]). Behind its warmup a live run keeps no rows, but the bar at work
    // knows which one came before it, even when the hours would put another one in between.
    // From any other bar past the range step on the calendar.
    const auto prior_chart_open = [&](std::int64_t open_ms) -> std::int64_t {
        if (requested) {
            // A request steps through its own bars, not the chart's rows.
            const auto& noted = requested_session().delivered;
            const auto bars = request_delivery_stack_.empty() ? noted.end()
                : noted.find(RequestedSession::site_of(request_delivery_stack_.back()));
            if (bars != noted.end() && bars->second.current == open_ms)
                return bars->second.before.value_or(na<std::int64_t>());
            const auto prior = requested_open_before(*requested, open_ms);
            return prior ? *prior : chart_open_before(open_ms);
        }
        auto it = input_from(open_ms);
        if (it == input.end() && !own_from(open_ms)) {
            if (open_ms != current_bar_.timestamp) return chart_open_before(open_ms);
            if (chart_flags_.before) return *chart_flags_.before;
        }
        const auto own = own_before(open_ms);
        while (it != input.begin()) {
            --it;
            const std::int64_t prior = chart_open_of(it->timestamp);
            if (prior < open_ms) return std::max(prior, own);
        }
        return own;
    };

    // What the answer shows for a bar of `frame` that holds `ms`, where the hours say `ends`.
    const auto end_shown = [&](std::int64_t ms, std::int64_t ends, const std::string& frame) {
        return session.empty() && within_day(frame) ? shown_end(ms, ends, frame) : ends;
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
        if (close) return end_shown(chart_open, chart_close_of(chart_open), clock_tf);
        chart_open = shown_opening(period, chart_open, &asking_timeframe());
        return requested ? read_stamp(clock_tf, chart_open) : chart_open;
    }
    shown = false;

    // A week or a month opens at its first traded day: the week of Martin
    // Luther King Day 2025 at Tuesday 01-21 on NASDAQ:US_EQ_A, where the
    // calendar reads Monday (te-time-bb-tf-us_eq_a1d). The day the chart's
    // history first trades in the period, when it trades later than the
    // calendar's first session day.
    const auto& requested_tf = tf.empty() ? clock_tf : tf;
    const CalendarPeriod tf_period = calendar_period_for(requested_tf);
    const int tf_seconds = internal::tf_to_clock_seconds(requested_tf);
    // Behind the rows a step goes by the hours, which put the night of a Monday on Friday's evening. Where the
    // rows show it on Sunday's, the last day on file still lasts on that Friday. So the week and the month of such a
    // step are those from Monday's own opening on.
    const auto counted = [&](std::int64_t ms) -> std::int64_t {
        if (site || tf_period < CalendarPeriod::WEEK || !session.empty() || is_na(ms) || ms <= newest_row_ms())
            return ms;
        const auto opens = [&] {
            const NativeDayPartitionScope nominal(nullptr);
            const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
            return session_period_open_ms(ms, sym_tz, sym_session, CalendarPeriod::DAY);
        }();
        return std::max(ms, read_opening(opens));
    };
    // A day in minutes steps from part to part: its own text asks for them (part_open).
    const auto calendar_open_of = [&](std::int64_t ms) -> std::int64_t {
        if (tf_period >= CalendarPeriod::WEEK && session.empty())
            return pine_time(counted(ms), tf, session, tz, clock_tf, sym_tz, sym_session);
        const auto open = timeframe_time(ms, timeframe, session, tz, clock_tf, sym_tz, sym_session);
        const bool day = tf_period == CalendarPeriod::DAY && session.empty() && !is_na(open);
        return day ? read_opening(open) : open;  // as pine_time() has it
    };
    const auto tf_close_of = [&](std::int64_t open_ms) -> std::int64_t {
        const auto end = close_beside_file(counted(open_ms), timeframe, session, tz, clock_tf);
        // as pine_time_close() has it
        return tf_period >= CalendarPeriod::WEEK && session.empty() && !daily_chart && !is_na(end)
            ? read_opening(end) : end;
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
    // Every chart bar of a period asks for the same steps, a longer one goes on from a shorter one, and
    // the calls of one bar begin from the same period.
    using SteppedPeriod = detail::TimeframeChangeState::SteppedPeriod;
    auto* const run = timeframe_bars_back && session.empty() && tz.empty() && !site && !requested
        ? detail::timeframe_change_state(*this) : nullptr;
    const auto mark = run ? internal::TradingCalendarScope::mark(dates) : internal::CalendarMark{};
    const bool ahead = timeframe_bars_back < 0;
    const auto holds = [&](const SteppedPeriod& row) {
        return mark.generation && (row.steps < 0) == ahead && row.mark == mark && row.timeframe == timeframe;
    };
    const SteppedPeriod* asked = nullptr;
    if (run)
        for (const auto& row : run->stepped)
            if (row.bar == chart_open && holds(row)) asked = &row;
    std::int64_t open = asked ? asked->open : tf_open_of(chart_open);
    if (is_na(open) || !shows_text_period(chart_open, requested_tf, session, tz)) return na<int64_t>();
    // A timeframe finer than the chart's steps by its own length and reads
    // the chart bar holding the instant it reaches: time("60", 0, -1) on a
    // daily bar is that bar, time("60", 0, 1) the bar before
    // (te-time-bb-tf-us_eq_a1d / -btc1d / -eurusd1d).
    const int chart_seconds = internal::tf_to_clock_seconds(clock_tf);
    if (timeframe_bars_back != 0 && tf_seconds > 0 && chart_seconds > 0
        && tf_seconds < chart_seconds) {
        // Several days are counted on a chart of weeks as on any other. Each step goes that many trading days
        // from the bar's own one, and the answer is the period that holds the day it comes to. Where a year ends
        // with a shorter period, that is another one than so many periods on. Recorded on TradingView.
        if (const int days = internal::writes_own_hours(session, tz) ? 0 : multi_day_count(requested_tf)) {
            // So many trading days take at least as many dates. A step that ends past the clock is refused at
            // once, not at the end of a long walk.
            (void)projected_bar_time(chart_open, -timeframe_bars_back, tf_seconds);
            if (const auto day = trading_day_from(chart_open, std::int64_t{-days} * timeframe_bars_back))
                return is_na(*day) ? *day : counted_time(*day, requested_tf, session, tz, clock_tf, 0, close)
                                                .value_or(na<std::int64_t>());
        }
        shown = true;  // the answer is a chart bar, by its own time
        // Where the chart bar shows a time outside its hours, the steps begin there.
        const auto from = hours_open_of(chart_open) == chart_open ? open : chart_open;
        const auto before = projected_bar_time(from, -timeframe_bars_back, tf_seconds, true);
        std::int64_t held = chart_open_before(before);
        if (is_na(held)) return na<int64_t>();
        // The bar that the steps begin from opens before the instant as well. It can open with the night in
        // front of a day off, which the search back by the hours gives to the bar before it.
        if (held < chart_open && chart_open < before) held = chart_open;
        return close ? end_shown(held, chart_close_of(held), clock_tf) : held;
    }
    // Several days step along the counted periods that timeframe.change compares, on a chart of a day or longer
    // by trading days (SteppedDays), also over dates without a bar and past both ends of the bars.
    if (const auto value = counted_time(chart_open, requested_tf, session, tz, clock_tf, -timeframe_bars_back, close))
        return *value;
    // A step ends at the next distinct requested open, however many chart
    // slots intervene. Stop if the chart itself can no longer advance.
    // Recorded on TradingView (clock reading).
    // A period's close is asked at a chart bar inside it: the usual opening can
    // lie before the trading of a day that a list lets begin later.
    std::int64_t inside = chart_open;
    const auto first_date = [&](std::int64_t ms) {
        const auto date = internal::session_period_key(ms, sym_tz, sym_session, tf_period);
        return internal::joined_period(date, tf_period, tf_multiplier(requested_tf)).first;
    };
    // A bar in front of the first trading day's open still names the usual opening of this week or month, on a date
    // that doesn't trade. That is no step. Hours over midnight can open a period inside the one before it.
    const auto same_period = [&](std::int64_t candidate) {
        const auto* const hours = tf_period >= CalendarPeriod::WEEK && session.empty()
            ? native_calendar::kept_calendar(sym_session, sym_tz) : nullptr;
        return hours && !hours->all_day() && native_calendar::within_one_date(*hours)
            && first_date(candidate) == first_date(open);
    };
    const auto adjacent_open = [&](std::int64_t at, const auto& advance, const auto& beyond) {
        std::int64_t previous = open;
        while (!is_na(at) && beyond(at, previous)) {
            const auto candidate = tf_open_of(at);
            if (!is_na(candidate) && beyond(candidate, open) && !same_period(candidate)) {
                inside = at;
                return candidate;
            }
            previous = at;
            at = std::llabs(at - open) <= 800LL * 1440 * kTimeOffsetMinuteMs ? advance(at) : na<std::int64_t>();
        }
        return na<std::int64_t>();
    };
    // A period that began before the data opens with them, and every earlier bar of it would only give that
    // opening again. A step back goes on in front of the period instead.
    const auto bar_before_period = [&](std::int64_t at) {
        const auto begun = calendar_open_of(at);
        return chart_open_before(is_na(begun) ? at : std::min(at, begun));
    };
    // On a chart of days a date that the hours leave out, such as a Saturday that trades, can lie behind the
    // last close that they name for its week. Asked there they name that of a later week, so its own week is
    // asked at its opening.
    const auto period_close = [&] {
        const auto closes = tf_close_of(inside);
        if (!daily_chart || tf_period < CalendarPeriod::WEEK || !session.empty() || is_na(closes)) return closes;
        const auto own = first_date(dated_instant(inside, sym_tz, sym_session, tf_period));
        return first_date(closes - 1) > own ? tf_close_of(open) : closes;
    };
    const auto from = open, end = !ahead ? open : asked ? asked->end : past_close(open, period_close());
    int done = 0;
    SteppedPeriod* kept = nullptr;
    if (run) {
        for (auto& row : run->stepped) {
            const bool nearer = ahead ? timeframe_bars_back <= row.steps && row.steps < done
                                      : done < row.steps && row.steps <= timeframe_bars_back;
            if (!nearer || row.open != from || row.end != end || !holds(row)) continue;
            kept = &row;
            done = row.steps;
        }
    }
    if (kept) {
        open = kept->reached;
        inside = kept->inside;
    }
    if (done != timeframe_bars_back) {
        for (; done != timeframe_bars_back && !is_na(open); done += ahead ? -1 : 1) {
            if (ahead) {
                const auto at = chart_open_past(open, done ? past_close(open, period_close()) : end);
                open = adjacent_open(at, next_chart_open, std::greater<>{});
            } else {
                open = adjacent_open(chart_open_before(open), bar_before_period, std::less<>{});
            }
        }
        if (mark.generation) {
            constexpr auto limit = detail::TimeframeChangeState::kSteppedPeriods;
            if (run->stepped.size() < limit) run->stepped.emplace_back();
            kept = &run->stepped[run->next_stepped++ % limit];
            *kept = {timeframe, timeframe_bars_back, from, end, open, inside, chart_open, std::nullopt, mark};
        }
    }
    if (kept) kept->bar = chart_open;
    if (is_na(open)) return na<int64_t>();
    if (!close) return open;
    if (kept && kept->close) return *kept->close;
    const auto closes = session.empty() && counts_minutes_on(timeframe, chart_tf)
        ? pine_time_close(inside, timeframe, session, tz, chart_tf, sym_tz, sym_session)
        : end_shown(inside, period_close(), requested_tf);
    if (kept) kept->close = closes;
    return closes;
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
        const auto& times = unused_rates_ ? unused_rates_->second.effective_from_ms
                                          : account_currency_fx_timestamps_;
        const auto& rates = unused_rates_ ? unused_rates_->second.account_per_quote
                                          : account_currency_fx_rates_;
        pair.times = times.data();
        pair.rates = rates.data();
        pair.count = times.size();
    }
    if (account_currency_fx_scalar_supplied_)
        pair.without_time = unused_rates_ ? unused_rates_->first : account_currency_fx_;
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
    const auto account = supplied_rates();
    const bool from_pairs = std::exchange(account_rates_from_pairs_, false);
    if (from_pairs && !detail::run_consumer(*this).caller_rate_series()) {
        account.timestamps.clear();
        account.rates.clear();
    }
    if (currency_pairs_.empty() || rates_without_names()) return;
    const auto pair = account_rates();
    if (!pair) return;
    account.timestamps.assign(pair->times, pair->times + pair->count);
    for (std::size_t i = 0; i < pair->count; ++i)
        account.rates.push_back(CurrencyRate{pair->rates[i], pair->turned}.of(1.0));
    account_rates_from_pairs_ = true;
}

bool source::PineStrategyHost::has_account_currency_fx_at(std::int64_t at_ms) const noexcept {
    // A run took its rates at its start. Ahead of one the pairs are asked.
    if (settings_in_use() && !unused_rates_) return BacktestEngine::has_account_currency_fx_at(at_ms);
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
    std::optional<PairRates> pair;
    const std::string_view operation = function;
    if (!supplied_symbol_facts_.currency && !unused_rates_ && !foreign_context_
            && operation != "currency_rate") {
        // The orders use the rate without names, so the strategy's own conversions do, too,
        // also where the symbol's default currency has the account's name.
        pair = rates_without_names();
        if (pair) pair->turned = operation == "convert_to_symbol";
    }
    if (!pair) {
        // A currency is worth one unit of itself, even on a chart with no currency.
        if (from == to) return conversion;
        if (!currency_code_valid(account_currency) || !currency_code_valid(symbol_currency))
            return no_answer(kCurrencyInvalid);
        pair = pair_rates(from, to, account_currency);
    }
    if (pair) {
        // The chart's opening quote, without the ledger's fallback for a rate
        // the host never supplied.
        const auto rate = pair->at(
            rate_ms ? *rate_ms : detail::quiet_reads(*this).active_fx_time(at_ms));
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
    // A date that the hours leave out can have a bar of the exchange's own. The one behind it begins a day.
    if (period && period->unit() == Unit::Day && period->count() == 1 && tz == syminfo_.timezone
        && session == syminfo_.session && left_out_day(prev_ms, curr_ms)) return true;
    // A bar of a day can open ahead of the hours that the list gives its date, and counts from these.
    const bool whole_days = tf_is_daily_or_higher(clock_frame(session_timeframe()));
    if (whole_days && period && period->is_calendar() && tz == syminfo_.timezone && session == syminfo_.session) {
        prev_ms = listed_opening_in(prev_ms);
        curr_ms = listed_opening_in(curr_ms);
    }
    // Most bars follow another one of the same day, and so of the same week and month.
    if (period && period->is_calendar() && (period->unit() != Unit::Day || period->count() == 1)) {
        const auto* day = internal::TradingCalendarScope::kept_day(curr_ms, tz, session);
        if (day && day->time.holds(prev_ms) && (period->unit() == Unit::Day || day->longer)) return false;
    }
    const auto opening = [&](std::int64_t ms) {
        static const std::string none;
        return pine_time(ms, frame, none, none, clock_frame(session_timeframe()), tz, session);
    };
    if (period && period->unit() == Unit::Day
        && tz == syminfo_.timezone && session == syminfo_.session) {
        const auto days = scoped_trading_days(true);
        if (period->count() == 1) {
            // Most bars follow another one of the same day.
            if (days.within_one_day(prev_ms, curr_ms)) return false;
            // Days on file, from a daily feed or a trading calendar, are told apart by
            // their dates. A bar outside the hours is in none of them.
            // A bar of a day can have a stamp ahead of the session that it stands for, as at midnight. One
            // within the day can open ahead of the hours that the list gives its date, and counts from these.
            const auto counted = [&](std::int64_t ms) {
                return whole_days ? counting_instant(ms) : listed_opening_in(ms);
            };
            prev_ms = counted(prev_ms);
            curr_ms = counted(curr_ms);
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
            const auto at = counted_as_next(dated_instant(ms, tz, session, unit), tz, session);
            return internal::joined_period(internal::session_period_key(at, tz, session, unit), unit,
                                           period->count()).first;
        };
        return first(prev_ms) != first(curr_ms);
    }
    // The list of all trading days can open a day at another time than the hours do. On that
    // day time(tf) counts from there.
    if (!symbol_calendar().empty() && (symbol_calendar_day(prev_ms) || symbol_calendar_day(curr_ms)))
        return opening(prev_ms) != opening(curr_ms);
    return internal::timeframe_changes(prev_ms, curr_ms, frame, tz, session);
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
            // Each daily row has a trading date of its own. It opens as time("D") shows it.
            feeds.daily_chart = internal::native_feed_period(foreign_context_ ? foreign_context_->tf : input_tf_)
                == internal::daily_feed_period;
            feeds.session_opens = true;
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

// A step over several days goes that many trading days from the bar's own one, and the answer is the period that
// holds the day it comes to. That is so many periods on, but where a year ends on the way its last period can be
// shorter. Recorded on TradingView, on charts of days and of weeks. On a chart within the day, of which there is no
// recording over New Year, a step goes from period to period.
struct source::PineStrategyHost::SteppedDays {
    CountedPeriods& periods;
    const bool by_days;                       // or from period to period
    std::optional<CountedPeriods> dates{};    // the single days, asked for where a year ends

    // The place of the day at `ms` in its period, and that day.
    std::pair<int, SessionPeriod> place_of(const SessionPeriod& period, std::int64_t ms) {
        static const std::string date = "1D";
        const auto& host = periods.host;
        if (!dates) dates.emplace(CountedPeriods{host, date, 1, host.counted_periods(date, 1), nullptr});
        auto day = dates->run ? dates->at(period.open) : std::nullopt;
        int place = 0;
        for (; day && day->close <= ms && day->close < period.close && place + 1 < periods.days; ++place)
            day = dates->at(day->close);
        return {place, day.value_or(period)};
    }
    // The days that a period lacks, as the last one of a year can.
    int missing(const SessionPeriod& period) {
        if (!by_days) return 0;
        const auto year = [&](std::int64_t ms) {
            const auto& symbol = periods.host.syminfo_;
            return native_calendar::native_civil_date(internal::session_period_key(
                ms, symbol.timezone, symbol.session, CalendarPeriod::DAY)).year;
        };
        return year(period.open) == year(period.close)
            ? 0 : periods.days - 1 - place_of(period, period.close - 1).first;
    }
    int missing(const std::optional<SessionPeriod>& period) { return period ? missing(*period) : 0; }

    // The step from the bar at `ms`. `row` holds the last answer to the same call, or none.
    void take(detail::TimeframeChangeState::CountedAnswer& row, const SessionPeriod& period, std::int64_t ms) {
        const bool ahead = row.steps > 0, kept = row.period.open < row.period.close;
        const auto next = [&](const SessionPeriod& from) {
            return ahead ? periods.at(from.close) : periods.before(from.open);
        };
        if (!kept || row.period.open != period.open || row.period.close != period.close) {
            if (kept && row.along && row.period.close == period.open) {  // one on from the last answer
                const int left = missing(ahead ? row.period : *row.along);
                row.along = periods.at(row.along->close);
                row.missing += missing(ahead ? row.along : std::optional(row.period)) - left;
            } else {
                row.missing = ahead ? missing(period) : 0;
                row.along = period;
                for (auto k = row.steps; k && row.along; k += ahead ? -1 : 1) {
                    row.along = next(*row.along);
                    row.missing += missing(row.along);
                }
            }
            row.period = period;
        }
        row.asked = period;
        row.reached = row.along;
        if (!row.missing) return;
        // Such a year's end lies on the way, so each day of the period has an answer of its own.
        const auto [place, day] = place_of(period, ms);
        row.asked.open = std::min(ms, std::max(day.open, period.open));
        row.asked.close = std::max(ms + 1, std::min(day.close, period.close));
        auto lacking = row.missing;
        int over = ahead ? periods.days - 1 - place : place;
        for (; row.reached && over < lacking; over += periods.days) {
            row.reached = next(*row.reached);
            lacking += missing(row.reached);
        }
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

bool source::PineStrategyHost::opens_counted_request(std::int64_t ms, const std::string& tf) const {
    const auto* const read = calling_request();
    return read && read->open_ms == ms && multi_day_count(tf) && internal::same_timeframe(read->timeframe, tf)
        && session_covered_instant_ms(ms, syminfo_.timezone, syminfo_.session) == ms;
}

std::optional<std::int64_t> source::PineStrategyHost::counted_time(
        std::int64_t ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart_tf, std::int64_t steps, bool close) const {
    const int days = multi_day_count(tf);
    if (!days || internal::writes_own_hours(session, tz)) return std::nullopt;
    const auto trading_days = scoped_trading_days(true);
    auto* const state = detail::timeframe_change_state(*this);
    if (!state) return std::nullopt;
    const auto* const read = calling_request();
    const bool own_bar = read && read->open_ms == ms && internal::same_timeframe(read->timeframe, tf);
    // The stamp of a day, a week or a month can lie ahead of the session that it stands for.
    if (!opens_counted_request(ms, tf)) {
        const auto stamp = ms;
        ms = counting_instant(stamp);
        // By the hours that can be a date without trading, as behind a Friday. A list has only days that trade.
        if (row_unit() == CalendarPeriod::DAY && symbol_calendar().empty())
            if (const auto dates = counted_periods(tf, days)) ms = dates->traded_behind(stamp).value_or(ms);
    }
    // The hours behind "extended" move both ends of a period, not its dates.
    const bool own = reads_own_days(ms, session, tz);
    if (!own && !(session == "extended" && (tz.empty() || tz == syminfo_.timezone))) return std::nullopt;
    const auto filed = internal::TradingCalendarScope::corrected_day(ms, syminfo_.timezone, syminfo_.session);
    const auto at = filed && filed->carried ? filed->filed_at : ms;
    const auto series = foreign_context_ ? foreign_context_->feed + 1 : 0;
    const bool by_days = steps && tf_is_daily_or_higher(chart_tf);
    auto& answers = state->answers;
    auto kept = std::find_if(answers.begin(), answers.end(), [&](const auto& row) {
        return row.series == series && row.days == days && row.steps == steps && row.by_days == by_days;
    });
    if (kept == answers.end() || at < kept->asked.open || at >= kept->asked.close) {
        CountedPeriods periods{*this, tf, days, counted_periods(tf, days), nullptr};
        if (!periods.run) return std::nullopt;
        const auto period = periods.at(at);
        if (!period) return std::nullopt;
        if (kept == answers.end()) {
            kept = answers.begin() + state->next_answer++ % answers.size();
            *kept = {};
            kept->series = series;
            kept->days = days;
            kept->steps = steps;
            kept->by_days = by_days;
        }
        kept->last.reset();
        if (steps) SteppedDays{periods, by_days}.take(*kept, *period, at);
        else kept->reached = kept->asked = *period;
    }
    if (!kept->reached) return na<std::int64_t>();
    static const std::string date = "1D", none;
    const auto opening = [&](std::int64_t open) {
        return own ? read_opening(open)
                   : timeframe_time(open, date, session, tz, date, syminfo_.timezone, syminfo_.session);
    };
    if (!close) return opening(kept->reached->open);
    // On a chart shorter than a day a period closes where the next one opens.
    if (!tf_is_daily_or_higher(chart_tf)) return opening(kept->reached->close);
    const auto next = kept->reached->close;
    // The requested bar itself can hold the row of the next date, too: a row stamped at midnight UTC
    // counts with the day before where that day still trades then (input_instant_ms).
    const auto holds_next = [&] {
        constexpr std::int64_t day_ms = 86'400'000;
        const auto rows = calendar_input();
        if (!own_bar || row_unit() != CalendarPeriod::DAY || rows.empty()
            || rows.back().timestamp % day_ms != 0) return false;
        const auto stamp = day_ms * internal::session_period_key(next, syminfo_.timezone, syminfo_.session,
                                                                 CalendarPeriod::DAY);
        return stamp < next && read->aggregator.input_instant_ms(stamp) == stamp;
    };
    const bool goes_on = holds_next();
    auto last = goes_on ? std::nullopt : kept->last;
    if (!last) {
        // The last trading date opens before the next period does.
        CountedPeriods dates{*this, date, 1, counted_periods(date, 1), nullptr};
        const auto day = !dates.run ? std::nullopt : goes_on ? dates.at(next) : dates.before(next);
        if (!day) return std::nullopt;
        last = day->open;
        // The rows can open that date later than the count does, as a Monday without a row of its night. Then this
        // opening still lies in the day on file before it, and the close there would be that one's. Not so a day
        // that the hours leave out, such as a Sunday with a few rows beside them, nor the date with which the next
        // period opens: round the clock its bar carries midnight, also where the list opens that date later.
        using Days = internal::TradingPeriod;
        const auto& on_file = chart_day_partition_;
        const int held = own && !goes_on && !foreign_context_ ? native_day_partition_index(on_file, next - 1) : -1;
        const auto place = static_cast<std::size_t>(std::max(held, 0));
        const auto opens_next = [&] {
            const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
            return on_file.trade_day[place] + internal::session_trading_date_shift_days(hours)
                == internal::session_period_key(next, zone, hours, CalendarPeriod::DAY);
        };
        if (held >= 0 && Days::extra_day(on_file, place) == Days::ExtraDay::none && !opens_next())
            last = std::max(*last, on_file.stamps[place]);
        if (!goes_on) kept->last = last;
    }
    return timeframe_time_close(*last, date, own ? none : session, own ? none : tz, date,
                                syminfo_.timezone, syminfo_.session);
}

std::optional<std::int64_t> source::PineStrategyHost::trading_day_from(std::int64_t ms, std::int64_t steps) const {
    static const std::string date = "1D";
    const auto trading_days = scoped_trading_days(true);
    CountedPeriods days{*this, date, 1, counted_periods(date, 1), nullptr};
    if (!days.run) return std::nullopt;
    // The day of the bar, as counted_time() has it.
    const auto inside = counting_instant(ms);
    const auto filed = internal::TradingCalendarScope::corrected_day(inside, syminfo_.timezone, syminfo_.session);
    auto day = days.at(filed && filed->carried ? filed->filed_at : inside);
    for (; steps > 0 && day; --steps) day = days.at(day->close);
    for (; steps < 0 && day; ++steps) day = days.before(day->open);
    return day ? day->open : na<std::int64_t>();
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

CalendarPeriod source::PineStrategyHost::row_unit() const {
    return calendar_period_for(foreign_context_ ? foreign_context_->tf
        : scheduler_.retained_input_is_chart() ? script_tf_ : input_tf_);
}

internal::RowStamps source::PineStrategyHost::row_stamps() const {
    if (!foreign_context_)
        if (const auto read = detail::quiet_reads(*this).read_row_stamps()) return *read;
    const auto rows = calendar_input();
    return internal::row_stamps(rows.data(), rows.size(), row_unit(), syminfo_.timezone, syminfo_.session);
}

std::int64_t source::PineStrategyHost::dated_instant(
        std::int64_t bar_ms, const std::string& tz, const std::string& session, CalendarPeriod asked) const {
    if (tz != syminfo_.timezone || session != syminfo_.session) return bar_ms;
    auto unit = row_unit();
    // Shorter rows open where they say. The chart bar that they make can show the stamp of a file.
    if (unit == CalendarPeriod::NONE && !foreign_context_
        && detail::quiet_reads(*this).calendar_open_for(bar_ms) != bar_ms) {
        unit = calendar_period_for(script_tf_);
        bar_ms = joined_opening(bar_ms);
    }
    if (const auto own = own_period(bar_ms, asked)) return *own;
    return unit == CalendarPeriod::NONE ? bar_ms
        : internal::TradingPeriod::labelled(bar_ms, unit, tz, session, own_row_stamps());
}

internal::RowStamps source::PineStrategyHost::own_row_stamps() const {
    if (foreign_context_) return internal::RowStamps::plain;
    return detail::quiet_reads(*this).read_row_stamps().value_or(internal::RowStamps::plain);
}

std::int64_t source::PineStrategyHost::day_instant(
        std::int64_t bar_ms, const std::string& tz, const std::string& session) const {
    const auto instant = dated_instant(bar_ms, tz, session);
    return own_row_stamps() == internal::RowStamps::own_close ? instant : std::max(bar_ms, instant);
}

std::optional<std::int64_t> source::PineStrategyHost::own_period(std::int64_t stamp, CalendarPeriod asked) const {
    // Every bar can ask, and one of a day or shorter has no period of its own.
    if (!foreign_context_ && script_tf_seconds_ > 0 && script_tf_seconds_ <= kSecPerDay) return std::nullopt;
    const auto* const openings = early_openings();
    if (const auto own = openings ? openings->own_period(stamp) : std::nullopt) return own;
    // The hours date a bar that the run joins, also where its first date was off and nobody has told the run. A day
    // on file lasts until the next one opens. So the opening of that date lies in the day before, behind its close,
    // and the bar counts from the day that opens next. Not so if a row trades between the two.
    const auto& days = chart_day_partition_;
    const int held = foreign_context_ || !symbol_calendar().empty() ? -1 : native_day_partition_index(days, stamp);
    const auto next = static_cast<std::size_t>(held + 1);
    if (held < 0 || next >= days.stamps.size() || days.stamps[next] >= days.last_bound) return std::nullopt;
    const std::int64_t opens = days.stamps[next];
    const auto rows = calendar_input();
    const auto* const row = std::lower_bound(rows.begin(), rows.end(), stamp,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    if (row != rows.end() && row->timestamp < opens) return std::nullopt;
    if (stamp < internal::partition_day_close_ms(days, next - 1)) return std::nullopt;
    const auto chart = calendar_period_for(script_tf_);
    if (chart < CalendarPeriod::WEEK || asked < CalendarPeriod::WEEK) return opens;
    // An asked month can begin ahead of that first date and end with it, and a week on a chart of months can. The day
    // on file ahead of the bar is one of that period, and the one behind it can be one of the next.
    using Period = internal::TradingPeriod;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto date_of = [&](std::size_t day) {
        return days.trade_day[day] + internal::session_trading_date_shift_days(session);
    };
    auto first = internal::joined_period(date_of(next), chart, tf_multiplier(script_tf_)).first;
    while (first < date_of(next) && Period::extra_day(first, tz, session) != Period::ExtraDay::none) ++first;
    const auto begins = [&](std::int64_t date) { return internal::joined_period(date, asked, 1).first; };
    return begins(first) == begins(date_of(next - 1)) ? std::nullopt : std::optional(opens);
}

std::optional<std::int64_t> source::PineStrategyHost::own_period_asked(
        std::int64_t bar_ms, const std::string& timeframe, const std::string& session, const std::string& sym_tz,
        const std::string& sym_session) const {
    const auto asked = calendar_period_for(timeframe);
    const auto own = session.empty() ? own_period(bar_ms, asked) : std::nullopt;
    return own && sym_tz == syminfo_.timezone && sym_session == syminfo_.session
        && asked != CalendarPeriod::NONE ? own : std::nullopt;
}

std::int64_t source::PineStrategyHost::counting_instant(std::int64_t bar_ms) const {
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    return listed_opening_in(row_unit() == CalendarPeriod::DAY
        ? internal::TradingPeriod::counting_instant(bar_ms, tz, session) : day_instant(bar_ms, tz, session));
}

std::int64_t source::PineStrategyHost::listed_opening_in(std::int64_t bar_ms) const {
    using Days = internal::TradingCalendarScope;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto& timeframe = clock_frame(session_timeframe());
    if (tf_is_daily_or_higher(timeframe)) return Days::opens_in_day(bar_ms, tz, session).value_or(bar_ms);
    const auto seconds = internal::tf_to_clock_seconds(timeframe);
    const auto opens = Days::opens_inside(bar_ms, seconds, tz, session);
    return opens && Days::holds_bar(bar_ms, seconds, tz, session) ? *opens : bar_ms;
}

std::int64_t source::PineStrategyHost::joined_day_instant(std::int64_t bar_ms) const {
    // How the run makes its bars is no question that ends its stretch of quiet ones.
    return tf_is_daily_or_higher(clock_frame(session_timeframe())) && detail::quiet_reads(*this).aggregates_input()
        ? listed_opening_in(bar_ms) : bar_ms;
}

std::optional<native_calendar::NativeSessionDay> source::PineStrategyHost::left_out_day(
        std::int64_t bar_ms, std::optional<std::int64_t> next_ms, bool on_file) const {
    const auto& own_copy = calendar_hours();
    if (!own_copy || own_copy->dated() || !native_calendar::first_day_part(*own_copy)
        || (row_unit() != CalendarPeriod::DAY && !on_file)) return std::nullopt;
    const auto* const dates = trading_dates();
    if (dates && !dates->empty()) return std::nullopt;
    if (!next_ms) {
        const auto rows = calendar_input();
        const auto next = std::upper_bound(rows.begin(), rows.end(), bar_ms,
            [](std::int64_t ms, const Bar& row) { return ms < row.timestamp; });
        // A week or a month that the run joins can open by the hours on Friday's evening, though its Monday begins on
        // Sunday's. Without a row on that evening nothing shows a Saturday that trades.
        if (next == rows.begin() || next[-1].timestamp != bar_ms || next == rows.end()) return std::nullopt;
        next_ms = next->timestamp;
    }
    // Each row of a run is asked, and nearly every one is of a date that the hours name. So that comes first, and
    // the close, which costs the most, last.
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    std::optional<native_calendar::NativeSessionDay> day;
    {
        const NativeDayPartitionScope nominal(nullptr);
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        if (!hours) return std::nullopt;
        auto& memo = native_calendar::window_calendar_memo(*hours);
        if (native_calendar::names_its_date(*hours, bar_ms, memo)) return std::nullopt;
        const auto any_day = native_calendar::hours_on_any_day(*hours, memo);
        day = native_calendar::session_day_at(any_day.calendar, bar_ms, any_day.memo);
    }
    {
        // Among the lists only those of the run count here. The scope in force has the dates that these bars show.
        const internal::TradingCalendarScope listed(nullptr, nullptr, &syminfo_);
        using Days = internal::TradingPeriod;
        if (!day || day->spans.empty() || *next_ms < day->spans.back().second
            || Days::extra_day(day->ordinal, tz, session) == Days::ExtraDay::none) return std::nullopt;
        const auto told = internal::TradingCalendarScope::corrected_day(bar_ms, tz, session, day->ordinal);
        if (told && told->date == day->ordinal) return std::nullopt;
    }
    static const std::string single = "1D", none;
    const NativeDayPartitionScope nominal(nullptr);
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    if (*next_ms < timeframe_time_close(bar_ms, single, none, none, single, tz, session)) return day;
    // With Monday off the next bar opens behind that. A stamp at midnight, by the exchange's clock or by UTC, is
    // only a date and says itself which one, unless the hours open a day at this very time.
    const bool dated = bar_ms == wall_minute_ms(day->ordinal * 1440, tz) || bar_ms == day->ordinal * kMsPerDay;
    return dated && session_period_open_ms(bar_ms, tz, session, CalendarPeriod::DAY) != bar_ms ? day : std::nullopt;
}

SessionCorrections source::PineStrategyHost::left_out_dates(
        PineScheduler::InputView days, const PineScheduler::InputView* rows) const {
    SessionCorrections dates;
    const auto& session = syminfo_.session;
    const auto& off = syminfo_.session_holidays;
    const auto trades_by_day = [&](const native_calendar::NativeSessionDay& day) {
        const auto opens = wall_minute_ms(
            day.ordinal * 1440 + native_calendar::first_day_part(*calendar_hours())->start_minutes(),
            syminfo_.timezone);
        const auto* const row = std::lower_bound(rows->begin(), rows->end(), opens,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        return row != rows->end() && row->timestamp < day.spans.back().second;
    };
    for (std::size_t i = 1; i < days.size(); ++i) {
        const auto day = left_out_day(days[i - 1].timestamp, days[i].timestamp, rows != nullptr);
        if (!day || (rows && !trades_by_day(*day))) continue;
        const auto civil = native_calendar::native_civil_date(day->ordinal);
        const auto date = static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
        if (std::find(off.begin(), off.end(), date) == off.end())
            dates.emplace_back(date, session.substr(0, session.find(':')));
    }
    return dates;
}

std::optional<std::int64_t> source::PineStrategyHost::evening_behind_left_out(std::int64_t bar_ms) const {
    const auto rows = calendar_input();
    const auto at = std::lower_bound(rows.begin(), rows.end(), bar_ms,
        [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
    if (at == rows.begin()) return std::nullopt;
    const auto day = left_out_day(at[-1].timestamp, bar_ms);
    return day ? std::optional<std::int64_t>(day->next_origin_ms) : std::nullopt;
}

std::int64_t source::PineStrategyHost::joined_opening(std::int64_t stamp) const {
    return foreign_context_ ? stamp : std::max(stamp, detail::quiet_reads(*this).calendar_open_for(stamp));
}

bool source::PineStrategyHost::asks_for_window_time(
        const std::string& tf, const std::string& session, const std::string& tz, const std::string& sym_tz,
        const std::string& sym_session) const {
    // The texts of days, weeks and months end with these letters, and no other one does.
    const char unit = tf.empty() ? '\0' : tf.back();
    return (unit == 'D' || unit == 'W' || unit == 'M') && session.empty() && tz.empty() && !foreign_context_
        && !running_request() && !scheduler_.retains_stream() && sym_tz == syminfo_.timezone
        && sym_session == syminfo_.session;
}

// What `ask` says for this bar. On a chart within the day the later bars of the same window of the hours get the
// answer of a `running` one: they lie in its trading day, and so in its week and its month.
template<class Ask>
static std::int64_t once_a_window(source::detail::TimeframeChangeState& run, bool closes, std::int64_t bar_ms,
                                  bool running, const std::string& tf, const std::string& chart_tf,
                                  const SymInfo& symbol, const Ask& ask) {
    auto& times = run.window_times;
    auto kept = std::find_if(times.begin(), times.end(), [&](const auto& one) {
        return one.closes == closes && one.timeframe == tf && one.chart == chart_tf;
    });
    if (kept != times.end() && kept->from <= bar_ms && bar_ms < kept->until) return kept->time;
    run.in_window_time = true;
    struct Asked {
        bool& flag;
        ~Asked() { flag = false; }
    } const asked{run.in_window_time};
    const auto time = ask();
    if (!running || !within_day(chart_tf)) return time;
    const auto* const day = internal::TradingCalendarScope::kept_day(bar_ms, symbol.timezone, symbol.session);
    if (!day || (calendar_period_for(tf) >= CalendarPeriod::WEEK && !day->longer)) return time;
    if (kept == times.end()) kept = times.begin() + run.next_window_time++ % times.size();
    *kept = {tf, chart_tf, closes, bar_ms, day->time.until, time};
    return time;
}

// The same for a `running` bar of a chart of days that asks for a week or a month, or for several of them. The
// later bars of that get its answer. `inside` tells the instant that dates the bar. Longer bars ask for
// themselves: they are few, and one can open on an evening that the hours count for the week or the month before.
template<class Inside, class Ask>
static std::int64_t once_a_period(source::detail::TimeframeChangeState& run, bool closes, std::int64_t bar_ms,
                                  const std::string& tf, const std::string& chart_tf, const SymInfo& symbol,
                                  const Inside& inside, const Ask& ask) {
    using Period = internal::TradingPeriod;
    auto& bar = run.dated_bar;
    if (bar.stamp != bar_ms) {
        const auto at = inside();
        bar = {bar_ms, at, Period::on_list(at, symbol.timezone, symbol.session)};
    }
    auto& times = run.window_times;
    auto kept = std::find_if(times.begin(), times.end(), [&](const auto& one) {
        return one.closes == closes && one.timeframe == tf && one.chart == chart_tf;
    });
    if (kept != times.end() && (kept->bar == bar_ms
            || (bar.listed && kept->from <= bar.inside && bar.inside < kept->until))) return kept->time;
    run.in_window_time = true;
    struct Asked {
        bool& flag;
        ~Asked() { flag = false; }
    } const asked{run.in_window_time};
    const auto time = ask();
    auto until = is_na(time) ? bar.inside
        : Period::shared_until(bar.inside, symbol.timezone, symbol.session, calendar_period_for(tf), tf_multiplier(tf));
    // A bar behind the close asks for the next period.
    if (closes) until = std::min(until, time);
    if (kept == times.end()) kept = times.begin() + run.next_window_time++ % times.size();
    *kept = {tf, chart_tf, closes, bar.inside, until, time, bar_ms};
    return time;
}

// Whether `tf` writes out the week or the month that is the chart's own timeframe. An empty text asks the same.
static bool names_charts_period(const std::string& tf, const std::string& session, const std::string& chart_tf) {
    return !tf.empty() && session.empty() && calendar_period_for(chart_tf) >= CalendarPeriod::WEEK
        && internal::same_timeframe(tf, chart_tf);
}

std::int64_t source::PineStrategyHost::pine_time(
        std::int64_t bar_ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart_tf, const std::string& sym_tz, const std::string& sym_session) const {
    if (const auto own = own_period_asked(bar_ms, tf.empty() ? chart_tf : tf, session, sym_tz, sym_session)) {
        const auto open = pine_time(*own, tf, session, tz, chart_tf, sym_tz, sym_session);
        return open == *own ? bar_ms : open;  // what opens with this bar has its time
    }
    if (names_charts_period(tf, session, chart_tf))
        return pine_time(bar_ms, "", session, tz, chart_tf, sym_tz, sym_session);
    if (asks_for_window_time(tf, session, tz, sym_tz, sym_session))
        if (auto* const run = detail::timeframe_change_state(*this); run && !run->in_window_time) {
            const bool running = bar_ms == current_bar_.timestamp;
            const auto ask = [&] { return pine_time(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session); };
            const auto inside = [&] {
                return counted_as_next(dated_instant(bar_ms, sym_tz, sym_session), sym_tz, sym_session);
            };
            return running && tf.back() != 'D' && calendar_period_for(chart_tf) == CalendarPeriod::DAY
                ? once_a_period(*run, false, bar_ms, tf, chart_tf, syminfo_, inside, ask)
                : once_a_window(*run, false, bar_ms, running, tf, chart_tf, syminfo_, ask);
        }
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return pine_time(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
    }
    const auto& text = tf.empty() ? chart_tf : tf;
    if (session.empty() && clock_frame(text) != text)
        return internal::TradingCalendarScope::part_open(
            bar_ms, pine_time(bar_ms, clock_frame(text), session, tz, chart_tf, sym_tz, sym_session),
            sym_tz, sym_session);
    const auto& chart = clock_frame(chart_tf);
    const auto unit = session.empty() ? calendar_period_for(text) : CalendarPeriod::NONE;
    const auto stamp = bar_ms;
    if (unit >= CalendarPeriod::WEEK)
        bar_ms = dated_instant(bar_ms, sym_tz, sym_session, unit);
    // Several days count such a bar by its own stamp (counted_time).
    else if (unit == CalendarPeriod::DAY && tf_is_daily_or_higher(chart))
        bar_ms = tf_multiplier(text) == 1 ? day_instant(bar_ms, sym_tz, sym_session)
            : std::max(bar_ms, dated_instant(bar_ms, sym_tz, sym_session));
    // A bar that the run joins opens with the usual hours. Where the list opens its date later, a week and a
    // month count from there, and the day keeps the opening of the bar.
    if (unit != CalendarPeriod::NONE && sym_tz == syminfo_.timezone && sym_session == syminfo_.session) {
        const auto opens = joined_day_instant(bar_ms);
        if (opens != bar_ms && unit == CalendarPeriod::DAY && tf_multiplier(text) == 1) return bar_ms;
        bar_ms = unit >= CalendarPeriod::WEEK ? counted_as_next(opens, sym_tz, sym_session) : opens;
    }
    // It reads the arguments' errors, and na outside their hours.
    auto own = pineforge::pine_time(bar_ms, tf, session, tz, chart, sym_tz, sym_session);
    const auto& asked = tf.empty() ? chart : clock_frame(tf);
    if (is_na(own) || sym_tz != syminfo_.timezone || sym_session != syminfo_.session) return own;
    if (!shows_text_period(bar_ms, asked, session, tz)) return na<std::int64_t>();
    // A day opens on the evening that its rows show, and so does a longer period.
    if (unit != CalendarPeriod::NONE) own = read_opening(own);
    if (unit >= CalendarPeriod::WEEK) own = weeks_opening(own);
    // On a chart of the exchange's own days the evening before can be that of a date which the hours leave out.
    if (unit == CalendarPeriod::DAY && tf_multiplier(asked) == 1 && tf_is_daily_or_higher(chart))
        own = std::max(own, evening_behind_left_out(stamp).value_or(own));
    // The list of all trading days also says when a daily bar opens that came as one. A bar
    // that the run joins from shorter ones keeps its own opening.
    if (session.empty() && calendar_period_for(asked) == CalendarPeriod::DAY && tf_is_daily_or_higher(chart)
        && !native_aggregates_input_bars()
        && !internal::TradingCalendarScope::corrected_day(bar_ms, sym_tz, sym_session))
        if (const auto day = internal::TradingCalendarScope::listed_bar(bar_ms, asked, sym_tz, sym_session))
            return day->open;
    if (session.empty() && tf_is_monthly(asked) && tf_multiplier(asked) == 1) {
        const auto& hours = calendar_hours();
        if (!hours || hours->dated() || hours->all_day()
            || internal::TradingPeriod::around(bar_ms, sym_tz, sym_session, CalendarPeriod::MONTH, 1))
            return own;

        // Use the same month as timeframe.change. A session before the first
        // scheduled one can trade, whether or not the hours name their days.
        const auto first = internal::session_period_key(bar_ms, sym_tz, sym_session, CalendarPeriod::MONTH);
        const auto mask = hours->trading_days();
        if (!mask || multi_day_detail::includes_date(mask, first)) return own;
        const auto nominal = session_period_open_ms(bar_ms, sym_tz, sym_session, CalendarPeriod::MONTH);
        const auto bars = calendar_input();
        const auto instant = [&](const Bar& bar) { return dated_instant(bar.timestamp, sym_tz, sym_session); };
        const auto opens_before = [&](const Bar& bar, std::int64_t t) { return instant(bar) < t; };
        auto seen = std::lower_bound(bars.begin(), bars.end(), nominal, opens_before);
        // Only a row inside the hours shows a date that they leave out, or an evening alone. One in front of
        // Monday's open lies in the Sunday's session by the clock.
        while (seen != bars.end() && instant(*seen) <= bar_ms) {
            using Days = internal::TradingCalendarScope;
            const auto at = instant(*seen);
            const auto opens = session_covered_instant_ms(at, sym_tz, sym_session);
            if (opens <= at || Days::holds_extra_date(at, sym_tz, sym_session, true)
                || Days::holds_evening(at, sym_tz, sym_session)) break;
            seen = std::lower_bound(seen, bars.end(), opens, opens_before);
        }
        const auto held = seen != bars.end() && instant(*seen) <= bar_ms
            ? internal::session_period_key(instant(*seen), sym_tz, sym_session, CalendarPeriod::DAY) : first - 1;
        // A stream retains its warmup and the extra dates it has seen since.
        const auto* run = !foreign_context_ && scheduler_.retains_stream() ? detail::held_host_run(*this) : nullptr;
        for (auto date = first; !multi_day_detail::includes_date(mask, date); ++date) {
            if (date == held)
                return session_period_open_ms(instant(*seen), sym_tz, sym_session, CalendarPeriod::DAY);
            std::int64_t open;
            if (run && run->live_days.find(date, open) && open <= bar_ms) return open;
        }
        return own;
    }
    return counted_time(bar_ms, asked, session, tz, chart, 0, false).value_or(own);
}

// Every bar of a chart of days names the last trading day of its week and its month, as recorded on TradingView,
// also a date that the hours leave out, such as a Saturday: the exchange has told of it ahead. A run over history
// has a row of such a date behind `end`, and that shows it. A live run learns of it with its own bar. With a night
// in front of the day a row on Friday's evening shows nothing, since it can be Monday's. Where such a night lies
// apart from the day, and beside the exchange's own days, the days on file say it already.
std::int64_t source::PineStrategyHost::close_with_left_out_dates(
        std::int64_t end, CalendarPeriod unit, int count) const {
    const auto rows = calendar_input();
    const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
    const auto* calendar = native_calendar::kept_calendar(hours, zone);
    if (is_na(end) || rows.empty() || !chart_day_partition_.empty() || !symbol_calendar().empty()
        || !calendar || calendar->dated() || native_calendar::first_day_part(*calendar)) return end;
    using Days = internal::TradingCalendarScope;
    using Period = internal::TradingPeriod;
    const auto last = internal::session_period_key(end - 1, zone, hours, CalendarPeriod::DAY);
    const auto shift = internal::session_trading_date_shift_days(hours);
    for (auto date = internal::joined_period(last, unit, count).last; date > last; --date) {
        if (Period::extra_day(date, zone, hours) == Period::ExtraDay::none) continue;
        // Another text of hours can end the loan of these, so ask for them again.
        calendar = native_calendar::kept_calendar(hours, zone);
        const auto any_day = native_calendar::hours_on_any_day(
            *calendar, native_calendar::window_calendar_memo(*calendar));
        const auto day = native_calendar::session_day_at(any_day.calendar,
            wall_minute_ms((date - shift) * 1440 + calendar->origin_minutes(), zone), any_day.memo);
        if (!day || day->spans.empty()) continue;
        const auto opens = day->spans.front().first, closes = day->spans.back().second;
        // A daily row trades on the date for which its stamp stands. One at midnight UTC can lie on the evening
        // before, as Monday's does on a Sunday in New York's winter beside 0400-2000.
        const bool of_days = row_unit() != CalendarPeriod::NONE;
        const auto around = of_days ? std::int64_t{1000} * kSecPerDay : 0;
        const auto instant = [&](const Bar& bar) {
            return of_days ? dated_instant(bar.timestamp, zone, hours) : bar.timestamp;
        };
        const auto trades = [&](std::int64_t at) {
            return opens <= at && at < closes && Days::holds_extra_date(at, zone, hours, true);
        };
        const auto* row = std::lower_bound(rows.begin(), rows.end(), opens - around,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        while (row != rows.end() && row->timestamp < closes + around && !trades(instant(*row))) ++row;
        if (row == rows.end() || row->timestamp >= closes + around) continue;
        // Trading on a day off that the run lists counts for the next trading day.
        const auto listed = Days::corrected_day(instant(*row), zone, hours);
        if (!listed || !listed->carried) return closes;
    }
    return end;
}

// On a chart of days a week or a month ends with its last trading day. Where the exchange's file ends before
// that, only later rows could show which day it is, and a script doesn't know them yet: the hours and the run's
// lists say it. On a date that the hours leave out, such as a Saturday, the rows still do.
std::int64_t source::PineStrategyHost::close_beside_file(
        std::int64_t bar_ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart) const {
    const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
    const auto& asked = tf.empty() ? chart : tf;
    const auto unit = session.empty() ? calendar_period_for(asked) : CalendarPeriod::NONE;
    const bool of_days = unit != CalendarPeriod::NONE && tf_is_daily_or_higher(chart);
    if (of_days) bar_ms = counted_as_next(bar_ms, zone, hours);
    const auto close = [&] {
        const auto end = timeframe_time_close(bar_ms, tf, session, tz, chart, zone, hours);
        return of_days ? weeks_close(end) : end;
    };
    if (!of_days || unit < CalendarPeriod::WEEK || foreign_context_) return close();
    // Inside a request a week and a month end as they do on its chart.
    const auto* const request = running_request();
    const auto& bars = request ? clock_frame(script_tf_) : chart;
    const bool single_days = calendar_period_for(bars) == CalendarPeriod::DAY && tf_multiplier(bars) == 1;
    const auto last_close = [&] {
        return single_days ? close_with_left_out_dates(close(), unit, tf_multiplier(asked)) : close();
    };
    if (request) return last_close();
    const auto feed = std::find_if(native_security_feeds_.begin(), native_security_feeds_.end(),
        [](const auto& one) {
            return !one.behind.empty() && internal::native_feed_period(one.tf) == internal::daily_feed_period;
        });
    const auto& days = chart_day_partition_;
    const int behind = feed == native_security_feeds_.end() || days.empty() ? -1
        : native_day_partition_index(days, feed->behind.front());
    if (behind < 1) return last_close();
    using Period = internal::TradingPeriod;
    const auto date = internal::session_period_key(dated_instant(bar_ms, zone, hours), zone, hours,
                                                   CalendarPeriod::DAY);
    const auto on_file = days.trade_day[static_cast<std::size_t>(behind) - 1]
        + internal::session_trading_date_shift_days(hours);
    const auto first = [&](std::int64_t on) {
        return internal::joined_period(on, unit, tf_multiplier(asked)).first;
    };
    if (first(on_file) > first(date) || Period::extra_day(date, zone, hours) != Period::ExtraDay::none)
        return close();
    const NativeDayPartitionScope by_hours(nullptr);
    const auto lists = internal::TradingCalendarScope::scheduled(zone, hours);
    return close();
}

std::int64_t source::PineStrategyHost::pine_time_close(
        std::int64_t bar_ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart_tf, const std::string& sym_tz, const std::string& sym_session) const {
    if (const auto own = own_period_asked(bar_ms, tf.empty() ? chart_tf : tf, session, sym_tz, sym_session))
        return pine_time_close(*own, tf, session, tz, chart_tf, sym_tz, sym_session);
    if (names_charts_period(tf, session, chart_tf))
        return pine_time_close(bar_ms, "", session, tz, chart_tf, sym_tz, sym_session);
    if (asks_for_window_time(tf, session, tz, sym_tz, sym_session))
        if (auto* const run = detail::timeframe_change_state(*this); run && !run->in_window_time) {
            const bool running = bar_ms == current_bar_.timestamp;
            const auto ask = [&] { return pine_time_close(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session); };
            const auto inside = [&] {
                return counted_as_next(dated_instant(bar_ms, sym_tz, sym_session), sym_tz, sym_session);
            };
            return running && tf.back() != 'D' && calendar_period_for(chart_tf) == CalendarPeriod::DAY
                ? once_a_period(*run, true, bar_ms, tf, chart_tf, syminfo_, inside, ask)
                : once_a_window(*run, true, bar_ms, running, tf, chart_tf, syminfo_, ask);
        }
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return pine_time_close(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
    }
    const auto& text = tf.empty() ? chart_tf : tf;
    static const std::string whole_day = "1D";
    const auto day_close = [&] {
        return pine_time_close(bar_ms, whole_day, session, tz, chart_tf, sym_tz, sym_session);
    };
    // Where U joins a night and a day, a trading date can last longer than 24 hours: a Monday's that opens on
    // Friday's evening, or one for which a day off before it trades. Recorded on TradingView on a chart of 15
    // minutes: the minutes of a longer bar are counted on from the opening of that date, over the weekend and the
    // day off, and its own close alone cuts them. Minutes that divide a day come to the same times anyway. The
    // bars of a chart or a request in these minutes begin their count again each day. Nothing is recorded of them,
    // and they end by that count.
    const auto counted_on = [&](std::int64_t end, const auto& closing) {
        if (is_na(end) || !counts_minutes_on(text, chart_tf)) return end;
        const std::int64_t opens = pine_time(bar_ms, whole_day, session, tz, chart_tf, sym_tz, sym_session);
        const std::int64_t closes = closing();
        if (is_na(opens) || is_na(closes) || bar_ms < opens || closes - opens <= kSecPerDay * 1000) return end;
        const auto filed = internal::TradingCalendarScope::corrected_day(bar_ms, sym_tz, sym_session);
        const auto* const hours = native_calendar::kept_calendar(filed ? filed->hours : sym_session, sym_tz);
        if (!hours || !session_grid_policy::joined_over_night(native_calendar::schedule_at(*hours, bar_ms)))
            return end;
        const auto step = std::int64_t{1000} * internal::tf_to_clock_seconds(text);
        const auto until = opens + ((bar_ms - opens) / step + 1) * step;
        return until < closes ? until : last_moment(closes, sym_tz, sym_session);
    };
    if (session.empty() && clock_frame(text) != text) {
        const std::int64_t closes = day_close();
        return counted_on(internal::TradingCalendarScope::part_close(bar_ms, closes, sym_tz, sym_session),
                          [closes] { return closes; });
    }
    const auto& chart = clock_frame(chart_tf);
    const auto unit = session.empty() ? calendar_period_for(text) : CalendarPeriod::NONE;
    const auto stamp = bar_ms;
    // As for time(): the stamp of a daily bar can lie inside the day before, which a list closes there.
    if (unit == CalendarPeriod::DAY && tf_is_daily_or_higher(chart) && !opens_counted_request(bar_ms, text))
        bar_ms = tf_multiplier(text) == 1 ? day_instant(bar_ms, sym_tz, sym_session)
            : std::max(bar_ms, dated_instant(bar_ms, sym_tz, sym_session));
    else if (unit >= CalendarPeriod::WEEK)
        bar_ms = own_row_stamps() == internal::RowStamps::plain ? joined_opening(bar_ms)
            : dated_instant(bar_ms, sym_tz, sym_session);
    const bool own_hours = sym_tz == syminfo_.timezone && sym_session == syminfo_.session;
    if (unit != CalendarPeriod::NONE && own_hours) bar_ms = joined_day_instant(bar_ms);
    const auto own = own_hours ? close_beside_file(bar_ms, tf, session, tz, chart)
        : pineforge::pine_time_close(bar_ms, tf, session, tz, chart, sym_tz, sym_session);
    const auto& asked = tf.empty() ? chart : clock_frame(tf);
    if (is_na(own) || !own_hours) return own;
    if (!shows_text_period(bar_ms, asked, session, tz)) return na<std::int64_t>();
    if (session.empty() && within_day(asked)) return shown_end(bar_ms, counted_on(own, day_close), asked);
    // On a chart of the exchange's own days the next bar can show a date that the hours leave out.
    if (unit == CalendarPeriod::DAY && tf_multiplier(asked) == 1 && tf_is_daily_or_higher(chart))
        if (const auto day = left_out_day(stamp)) return day->spans.back().second;
    // On a chart within the day a week and a month close where the next one opens, as pine_time() tells it.
    if (unit >= CalendarPeriod::WEEK && !tf_is_daily_or_higher(chart)) return read_opening(own);
    // Only the hours and the lists end a day. Where its last bars are missing, it ends at the
    // usual time all the same, as recorded on TradingView.
    return counted_time(bar_ms, asked, session, tz, chart, 0, true).value_or(own);
}

std::int64_t source::PineStrategyHost::own_close(std::int64_t open, const std::string& timeframe) const {
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    if (!within_day(timeframe)) {
        const auto close = pine_time_close(open, timeframe, "", "", timeframe, tz, session);
        // The rows of 1440 minutes end with the day, also where time_close() shows a moment more. On a date
        // that lasts longer than a day they end with their minutes.
        const auto& day = clock_frame(timeframe);
        return day == timeframe ? close
            : std::min({close, pine_time_close(open, day, "", "", timeframe, tz, session),
                        open + std::int64_t{1000} * kSecPerDay});
    }
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return own_close(open, timeframe);
    }
    // A request counts its bars from where the exchange's own bar opens a day late, also while the days on
    // file aren't in force for its rows.
    std::optional<NativeDayPartitionScope> on_file;
    if (!foreign_context_ && !chart_day_partition_.late_opens.empty()) on_file.emplace(&chart_day_partition_);
    return timeframe_time_close(open, timeframe, "", "", timeframe, tz, session);
}

// The bars show which listed holidays were traded, and which evening beside a
// weekend where the hours open on both. They are searched once for each symbol
// of a run; a live run adds the days that begin later. The calendar's last
// answers lie beside them. Without a listed date and without two evenings only
// a caller that asks the calendar on every bar (`keep`) needs any of it. The bars
// of a chart of days can also show dates that the hours leave out.
internal::EarlyOpenings* source::PineStrategyHost::early_openings(bool keep) const {
    // Only a comma can leave the evening open, and a comma or a U can part a night from its day.
    // Every bar asks: look for one first, here and not in the library. The chart's own hours and
    // dates are the same for the whole run, so one look is enough for them.
    if (!keep && !foreign_context_ && chart_clock_.no_openings) return nullptr;
    const auto& session = syminfo_.session;
    const bool of_days = !foreign_context_ && script_tf_seconds_ == kSecPerDay;
    const auto parts = [&](char c) {
        return c == ',' || (c == 'U' && (of_days || row_unit() >= CalendarPeriod::WEEK));
    };
    if (!keep && syminfo_.session_holidays.empty() && syminfo_.session_corrections.empty()
        && std::none_of(session.begin(), session.end(), parts)) {
        // The run has named its timeframes by then (scheduler_name_timeframes).
        if (!foreign_context_ && chart_clock_.period) chart_clock_.no_openings = true;
        return nullptr;
    }
    std::optional<internal::EarlyOpenings>* kept = nullptr;
    if (foreign_context_) kept = &requested_session().openings;
    else if (auto* run = detail::timeframe_change_state(*this)) kept = &run->openings;
    if (!kept) return nullptr;
    if (!*kept) {
        const auto bars = calendar_input();
        const auto& hours = calendar_hours();
        auto& openings = kept->emplace();
        openings.hours = hours ? &*hours : nullptr;
        openings.days = foreign_context_ ? foreign_context_->dates.get() : &symbol_calendar_;
        openings.unit = row_unit();
        const auto& row_tf = foreign_context_ ? foreign_context_->tf : input_tf_;
        const bool within_a_day = internal::tf_is_shorter_than_day(row_tf);
        if (within_a_day) openings.width_ms = std::int64_t{1000} * internal::tf_to_clock_seconds(row_tf);
        if (openings.unit >= CalendarPeriod::WEEK) openings.count = tf_multiplier(row_tf);
        openings.evenings = within_a_day && hours && native_calendar::opens_both_evenings(*hours);
        // On a chart of the exchange's own days the bar of a date that the hours leave out counts for that
        // date, as if the run had listed it with the usual hours. What the run says of the date comes first.
        if (of_days && openings.unit == CalendarPeriod::DAY && scheduler_.retained_input_is_chart()
            && hours && native_calendar::splits_overnight(*hours)) {
            openings.bars_of = left_out_dates(bars, nullptr);
            openings.dated = detail::with_dates(syminfo_, openings.bars_of);
        }
        // Any other rows show such a date where they open inside the hours, and trading on a day off can
        // count for it. With a night in front of the day the search below sees it by itself.
        if (!openings.dated && hours && native_calendar::within_one_date(*hours))
            internal::TradingCalendarScope::name_shown_dates(syminfo_, bars.data(), bars.size(), openings);
        internal::TradingCalendarScope::find_early_openings(
            dated_symbol(&openings), bars.data(), bars.size(), openings);
    }
    return &**kept;
}

internal::TradingCalendarScope source::PineStrategyHost::scoped_trading_days(bool keep) const {
    const auto* const openings = early_openings(keep);
    const bool of_days = script_tf_seconds_ < 0 || script_tf_seconds_ >= kSecPerDay;
    if (foreign_context_)
        return {nullptr, foreign_context_->dates.get(), &dated_symbol(openings), openings, nullptr, &print_at, this,
                nullptr, &PineScheduler::row_before, of_days};
    const bool daily = !native_security_feeds_.empty() && has_native_daily_feed();
    return {daily ? &chart_day_partition_ : nullptr, &symbol_calendar_, &dated_symbol(openings), openings, nullptr,
            &print_at, this, &stands_for, &PineScheduler::row_before, of_days};
}

std::int64_t source::PineStrategyHost::stands_for(const void* host, std::int64_t stamp) {
    const auto& self = *static_cast<const PineStrategyHost*>(host);
    return self.day_instant(stamp, self.syminfo_.timezone, self.syminfo_.session);
}

namespace {

using LiveCloses = source::detail::TimeframeChangeState::LiveCloses;
using Days = internal::TradingCalendarScope;

// Whether a day closes at `close` ahead of its usual hours.
bool closes_early(std::int64_t close, const SymInfo& symbol) {
    const auto day = Days::usual_day(close - 1, symbol.timezone, symbol.session);
    return day && close < day->close;
}

// Whether the feed of a live run is known to send the prints at its closes: it has announced
// them, or the day before ended with one. A feed that trades outside its hours has none.
bool sends_prints(const source::PineStrategyHost& host, const LiveCloses& live, const SymInfo& symbol) {
    const auto* const spec = source::detail::run_spec(host);
    if (spec && spec->closing_prints) return true;
    return !live.outside && live.day_before != LiveCloses::none && Days::opens_at_close(live.day_before, symbol);
}

// Whether the newest row, which lies at the close of its day, is the print there. Trading outside
// the hours says no. A feed without any on its usual days can still go on behind an early close,
// as recorded on TradingView for shares. So there it has to be known for its prints.
bool newest_is_print(const source::PineStrategyHost& host, const LiveCloses& live, const SymInfo& symbol) {
    return sends_prints(host, live, symbol) || (!live.outside && !closes_early(live.close, symbol));
}

// The record of a live run. It begins with what `rows`, those of its warmup, tell.
LiveCloses* live_closes(const source::PineStrategyHost& host, source::PineScheduler::InputView rows,
                        const SymInfo& symbol) {
    auto* const run = source::detail::timeframe_change_state(host);
    if (!run) return nullptr;
    auto& live = run->live_closes;
    if (live.newest != LiveCloses::none || rows.empty()) return &live;
    const auto outside = Days::first_outside(rows.data(), rows.size(), symbol);
    live.outside = outside <= rows.back().timestamp;
    const auto without_early = [&](const Bar* end) {
        while (end != rows.begin() && Days::traded_early(end[-1].timestamp, symbol)) --end;
        return end;
    };
    const Bar* const end = without_early(rows.end());
    if (end == rows.begin()) return &live;
    live.newest = end[-1].timestamp;
    const auto day = Days::closing_day(live.newest, symbol.timezone, symbol.session);
    if (!day) return &live;
    live.close = day->close;
    live.until = day->until;
    const Bar* const first = std::lower_bound(rows.begin(), end, day->from,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    if (first != end) live.first = first->timestamp;
    const Bar* const before = without_early(first);
    if (before != rows.begin()) live.day_before = before[-1].timestamp;
    // Its rows tell of the last one at a usual close (print_at), and not at an early one.
    if (live.newest == live.close && closes_early(live.close, symbol)) {
        // Early rows of the next date can stand behind it. They say nothing of it.
        live.outside = outside < live.newest;
        if (sends_prints(host, live, symbol)) live.prints.push_back(live.close);
        live.outside = outside <= rows.back().timestamp;
    }
    return &live;
}

}  // namespace

void source::PineStrategyHost::note_live_close(std::int64_t ms) const {
    const auto rows = scheduler_.retained_input();
    if (foreign_context_ || row_unit() != CalendarPeriod::NONE
        || (!rows.empty() && ms <= rows.back().timestamp)) return;
    const auto trading_days = scoped_trading_days();
    auto* const live = live_closes(*this, rows, syminfo_);
    if (!live || ms <= live->newest) return;
    if (ms > live->close && !live->outside) live->outside = Days::trades_outside(ms, syminfo_);
    if (ms > live->close && Days::traded_early(ms, syminfo_)) return;
    bool trades = true;  // the hours or an earlier row show that its date does
    const bool opens = ms >= live->until;
    // A date can get hours of its own while the run is in it.
    if (opens || lists_trading_days()) {
        const auto day = Days::closing_day(ms, syminfo_.timezone, syminfo_.session);
        if (opens) {
            trades = day && day->trades;
            live->day_before = live->newest;
            live->first = ms;
            live->until = day ? day->until : ms;
        }
        live->close = day ? day->close : LiveCloses::none;
    }
    live->newest = ms;
    if (ms == live->close && trades && newest_is_print(*this, *live, syminfo_)) live->prints.push_back(ms);
}

bool source::PineStrategyHost::print_at(const void* host, std::int64_t close, std::int64_t ms) {
    const auto& self = *static_cast<const PineStrategyHost*>(host);
    const bool live = self.scheduler_.retains_stream() && !self.foreign_context_;
    const bool by_day = self.row_unit() != CalendarPeriod::NONE;  // such rows show no print
    if (by_day && (live || self.foreign_context_)) return false;
    const auto& symbol = self.syminfo_;
    auto rows = by_day ? PineScheduler::InputView{} : self.calendar_input();
    const bool early = closes_early(close, symbol);
    if (!live || (!rows.empty() && (early ? close < rows.back().timestamp : close <= rows.back().timestamp))) {
        if (ms != close) return false;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        // The chart's own bars can lack the print that a feed beside them has.
        const auto has_row = [&] {
            const auto* const row = std::lower_bound(rows.begin(), rows.end(), close,
                [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
            return row != rows.end() && row->timestamp == close;
        };
        const bool beside = !self.foreign_context_ && self.aux_security_feed_enabled();
        if (beside && !has_row()) rows = {self.aux_security_bars_.data(), self.aux_security_bars_.size()};
        if (beside && self.aux_security_finer_feed_enabled() && !has_row()) {
            const auto& finer = self.aux_security_finer_feed_->rows();
            rows = {finer.data(), finer.size()};
        }
#endif
        return Days::has_print(close, rows.data(), rows.size(), symbol,
                               self.get_syminfo_metadata("closing_prints") > 0)
            // Behind an early close a feed or a bar of the chart beside these rows can go on, too.
            && (!early || self.foreign_context_ || !self.goes_on_from(close + 1));
    }
    // A row that comes as trades has the time of its first one.
    if (ms - close >= std::int64_t{1000} * internal::tf_to_clock_seconds(self.input_tf_)) return false;
    const auto* const known = live_closes(self, rows, symbol);
    if (!known) return false;
    if (std::binary_search(known->prints.begin(), known->prints.end(), close)) return true;
    // One that still has to come.
    return close == known->close && known->newest < close && sends_prints(self, *known, symbol);
}

std::int64_t source::PineScheduler::row_before(const void* host, std::int64_t ms) {
    const auto& self = *static_cast<const PineStrategyHost*>(host);
    // Rows of days show no evening: each one stands for all of its day.
    if (self.row_unit() != CalendarPeriod::NONE) return ms - 1;
    const auto rows = self.calendar_input();
    const auto* const next = std::lower_bound(rows.begin(), rows.end(), ms,
        [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
    const auto known = next == rows.begin() ? LiveCloses::none : next[-1].timestamp;
    if (next != rows.end() || !self.scheduler_.retains_stream() || self.foreign_context_) return known;
    // Behind its warmup a live run knows the newest day by its first row and its newest one.
    const auto* const live = live_closes(self, rows, self.syminfo_);
    if (!live || live->newest <= known) return known;
    return live->newest < ms ? live->newest : live->first < ms ? live->first : live->day_before;
}

bool source::PineStrategyHost::print_follows(std::int64_t close) const {
    if (!scheduler_.retains_stream() || foreign_context_
        || !internal::TradingCalendarScope::closing_print(close, syminfo_.timezone, syminfo_.session)) return false;
    const auto chart = detail::run_consumer(*this).script_calendar_interval(close);
    return chart && chart->open_ms == close;
}

std::optional<std::int64_t> source::PineStrategyHost::print_behind(std::int64_t at) const {
    if (!scheduler_.retains_stream() || foreign_context_) return std::nullopt;
    // The warmup knows the rows behind its own.
    const auto rows = scheduler_.retained_input();
    if (!rows.empty() && at < rows.back().timestamp) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    const auto day = Days::closing_day(at, syminfo_.timezone, syminfo_.session);
    const auto width = std::int64_t{1000} * internal::tf_to_clock_seconds(input_tf_);
    if (!day || at >= day->close || day->close - at > width) return std::nullopt;
    return print_follows(day->close) ? std::optional(day->close) : std::nullopt;
}

std::optional<std::int64_t> source::PineStrategyHost::due_after(
        std::int64_t open_ms, std::int64_t chart_open_ms, bool* beside, bool runs) const {
    const auto& run = NativeExecutionConsumer::bound(*this);
    // The requests wait with the chart bar for a closing print that the feed has announced.
    if (const auto print = run.closing_print_due(*this, open_ms)) {
        if (beside) *beside = true;
        return print;
    }
    // A trading calendar gives the ends of its days without a next input. Only behind an early
    // one the chart bar can still take an input that these days don't tell of.
    const auto* const spec = detail::run_spec(*this);
    const bool listed = !symbol_calendar_.empty();
    if (!listed && syminfo_.session_corrections.empty() && syminfo_.session_holidays.empty()
        && !(spec && spec->closing_prints)) return std::nullopt;
    const auto* hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
    const auto input = native_calendar::parse_timeframe(input_tf_);
    if (!hours || !input) return std::nullopt;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    // A daily bar can carry a stamp from the break before its session.
    const auto trading_days = scoped_trading_days();
    const auto& symbol = dated_symbol(early_openings());
    const auto at = input->is_fixed() ? open_ms
        : session_covered_instant_ms(open_ms, syminfo_.timezone, syminfo_.session);
    const auto slot = native_calendar::interval_containing(*hours, *input, at, memo);
    if (!slot) return std::nullopt;
    constexpr auto any_time = std::numeric_limits<std::int64_t>::max();
    // A listed date can trade on after the usual hours.
    const auto behind = open_ms + native_calendar::fixed_bucket_ms(*input);
    if (!listed && behind > open_ms && behind < slot->next_input_open_ms
        && !native_calendar::closed_until(*hours, symbol, behind, open_ms, any_time, memo)) return behind;
    // The usual hours skip a date that they leave out, such as a Saturday. With hours of its own it opens all
    // the same.
    const auto due = listed || syminfo_.session_corrections.empty() ? slot->next_input_open_ms
        : run.next_opening(at, slot->next_input_open_ms);
    const auto day = trading_days.corrected_day(due, syminfo_.timezone, syminfo_.session);
    const bool own_hours = day && !day->carried;
    // Such hours can go on for a moment behind their close, and no input opens there.
    const auto next = own_hours && run.extends_input(due)
        ? last_moment(due, syminfo_.timezone, syminfo_.session) : due;
    if (listed ? trading_days.passed_close(next, syminfo_.timezone, syminfo_.session).has_value() : own_hours) {
        const auto chart = run.script_calendar_interval(next);
        const auto trades = [&](std::int64_t ms) { return own_hours && day->trades_at(ms, syminfo_.timezone); };
        const bool late = !trades(next);
        const bool cut = late && !runs && (trades(open_ms) || trades(chart_open_ms));
        if (chart && chart->open_ms == chart_open_ms && !cut) {
            if (beside) *beside = late;
            return next;
        }
    }
    if (listed) return std::nullopt;
    return native_calendar::next_open_with_bars(*hours, symbol, *input, next, open_ms, any_time, memo);
}

std::int64_t source::PineStrategyHost::pine_time_tradingday_calendar(std::int64_t bar_ms) const {
    const auto days = scoped_trading_days();
    const auto& timeframe = clock_frame(session_timeframe());
    // Behind an early close a bar has no trading day, as it has no time("D"). Recorded
    // on TradingView. A bar of a day or longer has one, whatever time it shows: the day
    // of the session that its stamp stands for. A bar of several days, the chart's or a
    // requested one, has the last one in it, where it closes. That is recorded, too.
    if (tf_is_daily_or_higher(timeframe)) {
        const bool several = calendar_period_for(timeframe) != CalendarPeriod::DAY || tf_multiplier(timeframe) > 1;
        const auto* const request = running_request();
        const bool own = bar_ms == (request ? request->open_ms : current_bar_.timestamp);
        const auto close = several && own ? time_close() : na<std::int64_t>();
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto& hours = calendar_hours();
        // The last moment of a day round the clock can have the next date in UTC. The exchange's clock
        // names the day.
        if (!is_na(close) && !session.empty() && hours && hours->all_day()
            && !internal::TradingCalendarScope::held_in_force(close - 1, tz, session))
            return internal::session_period_key(close - 1, tz, session, CalendarPeriod::DAY) * 86'400'000;
        const auto inside = is_na(close) ? joined_day_instant(dated_instant(bar_ms, tz, session)) : close - 1;
        bar_ms = own_row_stamps() == internal::RowStamps::own_close ? inside : std::max(bar_ms, inside);
    } else if (days.behind_early_close(bar_ms, syminfo_.timezone, syminfo_.session)) {
        return na<std::int64_t>();
    }
    return days.trading_day_ms(bar_ms);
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

#include "save_request_callers.hpp"
