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
#include <pineforge/aux_finer_feed.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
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

void source::PineStrategyHost::prepare_aux_security_feed_ranges(
        const Bar* chart_bars, int n_chart, const std::string& chart_tf) {
    prepare_aux_security_chart_ranges(chart_bars, n_chart, chart_tf);
    if (!aux_security_finer_feed_) return;
    // The last bar of a chart of days, weeks or months ends as on the first feed: before
    // the first row of a later day, week or month.
    std::optional<std::int64_t> chart_end;
    if (const auto period = calendar_period_for(chart_tf); period != CalendarPeriod::NONE) {
        const auto period_open = [&](std::int64_t at) {
            return session_period_open_ms(at, syminfo_.timezone, syminfo_.session, period);
        };
        const auto last = period_open(aux_security_last_period_ms(chart_bars[n_chart - 1].timestamp));
        const auto& rows = aux_security_finer_feed_->rows();
        const Bar* const end = rows.data() + rows.size();
        const Bar* const later = std::partition_point(rows.data(), end,
            [&](const Bar& row) { return period_open(row.timestamp) <= last; });
        chart_end = later == end ? std::numeric_limits<std::int64_t>::max() : later->timestamp;
    }
    const AuxFinerFeed::Refusal refusal = aux_security_finer_feed_->prepare_ranges(
        chart_bars, n_chart, chart_tf, aux_security_input_tf_, chart_end);
    if (refusal == AuxFinerFeed::Refusal::none) return;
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
    if (chart_index == 0) feed_aux_history(bars, scheduler_.current_script_bar()->timestamp);
    if (!aux_security_finer_feed_->slice(static_cast<std::size_t>(chart_index), begin, end)) {
        // As on the first feed: no requested bar, so a gapped request is empty.
        for (auto& state : security_eval_states_) {
            const auto& site = pine_security_state(state.sec_id);
            if (site.finer_feed_served && site.gaps_on && !site.lower_tf_array_requested)
                clear_security(state.sec_id);
        }
        return;
    }
    const auto close = aux_security_calling_close_ms();
    for (auto& state : security_eval_states_) {
        auto& site = pine_security_state(state.sec_id);
        auto& request = request_inputs(state);
        request.site = &site;
        request.served = site.finer_feed_served;
        request.stepped = false;
        if (!request.served) continue;
        release_held_request_rows(state);
        site.chart_row_ms = bars[begin].timestamp;  // of this feed
        const auto chart_open = scheduler_.current_script_bar()->timestamp;
        begin_request_slice(state, stamped_opening(state, slice_opening(state, bars[begin].timestamp), chart_open),
                            chart_open);
        request.rest = RequestInputs::Rest::ask;
    }
    for (std::size_t i = begin; i < end; ++i) {
        i = feed_settled_inputs(bars.data(), i, end - 1);
        const auto& bar = bars[i];
        std::optional<std::int64_t> next;
        if (i + 1 < bars.size()) next = bars.timestamp(i + 1);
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
