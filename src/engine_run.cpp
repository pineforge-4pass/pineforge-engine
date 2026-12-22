/*
 * engine_run.cpp — the account-currency FX series and scalar, the per-run state
 * reset, the chart-bar session predicate and the input accessors.
 *
 * The bar pumps, the magnifier sampling loop and the run entrypoints are not
 * here: driving a run is the market driver's and the execution consumer's
 * work, and the open_trade_* accessors are engine_trade_accessors.cpp's.
 * Two rules this file no longer states are the spec's: the chart body's EMA
 * warmup mode is the ambient ta::EmaSeeding default the source layer raises
 * around one evaluation context, and whether a bar's own close executes the
 * market orders that bar's script just placed is NativeCloseExecution
 * (AfterCalculation vs NextEligiblePoint). ADR-0001 rule 5.
 */

#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include "run_results_errors.hpp"

#include <pineforge/cache_policy.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <unordered_set>

namespace pineforge {
using namespace internal;

bool BacktestEngine::set_account_currency_fx_series(
        const int64_t* timestamps_ms, const double* rates, int n) {
    guard_native_mutation("set_account_currency_fx_series");
    // Timestamped FX is not route-complete for the realtime scheduler. Reject
    // late installation as well as stream_begin-with-series so callers cannot
    // bypass fail-closed behavior by changing configuration after warmup.
    if (!accepts_account_currency_fx()) return false;
    if (n < 0 || (n > 0 && (!timestamps_ms || !rates))) return false;
    std::vector<int64_t> next_timestamps;
    std::vector<double> next_rates;
    if (n > 0) {
        next_timestamps.reserve(static_cast<std::size_t>(n));
        next_rates.reserve(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            if ((i > 0 && timestamps_ms[i] <= timestamps_ms[i - 1])
                || !std::isfinite(rates[i]) || rates[i] <= 0.0) {
                return false;
            }
            next_timestamps.push_back(timestamps_ms[i]);
            next_rates.push_back(rates[i]);
        }
    }
    return write_setting("account_currency_fx_series", [this](auto stamps, auto values) {
        if (!execution_consumer().stage_account_currency_fx_series(stamps, values)) return false;
        account_currency_fx_timestamps_ = std::move(stamps);
        account_currency_fx_rates_ = std::move(values);
        return true;
    }, std::move(next_timestamps), std::move(next_rates));
}

double BacktestEngine::account_currency_fx_at(int64_t timestamp_ms) const {
    return account_fx_identity_ ? 1.0 : supplied_account_currency_fx_at(timestamp_ms);
}

double BacktestEngine::supplied_account_currency_fx_at(int64_t timestamp_ms) const {
    if (account_currency_fx_timestamps_.empty()) {
        return account_currency_fx_;
    }
    const auto it = std::upper_bound(
        account_currency_fx_timestamps_.begin(),
        account_currency_fx_timestamps_.end(), timestamp_ms);
    if (it == account_currency_fx_timestamps_.begin()) {
        return account_currency_fx_;
    }
    const std::size_t index = static_cast<std::size_t>(
        std::distance(account_currency_fx_timestamps_.begin(), it) - 1);
    return account_currency_fx_rates_[index];
}

double BacktestEngine::active_account_currency_fx() const {
    const auto* consumer = execution_consumer_slot_.ptr.get();
    const auto at = consumer ? as_native_consumer(*consumer).active_fx_time(current_bar_.timestamp)
                             : current_bar_.timestamp;
    return account_currency_fx_at(at);
}

// Reset per-run state, preserving handle configuration (test_handle_reuse_reset.cpp).
void BacktestEngine::reset_run_state() {
    // Closed-trade list + cached P&L / count accumulators.
    trades_.clear();
    trades_.reserve(256);
    range_end_trades_.clear();
    net_profit_sum_ = 0.0;
    gross_profit_sum_ = 0.0;
    gross_loss_sum_ = 0.0;
    win_trades_count_ = 0;
    loss_trades_count_ = 0;
    eventrades_count_ = 0;

    // Open position and request identities.
    reset_position_state_to_flat();   // position_side_/qty/price/time/count,
                                      // pyramid_entries_, trail, partial ids
    // Cycle ownership is scoped to this run, like order incarnations below.
    // A flat transition within a run must keep advancing it; only a new run
    // returns the allocator to its constructor value.
    next_position_cycle_seq_ = 1;
    // Request incarnations are report provenance scoped to one run.
    next_order_incarnation_ = 1;
    lot_excursion_hook_ = nullptr;
    fold_exit_trail_peak_ = std::numeric_limits<double>::quiet_NaN();

    // Equity + position-size extremes.
    max_equity_ = initial_capital_;
    min_equity_ = initial_capital_;
    keep_extremes({});
    window_low_ = std::numeric_limits<double>::infinity();
    window_peak_ = 0.0;
    report_sink_state_.equity_prefix = {};
    set_curve_marks({});
    max_contracts_held_all_ = 0.0;
    max_contracts_held_long_ = 0.0;
    max_contracts_held_short_ = 0.0;
    equity_curve_.clear();           // retain capacity (handle-reuse sweep pattern)
    bars_in_market_ = 0;
    first_bar_open_ = std::numeric_limits<double>::quiet_NaN();
    broker_state_hashes_.clear();    // ABI v4 task 6: retain capacity like equity_curve_
    if (execution_consumer_slot_.ptr) {
        auto& rows = as_native_consumer(*execution_consumer_slot_.ptr).row_stores();
        rows.equity.reset(equity_curve_, rows.bytes);
        rows.hashes.reset(broker_state_hashes_, rows.bytes);
    }
    reset_optional_sequence_witness();  // Fixed witnesses reset with their arrays
    last_script_continuation_hash_ = 0;
    last_script_continuation_valid_ = false;

    // Generic risk-adjacent lifecycle state.
    position_close_obligation_ = {};
    broker_fill_event_seq_ = 0;

    // Per-bar cursor state.
    bar_index_ = 0;
    prev_bar_timestamp_ = 0;
    // The chart's native daily partition is rebuilt per run by the
    // multi-timeframe run() (prepare_chart_day_partition); a run that never
    // builds one must not report a stale one.
    chart_day_partition_ = NativeDayPartition{};
    account_currency_fx_broker_epoch_initialized_ = false;
    account_currency_fx_broker_epoch_ = 0;
    account_currency_fx_broker_rate_ = account_fx_identity_ ? 1.0 : account_currency_fx_;

    // A normal run starts a new lifecycle. stream_warmup_mode_ is deliberately
    // preserved: stream_begin sets it before delegating to run() so historical
    // bars are not mislabeled as the rightmost realtime bar.
    stream_phase_ = StreamPhase::IDLE;
    stream_input_tf_ms_ = 0;
    stream_next_input_open_ms_ = 0;
    stream_clock_ms_ = 0;
    stream_last_tick_ms_ = 0;
    stream_last_sequence_ = 0;
    stream_seen_sequence_ = false;
    stream_has_input_bar_ = false;
    stream_input_bar_ = Bar{};
    stream_last_price_ = 0.0;
    stream_has_last_price_ = false;
    stream_next_script_bar_index_ = 0;
    stream_script_bar_had_tick_ = false;
    stream_script_tick_seen_ = false;
    stream_input_mode_ = StreamInputMode::UNSET;
    stream_observe_actions_ = false;
    stream_action_sequence_ = 0;
    stream_order_actions_.clear();

    // Per-bar trace/diagnostic buffers (trace_enabled_ is config — preserved).
    if (trace_enabled_) {
        trace_buffer_.clear();                       // keep capacity for the next traced run
    } else {
        trace_buffer_ = {};  // release retained capacity
    }
    trace_names_.clear();
    trace_name_index_.clear();
}

// --- Input injection helpers ---
namespace {

[[noreturn]] void reject_input(const std::string& key, const char* expected) {
    const std::string input_error_message =
        "Invalid value for input '" + key + "': expected " + expected;
    throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
        {{"input", key}, {"reason", "unparseable_value"}}, input_error_message);
}

template <typename T>
T parse_numeric_input(const std::string& key, const std::string& text, const char* expected) {
    // Preserve the conversion used for valid values; require it to consume all
    // bytes and report its parse errors as rejected settings.
    std::size_t consumed = 0;
    T parsed{};
    try {
        if constexpr (std::is_same_v<T, double>) {
            parsed = std::stod(text, &consumed);
        } else if constexpr (std::is_same_v<T, int>) {
            parsed = std::stoi(text, &consumed);
        } else {
            parsed = std::stoll(text, &consumed);
        }
    } catch (const std::invalid_argument&) {
        reject_input(key, expected);
    } catch (const std::out_of_range&) {
        reject_input(key, expected);
    }
    if (consumed != text.size()) reject_input(key, expected);
    if constexpr (std::is_floating_point_v<T>) {
        if (!std::isfinite(parsed)) reject_input(key, expected);
    }
    return parsed;
}

}  // namespace

double BacktestEngine::get_input_double(const std::string& key, double default_val) const {
    const auto it = inputs_.find(key);
    return it == inputs_.end() ? default_val
                              : parse_numeric_input<double>(key, it->second, "a finite number");
}

int BacktestEngine::get_input_int(const std::string& key, int default_val) const {
    const auto it = inputs_.find(key);
    return it == inputs_.end() ? default_val
                              : parse_numeric_input<int>(key, it->second, "an integer");
}

int64_t BacktestEngine::get_input_int64(const std::string& key, int64_t default_val) const {
    const auto it = inputs_.find(key);
    return it == inputs_.end() ? default_val
                              : parse_numeric_input<int64_t>(key, it->second, "a 64-bit integer");
}

bool BacktestEngine::get_input_bool(const std::string& key, bool default_val) const {
    const auto it = inputs_.find(key);
    if (it == inputs_.end()) return default_val;
    const std::string& v = it->second;
    if (v == "true" || v == "1") return true;
    if (v == "false" || v == "0") return false;
    reject_input(key, "true, false, 1 or 0");
}


std::string BacktestEngine::get_input_string(const std::string& key, const std::string& default_val) const {
    auto it = inputs_.find(key);
    if (it != inputs_.end()) return it->second;
    return default_val;
}

void BacktestEngine::visit_input_string(const std::string& key, std::string_view default_val,
        const std::function<void(std::string_view)>& emit, std::size_t window) const {
    if (!window) throw std::invalid_argument("empty settings window");
    window = std::min(window, CacheDefaults::TextWindows::chunk_bytes);
    const auto it = inputs_.find(key);
    auto value = it == inputs_.end() ? default_val : std::string_view(it->second);
    while (!value.empty()) {
        const auto part = value.substr(0, window);
        emit(part);
        value.remove_prefix(part.size());
    }
}

// --- The host-supplied scalar account-currency rate ---
// The scalar is the rate supplied_account_currency_fx_at() answers wherever no curve
// point is active. Whether a host supplied it is kept apart from its value: the
// ledger converts at the 1.0 fallback as it always has, while a caller that
// needs host data asks has_account_currency_fx_at() first.
bool BacktestEngine::install_account_currency_fx_scalar(double rate) noexcept {
    const bool valid = std::isfinite(rate) && rate > 0.0;
    account_currency_fx_ = valid ? rate : 1.0;
    account_currency_fx_scalar_supplied_ = valid;
    return valid;
}

bool BacktestEngine::set_account_currency_fx_scalar(double rate) {
    guard_native_mutation("set_account_currency_fx_scalar");
    // Run configuration, held to the window the curve setter keeps: a stream
    // takes no rate once its warmup has begun, and a refused call changes
    // nothing.
    if (!accepts_account_currency_fx()) return false;
    write_setting("account_currency_fx_scalar", [this](double value) {
        install_account_currency_fx_scalar(value);
    }, rate);
    return std::isfinite(rate) && rate > 0.0;
}

bool BacktestEngine::has_account_currency_fx_at(std::int64_t at_ms) const noexcept {
    if (account_currency_fx_scalar_supplied_) return true;
    // The same boundary supplied_account_currency_fx_at() reads: a point is active from
    // its own timestamp on, and before the first point only the scalar answers.
    return !account_currency_fx_timestamps_.empty()
        && account_currency_fx_timestamps_.front() <= at_ms;
}

void BacktestEngine::release_run_results() {
    auto* consumer = execution_consumer_slot_.ptr.get();
    if (stream_phase_ == StreamPhase::REALTIME || stream_warmup_mode_
        || report_sink_setter_status() != 0
        || (consumer && as_native_consumer(*consumer).run_results_release_busy())) {
        throw detail::ActiveRunResultsRelease();
    }
    if (!trades_.released()) {
        trades_.release();
        range_end_trades_.release();
        release_report_scratch();
        chart_day_partition_ = NativeDayPartition{};
        if (consumer) as_native_consumer(*consumer).release_run_results();
    }
    // An explicit release clears an earlier read or setter refusal, but
    // leaves a failed run (or a pending setup failure) diagnosable.
    if (last_run_status_ == 0) clear_run_failure(*this);
    else NativeExecutionConsumer::clear_cabi_run_results_release_refusal(*this);
}

}  // namespace pineforge
