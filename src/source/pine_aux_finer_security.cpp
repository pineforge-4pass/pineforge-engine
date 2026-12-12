#include <pineforge/source/pine_strategy_host.hpp>
/*
 * Plain request.security sites can read a finer auxiliary feed. Pick the
 * input once per site, before the scheduler builds its aggregator.
 */

#include "../engine_internal.hpp"
#include <pineforge/aux_finer_feed.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>

namespace pineforge {
using namespace source;

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1

bool source::PineStrategyHost::set_aux_security_finer_feed(const Bar* bars, int n,
                                                           const std::string& input_tf) {
    guard_native_mutation("set_aux_security_finer_feed");
    // The original setter also allows staging slot one before slot zero.
    return install_aux_security_feed(1, bars, n, input_tf);
}

bool source::PineStrategyHost::set_aux_security_feed_at(
        int slot, const Bar* bars, int n, const std::string& input_tf) {
    guard_native_mutation("set_aux_security_feed_at");
    if (slot < 1 || (n != 0 && !aux_security_feed_enabled())) {
        note_run_failure(*this, "auxiliary feed requires a positive slot and the preceding feed",
                         RunFailureCode::security_feed_refused, {{"reason", "aux_feed_shape"}});
        return false;
    }
    return install_aux_security_feed(static_cast<std::size_t>(slot), bars, n, input_tf);
}

bool source::PineStrategyHost::install_aux_security_feed(
        std::size_t slot, const Bar* bars, int n, const std::string& input_tf) {
    if (n == 0) {
        if (slot == 1) aux_security_finer_feeds_.reset();
        else if (aux_security_finer_feeds_) aux_security_finer_feeds_->clear_from(slot);
        return true;
    }
    auto feeds = aux_security_finer_feeds_;
    if (!feeds) feeds = std::make_shared<AuxFinerFeeds>();
    const auto failure = feeds->install(slot, bars, n, input_tf);
    if (failure.refusal != AuxFinerFeed::Refusal::none) {
        note_run_failure(*this, failure.text(),
                         RunFailureCode::security_feed_refused,
                         {{"reason", AuxFinerFeed::reason(failure.refusal)}});
        return false;
    }
    aux_security_finer_feeds_ = std::move(feeds);
    clear_run_failure(*this);
    return true;
}

// Lookahead needs the first bucket's deferral on the original chart slice.
// Arrays, transformed bars and per-bar selection keep that path as well.
bool source::PineStrategyHost::route_site_to_aux_security_finer_feed(
        PineSecurityEvalState& pine, int requested_seconds, int first_seconds) const {
    if (!aux_security_finer_feeds_ || !aux_security_feed_enabled()) return false;
    if (pine.lower_tf_array_requested || pine.lookahead_on || pine.heikinashi
        || pine.series_selected_timeframe) {
        return false;
    }
    pine.aux_feed_slot = aux_security_finer_feeds_->route(requested_seconds, first_seconds);
    return pine.aux_feed_slot != 0;
}

const std::string& source::PineStrategyHost::security_site_input_tf(
        int sec_id, const std::string& run_input_tf) const {
    const auto site = pine_security_states_.find(sec_id);
    if (site != pine_security_states_.end() && site->second.aux_feed_slot != 0) {
        return aux_security_finer_feeds_->at(site->second.aux_feed_slot).timeframe();
    }
    return run_input_tf;
}

void source::PineStrategyHost::prepare_aux_security_feed_ranges(
        const Bar* chart_bars, int n_chart, const std::string& chart_tf) {
    prepare_aux_security_chart_ranges(chart_bars, n_chart, chart_tf);
    if (!aux_security_finer_feeds_) return;
    const auto failure = aux_security_finer_feeds_->prepare_ranges(
        chart_bars, n_chart, chart_tf, aux_security_input_tf_);
    if (failure.refusal == AuxFinerFeed::Refusal::none) return;
    // A bar that maps to no chart bar is an invariant of a finer feed, as it
    // is for the first one (prepare_aux_security_chart_ranges); every other
    // refusal is the feed's.
    if (failure.refusal == AuxFinerFeed::Refusal::unmapped) {
        throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {},
                                        failure.text());
    }
    throw coded<std::runtime_error>(
        RunFailureCode::security_feed_refused,
        {{"reason", AuxFinerFeed::reason(failure.refusal)}}, failure.text());
}

void source::PineStrategyHost::feed_aux_security_feeds_for_chart_bar(int chart_index) {
    feed_aux_security_for_chart_bar(chart_index);
    feed_aux_security_finer_for_chart_bar(chart_index);
}

// Each site takes only its feed's slice. The final input of that slice
// closes the calling bar even when another feed has a later last input.
void source::PineStrategyHost::feed_aux_security_finer_for_chart_bar(int chart_index) {
    if (!aux_security_finer_feeds_ || chart_index < 0) return;
    struct Restore {
        PineStrategyHost& host;
        std::int64_t next_input_ms;
        std::int64_t calling_close_ms;
        ~Restore() {
            host.security_next_input_ms_ = next_input_ms;
            host.security_calling_close_ms_ = calling_close_ms;
            host.aux_security_feeding_slot_ = 0;
        }
    } restore{*this, security_next_input_ms_, security_calling_close_ms_};
    for (std::size_t slot = 1; slot <= aux_security_finer_feeds_->size(); ++slot) {
        const auto& feed = aux_security_finer_feeds_->at(slot);
        std::size_t begin, end;
        if (!feed.slice(static_cast<std::size_t>(chart_index), begin, end)) continue;
        if (std::none_of(pine_security_states_.begin(), pine_security_states_.end(),
                         [slot](const auto& site) { return site.second.aux_feed_slot == slot; }))
            continue;
        aux_security_feeding_slot_ = slot;
        security_calling_close_ms_ = aux_security_calling_close_ms();
        const auto& bars = feed.bars();
        for (std::size_t i = begin; i < end; ++i) {
            security_next_input_ms_ = i + 1 < bars.size() ? bars[i + 1].timestamp : 0;
            for (auto& state : security_eval_states_) {
                const auto site = pine_security_states_.find(state.sec_id);
                if (site == pine_security_states_.end() || site->second.aux_feed_slot != slot)
                    continue;
                pine_feed_security_eval_state(state, bars[i], i + 1 == end);
            }
        }
    }
}

void source::PineStrategyHost::release_aux_security_feed_ranges() {
    release_aux_security_chart_ranges();
    if (aux_security_finer_feeds_) aux_security_finer_feeds_->clear_ranges();
}

#endif  // PINEFORGE_HAS_AUX_SECURITY_FEED_V1

}  // namespace pineforge
