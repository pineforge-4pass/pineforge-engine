/*
 * engine_aux_security.cpp — the native higher-timeframe feed store and its
 * routing into the evaluators' buckets
 */

#include "bar_of_date.hpp"
#include "engine_internal.hpp"
#include "native_calendar_memo.hpp"
#include "native_execution_consumer.hpp"
#include "native_feed_period.hpp"
#include "timezone.hpp"
#include "trading_day_of_row.hpp"
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/native_rows.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <array>
#include <ctime>
#include <iterator>
#include <limits>
#include <list>
#include <map>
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

// The bars of a file as they open where a midnight of another place cuts them inside the hours: with their stamps, and
// not with the day that holds these, as `opened` has them. Only a stamp between two sessions stands for the one that
// opens next, unless one of the `rows` trades there at the price with which the bar opens, as in an evening of which
// nobody has told the run. And where the hours leave no close between two days (`meet`), what trades behind a weekend
// belongs to the bar that is stamped there, also ahead of its stamp (opened_rows). Empty where every bar opens with its
// stamp.
static std::vector<Bar> opened_at_stamps(std::vector<Bar> opened, const std::vector<Bar>& file, const Bar* rows,
                                         std::size_t count, bool meet, const std::string& tz,
                                         const std::string& session) {
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto opens_there = [&](const Bar& bar) {
        const auto* const row = std::lower_bound(rows, rows + count, bar.timestamp,
            [](const Bar& one, int64_t at) { return one.timestamp < at; });
        return row != rows + count && row->timestamp == bar.timestamp && row->open == bar.open;
    };
    bool moved = false;
    for (std::size_t i = 0; i < opened.size(); ++i) {
        auto& opens = opened[i].timestamp;
        const auto stamp = file[i].timestamp;
        const bool behind_weekend = meet && opens < stamp && !internal::TradingPeriod::only_a_date(stamp, tz);
        if (!behind_weekend && (opens < stamp || session_trades_at(session, tz, stamp)
                                || (i + 1 < file.size() && opens >= file[i + 1].timestamp)
                                || (opens > stamp && opens_there(file[i])))) opens = stamp;
        moved = moved || opens != stamp;
    }
    if (!moved) opened.clear();
    return opened;
}

// A file can cut its `days` at one time inside the hours (internal::days_cut_by_file) and stamp each bar with its first
// row. Where nothing trades from the cut on, that row can lie at midnight by chance. Such a stamp names no date, and
// the bar opens with the cut, which can be that very stamp. `opened` has it with the session of that date.
static void open_with_cuts(std::vector<Bar>& opened, const std::vector<Bar>& bars, const SessionDates& days,
                           const Bar* rows, std::size_t count) {
    for (std::size_t i = 0; i < opened.size(); ++i) {
        const auto stamp = bars[i].timestamp;
        const auto* const day = dated_session(days, stamp);
        if (!day || opened[i].timestamp >= day->first) continue;
        const auto* const row = std::lower_bound(rows, rows + count, day->first,
            [](const Bar& one, int64_t at) { return one.timestamp < at; });
        if (row != rows + count && row->timestamp >= stamp) opened[i].timestamp = day->first;
    }
}

// Whether the bars of a file of weeks or months are made of the days on file, each from its stamp up to the next one:
// it opens with the first of these days and closes with the last one.
static bool made_of_days(const std::vector<Bar>& bars, const std::vector<Bar>& days) {
    const auto from = [&](int64_t ms) {
        return std::lower_bound(days.begin(), days.end(), ms,
                                [](const Bar& day, int64_t at) { return day.timestamp < at; });
    };
    int asked = 0, made = 0;
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const Bar& bar = bars[i - 1];
        // The file of days can begin behind this bar or end inside it.
        if (days.empty() || bar.timestamp < days.front().timestamp || bars[i].timestamp > days.back().timestamp)
            continue;
        const auto first = from(bar.timestamp), behind = from(bars[i].timestamp);
        ++asked;
        made += first != behind && first->open == bar.open && behind[-1].close == bar.close;
    }
    return 2 * made > asked;
}

// Whether such bars end in the next week or month of the hours, each with its last day ahead of the next stamp. `days`:
// from when to when each day on file lasts.
static bool end_in_next_period(const std::vector<Bar>& bars, const SessionDates& days, CalendarPeriod unit,
                               const std::string& tz, const std::string& session) {
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto from = [&](int64_t ms) {
        return std::lower_bound(days.begin(), days.end(), ms,
                                [](const auto& day, int64_t at) { return day.first < at; });
    };
    const auto period_of = [&](const SessionDates::value_type& day) {
        return internal::session_period_key(day.second - 1, tz, session, unit);
    };
    int asked = 0, later = 0;
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const auto *const first = from(bars[i - 1].timestamp), *const behind = from(bars[i].timestamp);
        if (first == behind) continue;
        ++asked;
        later += period_of(*first) != period_of(behind[-1]);
    }
    return 2 * later > asked;
}

// Whether the bars of a file hold their rows from the openings on that they have there (`opened`), although it stamps
// them hours later, as at the midnight of another place. Then each opens at the price of the first of these rows. One
// that is stamped where the regular hours open, behind early rows, opens at the price of the row there. The first bars
// for which the two prices differ tell it, if most of them do.
static bool open_ahead_of_stamps(const std::vector<Bar>& bars, const std::vector<Bar>& opened, const Bar* rows,
                                 std::size_t count) {
    constexpr int enough = 20;
    const auto* const end = rows + count;
    const auto from = [end](const Bar* row, int64_t ms) {
        return std::lower_bound(row, end, ms, [](const Bar& one, int64_t at) { return one.timestamp < at; });
    };
    int asked = 0, ahead = 0;
    const auto* row = rows;
    for (std::size_t i = 0; i < opened.size() && asked < enough; ++i) {
        const auto opens = opened[i].timestamp, stamp = bars[i].timestamp;
        if (opens >= stamp) continue;
        const auto* const first = from(row, opens);
        const auto* const at = from(first, stamp);
        if (at == end) break;
        row = first;
        // The data can begin inside a bar.
        if (first == at || (first == rows && first->timestamp > opens) || first->open == at->open) continue;
        ++asked;
        ahead += bars[i].open == first->open;
    }
    return 2 * ahead > asked;
}

// On a chart of hours a stamp can lie in the last hour of a day, as at 13:00 where the day ends at 13:45 and a night
// follows. No row of that day opens from there on. The run has opened such a week or month with that day (`opened`),
// and so it is where the stamps only date whole ones: up to twenty bars tell it, if most of them open at the price of
// a row ahead of the stamp. Else each shows from its stamp on, and so it opens with the next day. Ahead of the rows,
// behind them and in a hole the hours tell whether a row of `seconds` could still open in the day of the stamp.
static void open_behind_stamps(std::vector<Bar>& opened, const std::vector<Bar>& bars, const Bar* rows,
                               std::size_t count, int seconds, const std::string& tz, const std::string& session) {
    constexpr auto day = CalendarPeriod::DAY;
    const NativeDayPartitionScope usual(nullptr);
    const auto* const end = rows + count;
    const auto from = [&](int64_t ms) {
        return std::lower_bound(rows, end, ms, [](const Bar& one, int64_t at) { return one.timestamp < at; });
    };
    const auto in_last_row = [&](int64_t stamp) {
        const internal::TradingCalendarScope by_hours(nullptr, nullptr, nullptr);
        const auto closes = session_period_close_ms(stamp, tz, session, day);
        return session_intraday_bucket_open_ms(closes - 1, seconds, tz, session) < stamp;
    };
    std::vector<std::pair<std::size_t, int64_t>> behind;  // such bars, and where the next day opens
    int asked = 0, own = 0;
    for (std::size_t i = 0; i < opened.size(); ++i) {
        const auto stamp = bars[i].timestamp;
        // A stamp between two sessions stands for the one that opens next, which can have rows ahead of it.
        if (opened[i].timestamp >= stamp || internal::TradingPeriod::only_a_date(stamp, tz)
            || session_covered_instant_ms(stamp, tz, session) != stamp) continue;
        const auto *const first = from(opened[i].timestamp), *const row = from(stamp);
        auto opens = row == end ? stamp : session_period_open_ms(row->timestamp, tz, session, day);
        if (opens < stamp) continue;
        if (first == row || row == end || (i + 1 < opened.size() && opens >= opened[i + 1].timestamp)) {
            if (!in_last_row(stamp)) continue;
            opens = session_covered_instant_ms(session_period_close_ms(stamp, tz, session, day), tz, session);
        } else if (asked < 20) {
            const auto price = bars[i].open;
            const bool its = std::any_of(first, row, [&](const Bar& one) { return one.open == price; });
            // A price of both days tells nothing.
            if (!its || price != row->open) {
                ++asked;
                own += its;
            }
        }
        behind.emplace_back(i, opens);
    }
    if (2 * own > asked) return;
    for (const auto& [at, opens] : behind) opened[at].timestamp = opens;
}

// With which trading day the bars of a file open, by the prices of the run's rows. The clock of another place can have
// written their stamps, so that the run counts them for the day before or behind, or from inside their own one on. Such
// a bar opens at the price of the first row of that other day, and at none of these two: where the run counts it from,
// which is its opening there (`opened`) or its stamp, if the list's days begin with it (`cut`, days_cut_by_file), and
// the row at its stamp. That clock has a summer time of its own, so the bars stamped at one time of the day are asked
// together, up to twenty of them, by the exchange's clock and by UTC: midnight in UTC names a date by itself, and an
// hour beside it doesn't. Most have to say the same, and at least three. On a quiet market days in a row can open at
// one price. So of those that open with the day before the answer also says whether they have all its prices. A short
// run has few weeks or months on file, or one alone, and the clocks can change between them. It needn't be three if
// most of all bars open earlier on the very day of their stamp and have all prices from its opening up to the stamp:
// those of one time of the day or, where no time has three bars, all of them together. One can be stamped at midnight
// in UTC, and the run has it at its opening already.
static std::optional<internal::OtherOpening> opens_elsewhere(
        const std::vector<Bar>& bars, const std::vector<Bar>& opened, const SessionDates* cut, const Bar* rows,
        std::size_t count, const std::string& tz, const std::string& session) {
    constexpr int enough = 20, least = 3;
    struct Told {
        int asked = 0;
        std::array<int, 3> bars{};  // that open with the day before, earlier on the same one, with the next one
        std::array<internal::OtherOpening, 3> first{};
    };
    std::map<std::pair<int, int64_t>, Told> at_time;  // by the minute of the day, on the exchange's clock and by UTC
    int asked = 0, early = 0;  // of all bars, and those that open earlier on the day of their stamp, with its prices
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = rows + count;
    const auto from = [&](int64_t ms) {
        return std::lower_bound(rows, end, ms, [](const Bar& one, int64_t at) { return one.timestamp < at; });
    };
    // The opening tells one trading day from another. A night in front of a weekend can have a date of its own, though
    // Monday's day opens with it.
    const auto opening_of = [&](const Bar& row) {
        return session_period_open_ms(row.timestamp, tz, session, CalendarPeriod::DAY);
    };
    const auto first_of = [&](int64_t opens) {
        return std::partition_point(rows, end, [&](const Bar& row) { return opening_of(row) < opens; });
    };
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto stamp = bars[i].timestamp;
        struct tm local {};
        decompose_ms_local(stamp, tz, local);
        auto& told = at_time[{local.tm_hour * 60 + local.tm_min, stamp % kMsPerDay}];
        if (told.asked == enough) continue;
        const auto* const day = cut ? dated_session(*cut, stamp) : nullptr;
        const auto counted = day && day->first == stamp ? stamp : opened[i].timestamp;
        const auto *const own = from(counted), *const at = from(stamp);
        if (own == end || at == end) break;
        if (own == rows && own->timestamp > counted) continue;  // the data can begin inside the bar
        ++told.asked;
        ++asked;
        const auto has_prices = [&](const Bar* row, const Bar* behind) {
            return std::all_of(row, behind, [&](const Bar& one) {
                return bars[i].low <= one.low && one.high <= bars[i].high;
            });
        };
        if (bars[i].open == at->open) continue;
        if (bars[i].open == own->open) {
            if (own < at && has_prices(own, at)) ++early;
            continue;
        }
        const auto opens = opening_of(*own);
        const auto* const first = first_of(opens);
        const Bar* const others[]{first == rows ? end : first_of(opening_of(first[-1])), first, first_of(opens + 1)};
        const auto opens_with = [&](const Bar* row) { return row != end && row->open == bars[i].open; };
        if (std::count_if(std::begin(others), std::end(others), opens_with) != 1) continue;
        const auto which = static_cast<std::size_t>(
            std::find_if(std::begin(others), std::end(others), opens_with) - std::begin(others));
        auto& found = told.first[which];
        if (!told.bars[which]++) found = {i, opening_of(*others[which]), counted, static_cast<int>(which) - 1, true};
        if (which == 2) continue;
        const bool holds = has_prices(others[which], which ? at : first);
        found.holds = found.holds && holds;
        if (which == 1 && holds) ++early;
    }
    const bool together = 2 * early > asked
        && std::all_of(at_time.begin(), at_time.end(), [](const auto& time) { return time.second.asked < least; });
    std::optional<internal::OtherOpening> found;
    for (const auto& time : at_time)
        for (std::size_t which = 0; which < 3; ++which) {
            const auto& told = time.second;
            const auto& one = told.first[which];
            const bool few = which == 1 && one.holds && (together || 2 * told.bars[which] > asked);
            if ((told.bars[which] >= least || few) && 2 * told.bars[which] > told.asked
                && (!found || one.bar < found->bar)) found = one;
        }
    return found;
}

// The clock of another place can stamp a week or a month on the last date of the one before, while that date still
// trades, as on a Friday at 13:00 ahead of the evening that opens the next week. A short run has fewer of them than
// opens_elsewhere() asks for, but two prices tell it together. Such a bar opens at the first price behind that date,
// and neither at the first one on it nor at that of the row at the stamp. And the bar before closes at the date's last
// price, or with a close of the exchange's own by far nearer to it than to the one ahead of the stamp. Or this bar
// lacks prices that the date has from the stamp on. If most bars with rows on both sides of their stamps say so, every
// bar that is stamped on such a date opens behind it (`opened`): with the day of the next row, or as the hours have it
// if the rows begin or end there.
static bool open_behind_last_dates(std::vector<Bar>& opened, const std::vector<Bar>& bars, CalendarPeriod unit,
                                   const Bar* rows, std::size_t count, const std::string& tz,
                                   const std::string& session) {
    using Days = internal::TradingCalendarScope;
    const Days usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = rows + count;
    const auto from = [&](int64_t ms) {
        return std::lower_bound(rows, end, ms, [](const Bar& one, int64_t at) { return one.timestamp < at; });
    };
    const auto period_of = [&](int64_t ms) { return internal::session_period_key(ms, tz, session, unit); };
    const auto next_by_hours = [&](int64_t ms) {
        auto day = Days::usual_day(ms, tz, session);
        for (int steps = 0; day && !day->trades && steps < 8; ++steps) day = Days::usual_day(day->until, tz, session);
        return day;
    };
    // A longer run has enough of them for opens_elsewhere(). The rows can begin with the bar whose stamp lies ahead of
    // them, and end on the date with the stamp of the next one.
    constexpr std::ptrdiff_t few = 12;
    const auto first = std::lower_bound(bars.begin(), bars.end(), rows->timestamp,
                                        [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
    const auto last = std::upper_bound(first, bars.end(), end[-1].timestamp,
                                       [](int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
    if (last - first > few) return false;
    const auto stop = static_cast<std::size_t>(last - bars.begin()) + (last != bars.end());
    std::vector<std::pair<std::size_t, int64_t>> behind;  // such bars, and where they open
    int asked = 0, told = 0;
    for (auto i = static_cast<std::size_t>(first - bars.begin()) - (first != bars.begin()); i < stop; ++i) {
        const Bar& bar = bars[i];
        const auto stamp = bar.timestamp;
        const auto held = Days::usual_day(stamp, tz, session);
        if (!held || !held->trades || held->close <= stamp || internal::TradingPeriod::only_a_date(stamp, tz)
            || (!opened.empty() && opened[i].timestamp > stamp)) continue;
        const auto *const at = from(stamp), *const next = from(held->close);
        auto day = next == end ? std::nullopt : Days::usual_day(next->timestamp, tz, session);
        if (next == rows || next == end)
            if (const auto usually = next_by_hours(held->until); usually && (!day || usually->from < day->from))
                day = usually;
        if (!day || period_of(day->from) == period_of(stamp)
            || (i + 1 < bars.size() && day->from >= bars[i + 1].timestamp)) continue;
        behind.emplace_back(i, day->from);
        if (at == rows || at == next || next == end) continue;
        ++asked;
        const auto apart = [&](const Bar& row) { return std::abs(bars[i - 1].close - row.close); };
        const bool closes_there = i > 0 && 2 * apart(next[-1]) < apart(at[-1]);
        const bool holds = std::all_of(at, next, [&](const Bar& one) {
            return bar.low <= one.low && one.high <= bar.high;
        });
        told += bar.open == next->open && bar.open != at->open && bar.open != from(held->from)->open
            && (closes_there || !holds);
    }
    if (2 * told <= asked) return false;
    if (opened.empty()) opened = bars;
    for (const auto& [at, opens] : behind) opened[at].timestamp = opens;
    return true;
}

// A night apart from the day counts for the next date that trades by day, and by the rows a week or a month opens with
// the one in front of days off that nobody told. The exchange can have such a night as a day of its own all the same,
// as in front of days off that fill a week. Then the week or the month before goes on over it. Whole days on file say
// so. Without them the prices do: this bar opens with the first row of the night, or with the first one by day. Where
// both have its price or none has, the bar before tells it, if it closes with one of the two days. That one lasts up to
// the last row of the night then, and this one opens where the file stamps it (`opened`) and lasts up to its own last
// row. Gives these bars, null for none. The hours don't end them, and neither do the days that the rows show.
static std::shared_ptr<const SessionDates> periods_beside_nights_alone(
        std::vector<Bar>& opened, const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* rows,
        std::size_t count, const std::string& timeframe, const std::string& tz, const std::string& session) {
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = rows + count;
    const auto from = [&](int64_t ms) {
        return std::lower_bound(rows, end, ms, [](const Bar& one, int64_t at) { return one.timestamp < at; });
    };
    const auto night_of = [&](const Bar& row) { return internal::night_opening(row.timestamp, tz, session); };
    const auto date_of = [&](const Bar& row) {
        return internal::session_period_key(row.timestamp, tz, session, CalendarPeriod::DAY);
    };
    const auto opening = [&](std::size_t i) { return (opened.empty() ? bars : opened)[i].timestamp; };
    std::vector<std::size_t> behind;  // the bars that open behind such a night
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const auto* const day = from(bars[i].timestamp);
        if (day == rows || day == end || night_of(*day)) continue;
        const Bar& last = day[-1];
        const auto night = night_of(last);
        if (!night || date_of(last) == date_of(*day)) continue;  // nearly every one opens with its own night
        const auto* const first = from(*night);
        const bool by_day = bars[i].open == day->open, by_night = bars[i].open == first->open;
        const double closed = bars[i - 1].close;
        const bool alone = by_day != by_night ? by_day
            : first != rows && closed == last.close && closed != first[-1].close;
        if (!alone) continue;
        if (opening(i) <= last.timestamp) opened[i].timestamp = bars[i].timestamp;
        behind.push_back(i);
    }
    SessionDates::Values periods;
    const auto add = [&](std::size_t i) {
        const auto opens = opening(i);
        const auto* const first = from(opens);
        if (first == end || (!periods.empty() && periods.back().first == opens)) return;
        const auto ends = i + 1 < bars.size() ? opening(i + 1)
                                              : session_period_close_ms(first->timestamp, tz, session, unit);
        const auto* const next = from(ends);
        if (first == next) return;
        auto until = timeframe_time_close(next[-1].timestamp, timeframe, "", "", timeframe, tz, session);
        if (is_na(until)) until = next[-1].timestamp + 1;
        // The data can end inside this bar.
        if (next == end)
            until = std::max(until, session_period_last_traded_close_ms(first->timestamp, tz, session, unit));
        periods.emplace_back(opens, until);
    };
    for (const auto i : behind) {
        add(i - 1);
        add(i);
    }
    return periods.empty() ? nullptr : std::make_shared<const SessionDates>(std::move(periods));
}

// The first stamp of a file at which nothing tells which rows the bar holds, as beside the prices of another source.
// Such a stamp can stand for other rows than the run gives the bar. It lies inside a day, a week or a month, and the
// midnight of another place can cut the file there. Or it lies ahead of its session at an hour at which a place in the
// east has the midnight of the next date, as Sydney has at 8:00 in New York, and it can name that date. One on a Friday
// says that it doesn't. Nearly every place has its midnight on a whole hour by UTC, and regular hours often open inside
// the extended ones at half past, or where the run knows it. A bar tells its rows if it opens at the price of the row
// at its stamp, if it opens or closes with its own date or with the next one, or if it has the volume of its own. Bars
// are asked until those that tell it or the others are ahead by a week of days. With fewer of them beside the rows none
// of the stamps may be an opening. `inside_dates`: whether file_cut has met a stamp inside a date. Without one the
// first week of the file shows whether its stamps can name the next dates.
static std::optional<int64_t> untold_stamp(const std::vector<Bar>& bars, const std::vector<Bar>& opened,
                                           CalendarPeriod unit, bool inside_dates, const Bar* rows, std::size_t count,
                                           const SymInfo& symbol) {
    using Period = internal::TradingPeriod;
    constexpr auto day = CalendarPeriod::DAY;
    constexpr int64_t hour = kMsPerDay / 24;
    constexpr int week = 5;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto opens_before = [](const Bar& one, int64_t at) { return one.timestamp < at; };
    const auto* const end = rows + count;
    const auto from = [&](int64_t ms) { return std::lower_bound(rows, end, ms, opens_before); };
    const auto period_of = [&](int64_t ms, CalendarPeriod of) {
        return internal::session_period_key(ms, tz, session, of);
    };
    // The first row behind the day, the week or the month of this one.
    const auto behind = [&](const Bar* row) {
        const auto own = period_of(row->timestamp, unit);
        return std::partition_point(row, end, [&](const Bar& later) {
            return period_of(later.timestamp, unit) <= own;
        });
    };
    int asked = 0, told = 0, openings = 0, passed = 0;
    std::optional<int64_t> first;
    auto i = static_cast<std::size_t>(
        std::lower_bound(bars.begin(), bars.end(), rows->timestamp, opens_before) - bars.begin());
    for (const auto until = std::min(bars.size(), i + 366); i < until; ++i) {
        const Bar& bar = bars[i];
        const auto stamp = bar.timestamp;
        const auto* const at = from(stamp);
        if (at == end) break;
        const auto opens_with = [&](const std::string& hours) {
            return session_period_open_ms(stamp, tz, hours, day) == stamp;
        };
        const bool opening = opens_with(session)
            || (!symbol.regular_hours.empty() && opens_with(symbol.regular_hours));
        openings += opening;
        const auto opens = session_period_open_ms(at->timestamp, tz, session, unit);
        const auto date = period_of(at->timestamp, day);
        const bool inside = at != rows && at[-1].timestamp >= opens;
        const bool ahead = !inside && unit == day && (stamp + 14 * hour) / kMsPerDay > date;
        // The run can have moved the bar to the next date by the weekdays of the stamps (opened_rows). And the data can
        // begin inside its day, week or month, whose first price isn't known then.
        if (opening || stamp % hour != 0 || !(inside || ahead) || opened[i].timestamp > at->timestamp
            || opens < rows->timestamp) {
            if (!inside_dates && !asked && ++passed == week) return std::nullopt;
            continue;
        }
        if (ahead && Period::extra_day(date + 1, tz, session) != Period::ExtraDay::none) return std::nullopt;
        const auto tells = [&] {
            const auto* const own = from(opens);
            if (bar.open == at->open || bar.open == own->open) return true;
            const auto* const next = behind(at);
            if (bar.close == next[-1].close) return true;
            if (next != end && (bar.open == next->open || bar.close == behind(next)[-1].close)) return true;
            double volume = 0;
            for (const auto* row = own; row != next; ++row) volume += row->volume;
            // A sum of fractions can differ in its last digits.
            return volume > 0 && std::abs(bar.volume - volume) <= 1e-9 * volume;
        };
        ++asked;
        if (tells()) ++told;
        else if (!first) first = stamp;
        if (std::abs(asked - 2 * told) == week) break;
    }
    const int more = asked - 2 * told;  // so many more tell nothing
    return more == week || (more > 0 && !openings) ? first : std::nullopt;
}

// The first stamp at which a file is cut by its volumes, whatever its openings and its closes say: these can be the
// exchange's own, as from its auctions. A bar has the volume, the high and the low of the rows up to the next stamp
// then, and those of its whole day, week or month are others. More than half of the first ten have to show it. The data
// can end inside the last bar, so that one isn't asked.
static std::optional<int64_t> cut_by_volumes(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* rows,
                                             std::size_t count, const SymInfo& symbol) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto opens_before = [](const Bar& one, int64_t at) { return one.timestamp < at; };
    const auto* const end = rows + count;
    const auto from = [&](int64_t ms) { return std::lower_bound(rows, end, ms, opens_before); };
    const auto has = [](const Bar& bar, const Bar* first, const Bar* behind) {
        double high = std::max(bar.open, bar.close), low = std::min(bar.open, bar.close), volume = 0;
        for (const auto* row = first; row != behind; ++row) {
            high = std::max(high, row->high);
            low = std::min(low, row->low);
            volume += row->volume;
        }
        // A sum of fractions can differ in its last digits.
        return volume > 0 && bar.high == high && bar.low == low && std::abs(bar.volume - volume) <= 1e-9 * volume;
    };
    // A bar that ends where a date opens isn't cut there, be it by the hours or by an entry of the run. But a date of
    // which nobody has told the run can be among its rows.
    const auto opens_by_hours = [&](int64_t stamp) {
        return session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY) == stamp;
    };
    const auto opens_by_entry = [&](int64_t stamp) {
        const internal::TradingCalendarScope lists(nullptr, nullptr, &symbol);
        const auto own = internal::TradingCalendarScope::corrected_day(stamp, tz, session);
        return own && own->bounds.open == stamp;
    };
    int asked = 0, cut = 0;
    std::optional<int64_t> first;
    auto i = static_cast<std::size_t>(
        std::lower_bound(bars.begin(), bars.end(), rows->timestamp, opens_before) - bars.begin());
    for (const auto until = std::min(bars.size(), i + 60); i + 1 < until && asked < 10; ++i) {
        const auto stamp = bars[i].timestamp;
        // Nearly every file stamps its bars where the hours open.
        if (opens_by_hours(stamp)) continue;
        const auto *const at = from(stamp), *const next = from(bars[i + 1].timestamp);
        if (next == end) break;
        if (at == next || opens_by_hours(bars[i + 1].timestamp) || opens_by_entry(bars[i + 1].timestamp)) continue;
        ++asked;
        if (!has(bars[i], at, next)) continue;
        const auto own = internal::session_period_key(at->timestamp, tz, session, unit);
        const auto* const behind = std::partition_point(at, end, [&](const Bar& later) {
            return internal::session_period_key(later.timestamp, tz, session, unit) <= own;
        });
        if (has(bars[i], from(session_period_open_ms(at->timestamp, tz, session, unit)), behind)) continue;
        ++cut;
        if (!first) first = stamp;
    }
    return 2 * cut > asked ? first : std::nullopt;
}

// Weeks or months of a file that end at their stamps have opened by the usual hours (`opened`). But the night in front
// of a day off opens the date behind it and trades ahead of that. So the first of the run's rows from the stamp of the
// bar before on opens the next one, if it is of its dates. By the usual hours it can still count for the bar before.
// That one is over at its stamp, so the file says that this date was off. A date that the hours leave out, such as a
// Saturday, stays in its own week.
static void open_with_first_rows(std::vector<Bar>& opened, const std::vector<Bar>& file, CalendarPeriod unit,
                                 const internal::LongerBars& rows, const std::string& tz,
                                 const std::string& session) {
    const auto period = [&](int64_t date) { return internal::joined_period(date, unit, 1).first; };
    const auto ends_in = [&](const Bar& bar) {
        return period(internal::session_period_key(bar.timestamp - 1, tz, session, CalendarPeriod::DAY));
    };
    const auto opening = [&](const Bar& one) {
        return internal::TradingPeriod::row_instant(one.timestamp, rows.unit, tz, session, rows.stamps);
    };
    const Bar *row = rows.bars, *const end = rows.bars + rows.count;
    for (std::size_t i = 1; i < opened.size(); ++i) {
        row = std::lower_bound(row, end, file[i - 1].timestamp,
                               [](const Bar& one, int64_t at) { return one.timestamp < at; });
        // One that is stamped at its own close has opened ahead of that stamp. Then it is the bar before's last one.
        while (row != end && opening(*row) < file[i - 1].timestamp) ++row;
        if (row == end) return;
        const auto opens = opening(*row);
        if (opens >= opened[i].timestamp) continue;
        const auto its = period(internal::TradingPeriod::row_date(row->timestamp, rows.unit, tz, session, rows.stamps));
        const auto day = internal::TradingCalendarScope::usual_day(opens, tz, session);
        if (its == ends_in(file[i]) || (its == ends_in(file[i - 1]) && day && day->trades))
            opened[i].timestamp = opens;
    }
}

// A chart bar of weeks or months can end between a holiday and the day that holds it on file. The bar of that day would
// come with the earlier chart bar if it opened with the holiday, so the holiday is a day of its own there. A date
// without any bar on file stays in the day before it.
static void leave_with_chart_bars(internal::SessionsWithoutBar& found, CalendarPeriod chart, const SymInfo& symbol) {
    const NativeDayPartitionScope by_hours(nullptr);
    const auto bar_of = [&](int64_t ms) {
        return internal::session_period_key(ms, symbol.timezone, symbol.session, chart);
    };
    auto& joined = found.joined;
    const auto apart = std::stable_partition(joined.begin(), joined.end(), [&](const auto& one) {
        return bar_of(one.opens) == bar_of(one.date_opens);
    });
    found.alone.clear();
    for (auto one = apart; one != joined.end(); ++one) found.alone.push_back(one->opens);
    joined.erase(apart, joined.end());
}

internal::FinerBars BacktestEngine::finest_rows(const Bar* rows, int n) const {
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (calendar_period_for(input_tf_) != CalendarPeriod::NONE && source_aux_security_feed_enabled()) {
        source_aux_security_input_view(rows, n);
        return internal::finer_bars(rows, static_cast<std::size_t>(std::max(n, 0)), security_input_tf_, tz, session);
    }
#endif
    auto finer = internal::finer_bars(rows, static_cast<std::size_t>(std::max(n, 0)), input_tf_, tz, session);
    if (finer.bars && !finer.ms)
        finer.stamps = NativeExecutionConsumer::bound(*this).read_row_stamps(rows).value_or(finer.stamps);
    return finer;
}

// Whether the list of days off names the date of the usual hours around `ms`. It no longer names one that trades and
// has a bar of its own on file (TradingCalendarScope::drop_days_on_file).
static bool listed_as_off(int64_t ms, const SymInfo& symbol) {
    const auto day = internal::TradingCalendarScope::usual_day(ms, symbol.timezone, symbol.session);
    if (!day) return false;
    const auto date = native_calendar::native_civil_date(
        internal::session_trading_date(day->close, symbol.timezone, symbol.session));
    const auto& off = symbol.session_holidays;
    return std::find(off.begin(), off.end(), date.year * 10000 + date.month * 100 + date.day) != off.end();
}

// A file of days can stamp them at closes, or with their dates alone. The text of several entries says nothing of a
// date that it leaves out, such as a Saturday, and gives its bar the opening of the next one that it names. The list of
// trading days (trading_day.hpp) knows by the file that the date trades, and that the next one opens behind it.
static void open_left_out_dates(const std::vector<Bar>& bars, std::vector<Bar>& opened, internal::RowStamps how,
                                const internal::FinerBars& rows, const SymInfo& symbol, const std::string& directory) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !hours->dated()) return;
    internal::EarlyOpenings files;
    files.days_on_file.push_back(internal::days_on_file(
        bars.data(), bars.size(), opened.empty() ? bars.data() : opened.data(), how, internal::FileCut::none, rows, tz,
        session, directory));
    const auto& file = files.days_on_file.front();
    if (!file || file->all_named || (!file->dates && how == internal::RowStamps::plain)) return;
    internal::RowsOfRun shown;
    if (rows.bars) shown.take_history(rows.bars, rows.count, rows.ms);
    const internal::TradingCalendarScope known(nullptr, nullptr, &symbol, &files, nullptr, nullptr, nullptr, nullptr,
                                               nullptr, false, nullptr, &shown);
    bool behind = false;  // whether the bar before is that of such a date
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto stamp = (*file->stamps)[i];
        // A bar with a date that the hours name, behind another one of those, has its opening already.
        if (file->dates && !behind && internal::named_by_hours(stamp, tz, session)) continue;
        const auto day = file->dates ? internal::trading_day_of(stamp, tz, session)
                                     : internal::trading_day_of_row(stamp, how, tz, session);
        const bool left_out = day && day->by == internal::TradingDay::By::file
            && !internal::named_by_hours(day->date, tz, session);
        if (day && (left_out || behind)) {
            if (opened.empty()) opened = bars;
            opened[i].timestamp = day->opens;
        }
        behind = left_out;
    }
}

// Whether the exchange's weeks begin inside those of the calendar, right behind the weekend that the hours have there:
// on a Sunday, where a market trades from then to Thursday. No week of the calendar ends one of them. Hours that leave
// out Saturday and Sunday have no such weekend, and hardly anything is asked of them.
static bool begin_inside_weeks(const std::vector<Bar>& weeks, const std::string& tz, const std::string& session) {
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto week_of = [](int64_t date) { return internal::joined_period(date, CalendarPeriod::WEEK, 1); };
    const auto trades_at_weekends = [&](const Bar& week) {
        const auto sunday = week_of(week.timestamp / kMsPerDay).last;  // some weekend beside it
        return internal::named_by_hours(sunday, tz, session) || internal::named_by_hours(sunday - 1, tz, session);
    };
    if (weeks.empty() || (!trades_at_weekends(weeks.front()) && !trades_at_weekends(weeks.back()))) return false;
    return std::any_of(weeks.begin(), weeks.end(), [&](const Bar& week) {
        const auto day = internal::trading_day_of_row(week.timestamp, internal::RowStamps::plain, tz, session);
        const auto before = day ? internal::trading_day_before(day->date, tz, session) : std::nullopt;
        return before && before->date + 1 < day->date && week_of(day->date).first <= before->date;
    });
}

void BacktestEngine::open_native_feeds(const Bar* rows, int n, bool carry_on, bool at_openings) {
    const auto row_unit = calendar_period_for(input_tf_);
    for (auto& feed : native_security_feeds_) feed.take_given_stamps();
    // Rows that came in with the end of their bars for a stamp are read at their openings, and so is a file beside
    // them that stamps its bars alike. Beside shorter rows the prices of these tell whether a file does.
    const auto& run = NativeExecutionConsumer::bound(*this);
    const bool rows_end = run.rows_end_at_stamps();
    // Whether these rows still lie there. Mostly they come here at their openings.
    const bool ended = rows_end && run.read_row_stamps(rows) == internal::RowStamps::own_close;
    // Beside weeks or months that have left their stamps a bar of the file opens with the trading of its date, too, as
    // it does in a file of dates.
    const bool rows_moved = run.rows_before_openings(rows) || run.rows_moved_to_openings();
    auto finer = finest_rows(rows, n);
    // Round the clock no stamp tells whether a bar ends there. Beside rows of more than a day the exchange's days do.
    const bool of_weeks = row_unit >= CalendarPeriod::WEEK;
    const bool several_days = row_unit == CalendarPeriod::DAY && tf_multiplier(input_tf_) > 1;
    const auto* const hours = at_openings && (of_weeks || several_days)
        ? native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone) : nullptr;
    const bool all_day = hours && hours->all_day(), by_prices = all_day && of_weeks;
    internal::FinerBars own_days;
    if (all_day && !finer.bars && rows && n > 0)
        for (const auto& feed : native_security_feeds_)
            if (internal::native_feed_period(feed.tf) == internal::daily_feed_period && !feed.bars.empty())
                own_days = internal::days_beside_longer_rows(feed.bars, {rows, static_cast<std::size_t>(n), row_unit},
                                                             syminfo_.timezone, syminfo_.session);
    if (of_weeks && own_days.bars) finer = own_days;
    // The days that a file can cut: those of the list, or without one those on which the rows trade.
    std::optional<SessionDates> traded;
    const auto days = [&]() -> const SessionDates& {
        if (!daily_stamp_calendar_.empty()) return daily_stamp_calendar_;
        const NativeDayPartitionScope by_hours(nullptr);
        if (!traded) traded = internal::days_with_bars(finer, syminfo_.timezone, syminfo_.session);
        return *traded;
    };
    // The exchange's bars can end at their stamps also beside days, weeks or months that have the stamps of their
    // openings. The prices of these tell which of the two a bar at a close is. Days beside days have another way
    // (stamped_as_rows), and bars of the chart's own length stay with their stamps. Weeks and months of that length are
    // asked all the same, for a last close can lie inside the chart bar before (behind_closes). Beside rows that came
    // in with the end of each bar for its stamp a file that looks alike does so, too, unless their prices show the last
    // closes in front of its bars.
    const auto told_by_rows = [&](const NativeSecurityFeed& feed, const internal::FinerBars& prices) {
        const auto unit = calendar_period_for(feed.tf);
        const bool of_length = unit != row_unit
            || (unit >= CalendarPeriod::WEEK && internal::same_timeframe(feed.tf, input_tf_));
        const bool asked = at_openings && rows && n > 0 && (rows_end || (of_length && tf_multiplier(feed.tf) == 1));
        const auto told = !asked ? internal::RowStamps::plain
            : internal::told_by_rows(
                   feed.bars, unit,
                   internal::LongerBars{rows, static_cast<std::size_t>(n), row_unit,
                                        run.read_row_stamps(rows).value_or(internal::RowStamps::plain)},
                   prices, syminfo_.timezone, syminfo_.session);
        return rows_end && told == internal::RowStamps::plain ? internal::RowStamps::own_close : told;
    };
    const std::vector<Bar>* daily = nullptr;  // the exchange's daily bars, where they open
    const NativeSecurityFeed* filed = nullptr;       // their file
    const NativeSecurityFeed* daily_file = nullptr;  // the same, if the hours don't date its days
    // A chart of weeks or months ends with some holidays, and a bar of the exchange that opens with such a session
    // would come with it. So there a day opens only with a holiday of the same chart bar (leave_with_chart_bars), and
    // nothing else moves a week or a month on file from where the hours open it.
    const bool below_weeks = calendar_period_for(script_tf_) < CalendarPeriod::WEEK;
    // The exchange's own files agree: a week or a month opens with the first of its days. Where the bars aren't stamped
    // at their closes, both have the same stamp, and the day shows the opening behind days off that nobody told.
    // Otherwise the first day is the one whose stamp comes next behind the opening. It can have opened ahead of that,
    // with the session of a holiday that counts for it (sessions_without_bar). Only a bar that is stamped where it
    // opens says itself that it doesn't. Where the hours leave no close between two days, the day alone shows such a
    // session. A date in front of that day for which the file has no bar is in the week or the month, too, and the one
    // before is over by then.
    const auto open_with_days = [&](NativeSecurityFeed& feed) {
        if (!daily_file || daily_file->cut != internal::FileCut::none) return;
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const NativeDayPartitionScope by_hours(nullptr);
        const auto& stamped = daily_file->bars;
        const auto& joined = daily_file->joined;
        const auto& alone = daily_file->alone;
        const bool meet = days_meet();
        const auto first_from = [&](int64_t ms) {
            return static_cast<std::size_t>(std::lower_bound(stamped.begin(), stamped.end(), ms,
                [](const Bar& bar, int64_t at) { return bar.timestamp < at; }) - stamped.begin());
        };
        const auto holds_holiday = [&](std::size_t day) {
            return std::any_of(joined.begin(), joined.end(), [day](const auto& one) { return one.bar == day; });
        };
        const auto period_of = [&](int64_t ms) {
            return internal::session_period_key(ms, tz, session, calendar_period_for(feed.tf));
        };
        // A bar can be stamped on the date before its own one, and open ahead of that, too.
        const auto period_of_bar = [&](int64_t stamp, int64_t opens) {
            const auto close = internal::TradingPeriod::close_of_date(feed.ends_at_stamps ? stamp - 1 : stamp, tz,
                                                                      session);
            return close ? std::max(period_of(*close - 1), period_of(opens)) : period_of(opens);
        };
        auto opened = feed.rows();
        bool moved = false;
        for (std::size_t i = 0; i < opened.size(); ++i) {
            const auto stamp = feed.bars[i].timestamp, opens = opened[i].timestamp;
            if (feed.ends_at_stamps && opens == stamp) continue;  // nothing has shown its opening
            const bool by_stamp = !internal::stamp_names_date(stamp, opens, feed.ends_at_stamps, tz, session);
            auto day = first_from(stamp);
            const bool same = !feed.ends_at_stamps && !daily_file->ends_at_stamps && day < stamped.size()
                && stamped[day].timestamp == stamp;
            // Round the clock the day before closes at this opening.
            if (!same) day = first_from(daily_file->ends_at_stamps ? opens + 1 : opens);
            auto first = opens;
            if (day < stamped.size()) {
                const auto with_day = (*daily)[day].timestamp;
                const bool holiday = holds_holiday(day);
                // A day that trades in its evening alone opens at its stamp, behind the close of the hours. By these a
                // week or a month with the same stamp would open with the next day.
                const bool there = with_day == stamp;
                const bool with_it = with_day > opens ? same && below_weeks : !by_stamp || (same && (holiday || there));
                if (with_it && ((!meet && below_weeks) || holiday)) first = with_day;
            }
            // The list can open the first day of this bar behind the session of a holiday that it leaves out. The
            // exchange's own day can begin with that session. Then none on file opens with the listed one. A stamp in
            // that session stands for this day, too.
            const auto& list = daily_stamp_calendar_;
            const auto* const listed = std::upper_bound(list.begin(), list.end(), opens,
                [](int64_t ms, const auto& one) { return ms < one.second; });
            if (first == opens && day > 0 && listed != list.end() && !(by_stamp && listed->first <= opens)
                && (day == stamped.size() || listed->second <= (*daily)[day].timestamp)) {
                const auto holds = (*daily)[day - 1].timestamp;
                const bool behind = listed == list.begin() || listed[-1].second <= holds;
                if (behind && holds < opens) first = holds;
            }
            if (!alone.empty()) {
                const auto its = period_of_bar(stamp, first);
                auto before = std::lower_bound(alone.begin(), alone.end(), first);
                while (before != alone.begin() && period_of(before[-1]) == its) first = *--before;
            }
            if (first == opens || (i > 0 && first <= opened[i - 1].timestamp)
                || (i + 1 < opened.size() && first >= opened[i + 1].timestamp)) continue;
            opened[i].timestamp = first;
            moved = true;
        }
        if (moved) feed.opened = std::move(opened);
    };
    const auto lay = [&](NativeSecurityFeed& feed) {
        feed.opened.clear();
        feed.priced.clear();
        feed.joined.clear();
        feed.alone.clear();
        feed.behind_days_off.clear();
        feed.days_of_weeks.reset();
        feed.cut_days.reset();
        feed.over_listed.reset();
        feed.behind.clear();
        feed.beside.reset();
        feed.times.reset();
        feed.dated_by_rows = false;
        feed.with_next_row.clear();
        feed.cut = internal::FileCut::none;
        feed.cut_stamp = 0;
        feed.on_file.reset();
        feed.own_periods.reset();
        feed.first_rows.clear();
        feed.rows_from = rows && n > 0 ? rows->timestamp : std::numeric_limits<int64_t>::max();
        feed.days_by_hours = false;
        feed.ahead_of_stamps = false;
        feed.elsewhere.reset();
        const auto unit = calendar_period_for(feed.tf);
        if (unit == CalendarPeriod::NONE) return;
        // Only rows of one week or one month each can make several of them in place of the days.
        feed.short_days_end_rows = unit == CalendarPeriod::DAY && row_unit >= CalendarPeriod::WEEK
            && tf_multiplier(input_tf_) == 1
            && internal::rows_end_with_short_days(rows, static_cast<std::size_t>(std::max(n, 0)), row_unit, feed.bars,
                                                  syminfo_.timezone, syminfo_.session);
        // Days from which the run joins its chart have left their stamps, and only these tell it of the file's bars.
        if (unit >= CalendarPeriod::WEEK && run.days_laid_by_date())
            feed.short_days_end_rows = internal::rows_end_with_short_days(
                feed.bars.data(), feed.bars.size(), unit, run.days_by_date(), syminfo_.timezone, syminfo_.session);
        // The rows don't show how many days, weeks or months a bar of several of them has.
        const auto frame = native_calendar::parse_timeframe(feed.tf);
        const auto prices = frame && frame->count() == 1 ? finer : internal::FinerBars{};
        const bool by_days = several_days && own_days.bars && frame && frame->count() == 1;
        const auto how = row_unit == CalendarPeriod::NONE
            ? internal::told_by_shorter_rows(feed.bars, unit, prices, syminfo_.timezone, syminfo_.session)
            : internal::row_stamps(feed.bars.data(), feed.bars.size(), unit, syminfo_.timezone, syminfo_.session,
                                   by_days ? own_days : prices);
        // The stamps alone don't tell a file of own closes from one of last closes.
        const bool ask_rows = how == internal::RowStamps::own_close && !by_prices && !by_days
            && row_unit != CalendarPeriod::NONE;
        const auto told = ask_rows ? told_by_rows(feed, prices) : how;
        const bool own_length = ask_rows && !rows_end && unit == row_unit;
        feed.ends_at_stamps = told == internal::RowStamps::own_close && !own_length;
        // Beside days the prices tell it of a file of the rows' own length without a look at these rows.
        feed.behind_closes = (ask_rows || (!rows_end && unit == row_unit)) && row_unit >= CalendarPeriod::WEEK
            && told == internal::RowStamps::last_close;
        // A bar that ends at its stamp doesn't last from there on.
        if (row_unit == CalendarPeriod::NONE && how != internal::RowStamps::own_close && days_meet())
            feed.cut_days = internal::days_cut_by_file(days(), feed.bars, unit, prices, syminfo_.timezone,
                                                       syminfo_.session);
        bool by_stamps = false;  // whether each bar lasts to the next stamp, whatever date the hours give its own one
        const auto own_weeks = [&] {  // so do weeks that the calendar doesn't end
            return unit == CalendarPeriod::WEEK && prices.bars && how != internal::RowStamps::own_close && !days_meet()
                && begin_inside_weeks(feed.bars, syminfo_.timezone, syminfo_.session);
        };
        bool own_prices = false;  // whether such weeks or months have the highs and the lows of the run's days
        std::shared_ptr<const SessionDates> nights;  // the bars of a week or a month beside a night alone
        if (row_unit == CalendarPeriod::NONE) {
            feed.opened = internal::opened_rows(feed.bars, unit, syminfo_.timezone, syminfo_.session,
                                                daily_stamp_calendar_, rows, n, report_scratch_directory(), how, daily);
            auto cut = opened_at_stamps(feed.opened, feed.bars, rows, static_cast<std::size_t>(std::max(n, 0)),
                                        days_meet(), syminfo_.timezone, syminfo_.session);
            feed.cut = internal::file_cut(cut.empty() ? feed.bars : cut, unit, rows,
                                          static_cast<std::size_t>(std::max(n, 0)), syminfo_.timezone,
                                          syminfo_.session, daily_stamp_calendar_, feed.cut_stamp);
            // Few weeks or months have a stamp inside a date, and without the volumes their prices don't tell the cut
            // then. Those of the days on file do, where the bars are made of these days. So they do where every stamp
            // of a week lies between two sessions, as on a Monday ahead of its evening, and the bar ends with the next
            // Monday.
            const auto end_later = [&] {
                return prices.bars && how != internal::RowStamps::own_close && unit > CalendarPeriod::DAY
                    && filed->own_periods && end_in_next_period(feed.bars, *filed->own_periods, unit,
                                                                syminfo_.timezone, syminfo_.session);
            };
            if (feed.cut == internal::FileCut::none && filed && (feed.cut_stamp || end_later())
                && made_of_days(feed.bars, filed->bars)) feed.cut = filed->cut;
            // Nor do the volumes of another source, or any where the stamps lie in the last hour of a day and no row
            // of that day opens behind them. But the rows show whether the bars meet at their stamps.
            if (feed.cut == internal::FileCut::none && (feed.cut_stamp || prices.bars)
                && internal::meet_at_stamps(feed.bars, unit, rows, static_cast<std::size_t>(std::max(n, 0)),
                                            syminfo_.timezone, syminfo_.session, &feed.cut_stamp))
                feed.cut = internal::FileCut::at_stamps;
            // Without a close between two days that of a day can hold most of the date with its stamp. Then it is that
            // date's. A stamp at midnight only names a date and ends no other one (days_cut_by_file). One time by UTC
            // can be such a midnight in winter alone, or in summer alone, and it cuts the file all the year. So does
            // the midnight of a place that changes its clocks: London's is 23:00 by UTC in summer and 00:00 in winter.
            // Rows trade between the two times then. Behind a hole in the rows the first one of a day can lie at
            // midnight by chance, and such a stamp shows no cut there.
            const auto cuts_at_midnight = [&](const Bar& bar) {
                const auto stamp = bar.timestamp, later = (stamp - feed.cut_stamp) % kMsPerDay;
                if (!internal::TradingPeriod::only_a_date(stamp, syminfo_.timezone)) return false;
                if (later <= 0) return later == 0;
                const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
                const NativeDayPartitionScope by_hours(nullptr);
                const auto opens = session_period_open_ms(stamp, syminfo_.timezone, syminfo_.session,
                                                          CalendarPeriod::DAY);
                const auto* const row = std::lower_bound(rows, rows + n, std::max(opens, stamp - later),
                    [](const Bar& one, int64_t at) { return one.timestamp < at; });
                return row != rows + n && row->timestamp < stamp;
            };
            const bool at_midnight = feed.cut == internal::FileCut::at_stamps
                && std::any_of(feed.bars.begin(), feed.bars.end(), cuts_at_midnight);
            // Nor does a date hold two of these bars. A file can have a short one for what trades ahead of its cut, as
            // on the evening of a Sunday or where the data begin, and the next one opens in the same session. On a
            // chart of hours each lasts by its stamp then, too. On one of days the two are one bar (feed_own_periods).
            const auto two_in_one_session = [&] {
                const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
                const NativeDayPartitionScope by_hours(nullptr);
                const auto& opened = cut.empty() ? feed.bars : cut;
                const auto next_shares = [&](const Bar& bar, const Bar& next) {
                    return next.timestamp - bar.timestamp < kMsPerDay
                        && session_period_open_ms(next.timestamp, syminfo_.timezone, syminfo_.session,
                                                  CalendarPeriod::DAY) <= bar.timestamp;
                };
                return calendar_period_for(script_tf_) == CalendarPeriod::NONE
                    && std::adjacent_find(opened.begin(), opened.end(), next_shares) != opened.end();
            };
            by_stamps = prices.bars && how != internal::RowStamps::own_close
                && feed.cut == internal::FileCut::at_stamps
                && !(unit == CalendarPeriod::DAY && days_meet() && !at_midnight && !two_in_one_session()
                     && internal::hold_dates_of_stamps(feed.bars, prices, syminfo_.timezone, syminfo_.session));
            if (by_stamps) {
                feed.opened = std::move(cut);
                feed.cut_days.reset();
            } else if (unit > CalendarPeriod::DAY && how != internal::RowStamps::own_close && n > 0) {
                open_behind_stamps(feed.opened, feed.bars, rows, static_cast<std::size_t>(n), tf_to_seconds(input_tf_),
                                   syminfo_.timezone, syminfo_.session);
            } else if (unit == CalendarPeriod::DAY && feed.cut_days) {
                open_with_cuts(feed.opened, feed.bars, *feed.cut_days, rows, static_cast<std::size_t>(std::max(n, 0)));
            }
            feed.days_by_hours = by_stamps && (!days_meet() || at_midnight);
            by_stamps = by_stamps || (feed.cut == internal::FileCut::none && own_weeks());
            // The list of all trading days knows each date that trades. Without it the rows and the file show those
            // that have no bar. The bars of a file with such a cut hold other rows than those of the dates that they
            // name.
            const bool uncut = feed.cut == internal::FileCut::none;
            const bool evening = internal::session_trading_date_shift_days(syminfo_.session) > 0;
            const bool untold = uncut && daily_stamp_calendar_.empty() && unit == CalendarPeriod::DAY && frame
                && frame->count() == 1;
            if (untold)
                open_left_out_dates(feed.bars, feed.opened, how, prices, syminfo_, report_scratch_directory());
            // By several entries a Monday can open on its Saturday. A Friday off in front of it that trades within its
            // own date counts for that Monday then.
            const auto* const hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
            const bool whole_dates = !evening && below_weeks && hours && native_calendar::names_each_date(*hours);
            if (untold && (evening || whole_dates || !below_weeks)) {
                auto found = internal::sessions_without_bar(feed.bars, feed.rows(), feed.ends_at_stamps,
                                                            syminfo_.timezone, syminfo_.session, rows, n, whole_dates);
                if (!below_weeks) leave_with_chart_bars(found, calendar_period_for(script_tf_), syminfo_);
                if (feed.opened.empty() && !found.joined.empty()) feed.opened = feed.bars;
                for (const auto& one : found.joined) feed.opened[one.bar].timestamp = one.opens;
                feed.joined = std::move(found.joined);
                feed.alone = std::move(found.alone);
            }
            if (uncut && unit > CalendarPeriod::DAY) open_with_days(feed);
            feed.ahead_of_stamps = open_ahead_of_stamps(feed.bars, feed.opened, rows,
                                                        static_cast<std::size_t>(std::max(n, 0)));
            feed.elsewhere = opens_elsewhere(
                feed.bars, feed.rows(), daily_stamp_calendar_.empty() ? nullptr : feed.cut_days.get(), rows,
                static_cast<std::size_t>(std::max(n, 0)), syminfo_.timezone, syminfo_.session);
            // The list of all trading days says itself which week or month opens behind such a date.
            if (unit > CalendarPeriod::DAY && !by_stamps && how != internal::RowStamps::own_close && !feed.elsewhere
                && daily_stamp_calendar_.empty() && n > 0
                && open_behind_last_dates(feed.opened, feed.bars, unit, rows, static_cast<std::size_t>(n),
                                          syminfo_.timezone, syminfo_.session))
                feed.cut_days.reset();
            // So it does for a night in front of days off. The chart's own weeks and months are made of its days.
            const bool whole_days = daily_file && daily_file->cut == internal::FileCut::none;
            if (unit > calendar_period_for(script_tf_) && unit > CalendarPeriod::DAY && !by_stamps && !whole_days
                && how != internal::RowStamps::own_close && daily_stamp_calendar_.empty() && frame
                && frame->count() == 1 && n > 0)
                nights = periods_beside_nights_alone(feed.opened, feed.bars, unit, rows, static_cast<std::size_t>(n),
                                                     input_tf_, syminfo_.timezone, syminfo_.session);
        } else if (feed.ends_at_stamps) {
            const internal::TradingCalendarScope dates(nullptr, nullptr, &syminfo_);
            const NativeDayPartitionScope by_hours(nullptr);
            // A week or a month of the chart's own opens for the requests with the first of its listed days, and so
            // does the exchange's bar of that very length. One of another length opens by the hours, and so does each
            // beside rows from which the run joins its bars.
            const bool moved = row_unit >= CalendarPeriod::WEEK && run.rows_before_openings(rows);
            const bool of_chart = moved
                && internal::native_feed_period(feed.tf) == internal::native_feed_period(input_tf_);
            const auto opened = of_chart ? internal::rows_for_requests : internal::dated_rows;
            feed.opened = opened(feed.bars.data(), feed.bars.size(), unit, syminfo_.timezone, syminfo_.session,
                                 &daily_stamp_calendar_, internal::RowStamps::own_close, false);
            // A list of all trading days has the openings itself. Weeks and months that have left their stamps show
            // none.
            if (!moved && unit >= CalendarPeriod::WEEK && daily_stamp_calendar_.empty() && rows && n > 0)
                open_with_first_rows(feed.opened, feed.bars, unit,
                                     {rows, static_cast<std::size_t>(n), row_unit,
                                      run.read_row_stamps(rows).value_or(internal::RowStamps::plain)},
                                     syminfo_.timezone, syminfo_.session);
        } else if (row_unit == CalendarPeriod::DAY) {
            // Weeks and months can go on into the session behind their last day, and their prices tell it. The chart's
            // own ones don't. So the run leaves out such a file of the chart's own timeframe, and a request for it has
            // the chart bar itself.
            const auto count = static_cast<std::size_t>(std::max(n, 0));
            const bool of_chart = internal::native_feed_period(feed.tf) == internal::native_feed_period(script_tf_);
            by_stamps = prices.bars && internal::closes_behind_days(feed.bars, unit, rows, count, syminfo_.timezone,
                                                                    syminfo_.session, &own_prices);
            if (by_stamps && of_chart) {
                feed.cut = internal::FileCut::left_out;
                by_stamps = false;
            }
            // The chart's own ones belong to its bars, which the run makes by the dates. All others lie among the rows
            // as these came.
            if (!by_stamps)
                feed.opened = internal::stamped_as_rows(
                    feed.bars, unit, syminfo_.timezone, syminfo_.session, daily_stamp_calendar_, rows, n,
                    report_scratch_directory(), rows_end, feed.dated_by_rows, feed.with_next_row,
                    of_chart ? run.rows_before_openings(rows) : run.rows_as_they_came(rows));
            // Weeks and months of other days than those of the list last by their stamps, too. Others can begin inside
            // the last session of the one before, and several of them are made of these (periods_among_days).
            if (!by_stamps && !of_chart && prices.bars
                && (own_weeks() || internal::holds_other_days(feed.rows(), unit, daily_stamp_calendar_, rows, count,
                                                              ended, syminfo_.timezone, syminfo_.session))
                && !internal::periods_among_days(feed.bars, feed.rows(), unit, rows, count, syminfo_.timezone,
                                                 syminfo_.session)) {
                feed.opened.clear();
                feed.with_next_row.clear();
                feed.dated_by_rows = false;
                by_stamps = true;
                own_prices = false;
            }
        } else if (at_openings) {
            const internal::TradingCalendarScope dates(nullptr, nullptr, &syminfo_);
            const NativeDayPartitionScope by_hours(nullptr);
            const bool by_date = rows_moved || internal::stamps_are_dates(feed.bars.data(), feed.bars.size(),
                                                                          syminfo_.timezone, syminfo_.session);
            feed.opened = internal::rows_for_requests(feed.bars.data(), feed.bars.size(), unit, syminfo_.timezone,
                                                      syminfo_.session, &daily_stamp_calendar_,
                                                      internal::RowStamps::plain, by_date);
            const auto count = static_cast<std::size_t>(std::max(n, 0));
            // Bars as long as the rows can be stamped where they end, and the rows that they close with tell it.
            const bool of_rows = internal::native_feed_period(feed.tf) == internal::native_feed_period(input_tf_)
                && internal::open_with_own_rows(feed.bars, feed.opened, unit, rows, count, syminfo_.timezone,
                                                syminfo_.session);
            // The list of all trading days leaves no day off untold, and stamps at midnight name their dates.
            if (!of_rows && daily_stamp_calendar_.empty() && feed.opened.empty())
                feed.with_next_row = internal::open_with_next_row(
                    feed.bars, feed.opened, unit, frame ? frame->count() : 1, rows, count, row_unit,
                    syminfo_.timezone, syminfo_.session);
            feed.dated_by_rows = of_rows || !feed.with_next_row.empty();
        }
        // Beside rows of a day the last bar is dated by its stamp in the file (TradingPeriod::file_instant), if it
        // doesn't end there and the prices haven't told its row.
        const bool by_file = row_unit != CalendarPeriod::NONE && !feed.ends_at_stamps && !feed.dated_by_rows;
        const auto& last = by_file ? feed.bars : feed.rows();
        if ((carry_on || by_stamps) && !feed.bars.empty() && frame && frame->count() == 1) {
            // A bar that lasts by the stamps ends by them, too (periods_on_file). A day with a holiday's session goes
            // on up to the end of its own date.
            const auto stamp = last.back().timestamp;
            const auto from = feed.last_date_opens().value_or(row_unit != CalendarPeriod::NONE || by_stamps ? stamp
                : internal::bar_counts_from(last, last.size() - 1, unit, syminfo_.timezone, syminfo_.session,
                                            feed.ends_at_stamps ? nullptr : &feed.bars));
            feed.behind = internal::openings_behind(
                from, unit, syminfo_.timezone, syminfo_.session, daily_stamp_calendar_, rows, n, row_unit,
                report_scratch_directory(), from == stamp ? last_file_stamp(feed.bars, feed.rows()) : std::nullopt,
                daily);
        }
        // The rows make the next bar from where the file's last one ends.
        if (feed.cut_days && !feed.behind.empty())
            feed.behind.front() = internal::end_on_file(feed.cut_days.get(), feed.behind.front());
        if (by_stamps && row_unit == CalendarPeriod::DAY)
            feed.own_periods = internal::periods_beside_days(feed.bars, unit, rows, static_cast<std::size_t>(n),
                                                             ended, own_prices, syminfo_.timezone, syminfo_.session);
        else if (by_stamps)
            feed.own_periods = internal::periods_on_file(feed.rows(), unit, prices, feed.behind, daily_stamp_calendar_,
                                                         syminfo_);
        else if (row_unit == CalendarPeriod::NONE && !feed.cut_days && !feed.ends_at_stamps && frame)
            feed.over_listed = nights ? nights : internal::periods_over_listed(
                feed.rows(), *frame, prices, daily_stamp_calendar_, syminfo_.timezone, syminfo_.session);
        // A chart bar of a day or longer holds all bars of such a joined day.
        if (row_unit == CalendarPeriod::NONE && unit == CalendarPeriod::DAY && frame && frame->count() == 1
            && calendar_period_for(script_tf_) == CalendarPeriod::NONE && !feed.own_periods && !feed.cut_days
            && !feed.over_listed)
            feed.over_listed = internal::periods_in_joined_days(feed.rows(), prices, daily_stamp_calendar_, syminfo_);
        // A bar that lasts by the stamps can open ahead of its own one, with trading for which the file has no day. A
        // week or a month beside days opens with its first whole one, and it goes on to show its stamp.
        const bool own_days = unit == CalendarPeriod::DAY && feed.own_periods;
        for (std::size_t i = 0; feed.own_periods && i < feed.bars.size(); ++i) {
            const auto opens = (*feed.own_periods)[i].first;
            if (feed.rows()[i].timestamp == opens) continue;
            if (feed.opened.empty()) feed.opened = feed.bars;
            feed.opened[i].timestamp = opens;
            if (row_unit != CalendarPeriod::NONE) feed.with_next_row.emplace_back(opens, feed.bars[i].timestamp);
        }
        if (own_days && row_unit == CalendarPeriod::NONE)
            feed.first_rows = internal::count_by_first_rows(*feed.own_periods, prices, syminfo_.timezone,
                                                            syminfo_.session);
        // The list of all trading days says itself when each of them opens.
        if (row_unit == CalendarPeriod::NONE && !feed.own_periods && daily_stamp_calendar_.empty())
            feed.behind_days_off = internal::bars_behind_days_off(feed.bars, feed.rows(), syminfo_.timezone,
                                                                  syminfo_.session, rows, n);
        // Rows of a day or longer give the bars the stamps of their own. So beside these each is asked by that on file.
        if (unit == CalendarPeriod::DAY && frame && frame->count() == 1 && !feed.own_periods && !feed.cut_days) {
            // Round the clock a day opens at the very close of the one before it, so by the prices of shorter rows a
            // file of openings is one of the closes in front. Its stamps tell more: behind a weekend one lies where
            // Monday opens. Beside rows of a day or longer the stamps have been asked, and these rows tell the rest.
            const bool by_prices_alone = row_unit == CalendarPeriod::NONE && told == internal::RowStamps::last_close;
            const auto stamps = !by_prices_alone ? told
                : internal::row_stamps(feed.bars.data(), feed.bars.size(), unit, syminfo_.timezone, syminfo_.session,
                                       prices);
            feed.on_file = internal::days_on_file(
                feed.bars.data(), feed.bars.size(),
                row_unit == CalendarPeriod::NONE ? feed.rows().data() : feed.bars.data(), stamps, feed.cut, prices,
                syminfo_.timezone, syminfo_.session, report_scratch_directory());
        }
    };
    // Where a file has whole trading days and the run counts them from elsewhere, its stamps are midnights of another
    // place and only name dates. So it is read as one that is stamped at the exchange's own midnights, and its weeks
    // and months with it, too few of which can lie beside the rows to show it themselves. A bar of the day before comes
    // earlier so. It has to have all prices of that day. Where the bars open with the day behind their dates and on the
    // evenings of these, each one has the day that opens on its own date (dates_of_openings).
    std::optional<int64_t> apart;  // in minutes, from that midnight to a stamp, once a file is read so
    bool by_openings = false;
    const auto lay_by_dates = [&](NativeSecurityFeed& feed) {
        feed.made_of_openings = false;
        lay(feed);
        if (row_unit != CalendarPeriod::NONE || calendar_period_for(feed.tf) == CalendarPeriod::NONE
            || feed.own_periods || feed.ends_at_stamps) return;
        auto its = apart;
        bool of_openings = by_openings;
        if (const auto& other = feed.elsewhere; other && (other->days >= 0 || other->holds)) {
            const auto stamp = feed.bars[other->bar].timestamp;
            its = internal::minutes_behind_midnight(stamp, other->opens, syminfo_.timezone, syminfo_.session);
            of_openings = other->days > 0 && internal::names_opening(stamp, other->opens, syminfo_.timezone);
        }
        if (!its) return;
        std::vector<int64_t> dates;
        if (of_openings) {
            const internal::TradingCalendarScope known(nullptr, &daily_stamp_calendar_, &syminfo_);
            const NativeDayPartitionScope by_hours(nullptr);
            const auto& days = filed ? *filed : feed;  // the days themselves have no such stamps yet
            const auto unit = calendar_period_for(feed.tf);
            const int count = tf_multiplier(feed.tf);
            feed.made_of_openings = internal::made_of_openings(feed.bars, unit, count, syminfo_.timezone,
                                                               syminfo_.session, finer);
            dates = internal::dates_of_openings(feed.bars, unit, count, syminfo_.timezone, syminfo_.session,
                                                feed.made_of_openings, days.given, days.bars);
        }
        // Such dates tell exactly which days a file lacks. On a chart of weeks these stay in the days in front of them.
        const bool tells_days = !dates.empty() && below_weeks
            && internal::native_feed_period(feed.tf) == internal::daily_feed_period;
        if (dates.empty()) dates = internal::dates_of_stamps(feed.bars, *its, syminfo_.timezone);
        if (dates.empty()) return;
        apart = its;
        by_openings = of_openings;
        for (std::size_t i = 0; i < dates.size(); ++i)
            feed.given.push_back(std::exchange(feed.bars[i].timestamp, dates[i]));
        lay(feed);
        if (!tells_days) return;
        const internal::TradingCalendarScope known(nullptr, &daily_stamp_calendar_, &syminfo_);
        const NativeDayPartitionScope by_hours(nullptr);
        feed.alone = internal::days_without_bar(feed.given, feed.bars, feed.rows(), rows,
                                                static_cast<std::size_t>(std::max(n, 0)), syminfo_.timezone,
                                                syminfo_.session);
    };
    // The daily bars come first. They say whether a date that the hours leave out, such as a Saturday, has a bar of
    // its own, and with one it doesn't begin the next week or month. Those that open inside other days don't say it.
    const auto of_days = [](const NativeSecurityFeed& feed) {
        return internal::native_feed_period(feed.tf) == internal::daily_feed_period;
    };
    // All this asks for equal prices. A file from another source has those of the rows for it, and its own ones again
    // behind that.
    struct OwnPrices {
        NativeSecurityFeed& feed;
        std::vector<Bar> bars;

        OwnPrices(NativeSecurityFeed& of, std::vector<Bar> priced) : feed(of), bars(std::move(priced)) {
            feed.bars.swap(bars);
        }
        OwnPrices(const OwnPrices&) = delete;
        OwnPrices& operator=(const OwnPrices&) = delete;
        ~OwnPrices() {
            for (std::size_t i = 0; i < bars.size(); ++i) {
                internal::take_prices(feed.bars[i], bars[i]);
                if (!feed.opened.empty()) internal::take_prices(feed.opened[i], bars[i]);
            }
        }
    };
    std::list<OwnPrices> from_elsewhere;
    std::vector<const NativeSecurityFeed*> told;  // the files whose shape has told which rows their bars hold
    std::optional<internal::FileCut> cut_there;  // what the days on file say for the weeks and months, if it has some
    const auto price_as_rows = [&](NativeSecurityFeed& feed) {
        const auto frame = native_calendar::parse_timeframe(feed.tf);
        if (row_unit != CalendarPeriod::NONE || !frame || frame->count() != 1) return;
        auto priced = internal::priced_as_rows(feed.bars, calendar_period_for(feed.tf), finer, syminfo_.timezone,
                                               syminfo_.session, cut_there);
        if (!priced) return;
        // Days that are cut in a pause between two of them are whole ones either way. But weeks and months that are cut
        // there go on into the next session, on file or made of these days. So such days tell nothing.
        if (cut_there != internal::FileCut::untold) told.push_back(&feed);
        if (!priced->empty()) from_elsewhere.emplace_back(feed, std::move(*priced));
    };
    // A file can have a bar for a date on which nobody trades. It has no volume, and it is flat at the last price in front
    // of it, or it repeats the four prices of the bar in front of it, as in a table that somebody has filled up with
    // days. If the run was told that the date is off, or the hours leave it out, it is no day, and the run reads the file
    // without this bar. Where the hours name the date and nobody has told it off, such a bar is its day. And one that
    // is stamped where a day of the run opens is that day's.
    const auto leave_out_idle = [&](NativeSecurityFeed& feed) {
        const auto idle = [&bars = feed.bars](std::size_t at) {
            const Bar& bar = bars[at];
            if (bar.volume > 0) return false;
            const auto repeats = [&](const Bar& front) {
                return bar.open == front.open && bar.high == front.high && bar.low == front.low
                    && bar.close == front.close;
            };
            return bar.low == bar.high || (at > 0 && repeats(bars[at - 1]));
        };
        std::size_t first = 0;
        while (first < feed.bars.size() && !idle(first)) ++first;
        if (row_unit != CalendarPeriod::NONE || first == feed.bars.size()) return;
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto how = internal::told_by_shorter_rows(feed.bars, CalendarPeriod::DAY, finer, tz, session);
        internal::RowsOfRun shown;
        if (rows && n > 0)
            shown.take_history(rows, static_cast<std::size_t>(n),
                               int64_t{1000} * internal::tf_to_clock_seconds(input_tf_));
        const internal::TradingCalendarScope known(nullptr, &daily_stamp_calendar_, &syminfo_, nullptr, nullptr,
                                                   nullptr, nullptr, nullptr, nullptr, false, nullptr, &shown);
        const NativeDayPartitionScope by_hours(nullptr);
        std::vector<Bar> days_alone(feed.bars.begin(), feed.bars.begin() + static_cast<std::ptrdiff_t>(first));
        for (auto at = first; at < feed.bars.size(); ++at)
            if (!idle(at) || !internal::stands_for_no_day(feed.bars[at].timestamp, how, tz, session))
                days_alone.push_back(feed.bars[at]);
        if (days_alone.size() < feed.bars.size()) feed.all = std::exchange(feed.bars, std::move(days_alone));
    };
    for (auto& feed : native_security_feeds_) {
        if (!of_days(feed)) continue;
        leave_out_idle(feed);
        price_as_rows(feed);
        lay_by_dates(feed);
        filed = &feed;
        if (feed.days_by_hours) continue;
        daily = &feed.rows();
        daily_file = &feed;
    }
    for (auto& feed : native_security_feeds_) {
        if (of_days(feed)) continue;
        const auto unit = calendar_period_for(feed.tf);
        const auto came = feed.bars;
        price_as_rows(feed);
        lay_by_dates(feed);
        // Its weeks or months can bear other dates than those of their first days, and the prices of shorter rows show
        // it. Nothing moves for that, but the run says it.
        if (unit < CalendarPeriod::WEEK || tf_multiplier(feed.tf) != 1 || row_unit >= CalendarPeriod::WEEK
            || (row_unit == CalendarPeriod::DAY && tf_multiplier(input_tf_) != 1)) continue;
        const internal::TradingCalendarScope known(nullptr, &daily_stamp_calendar_, &syminfo_);
        const NativeDayPartitionScope by_hours(nullptr);
        if (const auto its = internal::dated_elsewhere(came, feed.rows(), feed.ends_at_stamps, unit, finer,
                                                       syminfo_.timezone, syminfo_.session))
            feed.dated_elsewhere = NativeSecurityFeed::DatedElsewhere{its->bar, came[its->bar].timestamp, its->told};
    }
    // Among rows of a day the stamps alone tell in which week of the file a Sunday's short day lies. Other files are
    // cut where the days are, and these can also come beside rows of weeks or months.
    const bool by_days = row_unit == CalendarPeriod::DAY;
    const auto given = by_days ? internal::FinerBars{rows, static_cast<std::size_t>(std::max(n, 0))}
        : row_unit != CalendarPeriod::NONE && !finer.ms ? finer : internal::FinerBars{};
    for (auto& feed : native_security_feeds_) {
        const auto unit = calendar_period_for(feed.tf);
        feed.among_days = feed.with_days = nullptr;
        const bool single = unit >= CalendarPeriod::WEEK && tf_multiplier(feed.tf) == 1;
        if (single && by_days)
            feed.among_days = internal::periods_among_days(feed.bars, feed.rows(), unit, given.bars, given.count,
                                                           syminfo_.timezone, syminfo_.session);
        auto cut = single && !feed.ends_at_stamps
            ? internal::cut_with_days(feed.bars, feed.rows(), unit, given.bars, given.count, syminfo_.timezone,
                                      syminfo_.session)
            : internal::CutWithDays{};
        // The prices can have shown already that each bar lasts up to the next stamp. It does so here, too, unless one
        // of them begins behind its own stamp. The bar before goes on up to there then.
        if (feed.own_periods && std::equal(cut.begins.begin(), cut.begins.end(), feed.rows().begin(),
                [](int64_t begins, const Bar& bar) { return begins <= bar.timestamp; })) cut = {};
        // A bar whose first session opens behind its stamp opens there for every reader.
        for (std::size_t i = 0; i < cut.begins.size(); ++i) {
            if (cut.begins[i] <= feed.rows()[i].timestamp) continue;
            if (feed.opened.empty()) feed.opened = feed.bars;
            feed.opened[i].timestamp = cut.begins[i];
        }
        if (!cut.begins.empty()) {
            feed.with_days = internal::periods_among_days(feed.bars, feed.rows(), unit, given.bars, given.count,
                                                          syminfo_.timezone, syminfo_.session, cut.begins);
            if (carry_on)
                (void)internal::open_behind_file(feed.behind, feed.with_days->back().second, given.bars, given.count);
        }
        // A bar that opens inside the last session of the one before it has the stamp of a day which the chart's own
        // week or month before counts as its last one, if the run joins it from these days. So the bars are the
        // periods there, too, as beside shorter rows.
        if (feed.with_days && (cut.in_last_session || feed.own_periods)
            && internal::native_feed_period(feed.tf) != internal::native_feed_period(input_tf_))
            feed.own_periods = feed.with_days;
        // Such a bar can close with trading on a date that the run was told is off, or at its stamp with the night in
        // front of days off that nobody told. A day off that has left the list (listed_as_off) can still have an entry
        // for the next date that counts its trading for that one.
        feed.late_ends = nullptr;
        const bool shown = finer.ms > 0 || (finer.bars && row_unit == CalendarPeriod::DAY);
        const bool asks = feed.ends_at_stamps || !syminfo_.session_holidays.empty()
            || !syminfo_.session_corrections.empty();
        if (shown && asks && single && !feed.own_periods && !feed.among_days && !feed.with_days)
            feed.late_ends = internal::late_ends(feed.bars, feed.rows(), unit, feed.ends_at_stamps, finer,
                                                 syminfo_.timezone, syminfo_.session, syminfo_.regular_hours);
        // Nor does a month that one time by UTC cuts end with the hours, if the clocks have changed in it. The list of
        // all trading days has a way of its own (periods_over_listed).
        if (!feed.late_ends && single && unit == CalendarPeriod::MONTH && row_unit == CalendarPeriod::NONE
            && !feed.ends_at_stamps && !feed.own_periods && feed.cut == internal::FileCut::none
            && daily_stamp_calendar_.empty()) {
            const internal::TradingCalendarScope dates(nullptr, nullptr, &syminfo_);
            const NativeDayPartitionScope by_hours(nullptr);
            feed.late_ends = internal::last_month_by_utc(feed.bars, feed.rows(), finer, syminfo_.finest_tick(),
                                                         syminfo_.timezone, syminfo_.session);
            if (feed.late_ends && carry_on)
                (void)internal::open_behind_file(feed.behind, feed.late_ends->back().second, rows,
                                                 static_cast<std::size_t>(std::max(n, 0)));
        }
        // One that holds a day off itself which is still on the list leaves it to the list from when on the next one
        // shows. A day off with a bar of its own is a trading date like the others, so the next one opens behind it.
        auto& days_off = feed.behind_days_off;
        if (feed.late_ends)
            days_off.erase(std::remove_if(days_off.begin(), days_off.end(), [&](const auto& one) {
                return dated_session(*feed.late_ends, one.first) != nullptr && listed_as_off(one.first, syminfo_);
            }), days_off.end());
        // A chart bar of a day or longer can end between the sessions of one that holds a holiday. The list of all
        // trading days tells the end of each day itself.
        if (row_unit == CalendarPeriod::NONE && calendar_period_for(script_tf_) != CalendarPeriod::NONE && of_days(feed)
            && daily_stamp_calendar_.empty() && !feed.own_periods && !feed.cut_days
            && feed.cut == internal::FileCut::none)
            feed.late_ends = internal::ends_of_joined_days(feed.bars, feed.rows(), feed.ends_at_stamps, finer,
                                                           syminfo_.timezone, syminfo_.session,
                                                           feed.last_date_opens());
        // Nothing may tell which rows its bars hold. The run reads them as before, and it can say so. The shape of the
        // days on file tells it for the weeks and the months beside them, too.
        const bool by_shape = std::any_of(told.begin(), told.end(), [&](const auto* one) {
            return one == &feed || one == filed;
        });
        if (feed.cut == internal::FileCut::none && row_unit == CalendarPeriod::NONE && unit != CalendarPeriod::NONE
            && tf_multiplier(feed.tf) == 1 && finer.bars && !feed.elsewhere && !feed.ends_at_stamps) {
            const auto count = static_cast<std::size_t>(std::max(n, 0));
            // The run reads the bars as whole ones, and the volumes can say that they aren't.
            auto stamp = count && !feed.own_periods && !feed.cut_days
                ? cut_by_volumes(feed.bars, unit, rows, count, syminfo_) : std::nullopt;
            const auto cut_by = stamp ? internal::FileCut::by_volumes : internal::FileCut::untold;
            if (!stamp && !by_shape)
                stamp = untold_stamp(feed.bars, feed.rows(), unit, feed.cut_stamp != 0, rows, count, syminfo_);
            if (stamp) {
                feed.cut = cut_by;
                feed.cut_stamp = *stamp;
            }
        }
    }
    for (auto& one : from_elsewhere) one.feed.priced = one.feed.rows();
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
        std::size_t feed, const Bar* input_bars, int n_input, const std::vector<int64_t>& evenings,
        const Bar* nights) const {
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    bool feed_of_days = false;  // whether the rows are the single days of a feed beside the chart
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // The days of a feed beside the chart have the stamps of their file, and these can lie ahead of their trading, as
    // at midnight. Then the row of the next date stands inside the exchange's bar of this one, and doesn't date it.
    // Each counts from its opening on.
    std::vector<Bar> trading;
    if (const auto of_feed = calendar_period_for(security_input_tf_);
        aux_security_feed_enabled() && of_feed != CalendarPeriod::NONE && n_input > 0) {
        const auto how = internal::row_stamps(input_bars, static_cast<std::size_t>(n_input), of_feed,
                                              syminfo_.timezone, syminfo_.session);
        trading.assign(input_bars, input_bars + n_input);
        for (Bar& row : trading)
            row.timestamp = internal::TradingPeriod::row_instant(row.timestamp, of_feed, syminfo_.timezone,
                                                                 syminfo_.session, how);
        input_bars = trading.data();
        feed_of_days = of_feed == CalendarPeriod::DAY && tf_multiplier(security_input_tf_) == 1;
    }
#endif
    const detail::FeedTimes input(input_bars);
    const auto& directory = report_scratch_directory();
    const auto io = scratch_io_policy_for_run();
    const auto& tf = native_security_feeds_[feed].tf;
    const auto& bars = native_security_feeds_[feed].rows();
    const auto& alone = native_security_feeds_[feed].alone;
    // Where the rows go on behind the last bar, the periods that open there are among them.
    const auto& behind = periods_behind(native_security_feeds_[feed].behind, daily_stamp_calendar_);
    const std::size_t count = bars.size() + behind.size();
    const Bar* const opened = nights ? nights : bars.data();
    const auto opening = [&](std::size_t k) {
        return k < bars.size() ? opened[k].timestamp : behind[k - bars.size()];
    };
    const bool daily = internal::native_feed_period(tf) == internal::daily_feed_period;
    // Whether the rows are the chart's own days, or its weeks or months. Finer ones beside it come in their place.
    auto row_unit = calendar_period_for(input_tf_);
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) row_unit = CalendarPeriod::NONE;
#endif
    const bool of_days = row_unit == CalendarPeriod::DAY, of_weeks = row_unit >= CalendarPeriod::WEEK;
    const auto stamps = NativeExecutionConsumer::bound(*this).read_row_stamps(input_bars)
                            .value_or(internal::RowStamps::plain);
    const auto unit = calendar_period_for(tf);
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    // Days can be stamped ahead of their sessions, each at the close of the day before: the rows, from which the bars
    // beside them have their stamps, and a file by itself, which tells it for a day without a row.
    constexpr auto ahead = internal::RowStamps::close_before;
    const auto& filed = native_security_feeds_[feed].bars;
    const bool rows_ahead = daily && of_days && stamps == ahead;
    const bool file_ahead = daily
        && internal::stamped_at_the_close_before(filed.data(), filed.size(), tz, session);
    // Beside weeks or months the prices of these can tell it of a file whose stamps alone look like own closes. The
    // list of all trading days names the days itself.
    const bool behind_closes = daily && of_weeks && !file_ahead && daily_stamp_calendar_.empty()
        && native_security_feeds_[feed].behind_closes;
    // The chart's own weeks and months don't date the exchange's days. Such a row can be stamped inside the day before
    // its first one: at the close ahead of its opening, at midnight, or in the night ahead of a day off. The file
    // itself has the dates: its stamps name them (stamps_are_dates), or each of them opens its day.
    const auto how = file_ahead ? ahead : behind_closes ? internal::RowStamps::last_close : internal::RowStamps::plain;
    const bool by_name = daily && (of_weeks || feed_of_days) && bars.size() == filed.size()
        && !native_security_feeds_[feed].ends_at_stamps
        && internal::stamps_are_dates(filed.data(), filed.size(), tz, session);
    const auto own_stamp = [&](std::size_t k) {
        return by_name && k < bars.size() ? filed[k].timestamp : opening(k);
    };
    // Midnight in UTC can be an opening as well, as at 19:00 in Chicago's summer. Right behind it no stamp is a date.
    const auto date_of = [&](int64_t stamp, CalendarPeriod of, internal::RowStamps kind) {
        const auto day = kind == internal::RowStamps::plain && internal::TradingPeriod::only_a_date(stamp, tz)
            ? internal::TradingCalendarScope::usual_day(stamp, tz, session) : std::nullopt;
        const bool opens = day && day->trades && day->from == stamp;
        return internal::TradingPeriod::row_date(opens ? stamp + 1 : stamp, of, tz, session, kind);
    };
    const auto date_by_stamp = [&](std::size_t k) { return date_of(own_stamp(k), unit, how); };
    // Beside rows of a day at their openings the exchange's own days can have the dates, too: stamped at midnight, or
    // where each day ends. A row that opens on the evening ahead of days off that nobody told has the date of the first
    // of these by the hours.
    const bool dates_rows = daily && of_days && stamps == internal::RowStamps::plain && !file_ahead
        && daily_stamp_calendar_.empty() && bars.size() == filed.size();
    // Round the clock no stamp shows where a day ends, but the prices have told it by now (open_native_feeds).
    const auto of_file = !dates_rows ? internal::RowStamps::plain
        : native_security_feeds_[feed].ends_at_stamps ? internal::RowStamps::own_close
        : internal::row_stamps(filed.data(), filed.size(), unit, tz, session, finest_rows(input_bars, n_input));
    const auto date_on_file = [&](std::size_t k) -> std::optional<int64_t> {
        const bool named = dates_rows && k < filed.size()
            && (of_file == internal::RowStamps::own_close
                || (of_file == internal::RowStamps::plain
                    && internal::TradingPeriod::only_a_date(filed[k].timestamp, tz)));
        return named ? std::optional(date_of(filed[k].timestamp, unit, of_file)) : std::nullopt;
    };
    // The rows of a feed of days stand at their openings by now.
    const auto date_of_row = [&](std::size_t at) {
        return feed_of_days ? date_of(input[at], CalendarPeriod::DAY, internal::RowStamps::plain)
                            : date_of(input[at], row_unit, stamps);
    };
    const auto instant_of = [&](int64_t date) {
        return internal::TradingPeriod::row_instant(wall_minute_ms(date * 1440, tz), unit, tz, session);
    };
    // The stamp of such a row can also be the close ahead of its opening.
    const auto opening_of_row = [&](std::size_t at) {
        return feed_of_days || stamps == internal::RowStamps::plain ? input[at]
            : internal::TradingPeriod::row_instant(input[at], row_unit, tz, session, stamps);
    };
    // A bar of several days holds so many trading days from its stamp on, but none of the next year, in which the
    // exchange counts anew. No stamp ends the last one on file. The rows show which dates trade, and behind them the
    // hours and the lists tell it. The answer lies in the last of its days.
    const int days = unit == CalendarPeriod::DAY ? tf_multiplier(tf) : 1;
    const auto last_day_from = [&](int64_t stamp) {
        const internal::TradingCalendarScope dates(nullptr, &daily_stamp_calendar_, &syminfo_);
        const auto given = static_cast<std::size_t>(n_input);
        const auto opens = [&](std::size_t at) {
            return row_unit == CalendarPeriod::NONE ? input[at] : opening_of_row(at);
        };
        const auto trades = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session) == ms; };
        const auto year_of = [&](int64_t ms) {
            const auto date = internal::session_period_key(ms, tz, session, CalendarPeriod::DAY);
            return native_calendar::native_civil_date(date).year;
        };
        auto in_day = session_covered_instant_ms(stamp, tz, session);
        auto row = static_cast<std::size_t>(std::lower_bound(input_bars, input_bars + n_input, stamp,
            [](const Bar& one, int64_t at) { return one.timestamp < at; }) - input_bars);
        for (int held = 1; held < days; ++held) {
            const auto close = session_period_close_ms(in_day, tz, session, CalendarPeriod::DAY);
            while (row < given && (opens(row) < close || !trades(opens(row)))) ++row;
            const auto closes = row < given ? std::nullopt
                : internal::TradingPeriod::next_close(close, tz, session, &daily_stamp_calendar_);
            const auto next = row < given ? opens(row) : closes ? *closes - 1 : in_day;
            if (next <= in_day || year_of(next) != year_of(in_day)) break;
            in_day = next;
        }
        return in_day;
    };
    const auto chart_bar_of = [&](int64_t day) {
        return internal::joined_period(day, row_unit, tf_multiplier(input_tf_)).first;
    };
    // By the hours the night ahead of a day off that nobody told counts for that day. So the day that opens with it can
    // be the last one of a chart bar, or the first one of the next bar, whose row (`at`) opens in its stretch. The next
    // bar on file tells up to which date it can be. A second row in one week opens the next week. Else the prices tell:
    // a week closes with its last day and opens with its first one. Where they don't, the later week has the day,
    // because the earlier one would show a price from behind its own end.
    const auto date_beside_row = [&](std::size_t k, std::size_t at) {
        const auto date = date_by_stamp(k);
        // A day that names its date, or that opens on it and not in a night before, has that date.
        if (by_name || k >= bars.size() || own_stamp(k) >= wall_minute_ms(date * 1440, tz)) return date;
        const auto of_row = date_of_row(at);
        const bool second = at && chart_bar_of(date_of_row(at - 1)) == chart_bar_of(of_row);
        // The row can carry the date of its first day that traded. Then the weekday in front of it was off, and a month
        // that ends with that weekday doesn't have this day.
        if (!second && chart_bar_of(of_row) == chart_bar_of(date)) return std::max(date, of_row);
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        const auto trades = [&](int64_t day) {
            const auto named = native_calendar::native_civil_date(day);
            const auto& off = syminfo_.session_holidays;
            return (!hours || (hours->trading_days() & (1u << (((day + 4) % 7 + 7) % 7 + 1))))
                && std::find(off.begin(), off.end(), named.year * 10000 + named.month * 100 + named.day) == off.end();
        };
        auto latest = std::max(date, date_by_stamp(k + 1) - 1);
        while (latest > date && !trades(latest)) --latest;
        const bool closes = at && input_bars[at - 1].close == bars[k].close;
        const bool stays = latest < of_row || (closes && input_bars[at].open != bars[k].open);
        return stays && !second ? date : latest;
    };
    // Where such a row opens a date that has no bar on file, its opening cuts the stretch of the exchange's day: it is
    // the night ahead of a day off. What lies behind the cut has the date of the next bar.
    const auto cut_by = [&](std::size_t at, int64_t date, int64_t stamp, int64_t next) -> std::optional<int64_t> {
        const auto opens = opening_of_row(at);
        if (opens <= stamp || opens >= next || date_of_row(at) <= date) return std::nullopt;
        const auto day = internal::TradingCalendarScope::usual_day(opens, tz, session);
        return day && day->close <= next ? std::optional<int64_t>(opens) : std::nullopt;
    };
    // So does a row of a feed of days, where the stamps of the file name its dates. If the feed has no other row up to
    // the date of the file's next bar (`k`), this one is the row of that date.
    const bool by_feed = by_name && feed_of_days && daily_stamp_calendar_.empty();
    const auto is_row_of = [&](std::size_t at, std::size_t k) {
        return at + 1 >= static_cast<std::size_t>(n_input) || date_of_row(at + 1) > date_by_stamp(k);
    };
    const auto room = count + evenings.size() + static_cast<std::size_t>(of_weeks || by_feed ? n_input : feed_of_days);
    NativePeriods np;
    np.stamps.reserve(room, directory, io);
    np.trade_instants.reserve(room, directory, io);
    np.evenings = evenings;  // and the cuts, beside weeks, months or a feed of days, where there is no such evening
    const auto open_with_row = [&](int64_t opens, std::size_t k) {
        np.stamps.push_back(opens);
        np.trade_instants.push_back(instant_of(date_by_stamp(k)));
        np.evenings.push_back(opens);
    };
    auto evening = evenings.begin();
    // The chart's own days date the last bar: a night counts for the next date that trades.
    const NativeDayPartitionScope chart_days(chart_day_partition_.empty() ? nullptr : &chart_day_partition_);
    // The first bar of any such file can have opened with the first row. By the hours this row opens an earlier day,
    // one that was off. If nobody has told the run of it, a week that begins with this bar has its opening price.
    if (daily && (of_weeks || feed_of_days) && !bars.empty() && n_input > 0 && daily_stamp_calendar_.empty()) {
        const auto date = date_by_stamp(0), of_row = date_of_row(0);
        const bool its = feed_of_days ? of_row <= date && is_row_of(0, 0)
            : of_row == date || (chart_bar_of(of_row) == chart_bar_of(date) && input_bars[0].open == bars[0].open);
        const auto day = [&, opens = opening_of_row(0)] {
            const internal::TradingCalendarScope nothing_told(nullptr, nullptr, nullptr);
            const NativeDayPartitionScope by_hours(nullptr);
            // A row that carries only a date opens with the next session.
            const auto inside = session_covered_instant_ms(opens, tz, session);
            return internal::TradingCalendarScope::usual_day(inside, tz, session);
        }();
        if (its && day && day->close <= opening(0)) open_with_row(day->from, 0);
    }
    const auto& days_off = native_security_feeds_[feed].behind_days_off;
    auto day_off = days_off.begin();  // the first one behind the bar at hand
    int j = 0;
    for (std::size_t k = 0; k < count; ++k) {
        const int64_t stamp = opening(k);
        // No stamp ends the last bar: it ends at its own period's close, as
        // set_native_periods bounds it. A later input bar belongs to a bar
        // that the feed doesn't hold, unless its date is still in the same week
        // or month, as that of a Saturday can be.
        const bool last = k + 1 == count;
        // Beside rows of a day or longer the list of all trading days dates the stamp itself, if it has that day.
        const bool by_its_days = last && k + 1 == bars.size()
            && (row_unit == CalendarPeriod::NONE || !dated_session(daily_stamp_calendar_, stamp))
            && !native_security_feeds_[feed].own_periods;
        const bool own_stamps = !native_security_feeds_[feed].ends_at_stamps && bars.size() == filed.size();
        const int64_t from = !by_its_days ? stamp : native_security_feeds_[feed].last_date_opens().value_or(
            internal::bar_counts_from(bars, k, unit, tz, session, own_stamps ? &filed : nullptr));
        const int64_t next = !last ? opening(k + 1) : session_period_close_ms(
            session_covered_instant_ms(from, tz, session), tz, session, unit);
        const auto goes_on = [&](int64_t time) {
            return unit >= CalendarPeriod::WEEK
                && internal::session_period_key(time, tz, session, unit)
                    == internal::session_period_key(from, tz, session, unit);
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
        auto rows = static_cast<std::size_t>(j);
        std::optional<int64_t> cut, shown;
        if (of_weeks && !last) {
            // The list of all trading days names the days itself.
            if (daily && daily_stamp_calendar_.empty()) {
                const auto opens = rows ? std::optional(opening_of_row(rows - 1)) : std::nullopt;
                const bool beside = opens && *opens >= stamp && *opens < next;
                const auto date = beside ? date_beside_row(k, rows - 1) : date_by_stamp(k);
                const auto by_hours = [&] {
                    const internal::TradingCalendarScope nothing_told(nullptr, nullptr, nullptr);
                    return date_by_stamp(k);
                };
                if (own_stamp(k) < wall_minute_ms(date * 1440, tz) && date != by_hours()) shown = instant_of(date);
                if (beside) cut = cut_by(rows - 1, date, stamp, next);
            } else if (daily) {
                // A stamp at the close of a listed day stands for the next one on the list, as its label does.
                const auto& listed = daily_stamp_calendar_;
                const auto* const ended = dated_session(listed, stamp - 1);
                if (ended && ended->second == stamp && ended + 1 != listed.end() && stamp < ended[1].first)
                    shown = ended[1].first;
            }
            while (rows && input[rows - 1] >= stamp) --rows;
        }
        // The rows behind the opening of a date without a bar don't date the bar before it.
        auto until = next;
        if (!last && evening != evenings.end() && *evening < next
            && std::binary_search(alone.begin(), alone.end(), *evening)) {
            until = *evening;
            while (rows && input[rows - 1] >= until) --rows;
        }
        // Nor do those on a day off that the next bar leaves out.
        while (day_off != days_off.end() && day_off->first <= stamp) ++day_off;
        if (day_off != days_off.end() && day_off->first < until) {
            until = day_off->first;
            while (rows && input[rows - 1] >= until) --rows;
        }
        if (by_feed && !last && rows && is_row_of(rows - 1, k + 1)) {
            cut = cut_by(rows - 1, date_by_stamp(k), stamp, next);
            if (cut) --rows;
        }
        int64_t last_in_period = shown ? *shown : internal::TradingCalendarScope::dating_instant(
            stamp, until, input_bars, daily ? internal::TradingCalendarScope::rows_up_to_listed_close(
                stamp, input_bars, rows, tz, session, daily_stamp_calendar_) : rows,
            tz, session, daily_stamp_calendar_);
        if (const auto date = date_on_file(k);
            date && *date > internal::session_period_key(last_in_period, tz, session, CalendarPeriod::DAY))
            last_in_period = instant_of(*date);
        // Without a row such a night has the date of the day off by the hours. The bar itself has its own.
        if (nights && k < bars.size() && last_in_period == stamp) last_in_period = bars[k].timestamp;
        // Such a day trades, and counts for a week and a month, from the opening behind its stamp on.
        if ((rows_ahead || file_ahead || behind_closes) && last_in_period == stamp) {
            const auto* const end = input_bars + rows;
            const auto* const row = std::lower_bound(input_bars, end, stamp,
                [](const Bar& one, int64_t at) { return one.timestamp < at; });
            if (row != end && row->timestamp == stamp ? rows_ahead : file_ahead || behind_closes)
                last_in_period = internal::TradingPeriod::row_instant(stamp, unit, tz, session,
                                                                      behind_closes ? how : ahead);
        }
        // All rows of the last week or month count for it, and it ends behind the last of them.
        if (last && unit >= CalendarPeriod::WEEK && j > 0) last_in_period = std::max(last_in_period, input[j - 1]);
        if (from > stamp) last_in_period = std::max(last_in_period, from);
        if (last && days > 1) last_in_period = std::max(last_in_period, last_day_from(stamp));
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
        if (cut) open_with_row(*cut, k + 1);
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
    auto found = native_security_feeds_[feed].alone;
    const auto alone = static_cast<std::ptrdiff_t>(found.size());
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
    std::inplace_merge(found.begin(), found.begin() + alone, found.end());
    return found;
}

int BacktestEngine::months_on_file(const std::string& timeframe) const {
    if (native_security_feeds_.empty() || calendar_period_for(timeframe) != CalendarPeriod::MONTH
        || tf_multiplier(timeframe) < 2) return -1;
    const auto& rows = security_input_tf_.empty() ? input_tf_ : security_input_tf_;
    const auto unit = calendar_period_for(rows);
    const bool several_days = unit == CalendarPeriod::DAY && tf_multiplier(rows) > 1;
    if (unit != CalendarPeriod::WEEK && !several_days) return -1;
    constexpr internal::NativeFeedPeriod single{native_calendar::TimeframeUnit::Month, 1};
    for (std::size_t i = 0; i < native_security_feeds_.size(); ++i) {
        const auto& feed = native_security_feeds_[i];
        if (feed.cut != internal::FileCut::left_out && internal::native_feed_period(feed.tf) == single)
            return static_cast<int>(i);
    }
    return -1;
}

int64_t BacktestEngine::month_from(int64_t stamp) const {
    const internal::TradingCalendarScope dates(nullptr, &daily_stamp_calendar_, &syminfo_);
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    return internal::session_period_key(session_covered_instant_ms(stamp, tz, session), tz, session,
                                        CalendarPeriod::MONTH);
}

std::optional<Bar> BacktestEngine::joined_months(std::size_t file, const TimeframeAggregator& request,
                                                 int64_t ms) const {
    const auto dates = internal::joined_period(month_from(request.input_instant_ms(ms)), CalendarPeriod::MONTH,
                                               request.period_count(), request.week_count());
    const auto& months = native_security_feeds_[file].rows();
    auto month = std::partition_point(months.begin(), months.end(),
                                      [&](const Bar& one) { return month_from(one.timestamp) < dates.first; });
    std::optional<Bar> whole;
    for (auto date = dates.first; date <= dates.last; ++month) {
        if (month == months.end() || month_from(month->timestamp) != date) return std::nullopt;
        date = internal::joined_period(date, CalendarPeriod::MONTH, 1).last + 1;
        if (!whole) {
            whole = *month;
            continue;
        }
        whole->high = std::max(whole->high, month->high);
        whole->low = std::min(whole->low, month->low);
        whole->close = month->close;
        whole->volume += month->volume;
    }
    return whole;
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
    // A night counts for the next date that trades. Behind a day off that nobody has told the hours open that date on
    // the evening of the day off, but its night has traded right behind the bar before, and there it begins. The
    // shorter rows of a chart bar are found the same way. A file that stamps the openings has the right ones itself.
    std::vector<Bar> nights;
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
            const auto& run = NativeExecutionConsumer::bound(*this);
            if (const Bar* const given = run.rows_before_openings(input_bars); given && tf_multiplier(script_tf_) == 1)
                nights = internal::bars_from_their_nights(
                    given, input_bars, static_cast<std::size_t>(n_input), calendar_period_for(script_tf_),
                    syminfo_.timezone, syminfo_.session, run.read_row_stamps().value_or(internal::RowStamps::plain));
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
    const auto read = NativeExecutionConsumer::bound(*this).read_row_stamps(input_bars);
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
        keys.push_back(feed.cut == internal::FileCut::left_out ? std::nullopt
                                                               : internal::native_feed_period(feed.tf));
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
            const bool of_chart = !nights.empty() && f + 1 == keys.size();  // it is the last feed
            current = native_feed_periods(f, input_bars, n_input, evenings, of_chart ? nights.data() : nullptr);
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
        if (keys[f] != internal::daily_feed_period || native_security_feeds_[f].days_by_hours) continue;
        late_day_opens = internal::late_day_opens(syminfo_.timezone, syminfo_.session,
                                                  periods(f).stamps, input, n_input, directory);
        keep_late_opens_on_file(late_day_opens, native_security_feeds_[f].behind);
        break;
    }
    // Within the day a bar on file lies in the cell that the run counts for its date: where the date has hours of its
    // own, by these (aggregate_security_input). The host of a script can have put its dates in force by now.
    using Dates = internal::TradingCalendarScope;
    const bool own_hours = !syminfo_.session_corrections.empty()
        && !Dates::symbol_in_force(syminfo_.timezone, syminfo_.session);
    internal::EarlyOpenings answers;
    if (own_hours) answers.hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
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
        std::optional<Dates> dates;
        if (own_hours && state.aggregator.calendar_period() == CalendarPeriod::NONE)
            dates.emplace(nullptr, &daily_stamp_calendar_, &syminfo_, nullptr, &answers);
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
            return requested ? internal::requested_period(state.aggregator, daily_stamp_calendar_,
                state.aggregator.input_instant_ms(stamp), *requested, syminfo_.timezone, syminfo_.session)
                : std::nullopt;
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
            // A row that is stamped at the close ahead of its session counts from the usual opening on all the same. It
            // is a period of its own there, and the file's first one goes on behind it.
            const Bar* const row = std::lower_bound(input_bars, input_bars + n_input, usual,
                [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
            if (row != input_bars && state.aggregator.input_instant_ms(row[-1].timestamp) >= usual) return;
            if (internal::opens_late(usual, opens, input_bars, n_input, tz, session)) filed.put(usual, first);
        };
        // (a) A feed of the requested timeframe itself: one native bar per bucket, its stamps the evaluator's period
        // partition (a calendar aggregator; an intraday RATIO grid keeps its own buckets, so the stamps are inert
        // there). A later native bar under one label (a session the run's calendar coalesces, or a second bar that
        // ends in one cell) is the period's final print: keep it.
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
            const auto file_unit = calendar_period_for(native_security_feeds_[i].tf);
            for (std::size_t k = 0; k < bars.size(); ++k) {
                const Bar& bar = bars[k];
                // A shifted session changes the bucket key, but the feed may still stamp its bars on the nominal grid.
                const auto from = !requested ? bar.timestamp
                    : internal::bar_counts_from(bars, k, file_unit, syminfo_.timezone, syminfo_.session);
                const auto bounds = !requested ? std::nullopt : internal::period_on_list(
                    state.aggregator, daily_stamp_calendar_, state.aggregator.input_instant_ms(from), bars, k,
                    *requested, syminfo_.timezone, syminfo_.session);
                auto label = bounds ? bounds->open : nominal_label(bar.timestamp);
                if (fixed_clock && bar.timestamp != label && (!bounds || bar.timestamp != nominal_label(bar.timestamp)))
                    throw coded<std::runtime_error>(RunFailureCode::security_feed_refused,
                        {{"reason", "native_feed_grid"}, {"requested_tf", state.tf}},
                        "native fixed-period bar is off the requested grid");
                // Within the day one can go on behind the cell in which it opens (internal::last_on_file). It counts
                // for the one that ends it, and that cell asks for it by its own opening.
                const auto opening = [&](int64_t ms) {
                    const auto its = scheduled(ms);
                    return its ? its->open : state.aggregator.bar_label_ms(ms);
                };
                const auto seconds = state.aggregator.target_seconds();
                if (!in_days && !fixed_clock && (bar.timestamp != label
                        || !state.aggregator.holds_both(bar.timestamp, bar.timestamp + seconds * 1000 - 1))) {
                    const auto last = internal::last_on_file(bars, k, seconds,
                        {input_bars, static_cast<std::size_t>(n_input)}, syminfo_.timezone, syminfo_.session);
                    if (last != bar.timestamp) label = opening(opening(last));
                }
                if (!first_label_ms || from >= *first_label_ms) state.native_bars_by_label.put(label, bar);
            }
            file_at_usual_opening();
            break;
        }
        if (state.native_feed_index >= 0) continue;
        // (b) A calendar week / month with no feed of its own: TradingView's W/M bar is the native daily bars of the
        // period aggregated (see the header above), so build it from the installed daily feed, whose stamps become this
        // evaluator's period partition as well. A daily bar belongs to the W/M period of its TRADE DATE -- the
        // session-day its last chart bar falls in, the aggregator's own group under the native partition (a
        // 13:30Z-stamped NYSE:US_EQ_B bar is its session date's week; a 22:00Z-stamped ES1! bar opens the 17:00 CT
        // session of the NEXT trading date, so Sunday's bar is Monday's and starts the week; the Thu 07-03 17:00 stamp
        // that runs through the Independence-Day session to Mon 07-07 is Monday's week) -- and the bucket is labelled
        // by the group's first stamp, which is where the aggregator labels the bucket the chart's first bar of that
        // period opens (a holiday Monday leaves both on Tuesday). Periods the daily feed only partly covers yield
        // partial buckets, exactly as a partly covered chart would. Not so a script's last one (open_native_feeds).
        const CalendarPeriod period = state.aggregator.calendar_period();
        if (period != CalendarPeriod::WEEK && period != CalendarPeriod::MONTH) {
            continue;
        }
        // Nor do they make several weeks beside rows of weeks that hold other days than the run counts for them.
        for (std::size_t i = 0; i < native_security_feeds_.size(); ++i) {
            if (static_cast<int>(i) != days_on_file_for(period)) continue;
            if (!evenings) evenings = evenings_beside_days(i, input_bars, n_input);
            const auto& np = periods(i, *evenings);
            state.aggregator.set_native_periods(np.stamps, np.trade_instants,
                                                CalendarPeriod::DAY, directory, np.evenings);
            const auto& file = native_security_feeds_[i];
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
            // The first day of a month on file can lie in none of the listed days, as one that is stamped an hour ahead
            // of its opening. Rows of weeks ask for the month where the list opens it (aggregate_request_input). So it
            // is found there, too. One that is stamped at the close of a listed day counts for the next day on the
            // list, however far off that is, as behind a weekend.
            const bool of_weeks = calendar_period_for(input_tf_) >= CalendarPeriod::WEEK;
            std::optional<int64_t> opens_on_list;
            const auto opening_on_list = [&](int64_t stamp) -> std::optional<int64_t> {
                const auto& days = daily_stamp_calendar_;
                const auto* const next = std::upper_bound(days.begin(), days.end(), stamp,
                    [](int64_t ms, const auto& one) { return ms < one.first; });
                const bool at_close = next != days.begin() && next[-1].second == stamp;
                if (next == days.end() || (!at_close && next->first - stamp >= kMsPerDay)) return std::nullopt;
                const auto bounds = scheduled(next->first);
                return bounds ? std::optional<int64_t>(bounds->open) : std::nullopt;
            };
            const auto file_bar = [&] {
                state.native_bars_by_label.put(label, bucket);
                if (opens_on_list && *opens_on_list != label) state.native_bars_by_label.put(*opens_on_list, bucket);
            };
            for (std::size_t k = 0; k < file.rows().size(); ++k) {
                const Bar& day = file.rows()[k];
                const auto stamp = counted_from(state.aggregator, file, k, input_bars,
                                                static_cast<std::size_t>(n_input));
                // A Sunday's short day counts with the next session, and the data can begin behind its stamp with it. A
                // week or a month that lasts by the stamps on file has all of its days, or it isn't shown at all.
                const auto* const lasts = state.aggregator.own_period(stamp);
                const auto counts_from = state.aggregator.with_next_session(stamp, stamp);
                if (first_price_ms && (lasts ? lasts->second <= *first_price_ms : counts_from < *first_price_ms))
                    continue;
                // Its own stamp is one of the periods installed above. The session that it covers can
                // count for a later one, where a list names a day off behind it. The list has a Sunday's day where the
                // session opens that it counts with.
                const int64_t at = state.aggregator.has_native_periods() ? stamp
                    : session_covered_instant_ms(stamp, syminfo_.timezone, syminfo_.session);
                const auto now = filed(lasts ? stamp : counts_from, at);
                const bool goes_on = last && same_period(*last, now);
                if (last && !goes_on) file_bar();
                last = now;
                if (!goes_on) {
                    label = now.listed ? now.open : state.aggregator.bar_label_ms(at);
                    opens_on_list = now.listed || !of_weeks ? std::nullopt : opening_on_list(stamp);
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
            const auto& behind = file.behind;
            const auto rows_go_on = [&] { return same_period(*last, filed(behind.front(), behind.front())); };
            if (last && (behind.empty() || !rows_go_on())) file_bar();
            file_at_usual_opening();
            state.native_feed_index = static_cast<int>(i);
            break;
        }
        if (state.native_feed_index >= 0) continue;
        // (c) Several months with neither of the two on file, on rows that don't end with a month, such as weeks: they
        // have the prices of the exchange's single months. Which rows lie in them the calendar says, as without a file.
        const int singles = months_on_file(state.tf);
        if (singles < 0) continue;
        std::optional<int64_t> opened;  // the label of the bar at hand
        for (std::size_t row = 0; row < static_cast<std::size_t>(n_input); ++row) {
            const auto bounds = scheduled(input[row]);
            const auto label = bounds ? bounds->open : state.aggregator.bar_label_ms(input[row]);
            if (opened == label) continue;
            opened = label;
            if (const auto whole = joined_months(static_cast<std::size_t>(singles), state.aggregator, input[row]))
                state.native_bars_by_label.put(label, *whole);
        }
        if (state.native_bars_by_label.size) state.native_feed_index = singles;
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
    for (NativeSecurityFeed& feed : native_security_feeds_) {
        if (feed.bars.empty() || feed.days_by_hours
            || internal::native_feed_period(feed.tf) != internal::daily_feed_period) continue;
        const auto& behind = periods_behind(feed.behind, daily_stamp_calendar_);
        const auto last_date = behind.empty() ? feed.last_date_opens() : std::nullopt;
        const auto build = [&](NativeDayPartition& days, const std::vector<Bar>& opened, const std::vector<Bar>& file) {
            internal::PeriodStamps stamps;
            stamps.reserve(opened.size() + behind.size(), report_scratch_directory(), scratch_io_policy_for_run());
            for (const Bar& bar : opened) stamps.push_back(bar.timestamp);
            for (const int64_t open : behind) stamps.push_back(open);
            return build_native_day_partition(days, syminfo_.timezone,
                                              syminfo_.session, stamps, input_bars, n_input,
                                              cache_policy_for_run().feed_calendar_pages.capacity_bytes,
                                              report_scratch_directory(), daily_stamp_calendar_, &file,
                                              calendar_period_for(script_tf_) != CalendarPeriod::NONE, last_date);
        };
        // On a chart within the day trading on a day off that the run was told of counts for the bar behind it, also
        // where that one leaves it out and lies at its own session. The bar before doesn't last over it.
        const bool moves = script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay && !feed.behind_days_off.empty();
        auto moved = moves ? feed.rows() : std::vector<Bar>{}, moved_file = moves ? feed.bars : std::vector<Bar>{};
        for (const auto& [opens, own] : feed.behind_days_off) {
            const auto at = static_cast<std::size_t>(std::lower_bound(moved.begin(), moved.end(), own,
                [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; }) - moved.begin());
            if (at < moved.size() && moved[at].timestamp == own) moved[at].timestamp = moved_file[at].timestamp = opens;
        }
        const auto &rows = moves ? moved : feed.rows(), &filed = moves ? moved_file : feed.bars;
        const auto build_known = [&](NativeDayPartition& days, const std::vector<Bar>& opened,
                                     const std::vector<Bar>& file) {
            // Hours of several entries give a Saturday Monday's date, also one with a bar of its own on file. The list
            // of trading days (trading_day.hpp) knows that by the file and by the rows, which show the days off. A
            // chart of days or longer has both in one bar, and that one has Monday's date (docs/pages/mtf.md).
            internal::EarlyOpenings files;
            internal::RowsOfRun shown;
            std::optional<internal::TradingCalendarScope> known;
            const auto* const hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
            if (feed.on_file && hours && hours->dated() && input_bars && n_input > 0
                && internal::tf_is_shorter_than_day(script_tf_)) {
                files.days_on_file.push_back(feed.on_file);
                shown.take_history(input_bars, static_cast<std::size_t>(n_input),
                                   int64_t{1000} * internal::tf_to_clock_seconds(input_tf_));
                known.emplace(nullptr, nullptr, &syminfo_, &files, nullptr, nullptr, nullptr, nullptr, nullptr, false,
                              nullptr, &shown);
            }
            return build(days, opened, file);
        };
        build_known(chart_day_partition_, rows, filed);
        keep_late_opens_on_file(chart_day_partition_.late_opens, behind);
        if (feed.alone.empty()) return;
        // A day lasts over the session of a later date that has no bar. Its last row has that date then, and a week or
        // a month would count the day for it. So for these each such date is a day of its own.
        std::vector<Bar> opened, file;
        opened.reserve(feed.bars.size() + feed.alone.size());
        file.reserve(opened.capacity());
        auto alone = feed.alone.begin();
        for (std::size_t at = 0; at < feed.bars.size(); ++at) {
            const Bar& day = rows[at];
            for (; alone != feed.alone.end() && *alone < day.timestamp; ++alone) {
                opened.emplace_back().timestamp = *alone;
                file.push_back(opened.back());
            }
            opened.push_back(day);
            file.push_back(filed[at]);
        }
        auto days = std::make_shared<NativeDayPartition>();
        if (build_known(*days, opened, file)) feed.days_of_weeks = std::move(days);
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
    const auto bounds = requested ? internal::requested_period(state.aggregator, daily_stamp_calendar_,
        bar.timestamp, *requested, syminfo_.timezone, syminfo_.session) : std::nullopt;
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

int BacktestEngine::days_on_file_for(CalendarPeriod unit) const {
    const auto feed = std::find_if(native_security_feeds_.begin(), native_security_feeds_.end(),
        [](const auto& one) { return internal::native_feed_period(one.tf) == internal::daily_feed_period; });
    if (feed == native_security_feeds_.end()
        || (feed->short_days_end_rows && calendar_period_for(input_tf_) == unit)) return -1;
    return static_cast<int>(feed - native_security_feeds_.begin());
}

int64_t BacktestEngine::counted_from(const TimeframeAggregator& request, const NativeSecurityFeed& days,
                                     std::size_t at, const Bar* rows, std::size_t count) const {
    const auto& file = days.rows();
    auto stamp = file[at].timestamp;
    if (!request.has_own_periods()) return stamp;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    // Beside rows of a day the bars have the stamps of these.
    if (calendar_period_for(input_tf_) == CalendarPeriod::NONE) {
        // One that ends at its stamp doesn't begin there.
        if (!days.ends_at_stamps) stamp = std::max(stamp, days.bars[at].timestamp);
        const auto ends = days.own_periods ? std::optional<int64_t>((*days.own_periods)[at].second) : std::nullopt;
        const auto last = internal::last_of_day(days.priced.empty() ? file : days.priced, at,
                                                days.bars[at].timestamp, stamp, ends, rows, count, tz, session);
        const auto* const holds = request.own_period(stamp);
        if (holds ? holds->second <= last : request.own_period(last) != nullptr) return last;
    }
    if (request.own_period(stamp)) return stamp;
    const auto opens = internal::TradingPeriod::with_next_session(stamp, stamp, tz, session);
    return request.own_period(opens) ? opens : stamp;
}

void BacktestEngine::apply_request_calendar(TimeframeAggregator& aggregator) const {
    // On the grid of a chart aggregate_request_input asks a bar that waits once more,
    // with each input whose next one is known.
    aggregator.set_early_close_completes(!requests_wait_for_close());
    // Bars of the requested timeframe come first, and for several weeks or months the exchange's single ones that last
    // up to their next stamps. Any other week or month is made of the exchange's days, and several days are made of the
    // run's own rows. In its own timeframe a chart that the run joins from days has its own bars.
    const NativeSecurityFeed *exact = nullptr, *single = nullptr, *daily = nullptr;
    const SessionDates* late = nullptr;  // the single ones on file that close with trading on a day off
    const auto unit = aggregator.calendar_period();
    const int asked = aggregator.period_count();
    const bool of_chart = calendar_period_for(script_tf_) == unit && tf_multiplier(script_tf_) == asked;
    // Weeks and months that are cut with the days last so for a request of their own timeframe alone.
    const auto own = [](const NativeSecurityFeed& feed) {
        return feed.own_periods == feed.with_days ? nullptr : feed.own_periods;
    };
    const auto lasting = [&](const NativeSecurityFeed& feed) {
        return own(feed) || of_chart ? own(feed) : feed.among_days;
    };
    // Among rows of a day such a week has all of the day that its end cuts. Several weeks keep the run's own days.
    const bool of_days = calendar_period_for(input_tf_) == CalendarPeriod::DAY;
    // A short day, such as a Sunday's evening, stays in a week or a month of the exchange that ends with it.
    const bool ends_short = std::any_of(native_security_feeds_.begin(), native_security_feeds_.end(),
        [&](const auto& feed) { return feed.short_days_end_rows && calendar_period_for(feed.tf) == unit; });
    aggregator.set_days_laid(!of_chart && !ends_short && NativeExecutionConsumer::bound(*this).days_laid_by_date());
    if (unit != CalendarPeriod::NONE && !aggregator.several_days())
        for (const auto& feed : native_security_feeds_) {
            const int count = calendar_period_for(feed.tf) == unit ? tf_multiplier(feed.tf) : 0;
            if (!exact && count == asked && feed.cut != internal::FileCut::left_out) exact = &feed;
            if (count == 1 && lasting(feed) && !(of_days && own(feed))) single = &feed;
            if (count == 1 && asked > 1) late = feed.late_ends.get();
            if (internal::native_feed_period(feed.tf) == internal::daily_feed_period) daily = &feed;
        }
    const auto* const file = exact ? exact : single ? single : daily;
    aggregator.set_cut_days(file ? file->cut_days : nullptr);
    const bool with_days = exact && exact->with_days;
    const auto periods = with_days ? (of_chart ? exact->own_periods : exact->with_days)
        : file ? lasting(*file) : nullptr;
    if (!periods) {
        // The list ends the bars of any other file, but for the single ones that go on into a later day of it.
        const auto over = file ? file->over_listed : nullptr;
        if (!over) return aggregator.set_own_periods(nullptr);
        if (file == exact) return aggregator.set_own_periods(over, false);
        const auto requested = native_calendar::parse_timeframe(
            std::to_string(asked) + (unit == CalendarPeriod::WEEK ? "W" : "M"));
        return aggregator.set_own_periods(!requested ? nullptr : internal::joined_over_listed(
            *over, *requested, daily_stamp_calendar_, syminfo_.timezone, syminfo_.session), false);
    }
    const auto& behind = file->behind;
    const auto* const days = daily && daily->own_periods && !daily->own_periods->empty() ? daily->own_periods.get()
                                                                                         : nullptr;
    aggregator.set_own_periods(file == exact ? periods
        : internal::joined_on_file(*periods, file == daily ? CalendarPeriod::DAY : unit, unit, asked,
                                   aggregator.week_count(),
                                   behind.empty() ? std::nullopt : std::optional<int64_t>(behind.front()),
                                   days ? std::optional<int64_t>(days->front().first) : std::nullopt,
                                   file->first_rows, syminfo_, late));
    aggregator.open_with_rows_ahead(file->rows_from, daily_stamp_calendar_);
}

}  // namespace pineforge
