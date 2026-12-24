#include <pineforge/source/pine_strategy_host.hpp>
/*
 * Which requests the second, finer auxiliary feed serves.
 *
 * The feed itself (bars, checks, one slice per chart bar, digest) is the
 * kernel's AuxFinerFeed. This file is the Pine side: a plain request.security
 * site whose timeframe is finer than the first auxiliary feed's has no loaded
 * bar there and reads na (PineSecurityEvalState::no_loaded_bars). With the
 * second feed installed, such a site is served from it instead when its
 * timeframe is a whole multiple of that feed's. Array readers take the
 * same feed's slice before the first chart calculation.
 */

#include "../engine_internal.hpp"
#include "../native_execution_consumer.hpp"
#include "../session_grid_policy.hpp"
#include "../timezone.hpp"
#include <pineforge/aux_finer_feed.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <ctime>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace pineforge {
using namespace source;

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1

bool source::PineStrategyHost::set_aux_security_finer_feed(const Bar* bars, int n,
                                                           const std::string& input_tf) {
    guard_native_mutation("set_aux_security_finer_feed");
    if (n == 0) {
        aux_security_finer_feed_.reset();
        return true;
    }
    auto feed = std::make_shared<AuxFinerFeed>();
    const AuxFinerFeed::Refusal refusal = feed->install(bars, n, input_tf);
    if (refusal != AuxFinerFeed::Refusal::none) {
        note_run_failure(*this, AuxFinerFeed::text(refusal),
                         RunFailureCode::security_feed_refused,
                         {{"reason", AuxFinerFeed::reason(refusal)}});
        return false;
    }
    aux_security_finer_feed_ = std::move(feed);
    clear_run_failure(*this);
    return true;
}

bool source::PineStrategyHost::aux_security_finer_feed_enabled() const noexcept {
    return aux_security_finer_feed_ && aux_security_finer_feed_->enabled();
}

// The feed's own digest (bars, timeframe, ranges), for the state hash.
std::uint64_t source::PineStrategyHost::aux_security_finer_feed_digest() const noexcept {
    return aux_security_finer_feed_ ? aux_security_finer_feed_->digest() : 0;
}

// Called for a request site whose timeframe is finer than the
// run's evaluator input (validate_security_timeframes). True, and the site is
// marked, when the second feed serves it: the first auxiliary feed is the
// evaluator input, and the requested timeframe is a whole multiple of the
// second feed's.
bool source::PineStrategyHost::route_site_to_aux_security_finer_feed(
        PineSecurityEvalState& pine, int requested_seconds) const {
    if (!aux_security_finer_feed_enabled() || !aux_security_feed_enabled()) return false;
    const int finer_seconds = aux_security_finer_feed_->seconds();
    if (requested_seconds <= 0 || finer_seconds <= 0
        || requested_seconds % finer_seconds != 0) {
        return false;
    }
    pine.finer_feed_served = true;
    return true;
}

// The evaluator input timeframe of one site: the second feed's for a site it
// serves, the run's for every other.
const std::string& source::PineStrategyHost::security_site_input_tf(
        int sec_id, const std::string& run_input_tf) const {
    const auto site = pine_security_states_.find(sec_id);
    if (site != pine_security_states_.end() && site->second.finer_feed_served
        && aux_security_finer_feed_enabled()) {
        return aux_security_finer_feed_->timeframe();
    }
    return run_input_tf;
}

std::vector<Bar> source::PineStrategyHost::bars_with_nights_ahead(PineScheduler::InputView openings) const {
    std::vector<Bar> bars;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    // A feed of days shows no night. The second one can.
    const bool by_second = aux_security_finer_feed_ && !internal::tf_is_shorter_than_day(aux_security_input_tf_);
    const auto& feed = by_second ? aux_security_finer_feed_->rows() : aux_security_bars_;
    const auto& timeframe = by_second ? aux_security_finer_feed_->timeframe() : aux_security_input_tf_;
    if (!chart_bars_.empty() && chart_clock_.frame && native_calendar::counts_days(*chart_clock_.frame)
        && internal::tf_is_shorter_than_day(timeframe)) {
        bars.assign(openings.begin(), openings.end());
        if (internal::open_with_first_days(bars, feed.data(), feed.size(), tz, session))
            openings = {bars.data(), bars.size()};
        else
            bars.clear();
    }
    if (!session_grid_policy::night_leg_first(session, tz, openings.front().timestamp)) return bars;
    const auto input = scheduler_.retained_input();
    const auto* row = input.begin();
    for (std::size_t bar = 0; bar < openings.size(); ++bar) {
        const auto opens = openings[bar].timestamp;
        row = std::lower_bound(row, input.end(), opens,
            [](const Bar& one, std::int64_t ms) { return one.timestamp < ms; });
        const auto behind = feed.lower_bound_time(opens);
        // No day of the run lies ahead of its first bar. A later one that was handed in can have no input, and nobody
        // knows its last day then.
        const bool first = !bar && row == input.begin();
        if (!behind || (row == input.begin() && !first)
            || (bar && row[-1].timestamp < openings[bar - 1].timestamp)) continue;
        const auto night = internal::night_opening(feed.timestamp(behind - 1), tz, session);
        if (!night || (!first && *night <= row[-1].timestamp)) continue;
        if (bars.empty()) bars.assign(openings.begin(), openings.end());
        bars[bar].timestamp = *night;
    }
    return bars;
}

NativeDayPartition source::PineStrategyHost::days_on_feed() const {
    NativeDayPartition days;
    // A list of all trading days and the exchange's own daily bars name the days themselves.
    if (row_unit() < CalendarPeriod::WEEK || !symbol_calendar_.empty() || has_native_daily_feed()
        || !internal::tf_is_shorter_than_day(aux_security_input_tf_)) return days;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto* const rows = aux_security_bars_.data();
    const auto count = static_cast<int>(aux_security_bars_.size());
    // The run's list comes before the rows, for the date of each day.
    const internal::TradingCalendarScope dates(nullptr, nullptr, &syminfo_);
    const auto stamps = internal::two_leg_trading_day_stamps(tz, session, rows, count, report_scratch_directory());
    // Where Mondays open on Sunday's evening, each night lies right in front of its day, and the hours say enough.
    for (std::size_t day = 0; day < stamps.size(); ++day) {
        std::tm local{};
        decompose_ms_local(stamps[day], tz, local);
        if (local.tm_wday == 0) return days;
    }
    if (stamps.empty() || !build_native_day_partition(days, tz, session, stamps, rows, count,
                                                      report_scratch_directory())) return days;
    // The last stamp ends the last day and opens none. A listed opening is no late one.
    days.last_bound = stamps.back();
    days.late_opens.clear();
    return days;
}

const NativeDayPartition& source::PineStrategyHost::days_of_rows(const std::string& timeframe) const {
    const auto& shown = chart_clock_.feed_days;
    return !shown.empty() && (finer_timeframe(timeframe, script_tf_) || cuts_chart_bars(timeframe))
        ? shown : chart_day_partition_;
}

bool source::PineStrategyHost::plays_a_bar_twice() const {
    const auto& run = NativeExecutionConsumer::bound(*this);
    std::optional<std::int64_t> over;
    for (const Bar& row : scheduler_.retained_input()) {
        const auto day = run.input_calendar_interval(row.timestamp);
        const auto bar = day ? run.script_calendar_interval(day->open_ms) : std::nullopt;
        if (!bar || !run.has_chart_bar(bar->open_ms)) continue;
        if (over == bar->open_ms) return true;
        if (day->next_period_open_ms >= bar->next_period_open_ms) over = bar->open_ms;
    }
    return false;
}

bool source::PineStrategyHost::knows_rows_of_chart_bars(PineScheduler::InputView openings) const {
    if (row_unit() == CalendarPeriod::NONE) return true;
    const auto counted = static_cast<std::size_t>(source_last_bar_index_ + 1);
    const auto last_day = scheduler_.retained_input().back().timestamp;
    const bool goes_on = NativeExecutionConsumer::bound(*this).script_tail_open(last_day);
    // Among those that were handed in can be some without any input.
    const bool counts = !chart_bars_.empty() || openings.size() == counted
        || (goes_on && openings.size() == counted + 1);
    return counts && !plays_a_bar_twice();
}

std::optional<std::int64_t> source::PineStrategyHost::prepare_aux_security_feed_ranges(
        const Bar* chart_bars, int n_chart, const std::string& chart_tf) {
    const auto period = calendar_period_for(chart_tf);
    // A file that stamps the openings has the right ones.
    auto& nights = chart_clock_.from_nights;
    nights.clear();
    const auto given = scheduler_.retained_input();
    const Bar* openings = chart_bars;
    if (cuts_requests_by_chart_bars()) {
        const auto joined = chart_bar_openings();
        openings = joined.data();
        // Where the run can't say which rows each bar has, it is refused.
        if (!knows_rows_of_chart_bars(joined)) n_chart = 0;
        else if (period != CalendarPeriod::NONE) nights = bars_with_nights_ahead(joined);
    } else if (chart_bars && has_rows_of(chart_tf) && chart_bars != given.data()) {
        nights = internal::bars_from_their_nights(
            given.data(), chart_bars, static_cast<std::size_t>(n_chart), period, syminfo_.timezone, syminfo_.session,
            NativeExecutionConsumer::bound(*this).read_row_stamps().value_or(internal::RowStamps::plain));
        // Beside a file of days the rows of the second feed count from the chart bar's stamp on, if that comes first.
        if (!internal::tf_is_shorter_than_day(aux_security_input_tf_)) {
            if (nights.empty()) nights.assign(chart_bars, chart_bars + n_chart);
            for (std::size_t i = 0; i < nights.size(); ++i)
                nights[i].timestamp = std::min(nights[i].timestamp, given[i].timestamp);
        }
    }
    auto& days = chart_clock_.feed_days = days_on_feed();
    std::optional<NativeDayPartitionScope> by_rows;
    if (!days.empty()) by_rows.emplace(&days);
    // A week or a month on file begins with the first night that counts for one of its days. Behind a day off that
    // nobody has told, only the rows know which one that is.
    if (by_rows && !cuts_requests_by_chart_bars()) {
        if (nights.empty()) nights.assign(chart_bars, chart_bars + n_chart);
        auto before = std::numeric_limits<std::int64_t>::min();
        for (auto& bar : nights) {
            const auto begins = session_period_open_ms(
                session_covered_instant_ms(bar.timestamp, syminfo_.timezone, syminfo_.session), syminfo_.timezone,
                syminfo_.session, period);
            if (begins > before) bar.timestamp = std::min(bar.timestamp, begins);
            before = bar.timestamp;
        }
    }
    const auto by_dates = [&](const std::string& rows_tf) {
        return chart_bars && n_chart > 0 && period != CalendarPeriod::NONE
            && !internal::tf_is_shorter_than_day(rows_tf);
    };
    std::optional<DatedCuts> dated;
    if (by_dates(aux_security_input_tf_))
        dated = cut_by_dates(aux_security_bars_, aux_security_input_tf_, openings, n_chart);
    chart_clock_.feed_stamps = dated ? dated->stamps : internal::RowStamps::plain;
    std::optional<std::int64_t> first;
    if (dated) first = dated->bars.front().timestamp;
    else if (!nights.empty() && nights.front().timestamp < openings->timestamp) first = nights.front().timestamp;
    prepare_aux_security_chart_ranges(chart_bars, n_chart, chart_tf,
                                      dated ? dated->bars.data() : nights.empty() ? openings : nights.data(),
                                      dated ? std::optional<std::int64_t>(dated->end) : std::nullopt);
    if (!aux_security_finer_feed_) return first;
    // The last bar ends as on the first feed. On a chart of days, weeks or months that is
    // before the first row of a later day, week or month.
    auto chart_end = last_chart_rows_end(chart_bars[n_chart - 1].timestamp);
    if (const auto& finer = *aux_security_finer_feed_; by_dates(finer.timeframe())) {
        dated = cut_by_dates(finer.rows(), finer.timeframe(), openings, n_chart);
        first = std::min(first.value_or(dated->bars.front().timestamp), dated->bars.front().timestamp);
        nights = std::move(dated->bars);
        chart_end = dated->end;
    } else if (period != CalendarPeriod::NONE) {
        const auto period_open = [&](std::int64_t at) {
            return session_period_open_ms(at, syminfo_.timezone, syminfo_.session, period);
        };
        const auto last = period_open(aux_security_last_period_ms(chart_bars[n_chart - 1].timestamp));
        const auto& rows = aux_security_finer_feed_->rows();
        const Bar* const end = rows.data() + rows.size();
        const Bar* const later = std::partition_point(rows.data(), end,
            [&](const Bar& row) { return period_open(row.timestamp) <= last; });
        if (later != end) chart_end = std::min(chart_end, later->timestamp);
    }
    const AuxFinerFeed::Refusal refusal = aux_security_finer_feed_->prepare_ranges(
        nights.empty() ? openings : nights.data(), n_chart, chart_tf, aux_security_input_tf_, chart_end);
    if (refusal == AuxFinerFeed::Refusal::none) return first;
    // A bar that maps to no chart bar is an invariant of the two feeds, as it
    // is for the first one (prepare_aux_security_chart_ranges); every other
    // refusal is the feed's.
    if (refusal == AuxFinerFeed::Refusal::unmapped) {
        throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {},
                                        AuxFinerFeed::text(refusal));
    }
    throw coded<std::runtime_error>(
        RunFailureCode::security_feed_refused,
        {{"reason", AuxFinerFeed::reason(refusal)}}, AuxFinerFeed::text(refusal));
}

void source::PineStrategyHost::feed_aux_security_feeds_for_chart_bar(int chart_index) {
    feed_aux_security_for_chart_bar(chart_index);
    feed_aux_security_finer_for_chart_bar(chart_index);
    for (auto& state : security_eval_states_) {
        auto& site = pine_security_state(state.sec_id);
        if (!site.finer_feed_served || !site.lower_tf_array_requested) continue;
        auto& rows = site.lower_tf_input_buffer;
        const auto consumed = publish_lower_tf_rows(state, site, rows);
        rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(consumed));
    }
}

// The sites the second feed serves take the calling chart bar's slice of it,
// bar by bar, as a finer-than-chart site takes the first feed's slice
// (feed_request_row).
void source::PineStrategyHost::feed_aux_security_finer_for_chart_bar(int chart_index) {
    if (!aux_security_finer_feed_enabled() || chart_index < 0) return;
    std::size_t begin = 0;
    std::size_t end = 0;
    struct Restore {
        PineStrategyHost& host;
        ~Restore() {
            host.aux_security_finer_feeding_ = false;
        }
    } restore{*this};
    aux_security_finer_feeding_ = true;
    const auto& bars = aux_security_finer_feed_->rows();
    const auto chart_open = chart_bar_at_opening()->timestamp;
    const bool has_rows = aux_security_finer_feed_->slice(static_cast<std::size_t>(chart_index), begin, end);
    if (chart_index == 0) feed_aux_history(bars, !has_rows ? chart_open : rows_before_chart(
        aux_security_finer_feed_->timeframe(), chart_open, bars.timestamp(begin)));
    if (!has_rows) {
        // As on the first feed: no requested bar, so a gapped request is empty.
        for (auto& state : security_eval_states_) {
            const auto& site = pine_security_state(state.sec_id);
            if (site.finer_feed_served && site.gaps_on && !site.lower_tf_array_requested)
                clear_security(state.sec_id);
        }
        return;
    }
    const auto close = aux_security_calling_close_ms();
    const auto opens = chart_open_beside_feed(chart_open, bars[begin].timestamp, aux_security_finer_feed_->timeframe());
    for (auto& state : security_eval_states_) {
        auto& site = pine_security_state(state.sec_id);
        auto& request = request_inputs(state);
        request.site = &site;
        request.served = site.finer_feed_served;
        request.stepped = false;
        if (!request.served) continue;
        release_held_request_rows(state);
        site.chart_row_ms = bars[begin].timestamp;  // of this feed
        begin_request_slice(state, stamped_opening(state, slice_opening(state, bars[begin].timestamp), opens), opens);
        request.rest = RequestInputs::Rest::ask;
    }
    const auto known = known_feed_rows(bars, static_cast<std::size_t>(chart_index), end);
    for (std::size_t i = begin; i < end; ++i) {
        i = feed_settled_inputs(bars.data(), i, end - 1);
        const auto& bar = bars[i];
        std::optional<std::int64_t> next;
        if (i + 1 < known) next = bars.timestamp(i + 1);
        for (auto& state : security_eval_states_) {
            auto& request = request_inputs(state);
            if (!request.served) continue;
            if (feed_settled_input(state, request, bar, i + 1 == end, next)) continue;
            feed_request_row(state, bar, i + 1 == end, next, close);
        }
    }
}

void source::PineStrategyHost::release_aux_security_feed_ranges() {
    release_aux_security_chart_ranges();
    if (aux_security_finer_feed_) aux_security_finer_feed_->clear_ranges();
}

#endif  // PINEFORGE_HAS_AUX_SECURITY_FEED_V1

}  // namespace pineforge
