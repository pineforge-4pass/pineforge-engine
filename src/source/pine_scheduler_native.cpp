#include <pineforge/source/pine_scheduler.hpp>

#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "pine_host_reads.hpp"
#include "multi_day_periods.hpp"
#include "order_link_run.hpp"
#include <pineforge/run_failure.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace pineforge::source {

PineScheduler::PineScheduler() = default;
PineScheduler::~PineScheduler() = default;

void PineScheduler::capture_begin(const NativeBeginArgs& args) {
    RetainedBegin next;
    if (args.bars && args.n > 0) {
        if (args.is_stream) next.owned.assign(args.bars, args.bars + args.n);
        next.bars = InputView(args.is_stream ? next.owned.data() : args.bars,
                              static_cast<std::size_t>(args.n));
    }
    next.input_tf = args.input_tf; next.script_tf = args.script_tf;
    next.bar_magnifier = args.bar_magnifier; next.magnifier_samples = args.magnifier_samples;
    next.distribution = args.magnifier_distribution;
    next.volume_weighted = args.magnifier_volume_weighted;
    next.volume_weighted_min_samples = args.magnifier_volume_weighted_min_samples;
    next.volume_weighted_max_samples = args.magnifier_volume_weighted_max_samples;
    next.is_stream = args.is_stream; next.warmup_n = args.warmup_n;
    next.simple_run = args.simple_run;
    retained_ = std::move(next);
    retained_n_ = retained_.bars.size();
    confirmed_input_bars_ = {};
    confirmed_input_next_ = 0;
    confirmed_input_count_ = 0;
    confirmed_open_input_bars_ = {};
    confirmed_open_input_next_ = 0;
    confirmed_open_input_count_ = 0;
    reset_consumed_digests();
}

void PineScheduler::release_batch_input() noexcept {
    if (retained_.is_stream) return;
    fold_consumed_digests();
    retained_.bars = {};
}

void PineScheduler::reset_consumed_digests() noexcept {
    consumed_script_cursor_.reset();
    consumed_bars_folded_ = 0;
    consumed_bars_digest_ = 1469598103934665603ULL;
    consumed_completes_folded_ = 0;
    consumed_completes_digest_ = 1469598103934665603ULL;
    consumed_boundaries_folded_ = 0;
    consumed_boundaries_digest_ = 1469598103934665603ULL;
}

void PineScheduler::reset_language() {
    language_.reset_for_run();
    history_mode_ = history_checkpoint_valid_ = false;
    history_bodies_ = history_sample_ = 0;
    history_sub_index_ = -1;
    history_point_ordinal_ = 0;
    language_.pos_view_freeze_bar_ = -1;
    language_.pos_view_frozen_side_ = PositionSide::FLAT;
    language_.pos_view_frozen_qty_ = 0.0;
    language_.pos_view_frozen_entry_qty_.clear();
    language_.is_first_tick_ = true; language_.is_last_tick_ = true;
    language_.history_slot_is_new_ = true; language_.coof_checkpoint_contains_current_bar_ = false;
    language_.coof_checkpoint_src_open_.clear(); language_.coof_checkpoint_src_high_.clear();
    language_.coof_checkpoint_src_low_.clear(); language_.coof_checkpoint_src_close_.clear();
    language_.coof_checkpoint_src_volume_.clear(); language_.coof_checkpoint_src_hl2_.clear();
    language_.coof_checkpoint_src_hlc3_.clear(); language_.coof_checkpoint_src_ohlc4_.clear();
    language_.coof_checkpoint_src_hlcc4_.clear();
    current_script_open_ms_ = 0; saw_open_fill_ = false; open_point_fills_ = 0;
    current_script_bar_ = {}; current_script_bar_valid_ = false;
    chart_prefix_bars_ = 0;
    source_bar_count_ = 0; expected_source_bars_ = 0; applied_cursor_ = 0;
    coof_callback_script_open_ = std::numeric_limits<std::int64_t>::min();
    last_published_script_open_ms_ = std::numeric_limits<std::int64_t>::min();
    prior_input_script_open_ms_ = std::numeric_limits<std::int64_t>::min();
    awaiting_legacy_script_open_ms_ = std::numeric_limits<std::int64_t>::min();
    last_stream_input_open_ms_ = std::numeric_limits<std::int64_t>::min();
    input_script_cursor.reset();
    input_script_size_ = 0;
    uses_aux_security_feed_ = false;
    input_is_observed_ticks_ = false;
    confirmed_input_bars_ = {};
    confirmed_input_next_ = 0;
    confirmed_input_count_ = 0;
    confirmed_open_input_bars_ = {};
    confirmed_open_input_next_ = 0;
    confirmed_open_input_count_ = 0;
    deferred_boundary_input_ = {};
    reset_consumed_digests();
}

void PineScheduler::snapshot_coof_script_state(PineStrategyHost& host) {
    if (language_._src_series_active_) {
        language_.coof_checkpoint_src_open_ = language_._src_open_;
        language_.coof_checkpoint_src_high_ = language_._src_high_;
        language_.coof_checkpoint_src_low_ = language_._src_low_;
        language_.coof_checkpoint_src_close_ = language_._src_close_;
        language_.coof_checkpoint_src_volume_ = language_._src_volume_;
        language_.coof_checkpoint_src_hl2_ = language_._src_hl2_;
        language_.coof_checkpoint_src_hlc3_ = language_._src_hlc3_;
        language_.coof_checkpoint_src_ohlc4_ = language_._src_ohlc4_;
        language_.coof_checkpoint_src_hlcc4_ = language_._src_hlcc4_;
    }
    language_.coof_checkpoint_prev_chart_close_ = language_.prev_chart_close_;
    language_.coof_checkpoint_last_chart_close_ = language_.last_chart_close_;
    language_.coof_checkpoint_contains_current_bar_ = false;
    host.snapshot_script_state();
}

void PineScheduler::restore_coof_script_state(PineStrategyHost& host) {
    if (language_._src_series_active_) {
        language_._src_open_ = language_.coof_checkpoint_src_open_;
        language_._src_high_ = language_.coof_checkpoint_src_high_;
        language_._src_low_ = language_.coof_checkpoint_src_low_;
        language_._src_close_ = language_.coof_checkpoint_src_close_;
        language_._src_volume_ = language_.coof_checkpoint_src_volume_;
        language_._src_hl2_ = language_.coof_checkpoint_src_hl2_;
        language_._src_hlc3_ = language_.coof_checkpoint_src_hlc3_;
        language_._src_ohlc4_ = language_.coof_checkpoint_src_ohlc4_;
        language_._src_hlcc4_ = language_.coof_checkpoint_src_hlcc4_;
    }
    language_.prev_chart_close_ = language_.coof_checkpoint_prev_chart_close_;
    language_.last_chart_close_ = language_.coof_checkpoint_last_chart_close_;
    host.restore_script_state();
}

void PineScheduler::commit_coof_script_state(PineStrategyHost& host) {
    if (language_._src_series_active_) {
        language_.coof_checkpoint_src_open_ = language_._src_open_;
        language_.coof_checkpoint_src_high_ = language_._src_high_;
        language_.coof_checkpoint_src_low_ = language_._src_low_;
        language_.coof_checkpoint_src_close_ = language_._src_close_;
        language_.coof_checkpoint_src_volume_ = language_._src_volume_;
        language_.coof_checkpoint_src_hl2_ = language_._src_hl2_;
        language_.coof_checkpoint_src_hlc3_ = language_._src_hlc3_;
        language_.coof_checkpoint_src_ohlc4_ = language_._src_ohlc4_;
        language_.coof_checkpoint_src_hlcc4_ = language_._src_hlcc4_;
    }
    language_.coof_checkpoint_prev_chart_close_ = language_.prev_chart_close_;
    language_.coof_checkpoint_last_chart_close_ = language_.last_chart_close_;
    language_.coof_checkpoint_contains_current_bar_ = true;
    host.commit_script_state();
}

namespace {
// At run begin, report an unsupported chart timeframe or calendar, or an off-grid
// window boundary. Other count failures are engine faults after admission.
int selected_executed_source_bars(const PineStrategyHost& host, const NativeRunSpec* spec,
                                  const pf_selected_window_config_v1& window,
                                  PineScheduler::InputView retained) {
    if (spec == nullptr)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "selected run begin without a running spec for its source tail count");
    const SelectedRetainedRequest request{window.start_ms, window.end_ms, spec->input_tf, spec->script_tf,
        host.chart_timezone(), spec->timezone, spec->session,
        spec->slot_label_policy == NativeSlotLabelPolicy::FeedTolerant};
    const auto counted = count_selected_executed_primary(retained.data(), retained.size(), request);
    if (counted.status == SelectedPlanStatus::RequestInvalid && counted.option == "script_tf")
        throw coded<std::invalid_argument>(RunFailureCode::window_mode_unsupported,
            {{"capability", "selected_window_chart_timeframe"}, {"timeframe", spec->script_tf}},
            "selected windows do not support this chart timeframe");
    if (counted.status == SelectedPlanStatus::CalendarUnsupported)
        throw coded<std::invalid_argument>(RunFailureCode::window_calendar_unsupported,
            {{"timezone", request.chart_timezone.empty() ? "UTC" : request.chart_timezone},
             request.session.empty() || request.session == "24x7"
                 ? RunFailureArg{"session", nullptr} : RunFailureArg{"session", request.session}},
            "selected window calendar is unsupported");
    if (counted.status == SelectedPlanStatus::BoundaryUnaligned && counted.bound >= 0 && counted.bound < 3) {
        constexpr const char* bounds[] = {"start", "end", "fed_start"};
        throw coded<std::invalid_argument>(RunFailureCode::window_boundary_unaligned,
            {{"bound", bounds[counted.bound]}, {"value_ms", counted.value_ms},
             {"previous_boundary_ms", counted.previous_boundary_ms},
             {"next_boundary_ms", counted.next_boundary_ms}},
            "selected window boundary is not aligned to the chart calendar");
    }
    if (counted.status != SelectedPlanStatus::Ok
        || counted.script_bars > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "selected run source tail count refused or out of range after admission");
    return static_cast<int>(counted.script_bars);
}
}  // namespace

void PineScheduler::run_begin(PineStrategyHost& host) {
    reset_language();
    const double origin = host.get_syminfo_metadata("series_origin_ms");
    chart_origin_ms_ = origin > 0.0 && origin < 0x1p63 ? std::llround(origin) : 0;
    history_mode_ = host.config_.calc_on_every_history_tick;
    const bool static_eligible = !history_mode_ && !retained_.is_stream && !retained_.bar_magnifier
        && retained_.input_tf.empty() && retained_.script_tf.empty();
    const auto state = host.native_state();
    const bool undetected = state.spec && state.spec->timeframe_undetected;
    const int ratio = undetected || !state.spec ? 1
        : tf_ratio(state.spec->input_tf, state.spec->script_tf);
    const bool needs_aggregation = ratio > 1 || ratio == -1;
    std::shared_ptr<TimeframeAggregator::PeriodSource> chart_periods;
    const auto chart_tf = state.spec
        ? native_calendar::parse_timeframe(state.spec->script_tf) : std::nullopt;
    if (needs_aggregation && chart_tf
        && chart_tf->unit() == native_calendar::TimeframeUnit::Day
        && chart_tf->count() >= 2 && !retained_.is_stream && !retained_.bars.empty()
        && state.spec->input_tf != state.spec->script_tf) {
        MultiDayFeeds feeds;
        feeds.days = chart_tf->count();
        feeds.chart = retained_.bars.data();
        feeds.n_chart = static_cast<int>(retained_.bars.size());
        feeds.daily_chart = internal::tf_to_clock_seconds(state.spec->input_tf) == 86400;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (host.aux_security_feed_enabled()) {
            feeds.aux = host.aux_security_bars_.data();
            feeds.n_aux = host.aux_security_bars_.size();
        }
#endif
        feeds.tz = host.syminfo_.timezone;
        feeds.session = host.syminfo_.session;
        feeds.exchange_calendar = host.feed_defines_sessions(host.symbol_calendar());
        chart_periods = host.counted_date_source(feeds, state.spec->script_tf);
        if (!chart_periods)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                           "N-day chart partition could not be prepared");
        // The selected consumer's nominal walk cannot count or seal this
        // generated grid. Reject the combination before consuming input.
        pf_selected_window_config_v1 window{};
        if (NativeExecutionConsumer::selected_window_admitted(host, &window))
            throw coded<std::invalid_argument>(
                RunFailureCode::window_mode_unsupported,
                {{"capability", "selected_window_chart_timeframe"},
                 {"timeframe", state.spec->script_tf}},
                "selected windows do not support a generated N-day chart partition");
        detail::run_consumer(host).set_script_period_source(
            chart_periods, retained_.bars.data(), retained_.bars.size());
    }
    pf_selected_window_config_v1 selected_window{};
    const bool selected_batch = !chart_periods && !retained_.is_stream
        && state.phase == NativeRunPhase::Batch
        && NativeExecutionConsumer::selected_window_admitted(host, &selected_window);
    // A historical calendar chart includes the period still developing at the
    // end of its supplied input. The kernel seals its available aggregate;
    // input/security completion cursors keep their natural-close rules.
    // Generated N-day partitions already own their final-period rule. Streams
    // and the live runner's tail/suppression protocol keep their pending bars.
    const bool calendar_chart = needs_aggregation && !chart_periods && state.spec
        && !selected_batch && state.phase == NativeRunPhase::Batch
        && !retained_.is_stream && !retained_.bars.empty()
        && !host.realtime_tail() && !host.probe_suppress_tail_logic()
        && chart_tf && chart_tf->is_calendar();
    if (calendar_chart)
        (void)detail::run_consumer(host).include_batch_script_tail(
            retained_.bars.back().timestamp);
    const std::int64_t first_ms = retained_.bars.empty() ? 0 : retained_.bars.front().timestamp;
    const std::int64_t last_ms = retained_.bars.empty() || retained_.is_stream
        ? 0 : retained_.bars.back().timestamp;
    host.diag_script_tf_ratio_ = ratio;
    host.diag_needs_aggregation_ = needs_aggregation;
    input_script_size_ = retained_.bars.size();
    expected_source_bars_ = static_cast<int>(input_script_size_);
    // Input delivery and consumed-prefix hashing retain their own completion
    // walks. Equal literals use native passthrough flags (complete=1,
    // boundary=0). Calendar chart population is counted separately below:
    // its final natural close need not appear in the request preview.
    if (needs_aggregation && state.spec && state.spec->input_tf != state.spec->script_tf) {
        const ScriptBucketCursor::After after{&PineScheduler::retained_open_after, this};
        ScriptBucketCursor counting(*state.spec, chart_periods, first_ms, last_ms, after);
        expected_source_bars_ = 0;
        std::int64_t previous_open = std::numeric_limits<std::int64_t>::min();
        for (std::size_t i = 0; i < input_script_size_; ++i) {
            if (chart_periods) {
                std::int64_t open = 0;
                std::int64_t next = 0;
                if (!chart_periods->period_bounds(retained_.bars[i].timestamp, open, next))
                    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                                  "N-day chart input has no period");
                if (open >= first_ms && open != previous_open) ++expected_source_bars_;
                previous_open = open;
            } else if (!calendar_chart) {
                expected_source_bars_ += counting.next(retained_.bars[i]).complete != 0U ? 1 : 0;
            }
        }
        input_script_cursor = std::make_unique<ScriptBucketCursor>(
            *state.spec, chart_periods, first_ms, last_ms, after);
        consumed_script_cursor_ = std::make_unique<ScriptBucketCursor>(
            *state.spec, chart_periods, first_ms, last_ms, after);
    }
    if (calendar_chart) {
        const auto count = detail::run_consumer(host).batch_script_population(
            retained_.bars.data(), retained_.bars.size());
        if (!count || *count > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "calendar chart population refused or out of range after admission");
        expected_source_bars_ = static_cast<int>(*count);
    }
    // A selected admitted batch run executes the script bars of the consumer's
    // own bucket walk, which the aggregator's per-input hint above does not
    // model: the last pending pre-T group is completed at the accepted T and an
    // unsealed window tail is never executed. The tail expectations
    // (terminal_source_bar, the probe tail) read the executed count. An OFF run
    // and a stream never reach this and keep the hint; completion cursors are
    // unchanged either way.
    // A selected run with a generated chart partition was refused above.
    if (selected_batch)
        expected_source_bars_ =
            selected_executed_source_bars(host, state.spec, selected_window, retained_.bars);
    if (history_mode_) expected_source_bars_ = static_cast<int>(host.history_tick_coverage().size());
    host.stream_warmup_mode_ = retained_.is_stream;
    // Static indicators use the chart suffix, while request setup uses all inputs.
    InputView chart_input = retained_.bars;
    if (!needs_aggregation && !chart_input.empty()
        && !evaluates_chart_at(chart_input.front().timestamp)) {
        const auto first = std::lower_bound(chart_input.begin(), chart_input.end(),
            chart_origin_ms_, [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
        chart_input = InputView(first, static_cast<std::size_t>(chart_input.end() - first));
    }
    host.scheduler_prepare_script_run(chart_input, static_eligible, expected_source_bars_,
                                      !needs_aggregation);
    // ab9714be pine_scheduler.cpp:717-804 (legacy_run_simple) never configures
    // the request.security evaluator surface; :1249-1323 (run_tf_impl, reached
    // by every timeframe-aware, magnified or stream overload, including the
    // generated wrapper's run_backtest / run_backtest_full with EMPTY
    // timeframes) configures it unconditionally after prepare_script_run()
    // received the static-eligibility flag.  Empty timeframes only request
    // auto-detection; only the bare run(bars, n) overload skips the surface,
    // and the kernel reports that overload as NativeBeginArgs::simple_run.
    // (R4-D L10o: gating on static eligibility left every request.security
    // series na whenever a caller auto-detected the timeframe.)
    if (!retained_.simple_run) host.scheduler_configure_security_evaluators();
    uses_aux_security_feed_ = host.scheduler_uses_aux_security_feed();
    host.scheduler_prepare_security_sequence(retained_.bars);

    // Ending a stream need not seal a bar. The host's input release is
    // called after the last optional seal, even with no final calculation.
    if (retained_.is_stream) {
        detail::run_consumer(host).set_host_cleanup(
            &host, [](void* owner) noexcept {
                auto& host = *static_cast<PineStrategyHost*>(owner);
                host.scheduler_.release_batch_input();
                if (host.native_state().completion != NativeCompletion::StreamEnded) return;
                try {
                    host.link_.end();
                } catch (const std::exception& error) {
                    // The release hook cannot throw. Keep the run's error
                    // visible even if recording its text runs out of memory.
                    host.last_run_status_ = 1;
                    try {
                        note_run_failure(host, "stream end", error);
                    } catch (...) {}
                }
            }, [](void* owner) noexcept {
                static_cast<PineStrategyHost*>(owner)->adapter_.release_run_results();
            });
    }
}

int PineScheduler::source_bar_index_for(const NativeDecisionContext& context) const noexcept {
    // A carried interval opens before the context advances to its bar.
    const std::int64_t script_open_ms =
        context.coordinate.provenance == NativePriceProvenance::CarriedOpen
        ? context.coordinate.open_ms : context.script_bar_open_ms;
    if (last_published_script_open_ms_ == script_open_ms)
        return std::max(0, source_bar_count_ - 1);
    return source_bar_count_;
}

const Bar* PineScheduler::lower_path_bar_at(
        const PineStrategyHost& host, const NativeDecisionContext& context) const noexcept {
    const NativeRunSpec* spec = detail::run_spec(host);
    const auto* lower = spec ? spec->intrabar.lower() : nullptr;
    if (!lower) return nullptr;
    const auto views = detail::run_consumer(host).bar_views();
    if (views.lower_path != nullptr) {
        const auto segment = views.lower_segment;
        if (segment.size == 0) return nullptr;
        const auto found = std::lower_bound(
            segment.data, segment.data + segment.size, context.sub_bar_open_ms,
            [](const Bar& bar, std::int64_t time) { return bar.timestamp < time; });
        return found != segment.data + segment.size && found->timestamp == context.sub_bar_open_ms
            ? found : nullptr;
    }
    // preflight_intrabar_path admitted the path only with strictly
    // increasing stamps.
    const auto found = std::lower_bound(
        lower->bars.begin(), lower->bars.end(), context.sub_bar_open_ms,
        [](const Bar& bar, std::int64_t time) { return bar.timestamp < time; });
    if (found == lower->bars.end() || found->timestamp != context.sub_bar_open_ms)
        return nullptr;
    return &*found;
}

void PineScheduler::publish_series(const Bar& bar, PineStrategyHost& host) {
    (void)host;
    update_source_series(bar);
}

void PineScheduler::update_source_series(const Bar& bar) {
    if (language_.history_slot_is_new_)
        language_.prev_chart_close_ = language_.last_chart_close_;
    language_.last_chart_close_ = bar.close;
    if (!language_._src_series_active_) return;
    const double hl2 = (bar.high + bar.low) / 2.0;
    const double hlc3 = (bar.high + bar.low + bar.close) / 3.0;
    const double ohlc4 = (bar.open + bar.high + bar.low + bar.close) / 4.0;
    const double hlcc4 = (bar.high + bar.low + bar.close + bar.close) / 4.0;
    if (language_.history_slot_is_new_) {
        language_._src_open_.push(bar.open);
        language_._src_high_.push(bar.high);
        language_._src_low_.push(bar.low);
        language_._src_close_.push(bar.close);
        language_._src_volume_.push(bar.volume);
        language_._src_hl2_.push(hl2);
        language_._src_hlc3_.push(hlc3);
        language_._src_ohlc4_.push(ohlc4);
        language_._src_hlcc4_.push(hlcc4);
        return;
    }
    language_._src_open_.update(bar.open);
    language_._src_high_.update(bar.high);
    language_._src_low_.update(bar.low);
    language_._src_close_.update(bar.close);
    language_._src_volume_.update(bar.volume);
    language_._src_hl2_.update(hl2);
    language_._src_hlc3_.update(hlc3);
    language_._src_ohlc4_.update(ohlc4);
    language_._src_hlcc4_.update(hlcc4);
}

const Series<double>& PineScheduler::source_series(const std::string& key) const {
    if (key == "open") return language_._src_open_;
    if (key == "high") return language_._src_high_;
    if (key == "low") return language_._src_low_;
    if (key == "close") return language_._src_close_;
    if (key == "volume") return language_._src_volume_;
    if (key == "hl2") return language_._src_hl2_;
    if (key == "hlc3") return language_._src_hlc3_;
    if (key == "ohlc4") return language_._src_ohlc4_;
    if (key == "hlcc4") return language_._src_hlcc4_;
    throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                       "unknown source series");
}

void PineScheduler::fixture_publish_source_series(const Bar& bar, bool new_history_slot) {
    language_.history_slot_is_new_ = new_history_slot;
    language_.is_first_tick_ = new_history_slot;
    update_source_series(bar);
}

void PineScheduler::input(
    const Bar& bar, const NativeInputContext& context, PineStrategyHost& host) {
    input_is_observed_ticks_ = false;
    retain_confirmed_input(bar, context.script_interval.open_ms);
    const bool retained_input = context.input_index >= 0
        && static_cast<std::size_t>(context.input_index) < input_script_size_;
    ScriptBucketCursor::Flags flags{};
    if (retained_input && input_script_cursor) {
        const auto index = static_cast<std::size_t>(context.input_index);
        auto& cursor = *input_script_cursor;
        if (cursor.position() > index + 1) cursor.reset();
        while (cursor.position() <= index)
            (void)cursor.next(retained_.bars[cursor.position()]);
        flags = cursor.last();
    }
    // Advance before routed, auxiliary and deferred-input early returns too.
    struct InputBarIndexScope {
        PineStrategyHost& host;
        int previous;
        explicit InputBarIndexScope(PineStrategyHost& value, int index)
            : host(value), previous(value.bar_index_) { host.bar_index_ = index; }
        ~InputBarIndexScope() { host.bar_index_ = previous; }
    } input_bar_index(host, context.input_index);
    const auto capture_deferred_callers =
        [&](DeferredBoundaryInput& deferred, std::int64_t release_open_ms) {
            deferred.input_caller = host.request_active_caller();
            deferred.chart_caller = host.request_active_chart_caller();
            deferred.release_after_body =
                release_open_ms == std::numeric_limits<std::int64_t>::min()
                ? 0 : host.request_chart_caller_for(release_open_ms);
        };
    // The auxiliary slice is fed per chart bar (scheduler_feed_aux_security);
    // sites the kernel steps (declare_security_sites_to_kernel) are fed by
    // its own pump, right after this callback returns.
    if (uses_aux_security_feed_ || host.security_sites_kernel_routed()) {
        prior_input_script_open_ms_ = context.script_interval.open_ms;
        return;
    }
    std::int64_t next_input_ms = 0;
    if (context.input_index >= 0
        && context.input_index + 1 < static_cast<int>(retained_.bars.size())) {
        next_input_ms = retained_.bars[static_cast<std::size_t>(context.input_index + 1)].timestamp;
    }
    if (retained_.bar_magnifier && deferred_boundary_input_.active
        && deferred_boundary_input_.prior_script_open_ms != context.script_interval.open_ms) {
        // A sparse lower feed reveals the completed caller only when the next
        // child arrives. Feed the retained final child first, then let the
        // new caller's child proceed in timestamp order.
        const std::int64_t completed_script_open =
            deferred_boundary_input_.prior_script_open_ms;
        const std::uint64_t deferred_input_caller =
            deferred_boundary_input_.input_caller;
        const std::uint64_t deferred_chart_caller =
            deferred_boundary_input_.chart_caller;
        {
            PineRequestCallerScope deferred_scope(
                host, deferred_input_caller, deferred_chart_caller);
            (void)host.scheduler_feed_security_input(
                deferred_boundary_input_.bar,
                deferred_boundary_input_.next_input_ms, true, false);
        }
        // Keep the new caller's first child out of request.security until the
        // completed caller's chart callback has observed the published value.
        deferred_boundary_input_.bar = bar;
        deferred_boundary_input_.next_input_ms = next_input_ms;
        deferred_boundary_input_.prior_script_open_ms = completed_script_open;
        deferred_boundary_input_.calling_bar_complete = false;
        deferred_boundary_input_.all_security_states = true;
        deferred_boundary_input_.active = true;
        capture_deferred_callers(
            deferred_boundary_input_, completed_script_open);
        prior_input_script_open_ms_ = context.script_interval.open_ms;
        return;
    }
    // The generic calendar may wait for a later tradable opening before it
    // seals a script interval.  The source chart aggregator can have already
    // completed that interval on the prior raw bar.  Keep the new raw input
    // out of request.security until the pending script callback observes the
    // same legacy point; then feed it immediately after that callback.
    if (!retained_.bar_magnifier && awaiting_legacy_script_open_ms_
        != std::numeric_limits<std::int64_t>::min()) {
        deferred_boundary_input_.bar = bar;
        deferred_boundary_input_.next_input_ms = next_input_ms;
        deferred_boundary_input_.prior_script_open_ms = awaiting_legacy_script_open_ms_;
        deferred_boundary_input_.calling_bar_complete = false;
        deferred_boundary_input_.all_security_states = true;
        deferred_boundary_input_.active = true;
        capture_deferred_callers(
            deferred_boundary_input_, awaiting_legacy_script_open_ms_);
        prior_input_script_open_ms_ = context.script_interval.open_ms;
        return;
    }

    bool calling_bar_complete = context.completes_script_interval;
    bool boundary = prior_input_script_open_ms_
        != std::numeric_limits<std::int64_t>::min()
        && prior_input_script_open_ms_ != context.script_interval.open_ms;
    if (retained_input) {
        calling_bar_complete = flags.complete != 0U;
        boundary = flags.boundary != 0U;
        // A boundary completion names the script bar of the previous input.
        // The kernel can have calculated that bar ahead of this callback: a
        // lazy seal ordered before the input, or a seal on that bar's own
        // last input. Its callback does not come again, so there is nothing
        // to wait for and nothing to hold back. This input is the first of
        // its own script bar and reaches every request.security state now;
        // bar() made the completed bar's boundary publication when it
        // calculated it.
        if (boundary && calling_bar_complete && !retained_.bar_magnifier
            && prior_input_script_open_ms_ != std::numeric_limits<std::int64_t>::min()
            && current_script_bar_valid_
            && current_script_bar_.timestamp >= prior_input_script_open_ms_) {
            calling_bar_complete = false;
            boundary = false;
        }
    } else if (retained_.is_stream && context.input_index >= 0) {
        calling_bar_complete = confirmed_script_interval_complete(context);
        boundary = false;
    }
    // The final sparse magnifier child is a partial requested bucket.  The
    // legacy lower-TF pump does not promote that tail to a completed
    // request.security value merely because the input array ended.
    if (retained_.bar_magnifier && next_input_ms == 0)
        calling_bar_complete = false;
    bool security_boundary_ahead = false;
    if (retained_.bar_magnifier && next_input_ms != 0) {
        const bool caller_boundary = tf_change(
            bar.timestamp, next_input_ms, retained_.script_tf,
            host.syminfo_.timezone, host.syminfo_.session);
        if (caller_boundary) {
            for (const auto& state : host.security_eval_states_) {
                if (host.pine_security_state(state.sec_id).publish_gate_tf_seconds > 0) {
                    security_boundary_ahead = true;
                    break;
                }
            }
        }
    }
    if (security_boundary_ahead) {
        deferred_boundary_input_.bar = bar;
        deferred_boundary_input_.next_input_ms = next_input_ms;
        deferred_boundary_input_.prior_script_open_ms = context.script_interval.open_ms;
        deferred_boundary_input_.calling_bar_complete = true;
        deferred_boundary_input_.all_security_states = false;
        deferred_boundary_input_.active = true;
        capture_deferred_callers(
            deferred_boundary_input_, context.script_interval.open_ms);
        prior_input_script_open_ms_ = context.script_interval.open_ms;
        return;
    }
    const bool deferred_gate = host.scheduler_feed_security_input(
        bar, next_input_ms, calling_bar_complete,
        boundary && !retained_.bar_magnifier);
    if (deferred_gate) {
        deferred_boundary_input_.bar = bar;
        deferred_boundary_input_.next_input_ms = next_input_ms;
        deferred_boundary_input_.prior_script_open_ms = prior_input_script_open_ms_;
        deferred_boundary_input_.calling_bar_complete = false;
        deferred_boundary_input_.all_security_states = false;
        deferred_boundary_input_.active = true;
        capture_deferred_callers(
            deferred_boundary_input_, prior_input_script_open_ms_);
    }
    if (calling_bar_complete && !retained_.bar_magnifier) {
        awaiting_legacy_script_open_ms_ = boundary
            ? prior_input_script_open_ms_ : context.script_interval.open_ms;
    }
    prior_input_script_open_ms_ = context.script_interval.open_ms;
}

void PineScheduler::tick(const Bar& bar, const NativeTickContext& context,
                         PineStrategyHost& host) {
    if (!retained_.is_stream) return;
    input_is_observed_ticks_ = true;
    const auto& interval = context.decision.input_interval;
    if (last_stream_input_open_ms_ == interval.open_ms) return;
    if (prior_input_script_open_ms_ != std::numeric_limits<std::int64_t>::min()
        && prior_input_script_open_ms_ != context.decision.script_interval.open_ms) {
        // A realtime tick can be the first child of the next caller after a
        // sparse warmup.  The legacy stream replays the retained final child
        // at this boundary (without advancing the requested-context slot).
        host.scheduler_publish_security_boundary();
    }
    last_stream_input_open_ms_ = interval.open_ms;
    const auto& script = context.decision.script_interval;
    const bool complete = interval.next_period_open_ms >= script.next_period_open_ms;
    (void)host.scheduler_feed_security_input(
        bar, interval.next_input_open_ms, complete, false);
    prior_input_script_open_ms_ = script.open_ms;
}

void PineScheduler::bar_open(const Bar& value, const NativeDecisionContext& context,
                             PineStrategyHost& host) {
    const bool evaluate_chart = evaluates_chart_at(context.script_bar_open_ms);
    if (history_mode_ && evaluate_chart
        && (!history_checkpoint_valid_ || current_script_open_ms_ != context.script_bar_open_ms)) {
        snapshot_coof_script_state(host);
        history_checkpoint_valid_ = true;
        history_bodies_ = history_sample_ = 0;
        history_sub_index_ = -1;
        history_point_ordinal_ = 0;
    }
    if (context.script_bar_open_ms != current_script_open_ms_ || !current_script_bar_valid_) {
        current_script_open_ms_ = context.script_bar_open_ms;
        if (evaluate_chart && host.scheduler_coof_enabled()) snapshot_coof_script_state(host);
    }
    if (!retained_.is_stream) {
        current_script_bar_ = value;
        current_script_bar_.timestamp = context.script_bar_open_ms;
        current_script_bar_valid_ = true;
    }
}

void PineScheduler::history_tick(const NativeDecisionContext&, PineStrategyHost&) {
    // The link walks the whole bar at BarClose.
}

void PineScheduler::begin_history_calculation(const Bar& working, bool first, bool closing,
                                              PineStrategyHost& host) {
    if (!history_checkpoint_valid_ || history_point_ordinal_ == 0
        || source_bar_count_ < 0
        || static_cast<std::size_t>(source_bar_count_) >= host.adapter_.history_coverage_.size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "history body has no chart coverage");
    auto& coverage = host.adapter_.history_coverage_[static_cast<std::size_t>(source_bar_count_)];
    if (coverage.chart_open_ms != working.timestamp)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "history body and input coverage identify different chart bars");
    // The link starts on the opening snapshot. Between points put back
    // only the script; the book keeps the fills since the open.
    if (!first) restore_coof_script_state(host);
    language_.history_slot_is_new_ = true; // restored series ends at the preceding chart bar
    language_.is_first_tick_ = first;
    language_.is_last_tick_ = closing;
    publish_series(working, host);
    if (closing) host.scheduler_finish_native_fixed_security(working);
    if (first) host.scheduler_update_session_state();
}

void PineScheduler::finish_history_calculation(const Bar& working, bool closing,
                                               PineStrategyHost& host) {
    auto& coverage = host.adapter_.history_coverage_[static_cast<std::size_t>(source_bar_count_)];
    coverage.observations.push_back({history_point_ordinal_, working.close});
    coverage.bodies = ++history_bodies_;
    BrokerStateHashSink fold;
    fold.h = host.adapter_.history_observations_digest_;
    if (history_bodies_ == 1) {
        fold.i(working.timestamp); fold.i(*coverage.chart_end_ms);
        fold.s(coverage.required_input_clock); fold.s(coverage.actual_input_clock);
        fold.s(coverage.path_kind); fold.i(coverage.actual_slots); fold.i(coverage.actual_points);
    }
    fold.u(history_point_ordinal_); fold.d(working.close);
    host.adapter_.history_observations_digest_ = fold.h;
    if (closing) {
        commit_coof_script_state(host);
        history_checkpoint_valid_ = false;
    }
}

void PineScheduler::publish_calculation(const Bar& bar, PineStrategyHost& host) {
    // The link has already settled every fill up to this calculation.
    // Keep the engine's lot count and average when publishing the script.
    ++host.source_callback_count_;
    const auto trading_days = host.scoped_trading_days();
    auto* ambient = detail::run_consumer(host).pump_ambient();
    internal::AmbientDayPartitionScope partition(
        ambient, host.chart_day_partition_.empty() ? nullptr : &host.chart_day_partition_);
    const bool capturing = host.selected_begin_evaluation(bar.timestamp);
    const detail::IntentCaptureScope capture_scope(host, capturing);
    // The link dates the physical position at its opening chart bar. Fills
    // from the calculation below belong to a later publication.
    host.scheduler_seal_closed_rows(bar.timestamp, host.position_side_ == PositionSide::FLAT
        ? std::numeric_limits<std::int64_t>::min() : host.position_entry_time_);
    internal::AmbientEmaSeedingScope ema_scope(ambient, host.chart_ema_na_warmup_);
    internal::AmbientBarContextScope bar_scope(ambient, host.pine_bar_index(), bar_index_offset());
    host.on_source_bar(bar);
    if (capturing) host.selected_finish_evaluation();
}

OrderLink::Stamp PineScheduler::chart_stamp(std::int64_t time_ms, std::int64_t input_ms,
                                            const NativeDecisionContext& context,
                                            const PineStrategyHost& host) const {
    // The first input sets the risk day even when an overnight session
    // gives the chart a different label.
    auto clock = host.adapter_.cap_clock(context);
    const int first_input = context.coordinate.input_interval_index;
    clock.timestamp = first_input >= 0 && static_cast<std::size_t>(first_input) < retained_.bars.size()
        ? retained_.bars[static_cast<std::size_t>(first_input)].timestamp : input_ms;
    return {time_ms, context.coordinate.interval_index, compat::pine::IntradayCap::risk_day(clock).key};
}

void PineScheduler::trade(double price, const NativeDecisionContext& context,
                          PineStrategyHost& host) {
    auto& link = host.link_;
    if (link.started()) {
        link.move(price);
        return;
    }
    // On a passthrough feed the tick's script label is the trade time.
    // The seal uses the input open. A coarser chart has its own open.
    const auto input = context.input_interval.open_ms;
    const auto open = host.native_aggregates_input_bars() ? context.script_bar_open_ms : input;
    link.start(price, chart_stamp(chart_time(open, host), input, context, host));
    link.open(price);
}

namespace {
// A lower row with no trades and no price movement is one discrete print.
bool single_print(const Bar& bar) noexcept {
    return bar.volume == 0.0 && bar.high == bar.open && bar.low == bar.open
        && bar.close == bar.open;
}
}  // namespace

OrderLink::ChartBar PineScheduler::chart_path(const Bar& bar, const NativeDecisionContext& context,
                                              const PineStrategyHost& host) const {
    const auto stamp = chart_stamp(bar.timestamp, context.sub_bar_open_ms, context, host);
    return {bar.open, bar.high, bar.low, bar.close, stamp.time_ms, stamp.index, stamp.day};
}

void PineScheduler::play_chart_bar(const Bar& bar, const NativeDecisionContext& context,
                                   bool suppress_close, PineStrategyHost& host) {
    // Only the script body sees the fill reply. Restore the driver's
    // closing point before the checkpoint restore and on exceptions.
    struct FillCalculation {
        PineExecutionAdapter& adapter;
        NativeExecutionConsumer::CalculationScope calculation;

        FillCalculation(PineStrategyHost& host, NativePathPhase phase, double price)
            : adapter(host.adapter_), calculation(detail::run_consumer(host)) {
            // CalculationScope publishes its own mutable copy through a
            // read-only view. The driver's execution frame stays at the close.
            auto& point = *const_cast<NativeCurrentPointView*>(detail::live_callback_point(host));
            point.price = price;
            point.quote_kind = NativeCurrentQuoteKind::MarketDecision;
            auto& coordinate = point.decision.coordinate;
            coordinate.path_phase = phase;
            coordinate.provenance = phase == NativePathPhase::Open
                ? NativePriceProvenance::ModeledOHLCOpen : NativePriceProvenance::Confirmed;

            adapter.coof_context_ = point.decision;
            adapter.coof_fill_target_print_ = point.price;
            adapter.coof_recalc_active_ = true;
        }
        ~FillCalculation() {
            adapter.coof_recalc_active_ = false;
            adapter.coof_fill_target_print_ = std::numeric_limits<double>::quiet_NaN();
            adapter.coof_context_ = {};
        }
    };

    const bool coof = host.scheduler_coof_enabled();
    bool first = true;
    const OrderLink::Calculate calculate = [&](const OrderLink::Piece& so_far, bool closing) {
        // A fill calculation still sees the complete chart bar. History
        // ticks see only the prices that the walk has reached.
        Bar working = bar;
        if (history_mode_) {
            working = {so_far.open, so_far.high, so_far.low, so_far.close, bar.volume, bar.timestamp};
            // One native callback holds the whole walk. Its ordinal
            // cannot tell the script's calculations apart.
            history_point_ordinal_ = host.source_callback_count_ + 1;
            begin_history_calculation(working, first, closing, host);
        } else {
            if (coof) {
                restore_coof_script_state(host);
                language_.is_first_tick_ = true;
                language_.is_last_tick_ = true;
                language_.history_slot_is_new_ = !language_.coof_checkpoint_contains_current_bar_;
            }
            publish_series(working, host);
            if (first) {
                host.scheduler_finish_native_fixed_security(working);
                if (const auto* spec = detail::run_spec(host); spec && !spec->timeframe_undetected)
                    host.scheduler_update_session_state();
            }
        }
        if (first) ++host.source_bar_index_;
        host.current_bar_ = working;
        host.bar_index_ = host.source_bar_index_;
        // A stream's retained input ends at the warmup, not at the chart's last bar.
        host.barstate_islast_ = host.stream_is_realtime()
            || (!retains_stream() && host.source_bar_index_ == host.source_last_bar_index_);
        if (suppress_close && closing) {
            host.barstate_islast_ = false;
            host.selected_clear_suppressed_evaluation(bar.timestamp);
        } else {
            // The last stretch belongs to the ordinary closing calculation.
            std::optional<FillCalculation> reply;
            if (coof && !closing)
                reply.emplace(host, host.link_.calculation_phase(), so_far.close);
            publish_calculation(working, host);
            last_published_script_open_ms_ = bar.timestamp;
            if (history_mode_) finish_history_calculation(working, closing, host);
        }
        if (history_mode_ ? closing : first) host.scheduler_mark_report_point(bar.timestamp);
        first = false;
        if (coof && !closing) restore_coof_script_state(host);
    };
    // Once the prices have arrived in order, only the closing print
    // remains. Replaying the extremes would give orders a second chance.
    auto& link = host.link_;
    if (link.started()) {
        link.close_bar(bar.close, calculate);
    } else if (const Bar* last = lower_path_bar_at(host, context);
               last && host.native_aggregates_input_bars()) {
        // The lower path already includes any separate chart prints. Walk
        // its rows in order: consecutive openings can have the same price.
        auto stamp = chart_stamp(bar.timestamp, context.sub_bar_open_ms, context, host);
        stamp.piece_count = static_cast<std::size_t>(context.sub_count);
        link.start(bar.open, stamp);
        const OrderLink::Calculate at_close = [&](const OrderLink::Piece&, bool closing) {
            // A crossing row can extend beyond the chart's own range.
            calculate({bar.open, bar.high, bar.low, bar.close}, closing);
        };
        auto& run = *link.run_;
        const Bar* begin = last - context.sub_index;
        for (auto* part = begin; part <= last; ++part) {
            run.source_time_ms = part->timestamp;
            run.source_index = static_cast<int>(part - begin);
            if (single_print(*part)) {
                if (part == last) link.jump_to_close(bar.close, at_close);
                else link.open(part->open, calculate);
                continue;
            }
            link.open(part->open, calculate);
            const bool high_first = detail::run_consumer(host).path_high_first(*part);
            run.phase = high_first ? NativePathPhase::High : NativePathPhase::Low;
            link.move(high_first ? part->high : part->low, calculate);
            run.phase = high_first ? NativePathPhase::Low : NativePathPhase::High;
            link.move(high_first ? part->low : part->high, calculate);
            run.phase = NativePathPhase::Close;
            if (part == last) link.close_bar(bar.close, at_close);
            else link.move(part->close, calculate);
        }
    } else {
        link.bar(chart_path(bar, context, host), calculate);
    }
    // Every calculation compares with the same preceding chart bar.
    host.prev_bar_timestamp_ = bar.timestamp;
}

std::int64_t PineScheduler::chart_time(std::int64_t open_ms, const PineStrategyHost& host) const {
    if (retained_.is_stream && input_is_observed_ticks_
        && !retained_.bars.empty() && calendar_period_for(retained_.script_tf) == CalendarPeriod::DAY
        && internal::tf_to_clock_seconds(retained_.input_tf) == 86400
        && host.syminfo_.session == "1800-1700"
        && host.syminfo_.timezone == "America/New_York") {
        const auto stamp = session_period_open_ms(open_ms,
            host.syminfo_.timezone, host.syminfo_.session, CalendarPeriod::DAY);
        const auto next_stamp = session_period_open_ms(retained_.bars.back().timestamp + 86400000LL,
            host.syminfo_.timezone, host.syminfo_.session, CalendarPeriod::DAY);
        return std::max(stamp, next_stamp);
    }
    return open_ms;
}

void PineScheduler::bar(const Bar& value, const NativeDecisionContext& context, PineStrategyHost& host) {
    // Only the terminal sub-bar supplies the full chart prices.
    language_.is_first_tick_ = context.is_terminal_sub_bar;
    language_.is_last_tick_ = context.is_terminal_sub_bar;
    language_.history_slot_is_new_ = context.is_terminal_sub_bar;
    if (!context.is_terminal_sub_bar) return;
    // A FeedTolerant native stream can emit a quiet carried callback for
    // the calendar-aligned slot immediately preceding the last raw-label
    // warmup bar. The retired source stream starts its realtime cadence from
    // that warmup bar's next source slot, so it never published this stale
    // callback to generated code.
    if (retained_.is_stream && current_script_bar_valid_
        && context.script_bar_open_ms <= current_script_bar_.timestamp) {
        // The generic driver still dispatched a script point. Preserve the
        // public one-hash-per-dispatch accounting without exposing it to the
        // source callback cadence.
        host.scheduler_record_broker_hash();
        return;
    }
    const bool evaluate_chart = evaluates_chart_at(context.script_bar_open_ms);
    const bool coof = host.scheduler_coof_enabled();
    Bar script_bar = value;
    // A partial seal can retain the last tick's label in the callback.
    // The closing coordinate always names the chart bar being sealed.
    script_bar.timestamp = chart_time(context.coordinate.open_ms, host);
    current_script_bar_ = script_bar;
    current_script_bar_valid_ = true;
    const bool completes_awaiting_legacy_script = awaiting_legacy_script_open_ms_
        == context.script_bar_open_ms;
    // This callback runs ahead of the bar's legacy completion when no input
    // of a later script bar has been seen, nothing is awaited, and the
    // retained cursor completes the bar only on the next input, as a
    // boundary. The cursor is stepped onto that input here; input() reads the
    // same flags from it when the input arrives.
    bool boundary_completion_ahead = false;
    if (!retained_.bar_magnifier && !uses_aux_security_feed_ && input_script_cursor
        && awaiting_legacy_script_open_ms_ == std::numeric_limits<std::int64_t>::min()
        && prior_input_script_open_ms_ == context.script_bar_open_ms
        && !host.security_sites_kernel_routed()) {
        auto& cursor = *input_script_cursor;
        const InputView retained = retained_input();
        const std::size_t next = cursor.position();
        if (next > 0 && next < input_script_size_ && next < retained.size()) {
            const auto ahead = cursor.next(retained[next]);
            boundary_completion_ahead = ahead.complete != 0U && ahead.boundary != 0U;
        }
    }
    if (deferred_boundary_input_.active
        && !deferred_boundary_input_.all_security_states
        && deferred_boundary_input_.prior_script_open_ms == context.script_bar_open_ms) {
        // The legacy magnifier feeds the boundary-triggering lower bar after
        // the completed script callback; it does not replay the caller at the
        // callback boundary.  The ordinary batch loop does replay it.
        if (!retained_.bar_magnifier)
            host.scheduler_publish_security_boundary();
    } else if (boundary_completion_ahead) {
        // The same replay, for a bar the kernel calculates before the input
        // that reports its completion: that input is not held back for this
        // callback, it has not been seen yet.
        host.scheduler_publish_security_boundary();
    }
    const int chart_index = context.coordinate.input_interval_index;
    if (uses_aux_security_feed_)
        host.scheduler_feed_aux_security(chart_index, evaluate_chart);
    const bool suppress_probe_tail = host.probe_suppress_tail_logic()
        && expected_source_bars_ > 0
        && source_bar_count_ + 1 >= expected_source_bars_;
    if (!evaluate_chart) {
        // Prices before the chart origin have no script body, but their
        // closing print still ends the walk that those prices started.
        if (host.link_.started())
            host.link_.close_bar(script_bar.close, [](const OrderLink::Piece&, bool) {});
        host.scheduler_finish_native_fixed_security(script_bar);
        ++chart_prefix_bars_;
        if (!host.realtime_tail() || host.realtime_tail_horizon_bars_ <= 0)
            host.source_last_bar_index_ = --host.last_bar_index_;
        // The chart has no history slot here, but requests and the report
        // still follow the retained feed's clock.
        host.scheduler_mark_report_point(script_bar.timestamp);
    } else {
        play_chart_bar(script_bar, context, suppress_probe_tail, host);
    }
    if (coof && evaluate_chart) commit_coof_script_state(host);
    if (uses_aux_security_feed_) host.scheduler_feed_deferred_aux_security(chart_index);
    if (deferred_boundary_input_.active
        && deferred_boundary_input_.prior_script_open_ms == context.script_bar_open_ms) {
        const DeferredBoundaryInput deferred = deferred_boundary_input_;
        {
            PineRequestCallerScope deferred_scope(
                host,
                deferred.input_caller != 0 ? deferred.input_caller
                                           : host.request_active_caller(),
                deferred.chart_caller != 0 ? deferred.chart_caller
                                           : host.request_active_chart_caller());
            if (deferred.all_security_states) {
                (void)host.scheduler_feed_security_input(
                    deferred.bar, deferred.next_input_ms,
                    deferred.calling_bar_complete, false);
            } else {
                host.scheduler_feed_deferred_security_input(
                    deferred.bar, deferred.next_input_ms);
            }
        }
        deferred_boundary_input_ = {};
    }
    if (completes_awaiting_legacy_script) {
        awaiting_legacy_script_open_ms_ = std::numeric_limits<std::int64_t>::min();
    }
    ++source_bar_count_;
    if (terminal_source_bar()) {
        // This count ends a batch or the warm-up. The check consumes no
        // orders, so the same book can continue after the warm-up.
        if (source_bar_count_ == expected_source_bars_)
            host.link_.end();
        if (evaluate_chart && !suppress_probe_tail && !history_mode_)
            host.scheduler_record_range_end(current_script_bar_);
        if (!retained_.is_stream) host.scheduler_finish_security_sequence();
    }
    host.scheduler_record_broker_hash();
}

// What a script-bucket cursor of this scheduler is told follows a retained input.
std::int64_t PineScheduler::retained_open_after(const void* scheduler,
                                                std::size_t position) noexcept {
    const auto& self = *static_cast<const PineScheduler*>(scheduler);
    const InputView retained = self.retained_input();
    if (position + 1 < retained.size()) return retained[position + 1].timestamp;
    return self.retains_stream() ? 0 : std::numeric_limits<std::int64_t>::max();
}

} // namespace pineforge::source
