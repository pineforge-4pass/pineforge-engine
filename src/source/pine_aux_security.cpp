#include <pineforge/source/pine_strategy_host.hpp>
/*
 * pine_aux_security.cpp — requests can use a feed separate from the chart.
 */

#include "../canonical_json.hpp"
#include "../engine_internal.hpp"
#include "../native_execution_consumer.hpp"
#include "../timezone.hpp"
#include "pine_host_reads.hpp"
#include <pineforge/run_failure.hpp>

#include <pineforge/ta.hpp>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pineforge {
using namespace source;

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1

namespace {

// The date of a row or of a chart bar with this stamp. Midnight in UTC can be an opening as well, as at 19:00 in
// Chicago's summer, and with a night apart from the day Monday's can be on Friday. Right behind it no stamp is a date.
int64_t date_of_row(int64_t stamp, CalendarPeriod unit, const SymInfo& symbol,
                    internal::RowStamps stamps = internal::RowStamps::plain) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto day = stamps == internal::RowStamps::plain && internal::TradingPeriod::only_a_date(stamp, tz)
        ? internal::TradingCalendarScope::usual_day(stamp, tz, session) : std::nullopt;
    const bool opens = day && day->trades && day->from == stamp;
    return internal::TradingPeriod::row_date(opens ? stamp + 1 : stamp, unit, tz, session, stamps);
}

// Daily rows that can be those of a weekday off or of the day behind it, and nothing tells which.
struct OpenDates {
    int count = 0;
    int64_t by_hours = 0, last = 0;  // the first of them: its date by the hours, and the last one that it can have
};

// The run says so once.
void warn_of_open_dates(const BacktestEngine& host, const std::string& chart_tf, const OpenDates& dates,
                        const char* or_by_profile) noexcept {
    try {
        const auto text = [](int64_t day) {
            const auto date = native_calendar::native_civil_date(day);
            char all[48];
            std::snprintf(all, sizeof all, "%04lld-%02d-%02d", static_cast<long long>(date.year), date.month, date.day);
            return std::string(all);
        };
        const auto by_hours = text(dates.by_hours), last = text(dates.last);
        std::string args = "{\"days\":" + std::to_string(dates.count) + ",\"first_day\":\"" + last + "\",\"hint\":";
        internal::canonical_json::append_json_string(args,
            "the daily bar stamped on the evening before " + by_hours + " can be that of " + by_hours + " or of " + last
                + ". Name all days off in session_holidays, also those of the same year ahead of your first bar, such"
                  " as 1 January" + or_by_profile
                + "; else a month or a week beside such a day can show the price of the next one's first day");
        args += ",\"requested_tf\":";
        internal::canonical_json::append_json_string(args, chart_tf);
        auto& run = NativeExecutionConsumer::bound(host);
        run.withdraw_run_warning(-1, "untold_days_without_bars");  // of the same days
        run.record_live_run_warning(-1, "weekday_without_bars_counted", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

// The rows of a feed beside the chart are stamped where a session closes, and no price tells whether each ends there.
// The run says so once.
void warn_of_stamps_at_a_close(const BacktestEngine& host, const std::string& session,
                               const std::string& rows_tf) noexcept {
    try {
        std::string args =
            "{\"hint\":\"The bars of the auxiliary feed are stamped at the session's close, so each can be the one that"
            " ends there or the one that opens next, and no bar of the chart opens at a price that tells it. The run"
            " takes each for the one that ends there. Stamp them at the session's opening: else a bar of the chart can"
            " show the first price behind its end.\",\"session\":";
        internal::canonical_json::append_json_string(args, session);
        args += ",\"timeframe\":";
        internal::canonical_json::append_json_string(args, rows_tf);
        NativeExecutionConsumer::bound(host).record_live_run_warning(-1, "days_stamped_at_a_close", args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

// The daily bars of which nothing tells whether each is that of a weekday off or of the day behind it: its date by the
// hours, and the last one that it can have. `laid`: the same bars with the stamps of the rows beside them, if some have
// others. Such a row tells the date.
std::vector<std::pair<int64_t, int64_t>> days_left_open(const Bar* days, std::size_t count,
                                                        internal::RowStamps stamps, const SymInfo& symbol,
                                                        const std::vector<Bar>& laid = {}) {
    using Period = internal::TradingPeriod;
    std::vector<std::pair<int64_t, int64_t>> open;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours) return open;
    // Where the night runs into the day, an exchange can join a holiday with the next trading date, as many do for
    // futures. The bar of both is stamped on the evening before the holiday.
    const bool apart = native_calendar::has_split_night(*hours);
    const bool joins = !apart && stamps == internal::RowStamps::plain
        && internal::session_trading_date_shift_days(session) != 0;
    if (!apart && !joins) return open;
    const internal::TradingCalendarScope lists(nullptr, nullptr, &symbol);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto date_of = [&](const Bar& row) {
        return Period::row_date(row.timestamp, CalendarPeriod::DAY, tz, session, stamps);
    };
    for (std::size_t i = 1; i < count; ++i) {
        const auto stamp = days[i - 1].timestamp;
        if (days[i].timestamp - stamp <= int64_t{1000} * kSecPerDay
            || (!laid.empty() && laid[i - 1].timestamp != stamp)) continue;
        const auto date = date_of(days[i - 1]);
        const auto last = Period::last_date(stamp, date, date_of(days[i]), symbol, stamps, joins);
        if (last != date) open.emplace_back(date, last);
    }
    // Where Mondays open on Sunday's evening, each night apart from the day lies right in front of it.
    const auto on_sunday = [&](const Bar& row) {
        std::tm local{};
        decompose_ms_local(row.timestamp, tz, local);
        return local.tm_wday == 0;
    };
    if (apart && !open.empty() && std::any_of(days, days + count, on_sunday)) open.clear();
    return open;
}

// Takes out those whose date the exchange's own days name: with stamps at midnight, or where each day ends.
void leave_out_named(std::vector<std::pair<int64_t, int64_t>>& open, const std::vector<Bar>& file,
                     const SymInfo& symbol) {
    using Period = internal::TradingPeriod;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const internal::TradingCalendarScope lists(nullptr, nullptr, &symbol);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto stamps = internal::row_stamps(file.data(), file.size(), CalendarPeriod::DAY, tz, session);
    std::vector<int64_t> named;
    for (const Bar& day : file)
        if (stamps == internal::RowStamps::own_close || Period::only_a_date(day.timestamp, tz))
            named.push_back(Period::row_date(day.timestamp, CalendarPeriod::DAY, tz, session, stamps));
    open.erase(std::remove_if(open.begin(), open.end(), [&](const auto& dates) {
        const auto its = std::lower_bound(named.begin(), named.end(), dates.first);
        return its != named.end() && *its <= dates.second;
    }), open.end());
}

// Takes out those with which the chart bar of their own date closes, for a week or a month closes with its last day.
// `days` are the exchange's bars with their `stamps`, and `rows` the chart's own ones of `unit`, where they open.
void leave_out_closing(std::vector<std::pair<int64_t, int64_t>>& open, const std::vector<Bar>& days,
                       internal::RowStamps stamps, const PineScheduler::InputView& rows, CalendarPeriod unit,
                       const SymInfo& symbol) {
    const internal::TradingCalendarScope lists(nullptr, nullptr, &symbol);
    const NativeDayPartitionScope by_hours(nullptr);
    // The first bar behind the one that holds `date`.
    const auto behind = [&](int64_t date, const Bar* first, const Bar* end, CalendarPeriod of,
                            internal::RowStamps how) {
        return std::partition_point(first, end, [&](const Bar& bar) {
            return internal::TradingPeriod::row_date(bar.timestamp, of, symbol.timezone, symbol.session, how) <= date;
        });
    };
    const auto *const first_day = days.data(), *const end = first_day + days.size();
    open.erase(std::remove_if(open.begin(), open.end(), [&](const auto& dates) {
        const auto* const day = behind(dates.first, first_day, end, CalendarPeriod::DAY, stamps);
        const auto* const bar = behind(dates.first, rows.begin(), rows.end(), unit, internal::RowStamps::plain);
        return day != first_day && bar != rows.begin() && day[-1].close == bar[-1].close;
    }), open.end());
}

// An instant of the first day that the chart bar at `stamp` holds. A week or a month on file can begin with a Sunday's
// short day, which counts with the next session.
int64_t in_first_day(int64_t stamp, CalendarPeriod period, const SymInfo& symbol, const SessionDates& listed) {
    const auto covered = session_covered_instant_ms(stamp, symbol.timezone, symbol.session);
    return period < CalendarPeriod::WEEK ? covered
        : internal::TradingPeriod::with_next_session(stamp, covered, symbol.timezone, symbol.session, &listed);
}

}  // namespace

void source::PineStrategyHost::warn_of_open_days(const std::string& timeframe, bool ahead) const noexcept {
    try {
        const auto unit = calendar_period_for(timeframe), of_rows = calendar_period_for(input_tf_);
        // Beside weeks or months that are the run's own bars a request without lookahead shows the last of the
        // exchange's days that is over with the chart bar.
        const bool single = !ahead && of_rows >= CalendarPeriod::WEEK
            && internal::native_feed_period(timeframe) == internal::daily_feed_period;
        // Shorter bars show each date, and the list of all trading days names them. Weeks and months on file are whole.
        const bool joined = unit >= CalendarPeriod::WEEK && internal::same_timeframe(input_tf_, "1D");
        if (foreign_context_ || !symbol_calendar_.empty() || scheduler_uses_aux_security_feed()
            || (!single && (!joined || official_bars(timeframe)))) return;
        // One look is enough for all requests of the run. The exchange's own days beside the rows make the weeks.
        auto& days = chart_clock_.open_days;
        if (!days) {
            days.emplace();
            // Rows that the run has moved to their openings have named their dates by other stamps.
            const auto rows = scheduler_.retained_input();
            if (joined && !NativeExecutionConsumer::bound(*this).rows_moved_to_openings())
                *days = days_left_open(rows.data(), rows.size(), row_stamps(), syminfo_);
            for (const auto& feed : native_security_feeds_) {
                if (internal::native_feed_period(feed.tf) != internal::daily_feed_period) continue;
                const auto* const bars = feed.bars.data();
                const auto count = feed.bars.size();
                // A chart that the run joins from its rows asks these alone for the dates.
                if (!days->empty() && !native_aggregates_input_bars()) leave_out_named(*days, feed.bars, syminfo_);
                const auto stamps = internal::row_stamps(bars, count, CalendarPeriod::DAY, syminfo_.timezone,
                                                         syminfo_.session);
                if (days->empty()) *days = days_left_open(bars, count, stamps, syminfo_, feed.opened);
                if (single) leave_out_closing(*days, feed.bars, stamps, rows_at_openings(), of_rows, syminfo_);
            }
        }
        // The bars that can show a price from behind their end.
        const auto& shown = single ? script_tf_ : timeframe;
        const auto begins = [&](int64_t date) {
            return internal::joined_period(date, calendar_period_for(shown), tf_multiplier(shown)).first;
        };
        OpenDates open;
        for (const auto& bar : *days)
            if (begins(bar.first) != begins(bar.second) && !open.count++)
                open.by_hours = bar.first, open.last = bar.second;
        if (open.count) warn_of_open_dates(*this, shown, open, or_by_profile());
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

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
        const Bar* chart_bars, int n_chart, const std::string& chart_tf, const Bar* cuts,
        std::optional<int64_t> rows_end) {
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
    // A bar that the run joins begins there with the opening that the calendar gives it (chart_bar_openings).
    const auto key_at = [&](int64_t instant) {
        return session_period_open_ms(instant, syminfo_.timezone, syminfo_.session, chart_period);
    };
    int64_t first_chart_key = 0, last_chart_key = 0;
    for (int i = 0; i < n_chart; ++i) {
        // Key each native bar by the session it COVERS: OANDA stamps daily
        // bars at the 17:00 ET break, one hour before the 1800-1700 session
        // the bar actually carries, and the raw stamp would key one session
        // too early -- the tail prefilter below would then drop the last
        // bar's entire slice as beyond last_chart_key.
        const int64_t stamp = chart_bars[i].timestamp;
        const int64_t key = calendar_chart
            ? key_at(in_first_day(stamp, chart_period, syminfo_, symbol_calendar_)) : stamp;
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
        // The first bar can begin with a short session on a day that the list leaves out. Its rows go by the clock.
        if (!i) first_chart_key = calendar_chart
            ? std::min(key, key_at(session_covered_instant_ms(stamp, syminfo_.timezone, syminfo_.session))) : key;
        last_chart_key = key;
    }
    // On the list of all trading days the first day can open with the night in front of a day off, and so can the first
    // bar that the run joins (bars_with_nights_ahead). By the hours the rows of that night have a key of their own,
    // ahead of the day's. So have the days of a file, if their stamps lie ahead of the listed opening.
    if (calendar_chart && !rows_end
        && (cuts_requests_by_chart_bars() || dated_session(symbol_calendar_, chart_bars[0].timestamp)))
        first_chart_key = std::min(first_chart_key, session_period_open_ms(
            cuts[0].timestamp, syminfo_.timezone, syminfo_.session, chart_period));
    // The last bar of a chart of several days or weeks goes on after the one it opens in.
    if (calendar_chart) last_chart_key = session_period_open_ms(
        aux_security_last_period_ms(chart_bars[n_chart - 1].timestamp),
        syminfo_.timezone, syminfo_.session, chart_period);
    // The dates have told it already.
    const int64_t known_until = rows_end ? std::numeric_limits<int64_t>::max()
                                         : last_chart_rows_end(chart_bars[n_chart - 1].timestamp);
    std::size_t chart_index = 0;
    if (calendar_chart) {
        const int64_t first_chart_timestamp = cuts[0].timestamp;
        internal::FeedCalendar clock;
        int64_t period_key = 0, until = std::numeric_limits<int64_t>::min();
        for (std::size_t aux_index = 0; aux_index < aux_security_bars_.size(); ++aux_index) {
            const int64_t aux_timestamp = aux_security_bars_[aux_index].timestamp;
            if (aux_timestamp >= known_until) break;
            // The bars go forward in time: ask again only where the answer can change.
            if (!rows_end && aux_timestamp >= until) period_key = internal::period_open_until(
                aux_timestamp, syminfo_.timezone, syminfo_.session, chart_period, clock, until);
            // History before the first chart open is fed independently.
            if (aux_timestamp < first_chart_timestamp
                || (rows_end ? aux_timestamp >= *rows_end
                             : period_key < first_chart_key || period_key > last_chart_key)) {
                continue;
            }
            while (chart_index + 1 < static_cast<std::size_t>(n_chart)
                   && cuts[chart_index + 1].timestamp <= aux_timestamp) {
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
            if (aux_timestamp >= known_until) break;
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

int64_t source::PineStrategyHost::chart_bar_date(int64_t open) const {
    using Stamps = internal::RowStamps;
    const bool on_file = !cuts_requests_by_chart_bars();
    const auto stamps = on_file
        ? NativeExecutionConsumer::bound(*this).read_row_stamps().value_or(Stamps::plain) : Stamps::plain;
    // The stamp of its file tells it, and not the opening that the hours give it, unless that stamp is a close.
    const auto stamp = on_file ? stamp_of_row(open) : open;
    const bool opened = stamp != open && stamps != Stamps::plain;
    return date_of_row(opened ? open : stamp, calendar_period_for(script_tf_), syminfo_,
                       opened ? Stamps::plain : stamps);
}

source::PineStrategyHost::DatedCuts source::PineStrategyHost::cut_by_dates(
        const ::pineforge::detail::AuxBars& rows, const std::string& rows_tf,
        const Bar* chart_bars, int n_chart) const {
    using Stamps = internal::RowStamps;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto unit = calendar_period_for(rows_tf), chart_unit = calendar_period_for(script_tf_);
    DatedCuts cut{std::vector<Bar>(chart_bars, chart_bars + n_chart), 0,
                  internal::row_stamps(rows.data(), rows.size(), unit, tz, session)};
    using Period = internal::TradingPeriod;
    // Where Mondays open on Sunday's evening, each night lies right in front of its day.
    std::optional<bool> sundays;
    const auto opens_on_sunday = [&] {
        if (!sundays)
            sundays = cut.stamps == Stamps::plain
                && std::any_of(rows.data(), rows.data() + rows.size(), [&](const Bar& day) {
                       std::tm local{};
                       decompose_ms_local(day.timestamp, tz, local);
                       return local.tm_wday == 0;
                   });
        return *sundays;
    };
    // The night in front of a day off can open the day behind it. If nobody has told the run of that day off, the row
    // in front of `row` can so have a later date than its stamp says (TradingPeriod::last_date) and belong to the
    // later of two chart bars. The prices can tell: a chart bar closes with its last day and opens with its first one.
    // Where they don't, the later bar has the row, because in the earlier one it would show a price from behind that
    // bar's end. Ahead of the first chart bar lies the history, and only the prices take such a row out of it.
    // A requested month counts the row by its stamp all the same, and no price tells where one ends inside a week. So
    // the run warns of such a month, and of a chart bar whose prices tell nothing.
    const bool single_days = unit == CalendarPeriod::DAY && tf_multiplier(rows_tf) == 1 && symbol_calendar_.empty();
    std::size_t row = 0;
    // The dates of `row` and of the one in front of it, and the last one that this can have.
    std::optional<int64_t> day, day_before, last_before;
    bool asked = false;  // whether a chart bar has asked for the row in front of `row`
    OpenDates open;
    const auto read_row = [&] {
        day = date_of_row(rows.timestamp(row), unit, syminfo_, cut.stamps);
        last_before = day_before;
        asked = false;
        if (!single_days || !day_before) return;
        const auto last = Period::last_date(rows.timestamp(row - 1), *day_before, *day, syminfo_, cut.stamps);
        if (last > *day_before && !opens_on_sunday()) last_before = last;
    };
    const auto ends_month = [&] {
        const auto month = [](int64_t date) { return native_calendar::native_civil_date(date).month; };
        return last_before != day_before && month(*last_before) != month(*day_before);
    };
    const auto note = [&] {
        if (!open.count++) open.by_hours = *day_before, open.last = *last_before;
    };
    const auto goes_with_later = [&](int64_t date, const Bar* earlier, const Bar* later) {
        if (last_before == day_before || *last_before < date) return false;
        const Bar& last = rows[row - 1];
        const bool opens = later && later->open == last.open, closes = earlier && earlier->close == last.close;
        const bool goes = opens || (earlier && !closes);
        const bool told = opens || closes || (row > 1 && earlier && rows[row - 2].close == earlier->close);
        // Behind the last chart bar no request reads the row.
        if (!std::exchange(asked, true) && earlier && (!told || (goes && later && ends_month()))) note();
        return goes;
    };
    // Behind a night apart from the day a Saturday that nobody told has Monday's date, and then two rows have the same
    // one. But a chart bar that opens behind the Saturday's close leaves that row to the one in front of it.
    std::optional<int64_t> opens_at;  // where `later` opens, if its stamp is that
    const auto over_by_then = [&] {
        if (!opens_at || cut.stamps != Stamps::plain || row + 1 == rows.size()
            || date_of_row(rows.timestamp(row + 1), unit, syminfo_) != *day) return false;
        const auto close = Period::close_of_date(rows.timestamp(row), tz, session);
        return close && *close <= *opens_at
            && Period::extra_day(session_close_date(*close, tz), tz, session) != Period::ExtraDay::none;
    };
    // The stamp of the first row with this date or a later one: from there on the rows are those of `later`.
    const auto first_from = [&](int64_t date, const Bar* earlier, const Bar* later) {
        for (; row < rows.size(); ++row) {
            if (!day) read_row();
            if (*day >= date && !over_by_then())
                return rows.timestamp(goes_with_later(date, earlier, later) ? row - 1 : row);
            if (earlier && !asked && ends_month()) note();
            day_before = std::exchange(day, std::nullopt);
        }
        return std::numeric_limits<int64_t>::max();
    };
    int64_t date = std::numeric_limits<int64_t>::min();
    const Bar* earlier = nullptr;
    bool opens_alike = false;  // whether a chart bar opens at the price of its first row
    const bool on_file = !cuts_requests_by_chart_bars();
    const bool at_openings = !on_file || NativeExecutionConsumer::bound(*this).read_row_stamps()
                                                 .value_or(Stamps::plain) == Stamps::plain;
    for (Bar& bar : cut.bars) {
        date = chart_bar_date(bar.timestamp);
        const auto stamp = on_file ? stamp_of_row(bar.timestamp) : bar.timestamp;
        opens_at.reset();
        if (at_openings && !Period::only_a_date(stamp, tz)) opens_at = stamp;
        bar.timestamp = first_from(date, earlier, &bar);
        opens_alike = opens_alike || (row < rows.size() && rows[row].open == bar.open);
        earlier = &bar;
    }
    opens_at.reset();
    // Rows at the last closes before them have the same stamps. Those that the prices show have their openings by now.
    if (cut.stamps == Stamps::own_close && !opens_alike) warn_of_stamps_at_a_close(*this, session, rows_tf);
    // The last one goes on up to the end of its last day, week or month, and one that the run joins no further than the
    // run's own last row.
    const auto last_date = [&](int64_t ms, CalendarPeriod period) {
        const auto day = std::max(date, date_of_row(ms, CalendarPeriod::DAY, syminfo_));
        return period < CalendarPeriod::WEEK ? day : internal::joined_period(day, period, 1).last;
    };
    const auto opens = chart_bars[n_chart - 1].timestamp;
    auto last = last_date(aux_security_last_period_ms(opens), chart_unit);
    if (const auto own = rows_at_openings(); joins_chart_bar(opens) && !own.empty())
        last = std::min(last, last_date(own.back().timestamp, row_unit()));
    cut.end = first_from(last + 1, earlier, nullptr);
    if (open.count) warn_of_open_dates(*this, script_tf_, open, or_by_profile());
    // One without a row of its own ends ahead of the next row.
    auto next = cut.end;
    for (auto bar = cut.bars.rbegin(); bar != cut.bars.rend(); ++bar)
        next = bar->timestamp = std::min(bar->timestamp, next - 1);
    return cut;
}

// An instant in the last day or week of the chart bar that opens at `open`.
int64_t source::PineStrategyHost::aux_security_last_period_ms(int64_t open) const {
    if (const auto end = stamped_end(open)) return *end - 1;
    const auto first = in_first_day(open, chart_clock_.period.value_or(CalendarPeriod::NONE), syminfo_,
                                    symbol_calendar_);
    if (!chart_clock_.frame || chart_clock_.frame->count() == 1) {
        // On the list of all trading days that one can open in front of a day off, and by the hours alone it would
        // have the date of the day off there. Its last moment has its own.
        const auto* const day = dated_session(symbol_calendar_, first);
        return day ? day->second - 1 : first;
    }
    const auto close = chart_bar_close_ms(open);
    return is_na(close) ? first : std::max(first, close - 1);
}

int64_t source::PineStrategyHost::last_chart_rows_end(int64_t open) const {
    constexpr auto always = std::numeric_limits<int64_t>::max();
    const bool joins = joins_chart_bar(open);
    const auto rows = rows_at_openings();
    const auto& timeframe = joins ? input_tf_ : script_tf_;
    const bool within_day = calendar_period_for(timeframe) == CalendarPeriod::NONE;
    if (joins ? rows.empty() : !within_day) return always;
    const auto& run = NativeExecutionConsumer::bound(*this);
    const auto stamp = joins ? rows.back().timestamp : open;
    const auto bar = joins ? run.input_calendar_interval(stamp) : run.script_calendar_interval(stamp);
    // A bar outside the hours, or on another grid than theirs, lasts as long as its timeframe says.
    const bool by_hours = bar && stamp < bar->last_traded_close_ms
        && (stamp == bar->open_ms || stamp == bar->eligible_open_ms);
    if (bar && (by_hours || !within_day)) return bar->next_input_open_ms;
    const int64_t seconds = within_day ? request_clock_seconds(timeframe) : 0;
    return seconds > 0 ? stamp + seconds * 1000 : always;
}

std::size_t source::PineStrategyHost::known_feed_rows(
        const ::pineforge::detail::AuxBars& rows, std::size_t chart_index, std::size_t end) const {
    if (chart_index + 1 != aux_security_chart_begin_.size()) return rows.size();
    const auto open = request_chart().rows[chart_index].timestamp;
    const auto own = rows_at_openings();
    if (!joins_chart_bar(open) || own.empty()) return rows.size();
    const auto& run = NativeExecutionConsumer::bound(*this);
    // The stamp of a day can lie ahead of its hours, as midnight does.
    const auto stamp = own.back().timestamp;
    const auto day = row_unit() == CalendarPeriod::NONE ? std::nullopt : run.input_calendar_interval(stamp);
    const auto bar = run.script_calendar_interval(day ? day->open_ms : stamp);
    return bar && last_chart_rows_end(open) < bar->next_period_open_ms ? end : rows.size();
}

std::optional<int64_t> source::PineStrategyHost::aux_security_calling_close_ms() const {
    // The engine's own bar can stand at its close already: a chart bar gathered
    // from smaller ones calculates there.
    return aux_security_close_ms(chart_bar_at_opening()->timestamp);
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

int64_t source::PineStrategyHost::aux_security_first_row_ms(int64_t open, int64_t first_row_ms) const {
    const auto beside = chart_open_beside_feed(open, first_row_ms, aux_security_input_tf_);
    if (beside != open || internal::tf_is_shorter_than_day(aux_security_input_tf_)) return beside;
    using Period = internal::TradingPeriod;
    using Stamps = internal::RowStamps;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto stamp = stamp_of_row(open), stamped = std::max(open, stamp);
    // Two openings compare as they are: a chart bar from 4:00 on is ahead of a day from 9:30 on.
    const auto opens = [&](int64_t at, Stamps kind) { return kind == Stamps::plain && !Period::only_a_date(at, tz); };
    const auto of_chart = NativeExecutionConsumer::bound(*this).read_row_stamps().value_or(Stamps::plain);
    // At the last close in front of it a chart bar opens with the first day that it holds, wherever the hours open it.
    if (of_chart == Stamps::last_close) return std::numeric_limits<int64_t>::max();
    const bool chart_opens = opens(stamp, of_chart);
    // A night apart from the day can trade in front of a day off. "Then it counts for the next day that trades, and
    // this day opens there. The run's own bars show it, [...] longer ones by their stamps" (docs/pages/timeframes.md).
    // The hours alone open that day on a later evening. So a chart bar that is stamped on the evening of a date without
    // a row opens with the first day that it holds.
    const auto opens_with_later_day = [&] {
        constexpr auto day = CalendarPeriod::DAY;
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        if (first_row_ms <= stamped || !hours || !native_calendar::has_split_night(*hours)) return false;
        const NativeDayPartitionScope nominal(nullptr);
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return session_period_open_ms(stamped, tz, session, day) == stamped
            && session_period_close_ms(stamped, tz, session, day) < first_row_ms;
    };
    if (chart_opens && opens_with_later_day()) return std::numeric_limits<int64_t>::max();
    if (chart_opens && opens(first_row_ms, chart_clock_.feed_stamps)) return stamped;
    const auto trading_days = scoped_trading_days();
    const auto date = date_of_row(first_row_ms, calendar_period_for(aux_security_input_tf_), syminfo_,
                                  chart_clock_.feed_stamps);
    return date <= chart_bar_date(open) ? std::numeric_limits<int64_t>::max() : stamped;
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
            pine_feed_security_eval_state(state, *chart_bar_at_opening(), true, next_open, close);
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
    const auto calling_bar = chart_bar_at_opening();
    if (!calling_bar) {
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
    if (idx == 0) feed_aux_history(aux_security_bars_, rows_before_chart(
        aux_security_input_tf_, calling_bar->timestamp, first_row_ms));
    // When the next chart bar opens. After the last one the symbol's hours say it.
    const auto next_chart_open = [&]() -> std::optional<int64_t> {
        const auto chart = request_chart().rows;
        if (idx + 1 < chart.size()) return chart[idx + 1].timestamp;
        const auto stamp = scheduler_.current_script_bar()->timestamp;
        // Behind a bar that is stamped where it ends comes the next day that trades.
        if (stamp != calling_bar->timestamp && NativeExecutionConsumer::bound(*this).rows_end_at_stamps()) {
            const auto trading_days = scoped_trading_days();
            const NativeDayPartitionScope by_hours(nullptr);
            if (const auto closes = internal::TradingPeriod::next_close(stamp, syminfo_.timezone, syminfo_.session))
                return opening_of_row(*closes);
        }
        const auto open = pine_time_offset(stamp, -1, "", "", "", 0, false);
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
    // As for a request that the script makes: by the stamp that the chart's bar has for the requests.
    const auto chart_open = aux_security_first_row_ms(request_chart().rows[idx].timestamp, first_ms);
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
        begin_request_slice(state, stamped_opening(state, request.opening, chart_open), chart_open);
        request.site = &pine;
        // A site that the second feed serves takes that feed's bars only. One of whole
        // bars has had its own (publish_native_intrabar_requests), an array of the chart's
        // own timeframe takes the chart bar itself, and one without any bar takes none.
        request.served = !pine.finer_feed_served && !pine.no_loaded_bars
            && !pine.uses_native_intrabar_feed() && !pine.takes_chart_bar();
        request.stepped = false;
        request.rest = RequestInputs::Rest::ask;
    }

    const auto known = known_feed_rows(aux_security_bars_, idx, end);
    // Keep the native chart slice intact across session and date boundaries.
    for (std::size_t i = begin; i < end; ++i) {
        // The last one can end a period together with the chart bar, so it goes by itself.
        i = feed_settled_inputs(aux_security_bars_.data(), i, end - 1);
        const Bar aux_bar = aux_security_bars_[i];  // a copy: a request can read other rows meanwhile
        const bool calling_bar_complete = (i + 1 == end);
        // The next input can belong to the next chart bar.
        std::optional<int64_t> next;
        if (i + 1 < known) next = aux_security_bars_.timestamp(i + 1);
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
