// Broker-state hash generic half. A host folds its own durable state through
// hash_host_extension; the source adapter's fold is the PineStrategyHost
// override in src/source/pine_state_hash.cpp.
#include "engine_internal.hpp"
#include "broker_state_hash_internal.hpp"
#include "native_execution_consumer.hpp"

#include <pineforge/query_refusal.hpp>

#include <cmath>

namespace pineforge {

// A host that overrides nothing keeps the bytes it always folded: the generic
// default reaches the deprecated spelling, whose default is the marker. That
// same forward is what keeps a subclass still written against the deprecated
// spelling in the fold.
void BacktestEngine::hash_host_extension(BrokerStateHashSink& sink) const {
    hash_source_extension(sink);
}

void BacktestEngine::hash_source_extension(BrokerStateHashSink& sink) const {
    sink.s("source:none");
}

bool BacktestEngine::hash_fixed_security_clocks(BrokerStateHashSink& f) const noexcept {
    // No bytes for an evaluator that never entered the opt-in clock.
    bool present = false;
    for (const auto& state : security_eval_states_) {
        const auto& clock = state.fixed_clock;
        if (!clock.cursor_ms) continue;
        present = true;
        static constexpr char domain[] = "native-fixed-security-clock/v1";
        f.u(sizeof(domain) - 1); f.bytes(domain, sizeof(domain) - 1);
        f.i(state.sec_id); f.s(state.tf); f.s(state.evaluator_input_tf);
        f.b(clock.cursor_ms.has_value()); f.i(*clock.cursor_ms);
        f.i(clock.observed_count);
        f.d(clock.observed.open); f.d(clock.observed.high);
        f.d(clock.observed.low); f.d(clock.observed.close);
        f.d(clock.observed.volume); f.i(clock.observed.timestamp);
    }
    return present;
}

uint64_t BacktestEngine::broker_state_hash() const {
    // The selected-window fence comes first, ahead of the projection (a
    // virtual, so a host override) and of any fold: a read the window no longer
    // owns is refused by name, never answered from state it left behind.
    if (NativeExecutionConsumer::selected_query_closed(*this)) {
        throw SelectedWindowQueryAfterSeal();
    }
    return broker_state_hash_projection();
}

uint64_t BacktestEngine::order_fill_digest() const {
    if (NativeExecutionConsumer::selected_query_closed(*this)) {
        throw SelectedWindowQueryAfterSeal();
    }
    const IExecutionConsumer& consumer = execution_consumer();
    const uint64_t digest = as_native_consumer(consumer).order_fill_digest(*this);
    as_native_consumer(consumer).request_core().rethrow_book_read_failure();
    return digest;
}

uint64_t BacktestEngine::broker_state_hash_projection() const {
    const IExecutionConsumer& consumer = execution_consumer();
    const std::uint64_t execution = consumer.continuation_hash();
    // The fold cannot throw: a read of the spilled book that failed inside it
    // was carried by the core and is thrown here, never folded as a hash it
    // cut short.
    as_native_consumer(consumer).request_core().rethrow_book_read_failure();
    return broker_state_hash_from_execution_hash(execution);
}

uint64_t BacktestEngine::broker_state_hash_from_execution_hash(
        std::uint64_t execution_hash) const {
    BrokerStateHashSink f;
    f.s("pineforge-broker-state/v21");
    f.u(execution_hash);

    // --- Position core ---
    f.i(static_cast<int64_t>(position_side_));
    f.d(position_entry_price_);
    f.i(position_entry_time_);
    f.d(position_qty_);
    f.i(position_entry_count_);
    f.i(position_open_bar_);
    f.i(position_cycle_seq_);
    f.i(next_position_cycle_seq_);

    f.b(opening_obligations_.pending());
    if (const auto& receipt = opening_obligations_.peek()) {
        const auto& owner = receipt->owner();
        f.i(owner.positionCycle);
        f.u(owner.producerFill);
        f.u(owner.orderIncarnation);
        f.i(owner.barIndex);
        f.i(owner.timestamp);
        f.i(static_cast<int64_t>(receipt->decision()));
        f.b(receipt->requires_adverse_pass());
        f.d(receipt->raw_fill_base());
    }

    // --- Physical lots ---
    f.u(pyramid_entries_.size());
    for (const auto& e : pyramid_entries_) {
        f.d(e.price); f.i(e.time); f.d(e.qty); f.s(e.entry_id);
        f.i(static_cast<int64_t>(e.entry_bar_index));
        f.s(e.entry_comment);
        f.d(e.max_runup); f.d(e.max_drawdown);
        f.b(e.skip_entry_bar_high); f.b(e.skip_entry_bar_low);
        f.commission({e.entry_commission_account, e.entry_commission_count}, e.qty);
        f.u(e.entry_incarnation);
        // The lot's sampled extremes (PyramidEntry::sampled_max_runup), folded
        // only where they differ from the carried pair: every lot whose carried
        // pair no host re-expressed folds exactly as before.
        const bool sampled_runup_differs =
            !std::isnan(e.sampled_max_runup) && e.sampled_max_runup != e.max_runup;
        const bool sampled_drawdown_differs =
            !std::isnan(e.sampled_max_drawdown) && e.sampled_max_drawdown != e.max_drawdown;
        if (sampled_runup_differs || sampled_drawdown_differs) {
            f.d(sampled_runup_differs ? e.sampled_max_runup : e.max_runup);
            f.d(sampled_drawdown_differs ? e.sampled_max_drawdown : e.max_drawdown);
        }
    }

    // A constant of this hash version. No run has a value for it.
    f.d(std::numeric_limits<double>::quiet_NaN());

    f.b(position_close_obligation_.pending());
    if (const auto& request = position_close_obligation_.peek()) {
        f.u(request->action_id);
        f.i(request->position_cycle);
        f.i(request->after_bar);
        f.s(request->comment);
    }

    f.d(net_profit_sum_);

    f.d(max_equity_);
    f.d(max_drawdown_);
    f.d(min_equity_);

    f.u(next_order_incarnation_);
    f.u(broker_fill_event_seq_);

    f.b(account_currency_fx_broker_epoch_initialized_);
    f.u(static_cast<uint64_t>(account_currency_fx_broker_epoch_));
    f.d(account_currency_fx_broker_rate_);
    if (account_fx_identity_) { // These host inputs were not folded with the active rates.
        f.s("account-fx:identity"); f.d(account_currency_fx_);
        f.u(account_currency_fx_rates_.size());
        for (auto ts : account_currency_fx_timestamps_) f.i(ts);
        for (auto rate : account_currency_fx_rates_) f.d(rate);
    }
    if (account_currency_fx_scalar_supplied_) f.s("account-currency-fx-scalar:supplied");
    f.d(gross_profit_sum_);
    f.d(gross_loss_sum_);
    f.i(win_trades_count_);
    f.i(loss_trades_count_);
    f.i(eventrades_count_);
    f.d(max_runup_);
    f.d(max_runup_pct_);
    f.d(max_drawdown_pct_);
    f.d(max_contracts_held_all_);
    f.d(max_contracts_held_long_);
    f.d(max_contracts_held_short_);

    // Since v19 the closed rows fold as their count and the consumer's running
    // digest of them, each row folded once, when it is final -- not a walk of
    // every row at every read, which made per-bar recording quadratic
    // (NativeExecutionConsumer::closed_rows_digest has the finality rule).
    f.u(trades_.size());
    f.u(as_native_consumer(execution_consumer()).closed_rows_digest(trades_));
    if (const auto* fill = first_fill()) {
        f.d(fill->price); f.d(fill->point_value); f.d(fill->fx); f.d(fill->step);
    }

    hash_fixed_security_clocks(f);
    hash_host_extension(f);
    return f.h;
}

} // namespace pineforge
