#include <pineforge/source/pine_strategy_host.hpp>
/*
 * pine_aux_security.cpp — requests can use a feed separate from the chart.
 */

#include "../engine_internal.hpp"
#include "../native_execution_consumer.hpp"
#include <pineforge/run_failure.hpp>

#include <pineforge/source/pine_security_timeframe.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <vector>

namespace pineforge {
using namespace source;

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1

bool source::PineStrategyHost::set_aux_security_feed(const Bar* bars, int n,
                                           const std::string& input_tf) {
    guard_native_mutation("set_aux_security_feed");
    return install_aux_security_feed(bars, n, input_tf, true);
}

bool source::PineStrategyHost::set_aux_security_feed_borrowed(const Bar* bars, int n,
                                                             const std::string& input_tf) {
    guard_native_mutation("set_aux_security_feed_borrowed");
    return install_aux_security_feed(bars, n, input_tf, false);
}

bool source::PineStrategyHost::install_aux_security_feed(const Bar* bars, int n,
                                                        const std::string& input_tf, bool copy) {
    if (n == 0) {
        aux_security_bars_ = {};
        aux_security_input_tf_.clear();
        release_aux_security_chart_ranges();
        return true;
    }
    if (n < 0 || bars == nullptr || input_tf.empty()) {
        note_run_failure(
            *this, "auxiliary request.security feed requires bars, a positive count, and input_tf",
            RunFailureCode::security_feed_refused, {{"reason", "aux_feed_shape"}});
        return false;
    }
    const int seconds = request_clock_seconds(input_tf);
    if (seconds <= 0) {
        note_run_failure(*this, "auxiliary request.security feed requires a fixed positive input_tf",
                         RunFailureCode::security_feed_refused,
                         {{"reason", "aux_feed_timeframe"}});
        return false;
    }
    for (int i = 1; i < n; ++i) {
        if (bars[i].timestamp <= bars[i - 1].timestamp) {
            note_run_failure(
                *this, "auxiliary request.security feed timestamps must be strictly increasing",
                RunFailureCode::security_feed_refused, {{"reason", "aux_feed_order"}});
            return false;
        }
    }
    aux_security_bars_ = {bars, static_cast<std::size_t>(n), input_tf, copy};
    aux_security_input_tf_ = input_tf;
    clear_aux_security_chart_ranges();
    clear_run_failure(*this);
    return true;
}

void source::PineStrategyHost::refresh_aux_security_digest() {
    aux_security_digest_ = ::pineforge::detail::aux_digest(
        aux_security_bars_, aux_security_chart_begin_, aux_security_chart_end_);
}

bool source::PineStrategyHost::source_aux_security_feed_enabled() const {
    return !aux_security_bars_.empty();
}

void source::PineStrategyHost::source_aux_security_input_view(
        const Bar*& bars, int& n) const {
    bars = aux_security_bars_.data();
    n = static_cast<int>(aux_security_bars_.size());
}

void source::PineStrategyHost::clear_aux_security_chart_ranges() {
    aux_security_chart_begin_.clear();
    aux_security_chart_end_.clear();
    refresh_aux_security_digest();
}

void source::PineStrategyHost::prepare_aux_security_chart_ranges(
        const Bar* chart_bars, int n_chart, const std::string& chart_tf) {
    clear_aux_security_chart_ranges();
    if (!aux_security_feed_enabled()) return;
    if (chart_bars == nullptr || n_chart <= 0) {
        throw coded<std::runtime_error>(
            RunFailureCode::security_feed_refused, {{"reason", "aux_feed_no_chart"}},
            "auxiliary request.security feed requires at least one native chart bar");
    }

    const int chart_seconds = request_clock_seconds(chart_tf);
    const int aux_seconds = request_clock_seconds(aux_security_input_tf_);
    if (chart_seconds <= 0 || aux_seconds <= 0
        || aux_seconds >= chart_seconds) {
        throw coded<std::runtime_error>(
            RunFailureCode::security_feed_refused, {{"reason", "aux_feed_not_finer"}},
            "auxiliary request.security feed input_tf must be fixed and strictly finer than the native chart timeframe");
    }
    if (chart_seconds % aux_seconds != 0) {
        throw coded<std::runtime_error>(
            RunFailureCode::security_feed_refused, {{"reason", "aux_feed_not_divisor"}},
            "auxiliary request.security feed input_tf must evenly divide the native chart timeframe");
    }
    for (int i = 1; i < n_chart; ++i) {
        if (chart_bars[i].timestamp <= chart_bars[i - 1].timestamp) {
            throw coded<std::runtime_error>(
                RunFailureCode::security_feed_refused, {{"reason", "aux_chart_order"}},
                "native chart feed timestamps must be strictly increasing with an auxiliary security feed");
        }
    }

    const auto chart_count = static_cast<std::size_t>(n_chart);
    ::pineforge::detail::AuxRanges ranges(chart_count,
        NativeExecutionConsumer::bound(*this).host_windows().feed_window_bytes,
        report_scratch_directory(), scratch_io_policy_for_run());
    const auto publish = [&] {
        ranges.finish(aux_security_chart_begin_, aux_security_chart_end_);
        refresh_aux_security_digest();
    };
    TimeframeAggregator chart_router(chart_tf, aux_security_input_tf_,
                                     syminfo_.timezone, syminfo_.session);
    const CalendarPeriod chart_period = calendar_period_for(chart_tf);
    const bool calendar_chart = chart_period != CalendarPeriod::NONE;
    // Calendar chart timestamps are the ACTUAL exchange bar opens and define
    // the authoritative partition.  A native daily bar may begin at a shifted
    // special-session open (NSE Muhurat), or may coalesce more than one
    // nominal session key (the CME Labor-Day Sunday/Monday sessions).  Route
    // each auxiliary bar through [chart_ts[i], chart_ts[i + 1]) while retaining
    // the native label for chart and broker semantics.  Nominal calendar keys
    // remain useful only for ignoring wider leading/trailing feed coverage.
    int64_t first_chart_key = 0, last_chart_key = 0;
    for (int i = 0; i < n_chart; ++i) {
        // Key each native bar by the session it COVERS: OANDA stamps daily
        // bars at the 17:00 ET break, one hour before the 1800-1700 session
        // the bar actually carries, and the raw stamp would key one session
        // too early -- the tail prefilter below would then drop the last
        // bar's entire slice as beyond last_chart_key.
        const int64_t key = calendar_chart
            ? session_period_open_ms(
                  session_covered_instant_ms(chart_bars[i].timestamp,
                                             syminfo_.timezone,
                                             syminfo_.session),
                  syminfo_.timezone, syminfo_.session, chart_period)
            : chart_bars[i].timestamp;
        // A calendar bar may share its covered-session key with the native
        // bar after it: an NSE Muhurat session held after the regular close
        // (Sunday 2023-11-12 18:15 IST, Monday 2022-10-24 18:15 IST on the
        // nifty-1d lane) covers the NEXT regular session. The calendar route
        // below partitions by the native timestamps, which are strictly
        // increasing (checked above), so the two keep their own slices; only
        // a key that runs backwards is refused there. Intraday slices start
        // at the native opens, which serve as their keys.
        if (i && (calendar_chart ? key < last_chart_key : key <= last_chart_key)) {
            publish();
            throw coded<std::runtime_error>(
                RunFailureCode::security_feed_refused, {{"reason", "aux_chart_period_identity"}},
                "native chart feed trading-period identities must be unique and strictly increasing with an auxiliary security feed");
        }
        if (!i) first_chart_key = key;
        last_chart_key = key;
    }
    std::size_t chart_index = 0;
    if (calendar_chart) {
        const int64_t first_chart_timestamp = chart_bars[0].timestamp;
        internal::FeedCalendar clock;
        int64_t period_key = 0, until = std::numeric_limits<int64_t>::min();
        for (std::size_t aux_index = 0; aux_index < aux_security_bars_.size(); ++aux_index) {
            const int64_t aux_timestamp = aux_security_bars_[aux_index].timestamp;
            // The bars go forward in time: ask again only where the answer can change.
            if (aux_timestamp >= until) period_key = internal::period_open_until(
                aux_timestamp, syminfo_.timezone, syminfo_.session, chart_period, clock, until);
            // History before the first chart open is fed independently.
            if (aux_timestamp < first_chart_timestamp || period_key < first_chart_key
                || period_key > last_chart_key) {
                continue;
            }
            while (chart_index + 1 < static_cast<std::size_t>(n_chart)
                   && chart_bars[chart_index + 1].timestamp <= aux_timestamp) {
                ++chart_index;
            }
            ranges.record(chart_index, aux_index);
        }
    } else {
        const uint64_t chart_ms = static_cast<uint64_t>(chart_seconds) * 1000;
        for (std::size_t aux_index = 0;
             aux_index < aux_security_bars_.size(); ++aux_index) {
            const int64_t aux_timestamp = aux_security_bars_[aux_index].timestamp;
            // Route from the latest native open for at most one chart interval.
            // Ignore wider coverage before or after the chart span, and
            // refuse a finer bar in a gap inside it.
            if (aux_timestamp < first_chart_key) continue;
            while (chart_index + 1 < chart_count
                   && chart_bars[chart_index + 1].timestamp <= aux_timestamp) {
                ++chart_index;
            }
            if (static_cast<uint64_t>(aux_timestamp)
                - static_cast<uint64_t>(chart_bars[chart_index].timestamp) >= chart_ms) {
                if (chart_index + 1 == chart_count) continue;
                publish();
                throw coded<std::runtime_error>(
                    RunFailureCode::engine_invariant, {},
                    "auxiliary request.security bar does not map to a native chart bar");
            }
            ranges.record(chart_index, aux_index);
        }
    }
    // Keep the sentinel for a chart interval with no finer bars. Each
    // request can then distinguish an empty slice from a missing chart bar.
    publish();
}

std::optional<int64_t> source::PineStrategyHost::aux_security_calling_close_ms() const {
    if (script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay && input_tf_ == script_tf_)
        return current_bar_.timestamp + script_tf_seconds_ * int64_t{1000};
    const CalendarPeriod chart_period = calendar_period_for(input_tf_);
    if (chart_period != CalendarPeriod::NONE) {
        return session_period_last_traded_close_ms(
            session_covered_instant_ms(current_bar_.timestamp,
                                       syminfo_.timezone, syminfo_.session),
            syminfo_.timezone, syminfo_.session, chart_period);
    }
    const int chart_seconds = request_clock_seconds(input_tf_);
    if (chart_seconds <= 0) return std::nullopt;
    return current_bar_.timestamp + static_cast<int64_t>(chart_seconds) * 1000;
}

void source::PineStrategyHost::feed_aux_history(
        const ::pineforge::detail::AuxBars& bars, int64_t first_chart_open) {
    auto i = bars.lower_bound_time(security_data_start_ms_);
    if (i == bars.size() || bars[i].timestamp >= first_chart_open) return;

    // Earlier closes advance history before the first merge latch opens.
    // An array's expression consumes them without adding chart elements.
    for (; i != bars.size() && bars[i].timestamp < first_chart_open; ++i) {
        std::optional<int64_t> next;
        if (i + 1 < bars.size()) next = bars.timestamp(i + 1);
        for (auto& state : security_eval_states_) {
            auto& pine = pine_security_state(state.sec_id);
            if (pine.finer_feed_served != aux_security_finer_feeding_) continue;
            pine_feed_security_eval_state(state, bars[i], false, next);
            if (!pine.lower_tf_array_requested) continue;
            auto& rows = pine.lower_tf_input_buffer;
            if (rows.size() >= static_cast<std::size_t>(pine.lower_tf_input_aggregation_ratio)) {
                const auto consumed = publish_lower_tf_rows(state, pine, rows, false);
                rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(consumed));
            }
        }
    }
    for (auto& state : security_eval_states_) {
        auto& pine = pine_security_state(state.sec_id);
        if (pine.finer_feed_served == aux_security_finer_feeding_ && pine.lower_tf_array_requested)
            pine.lower_tf_input_buffer.clear();
    }
}

void source::PineStrategyHost::feed_aux_security_for_chart_bar(int chart_index) {
    const std::size_t idx = static_cast<std::size_t>(chart_index);
    if (idx >= aux_security_chart_begin_.size()
        || idx >= aux_security_chart_end_.size()) {
        throw coded<std::runtime_error>(
            RunFailureCode::engine_invariant, {},
            "auxiliary request.security chart routing is not initialized");
    }
    const std::size_t begin = aux_security_chart_begin_[idx];
    const std::size_t end = aux_security_chart_end_[idx];
    const Bar* calling_bar = scheduler_.current_script_bar();
    if (calling_bar == nullptr) {
        throw coded<std::runtime_error>(
            RunFailureCode::engine_invariant, {},
            "auxiliary request.security routing requires a calling chart bar");
    }
    // Only a chart of days, weeks or months can be a request's own series.
    const auto chart_timeframe = script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay
        ? std::nullopt : native_calendar::parse_timeframe(script_tf_);
    const auto input_timeframe = chart_timeframe ? native_calendar::parse_timeframe(input_tf_) : std::nullopt;
    const bool native_calendar_input = chart_timeframe && input_timeframe
        && same_calendar_timeframe(*input_timeframe, *chart_timeframe);
    const auto uses_native_chart = [&](const auto& state) {
        if (!native_calendar_input) return false;
        const auto& pine = pine_security_state(state.sec_id);
        const auto requested_timeframe = native_calendar::parse_timeframe(state.tf);
        return requested_timeframe
            && same_calendar_timeframe(*requested_timeframe, *chart_timeframe)
            && !pine.heikinashi && !pine.lower_tf_array_requested;
    };
    if (idx == 0) feed_aux_history(aux_security_bars_, calling_bar->timestamp);
    const std::size_t missing = std::numeric_limits<std::size_t>::max();
    const bool empty_slice = begin == missing || end == missing;
    // An empty slice contributes one chart candle, even inside the feed.
    const bool use_chart_for_empty_slice = empty_slice && !aux_security_bars_.empty();
    // When the next chart bar opens. After the last one the symbol's hours say it.
    const auto next_chart_open = [&]() -> std::optional<int64_t> {
        if (const auto bar = scheduler_.retained_input_from(chart_index, calling_bar->timestamp))
            return bar->timestamp;
        const auto open = pine_time_offset(calling_bar->timestamp, -1, "", "", "", 0, false);
        return is_na(open) ? std::nullopt : std::optional<int64_t>(open);
    };
    for (std::size_t state_index = 0; state_index < security_eval_states_.size();
         ++state_index) {
        auto& state = security_eval_states_[state_index];
        bool chart_series = uses_native_chart(state);
        bool chart_bucket_input = false;
        if (use_chart_for_empty_slice && !chart_series) {
            const auto& site = pine_security_state(state.sec_id);
            if (!state.tf.empty() && !site.heikinashi
                && !site.lower_tf_array_requested) {
                const int requested_seconds = request_clock_seconds(state.tf);
                chart_series = requested_seconds == script_tf_seconds_
                    && calendar_period_for(state.tf) == CalendarPeriod::NONE;
                // A historical projection needs the first chart input of its period
                // even when that input has no finer bars. Calendar-only widths are -1.
                chart_bucket_input = (!site.lookahead_on || !site.historical_projections.empty())
                    && (requested_seconds == -1 || requested_seconds > script_tf_seconds_
                        || internal::joined_by_calendar(state.tf, script_tf_));
            }
        }
        if (!chart_series && !chart_bucket_input) {
            if (!empty_slice) continue;
            const auto& site = pine_security_state(state.sec_id);
            if (site.no_loaded_bars || site.uses_native_intrabar_feed()
                || site.finer_feed_served || site.lower_tf_array_requested) continue;
            const bool native_clock = pine_native_fixed_security_clock(state);
            // Lookahead selects at the chart open. Confirmed rows drain at the close.
            if (site.lookahead_on && (native_clock || reads_request_periods(state.tf, true)))
                pine_feed_security_eval_state(state, *calling_bar, true, std::nullopt);
            if (site.gaps_on && !native_clock) clear_security(state.sec_id);
            continue;
        }
        if (request_input_excluded(state, calling_bar->timestamp)) continue;
        auto& pine = pine_security_state(state.sec_id);
        if (pine.no_loaded_bars || pine.uses_native_intrabar_feed()
            || (state.eval_complete_count > 0
                && state.current_bar.timestamp == calling_bar->timestamp)) {
            continue;
        }
        if (chart_bucket_input) {
            // The candle covers the whole slice, so the next input lies in the next chart bar.
            pine_feed_security_eval_state(state, *calling_bar, true, next_chart_open(),
                                          aux_security_calling_close_ms());
            continue;
        }
        state.current_sub_bar_count = 1;  // The calling bar itself is the only input.
        ++state.feed_count;
        ++state.eval_complete_count;
        pine.last_published_label = calling_bar->timestamp;
        internal::AmbientEmaSeedingScope warmup_scope(
            NativeExecutionConsumer::bound(*this).pump_ambient(), true);
        dispatch_pine_request(state, *calling_bar, true,
                              state.eval_complete_count - 1, true);
    }
    if (empty_slice) {
        publish_lower_tf_arrays();
        return;
    }

    const auto close = aux_security_calling_close_ms();
    // The calling chart bar's time, where TradingView merges a finer
    // lookahead_on request (calling_open_latches_first).
    const int64_t calling_open_ms = calling_bar->timestamp;

    // A first-bucket-latched evaluator (calling_open_latches_first) starts
    // every chart bar's slice live and is deferred once its first bucket of
    // the slice has been published.
    const int64_t first_ms = aux_security_bars_.timestamp(begin);
    const auto calendar = internal::TradingCalendarScope::mark(symbol_calendar_);
    const bool same_calendar = calendar.generation && calendar == slice_calendar_;
    slice_calendar_ = calendar;
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        pine.first_bucket_published = false;
        pine.deferred_aux.clear();
        auto& request = request_inputs(state);
        // Many chart bars can begin in one bucket. A chart of days has one a day.
        if (!same_calendar || first_ms >= request.opening_until) {
            request.opening_until = first_ms;
            request.opening = script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay
                ? state.aggregator.bucket_open_ms(first_ms, request.opening_until)
                : state.aggregator.bucket_open_ms(first_ms);
        }
        pine.slice_open_label = request.opening;
        request.site = &pine;
        // A site that the second feed serves takes that feed's bars only.
        request.served = !pine.finer_feed_served && !uses_native_chart(state);
        request.stepped = false;
    }

    // Keep the native chart slice intact across session and date boundaries.
    for (std::size_t i = begin; i < end; ++i) {
        const Bar aux_bar = aux_security_bars_[i];  // a copy: a request can read other rows meanwhile
        const bool calling_bar_complete = (i + 1 == end);
        // The next input can belong to the next chart bar.
        std::optional<int64_t> next;
        if (i + 1 < aux_security_bars_.size()) next = aux_security_bars_.timestamp(i + 1);
        // A chart bar without finer bars gives its own candle, before any later finer bar.
        if (calling_bar_complete && idx + 1 < aux_security_chart_begin_.size()
            && aux_security_chart_begin_[idx + 1] == missing) {
            if (const auto open = next_chart_open()) next = open;
        }
        for (std::size_t state_index = 0; state_index < security_eval_states_.size();
             ++state_index) {
            auto& state = security_eval_states_[state_index];
            auto& request = request_inputs_[state_index];
            if (!request.served) continue;
            // The calendar stands for the whole chart bar. After the first step
            // a bar that only merges asks it nothing.
            if (request.stepped && merge_request_input(state, request, aux_bar, calling_bar_complete, next))
                continue;
            PineSecurityEvalState& pine = *request.site;
            if (!pine.lower_tf_array_requested) {
                // TradingView merges the requested bar opening at or before
                // the calling bar's time. When none does -- OANDA stamps its
                // daily bars at 17:00 ET, inside the break before the 18:00
                // session they carry -- it reads the one before, the previous
                // slice's last bucket, so the chart body runs before this
                // slice is fed (lab tv w8c-ltfon-xau1d: 278/278 daily bars
                // read the 16:45 ET bucket, or Friday's on the Sunday stamp).
                // A last bucket no rule completed (the Thanksgiving "3"
                // singleton) is that bar too (lab tv w8c-ltfon-3m-xau1d, the
                // Black Friday bar): finalize and publish it first; lookahead_on
                // evaluated it on its sub-bars, so it rewrites that slot.
                if (pine.calling_open_latches_first
                    && !pine.first_bucket_published
                    && state.aggregator.bucket_open_ms(aux_bar.timestamp)
                           > calling_open_ms) {
                    if (state.aggregator.has_pending_partial()) {
                        AggregatedBar tail = state.aggregator.complete_pending_partial();
                        if (tail.is_complete) {
                            state.current_sub_bar_count = tail.sub_bar_count;
                            substitute_native_security_bar(state, tail.bar);
                            pine.apply_heikin_ashi(tail.bar, true);
                            state.eval_complete_count++;
                            pine.last_published_label = tail.bar.timestamp;
                            internal::AmbientEmaSeedingScope tail_warmup_scope(
                                NativeExecutionConsumer::bound(*this).pump_ambient(), true);
                            const std::uint64_t prior_caller =
                                pine.last_request_delivery.caller;
                            PineRequestCallerScope tail_scope(
                                *this,
                                prior_caller != 0 ? prior_caller
                                                  : request_active_caller_,
                                prior_caller != 0 ? prior_caller
                                                  : request_active_chart_caller_);
                            dispatch_pine_request(state, tail.bar, true,
                                                  state.eval_complete_count - 1,
                                                  true);
                        }
                    }
                    pine.first_bucket_published = true;
                }
                if (pine.calling_open_latches_first
                    && pine.first_bucket_published) {
                    // The latch is closed (the slice's first bucket is
                    // published, or none opens at or before the calling
                    // bar's time): the rest of the slice follows the chart
                    // body (feed_deferred_aux_security_for_chart_bar).
                    pine.deferred_aux.push_back(
                        {aux_bar, next.value_or(0),
                         calling_bar_complete, request_active_caller_,
                         request_active_chart_caller_,
                         request_active_chart_caller_});
                    continue;
                }
                const int64_t published_before = state.eval_complete_count;
                pine_feed_security_eval_state(
                    state, aux_bar, calling_bar_complete, next, close);
                request.stepped = request.periods.mark.generation != 0;
                // The slice's first bucket is published: a completion
                // labelled at or after the slice's first bucket open. An
                // older label is the previous slice's pending tail emitted
                // on this boundary (the Thanksgiving 21:57 singleton on
                // Black Friday's first minute): it precedes this bar's
                // first bucket in the requested series and does not latch.
                // A bucket before the request's first bar isn't counted, but
                // it is the slice's first one all the same.
                if (pine.calling_open_latches_first
                    && (state.eval_complete_count > published_before
                        || pine.last_published_label < pine.first_bar_ms)
                    && pine.last_published_label >= pine.slice_open_label) {
                    pine.first_bucket_published = true;
                }
                continue;
            }
            // Array elements belong to the chart slice only.
            pine_feed_security_eval_state(state, aux_bar, calling_bar_complete, next, close);
        }
    }

    publish_lower_tf_arrays();
}

void source::PineStrategyHost::feed_deferred_aux_security_for_chart_bar(int chart_index) {
    bool any = false;
    for (const auto& entry : pine_security_states_) {
        if (entry.second.calling_open_latches_first && !entry.second.deferred_aux.empty()) {
            any = true;
            break;
        }
    }
    if (!any) return;
    const auto close = aux_security_calling_close_ms();
    const auto end = aux_security_chart_end_[static_cast<std::size_t>(chart_index)];
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        if (!pine.calling_open_latches_first || pine.deferred_aux.empty()) {
            continue;
        }
        // Move the slice out first: feeding never re-enters the deferral
        // (first_bucket_published stays set until the next chart bar's
        // slice resets it), but the buffer must not be appended to while
        // it is walked.
        std::vector<DeferredAuxBar> held;
        held.swap(pine.deferred_aux);
        for (const auto& d : held) {
            // Only the last input of a slice can also be the last input of the feed.
            std::optional<int64_t> next;
            if (!d.calling_bar_complete || end < aux_security_bars_.size())
                next = d.next_input_ms;
            PineRequestCallerScope caller_scope(
                *this,
                d.input_caller != 0 ? d.input_caller : request_active_caller_,
                d.chart_caller != 0 ? d.chart_caller
                                    : request_active_chart_caller_);
            pine_feed_security_eval_state(state, d.bar,
                                          d.calling_bar_complete, next, close);
        }
    }
}

void source::PineStrategyHost::release_aux_security_chart_ranges() {
    clear_aux_security_chart_ranges();
}

#endif  // PINEFORGE_HAS_AUX_SECURITY_FEED_V1

} // namespace pineforge
