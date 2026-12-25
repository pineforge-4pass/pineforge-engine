#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <orders/sizes.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/quantity_intent.hpp>
#include "order_link_run.hpp"
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../engine_internal.hpp"
#include "../native_calendar_memo.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_feed_period.hpp"
#include "../session_grid_policy.hpp"
#include "../timezone.hpp"
#include "pine_host_reads.hpp"
#include "pine_run_failure.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace pineforge::source {

namespace {

void throw_named_refusal(const NativeRunSpec&, NativeRunSpecValidation);
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::uint64_t fnv_append(std::uint64_t value, const void* bytes, std::size_t size) noexcept {
    const auto* p = static_cast<const unsigned char*>(bytes);
    for (std::size_t i = 0; i < size; ++i) {
        value ^= p[i];
        value *= 1099511628211ULL;
    }
    return value;
}

std::uint64_t fnv_string(std::string_view value) noexcept {
    return fnv_append(1469598103934665603ULL, value.data(), value.size());
}

void copy_pending_string(std::string_view value, char* out, std::uint8_t* truncated,
                         std::uint64_t* hash) noexcept {
    *hash = fnv_string(value);
    const std::size_t size = std::min<std::size_t>(value.size(), 63U);
    if (size != 0) std::memcpy(out, value.data(), size);
    out[size] = '\0';
    *truncated = value.size() > size ? 1U : 0U;
}

void copy_pending_prefixed_string(std::string_view prefix, std::string_view value,
                                  char* out, std::uint8_t* truncated,
                                  std::uint64_t* hash) noexcept {
    // The public mirror is callable with allocation disabled. Hash and copy
    // the synthetic close prefix in-place instead of materializing a string.
    std::uint64_t digest = fnv_append(
        1469598103934665603ULL, prefix.data(), prefix.size());
    *hash = fnv_append(digest, value.data(), value.size());
    const std::size_t total = prefix.size() + value.size();
    const std::size_t prefix_size = std::min<std::size_t>(prefix.size(), 63U);
    if (prefix_size != 0) std::memcpy(out, prefix.data(), prefix_size);
    const std::size_t value_size = std::min<std::size_t>(
        value.size(), 63U - prefix_size);
    if (value_size != 0)
        std::memcpy(out + prefix_size, value.data(), value_size);
    out[prefix_size + value_size] = '\0';
    *truncated = total > prefix_size + value_size ? 1U : 0U;
}

int mirror_order_type(PineOrderFamily family) noexcept {
    switch (family) {
    case PineOrderFamily::Entry: return 1;
    case PineOrderFamily::Order: return 3;
    case PineOrderFamily::Close:
    case PineOrderFamily::CloseAll:
    case PineOrderFamily::ExitLimit:
    case PineOrderFamily::ExitStop:
    case PineOrderFamily::ExitTrail: return 2;
    case PineOrderFamily::Margin:
    case PineOrderFamily::Risk: return 0;
    }
    return 0;
}

double nearest_tick(double value, double tick, double unit) noexcept {
    return order_action::nearest_tick(value, tick, 0.0, unit).mark;
}

NativeFeeKind fee_kind_for(int commission_type) noexcept {
    switch (static_cast<CommissionType>(commission_type)) {
    case CommissionType::CASH_PER_CONTRACT: return NativeFeeKind::CashPerUnit;
    case CommissionType::CASH_PER_ORDER: return NativeFeeKind::CashPerExecution;
    case CommissionType::PERCENT: return NativeFeeKind::Percent;
    }
    // The two enums cover the same three values. Leave an unknown value
    // for the run spec's fee-kind validation.
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    return static_cast<NativeFeeKind>(commission_type);
}


} // namespace

PineExecutionAdapter::PineExecutionAdapter() { pending_view_.owner_ = this; }

PineExecutionAdapter::PineExecutionAdapter(NativeStrategyHost& host) : PineExecutionAdapter() {
    bind(host);
}

void PineExecutionAdapter::bind(NativeStrategyHost& host) noexcept {
    host_ = &host;
    pine_view_host_ = nullptr;
}

// The bound host's PineStrategyHost view: dynamic_cast's answer, taken once
// per host instead of at every call site (several a bar), and again at every
// bind and run begin. The handle-preserving reissue change: an adapter member; it was a thread_local
// memo (keyed by the host, its object and its dynamic type), and a strategy
// module is dlopen'd, where every thread_local read is a dynamic TLS lookup.
// The adapter is its host's own member, bound to it at construction, and a
// host's dynamic type is fixed once the adapter can be asked.
PineStrategyHost* PineExecutionAdapter::pine_view_of(NativeStrategyHost* host) const noexcept {
    if (host != pine_view_host_) {
        pine_view_host_ = host;
        pine_view_ = host ? dynamic_cast<PineStrategyHost*>(host) : nullptr;
    }
    return pine_view_;
}

namespace {
[[noreturn]] void refuse_unbound_adapter() {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                  "Pine execution adapter is not bound to a native host");
}
}  // namespace

// The refusal is out of line so this check is a test and a load wherever it
// inlines (the per-pump state cache: the adapter reads its host through it at every read).
NativeStrategyHost& PineExecutionAdapter::require_host() const {
    if (!host_) refuse_unbound_adapter();
    return *host_;
}

// The kind of the cache below (pine_host_reads.hpp, the per-pump state cache).
const char detail::kPineRunCacheKind = 0;

// The per-pump state cache (pine_host_reads.hpp): the running spec's facts the host reads
// every bar, taken once per run into the adapter's cache. Only a running spec
// is fixed for the run the cache belongs to. Any other cache the consumer holds (another
// adapter bound to the same host, an earlier run) is replaced, never read.
void detail::take_run_facts(NativeExecutionConsumer& consumer,
                            const PineExecutionAdapter& adapter, std::uint64_t run) {
    if (!consumer.running()) return;
    PineRunCache* facts = run_cache(consumer, &adapter, run);
    if (!facts) {
        try {
            auto fresh = std::make_unique<PineRunCache>();
            fresh->owner = &adapter;
            fresh->run = run;
            facts = static_cast<PineRunCache*>(consumer.adopt_host_cache(std::move(fresh)));
        } catch (const std::bad_alloc&) {
            return;
        }
    }
    if (facts) facts->aggregates_input_bars = consumer.aggregates_input();
}

void PineExecutionAdapter::release_run_results() noexcept {
    history_coverage_.release();
}

void PineExecutionAdapter::reset_for_run() {
    history_coverage_.clear();
    history_observations_digest_ = 1469598103934665603ULL;
    pine_view_host_ = nullptr;
    coof_recalc_active_ = false;
    stream_mode_ = false;
    last_bar_dual_entry_path_ = 0;
}



void PineExecutionAdapter::set_configuration(const PineStrategyConfig& config) noexcept {
    // With the gaps between the fields: follow_configuration() compares all bytes.
    static_assert(std::is_trivially_copyable_v<PineStrategyConfig>);
    std::memcpy(&config_, &config, sizeof config);
    if (config.calc_on_every_history_tick) {
        // Only the adapter normalizes these switches. The order walk gets
        // the declared values, just as it does at the start of a run.
        config_.process_orders_on_close = false;
        config_.calc_on_order_fills = false;
    }
    if (config.backtest_fill_limits_assumption < 0) {
        std::fprintf(stderr,
                     "pineforge: warning: backtest_fill_limits_assumption=%d clamped to 0\n",
                     config.backtest_fill_limits_assumption);
        config_.backtest_fill_limits_assumption = 0;
    }
    if (auto* pine = pine_view_of(host_)) pine->link_.run_->configure_calls(config);
}

void PineExecutionAdapter::follow_configuration(const PineStrategyConfig& config) noexcept {
    // Bytes, since a margin nobody declared is no number and equals nothing.
    const auto* pine = pine_view_of(host_);
    if (pine && pine->link_.run_->configured
        && std::memcmp(&config_, &config, sizeof config) == 0) return;
    set_configuration(config);
}

void PineExecutionAdapter::set_begin_mode(bool is_stream) noexcept {
    stream_mode_ = is_stream;
}

const char* instrument_feed_field_name(NativeRunSpecField field) noexcept {
    switch (field) {
    case NativeRunSpecField::InstrumentFeedInstrument: return "instrument_feed_instrument";
    case NativeRunSpecField::InstrumentFeedTimeframe: return "instrument_feed_timeframe";
    case NativeRunSpecField::InstrumentFeedBars: return "instrument_feed_bars";
    case NativeRunSpecField::InstrumentFeedClose: return "instrument_feed_close";
    case NativeRunSpecField::InstrumentFeedColumns: return "instrument_feed_columns";
    case NativeRunSpecField::SubscriptionInstrument: return "subscription_instrument";
    default: return nullptr;
    }
}

static RunFailureValue run_spec_field_failure(NativeRunSpecField field,
                                              const char*& name) noexcept {
    using F = NativeRunSpecField;
    const char* symbol = nullptr;
    const char* setting = nullptr;
    const char* option = nullptr;
    const char* feed = instrument_feed_field_name(field);
    switch (field) {
    case F::Ticker: symbol = "ticker"; break;
    case F::TickerId: symbol = "ticker_id"; break;
    case F::Type: symbol = "type"; break;
    case F::Currency: symbol = "currency"; break;
    case F::BaseCurrency: symbol = "base_currency"; break;
    case F::Description: symbol = "description"; break;
    case F::Country: symbol = "country"; break;
    case F::SessionCorrections: symbol = "session_corrections"; break;
    case F::SessionHolidays: symbol = "session_holidays"; break;
    case F::VolumeType: symbol = "volume_type"; break;
    case F::Timezone: symbol = "timezone"; break;
    case F::Session: symbol = "session"; break;
    case F::ChartTimezone: symbol = "chart_timezone"; break;
    case F::PointValue: symbol = "point_value"; break;
    case F::AccountFx: symbol = "account_fx"; break;
    case F::PriceTick: symbol = "price_tick"; break;
    case F::QuantityGrid:
        name = nullptr;
        return make_run_failure(RunFailureCode::lot_grid_rejected, {});
    case F::InitialCapital: setting = "initial_capital"; break;
    case F::SlippageTicks: setting = "slippage_ticks"; break;
    case F::FeeKind: setting = "fee_kind"; break;
    case F::FeeValue: setting = "fee_value"; break;
    case F::CloseExecution: setting = "close_execution"; break;
    case F::MaxAbsUnits: setting = "max_abs_units"; break;
    case F::MaxOpenLots: setting = "max_open_lots"; break;
    case F::AllowedOpenDirections: setting = "allowed_open_directions"; break;
    case F::InitialMarginFraction: setting = "initial_margin_fraction"; break;
    case F::PriceGrid: setting = "price_grid"; break;
    case F::GridRounding: setting = "grid_rounding"; break;
    case F::MarginModel: setting = "margin_model"; break;
    case F::MarginInitial: setting = "margin_initial"; break;
    case F::MarginMaintenance: setting = "margin_maintenance"; break;
    case F::MarginSizing: setting = "margin_sizing"; break;
    case F::MarginCallMultiple: setting = "margin_call_multiple"; break;
    case F::MarginMinUnits: setting = "margin_min_units"; break;
    case F::MarginCheck: setting = "margin_check"; break;
    case F::MarginEquityBasis: setting = "margin_equity_basis"; break;
    case F::MarginLevelBase: setting = "margin_level_base"; break;
    case F::Calculation: setting = "calculation"; break;
    case F::OpenBarView: setting = "open_bar_view"; break;
    case F::RiskLimits: setting = "risk_limits"; break;
    case F::RiskDrawdown: setting = "risk_drawdown"; break;
    case F::RiskIntradayLoss: setting = "risk_intraday_loss"; break;
    case F::RiskLossDays: setting = "risk_loss_days"; break;
    case F::RiskFillsPerDay: setting = "risk_fills_per_day"; break;
    case F::RiskDayBasis: setting = "risk_day_basis"; break;
    case F::RiskAction: setting = "risk_action"; break;
    case F::QuantityTolerance: setting = "quantity_tolerance"; break;
    case F::InputTimeframe: option = "input_timeframe"; break;
    case F::ScriptTimeframe: option = "script_timeframe"; break;
    case F::IntrabarTimeframe: option = "intrabar_timeframe"; break;
    case F::IntrabarSamples: option = "intrabar_samples"; break;
    case F::IntrabarDistribution: option = "intrabar_distribution"; break;
    case F::IntrabarVolumeSamples: option = "intrabar_volume_samples"; break;
    case F::IntrabarSampleEligibility: option = "intrabar_sample_eligibility"; break;
    case F::PathOrder: option = "path_order"; break;
    // The other symbols' feeds the harness installed (strategy_set_symbol_feed):
    // symbol_feeds_refused, named by instrument_feed_field_name above.
    case F::InstrumentFeedInstrument:
    case F::InstrumentFeedTimeframe:
    case F::InstrumentFeedBars:
    case F::InstrumentFeedClose:
    case F::InstrumentFeedColumns:
    case F::SubscriptionInstrument:
        break;
    // The fields the adapter builds itself: a refusal there is our bug.
    case F::None:
    case F::SessionKey:
    case F::RunNumber:
    case F::AbortReporting:
    case F::TimeframeUndetected:
    case F::SlotLabelPolicy:
    case F::LegacyTolerance:
    case F::ReportPolicy:
    case F::SubscriptionTimeframe:
    case F::SubscriptionBars:
    case F::AuxiliaryFeedTimeframe:
    case F::AuxiliaryFeedBars:
    case F::SubscriptionSource:
    case F::EventRetention:
        break;
    }
    name = symbol ? symbol : setting ? setting : option ? option : feed;
    try {
        if (symbol) {
            return make_run_failure(RunFailureCode::symbol_metadata_rejected,
                                    {{"field", symbol}});
        }
        if (setting) {
            return make_run_failure(RunFailureCode::strategy_settings_rejected,
                                    {{"field", setting}});
        }
        if (option) {
            return make_run_failure(RunFailureCode::run_options_rejected,
                                    {{"option", option}});
        }
        if (feed) {
            return make_run_failure(RunFailureCode::symbol_feeds_refused,
                                    {{"reason", "kernel_refused_series"}, {"field", feed}});
        }
    } catch (const std::bad_alloc&) {
        return RunFailureValue{RunFailureCode::out_of_memory, nullptr};
    }
    return make_run_failure(RunFailureCode::engine_invariant, {});
}

RunFailureValue run_spec_field_failure(NativeRunSpecField field) noexcept {
    const char* name = nullptr;
    return run_spec_field_failure(field, name);
}

// The refusal of a run spec field. An id 2.0.0 removed names its removal.
[[noreturn]] void refuse_run_spec_field(NativeRunSpecField field) {
    using F = NativeRunSpecField;
    const char* name = nullptr;
    auto failure = run_spec_field_failure(field, name);
    if (field == F::MarginSizing || field == F::MarginMinUnits || field == F::MarginCheck
        || field == F::MarginEquityBasis || field == F::MarginLevelBase) {
        throw coded<std::logic_error>(std::move(failure),
                                      std::string(name) + " was removed in 2.0.0");
    }
    const auto label = name ? name : std::to_string(static_cast<unsigned>(field));
    throw coded<std::logic_error>(
        std::move(failure), "Pine adapter produced invalid native run spec field " + label);
}

// Every word as TradingView has it.
NativeOrderRules PineExecutionAdapter::order_rules(const SymInfo& symbol, const order_machine::RunGrid& grid) {
    NativeOrderRules rules;
    rules.zero_level_unseen = rules.levels_wrap = true;
    rules.limit_without_slippage = rules.limit_level_at_start = true;
    rules.limit_distance_at_opening = rules.limit_distance_with_smaller_bars = true;
    rules.trail_counts_call = rules.zero_start_is_none = rules.trail_meets_at_best = true;
    rules.group_ends_other_side = true;
    rules.looks_after_each_lot = rules.account_closes_wait = true;
    rules.margin_call_without_level = rules.margin_call_whole_unit = true;
    rules.day_loss_needs_equity = rules.risk_limits_stop_calls = true;
    rules.day_loss_at_each_price = rules.drawdown_behind_closes = rules.loss_days_count_open = true;
    rules.money_at_call = rules.limit_distance_behind_stop = true;
    rules.market_trades_on_the_way = rules.chart_open_and_close_trade = true;
    rules.priced_orders_on_close = rules.way_on_from_distance = rules.fills_told_at_next_price = true;
    // Recorded on TradingView: with a margin on one side only, the other side stays shut where
    // the minimum move is an even number. A symbol that gives only its tick has a move of one.
    // One whose step grows with its price goes by the lowest step of its table, counted in that
    // step's own last decimal place: 0.0001 is 1, 0.25 is 25 and 10 is 10.
    const double move = !symbol.tick_table.empty() ? internal::PriceGrid{symbol.finest_tick()}.counts().move
                      : grid.prices.unit == 0 ? 1 : std::round(grid.tick / grid.prices.unit);
    rules.free_side_shut = std::fmod(move, 2) == 0;
    return rules;
}

// The caller names no timeframe, and the bars don't tell it.
[[noreturn]] static void ask_for_input_timeframe() {
    throw coded<std::runtime_error>(
        RunFailureCode::run_options_rejected, {{"option", "input_timeframe"}},
        "cannot infer input timeframe from the distance between the bars; pass input_tf explicitly");
}

NativeRunSpec PineExecutionAdapter::project(const PineStrategyConfig& config,
                                             const StagedConfiguration& staged,
                                             const NativeBeginArgs& args,
                                             NativePathOrder path_order,
                                             std::vector<NativeInstrumentFeed>* instrument_feeds) const {
    NativeRunSpec spec;
    history_coverage_.clear();
    if (run_counter_ == std::numeric_limits<std::uint64_t>::max()) {
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "Pine native run counter exhausted");
    }
    const std::string timezone = staged.syminfo.timezone.empty() ? "UTC" : staged.syminfo.timezone;
    const std::string session = staged.syminfo.session.empty() ? "24x7" : staged.syminfo.session;
    // Only trading hours and time zone identify the clock. The kind is a label.
    spec.identity = {session + "@" + timezone, ++run_counter_};

    // Preserve explicit labels even on a single bar. An unlabelled batch
    // needs two stamps to infer an interval.
    spec.timeframe_undetected = args.n < 2 && !args.is_stream
        && args.input_tf.empty() && args.script_tf.empty();
    if (!spec.timeframe_undetected) {
        std::string effective_input = args.input_tf;
        if (effective_input.empty() && args.n >= 2 && args.bars != nullptr) {
            effective_input = detect_timeframe(args.bars, args.n);
        }
        if (effective_input.empty()) ask_for_input_timeframe();
        spec.input_tf = std::move(effective_input);
        spec.script_tf = args.script_tf.empty() ? spec.input_tf : args.script_tf;
        // A chart counts several weeks or months as its requests do. Any other
        // chart leaves the setting alone, so its run identity stays.
        const auto restarts = [](const std::string& tf) {
            return native_calendar::parse_timeframe(tf)
                && !internal::counts_agree(calendar_period_for(tf), tf_multiplier(tf));
        };
        spec.restart_periods_each_year = restarts(spec.input_tf) || restarts(spec.script_tf);
    }
    spec.ticker = staged.syminfo.ticker;
    spec.tickerid = staged.syminfo.tickerid;
    spec.type = staged.syminfo.type;
    spec.currency = staged.syminfo.currency;
    spec.basecurrency = staged.syminfo.basecurrency;
    spec.description = staged.syminfo.description;
    spec.country = staged.syminfo.country;
    spec.session_corrections = staged.syminfo.session_corrections;
    spec.session_holidays = staged.syminfo.session_holidays;
    spec.volumetype = staged.syminfo.volumetype;
    spec.timezone = timezone;
    spec.session = session;
    spec.session_kind = staged.syminfo.session_kind;
    spec.regular_hours = staged.syminfo.regular_hours;
    spec.extended_hours = staged.syminfo.extended_hours;
    spec.chart_timezone = staged.chart_timezone;
    spec.initial_capital = config.initial_capital;
    // A script may declare a capital of 0.
    spec.allow_zero_capital = true;
    spec.point_value = staged.syminfo.pointvalue;
    spec.account_fx = staged.account_fx;
    // The run and the order book count every distance in the declared tick.
    spec.price_tick = staged.syminfo.mintick;
    // A negative declaration lies above the run spec's signed
    // tick limit after conversion, so the normal range check rejects it.
    spec.slippage_ticks = static_cast<std::uint32_t>(config.slippage);
    if (config.backtest_fill_limits_assumption > 0) {
        spec.limit_fill_penetration_ticks =
            static_cast<std::uint32_t>(config.backtest_fill_limits_assumption);
    }
    // The run's cap on unfilled orders; the order link hands it to the machine.
    spec.max_unfilled_orders = config.max_unfilled_orders;
    spec.fee_kind = fee_kind_for(config.commission_type);
    spec.fee_value = config.commission_value;
    spec.quantity_grid = staged.quantity_grid;
    // Lane XSYM-D: another symbol's bars a request site reads are the
    // kernel's instrument feeds, merged by interval there. A run that
    // installs none leaves the field empty, which folds nothing. They are the
    // host's own, moved in rather than copied (AR-R4); a throw below, the
    // validation at the end included, moves them back.
    struct FeedsBack {
        std::vector<NativeInstrumentFeed>* home;
        NativeRunSpec& spec;
        int pending = std::uncaught_exceptions();
        ~FeedsBack() {
            if (home != nullptr && std::uncaught_exceptions() > pending)
                *home = std::exchange(spec.instrument_feeds, {});
        }
    } feeds_back{instrument_feeds, spec};
    if (instrument_feeds != nullptr) spec.instrument_feeds = std::exchange(*instrument_feeds, {});
    // A13: source hosts opt into the generic tolerant batch ingress.
    // Native-only hosts retain the strict Canonical/None defaults.
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    if (args.is_stream) {
        // Keep the existing stream mask in the run identity. The wider
        // price range above applies to the entire warmup.
        spec.legacy_tolerance = static_cast<NativeFeedTolerance>(
            static_cast<std::uint32_t>(spec.legacy_tolerance)
            | static_cast<std::uint32_t>(NativeFeedTolerance::WarmupNonNegativeOHLC));
    }
    spec.path_order = path_order;
    // The link walks each bar itself. The spec says what the run does there, for whoever reads it.
    spec.close_execution = config.process_orders_on_close ? NativeCloseExecution::AfterCalculation
                                                          : NativeCloseExecution::NextEligiblePoint;
    // A chart has a bar only where something traded.
    spec.quiet_interval_bars = false;
    // The rate at a chart bar's opening is its rate to the end.
    spec.account_fx_at_bar_open = true;
    // Its account counts money in ten digits.
    spec.ten_digit_money = true;
    // A requested bar within the day holds every bar of its cell, also behind the
    // close, and one that a break cuts comes with the first bar after it. A
    // requested week or month is dated by the day on which it opens. Round the
    // clock a requested day, week or month with bars of its own waits for its close.
    spec.series_on_chart_grid = true;
    const auto& symbol = staged.syminfo;
    const auto* const own = pine_view_of(host_);
    // A list of trading days says when each day ends, whatever the type of the symbol. So does a day off that has
    // traded and stands on the chart's own list no more.
    spec.series_wait_for_close = !symbol.session_corrections.empty()
        || !(own ? own->told_days_off() : symbol.session_holidays).empty()
        || (own && own->next_run_has_calendar());
    spec.order_rules = order_rules(symbol, own ? own->symbol_grid(symbol.mintick, symbol.qty_step)
                                               : order_machine::fill_run_grid(symbol.mintick, symbol.qty_step));
    // A script's caller says it with the facts of the symbol. Over history it says that a lone row at a
    // close is the print there, whatever traded outside the hours before. A 2 says that a live feed sends
    // one in front of each break as well.
    const double prints = own ? own->get_syminfo_metadata("closing_prints") : 0.0;
    spec.closing_prints = prints > 0;
    spec.prints_at_breaks = prints == 2;
    // A chart bar that opens after the end of the run is not part of it.
    std::int64_t end_ms = std::numeric_limits<std::int64_t>::max();
    if (own) {
        pf_selected_window_config_v1 range{};
        end_ms = detail::last_chart_open(own->get_syminfo_metadata("series_end_ms"),
            args.is_stream || NativeExecutionConsumer::selected_window_pending(*own, &range));
    }
    ChartLookup chart_lookup;
    std::vector<Bar> chart_only;
    NativeExecutionConsumer::DayLabels chart_labels;
    if (host_ != nullptr) {
        auto& consumer = NativeExecutionConsumer::bound(*host_);
        consumer.stage_lower_path_source(nullptr);
        // Only a shifted stamp of a day, a week or a month needs a translation.
        // All other rows, including raw passthrough labels, keep their own key.
        const auto* pine = pine_view_of(host_);
        if (pine && args.bars && args.n > 0 && !pine->chart_bars_.empty()) {
            const auto& rows = pine->chart_bars_;
            const auto chart = native_calendar::parse_timeframe(spec.script_tf);
            const auto input = native_calendar::parse_timeframe(spec.input_tf);
            if (chart && input && (input->is_fixed() || native_calendar::joins_days(*input, *chart))
                && internal::native_feed_period(*chart) != internal::native_feed_period(*input)) {
                const auto cal = run_calendar(spec);
                // A chart of several days is cut at the stamps themselves.
                const bool labelled = chart->is_calendar()
                    && (chart->unit() != native_calendar::TimeframeUnit::Day || chart->count() == 1);
                if (cal && labelled) chart_labels = NativeExecutionConsumer::resolve_day_labels(
                    *cal, spec.session_corrections, *chart, args.bars, args.n, rows.size(),
                    [&rows](std::size_t i) { return rows.timestamp(i); });
                if (args.bar_magnifier && input->is_fixed()) {
                    // A price anywhere between consecutive chart stamps is
                    // enough. Only bars with no input need a separate turn.
                    // An input that trades across a stamp belongs to the later bar.
                    native_calendar::SessionDayMemo memo;
                    if (cal) memo.own_hours(*cal, spec.session_corrections);
                    const auto cut = [&](std::size_t i) {
                        return cal ? native_calendar::lower_cut(*cal, *chart, *input, rows.timestamp(i), memo)
                                   : rows.timestamp(i);
                    };
                    // One that opens at the end of a range or later is not part of it.
                    pf_selected_window_config_v1 range{};
                    const bool ranged = NativeExecutionConsumer::selected_window_pending(*pine, &range);
                    const auto last = ranged ? range.end_ms - 1 : end_ms;
                    // A range counts such a bar like one with input (merge_day_labels). Where a
                    // bound lies between its stamp and its first day's trading, it opens with that.
                    auto market = symbol;
                    market.timezone = timezone;
                    market.session = session;
                    const auto name_of = [&](std::int64_t stamp) {
                        const auto named = std::lower_bound(chart_labels.begin(), chart_labels.end(), stamp,
                            [](const auto& entry, std::int64_t at) { return entry.second < at; });
                        return named != chart_labels.end() && named->second == stamp ? &*named : nullptr;
                    };
                    const auto opens = [&](std::size_t i) {
                        const auto stamp = rows.timestamp(i);
                        const auto* const named = ranged ? name_of(stamp) : nullptr;
                        if (!named) return stamp;
                        const auto period =
                            native_calendar::interval_containing(*cal, *chart, named->first, memo);
                        NativeExecutionConsumer::DayLabels joined;
                        if (period && native_calendar::joins_days(*input, *chart))
                            joined.emplace_back(named->first, native_calendar::first_day_open(
                                *cal, &market, *period, period->next_period_open_ms - 1));
                        return NativeExecutionConsumer::chart_label(
                            NativeExecutionConsumer::merge_day_labels({*named}, {}, joined, &range),
                            named->first);
                    };
                    // The next bar with input can be one that was not handed in. There the hours say where
                    // this one is over.
                    const auto is_over = [&](std::size_t i, std::int64_t at) {
                        if (!cal || (chart->is_calendar() && !labelled)) return false;
                        const auto stamp = rows.timestamp(i);
                        const auto* const named = name_of(stamp);
                        const auto open = named ? named->first : stamp;
                        const auto period = native_calendar::interval_containing(*cal, *chart, open, memo);
                        return period && period->open_ms == open && at >= period->next_period_open_ms;
                    };
                    const auto* first = args.bars;
                    const auto* end = first + args.n;
                    for (std::size_t i = 0; i < rows.size() && opens(i) <= last; ++i) {
                        const auto from = cut(i);
                        first = std::lower_bound(first, end, from,
                            [](const Bar& bar, std::int64_t t) { return bar.timestamp < t; });
                        if (first == end || (i + 1 < rows.size() && first->timestamp >= cut(i + 1))
                            || (first->timestamp > from && is_over(i, first->timestamp))) {
                            chart_only.push_back(rows[i]);
                            chart_only.back().timestamp = opens(i);
                        }
                    }
                }
            }
            chart_lookup = [pine, chart_labels](std::int64_t open) {
                return pine->recorded_chart_bar(NativeExecutionConsumer::chart_label(chart_labels, open));
            };
        }
    }
    if (args.bar_magnifier) {
        // A lower path requires a clock, and a single bar has no distance to
        // read it from. Without a bar nothing reads the label.
        if (spec.timeframe_undetected) {
            if (args.n > 0) ask_for_input_timeframe();
            spec.input_tf = spec.script_tf = "1";
            spec.timeframe_undetected = false;
        }
        // The source returns the input itself when it cannot build finer
        // bars. With no lower interval the chart bar supplies the one piece.
        IntrabarPath::lower_tf path;
        // Only a feed fine enough to supply the requested slots can
        // justify a fixed remainder. Otherwise retain the pairing error.
        const auto input = native_calendar::parse_timeframe(spec.input_tf);
        const auto chart = native_calendar::parse_timeframe(spec.script_tf);
        const auto slots = native_calendar::parse_timeframe(tradingview_intrabar_timeframe(spec.script_tf));
        const bool retain = !input || !chart || !slots
            || !native_calendar::can_straddle(*input, *chart)
            || native_calendar::compatibility(*input, *slots).pairing
                   != native_calendar::TimeframePairing::ScriptFiner;
        if (retain && host_ != nullptr) {
            auto& consumer = NativeExecutionConsumer::bound(*host_);
            consumer.stage_lower_path_source(
                make_magnifier_path_source(args.bars, args.n, spec.input_tf,
                                           spec.script_tf, spec.session, spec.timezone,
                                           chart_lookup, spec.session_corrections));
        } else if (retain && args.bars && args.n > 0) {
            path.bars = tradingview_magnifier_bars(
                args.bars, args.n, spec.input_tf, spec.script_tf, spec.session,
                spec.timezone);
        }
        path.tf = spec.input_tf;
        // Keep the public arguments for validation. The continuous path
        // crosses working prices between the bar's literal corners.
        path.samples = args.magnifier_samples;
        path.distribution = args.magnifier_distribution;
        spec.intrabar.value = std::move(path);
        spec.exact_waypoint_execution = true;
        // Every smaller bar is walked from its open to its close, traded or not.
        spec.walk_still_sub_bars = true;
    } else if (!config.calc_on_every_history_tick && !spec.timeframe_undetected
               && (args.magnifier_samples != 4
                   || args.magnifier_distribution != MagnifierDistribution::ENDPOINTS)) {
        // The timeframe entry point requires a path for nondefault
        // arguments even when inactive. An empty feed walks the chart.
        IntrabarPath::lower_tf inert;
        inert.tf = spec.input_tf;
        spec.intrabar.value = std::move(inert);
    }
    // The chart walk supplies each calculation. The script
    // owns its checkpoint and the storage of values that survive it.
    if (config.calc_on_every_history_tick) {
        // The bound host already captured this begin. Standalone projections
        // have the same borrowed input lifetime and use the same admission.
        std::optional<PineScheduler> standalone;
        const auto* pine = pine_view_of(host_);
        const bool retained = pine && &pine->adapter_ == this;
        if (!retained) standalone.emplace().capture_begin(args);
        auto input = (retained ? pine->scheduler_ : *standalone).retained_input();
        // The driver's labels date its history even without a separate chart's prices.
        // This preview uses the same input; each calculation still checks its own bar.
        NativeExecutionConsumer::DayLabels labels;
        // A bar of the chart's own keeps its prices also where a range leaves out its stamp.
        ChartLookup shown;
        if (chart_lookup) shown = [&](std::int64_t open) {
            auto bar = chart_lookup(open);
            if (bar) bar->timestamp = NativeExecutionConsumer::chart_label(labels, open);
            return bar;
        };
        const auto chart = native_calendar::parse_timeframe(spec.script_tf);
        const auto source = native_calendar::parse_timeframe(spec.input_tf);
        const auto cal = run_calendar(spec);
        if (pine && cal && chart && source) {
            const int count = static_cast<int>(input.size());
            NativeExecutionConsumer::DayLabels feed, joined;
            if (source->is_fixed() && internal::native_feed_period(*chart) == internal::daily_feed_period)
                feed = NativeExecutionConsumer::resolve_day_labels(*pine, *cal, *chart, input.data(), count);
            native_calendar::SessionDayMemo memo;
            memo.own_hours(*cal, spec.session_corrections);
            // A chart of several days is cut at the dates that trade.
            if (native_calendar::single_days(*chart)
                    ? native_calendar::shows_evening(*cal, *source, *chart)
                    : native_calendar::weeks_or_months(*chart) && native_calendar::joins_days(*source, *chart)) {
                auto market = staged.syminfo;
                market.timezone = timezone;
                market.session = session;
                joined = NativeExecutionConsumer::first_day_labels(
                    *cal, *source, *chart, &market, input.data(), count, memo, nullptr, true);
            }
            pf_selected_window_config_v1 range{};
            const bool ranged = NativeExecutionConsumer::selected_window_pending(*pine, &range);
            labels = NativeExecutionConsumer::merge_day_labels(chart_labels, feed, joined,
                                                               ranged ? &range : nullptr);
        }
        const auto* run = host_ ? &detail::run_consumer(*host_) : nullptr;
        history_coverage_ = {(run ? run->host_windows() : CacheDefaults::NativeWindows{}).diagnostic_cache_bytes,
            run ? run->report_scratch_directory(*host_) : std::string{},
            run ? run->scratch_io_policy_for_run() : ScratchIoPolicy{}};
        // Days that were named one by one are installed later. Where one is missing the run fails there.
        SessionDates named;
        const SessionDates* trading_days = nullptr;
        if (pine && pine->symbol_calendar_days_ < 0) {
            trading_days = &pine->symbol_calendar_;
        } else if (pine) {
            try {
                named = pine->named_symbol_calendar();
                named.set_rows_ahead(pine->symbol_calendar_.rows_ahead());
                trading_days = &named;
            } catch (const std::runtime_error&) {
            }
        }
        std::optional<HistoryTickCoverage> refused;
        visit_history_tick_window(input.data(), static_cast<int>(input.size()), spec.input_tf,
            spec.script_tf, session, timezone,
            spec.intrabar.lower() && !internal::same_timeframe(spec.input_tf, spec.script_tf),
            shown, chart_only, [&](HistoryTickCoverage& row) {
                if (!labels.empty() && row.chart_open_ms && !pine->recorded_chart_bar(*row.chart_open_ms))
                    row.chart_open_ms = NativeExecutionConsumer::chart_label(labels, *row.chart_open_ms);
                // A bar behind the end of the run has no row.
                const auto& first = row.available_from_ms;
                if ((first ? row.chart_open_ms.value_or(*first) : row.chart_end_ms.value_or(end_ms)) > end_ms)
                    return;
                // Live prices go on with a chart bar that the warmup leaves open.
                if (args.is_stream && row.available_to_ms < row.chart_end_ms
                    && row.available_to_ms > input.back().timestamp) row.reason.clear();
                if (!refused && !row.reason.empty()) refused = row;
                history_coverage_.push_back(row);
            }, spec.session_corrections, spec.session_holidays, pine && !pine->next_run_has_calendar(),
            trading_days);
        if (refused) {
            RunFailureArgs facts{{"option", "calc_on_every_history_tick"}, {"chart_interval", spec.script_tf},
                {"lower_clock", refused->lower_clock}, {"phase", refused->phase},
                {"history_tick_coverage", history_tick_refusal_json(*refused, history_coverage_.size())}};
            if (refused->chart_open_ms) facts.emplace_back("chart_open_ms", *refused->chart_open_ms);
            throw coded<std::runtime_error>(RunFailureCode::run_options_rejected,
                                             std::move(facts), refused->reason);
        }
        // The order link plays all four points when a bar closes. In a stream the
        // driver goes on with live bars, so it calculates once a bar throughout.
        if (!args.is_stream) {
            spec.calculation = NativeCalculationTrigger::EachPointBeforeClose;
            spec.max_recalculations_per_point = 0;
            spec.exact_waypoint_execution = true;
        }
    } else if (config.calc_on_order_fills) {
        spec.calculation = NativeCalculationTrigger::EachStopWithFills;
        spec.max_recalculations_per_point = kCoofLoopGuard;
    }
    // Pine's request_abort surface reports a cooperative cancellation through
    // status, not through last_error(). Native-only hosts retain Error.
    spec.abort_reporting = NativeAbortReporting::Quiet;
    // At range end the host marks the open lots and refolds the last point.
    // Only row profit and return include an estimated exit fee.
    spec.report_policy = NativeReportPolicy::KernelRecordedAtHostMarks;
    // The account looks at every price, and a fee is paid when its order fills.
    spec.report_every_look = true;
    spec.report_entry_fee_when_paid = true;
    // The link supplies the entry limits and allowed direction to the machine.
    spec.allowed_open_directions = NativeOpenDirections::Both;
    // The order link handles margin calls. Disable native liquidation.
    spec.margin = std::nullopt;
    // Use the kernel's default journal window.
    spec.event_retention = NativeEventRetention::Window;
    const auto validation = host_ != nullptr
        ? NativeExecutionConsumer::bound(*host_).normalize_projected_spec(spec)
        : native_bar_views_v1::normalize_native_run_spec(spec, {});
    if (!validation) {
        throw_named_refusal(spec, validation);
        refuse_run_spec_field(validation.field);
    }
    if (host_) NativeExecutionConsumer::bound(*host_).stage_chart_labels(
        std::move(chart_labels), std::move(chart_only));
    return spec;
}

// The order link supplies the same margin ceiling and fee schedule for a quote.
double PineExecutionAdapter::default_sizing_quotient(
        const PineSizingSnapshot& sizing, const pine::orders::Settings& settings) const {
    // The price keeps its sign here. The sign of the size follows from it.
    const double units = ::pine::orders::declared_quotient(
        settings, sizing.price * settings.point_value * sizing.fx, sizing.equity, ::pine::orders::purchase);
    // Without margin a share of an equity below zero counts where it comes out above zero (recorded).
    if (units > 0 && !(settings.margin_long > 0 || settings.margin_short > 0)) return units;
    const ::pine::orders::Moment moment{sizing.price, sizing.equity, sizing.fx};
    return ::pine::orders::negative_share(settings, moment, ::pine::orders::none, "strategy.default_entry_qty",
                                          [&] { return sizing.price; }) ? 0.0 : units;
}

double PineExecutionAdapter::default_sizing_units(const PineSizingSnapshot& sizing) const {
    const auto* host = pine_view_of(&require_host());
    if (!host) return 0.0;
    // A quote may precede the first command after a declaration change.
    const auto settings = host->link_.run_->call_settings(host->config_);
    const double quantity = settings.size_kind == ::pine::orders::SizeKind::Units
        ? settings.size : default_sizing_quotient(sizing, settings);
    // The question is no order, so its size never ends the run. One past the range of a double
    // has no answer (recorded).
    return std::isinf(quantity) ? kNaN : ::pine::orders::cut_units(quantity, settings.step);
}

namespace {
bool utc_day_zone(const std::string& tz) { return tz.empty() || tz == "UTC" || tz == "Etc/UTC"; }

// Decompose on the exchange clock, with a UTC fallback.
enum class DayFields { Unavailable, Utc, Local };

[[gnu::noinline]] DayFields libc_day_fields(const std::string& timezone, std::time_t seconds,
                                           std::tm& fields) {
    const auto utc = [&]() {
        return ::gmtime_r(&seconds, &fields) ? DayFields::Utc : DayFields::Unavailable;
    };
    bool local = false;
    try {
        tz_util::ScopedTimezone guard(timezone);
        local = ::localtime_r(&seconds, &fields) != nullptr;
    } catch (const std::exception& error) {
        if (tz_util::timezone_failure_is_resource(error)) throw;
    } catch (...) {  // Other conversion failures retain the UTC fallback.
    }
    return local ? DayFields::Local : utc();
}

}  // namespace

PineStrategyHost::BarTime PineStrategyHost::fixture_chart_time(std::int64_t timestamp_ms) const {
    const auto seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    std::tm fields{};
    tz_util::ScopedTimezone guard(chart_timezone_);
    ::localtime_r(&seconds, &fields);
    return BarTime::from_tm(fields);
}

int PineExecutionAdapter::visit_fixture_pending(
        const std::function<bool(const OrderLink::StandingOrder&)>& read) const {
    return pending_view_.visit(read);
}

void PineExecutionAdapter::set_risk_direction(int direction) noexcept {
    risk_.direction = entry_directions(allows_long(risk_.direction) && direction >= 0,
                                       allows_short(risk_.direction) && direction <= 0);
}
void PineExecutionAdapter::set_risk_max_cons_loss_days(int value) noexcept { risk_.max_cons_loss_days = value; }
void PineExecutionAdapter::set_risk_max_drawdown(double value, bool percent) noexcept {
    risk_.drawdown.amounts[percent] = value;
}
void PineExecutionAdapter::set_risk_max_intraday_loss(double value, bool percent) noexcept {
    risk_.intraday_loss.amounts[percent] = value;
}
void PineExecutionAdapter::set_risk_max_intraday_filled_orders(int value) noexcept {
    risk_.max_intraday_filled_orders = value;
}
void PineExecutionAdapter::set_risk_max_position_size(double value) noexcept { risk_.max_position_size = value; }

PineReplayRiskConfig PineExecutionAdapter::host_risk_config() const noexcept {
    PineReplayRiskConfig own;
    own.direction = risk_.direction;
    own.max_cons_loss_days = risk_.max_cons_loss_days;
    own.drawdown = risk_.drawdown;
    own.intraday_loss = risk_.intraday_loss;
    own.max_intraday_filled_orders = risk_.max_intraday_filled_orders;
    own.max_position_size = risk_.max_position_size;
    return own;
}

// The link has the limits of its run, also after the run's end. A link that
// no run has used yet has none. Every calculation ahead of a selected window
// asks this, so it is no question that would end a row of quiet bars.
const OrderLink::Run* PineExecutionAdapter::limits_run() const noexcept {
    const auto* host = pine_view_of(host_);
    return host && (detail::quiet_reads(*host).running() || host->source_callback_count_)
        ? host->link_.run_.get() : nullptr;
}

// Every adapter bound to a script's host takes and restores that host's limits.
PineReplayRiskConfig PineExecutionAdapter::capture_replay_risk_config() const noexcept {
    const auto* host = pine_view_of(host_);
    if (host && &host->adapter_ != this) return host->adapter_.capture_replay_risk_config();
    PineReplayRiskConfig snapshot = host_risk_config();
    if (const auto* run = limits_run()) {
        const auto& limits = run->risk.limits();
        const double most_units = run->settings.most_units;
        snapshot.direction = entry_directions(run->settings.longs, run->settings.shorts);
        snapshot.max_cons_loss_days = limits.losing_days == pine::orders::infinity
            ? 0 : OrderLink::losing_day_count(limits.losing_days);
        snapshot.max_intraday_filled_orders = limits.fills_per_day;
        snapshot.max_position_size = most_units == pine::orders::infinity ? 0.0 : most_units;
        for (bool percent : {false, true}) {
            const auto declared = [percent](const pine::orders::LossLimit& limit) {
                const double amount = limit.amounts[percent];
                return amount == limit.absent ? std::nullopt : std::optional<double>(amount);
            };
            snapshot.drawdown.amounts[percent] = declared(limits.drawdown);
            snapshot.intraday_loss.amounts[percent] = declared(limits.loss_per_day);
        }
    }
    snapshot.max_drawdown = snapshot.drawdown.amount();
    snapshot.max_drawdown_percent = snapshot.drawdown.amounts[1].value_or(0.0);
    snapshot.max_intraday_loss = snapshot.intraday_loss.amount();
    snapshot.max_intraday_loss_percent = snapshot.intraday_loss.amounts[1].value_or(0.0);
    return snapshot;
}
void PineExecutionAdapter::restore_replay_risk_config(const PineReplayRiskConfig& snapshot) {
    auto* host = pine_view_of(host_);
    if (host && &host->adapter_ != this) return host->adapter_.restore_replay_risk_config(snapshot);
    if (!host || !host->settings_in_use()) {
        risk_ = {snapshot.direction, snapshot.max_cons_loss_days, snapshot.drawdown,
                 snapshot.intraday_loss, snapshot.max_intraday_filled_orders,
                 snapshot.max_position_size};
        return;
    }
    // Like a script's statement, a restore during a run belongs to this run
    // only. It replaces even a tighter limit. An empty setting leaves all the
    // room available.
    auto& run = *host->link_.run_;
    auto limits = run.risk.limits();
    run.settings.longs = allows_long(snapshot.direction);
    run.settings.shorts = allows_short(snapshot.direction);
    run.settings.most_units = pine::orders::positive_limit(snapshot.max_position_size);
    limits.fills_per_day = snapshot.max_intraday_filled_orders;
    limits.losing_days = snapshot.max_cons_loss_days == 0
        ? pine::orders::infinity : ta_number(snapshot.max_cons_loss_days);
    for (bool percent : {false, true}) {
        constexpr double absent = pine::orders::LossLimit::absent;
        limits.drawdown.amounts[percent] = snapshot.drawdown.amounts[percent].value_or(absent);
        limits.loss_per_day.amounts[percent] = snapshot.intraday_loss.amounts[percent].value_or(absent);
    }
    run.risk.declare(limits);
}

const OrderLink* PendingIntentView::link() const noexcept {
    const auto* host = owner_ ? dynamic_cast<const PineStrategyHost*>(owner_->host_) : nullptr;
    return host ? &host->link_ : nullptr;
}

int PendingIntentView::visit(
        const std::function<bool(const OrderLink::StandingOrder&)>& read) const {
    const auto* orders = link();
    return orders ? orders->pending_orders(read) : 0;
}

int PendingIntentView::size() const noexcept { return visit({}); }

bool PendingIntentView::at(int index, OrderLink::StandingOrder& row) const noexcept {
    if (index < 0) return false;
    const auto* orders = link();
    return orders && orders->pending_order(index, row);
}

int PendingIntentView::probe_fill_qty(int index, double, double* qty,
                                      int* close_only, int* partition) const noexcept {
    OrderLink::StandingOrder row;
    if (!qty || !close_only || !partition || !at(index, row)) return -1;
    // Even AT_FILL is a description of the call. A quote cannot resize
    // the working transaction. Exits have no opening or sizing partition.
    *qty = row.opening;
    *close_only = row.opening == 0.0;
    *partition = row.partition;
    return std::isnan(row.opening) ? 1 : 0;
}

int PendingIntentView::level_resolved(int index) const noexcept {
    OrderLink::StandingOrder row;
    if (!at(index, row)) return -1;
    // Until the entry that an exit names has opened a lot, its distances have no price to count
    // from, also where the call names units. An exit that names no entry is always resolved.
    if (row.cover_number && !row.exit_number) return row.from_entry.empty();
    return std::isfinite(row.units);
}

int PendingIntentView::effective_levels(int index, double* stop, double* limit,
                                        double* trail_activation) const noexcept {
    OrderLink::StandingOrder row;
    if (!stop || !limit || !trail_activation || !at(index, row)) return -1;
    *stop = row.stop;
    *limit = row.limit;
    *trail_activation = row.activation;
    return 0;
}

int PendingIntentView::copy_v1(int index, pf_pending_order_v1_t* out) const noexcept {
    OrderLink::StandingOrder row;
    const auto* orders = link();
    if (!out || !orders || !orders->pending_order(index, row)) return -1;
    std::memset(out, 0, sizeof(*out));
    out->struct_version = PF_PENDING_ORDER_STRUCT_VERSION;
    out->size = sizeof(*out);
    copy_pending_prefixed_string(row.prefix, row.id, out->id,
                                 &out->id_truncated, &out->id_hash64);
    copy_pending_string(row.from_entry, out->from_entry, &out->from_entry_truncated,
                        &out->from_entry_hash64);
    copy_pending_string(row.group, out->oca_name, &out->oca_name_truncated, &out->oca_name_hash64);
    copy_pending_string(row.comment, out->comment, &out->comment_truncated, &out->comment_hash64);
    out->type = mirror_order_type(row.family);
    out->is_long = row.buy;
    // A requeued order keeps its accepted ticket. A claim without a
    // working price has only its lot's exit number or the waiting cover.
    out->incarnation = row.place ? orders->run_->machine.incarnation(row.place)
                                : row.exit_number ? row.exit_number : row.cover_number;
    out->created_bar = row.created_bar;
    out->birth_bar = row.created_bar;
    // The book records the script call, not a separate fill evaluation.
    // Margin and risk orders have no script call.
    if (out->type != 0) {
        out->birth_cause = static_cast<std::int32_t>(row.created_bar < 0
            ? OrderBirthCause::DirectCommand : OrderBirthCause::ChartEvaluation);
    }
    out->created_position_side = row.created_position_side;
    out->created_position_cycle_seq = row.created_position_cycle_seq;
    out->created_while_in_position = out->type == 2
        && row.created_position_side != static_cast<std::int32_t>(PositionSide::FLAT);
    out->sizing_equity = row.sizing_equity;
    out->sizing_mark = row.sizing_mark;
    out->sizing_price = row.sizing_price;
    out->sizing_fx = row.sizing_fx;
    out->frozen_default_qty = row.frozen_units;
    out->default_stop_placement_qty = row.frozen_units;
    out->default_stop_placement_equity = row.sizing_equity;
    out->default_stop_placement_signal_close = row.sizing_mark;
    out->default_stop_sizing_price = row.sizing_price;
    out->affordability_close_only = row.close_only;
    out->tv_carry_qty = row.carry;
    out->oca_type = row.group_kind;
    out->stop_limit_activated = row.armed;
    out->limit_price = row.limit;
    out->stop_price = row.stop;
    out->profit_ticks = row.profit_ticks;
    out->loss_ticks = row.loss_ticks;
    out->trail_points = row.trail_points;
    out->trail_price = row.trail_price;
    out->trail_offset = row.trail_offset;
    out->qty = row.units;
    out->market_admission_observation_requested_quantity = row.requested_units;
    out->qty_type = -1;
    out->qty_percent = row.percent;
    // A group can reduce one price without changing the exit's plan.
    // A waiting call only has its request, not a lot to compare it with.
    out->requested_partial = std::isfinite(row.basis)
        ? std::abs(row.plan) < std::abs(row.basis) : row.percent < 100.0;
    if (row.wish) {
        using Kind = QuantityIntent::Kind;
        switch (row.wish->kind()) {
        case Kind::All:
            out->quantity_intent_kind = 1;
            out->full_percent_exit_request = row.family != PineOrderFamily::Order;
            break;
        case Kind::Units:
            out->quantity_intent_kind = 2;
            out->quantity_intent_units = row.wish->units();
            break;
        case Kind::Fraction:
            out->quantity_intent_kind = 3;
            out->quantity_intent_numerator = row.wish->numerator();
            out->quantity_intent_denominator = row.wish->denominator();
            out->full_percent_exit_request = row.wish->numerator() == row.wish->denominator();
            break;
        }
    }

    // Market transaction units always describe the working order.
    const bool targeted = row.family == PineOrderFamily::Close;
    out->pine_frozen_market_instruction_kind = targeted ? 2U : std::isfinite(row.market_units);
    // The call's own units exclude the other side of a reversal.
    const bool opening = row.family == PineOrderFamily::Entry || row.family == PineOrderFamily::Order;
    out->pine_frozen_market_instruction_own_units = opening && std::isfinite(row.market_units)
        ? row.requested_units : kNaN;
    out->sbmt_own_qty = out->pine_frozen_market_instruction_own_units;
    out->pine_frozen_market_instruction_transaction_units = row.market_units;
    out->sbmt_tx_qty = row.market_units;
    out->sbmt_close_qty = targeted ? row.units : kNaN;
    out->sbmt_close_buy = targeted && row.buy;
    copy_pending_string(targeted ? row.from_entry : std::string_view{},
                        out->pine_frozen_market_instruction_target_id,
                        &out->pine_frozen_market_instruction_target_id_truncated,
                        &out->pine_frozen_market_instruction_target_id_hash64);

    // Leave the old dispatch cursor and placement receipts empty.
    out->birth_cursor_index = -1;
    out->coof_cascade_seg_i = out->same_id_stop_deferred_close_all_bar = -1;
    out->signal_close_mc_bar = out->dormant_hold_bar = out->dormant_reversal_kill_bar = -1;
    out->birth_cursor_price = out->signal_close_mc_remaining_qty = kNaN;
    out->explicit_placement_equity = out->explicit_slipped_signal_close = kNaN;
    out->affordability_placement_equity = out->affordability_signal_price = kNaN;
    out->affordability_held_qty = out->paired_flat_market_transaction_qty = kNaN;
    out->paired_flat_market_own_qty = out->paired_flat_market_signal_close = kNaN;
    out->paired_flat_market_signal_equity = out->paired_flat_market_signal_margin_pct = kNaN;
    out->paired_flat_market_signal_pointvalue = out->paired_flat_market_signal_fx = kNaN;
    out->dormant_original_stop_price = out->dormant_trail_best = out->dormant_trail_best_start = kNaN;
    out->suppressed_close_consumed_ledger_qty = out->suppressed_close_retired_ledger_qty = kNaN;
    out->cancellation_close_claim_consumed = kNaN;
    out->cancellation_close_claim_retired = kNaN;
    // The call defines the prices even when only one of them is working.
    // A new call changes the cover number but keeps the lot's exit number.
    const auto prices = orders->definition_prices(row);
    out->legs_definition_value_present = row.definition != nullptr;
    if (row.definition) {
        out->legs_definition_incarnation = row.exit_number ? row.exit_number : row.cover_number;
        out->legs_definition_revision = row.cover_number;
    }
    out->legs_definition_limit_price = prices.limit;
    out->legs_definition_stop_price = prices.stop;
    out->legs_definition_trail_points = prices.trail_points;
    out->legs_definition_trail_price = prices.trail_price;
    out->legs_definition_trail_offset = prices.trail_offset;
    out->legs_definition_profit_ticks = prices.profit_ticks;
    out->legs_definition_loss_ticks = prices.loss_ticks;
    out->legs_suspension_revival_definition_limit_price = kNaN;
    out->legs_suspension_revival_definition_stop_price = kNaN;
    out->legs_suspension_revival_definition_trail_points = kNaN;
    out->legs_suspension_revival_definition_trail_price = kNaN;
    out->legs_suspension_revival_definition_trail_offset = kNaN;
    out->legs_suspension_revival_definition_profit_ticks = kNaN;
    out->legs_suspension_revival_definition_loss_ticks = kNaN;
    out->legs_suspension_replacement_revival_definition_limit_price = kNaN;
    out->legs_suspension_replacement_revival_definition_stop_price = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_points = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_price = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_offset = kNaN;
    out->legs_suspension_replacement_revival_definition_profit_ticks = kNaN;
    out->legs_suspension_replacement_revival_definition_loss_ticks = kNaN;
    out->legs_last_stage_revival_definition_limit_price = kNaN;
    out->legs_last_stage_revival_definition_stop_price = kNaN;
    out->legs_last_stage_revival_definition_trail_points = kNaN;
    out->legs_last_stage_revival_definition_trail_price = kNaN;
    out->legs_last_stage_revival_definition_trail_offset = kNaN;
    out->legs_last_stage_revival_definition_profit_ticks = kNaN;
    out->legs_last_stage_revival_definition_loss_ticks = kNaN;
    out->legs_suspension_window_best = out->legs_suspension_window_prefix = kNaN;
    out->legs_last_suspend_window_best = out->legs_last_suspend_window_prefix = kNaN;
    out->legs_last_observe_high = out->legs_last_observe_low = kNaN;
    out->legs_suspension_legs_item0 = out->legs_suspension_legs_item1 =
        out->legs_suspension_legs_item2 = UINT32_MAX;
    out->legs_last_suspend_legs_item0 = out->legs_last_suspend_legs_item1 =
        out->legs_last_suspend_legs_item2 = UINT32_MAX;
    out->legs_last_suspend_retire_item0 = out->legs_last_suspend_retire_item1 =
        out->legs_last_suspend_retire_item2 = UINT32_MAX;
    out->legs_last_restore_legs_item0 = out->legs_last_restore_legs_item1 =
        out->legs_last_restore_legs_item2 = UINT32_MAX;
    out->legs_last_cancel_legs_item0 = out->legs_last_cancel_legs_item1 =
        out->legs_last_cancel_legs_item2 = UINT32_MAX;
    return 0;
}

int PendingIntentView::last_bar_dual_entry_path() const noexcept {
    return owner_ ? owner_->last_bar_dual_entry_path_ : 0;
}

double PendingIntentView::trail_best_price() const noexcept {
    const auto* orders = link();
    const auto* run = orders ? orders->run_.get() : nullptr;
    return run ? run->account.state().best_price : kNaN;
}

double PineStrategyHost::default_entry_qty(double fill_price) const {
    // TradingView does not validate this query's hypothetical price before
    // applying the declared sizing mode: fixed sizing ignores it, while
    // money sizing returns zero for NaN/zero and a signed grid quantity for
    // a negative price. Observation only: no order or driver state changes.
    if (config_.default_qty_type == static_cast<int>(QtyType::FIXED)) {
        return ::pine::orders::cut_units(config_.default_qty_value, link_.sizing_settings().step);
    }
    PineSizingSnapshot sizing;
    sizing.fx = adapter_.staged_.account_fx;
    if (const auto point = detail::callback_point(*this)) {
        // Mark the account once at the tick-rounded signal. Use the chart
        // opening rate for both the equity budget and the cost per unit.
        sizing.mark = nearest_tick(point->price, adapter_.staged_.syminfo.mintick, link_.sizing_settings().unit);
        sizing.fx = account_currency_fx_at(
            detail::run_consumer(*this).fx_time(point->decision.coordinate));
        sizing.equity = marked_equity_at(sizing.mark, sizing.fx);
    }
    if (!std::isfinite(fill_price)) return 0.0;
    const double tick = adapter_.staged_.syminfo.mintick, unit = link_.sizing_settings().unit;
    // The count of a price in its steps has 64 bits with a sign and stops at their end. A price
    // past them counts as that one (recorded).
    const double step = unit > 0 ? std::min(unit, tick) : tick;
    const double most = step > 0 ? 0x1p63 * step : std::abs(fill_price);
    // A price below zero keeps its sign and counts like a price of the chart. With ticks of 0.01
    // -1204.395 becomes -1204.40 where the symbol names its price unit and -1204.39 where not.
    sizing.price = nearest_tick(std::clamp(fill_price, -most, most), tick, unit);
    return adapter_.default_sizing_units(sizing);
}

namespace {

void throw_named_refusal(const NativeRunSpec& spec,
                         NativeRunSpecValidation validation) {
    using E = NativeRunSpecError;
    using F = NativeRunSpecField;
    using P = native_calendar::TimeframePairing;
    // The lookup names a zone file or a database that it cannot read.
    if (validation.error == E::UnresolvedTimezone)
        (void)native_calendar::timezone_lookup_accepted(
            validation.field == F::Timezone ? spec.timezone : spec.chart_timezone);
    if (validation.error == E::InvalidSession)
        for (const auto* hours : {&spec.session, &spec.regular_hours, &spec.extended_hours})
            if (const auto why = refused_entry(*hours, spec.timezone); !why.empty())
                throw coded<std::logic_error>(RunFailureCode::symbol_metadata_rejected, {{"field", "session"}},
                                              "invalid session '" + *hours + "': " + why);
    if (validation.field == F::SessionCorrections)
        for (const auto& [date, hours] : spec.session_corrections)
            if (const auto why = refused_date_hours(date, hours); !why.empty())
                throw coded<std::logic_error>(RunFailureCode::symbol_metadata_rejected,
                                              {{"field", "session_corrections"}}, why);
    const bool intrabar_failure = validation.error == E::InvalidIntrabarPath
        && validation.field == F::IntrabarTimeframe;
    const bool pairing_failure = validation.error == E::IncompatibleTimeframes
        && (validation.field == F::ScriptTimeframe
            || validation.field == F::IntrabarTimeframe);
    if (!intrabar_failure && !pairing_failure) return;

    const auto* lower = spec.intrabar.lower();
    if (intrabar_failure && lower == nullptr) return;
    const auto script = native_calendar::parse_timeframe(spec.script_tf);
    if (!script) return;
    const std::string& source_tf = intrabar_failure ? lower->tf : spec.input_tf;
    const auto source = native_calendar::parse_timeframe(source_tf);
    if (!source) return;
    const char* reason = nullptr;
    std::string rule;
    // Describe the validator's own calendar pairing, including calendar
    // counts and second/minute pairs, without changing its admission.
    switch (native_calendar::compatibility(*source, *script).pairing) {
    case P::ScriptFiner:
        reason = intrabar_failure ? "script_finer_than_intrabar" : "script_finer_than_input";
        rule = "script timeframe '" + spec.script_tf + "' is finer than "
            + (intrabar_failure ? "intrabar" : "input") + " timeframe '" + source_tf + "'";
        break;
    case P::IndivisibleFixed:
        reason = intrabar_failure ? "intrabar_not_divisible" : "not_divisible";
        rule = spec.script_tf + " is not a multiple of " + source_tf;
        break;
    default:
        return;
    }

    RunFailureArgs args{
        {"option", validation.field == F::IntrabarTimeframe
            ? "intrabar_timeframe" : "script_timeframe"},
        {"input_tf", spec.input_tf}, {"script_tf", spec.script_tf}, {"reason", reason}};
    std::string text = "input timeframe '" + spec.input_tf
        + "' cannot build script timeframe '" + spec.script_tf + "'";
    if (lower != nullptr) {
        args.emplace_back("intrabar_tf", lower->tf);
        text += " using intrabar timeframe '" + lower->tf + "'";
    }
    text += " (" + rule + "); pass bars whose timeframe divides the script timeframe '"
        + spec.script_tf + "'";
    text += script->unit() == native_calendar::TimeframeUnit::Second
        ? ", for example 1-second bars." : ", for example 1-minute bars.";
    throw coded<std::logic_error>(RunFailureCode::run_options_rejected, args, text);
}

} // namespace

std::string refused_entry(const std::string& hours, const std::string& timezone) {
    if (hours.find_first_of("#|") == hours.npos) return {};
    if (const auto entry = native_calendar::unreadable_entry(hours)) {
        const auto at = static_cast<std::size_t>(entry->data() - hours.data());
        return "the part '" + std::string(*entry) + "' can't be read. "
            + (at > 0 && hours[at - 1] == '#' ? "Write a date and its hours as in 20251128/0930-1300, and no hours"
                                                " behind the slash where nothing trades"
                                              : "Write hours as in 0930-1600");
    }
    const bool ends = hours.back() == '/'
        || native_calendar::parse_session(hours, timezone, native_calendar::as_written);
    if (!ends || native_calendar::parse_session(hours, timezone)) return {};
    return "nothing trades from the last date on. Leave the last date out of the hours, or write hours for it";
}

std::string refused_date_hours(std::int32_t date, const std::string& hours) {
    const auto entry = names_day_off(hours) ? std::nullopt : native_calendar::unreadable_entry(hours);
    if (!entry) return {};
    return "invalid session_corrections: the hours '" + std::string(*entry) + "' of " + std::to_string(date)
        + " can't be read. Write hours as in 0930-1300";
}

} // namespace pineforge::source

namespace pineforge::compat::pine {

bool IntradayCap::DayCursor::holds(std::int64_t timestamp) const noexcept {
    // An empty cursor has no generation, and a run without kept calendars has none either.
    return from <= timestamp && timestamp < until && generation
        && generation == tz_util::ZoneRestoreScope::calendar_generation();
}

// Up to when the exchange's date stays `date`, the one of `timestamp`: its
// midnight, or the first instant that may have another offset. The time
// itself where neither is known.
static std::int64_t date_until(std::int64_t timestamp, std::int64_t date, const std::string& timezone,
                               const native_calendar::SessionCalendar& schedule) {
    using Limits = std::numeric_limits<std::int64_t>;
    if (date == Limits::min() || timestamp > Limits::max() - kMsPerDay) return timestamp;
    // exchange_day_key truncates to whole seconds, including before the epoch.
    const auto seconds = timestamp / 1000;
    auto until = Limits::max();
    std::int64_t offset = 0;
    if (!source::utc_day_zone(timezone)) {
        std::tm fields{};
        decompose_ms_local(seconds * 1000, timezone, fields);
        offset = fields.tm_gmtoff;
        until = native_calendar::offset_until(schedule, seconds * 1000);
    }
    const auto midnight = (date + 1) * kSecPerDay - offset;
    if (midnight > Limits::max() / 1000) return timestamp;
    until = std::min(until, midnight * 1000);
    return until <= 0 && until >= Limits::min() + 999 ? until - 999 : until;
}

std::int64_t IntradayCap::session_day_key(std::int64_t timestamp, const std::string& session,
                                         const std::string& timezone, DayCursor* cursor) {
    // Hours of a single date say themselves where its sessions begin.
    const auto listed = internal::TradingCalendarScope::corrected_day(timestamp, timezone, session);
    if (listed && listed->session_open) return *listed->session_open;
    if (listed) cursor = nullptr;
    if (cursor && cursor->holds(timestamp)) return cursor->key;
    const auto generation = cursor ? tz_util::ZoneRestoreScope::calendar_generation() : 0;
    if (!generation) cursor = nullptr;
    const auto* schedule = native_calendar::kept_calendar(session, timezone);
    if (!schedule) return exchange_day_key(timestamp, timezone);
    std::int64_t schedule_end = 0;
    const auto* calendar = &native_calendar::schedule_at(*schedule, timestamp, schedule_end);
    if (calendar->all_day()) {
        const auto key = exchange_day_key(timestamp, timezone);
        if (cursor) *cursor = {generation, timestamp,
            std::min(date_until(timestamp, key, timezone, *schedule), schedule_end), key};
        return key;
    }
    // The cycle locates the opens on the wall clock. The calendar assigns
    // an overnight cycle to the next listed trading date, even when its
    // evening and morning belong to different civil cycles.
    std::int64_t until = timestamp;
    const auto cycle = cursor ? internal::session_trading_day_index(timestamp, timezone, session, until)
                              : internal::session_trading_day_index(timestamp, timezone, session);
    auto day = cycle;
    if (!schedule->every_schedule([](const auto& hours) { return !native_calendar::splits_overnight(hours); })) {
        auto& memo = native_calendar::window_calendar_memo(*schedule);
        if (const auto resolved = native_calendar::session_day_at(*schedule, timestamp, memo))
            day = resolved->ordinal;
        // Friday's night and Sunday's are two sessions of one trading day.
        if (native_calendar::opens_both_evenings(*schedule)) day = cycle + 1;
        if (cursor) {
            const auto span = native_calendar::cycle_certificate(*schedule, timestamp, memo);
            until = span ? std::min(until, span->next_origin_ms) : timestamp;
        }
    } else if (listed && session_grid_policy::joined_over_night(*calendar)) {
        // Joined by U over a night, trading on a holiday goes on in the evening of the
        // next trading date. On TradingView the first flag and the fill limit do so.
        day = listed->date - internal::session_trading_date_shift_days(session);
    }
    // Only a comma starts another session of a day.
    const auto& windows = calendar->windows();
    const auto opened = schedule->dated() ? native_calendar::opened_day(*schedule, timestamp)
        : native_calendar::ListedDay{calendar, cycle + 1, cycle * (kSecPerDay / 60) + calendar->origin_minutes()};
    std::int64_t key = day;
    for (std::size_t i = 1; i < windows.size(); ++i) {
        if (windows[i].separator_before() != ',') continue;
        const auto open = wall_minute_ms(opened.open_of(windows[i]), timezone);
        if (timestamp < open) until = std::min(until, open);
        key += day - (timestamp < open);
    }
    if (cursor) *cursor = {generation, timestamp, std::min(until, schedule_end), key};
    return key;
}

std::int64_t IntradayCap::exchange_day_key(std::int64_t timestamp_ms, const std::string& timezone) {
    const auto seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    if (source::utc_day_zone(timezone)) {
        const auto secs = static_cast<std::int64_t>(seconds);
        return secs / 86400 - (secs % 86400 < 0);
    }
    // Several risk checks use the same bar open. Reuse that second's date
    // without extending it across an offset change or a midnight boundary.
    const std::string_view zone(timezone);
    thread_local std::array<char, 64> zone_bytes{};
    thread_local std::string_view previous_zone;
    thread_local std::optional<std::pair<std::time_t, std::int64_t>> previous_day;
    if (previous_day && previous_day->first == seconds && previous_zone == zone)
        return previous_day->second;

    std::tm fields{};
    const auto converted = source::libc_day_fields(timezone, seconds, fields);
    if (converted == source::DayFields::Unavailable) return std::numeric_limits<std::int64_t>::min();
    const auto day = native_calendar::native_civil_days(fields.tm_year + 1900, fields.tm_mon + 1,
                                                       fields.tm_mday);
    if (converted == source::DayFields::Local && zone.size() <= zone_bytes.size()) {
        if (previous_zone != zone) {
            std::copy(zone.begin(), zone.end(), zone_bytes.begin());
            previous_zone = {zone_bytes.data(), zone.size()};
        }
        previous_day.emplace(seconds, day);
    }
    return day;
}

} // namespace pineforge::compat::pine
