#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_native_host.hpp>
#include <pineforge/order_machine.hpp>

#include "../native_execution_consumer.hpp"
#include "pine_host_reads.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <variant>
#include <vector>

namespace pineforge::source::detail {
// Immutable after admission. The adapter needs these columns only for the
// continuation fold. Sort offsets once, never a second copy of the keys.
struct StagedValues {
    using Text = order_machine::storage::Text;
    struct Pair { Text key, value; };
    order_machine::storage::Rows<Pair> inputs;
    order_machine::storage::Rows<std::int64_t> timestamps;
    order_machine::storage::Rows<double> rates;

    StagedValues(const InputsMap& values, const std::vector<std::int64_t>& times,
                 const std::vector<double>& quotes, const CacheDefaults::LinkWindows& policy,
                 const std::string& directory, ScratchIoPolicy io)
        : inputs(order_machine::storage::make_pool(policy.input_window_bytes, ::pineforge::detail::Store::inputs)),
          timestamps(order_machine::storage::make_pool(policy.fx_window_bytes, ::pineforge::detail::Store::rates)),
          rates(timestamps.pool()) {
        auto& pool = *inputs.pool();
        pool.set_scratch(directory, io);
        timestamps.pool()->set_scratch(directory, io);
        inputs.reserve(values.size());
        for (const auto& [key, value] : values)
            inputs.push_back({pool.save(key), pool.save(value)});
        inputs.stable_sort([&](const Pair& lhs, const Pair& rhs) {
            std::array<char, 256> a, b;
            const auto common = std::min(lhs.key.size, rhs.key.size);
            for (std::size_t i = 0; i < common;) {
                const auto n = std::min(common - i, a.size());
                pool.read(lhs.key.offset + i, a.data(), n);
                pool.read(rhs.key.offset + i, b.data(), n);
                if (const int c = std::char_traits<char>::compare(a.data(), b.data(), n))
                    return c < 0;
                i += n;
            }
            return lhs.key.size < rhs.key.size;
        });
        timestamps.reserve(times.size());
        rates.reserve(quotes.size());
        for (auto time : times) timestamps.push_back(time);
        for (auto quote : quotes) rates.push_back(quote);
    }

    void fold(BrokerStateHashSink& f, Text text) const {
        // BrokerStateHashSink::s writes one length followed by the raw bytes.
        f.u(text.size);
        std::array<char, 512> chunk;
        for (std::size_t i = 0; i < text.size;) {
            const auto n = std::min(text.size - i, chunk.size());
            inputs.pool()->read(text.offset + i, chunk.data(), n);
            f.bytes(chunk.data(), n);
            i += n;
        }
    }
};
} // namespace pineforge::source::detail

namespace pineforge {
namespace {

void hash_source_series(BrokerStateHashSink& f, const Series<double>& series) {
    f.i(series.size());
    for (int i = 0; i < series.size(); ++i) f.d(series[i]);
}

// A request that reads all of its bars adds no bytes.
void hash_last_bars(BrokerStateHashSink& f, double bar_limit, std::int64_t first_bar_ms) {
    if (bar_limit == 0 && first_bar_ms == std::numeric_limits<std::int64_t>::min()) return;
    f.s("request-last-bars/v1");
    f.d(bar_limit);
    f.i(first_bar_ms);
}

void hash_request_delivery(BrokerStateHashSink& f,
                           const source::PineRequestDelivery& delivery,
                           const char* domain) {
    // Default deliveries add no bytes; the domain distinguishes last from selected.
    if (!delivery.caller_valid && !delivery.eligible && !delivery.actual_complete
        && !delivery.publication_present && !delivery.publication
        && delivery.caller == 0 && delivery.requested_slot == -1)
        return;
    f.s(domain);
    f.b(delivery.caller_valid);
    f.b(delivery.eligible);
    f.b(delivery.actual_complete);
    f.b(delivery.publication_present);
    f.b(delivery.publication);
    f.u(delivery.caller);
    f.i(delivery.requested_slot);
}

} // namespace

void source::PineRuntimeSecurityCursor::hash_request_state(BrokerStateHashSink& f) const {
    if (request_instance != 0 || caller != 0 || chart_caller != 0 || parent_caller != 0
        || request_selection_enabled || selected_request_available) {
        f.s(kSourceSecurityDomain);
        f.s("pineforge-source-runtime-request/v1");
        f.u(request_instance);
        f.u(caller);
        f.u(chart_caller);
        f.u(parent_caller);
        f.b(request_selection_enabled);
        f.b(selected_request_available);
    }
    // Folded only when set: an unmarked cursor keeps the digest it had.
    if (series_selected_timeframe) f.s("series-selected-timeframe/v1");
    if (next_row != 0) {
        f.s("runtime-request-row/v1");
        f.u(next_row);
    }
    if (gaps_on && lookahead_on && slot_chart != std::numeric_limits<std::int64_t>::min()) {
        f.s("runtime-request-slot-chart/v1");
        f.i(slot_chart);
    }
    hash_last_bars(f, 0, first_bar_ms);
    hash_request_delivery(f, last_request_delivery, "runtime-last-request/v2");
    hash_request_delivery(f, selected_request_delivery, "runtime-selected-request/v2");
    // request_owner_ and request_run_ only reject foreign/stale bindings.
    // Neither the host's address nor its monotonic run generation is state
    // identity. The source instance number is reset with the real run.
}

namespace {

// Saved calls already carry the rates in effect when they were made.
template<class Sink>
void hash_margins(Sink& f, const source::PineStrategyConfig& config,
                  const source::PineStrategyHost* host = nullptr) {
    const auto terms = host ? host->order_configuration(config) : config.with_margins();
    f.d(terms.margin_long);
    f.d(terms.margin_short);
}

// Keep the original amount and unit bytes for an empty or single limit.
// Hash declarations in unit order, independently of when they arrived.
void hash_loss_limit(BrokerStateHashSink& f, const source::PineLossLimit& limit) {
    if (!limit.amounts[0] && !limit.amounts[1]) {
        f.d(0.0); f.b(false);
    }
    for (bool percent : {false, true}) {
        if (const auto& amount = limit.amounts[percent]) {
            f.d(*amount); f.b(percent);
        }
    }
}
} // namespace

void source::PineExecutionAdapter::stage_values(
        const StagedConfiguration& staged, const InputsMap& inputs,
        const std::vector<std::int64_t>& times, const std::vector<double>& rates,
        const CacheDefaults::LinkWindows& policy, const std::string& directory, ScratchIoPolicy io) {
    auto values = std::make_shared<const detail::StagedValues>(inputs, times, rates, policy, directory, io);
    staged_ = {staged.syminfo, {}, staged.chart_timezone, staged.account_fx, {}, {},
               staged.quantity_grid, staged.instrument_feeds};
    staged_values_ = std::move(values);
}

void source::PineExecutionAdapter::set_staged_configuration(const StagedConfiguration& staged) {
    set_staged_configuration(staged, {});
}

void source::PineExecutionAdapter::set_staged_configuration(
        const StagedConfiguration& staged, const CacheDefaults::LinkWindows& policy) {
    stage_values(staged, staged.inputs, staged.account_fx_effective_from_ms,
                 staged.account_fx_per_quote, policy, {}, {});
}

std::pair<std::size_t, std::size_t> source::PineExecutionAdapter::staged_cache_bytes() const noexcept {
    if (!staged_values_) return {};
    return {staged_values_->inputs.pool()->usage().resident_bytes,
            staged_values_->timestamps.pool()->usage().resident_bytes};
}

void source::PineExecutionAdapter::hash_state(BrokerStateHashSink& f) const {
    f.s(kSourceAdapterDomain);
    if (config_.calc_on_every_history_tick) {
        f.s("pine-history-execution/v1"); f.i(static_cast<int>(config_.varip_storage));
        // Fold the observed prefix, never the admission scan's future bars.
        if (!history_coverage_.empty()) f.u(history_observations_digest_);
    } else {
        f.b(config_.process_orders_on_close); f.b(config_.calc_on_order_fills);
    }
    f.d(config_.initial_capital); f.i(config_.default_qty_type); f.d(config_.default_qty_value);
    f.i(config_.pyramiding); f.d(config_.commission_value); f.i(config_.commission_type);
    f.i(config_.slippage); hash_margins(f, config_, pine_view_of(host_));
    f.b(config_.close_entries_rule_any); f.b(config_.src_series_active);
    if (config_.backtest_fill_limits_assumption > 0) f.i(config_.backtest_fill_limits_assumption);
    if (config_.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders) {
        f.s("max-unfilled-orders/v1"); f.u(config_.max_unfilled_orders);
    }
    f.s(staged_.syminfo.ticker); f.s(staged_.syminfo.tickerid); f.s(staged_.syminfo.currency);
    f.s(staged_.syminfo.basecurrency); f.s(staged_.syminfo.type); f.s(staged_.syminfo.timezone);
    f.s(staged_.syminfo.session); f.s(staged_.syminfo.volumetype); f.s(staged_.syminfo.description);
    if (staged_.syminfo.session_kind != "regular") f.s(staged_.syminfo.session_kind);
    // The run's own hash holds the listed days, each of them once it counts.
    hash_symbol_metadata(f, staged_.syminfo, false);
    f.d(staged_.syminfo.mintick); f.d(staged_.syminfo.pointvalue); f.d(staged_.syminfo.qty_step); staged_.syminfo.tick_table.hash_into(f);
    f.s(staged_.chart_timezone); f.d(staged_.account_fx);
    f.u(staged_values_ ? staged_values_->timestamps.size() : 0);
    if (staged_values_) for (const auto timestamp : staged_values_->timestamps) f.i(timestamp);
    f.u(staged_values_ ? staged_values_->rates.size() : 0);
    if (staged_values_) for (const auto rate : staged_values_->rates) f.d(rate);
    f.b(staged_.quantity_grid.has_value()); if (staged_.quantity_grid) f.d(*staged_.quantity_grid);
    // The continuation digest already covers the bars of the requested
    // feeds. Only their keys and sizes belong in this fold.
    if (!staged_.instrument_feeds.empty()) {
        f.u(staged_.instrument_feeds.size());
        for (const auto& feed : staged_.instrument_feeds) {
            f.s(feed.instrument);
            f.s(feed.tf);
            f.u(feed.bars);
            f.u(feed.columns);
        }
    }
    f.u(staged_values_ ? staged_values_->inputs.size() : 0);
    if (staged_values_) for (const auto& input : staged_values_->inputs) {
        staged_values_->fold(f, input.key);
        staged_values_->fold(f, input.value);
    }
    std::int64_t last_cycle = 0;
    double held_units = 0.0;
    if (host_) {
        // The last opening, also while flat, and the physical side. Neither
        // waits until the notifications are delivered.
        last_cycle = NativeExecutionConsumer::last_opened_cycle(*host_);
        held_units = host_->BacktestEngine::live_position_size();
    }
    f.i(last_cycle);
    f.i((held_units > 0.0) - (held_units < 0.0));
    f.b(coof_recalc_active_);
    f.b(stream_mode_);
    const auto limits = capture_replay_risk_config();
    f.i(limits.direction); f.i(limits.max_cons_loss_days);
    hash_loss_limit(f, limits.drawdown);
    hash_loss_limit(f, limits.intraday_loss);
    f.i(limits.max_intraday_filled_orders); f.d(limits.max_position_size);
    f.i(last_bar_dual_entry_path_);
}

void source::PineScheduler::fold_consumed_digests() const noexcept {
    // ab9714be test_live_state_hash_recording: a shorter run is a hash prefix
    // of the same longer feed.  Retained future input is provider transport,
    // not broker continuation state, so fold only the consumed source prefix.
    // v3 (the retired-row compaction): the consumed prefix as a running digest, each bar
    // folded once, the first time a read passes it; a prefix run still reads
    // like the full run up to its last bar.
    const std::size_t consumed = std::min(
        retained_n_, static_cast<std::size_t>(std::max(source_bar_count_, 0)));
    const auto extend = [](std::size_t& folded, std::uint64_t& digest, std::size_t upto,
                           const auto& element) {
        if (folded > upto) {
            folded = 0;
            digest = 1469598103934665603ULL;
        }
        for (; folded < upto; ++folded) {
            BrokerStateHashSink g;
            g.h = digest;
            element(g, folded);
            digest = g.h;
        }
    };
    extend(consumed_bars_folded_, consumed_bars_digest_, consumed,
        [&](BrokerStateHashSink& g, std::size_t index) {
            // owned is just the stream's backing for bars, not an additional
            // broker fact: either storage folds the same bar bytes once.
            const auto& bar = retained_.is_stream ? retained_.owned[index] : retained_.bars[index];
            g.d(bar.open); g.d(bar.high); g.d(bar.low); g.d(bar.close); g.d(bar.volume);
            g.i(bar.timestamp);
        });
    const std::size_t completion_prefix = std::min(input_script_size_, consumed);
    // Fold both flags here, before release_batch_input clears the caller span.
    // The independent cursor restarts with both digests for a shorter prefix.
    if (consumed_completes_folded_ > completion_prefix
        || consumed_boundaries_folded_ > completion_prefix) {
        consumed_completes_folded_ = 0;
        consumed_completes_digest_ = 1469598103934665603ULL;
        consumed_boundaries_folded_ = 0;
        consumed_boundaries_digest_ = 1469598103934665603ULL;
        if (consumed_script_cursor_) consumed_script_cursor_->reset();
    }
    extend(consumed_completes_folded_, consumed_completes_digest_, completion_prefix,
        [&](BrokerStateHashSink& g, std::size_t index) {
            const auto flags = consumed_script_cursor_
                ? consumed_script_cursor_->next(retained_.bars[index])
                : ScriptBucketCursor::Flags{};
            g.u(flags.complete);
            BrokerStateHashSink boundary;
            boundary.h = consumed_boundaries_digest_;
            boundary.u(flags.boundary);
            consumed_boundaries_digest_ = boundary.h;
            consumed_boundaries_folded_ = index + 1;
        });
}

void source::PineScheduler::hash_state(BrokerStateHashSink& f) const {
    fold_consumed_digests();
    // retained_n_ survives detachment. Using the now-empty span's size here
    // would rewind all three digests and change every post-run hash (F8).
    const std::size_t consumed = std::min(
        retained_n_, static_cast<std::size_t>(std::max(source_bar_count_, 0)));
    f.s("pineforge-pine-scheduler/v4");
    if (history_mode_) {
        f.s("pine-history-transaction/v1"); f.b(history_checkpoint_valid_);
        f.i(history_bodies_); f.u(history_point_ordinal_);
    }
    f.u(consumed); f.u(consumed_bars_digest_);
    f.s(retained_.input_tf); f.s(retained_.script_tf);
    f.b(retained_.bar_magnifier); f.b(retained_.is_stream); f.b(retained_.simple_run);
    f.b(language_._src_series_active_); hash_source_series(f, language_._src_open_);
    hash_source_series(f, language_._src_high_); hash_source_series(f, language_._src_low_);
    hash_source_series(f, language_._src_close_); hash_source_series(f, language_._src_volume_);
    hash_source_series(f, language_._src_hl2_); hash_source_series(f, language_._src_hlc3_);
    hash_source_series(f, language_._src_ohlc4_); hash_source_series(f, language_._src_hlcc4_);
    f.d(language_.prev_chart_close_); f.d(language_.last_chart_close_); f.i(language_.bar_index_offset_);
    f.b(language_.is_first_tick_); f.b(language_.is_last_tick_); f.b(language_.history_slot_is_new_);
    f.b(language_.coof_checkpoint_contains_current_bar_);
    hash_source_series(f, language_.coof_checkpoint_src_open_);
    hash_source_series(f, language_.coof_checkpoint_src_high_);
    hash_source_series(f, language_.coof_checkpoint_src_low_);
    hash_source_series(f, language_.coof_checkpoint_src_close_);
    hash_source_series(f, language_.coof_checkpoint_src_volume_);
    hash_source_series(f, language_.coof_checkpoint_src_hl2_);
    hash_source_series(f, language_.coof_checkpoint_src_hlc3_);
    hash_source_series(f, language_.coof_checkpoint_src_ohlc4_);
    hash_source_series(f, language_.coof_checkpoint_src_hlcc4_);
    f.d(language_.coof_checkpoint_prev_chart_close_); f.d(language_.coof_checkpoint_last_chart_close_);
    f.i(current_script_open_ms_);
    f.d(current_script_bar_.open); f.d(current_script_bar_.high); f.d(current_script_bar_.low);
    f.d(current_script_bar_.close); f.d(current_script_bar_.volume); f.i(current_script_bar_.timestamp);
    f.b(current_script_bar_valid_); f.i(source_bar_count_);
    if (chart_origin_ms_ != 0) {
        f.s("pine-chart-origin/v1"); f.i(chart_origin_ms_); f.i(chart_prefix_bars_);
    }
    if (chart_first_bar_ != 0) {
        f.s("pine-chart-first-bar/v1"); f.i(chart_first_bar_); f.i(chart_prefix_bars_);
    }
    f.b(expected_source_bars_ >= source_bar_count_);
    f.i(coof_callback_script_open_);
    f.i(last_published_script_open_ms_);
    f.i(prior_input_script_open_ms_);
    f.i(awaiting_legacy_script_open_ms_);
    f.i(last_stream_input_open_ms_);
    const std::size_t completion_prefix = std::min(input_script_size_, consumed);
    f.u(completion_prefix); f.u(consumed_completes_digest_);
    const std::size_t boundary_prefix = std::min(input_script_size_, consumed);
    f.u(boundary_prefix); f.u(consumed_boundaries_digest_);
    f.b(uses_aux_security_feed_);
    if (retained_.is_stream) f.b(input_is_observed_ticks_);
    f.d(deferred_boundary_input_.bar.open); f.d(deferred_boundary_input_.bar.high);
    f.d(deferred_boundary_input_.bar.low); f.d(deferred_boundary_input_.bar.close);
    f.d(deferred_boundary_input_.bar.volume); f.i(deferred_boundary_input_.bar.timestamp);
    f.i(deferred_boundary_input_.next_input_ms);
    f.i(deferred_boundary_input_.prior_script_open_ms);
    f.b(deferred_boundary_input_.calling_bar_complete);
    f.b(deferred_boundary_input_.active);
    // Folded only when set, so unused request state keeps its prior digest.
    if (deferred_boundary_input_.input_caller != 0
        || deferred_boundary_input_.release_after_body != 0
        || deferred_boundary_input_.chart_caller != 0) {
        f.s("deferred-boundary-request/v1");
        f.u(deferred_boundary_input_.input_caller);
        f.u(deferred_boundary_input_.release_after_body);
        f.u(deferred_boundary_input_.chart_caller);
    }
}

namespace {

// The selected window's pre-roll capture (src/source/pine_intent_state.hpp), in
// its own domain and folded only while a selected run parks the state, so every
// run without one keeps the hash it had. Each payload folds its own argument
// fields in declaration order; the configuration and point folds follow the ones
// the adapter and the kernel already use.
constexpr char kSourceIntentDomain[] = "pineforge-source-intent/v1";

// Record the byte representation of BrokerStateHashSink's five primitive
// operations. Flush at statement boundaries; large strings go straight to
// the same backing, without an owning decode or a per-statement directory.
struct IntentSink {
    source::detail::MemlinkRows<std::uint8_t>& out;
    std::array<std::uint8_t, 1024> buffer;
    std::size_t used = 0;
    explicit IntentSink(source::detail::MemlinkRows<std::uint8_t>& bytes) : out(bytes) {}
    void flush() {
        out.append(buffer.data(), used);
        used = 0;
    }
    void bytes(const void* p, std::size_t n) {
        if (!n) return;
        if (n > buffer.size() - used) flush();
        if (n > buffer.size()) {
            out.append(static_cast<const std::uint8_t*>(p), n);
            return;
        }
        std::memcpy(buffer.data() + used, p, n);
        used += n;
    }
    void d(double v) {
        if (v == 0.0) v = 0.0;
        if (v != v) v = std::numeric_limits<double>::quiet_NaN();
        bytes(&v, sizeof v);
    }
    void i(std::int64_t v) { bytes(&v, sizeof v); }
    void u(std::uint64_t v) { bytes(&v, sizeof v); }
    void b(bool v) { const unsigned char c = v ? 1 : 0; bytes(&c, 1); }
    void s(std::string_view v) { u(v.size()); bytes(v.data(), v.size()); }
};

template<class Sink>
void hash_intent_config(Sink& f, const source::PineStrategyConfig& config) {
    f.b(config.process_orders_on_close); f.b(config.calc_on_order_fills);
    f.d(config.initial_capital); f.i(config.default_qty_type); f.d(config.default_qty_value);
    f.i(config.pyramiding); f.d(config.commission_value); f.i(config.commission_type);
    f.i(config.slippage); hash_margins(f, config);
    f.b(config.close_entries_rule_any); f.b(config.src_series_active);
    if (config.backtest_fill_limits_assumption > 0) f.i(config.backtest_fill_limits_assumption);
    if (config.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders) {
        f.s("max-unfilled-orders/v1"); f.u(config.max_unfilled_orders);
    }
}

// The saved declarations, without running balances.
void hash_intent_risk(BrokerStateHashSink& f, const source::PineReplayRiskConfig& risk) {
    f.i(risk.direction); f.i(risk.max_cons_loss_days);
    hash_loss_limit(f, risk.drawdown);
    hash_loss_limit(f, risk.intraday_loss);
    f.i(risk.max_intraday_filled_orders); f.d(risk.max_position_size);
}

template<class Sink>
void hash_intent_interval(Sink& f, const native_calendar::NativeInterval& interval) {
    f.i(interval.open_ms); f.i(interval.eligible_open_ms); f.i(interval.last_traded_close_ms);
    f.i(interval.next_period_open_ms); f.i(interval.next_input_open_ms);
}

// A retained point, every value field in declaration order. The four session-day
// facts are presentation to the kernel's own digests, but the replay reads the
// retained point back, so the retained value folds whole.
template<class Sink>
void hash_intent_point(Sink& f, const NativeCurrentPointView& point) {
    const NativeCoordinate& c = point.decision.coordinate;
    f.u(c.ordinal); f.i(c.interval_index); f.i(c.input_interval_index); f.i(c.open_ms);
    f.i(c.eligible_open_ms); f.i(c.last_traded_close_ms); f.i(c.next_period_open_ms);
    f.i(c.next_input_open_ms); f.i(c.effective_time_ms); f.i(c.source_price_time_ms);
    f.u(static_cast<std::uint64_t>(c.provenance)); f.u(static_cast<std::uint64_t>(c.path_phase));
    f.u(static_cast<std::uint64_t>(c.completion));
    f.i(point.decision.decision_floor_ms);
    hash_intent_interval(f, point.decision.input_interval);
    hash_intent_interval(f, point.decision.script_interval);
    f.i(point.decision.sub_index); f.i(point.decision.sub_count);
    f.b(point.decision.is_terminal_sub_bar);
    f.b(point.decision.in_session); f.b(point.decision.opens_session_day);
    f.b(point.decision.closes_session_day); f.b(point.decision.closes_session_day_open_ended);
    f.i(point.decision.sub_bar_open_ms); f.i(point.decision.script_bar_open_ms);
    const NativeDriverStatistics& statistics = point.decision.driver_statistics;
    f.b(statistics.intrabar_path_enabled); f.i(statistics.sub_bars_per_script_bar);
    f.i(statistics.samples_per_sub_bar); f.u(statistics.sub_bars_processed);
    f.u(statistics.sample_ticks_processed);
    f.d(point.price); f.u(static_cast<std::uint64_t>(point.quote_kind));
    f.u(point.quote_origin_ordinal);
}

template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentEntry& v) {
    f.s(v.id); f.b(v.is_long); f.d(v.limit_price); f.d(v.stop_price); f.d(v.qty);
    f.s(v.comment); f.s(v.oca_name); f.i(v.oca_type); f.i(v.qty_type);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentClose& v) {
    f.s(v.id); f.s(v.comment); f.d(v.qty); f.d(v.qty_percent); f.b(v.immediately);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentCloseToken& v) {
    f.s(v.id); f.s(v.comment); f.d(v.qty); f.d(v.qty_percent); f.b(v.immediately);
    f.u(v.callsite_token);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentCloseAll& v) {
    f.s(v.comment); f.b(v.immediately);
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentExit& v) {
    f.s(v.id); f.s(v.from_entry); f.d(v.limit_price); f.d(v.stop_price);
    f.d(v.trail_points); f.d(v.trail_offset); f.d(v.trail_price); f.d(v.qty_percent);
    f.s(v.comment); f.d(v.qty); f.s(v.oca_name); f.d(v.profit_ticks); f.d(v.loss_ticks);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentExitCancelBracket& v) {
    f.s(v.exit_id); f.s(v.from_entry); f.s(v.comment);
    // A call without a size hashes as it did before the sizes existed.
    if (!std::isnan(v.qty_percent) || !std::isnan(v.qty)) { f.d(v.qty_percent); f.d(v.qty); }
}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentCancel& v) {
    f.s(v.id);
}
template<class Sink>
void hash_intent_payload(Sink&, const source::detail::IntentCancelAll&) {}
template<class Sink>
void hash_intent_payload(Sink& f, const source::detail::IntentOrder& v) {
    f.s(v.id); f.b(v.is_long); f.d(v.qty); f.d(v.limit_price); f.d(v.stop_price);
    f.s(v.oca_name); f.i(v.oca_type);
    // An order without a comment hashes as it did before the comment existed.
    if (!v.comment.empty()) f.s(v.comment);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskDirection& v) {
    f.i(v.direction);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxConsLossDays& v) {
    f.i(v.value);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxDrawdown& v) {
    f.d(v.value); f.b(v.percent);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxIntradayLoss& v) {
    f.d(v.value); f.b(v.percent);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxIntradayFilledOrders& v) {
    f.i(v.limit);
}
template<class Sink>
void hash_intent_payload(Sink& f,
                         const source::detail::IntentRiskMaxPositionSize& v) {
    f.d(v.value);
}

void hash_selected_intents(BrokerStateHashSink& f, const source::detail::PineIntentState& state) {
    f.s(kSourceIntentDomain);
    // The native run only protects against a stale state. The owner, the kind
    // tag, the bracket flag and the replay pointer are addresses or transient.
    // None of them is folded.
    f.b(state.has_evaluation); f.b(state.replayed); f.i(state.label_ms);
    hash_intent_config(f, state.start_config); hash_intent_config(f, state.end_config);
    hash_intent_risk(f, state.start_risk); hash_intent_risk(f, state.end_risk);
    hash_intent_point(f, state.terminal_point);
    f.u(state.rows.size());
    state.rows.replay(f);
}

} // namespace

void source::detail::PineIntentRows::push_back(const PineIntentRow& row) {
    const auto start = bytes_.size();
    try {
        IntentSink f(bytes_);
        f.u(row.payload.index());
        std::visit([&f](const auto& payload) { hash_intent_payload(f, payload); }, row.payload);
        hash_intent_config(f, row.config);
        hash_intent_point(f, row.point);
        f.flush();
        ++count_;
    } catch (...) {
        bytes_.truncate(start);
        throw;
    }
}

void source::detail::PineIntentRows::replay(BrokerStateHashSink& sink) const {
    std::array<std::uint8_t, 4096> block;
    for (std::size_t first = 0; first < bytes_.size();) {
        const auto count = std::min(block.size(), bytes_.size() - first);
        bytes_.read(first, block.data(), count);
        sink.bytes(block.data(), count);
        first += count;
    }
}

void source::fold_setting(BrokerStateHashSink& f, const PineStrategyConfig& config) {
    hash_intent_config(f, config);
    f.b(config.calc_on_every_history_tick);
    f.i(static_cast<int>(config.varip_storage));
}

void source::fold_setting(BrokerStateHashSink& f, const StrategyOverrides& value) {
    f.d(value.initial_capital); f.d(value.commission_value); f.d(value.default_qty_value);
    f.i(value.pyramiding); f.i(value.slippage); f.i(value.commission_type);
    f.i(value.default_qty_type); f.i(value.process_orders_on_close);
    f.i(value.calc_on_order_fills); f.i(value.close_entries_rule);
    if (value.max_unfilled_orders >= 0) {
        f.s("max-unfilled-orders-override/v1"); f.i(value.max_unfilled_orders);
    }
    if (value.backtest_fill_limits_assumption >= 0) {
        f.s("fill-limits-override/v1"); f.i(value.backtest_fill_limits_assumption);
    }
}

void source::detail::fold_setting(BrokerStateHashSink& f, const PineIntentPayload& row) {
    f.u(row.index());
    std::visit([&f](const auto& payload) { hash_intent_payload(f, payload); }, row);
}

void source::PineStrategyHost::hash_host_extension(BrokerStateHashSink& f) const {
    f.s(kSourceAdapterDomain);
    // The next run starts with the host's own limits. They count beside the
    // limits in force where the two differ.
    const auto own = adapter_.host_risk_config();
    BrokerStateHashSink declared, in_force;
    hash_intent_risk(declared, own);
    hash_intent_risk(in_force, adapter_.capture_replay_risk_config());
    if (declared.h != in_force.h) {
        f.s("host-limits/v1");
        hash_intent_risk(f, own);
    }
    if (const auto* held = detail::held_host_run(*this); held && !held->next.empty()) {
        f.s("next-settings/v1");
        f.u(held->next.size());
        for (const auto& edit : held->next) edit(&f);
    }
    f.b(config_.process_orders_on_close); f.b(config_.calc_on_order_fills);
    if (config_.calc_on_every_history_tick) {
        f.s("pine-history-declaration/v1"); f.i(static_cast<int>(config_.varip_storage));
    }
    f.d(config_.initial_capital); f.i(config_.default_qty_type); f.d(config_.default_qty_value);
    f.i(config_.pyramiding); f.d(config_.commission_value); f.i(config_.commission_type);
    f.i(config_.slippage); hash_margins(f, config_, this);
    f.b(config_.close_entries_rule_any); f.b(config_.src_series_active);
    if (config_.backtest_fill_limits_assumption > 0) f.i(config_.backtest_fill_limits_assumption);
    if (config_.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders) {
        f.s("max-unfilled-orders/v1"); f.u(config_.max_unfilled_orders);
    }
    fold_setting(f, override_);
    f.i(source_bar_index_); f.u(source_callback_count_);
    f.b(source_prepare_failed_);
    if (history_ticks_set_aside_) f.s("history-ticks-set-aside/v1");
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // The auxiliary feed and its chart ranges never change during a run; the
    // first hash after they were set takes their digest (aux_security_digest:
    // aux_security_bars_, aux_security_input_tf_, aux_security_chart_begin_,
    // aux_security_chart_end_).
    f.u(aux_security_bars_.size()); f.s(aux_security_input_tf_);
    f.u(aux_security_chart_begin_.size()); f.u(aux_security_chart_end_.size());
    f.u(aux_security_digest());
    // The second feed, only when installed: a run without it keeps its hash.
    if (aux_security_finer_feed_) {
        f.s("aux-finer-feed/v1");
        f.u(aux_security_finer_feed_digest());
        f.b(aux_security_finer_feeding_);
    }
#endif
    if (!pine_security_states_.empty() || !foreign_security_sites_.empty()
        || request_next_runtime_instance_ != 1) {
        f.s("request-data-window/v1");
        f.i(security_data_start_ms_);
    }
    // Per-site request.security semantics, in sec_id order. Folded under
    // their own domain and only when a site is registered, so a run without
    // request.security keeps the hash it had.
    if (!pine_security_states_.empty()) {
        f.s(kSourceSecurityDomain);
        f.u(pine_security_states_.size());
        for (const auto& [sec_id, pine] : pine_security_states_) {
            f.i(sec_id);
            f.b(pine.lookahead_on);
            f.b(pine.gaps_on);
            if (pine.slot_before_chart != -1) {
                f.s("security-slot-before-chart/v1");
                f.i(pine.slot_before_chart);
            }
            if (pine.series_selected_timeframe) f.s("series-selected-timeframe/v1");
            hash_last_bars(f, pine.bar_limit, pine.first_bar_ms);
            if (pine.native_gap_chart_open) {
                f.s("native-gap-chart/v1");
                f.b(pine.native_gap_chart_open.has_value());
                f.i(*pine.native_gap_chart_open);
            }
            if (pine.next_row != 0) {
                f.s("security-request-row/v1");
                f.u(pine.next_row);
            }
            f.b(pine.calling_close_completes_partial);
            // Folded only when set: every other site keeps the digest it had.
            if (pine.no_loaded_bars) f.b(pine.no_loaded_bars);
            if (pine.finer_feed_served) f.s("security-finer-feed/v1");
            if (pine.chart_tf_resolved) f.s("security-chart-timeframe/v1");
            f.b(pine.heikinashi);
            f.d(pine.ha_prev_open);
            f.d(pine.ha_prev_close);
            f.b(pine.ha_seeded);
            // The projection in hand, not the ones read ahead: later buckets
            // are a function of input the run has not consumed yet, and a
            // prefix run must hash like the full run up to its last bar.
            f.b(!pine.historical_projections.empty());
            if (!pine.historical_projections.empty()) {
                f.u(pine.historical_projection_cursor);
                f.b(pine.historical_projection_dispatched);
                // Ended buckets are dropped, so the one in hand is the first
                // one held. The cursor still counts from the run's first.
                const auto& projection = pine.historical_projections.front();
                f.d(projection.bar.open); f.d(projection.bar.high);
                f.d(projection.bar.low); f.d(projection.bar.close);
                f.d(projection.bar.volume); f.i(projection.bar.timestamp);
                f.i(projection.first_child_ms);
                f.b(projection.is_complete);
            }
            f.b(pine.lower_tf_requested);
            f.i(pine.lower_tf_ratio);
            f.i(pine.lower_tf_seconds);
            f.b(pine.lower_tf_array_requested);
            f.i(pine.lower_tf_sub_bar_index);
            f.b(pine.lower_tf_use_input);
            f.i(pine.lower_tf_input_aggregation_ratio);
            f.u(pine.lower_tf_input_buffer.size());
            for (const Bar& bar : pine.lower_tf_input_buffer) {
                f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close);
                f.d(bar.volume); f.i(bar.timestamp);
            }
            f.b(pine.calling_open_latches_first);
            f.b(pine.first_bucket_published);
            f.i(pine.slice_open_label);
            f.i(pine.last_published_label);
            f.u(pine.deferred_aux.size());
            for (const auto& held : pine.deferred_aux) {
                f.d(held.bar.open); f.d(held.bar.high); f.d(held.bar.low);
                f.d(held.bar.close); f.d(held.bar.volume); f.i(held.bar.timestamp);
                f.i(held.next_input_ms.value_or(0));
                f.b(held.calling_bar_complete);
                if (held.input_caller != 0 || held.release_after_body != 0
                    || held.chart_caller != 0) {
                    f.s("deferred-aux-request/v1");
                    f.u(held.input_caller);
                    f.u(held.release_after_body);
                    f.u(held.chart_caller);
                }
            }
            hash_request_delivery(f, pine.last_request_delivery, "security-last-request/v2");
        }
    }
    if (!request_caller_ids_.empty() || !request_chart_callers_.empty()
        || request_next_runtime_instance_ != 1) {
        f.s(kSourceSecurityDomain);
        f.s("pineforge-source-request-callers/v2");
        f.u(request_next_caller_);
        f.u(request_next_runtime_instance_);
        request_caller_ids_.hash(f);
        const auto& prefix = request_chart_prefix_;
        const auto& bars = request_caller_ids_.bars();
        f.u((bars ? bars->retired_charts() : 0) + prefix.count + request_chart_callers_.size());
        if (bars) bars->apply_charts(f);
        prefix.walk([&](const auto* rows, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i) hash_chart_caller(f, rows[i]);
            return true;
        });
        for (const auto& row : request_chart_callers_) hash_chart_caller(f, row);
    }
    // The rates of pairs of currencies decide the script's conversions. Only
    // when handed in, so a host without them keeps the hash it had.
    if (!currency_pairs_.empty()) {
        f.s("currency_pairs");
        f.u(currency_pairs_.size());
        for (const auto& pair : currency_pairs_) {
            f.s(pair.from);
            f.s(pair.to);
            f.u(pair.digest);
        }
        f.b(account_rates_from_pairs_);
    }
    // The chart's pro_name decides how a bare ticker request reads
    // (chart_reads_bare_ticker), so it is run state. The symbol-data digest
    // below holds it too, but that digest folds only when request data is
    // present; this fold does not wait for it. Only when set, so a host that
    // never sets it keeps the hash it had.
    if (!chart_pro_name_.empty()) {
        f.s("chart_pro_name");
        f.s(chart_pro_name_);
    }
    // The script can trade by the chart's texts. Only when set, as above.
    if (!chart_texts_.empty()) {
        f.s("chart_texts");
        f.u(chart_texts_.size());
        for (const auto& [name, text] : chart_texts_) {
            f.s(name);
            f.s(text);
        }
    }
    // The chart's own bars, only when installed: a run without them keeps its hash.
    if (!chart_bars_.empty()) {
        f.s("chart-bars/v1");
        f.u(chart_bars_.digest());
    }
    // Lane XSYM-D: the request sites of other symbols -- registration and
    // per-run cursors -- and the request data the run was handed (the feeds'
    // keys and sizes, the facts and the recorded series, through the digest
    // the setters keep; the feeds' bars are the projected spec's instrument
    // feeds, which the continuation digest folds). Under their own domain and
    // only when present, so every run without them keeps the hash it had.
    const auto feed_count = symbol_feeds_lent_ ? symbol_feed_views_.size() : symbol_feeds_.size();
    if (!foreign_security_sites_.empty() || feed_count != 0
        || !symbol_facts_.empty() || !recorded_series_.empty()) {
        f.s(kSourceSymbolDataDomain);
        f.u(feed_count);
        f.u(symbol_facts_.size());
        f.u(recorded_series_.size());
        f.u(symbol_data_digest_);
        f.u(foreign_security_sites_.size());
        for (const auto& [sec_id, site] : foreign_security_sites_) {
            f.i(sec_id);
            f.s(site.symbol);
            f.s(site.requested_tf);
            f.b(site.lookahead);
            f.b(site.gaps);
            f.b(site.ignore_invalid);
            if (site.series_selected_timeframe) f.s("series-selected-timeframe/v1");
            hash_last_bars(f, site.bar_limit, site.first_bar_ms);
            if (site.kind == ForeignSecuritySite::Kind::IntrabarArray) f.s("array-request/v1");
            f.s(site.tf);
            f.b(site.invalid);
            f.u(site.feed);
            f.i(site.delivered);
            f.i(site.column_row);
            f.i(site.eval.feed_count);
            f.i(site.close_ms);
        }
    }
    // The selected window's pre-roll capture, only while a selected run parks it
    // (selected_intents allocates nothing and is null for every other run).
    if (const source::detail::PineIntentState* const intents = detail::selected_intents(*this))
        hash_selected_intents(f, *intents);
    adapter_.hash_state(f); scheduler_.hash_state(f);
    const auto& feed = NativeExecutionConsumer::bound(*this);
    if (!feed.running_calculations() && feed.has_stream_marks())
        f.s("pine-marked-chart/v1");
    link_.hash_state(f);
}

} // namespace pineforge
