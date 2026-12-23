/*
 * engine_aux_security.cpp — the native higher-timeframe feed store and its
 * routing into the evaluators' buckets
 */

#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include "native_rows.hpp"
#include "native_feed_period.hpp"
#include <pineforge/cache_policy.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>
#include <vector>

namespace pineforge {

// The stored duration preserves the full day/week count and the monthly
// marker. Several different feed periods can have the same duration.
static int64_t native_feed_seconds(const std::string& tf) {
    const int seconds = internal::tf_to_clock_seconds(tf);
    if (seconds == -1 && (tf.back() == 'D' || tf.back() == 'W')) {
        return static_cast<int64_t>(std::stoi(tf)) * (tf.back() == 'W' ? 604800 : 86400);
    }
    return seconds;
}

// ---- authoritative higher-timeframe feeds ---------------------------------
//
// The generic contract (the source-runtime extraction ruling, design §2.iv item 6 / ADR-0001):
// a feed installed here is the venue's own bars of one timeframe. Four
// rules follow from that and from nothing else:
//   (a) a completed bucket of that timeframe takes its OHLCV from the bar
//       keyed to the same period -- the aggregator still decides WHEN;
//   (b) the feed's stamps ARE the period partition of every calendar
//       evaluator that reads it, each period's trade date being the
//       session-day of its last chart bar (a session with no stamp of its
//       own belongs to the next stamped period);
//   (c) a coarser calendar period ("W" / "M") with no feed of its own is
//       the aggregate of the finest installed calendar feed that divides it
//       (the daily feed), keyed as its own aggregator labels the period;
//   (d) a daily stamp that opens its session-day late -- after the day
//       stamp, before any input bar of that day -- is where that day
//       opened, and an intraday evaluator's grid starts there that day
//       (native_late_day_opens).
// The policy knob is the feed itself: a host that installs no authoritative
// bars gets a plain aggregation of its input with none of this, and a host
// that wants the venue's periods installs them. The examples below show
// why the feed supplies both the values of a bar and the timestamps that
// define its period.
//
// As recorded on TradingView, request.security(syminfo.tickerid, "D", close)
// on an intraday chart can return the 15:00 CT futures settlement, the
// official equity closing print or the close from an exchange's official
// daily OHLC. In each example the limit fills matched the 1D feed's close,
// which differed from the last 15m close.
//
// The aggregator decides when the daily bucket completes. The installed
// daily feed supplies the values for that bucket.
//
// As recorded on TradingView, "W" and "M" requests use those same daily
// bars. The first session supplies the open and the last supplies the close.
// The high and low are the daily extremes. Volume is the sum.
//
// In a synthetic example the weekly close is 25.02, while aggregating
// 15m bars gives 25.01. Another week has o = h = 26.1751 vs 26.14 / 26.155.
// A futures week closes at Friday's settlement of 5000.50, while the last
// 15m print is 4996.25.
// A "W" / "M" evaluator with no feed of its own
// derives its buckets from the installed daily feed, keyed exactly as its
// aggregator labels the same period.
//
// The native feed also decides where a period begins and ends. As recorded
// on TradingView, a futures day runs from one native stamp to the bar before
// the next. A holiday session that pauses at 12:00 CT and reopens at 17:00
// the same day (Labor Day, Thanksgiving, Independence Day) has no stamp of
// its own. It belongs to the next trade date's daily bar. That bar completes
// on the last bar of the session and carries the daily feed's OHLCV.
// For example, a bar stamped on Sunday can span a holiday and end on
// Tuesday. Its daily feed might report these synthetic values:
// o 5000.00 h 5020.00 l 4980.00 c 4990.00 v 1000000. Another
// merged session can span a holiday pause, a reopen and an intraday feed hole.
// A bar spanning a holiday weekend might instead have
// o 5100.00 = the Sunday open and h 5110.00 below the holiday
// session's 5120.00 -- values a chart aggregate cannot infer. Every evaluator
// that reads the feed therefore takes its stamps as its aggregator's period
// partition (TimeframeAggregator::set_native_periods), each period's trade
// date being the session-day of its last chart bar, so the derived W / M
// buckets group the merged day with its next trade date's week / month.

bool BacktestEngine::set_native_security_feed(const std::string& timeframe,
                                              const Bar* bars, int n) {
    guard_native_mutation("set_native_security_feed");
    std::optional<internal::NativeFeedPeriod> key;
    int64_t seconds = 0;
    try {
        key = internal::native_feed_period(timeframe);
        if (key) seconds = native_feed_seconds(timeframe);
    } catch (...) {
        seconds = 0;
    }
    if (seconds == 0) {
        note_run_failure(*this,
            "native request.security feed requires a parseable timeframe",
            RunFailureCode::security_feed_refused, {{"reason", "native_feed_timeframe"}});
        return false;
    }
    auto existing = native_security_feeds_.begin();
    while (existing != native_security_feeds_.end()
           && (existing->seconds != seconds || internal::native_feed_period(existing->tf) != key)) {
        ++existing;
    }
    if (n == 0) {
        if (existing != native_security_feeds_.end()) {
            NativeExecutionConsumer::bound(*this).forget_subscription_feed(existing->tf);
            native_security_feeds_.erase(existing); native_security_feeds_changed_ = true;
        }
        clear_run_failure(*this);
        return true;
    }
    if (n < 0 || bars == nullptr) {
        note_run_failure(*this,
            "native request.security feed requires bars and a positive count",
            RunFailureCode::security_feed_refused, {{"reason", "native_feed_shape"}});
        return false;
    }
    for (int i = 1; i < n; ++i) {
        if (bars[i].timestamp <= bars[i - 1].timestamp) {
            note_run_failure(*this,
                "native request.security feed timestamps must be strictly increasing",
                RunFailureCode::security_feed_refused, {{"reason", "native_feed_order"}});
            return false;
        }
    }
    NativeSecurityFeed feed;
    feed.tf = timeframe;
    feed.seconds = seconds;
    feed.bars.assign(bars, bars + n);
    if (existing != native_security_feeds_.end()) {
        // Release the installed spelling only after the new bars are ready.
        NativeExecutionConsumer::bound(*this).forget_subscription_feed(existing->tf);
        *existing = std::move(feed); native_security_feeds_changed_ = true;
    } else {
        native_security_feeds_.push_back(std::move(feed)); native_security_feeds_changed_ = true;
    }
    clear_run_failure(*this);
    return true;
}


// Slices are built one site at a time, then read by all evaluators. The
// evaluator owns the timestamp; only OHLCV is substituted. Keep the key in
// the timestamp and use the former label word for two one-based row offsets.
// Even a full slice (at most int n input bars) is only half full as a hash
// table. Both the index and the prices use the same bounded row window.
struct BacktestEngine::SecurityEvalState::Labels::Directory {
    struct Row { std::array<std::uint32_t, 2> slots; Bar bar; };
    static_assert(sizeof(Row) == sizeof(int64_t) + sizeof(Bar));
    detail::NativeRows<Row> rows;
    Directory(std::size_t bytes, const std::string& directory, ScratchIoPolicy io)
        : rows(bytes, directory, io, nullptr, detail::Store::sites) {}

    // Mix before reducing: clock labels are often multiples of a whole day.
    static std::size_t bucket(int64_t label, std::size_t slots) {
        auto key = static_cast<std::uint64_t>(label);
        key = (key ^ (key >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
        key = (key ^ (key >> 27)) * UINT64_C(0x94d049bb133111eb);
        return (key ^ (key >> 31)) % slots;
    }

    std::pair<std::size_t, std::optional<Bar>> probe(const Labels& slice, int64_t label) const {
        const auto slots = 2 * slice.size;
        auto at = bucket(label, slots);
        for (;;) {
            const auto offset = rows[slice.begin + at / 2].slots[at % 2];
            if (!offset) return {at, std::nullopt};
            const auto price = rows[slice.begin + offset - 1].bar;
            if (price.timestamp == label) return {at, price};
            if (++at == slots) at = 0;
        }
    }

    void index(const Labels& slice) {
        // Build once in encounter order. A later print under the same
        // label replaces the reference, without moving either price row.
        for (std::size_t i = 0; i < slice.size; ++i) {
            const auto at = probe(slice, rows[slice.begin + i].bar.timestamp).first;
            const auto owner = slice.begin + at / 2;
            auto row = rows[owner];
            row.slots[at % 2] = static_cast<std::uint32_t>(i + 1);
            rows.set(owner, row);
        }
    }
};

std::size_t BacktestEngine::SecurityEvalState::Labels::resident_bytes() const {
    return directory ? directory->rows.capacity() * sizeof(Directory::Row) : 0;
}

std::size_t BacktestEngine::SecurityEvalState::Labels::lower_bound(int64_t label) const {
    auto lo = begin, hi = begin + size;
    if (!size) return lo;
    // A dense fixed feed normally has the exact next label. Only a
    // hole needs a successor search among the ordered price rows.
    const auto [slot, hit] = directory->probe(*this, label);
    if (hit) return begin + directory->rows[begin + slot / 2].slots[slot % 2] - 1;
    if (label <= directory->rows[lo].bar.timestamp) return lo;
    if (label > directory->rows[hi - 1].bar.timestamp) return hi;
    while (lo < hi) {
        const auto mid = lo + (hi - lo) / 2;
        if (directory->rows[mid].bar.timestamp < label) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

void BacktestEngine::SecurityEvalState::Labels::put(int64_t label, const Bar& bar) {
    auto price = bar;
    price.timestamp = label;
    directory->rows.push_back({{}, price});
    ++size;
}

std::optional<Bar> BacktestEngine::SecurityEvalState::Labels::find(int64_t label) const {
    if (!size) return std::nullopt;
    return directory->probe(*this, label).second;
}

std::optional<AggregatedBar> BacktestEngine::next_native_fixed_security_bar(
        SecurityEvalState& state, int64_t horizon_ms,
        int64_t input_ms, std::optional<int64_t> next_input_ms) {
    auto& clock = state.fixed_clock;
    const auto& labels = state.native_bars_by_label;
    // On hours that begin at night the last whole slot ends a day, as in aggregate_request_input:
    // the next input shows that the short one behind it has no bar.
    const auto slot = clock.observed_count && next_input_ms
        ? internal::last_chart_slot_close(input_ms, state.aggregator.input_seconds(),
                                          syminfo_.timezone, syminfo_.session) : std::nullopt;
    if (slot && *next_input_ms >= *slot) horizon_ms = std::max(horizon_ms, *slot);
    while (clock.cursor_ms && *clock.cursor_ms < horizon_ms) {
        if (!clock.observed_count) {
            // Only fixed feeds use this ordered search: preparation proves
            // label == stamp for each strictly increasing input. Search the
            // prepared slice, which also respects the range-start cut.
            const auto requested = daily_stamp_calendar_.empty() ? std::nullopt
                : native_calendar::parse_timeframe(state.tf);
            const auto cell = [&](int64_t ms) {
                const auto bounds = requested ? dated_period(daily_stamp_calendar_, ms,
                    *requested, syminfo_.timezone, syminfo_.session) : std::nullopt;
                return bounds ? bounds->open : state.aggregator.bucket_open_ms(ms);
            };
            const auto at = labels.lower_bound(cell(*clock.cursor_ms));
            // Leave the final cell to the regular clock, including a
            // partial period, break, or clipped close at the horizon.
            auto target = horizon_ms - 1;
            if (at < labels.begin + labels.size)
                target = std::min(target, labels.directory->rows[at].bar.timestamp);
            if (requested) {
                const auto& dates = daily_stamp_calendar_;
                const auto after = std::upper_bound(dates.begin(), dates.end(), target,
                    [](int64_t t, const auto& day) { return t < day.second; });
                // A listed close jumps straight to the next listed open.
                // Land just before it if the target lies in that gap.
                if (after != dates.begin() && (after == dates.end() || target < after->first)
                    && *clock.cursor_ms < (after - 1)->second)
                    target = (after - 1)->second - 1;
            }
            *clock.cursor_ms = std::max(*clock.cursor_ms, cell(target));
        }
        auto completed = state.aggregator.next_fixed_completion(
            clock, horizon_ms, input_ms, next_input_ms, &daily_stamp_calendar_);
        if (!completed) break;
        if (substitute_native_security_bar(state, completed->bar, completed->sub_bar_count > 0)
            || completed->sub_bar_count > 0) return completed;
    }
    return std::nullopt;
}

void BacktestEngine::prepare_native_security_feeds(const Bar* input_bars,
                                                   int n_input) {
    prepare_native_security_feeds(input_bars, n_input, std::nullopt);
}

void BacktestEngine::prepare_native_security_feeds(const Bar* input_bars, int n_input,
                                                  std::optional<int64_t> first_price_ms) {
    diag_native_security_substitutions_ = 0; native_security_feeds_changed_ = false;
    diag_native_security_misses_ = 0;
    // As recorded on TradingView, request.security(tickerid, <the chart's
    // timeframe>, expr) reads the chart series itself. On a daily chart,
    // "W" and "M" aggregate the daily bars. Rebuilding them from an
    // auxiliary 1m feed can change the result. In a synthetic example,
    // the 1m aggregate closes at 25.005 while the chart closes at 25.00.
    // The daily stochastic then reads K > D on the aggregate but K < D
    // on the chart.
    //
    // When the feeds are separate, use the chart bars as the native feed
    // for their timeframe unless the host supplied one explicitly.
    // This implicit feed lasts only for this preparation.
    bool pushed_chart_feed = false;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled() && input_bars != nullptr && n_input > 0) {
        const auto chart_key = internal::native_feed_period(script_tf_);
        if (chart_key && std::none_of(native_security_feeds_.begin(), native_security_feeds_.end(),
                [&](const auto& feed) { return internal::native_feed_period(feed.tf) == chart_key; })) {
            NativeSecurityFeed chart_feed;
            chart_feed.tf = script_tf_;
            chart_feed.seconds = script_tf_seconds_;
            chart_feed.bars.assign(input_bars, input_bars + n_input);
            native_security_feeds_.push_back(std::move(chart_feed));
            pushed_chart_feed = true;
        }
    }
#endif
    struct ImplicitChartFeedGuard {
        std::vector<NativeSecurityFeed>& feeds;
        bool active;
        ~ImplicitChartFeedGuard() {
            if (active && !feeds.empty()) feeds.pop_back();
        }
    } implicit_chart_feed_guard{native_security_feeds_, pushed_chart_feed};
    // Registration can precede the run's calendar. Apply it to every
    // request, including those without a matching native feed.
    for (auto& request : security_eval_states_) {
        request.native_feed_index = -1;
        request.native_bars_by_label.clear();
        request.fixed_clock = FixedPeriodClock{};
        apply_request_calendar(request.aggregator);
    }

    if (native_security_feeds_.empty()) return;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (source_aux_security_feed_enabled()) source_aux_security_input_view(input_bars, n_input);
#endif
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    const detail::FeedTimes input(input_bars);
    // Per feed: its stamps and, per stamp, the period's trade instant -- the
    // last input bar before the next stamp (the stamp itself when no input
    // bar lies in the period, e.g. beyond the chart), whose session-day is
    // the trade date TradingView files the bar under (the merged Labor-Day
    // bar stamped Sun 17:00 CT is Tuesday's). Both sequences are sorted, so
    // one merge pass over the input bars serves every stamp.
    struct NativePeriods {
        internal::PeriodStamps stamps;
        internal::TradeInstants trade_instants;
        // In the trading day of the first input bar behind the last bar's own.
        std::optional<int64_t> behind;
    };
    std::vector<std::optional<internal::NativeFeedPeriod>> keys;
    keys.reserve(native_security_feeds_.size());
    for (const auto& feed : native_security_feeds_)
        keys.push_back(internal::native_feed_period(feed.tf));
    // Keep request order (including which invalid grid is reported first).
    // A new feed releases the previous merge workspace. Installed capped
    // partitions share their immutable stamps, never the trade instants.
    std::optional<NativePeriods> current;
    std::size_t selected = keys.size();
    const auto& directory = report_scratch_directory();
    const auto io = scratch_io_policy_for_run();
    // An instant in the trading day of an input bar, also of one in a night
    // apart. One ms on, since an input bar at midnight UTC names no date.
    const auto trading_day_of = [&](int i) {
        return internal::official_bar_day_ms(input[i] + 1, syminfo_.timezone, syminfo_.session,
                                             input_bars + i, n_input - i, directory);
    };
    const auto periods = [&](std::size_t f) -> const NativePeriods& {
        if (selected == f) return *current;
        selected = f;
        auto& np = current.emplace();
        const auto& bars = native_security_feeds_[f].bars;
        np.stamps.reserve(bars.size(), directory, io);
        np.trade_instants.reserve(bars.size(), directory, io);
        int j = 0;
        for (std::size_t k = 0; k < bars.size(); ++k) {
            const int64_t stamp = bars[k].timestamp;
            const bool last = k + 1 == bars.size();
            while (j < n_input && input[j] < stamp) ++j;
            // No stamp ends the last bar: it ends with the day, the week or the
            // month whose first day it names, however it is stamped. A later
            // input bar belongs to a bar that the feed doesn't hold.
            const int64_t day = !last ? stamp
                : internal::official_bar_day_ms(stamp, syminfo_.timezone, syminfo_.session,
                                                input_bars + j, n_input - j, directory);
            const int64_t next = !last ? bars[k + 1].timestamp
                : session_period_close_ms(day, syminfo_.timezone, syminfo_.session,
                                          calendar_period_for(native_security_feeds_[f].tf));
            int64_t last_in_period = stamp;
            for (; j < n_input && input[j] < next; ++j) last_in_period = std::max(day, input[j]);
            // The daily stamp with no next stamp: a given exchange calendar
            // dates it by the listed day holding it (the next trading day for
            // a night window before a non-trading day), as the chart's own
            // partition does (prepare_chart_day_partition).
            if (last && keys[f] == internal::daily_feed_period && !daily_stamp_calendar_.empty())
                last_in_period = calendar_trade_instant(daily_stamp_calendar_, stamp, last_in_period);
            np.stamps.push_back(stamp);
            np.trade_instants.push_back(last_in_period);
            if (!last) continue;
            while (j < n_input && input[j] <= last_in_period) ++j;
            if (j < n_input) np.behind = trading_day_of(j);
        }
        return np;
    };
    // (d) The daily feed also dates where each day OPENED: a stamp later than
    // its session-day's day stamp, with no input bar of that day before it,
    // opens a day that traded late (native_late_day_opens), and an intraday
    // evaluator lays that day's grid from it (set_native_day_opens). Every
    // other day keeps the day-stamp grid.
    internal::PeriodStamps late_day_opens;
    for (std::size_t f = 0; f < native_security_feeds_.size(); ++f) {
        if (keys[f] != internal::daily_feed_period) continue;
        late_day_opens = internal::late_day_opens(syminfo_.timezone, syminfo_.session,
                                                  periods(f).stamps, input, n_input, directory);
        break;
    }
    std::shared_ptr<SecurityEvalState::Labels::Directory> labels;
    for (auto& state : security_eval_states_) {
        // The feed index, labels and clock were reset above for every request.
        // Resolve the requested unit and count before matching feeds.
        const auto requested_key = internal::native_feed_period(state.tf);
        if (!requested_key) continue;
        // Integer division used to erase a fractional HTF with ratio < 2.
        // Repair that routing only when authoritative bars opt into it; the
        // unbacked evaluator retains its established aggregate/passthrough.
        if (!state.aggregator.is_active() && !state.evaluator_input_tf.empty()
            && calendar_period_for(state.tf) == CalendarPeriod::NONE) {
            const auto requested = internal::tf_to_clock_seconds(state.tf);
            const auto input = internal::tf_to_clock_seconds(state.evaluator_input_tf);
            if (input > 0 && requested > input) {
                for (const auto& key : keys) {
                    if (key != requested_key) continue;
                    state.aggregator = TimeframeAggregator(
                        state.tf, state.evaluator_input_tf, syminfo_.timezone, syminfo_.session);
                    apply_request_calendar(state.aggregator);
                    break;
                }
            }
        }
        // Only an aggregating (coarser-than-input) evaluator has buckets to
        // substitute; one without an active aggregator reads the feed itself.
        if (!state.aggregator.is_active()) {
            continue;
        }
        if (!labels) labels = std::make_shared<SecurityEvalState::Labels::Directory>(
            NativeExecutionConsumer::bound(*this).host_windows().site_window_bytes,
            report_scratch_directory(), scratch_io_policy_for_run());
        state.native_bars_by_label.directory = labels;
        state.native_bars_by_label.begin = labels->rows.size();
        // Before any label below is keyed: the grid an intraday evaluator
        // labels its buckets on starts from the late day opens (CALENDAR
        // and count-only aggregators ignore the call).
        if (!late_day_opens.empty()) state.aggregator.set_native_day_opens(late_day_opens);
        // Key by the label the aggregate carries: the covered session instant
        // (OANDA's 17:00 stamp covers the 18:00 session, see
        // session_covered_instant_ms) labelled exactly as this state's
        // aggregator labels its own buckets.
        const auto requested = daily_stamp_calendar_.empty() ? std::nullopt
            : native_calendar::parse_timeframe(state.tf);
        const auto scheduled = [&](int64_t stamp) {
            return requested ? dated_period(daily_stamp_calendar_, stamp, *requested,
                syminfo_.timezone, syminfo_.session) : std::nullopt;
        };
        const auto nominal_label = [&](int64_t stamp) {
            return state.aggregator.bar_label_ms(session_covered_instant_ms(
                stamp, syminfo_.timezone, syminfo_.session));
        };
        // (a) A feed of the requested timeframe itself: one native bar per
        // bucket, its stamps the evaluator's period partition (a calendar
        // aggregator; an intraday RATIO grid keeps its own buckets, so the
        // stamps are inert there). A later native bar under one label (a
        // session the run's calendar coalesces) is the period's final print:
        // keep it.
        for (std::size_t i = 0; i < native_security_feeds_.size(); ++i) {
            if (keys[i] != requested_key) continue;
            state.native_feed_index = static_cast<int>(i);
            if (state.aggregator.calendar_period() != CalendarPeriod::NONE) {
                const auto& np = periods(i);
                state.aggregator.set_native_periods(np.stamps, np.trade_instants,
                    calendar_period_for(native_security_feeds_[i].tf), directory);
            }
            const auto& bars = native_security_feeds_[i].bars;
            const bool fixed_clock = native_fixed_security_clock(state);
            auto first_label_ms = first_price_ms;
            // An aggregated chart's fixed clock can finish the cell containing the first input.
            // Its official price belongs to that completion, even if its label is earlier.
            if (fixed_clock && diag_needs_aggregation_ && first_price_ms)
                first_label_ms = state.aggregator.bucket_open_ms(*first_price_ms);
            for (const Bar& bar : bars) {
                // A shifted session changes the bucket key, but the feed
                // may still stamp its bars on the nominal grid.
                const auto bounds = scheduled(bar.timestamp);
                const auto label = bounds ? bounds->open : nominal_label(bar.timestamp);
                if (fixed_clock && bar.timestamp != label
                    && (!bounds || bar.timestamp != nominal_label(bar.timestamp))) {
                    throw coded<std::runtime_error>(
                        RunFailureCode::security_feed_refused,
                        {{"reason", "native_feed_grid"}, {"requested_tf", state.tf}},
                        "native fixed-period bar is off the requested grid");
                }
                if (!first_label_ms || bar.timestamp >= *first_label_ms)
                    state.native_bars_by_label.put(label, bar);
            }
            break;
        }
        if (state.native_feed_index >= 0) continue;
        // (b) A calendar week / month with no feed of its own: TradingView's
        // W/M bar is the native daily bars of the period aggregated (see the
        // header above), so build it from the installed daily feed, whose
        // stamps become this evaluator's period partition as well. A daily
        // bar belongs to the W/M period of its TRADE DATE -- the session-day
        // its last chart bar falls in, the aggregator's own group under the
        // native partition (a 13:30Z-stamped NYSE:US_EQ_B bar is its session
        // date's week; a 22:00Z-stamped ES1! bar opens the 17:00 CT session
        // of the NEXT trading date, so Sunday's bar is Monday's and starts
        // the week; the Thu 07-03 17:00 stamp that runs through the
        // Independence-Day session to Mon 07-07 is Monday's week) -- and the
        // bucket is labelled by the group's first stamp, which is where the
        // aggregator labels the bucket the chart's first bar of that period
        // opens (a holiday Monday leaves both on Tuesday). Periods the daily
        // feed only partly covers yield partial buckets, exactly as a partly
        // covered chart would. Not so the last one, where the input goes on
        // behind the feed's last day: then the input makes that period. A
        // program's own series (type_ends_short_periods) keeps the days it has.
        const CalendarPeriod period = state.aggregator.calendar_period();
        if (period != CalendarPeriod::WEEK && period != CalendarPeriod::MONTH) {
            continue;
        }
        for (std::size_t i = 0; i < native_security_feeds_.size(); ++i) {
            if (keys[i] != internal::daily_feed_period) continue;
            const auto& np = periods(i);
            state.aggregator.set_native_periods(np.stamps, np.trade_instants,
                                                CalendarPeriod::DAY, directory);
            const auto& days = native_security_feeds_[i].bars;
            bool open = false;
            int64_t period_open = 0;
            int64_t first_stamp = 0;
            int64_t label = 0;
            Bar bucket{};
            for (const Bar& day : days) {
                if (first_price_ms && day.timestamp < *first_price_ms) continue;
                const int64_t covered = session_covered_instant_ms(
                    day.timestamp, syminfo_.timezone, syminfo_.session);
                const auto bounds = scheduled(day.timestamp);
                const int64_t key = bounds ? bounds->open : state.aggregator.bucket_open_ms(covered);
                if (!open || key != period_open) {
                    if (open) state.native_bars_by_label.put(label, bucket);
                    open = true;
                    period_open = key;
                    first_stamp = day.timestamp;
                    label = bounds ? bounds->open : state.aggregator.bar_label_ms(covered);
                    bucket = day;
                    bucket.timestamp = label;
                    continue;
                }
                bucket.high = std::max(bucket.high, day.high);
                bucket.low = std::min(bucket.low, day.low);
                bucket.close = day.close;
                bucket.volume += day.volume;
            }
            const auto begins = [&](int64_t at) {
                return internal::joined_period(
                    internal::session_period_key(at, syminfo_.timezone, syminfo_.session, period),
                    period, tf_multiplier(state.tf), state.aggregator.week_count()).first;
            };
            const auto input_makes_it = [&] {
                if (!np.behind || NativeExecutionConsumer::bound(*this).type_ends_short_periods())
                    return false;
                const auto its_first = begins(*np.behind);
                if (begins(np.trade_instants[np.trade_instants.size() - 1]) != its_first) return false;
                // It lacks what trades for that period ahead of the feed's first
                // stamp, as the night before does beside a stamp of midnight.
                const Bar* const from = std::lower_bound(input_bars, input_bars + n_input, first_stamp,
                    [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
                return from == input_bars
                    || begins(trading_day_of(static_cast<int>(from - input_bars) - 1)) != its_first;
            };
            if (open && !input_makes_it()) state.native_bars_by_label.put(label, bucket);
            state.native_feed_index = static_cast<int>(i);
            break;
        }
    }
    for (const auto& state : security_eval_states_) {
        const auto& slice = state.native_bars_by_label;
        if (slice.size) slice.directory->index(slice);
    }
}


// As recorded on TradingView, time("D"), ta.change(time("D")),
// timeframe.change("1D") and ta.vwap's default anchor on an intraday chart
// follow the exchange's trade dates. From 2025-04-01 through 2026-05-01
// each of the 255 D periods began at a timestamp in the daily feed.
//
// A holiday reopen at 17:00 CT can fall inside the daily bar that opened
// before the holiday. At the Mon 05-26 17:00 CT reopen, time("D") still
// reads Sun 05-25 17:00, timeframe.change("1D") is false and ta.vwap
// keeps accumulating.
//
// On an intraday chart, build NativeDayPartition from the "D" feed's
// stamps or, without that feed, from the chart bars below. The last chart
// bar in each period sets its trade date. run() installs the partition
// for the bar loop. Calendar charts use the nominal calendar.
void BacktestEngine::prepare_chart_day_partition(const Bar* input_bars,
                                                 int n_input) {
    chart_day_partition_ = NativeDayPartition{};
    if (calendar_period_for(input_tf_) != CalendarPeriod::NONE) return;
    for (const NativeSecurityFeed& feed : native_security_feeds_) {
        if (feed.bars.empty() || internal::native_feed_period(feed.tf) != internal::daily_feed_period)
            continue;
        internal::PeriodStamps stamps;
        stamps.reserve(feed.bars.size(), report_scratch_directory(), scratch_io_policy_for_run());
        for (const Bar& bar : feed.bars) stamps.push_back(bar.timestamp);
        build_native_day_partition(chart_day_partition_, syminfo_.timezone,
                                   syminfo_.session, stamps, input_bars, n_input,
                                   cache_policy_for_run().feed_calendar_pages.capacity_bytes,
                                   report_scratch_directory(), daily_stamp_calendar_);
        return;
    }
    // No "D" feed: with a night apart from its day parts the chart's own bars date
    // its trading days (a night before a weekend or a holiday belongs to the next);
    // every other session keeps the nominal calendar. The last stamp ends the
    // last day and opens none: a live run goes on there by its hours and lists.
    const auto stamps = internal::two_leg_trading_day_stamps(
        syminfo_.timezone, syminfo_.session, input_bars, n_input, report_scratch_directory());
    if (!stamps.empty() && build_native_day_partition(chart_day_partition_, syminfo_.timezone,
            syminfo_.session, stamps, input_bars, n_input, report_scratch_directory()))
        chart_day_partition_.last_bound = stamps.back();
}


bool BacktestEngine::substitute_native_security_bar(SecurityEvalState& state,
                                                    Bar& bar,
                                                    bool count_miss) {
    if (state.native_feed_index < 0) return false;
    // The completion path hands a bucket already stamped with its label; a
    // host that resolves a bucket ahead of its completion hands the raw
    // timestamp of a bar inside it, the label only when that bar traded at
    // the period's day stamp. Both read one key.
    const auto requested = daily_stamp_calendar_.empty() ? std::nullopt
        : native_calendar::parse_timeframe(state.tf);
    const auto bounds = requested ? dated_period(daily_stamp_calendar_, bar.timestamp, *requested,
        syminfo_.timezone, syminfo_.session) : std::nullopt;
    const int64_t label = bounds ? bounds->open : state.aggregator.bar_label_ms(bar.timestamp);
    const auto found = state.native_bars_by_label.find(label);
    if (!found) {
        if (count_miss) ++diag_native_security_misses_;
        return false;
    }
    const Bar& native = *found;
    bar.open = native.open;
    bar.high = native.high;
    bar.low = native.low;
    bar.close = native.close;
    bar.volume = native.volume;
    ++diag_native_security_substitutions_;
    return true;
}

// Quotes of forex, cfd and crypto wait for the usual close, every other kind ends
// with its last bar.
bool BacktestEngine::data_end_days() const noexcept {
    return internal::trades_in_listed_sessions(syminfo_.type);
}

void BacktestEngine::apply_request_calendar(TimeframeAggregator& aggregator) const {
    // Where the hours end each requested bar, aggregate_request_input asks them
    // with the input whose next one is known.
    aggregator.set_early_close_completes(!hours_end_requests() && data_end_days());
}

}  // namespace pineforge
