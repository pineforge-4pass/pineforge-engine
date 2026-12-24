/*
 * engine_aux_security.cpp — the native higher-timeframe feed store and its
 * routing into the evaluators' buckets
 */

#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include "native_feed_period.hpp"
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/native_rows.hpp>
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
struct StrategyRequests::SecurityEvalState::Labels::Directory {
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

std::size_t StrategyRequests::SecurityEvalState::Labels::resident_bytes() const {
    return directory ? directory->rows.capacity() * sizeof(Directory::Row) : 0;
}

std::size_t StrategyRequests::SecurityEvalState::Labels::lower_bound(int64_t label) const {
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

void StrategyRequests::SecurityEvalState::Labels::put(int64_t label, const Bar& bar) {
    auto price = bar;
    price.timestamp = label;
    directory->rows.push_back({{}, price});
    ++size;
}

std::optional<Bar> StrategyRequests::SecurityEvalState::Labels::find(int64_t label) const {
    if (!size) return std::nullopt;
    return directory->probe(*this, label).second;
}

std::optional<AggregatedBar> BacktestEngine::next_native_fixed_security_bar(
        SecurityEvalState& state, int64_t horizon_ms,
        int64_t input_ms, std::optional<int64_t> next_input_ms) {
    auto& clock = state.fixed_clock;
    const auto& labels = state.native_bars_by_label;
    // The last input of a day ends its requested bar where the chart's bar reaches the close,
    // though the input itself does not (aggregate_request_input): the last inputs of that chart
    // bar can be missing, and on hours that begin at night the last whole slot ends the day.
    // Off the grid of a chart that slot is the input's own.
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    auto& run = NativeExecutionConsumer::bound(*this);
    const bool last_known = clock.observed_count && next_input_ms;
    if (last_known && !run.series_on_chart_grid()) {
        const auto slot = internal::last_chart_slot_close(
            input_ms, state.aggregator.input_seconds(), tz, session);
        if (slot && *next_input_ms >= *slot) horizon_ms = std::max(horizon_ms, *slot);
    } else if (last_known
        && *next_input_ms - state.aggregator.input_seconds() * int64_t{1000} > input_ms
        && crosses_boundary(input_ms, *next_input_ms, CalendarPeriod::DAY, tz, session)) {
        auto end = horizon_ms;
        if (const auto chart = run.script_calendar_interval(input_ms))
            end = std::max(end, chart->last_traded_close_ms);
        const auto* const chart_tf = run.running_chart_timeframe();
        if (const auto slot = chart_tf ? internal::last_chart_slot_close(
                input_ms, tf_to_seconds(chart_tf->literal()), tz, session) : std::nullopt)
            end = std::max(end, *slot);
        horizon_ms = std::min(end, *next_input_ms);
    }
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
        // An input at the horizon ends this bar without being in it. If it is a day's first
        // one, the day before can have stopped ahead of the bar's close.
        if (input_ms && input_ms >= horizon_ms && completed->sub_bar_count > 0)
            run.note_late_end(*this, state.sec_id, state.tf, state.aggregator, *completed, input_ms);
        if (substitute_native_security_bar(state, completed->bar, completed->sub_bar_count > 0)
            || completed->sub_bar_count > 0) return completed;
    }
    return std::nullopt;
}

// The stamp that the last bar of a file has there, where it has been laid on another opening.
static std::optional<int64_t> last_file_stamp(const std::vector<Bar>& file, const std::vector<Bar>& opened) {
    if (file.empty() || opened.back().timestamp == file.back().timestamp) return std::nullopt;
    return file.back().timestamp;
}

void BacktestEngine::open_native_feeds(const Bar* rows, int n, bool carry_on) {
    const auto row_unit = calendar_period_for(input_tf_);
    const std::vector<Bar>* daily = nullptr;  // the exchange's daily bars, where they open
    const auto lay = [&](NativeSecurityFeed& feed) {
        feed.opened.clear();
        feed.behind.clear();
        feed.beside.reset();
        feed.times.reset();
        const auto unit = calendar_period_for(feed.tf);
        if (unit == CalendarPeriod::NONE) return;
        if (row_unit == CalendarPeriod::NONE) {
            feed.opened = internal::opened_rows(feed.bars, unit, syminfo_.timezone, syminfo_.session,
                                                daily_stamp_calendar_, rows, n, report_scratch_directory(), daily);
        } else if (row_unit == CalendarPeriod::DAY) {
            feed.opened = internal::stamped_as_rows(feed.bars, unit, syminfo_.timezone, syminfo_.session,
                                                    daily_stamp_calendar_, rows, n, report_scratch_directory());
        }
        // The rows don't show how many days, weeks or months a bar of several of them has.
        const auto frame = native_calendar::parse_timeframe(feed.tf);
        // Beside rows of a day the last bar is dated by its stamp in the file (TradingPeriod::file_instant).
        const auto& last = row_unit == CalendarPeriod::NONE ? feed.rows() : feed.bars;
        if (carry_on && !feed.bars.empty() && frame && frame->count() == 1)
            feed.behind = internal::openings_behind(
                last.back().timestamp, unit, syminfo_.timezone, syminfo_.session, daily_stamp_calendar_,
                rows, n, row_unit, report_scratch_directory(), last_file_stamp(feed.bars, feed.rows()), daily);
    };
    // The daily bars come first. They say whether a date that the hours leave out, such as a Saturday, has a bar of
    // its own, and with one it doesn't begin the next week or month.
    const auto of_days = [](const NativeSecurityFeed& feed) {
        return internal::native_feed_period(feed.tf) == internal::daily_feed_period;
    };
    for (auto& feed : native_security_feeds_) {
        if (!of_days(feed)) continue;
        lay(feed);
        daily = &feed.rows();
    }
    for (auto& feed : native_security_feeds_)
        if (!of_days(feed)) lay(feed);
}

// The openings behind a feed's last bar that are periods of the feed as well. A list of all trading
// days names the days there itself, also those without a row.
static const std::vector<int64_t>& periods_behind(const std::vector<int64_t>& behind, const SessionDates& listed) {
    static const std::vector<int64_t> none;
    return listed.empty() ? behind : none;
}

// No day behind the last one on file opens late: bars in minutes keep their count there, also where
// the run gives its date an opening of its own.
static void keep_late_opens_on_file(internal::PeriodStamps& late, const std::vector<int64_t>& behind) {
    if (behind.empty() || late.empty() || late.back() < behind.front()) return;
    internal::PeriodStamps on_file;
    for (const int64_t open : late)
        if (open < behind.front()) on_file.push_back(open);
    late = std::move(on_file);
}

// Per feed: its openings and, per bar, the period's trade instant -- the last
// input bar inside the hours before the next opening (the opening itself when no
// such bar lies in the period, e.g. beyond the chart), whose session-day is the
// trade date TradingView files the bar under (the merged Labor-Day bar stamped
// Sun 17:00 CT is Tuesday's). Both sequences are sorted, so one merge pass over
// the input bars serves every bar of the feed.
BacktestEngine::NativePeriods BacktestEngine::native_feed_periods(
        std::size_t feed, const Bar* input_bars, int n_input, const std::vector<int64_t>& evenings) const {
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    const detail::FeedTimes input(input_bars);
    const auto& directory = report_scratch_directory();
    const auto io = scratch_io_policy_for_run();
    const auto& tf = native_security_feeds_[feed].tf;
    const auto& bars = native_security_feeds_[feed].rows();
    // Where the rows go on behind the last bar, the periods that open there are among them.
    const auto& behind = periods_behind(native_security_feeds_[feed].behind, daily_stamp_calendar_);
    const std::size_t count = bars.size() + behind.size();
    const auto opening = [&](std::size_t k) {
        return k < bars.size() ? bars[k].timestamp : behind[k - bars.size()];
    };
    const bool daily = internal::native_feed_period(tf) == internal::daily_feed_period;
    // Whether the rows are the chart's own days. Finer ones beside it come in their place.
    bool of_days = calendar_period_for(input_tf_) == CalendarPeriod::DAY;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    of_days = of_days && !aux_security_feed_enabled();
#endif
    const auto stamps = NativeExecutionConsumer::bound(*this).read_row_stamps().value_or(internal::RowStamps::plain);
    const auto unit = calendar_period_for(tf);
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    NativePeriods np;
    np.stamps.reserve(count + evenings.size(), directory, io);
    np.trade_instants.reserve(count + evenings.size(), directory, io);
    auto evening = evenings.begin();
    // The chart's own days date the last bar: a night counts for the next date that trades.
    const NativeDayPartitionScope chart_days(chart_day_partition_.empty() ? nullptr : &chart_day_partition_);
    int j = 0;
    for (std::size_t k = 0; k < count; ++k) {
        const int64_t stamp = opening(k);
        // No stamp ends the last bar: it ends at its own period's close, as
        // set_native_periods bounds it. A later input bar belongs to a bar
        // that the feed doesn't hold, unless its date is still in the same week
        // or month, as that of a Saturday can be.
        const bool last = k + 1 == count;
        const int64_t next = !last ? opening(k + 1) : session_period_close_ms(
            session_covered_instant_ms(stamp, tz, session), tz, session, unit);
        const auto goes_on = [&](int64_t time) {
            return unit >= CalendarPeriod::WEEK
                && internal::session_period_key(time, tz, session, unit)
                    == internal::session_period_key(stamp, tz, session, unit);
        };
        // Behind the last bar the hours or the list tell where the next period opens. A day's row can have a stamp less
        // than a day ahead of the session for which it counts, and so ahead of that opening.
        const auto lies_within = [&](int64_t time) {
            if (time >= next) return goes_on(time);
            return !of_days || next - time > kMsPerDay
                || internal::TradingPeriod::row_instant(time, CalendarPeriod::DAY, tz, session, stamps) < next;
        };
        if (last) {
            while (j < n_input && lies_within(input[j])) ++j;
        } else {
            // Every other bar has the rows ahead of the next opening, one or very many. Look ahead in doubled steps,
            // and search inside the last one.
            const auto given = static_cast<std::size_t>(n_input);
            std::size_t from = static_cast<std::size_t>(j), to = from;
            for (std::size_t step = 1; to < given && input[to] < next; step *= 2) {
                from = to + 1;
                to += step;
            }
            j = static_cast<int>(std::lower_bound(input_bars + from, input_bars + std::min(to, given), next,
                [](const Bar& row, int64_t at) { return row.timestamp < at; }) - input_bars);
        }
        const auto rows = static_cast<std::size_t>(j);
        int64_t last_in_period = internal::TradingCalendarScope::dating_instant(
            stamp, next, input_bars, daily ? internal::TradingCalendarScope::rows_up_to_listed_close(
                stamp, input_bars, rows, tz, session, daily_stamp_calendar_) : rows,
            tz, session, daily_stamp_calendar_);
        // All rows of the last week or month count for it, and it ends behind the last of them.
        if (last && unit >= CalendarPeriod::WEEK && j > 0) last_in_period = std::max(last_in_period, input[j - 1]);
        // The daily stamp with no next stamp: a given exchange calendar
        // dates it by the listed day holding it (the next trading day for
        // a night window before a non-trading day), as the chart's own
        // partition does (prepare_chart_day_partition). So it does for the
        // day in which the input ends, and behind that.
        const auto& listed = daily_stamp_calendar_;
        if (daily && !listed.empty() && (last || (j == n_input && dated_session(listed, stamp))))
            last_in_period = calendar_trade_instant(listed, stamp, last_in_period);
        np.stamps.push_back(stamp);
        np.trade_instants.push_back(last_in_period);
        for (; !last && evening != evenings.end() && *evening < next; ++evening) {
            np.stamps.push_back(*evening);
            np.trade_instants.push_back(*evening);
        }
    }
    return np;
}

std::vector<int64_t> BacktestEngine::evenings_beside_days(
        std::size_t feed, const Bar* input_bars, int n_input) const {
    using Days = internal::TradingCalendarScope;
    std::vector<int64_t> found;
    // A chart within the day that has early and late trading counts no such evening.
    const bool within_day = script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay;
    if (!input_bars || n_input <= 0 || !internal::tf_is_shorter_than_day(input_tf_)
        || (within_day && syminfo_.session_kind == "extended")) return found;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto* const end = input_bars + n_input;
    const auto same_period = [&](int64_t a, int64_t b) {
        // The evening of a day off is that date's own, so neither a list nor these days count it for another one.
        const NativeDayPartitionScope by_hours(nullptr);
        const Days no_lists(nullptr, nullptr, nullptr);
        const auto same = [&](CalendarPeriod unit) {
            return internal::session_period_key(a, tz, session, unit)
                == internal::session_period_key(b, tz, session, unit);
        };
        return same(CalendarPeriod::WEEK) && same(CalendarPeriod::MONTH);
    };
    const auto& days = native_security_feeds_[feed].rows();
    for (std::size_t k = 1; k < days.size(); ++k) {
        const auto before = days[k - 1].timestamp, next = days[k].timestamp;
        // Nearly every bar is followed by that of the next date.
        for (auto day = Days::usual_day(before, tz, session); day && day->until < next;) {
            const auto opens = day->until;
            const auto* const first = std::lower_bound(input_bars, end, opens,
                [](const Bar& row, int64_t ms) { return row.timestamp < ms; });
            if (first == end || first->timestamp >= next) break;
            day = Days::usual_day(first->timestamp, tz, session);
            if (day && first != input_bars && first->timestamp >= day->close && !same_period(before, first->timestamp)
                && Days::late_alone_until(first[-1].timestamp, first->timestamp, tz, session))
                found.push_back(first->timestamp);
        }
    }
    return found;
}

void BacktestEngine::prepare_native_security_feeds(const Bar* input_bars,
                                                   int n_input) {
    if (!native_security_feeds_.empty()) {
        const internal::TradingCalendarScope dates(nullptr, nullptr, &syminfo_);
        open_native_feeds(input_bars, n_input);
    }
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
    // request, including those without a matching native feed. So with
    // the rows, which show how a file stamps its days, weeks or months.
    const auto read = NativeExecutionConsumer::bound(*this).read_row_stamps();
    const auto stamps = read ? *read
        : internal::row_stamps(input_bars, static_cast<std::size_t>(std::max(n_input, 0)),
                               calendar_period_for(input_tf_), syminfo_.timezone, syminfo_.session);
    for (auto& request : security_eval_states_) {
        request.native_feed_index = -1;
        request.native_bars_by_label.clear();
        request.fixed_clock = FixedPeriodClock{};
        request.aggregator.set_row_stamps(stamps);
        apply_request_calendar(request.aggregator);
    }

    if (native_security_feeds_.empty()) return;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (source_aux_security_feed_enabled()) source_aux_security_input_view(input_bars, n_input);
#endif
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    const detail::FeedTimes input(input_bars);
    std::vector<std::optional<internal::NativeFeedPeriod>> keys;
    keys.reserve(native_security_feeds_.size());
    for (const auto& feed : native_security_feeds_)
        keys.push_back(internal::native_feed_period(feed.tf));
    // Keep request order (including which invalid grid is reported first).
    // A new feed releases the previous merge workspace. Installed capped
    // partitions share their immutable stamps, never the trade instants.
    std::optional<NativePeriods> current;
    std::size_t selected = keys.size();
    bool with_evenings = false;
    const auto& directory = report_scratch_directory();
    const auto periods = [&](std::size_t f, const std::vector<int64_t>& evenings = {}) -> const NativePeriods& {
        if (selected != f || with_evenings == evenings.empty()) {
            current.reset();
            current = native_feed_periods(f, input_bars, n_input, evenings);
            selected = f;
            with_evenings = !evenings.empty();
        }
        return *current;
    };
    std::optional<std::vector<int64_t>> evenings;  // of the daily feed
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
        keep_late_opens_on_file(late_day_opens, native_security_feeds_[f].behind);
        break;
    }
    std::shared_ptr<SecurityEvalState::Labels::Directory> labels;
    for (auto& state : security_eval_states_) {
        // The feed index, labels and clock were reset above for every request.
        // Resolve the requested unit and count before matching feeds.
        const auto requested_key = internal::native_feed_period(state.tf);
        if (!requested_key) continue;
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
        // Beside rows of a day the stamp is that of a row, and at midnight it lies ahead of its session.
        const auto scheduled = [&](int64_t stamp) {
            return requested ? dated_period(daily_stamp_calendar_, state.aggregator.input_instant_ms(stamp),
                *requested, syminfo_.timezone, syminfo_.session) : std::nullopt;
        };
        // A date that trades in the evening alone has a bar of its own, stamped behind the hours. The
        // session that begins next is another day.
        const bool in_days = state.aggregator.calendar_period() != CalendarPeriod::NONE;
        const auto nominal_label = [&](int64_t stamp) {
            const auto &tz = syminfo_.timezone, &session = syminfo_.session;
            const bool evening = in_days && internal::TradingCalendarScope::holds_evening(stamp, tz, session);
            return state.aggregator.bar_label_ms(evening ? stamp : session_covered_instant_ms(stamp, tz, session));
        };
        // A script's first week or month on file opens with the hours, also where its first day opens
        // later on file. Its prices are found at either opening. A row of a day can have a stamp that carries its
        // date alone, and the exchange's bar beside it has the same one. There the trading of that date tells.
        const auto file_at_usual_opening = [&] {
            auto& filed = state.native_bars_by_label;
            const auto unit = state.aggregator.calendar_period();
            if (unit < CalendarPeriod::WEEK || !filed.size) return;
            const auto &tz = syminfo_.timezone, &session = syminfo_.session;
            const Bar first = labels->rows[filed.begin].bar;
            const auto opens = state.aggregator.input_instant_ms(first.timestamp);
            const auto usual = session_period_open_ms(opens, tz, session, unit);
            if (internal::opens_late(usual, opens, input_bars, n_input, tz, session)) filed.put(usual, first);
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
            const auto& bars = native_security_feeds_[i].rows();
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
            file_at_usual_opening();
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
        // covered chart would. Not so a script's last one (open_native_feeds).
        const CalendarPeriod period = state.aggregator.calendar_period();
        if (period != CalendarPeriod::WEEK && period != CalendarPeriod::MONTH) {
            continue;
        }
        for (std::size_t i = 0; i < native_security_feeds_.size(); ++i) {
            if (keys[i] != internal::daily_feed_period) continue;
            if (!evenings) evenings = evenings_beside_days(i, input_bars, n_input);
            const auto& np = periods(i, *evenings);
            state.aggregator.set_native_periods(np.stamps, np.trade_instants,
                                                CalendarPeriod::DAY, directory, *evenings);
            const auto& days = native_security_feeds_[i].rows();
            // A day of the file and the opening of its period: by the list, else by the file's own stamps.
            struct Filed {
                int64_t at, open;
                bool listed;
            };
            const auto filed = [&](int64_t stamp, int64_t at) -> Filed {
                const auto bounds = scheduled(stamp);
                return {at, bounds ? bounds->open : state.aggregator.bucket_open_ms(at), bounds.has_value()};
            };
            // The list can end inside a week that the file begins later than the list does. Then the two openings
            // differ, and the file says that its days are of one week.
            const auto same_period = [&](const Filed& one, const Filed& next) {
                return one.open == next.open || (one.listed != next.listed
                    && state.aggregator.bucket_open_ms(one.at) == state.aggregator.bucket_open_ms(next.at));
            };
            std::optional<Filed> last;  // the last day of the bar at hand
            int64_t label = 0;
            Bar bucket{};
            for (const Bar& day : days) {
                if (first_price_ms && day.timestamp < *first_price_ms) continue;
                // Its own stamp is one of the periods installed above. The session that it covers can
                // count for a later one, where a list names a day off behind it.
                const int64_t at = state.aggregator.has_native_periods() ? day.timestamp
                    : session_covered_instant_ms(day.timestamp, syminfo_.timezone, syminfo_.session);
                const auto now = filed(day.timestamp, at);
                const bool goes_on = last && same_period(*last, now);
                if (last && !goes_on) state.native_bars_by_label.put(label, bucket);
                last = now;
                if (!goes_on) {
                    label = now.listed ? now.open : state.aggregator.bar_label_ms(at);
                    bucket = day;
                    bucket.timestamp = label;
                    continue;
                }
                bucket.high = std::max(bucket.high, day.high);
                bucket.low = std::min(bucket.low, day.low);
                bucket.close = day.close;
                bucket.volume += day.volume;
            }
            // Where the rows go on in the last period behind these days, they make all of it.
            const auto& behind = native_security_feeds_[i].behind;
            const auto rows_go_on = [&] { return same_period(*last, filed(behind.front(), behind.front())); };
            if (last && (behind.empty() || !rows_go_on())) state.native_bars_by_label.put(label, bucket);
            file_at_usual_opening();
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
    // The run's list comes before the bars, for the date of each day.
    const internal::TradingCalendarScope dates(nullptr, nullptr, &syminfo_);
    for (const NativeSecurityFeed& feed : native_security_feeds_) {
        if (feed.bars.empty() || internal::native_feed_period(feed.tf) != internal::daily_feed_period)
            continue;
        const auto& behind = periods_behind(feed.behind, daily_stamp_calendar_);
        internal::PeriodStamps stamps;
        stamps.reserve(feed.bars.size() + behind.size(), report_scratch_directory(), scratch_io_policy_for_run());
        for (const Bar& bar : feed.rows()) stamps.push_back(bar.timestamp);
        for (const int64_t open : behind) stamps.push_back(open);
        build_native_day_partition(chart_day_partition_, syminfo_.timezone,
                                   syminfo_.session, stamps, input_bars, n_input,
                                   cache_policy_for_run().feed_calendar_pages.capacity_bytes,
                                   report_scratch_directory(), daily_stamp_calendar_, &feed.bars,
                                   calendar_period_for(script_tf_) != CalendarPeriod::NONE);
        keep_late_opens_on_file(chart_day_partition_.late_opens, behind);
        return;
    }
    // No "D" feed: with a night apart from its day parts the chart's own bars date
    // its trading days (a night before a weekend or a holiday belongs to the next);
    // every other session keeps the nominal calendar. The last stamp ends the last
    // day and opens none: a live run goes on there by its hours and lists.
    const auto stamps = internal::two_leg_trading_day_stamps(
        syminfo_.timezone, syminfo_.session, input_bars, n_input, report_scratch_directory());
    if (stamps.empty() || !build_native_day_partition(chart_day_partition_, syminfo_.timezone,
            syminfo_.session, stamps, input_bars, n_input, report_scratch_directory())) return;
    chart_day_partition_.last_bound = stamps.back();
    // A listed opening is no late open: bars in minutes keep their count.
    chart_day_partition_.late_opens.clear();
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
bool StrategySettings::data_end_days() const noexcept {
    return internal::trades_in_listed_sessions(syminfo_.type);
}

bool StrategySettings::days_meet() const {
    const auto* hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
    return hours && native_calendar::fills_the_day(*hours);
}

bool BacktestEngine::requests_wait_for_close() const {
    const auto& run = NativeExecutionConsumer::bound(*this);
    return run.series_wait_for_close() || !data_end_days() || (run.series_on_chart_grid() && days_meet());
}

void BacktestEngine::apply_request_calendar(TimeframeAggregator& aggregator) const {
    // On the grid of a chart aggregate_request_input asks a bar that waits once more,
    // with each input whose next one is known.
    aggregator.set_early_close_completes(!requests_wait_for_close());
}

}  // namespace pineforge
