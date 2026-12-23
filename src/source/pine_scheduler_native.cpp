#include <pineforge/source/pine_scheduler.hpp>

#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "pine_host_reads.hpp"
#include "multi_day_periods.hpp"
#include "order_link_run.hpp"
#include "../engine_internal.hpp"
#include "../native_feed_period.hpp"
#include "../native_selected_epoch.hpp"
#include "../runtime_ambient.hpp"
#include <pineforge/run_failure.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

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
    next.bar_magnifier = args.bar_magnifier;
    next.is_stream = args.is_stream;
    next.simple_run = args.simple_run;
    retained_ = std::move(next);
    retained_n_ = retained_.bars.size();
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
    history_bodies_ = 0;
    history_point_ordinal_ = 0;
    language_.is_first_tick_ = true; language_.is_last_tick_ = true;
    language_.history_slot_is_new_ = true; language_.coof_checkpoint_contains_current_bar_ = false;
    language_.coof_checkpoint_src_open_.clear(); language_.coof_checkpoint_src_high_.clear();
    language_.coof_checkpoint_src_low_.clear(); language_.coof_checkpoint_src_close_.clear();
    language_.coof_checkpoint_src_volume_.clear(); language_.coof_checkpoint_src_hl2_.clear();
    language_.coof_checkpoint_src_hlc3_.clear(); language_.coof_checkpoint_src_ohlc4_.clear();
    language_.coof_checkpoint_src_hlcc4_.clear();
    current_script_open_ms_ = 0;
    current_script_bar_ = {}; current_script_bar_valid_ = false;
    chart_first_bar_ = chart_prefix_bars_ = 0;
    source_bar_count_ = 0; expected_source_bars_ = 0;
    coof_callback_script_open_ = std::numeric_limits<std::int64_t>::min();
    last_published_script_open_ms_ = std::numeric_limits<std::int64_t>::min();
    prior_input_script_open_ms_ = std::numeric_limits<std::int64_t>::min();
    awaiting_legacy_script_open_ms_ = std::numeric_limits<std::int64_t>::min();
    last_stream_input_open_ms_ = std::numeric_limits<std::int64_t>::min();
    input_script_cursor.reset();
    input_script_size_ = 0;
    uses_aux_security_feed_ = false;
    input_is_observed_ticks_ = false;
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
// Snapshot the live reader's pair before the walk consumes either order.
// Rule 1: the machine supplies the working ticks, the driver the first leg.
int dual_entry_path(order_machine::Machine& machine, double tick, const NativeExecutionConsumer::Unmoved& driver,
                    const Bar& chart, const Bar* pieces, std::size_t count) {
    using order_machine::Order;
    using order_machine::Price;
    using order_machine::Side;
    // A bar that stays between the nearest levels of the book reaches neither
    // stop, however many orders wait.
    double low = std::min(chart.open, chart.close), high = std::max(chart.open, chart.close);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& piece = pieces[i];
        const auto range = std::minmax({piece.open, piece.high, piece.low, piece.close});
        low = std::min(low, range.first);
        high = std::max(high, range.second);
    }
    if (machine.quiet(low, high)) return 0;
    const auto& orders = machine.orders();
    const auto stop = [&](Side side) -> const Price* {
        const auto matches = [side](const Order& order) {
            return order.side == side && order.price.kind == Price::Stop
                && order.close.enters();
        };
        const auto found = std::find_if(orders.begin(), orders.end(), matches);
        return found != orders.end() && std::none_of(found + 1, orders.end(), matches)
            ? &found->price : nullptr;
    };
    const auto* buy = stop(Side::Buy);
    const auto* sell = stop(Side::Sell);
    if (!buy || !sell) return 0;

    // Only the first reach of each side matters, even when the first fill
    // withdraws its peer. A separate chart open precedes the smaller bars.
    std::size_t point = 0, up = 0, down = 0;
    const auto visit = [&](double print) {
        const double price = machine.mark(print);
        ++point;
        if (!up && buy->reached(Side::Buy, price, tick)) up = point;
        if (!down && sell->reached(Side::Sell, price, tick)) down = point;
    };
    visit(chart.open);
    for (std::size_t i = 0; i < count && !(up && down); ++i) {
        const auto& piece = pieces[i];
        double path[4];
        internal::fill_bar_path_points_ordered(piece, driver.path_high_first(piece), path);
        for (double print : path) visit(print);
    }
    visit(chart.close);
    if (!up || !down) return 0;
    return up <= down ? 1 : 2; // At the same point buys go first (rule 13).
}

// How many of its rows a run takes: those of the chart bars that open, by the
// time that they show, no later than `end_ms`. The last of them is whole, so
// its rows count also where they come after that time. `periods` are the bars of
// a chart of several days; `joined` says that a chart bar can hold several rows.
std::size_t rows_until(const PineStrategyHost& host, PineScheduler::InputView rows, std::int64_t end_ms,
                       TimeframeAggregator::PeriodSource* periods, bool joined) {
    if (end_ms == std::numeric_limits<std::int64_t>::max()) return rows.size();
    const auto& consumer = detail::run_consumer(host);
    NativeExecutionConsumer::DayLabels labels;
    if (joined && !periods)
        labels = consumer.run_day_labels(host, rows.data(), static_cast<int>(rows.size()));
    const auto behind = std::partition_point(rows.begin(), rows.end(), [&](const Bar& row) {
        std::int64_t open = row.timestamp;
        if (periods) {
            std::int64_t next = 0;
            if (!periods->period_bounds(row.timestamp, open, next)) open = row.timestamp;
        } else if (joined) {
            const auto input = consumer.input_calendar_interval(row.timestamp);
            const auto bar = input ? consumer.script_calendar_interval(input->open_ms) : std::nullopt;
            if (bar) open = NativeExecutionConsumer::chart_label(labels, bar->open_ms);
        }
        return open <= end_ms;
    });
    return static_cast<std::size_t>(behind - rows.begin());
}

// Whether one of these days holds prices of two days of the usual hours: the trading on a
// holiday can count for the next day. `day` tells when the i-th one opens and is over.
template <class Day>
bool joins_days(const PineStrategyHost& host, PineScheduler::InputView rows, std::size_t days, Day day) {
    const auto& run = detail::run_consumer(host);
    const auto from = [&](std::int64_t at) {
        return std::lower_bound(rows.begin(), rows.end(), at,
            [](const Bar& row, std::int64_t time) { return row.timestamp < time; });
    };
    for (std::size_t i = 0; i < days; ++i) {
        const SessionPeriod held = day(i);
        const Bar* const first = from(held.open);
        const Bar* const behind = from(held.close);
        if (first == behind) continue;
        const auto opens = run.script_calendar_interval(first->timestamp);
        const auto ends = run.script_calendar_interval((behind - 1)->timestamp);
        if (opens && ends && opens->open_ms != ends->open_ms) return true;
    }
    return false;
}

// Count source callbacks over the supplied batch: every period that opens
// before the start, also the one that the start cuts, and those of the window.
// The reporting end does not bound the source tail.
int selected_executed_source_bars(const PineStrategyHost& host, const NativeRunSpec* spec,
                                  const pf_selected_window_config_v1& window,
                                  PineScheduler::InputView retained) {
    if (spec == nullptr)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "selected run begin without a running spec for its source tail count");
    // Without a timeframe each row is a chart bar of its own, and none is cut.
    if (spec->timeframe_undetected) return static_cast<int>(retained.size());
    const SelectedRetainedRequest request{
        window.start_ms, window.end_ms, spec->input_tf, spec->script_tf,
        host.chart_timezone(), spec->timezone, spec->session,
        spec->slot_label_policy == NativeSlotLabelPolicy::FeedTolerant,
        spec->restart_periods_each_year,
    };
    const auto counted = count_selected_batch(retained.data(), retained.size(), request,
                                              detail::run_consumer(host).listed_symbol());
    if (counted.status == SelectedPlanStatus::CalendarUnsupported)
        throw coded<std::invalid_argument>(RunFailureCode::window_calendar_unsupported,
            {{"timezone", request.engine_timezone},
             continuous_symbol_session(request.session)
                 ? RunFailureArg{"session", nullptr} : RunFailureArg{"session", request.session}},
            "selected window calendar is unsupported");
    if (counted.status != SelectedPlanStatus::Ok
        || counted.script_bars > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "selected run source tail count refused or out of range after admission");
    return static_cast<int>(counted.script_bars);
}
}  // namespace

std::shared_ptr<TimeframeAggregator::PeriodSource> PineScheduler::count_chart_dates(
        PineStrategyHost& host, std::int64_t& first_ms) const {
    const auto state = host.native_state();
    const auto chart_tf = state.spec
        ? native_calendar::parse_timeframe(state.spec->script_tf) : std::nullopt;
    const auto needs_trading_dates = [&] {
        if (!chart_tf || chart_tf->unit() != native_calendar::TimeframeUnit::Day) return false;
        if (chart_tf->count() > 1) return true;
        // A trade on a listed holiday opens the following trading day early.
        // Its two sessions belong to one bar even on a chart of single days.
        // At the begin of a live run nobody knows whether one will trade.
        if (retained_.is_stream) return false;
        const auto* openings = host.early_openings();
        if (openings && !openings->holidays.empty()) return true;
        // A list of all trading days names the two sessions as one day.
        const auto& listed = host.symbol_calendar();
        if (joins_days(host, retained_.bars, listed.size(), [&](std::size_t i) {
                return SessionPeriod{listed[i].first, listed[i].second}; })) return true;
        // Beside an auxiliary feed the chart's own bars cut the requests. They cut the
        // input in the same places. The last one doesn't tell where it ends.
        const auto& own_chart = host.chart_bars_;
        return host.cuts_requests_by_chart_bars() && !own_chart.empty()
            && joins_days(host, retained_.bars, own_chart.size() - 1, [&](std::size_t i) {
                   return SessionPeriod{own_chart.timestamp(i), own_chart.timestamp(i + 1)};
               });
    };
    // The plan of history ticks (visit_history_tick_window) still goes by all days, so a live
    // run that begins with them keeps those.
    if (!detail::run_consumer(host).joins_input() || retained_.bars.empty()
        || (retained_.is_stream && host.config_.calc_on_every_history_tick) || !needs_trading_dates())
        return nullptr;
    MultiDayFeeds feeds;
    feeds.days = chart_tf->count();
    feeds.single_dates = feeds.days == 1;
    feeds.chart = retained_.bars.data();
    feeds.n_chart = static_cast<int>(retained_.bars.size());
    feeds.daily_chart = internal::native_feed_period(state.spec->input_tf) == internal::daily_feed_period;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (host.aux_security_feed_enabled()) {
        feeds.aux = host.aux_security_bars_;
        feeds.n_aux = host.aux_security_bars_.size();
    }
#endif
    feeds.tz = host.syminfo_.timezone;
    feeds.session = host.syminfo_.session;
    feeds.exchange_calendar = !host.hours_end_requests();
    auto dates = host.counted_date_source(feeds, state.spec->script_tf);
    if (!dates)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "N-day chart partition could not be prepared");
    // A bar that opened before the first row isn't one of the chart's. A live run that
    // begins inside it goes on with it.
    std::int64_t open = 0;
    std::int64_t next = 0;
    if (retained_.is_stream && dates->period_bounds(first_ms, open, next)
        && retained_.bars.back().timestamp < next) first_ms = open;
    detail::run_consumer(host).set_script_period_source(
        dates, retained_.bars.data(), retained_.bars.size(), first_ms);
    return dates;
}

void PineScheduler::count_history_again(PineStrategyHost& host) {
    if (!consumed_script_cursor_) return;  // each input is a chart bar
    const auto state = host.native_state();
    std::int64_t first_ms = retained_.bars.front().timestamp;
    const auto dates = count_chart_dates(host, first_ms);
    const ScriptBucketCursor::After after{&PineScheduler::retained_open_after, this};
    for (auto* cursor : {&input_script_cursor, &consumed_script_cursor_})
        *cursor = std::make_unique<ScriptBucketCursor>(*state.spec, dates, first_ms, std::nullopt, after);
    // It has to stand behind the last bar that has been counted.
    for (std::size_t i = 0; i < consumed_completes_folded_; ++i)
        consumed_script_cursor_->next(retained_.bars[i]);
}

void PineScheduler::run_begin(PineStrategyHost& host) {
    reset_language();
    const double origin = host.get_syminfo_metadata("series_origin_ms");
    chart_origin_ms_ = origin > 0.0 && origin < 0x1p63 ? std::llround(origin) : 0;
    history_mode_ = host.config_.calc_on_every_history_tick;
    const bool static_eligible = !history_mode_ && !retained_.is_stream && !retained_.bar_magnifier
        && retained_.input_tf.empty() && retained_.script_tf.empty();
    const auto state = host.native_state();
    host.scheduler_name_timeframes();
    // Use the pairing that drives the chart. A day can hold several bars in
    // minutes even when the ratio of their nominal lengths is one.
    const bool needs_aggregation = detail::run_consumer(host).joins_input();
    const auto chart_tf = state.spec
        ? native_calendar::parse_timeframe(state.spec->script_tf) : std::nullopt;
    // A bar handed in is a chart bar, also when its first price comes later.
    const auto& own_chart = host.chart_bars_;
    std::int64_t first_ms = retained_.bars.empty() ? 0 : retained_.bars.front().timestamp;
    if (!own_chart.empty()) first_ms = std::min(first_ms, own_chart.timestamp(0));
    const auto chart_periods = count_chart_dates(host, first_ms);
    pf_selected_window_config_v1 selected_window{};
    const bool selected = !retained_.is_stream && state.phase == NativeRunPhase::Batch
        && NativeExecutionConsumer::selected_window_admitted(host, &selected_window);
    const bool selected_batch = selected && !chart_periods;
    // Rows behind the run's last chart bar only show that this bar is over.
    auto last_open = detail::last_chart_open(host.get_syminfo_metadata("series_end_ms"),
                                             retained_.is_stream || selected);
    // A script that runs on the last bars alone has none that opens at the end itself.
    if (last_open != std::numeric_limits<std::int64_t>::max() && host.last_chart_bars() > 0) --last_open;
    const auto taken = rows_until(host, retained_.bars, last_open, chart_periods.get(), needs_aggregation);
    const bool goes_on = taken < retained_.bars.size();
    if (goes_on) {
        detail::run_consumer(host).end_batch_after(taken);
        retained_.bars = InputView(retained_.bars.data(), taken);
        retained_n_ = taken;
    }
    // A chart bar calculates when it is over, the last one too, on every
    // timeframe. Streams and the live runner's tail/suppression protocol
    // keep their pending bars.
    const bool batch = needs_aggregation && state.spec && state.phase == NativeRunPhase::Batch
        && !retained_.is_stream && !retained_.bars.empty();
    const bool whole_batch = batch && !host.realtime_tail() && !host.probe_suppress_tail_logic();
    const bool calendar_chart = whole_batch && !chart_periods && !selected
        && chart_tf && chart_tf->is_calendar();
    const auto last_input = batch ? retained_.bars.back().timestamp : 0;
    const bool open_tail = batch && detail::run_consumer(host).script_tail_open(last_input);
    // Its usual hours can go on behind the last input. The bar is over all the
    // same if a later row was handed in, or the bar itself or a later one, or if
    // the market's own days end it there.
    bool own_tail = false;
    if (whole_batch && open_tail) {
        auto& consumer = detail::run_consumer(host);
        const auto input = consumer.input_calendar_interval(last_input);
        const auto bar = input ? consumer.script_calendar_interval(input->open_ms) : std::nullopt;
        if (bar) {
            const auto trading_days = host.scoped_trading_days();
            own_tail = (goes_on
                        || own_chart.lower_bound_time(consumer.chart_open_for(bar->open_ms)) < own_chart.size()
                        || native_calendar::ends_by_listed_days(
                            host.symbol_calendar(), host.syminfo_.timezone, host.syminfo_.session,
                            state.spec->script_tf, *bar, *input))
                && consumer.include_batch_script_tail(last_input);
        }
        // A bar that does not calculate has no row among the history's calculations.
        auto& history = host.adapter_.history_coverage_;
        if (!own_tail && !history.empty()) history.pop_back();
    }
    std::optional<std::int64_t> last_ms;
    if (!retained_.is_stream && !retained_.bars.empty()) last_ms = retained_.bars.back().timestamp;
    host.diag_script_tf_ratio_ = needs_aggregation ? tf_ratio(state.spec->input_tf, state.spec->script_tf) : 1;
    host.diag_needs_aggregation_ = needs_aggregation;
    input_script_size_ = retained_.bars.size();
    expected_source_bars_ = static_cast<int>(input_script_size_);
    // Input delivery and consumed-prefix hashing retain their own completion
    // walks. Equal literals use native passthrough flags (complete=1,
    // boundary=0). Calendar chart population is counted separately below:
    // its final natural close need not appear in the request preview.
    if (needs_aggregation) {
        const ScriptBucketCursor::After after{&PineScheduler::retained_open_after, this};
        ScriptBucketCursor counting(*state.spec, chart_periods, first_ms, last_ms, after);
        expected_source_bars_ = 0;
        std::int64_t previous_open = std::numeric_limits<std::int64_t>::min();
        for (std::size_t i = 0; i < input_script_size_; ++i) {
            if (chart_periods && batch) {
                std::int64_t open = 0;
                std::int64_t next = 0;
                if (!chart_periods->period_bounds(retained_.bars[i].timestamp, open, next))
                    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                                  "N-day chart input has no period");
                if (ScriptBucketCursor::includes_open(chart_periods, first_ms, open)
                    && open != previous_open) ++expected_source_bars_;
                previous_open = open;
            } else if (!calendar_chart) {
                expected_source_bars_ += counting.next(retained_.bars[i]).complete != 0U ? 1 : 0;
            }
        }
        // The walk counts a generated bar with its first input. A bar that
        // holds only the print at the close has no end there, but it runs.
        if (chart_periods && open_tail) --expected_source_bars_;
        if (batch && !open_tail && counting.pending()) ++expected_source_bars_;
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
    // Other selected batches execute the script bars of the consumer's
    // own bucket walk, which the aggregator's per-input hint above does not
    // model: the last pending pre-T group is completed at the accepted T and an
    // unsealed window tail is never executed. The tail expectations
    // (terminal_source_bar, the probe tail) read the executed count. An OFF run
    // and a stream never reach this and keep the hint; completion cursors are
    // unchanged either way.
    // A generated chart partition was counted by its own periods above.
    if (selected_batch && !calendar_chart)
        expected_source_bars_ =
            selected_executed_source_bars(host, state.spec, selected_window, retained_.bars);
    // A calendar chart's count has the bars handed in without an input already.
    if (!calendar_chart)
        expected_source_bars_ += static_cast<int>(detail::run_consumer(host).chart_only_bars())
            + (own_tail ? 1 : 0);
    if (const int last = host.last_chart_bars(); last > 0)
        chart_first_bar_ = std::max(0, expected_source_bars_ - last);
    // History adds calculations within these bars, never bars of its own.
    host.stream_warmup_mode_ = retained_.is_stream;
    // Static indicators use the chart suffix, while request setup uses all inputs.
    InputView chart_input = retained_.bars;
    if (!needs_aggregation && !chart_input.empty()
        && before_chart_origin(chart_input.front().timestamp)) {
        const auto first = std::lower_bound(chart_input.begin(), chart_input.end(),
            chart_origin_ms_, [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
        chart_input = InputView(first, static_cast<std::size_t>(chart_input.end() - first));
    }
    // On the last bars alone the indicators start there, bar by bar.
    host.scheduler_prepare_script_run(chart_input, static_eligible && chart_first_bar_ == 0,
                                      expected_source_bars_, !needs_aggregation);
    // The plain run infers its timeframe like one with empty texts. One bar or none tells no
    // timeframe: then it goes on without the script's requests.
    if (retained_.simple_run && (!state.spec || state.spec->timeframe_undetected))
        host.security_eval_states_.clear();
    else
        host.scheduler_configure_security_evaluators();
    uses_aux_security_feed_ = host.scheduler_uses_aux_security_feed();
    host.scheduler_prepare_security_sequence(retained_.bars);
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
    // The auxiliary slice is fed per chart bar (scheduler_feed_chart_security);
    // sites the kernel steps (declare_security_sites_to_kernel) are fed by
    // its own pump, right after this callback returns.
    if (uses_aux_security_feed_ || host.security_sites_kernel_routed()) {
        prior_input_script_open_ms_ = context.script_interval.open_ms;
        return;
    }
    // Behind the script's last bar come only the inputs of an unfinished one. No bar of the
    // script reads a request there, and what the requests had read ahead is gone.
    if (!retained_.is_stream && at_or_after_source_end()) return;
    std::optional<std::int64_t> next_input_ms;
    if (context.input_index >= 0
        && context.input_index + 1 < static_cast<int>(retained_.bars.size())) {
        next_input_ms = retained_.bars[static_cast<std::size_t>(context.input_index + 1)].timestamp;
    } else if (retained_.is_stream) next_input_ms = host.due_after(bar.timestamp);
    // The retained chart can close at session end before the nominal grid
    // end. A cursor boundary completes the predecessor, not this input's bar.
    const bool calling_bar_complete = context.completes_script_interval
        || (retained_input && input_script_cursor && flags.complete != 0U && flags.boundary == 0U);
    // A clipped close can already have published its last child while
    // the chart callback still waits for the next open to seal the bar.
    // Behind the retained inputs only the run knows that a chart bar waits.
    const bool boundary = prior_input_script_open_ms_ != std::numeric_limits<std::int64_t>::min()
        && prior_input_script_open_ms_ != context.script_interval.open_ms
        && (retained_input
            ? (flags.boundary != 0U || awaiting_legacy_script_open_ms_ == prior_input_script_open_ms_)
                && (!current_script_bar_valid_ || current_script_bar_.timestamp < prior_input_script_open_ms_)
            : detail::run_consumer(host).script_waits(context.script_interval.open_ms));
    if (host.scheduler_feed_security_input(
            bar, context.script_interval.open_ms,
            prior_input_script_open_ms_ != context.script_interval.open_ms,
            next_input_ms, calling_bar_complete, boundary)) {
        deferred_boundary_input_.bar = bar;
        deferred_boundary_input_.next_input_ms = next_input_ms.value_or(0);
        deferred_boundary_input_.prior_script_open_ms = prior_input_script_open_ms_;
        deferred_boundary_input_.calling_bar_complete = calling_bar_complete;
        deferred_boundary_input_.active = true;
        capture_deferred_callers(
            deferred_boundary_input_, prior_input_script_open_ms_);
    }
    if (boundary || calling_bar_complete) {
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
    // The run takes this trade into its row only after this call.
    Bar so_far = bar;
    if (const auto* before = detail::run_consumer(host).forming_input();
        before && before->timestamp == interval.open_ms) {
        so_far = *before;
        so_far.high = std::max(so_far.high, bar.high);
        so_far.low = std::min(so_far.low, bar.low);
        so_far.close = bar.close;
        so_far.volume += bar.volume;
    }
    so_far.timestamp = interval.open_ms;
    struct FormingRow {
        const Bar*& held;
        ~FormingRow() { held = nullptr; }
    } forming{row_so_far};
    row_so_far = &so_far;
    if (last_stream_input_open_ms_ == interval.open_ms) {
        for (auto& state : host.security_eval_states_) {
            auto& pine = host.pine_security_state(state.sec_id);
            if (!pine.deferred_aux.empty()) {
                // This slot's row waits, and its later prints with it.
                Bar& row = pine.deferred_aux.back().bar;
                row.high = std::max(row.high, bar.high);
                row.low = std::min(row.low, bar.low);
                row.close = bar.close;
                row.volume += bar.volume;
                continue;
            }
            // The running requested bar that took this slot's first print takes the later ones.
            const auto shown = pine.last_request_delivery;
            if (shown.publication || shown.caller != host.request_active_caller()) continue;
            internal::AmbientEmaSeedingScope warmup(detail::run_consumer(host).pump_ambient(), true);
            host.dispatch_partial_request(state, state.aggregator.revise_current(bar), shown.actual_complete);
        }
        return;
    }
    host.scheduler_release_held_requests(false);  // the slot before is over
    last_stream_input_open_ms_ = interval.open_ms;
    const auto& script = context.decision.script_interval;
    const bool complete = interval.next_period_open_ms >= script.next_period_open_ms;
    (void)host.scheduler_feed_security_input(
        bar, script.open_ms, prior_input_script_open_ms_ != script.open_ms,
        host.due_after(interval.open_ms).value_or(interval.next_input_open_ms), complete, false);
    prior_input_script_open_ms_ = script.open_ms;
}

void PineScheduler::bar_open(const Bar& value, const NativeDecisionContext& context,
                             PineStrategyHost& host) {
    const bool evaluate_chart = evaluates_chart_at(context.script_bar_open_ms);
    if (history_mode_ && evaluate_chart
        && (!history_checkpoint_valid_ || current_script_open_ms_ != context.script_bar_open_ms)) {
        snapshot_coof_script_state(host);
        history_checkpoint_valid_ = true;
        history_bodies_ = 0;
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

bool PineScheduler::works_at_opening(const PineStrategyHost& host) const noexcept {
    return retained_.is_stream || retained_.bar_magnifier || history_mode_ || host.scheduler_coof_enabled()
        || !host.foreign_security_sites_.empty();
}

bool PineScheduler::gathers_inputs(const PineStrategyHost& host) const noexcept {
    return retained_.is_stream || retained_.bar_magnifier || !retained_input_is_chart()
        || host.native_aggregates_input_bars() || uses_aux_security_feed_
        || host.runtime_contexts().history_enabled();
}

bool PineScheduler::next_input_has_work(const PineStrategyHost& host) const noexcept {
    // An input behind the last bar takes the run's digest anew.
    return terminal_source_bar() || !host.security_eval_states_.empty()
        || !host.pine_security_states_.empty() || !host.foreign_security_sites_.empty();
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
    auto& coverage = host.adapter_.history_coverage_.open(static_cast<std::size_t>(source_bar_count_));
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
    auto& coverage = host.adapter_.history_coverage_.open(static_cast<std::size_t>(source_bar_count_));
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
    if (retained_.is_stream) {
        if (auto* openings = host.early_openings())
            internal::TradingCalendarScope::note_early_opening(bar.timestamp, host.syminfo_, *openings);
    }
    const auto trading_days = host.scoped_trading_days();
    const auto reads = detail::quiet_reads(host);
    auto* ambient = reads.pump_ambient();
    internal::AmbientDayPartitionScope partition(
        ambient, host.chart_day_partition_.empty() ? nullptr : &host.chart_day_partition_);
    const bool capturing = host.selected_begin_evaluation(bar.timestamp);
    const detail::IntentCaptureScope capture_scope(host, capturing);
    // T records must keep their place among E, X and H records. The sink
    // cursor can lead the retired prefix; only the folds and storage move
    // in batches. Four rows are two minimum mutable tails (last + prior).
    constexpr std::size_t seal_batch = 4;
    if (reads.streams_closed_rows(host)
        && (is_last_tick() || !(host.config_.calc_on_every_history_tick || host.stream_is_realtime()))
        && detail::run_consumer(host).begin_closed_row_seal(bar.timestamp, host.trades_.size())) {
        auto& consumer = detail::run_consumer(host);
        const auto next = consumer.closed_rows_sealable(host.trades_, bar.timestamp);
        const auto pending = next - host.trades_.base();
        if (pending >= seal_batch) {
            consumer.seal_closed_rows(host, next);
        } else if (pending) {
            consumer.publish_closed_rows(host, next);
        }
    }
    internal::AmbientEmaSeedingScope ema_scope(ambient, true);
    internal::AmbientBarContextScope bar_scope(ambient, host.pine_bar_index(), bar_index_offset(), previous_chart_close());
    {
        NativeExecutionConsumer::CalculationBody body(host);
        host.on_source_bar(bar);
    }
    host.adapter_.follow_configuration(host.config_);
    // A calculation can bring work to the openings from the next bar on.
    if (!reads.hears_opening() && works_at_opening(host))
        detail::run_consumer(host).declare_bar_open_hook(true);
    if (capturing) host.selected_finish_evaluation();
}

void PineScheduler::trade(double price, const NativeDecisionContext& context,
                          PineStrategyHost& host) {
    auto& link = host.link_;
    const auto& feed = detail::run_consumer(host);
    // A trade behind the end of its chart bar is in no bar, and no order of the script sees it.
    if (!feed.partial_bar()) return;
    const bool trade_is_state = !feed.running_calculations() && !feed.has_stream_marks();
    if (link.started()) {
        // Between two states of the chart neither the orders nor the account sees a price.
        if (trade_is_state)
            play_chart_bar(*feed.partial_bar(), context, false, host, NativeCalculationReason::Tick);
        return;
    }
    // On a passthrough feed the tick's script label is the trade time.
    // The seal uses the input open. A coarser chart has its own open.
    const auto input = context.input_interval.open_ms;
    const auto open = host.native_aggregates_input_bars() ? context.script_bar_open_ms : input;
    const double previous = link.run_->so_far.close;
    link.start(price, {chart_time(open, host), context.coordinate.interval_index, host.limits_day(context)});
    link.open(price);
    link.run_->walk.leave_opening(price);
    if (trade_is_state) {
        // The opening already settled this state and supplied its account look.
        link.run_->source_time_ms = context.coordinate.source_price_time_ms;
        return link.run_->walk.rest();
    }
    // The preceding price survives the open. Neither bound belongs to
    // the new chart slot until its first state.
    constexpr double infinity = std::numeric_limits<double>::infinity();
    link.run_->so_far = {price, -infinity, infinity, previous};
}

OrderLink::ChartBar PineScheduler::chart_path(const Bar& bar, const NativeDecisionContext& context,
                                              const PineStrategyHost& host) const {
    return {bar.open, bar.high, bar.low, bar.close, bar.timestamp, context.coordinate.interval_index,
            host.limits_day(context)};
}

void PineScheduler::play_chart_bar(const Bar& bar, const NativeDecisionContext& context,
                                   bool suppress_close, PineStrategyHost& host,
                                   NativeCalculationReason reason) {
    if (reason == NativeCalculationReason::Tick && !detail::run_consumer(host).running_calculations()) {
        auto& run = *host.link_.run_;
        run.source_time_ms = context.coordinate.effective_time_ms;
        host.link_.live_prices(bar, OrderLink::LivePoint::State);
        run.walk.rest();
        return;
    }
    const bool evaluate_chart = evaluates_chart_at(context.script_bar_open_ms);
    // A row of a later chart bar waits where this one's own last row never came.
    const bool last_row_came = awaiting_legacy_script_open_ms_ == context.script_bar_open_ms
        && !deferred_boundary_input_.active;
    const auto publish_requests = [&] {
        host.scheduler_feed_chart_security(host.request_chart_index(context), evaluate_chart, !last_row_came);
    };
    const auto next_source_index = [&] {
        // The count includes bars before the script starts. The high bit of
        // either unsigned sum signals overflow; the initial index -1 becomes 0.
        const unsigned next_index = static_cast<unsigned>(host.source_bar_index_) + 1u;
        const unsigned next_count = static_cast<unsigned>(source_bar_count_) + 1u;
        if ((next_index | next_count) > static_cast<unsigned>(std::numeric_limits<int>::max()))
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                              "source bar index exhausted");
        return static_cast<int>(next_index);
    };
    // The chart's own bar has its prices, also before the script starts. Most runs were given none.
    std::optional<Bar> supplied;
    if (!host.chart_bars_.empty()) supplied = host.own_chart_bar(context.script_bar_open_ms);
    if (supplied) current_script_bar_ = *supplied;
    if (!evaluate_chart) {
        (void)next_source_index();
        // Before the chart origin only the stream has a walk to finish.
        if (host.link_.started())
            host.link_.close_bar(bar.close, [](const OrderLink::Piece&, bool) {});
        publish_requests();
        host.scheduler_finish_native_fixed_security(bar);
        ++chart_prefix_bars_;
        // A caller's horizon leaves out the bars before the chart origin already.
        if (!host.realtime_tail() || host.realtime_tail_horizon_bars_ <= 0
            || !before_chart_origin(context.script_bar_open_ms))
            host.source_last_bar_index_ = --host.last_bar_index_;
        host.scheduler_mark_report_point(bar.timestamp);
        return;
    }
    // The completed chart supplies the boundary prints and fill replies.
    const Bar chart = current_script_bar_;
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
            adapter.coof_recalc_active_ = true;
        }
        ~FillCalculation() { adapter.coof_recalc_active_ = false; }
    };

    const bool coof = host.scheduler_coof_enabled();
    const bool realtime = host.stream_is_realtime();
    bool first = !realtime || coof_callback_script_open_ != chart.timestamp;
    // The walk can publish a settled fill before its first calculation.
    // All notifications and calculations in this walk belong to one bar.
    // All reads of the bar share one chart index.
    if (first) {
        host.source_bar_index_ = next_source_index();
        auto& machine = host.link_.run_->machine;
        int path = 0;
        if (machine.orders().size() >= 2 && machine.lots().empty() && !coof && !host.link_.started()) {
            const Bar* pieces = host.link_.first_source_bar(context, &chart);
            const auto count = pieces == &chart ? 1U : static_cast<std::size_t>(context.sub_index) + 1;
            path = dual_entry_path(machine, host.link_.run_->market.tick, detail::quiet_reads(host), chart,
                                   pieces, count);
        }
        host.adapter_.last_bar_dual_entry_path_ = path;
    }
    const auto calculate = [&](const OrderLink::Piece& so_far, bool closing) {
        // A fill calculation still sees the complete chart bar. History
        // ticks see only the prices that the walk has reached, and the
        // closing one sees the chart bar's own.
        Bar working = chart;
        if (history_mode_) {
            working = {so_far.open, so_far.high, so_far.low, so_far.close, chart.volume, chart.timestamp};
            // One native callback holds the whole walk. Its ordinal
            // cannot tell the script's calculations apart.
            history_point_ordinal_ = host.source_callback_count_ + 1;
            begin_history_calculation(working, first, closing, host);
        } else {
            if (realtime) {
                // Each calculation of a running bar starts from the script as the bar before
                // left it. One before the close puts back what it has written. Requested values
                // that trades bring in between stay, and so do a varip and the orders sent.
                if (!closing) snapshot_coof_script_state(host);
                language_.is_first_tick_ = first;
                language_.is_last_tick_ = closing;
                language_.history_slot_is_new_ = true;
                if (!closing) coof_callback_script_open_ = chart.timestamp;
            }
            if (coof) {
                restore_coof_script_state(host);
                language_.is_first_tick_ = true;
                language_.is_last_tick_ = true;
                language_.history_slot_is_new_ = !language_.coof_checkpoint_contains_current_bar_;
            }
            publish_series(working, host);
            if (realtime ? closing : first)
                host.scheduler_finish_native_fixed_security(working);
            if (first) host.scheduler_update_session_state();
        }
        host.current_bar_ = working;
        host.bar_index_ = host.source_bar_index_;
        // A stream's retained input ends at the warmup, not at the chart's last bar.
        host.barstate_islast_ = host.stream_is_realtime()
            || (!retains_stream() && host.source_bar_index_ == host.source_last_bar_index_);
        if (suppress_close && closing) {
            host.barstate_islast_ = false;
            host.selected_clear_suppressed_evaluation(chart.timestamp);
        } else {
            // The last stretch belongs to the ordinary closing calculation.
            std::optional<FillCalculation> reply;
            if (coof && !closing)
                reply.emplace(host, host.link_.calculation_phase(), so_far.close);
            publish_calculation(working, host);
            if (closing || !realtime) last_published_script_open_ms_ = chart.timestamp;
            if (history_mode_) finish_history_calculation(working, closing, host);
            if (realtime && closing)
                coof_callback_script_open_ = std::numeric_limits<std::int64_t>::min();
        }
        first = false;
        if ((coof || realtime) && !closing) restore_coof_script_state(host);
    };
    // A calculation reads the chart as it stands. The link owns the
    // preceding snapshot and the feed owns the current one.
    auto& link = host.link_;
    if (link.started()) {
        auto& run = *link.run_;
        run.source_time_ms = context.coordinate.source_price_time_ms;
        link.live_prices(chart, reason == NativeCalculationReason::Tick ? OrderLink::LivePoint::State
                                                                        : OrderLink::LivePoint::BarEnd);
        const OrderLink::Calculate stream_calculation = calculate;
        OrderLink::Run::ScriptScope scope(run, stream_calculation);
        if (reason == NativeCalculationReason::Tick) {
            run.walk.calculate(chart.close);
        } else {
            // The stream already traded its opening print.
            publish_requests();
            run.walk.closing_print(chart.close);
            link.finish_bar();
        }
    } else {
        const auto on_piece = [&](const OrderLink::Piece& so_far, bool closing) {
            // The opening has settled even when its fill earns the first
            // calculation. All calculations read the same requested slice.
            if (first) publish_requests();
            calculate(so_far, closing);
        };
        link.bar(chart_path(chart, context, host), on_piece);
    }
    if (reason == NativeCalculationReason::BarClose) {
        // The walk settles immediate and on-close orders after the script returns.
        host.scheduler_mark_curve_point(chart.timestamp);
        // Every calculation compares with the same preceding chart bar.
        host.prev_bar_timestamp_ = chart.timestamp;
    }
}

std::int64_t PineScheduler::chart_time(std::int64_t open_ms, const PineStrategyHost& host) const {
    // A bar of days, weeks or months opens with the first of its dates that trades.
    // The bars of a feed carry that label, and the ticks go on behind them. A bar
    // made of a finer input has its label from the run, as with closed bars.
    if (!retained_.is_stream || !input_is_observed_ticks_ || host.native_aggregates_input_bars()
        || host.chart_clock_.period.value_or(CalendarPeriod::NONE) == CalendarPeriod::NONE) return open_ms;
    const auto slot = detail::run_consumer(host).script_calendar_interval(open_ms);
    if (!slot) return open_ms;
    const auto trading_days = host.scoped_trading_days();
    return internal::TradingCalendarScope::first_traded_open(
        slot->eligible_open_ms, slot->next_period_open_ms, host.syminfo_.timezone, host.syminfo_.session);
}

void PineScheduler::bar(const Bar& value, const NativeDecisionContext& context, PineStrategyHost& host,
                        NativeCalculationReason reason) {
    // Only the terminal sub-bar supplies the full chart prices.
    if (reason == NativeCalculationReason::Tick) input_is_observed_ticks_ = true;
    Bar script_bar = value;
    // A partial seal can retain the last tick's label in the callback.
    // The closing coordinate always names the chart bar being sealed.
    const auto open = context.coordinate.open_ms;
    script_bar.timestamp = retained_.is_stream ? chart_time(open, host) : open;
    language_.is_first_tick_ = context.is_terminal_sub_bar;
    language_.is_last_tick_ = context.is_terminal_sub_bar;
    language_.history_slot_is_new_ = context.is_terminal_sub_bar;
    if (!context.is_terminal_sub_bar) return;
    // A carried slot can precede the last warm-up bar. Compare with the
    // last close so the running bar can still be read again and closed.
    if (retained_.is_stream && current_script_bar_valid_
        && context.script_bar_open_ms <= last_published_script_open_ms_) {
        host.scheduler_record_broker_hash();
        return;
    }
    const bool evaluate_chart = evaluates_chart_at(context.script_bar_open_ms);
    const bool coof = host.scheduler_coof_enabled();
    if (!retained_.is_stream) current_script_open_ms_ = context.script_bar_open_ms;
    const bool takes_input = !detail::quiet_reads(host).hears_input();
    if (takes_input) {
        // Nobody was called at the input. This is what the call leaves behind.
        prior_input_script_open_ms_ = awaiting_legacy_script_open_ms_ = context.script_bar_open_ms;
    }
    current_script_bar_ = script_bar;
    current_script_bar_valid_ = true;
    if (reason == NativeCalculationReason::Tick) {
        if (evaluate_chart) play_chart_bar(script_bar, context, false, host, reason);
        return;
    }
    // A final partial bar can run the script without completing an input.
    if (source_bar_count_ == std::numeric_limits<int>::max())
        throw coded<std::overflow_error>(RunFailureCode::stream_input_rejected, {},
                                         "stream source bar count exhausted");
    const bool completes_awaiting_legacy_script = awaiting_legacy_script_open_ms_
        == context.script_bar_open_ms;
    const bool suppress_probe_tail = host.probe_suppress_tail_logic()
        && expected_source_bars_ > 0
        && source_bar_count_ >= expected_source_bars_ - 1;
    if (input_is_observed_ticks_) host.scheduler_release_held_requests(false);  // its last input is over
    play_chart_bar(script_bar, context, suppress_probe_tail, host, reason);
    if (coof && evaluate_chart) commit_coof_script_state(host);
    host.scheduler_release_held_requests(true);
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
            // The ordered feed, not the stored timestamp, tells whether a successor exists.
            std::optional<std::int64_t> next;
            if (!retained_.bars.empty() && deferred.bar.timestamp < retained_.bars.back().timestamp)
                next = deferred.next_input_ms;
            else if (retained_.is_stream) next = host.due_after(deferred.bar.timestamp);
            // It is the first input of the chart bar that opened with it.
            (void)host.scheduler_feed_security_input(
                deferred.bar, prior_input_script_open_ms_, true, next,
                deferred.calling_bar_complete, false);
        }
        deferred_boundary_input_ = {};
    }
    if (completes_awaiting_legacy_script) {
        awaiting_legacy_script_open_ms_ = std::numeric_limits<std::int64_t>::min();
    }
    ++source_bar_count_;
    // The bars of a batch go back to their owner when the run ends. Their digest
    // is one long chain, which runs here beside the work of the next bar.
    if (!retained_.is_stream) fold_consumed_digests();
    if (terminal_source_bar()) {
        // This count ends a batch or the warm-up. The check consumes no
        // orders, so the same book can continue after the warm-up.
        host.link_.end();
        // A read after the run gives the last bar's flags. They can need the input.
        (void)host.chart_session_flags();
    }
    if (at_or_after_source_end() && evaluate_chart && !history_mode_)
        host.scheduler_record_range_end(current_script_bar_);
    if (terminal_source_bar() && !retained_.is_stream)
        host.scheduler_finish_security_sequence();
    if (takes_input && next_input_has_work(host))
        detail::run_consumer(host).declare_hook(NativeExecutionConsumer::HostHook::Input, true);
    host.scheduler_record_broker_hash();
}

// What a script-bucket cursor of this scheduler is told follows a retained input.
std::optional<std::int64_t> PineScheduler::retained_open_after(
        const void* scheduler, std::size_t position) noexcept {
    const auto& self = *static_cast<const PineScheduler*>(scheduler);
    const InputView retained = self.retained_input();
    if (position + 1 < retained.size()) return retained[position + 1].timestamp;
    if (self.retains_stream()) return std::nullopt;
    return std::numeric_limits<std::int64_t>::max();
}

} // namespace pineforge::source
