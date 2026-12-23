#pragma once

// Pine-only lowering facts. This header deliberately sits above the generic
// native-host surface: no native kernel type learns a Pine source identifier,
// sizing convention, or lifecycle vocabulary from it.
#include <pineforge/native_host.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/order_values.hpp>
#include <pineforge/compat/pine/intraday_cap.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/order_link.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <array>
namespace pineforge::source {

// Pine entry ids and from_entry values are source strings, never a
// kernel-owned identifier type.
using SourceId = std::string;

class PineStrategyHost;
class PineScheduler;
class PineExecutionAdapter;
namespace detail {
struct StagedValues;
}

// The host folds its order link separately.
inline constexpr char kSourceAdapterDomain[] = "pineforge-source-adapter/v6";

// The adapter's forced-close vocabulary. These strings are TradingView report
// shape, so they are written and read entirely inside the source layer: the
// kernel records execution::CloseCause instead of decoding them; the source
// layer supplies the corresponding report labels.
inline constexpr char kIntradayLossComment[] = "Close Position (Max intraday Loss)";
inline constexpr char kMaxDrawdownComment[] = "Close Position (Max Drawdown)";

// TradingView's calc_on_order_fills cascade guard. It is a Pine literal, not a
// kernel default: project() hands it to the generic cadence as
// NativeRunSpec::max_recalculations_per_point, and the adapter's own first-open
// execution chain keeps refusing at the same count.
inline constexpr std::uint32_t kCoofLoopGuard = 1U << 20;

enum class PineVaripStorage : std::uint8_t { Unknown, OutsideStore, StoreBacked };

struct PineStrategyConfig {
    bool process_orders_on_close = false;
    bool calc_on_order_fills = false;
    double initial_capital = 1000000.0;
    int default_qty_type = static_cast<int>(QtyType::FIXED);
    double default_qty_value = 1.0;
    int pyramiding = 1;
    double commission_value = 0.0;
    int commission_type = static_cast<int>(CommissionType::PERCENT);
    int slippage = 0;
    double margin_long = std::numeric_limits<double>::quiet_NaN();
    double margin_short = std::numeric_limits<double>::quiet_NaN();
    bool close_entries_rule_any = false;
    bool src_series_active = false;
    int backtest_fill_limits_assumption = 0;
    PineVaripStorage varip_storage = PineVaripStorage::Unknown;
    bool calc_on_every_history_tick = false;
    // A run setting, not a declaration: only the max_unfilled_orders override
    // changes it, and project() hands it to NativeRunSpec::max_unfilled_orders.
    std::uint64_t max_unfilled_orders = order_machine::kDefaultMaxUnfilledOrders;

    // A written margin, including zero or 100, wins on its own side.
    // An omitted margin uses the symbol's positive rate, or 100 if it has none.
    PineStrategyConfig with_margins(
            const std::unordered_map<std::string, double>* symbol = nullptr) const {
        const auto percent = [symbol](double declared, const char* key) {
            if (!std::isnan(declared)) return declared;
            if (symbol && !symbol->empty()) {
                const auto it = symbol->find(key);
                if (it != symbol->end() && std::isfinite(it->second) && it->second > 0)
                    return it->second;
            }
            return 100.0;
        };
        auto result = *this;
        result.margin_long = percent(margin_long, "margin_long");
        result.margin_short = percent(margin_short, "margin_short");
        return result;
    }
};

struct StrategyOverrides {
    double initial_capital = std::numeric_limits<double>::quiet_NaN();
    double commission_value = std::numeric_limits<double>::quiet_NaN();
    double default_qty_value = std::numeric_limits<double>::quiet_NaN();
    int pyramiding = -1;
    int slippage = -1;
    int commission_type = -1;
    int default_qty_type = -1;
    int process_orders_on_close = -1;
    int calc_on_order_fills = -1;
    int close_entries_rule = -1;
    // Negative leaves the run's cap on unfilled orders at its default.
    std::int64_t max_unfilled_orders = -1;
    int backtest_fill_limits_assumption = -1;
};

// One installed feed of another symbol as the adapter folds it (hash_state):
// its key and its sizes. Its bars are never staged here: the host hands
// them to the projected spec for its configure.
struct StagedInstrumentFeed {
    std::string instrument{};
    std::string tf{};
    std::uint64_t bars = 0;
    std::uint64_t columns = 0;
};

// Value snapshot supplied by PineStrategyHost at the begin boundary. It owns
// every source-side value the adapter needs to form a run spec; none of these
// values are retained by generic native code.
struct StagedConfiguration {
    SymInfo syminfo{};
    InputsMap inputs{};
    std::string chart_timezone{};
    double account_fx = 1.0;
    std::vector<std::int64_t> account_fx_effective_from_ms{};
    std::vector<double> account_fx_per_quote{};
    std::optional<double> quantity_grid{};
    // Other symbols' feeds the host installed for its request sites,
    // by key and size; the host lends their bars to the spec.
    std::vector<StagedInstrumentFeed> instrument_feeds{};
};

enum class PineOrderFamily : std::uint8_t {
    Entry = 0,
    Close = 1,
    CloseAll = 2,
    ExitLimit = 3,
    ExitStop = 4,
    ExitTrail = 5,
    Order = 6,
    Margin = 7,
    Risk = 8,
};

struct PineExitLevels {
    double limit = std::numeric_limits<double>::quiet_NaN();
    double stop = std::numeric_limits<double>::quiet_NaN();
    double trail_points = std::numeric_limits<double>::quiet_NaN();
    double trail_offset = std::numeric_limits<double>::quiet_NaN();
    double trail_price = std::numeric_limits<double>::quiet_NaN();
    double profit_ticks = std::numeric_limits<double>::quiet_NaN();
    double loss_ticks = std::numeric_limits<double>::quiet_NaN();
};

struct PineSizingSnapshot {
    double equity = std::numeric_limits<double>::quiet_NaN();
    double price = std::numeric_limits<double>::quiet_NaN();
    double fx = std::numeric_limits<double>::quiet_NaN();
    double mark = std::numeric_limits<double>::quiet_NaN();
};

// Indexed by the setter's percent argument. Keep even a disabled value
// for a configuration read; an empty slot means no declaration.
struct PineLossLimit {
    std::array<std::optional<double>, 2> amounts{};

    double amount() const noexcept {
        return amounts[0].value_or(amounts[1].value_or(0.0));
    }
    bool active() const noexcept { return amounts[0] > 0.0 || amounts[1] > 0.0; }
};

// Preserve the signed direction codes in replay snapshots and state hashes.
// Neither is an intersection result, never a direction argument.
enum PineEntryDirections : int {
    EntryShortOnly = -1, EntryBoth = 0, EntryLongOnly = 1, EntryNeither = 2
};

inline bool allows_long(PineEntryDirections sides) noexcept {
    return sides == EntryBoth || sides == EntryLongOnly;
}

inline bool allows_short(PineEntryDirections sides) noexcept {
    return sides == EntryBoth || sides == EntryShortOnly;
}

inline PineEntryDirections entry_directions(bool longs, bool shorts) noexcept {
    return longs ? (shorts ? EntryBoth : EntryLongOnly) : (shorts ? EntryShortOnly : EntryNeither);
}

// The host's own limits. They seed every run. A script's call tightens the
// limits of that run's link and leaves these alone.
struct PineRiskState {
    PineEntryDirections direction = EntryBoth;
    int max_cons_loss_days = 0;
    // The host's last setting in each unit.
    PineLossLimit drawdown;
    PineLossLimit intraday_loss;
    int max_intraday_filled_orders = 0;
    double max_position_size = 0.0;
};

// The source-risk CONFIGURATION alone, for the selected-window replay bracket
// (PineExecutionAdapter::capture_replay_risk_config and
// restore_replay_risk_config). It holds no running balance and no count of a
// day's fills.
struct PineReplayRiskConfig {
    PineEntryDirections direction = EntryBoth;
    int max_cons_loss_days = 0;
    PineLossLimit drawdown;
    PineLossLimit intraday_loss;
    // Scalar reads show the sole amount, or cash when both are present.
    // Restore and hashing use the declarations above, never these views.
    double max_drawdown = 0.0;
    double max_drawdown_percent = 0.0;
    double max_intraday_loss = 0.0;
    double max_intraday_loss_percent = 0.0;
    int max_intraday_filled_orders = 0;
    double max_position_size = 0.0;
};

class PineExecutionAdapter;

// Read-only view facade for the C pending-order projection. This
// exposes named source values to native fixture tests while keeping
// observer reads side-effect-free; C ABI wiring is separate.
class PendingIntentView {
public:
    int size() const noexcept;
    int probe_fill_qty(int index, double fill_price, double* qty,
                       int* close_only, int* partition) const noexcept;
    int level_resolved(int index) const noexcept;
    int effective_levels(int index, double* stop, double* limit,
                         double* trail_activation) const noexcept;
    int copy_v1(int index, pf_pending_order_v1_t* out) const noexcept;
    int last_bar_dual_entry_path() const noexcept;
    double trail_best_price() const noexcept;
private:
    friend class PineExecutionAdapter;
    const OrderLink* link() const noexcept;
    int visit(const std::function<bool(const OrderLink::StandingOrder&)>& read) const;
    bool at(int index, OrderLink::StandingOrder& row) const noexcept;
    const PineExecutionAdapter* owner_ = nullptr;
};

class PineExecutionAdapter {
public:
    // Keep the legacy host's construction surface valid. A null
    // host means this compatibility carrier has no lowering authority.
    PineExecutionAdapter();
    PineExecutionAdapter(NativeStrategyHost& host);

    void bind(NativeStrategyHost& host) noexcept;
    void reset_for_run();
    void set_configuration(const PineStrategyConfig& config) noexcept;
    // For every calculation and order call. The run keeps its settings until
    // the declaration is another one than it has taken.
    void follow_configuration(const PineStrategyConfig& config) noexcept;
    void set_staged_configuration(const StagedConfiguration& staged);
    void set_staged_configuration(const StagedConfiguration& staged, const CacheDefaults::LinkWindows&);
    // Actual optional cache bytes: input strings and ordering, then FX.
    std::pair<std::size_t, std::size_t> staged_cache_bytes() const noexcept;
    void set_begin_mode(bool is_stream) noexcept;

    // `instrument_feeds`, when given, is moved into the spec's instrument
    // feeds (and back into it if the projection throws).
    NativeRunSpec project(const PineStrategyConfig&, const StagedConfiguration&,
                          const NativeBeginArgs&,
                          NativePathOrder path_order = NativePathOrder::Auto,
                          std::vector<NativeInstrumentFeed>* instrument_feeds = nullptr) const;
    // How a script's run treats its orders, its margin calls and its risk limits.
    static NativeOrderRules order_rules(const SymInfo& symbol, const order_machine::RunGrid& grid);

    const PendingIntentView& pending_intent_view() const noexcept { return pending_view_; }
    // The orders standing at the call, in the machine's order. Each is lent
    // for its call alone. False stops the walk.
    int visit_fixture_pending(const std::function<bool(const OrderLink::StandingOrder&)>& read) const;
    // Fixture-only read of the units still held under this entry id.
    double source_unclosed_qty_for(const SourceId& id) const noexcept {
        return fixture_close_logical_units(id);
    }
    double fixture_close_logical_units(const SourceId&) const noexcept;
    std::size_t fixture_close_logical_count() const noexcept;

    void set_risk_direction(int direction) noexcept;
    void set_risk_max_cons_loss_days(int value) noexcept;
    void set_risk_max_drawdown(double value, bool percent) noexcept;
    void set_risk_max_intraday_loss(double value, bool percent) noexcept;
    void set_risk_max_intraday_filled_orders(int value) noexcept;
    void set_risk_max_position_size(double value) noexcept;
    // The host's own declarations, without the scalar views. The next run
    // starts with them.
    PineReplayRiskConfig host_risk_config() const noexcept;
    // Exact capture/restore of the source-risk configuration (replay seam):
    // the limits in force. They are the run's own from its begin until the
    // next begin, and the host's where no run has calculated yet.
    // Restore replaces the declarations, including empty slots, without
    // rewinding risk or cap accounting. During a run it changes that run
    // alone, otherwise the host's own declarations.
    PineReplayRiskConfig capture_replay_risk_config() const noexcept;
    void restore_replay_risk_config(const PineReplayRiskConfig&);
    // Read-only fixture observations. They expose callback coordinates
    // already owned by the adapter; no test path can mutate the native book.
    bool fixture_coof_recalc_active() const noexcept { return coof_recalc_active_; }
    const HistoryTickRows& history_tick_coverage() const noexcept {
        return history_coverage_;
    }
    void hash_state(BrokerStateHashSink&) const;

private:
    friend class PendingIntentView;
    friend class PineStrategyHost;
    friend class PineScheduler;
    void release_run_results() noexcept;

    NativeStrategyHost& require_host() const;
    double default_sizing_quotient(const PineSizingSnapshot&, const pine::orders::Settings&) const;
    double default_sizing_units(const PineSizingSnapshot&) const;

    // @source-state begin
    NativeStrategyHost* host_ = nullptr;
    // Run-result evidence, not executable state. Only the scheduler advances
    // an observation row; the matching book never reads its prices or counts.
    mutable HistoryTickRows history_coverage_;
    PineStrategyConfig config_{};
    std::uint64_t history_observations_digest_ = 1469598103934665603ULL;
    StagedConfiguration staged_{};
    void stage_values(const StagedConfiguration&, const InputsMap&, const std::vector<std::int64_t>&,
                      const std::vector<double>&, const CacheDefaults::LinkWindows&,
                      const std::string& directory, ScratchIoPolicy);
    mutable std::uint64_t run_counter_ = 0;
    bool coof_recalc_active_ = false;
    bool stream_mode_ = false;
    PineRiskState risk_{};
    int last_bar_dual_entry_path_ = 0;
    PendingIntentView pending_view_{};
    // @source-state end
    // The bound host's PineStrategyHost view (pine_view_of),
    // kept with the host it was taken from. It was a thread_local memo, and a
    // strategy module is dlopen'd, where every thread_local read is a dynamic
    // TLS lookup. Not state: a function of host_.
    mutable const NativeStrategyHost* pine_view_host_ = nullptr;
    mutable PineStrategyHost* pine_view_ = nullptr;
    PineStrategyHost* pine_view_of(NativeStrategyHost* host) const noexcept;
    const OrderLink::Run* limits_run() const noexcept;
    std::shared_ptr<const detail::StagedValues> staged_values_;
};

} // namespace pineforge::source
