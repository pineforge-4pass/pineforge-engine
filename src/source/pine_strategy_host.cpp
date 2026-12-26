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
#include "../bar_of_date.hpp"
#include "../engine_internal.hpp"
#include "../native_feed_period.hpp"
#include "../report_replay.hpp"
#include "../report_value_invalid.hpp"
#include "../session_grid_policy.hpp"
#include "../shown_by_rows.hpp"
#include "../strategy_module_symbol.hpp"
#include "../timezone.hpp"
#include "../trading_day_of_row.hpp"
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
#include "session_words.hpp"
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
    RegularHours(const SymInfo& whole, const internal::TradingSessions* whole_days) : symbol(whole) {
        symbol.session = whole.regular_hours;
        if (symbol.extended_hours.empty() && regular_beside_whole_day(whole)) symbol.extended_hours = whole.session;
        const auto calendar = native_calendar::parse_session(whole.regular_hours, whole.timezone,
                                                             native_calendar::as_written);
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
    }
    // The bar by these hours alone. `whole_rows` are the rows of the symbol, which show the same dates here.
    SessionFlags words_of(const SessionWords::Asked& bar, const internal::RowsOfRun& whole_rows, bool days_named) {
        if (seen != whole_rows.mark) {
            rows = whole_rows;
            rows.nights.reset();
            rows.beside = {};
            seen = whole_rows.mark;
        }
        const internal::TradingCalendarScope dates(nullptr, &days, &symbol, nullptr, nullptr, nullptr, nullptr, nullptr,
                                                   nullptr, false, nullptr, &rows);
        return words.of(bar, symbol, days_named);
    }
    SymInfo symbol;
    internal::TradingSessions days;

private:
    SessionWords words;
    internal::RowsOfRun rows;  // with the answers for these hours
    std::uint64_t seen = 0;
};

struct source::PineStrategyHost::RequestedSession {
    explicit RequestedSession(const SymInfo& symbol)
        : calendar(native_calendar::parse_session(symbol.session, symbol.timezone,
                                                  native_calendar::as_written)) {
        if (!calendar) return;
        memo.own_hours(*calendar, symbol.session_corrections);
        days_meet.meet = native_calendar::fills_the_day(*calendar);
    }
    void read_in(const std::string& tf) {
        if (frame.literal() == tf) return;
        frame = native_calendar::parse_timeframe(tf).value_or(native_calendar::Timeframe{});
        seconds = request_clock_seconds(tf);
        at.reset();
    }
    std::optional<native_calendar::SessionCalendar> calendar;
    internal::DaysMeet days_meet;      // of these hours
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
    // Those bars, where the symbol is another one than the chart's (rows_of_run).
    internal::RowsOfRun rows;
    // The day of the last bar whose words were asked for.
    SessionWords words;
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
    const auto grid = symbol_grid(syminfo_mintick_, qty_step_);
    // TradingView's mintick is minmove / pricescale. So a script reads that step where its symbol has the two counts
    // and nobody has given a mintick. Its orders are filled by it already.
    const bool of_counts = supplied_symbol_facts().mintick && !supplied_symbol_facts_.mintick;
    staged.syminfo.mintick = of_counts ? grid.tick : syminfo_mintick_;
    staged.syminfo.qty_step = grid.step;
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

void source::PineStrategyHost::look_for_dates_without_bar(const std::string& rows_tf) {
    without_bar_ = {};
    // Forex, a cfd and a coin count their dates by themselves, and so does a market whose days meet. Beside a chart
    // with early and late trading the file has the regular hours alone. An empty list can be the user's word, too.
    if (!syminfo_.session_holidays.empty() || get_syminfo_metadata("no_days_off") > 0 || next_run_has_calendar()
        || !data_end_days() || days_meet() || syminfo_.session_kind == "extended" || rows_tf.empty()
        || calendar_period_for(rows_tf) != CalendarPeriod::NONE) return;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto rows = NativeExecutionConsumer::bound(*this).rows_so_far();
    const auto shorter = internal::finer_bars(rows.first, rows.second, rows_tf, tz, session);
    for (const auto& feed : native_security_feeds_)
        if (internal::native_feed_period(feed.tf) == internal::daily_feed_period)
            without_bar_ = internal::dates_without_bar(feed.bars, shorter, tz, session, report_scratch_directory());
    // A date with hours of its own trades, whatever the file has.
    auto &untold = without_bar_.untold;
    auto &in_front = without_bar_.in_front;
    for (const auto& told : syminfo_.session_corrections) {
        untold.erase(std::remove(untold.begin(), untold.end(), told.first), untold.end());
        for (auto one = in_front.begin(); one != in_front.end();)
            one = one->second == told.first ? in_front.erase(one) : std::next(one);
    }
}

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
namespace {

// A feed beside the chart can stamp each day at a close: at its own one, or at the last one before it, Monday's at
// Friday's. The stamps are the same, and the prices of the run's `rows` tell the two apart. Gives the feed's rows at
// their openings then, as the requests read the run's own rows of that kind, and nothing for any other feed. Days at
// their own closes beside shorter rows keep their stamps.
std::vector<Bar> opened_from_closes(const ::pineforge::detail::AuxBars& feed, const std::string& feed_tf,
                                    const Bar* rows, std::size_t count, const std::string& rows_tf,
                                    internal::RowStamps stamps, const SymInfo& symbol, const SessionDates& listed) {
    using Stamps = internal::RowStamps;
    using Period = internal::TradingPeriod;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto unit = calendar_period_for(feed_tf), rows_unit = calendar_period_for(rows_tf);
    std::vector<Bar> days;
    const auto told = [&] {
        const internal::TradingCalendarScope lists(nullptr, &listed, &symbol);
        // Rows that close with the day at their own stamp end there with it. That also tells a few days without a
        // Friday, which can look like ones at their openings. The next day can close at the same price by chance, and
        // so the opening prices lead where they say something else.
        const bool ends = stamps == Stamps::own_close
            && internal::days_end_with(rows, count, feed.data(), feed.size());
        if (!ends && internal::row_stamps(feed.data(), feed.size(), unit, tz, session) != Stamps::own_close)
            return Stamps::plain;
        days.assign(feed.data(), feed.data() + feed.size());
        if (rows_unit == CalendarPeriod::NONE)
            return internal::told_by_shorter_rows(days, unit, internal::finer_bars(rows, count, rows_tf, tz, session),
                                                  tz, session);
        // A row of several days, weeks or months that ends at its stamp has the date with which it opens.
        const int several = tf_multiplier(rows_tf);
        const auto opened = several > 1 && stamps == Stamps::own_close
            ? internal::several_for_requests(rows, count, rows_unit, several, tz, session, &listed)
            : std::vector<Bar>{};
        const auto longer = opened.empty() ? internal::LongerBars{rows, count, rows_unit, stamps}
                                           : internal::LongerBars{opened.data(), opened.size(), rows_unit};
        const auto by_openings = internal::told_by_longer_bars(days.data(), days.size(), unit, longer, tz, session);
        return ends && by_openings == Stamps::plain ? Stamps::own_close : by_openings;
    };
    if (unit == CalendarPeriod::NONE || tf_multiplier(feed_tf) != 1) return {};
    const auto how = told();
    const bool before = how == Stamps::last_close;
    if (!before && (how != Stamps::own_close || rows_unit < CalendarPeriod::WEEK)) return {};
    const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
    const NativeDayPartitionScope by_hours(nullptr);
    if (before) {
        // The stamp behind a day is its own close. Behind the last one that is the next close by the hours or the
        // lists. That date can be off without a word to the run. If the chart's newest bar opens with this day, it has
        // the right date.
        const auto last = days.back().timestamp;
        for (std::size_t i = 1; i < days.size(); ++i) days[i - 1].timestamp = days[i].timestamp;
        auto closes = Period::next_close(last, tz, session, &listed).value_or(last);
        if (rows_unit != CalendarPeriod::NONE && count && rows[count - 1].open == days.back().open) {
            const auto opened = stamps != Stamps::last_close || rows_unit < CalendarPeriod::WEEK ? std::vector<Bar>{}
                : internal::opened_behind_last_closes(rows, count, rows_unit, tf_multiplier(rows_tf), tz, session,
                                                      &listed);
            const auto date = opened.empty()
                ? Period::row_date(rows[count - 1].timestamp, rows_unit, tz, session, stamps)
                : Period::row_date(opened.back().timestamp, rows_unit, tz, session);
            const auto own = Period::close_of_date(wall_minute_ms(date * 1440, tz), tz, session);
            closes = std::max(closes, own.value_or(closes));
        }
        days.back().timestamp = closes;
    }
    return internal::rows_for_requests(days.data(), days.size(), unit, tz, session, &listed, Stamps::own_close);
}

}  // namespace
#endif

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
        take_days_off(syminfo_.session_corrections, syminfo_.session_holidays);
        // Whoever hands over the whole record names every fact in it. But each record calls its chart a regular one
        // until somebody writes another kind.
        supplied_symbol_facts_ = {true, true, true, true, true, supplied_symbol_facts_.session_kind};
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
    // Without a word about the chart its bars are the rows as they come in.
    const std::string effective_script = args.script_tf.empty() ? effective_input : args.script_tf;
    if (!(args.n < 2 && !args.is_stream)) {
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
    look_for_dates_without_bar(effective_input);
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
    // The rows are read by the list of all trading days. One whose days were named one by one has to stand here for
    // that, in place of the last run's. The script's run installs it once more, and fails there where a day is missing.
    if (symbol_calendar_days_ >= 0) {
        symbol_calendar_.clear();
        try {
            symbol_calendar_ = named_symbol_calendar();
        } catch (const std::runtime_error&) {
        }
    }
    // An exchange can trade in the evening of a day off, as India's do on Diwali. TradingView gives such a
    // date a daily bar of its own. A list of all trading days says itself which dates trade.
    if (!effective_input.empty() && symbol_calendar_.empty()) {
        const auto rows = consumer.rows_so_far();
        if (calendar_period_for(effective_input) == CalendarPeriod::NONE)
            internal::TradingCalendarScope::drop_traded_evenings(syminfo_, rows.first, rows.second);
        // It can also have a bar of its own for a day off that trades in its hours. That is a trading date then. The
        // run's own rows show the trading, those of a day as well as shorter ones.
        for (const auto& feed : native_security_feeds_) {
            if (internal::native_feed_period(feed.tf) != internal::daily_feed_period
                || syminfo_.session_holidays.empty()) continue;
            const auto shorter = internal::finer_bars(rows.first, rows.second, effective_input, syminfo_.timezone,
                                                      syminfo_.session);
            internal::TradingCalendarScope::drop_days_on_file(syminfo_, feed.bars, shorter,
                                                              report_scratch_directory());
        }
        staged.syminfo.session_holidays = syminfo_.session_holidays;
    }
    ended_row_.reset();
    const auto row_tf = symbol_feed_views_.empty() ? std::nullopt : native_calendar::parse_timeframe(effective_input);
    if (row_tf && row_tf->is_fixed() && row_tf->unit() != native_calendar::TimeframeUnit::Second) {
        const auto rows = consumer.rows_so_far();
        const internal::TradingCalendarScope dates(nullptr, &symbol_calendar_, &syminfo_);
        ended_row_ = internal::stamped_at_their_ends(rows.first, rows.second, native_calendar::fixed_bucket_ms(*row_tf),
                                                     syminfo_.timezone, syminfo_.session);
    }
    rows_of_dates_ = false;
    if (row_tf && row_tf->is_calendar() && !syminfo_.timezone.empty() && !syminfo_.session.empty()) {
        const auto rows = consumer.rows_so_far();
        rows_of_dates_ = internal::stamps_are_dates(rows.first, rows.second, syminfo_.timezone, syminfo_.session);
    }
    // Rows of days or longer that this run joins count for the dates that they name. A chart of days,
    // weeks or months that it joins from shorter rows holds the trading in the hours alone.
    internal::FinerBars finer;  // those of the second feed
    bool beside = native_security_feed_enabled();
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) {
        beside = true;
        const internal::TradingCalendarScope lists(nullptr, &symbol_calendar_, &syminfo_);
        finer = internal::finer_bars(aux_security_bars_.data(), aux_security_bars_.size(), aux_security_input_tf_,
                                     syminfo_.timezone, syminfo_.session);
    }
#endif
    // Round the clock a day ends where the next one opens, and its stamp can be either. The exchange's own days last
    // as long as a day there. So they tell it by their prices, as shorter bars do, of weeks and months as well. A run
    // that is given no hours at all reads its rows as they came.
    const auto rows_unit = calendar_period_for(effective_input);
    const bool of_days = rows_unit == CalendarPeriod::DAY && !syminfo_.session.empty();
    const auto* const row_hours = rows_unit == CalendarPeriod::NONE || syminfo_.session.empty() ? nullptr
        : native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
    const bool all_day = row_hours && row_hours->all_day();
    const bool second_feed = finer.bars != nullptr;
    // On other hours weeks and months at a close can end there or begin behind it, and the exchange's days tell that as
    // those of a second feed do.
    if (row_hours && !second_feed && (all_day || rows_unit >= CalendarPeriod::WEEK))
        for (const auto& feed : native_security_feeds_) {
            if (internal::native_feed_period(feed.tf) != internal::daily_feed_period || feed.bars.empty()) continue;
            const auto rows = consumer.rows_so_far();
            const internal::TradingCalendarScope lists(nullptr, &symbol_calendar_, &syminfo_);
            finer = of_days ? internal::FinerBars{feed.bars.data(), feed.bars.size(), std::int64_t{1000} * kSecPerDay}
                : all_day ? internal::days_beside_longer_rows(feed.bars, {rows.first, rows.second, rows_unit},
                                                              syminfo_.timezone, syminfo_.session)
                          : internal::finer_bars(feed.bars.data(), feed.bars.size(), "1D", syminfo_.timezone,
                                                 syminfo_.session);
            // Rows of several days are longer than these. So they tell in turn if that file stamps each day at its end.
            if (!of_days || tf_multiplier(effective_input) == 1) continue;
            const auto told = internal::days_beside_longer_rows(feed.bars, {rows.first, rows.second, rows_unit},
                                                                syminfo_.timezone, syminfo_.session);
            if (told.stamps == internal::RowStamps::own_close) finer = told;
        }
    // Of the exchange's own weeks and months the file with more bars tells more of the run's days.
    internal::LongerBars longer;
    for (const auto& feed : native_security_feeds_) {
        const auto unit = calendar_period_for(feed.tf);
        if (!of_days || unit < CalendarPeriod::WEEK || tf_multiplier(feed.tf) != 1
            || feed.bars.size() <= longer.count) continue;
        const internal::TradingCalendarScope lists(nullptr, &symbol_calendar_, &syminfo_);
        longer = {feed.bars.data(), feed.bars.size(), unit,
                  internal::row_stamps(feed.bars.data(), feed.bars.size(), unit, syminfo_.timezone, syminfo_.session)};
        longer.other_dates = internal::bear_other_dates(longer, syminfo_.timezone);
    }
    // A bar that was handed in for a chart of several days begins with its first day, whatever stamp it has, and opens
    // with it. One of weeks or months goes with the day that has its stamp. The bars stay as they came in for a later
    // run.
    chart_bars_ = given_chart_bars_;
    std::vector<Bar> chart;
    if (const auto tf = native_calendar::parse_timeframe(effective_script);
        tf && (native_calendar::counts_days(*tf) || native_calendar::weeks_or_months(*tf)))
        chart.assign(chart_bars_.data(), chart_bars_.data() + chart_bars_.size());
    const std::vector<Bar>* official = nullptr;  // the exchange's own days
    for (const auto& feed : native_security_feeds_)
        if (internal::native_feed_period(feed.tf) == internal::daily_feed_period) official = &feed.bars;
    const auto read = consumer.date_rows(syminfo_, symbol_calendar_, effective_input, effective_script,
                                         get_syminfo_metadata("closing_prints") > 0, finer,
                                         chart.empty() ? nullptr : &chart, beside, official, longer);
    projected.bars = read.first;
    projected.n = read.second;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (chart[i].timestamp == given_chart_bars_.timestamp(i)) continue;
        chart_bars_ = {chart.data(), chart.size(), true};
        break;
    }
    // Such a chart holds nothing of an evening with which the rows begin. Then that day off is one like any other, and
    // it stands on the list again.
    auto& off = syminfo_.session_holidays;
    const auto& told = adapter_.staged_.syminfo.session_holidays;
    if (const auto rows = consumer.rows_so_far(); rows.second && off.size() < told.size()) {
        const auto first = native_calendar::native_civil_date(
            session_close_date(rows.first[0].timestamp + 1, syminfo_.timezone));
        std::copy_if(told.begin(), told.end(), std::back_inserter(off), [&](std::int32_t date) {
            return date < first.year * 10000 + first.month * 100 + first.day
                && std::find(off.begin(), off.end(), date) == off.end();
        });
        staged.syminfo.session_holidays = off;
    }
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // A row of the feeds beside the chart joins the bar before a close as one of the chart's rows does. Days at a
    // close get their openings, where the prices tell whose close it is.
    const auto joined = [&](const ::pineforge::detail::AuxBars& rows, const std::string& timeframe) {
        if (calendar_period_for(timeframe) != CalendarPeriod::NONE)
            return opened_from_closes(
                rows, timeframe, read.first, static_cast<std::size_t>(std::max(read.second, 0)), effective_input,
                consumer.read_row_stamps().value_or(internal::RowStamps::plain), syminfo_, symbol_calendar_);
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
    // The list of all trading days can begin later than the data, as that of one year beside data from the year before.
    // A first row lies ahead of it if its date does, and one of a week or a month if all of its dates do. Its opening
    // tells the date also where that is midnight in UTC, as on Friday's evening for a Monday. The first listed day can
    // hold several dates. A run that is loaded begins with a bar of its own, and there the rows of its history tell it.
    const auto history = consumer.rows_so_far();
    const bool loaded = history.second != static_cast<std::size_t>(std::max(read.second, 0));
    const Bar* const first_row = loaded ? history.first : read.first;
    if (!symbol_calendar_.empty() && first_row && history.second && !syminfo_.timezone.empty()
        && !syminfo_.session.empty()) {
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const internal::TradingCalendarScope usual(nullptr, nullptr, &syminfo_);
        const NativeDayPartitionScope by_hours(nullptr);
        const auto covered = [&](std::int64_t ms) { return session_covered_instant_ms(ms, tz, session); };
        const auto date_of = [&](std::int64_t ms) {
            const auto opens = session_period_open_ms(covered(ms), tz, session, CalendarPeriod::DAY);
            return internal::session_period_key(opens, tz, session, CalendarPeriod::DAY);
        };
        const auto stamp = first_row->timestamp;
        const auto stamps = loaded && consumer.rows_end_at_stamps() ? internal::RowStamps::own_close
            : consumer.read_row_stamps().value_or(internal::RowStamps::plain);
        const bool opens = stamps == internal::RowStamps::plain && covered(stamp) == stamp
            && covered(stamp - 1) != stamp - 1;
        auto date = opens || rows_unit == CalendarPeriod::NONE ? date_of(stamp)
            : internal::TradingPeriod::row_date(stamp, rows_unit, tz, session, stamps);
        if (rows_unit >= CalendarPeriod::WEEK)
            date = internal::joined_period(date, rows_unit, tf_multiplier(effective_input)).last;
        const auto& listed = symbol_calendar_.front();
        bool ahead = date < std::min(date_of(listed.first), internal::session_trading_date(listed.second, tz, session));
        // A bar that is stamped in front of its own trading lasts up to the next stamp. By the clock alone the first
        // one of days that are stamped on the evening before their dates is a Sunday's, where the hours name no days.
        // The history of a loaded run that joins its rows can have such stamps, too.
        const bool in_front = stamps == internal::RowStamps::last_close || stamps == internal::RowStamps::close_before
            || (loaded && stamps == internal::RowStamps::plain
                && !internal::same_timeframe(effective_input, effective_script));
        if (in_front && history.second > 1) ahead = ahead && first_row[1].timestamp <= listed.first;
        symbol_calendar_.set_rows_ahead(ahead);
    }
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
            // The last close before the first day is that of a day which isn't among the data. Round the clock a day
            // that ends at its stamp has all of the date in front of it, with which a week or a month can open.
            const auto stamps = consumer.read_row_stamps();
            if (stamps == internal::RowStamps::last_close ? !second_feed
                                                          : all_day && stamps == internal::RowStamps::own_close)
                origin = consumer.opening_for_requests(syminfo_, origin);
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
        chart_clock_.days_meet.emplace().meet
            = session_flag_calendar_ && native_calendar::fills_the_day(*session_flag_calendar_);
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
    const bool rows_ahead = symbol_calendar_.rows_ahead();  // as prepare_native_begin has found it for these days
    symbol_calendar_.clear();
    symbol_calendar_ = named_symbol_calendar();
    symbol_calendar_.set_rows_ahead(rows_ahead);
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
        history_ticks_set_aside_ = std::exchange(config_.calc_on_every_history_tick, false);
        scheduler_.end_history_ticks();
        adapter_.set_configuration(config_);
    }
    name_partings();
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
    // Foreign sites, before the bar's first calculation can copy the script's
    // state (PineScheduler::play_chart_bar), so every calculation of the bar reads
    // the same values. The chart bar's own time counts: `bar` carries the time of
    // its first input, which lies later where the chart bar begins to trade late. A chart bar of a day or longer
    // that came in takes the bars from the opening of its trading on.
    if (!foreign_security_sites_.empty()) {
        const auto stamp = detail::run_consumer(*this).request_open_for(context.coordinate.open_ms);
        const auto open = opening_of_row(stamp);
        if (open != stamp) chart_clock_.moved_row = {open, stamp};
        merge_foreign_security_sites(open);
    }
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
    given_chart_bars_ = {bars, static_cast<std::size_t>(n), true};
    chart_bars_ = given_chart_bars_;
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
                    // These days stay in memory until the run begins. They can come in any order, and a file would be
                    // read and written anew for each one. With one limit for all stores the run then takes them into
                    // their share (prepare_native_begin). A window that the host has set for them itself holds at once.
                    auto window = consumer.own_windows().calendar_window_bytes;
                    if (window == CacheDefaults::NativeWindows{}.calendar_window_bytes)
                        window = std::numeric_limits<std::size_t>::max();
                    *days = std::make_unique<CalendarFields>(window,
                        consumer.report_scratch_directory(*this), scratch_io_policy_config());
                }
                auto& fields = **days;
                const CalendarField row{static_cast<long long>(index), value};
                // Days that are named in order go behind the last one. In such a window of the host's own the others
                // may lie in a file, and a search there reads it again for each day.
                if (fields.empty() || fields[fields.size() - 1] < row) {
                    fields.push_back(row);
                    continue;
                }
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
    const auto stamps = request_row_stamps();
    cursor.aggregator.set_row_stamps(stamps);
    // A chart bar of several days holds the days that end in it. A request of the same length has the same ones.
    cursor.aggregator.set_days_by_own_date(
        stamps == internal::RowStamps::own_close && is_chart_timeframe(cursor.timeframe));
    apply_request_calendar(cursor.aggregator);
    install_trading_periods(cursor.aggregator, cursor.timeframe);
    install_official_periods(cursor);
    if (!cursor.lookahead_on && !cursor.lower_array) install_late_ends(cursor.aggregator, cursor.timeframe);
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
    const detail::RequestTimes times(*this, true);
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
    if (!lower_array || calendar_period_for(timeframe) == CalendarPeriod::DAY) warn_of_open_days(timeframe, lookahead);
    warn_of_open_end(timeframe, lookahead);
    warn_of_late_list(timeframe);
    if (calendar_period_for(timeframe) != CalendarPeriod::NONE) warn_of_unlisted_days();
    warn_of_untold_days(timeframe);
    warn_of_unnamed_days_off(timeframe);
    // A calling month has its nominal width, as timeframe.in_seconds gives it.
    const int chart_seconds = tf_to_seconds(cursor.chart_timeframe);
    const bool beside_chart = !inside && reads_feed_beside_chart(timeframe, false);
    const std::string& rows_tf = inside ? runtime_request_rows(timeframe, lookahead)
        : beside_chart ? rows_beside_chart(timeframe) : input_tf_;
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
            const std::string& finest = inside || beside_chart ? rows_tf : security_input_tf_;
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
    const detail::RequestTimes times(*this, true);
    // A lazy seal may calculate the preceding chart bar after the next input
    // was admitted. Its timestamp is not part of that chart bar's frontier.
    auto end = foreign_context_ ? time_close() : calling_inputs_end(&input_tf_);
    if (!inside) {
        // A chart bar made from shorter rows also holds those behind the close, up to where the
        // next one opens. A week holds a weekend date's.
        const bool joins = native_aggregates_input_bars();
        const auto chart = joins && !is_na(end)
            ? detail::run_consumer(*this).script_calendar_interval(end) : std::nullopt;
        if (chart && chart->open_ms < end) end = chart->next_period_open_ms;
        // One that came in has its own row, also where the hours end it at its stamp. Finer rows beside it would come
        // with that one up to the close behind the stamp, so there it stays without.
        if (!joins && !is_na(end) && end <= current_bar_.timestamp && !scheduler_uses_aux_security_feed())
            end = std::max(end, opening_of_row(current_bar_.timestamp) + 1);
        return service.frontier_before(end);
    }
    if (calling && note_rows_of_calling_bar(*calling, end)) end = calling_inputs_end(&input_tf_);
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
    const auto input = rows_at_openings();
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
    // A script can hand in its own bar, which has the file's stamp. The rows of the history have their openings.
    const auto stamp = event.bar.timestamp;
    const auto opens = request_owner_ && event.has_row
        ? request_owner_->opening_of_script_bar(stamp, event.index) : stamp;
    if (opens == stamp) return feed_row(event, deliver, begin_chart, false);
    auto opened = event;
    opened.bar.timestamp = opens;
    feed_row(opened, deliver, begin_chart, false);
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
    std::optional<source::detail::RequestTimes> times;
    if (owner) times.emplace(*owner, true);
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
        // The bar of another request asks behind the rows, also without a new one.
        if (owner && event.has_row != (owner->running_request() != nullptr))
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
            // The list of all trading days can open a date inside the last chart bar of the one before. If that one has
            // hours of its own, they put this row into another cell, while the run's bar goes on to the usual opening.
            const auto* const day = run.joins_input() ? owner->symbol_calendar_day(to) : nullptr;
            if (of_days || opens_late || (day && from < day->first)) {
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
    // A row that has waited opens none: its chart bar did before the row waited.
    const auto calling_open = calling ? owner->calling_open_ms(*calling) : 0;
    const bool opens = calling
        ? chart_open < calling_open && (!event.has_row
            || session_covered_instant_ms(event.bar.timestamp, timezone, session) >= calling_open)
        : !waited && (prior_input == std::numeric_limits<std::int64_t>::min()
            || (prior_input != event.bar.timestamp && leaves_chart_bar(prior_input, event.bar.timestamp)));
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
    // An element that has waited for a chart bar in which nothing has traded is in no array
    // (between_calling_bars). It comes before the next chart bar opens, too.
    const auto leave_out = [&](std::int64_t from, std::int64_t to) {
        if (!owner || !lower_array || !aggregator.has_pending_bucket()) return;
        const auto opened = aggregator.current().timestamp;
        if (opened > to - std::int64_t{1000} * seconds_) return;
        const auto close = owner->end_of_bar(opened, owner->own_close(opened, timeframe), timeframe);
        if (!is_na(close) && owner->between_calling_bars(close - 1, from, to))
            publish(aggregator.complete_pending_bucket().bar, true, false);
    };
    if (opens && completed_only) {
        leave_out(before, calling ? calling_open : event.bar.timestamp);
        open_chart_bar();
    }
    if (event.has_row) prior_input = event.bar.timestamp;
    // With lookahead the first row that waits shows that the requested bar before it is over, also
    // where that one lacks its last rows (feed_request_row).
    if (waits && !completed_only && aggregator.has_pending_bucket())
        publish(aggregator.complete_pending_bucket().bar, true);
    if (no_loaded_bars || waits) return;
    if (calling) return owner->feed_inner_request(*this, event, publish);
    // The first input of a joined chart bar stands for the requests where that bar begins, which can be later.
    const auto begins = [&] {
        const auto stamp = event.bar.timestamp;
        if (!owner || beside_chart || begun() || !owner->cuts_requests_by_chart_bars()) return stamp;
        const auto opened = owner->chart_bar_openings(), chart = owner->request_chart().rows;
        const auto behind = std::upper_bound(opened.begin(), opened.end(), stamp,
            [](std::int64_t at, const Bar& row) { return at < row.timestamp; }) - opened.begin();
        return behind ? std::max(stamp, chart[static_cast<std::size_t>(behind) - 1].timestamp) : stamp;
    }();
    if (owner && !beside_chart && owner->request_input_excluded(*this, begins)) return;
    if (beside_chart) {
        // The rows lie by chart bar. An input brings those of every chart bar that opened
        // since the input before it: a chart bar can have no finer input of its own. It opened with the stamp with
        // which it came, and the requests can have a later one of a joined bar.
        const auto chart = owner->request_chart().rows;
        const auto opened = owner->cuts_requests_by_chart_bars() ? owner->chart_bar_openings() : chart;
        const auto first = std::upper_bound(opened.begin(), opened.end(), previous_input,
            [](std::int64_t at, const Bar& row) { return at < row.timestamp; });
        const Delivery take = publish;
        for (auto bar = first; bar != opened.end() && bar->timestamp <= event.bar.timestamp; ++bar) {
            const auto place = static_cast<std::uint64_t>(bar - opened.begin());
            if (bar != first && !completed_only) begin();
            const bool came = place > 0 && feed_waiting_beside(place - 1, take);
            if (bar != first) leave_out(chart[place - 1].timestamp, chart[place].timestamp);
            asks = chart[place].timestamp;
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
    bool read_ahead = false, holds_next = false;  // the requested bar goes on with `next`, and this chart bar doesn't
    bool newest = false;  // no later row has come, and the chart bar is calculated at its end
    bool late = false;       // the input comes behind the early close of its date
    bool own_hours = false;  // it does, or the date has hours of its own
    // Whether a requested bar that is over by the chart bar's end ends with it. With lookahead the one
    // at the chart bar's opening does.
    const bool ends_with_chart_bar = completed_only || finer_.value_or(false);
    // With lookahead a live run waits for the print at a close, too, if the feed has announced its prints: the bar that
    // the close cuts short takes it. Else that bar is over with the row before, and the print shows it once more.
    bool takes_print = false;
    if (owner && !parent.requested_body && !owner->foreign_context_) {
        const auto limit = lookahead_on ? owner->last_period_open(timeframe, chart_open) : std::nullopt;
        if (limit) last_opening = *limit;
        read_ahead = owner->feed_historical_request(*this, event, publish);
        // The live bars go on from those of the warmup, so these are put together all the same.
        if (read_ahead && !owner->scheduler_.retains_stream()) return;
        // The chart bar before can have left a bar that was over with it. And the rows of the warmup can have ended one
        // that the script has seen as still running there. It comes first.
        const auto left = aggregator.current().timestamp;
        const bool shown_running = lookahead_on && left == slot_open && !last_request_delivery.actual_complete;
        if (!read_ahead && aggregator.merged_bars() && !aggregator.has_pending_bucket()
            && (shown_running || (limit && opens && left > slot_open))) publish(aggregator.current(), true);
        // Like the other requests, this one knows the next input that the run holds. The rows
        // that came behind the warmup of a live run are kept for these requests alone.
        const auto held = owner->rows_at_openings();
        const auto chart = owner->chart_bar_at_opening();
        if (!ends_with_chart_bar && owner->scheduler_.retains_stream()) {
            const auto* const announced = detail::run_spec(*owner);
            takes_print = announced && announced->closing_prints;
        }
        if (held.size() > 1 && event.index < held.size() - 1
            && held[event.index].timestamp == event.bar.timestamp) {
            next = held[event.index + 1].timestamp;
            history = true;
        } else if (takes_print || (ends_with_chart_bar && owner->scheduler_.retains_stream())) {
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
            // The other requests know the print that is due at the close (due_after). So it comes next here, too, as
            // long as it can, `own` also behind the end of this chart bar. Trades give their first time.
            const auto* const spec = completed_only || takes_print ? detail::run_spec(*owner) : nullptr;
            // If nobody has said what the feed sends, one is due at an early close all the same, where the day before
            // ended with one. A requested day waits for it then, too.
            const auto own = spec ? owner->print_due_behind(event.bar.timestamp, &aggregator) : std::nullopt;
            const auto print = own || newest || !spec ? own
                : NativeExecutionConsumer::bound(*owner).closing_print_due(*owner, event.bar.timestamp);
            const auto step = std::int64_t{1000} * internal::tf_to_clock_seconds(owner->input_tf_);
            if (print && (!next || (*next - *print < step && (own || !leaves_chart_bar(event.bar.timestamp, *next))))) {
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
        if (const auto print = in_days ? owner->print_behind(event.bar.timestamp, &aggregator) : std::nullopt) {
            next = print;
            newest = false;
            by_print = true;
        } else if (in_days && !next) holds_next = bool(next = owner->bar_goes_on_at(aggregator, event.bar.timestamp));
        // An array of the chart's own timeframe takes the chart bar itself as soon as that is over. Until then its rows
        // are put together below: a call that comes only behind the chart bar's end needs all of them.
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
    row.timestamp = std::max(row.timestamp, begins);
    const auto outside = owner
        ? owner->beside_regular_hours(aggregator, row, owner->input_tf_, timeframe,
                                      !read_ahead && completed_only ? warned_site_ : -1, previous_input)
        : std::nullopt;
    const auto* dates = owner ? owner->trading_dates() : nullptr;
    // Without a list of all trading days, no day, week or month is over while history holds a later row that counts for
    // it. That can be one of a date that the hours don't tell, such as a weekend's. And a day can stop trading before
    // the hours say so: its last row ends a bar within the day, too. So all of them end as for the other requests,
    // which know the next row as well. A day with hours of its own has its rules below.
    const bool within_day = aggregator.calendar_period() == CalendarPeriod::NONE;
    const bool knows_next = (history || by_print) && completed_only
        && (!own_hours || period_ >= CalendarPeriod::WEEK);
    const bool by_rows = knows_next && (!dates || dates->empty());
    const auto by_next = [&] {
        if (!within_day) next = owner->next_request_row(aggregator, timeframe, event.bar.timestamp, next);
        return owner->aggregate_request_input(aggregator, row, owner->input_tf_, timeframe,
            next, std::nullopt, true, owner->symbol_calendar_, timezone, session);
    };
    // By its date a Sunday's short day is the last one of a week. On file it can begin the next week, and then the next
    // row lies in the same bar.
    const auto goes_on_on_file = [&] {
        return !completed_only && history && next && period_ >= CalendarPeriod::WEEK && aggregator.has_native_periods()
            && aggregator.input_seconds() >= kSecPerDay && aggregator.bar_label_ms(row.timestamp) == row.timestamp
            && aggregator.bar_label_ms(*next) == row.timestamp;
    };
    const auto aggregate = [&] {
        if (outside) return *outside;
        // A bar that goes on with `next` needn't have this row: a late one has its rules below.
        if ((holds_next && !owner->late_request_row(aggregator, timeframe, event.bar.timestamp, lookahead_on))
            || (owner && aggregator.own_period(row.timestamp))) return by_next();
        if (owner && !owner->foreign_context_) {
            auto day = NativeExecutionConsumer::bound(*owner).request_beside_left_out(aggregator, row, timeframe, next);
            if (day || (day = owner->take_own_bar(aggregator, row, timeframe, next))) return *day;
            // A row that still trades ends no bar.
            auto until = row.timestamp + (completed_only ? aggregator.input_seconds() * 1000 : 0);
            if (next && *next > row.timestamp) until = std::min(until, *next);
            if (const auto bar = owner->feed_by_usual_opening(aggregator, row, timeframe, until, next)) return *bar;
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
            if (takes_print && next
                && aggregator.bucket_open_ms(*next) == aggregator.bucket_open_ms(event.bar.timestamp)) joins = next;
            if (own_hours) {
                const auto days = owner->scoped_trading_days();
                if (!NativeExecutionConsumer::bound(*owner).chart_bar_counts(
                        aggregator, event.bar.timestamp, timezone, session))
                    return owner->aggregate_request_input(aggregator, row, owner->input_tf_, timeframe,
                        next, std::nullopt, completed_only, owner->symbol_calendar_, timezone, session);
                // The print at its close belongs to the day, the week and the month that end there, also
                // from a chart bar of its own, and to a bar within the day that this close cuts short. So
                // does one in front of a break to such a bar. The next row tells of it, as on any other
                // date.
                const auto print = [&](std::int64_t ms) {
                    return days.closing_print(ms, timezone, session);
                };
                if (next && completed_only && (print(event.bar.timestamp) || print(*next))) return by_next();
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
            if (goes_on_on_file()) joins = next;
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
    const bool own = aggregator.first_input_ms() == row.timestamp && !opens_next;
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
    if (!holds_next && (next || newest || at_end) && ends_with_chart_bar && aggregator.has_pending_bucket()
        && (!next || ((late || *next - width > event.bar.timestamp)
                      && leaves_chart_bar(event.bar.timestamp, *next) && !goes_on_on_file()))) {
        const auto trading_days = owner->scoped_trading_days();
        // One that a print at the close opens has no end by the hours. It is over with its chart bar.
        if (completed_only && within_day && is_na(owner->chart_bar_close_ms(event.bar.timestamp))
            && owner->request_bar_ended(aggregator, timeframe, chart_open)) {
            publish(aggregator.complete_pending_bucket().bar, true);
            return;
        }
        const auto close = owner->chart_bar_end(event.bar.timestamp).value_or(na<std::int64_t>());
        const auto chart = owner->chart_bar_at_opening();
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
        const bool print = !is_na(close) && owner->waits_for_print(aggregator, close);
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
          " the others, too, give session the hours that they cover and set session_kind to extended. If they are"
          " those of a closing auction some minutes behind the close, write the hours with an ending that holds"
          " them instead, such as 1300-1600E1300-1611\",\"session\":";
    internal::canonical_json::append_json_string(args, session);
    consumer.record_run_warning(-1, "bars_outside_named_hours", args + '}');
}

// The run's own bars of days, weeks or months are stamped where a session closes, or behind that and ahead of the next
// evening, and nothing tells whether each of them ends there (NativeExecutionConsumer::date_rows).
void warn_about_stamps_at_a_close(NativeExecutionConsumer& consumer, const std::string& session,
                                  const std::string& own_tf) {
    // A run that joins bars of several days at their ends reads each from its last day on.
    if (tf_multiplier(own_tf) > 1 && consumer.rows_end_at_stamps() && consumer.rows_moved_to_openings()) {
        std::string args = "{\"hint\":";
        internal::canonical_json::append_json_string(args, "The chart is made of bars of " + own_tf
            + " that are stamped at their ends. A requested week or month can come a bar early there, with a price from"
              " the future, and the time of a chart bar can be a day late. Stamp these bars at their openings, and all"
              " of it is right.");
        args += ",\"session\":";
        internal::canonical_json::append_json_string(args, session);
        return consumer.record_run_warning(-1, "days_stamped_at_a_close", args + '}');
    }
    if (!consumer.closes_in_question()) return;
    const auto unit = calendar_period_for(own_tf);
    const bool behind = consumer.behind_closes_in_question();
    std::string args = "{\"hint\":\"The run's ";
    args += unit == CalendarPeriod::DAY ? "daily" : unit == CalendarPeriod::WEEK ? "weekly" : "monthly";
    args += behind ? " bars are stamped between a session's close and the next evening, and "
                   : " bars are stamped at the session's close, and ";
    args += behind
        ? "each counts for the day that has just ended. If your file stamps each bar ahead of its own evening instead,"
          " stamp it at its opening, or hand in the chart's shorter bars as an auxiliary feed as well: their prices"
          " show which of the two it is. Otherwise a week or a month begins a bar late and ends with the first bar of"
          " the next one, and with lookahead it shows a price from the future."
        : consumer.ends_untold()
        ? "they are too few to show whether each ends there. The run reads each as the one that opens next, but the"
          " values of another symbol go by the close and can be a day old. Stamp them at their openings, or hand in the"
          " chart's shorter bars as an auxiliary feed, too: their prices show which of the two it is."
        : "each counts as the one that ends there. If your file stamps each at the close before it instead, stamp them"
          " at their openings, or hand in the chart's shorter bars as an auxiliary feed, too: their prices show which"
          " of the two it is. Else a week or a month begins a bar late and ends with the first bar of the next one.";
    args += "\",\"session\":";
    internal::canonical_json::append_json_string(args, session);
    consumer.record_run_warning(-1, "days_stamped_at_a_close", args + '}');
}

template <typename SecurityStates, typename Sites>
void capture_run_warnings(
        BacktestEngine& host, const SymInfo& symbol, const ::pineforge::detail::SuppliedSymbolFacts& given,
        const std::string& own_tf, const std::string& input_tf, const SecurityStates& states,
        const Sites& pine_states, bool live, bool history_ticks, QtyType default_qty_type,
        const std::function<bool(const std::string&)>& on_file) noexcept {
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
        warn_about_stamps_at_a_close(consumer, symbol.session, own_tf);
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

// A date as yyyy-mm-dd, counted in days since 1970-01-01.
std::string date_text(std::int64_t date) {
    const auto day = native_calendar::native_civil_date(date);
    char text[48];
    std::snprintf(text, sizeof text, "%04lld-%02d-%02d", static_cast<long long>(day.year), day.month, day.day);
    return text;
}

// What the run says of a list of all trading days that doesn't reach back far enough for its bars.
std::string late_list_args(std::int64_t first_bar, std::int64_t first_day) {
    const auto bar = date_text(first_bar), day = date_text(first_day);
    return "{\"first_bar\":\"" + bar + "\",\"first_day\":\"" + day
        + "\",\"hint\":\"The list of trading days begins on " + day + ". For bars from " + bar
        + " on it doesn't reach back far enough: the first week, month or quarter, or another bar of several days, can"
          " come out wrong, also with a price that is still to come. Begin the list a year before the first bar, with"
          " every trading day and no day off in it.\"}";
}

// The list can also begin inside the first week or month of a run's `rows`. prepare_native_begin marks a first row that
// lies ahead of it as a whole, and tells nothing of this one. Gives the date with which the data begin, if something
// shows that the market traded ahead of the list. Shorter bars of the symbol do (`finer`), such as the exchange's days.
// Where they don't reach there, the rows as they `came` can: if each later one is stamped on its first listed day, the
// first one has the date of its own first day, too. Another file stamps January on the 1st, a day off, and beside it a
// list from the 2nd on lacks nothing. If it stamps another one so, nothing is told. Nor is it by rows at their closes.
std::optional<std::int64_t> first_date_ahead_of_list(
        const SessionDates& listed, const Bar* rows, std::size_t count, const std::string& timeframe,
        internal::RowStamps stamps, const Bar* came, const internal::FinerBars& finer, const SymInfo& symbol) {
    using Days = internal::TradingCalendarScope;
    constexpr auto plain = internal::RowStamps::plain;
    constexpr auto single = CalendarPeriod::DAY;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto unit = calendar_period_for(timeframe);
    const Days usual(nullptr, nullptr, &symbol);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto covered = [&](std::int64_t ms) { return session_covered_instant_ms(ms, tz, session); };
    const auto day_of = [&](std::int64_t ms) {
        const auto opens = session_period_open_ms(covered(ms), tz, session, single);
        return internal::session_period_key(opens, tz, session, single);
    };
    // An opening tells the date also where it is midnight in UTC.
    const auto date_of = [&](std::int64_t stamp, internal::RowStamps how) {
        const bool opens = how == plain && covered(stamp) == stamp && covered(stamp - 1) != stamp - 1;
        return opens ? day_of(stamp) : internal::TradingPeriod::row_date(stamp, unit, tz, session, how);
    };
    const auto date_on_list = [&](const SessionDates::value_type& day) {
        return internal::session_trading_date(day.second, tz, session);
    };
    const auto ends_behind = [](std::int64_t ms, const auto& day) { return ms < day.second; };
    const auto& first = listed.front();
    // A day can open on the evening before its date, or days ahead of it, and its bar is stamped there.
    if (stamps == plain && rows->timestamp >= first.first) return std::nullopt;
    auto from = date_of(rows->timestamp, stamps);
    if (stamps != plain) from = internal::joined_period(from, unit, tf_multiplier(timeframe)).first;
    if (from >= std::min(day_of(first.first), date_on_list(first))) return std::nullopt;

    const auto shown = internal::days_with_bars(finer, tz, session);
    const auto* day = std::upper_bound(shown.begin(), shown.end(), first.first, ends_behind);
    if (day != shown.begin()) {
        std::optional<std::int64_t> begins;
        while (day != shown.begin() && date_on_list(*--day) >= from) begins = date_on_list(*day);
        return begins;
    }

    // A day off that the run is told lies ahead of the list as it should.
    const auto told = Days::corrected_day(0, tz, session, from);
    if (!came || (told && told->date != from)) return std::nullopt;
    bool any = false;
    for (const Bar* row = came + 1; row < came + count; ++row) {
        const auto* const its = std::upper_bound(listed.begin(), listed.end(), row->timestamp, ends_behind);
        if (its == listed.end()) break;
        if (row->timestamp < its->first && date_of(row->timestamp, plain) != date_on_list(*its)) return std::nullopt;
        any = true;
    }
    return any ? std::optional(from) : std::nullopt;
}

constexpr std::int64_t longest_day_ms = 25 * std::int64_t{3'600'000};  // the one on which the clocks go back

// The dates that the hours name between those of two rows. One that somebody has named as a day off or with hours of
// its own isn't among them. The rows are days with these `stamps`, or shorter ones where nothing is said of stamps.
std::vector<std::int64_t> untold_between(std::int64_t row, std::int64_t next, std::optional<internal::RowStamps> stamps,
                                         const SymInfo& symbol) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const internal::TradingCalendarScope named(nullptr, nullptr, &symbol);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto day_of = [&](std::int64_t ms) {
        return stamps ? internal::trading_day_of_row(ms, *stamps, tz, session)
                      : internal::trading_day_at(ms, tz, session);
    };
    std::vector<std::int64_t> out;
    const auto from = day_of(row), until = day_of(next);
    if (!from || !until) return out;
    for (auto date = from->date + 1; date < until->date; ++date) {
        const auto day = internal::trading_day_of(date, tz, session);
        if (day && day->by == internal::TradingDay::By::hours) out.push_back(date);
    }
    return out;
}

// Whether a file's bars of so many `days` pass over a date that the hours name. Each year counts these dates anew, and
// behind such a one the bars are out of step with that count. A single bar out of step passes over none: it opens late,
// with the first of its days that trades, or it is the short last one of a year.
bool pass_over_a_date(source::PineScheduler::InputView rows, internal::RowStamps stamps, int days,
                      const SymInfo& symbol) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const internal::TradingCalendarScope named(nullptr, nullptr, &symbol);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto year = [](std::int64_t date) { return native_calendar::native_civil_date(date).year; };
    const int at_end = stamps == internal::RowStamps::own_close;  // then a row has the date of its last day
    std::optional<internal::TradingDay> day;  // the one at hand
    int place = 0, before = 0;                // of this day in its year, and how far the last row was out of step
    for (const Bar& row : rows) {
        const auto its = internal::trading_day_of_row(row.timestamp, stamps, tz, session);
        if (!its) continue;
        if (!day || year(day->date) != year(its->date)) {
            const auto new_year = native_calendar::native_civil_days(year(its->date), 1, 1);
            day = internal::trading_day_behind(new_year - 1, tz, session);
            place = before = 0;
        }
        for (; day && day->date < its->date; ++place) day = internal::trading_day_behind(day->date, tz, session);
        const int step = (place + at_end) % days;
        if (step && step == before) return true;
        before = step;
    }
    return false;
}

// Why the run names a date that the hours name and that has no bar by day (look_for_untold_days). These dates come in
// their order.
struct Untold {
    enum : int { evening = 1, opening = 2, hidden = 4, begun = 8, counted = 16, lacking = 32, to_come = 64 };
    std::map<std::int64_t, int> dates;

    // `each_counts`: PineStrategyHost::hours_stand_alone, `or_by_profile`: the one of that name.
    void tell(NativeExecutionConsumer& run, bool each_counts, const char* or_by_profile) const {
        if (dates.empty()) return;
        int why = 0;
        for (const auto& [date, its] : dates) why |= its;
        std::string hint = "no bar came by day on a date that the hours name";
        hint += each_counts ? "." : ", and nobody has named it as a day off.";
        if (why & evening) hint += " Its evening has trades. They count for this date and not for the next trading day,"
                                   " so a day, a week, a month or a bar of several days is wrong around it.";
        if (why & opening) hint += " time() and time_close() count the week or the month that begins with it from this"
                                   " date, and not from its first trade.";
        if (why & (hidden | begun | counted | lacking)) hint += " The first of these dates lies ahead of your data.";
        if (why & hidden) hint += " So the first week, month or year counts as begun before them, and a request doesn't"
                                  " show it.";
        else if (why & begun) hint += " The first week, month or year counts from it, and not from your first bar.";
        if (why & counted) hint += " Bars of several days are counted from it, so they can hold other days.";
        if (why & lacking) hint += " A request shows the first week, month or year although this date is missing in"
                                   " it.";
        if (why & to_come) hint += " Over history the bars show such a day. A live run can't know one before it comes,"
                                   " so a week, a month or a bar of several days can be wrong around it.";
        if (each_counts) {
            hint += " Let your data begin some days earlier";
        } else {
            if (why & lacking) hint += " If the market was open then, let your data begin some days earlier.";
            hint += std::string(why & to_come
                    ? " Name all days off in session_holidays, those of the past and those to come"
                    : " If the market was closed then, name all days off in session_holidays")
                + ", also those of the same year ahead of your first bar, such as 1 January";
            // Some of these markets trade by day on a holiday, too, and the exchange counts that for the next day.
            if (why & evening) hint += ", and each holiday that traded by day";
            // A named day off ends the look for early closes in the bars.
            hint += ", and all early closes in session_corrections, such as 20251128=0930-1300";
            hint += or_by_profile;
        }
        run.withdraw_run_warning(-1, "untold_days_without_bars");
        run.record_live_run_warning(-1, "untold_days_without_bars", "{\"days\":" + std::to_string(dates.size())
            + ",\"first_day\":\"" + date_text(dates.begin()->first) + "\",\"hint\":\"" + hint + "\"}");
    }
};

// How many trading days the list of all of them leaves out between two that it has, and the date of the first one. Each
// is a weekday of the hours that nobody has named as a day off, and `bars` show that it traded. A bar of a day that can
// hold an evening alone tells nothing, as where another place's midnight cuts the file. Nor does one at a close.
std::pair<int, std::int64_t> days_left_out(const SessionDates& listed, const internal::FinerBars& bars,
                                           const SymInfo& symbol) {
    constexpr auto plain = internal::RowStamps::plain;
    std::pair<int, std::int64_t> out{};
    if (!bars.ms && bars.stamps != plain) return out;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const internal::TradingCalendarScope usual(nullptr, nullptr, &symbol);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto date_on_list = [&](const SessionDates::value_type& day) {
        return internal::session_trading_date(day.second, tz, session);
    };
    const auto weekday_of = [](std::int64_t date) { return ((date + 4) % 7 + 7) % 7; };  // Sunday is 0
    const auto expected = [&](std::int64_t date) {
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        if (!hours || !(hours->on_day(date).trading_days() & (1u << (weekday_of(date) + 1)))) return false;
        const auto civil = native_calendar::native_civil_date(date);
        const auto named = civil.year * 10000 + civil.month * 100 + civil.day;
        const auto &off = symbol.session_holidays;
        const auto &own_hours = symbol.session_corrections;
        return std::find(off.begin(), off.end(), named) == off.end()
            && std::none_of(own_hours.begin(), own_hours.end(), [&](const auto& row) { return row.first == named; });
    };
    const auto before = [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; };
    // Nearly all listed days close a day or a usual weekend behind the one in front of them. These cost no look at
    // the calendar.
    const auto apart = [](std::int64_t from, std::int64_t to) { return (to - from + kMsPerDay / 2) / kMsPerDay; };
    std::optional<std::int64_t> friday;  // a close in front of such a weekend
    const Bar *row = bars.bars, *const end = bars.bars + bars.count;
    for (std::size_t i = 1; i < listed.size() && row != end; ++i) {
        const auto &last = listed[i - 1], &next = listed[i];
        const auto days = apart(last.second, next.second);
        if (days < 2 || (days == 3 && friday && apart(*friday, last.second) % 7 == 0)) continue;
        const auto from = date_on_list(last), to = date_on_list(next);
        auto date = from + 1;
        while (date < to && !expected(date)) ++date;
        if (date >= to) {
            if (days == 3 && weekday_of(from) == 5) friday = last.second;
            continue;
        }
        row = std::lower_bound(row, end, last.second, before);
        const Bar* const until = std::lower_bound(row, end, next.first, before);
        const auto note = [&](const SessionDates::value_type& day) {
            const auto its = date_on_list(day);
            if (its > from && its < to && expected(its) && !out.first++) out.second = its;
        };
        if (bars.ms) {
            const auto count = static_cast<std::size_t>(until - row);
            for (const auto& day : internal::days_with_bars({row, count, bars.ms, plain}, tz, session)) {
                // Where no break lies in front of an opening, the print at the close before it has the same stamp.
                const Bar* const inside = std::lower_bound(row, until, day.first + 1, before);
                if (session_covered_instant_ms(day.first - 1, tz, session) != day.first - 1
                    || (inside != until && inside->timestamp < day.second)) note(day);
            }
            continue;
        }
        for (; row != until; ++row)
            for (const auto& day : internal::days_with_bars({row, 1, 0, plain}, tz, session))
                // It opens with the bar, or lies in the 24 hours behind that stamp.
                if (day.first == row->timestamp
                    || (day.first > row->timestamp && day.second <= row->timestamp + kMsPerDay)) note(day);
    }
    return out;
}

// Several days are counted by the hours here, so a weekday counts without a bar, too. The run says so once: the bars
// alone don't show whether the market was closed. Beside one named day off every other weekday counts, so all of them
// have to be named. No bar shows those ahead of the data, and the first week, month or year begins with them.
void warn_of_counted_weekdays(const BacktestEngine& host, const std::string& timeframe,
                              const source::WeekdaysWithoutBars& without, const char* or_by_profile,
                              const char* why = "if the market was closed on it") noexcept {
    try {
        std::string args = "{\"days\":" + std::to_string(without.count) + ",\"first_day\":\"" + date_text(without.first)
            + "\",\"hint\":\"" + why + ", name all days off in session_holidays, also those of the same year ahead of"
              " your first bar, such as 1 January, and each early close with its hours in session_corrections"
            + or_by_profile + "\",\"requested_tf\":";
        internal::canonical_json::append_json_string(args, timeframe);
        auto& run = NativeExecutionConsumer::bound(host);
        for (const char* const same_days : {"untold_days_without_bars", "days_off_not_named"})
            run.withdraw_run_warning(-1, same_days);
        run.record_live_run_warning(-1, "weekday_without_bars_counted", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

// A week or a month that the run joins from shorter rows opens on its first weekday, also if no row came on it. Nobody
// told the run of a day off here, and a trade at such an opening has the date of that weekday. The data can begin
// inside the first chart bar, so that one tells nothing.
void warn_of_openings_without_rows(const BacktestEngine& host, const SymInfo& symbol,
                                   source::PineScheduler::InputView rows, bool of_days,
                                   const std::string& chart_tf, const char* or_by_profile) noexcept {
    try {
        const auto& run = NativeExecutionConsumer::bound(host);
        const auto date_of = [&](std::int64_t at) {
            return internal::session_period_key(at, symbol.timezone, symbol.session, CalendarPeriod::DAY);
        };
        const auto* const hours = native_calendar::kept_calendar(symbol.session, symbol.timezone);
        const auto names = [&](std::int64_t date) {
            const auto weekday = ((date + 4) % 7 + 7) % 7 + 1;  // Sunday is 1
            return hours && (hours->on_day(date).trading_days() & (1u << weekday)) != 0;
        };
        source::WeekdaysWithoutBars without;
        std::optional<std::int64_t> before;  // the opening of the chart bar that the last row was in
        for (const Bar* row = rows.begin(); row != rows.end();) {
            // The run puts the row of a day where its own slot opens.
            const auto slot = of_days ? run.input_calendar_interval(row->timestamp) : std::nullopt;
            const auto traded = slot ? slot->open_ms : row->timestamp;
            const auto bar = run.script_calendar_interval(traded);
            if (!bar) {
                ++row;
                continue;
            }
            if (before && *before != bar->open_ms) {
                // The interval can begin with dates that the hours leave out, as a month does on a weekend.
                const auto date = date_of(traded);
                auto first = date_of(run.chart_open_for(bar->open_ms));
                while (first < date && !names(first)) ++first;
                if (first < date && !without.count++) without.first = first;
            }
            before = bar->open_ms;
            row = std::lower_bound(row + 1, rows.end(), bar->next_period_open_ms,
                [](const Bar& one, std::int64_t at) { return one.timestamp < at; });
        }
        if (without.count)
            warn_of_counted_weekdays(host, chart_tf, without, or_by_profile,
                "a chart bar opens on this weekday though no bar came on it, so a trade at its opening has that date;"
                " if the market was closed then");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

// The dates that the run was told are off and on which the market `traded` all the same: how many, and the first one.
template <class Traded>
std::pair<int, std::int64_t> traded_days_off(const SymInfo& symbol, const Traded& traded) {
    std::pair<int, std::int64_t> found{0, 0};
    const auto& own = symbol.session_corrections;
    for (const auto named : symbol.session_holidays) {
        // With hours of its own such a date is a trading day all the same.
        if (std::any_of(own.begin(), own.end(), [&](const auto& entry) { return entry.first == named; })) continue;
        const auto date = native_calendar::native_civil_days(named / 10000, named / 100 % 100, named % 100);
        if (traded(date) && (!found.first++ || date < found.second)) found.second = date;
    }
    return found;
}

// Says so once, with `what` how the run reads the rows of these dates, and with `cure` what to do.
void warn_of_traded_days_off(const BacktestEngine& host, const SymInfo& symbol,
                             const std::pair<int, std::int64_t>& found, const std::string& what,
                             const char* cure =
                                 " If the exchange counts that date as a trading day of its own, take it off"
                                 " session_holidays. If it counts that trading for the next trading date, leave the"
                                 " date there: the exchange's own daily bars, each a whole trading day, have none for"
                                 " it then.") {
    if (!found.first) return;
    std::string args = "{\"days\":" + std::to_string(found.first) + ",\"first_day\":\"" + date_text(found.second)
        + "\",\"hint\":\"session_holidays names this date as a day off, but the file has " + what + cure
        + "\",\"session\":";
    internal::canonical_json::append_json_string(args, symbol.session);
    NativeExecutionConsumer::bound(host).record_live_run_warning(-1, "whole_session_on_day_off", args + '}');
}

// The run was told that a date is off, and the file has a whole session on it: a row in every slot of its usual hours,
// `length` seconds each, up to the close. Its rows are in the next trading day then, and a request that looks ahead
// shows a later price on them. A shortened session ends ahead of that close, and an odd one lacks some of the rows. The
// run says so once and names the first such date.
void warn_of_whole_days_off(const BacktestEngine& host, const SymInfo& symbol, source::PineScheduler::InputView rows,
                            std::int64_t length) noexcept {
    try {
        const auto &tz = symbol.timezone, &session = symbol.session;
        const auto* const hours = tz.empty() || session.empty() ? nullptr : native_calendar::kept_calendar(session, tz);
        if (!hours || rows.empty() || length <= 0) return;
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope by_hours(nullptr);
        auto& memo = native_calendar::window_calendar_memo(*hours);
        const auto row_from = [&](std::int64_t ms) {
            return std::lower_bound(rows.begin(), rows.end(), ms,
                [](const Bar& row, std::int64_t at) { return row.timestamp < at; });
        };
        const auto filled = [&](const auto& part) {
            const auto slot = length * 1000;
            return row_from(part.second) - row_from(part.first) >= (part.second - part.first + slot - 1) / slot;
        };
        // Hours can put the night of a Monday on Friday's evening and on Sunday's. Only one of them trades, and the
        // day itself has Sunday's.
        const auto filled_on_friday = [&](const auto& part) {
            const auto night = native_calendar::weekend_night(*hours, part.first, memo);
            if (!night || !night->sunday) return false;
            constexpr std::int64_t two_days = 2 * std::int64_t{86'400'000};
            const auto friday = native_calendar::session_day_at(*hours, part.second - 1 - two_days, memo);
            return friday && friday->ordinal == night->date && !friday->spans.empty() && filled(friday->spans.front());
        };
        const auto traded = [&](const auto& part) { return filled(part) || filled_on_friday(part); };
        const auto found = traded_days_off(symbol, [&](std::int64_t date) {
            auto day = native_calendar::session_day_at(*hours, wall_minute_ms(date * 1440 + 720, tz), memo);
            if (day && day->ordinal < date) day = native_calendar::session_day_at(*hours, day->next_origin_ms, memo);
            return day && day->ordinal == date && !day->spans.empty()
                && std::all_of(day->spans.begin(), day->spans.end(), traded);
        });
        warn_of_traded_days_off(host, symbol, found, "bars for all of its hours. They count for the next trading day,"
                                                     " and a request with lookahead shows that day's price on them.");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

// The same with `rows` of a day, which have these `stamps`: one of a date that the run was told is off. It counts for
// the next trading day. That moves something only where a week or a month ends with it, and the script looks ahead into
// weeks or months.
void warn_of_rows_on_days_off(const BacktestEngine& host, const SymInfo& symbol, source::PineScheduler::InputView rows,
                              internal::RowStamps stamps, bool into_weeks, bool into_months) noexcept {
    try {
        const auto &tz = symbol.timezone, &session = symbol.session;
        if (rows.empty() || tz.empty() || session.empty() || !(into_weeks || into_months)) return;
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope by_hours(nullptr);
        const auto date_of = [&](const Bar& row) {
            return internal::TradingPeriod::row_date(row.timestamp, CalendarPeriod::DAY, tz, session, stamps);
        };
        const auto found = traded_days_off(symbol, [&](std::int64_t date) {
            // The stamp of a row can lie days ahead of its date, as at the last close in front of it.
            const auto* row = std::lower_bound(rows.begin(), rows.end(), wall_minute_ms((date - 7) * 1440, tz),
                [](const Bar& one, std::int64_t at) { return one.timestamp < at; });
            while (row != rows.end() && date_of(*row) < date) ++row;
            if (row == rows.end() || row + 1 == rows.end() || date_of(*row) != date) return false;
            const auto next = date_of(row[1]);
            const auto ends = [&](CalendarPeriod unit) {
                return internal::joined_period(date, unit, 1).last < next;
            };
            return (into_weeks && ends(CalendarPeriod::WEEK)) || (into_months && ends(CalendarPeriod::MONTH));
        });
        warn_of_traded_days_off(host, symbol, found, "a bar for it, the last one of a week or a month. It counts for"
                                                     " the next trading day, so a request with lookahead shows the"
                                                     " price of the next week or month on it.");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

// The count of several days leaves out a day off that somebody has named. The chart's own `days` can have a bar for it
// all the same: the market traded, if only for an hour in the evening. The bars of several days are off by that date up
// to the end of its year then, and only the user can say which is right. This one tells more than the warning about a
// week or a month that ends with such a date, so it takes the place of that.
void warn_of_days_off_with_bars(const BacktestEngine& host, const SymInfo& symbol, const Bar* days, std::size_t count,
                                const std::string& scratch_directory) noexcept {
    try {
        if (symbol.session_holidays.empty()) return;
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope by_hours(nullptr);
        const auto own_bar = internal::days_off_with_own_bar(
            symbol, internal::finer_bars(days, count, "1D", symbol.timezone, symbol.session), scratch_directory);
        const auto found = traded_days_off(symbol, [&](std::int64_t date) {
            const auto civil = native_calendar::native_civil_date(date);
            return std::find(own_bar.begin(), own_bar.end(), civil.year * 10'000 + civil.month * 100 + civil.day)
                != own_bar.end();
        });
        if (!found.first) return;
        NativeExecutionConsumer::bound(host).withdraw_run_warning(-1, "whole_session_on_day_off");
        warn_of_traded_days_off(host, symbol, found, "a bar of its own for it: the market traded all the same. The"
                                " count of days leaves that bar out. If the exchange counts it, each bar of several"
                                " days, such as 2D, is off by one day from there to the end of the year:",
                                " give the date its hours in session_corrections then, or take it off session_holidays"
                                " if it had the usual ones.");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

constexpr const char* closes_untold =
    "The exchange's bars are stamped where a session closes, and the prices of the run's own bars don't tell whether"
    " they end there. Each is read as the bar that opens next. If they end there, stamp them at their opening.";
constexpr const char* openings_untold =
    "These results can't be trusted. The exchange's bars are stamped where a session closes, and their prices aren't"
    " those of the run's own bars, as in a file without the dividends. Each is read as the bar that ends there, but not"
    " all of its prices agree. If each opens behind its stamp, the script could see prices up to its whole length too"
    " early. Stamp them at their opening.";

// Bars of this timeframe are stamped so that the run reads them for another time than they have, or can do so.
void warn_of_stamps(const BacktestEngine& host, const char* code, const char* hint, const std::string& session,
                    const std::string& timeframe) noexcept {
    try {
        std::string args = "{\"hint\":";
        internal::canonical_json::append_json_string(args, hint);
        args += ",\"session\":";
        internal::canonical_json::append_json_string(args, session);
        args += ",\"timeframe\":";
        internal::canonical_json::append_json_string(args, timeframe);
        NativeExecutionConsumer::bound(host).record_live_run_warning(-1, code, args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

// A request for another symbol's days with lookahead shows each of them from its opening on. A day off of that symbol
// which nobody told can move that opening: the run opens the day behind it at its stamp, or with the next session
// where the file shows that nothing traded. A night that trades ahead of its day lies in the evening of the date
// before. There the file tells such a date by having no bar for it. And where a midnight cuts the file inside the
// sessions, so that each bar ends at the stamp of the next one, a bar tells it that ends ahead of the session which
// holds that stamp. On any other file a day off moves nothing. The run says so once and names the first such date.
// This looks once at each bar, asks for a chart bar in the time that is open, and says nothing of the values: none
// depends on it.
void warn_of_untold_days_on_file(const BacktestEngine& host, const std::string& name, const SymInfo& symbol,
                                 const NativeInstrumentFeedReadView& file,
                                 const source::PineScheduler::InputView& rows) noexcept {
    using Days = internal::TradingCalendarScope;
    constexpr std::int64_t whole_day = 86'400'000;
    const auto &tz = symbol.timezone, &session = symbol.session;
    try {
        const auto* const hours = tz.empty() || session.empty() ? nullptr : native_calendar::kept_calendar(session, tz);
        if (!hours || hours->all_day() || file.bars.size < 2) return;
        const NativeDayPartitionScope by_hours(nullptr);
        const auto* const bars = file.bars.data;
        // Whether the hours name the date and nobody has told the run that it is off or trades at another time.
        const auto named = [&](std::int64_t date) {
            const Days told(nullptr, nullptr, &symbol);
            const auto day = internal::trading_day_of(date, tz, session);
            return day && day->by == internal::TradingDay::By::hours;
        };
        int count = 0;
        std::int64_t first = 0;
        // Nobody has traded on the date, and the time from `from` up to `until` is open.
        const auto note = [&](std::int64_t date, std::int64_t from, std::int64_t until) {
            const auto* const row = std::lower_bound(rows.begin(), rows.end(), from,
                [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
            if (row != rows.end() && row->timestamp < until && named(date) && !count++) first = date;
        };
        if (native_calendar::has_split_night(*hours)) {
            // A night in front of a day off that was told is the one of the next date here.
            const Days told(nullptr, nullptr, &symbol);
            const auto day_of = [&](std::size_t at) {
                return internal::trading_day_of_row(bars[at].timestamp, internal::RowStamps::plain, tz, session);
            };
            auto day = day_of(0);
            auto front = day;  // the one for which the bar in front stands
            for (std::size_t i = 0; day && i < file.bars.size; ++i) {
                auto next = i + 1 < file.bars.size ? day_of(i + 1) : std::nullopt;
                const auto stamp = bars[i].timestamp, ended = file.close_ms[i];
                const bool at_night = day->parts.size() > 1 && stamp < day->parts[1].from;
                // Nobody knows whether the night behind a day off has traded, with which this bar opens.
                if (at_night && day->date > front->date + 1) {
                    const auto last = internal::trading_day_before(day->date, tz, session);
                    if (last && last->date > front->date) note(last->date, stamp, day->parts[1].from);
                }
                // By the hours a night in front of a day off is that one's, and it trades for a later date. The close of
                // the bar that opens with it says for which one, or without a close the next bar (closes_by_hours).
                // Nobody has traded on the first of these dates then.
                std::optional<internal::TradingDay> its;
                if (at_night && !internal::TradingPeriod::only_a_date(stamp, tz))
                    its = ended - stamp != whole_day ? internal::trading_day_at(ended - 1, tz, session)
                        : next ? internal::trading_day_before(next->date, tz, session) : std::nullopt;
                if (its && its->date > day->date) {
                    note(day->date, stamp, day->parts[1].from);
                    front = std::move(its);
                } else {
                    front = std::move(day);
                }
                day = std::move(next);
            }
        } else {
            const Days usual(nullptr, nullptr, nullptr);
            int touching = 0, apart = 0;
            bool ends = false;  // whether the file gives them; without one a bar lasts 24 hours
            for (std::size_t i = 1; i < file.bars.size; ++i) {
                const auto stamp = bars[i].timestamp, ended = file.close_ms[i - 1];
                ends = ends || ended - bars[i - 1].timestamp != whole_day;
                const auto day = internal::trading_day_at(stamp, tz, session);
                const auto* const part = day ? day->part_at(stamp) : nullptr;
                if (!part || part->from == stamp || !named(day->date)) continue;
                touching += ended >= stamp;
                if (ended > day->opens) continue;
                ++apart;
                note(day->date, stamp, day->closes);
            }
            if (!ends || touching <= apart) return;
        }
        if (!count) return;
        std::string args = "{\"days\":" + std::to_string(count) + ",\"first_day\":\"" + date_text(first)
            + "\",\"hint\":\"On these days the other symbol's hours are open, but its file has no trades, and nobody"
              " told the run of a day off. With lookahead the script can see the day behind them too early or too late:"
              " it opens at its stamp, or with the next session where the file shows that the market was closed. Name"
              " all days off of that symbol in its own session_holidays, also those of the same year ahead of its first"
              " bar, such as 1 January, or give it the list of all its trading days as session_calendar.\",\"symbol\":";
        internal::canonical_json::append_json_string(args, name);
        NativeExecutionConsumer::bound(host).record_live_run_warning(
            -1, "other_symbol_beside_unlisted_day", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

}  // namespace

void source::PineStrategyHost::warn_of_chart_stamps_ahead(const std::string& timeframe) const noexcept {
    try {
        const auto unit = calendar_period_for(script_tf_);
        if (native_security_feeds_.empty() || foreign_context_ || unit < CalendarPeriod::WEEK
            || native_aggregates_input_bars() || calendar_period_for(timeframe) != CalendarPeriod::DAY) return;
        const int place = days_on_file_for(unit);
        if (place < 0) return;
        const auto& days = native_security_feeds_[static_cast<std::size_t>(place)].rows();
        const auto rows = request_chart().rows;
        const auto trading_days = scoped_trading_days();
        // One bar can lie ahead of a day off that nobody told. In a file with such stamps most of them do.
        const auto asked = std::min<std::ptrdiff_t>(rows.end() - rows.begin(), 20);
        const auto ahead = std::count_if(rows.begin(), rows.begin() + asked, [&](const Bar& row) {
            const auto day = std::lower_bound(days.begin(), days.end(), row.timestamp,
                [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
            return day != days.end() && day->timestamp != row.timestamp
                && session_covered_instant_ms(row.timestamp, syminfo_.timezone, syminfo_.session) == day->timestamp;
        });
        if (2 * ahead > asked)
            warn_of_stamps(*this, "chart_bars_stamped_ahead",
                           "The chart's bars are stamped ahead of their session and the exchange's days at their"
                           " opening: a request with lookahead for a shorter timeframe can show the day before. Stamp"
                           " both files the same way.", syminfo_.session, script_tf_);
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_chart_dated_by_last_days(const std::string& timeframe) const noexcept {
    try {
        const auto unit = calendar_period_for(script_tf_);
        if (native_security_feeds_.empty() || foreign_context_ || unit < CalendarPeriod::WEEK
            || native_aggregates_input_bars() || calendar_period_for(timeframe) > unit) return;
        const std::vector<Bar> none;
        const int place = days_on_file_for(unit);
        const auto& days = place < 0 ? none : native_security_feeds_[static_cast<std::size_t>(place)].rows();
        const auto rows = scheduler_.retained_input();
        const auto trading_days = scoped_trading_days();
        if (internal::dated_ahead_of_their_period({rows.data(), rows.size(), unit, row_stamps()}, days,
                                                  syminfo_.timezone, syminfo_.session))
            warn_of_stamps(*this, "chart_bars_stamped_ahead",
                           "These results can't be trusted. The chart's bars carry dates and no times, and two or more"
                           " of these dates end a week or a month without any trading on them, as a Sunday does. The"
                           " run takes such a bar for the week or the month behind it. So the script could see prices"
                           " too early or too late. Date each bar by its first day.", syminfo_.session, script_tf_);
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

// Beside a request of another symbol a run over history sees in the chart's rows what nobody told it: a date on which
// they stop long before the usual close or, on a chart of weeks or months, a weekday without any. If the market was
// closed then, the chart bar was over by that time. But by the usual hours it goes on, and shows the other symbol up to
// their end (foreign_merge_limit), unless that one's bars say that the market was closed (closed_alike). Inside a
// request of the chart's own symbol, however deep it lies, the bar of that request does the same (calling_bar_end),
// also beside a chart bar that ends in time. The first request with such a bar speaks for the run. This looks once at
// each date, and no value depends on it. With lookahead the other symbol's own days can open too early or too late
// (warn_of_untold_days_on_file).
void source::PineStrategyHost::warn_beside_untold_days(const ForeignSecuritySite& site) const noexcept {
    using Days = internal::TradingCalendarScope;
    using Day = native_calendar::NativeSessionDay;
    constexpr std::int64_t second = 1000, hour = 3600 * second;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto rows = scheduler_.retained_input();
    // A bar of another symbol around this request brings its own end. It shows in the chart bar, so that one tells.
    const auto* const caller = calling_request();
    const auto* const around = caller && is_na(caller->end_ms) ? caller : nullptr;
    const auto& asking = around ? calling_timeframe() : script_tf_;
    const auto period = calendar_period_for(asking);
    const bool of_days = internal::native_feed_period(input_tf_) == internal::daily_feed_period;
    const bool over_weeks = period >= CalendarPeriod::WEEK;
    // The row of a day tells no close inside it, and a longer one no day. Several days end with the last one that has
    // a row. With lookahead only the opening of a chart bar counts, and a list of all trading days tells each of them.
    if (!site.lookahead && (!symbol_calendar_.empty() || rows.size() < 2
        || (of_days ? !over_weeks : tf_is_daily_or_higher(input_tf_)))) return;
    try {
        auto& run = NativeExecutionConsumer::bound(*this);
        const auto views = run.bar_views();
        const auto* slot = views.instrument_feed_count ? views.instrument_feeds[site.feed] : nullptr;
        const auto other = native_instrument_feed_view(installed_symbol_feed(site.feed), slot);
        if (site.lookahead) {
            // A list of all trading days of that symbol leaves nothing open.
            if (!site.dates && internal::native_feed_period(site.tf) == internal::daily_feed_period)
                warn_of_untold_days_on_file(*this, site.symbol, site.syminfo, other, rows);
            return;
        }
        if (around && calling_looks_ahead()) return;  // its bar shows ahead of its end anyway
        const auto* hours = native_calendar::kept_calendar(session, tz);
        const auto width = second * internal::tf_to_clock_seconds(input_tf_);
        if (!hours || hours->all_day() || width <= 0) return;
        // Of several days, weeks or months the request around this one has counted which one is the last.
        const bool counted = around && period != CalendarPeriod::NONE && tf_multiplier(asking) > 1;
        const auto frame = native_calendar::parse_timeframe(!counted ? asking
            : period == CalendarPeriod::DAY ? "1D" : period == CalendarPeriod::WEEK ? "1W" : "1M");
        if (!frame) return;
        auto& memo = native_calendar::window_calendar_memo(*hours);
        const Bar* const bars = other.bars.data;
        const auto size = other.bars.size;
        const auto opens_before = [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; };
        int count = 0;
        std::int64_t first = 0;
        // `last` and `next` are the rows around the time without any, and the market can have closed at `over`. Counts
        // `day` where the bar of `last` shows the other symbol from between that and the usual close.
        const auto look = [&](const Day& day, std::int64_t last, std::int64_t next, std::int64_t over) {
            const auto close = day.spans.back().second;
            {
                const Days told(nullptr, nullptr, &syminfo_);
                if (Days::corrected_day(close - 1, tz, session)) return;
            }
            auto bar = run.script_calendar_interval(last);
            if (!bar || next < bar->next_period_open_ms) return;  // the bar goes on with the next row
            if (around) {
                bar = native_calendar::interval_containing(*hours, *frame, last, memo);
                if (!bar || next < bar->next_period_open_ms
                    || (counted && !around->aggregator.period_changes(last, next))) return;
            }
            const auto* const shown = std::upper_bound(other.close_ms, other.close_ms + size, over);
            if (shown == other.close_ms + size || *shown > std::min(close, bar->last_traded_close_ms)) return;
            // A symbol of the same market stops there, too. Its last bar can still end with the usual hours.
            const auto* const later = std::lower_bound(bars, bars + size, over, opens_before);
            if (later == bars + size || later->timestamp >= close) {
                const auto its = Days::usual_day(close - 1, site.syminfo.timezone, site.syminfo.session);
                if (its && its->close == close) return;
            }
            if (!count++) first = day.ordinal;
        };
        const auto row_from = [&](std::int64_t ms) {
            return std::lower_bound(rows.begin(), rows.end(), ms, opens_before);
        };
        // The row of a day counts for the session that its stamp stands for. On a day off that the run was told of that
        // is the next one that trades.
        const auto instant = [&](const Bar& row) {
            if (!of_days) return row.timestamp;
            const auto at = internal::TradingPeriod::counting_instant(row.timestamp, tz, session);
            const Days told(nullptr, nullptr, &syminfo_);
            const auto day = Days::corrected_day(at, tz, session);
            return day && day->carried ? day->filed_at : at;
        };
        // Days at the last close in front of them show each date without one, and the chart bar ends ahead of it. The
        // bars that tell these days can begin behind the chart's.
        const auto* const shown = of_days && !around ? detail::quiet_reads(*this).shown_days() : nullptr;
        for (const Bar* row = rows.begin(); row + 1 != rows.end();) {
            const auto day = native_calendar::session_day_at(*hours, instant(*row), memo);
            if (!day) {
                ++row;
                continue;
            }
            row = of_days ? row + 1 : std::max(row + 1, row_from(day->next_origin_ms));
            if (row == rows.end()) break;  // the data can end inside this date
            const auto last = instant(row[-1]), next = instant(*row), stop = last + width;
            auto over = day->spans.empty() ? stop : day->spans.back().second;
            if (!of_days && over - stop >= hour) {
                // Rows fill the time before the stop, as long as the one behind it without any. Where trades are rare
                // the day has gaps before that, too, and its last row says nothing.
                const auto from = std::max(day->spans.front().first, 2 * stop - over);
                std::int64_t due = 0;
                for (const auto& [opens, closes] : day->spans)
                    due += std::max<std::int64_t>(0, std::min(closes, stop) - std::max(opens, from)) / width;
                if (10 * (row - row_from(from)) >= 9 * due) {
                    // Markets close on the full hour, also inside a row that is an hour long.
                    std::tm local{};
                    decompose_ms_local(last, tz, local);
                    over = std::min(stop, last + hour - (local.tm_min * 60 + local.tm_sec) * second);
                    look(*day, last, next, over);
                }
            }
            if (!over_weeks || (shown && shown->front().first <= last && next < shown->back().second)) continue;
            // The weekdays without a row between the two dates.
            auto opens = native_calendar::next_traded(*hours, day->next_origin_ms, memo);
            while (opens && *opens < next) {
                const auto off = native_calendar::session_day_at(*hours, *opens, memo);
                if (!off || off->spans.empty() || off->holds(next)) break;
                const auto close = off->spans.back().second;
                if (around || !closed_alike(site, over, close)) look(*off, last, next, over);
                over = close;
                opens = native_calendar::next_traded(*hours, off->next_origin_ms, memo);
            }
        }
        if (!count) return;
        std::string args = "{\"days\":" + std::to_string(count) + ",\"first_day\":\"" + date_text(first)
            + "\",\"hint\":\"On these days the chart has no bars up to its usual close. If its market had closed, the"
              " script may have seen prices of the other symbol from after that. Name all days off in session_holidays,"
              " also those of the same year ahead of your first bar, such as 1 January, and all short days with their"
              " hours in session_corrections." + hint_of_fills_in_own_bar() + "\",\"symbol\":";
        internal::canonical_json::append_json_string(args, site.symbol);
        run.record_live_run_warning(-1, "other_symbol_beside_unlisted_day", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

// From when a bar trades that was handed in for the chart. Its stamp can lie in the pause ahead of its first day, as
// midnight does.
static std::int64_t given_bar_trades(std::int64_t stamp, const SymInfo& symbol) {
    const NativeDayPartitionScope by_hours(nullptr);
    return internal::TradingPeriod::row_instant(stamp, CalendarPeriod::DAY, symbol.timezone, symbol.session);
}

// The rows of a second feed tell each date that trades. A chart bar of several days, weeks or months beside them tells
// none: it opens with its stamp or by the hours, and that date can be a day off of which nobody has told the run. The
// first bar can also open ahead of the feed. So several days are counted by the feed alone then.
static void count_by_feed(MultiDayFeeds& feeds, const std::string& chart_tf) {
    if (feeds.n_aux && feeds.days > 1 && !feeds.daily_chart && tf_is_daily_or_higher(chart_tf)) feeds.n_chart = 0;
}

std::shared_ptr<TimeframeAggregator::PeriodSource> source::PineStrategyHost::counted_date_source(
        MultiDayFeeds& feeds, const std::string& timeframe) const {
    feeds.exchange_calendar = feeds.exchange_calendar
        && held_dates_count(feeds, told_days_off(), foreign_context_ ? foreign_context_->tf : input_tf_);
    feeds.begins_on_day_off = begin_on_one_of(told_days_off(), feeds);
    // The prices of a second feed can have told the run more than the stamps of its days do.
    if (feeds.daily_chart && !foreign_context_) {
        const auto read = NativeExecutionConsumer::bound(*this).read_row_stamps(feeds.chart);
        if (read && *read != internal::RowStamps::plain) feeds.stamps = read;
    }
    if (scheduler_.retains_stream() && !foreign_context_ && !feeds.scheduled_from) {
        if (auto* run = detail::timeframe_change_state(*this)) feeds.live = &run->live_days;
    }
    const auto trading_days = scoped_trading_days();
    WeekdaysWithoutBars without;
    auto fallback = feeds.by_hours ? feeds.by_hours : make_multi_day_period_source(feeds, {}, &without);
    // A bar of several days, a week or a month doesn't show on which of its days none came.
    const auto show_days = [&] {
        const auto* rows_tf = &input_tf_;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (feeds.n_aux) rows_tf = &aux_security_input_tf_;
#endif
        const auto seconds = internal::tf_to_clock_seconds(*rows_tf);
        return seconds > 0 && seconds <= kSecPerDay;
    };
    // A list of all trading days counts by itself, and so do the days of another symbol.
    if (without.count && feeds.days > 1 && symbol_calendar_.empty() && !foreign_context_
        && !scheduler_.retains_stream() && show_days())
        warn_of_counted_weekdays(*this, timeframe, without, or_by_profile());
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
    const auto counted = [&](std::shared_ptr<Source> plan) -> std::shared_ptr<Source> {
        return multi_day_detail::make_owned<CountedDates<Market>>(Market{*this}, *tf, std::move(plan),
                                                                  feeds.by_daily_bars);
    };
    auto dates = counted(std::move(fallback));
    const auto* run = detail::run_spec(*this);
    if (!run || foreign_context_ || feeds.scheduled_from || chart_bars_.empty()
        || !internal::same_timeframe(timeframe, run->script_tf)) return dates;
    // Each of the chart's own bars opens a period, whatever the count says: the
    // input need not have a price on every trading date. The count tells what comes
    // before the first, and what comes behind the last from `end` on, or one period
    // up to `rest` does.
    class ChartBars final : public Source {
    public:
        ChartBars(const OwnedAllocator<ChartBars>& allocation, const ::pineforge::detail::AuxBars& bars,
                  std::shared_ptr<Source> counted, int64_t end, std::optional<int64_t> rest)
            : allocation_(allocation), bars_(bars), dates_(std::move(counted)), end_(end), rest_(rest) {}
        bool stamp_at(int64_t ms, int64_t& stamp, bool& last) override {
            const auto after = bars_.lower_bound_time(ms + 1);
            const bool behind = after == bars_.size() && ms >= end_;
            if (after == 0 || (behind && !rest_)) return dates_->stamp_at(ms, stamp, last);
            stamp = behind ? end_ : bars_.timestamp(after - 1);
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
            if (after == bars_.size() && ms >= end_) {
                if (!rest_) return dates_->period_bounds(ms, open, next);
                open = end_;
                next = *rest_;
                return ms < next;
            }
            open = bars_.timestamp(after - 1);
            next = after < bars_.size() ? bars_.timestamp(after) : end_;
            return true;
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
        int64_t end_;
        std::optional<int64_t> rest_;
    };
    const auto last = given_bar_trades(chart_bars_.timestamp(chart_bars_.size() - 1), syminfo_);
    int64_t open = 0, end = 0;
    if (dates->period_bounds(last, open, end) && open == last)
        return multi_day_detail::make_owned<ChartBars>(chart_bars_, std::move(dates), end, std::nullopt);
    // These bars can count a day without rows where the run doesn't, as the hours alone do. The last one can also open
    // behind such a day.
    auto by_hours = feeds;
    by_hours.exchange_calendar = false;
    if (auto plan = feeds.days > 1 ? make_multi_day_period_source(by_hours) : nullptr) {
        plan = counted(std::move(plan));
        if (fits_given_chart(*plan) && plan->period_bounds(last, open, end))
            return multi_day_detail::make_owned<ChartBars>(chart_bars_, std::move(plan), end, std::nullopt);
    }
    const auto ends = end_of_given_chart(*dates, feeds.days);
    return multi_day_detail::make_owned<ChartBars>(chart_bars_, std::move(dates), ends.first, ends.second);
}

bool source::PineStrategyHost::fits_given_chart(TimeframeAggregator::PeriodSource& count) const {
    const auto rows = scheduler_.retained_input();
    if (rows.empty()) return false;
    const auto size = chart_bars_.size();
    std::int64_t open = 0, next = 0;
    for (auto i = std::min(chart_bars_.lower_bound_time(rows.front().timestamp), size - 1); i < size; ++i) {
        const auto stamp = chart_bars_.timestamp(i);
        const auto* const first = std::lower_bound(rows.begin(), rows.end(), stamp,
            [](const Bar& row, std::int64_t at) { return row.timestamp < at; });
        if (!count.period_bounds(given_bar_trades(stamp, syminfo_), open, next)
            || (first != rows.begin() && first[-1].timestamp >= open)) return false;
    }
    return true;
}

std::pair<std::int64_t, std::optional<std::int64_t>> source::PineStrategyHost::end_of_given_chart(
        TimeframeAggregator::PeriodSource& dates, int days) const {
    const auto last = chart_bars_.timestamp(chart_bars_.size() - 1);
    std::int64_t open = 0, end = 0;
    // A day off can be known to the bars alone. Then the last one holds as many dates with rows, all of one year.
    static const std::string date = "1D", none;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const NativeDayPartitionScope by_hours(nullptr);
    const auto trades_from = [&](std::int64_t ms) { return session_covered_instant_ms(ms, tz, session); };
    // Their closes tell the dates apart, for the night of a Monday can lie on Friday's evening. The row of a day can be
    // stamped in the pause ahead of it, and a shorter one behind the close still counts with its day.
    const bool of_days = calendar_period_for(input_tf_) != CalendarPeriod::NONE;
    const auto close_of = [&](std::int64_t ms) {
        const auto inside = of_days ? trades_from(ms) : session_period_open_ms(ms, tz, session, CalendarPeriod::DAY);
        return timeframe_time_close(inside, date, none, none, date, tz, session);
    };
    const auto rows = scheduler_.retained_input();
    const auto* row = std::lower_bound(rows.begin(), rows.end(), last,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    std::int64_t closes = 0, year = 0;
    int held = 0;
    for (; row != rows.end(); ++row) {
        if (held && row->timestamp < closes) continue;
        const auto its = close_of(row->timestamp);
        if (held && its == closes) continue;
        const auto its_year = native_calendar::native_civil_date(session_close_date(its, tz)).year;
        if (held == days || (held && its_year != year)) break;
        closes = its;
        year = its_year;
        ++held;
    }
    if (row == rows.end() && held < days) {
        (void)dates.period_bounds(rows.empty() ? last : std::max(last, rows.back().timestamp), open, end);
        return {end, std::nullopt};
    }
    // With all of its dates the bar is over, also where the data end with the last of them.
    const auto next = row != rows.end() ? row->timestamp : trades_from(closes);
    // Nothing tells how far the bar behind it goes, so that one isn't over with the data.
    std::int64_t rest = 0;
    if (!dates.period_bounds(rows.back().timestamp, open, rest) || !dates.period_bounds(rest, open, rest))
        rest = std::numeric_limits<std::int64_t>::max();
    return {session_period_open_ms(next, tz, session, CalendarPeriod::DAY), rest};
}

// Both registered sites and runtime cursors borrow the same trading dates.
// The count starts on the first trading date of each year.
void source::PineStrategyHost::install_trading_periods(
        TimeframeAggregator& aggregator, const std::string& timeframe) const {
    const int days = multi_day_count(timeframe);
    // The chart's own days are cut by the hours alone.
    if (!days && !foreign_context_ && aggregator.calendar_period() == CalendarPeriod::DAY
        && is_chart_timeframe(timeframe)) aggregator.leave_prints_apart();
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
    feeds.aux_days = feed_has_days();
    feeds.aux_days_end = feed_days_end_at_stamps();
    count_by_feed(feeds, chart.timeframe);
    // The list of all trading days has no day at the close of one. The last moment before it tells the row's own day.
    if (feeds.aux_days_end && !symbol_calendar_.empty() && finer_timeframe(timeframe, script_tf_))
        aggregator.set_days_by_own_date(true);
#endif
    feeds.tz = syminfo_.timezone;
    feeds.session = syminfo_.session;
    feeds.exchange_calendar = !hours_count_dates();
    feeds.by_daily_bars = !is_chart_timeframe(timeframe);
    if (auto partition = counted_date_source(feeds, timeframe))
        aggregator.set_native_period_source(std::move(partition));
}

void source::PineStrategyHost::set_request_data_start(std::int64_t origin) {
    // History starts at midnight or, for a partial first day, the first instant.
    constexpr auto first = std::numeric_limits<std::int64_t>::min();
    constexpr std::int64_t day = 86'400'000;
    security_data_start_ms_ = origin < first / day * day ? first : calendar_day_open_local_ms(origin, "UTC");
}

// The data begin at midnight in UTC. East of Greenwich the exchange's midnight of that date lies ahead of it, and a
// file can stamp the bar of that date there. Such a stamp "carries only a date and counts as that one"
// (docs/pages/mtf.md). So the data begin with that bar, if its session opens in them. They also begin with the first
// bar of a file that stamps each one at the last close in front of it (behind_closes). Without that bar a chart of
// weeks would make its first month of whole weeks, and the last of these goes on into the next month. For the chart's
// own weeks or months they do so only if these are stamped at closes, too.
void source::PineStrategyHost::begin_data_with_their_date_on_file() {
    const auto start = security_data_start_ms_;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const bool rows_end = NativeExecutionConsumer::bound(*this).rows_end_at_stamps();
    for (const auto& feed : native_security_feeds_) {
        const auto& file = feed.rows();
        const auto next = std::lower_bound(file.begin(), file.end(), start,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        const auto unit = calendar_period_for(feed.tf);
        if (unit == CalendarPeriod::NONE || next == file.begin()) continue;
        const auto stamp = std::prev(next)->timestamp;
        const bool a_date = stamp == wall_minute_ms(start / 60'000, tz);
        const bool behind = feed.behind_closes && (rows_end || unit != calendar_period_for(input_tf_));
        if (!a_date && (!behind || scheduler_uses_aux_security_feed())) continue;
        const auto trades = a_date ? session_covered_instant_ms(stamp, tz, session)
            : internal::opening_for_requests(stamp, CalendarPeriod::DAY, tz, session, &symbol_calendar_,
                                             internal::RowStamps::last_close);
        if (session_period_open_ms(trades, tz, session, CalendarPeriod::DAY) >= start)
            security_data_start_ms_ = std::min(security_data_start_ms_, stamp);
    }
}

// The chart's own trading days: from the installed calendar, else from an installed daily
// feed or the chart's bars. A run that is loaded works them out of its history once more.
void source::PineStrategyHost::prepare_chart_days(PineScheduler::InputView bars) {
    // The installed calendar, if any, goes to the kernel on every run: it dates
    // the trading day of a "D" feed's final stamp, whatever the session (#1533).
    daily_stamp_calendar_ = symbol_calendar_;
    if (!native_security_feeds_.empty()) {
        // Beside rows of a day the exchange's bars get the stamps by which the requests read these. Beside weeks and
        // months a stamp that is only a date, such as midnight, goes to the opening of its trading, as in the rows.
        // Where it lies behind that, a week that opens on the evening before would be in the file's Friday.
        const auto rows = rows_at_openings();
        const bool at_openings = !syminfo_.session.empty();
        const internal::TradingCalendarScope trading_days(nullptr, &symbol_calendar_, &syminfo_, early_openings());
        open_native_feeds(rows.empty() ? nullptr : rows.data(), static_cast<int>(rows.size()), true, at_openings);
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
    lend_days_on_file();
}

// The files in which a date finds its bar, for each scope of this run: the exchange's daily bars, and the chart's own
// ones if each of these is a day. A date and a close say more surely than an opening which dates a bar holds, so a file
// with such stamps is asked first.
void source::PineStrategyHost::lend_days_on_file() {
    auto& files = chart_clock_.files.days_on_file;
    files.clear();
    for (const auto& feed : native_security_feeds_)
        if (feed.on_file) files.push_back(feed.on_file);
    const auto rows = scheduler_.retained_input();
    if (calendar_period_for(input_tf_) == CalendarPeriod::DAY && tf_multiplier(input_tf_) == 1) {
        const auto how = NativeExecutionConsumer::bound(*this).read_row_stamps(rows.data());
        if (auto own = internal::days_on_file(rows.data(), rows.size(), rows.data(),
                                              how.value_or(internal::RowStamps::plain), internal::FileCut::none, {},
                                              syminfo_.timezone, syminfo_.session, report_scratch_directory()))
            files.push_back(std::move(own));
    }
    std::stable_partition(files.begin(), files.end(), [](const auto& file) {
        return file->dates || file->how != internal::RowStamps::plain;
    });
    // Whoever keeps answers from one bar to the next asks for these openings later, and finds the files with them.
    if (auto* const openings = files.empty() ? nullptr : early_openings(true)) openings->days_on_file = files;
}

std::string source::PineStrategyHost::hint_of_fills_in_own_bar() const {
    const bool fills = config_.process_orders_on_close || config_.calc_on_order_fills
        || config_.calc_on_every_history_tick;
    return fills ? " An order of this script can fill in that same bar, so a trade of such a day may have used a later"
                   " price." : "";
}

namespace {

// A day of a chart whose hours nobody gave: the run ends its bar at the midnight behind the date of `row`.
struct UntoldDay {
    std::int64_t date, midnight;
    const Bar* behind;  // the first row of the next one
};
UntoldDay untold_day(const Bar* row, const Bar* end, bool of_days, const std::string& tz) {
    constexpr std::int64_t whole_day = 86'400'000;
    const auto stamp = row->timestamp;
    // Midnight in UTC names a date (docs/pages/mtf.md).
    const bool by_name = of_days && stamp % whole_day == 0;
    const auto date = by_name ? stamp / whole_day : session_close_date(stamp + 1, tz);
    const auto midnight = wall_minute_ms((date + 1) * 1440, tz);
    return {date, midnight, of_days ? row + 1 : std::lower_bound(row + 1, end, midnight,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; })};
}

// Whether the rows of such a chart show that its market is shut at night. Over four weekends or more they leave each
// one out, and they have nine of ten weekdays. A day's row opens away from the last close behind most nights, by more
// than a tenth of its range. Shorter rows stop an hour or more ahead of midnight on nine of ten days. A market that
// never closes goes on at its last price, also where its file lacks the weekends.
bool shut_at_night(const source::PineScheduler::InputView& rows, const std::string& rows_tf, const std::string& tz) {
    const bool of_days = calendar_period_for(rows_tf) != CalendarPeriod::NONE;
    const auto width = std::int64_t{1000} * internal::tf_to_clock_seconds(rows_tf);
    const auto monday_of = [](std::int64_t date) { return date - ((date + 3) % 7 + 7) % 7; };
    std::int64_t first = 0, last = 0, days = 0, nights = 0, away = 0, stops = 0;
    for (const auto* row = rows.begin(); row != rows.end();) {
        const auto day = untold_day(row, rows.end(), of_days, tz);
        if (day.date - monday_of(day.date) > 4) return false;
        const double range = row->high - row->low;
        if (!days++) {
            first = day.date;
        } else if (of_days && day.date == last + 1 && range > 0) {
            ++nights;
            away += 10 * std::abs(row->open - row[-1].close) > range;
        }
        stops += day.behind[-1].timestamp + width <= day.midnight - 3'600'000;
        last = day.date;
        row = day.behind;
    }
    const auto weekends = (monday_of(last) - monday_of(first)) / 7, weekdays = last - first + 1 - 2 * weekends;
    return weekends >= 4 && 10 * days >= 9 * weekdays && (of_days ? 2 * away > nights : 10 * stops >= 9 * days);
}

}  // namespace

// Nobody gave the hours of the chart's market. They never close then, and the run ends each daily bar at midnight. The
// files can show that this is too late: the market is shut at night, and the other symbol trades through one of these
// midnights, where a bar of it ends and the next one opens. Bars of up to an hour trade close to it on either side. A
// longer one can end while its market is shut, and so these count only behind six days without a gap. Days that end at
// their stamps need no hours, and a list of all trading days ends each of them. No value depends on this. It asks up
// to 260 days of the chart: a year has summer time and standard time.
bool source::PineStrategyHost::midnight_is_late(const ForeignSecuritySite& site) const {
    constexpr std::int64_t hour = 3'600'000, whole_day = 24 * hour;
    constexpr auto plain = internal::RowStamps::plain;
    auto& run = NativeExecutionConsumer::bound(*this);
    const auto& tz = syminfo_.timezone;
    const auto length = std::int64_t{1000} * internal::tf_to_clock_seconds(site.tf);
    if (supplied_symbol_facts_.session || !symbol_calendar_.empty() || tz.empty() || length <= 0 || length > whole_day
        || internal::native_feed_period(script_tf_) != internal::daily_feed_period
        || run.read_row_stamps().value_or(plain) != plain) return false;
    const auto rows = scheduler_.retained_input();
    auto& shut = chart_clock_.shut_at_night;
    if (!shut) shut = shut_at_night(rows, input_tf_, tz);
    if (!*shut) return false;
    const auto views = run.bar_views();
    const auto* const slot = views.instrument_feed_count ? views.instrument_feeds[site.feed] : nullptr;
    const auto file = native_instrument_feed_view(installed_symbol_feed(site.feed), slot);
    const auto* const bars = file.bars.data;
    const auto* const ends = file.close_ms;
    const auto size = file.bars.size;
    if (size < 2) return false;
    const auto in_six_days = length > hour ? 6 * whole_day / length : 0;
    const bool of_days = calendar_period_for(input_tf_) != CalendarPeriod::NONE;
    const auto* row = std::lower_bound(rows.begin(), rows.end(), bars[0].timestamp,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    for (int asked = 0; row != rows.end() && asked < 260; ++asked) {
        const auto day = untold_day(row, rows.end(), of_days, tz);
        const auto* const end = std::lower_bound(ends, ends + size, day.midnight);
        const auto at = end - ends;
        if (at + 1 >= static_cast<std::ptrdiff_t>(size)) return false;
        if (*end == day.midnight && bars[at + 1].timestamp == day.midnight && at >= in_six_days
            && day.midnight - end[-in_six_days] == in_six_days * length) return true;
        row = day.behind;
    }
    return false;
}

void source::PineStrategyHost::warn_beside_other_symbol(const ForeignSecuritySite& site) const noexcept {
    if (foreign_context_) return;  // the request around it has asked by the chart's own hours
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto quoted = [](const std::string& text) {
        std::string out;
        internal::canonical_json::append_json_string(out, text);
        return out;
    };
    try {
        auto& run = NativeExecutionConsumer::bound(*this);
        // A bar of up to an hour is the last one of its day where the rows stop. A longer one doesn't show that its day
        // was short. Whoever has named one day knows of it.
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        const bool longer = calendar_period_for(script_tf_) != CalendarPeriod::NONE || script_tf_seconds_ > 3600;
        const bool named = !syminfo_.session_holidays.empty() || !syminfo_.session_corrections.empty()
            || !symbol_calendar_.empty() || session.find('#') != session.npos;
        const auto& other = site.syminfo;
        std::string hint;
        if (hours && !site.lookahead) {
            if (native_calendar::never_closes(*hours)) {
                if (midnight_is_late(site))
                    hint = "Nobody told the run the hours of the chart's market, so each daily bar goes on to midnight"
                           " in " + tz + " and shows the other symbol up to there. If your market's day ends earlier,"
                           " the script sees prices from after its close. Give the market's hours in session and its"
                           " time zone in timezone.";
            } else if (longer && !named && (other.session != session || other.timezone != tz)) {
                hint = "The chart's bars don't show days on which its market closed early. On such a day the script saw"
                       " prices of the other symbol up to the usual close. Name all days off in session_holidays, also"
                       " those of the same year ahead of your first bar, such as 1 January, and all short days with"
                       " their hours in session_corrections.";
            }
        }
        if (!hint.empty())
            run.record_live_run_warning(-1, "other_symbol_beside_daily_bars",
                "{\"hint\":" + quoted(hint + hint_of_fills_in_own_bar()) + ",\"session\":" + quoted(session)
                    + ",\"symbol\":" + quoted(site.symbol) + '}');
        if (const auto first = std::exchange(ended_row_, std::nullopt)) warn_of_ended_bars(&*first);
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_ended_bars(const internal::EndedRow* first) const noexcept {
    try {
        std::string args = "{", hint = "The chart's bars carry the time of their end: ", late;
        if (first) {
            std::tm local{};
            decompose_ms_local(first->stamp, syminfo_.timezone, local);
            char stamp[48];
            std::snprintf(stamp, sizeof stamp, "%02d:%02d", local.tm_hour, local.tm_min);
            late = std::to_string((first->stamp - first->opens) / 60'000);
            args += std::string("\"first_time\":\"") + stamp + "\",";
            hint = "These results can't be trusted. " + hint + "the first one of a day stands at " + stamp + ", " + late
                + " minutes behind the opening. So every bar saw the other symbol one bar ahead.";
        } else {
            hint += "each one closes with the bar of the finer feed that ends at its stamp. The run takes a stamp for"
                    " the opening, so its times are a bar late, and its requests show prices from behind a bar's"
                    " close.";
        }
        hint += " Give each bar the time of its opening: take its own length off. The last bar of a day can be shorter"
                " than the others.";
        args += "\"hint\":";
        internal::canonical_json::append_json_string(args, hint);
        if (first) args += ",\"minutes_late\":" + late;
        args += ",\"session\":";
        internal::canonical_json::append_json_string(args, syminfo_.session);
        // The last bar of a day stands at its close then, outside the hours, and this line says why.
        chart_clock_.warned_outside_hours = true;
        auto& run = NativeExecutionConsumer::bound(*this);
        for (const char* earlier : {"bars_outside_named_hours", "bars_stamped_at_their_end"})
            run.withdraw_run_warning(-1, earlier);
        run.record_live_run_warning(-1, "bars_stamped_at_their_end", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::scheduler_prepare_security_sequence(
        PineScheduler::InputView bars) {
    security_input_tf_ = input_tf_;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) security_input_tf_ = aux_security_input_tf_;
#endif
    // Another run on this host can have left a file out.
    for (auto& feed : native_security_feeds_)
        if (feed.cut == internal::FileCut::left_out) feed.cut = internal::FileCut::none;
    validate_security_timeframes(security_input_tf_);
    capture_run_warnings(*this, syminfo_, supplied_symbol_facts(), input_tf_, security_input_tf_,
                         security_eval_states_, pine_security_states_, scheduler_.retains_stream(),
                         config_.calc_on_every_history_tick, static_cast<QtyType>(config_.default_qty_type),
                         [this](const std::string& timeframe) { return prices_on_file(timeframe); });
    warn_of_missing_account_rate();
    link_.look_at_price_step(bars.data(), bars.size());
    // An explicit request origin overrides the one set from the full feed.
    std::optional<int64_t> start;
    const double stated = get_syminfo_metadata("security_range_start_ms");
    if (stated >= -0x1p63 && stated < 0x1p63) start = std::llround(stated);
    if (!start && security_range_start_ms_ > 0) start = security_range_start_ms_;
    const bool chosen = start.has_value();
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
    // Beside the rows of this run a file can be left out. Then its requests have the chart bar, as without the file.
    if (std::any_of(native_security_feeds_.begin(), native_security_feeds_.end(),
                    [](const auto& feed) { return feed.cut == internal::FileCut::left_out; }))
        validate_security_timeframes(security_input_tf_);
    for (const auto& feed : native_security_feeds_)
        if (feed.dated_elsewhere) warn_of_dated_periods(feed);
    // The run says this code once. A price that can be wrong comes ahead of an opening that can.
    if (native_aggregates_input_bars() && chart_bars_.empty()) warn_of_open_days(script_tf_);
    for (const auto& state : security_eval_states_)
        warn_of_open_days(state.tf, pine_security_state(state.sec_id).lookahead_on);
    for (const auto& state : security_eval_states_)
        warn_of_open_end(state.tf, pine_security_state(state.sec_id).lookahead_on);
    warn_of_late_list(script_tf_);
    for (const auto& state : security_eval_states_) warn_of_late_list(state.tf);
    const auto row_period = calendar_period_for(input_tf_);
    if (row_period >= CalendarPeriod::WEEK && !bars.empty() && !symbol_calendar_.empty()
        && !symbol_calendar_.rows_ahead() && !syminfo_.timezone.empty() && !syminfo_.session.empty()) {
        // The chart has weeks, months or longer bars itself then, so this says it for the requests, too.
        try {
            auto& run = NativeExecutionConsumer::bound(*this);
            const auto &tz = syminfo_.timezone, &session = syminfo_.session;
            const Bar* const came = run.rows_as_they_came(bars.data());
            const auto finer = [&]() -> internal::FinerBars {
                const internal::TradingCalendarScope lists(nullptr, &symbol_calendar_, &syminfo_);
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
                if (aux_security_feed_enabled())
                    if (const auto rows = internal::finer_bars(aux_security_bars_.data(), aux_security_bars_.size(),
                                                               aux_security_input_tf_, tz, session);
                        rows.bars) return rows;
#endif
                const auto* const hours = native_calendar::kept_calendar(session, tz);
                const bool all_day = hours && hours->all_day();
                for (const auto& feed : native_security_feeds_) {
                    const auto& days = feed.bars;
                    if (internal::native_feed_period(feed.tf) != internal::daily_feed_period || days.empty()) continue;
                    return all_day
                        ? internal::days_beside_longer_rows(days, {came, bars.size(), row_period}, tz, session)
                        : internal::finer_bars(days.data(), days.size(), "1D", tz, session);
                }
                return {};
            }();
            const auto stamps = run.read_row_stamps().value_or(internal::RowStamps::plain);
            const bool at_openings = stamps == internal::RowStamps::plain && !run.rows_end_at_stamps()
                && (came != bars.data() || !run.rows_moved_to_openings());
            const auto first = first_date_ahead_of_list(symbol_calendar_, bars.data(), bars.size(), input_tf_, stamps,
                                                        at_openings ? came : nullptr, finer, syminfo_);
            if (first)
                run.record_live_run_warning(-1, "listed_days_begin_late", late_list_args(*first,
                    internal::session_trading_date(symbol_calendar_.front().second, tz, session)));
        } catch (...) {
            NativeExecutionConsumer::mark_run_warnings_unavailable(*this);
        }
    }
    if (native_aggregates_input_bars() && row_period < CalendarPeriod::WEEK && chart_bars_.empty()
        && calendar_period_for(script_tf_) >= CalendarPeriod::WEEK && !scheduler_.retains_stream()
        && syminfo_.session_holidays.empty() && symbol_calendar_.empty())
        warn_of_openings_without_rows(*this, syminfo_, bars, row_period != CalendarPeriod::NONE, script_tf_,
                                      or_by_profile());
    const auto asks_for_days = [](const auto& state) { return calendar_period_for(state.tf) != CalendarPeriod::NONE; };
    // A chart that is run from its own bars shows them as they are.
    if ((native_aggregates_input_bars() && calendar_period_for(script_tf_) != CalendarPeriod::NONE)
        || std::any_of(security_eval_states_.begin(), security_eval_states_.end(), asks_for_days))
        warn_of_unlisted_days();
    if (native_aggregates_input_bars()) warn_of_untold_days(script_tf_);
    for (const auto& state : security_eval_states_) {
        warn_of_untold_days(state.tf);
        warn_of_unnamed_days_off(state.tf);
    }
    warn_of_dates_without_bar();
    const bool told_days_off = !syminfo_.session_holidays.empty() && symbol_calendar_.empty();
    const bool makes_requests = runtime_contexts().history_enabled();
    if (row_period == CalendarPeriod::NONE && told_days_off
        && (makes_requests
            || std::any_of(security_eval_states_.begin(), security_eval_states_.end(), asks_for_days)))
        warn_of_whole_days_off(*this, syminfo_, bars, tf_to_seconds(input_tf_));
    if (row_period == CalendarPeriod::DAY && tf_multiplier(input_tf_) == 1 && told_days_off) {
        const auto looks_into = [&](CalendarPeriod unit) {
            return makes_requests || std::any_of(security_eval_states_.begin(), security_eval_states_.end(),
                [&](const auto& state) {
                    return calendar_period_for(state.tf) == unit && pine_security_state(state.sec_id).lookahead_on;
                });
        };
        warn_of_rows_on_days_off(*this, syminfo_, bars, row_stamps(), looks_into(CalendarPeriod::WEEK),
                                 looks_into(CalendarPeriod::MONTH));
    }
    if (!bars.empty() && internal::tf_is_shorter_than_day(input_tf_)) {
        warn_of_regular_bars_alone();
        const auto shorter = finest_rows(bars.data(), static_cast<int>(bars.size()));
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const internal::TradingCalendarScope lists(nullptr, &symbol_calendar_, &syminfo_);
        const auto open_question = [&](const NativeSecurityFeed& feed) {
            const auto unit = calendar_period_for(feed.tf);
            return unit != CalendarPeriod::NONE
                && internal::row_stamps(feed.bars.data(), feed.bars.size(), unit, tz, session)
                    == internal::RowStamps::own_close
                && internal::told_by_shorter_rows(feed.bars, unit, shorter, tz, session) == internal::RowStamps::plain;
        };
        const auto feed = std::find_if(native_security_feeds_.begin(), native_security_feeds_.end(), open_question);
        if (feed != native_security_feeds_.end())
            warn_of_stamps(*this, "exchange_bars_stamped_at_a_close", closes_untold, session, feed->tf);
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        // The run takes the stamp of such a bar for its opening.
        const auto finer = internal::finer_bars(aux_security_bars_.data(), aux_security_bars_.size(),
                                                aux_security_input_tf_, tz, session);
        if (internal::prices_end_at_stamps(bars.data(), bars.size(), shorter.ms, finer).value_or(false))
            warn_of_ended_bars(nullptr);
#endif
    }
    // The same of the exchange's weeks and months beside rows of days, weeks or months (open_native_feeds).
    if (!bars.empty() && !native_security_feeds_.empty() && row_period != CalendarPeriod::NONE) {
        using Stamps = internal::RowStamps;
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const internal::TradingCalendarScope lists(nullptr, &symbol_calendar_, &syminfo_);
        const auto rows = rows_at_openings();
        const auto finer = finest_rows(rows.data(), static_cast<int>(rows.size()));
        // Beside rows that end at their stamps a file that looks alike does so, too.
        const bool rows_end = NativeExecutionConsumer::bound(*this).rows_end_at_stamps();
        const auto open_question = [&](const NativeSecurityFeed& feed) {
            const auto unit = calendar_period_for(feed.tf);
            bool surely = true;  // and nothing says otherwise where the rows aren't asked
            return (unit >= CalendarPeriod::WEEK && unit != row_period && tf_multiplier(feed.tf) == 1
                && !(rows_end && feed.ends_at_stamps)
                && internal::row_stamps(feed.bars.data(), feed.bars.size(), unit, tz, session, finer)
                    == Stamps::own_close
                && internal::told_by_rows(feed.bars, unit, {rows.data(), rows.size(), row_period}, finer, tz,
                                          session, &surely) == Stamps::plain) || !surely;
        };
        const auto feed = std::find_if(native_security_feeds_.begin(), native_security_feeds_.end(), open_question);
        if (feed != native_security_feeds_.end())
            warn_of_stamps(*this, "exchange_bars_stamped_at_a_close",
                           feed->ends_at_stamps ? openings_untold : closes_untold, session, feed->tf);
    }
    for (const auto& state : security_eval_states_) {
        const auto& pine = pine_security_state(state.sec_id);
        warn_of_chart_dated_by_last_days(state.tf);
        if (pine.lower_tf_array_requested) continue;
        warn_of_days_cut_elsewhere(state.tf);
        warn_of_bars_inside_days(state.tf, pine.lookahead_on);
        if (pine.lookahead_on) warn_of_chart_stamps_ahead(state.tf);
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
        // The chart's own days can name the date of a week's or a month's first row, such as a Saturday.
        const detail::RequestedDayPartitionScope chart_days(
            NativeExecutionConsumer::bound(*this).pump_ambient(), chart_day_partition_,
            calendar_period_for(timeframe) >= CalendarPeriod::WEEK && chart_dates_requests(trading_days, row));
        try {
            set_request_data_start(std::min(
                security_data_start_ms_, requested_open_ms(timeframe, start.value_or(row), nullptr, true)));
            // A range has every row since its start, also where the first one comes days later. But it leaves out a
            // chart bar that the start cuts, and then it begins with its first row, as a file does.
            pf_selected_window_config_v1 window{};
            if (NativeExecutionConsumer::selected_window_admitted(*this, &window)
                && requested_open_ms(timeframe, window.start_ms, nullptr, true) >= window.start_ms)
                security_data_start_ms_ = std::min(security_data_start_ms_, window.start_ms);
        } catch (const std::system_error& error) {
            if (error.code() != std::errc::value_too_large) throw;
        }
    }
    begin_data_with_their_date_on_file();
    const detail::RequestTimes times(*this, true);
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
    for (auto& state : security_eval_states_) {
        install_trading_periods(state.aggregator, state.tf);
        if (!pine_security_state(state.sec_id).lookahead_on) install_late_ends(state.aggregator, state.tf);
    }
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // The data can end ahead of the first bar of a chart that the run joins. Then no chart bar reads the feed.
    if (aux_security_feed_enabled() && (count || !cuts_requests_by_chart_bars())) {
        const auto first = prepare_aux_security_feed_ranges(rows, count, script_tf_);
        // The chart's first day can be stamped ahead of the UTC date on which the data begin, as midnight in Tokyo is.
        if (first && !chosen) security_data_start_ms_ = std::min(security_data_start_ms_, *first);
    }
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
    // The kernel's own requests take the rows with the stamps that these came with.
    if (rows_at_openings().data() != inputs.data()) return false;
    // Nor does the kernel carry on a feed that ends before the chart (open_native_feeds), show a bar by its
    // stamp (shown_by_stamp), end one with trading on a day off (install_late_ends), or give out one in whose time
    // the run has no row.
    if (shows_by_stamps()) return false;
    for (const auto& feed : native_security_feeds_)
        if (!feed.behind.empty() || feed.late_ends || has_bars_without_rows(feed)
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
        // Nor do they leave a day out of a week or a month that is still to come. And a day on file can open in front of
        // days off, on the last evening of the week before its own. They count it for that one, as its stamp has it.
        const auto* const days = calendar_period_for(state.tf) < CalendarPeriod::WEEK || official_bars(state.tf)
            ? nullptr : official_bars("D");
        const bool told = !syminfo_.session_holidays.empty() || !syminfo_.session_corrections.empty();
        if (days && (told || holds_later_day(state.tf, *days))) return false;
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
        Bar row{};
        row.timestamp = ms;
        moved = name_dates_behind_days_off({&row, 1}, *openings) || moved;
        internal::TradingCalendarScope::note_early_opening(ms, dated_symbol(openings), *openings);
        moved = moved || openings->holidays.size() + openings->weekends.size() != known;
    }
    // Only an actual input can extend the default week, or open a day elsewhere than the hours do.
    if (session_flag_calendar_) {
        const auto& calendar = *session_flag_calendar_;
        const bool daily = internal::native_feed_period(input_tf_) == internal::daily_feed_period;
        if (daily || calendar.dated() || (!calendar.declared_days() && !calendar.all_day())) {
            const auto trading_days = scoped_trading_days(true);
            NativeDayPartitionScope nominal(nullptr);
            auto* run = detail::timeframe_change_state(*this);
            const auto &tz = syminfo_.timezone, &session = syminfo_.session;
            multi_day_detail::HeldDay day;
            // The requests have a row of a day at its opening. Its stamp can lie on the date in front of its own, as
            // midnight by UTC does in New York, and shows no trading there.
            if (run && run->live_reader.read(opening_of_row(ms), daily, calendar, tz, session, day)
                && run->live_days.add(calendar, day, daily, tz, session)) {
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
        const Bar& input, std::int64_t chart_open_ms, bool begins_chart_bar,
        std::optional<std::int64_t> next_input_ms, std::optional<std::int64_t> next_opening_ms,
        bool calling_bar_complete) {
    // The requests read a live bar before the script does: note first which day it opens.
    // Do so even if only the chart's time() will read the date.
    if (scheduler_.retains_stream()) {
        const auto* const forming = scheduler_.forming_row();  // by trades, dated by its opening
        const auto opens = forming ? forming->timestamp : input.timestamp;
        note_live_close(opens);
        (void)note_live_date(input.timestamp);
        hear_of_untold_day(opens);
        hear_of_unnamed_day(opens);
    }
    // A chart bar of a day or longer that came in is read from the opening of its trading on, and so is the next one.
    Bar bar = input;
    bar.timestamp = opening_of_row(input.timestamp);
    if (bar.timestamp != input.timestamp) chart_clock_.moved_row = {bar.timestamp, input.timestamp};
    chart_open_ms = opening_of_row(chart_open_ms);
    if (next_input_ms) next_input_ms = opening_of_row(*next_input_ms);
    const detail::RequestTimes times(*this, true);
    // A live bar knows only the period so far, also of one that the warmup read to its end.
    if (historical_security_lookahead_projection_active_ && scheduler_.retains_stream() && !stream_warmup_mode_) {
        // But the rows of the warmup can have ended a bar that the script has seen as still running there, or not at
        // all, such as the last one ahead of a close or a break. It is whole before this row opens the next one, like
        // a bar whose rows came live.
        const auto trading_days = scoped_trading_days();
        for (auto& state : security_eval_states_) {
            const auto& pine = pine_security_state(state.sec_id);
            const auto& rows = state.aggregator;
            if (pine.historical_projections.empty() || !rows.merged_bars() || rows.has_pending_bucket()) continue;
            const detail::RequestedDayPartitionScope chart_days(
                NativeExecutionConsumer::bound(*this).pump_ambient(), days_of_rows(state.tf),
                chart_dates_requests(trading_days, bar.timestamp));
            if (!pine.last_request_delivery.actual_complete || !same_requested_bucket(state, rows.current()))
                finish_pending_request_bar(state, true);
        }
        clear_historical_security_lookahead_projections();
    }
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
        const auto next_ms = next_row_for(state, bar.timestamp, next_input_ms, next_opening_ms);
        auto& request = request_inputs(state);
        if (request.stepped && bar.timestamp < request.settled_until()) {
            if (!std::exchange(looked, true)) {
                const auto trading_days = scoped_trading_days();
                const detail::RequestedDayPartitionScope chart_days(
                    NativeExecutionConsumer::bound(*this).pump_ambient(), days_of_rows(state.tf),
                    chart_dates_requests(trading_days, bar.timestamp));
                rests_on(internal::TradingCalendarScope::mark(symbol_calendar_));
            }
            if (request.stepped
                && feed_settled_input(state, request, bar, calling_bar_complete, next_ms)) continue;
        }
        feed_request_row(state, bar, calling_bar_complete, next_ms);
        looked = false;
        if (!request.stepped) continue;
        rests_on(request.periods.mark);
        request.stepped = true;
    }
}

void source::PineStrategyHost::scheduler_feed_chart_security(int chart_index, bool last_row_missing, bool no_row) {
    const detail::RequestTimes times(*this, true);
    // Only a chart bar that the run joins from finer rows can lack one, and only one that was handed in all of them.
    // The run is asked only then: the question ends a row of quiet bars, and nearly every chart bar has its rows.
    no_row = no_row && !chart_bars_.empty();
    if (last_row_missing || no_row) {
        const bool joined = !scheduler_uses_aux_security_feed() && NativeExecutionConsumer::bound(*this).joins_input();
        last_row_missing = last_row_missing && joined;
        no_row = no_row && joined;
    }
    // A requested bar can be over by the chart bar's end without the input that
    // would have ended it, with lookahead the one at the chart bar's opening.
    const auto ended = [&](const SecurityEvalState& state) {
        if (request_inputs(state).by_chart_bars) return false;
        const auto& pine = pine_security_state(state.sec_id);
        // One of the chart's own length is the chart bar itself, in a live run and its history as in a finished run.
        if (!pine.lookahead_on && scheduler_.retains_stream() && is_chart_timeframe(state.tf)
            && state.aggregator.has_pending_partial() && detail::on_whole_bar(*this)) return true;
        const bool finer = pine.calling_close_completes_partial || pine.calling_open_latches_first;
        if (!finer && !last_row_missing) return false;
        const auto chart_open = chart_bar_at_opening()->timestamp;
        return (finer && request_bar_ended(state.aggregator, state.tf, chart_open))
            || (last_row_missing && request_ends_without_row(state, chart_open));
    };
    if (!scheduler_uses_aux_security_feed() && !no_row
        && std::none_of(security_eval_states_.begin(), security_eval_states_.end(),
            [&](const SecurityEvalState& state) {
                return request_inputs(state).by_chart_bars
                    || pine_security_state(state.sec_id).lower_tf_use_input || ended(state);
            })) return;
    publish_native_intrabar_requests(*chart_bar_at_opening());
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
}

void source::PineStrategyHost::scheduler_release_held_requests(bool body_has_run) {
    const detail::RequestTimes times(*this, true);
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

// The first row behind the date of `row`.
const Bar* behind_date(const Bar* row, const Bar* end, std::int64_t date, const std::string& tz) {
    return std::lower_bound(row + 1, end, wall_minute_ms((date + 1) * 1440, tz),
                            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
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

void source::PineStrategyHost::warn_of_late_list(const std::string& timeframe) const noexcept {
    try {
        const auto unit = calendar_period_for(timeframe), of_rows = calendar_period_for(input_tf_);
        const auto rows = scheduler_.retained_input();
        if (foreign_context_ || !symbol_calendar_.rows_ahead() || rows.empty() || unit == CalendarPeriod::NONE
            || (unit == CalendarPeriod::DAY && tf_multiplier(timeframe) == 1)) return;
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope by_hours(nullptr);
        const auto stamp = rows.front().timestamp;
        const auto bar = of_rows == CalendarPeriod::NONE
            ? internal::session_period_key(stamp, tz, session, CalendarPeriod::DAY)
            : internal::TradingPeriod::row_date(stamp, of_rows, tz, session, row_stamps());
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "listed_days_begin_late",
            late_list_args(bar, internal::session_trading_date(symbol_calendar_.front().second, tz, session)));
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_ended_list(std::optional<std::int64_t> live) const noexcept {
    try {
        const auto rows = scheduler_.retained_input();
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        if (foreign_context_ || symbol_calendar_.empty() || rows.empty() || tz.empty() || session.empty()) return;
        auto& run = NativeExecutionConsumer::bound(*this);
        const auto stamp = live.value_or(rows.back().timestamp), closes = symbol_calendar_.back().second;
        if (stamp < closes || run.has_run_warning(-1, "listed_days_end_early")) return;
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope by_hours(nullptr);
        const auto unit = calendar_period_for(input_tf_);
        // By trades a day comes with its opening, as a shorter row does.
        const auto newest = unit == CalendarPeriod::NONE || (live && scheduler_.forming_row())
            ? internal::session_period_key(stamp, tz, session, CalendarPeriod::DAY)
            : internal::TradingPeriod::row_date(stamp, unit, tz, session, row_stamps());
        const auto last = internal::session_trading_date(closes, tz, session);
        if (newest <= last) return;  // a print behind the last close
        const auto bar = date_text(newest), day = date_text(last);
        run.record_live_run_warning(-1, "listed_days_end_early", "{\"hint\":\"The list of trading days ends on " + day
            + ", and the data go on to " + bar + ". From there on the run goes by the usual hours: a day off counts as"
              " a trading day and a short day lasts to its usual close, so a day, a week, a month or another bar of"
              " several days can come out wrong. Hand in the list to the end of the data, and for a live run with the"
              " days that are still to come\",\"last_bar\":\"" + bar + "\",\"last_day\":\"" + day + "\"}");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_unlisted_days() const noexcept {
    try {
        const auto rows = scheduler_.retained_input();
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        if (foreign_context_ || symbol_calendar_.empty() || rows.empty() || tz.empty() || session.empty()) return;
        auto& run = NativeExecutionConsumer::bound(*this);
        std::pair<int, std::int64_t> found{};
        const auto look = [&](const internal::FinerBars& bars) {
            if (!found.first && bars.count) found = days_left_out(symbol_calendar_, bars, syminfo_);
        };
        const auto unit = calendar_period_for(input_tf_);
        if (unit == CalendarPeriod::NONE) {
            look(internal::finer_bars(rows.data(), rows.size(), input_tf_, tz, session));
        } else if (unit == CalendarPeriod::DAY && tf_multiplier(input_tf_) == 1) {
            // The stamps of the file tell it, and not the openings on which the run has laid its bars.
            const Bar* const came = run.rows_as_they_came(rows.data());
            if (!run.rows_end_at_stamps() && (came != rows.data() || !run.rows_moved_to_openings()))
                look({came, rows.size(), 0, run.read_row_stamps().value_or(internal::RowStamps::plain)});
        } else {
            for (const auto& feed : native_security_feeds_)
                if (internal::native_feed_period(feed.tf) == internal::daily_feed_period && !feed.bars.empty())
                    look(internal::finer_bars(feed.bars.data(), feed.bars.size(), "1D", tz, session));
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
            if (aux_security_feed_enabled())
                look(internal::finer_bars(aux_security_bars_.data(), aux_security_bars_.size(),
                                          aux_security_input_tf_, tz, session));
#endif
        }
        if (!found.first) return;
        const auto first = date_text(found.second);
        run.record_live_run_warning(-1, "bars_on_unlisted_day", "{\"days\":" + std::to_string(found.first)
            + ",\"first_day\":\"" + first + "\",\"hint\":\"The list of trading days leaves out " + first
            + ", but there are prices of that day. It counts as a day off then, so a day, a week, a month or another"
              " bar of several days can come out wrong, also with a price that is still to come. If the market was open"
              " that day, put it on the list. If the exchange counts these prices for its next trading day, as on many"
              " holidays, name each such date in session_corrections as a day off, such as "
            + first.substr(0, 4) + first.substr(5, 2) + first.substr(8)
            + "=DAYOFF. If the market was shut, take these rows out of the file.\"}");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

// Whether the night of this day stands apart from it, behind a break. By hours of several entries it can do so on some
// weekdays alone, as for a Monday that opens on Friday's evening.
static bool night_stands_apart(const internal::TradingDay& day, const native_calendar::SessionCalendar& hours,
                               const std::string& tz) {
    if (!hours.dated()) return native_calendar::has_split_night(hours);
    return day.parts.size() > 1 && internal::date_on_clock(day.opens, tz) < day.date;
}

// What hangs on a date that the hours name, on which nobody traded by day and of which nobody has told the run. Over
// history the later rows show that the market was closed. So a day, a week, a month and a bar of several days hold the
// right rows and end in time, but for three things:
//   Its evening has traded, on hours with a night apart from the day. These rows count for the date then, and not for
//   the next one that trades. So a day is wrong there, and a week or a month that ends with the date.
//   On other hours time() and time_close() of a week or a month that begins with the date count from it. Where each day
//   has such a night the run dates its days by its bars (two_leg_trading_day_stamps), and one entry without it is
//   enough for the hours to do so on all dates.
//   It lies right in front of the first row. A week, a month or a year that begins with it counts from it, mostly as
//   begun ahead of the data, and then no request shows it. One that is shown all the same lacks the date, which can
//   have traded. And several days are counted from it on.
// Behind the last row of a live run nothing shows a day off before the next trading day, so whatever is longer than a
// day can be wrong around each of them. The dates that its history lacks tell that the market has such days.
// On forex and cfd each date of the hours counts, with a row or without, as on TradingView (hours_stand_alone). So all
// this is right there, and nobody has to name a day. Only a first period that no request shows or that lacks a date is
// left to tell, and data from some days earlier bring it.
void source::PineStrategyHost::look_for_untold_days() const noexcept {
    try {
        const auto rows = scheduler_.retained_input();
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        if (rows.empty() || tz.empty() || session.empty() || !symbol_calendar_.empty()) return;
        const auto rows_unit = calendar_period_for(input_tf_);
        const bool daily = rows_unit == CalendarPeriod::DAY && tf_multiplier(input_tf_) == 1;
        if (rows_unit != CalendarPeriod::NONE && !daily) return;
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        auto& run = NativeExecutionConsumer::bound(*this);
        // Whatever asks for several days comes by here. A day off that was told can have a bar all the same.
        if (daily && (chart_clock_.asked_days & ChartClock::several_days))
            warn_of_days_off_with_bars(*this, syminfo_, run.rows_as_they_came(rows.data()), rows.size(),
                                       report_scratch_directory());
        // An older warning tells of such days where the hours count several of them.
        if (!hours || hours->all_day() || run.has_run_warning(-1, "weekday_without_bars_counted")) return;

        // What the script has asked for so far.
        const int asked = chart_clock_.asked_days;
        const bool each_counts = hours_stand_alone();
        const bool nights = !each_counts && native_calendar::has_split_night(*hours);
        const bool dated_by_bars = hours->every_schedule(
            [](const auto& entry) { return native_calendar::splits_overnight(entry); });
        const bool several = !each_counts && (asked & ChartClock::several_days);
        const bool by_clock = !each_counts && (asked & ChartClock::by_clock);
        std::vector<std::pair<CalendarPeriod, int>> periods;
        for (int count = 1; count <= 12; ++count) {
            if (asked & (ChartClock::one_week << (count - 1))) periods.emplace_back(CalendarPeriod::WEEK, count);
            if (chart_clock_.asked_months & (1 << (count - 1))) periods.emplace_back(CalendarPeriod::MONTH, count);
        }
        const bool live = !each_counts && scheduler_.retains_stream() && (several || !periods.empty());
        // Whether one of these weeks or months ends in front of `date` that holds the date `before`.
        const auto anew = [&](std::int64_t before, std::int64_t date) {
            return std::any_of(periods.begin(), periods.end(), [&](const auto& period) {
                return internal::joined_period(before, period.first, period.second).last < date;
            });
        };

        using internal::TradingDay;
        const auto lists = scoped_trading_days();
        const auto behind = [&](std::int64_t date) { return internal::trading_day_behind(date, tz, session); };
        // Where the rows show that nobody traded by day then: whether somebody did on the evening in front of it.
        const auto shut = [&](const TradingDay& before, const TradingDay& day, const std::optional<TradingDay>& next) {
            const auto shown = internal::shown_by_rows(before, day, next ? *next : TradingDay{}, tz, session);
            return shown.all_known && !shown.by_day.value_or(true) ? std::optional(!shown.traded.empty())
                                                                   : std::nullopt;
        };
        // The day that the text of the hours alone gives a date, with the ones beside it.
        const auto by_text = [&](std::int64_t date) {
            const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
            auto day = internal::trading_day_of(date, tz, session);
            return std::array{day ? internal::trading_day_before(date, tz, session) : std::nullopt, day,
                              day ? internal::trading_day_behind(date, tz, session) : std::nullopt};
        };
        const auto oldest = rows.front().timestamp, newest = rows.back().timestamp;
        const auto stamps = run.read_row_stamps(rows.data()).value_or(internal::RowStamps::plain);
        auto day = daily ? internal::trading_day_of_row(oldest, stamps, tz, session)
                         : internal::trading_day_at(oldest, tz, session);
        if (!daily && day && day->closes <= oldest) day = behind(day->date);
        if (!day) return;

        Untold found;
        const auto note = [&](std::int64_t date, int why) {
            if (why && !profile_tells_of(date)) found.dates[date] |= why;
        };
        const auto new_year = [](std::int64_t date) {
            const auto its = native_calendar::native_civil_date(date);
            return its.month == 1 && its.day == 1;
        };
        // In front of the first row, as far as a period begins there. With more dates than these the data simply begin.
        const auto look_ahead = [&](std::int64_t begins, bool of_weeks, int why) {
            constexpr std::size_t most_days_off = 3;
            std::vector<std::int64_t> dates;
            for (auto before = internal::trading_day_before(day->date, tz, session);
                 before && before->by == TradingDay::By::hours && before->date >= begins
                 && !profile_tells_of(before->date) && dates.size() <= most_days_off;
                 before = internal::trading_day_before(before->date, tz, session)) dates.push_back(before->date);
            if (dates.size() > most_days_off) return;
            // A period that is shown lacks nothing for want of New Year's Day, on which hardly any market trades. Most
            // files begin in the middle of a week without a day off. So one that isn't shown counts if that day lacks.
            if (why == Untold::lacking) dates.erase(std::remove_if(dates.begin(), dates.end(), new_year), dates.end());
            else if (of_weeks && std::none_of(dates.begin(), dates.end(), new_year)) return;
            for (const auto date : dates) note(date, why);
        };
        if (several) look_ahead(native_calendar::native_civil_days(
            native_calendar::native_civil_date(day->date).year, 1, 1), false, Untold::counted);
        for (const auto& [unit, count] : periods) {
            const bool weeks = unit == CalendarPeriod::WEEK, requested = asked & ChartClock::by_request;
            const auto begins = internal::joined_period(day->date, unit, count).first;
            const bool unseen = request_input_excluded(std::to_string(count) + (weeks ? 'W' : 'M'), oldest, nullptr,
                                                       false, false);
            if (by_clock || (unseen && requested))
                look_ahead(begins, weeks, unseen ? Untold::hidden : Untold::begun);
            if (!unseen && requested) look_ahead(begins, weeks, Untold::lacking);
        }

        if (daily) {
            for (std::size_t i = 1; live && i < rows.size(); ++i)
                if (rows[i].timestamp - rows[i - 1].timestamp > longest_day_ms)
                    for (const auto date : untold_between(rows[i - 1].timestamp, rows[i].timestamp, stamps, syminfo_))
                        note(date, Untold::to_come);
        } else if (live || nights || by_clock) {
            // The dates without trading by day since the last one with it.
            struct Closed {
                std::int64_t date;
                bool its_evening, apart;  // whether that has traded, and whether it stands apart from the day
            };
            std::vector<Closed> closed;
            auto traded = day->date;
            const auto trades_again = [&](std::int64_t next) {
                for (const auto& [date, its_evening, apart] : closed) {
                    const bool touched = apart && its_evening
                        && ((asked & (ChartClock::one_day | ChartClock::several_days)) || anew(date, next));
                    note(date, (live ? Untold::to_come : 0) | (touched ? Untold::evening : 0)
                             | (!dated_by_bars && by_clock && anew(traded, date) ? Untold::opening : 0));
                }
                closed.clear();
                traded = next;
            };
            // Where nobody has said anything the list itself passes over a date with nothing but an evening in front.
            const bool told = internal::TradingCalendarScope::run_lists_days(tz, session) || has_native_daily_feed();
            for (auto now = behind(day->date); now && now->opens <= newest;) {
                for (auto date = day->date + 1; !told && date < now->date; ++date)
                    if (const auto [before, usual, after] = by_text(date); before && usual)
                        if (const auto its = shut(*before, *usual, after))
                            closed.push_back({date, *its, night_stands_apart(*usual, *hours, tz)});
                auto next = behind(now->date);
                const auto its = now->by == TradingDay::By::hours ? shut(*day, *now, next) : std::nullopt;
                if (its) closed.push_back({now->date, *its, night_stands_apart(*now, *hours, tz)});
                else trades_again(now->date);
                day = std::move(now);
                now = std::move(next);
            }
        }
        found.tell(run, each_counts, or_by_profile());
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

// Bars of several days that came in as they are don't show on which dates nobody traded. The run counts the days of
// each year by the hours to know where such a bar ends (chart_bar_close_ms). A day off that nobody has named counts
// there, too, and shifts that count for all bars behind it, up to the end of its year. So many of these end a day too
// early for the requests. No row tells it, so the run asks for the days off whether or not there are any. With all of
// them named each end is right. On forex and cfd each date of the hours counts (hours_stand_alone), so there only a
// file whose bars pass over one has days off. Round the clock there is none.
void source::PineStrategyHost::warn_of_unnamed_days_off(const std::string& timeframe) const noexcept {
    try {
        const auto rows = scheduler_.retained_input();
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        if (foreign_context_ || rows.empty() || tz.empty() || session.empty() || !symbol_calendar_.empty()
            || calendar_period_for(input_tf_) != CalendarPeriod::DAY || tf_multiplier(input_tf_) == 1
            || calendar_period_for(timeframe) == CalendarPeriod::NONE
            || internal::same_timeframe(timeframe, input_tf_)) return;
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        auto& run = NativeExecutionConsumer::bound(*this);
        if (!hours || hours->all_day() || run.has_run_warning(-1, "days_off_not_named")
            || run.has_run_warning(-1, "weekday_without_bars_counted")) return;  // which names such a day
        const bool by_profile = !is_na(get_syminfo_metadata("days_off_until"));
        const auto stamps = run.read_row_stamps(rows.data()).value_or(internal::RowStamps::plain);
        if (by_profile) {
            const auto told = [&](const Bar& row) {
                const auto day = internal::trading_day_of_row(row.timestamp, stamps, tz, session);
                return day && profile_tells_of(day->date);
            };
            if (told(rows.front()) && told(rows.back())) return;
        } else if (!told_days_off().empty() || get_syminfo_metadata("no_days_off") > 0) {
            return;  // the second one is the user's word that there are none
        }
        if (hours_stand_alone() && !pass_over_a_date(rows, stamps, tf_multiplier(input_tf_), syminfo_)) return;
        std::string args = std::string("{\"hint\":\"")
            + (by_profile ? "The days off of the market profile don't reach all dates of this chart, and its bars don't"
                            " show the others."
                          : "Nobody has named this market's days off, and the bars of this chart don't show them.")
            + " Each one that isn't named shifts the count of days up to the end of its year, so a requested day, week"
              " or month can come a bar late or too early. Name all days off in session_holidays, "
            + (scheduler_.retains_stream() ? "those of the past and those to come, " : "")
            + "also those of the same year ahead of your first bar, such as 1 January" + or_by_profile()
            + "\",\"timeframe\":";
        internal::canonical_json::append_json_string(args, input_tf_);
        run.record_live_run_warning(-1, "days_off_not_named", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

// Many markets whose day opens on the evening before trade on holidays, too, and the exchange counts these bars for its
// next trading day. No bar shows it, so without a word the run has a day of its own there. Most of these sessions end
// well ahead of the close, and some with the usual hours. A trading day that closed early looks the same. So the run
// names the first date that stops as such a day does (least_early_close_ms), and asks for all holidays and all early
// closes.
//
// A date without any row makes no day too many. It only shows that a list of days off doesn't reach so far, if this
// names none in its year. On forex and cfd TradingView has a day for each date. And the exchange's own days on file
// show themselves which ones it has, so beside them the look begins behind their last bar.
void source::PineStrategyHost::look_for_holidays_with_bars() const noexcept {
    try {
        const auto rows = scheduler_.retained_input();
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        if (rows.empty() || tz.empty() || session.empty() || calendar_period_for(input_tf_) != CalendarPeriod::NONE
            || !symbol_calendar_.empty() || hours_stand_alone()) return;
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        // Behind a break the day itself shows whether the market was open (look_for_untold_days). By hours of several
        // entries each date is asked for that, and whether it opens on the evening before at all.
        if (!hours || hours->all_day() || native_calendar::each_within_one_date(*hours)
            || (!hours->dated() && native_calendar::has_split_night(*hours))) return;
        const auto goes_on_over_midnight = [&](const internal::TradingDay& day) {
            return !hours->dated() || (day.parts.size() == 1 && internal::date_on_clock(day.opens, tz) < day.date);
        };
        const Bar* row = rows.begin();
        for (const auto& feed : native_security_feeds_)
            if (internal::native_feed_period(feed.tf) == internal::daily_feed_period && !feed.bars.empty())
                row = std::upper_bound(row, rows.end(), feed.bars.back().timestamp + longest_day_ms,
                                       [](std::int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
        if (row == rows.end()) return;
        const auto year = [](std::int64_t date) { return native_calendar::native_civil_date(date).year; };
        std::vector<std::int64_t> years_named;
        for (const std::int32_t date : told_days_off()) years_named.push_back(date / 10'000);
        const std::int64_t length = std::int64_t{tf_to_seconds(input_tf_)} * 1000;
        const internal::TradingCalendarScope named(nullptr, nullptr, &syminfo_);
        const NativeDayPartitionScope by_hours(nullptr);

        std::vector<std::int64_t> found;
        std::size_t dates = 0;
        auto day = internal::trading_day_at(row->timestamp, tz, session);
        if (day && day->closes <= row->timestamp) day = internal::trading_day_behind(day->date, tz, session);
        // The date of the newest row can still go on.
        for (; day && day->closes <= rows.back().timestamp;
             day = internal::trading_day_behind(day->date, tz, session)) {
            ++dates;
            row = std::lower_bound(row, rows.end(), day->closes,
                                   [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
            if (day->by != internal::TradingDay::By::hours || !goes_on_over_midnight(*day)) continue;
            const bool traded = row != rows.begin() && row[-1].timestamp >= day->opens;
            const bool looks_like_one = traded
                ? day->closes - (row[-1].timestamp + length) >= NativeExecutionConsumer::least_early_close_ms
                : !years_named.empty() && std::find(years_named.begin(), years_named.end(), year(day->date))
                      == years_named.end();
            if (looks_like_one && !profile_tells_of(day->date)) found.push_back(day->date);
        }
        // Where many days stop early for want of trades, none of them shows anything.
        if (found.empty() || 2 * found.size() > dates || 10 * found.size() > dates + 30) return;
        const auto first = date_text(found.front());
        // Days off that were told, a profile's or one's own, haven't been enough. One's own replace a profile's.
        const std::string cure = years_named.empty()
            ? " If there is a market profile with the days off of your market (--market-profile), take it. Else name"
            : " Name";
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "holidays_counted_as_days",
            "{\"days\":" + std::to_string(found.size()) + ",\"first_day\":\"" + first + "\",\"hint\":\"This run can"
            " have more days than the exchange, and every average over days counts them. Many markets that open on the"
            " evening before also trade on holidays; the exchange counts those bars for its next trading day. The first"
            " date that looks like a holiday is " + first + "; a trading day that closed early looks the same." + cure
            + " every holiday of the exchange up to your last bar in session_holidays, also those that traded and those"
              " of the same year ahead of your first bar, such as 1 January, and each early close with its hours in"
              " session_corrections, such as 20241129=1700-1215. If the run asks about one of these holidays once more"
              " (whole_session_on_day_off), leave it on the list\"}");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

// The run keeps no live row, so it looks behind each one for the dates since the row before it. A history that lacks
// such a date has said so already.
void source::PineStrategyHost::hear_of_untold_day(std::int64_t ms) const noexcept {
    const auto rows = scheduler_.retained_input();
    if (foreign_context_ || rows.empty() || ms <= rows.back().timestamp) return;
    if (chart_clock_.asked_days || chart_clock_.asked_months) warn_of_ended_list(ms);
    try {
        auto* const state = detail::timeframe_change_state(*this);
        if (!state) return;
        const auto before = std::max(state->newest_row, rows.back().timestamp);
        state->newest_row = std::max(before, ms);
        const int longer = chart_clock_.asked_days & ~(ChartClock::one_day | ChartClock::by_clock
                                                       | ChartClock::by_request);
        auto& run = NativeExecutionConsumer::bound(*this);
        if (ms - before <= longest_day_ms || !(longer || chart_clock_.asked_months) || !symbol_calendar_.empty()
            || hours_stand_alone() || run.has_run_warning(-1, "untold_days_without_bars")
            || run.has_run_warning(-1, "weekday_without_bars_counted")) return;
        const auto unit = calendar_period_for(input_tf_);
        const auto* const hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
        if (!hours || hours->all_day()
            || (unit != CalendarPeriod::NONE && (unit != CalendarPeriod::DAY || tf_multiplier(input_tf_) != 1))) return;
        // By trades a day comes with its opening, as a shorter row does.
        const auto stamps = unit == CalendarPeriod::DAY && !scheduler_.forming_row()
            ? std::optional(run.read_row_stamps(rows.data()).value_or(internal::RowStamps::plain)) : std::nullopt;
        Untold passed;
        for (const auto date : untold_between(before, ms, stamps, syminfo_))
            if (!profile_tells_of(date)) passed.dates[date] = Untold::to_come;
        passed.tell(run, false, or_by_profile());
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

// Over history the rows show such a date before anything counts by it. A live run learns of it with its first row, and a
// week, a month or a bar of several days can have ended with the Friday in front of it by then.
void source::PineStrategyHost::hear_of_unnamed_day(std::int64_t ms) const noexcept {
    const auto rows = scheduler_.retained_input();
    if (foreign_context_ || !(chart_clock_.asked_days || chart_clock_.asked_months) || rows.empty()
        || ms <= rows.back().timestamp) return;
    try {
        namespace nc = native_calendar;
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const nc::CalendarUse hours_of_run(chart_clock_.symbol, session, tz);  // all live rows share one lookup
        const auto* const hours = nc::kept_calendar(session, tz);
        if (!hours || !session_flag_calendar_) return;
        auto& memo = nc::window_calendar_memo(*hours);
        // By trades a day comes with its opening, as a shorter row does.
        const bool of_days = calendar_period_for(input_tf_) == CalendarPeriod::DAY && !scheduler_.forming_row();
        if (!of_days && nc::in_session(*hours, ms, memo)) return;
        auto& run = NativeExecutionConsumer::bound(*this);
        if (run.has_run_warning(-1, "bars_on_unnamed_day")) return;
        // The date that the row had if every date had these hours. One of a day can be stamped ahead of its opening, as
        // at a midnight, or at its own close.
        const bool at_close = of_days && run.read_row_stamps(rows.data()) == internal::RowStamps::own_close;
        const auto any_day = nc::hours_on_any_day(*hours, memo);
        auto day = nc::session_day_at(any_day.calendar, at_close ? ms - 1 : ms, any_day.memo);
        const bool inside = day && day->in_session_at(ms);
        if (of_days && !at_close && !inside && day)
            day = nc::session_day_at(any_day.calendar, day->next_origin_ms, any_day.memo);
        if (!day || !(of_days || inside) || internal::named_by_hours(day->ordinal, tz, session)) return;
        const auto civil = nc::native_civil_date(day->ordinal);
        const auto date = static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
        const auto& off = told_days_off();
        if (std::find(off.begin(), off.end(), date) != off.end()) return;
        const internal::TradingCalendarScope told(nullptr, &symbol_calendar_, &syminfo_);
        const NativeDayPartitionScope by_hours(nullptr);
        if (internal::trading_day_of(day->ordinal, tz, session)) return;  // with hours of its own, or on the list
        chart_clock_.unnamed_day = date;
        warn_of_unnamed_day(true);
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

// The profile says up to which day its list is whole. It tells nothing of the years ahead of the first one in it.
bool source::PineStrategyHost::profile_tells_of(std::int64_t date) const {
    const double until = get_syminfo_metadata("days_off_until");
    const auto day = native_calendar::native_civil_date(date);
    if (!(until < 1e8) || static_cast<double>(day.year * 10'000 + day.month * 100 + day.day) > until) return false;
    const auto& named = told_days_off();
    return named.empty() || day.year >= *std::min_element(named.begin(), named.end()) / 10'000;
}

void source::PineStrategyHost::warn_of_dates_without_bar() const noexcept {
    const auto& found = without_bar_;
    if (found.untold.empty()) return;
    try {
        const auto text = [](std::int32_t date) {
            return date_text(native_calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100));
        };
        // One of two dates can be meant: the one without a bar, or that of the bar in front of it.
        auto dates = found.untold;
        std::string first, all;
        std::size_t days = 0;
        constexpr std::size_t shown = 5;
        for (const auto date : found.untold) {
            const auto either = found.in_front.find(date);
            const bool two = either != found.in_front.end();
            if (two) dates.push_back(either->second);
            if (days++ < shown)
                first += (first.empty() ? "" : ", ") + (two ? text(either->second) + " or " : "") + text(date);
        }
        std::sort(dates.begin(), dates.end());
        // Every date, as a file with the facts of the symbol takes it.
        for (const auto date : dates) all += (all.empty() ? "" : ",") + std::to_string(date);
        const auto more = days > shown ? " and " + std::to_string(days - shown) + " more dates" : std::string{};
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "days_missing_in_daily_file",
            "{\"dates\":\"" + first + "\",\"days\":" + std::to_string(days)
                + ",\"hint\":\"your daily file has one bar too few for each of these: " + first + more
                + ", although the market traded, and nothing shows for certain whether it had a day off there: the run"
                  " counts every such date as a trading day, and a requested day, week or month can end too early."
                  " If one of them was a day off, name all days off in session_holidays, that one with them and also"
                  " those of the same year ahead of your first bar, such as 1 January: beside a named one every other"
                  " weekday counts as a trading day\",\"dates_in_doubt\":["
                + all + "]}");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_regular_bars_alone() const noexcept {
    try {
        if (syminfo_.session_kind != "extended") return;
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto clocks = [](const std::string& hours) { return hours.substr(0, hours.find(':')); };
        // The regular hours of a share in New York are known, also where the session holds its whole day.
        const bool share = share_in_new_york(syminfo_)
            || (tz == "America/New_York" && clocks(session) == internal::usual_extended_hours);
        const auto regular = share ? std::string("0930-1600") : syminfo_.regular_hours;
        if (tz.empty() || regular.empty() || (!share && clocks(regular) == clocks(session))) return;
        // A print at the close shows no late trading.
        const auto beside = [&](std::int64_t ms) {
            return !passes_session_filter(regular, tz, ms) && !passes_session_filter(regular, tz, ms - 1);
        };
        const auto rows = scheduler_.retained_input();
        int days = 0;
        for (const auto* row = rows.begin(); row != rows.end(); ++days) {
            const auto* const next = behind_date(row, rows.end(), session_close_date(row->timestamp + 1, tz), tz);
            if (beside(row->timestamp) || beside(next[-1].timestamp)) return;
            row = next;
        }
        // On fewer days the chart of a thin share can be without one.
        if (days < 20) return;
        std::string args = "{\"days\":" + std::to_string(days)
            + ",\"hint\":\"session_kind says extended, but no bar of the chart opens outside the regular hours. If the"
              " file holds the regular hours alone, set session_kind to regular, give session these hours and each"
              " short day in session_corrections its regular ones, such as 20251128=0930-1300, or take a market profile"
              " that is for the regular hours alone (--market-profile). If its early and late bars are missing, add"
              " them. As it is, session.islastbar waits for late bars that never come, and every day begins and ends"
              " with the hours in session\",\"regular_hours\":";
        internal::canonical_json::append_json_string(args, regular);
        args += ",\"session\":";
        internal::canonical_json::append_json_string(args, session);
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "no_bars_outside_regular_hours", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_stamps_on_another_date() const noexcept {
    try {
        const auto unit = calendar_period_for(input_tf_);
        const auto rows = scheduler_.retained_input();
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        if (unit == CalendarPeriod::NONE || native_aggregates_input_bars() || rows.empty() || tz.empty()
            || session.empty()) return;
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        if (!hours || hours->all_day()) return;
        const bool dated = hours->dated();
        const int ahead = internal::session_trading_date_shift_days(session);
        const internal::TradingCalendarScope lists(nullptr, &symbol_calendar_, &syminfo_);
        const NativeDayPartitionScope by_hours(nullptr);
        const auto stamps = row_stamps();
        const auto by_clock = [&](std::int64_t ms) { return session_close_date(ms + 1, tz); };
        const auto opening = [&](std::int64_t stamp) {
            return internal::dated_opening(stamp, unit, tz, session, trading_dates(), stamps, true);
        };
        std::size_t alike = 0, apart = 0;
        std::int64_t first = 0;
        for (const auto& row : rows) {
            const auto stamp = row.timestamp, shown = by_clock(stamp);
            const auto date = internal::TradingPeriod::row_date(stamp, unit, tz, session, stamps);
            // A night opens the date behind it. By the hours alone that of a Monday can lie on Friday's evening, and
            // the file has it on Sunday's: both are openings.
            if ((!dated && shown == date - ahead) || shown == by_clock(opening(stamp))) {
                if (2 * ++alike >= rows.size()) return;
            } else {
                if (!apart) first = date;
                if (2 * ++apart > rows.size()) break;
            }
        }
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "bars_stamped_on_another_date",
            "{\"first_day\":\"" + date_text(first)
            + "\",\"hint\":\"by the exchange's clock the chart's bars are stamped on another date than the one on which"
              " they open, so the weekday, the date, the hour and time in the script are not those of the opening."
              " Stamp each bar at its opening\"}");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_dated_periods(const NativeSecurityFeed& feed) const noexcept {
    try {
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const internal::TradingCalendarScope known(nullptr, &symbol_calendar_, &syminfo_);
        const NativeDayPartitionScope by_hours(nullptr);
        const auto& its = *feed.dated_elsewhere;
        const auto day = internal::trading_day_of_row(its.came, internal::RowStamps::plain, tz, session);
        if (!day) return;
        const std::string unit = calendar_period_for(feed.tf) == CalendarPeriod::WEEK ? "week" : "month";
        const bool dated = internal::TradingPeriod::only_a_date(its.came, tz);  // else outside the hours
        std::string args = "{\"bar\":\"" + date_text(internal::date_of_stamp(its.came, tz)) + "\",\"hint\":\"The " + unit
            + "ly bars " + (dated ? "carry a date and no time" : "are stamped outside the trading hours") + ", and "
            + (its.told ? "by the prices of the shorter bars most of them hold another " + unit
                    + " than the one that begins at their date."
                        : "most of these dates aren't the first day of a " + unit + ". The prices of the shorter bars"
                          " don't tell which " + unit + " each one holds.")
            + " The run reads each date as the first day of its " + unit + " all the same, so a request shows the bars"
              " about a " + unit + " late, or too early. Date each " + unit + " by its first day.\"";
        args += ",\"opens\":\"" + internal::time_text(day->opens, tz) + "\",\"timeframe\":";
        internal::canonical_json::append_json_string(args, feed.tf);
        args += ",\"trading_day\":\"" + date_text(day->date) + "\"}";
        // The run keeps one word of a kind for each request, and a second file has its own at the first one that asks
        // for its bars.
        auto& run = NativeExecutionConsumer::bound(*this);
        const std::string code = "bars_carry_dates_alone";
        const auto asks = [&](const auto& state) {
            return internal::native_feed_period(state.tf) == internal::native_feed_period(feed.tf);
        };
        const auto request = std::find_if(security_eval_states_.begin(), security_eval_states_.end(), asks);
        const bool second = run.has_run_warning(-1, code) && request != security_eval_states_.end();
        run.record_live_run_warning(second ? request->sec_id : -1, code, args);
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_days_without_last_bar(bool live) const noexcept {
    if (!chart_clock_.read_last_bar || !session_flag_calendar_ || script_tf_seconds_ <= 0
        || script_tf_seconds_ >= kSecPerDay) return;
    const auto now = chart_flags_.bar.script_bar_open_ms;
    const auto& before = chart_flags_.before;
    const auto& kept = chart_clock_.words;
    // Most live bars go on with the day of the one before.
    if (live && (!before || (kept && kept->goes_on(now, before, chart_clock_.rows.mark)))) return;
    try {
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto run = detail::quiet_reads(*this);
        const auto width = std::int64_t{1000} * script_tf_seconds_;
        const bool named = lists_trading_days();
        const auto trading_days = scoped_trading_days();
        SessionWords words;
        int days = 0, of_days = 0;
        std::int64_t first = 0;
        const auto asked = [&, joined = run.joins_input()](std::int64_t open) {
            return SessionWords::Asked{open, width, {}, &run, joined, !live};
        };
        // `open`: the last chart bar of a day that is over.
        const auto look = [&](std::int64_t open) {
            ++of_days;
            if (words.stops_short(asked(open), syminfo_, named) && !days++) first = open;
        };
        if (live) {
            if (words.day_until(asked(*before), syminfo_, named) <= now) look(*before);
        } else {
            const auto rows = scheduler_.retained_input();
            for (const auto* row = rows.begin(); row != rows.end();) {
                const auto until = words.day_until(asked(row->timestamp), syminfo_, named);
                row = std::lower_bound(row + 1, rows.end(), until,
                                       [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
                if (row == rows.end()) break;  // the data can end inside their last day
                const auto stamp = row[-1].timestamp;
                const auto chart = run.joins_input() ? run.script_calendar_interval(stamp) : std::nullopt;
                look(chart ? std::max(chart->open_ms, chart->eligible_open_ms) : stamp);
            }
        }
        if (!days) return;
        std::tm local{};
        decompose_ms_local(first, tz, local);
        char clock[64];
        std::snprintf(clock, sizeof clock, "\",\"first_time\":\"%02d:%02d\",\"hint\":\"", local.tm_hour, local.tm_min);
        std::string args = "{";
        // The rows of the feed aren't kept, so a live run doesn't count.
        if (!live) args += "\"days\":" + std::to_string(days) + ',';
        const auto day = internal::trading_day_at(first, tz, session);
        const auto date = day && first < day->closes ? day->date : internal::date_on_clock(first, tz);
        args += "\"first_day\":\"" + date_text(date) + clock;
        args += "a day whose bars stop ahead of its end has none with session.islastbar, so what a script closes there"
                " stays open. TradingView gives such a day no last bar either, unless it knows the early close, as that"
                " of a US share from July 2019 on. Name all short days of that kind with their hours in"
                " session_corrections, such as 20251128=0930-1300";
        // A market profile has the days off, and a list of one's own would take their place.
        if (const char* const profile = or_by_profile(); *profile)
            args += std::string(", and all days off in session_holidays, also those of the same year ahead of your"
                                " first bar, such as 1 January") + profile;
        args += "; any other one only if you want the exchange's own hours\"";
        if (!live) args += ",\"of_days\":" + std::to_string(of_days);
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "days_without_last_bar", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::scheduler_update_session_state() {
    const NativeCurrentPointView* point = detail::callback_point(*this);
    if (!point) return;
    const auto& bar = point->decision;
    chart_flags_.bar = bar;
    chart_flags_.before = scheduler_.last_published_script_open();
    chart_flags_.unread = true;
    chart_flags_.flags = {};
    // With the first live bar of a date the one before it is over.
    if (chart_clock_.read_last_bar && stream_is_realtime()) warn_of_days_without_last_bar(true);

    // A bar of days always lies inside the hours, also on a date that they don't name.
    const bool whole_days = script_tf_seconds_ >= kSecPerDay;
    try {
        if (!symbol_calendar_.empty() && session_flag_calendar_ && (bar.opens_session_day || !bar.in_session))
            note_usual_opening(*this, syminfo_, *session_flag_calendar_, bar);
        if ((bar.in_session && !whole_days) || !session_flag_calendar_ || script_tf_seconds_ <= 0) return;
        note_unnamed_day(bar.script_bar_open_ms);
        if (whole_days || chart_clock_.warned_outside_hours || chart_session_flags().market) return;
        // A date without trading is no gap in the hours.
        const auto trading_days = scoped_trading_days();
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        if (!internal::trading_day_of(internal::date_on_clock(bar.script_bar_open_ms, tz), tz, session)) return;
        chart_clock_.warned_outside_hours = true;
        std::string args = "{\"hint\":\"some of the chart's bars open outside these hours. If every day has a bar"
            " at the close and none at the opening, the file stamps each bar at its end: stamp it at its opening."
            " A single date with other hours goes into session_corrections."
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
    // Each bar of such a window comes here, as those of a Monday's night on Sunday's evening. They share one lookup.
    const nc::CalendarUse hours_of_run(chart_clock_.symbol, session, tz);
    const auto trading_days = scoped_trading_days();
    using Days = internal::TradingCalendarScope;
    // Trading on a day off counts for the next trading day. Where the run joins a bar of days that opens with it,
    // such a date behind it lies in the same bar.
    const auto off = !syminfo_.session_holidays.empty() && internal::tf_is_shorter_than_day(input_tf_)
            && calendar_period_for(script_tf_) == CalendarPeriod::DAY
        ? Days::corrected_day(at, tz, session) : std::nullopt;
    const bool goes_on = off && off->carried;
    // A daily bar can have a label outside the hours of its day.
    if (!goes_on && script_tf_seconds_ >= kSecPerDay) at = session_covered_instant_ms(at, tz, session);
    const auto* hours = nc::kept_calendar(session, tz);
    if (!hours) return;
    auto& memo = nc::window_calendar_memo(*hours);
    const auto any_day = nc::hours_on_any_day(*hours, memo);
    const auto unnamed = [&](std::int64_t ms) {
        return !nc::in_session(*hours, ms, memo) && nc::in_session(any_day.calendar, ms, any_day.memo);
    };
    if (goes_on) {
        const auto rows = scheduler_.retained_input();
        const auto until = chart_flags_.bar.script_interval.next_period_open_ms;
        const auto* row = std::lower_bound(rows.begin(), rows.end(), at,
            [](const Bar& one, std::int64_t ms) { return one.timestamp < ms; });
        while (row != rows.end() && row->timestamp < until && !unnamed(row->timestamp)) ++row;
        if (row == rows.end() || row->timestamp >= until) return;
        at = row->timestamp;
    }
    if (!unnamed(at)) return;
    const auto date = nc::session_day_ordinal(any_day.calendar, at, any_day.memo);
    // The night of a Monday can trade on Sunday's evening where the hours put it on Friday's. They name its date.
    // Reading a list can end the loan of the hours, so it comes last.
    if (!date || internal::named_by_hours(*date, tz, session) || symbol_calendar_day(at)
        || Days::corrected_day(at, tz, session)) return;
    // Nor does a bar beside the listed hours of its date tell anything new about it.
    if (const auto listed = Days::filed_day(at, *date, tz, session); listed && listed->trades) return;
    const auto civil = nc::native_civil_date(*date);
    const auto day = static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
    // An entry whose hours name no days speaks for its date all the same.
    const auto& entries = syminfo_.session_corrections;
    if (std::any_of(entries.begin(), entries.end(), [day](const auto& entry) { return entry.first == day; })) return;
    chart_clock_.unnamed_day = day;
    chart_clock_.unnamed_goes_on = goes_on;
    warn_of_unnamed_day();
}

// Such a date is a day like the others, unless the list leaves it out as well, and its week and month have its
// bars anyway. Hours that name each date themselves can leave these out of all three.
bool source::PineStrategyHost::hears_of_unnamed_day(CalendarPeriod period) const noexcept {
    return period == CalendarPeriod::DAY
        || (period != CalendarPeriod::NONE && session_flag_calendar_
            && native_calendar::names_each_date(*session_flag_calendar_));
}

void source::PineStrategyHost::warn_of_unnamed_day(bool live) const noexcept {
    const int date = chart_clock_.unnamed_day;
    // Over history only a request hears of the date.
    const auto hears = [this](const auto& state) {
        return hears_of_unnamed_day(state.aggregator.calendar_period());
    };
    if (!date || (!live && !chart_clock_.picked_days
                  && std::none_of(security_eval_states_.begin(), security_eval_states_.end(), hears))) return;
    try {
        char first[48];
        std::snprintf(first, sizeof first, "%04d-%02d-%02d", date / 10000, date / 100 % 100, date % 100);
        // Behind a night apart from the day such a date goes on into the next one, and so it does in a bar of days
        // that opened on a day off. On a chart within the day it has no day where the list of all trading days
        // leaves it out, too.
        const auto& hours = *session_flag_calendar_;
        const auto ordinal = native_calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100);
        const auto trading_days = scoped_trading_days();
        const auto listed = internal::TradingCalendarScope::filed_day(
            ordinal * kMsPerDay, ordinal, syminfo_.timezone, syminfo_.session);
        // With one date named alone every other weekday counts as a trading day, and no bar shows an early close any
        // more. The entries of a market profile and one's own are joined, and a list of all trading days tells the
        // other dates.
        const std::string beside = !symbol_calendar_.empty() || !is_na(get_syminfo_metadata("days_off_until"))
            ? "" : ", beside all days off, also those of the same year ahead of your first bar, such as 1 January, and"
                   " all days that close early";
        std::string args = std::string("{\"first_day\":\"") + first + "\",\"hint\":\"";
        if (native_calendar::names_each_date(hours))
            args += "a requested day, week or month leaves these bars out; if the market traded on that date,"
                    " list it with its hours in session_corrections" + beside;
        else if (listed && !listed->trades && script_tf_seconds_ < kSecPerDay)
            args += "neither the hours nor the list of all trading days name this date, so its bars are in no day;"
                    " if the market traded on it, put it on the list";
        else if (chart_clock_.unnamed_goes_on || native_calendar::splits_overnight(hours))
            args += "the hours don't name this date, so its bars count for the next trading day; if the market traded"
                    " on it, list it with its hours in session_corrections" + beside;
        else
            args += "the hours don't name this date, but it has bars, so it was taken as a trading day;"
                    " list it with its hours in session_corrections" + (beside.empty() ? beside : beside + ',')
                + " to say so for good";
        if (live) {
            args += ". A live run learns of such a date with its first bar alone, so a week, a month or a bar of"
                    " several days can have ended without it: name the next one with its hours before it comes";
            // The line to type, with the usual hours of the trading day in front of it: of several entries only one
            // has these.
            const internal::TradingCalendarScope text(nullptr, nullptr, nullptr);
            const NativeDayPartitionScope by_hours(nullptr);
            if (const auto before = internal::trading_day_before(ordinal, syminfo_.timezone, syminfo_.session)) {
                const auto& entry = native_calendar::schedule_at(hours, before->closes - 1).literal();
                args += ", such as session_corrections=" + std::to_string(date) + '=' + entry.substr(0, entry.find(':'))
                    + " for this one";
            }
            if (!beside.empty()) args += ", beside all these days, too";
        }
        args += "\",\"session\":";
        internal::canonical_json::append_json_string(args, syminfo_.session);
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "bars_on_unnamed_day", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::warn_of_open_end(const std::string& timeframe, bool ahead) const noexcept {
    using Days = internal::TradingCalendarScope;
    const auto unit = calendar_period_for(timeframe);
    const auto rows = scheduler_.retained_input();
    if (!ahead || unit < CalendarPeriod::WEEK || foreign_context_ || scheduler_.retains_stream() || rows.empty()
        || !symbol_calendar_.empty() || !internal::tf_is_shorter_than_day(script_tf_)) return;
    try {
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto* const usual = native_calendar::kept_calendar(session, tz);
        // The exchange's own week or month shows with its own end.
        if (!usual || !native_calendar::has_split_night(*usual) || official_bars(timeframe)) return;
        const auto date_of = [&](const Bar& row) {
            const auto* const hours = native_calendar::kept_calendar(session, tz);
            const auto any_day = native_calendar::hours_on_any_day(*hours,
                                                                   native_calendar::window_calendar_memo(*hours));
            return native_calendar::session_day_ordinal(any_day.calendar, row.timestamp, any_day.memo);
        };
        const auto at_night = [&](const Bar& row) {
            return internal::night_opening(row.timestamp, tz, session).has_value();
        };
        const Days told(nullptr, nullptr, &syminfo_);
        const Bar* first = rows.end();
        const auto last = date_of(first[-1]);
        // Nothing is open where the hours name the date or somebody told the run of it.
        const auto next = last && !at_night(first[-1]) ? internal::TradingPeriod::goes_into(*last, tz, session)
                                                       : std::nullopt;
        if (!next) return;
        // Its bars begin with the night ahead of it, and that can lie in front of days off without a row.
        while (first != rows.begin() && date_of(first[-1]) == last) --first;
        while (first != rows.begin() && at_night(first[-1])) --first;
        const auto counted = date_of(*first);
        const auto midnight = wall_minute_ms(*last * 1440, tz);
        const bool on_file = std::any_of(native_security_feeds_.begin(), native_security_feeds_.end(),
            [&](const auto& feed) {
                return internal::native_feed_period(feed.tf) == internal::daily_feed_period && !feed.bars.empty()
                    && feed.bars.back().timestamp < midnight && date_of(feed.rows().back()) == last;
            });
        if (counted == last ? !on_file : Days::corrected_day(first->timestamp, tz, session).has_value()) return;
        const auto begins = [&](std::int64_t date) {
            return internal::joined_period(date, unit, tf_multiplier(timeframe)).first;
        };
        if (!counted || begins(*counted) == begins(*next)) return;
        std::string args = "{\"first_day\":\"" + date_text(*last)
            + "\",\"hint\":\"the data end on this date, and the hours don't name it, so no bar tells yet for which week"
              " or month it and the night ahead of it count: with lookahead a requested one can show these last prices"
              " too early. Let the data go on up to the next trading day\",\"session\":";
        internal::canonical_json::append_json_string(args, session);
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "bars_on_unnamed_day", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

const source::PineStrategyHost::SessionFlags& source::PineStrategyHost::chart_session_flags() const {
    auto& chart = chart_flags_;
    if (chart.unread) chart.flags = words_of_chart_bar(chart.bar, chart.before);
    chart.unread = false;
    return chart.flags;
}

std::int64_t source::PineStrategyHost::limits_day(const NativeDecisionContext& bar) const {
    const auto last = link_.run_->bar.day;
    const auto before = scheduler_.last_published_script_open();
    const auto& words = chart_clock_.words;
    if (words && words->goes_on(bar.script_bar_open_ms, before, chart_clock_.rows.mark)) return last;
    // By the flag, and not by SessionFlags::begins: nobody has recorded yet whether the limits begin anew with the
    // second first bar of a session.
    return last + words_of_chart_bar(bar, before).first;
}

source::PineStrategyHost::SessionFlags source::PineStrategyHost::words_of_chart_bar(
        const NativeDecisionContext& bar, std::optional<std::int64_t> before) const {
    const auto unit = chart_clock_.period ? *chart_clock_.period : calendar_period_for(script_tf_);
    if (unit == CalendarPeriod::NONE && session_flag_calendar_ && script_tf_seconds_ > 0) {
        if (!chart_clock_.words) chart_clock_.words = std::make_shared<SessionWords>();
        const NativeDayPartitionScope partition(nullptr);
        const auto width = std::int64_t{1000} * script_tf_seconds_;
        return words_of_bar(*chart_clock_.words, bar.script_bar_open_ms, width, before, true);
    }
    // A bar of days, weeks or months holds whole days.
    SessionFlags flags;
    flags.market = bar.in_session;
    flags.first = flags.first_regular = flags.begins = bar.opens_session_day;
    flags.last = flags.last_regular = bar.closes_session_day_open_ended;
    return flags;
}

source::PineStrategyHost::SessionFlags source::PineStrategyHost::words_of_bar(
        SessionWords& words, std::int64_t open, std::int64_t width, std::optional<std::int64_t> before,
        bool of_chart) const {
    const bool history = !scheduler_.retains_stream() && !realtime_tail_, named = lists_trading_days();
    const auto run = detail::quiet_reads(*this);
    const bool joined = of_chart ? run.joins_input() : rows_of_run().width_ms < width;
    const SessionWords::Asked bar{open, width, before, of_chart ? &run : nullptr, joined, history};
    const auto trading_days = scoped_trading_days();
    auto flags = words.of(bar, syminfo_, named);
    if (!has_regular_hours()) return flags;
    // The chart's own hours hold the early and the late trading as well. So all but the plain pair goes by the regular
    // ones.
    const auto whole = std::exchange(flags, regular_hours().words_of(bar, rows_of_run(), named));
    flags.first = whole.first;
    flags.last = whole.last;
    flags.begins = whole.begins;
    return flags;
}

std::optional<source::PineStrategyHost::SessionFlags> source::PineStrategyHost::words_at(
        const std::string& session, const std::string& timezone, std::int64_t ms) const {
    if (session.empty() || session != syminfo_.session || timezone != syminfo_.timezone
        || tf_is_daily_or_higher(session_timeframe())) return std::nullopt;
    const auto* const request = running_request();
    if (request && request->open_ms == ms) return requested_session_flags(*request);
    if (!request && chart_flags_.bar.script_bar_open_ms == ms) return chart_session_flags();
    SessionWords words;
    const int seconds = request ? requested_session().seconds : script_tf_seconds_;
    return words_of_bar(words, ms, std::int64_t{1000} * std::max(1, seconds), std::nullopt, !request);
}

source::PineStrategyHost::RegularHours& source::PineStrategyHost::regular_hours() const {
    auto& session = foreign_context_ ? foreign_context_->session : chart_clock_.request;
    if (!session) session = std::make_shared<RequestedSession>(syminfo_);
    if (!session->regular) session->regular.emplace(syminfo_, trading_dates());
    return *session->regular;
}

// Whether the hours open a day at this very time, as if every date traded.
static bool opens_by_clock(std::int64_t ms, const SymInfo& symbol) {
    const auto* const hours = native_calendar::kept_calendar(symbol.session, symbol.timezone);
    if (!hours) return false;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    const auto dates = hours->dated() ? native_calendar::AnyDayHours{*hours, memo}
                                      : native_calendar::hours_on_any_day(*hours, memo);
    const auto day = native_calendar::session_day_at(dates.calendar, ms, dates.memo);
    return day && day->origin_ms == ms;
}

// The opening of the first date of a bar, for a stamp that is only a date. A list of all trading days says it: a date
// can open with the night in front of a day off, or with the trading on it, and a week or a month whose first date is
// off opens with the first one on the list. Else midnight in UTC can be the opening itself, as at 19:00 in Chicago's
// summer. Then nothing has opened ahead of it, also on a Sunday, though the hours alone put Monday's night on Friday's
// evening. `told`: the list as the user gave it, where the days of a file have put their own stamps on the other one.
static std::int64_t first_opening(std::int64_t stamp, CalendarPeriod unit, const SymInfo& symbol,
                                  const internal::TradingSessions* listed, internal::RowStamps stamps,
                                  const internal::TradingSessions* told = nullptr) {
    const auto opens = internal::joined_opening(
        stamp, unit, symbol.timezone, symbol.session, listed, stamps, true);
    if (const auto* const day = listed ? dated_session(*listed, opens) : nullptr) {
        // Such a stamp can be only a date, and that is no opening. The list as it was told has it, or else the hours
        // of this date do.
        if (!told || !internal::TradingPeriod::only_a_date(day->first, symbol.timezone)) return day->first;
        const auto by_list = first_opening(day->first, CalendarPeriod::DAY, symbol, told, stamps);
        return by_list < day->second ? by_list
                                     : first_opening(day->first, CalendarPeriod::DAY, symbol, nullptr, stamps);
    }
    const bool itself = opens < stamp && stamps == internal::RowStamps::plain && opens_by_clock(stamp, symbol);
    return itself ? stamp : opens;
}

std::int64_t source::PineStrategyHost::opening_of_date(std::int64_t stamp, CalendarPeriod unit) const {
    if (unit == CalendarPeriod::NONE || syminfo_.timezone.empty() || syminfo_.session.empty()
        || !internal::TradingPeriod::only_a_date(stamp, syminfo_.timezone)) return stamp;
    // A day off can trade in its evening alone. At eight in New York's summer that one opens at midnight in UTC, by
    // which only a file of dates means the next day.
    const auto* const own = foreign_context_ || rows_of_dates_ ? nullptr : dated_session(symbol_calendar_, stamp);
    if (own && own->first == stamp) return stamp;
    // A day on file can be in force, as while a bar of another symbol runs. It opens with the very stamp.
    const NativeDayPartitionScope by_hours(nullptr);
    if (foreign_context_ && has_regular_hours()) {
        const auto& regular = regular_hours();
        const internal::TradingCalendarScope dates(nullptr, &regular.days, &regular.symbol);
        return first_opening(stamp, unit, regular.symbol, &regular.days, internal::RowStamps::plain);
    }
    const auto trading_days = scoped_trading_days();
    const auto* const told = foreign_context_ && foreign_context_->facts ? foreign_context_->facts->calendar.get()
                                                                         : nullptr;
    return first_opening(stamp, unit, syminfo_, trading_dates(), own_row_stamps(), told);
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

const SymInfo& source::PineStrategyHost::symbol_of_rows() const {
    const bool shorter = script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay;
    return shorter ? syminfo_ : dated_symbol(early_openings());
}

source::PineScheduler::InputView source::PineStrategyHost::rows_at_openings() const {
    const auto rows = scheduler_.retained_input();
    if (foreign_context_ || rows.empty()) return rows;
    return {detail::quiet_reads(*this).rows_for_requests(symbol_of_rows(), rows.data(), rows.size()), rows.size()};
}

std::int64_t source::PineStrategyHost::opening_of_row(std::int64_t stamp) const {
    return foreign_context_ ? stamp : detail::quiet_reads(*this).opening_for_requests(symbol_of_rows(), stamp);
}

std::int64_t source::PineStrategyHost::opening_of_script_bar(std::int64_t stamp, std::uint64_t place) const {
    const auto* const chart = scheduler_.current_script_bar();
    if (!chart || chart->timestamp != stamp) return stamp;
    // Where the hours leave no close between two days, the next one opens at the very stamp of a bar that ends there.
    // A request inside another one that looks ahead reads that row, too.
    const auto row = runtime_contexts().row(place);
    return row && row->timestamp == stamp ? stamp : opening_of_row(stamp);
}

std::optional<Bar> source::PineStrategyHost::chart_bar_at_opening() const {
    const auto* const chart = scheduler_.current_script_bar();
    if (!chart) return std::nullopt;
    Bar bar = *chart;
    bar.timestamp = opening_of_row(bar.timestamp);
    return bar;
}

internal::RowStamps source::PineStrategyHost::request_row_stamps() const {
    using Stamps = internal::RowStamps;
    const auto stamps = row_stamps();
    const bool ends = stamps == Stamps::own_close && detail::quiet_reads(*this).rows_end_at_stamps();
    const bool opened = !foreign_context_ && (ends || stamps == Stamps::last_close);
    return opened ? Stamps::plain : stamps;
}

std::int64_t source::PineStrategyHost::stamp_of_row(std::int64_t open) const {
    // A live one, or the last one of the history.
    if (open == chart_clock_.moved_row.first) return chart_clock_.moved_row.second;
    const auto rows = scheduler_.retained_input(), opened = rows_at_openings();
    if (opened.data() == rows.data()) return open;
    const auto* const row = std::lower_bound(opened.begin(), opened.end(), open,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    if (row == opened.end() || row->timestamp != open) return open;
    return rows[static_cast<std::size_t>(row - opened.begin())].timestamp;
}

std::optional<std::int64_t> source::PineStrategyHost::stamped_end(std::int64_t open) const {
    if (!NativeExecutionConsumer::bound(*this).several_end_at_stamps()) return std::nullopt;
    const auto stamp = stamp_of_row(open);
    return stamp > open ? std::optional<std::int64_t>(stamp) : std::nullopt;
}

bool source::PineStrategyHost::feed_has_days() const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    return !aux_security_bars_.empty() && calendar_period_for(aux_security_input_tf_) == CalendarPeriod::DAY
        && tf_multiplier(aux_security_input_tf_) == 1;
#else
    return false;
#endif
}

bool source::PineStrategyHost::feed_days_end_at_stamps() const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    constexpr auto day = CalendarPeriod::DAY;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!feed_has_days() || !hours || !native_calendar::within_one_date(*hours)) return false;
    const auto trading_days = scoped_trading_days();
    return internal::row_stamps(aux_security_bars_.data(), aux_security_bars_.size(), day, tz, session)
        == internal::RowStamps::own_close;
#else
    return false;
#endif
}

bool source::PineStrategyHost::cuts_requests_by_chart_bars() const {
    return scheduler_uses_aux_security_feed() && native_aggregates_input_bars();
}

source::PineStrategyHost::RequestChart source::PineStrategyHost::request_chart() const {
    if (!cuts_requests_by_chart_bars()) return {rows_at_openings(), input_tf_};
    return {chart_bar_rows(), script_tf_};
}

source::PineStrategyHost::RequestChart source::PineStrategyHost::request_chart(
        const std::string& timeframe) const {
    if (!takes_whole_chart_bars(timeframe)) return request_chart();
    return {chart_bar_rows(), script_tf_};
}

int source::PineStrategyHost::request_chart_index(const NativeDecisionContext& context) const {
    if (!cuts_requests_by_chart_bars()) return context.coordinate.input_interval_index;
    const auto open = detail::run_consumer(*this).chart_open_for(context.script_bar_open_ms);
    const auto rows = chart_bar_openings();
    const auto* const bar = std::lower_bound(rows.begin(), rows.end(), open,
        [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
    if (bar != rows.end() && bar->timestamp == open) return static_cast<int>(bar - rows.begin());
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
    cache.flags = {};
    auto& flags = cache.flags;
    if (cache.frame.is_calendar())  // It holds whole days.
        flags.market = flags.first = flags.last = flags.first_regular = flags.last_regular = true;
    else if (cache.calendar)
        flags = words_of_bar(cache.words, at, std::int64_t{1000} * std::max(1, cache.seconds), before, false);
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
    const detail::RequestTimes times(*this, !has_rows_of(cursor.timeframe));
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

int64_t source::PineStrategyHost::chart_time_close() const { return chart_time_close(current_bar_.timestamp); }

int64_t source::PineStrategyHost::chart_time_close(int64_t stamp) const {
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
    const auto close = pineforge::detail::symbol_session_time_close(stamp, script_tf_, syminfo_.session,
                                                                    syminfo_.timezone, script_tf_);
    return is_na(close) ? close : end_by_usual_opening(stamp, close).value_or(close);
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
                                                   const std::string& asked_session,
                                                   const std::string& tz,
                                                   int timeframe_bars_back,
                                                   bool close) const {
    internal::require_timeframe(timeframe);
    if (asked_session.empty() && tz.empty()) warn_of_untold_days(timeframe, ChartClock::by_clock);
    if (is_na(bar_open_ms) || is_na(bars_back) || is_na(timeframe_bars_back))
        return na<int64_t>();
    const auto& tf = clock_frame(timeframe);
    const std::string& sym_tz = syminfo_.timezone;
    const std::string& sym_session = syminfo_.session;
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return pine_time_offset(bar_open_ms, bars_back, timeframe, asked_session, tz, timeframe_bars_back, close);
    }
    // Beside a timezone alone the symbol's hours stand in the call, as in pine_time(). Then `read_at` gives the instant
    // by which they read a chart bar.
    const auto zoned_hours = internal::hours_beside_zone(asked_session, tz, sym_session);
    const std::string& session = zoned_hours ? *zoned_hours : asked_session;
    const auto read_at = [&](std::int64_t ms) {
        return zoned_hours ? instant_in_session(ms, timeframe, session_timeframe(), sym_tz, sym_session) : ms;
    };
    const auto* site = foreign_context_;
    const auto* requested = running_request();
    // A request of the regular hours steps by the openings that the chart's hours give its bars.
    const auto period = requested ? calendar_period_for(requested->timeframe) : CalendarPeriod::NONE;
    if (takes_regular_hours(period, &asking_timeframe()) || shown_by_stamp(period, bar_open_ms, &asking_timeframe()))
        bar_open_ms = requested->aggregator.bar_label_ms(bar_open_ms);
    // Beside a second feed the chart's own bars stand for a finer input. The steps go by the stamps, as the script
    // reads them.
    const auto input = site ? requested_input(*site)
        : cuts_requests_by_chart_bars() ? request_chart().rows : scheduler_.retained_input();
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
        if (const auto bar = requested ? std::nullopt : bar_by_usual_opening(input_ms)) return bar->open_ms;
        return input_is_chart ? instant_of(input_ms) : time_by_openings(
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
        return time_by_openings(ms, chart_tf, "", "", chart_tf, sym_tz, sym_session);
    };
    // Whether the chart bar that opened at `slot` still trades at the minute `t` of the usual hours.
    // Where the list of all trading days reaches, these also hold a date that it leaves out and the
    // time behind an early close. A chart of weeks or months gives such a minute the close of its next bar.
    const auto still_trades = [&](std::int64_t slot, std::int64_t t) {
        const bool listed = !dates.empty() && t >= dates.front().first && t < dates.back().second;
        return !listed || (symbol_calendar_day(t) != nullptr && chart_close_of(t) > t
                           && (is_na(slot) || chart_close_of(slot) > t));
    };
    // Hours with a night ahead of the day put the night of a Monday on Friday's evening, and a market can trade it on
    // Sunday's. Behind the rows of a chart within the day it opens as they have shown it. Then this says whether a
    // minute of one of these two evenings trades. For every other minute, and where no row tells it, the hours do.
    // The last chart bar can open ahead of its newest row.
    const auto mondays_night = [&](std::int64_t t, bool last_bar = false) -> std::optional<bool> {
        const auto& own_copy = calendar_hours();  // most hours have no such night (evening_on_file)
        if (daily_chart || !own_copy || own_copy->dated() || !native_calendar::splits_overnight(*own_copy)
            || (!last_bar && t < newest_row_ms())) return std::nullopt;
        const auto* const hours = native_calendar::kept_calendar(sym_session, sym_tz);
        if (!hours) return std::nullopt;
        const auto in_front_of_its_date = [&]() -> std::optional<bool> {
            const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
            auto& memo = native_calendar::window_calendar_memo(*hours);
            const auto any_day = native_calendar::hours_on_any_day(*hours, memo);
            const bool lies_there = native_calendar::counts_for_its_date(*hours, t, memo)
                && native_calendar::in_session(any_day.calendar, t, any_day.memo);
            return lies_there != session_trades_at(sym_session, sym_tz, t) ? std::optional(lies_there) : std::nullopt;
        }();
        const bool shown_there = in_front_of_its_date && mondays_open_on_friday(t) == std::optional(false);
        return shown_there ? in_front_of_its_date : std::nullopt;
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
            return mondays_night(t).value_or(session_trades_at(sym_session, sym_tz, t)
                                             || Days::night_behind_own_date(t, sym_tz, sym_session))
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
    // The slots of the list count from the opening that it gives a day. Where that isn't the usual one, the bars that
    // the run joins count from the usual one all the same. So a slot can lie inside a chart bar, and the day's last
    // bar behind the last slot. Gives the bar that holds this one, and none on any other day.
    const auto bar_of_slot = [&](std::int64_t slot) {
        return is_na(slot) || requested || site ? std::nullopt : bar_by_usual_opening(slot);
    };
    // The chart bar that follows that one without a break on the same listed day. Behind a break a slot opens with the
    // bar again, and only the list tells which evening in front of a Monday trades.
    const auto bar_behind = [&](const native_calendar::NativeInterval& bar, std::int64_t slot) {
        const auto* const day = symbol_calendar_day(slot);
        const auto opens = bar.next_period_open_ms;
        return day && opens < day->second && opens == bar.next_input_open_ms ? bar_by_usual_opening(opens)
                                                                             : std::nullopt;
    };
    const auto listed_open_from = [&](std::int64_t at) -> std::int64_t {
        for (auto from = at;;) {
            const auto slot = symbol_calendar_open_from(from);
            const auto bar = bar_of_slot(slot);
            if (!bar) return is_na(slot) ? slot : shown_open_of(slot);
            if (bar->open_ms >= at) return bar->open_ms;
            if (const auto behind = bar_behind(*bar, slot)) return behind->open_ms;
            const auto* const day = symbol_calendar_day(slot);
            if (!day) return slot;
            from = std::max(slot + 1, std::min(bar->next_input_open_ms, day->second));
        }
    };
    const auto chart_open_from = [&](std::int64_t at) -> std::int64_t {
        if (calendar_chart) {
            if (const auto slot = listed_open_from(at); !is_na(slot)) return slot;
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
        // it goes, which can hold trading on a day off and the date behind it. That is told by where the next
        // one opens, and its time can be the stamp of a file ahead of that.
        const auto next = daily_chart ? held_open_from(held) : std::nullopt;
        const auto came = hours_open_of(next && *next > held ? *next : end);
        auto open = na<std::int64_t>();
        const auto after = native_calendar::labelled_period(hours, own.frame, last, own.memo);
        const auto before = is_na(from) ? after : slot_at(from - 1);
        if (after && before
            && (!daily_chart || native_calendar::opens_a_day(hours, syminfo_, last, own.memo))) {
            auto due = native_calendar::next_open_with_bars(
                hours, syminfo_, own.frame,
                std::max(after->next_input_open_ms, before->next_input_open_ms), last, came, own.memo);
            // By named days the hours put the night of a Monday on Friday's evening. The rows can show it on Sunday's.
            if (!daily_chart) due = read_opening(due);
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
                 slot = symbol_calendar_open_before(slot)) {
                const auto bar = bar_of_slot(slot);
                const auto behind = bar ? bar_behind(*bar, slot) : std::nullopt;
                if (behind && behind->open_ms < before) return behind->open_ms;
                if (const auto open = bar ? bar->open_ms : shown_open_of(slot); open < before) return open;
            }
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
            if (const std::int64_t slot = listed_open_from(by_hours + 1); !is_na(slot)) return slot;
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
        // The usual hours have no end for a bar in the night on the evening of a Saturday that trades, nor for one in
        // the night that a Monday has on Sunday's evening.
        if (mondays_night(open_ms, true).value_or(false)) end = end_of_bar(open_ms, na<std::int64_t>(), clock_tf);
        else if (!daily_chart && internal::TradingCalendarScope::night_behind_own_date(open_ms, sym_tz, sym_session))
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
    // A week or a month that the run joins shows the opening by its hours. The list of all trading days can open it
    // with the night in front of days off, or later than usual. Then time() names that opening on the bar itself, and
    // so does a step to the bar.
    const bool joins_listed = !dates.empty() && daily_chart && !calendar_chart && !input_is_chart && !requested
        && !site;
    const auto name_of = [&](std::int64_t open_ms) {
        return time_by_openings(open_ms, chart_tf, "", "", chart_tf, sym_tz, sym_session);
    };
    const auto named_open_of = [&](std::int64_t open_ms) {
        const auto named = joins_listed && hours_open_of(open_ms) == open_ms ? name_of(open_ms) : open_ms;
        return is_na(named) ? open_ms : named;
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
        return requested ? read_stamp(clock_tf, chart_open) : named_open_of(chart_open);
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
            return time_by_openings(counted(ms), tf, session, tz, clock_tf, sym_tz, sym_session);
        const auto open = timeframe_time(read_at(ms), timeframe, session, tz, clock_tf, sym_tz, sym_session);
        const bool day = tf_period == CalendarPeriod::DAY && session.empty() && !is_na(open);
        return day ? read_opening(open) : open;  // as pine_time() has it
    };
    const auto tf_close_of = [&](std::int64_t open_ms) -> std::int64_t {
        const auto end = close_beside_file(read_at(counted(open_ms)), timeframe, session, tz, clock_tf);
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
    const auto instant = read_at(chart_open);
    if (is_na(open) || !shows_text_period(instant, requested_tf, session, tz)) return na<int64_t>();
    // A bar of days or longer can have a stamp outside its session, as at midnight or at its close. Then `open` tells
    // nothing about the stamps of the bars before it, and a step back goes from bar to bar.
    const bool stamped_outside = daily_chart && instant != chart_open;
    // A timeframe finer than the chart's steps by its own length and reads
    // the chart bar holding the instant it reaches: time("60", 0, -1) on a
    // daily bar is that bar, time("60", 0, 1) the bar before
    // (te-time-bb-tf-us_eq_a1d / -btc1d / -eurusd1d).
    const int chart_seconds = internal::tf_to_clock_seconds(clock_tf);
    if (timeframe_bars_back != 0 && tf_seconds > 0 && chart_seconds > 0
        && tf_seconds < chart_seconds) {
        // Days are counted on a chart of weeks as on any other. Each step goes one of them or that many from the
        // bar's own one, and the answer is the day it comes to, or the period of several days that holds it. Where
        // a year ends with a shorter period, that is another one than so many periods on. Recorded on TradingView.
        const bool one_day = tf_period == CalendarPeriod::DAY && tf_multiplier(tf) == 1
            && calendar_period_for(clock_tf) == CalendarPeriod::WEEK;
        const int days = internal::writes_own_hours(session, tz) ? 0 : one_day ? 1 : multi_day_count(requested_tf);
        if (days) {
            // So many trading days take at least as many dates. A step that ends past the clock is refused at
            // once, not at the end of a long walk.
            (void)projected_bar_time(chart_open, -timeframe_bars_back, tf_seconds);
            const auto day = trading_day_from(chart_open, std::int64_t{-days} * timeframe_bars_back);
            if (day && (is_na(*day) || !one_day))
                return is_na(*day) ? *day : counted_time(*day, requested_tf, session, tz, clock_tf, 0, close)
                                                .value_or(na<std::int64_t>());
            if (day) return close ? tf_close_of(tf_open_of(*day)) : tf_open_of(*day);
        }
        shown = true;  // the answer is a chart bar, by its own time
        // Where the chart bar shows a time outside its hours, the steps begin there.
        const auto from = !stamped_outside && hours_open_of(chart_open) == chart_open ? open : chart_open;
        const auto before = projected_bar_time(from, -timeframe_bars_back, tf_seconds, true);
        std::int64_t held = chart_open_before(before);
        if (is_na(held)) return na<int64_t>();
        // The bar that the steps begin from opens before the instant as well. It can open with the night in
        // front of a day off, which the search back by the hours gives to the bar before it.
        if (held < chart_open && chart_open < before) held = chart_open;
        return close ? end_shown(held, chart_close_of(held), clock_tf) : named_open_of(held);
    }
    // Several days step by trading days (SteppedDays) and name the counted periods that timeframe.change
    // compares, also over dates without a bar and past both ends of the bars.
    if (const auto value = counted_time(chart_open, requested_tf, session, tz, clock_tf, -timeframe_bars_back, close))
        return *value;
    // The list of all trading days can open this chart bar days ahead of `open`. A step back begins there, else it
    // would stay in the bar.
    if (const auto named = joins_listed && timeframe_bars_back > 0 ? name_of(chart_open) : open; !is_na(named))
        open = std::min(open, named);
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
        std::int64_t previous = stamped_outside && !ahead ? inside : open;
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
        const auto begun = stamped_outside ? at : calendar_open_of(at);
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
                const auto bar = stamped_outside ? inside : open;
                open = adjacent_open(chart_open_before(bar), bar_before_period, std::less<>{});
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

// A rate that begins later is on file, too: the account counts 1 to 1 ahead of it, as on
// TradingView. A symbol without a currency has none that could be another one.
void source::PineStrategyHost::warn_of_missing_account_rate() const noexcept {
    try {
        const auto account = detail::compiled_account_currency(*this);
        const auto& symbol = chart_currency();
        if (!account || detail::account_uses_quote(*account, symbol) || !currency_code_valid(symbol)
            || pair_rates(symbol, *account, *account)) return;
        std::string args = "{\"account_currency\":";
        internal::canonical_json::append_json_string(args, *account);
        args += ",\"hint\":\"the script's account is in another currency than the symbol and the run has no rate"
                " between them, so it counts 1 to 1: sizes, profits and the equity can be wrong. Give the rates as"
                " currency_rates in the --syminfo file, or before the run with strategy_set_currency_rate_series;"
                " a rate of 1 says that 1 to 1 is meant";
        if (!supplied_symbol_facts_.currency)
            args += ". Nobody named the symbol's currency: if the run took the wrong one, give currency in that file,"
                    " or before the run with strategy_set_syminfo_string";
        args += "\",\"symbol_currency\":";
        internal::canonical_json::append_json_string(args, symbol);
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "account_currency_rate_missing", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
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
        // The opening quote of the chart bar, or inside a request of the
        // requested bar, which can come on a later chart bar than its first.
        // Without the ledger's fallback for a rate the host never supplied.
        const auto* const requested = running_request();
        const auto rate = pair->at(rate_ms ? *rate_ms : requested ? requested->open_ms
            : detail::quiet_reads(*this).active_fx_time(at_ms));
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
        // A requested bar can open ahead of the pair's first rate, as a week in
        // which the run begins. Its rate is unknown then, and so are its prices
        // (request_bar_in_currency).
        const bool too_early = conversion.handed_in && running_request();
        if (!ignore_invalid_currency && !too_early) conversion.refuse();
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
    // On a shorter chart a week or a month is put together from its days, and each day is converted by itself. So
    // its close has the rate of its last day.
    if (!foreign_context_ && calendar_period_for(calling_timeframe()) >= CalendarPeriod::WEEK
        && longer_than_chart(calling_timeframe())) {
        const auto last_day = last_day_of_calling_bar();
        const auto own = currency_conversion("currency_rate", "request.security", syminfo_.currency, wanted,
                                             account_currency, last_day, last_day);
        if (own.reason == nullptr) converted.close = own.rate.of(bar.close);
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
    warn_of_untold_days(tf, 0);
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
        const auto day = time_by_openings(curr_ms, frame, "", "", session_timeframe(), tz, session);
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
        return time_by_openings(ms, frame, none, none, clock_frame(session_timeframe()), tz, session);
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
            const auto bars = foreign_context_ ? calendar_input() : rows_at_openings();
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
                feeds.aux_days = feed_has_days();
                feeds.aux_days_end = feed_days_end_at_stamps();
                count_by_feed(feeds, input_tf_);
            }
#endif
            feeds.exchange_calendar = !hours_count_dates();
            feeds.by_daily_bars = !foreign_context_ && !is_chart_timeframe(tf);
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
    // further back it can lie before that day's opening: go on from the answer,
    // as long as each one ends later and opens before `next`.
    std::optional<SessionPeriod> before(std::int64_t next) {
        auto ms = next - 1;
        auto period = at(ms);
        while (period && period->open >= next) period = at(ms -= 86'400'000);
        while (period && period->close < next) {
            const auto behind = at(period->close);
            if (!behind || behind->open >= next || behind->close <= period->close) break;
            period = behind;
        }
        return period;
    }
    // The year of the date that trades at `ms`. The trading of a day off opens the next trading day, and that can be
    // the first one of a year.
    std::int64_t year_of(std::int64_t ms) const {
        const auto &zone = host.syminfo_.timezone, &hours = host.syminfo_.session;
        const auto date_of = [&](std::int64_t at) {
            return internal::session_period_key(at, zone, hours, CalendarPeriod::DAY);
        };
        const auto date = date_of(ms);
        const auto filed = internal::TradingCalendarScope::filed_day(ms, date, zone, hours);
        return native_calendar::native_civil_date(filed && !filed->trades ? date_of(filed->close - 1) : date).year;
    }
};

// A step over several days goes that many trading days from the bar's own one, and the answer is the period that
// holds the day it comes to. That is so many periods on, but where a year ends on the way its last period can be
// shorter. Recorded on TradingView, on charts of hours, of days and of weeks, also round the clock.
struct source::PineStrategyHost::SteppedDays {
    CountedPeriods& periods;
    std::optional<CountedPeriods> dates{};  // the single days, asked for where a year ends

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
        return periods.year_of(period.open) == periods.year_of(period.close)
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
        const auto stamp = opening_of_row(ms);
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
    auto& answers = state->answers;
    auto kept = std::find_if(answers.begin(), answers.end(), [&](const auto& row) {
        return row.series == series && row.days == days && row.steps == steps;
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
        }
        kept->last.reset();
        if (steps) SteppedDays{periods}.take(*kept, *period, at);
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
        const auto rows = foreign_context_ ? calendar_input() : rows_at_openings();
        if (!own_bar || row_unit() != CalendarPeriod::DAY || rows.empty()
            || rows.back().timestamp % day_ms != 0) return false;
        const auto stamp = day_ms * internal::session_period_key(next, syminfo_.timezone, syminfo_.session,
                                                                 CalendarPeriod::DAY);
        return stamp < next && read->aggregator.input_instant_ms(stamp) == stamp;
    };
    const bool goes_on = holds_next();
    auto last = goes_on ? std::nullopt : kept->last;
    if (!last) {
        // The last trading date opens before the next period does. A chart bar that was handed in begins with the date
        // of its stamp, and the hours or the list can open that date further ahead, as a Monday's on Friday's
        // evening. That one isn't over when the bar begins.
        CountedPeriods dates{*this, date, 1, counted_periods(date, 1), nullptr};
        auto day = !dates.run ? std::nullopt : goes_on ? dates.at(next) : dates.before(next);
        const auto opens_bar = [&](std::int64_t opens) {
            const NativeDayPartitionScope nominal(nullptr);
            const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
            return session_covered_instant_ms(opens, zone, hours) == opens
                && timeframe_time_close(opens, date, none, none, date, zone, hours) > next;
        };
        if (day && !goes_on && !foreign_context_ && !chart_bars_.empty() && opens_bar(day->open))
            day = dates.before(day->open);
        if (!day) return std::nullopt;
        last = day->open;
        // The rows can open that date later than the count does, as a Monday without a row of its night. Then this
        // opening still lies in the day on file before it, and the close there would be that one's. Not so a day
        // that the hours leave out, such as a Sunday with a few rows beside them, nor the date with which the next
        // period opens: round the clock its bar carries midnight, also where the list opens that date later.
        using Days = internal::TradingPeriod;
        const auto& on_file = chart_day_partition_;
        const int held = goes_on || foreign_context_ ? -1 : native_day_partition_index(on_file, next - 1);
        const auto place = static_cast<std::size_t>(std::max(held, 0));
        const auto opens_next = [&] {
            const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
            return on_file.trade_day[place] + internal::session_trading_date_shift_days(hours)
                == internal::session_period_key(next, zone, hours, CalendarPeriod::DAY);
        };
        if (own && held >= 0 && Days::extra_day(on_file, place) == Days::ExtraDay::none && !opens_next())
            last = std::max(*last, on_file.stamps[place]);
        if (!goes_on) {
            kept->last = last;
            // The hours count a weekday without a bar, too, such as a day off that nobody told. The day on file before
            // it lasts over it and would answer with its own close, by which this date hasn't opened yet.
            const int before = held < 0 ? -1 : native_day_partition_index(on_file, *last);
            kept->last_by_hours = before >= 0
                && internal::partition_day_close_ms(on_file, static_cast<std::size_t>(before)) <= *last;
        }
    }
    std::optional<NativeDayPartitionScope> by_hours;
    if (!goes_on && kept->last_by_hours) by_hours.emplace(nullptr);
    return timeframe_time_close(*last, date, own ? none : session, own ? none : tz, date,
                                syminfo_.timezone, syminfo_.session);
}

std::optional<std::int64_t> source::PineStrategyHost::trading_day_from(std::int64_t ms, std::int64_t steps) const {
    static const std::string date = "1D";
    const auto trading_days = scoped_trading_days(true);
    CountedPeriods days{*this, date, 1, counted_periods(date, 1), nullptr};
    if (!days.run) return std::nullopt;
    // The day of the bar, as counted_time() has it.
    const auto inside = counting_instant(opening_of_row(ms));
    const auto filed = internal::TradingCalendarScope::corrected_day(inside, syminfo_.timezone, syminfo_.session);
    auto day = days.at(filed && filed->carried ? filed->filed_at : inside);
    for (; steps > 0 && day; --steps) day = days.at(day->close);
    for (; steps < 0 && day; ++steps) day = days.before(day->open);
    return day ? day->open : na<std::int64_t>();
}

std::optional<bool> source::PineStrategyHost::several_days_go_on(
        std::int64_t first, std::optional<std::int64_t> next, int days, std::int64_t chart_open,
        std::int64_t until) const {
    static const std::string date = "1D";
    const auto trading_days = scoped_trading_days(true);
    CountedPeriods dates{*this, date, 1, counted_periods(date, 1), nullptr};
    if (!dates.run) return false;
    // The first date behind the chart bar.
    auto day = dates.at(until);
    if (day && day->open < until) day = dates.at(day->close);
    const auto year = dates.year_of(first);
    if (!day || dates.year_of(day->open) != year || (next && *next < day->close)) return false;
    // How many dates the bar has by then, from its own one on. With twice as many as it can hold the file lacks a bar
    // behind it. But days off can fill the rest of the chart bar in which it opens.
    const auto& run = NativeExecutionConsumer::bound(*this);
    const auto chart = run.script_calendar_interval(chart_open), holder = run.script_calendar_interval(first);
    const bool opens_here = chart && holder && holder->open_ms == chart->open_ms;
    int held = 1;
    for (day = dates.before(day->open); day && day->open > first; day = dates.before(day->open))
        if (++held >= 2 * days && !opens_here) return false;
    if (held < days) return !next || dates.year_of(*next) == year ? std::optional(true) : std::nullopt;
    return next ? std::nullopt : std::optional(false);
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
    // The chart bar in front of the one at hand has come, so no step over the hours has to find it: these know nothing
    // of an evening that only the rows show.
    const auto& in_front = chart_flags_.before;
    const bool on_chart = !running_request() && !foreign_context_ && ms == chart_flags_.bar.script_bar_open_ms;
    // Back to a period whose answer doesn't depend on the one before it. The answers
    // turn with each period on the way there, as no bar opens in any of them.
    bool shown = true, turned = false;
    for (auto bar = ms;; turned = !turned) {
        const auto open = opening(bar), end = last_hours_end(bar);
        const auto latest = bar < end                                      ? bar
            : on_chart && bar == ms && in_front && *in_front < end ? *in_front
            : history ? pine_time_offset(end, 1, "", "", "", 0, false)
                      : na<std::int64_t>();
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
    if (unit == CalendarPeriod::NONE)
        return internal::TradingCalendarScope::within_ended_day(bar_ms, tz, session);
    const auto stamps = own_row_stamps();
    // Behind a day off that nobody has told the run only the finer bars say whose day such a stamp stands for.
    return stamps == internal::RowStamps::last_close ? opening_of_row(bar_ms)
        : internal::TradingPeriod::labelled(bar_ms, unit, tz, session, stamps);
}

// Whether the requests ask just now, of rows that came in with their closes for stamps.
static bool asks_at_openings(const NativeStrategyHost& host) {
    if (!source::detail::RequestTimes::are_openings(host)) return false;
    const auto run = source::detail::quiet_reads(host);
    return run.rows_end_at_stamps() && run.read_row_stamps() == internal::RowStamps::own_close;
}

internal::RowStamps source::PineStrategyHost::own_row_stamps() const {
    if (foreign_context_ || asks_at_openings(*this)) return internal::RowStamps::plain;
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
    if (held < 0 || next >= days.stamps.size() || days.stamps[next] >= days.last_bound) {
        // A live run goes on behind these days. There the rows have shown on which evening a Monday opens.
        const bool behind = scheduler_.retains_stream() && !foreign_context_ && symbol_calendar().empty()
            && !days.stamps.empty() && stamp >= days.stamps.front();
        const auto shown = behind ? read_opening(stamp) : stamp;
        return shown > stamp ? std::optional(shown) : std::nullopt;
    }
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

std::optional<std::int64_t> source::PineStrategyHost::date_on_file(std::int64_t bar_ms) const {
    using Period = internal::TradingPeriod;
    using Stamps = internal::RowStamps;
    constexpr auto day = CalendarPeriod::DAY;
    const auto* const request = native_security_feeds_.empty() ? nullptr : calling_request();
    const auto unit = request ? request->aggregator.calendar_period() : CalendarPeriod::NONE;
    // Finer rows and the list of all trading days tell the dates themselves.
    if (unit < CalendarPeriod::WEEK || row_unit() != day || own_row_stamps() != Stamps::plain
        || scheduler_uses_aux_security_feed() || !symbol_calendar_.empty()
        || official_bars(request->timeframe)) return std::nullopt;
    const int place = days_on_file_for(unit);
    if (place < 0) return std::nullopt;
    const auto& file = native_security_feeds_[static_cast<std::size_t>(place)];
    const auto& opened = file.rows();
    const auto its = std::lower_bound(opened.begin(), opened.end(), bar_ms,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    const auto at = static_cast<std::size_t>(its - opened.begin());
    if (its == opened.end() || its->timestamp != bar_ms || at >= file.bars.size()) return std::nullopt;
    const auto stamp = file.bars[at].timestamp;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto trading_days = scoped_trading_days();
    if (stamp <= session_period_close_ms(bar_ms, tz, session, day)) return std::nullopt;
    const auto rows = rows_at_openings();
    const auto how = internal::row_stamps(file.bars.data(), file.bars.size(), day, tz, session,
                                          finest_rows(rows.data(), static_cast<int>(rows.size())));
    if (how != Stamps::own_close && !(how == Stamps::plain && Period::only_a_date(stamp, tz))) return std::nullopt;
    const auto date = Period::row_date(stamp, day, tz, session, how);
    if (date <= internal::session_period_key(bar_ms, tz, session, day)) return std::nullopt;
    // From the midnight of that date on, and so behind the evening at `bar_ms`.
    return Period::row_instant(wall_minute_ms(date * 1440, tz), day, tz, session);
}

std::optional<std::int64_t> source::PineStrategyHost::own_period_asked(
        std::int64_t bar_ms, const std::string& timeframe, const std::string& session, const std::string& sym_tz,
        const std::string& sym_session) const {
    const auto asked = calendar_period_for(timeframe);
    if (!session.empty() || asked == CalendarPeriod::NONE || sym_tz != syminfo_.timezone
        || sym_session != syminfo_.session) return std::nullopt;
    const auto own = own_period(bar_ms, asked);
    return own ? own : date_on_file(bar_ms);
}

std::int64_t source::PineStrategyHost::instant_in_session(
        std::int64_t bar_ms, const std::string& timeframe, const std::string& chart_tf, const std::string& sym_tz,
        const std::string& sym_session) const {
    if (!tf_is_daily_or_higher(clock_frame(chart_tf))) return bar_ms;
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return instant_in_session(bar_ms, timeframe, chart_tf, sym_tz, sym_session);
    }
    static const std::string none;
    const auto& asked = clock_frame(timeframe.empty() ? chart_tf : timeframe);
    if (const auto own = own_period_asked(bar_ms, asked, none, sym_tz, sym_session)) return *own;
    const auto unit = calendar_period_for(asked);
    return unit >= CalendarPeriod::WEEK ? dated_instant(bar_ms, sym_tz, sym_session, unit)
                                        : day_instant(bar_ms, sym_tz, sym_session);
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

// The hours count the bar of a date that they leave out, such as a Saturday, for the next one that they name. The
// close that they give to both.
static std::int64_t close_with_next_date(std::int64_t bar_ms, const SymInfo& symbol) {
    static const std::string single = "1D", none;
    const NativeDayPartitionScope nominal(nullptr);
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    return timeframe_time_close(bar_ms, single, none, none, single, symbol.timezone, symbol.session);
}

// Whether that next one has a bar, too: then the bar at `next_ms`, the one behind it, opens before this close.
static bool next_date_has_bar(std::int64_t bar_ms, std::int64_t next_ms, const SymInfo& symbol) {
    return next_ms < close_with_next_date(bar_ms, symbol);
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
        auto next = std::upper_bound(rows.begin(), rows.end(), bar_ms,
            [](std::int64_t ms, const Bar& row) { return ms < row.timestamp; });
        // The requests read a bar at its opening, and its own stamp can lie behind that. A week or a month that the run
        // joins can open by the hours on Friday's evening, though its Monday begins on Sunday's. Without a row on that
        // evening nothing shows a Saturday that trades.
        if (next != rows.end() && opening_of_row(next->timestamp) == bar_ms) ++next;
        else if (next == rows.begin() || next[-1].timestamp != bar_ms) return std::nullopt;
        if (next == rows.end()) return std::nullopt;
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
    const auto closes = close_with_next_date(bar_ms, syminfo_);
    if (*next_ms < closes) return day;
    // With Monday off the next bar opens behind that. In a file of days that end at their stamps one by day says itself
    // which date it is. But where the next bar ends on the Monday, that one trades, and its day holds both.
    const auto by_day = wall_minute_ms(
        day->ordinal * 1440 + native_calendar::first_day_part(*own_copy)->start_minutes(), tz);
    if (by_day < bar_ms && bar_ms <= day->spans.back().second && !foreign_context_
        && session_close_date(closes, tz) < session_close_date(*next_ms, tz)
        && detail::quiet_reads(*this).rows_end_at_stamps()) return day;
    const NativeDayPartitionScope nominal(nullptr);
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    // So does a stamp at midnight, by the exchange's clock or by UTC, which is only a date, unless the hours open a day
    // at this very time.
    const bool dated = bar_ms == wall_minute_ms(day->ordinal * 1440, tz) || bar_ms == day->ordinal * kMsPerDay;
    return dated && session_period_open_ms(bar_ms, tz, session, CalendarPeriod::DAY) != bar_ms ? day : std::nullopt;
}

SessionCorrections source::PineStrategyHost::left_out_dates(
        PineScheduler::InputView days, const PineScheduler::InputView* rows) const {
    SessionCorrections dates;
    const auto& session = syminfo_.session;
    const auto& off = syminfo_.session_holidays;
    // A chart of weeks or months can be joined from rows of whole days. One of these shows the date as the file's
    // own bar does.
    const bool of_days = row_unit() == CalendarPeriod::DAY && calendar_period_for(script_tf_) >= CalendarPeriod::WEEK;
    const auto trades_by_day = [&](const native_calendar::NativeSessionDay& day) {
        const auto opens = of_days ? day.origin_ms : wall_minute_ms(
            day.ordinal * 1440 + native_calendar::first_day_part(*calendar_hours())->start_minutes(),
            syminfo_.timezone);
        const auto* const row = std::lower_bound(rows->begin(), rows->end(), opens,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        if (!of_days) return row != rows->end() && row->timestamp < day.spans.back().second;
        const auto own = rows->end() - row > 1 ? left_out_day(row->timestamp, row[1].timestamp) : std::nullopt;
        return own && own->ordinal == day.ordinal;
    };
    // On the chart itself such a date has its bar and no more. As recorded on TradingView, its week, its month and
    // several days are those of the next date, which opens with the same night. Only if that one is off, by the run's
    // list or by the bars, the date counts for itself.
    const auto goes_on = [&](std::int64_t date, std::int64_t bar_ms, std::int64_t next_ms) {
        const internal::TradingCalendarScope listed(nullptr, nullptr, &syminfo_);
        return internal::TradingPeriod::goes_into(date, syminfo_.timezone, session)
            && next_date_has_bar(bar_ms, next_ms, syminfo_);
    };
    for (std::size_t i = 1; i < days.size(); ++i) {
        const auto bar_ms = days[i - 1].timestamp, next_ms = days[i].timestamp;
        const auto day = left_out_day(bar_ms, next_ms, rows != nullptr);
        if (!day || (rows ? !trades_by_day(*day) : goes_on(day->ordinal, bar_ms, next_ms))) continue;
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
        && sym_session == syminfo_.session && !asks_at_openings(*this);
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
    // A call with hours or a timezone of its own counts by those, and nobody's days off touch them.
    if (session.empty() && tz.empty()) warn_of_untold_days(tf, ChartClock::by_clock);
    if (const auto hours = internal::hours_beside_zone(session, tz, sym_session))
        return time_by_openings(instant_in_session(bar_ms, tf, chart_tf, sym_tz, sym_session), tf, *hours, tz, chart_tf,
                                sym_tz, sym_session);
    // On a chart of days the chart's own timeframe is the bar at work, and its time is `time`. A day that the run joins
    // can show the stamp of the exchange's bar beside it there, its date alone ahead of its opening. A stamp at a close
    // is no time of the day behind it.
    const auto opens = time_by_openings(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
    const bool own = session.empty() && (tf.empty() || internal::same_timeframe(tf, chart_tf))
        && calendar_period_for(chart_tf) == CalendarPeriod::DAY && tf_multiplier(chart_tf) == 1;
    const bool shown = own && (is_na(opens)
        || (bar_ms < opens && internal::TradingPeriod::only_a_date(bar_ms, sym_tz)));
    return shown && bar_ms == current_bar_.timestamp && !foreign_context_ && !running_request()
        && detail::quiet_reads(*this).aggregates_input() ? bar_ms : opens;
}

std::int64_t source::PineStrategyHost::time_by_openings(
        std::int64_t bar_ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart_tf, const std::string& sym_tz, const std::string& sym_session) const {
    if (const auto own = own_period_asked(bar_ms, tf.empty() ? chart_tf : tf, session, sym_tz, sym_session)) {
        const auto open = time_by_openings(*own, tf, session, tz, chart_tf, sym_tz, sym_session);
        return open == *own || open > bar_ms ? bar_ms : open;  // what opens with this bar has its time
    }
    if (names_charts_period(tf, session, chart_tf))
        return time_by_openings(bar_ms, "", session, tz, chart_tf, sym_tz, sym_session);
    if (asks_for_window_time(tf, session, tz, sym_tz, sym_session))
        if (auto* const run = detail::timeframe_change_state(*this); run && !run->in_window_time) {
            const bool running = bar_ms == current_bar_.timestamp;
            const auto ask = [&] {
                return time_by_openings(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
            };
            const auto inside = [&] {
                return counted_as_next(dated_instant(bar_ms, sym_tz, sym_session), sym_tz, sym_session);
            };
            return running && tf.back() != 'D' && calendar_period_for(chart_tf) == CalendarPeriod::DAY
                ? once_a_period(*run, false, bar_ms, tf, chart_tf, syminfo_, inside, ask)
                : once_a_window(*run, false, bar_ms, running, tf, chart_tf, syminfo_, ask);
        }
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return time_by_openings(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
    }
    const auto& text = tf.empty() ? chart_tf : tf;
    if (session.empty() && clock_frame(text) != text)
        return internal::TradingCalendarScope::part_open(
            bar_ms, time_by_openings(bar_ms, clock_frame(text), session, tz, chart_tf, sym_tz, sym_session),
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
    // The list of all trading days also says when a daily bar opens that came as one. A bar that the run joins from
    // shorter ones keeps its own opening. That can be the list's, too, ahead of the usual hours.
    if (session.empty() && calendar_period_for(asked) == CalendarPeriod::DAY && tf_is_daily_or_higher(chart)
        && !internal::TradingCalendarScope::corrected_day(bar_ms, sym_tz, sym_session))
        if (const auto day = internal::TradingCalendarScope::listed_bar(bar_ms, asked, sym_tz, sym_session);
            day && (day->open == bar_ms || !native_aggregates_input_bars()))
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
    if (session.empty() && tz.empty()) warn_of_untold_days(tf, ChartClock::by_clock);
    return time_close_by_openings(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
}

std::int64_t source::PineStrategyHost::time_close_by_openings(
        std::int64_t bar_ms, const std::string& tf, const std::string& session, const std::string& tz,
        const std::string& chart_tf, const std::string& sym_tz, const std::string& sym_session) const {
    if (const auto hours = internal::hours_beside_zone(session, tz, sym_session))
        return time_close_by_openings(instant_in_session(bar_ms, tf, chart_tf, sym_tz, sym_session), tf, *hours, tz,
                                      chart_tf, sym_tz, sym_session);
    if (const auto own = own_period_asked(bar_ms, tf.empty() ? chart_tf : tf, session, sym_tz, sym_session))
        return time_close_by_openings(*own, tf, session, tz, chart_tf, sym_tz, sym_session);
    if (names_charts_period(tf, session, chart_tf))
        return time_close_by_openings(bar_ms, "", session, tz, chart_tf, sym_tz, sym_session);
    if (asks_for_window_time(tf, session, tz, sym_tz, sym_session))
        if (auto* const run = detail::timeframe_change_state(*this); run && !run->in_window_time) {
            const bool running = bar_ms == current_bar_.timestamp;
            const auto ask = [&] {
                return time_close_by_openings(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
            };
            const auto inside = [&] {
                return counted_as_next(dated_instant(bar_ms, sym_tz, sym_session), sym_tz, sym_session);
            };
            return running && tf.back() != 'D' && calendar_period_for(chart_tf) == CalendarPeriod::DAY
                ? once_a_period(*run, true, bar_ms, tf, chart_tf, syminfo_, inside, ask)
                : once_a_window(*run, true, bar_ms, running, tf, chart_tf, syminfo_, ask);
        }
    if (lacks_own_days()) {
        const auto trading_days = scoped_trading_days();
        return time_close_by_openings(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
    }
    const auto& text = tf.empty() ? chart_tf : tf;
    static const std::string whole_day = "1D";
    const auto day_close = [&] {
        return time_close_by_openings(bar_ms, whole_day, session, tz, chart_tf, sym_tz, sym_session);
    };
    // Where U joins a night and a day, a trading date can last longer than 24 hours: a Monday's that opens on
    // Friday's evening, or one for which a day off before it trades. Recorded on TradingView on a chart of 15
    // minutes: the minutes of a longer bar are counted on from the opening of that date, over the weekend and the
    // day off, and its own close alone cuts them. Minutes that divide a day come to the same times anyway. The
    // bars of a chart or a request in these minutes begin their count again each day. Nothing is recorded of them,
    // and they end by that count.
    const auto counted_on = [&](std::int64_t end, const auto& closing) {
        if (is_na(end) || !counts_minutes_on(text, chart_tf)) return end;
        const std::int64_t opens = time_by_openings(bar_ms, whole_day, session, tz, chart_tf, sym_tz, sym_session);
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
    if (unit == CalendarPeriod::DAY && tf_multiplier(asked) == 1 && tf_is_daily_or_higher(chart)) {
        if (const auto day = left_out_day(stamp)) return day->spans.back().second;
        // Several entries give such a bar the close of the next date. The list of trading days knows its own one.
        if (const auto& hours = calendar_hours(); hours && hours->dated() && row_unit() == CalendarPeriod::DAY) {
            const auto day = internal::trading_day_of_row(stamp, own_row_stamps(), sym_tz, sym_session);
            if (day && day->by == internal::TradingDay::By::file
                && !internal::named_by_hours(day->date, sym_tz, sym_session)) return day->closes;
        }
    }
    // On a chart within the day a week and a month close where the next one opens, as pine_time() tells it.
    if (unit >= CalendarPeriod::WEEK && !tf_is_daily_or_higher(chart)) return read_opening(own);
    // Only the hours and the lists end a day. Where its last bars are missing, it ends at the
    // usual time all the same, as recorded on TradingView.
    return counted_time(bar_ms, asked, session, tz, chart, 0, true).value_or(own);
}

std::int64_t source::PineStrategyHost::own_close(std::int64_t open, const std::string& timeframe) const {
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    if (!within_day(timeframe)) {
        const auto close = time_close_by_openings(open, timeframe, "", "", timeframe, tz, session);
        // The rows of 1440 minutes end with the day, also where time_close() shows a moment more. On a date
        // that lasts longer than a day they end with their minutes.
        const auto& day = clock_frame(timeframe);
        return day == timeframe ? close
            : std::min({close, time_close_by_openings(open, day, "", "", timeframe, tz, session),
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

// A file of days can stamp each of them where the one before it closes. Then a bar at the close of a day off shows that
// the date behind it trades, such as a Saturday, also where nobody has told the run of that date.
bool source::PineStrategyHost::name_dates_behind_days_off(
        PineScheduler::InputView bars, internal::EarlyOpenings& openings) const {
    if (openings.unit != CalendarPeriod::DAY || syminfo_.session_holidays.empty()) return false;
    const auto rows = calendar_input();
    return internal::stamped_at_the_close_before(rows.data(), rows.size(), syminfo_.timezone, syminfo_.session)
        && internal::TradingCalendarScope::name_dates_behind_days_off(
            dated_symbol(&openings), bars.data(), bars.size(), openings);
}

// Whether the exchange's own days have no bar for `date`, which the hours leave out and the run's rows show in front of
// a day off. From the close of the date before up to that of the next one which trades a file has two bars, wherever it
// stamps them, and one if it lacks this date. A file that begins or ends in between doesn't say.
static bool lacks_date(const std::vector<Bar>& days, std::int64_t date, const SymInfo& symbol) {
    using Days = internal::TradingCalendarScope;
    using Period = internal::TradingPeriod;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const NativeDayPartitionScope nominal(nullptr);
    const Days lists(nullptr, nullptr, &symbol);
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    const auto* const part = hours ? native_calendar::first_day_part(*hours) : nullptr;
    if (!part) return false;
    const int opens = part->start_minutes();
    const auto by_day = [&](std::int64_t on) { return wall_minute_ms(on * 1440 + opens, tz); };
    const auto trades = [&](std::int64_t on) {
        const auto own = Days::corrected_day(by_day(on), tz, session);
        return own ? !own->carried : Period::extra_day(on, tz, session) == Period::ExtraDay::none;
    };
    auto before = date - 1;
    while (before > date - 8 && !trades(before)) --before;
    const auto next = Days::corrected_day(by_day(date), tz, session);
    if (!next || !next->carried) return false;
    const auto from = [&](std::int64_t ms) {
        return std::lower_bound(days.begin(), days.end(), ms,
            [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
    };
    const auto first = from(session_period_close_ms(by_day(before), tz, session, CalendarPeriod::DAY));
    const auto last = from(next->bounds.close);
    return first != days.begin() && last != days.end() && last - first < 2;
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
        // On a chart of the exchange's own days the bar of a date that the hours leave out counts for that date
        // if the next one is off, as if the run had listed it with the usual hours. What the run says of the date
        // comes first.
        if (of_days && openings.unit == CalendarPeriod::DAY && scheduler_.retained_input_is_chart()
            && hours && native_calendar::splits_overnight(*hours)) {
            openings.bars_of = left_out_dates(bars, nullptr);
            openings.dated = detail::with_dates(syminfo_, openings.bars_of);
        }
        // Any other rows show such a date where they open inside the hours, and trading on a day off can
        // count for it. With a night in front of the day it is one ahead of a listed day off, unless the exchange's
        // own days leave its rows to the next date.
        if (!openings.dated && hours) {
            internal::TradingCalendarScope::name_shown_dates(syminfo_, bars.data(), bars.size(), openings);
            const auto left_to_next = [&](const auto& row) {
                const auto date = native_calendar::native_civil_days(
                    row.first / 10000, row.first / 100 % 100, row.first % 100);
                return std::any_of(native_security_feeds_.begin(), native_security_feeds_.end(), [&](const auto& feed) {
                    return internal::native_feed_period(feed.tf) == internal::daily_feed_period
                        && lacks_date(feed.bars, date, syminfo_);
                });
            };
            auto& dates = openings.bars_of;
            const auto kept_dates = foreign_context_ || !native_calendar::splits_overnight(*hours) ? dates.end()
                : std::remove_if(dates.begin(), dates.end(), left_to_next);
            if (kept_dates != dates.end()) {
                dates.erase(kept_dates, dates.end());
                openings.dated = detail::with_dates(syminfo_, dates);
            }
        }
        (void)name_dates_behind_days_off(bars, openings);
        internal::TradingCalendarScope::find_early_openings(
            dated_symbol(&openings), bars.data(), bars.size(), openings);
    }
    return &**kept;
}

internal::RowsOfRun& source::PineStrategyHost::rows_of_run() const {
    auto& rows = foreign_context_ ? requested_session().rows : chart_clock_.rows;
    if (foreign_context_ && rows.mark) return rows;
    const auto history = calendar_input();
    // The run can end its history sooner than it was handed in.
    if (rows.mark && rows.history == history.data() && rows.count == history.size()) return rows;
    const auto& timeframe = foreign_context_ ? foreign_context_->tf : input_tf_;
    const bool within_a_day = internal::tf_is_shorter_than_day(timeframe);
    rows.take_history(history.data(), history.size(),
                      within_a_day ? std::int64_t{1000} * internal::tf_to_clock_seconds(timeframe) : 0);
    rows.prints = get_syminfo_metadata("closing_prints") > 0;
    return rows;
}

internal::TradingCalendarScope source::PineStrategyHost::scoped_trading_days(bool keep) const {
    const auto* const openings = early_openings(keep);
    const auto& rows = rows_of_run();
    const bool of_days = script_tf_seconds_ < 0 || script_tf_seconds_ >= kSecPerDay;
    if (foreign_context_)
        return {nullptr, foreign_context_->dates.get(), &dated_symbol(openings), openings, nullptr, &print_at, this,
                nullptr, &PineScheduler::row_before, of_days, nullptr, &rows, &requested_session().days_meet};
    const bool daily = !native_security_feeds_.empty() && has_native_daily_feed();
    const bool files_alone = !openings && !chart_clock_.files.days_on_file.empty();
    auto& meet = chart_clock_.days_meet;  // empty until the run has read its hours
    return {daily ? &chart_day_partition_ : nullptr, &symbol_calendar_, &dated_symbol(openings),
            files_alone ? &chart_clock_.files : openings, nullptr,
            &print_at, this, &stands_for, &PineScheduler::row_before, of_days, days_of_weeks(), &rows,
            meet ? &*meet : nullptr};
}

std::int64_t source::PineStrategyHost::stands_for(const void* host, std::int64_t stamp) {
    const auto& self = *static_cast<const PineStrategyHost*>(host);
    self.warn_of_untold_days();  // ta.vwap begins anew with each day, and only here the host hears of it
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

// Whether these rows have one at `ms`.
bool has_row(source::PineScheduler::InputView rows, std::int64_t ms) {
    const auto* const row = std::lower_bound(rows.begin(), rows.end(), ms,
        [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
    return row != rows.end() && row->timestamp == ms;
}

// Whether the day before ended with its print: its last row opens at its close, or stands apart behind a usual
// one that has a row. That one has come live, or it lies in `rows`, those of the warmup.
bool ended_with_print(const LiveCloses& live, source::PineScheduler::InputView rows, const SymInfo& symbol) {
    const auto last = live.day_before;
    if (last == LiveCloses::none) return false;
    if (Days::opens_at_close(last, symbol)) return true;
    const auto day = Days::usual_day(last, symbol.timezone, symbol.session);
    return day && day->close < last
        && (std::binary_search(live.prints.begin(), live.prints.end(), day->close) || has_row(rows, day->close));
}

// Whether the feed of a live run is known to send the prints at its closes: it has announced
// them, or the day before ended with one. A feed that trades outside its hours has none.
bool sends_prints(const source::PineStrategyHost& host, const LiveCloses& live,
                  source::PineScheduler::InputView rows, const SymInfo& symbol) {
    const auto* const spec = source::detail::run_spec(host);
    if (spec && spec->closing_prints) return true;
    return !live.outside && ended_with_print(live, rows, symbol);
}

// Whether the newest row, which lies at the close of its day, is the print there. Trading outside
// the hours says no. A feed without any on its usual days can still go on behind an early close,
// as recorded on TradingView for shares. So there it has to be known for its prints.
bool newest_is_print(const source::PineStrategyHost& host, const LiveCloses& live,
                     source::PineScheduler::InputView rows, const SymInfo& symbol) {
    return sends_prints(host, live, rows, symbol) || (!live.outside && !closes_early(live.close, symbol));
}

// Where trading ends at `ms` itself, if the feed has announced its prints. A live run can't know by then whether the
// market trades through a break or on a date that the hours leave out, so only that says what the row there is.
std::optional<Days::EndedTrading> announced_print(const source::PineStrategyHost& host, std::int64_t ms,
                                                  const SymInfo& symbol) {
    const auto* const spec = source::detail::run_spec(host);
    const auto ended = spec && spec->closing_prints ? Days::ended_trading(ms, symbol.timezone, symbol.session)
                                                    : std::nullopt;
    return ended && ended->close == ms ? ended : std::nullopt;
}

// Whether a row at `ms` is the print in front of a break.
bool print_at_break(const source::PineStrategyHost& host, std::int64_t ms, const SymInfo& symbol) {
    const auto print = announced_print(host, ms, symbol);
    return print && print->in_day;
}

// Whether the feed has announced one there each time.
bool sends_at_breaks(const source::PineStrategyHost& host) {
    const auto* const spec = source::detail::run_spec(host);
    return spec && spec->closing_prints && spec->prints_at_breaks;
}

// The day of a row at `ms`. A day can open at the close of the one before, as in 1700-1700, and in front of a date
// that the hours leave out the print there is still of the day that ended.
std::optional<Days::UsualDay> day_of_row(const source::PineStrategyHost& host, std::int64_t ms, const SymInfo& symbol) {
    const auto print = announced_print(host, ms, symbol);
    return Days::closing_day(print && !print->in_day ? ms - 1 : ms, symbol.timezone, symbol.session);
}

// Up to when the rows from `ms` on lie in its `day` and in the same part of the usual hours. No row of them shows
// anything that gives this day another close. None beside the usual hours, on a named date with its evening, and where
// the list of all trading days doesn't have this time: there the day of each row is looked for.
std::int64_t same_day_until(std::int64_t ms, const std::optional<Days::UsualDay>& day, const SymInfo& symbol,
                            const SessionDates& listed) {
    const auto* const hours = native_calendar::kept_calendar(symbol.session, symbol.timezone);
    const auto unnamed = Days::quiet_around(ms, symbol.timezone, symbol.session);
    std::pair<std::int64_t, std::int64_t> part{};
    if (!day || !hours || !native_calendar::in_session(*hours, ms, native_calendar::window_calendar_memo(*hours), &part)
        || !unnamed.holds(ms) || (!listed.empty() && !dated_session(listed, ms))) return LiveCloses::none;
    return std::min({day->close, day->until, part.second, unnamed.until});
}

// The record of a live run. It begins with what `rows`, those of its warmup, tell.
LiveCloses* live_closes(const source::PineStrategyHost& host, source::PineScheduler::InputView rows,
                        std::int64_t width, const SymInfo& symbol) {
    auto* const run = source::detail::timeframe_change_state(host);
    if (!run) return nullptr;
    auto& live = run->live_closes;
    if (live.newest != LiveCloses::none || rows.empty()) return &live;
    const auto outside = Days::first_outside(rows.data(), rows.size(), width, symbol);
    live.outside = outside <= rows.back().timestamp;
    const auto without_early = [&](const Bar* end) {
        while (end != rows.begin() && Days::traded_early(end[-1].timestamp, symbol)) --end;
        return end;
    };
    const Bar* const end = without_early(rows.end());
    if (end == rows.begin()) return &live;
    live.newest = end[-1].timestamp;
    const auto day = day_of_row(host, live.newest, symbol);
    if (!day) return &live;
    live.close = day->close;
    live.until = day->until;
    const Bar* const first = std::lower_bound(rows.begin(), end, day->from,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    if (first != end) live.first = first->timestamp;
    const Bar* const before = without_early(first);
    if (before != rows.begin()) live.day_before = before[-1].timestamp;
    // Its rows tell of the last one at a usual close (print_at), and not at an early one or in front of a break.
    if (live.newest == live.close && closes_early(live.close, symbol)) {
        // Early rows of the next date can stand behind it. They say nothing of it.
        live.outside = outside < live.newest;
        if (sends_prints(host, live, rows, symbol)) live.prints.push_back(live.close);
        live.outside = outside <= rows.back().timestamp;
    } else if (print_at_break(host, live.newest, symbol)) {
        live.prints.push_back(live.newest);
    }
    return &live;
}

// Whether the row at `ms` lies in a Monday's night on Friday's evening, where the hours have it, or in one on the
// evening right in front of that Monday. None for any other row, and on hours without a night apart from the day.
std::optional<bool> monday_on_friday(std::int64_t ms, const SymInfo& symbol, const SessionDates& listed_days) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const Days usual(nullptr, nullptr, nullptr);
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->dated() || !native_calendar::splits_overnight(*hours)) return std::nullopt;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    const auto any_day = native_calendar::hours_on_any_day(*hours, memo);
    const auto by_hours = native_calendar::session_day_at(*hours, ms, memo);
    const auto by_clock = native_calendar::session_day_at(any_day.calendar, ms, any_day.memo);
    if (!by_hours || !by_clock || by_clock->spans.empty()) return std::nullopt;
    const auto& night = by_clock->spans.front();
    if (ms < night.first || night.second <= ms) return std::nullopt;
    if (!by_hours->in_session_at(ms)) {
        const auto weekday = ((by_clock->ordinal + 4) % 7 + 7) % 7;
        return hours->trading_days() & (1u << (weekday + 1)) ? std::optional(false) : std::nullopt;
    }
    if (by_hours->ordinal == by_clock->ordinal) return std::nullopt;
    // The run can have listed a date in between, such as a Saturday. This night is its own then.
    const auto* const listed = dated_session(listed_days, ms);
    if (listed && internal::session_trading_date(listed->second, tz, session) < by_hours->ordinal) return std::nullopt;
    const Days lists(nullptr, nullptr, &symbol);
    const auto own = Days::corrected_day(ms, tz, session);
    return own && own->date < by_hours->ordinal ? std::nullopt : std::optional(true);
}

// Whether a feed of days stamps a Monday with Friday's evening, as the last weeks of its history show it. The first day
// behind a day off has the evening of the last day that traded then.
bool stamps_on_last_evening(source::PineScheduler::InputView rows, const SymInfo& symbol,
                            const SessionDates& listed_days) {
    const auto* const hours = native_calendar::kept_calendar(symbol.session, symbol.timezone);
    constexpr std::size_t weeks = 30;  // rows
    for (std::size_t back = 1; hours && back <= std::min(rows.size(), weeks); ++back) {
        const auto ms = rows.end()[-static_cast<std::ptrdiff_t>(back)].timestamp;
        // Of several entries each one says on which evening its dates open.
        const auto day = hours->dated() ? native_calendar::session_day_at(*hours, ms) : std::nullopt;
        if (day && !day->spans.empty() ? day->spans.front().first == ms && day->spans.back().second - ms > 2 * 86'400'000
                                       : monday_on_friday(ms, symbol, listed_days).value_or(false)) return true;
    }
    return false;
}

}  // namespace

std::int64_t source::PineScheduler::row_width(const PineStrategyHost& host) {
    const auto& timeframe = host.foreign_context_ ? host.foreign_context_->tf
        : host.scheduler_.retained_input_is_chart() ? host.script_tf_ : host.input_tf_;
    return std::int64_t{1000} * internal::tf_to_clock_seconds(timeframe);
}

void source::PineStrategyHost::name_unseen_bar(const Bar& chart) noexcept {
    // A carried slot has no trades, and nobody misses it.
    if (scheduler_.input_is_observed_ticks() && !(chart.volume > 0) && chart.high == chart.low) return;
    try {
        std::tm local{};
        decompose_ms_local(chart.timestamp, syminfo_.timezone, local);
        char opens[96];
        std::snprintf(opens, sizeof opens, "{\"first_day\":\"%04d-%02d-%02d\",\"first_time\":\"%02d:%02d\"",
                      local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min);
        detail::run_consumer(*this).record_live_run_warning(-1, "bars_in_no_chart_bar", std::string(opens)
            + ",\"hint\":\"this chart bar opens ahead of one that the script has had, so the script doesn't get it; a"
              " run over history shows it; session_corrections gives two dates the same hours, so give each hour to"
              " one date\"}");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(*this);
    }
}

namespace {

// Where a live run can part from a backtest over the same bars, as far as its start shows it. Each case has one line
// here: its name, what to say of it, and its facts, none where this start hasn't got the case. A line goes with the
// mend of its case.
struct LiveStart {
    const NativeExecutionConsumer& run;
    const NativeStrategyHost& host;
    const std::string &timezone, &chart;
    bool on_last_evening;  // whether the feed stamps a day with the evening of the last day that traded

    // This time by the clock of the exchange.
    std::string clock(std::int64_t ms) const {
        std::tm local{};
        decompose_ms_local(ms, timezone, local);
        char text[32];
        std::snprintf(text, sizeof text, "\"%02d:%02d\"", local.tm_hour, local.tm_min);
        return text;
    }
};
struct Parting {
    const char *name, *hint;
    std::string (*facts)(const LiveStart&);
};
constexpr Parting partings[]{
    {"hours_go_on_unseen",
     "The hours go on for a while behind this close, and no bar of the history opens there. If the feed sends one, the"
     " first one comes too late for the chart bar that has ended at the close: a backtest has it in that bar, and this"
     " run in none. From the next such close on the run waits for it. A history with such a bar in it spares you that."
     " A feed of single trades has no part in it.",
     [](const LiveStart& start) {
         const auto bar = start.run.close_without_late_rows(start.host);
         if (!bar) return std::string();
         const auto [opens, closes, until] = *bar;
         return "\"close\":" + start.clock(closes) + ",\"until\":" + start.clock(until);
     }},
    {"several_days_wait_for_the_next_row",
     "On a chart of several days, weeks or months the bar that ends with the first day behind a day off comes only with"
     " the next row of the feed, if the feed stamps that day with the evening of the last day that traded. Then its order"
     " goes out a trading day late; the trades are those of a backtest. Behind each row of the feed tell the run the time a"
     " few minutes after the close of its day, ahead of its evening (strategy_stream_advance_time, in pineforge-live an"
     " event of the type time), and the bar comes in time.",
     [](const LiveStart& start) {
         const auto off = start.on_last_evening ? start.run.day_off_before_waiting_bar(start.host) : std::nullopt;
         return off ? "\"timeframe\":\"" + start.chart + "\",\"day_off\":\"" + date_text(*off) + '"' : std::string();
     }},
    {"day_off_ends_unseen",
     "The list of all trading days has this date in the day of a later one, as a day off that trades for the next trading"
     " day, and it doesn't say when trading stops ahead of that day's close. Where such a stop cuts a chart bar short, the"
     " bar can come only with the next row of the feed: its order goes out one bar later than the backtest's. Give the"
     " later day hours of its own in session_corrections, with those of the day off in front, such as"
     " 0900F1-1500F1,0800-2350, and the bar comes in time.",
     [](const LiveStart& start) {
         const auto dates = start.run.date_in_later_day(start.host);
         return dates ? "\"day_off\":\"" + date_text(dates->first) + "\",\"counts_for\":\"" + date_text(dates->second) + '"'
                      : std::string();
     }},
};

}  // namespace

void source::PineStrategyHost::name_partings() noexcept {
    try {
        auto& run = detail::run_consumer(*this);
        // A saved run has named them at its own start, and its warnings come back with it.
        if (run.loads_saved_run()) return;
        const bool on_last_evening = row_unit() != CalendarPeriod::NONE && !run.rows_moved_to_openings()
            && stamps_on_last_evening(scheduler_.retained_input(), syminfo_, symbol_calendar_);
        std::string hint, cases;
        for (const auto& parting : partings) {
            const auto facts = parting.facts({run, *this, syminfo_.timezone, script_tf_, on_last_evening});
            if (facts.empty()) continue;
            hint += (hint.empty() ? "" : " ") + std::string(parting.hint);
            cases += std::string(",\"") + parting.name + "\":{" + facts + '}';
        }
        if (hint.empty()) return;
        std::string args = "{\"hint\":";
        internal::canonical_json::append_json_string(args, hint);
        run.record_live_run_warning(-1, "live_run_can_part", args + cases + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(*this);
    }
}

void source::PineStrategyHost::name_traded_day_off(std::int64_t ms) const noexcept {
    // A list of all trading days says ahead which bars a day has.
    const auto& off = syminfo_.session_holidays;
    if (off.empty() || !symbol_calendar_.empty()) return;
    try {
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto filed = Days::corrected_day(ms, tz, session);
        // Where the next date's own hours hold it, they have said so ahead.
        if (!filed || !filed->carried || filed->held.value_or(false)) return;
        const Days usual(nullptr, nullptr, nullptr);  // the date that the hours alone give it
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        const auto day = hours ? native_calendar::session_day_at(*hours, ms) : std::nullopt;
        if (!day) return;
        const auto date = native_calendar::native_civil_date(day->ordinal);
        if (std::find(off.begin(), off.end(), date.year * 10000 + date.month * 100 + date.day) == off.end()) return;
        std::tm local{};
        decompose_ms_local(ms, tz, local);
        char facts[160];
        std::snprintf(facts, sizeof facts,
                      "{\"day_off\":\"%04lld-%02d-%02d\",\"first_day\":\"%04d-%02d-%02d\",\"first_time\":\"%02d:%02d\"",
                      static_cast<long long>(date.year), date.month, date.day, local.tm_year + 1900, local.tm_mon + 1,
                      local.tm_mday, local.tm_hour, local.tm_min);
        NativeExecutionConsumer::bound(*this).record_live_run_warning(
            -1, "bars_on_named_day_off", std::string(facts)
                + ",\"hint\":\"this date is named as a day off, and the feed has bars on it; they count for the next"
                  " trading day, as in a backtest; until they came the run took the day for closed, so a time_close()"
                  " of several days, a week or a month that ends in front of it was a later one than in a backtest; if"
                  " the date trades for itself, take it off session_holidays; if it trades for the next trading day,"
                  " the list of all trading days (symbol_calendar_days) tells the run so ahead\"}");
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void source::PineStrategyHost::note_live_close(std::int64_t ms) const {
    const auto rows = scheduler_.retained_input();
    if (foreign_context_ || row_unit() != CalendarPeriod::NONE
        || (!rows.empty() && ms <= rows.back().timestamp)) return;
    auto* const noted = detail::timeframe_change_state(*this);
    if (noted && ms <= noted->live_closes.newest) return;
    // Nearly every row lies in the day of the one before it. Then nobody has to look for it again.
    if (noted && ms < noted->live_closes.same_until) {
        noted->live_closes.newest = ms;
        return;
    }
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::live_days_for_test;
#endif
    const auto trading_days = scoped_trading_days();
    const auto width = PineScheduler::row_width(*this);
    auto* const live = live_closes(*this, rows, width, syminfo_);
    if (!live || ms <= live->newest) return;
    if (ms > live->close) name_traded_day_off(ms);
    if (ms > live->close && !live->outside) live->outside = Days::trades_outside(live->newest, ms, width, syminfo_);
    const auto day = day_of_row(*this, ms, syminfo_);
    const auto same_until = same_day_until(ms, day, syminfo_, symbol_calendar_);
    // A row in the usual trading of its day is no early one.
    if (ms > live->close && same_until <= ms && Days::traded_early(ms, syminfo_)) return;
    bool trades = true;  // the hours or an earlier row show that its date does
    const bool behind = ms >= live->until;
    // A date can get hours of its own while the run is in it.
    if (behind || lists_trading_days()) {
        if (behind && !(day && day->until == live->until)) {  // it opens a day
            trades = day && day->trades;
            live->day_before = live->newest;
            live->first = ms;
            live->until = day ? day->until : ms;
            if (!live->mondays_on_friday) {
                live->mondays_on_friday = monday_on_friday(ms, syminfo_, symbol_calendar_);
                // The openings that were named without it are asked again.
                auto* const run = live->mondays_on_friday ? detail::timeframe_change_state(*this) : nullptr;
                if (run) {
                    run->answers = {};
                    run->read_openings = {};
                    run->stepped.clear();
                    run->next_stepped = 0;
                }
            }
        }
        live->close = day ? day->close : LiveCloses::none;
    }
    live->newest = ms;
    if (trades && (ms == live->close ? newest_is_print(*this, *live, rows, syminfo_)
                                     : print_at_break(*this, ms, syminfo_)))
        live->prints.push_back(ms);
    live->same_from = ms;
    live->same_until = same_until;
    live->ahead_until = ms < same_until ? same_until - width : LiveCloses::none;
}

bool source::PineStrategyHost::print_at(const void* host, std::int64_t close, std::int64_t ms) {
    const auto& self = *static_cast<const PineStrategyHost*>(host);
    const bool live = self.scheduler_.retains_stream() && !self.foreign_context_;
    const bool by_day = self.row_unit() != CalendarPeriod::NONE;  // such rows show no print
    // Its row opens at the close itself, also where trades make it. The next row can be due soon behind that.
    if (ms != close || (by_day && (live || self.foreign_context_))) return false;
    const auto& symbol = self.syminfo_;
    auto rows = by_day ? PineScheduler::InputView{} : self.calendar_input();
    auto width = PineScheduler::row_width(self);
    const bool early = closes_early(close, symbol);
    if (!live || (!rows.empty() && (early ? close < rows.back().timestamp : close <= rows.back().timestamp))) {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        // The chart's own bars can lack the print that a feed beside them has.
        const bool beside = !self.foreign_context_ && self.aux_security_feed_enabled();
        if (beside && !has_row(rows, close)) {
            rows = {self.aux_security_bars_.data(), self.aux_security_bars_.size()};
            width = std::int64_t{1000} * internal::tf_to_clock_seconds(self.aux_security_input_tf_);
        }
        if (beside && self.aux_security_finer_feed_enabled() && !has_row(rows, close)) {
            const auto& finer = self.aux_security_finer_feed_->rows();
            rows = {finer.data(), finer.size()};
            width = std::int64_t{1000} * self.aux_security_finer_feed_->seconds();
        }
#endif
        return Days::has_print(close, rows.data(), rows.size(), width, symbol,
                               self.get_syminfo_metadata("closing_prints") > 0)
            // Behind an early close a feed or a bar of the chart beside these rows can go on, too.
            && (!early || self.foreign_context_ || !self.goes_on_from(close + 1));
    }
    const auto* const known = live_closes(self, rows, width, symbol);
    if (!known) return false;
    if (std::binary_search(known->prints.begin(), known->prints.end(), close)) return true;
    // One that still has to come, at the close of the day or in front of a break in it.
    if (close <= known->newest) return false;
    return close == known->close ? sends_prints(self, *known, rows, symbol)
        : close < known->close && sends_at_breaks(self) && print_at_break(self, close, symbol);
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
    const auto* const live = live_closes(self, rows, row_width(self), self.syminfo_);
    if (!live || live->newest <= known) return known;
    return live->newest < ms ? live->newest : live->first < ms ? live->first : live->day_before;
}

std::optional<std::int64_t> source::PineStrategyHost::own_part_ends(std::int64_t ms, std::int64_t until) const {
    if (!scheduler_.retains_stream() || !sends_at_breaks(*this)) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    const auto day = trading_days.corrected_day(ms, syminfo_.timezone, syminfo_.session);
    return day && day->held.value_or(false) ? day->stops_before(until + 1, ms, syminfo_.timezone) : std::nullopt;
}

bool source::PineStrategyHost::print_follows(std::int64_t close, const TimeframeAggregator* request) const {
    if (!scheduler_.retains_stream() || foreign_context_) return false;
    // A bar shorter than the chart's ends with the last row of such a part, as over history. Any other one takes the
    // print as well.
    const bool shorter = request && request->target_seconds() < script_tf_seconds_;
    if (!internal::TradingCalendarScope::closing_print(close, syminfo_.timezone, syminfo_.session)
        && (shorter || !own_part_ends(close - 1, close))) return false;
    // Among rows that are the chart's own bars a print of the history is a chart bar by itself, also where the chart's
    // grid has it inside the bar before, as at 15:30 on hours that begin at 9:15.
    const auto chart = detail::run_consumer(*this).script_calendar_interval(close);
    if ((chart && chart->open_ms == close)
        || (!native_aggregates_input_bars() && has_row(scheduler_.retained_input(), close)))
        return !request || !request->prints_apart();
    return calling_request() && calling_inputs_end() <= close;
}

std::optional<std::int64_t> source::PineStrategyHost::print_behind(std::int64_t at,
                                                                   const TimeframeAggregator* request) const {
    if (!scheduler_.retains_stream() || foreign_context_) return std::nullopt;
    // Nearly every row ends ahead of the close of its day and of any break, and every request asks for every row.
    const auto* const run = detail::timeframe_change_state(*this);
    if (run && run->live_closes.same_from <= at && at < run->live_closes.ahead_until) return std::nullopt;
    // The warmup knows the rows behind its own.
    const auto rows = scheduler_.retained_input();
    if (!rows.empty() && at < rows.back().timestamp) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    const auto width = std::int64_t{1000} * internal::tf_to_clock_seconds(input_tf_);
    auto close = own_part_ends(at, at + width);
    if (!close) {
        const auto day = Days::closing_day(at, syminfo_.timezone, syminfo_.session);
        if (!day || at >= day->close) return std::nullopt;
        close = day->close;
        const auto ended = sends_at_breaks(*this)
            ? Days::ended_trading(at + width, syminfo_.timezone, syminfo_.session) : std::nullopt;
        if (ended && ended->in_day && at < ended->close) close = ended->close;
    }
    return *close - at <= width && print_follows(*close, request) ? close : std::nullopt;
}

bool source::PineStrategyHost::ends_with_print(std::int64_t close) const {
    if (native_calendar::closes_usual_day(syminfo_, &symbol_calendar_, close)) return true;
    const auto trading_days = scoped_trading_days();
    const auto ended = Days::ended_trading(close, syminfo_.timezone, syminfo_.session);
    // A date can close at another time than usual, by its own hours or by the list: early, late, or behind an evening
    // alone. What trades on a day off counts for the next date, so no day ends there.
    const auto filed = trading_days.corrected_day(close - 1, syminfo_.timezone, syminfo_.session);
    if (ended && ended->close == close && !ended->in_day && !(filed && filed->carried)
        && native_calendar::closes_trading_day(syminfo_, symbol_calendar_, close)) return true;
    if (!sends_at_breaks(*this)) return false;
    if (own_part_ends(close - 1, close)) return true;
    const auto print = announced_print(*this, close, syminfo_);
    if (!print || print->in_day) return print.has_value();
    // The hours close a day with the night in front of a weekend. It goes on into Monday's, so the pause is a break.
    const auto date = internal::session_trading_date(close, syminfo_.timezone, syminfo_.session);
    return internal::TradingPeriod::goes_into(date, syminfo_.timezone, syminfo_.session).has_value();
}

std::optional<std::int64_t> source::PineStrategyHost::print_due_behind(std::int64_t at,
                                                                       const TimeframeAggregator* request) const {
    if (!scheduler_.retains_stream()) return std::nullopt;
    const auto* const spec = detail::run_spec(*this);
    const bool announced = spec && spec->closing_prints;
    // Without a list and dates of its own a run knows no early close.
    if (!announced && !lists_trading_days()) return std::nullopt;
    note_live_close(at);
    const auto print = print_behind(at, request);
    if (!print || !ends_with_print(*print)) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    return announced || closes_early(*print, syminfo_) ? print : std::nullopt;
}

std::optional<std::int64_t> source::PineStrategyHost::listed_day_ahead(
        const TimeframeAggregator& request, std::int64_t row_ms) const {
    // A row of a day can be stamped ahead of its own day's opening.
    const auto& days = symbol_calendar_;
    if (days.empty() || request.calendar_period() < CalendarPeriod::WEEK || !scheduler_.retains_stream()
        || !internal::tf_is_shorter_than_day(input_tf_)) return std::nullopt;
    const auto next = std::upper_bound(days.begin(), days.end(), row_ms,
        [](std::int64_t ms, const auto& day) { return ms < day.first; });
    const auto length = std::int64_t{1000} * internal::tf_to_clock_seconds(input_tf_);
    if (next == days.begin() || next == days.end() || row_ms + length < next[-1].second) return std::nullopt;
    // Live trades make their row by the hours' grid. It can open ahead of its own day, and that one opens inside it.
    if (next[-1].second <= row_ms && next->first < row_ms + length) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    return request.period_changes(row_ms, next->first) ? std::nullopt : std::optional(next->first);
}

std::optional<SessionPeriod> source::PineStrategyHost::own_bar_beside_list(
        const TimeframeAggregator& request, const std::string& timeframe, std::int64_t ms) const {
    const auto& days = symbol_calendar_;
    if (days.empty() || foreign_context_ || request.calendar_period() == CalendarPeriod::NONE
        || !is_chart_timeframe(timeframe) || request.has_native_periods() || !scheduler_.retains_stream()
        || !internal::tf_is_shorter_than_day(input_tf_)) return std::nullopt;
    const auto frame = native_calendar::parse_timeframe(timeframe);
    const auto bar = NativeExecutionConsumer::bound(*this).script_calendar_interval(ms);
    if (!frame || frame->count() != 1 || !bar) return std::nullopt;
    // The listed days in that bar.
    const auto first = std::upper_bound(days.begin(), days.end(), bar->open_ms,
        [](std::int64_t at, const auto& day) { return at < day.second; });
    const auto behind = std::lower_bound(first, days.end(), bar->next_period_open_ms,
        [](const auto& day, std::int64_t at) { return day.first < at; });
    if (first == behind) return std::nullopt;
    const auto opens_with_it = [&](const auto& day) {
        const auto its = dated_period(days, day, day.second - 1, *frame, syminfo_.timezone, syminfo_.session);
        return its && its->open == bar->open_ms;
    };
    if (opens_with_it(*first) && opens_with_it(behind[-1])) return std::nullopt;
    return SessionPeriod{bar->open_ms, behind[-1].second};
}

std::optional<AggregatedBar> source::PineStrategyHost::take_bar_beside_list(
        TimeframeAggregator& request, const Bar& row, const std::string& timeframe,
        std::optional<std::int64_t> next) const {
    const auto bar = own_bar_beside_list(request, timeframe, row.timestamp);
    if (!bar) return std::nullopt;
    // A closing print can still come, stamped at the close.
    const auto end = row.timestamp + std::int64_t{1000} * request.input_seconds();
    return request.feed(row, *bar, next && *next <= bar->close ? std::min(end, bar->close - 1) : end);
}

std::optional<std::int64_t> source::PineStrategyHost::opening_behind_break(std::int64_t row_ms) const {
    // Most markets trade without a break, and each of their live rows comes by here.
    const auto& usual = calendar_hours();
    if (!usual || usual->max_window_count() < 2) return std::nullopt;
    const auto* const hours = scheduler_.retains_stream()
        ? native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone) : nullptr;
    const auto input = native_calendar::parse_timeframe(input_tf_);
    if (!hours || !input || !input->is_fixed()) return std::nullopt;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    const auto row = native_calendar::interval_containing(*hours, *input, row_ms, memo);
    if (!row || row->next_input_open_ms <= row->last_traded_close_ms) return std::nullopt;
    const auto opens = row->next_input_open_ms;
    // Such a break lies inside one day of the hours. The way from a Saturday to the Monday isn't one, though the
    // Saturday counts for that date where nobody has told the run of it.
    const auto day = native_calendar::session_day_at(*hours, row_ms, memo);
    if (!day || !day->holds(opens)) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    const bool same_day = trading_days.trading_day_ms(row_ms) == trading_days.trading_day_ms(opens);
    return same_day && !trading_days.passed_close(opens, syminfo_.timezone, syminfo_.session)
        ? std::optional(opens) : std::nullopt;
}

std::optional<std::int64_t> source::PineStrategyHost::due_after(
        std::int64_t open_ms, std::int64_t chart_open_ms, bool* beside, bool runs) const {
    const auto& run = NativeExecutionConsumer::bound(*this);
    // The requests wait with the chart bar for a closing print that the feed has announced.
    if (const auto print = run.closing_print_due(*this, open_ms)) {
        if (beside) *beside = true;
        return print;
    }
    // They wait alone for one that opens a chart bar of its own.
    if (const auto print = print_due_behind(open_ms)) return print;
    const auto* const spec = detail::run_spec(*this);
    // A trading calendar gives the ends of its days without a next input. Only behind an early
    // one the chart bar can still take an input that these days don't tell of.
    const bool listed = !symbol_calendar_.empty();
    if (!listed && syminfo_.session_corrections.empty() && syminfo_.session_holidays.empty()
        && !(spec && spec->closing_prints)) return opening_behind_break(open_ms);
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
    // Behind the print of such a part its own hours open again, whatever the usual ones have there.
    if (own_part_ends(at - 1, at))
        if (const auto opens = run.next_opening(at, any_time); opens != any_time) return opens;
    // A listed date can trade on after the usual hours.
    const auto behind = open_ms + native_calendar::fixed_bucket_ms(*input);
    if (!listed && behind > open_ms && behind < slot->next_input_open_ms
        && !native_calendar::closed_until(*hours, symbol, behind, open_ms, any_time, memo)) return behind;
    // A later date can have the trading of this one in its hours, as that of a short holiday. They say when the next
    // row comes, also if nobody has told that the holiday is off. Where they don't know it, the usual hours do.
    const auto held = listed ? std::nullopt
        : trading_days.corrected_day(at, syminfo_.timezone, syminfo_.session);
    if (held && held->carried && held->held.value_or(false))
        if (const auto opens = run.next_opening(at, any_time); opens != any_time) return opens;
    // The usual hours skip a date that they leave out, such as a Saturday. With hours of its own it opens all
    // the same.
    auto due = listed || syminfo_.session_corrections.empty() ? slot->next_input_open_ms
        : run.next_opening(at, slot->next_input_open_ms);
    const auto day = trading_days.corrected_day(due, syminfo_.timezone, syminfo_.session);
    const bool own_hours = day && !day->carried;
    // A shorter bar can still come ahead of such hours, beside them. The bar of the day opens with them.
    if (own_hours && !input->is_fixed()) due = std::max(due, day->bounds.open);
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
    if (listed) return opening_behind_break(open_ms);
    return native_calendar::next_open_with_bars(*hours, symbol, *input, next, open_ms, any_time, memo);
}

std::int64_t source::PineStrategyHost::pine_time_tradingday_calendar(std::int64_t bar_ms) const {
    warn_of_untold_days();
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
    } else {
        bar_ms = days.within_ended_day(bar_ms, syminfo_.timezone, syminfo_.session);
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
