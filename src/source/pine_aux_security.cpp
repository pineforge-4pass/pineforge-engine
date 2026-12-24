#include <pineforge/source/pine_strategy_host.hpp>
/*
 * pine_aux_security.cpp — requests can use a feed separate from the chart.
 */

#include "../engine_internal.hpp"
#include "../native_execution_consumer.hpp"
#include "pine_host_reads.hpp"
#include <pineforge/run_failure.hpp>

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
    aux_security_bars_ = {bars, static_cast<std::size_t>(n), copy};
    aux_security_input_tf_ = input_tf;
    clear_aux_security_chart_ranges();
    clear_run_failure(*this);
    return true;
}

std::uint64_t source::PineStrategyHost::aux_security_digest() const {
    if (!aux_security_digest_)
        aux_security_digest_ = ::pineforge::detail::aux_digest(
            aux_security_bars_, aux_security_input_tf_,
            aux_security_chart_begin_, aux_security_chart_end_);
    return aux_security_digest_;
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
    aux_security_digest_ = 0;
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

    const CalendarPeriod chart_period = calendar_period_for(chart_tf);
    // A month has no fixed length, but it is made of whole days.
    const int64_t chart_seconds = chart_period == CalendarPeriod::MONTH
        ? kSecPerDay : request_clock_seconds(chart_tf);
    const int aux_seconds = request_clock_seconds(aux_security_input_tf_);
    if (chart_seconds <= 0 || aux_seconds <= 0
        || !finer_timeframe(aux_security_input_tf_, chart_tf)) {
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
        aux_security_digest_ = 0;
    };
    TimeframeAggregator chart_router(chart_tf, aux_security_input_tf_,
                                     syminfo_.timezone, syminfo_.session, native_calendar::as_written);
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
    // The last bar of a chart of several days or weeks goes on after the one it opens in.
    if (calendar_chart) last_chart_key = session_period_open_ms(
        aux_security_last_period_ms(chart_bars[n_chart - 1].timestamp),
        syminfo_.timezone, syminfo_.session, chart_period);
    std::size_t chart_index = 0;
    if (calendar_chart) {
        const int64_t first_chart_timestamp = chart_bars[0].timestamp;
        const CalendarPeriod aux_period = calendar_period_for(aux_security_input_tf_);
        // The stamp of a day, a week or a month can lie ahead of the session that it stands for, as midnight does on
        // a share. The row counts from that session, else a week would have the Monday behind it and lack its own.
        // A day of its own that the hours leave out, such as a Saturday, counts from its stamp.
        const auto counts_from = [&](int64_t stamp) {
            if (aux_period == CalendarPeriod::NONE) return stamp;
            const auto session = internal::TradingPeriod::row_instant(
                stamp, aux_period, syminfo_.timezone, syminfo_.session);
            const bool same_date = session - stamp < kSecPerDay * int64_t{1000};
            return same_date || aux_period != CalendarPeriod::DAY ? session : stamp;
        };
        // From when on such a row is of the chart bar behind this one. A date for its stamp can lie behind the opening,
        // too, where the day begins on the evening before.
        const auto next_from = [&](std::size_t bar) {
            if (bar + 1 >= chart_count) return std::numeric_limits<int64_t>::max();
            const int64_t stamp = chart_bars[bar + 1].timestamp;
            const auto &tz = syminfo_.timezone, &session = syminfo_.session;
            if (aux_period == CalendarPeriod::NONE || !internal::TradingPeriod::only_a_date(stamp, tz)) return stamp;
            return session_period_open_ms(internal::TradingPeriod::row_instant(stamp, CalendarPeriod::DAY, tz, session),
                                          tz, session, CalendarPeriod::DAY);
        };
        int64_t chart_until = next_from(0);
        internal::FeedCalendar clock;
        int64_t period_key = 0, until = std::numeric_limits<int64_t>::min();
        for (std::size_t aux_index = 0; aux_index < aux_security_bars_.size(); ++aux_index) {
            const int64_t aux_timestamp = aux_security_bars_[aux_index].timestamp;
            const int64_t counted_from = counts_from(aux_timestamp);
            // The bars go forward in time: ask again only where the answer can change.
            if (counted_from >= until) period_key = internal::period_open_until(
                counted_from, syminfo_.timezone, syminfo_.session, chart_period, clock, until);
            // History before the first chart open is fed independently.
            if (aux_timestamp < first_chart_timestamp || period_key < first_chart_key
                || period_key > last_chart_key) {
                continue;
            }
            while (chart_until <= counted_from) chart_until = next_from(++chart_index);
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

// An instant in the last day or week of the chart bar that opens at `open`.
int64_t source::PineStrategyHost::aux_security_last_period_ms(int64_t open) const {
    const auto first = session_covered_instant_ms(open, syminfo_.timezone, syminfo_.session);
    if (!chart_clock_.frame || chart_clock_.frame->count() == 1) return first;
    const auto close = chart_bar_close_ms(open);
    return is_na(close) ? first : std::max(first, close - 1);
}

std::optional<int64_t> source::PineStrategyHost::aux_security_calling_close_ms() const {
    // The engine's own bar can stand at its close already: a chart bar gathered
    // from smaller ones calculates there.
    return aux_security_close_ms(scheduler_.current_script_bar()->timestamp);
}

std::optional<int64_t> source::PineStrategyHost::aux_security_close_ms(int64_t open) const {
    if (script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay)
        return open + script_tf_seconds_ * int64_t{1000};
    const CalendarPeriod chart_period = calendar_period_for(script_tf_);
    if (chart_period != CalendarPeriod::NONE) {
        return session_period_last_traded_close_ms(aux_security_last_period_ms(open),
            syminfo_.timezone, syminfo_.session, chart_period);
    }
    const int chart_seconds = request_clock_seconds(script_tf_);
    if (chart_seconds <= 0) return std::nullopt;
    return open + static_cast<int64_t>(chart_seconds) * 1000;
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
            // The rows of two requested bars hold a whole one. The last one can still go on.
            if (pine.lower_tf_array_requested && pine.lower_tf_input_buffer.size()
                    >= 2 * static_cast<std::size_t>(pine.lower_tf_input_aggregation_ratio))
                pass_rows_before_chart(state, bars[i].timestamp);
        }
    }
    for (auto& state : security_eval_states_) {
        const auto& pine = pine_security_state(state.sec_id);
        if (pine.finer_feed_served != aux_security_finer_feeding_) continue;
        if (pine.lower_tf_array_requested) pass_rows_before_chart(state, first_chart_open);
        // With gaps on the first chart bar shows no bar that ended before it.
        else if (!pine.lookahead_on) begin_request_chart_bar(state, pine.chart_row_ms);
    }
}

#ifndef NDEBUG
thread_local std::uint64_t source::detail::request_rounds_for_test = 0;
#endif

// An expression runs only in a whole step. So up to the first bar that needs one, a request
// can take all of its bars before the next request takes its own.
std::size_t source::PineStrategyHost::feed_settled_inputs(
        const Bar* bars, std::size_t first, std::size_t last) {
#ifndef NDEBUG
    ++detail::request_rounds_for_test;
#endif
    using Rest = RequestInputs::Rest;
    std::size_t count = last - first;
    // A bar needs none if it opens before `until` and the one after it before `next_until`.
    auto until = std::numeric_limits<int64_t>::max(), next_until = until;
    for (std::size_t at = 0; at < security_eval_states_.size() && count; ++at) {
        const auto& request = request_inputs_[at];
        if (!request.served) continue;
        // Behind a bar that is held back the others are held back, too.
        if (!request.site->deferred_aux.empty()) return first;
        if (request.rest != Rest::ask) {
            until = std::min(until, request.settled_until());
            continue;
        }
        if (!request.stepped || request.site->lookahead_on) return first;
        next_until = std::min(next_until, request.settled_until());
        count = std::min(count, security_eval_states_[at].aggregator.room(request.periods.merges));
    }
    // The bars stand in order, so the last one mostly answers for all of them.
    const auto opened = [](const Bar* rows, std::size_t size, int64_t time) {
        if (!size || rows[size - 1].timestamp < time) return size;
        return static_cast<std::size_t>(std::lower_bound(rows, rows + size, time,
            [](const Bar& row, int64_t at) { return row.timestamp < at; }) - rows);
    };
    bars += first;
    count = opened(bars, opened(bars + 1, count, next_until), until);
    if (!count) return first;
    for (std::size_t at = 0; at < security_eval_states_.size(); ++at) {
        const auto& request = request_inputs_[at];
        if (!request.served) continue;
        auto& state = security_eval_states_[at];
        switch (request.rest) {
        case Rest::ask:
            state.feed_count += static_cast<int64_t>(count);
            state.current_bar = request.periods.merges.counted ? state.aggregator.count_bars(count)
                                                               : state.aggregator.merge(bars, count);
            state.current_sub_bar_count = state.aggregator.merged_bars();
            // A request with gaps is emptied for each of these bars, as if they came one by one.
            if (request.site->gaps_on)
                for (std::size_t i = 0; i < count; ++i) clear_gapped_request(state, *request.site);
            break;
        case Rest::count:
            state.feed_count += static_cast<int64_t>(count);
            state.current_sub_bar_count += static_cast<int>(count);
            break;
        case Rest::collect: {
            auto& rows = request.site->lower_tf_input_buffer;
            rows.insert(rows.end(), bars, bars + count);
            break;
        }
        case Rest::nothing:
            break;
        }
    }
    return first + count;
}

// The one bar covers the whole slice, so the next input lies in the next chart bar. A request that
// takes the chart's bars as they are has it already (feed_chart_bar_rows).
void source::PineStrategyHost::feed_chart_bar_without_rows(std::optional<std::int64_t> next_open) {
    const auto close = aux_security_calling_close_ms();
    for (auto& state : security_eval_states_) {
        const auto& pine = pine_security_state(state.sec_id);
        if (request_inputs(state).by_chart_bars || pine.no_loaded_bars || pine.uses_native_intrabar_feed()
            || pine.finer_feed_served || pine.lower_tf_array_requested) continue;
        if (!finer_timeframe(state.tf, script_tf_))
            pine_feed_security_eval_state(state, *scheduler_.current_script_bar(), true, next_open, close);
        else if (pine.gaps_on)
            clear_security(state.sec_id);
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
    const std::size_t missing = std::numeric_limits<std::size_t>::max();
    const bool empty_slice = begin == missing || end == missing;
    // The first chart bar also shows a period that began before it.
    const auto first_row_ms = empty_slice ? request_chart().rows[idx].timestamp
                                          : aux_security_bars_.timestamp(begin);
    for (auto& state : security_eval_states_) begin_request_chart_bar(state, first_row_ms);
    if (idx == 0) feed_aux_history(aux_security_bars_, calling_bar->timestamp);
    // When the next chart bar opens. After the last one the symbol's hours say it.
    const auto next_chart_open = [&]() -> std::optional<int64_t> {
        const auto chart = request_chart().rows;
        if (idx + 1 < chart.size()) return chart[idx + 1].timestamp;
        const auto open = pine_time_offset(calling_bar->timestamp, -1, "", "", "", 0, false);
        return is_na(open) ? std::nullopt : std::optional<int64_t>(open);
    };
    if (empty_slice) {
        feed_chart_bar_without_rows(next_chart_open());
        publish_lower_tf_arrays();
        return;
    }

    const auto close = aux_security_calling_close_ms();
    const int64_t first_ms = aux_security_bars_.timestamp(begin);
    const auto calendar = internal::TradingCalendarScope::mark(symbol_calendar_);
    const bool same_calendar = calendar.generation && calendar == slice_calendar_;
    slice_calendar_ = calendar;
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        release_held_request_rows(state);
        auto& request = request_inputs(state);
        // Many chart bars can begin in one bucket. A chart of days has one a day.
        if (!same_calendar || first_ms >= request.opening_until) {
            request.opening_until = first_ms;
            const bool within_a_day = script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay;
            request.opening = slice_opening(state, first_ms, within_a_day ? &request.opening_until : nullptr);
        }
        begin_request_slice(state, stamped_opening(state, request.opening, calling_bar->timestamp),
                            calling_bar->timestamp);
        request.site = &pine;
        // A site that the second feed serves takes that feed's bars only. One of whole
        // bars has had its own (publish_native_intrabar_requests), an array of the chart's
        // own timeframe takes the chart bar itself, and one without any bar takes none.
        request.served = !pine.finer_feed_served && !pine.no_loaded_bars
            && !pine.uses_native_intrabar_feed() && !pine.takes_chart_bar();
        request.stepped = false;
        request.rest = RequestInputs::Rest::ask;
    }

    // Keep the native chart slice intact across session and date boundaries.
    for (std::size_t i = begin; i < end; ++i) {
        // The last one can end a period together with the chart bar, so it goes by itself.
        i = feed_settled_inputs(aux_security_bars_.data(), i, end - 1);
        const Bar aux_bar = aux_security_bars_[i];  // a copy: a request can read other rows meanwhile
        const bool calling_bar_complete = (i + 1 == end);
        // The next input can belong to the next chart bar.
        std::optional<int64_t> next;
        if (i + 1 < aux_security_bars_.size()) next = aux_security_bars_.timestamp(i + 1);
        // A chart bar without finer bars gives its own candle, before any later finer bar.
        if (calling_bar_complete && idx + 1 < aux_security_chart_begin_.size()
            && aux_security_chart_begin_[idx + 1] == missing)
            if (const auto open = next_chart_open()) next = open;
        // Behind the last chart bar no input shows that a longer period is over. The hours tell it.
        const bool last = calling_bar_complete && !next && !historical_tail_enabled();
        for (std::size_t state_index = 0; state_index < security_eval_states_.size(); ++state_index) {
            auto& state = security_eval_states_[state_index];
            auto& request = request_inputs_[state_index];
            if (!request.served) continue;
            const auto after = last && longer_timeframe(state.tf, script_tf_) ? next_chart_open() : next;
            // The calendar stands for the whole chart bar. After the first step most bars ask it nothing.
            if (feed_settled_input(state, request, aux_bar, calling_bar_complete, after)) continue;
            feed_request_row(state, aux_bar, calling_bar_complete, after, close);
        }
    }

    publish_lower_tf_arrays();
}

void source::PineStrategyHost::release_aux_security_chart_ranges() {
    clear_aux_security_chart_ranges();
}

#endif  // PINEFORGE_HAS_AUX_SECURITY_FEED_V1

} // namespace pineforge
