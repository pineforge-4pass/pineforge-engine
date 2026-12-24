// Compiles and links what docs/pages/upgrading-2.0.md tells C and C++ programs to write now.
// Each part has the heading of its table. When a name changes here, change the page as well.
#include <pineforge/drawing.hpp>
#include <pineforge/math.hpp>
#include <pineforge/native_c_api.h>
#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/report_sink.h>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <optional>
#include <type_traits>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

template <class... Values>
void mention(const Values&...) {}

// Rebuilding hosts and reading C reports

static_assert(PF_NATIVE_API_VERSION == 2);
// The page: the fields from `owner` on lie 8 bytes lower. It stood at 96 in 1.16.0.
static_assert(offsetof(pf_native_request_v1, owner) == 88 && sizeof(pf_native_request_v1) == 208);
// The page: `entry_commission` is appended, and `open_count` stands at the end.
static_assert(offsetof(pf_trade_t, entry_commission) + sizeof(double) == sizeof(pf_trade_t));
static_assert(offsetof(pf_report_sink_summary_v1, open_count) == 64
              && sizeof(pf_report_sink_summary_v1) == 72);

void read_c_reports(pf_strategy_t strategy, const pf_report_t& report, const pf_trade_t& trade,
                    const pf_trade_stats_t& stats) {
    mention(PF_ABI_VERSION, PF_STREAM_ENGINE_LAYOUT_VERSION, report.input_tf_seconds);
    mention(trade.entry_commission, stats.num_trades, stats.avg_trade, stats.net_profit,
            stats.gross_loss, stats.commission_paid);
    pf_report_sink_summary_v1 summary{};
    summary.struct_size = sizeof(summary);
    summary.version = 1;
    mention(strategy_report_sink_summary_v1(strategy, &summary), summary.open_count,
            summary.best_trade, summary.worst_trade);
    pf_pending_order_v1_t order{};
    mention(strategy_pending_order_get(strategy, 0, &order, sizeof(order)));
    double qty = 0.0;
    int close_only = 0;
    int partition = 0;
    mention(strategy_pending_order_fill_qty(strategy, 0, 100.0, &qty, &close_only, &partition));
    mention(strategy_closed_trade_exit_id(strategy, 0), strategy_trail_best_price(strategy));
}

// Margin settings and callbacks

void set_margin(NativeRunSpec& spec, pf_native_run_spec_ext_v1& ext,
                source::PineStrategyConfig& script) {
    NativeMarginModel& margin = spec.margin.emplace();
    margin.initial_long = margin.initial_short = 1.0;
    margin.margin_call_multiple = 1.0e9;
    margin.margin_call_covers_cost = false;
    ext.present_mask |= PF_NATIVE_SPEC_EXT_MARGIN;
    ext.margin_initial_long = ext.margin_initial_short = 1.0;
    ext.margin_call_multiple = 1.0;
    script.margin_long = 0.0;
    mention(NativeRunSpecField::MarginCallMultiple, PF_NATIVE_SPEC_FIELD_MARGIN_CALL_MULTIPLE);
}

struct Host final : NativeStrategyHost {
    void on_native_margin_call(const no::MarginCallEvent& call) override {
        mention(call.equity, call.required);
    }
    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        return NativeStrategyHost::resolve_execution_terms(facts);
    }
    NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView& view) const override {
        return NativeStrategyHost::validate_execution_precommit(view);
    }

    // Orders and fills

    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        no::Request turn;
        turn.intent = no::ReverseTo{-1.0};
        const no::SubmitResult sent = submit(turn);
        if (sent.handle) {
            const NativeCurrentExecution now{*sent.handle};
            mention(inspect_current_execution(now), execute_current(now));
            const std::optional<NativeTrailState> trail = trail_state(*sent.handle);
            if (trail && trail->activated) mention(trail->current_level);
        }
        mention(no::RequestRejectReason::InvalidOwner, no::RequestRejectReason::OffGrid,
                PF_NATIVE_REJECT_INVALID_TRIGGER, PF_NATIVE_REJECT_OFF_GRID);
        const execution::Action sale = order_action::Transact{-1.0};
        execution::Fill fill{};
        fill.price = bar.close;
        mention(inspect_native_settlement(sale, fill), project_native_settlement_v1(sale, fill));
        mention(native_liquidation_price(), native_marked_equity(bar.close),
                native_working_requests());
        read_account();
    }

    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        no::Request opening;
        opening.intent = no::Transact{fill.filled_working};
        opening.trigger = no::Stop{fill.resolved_price};
        mention(submit(opening), fill.cursor.point.source_price_time_ms);
    }

    // One close sent with its entry, and one that names two open lots and is then sent anew.
    void send_closes(const no::RequestHandle& first, const no::RequestHandle& second) {
        no::WaitForApplied entry;
        entry.parent = first;
        entry.scope = no::NativeArmScope::Book;
        no::Request with_entry;
        with_entry.intent = no::Reduce{no::OwnerOpenedUnits{}};
        with_entry.trigger = no::Stop{95.0};
        with_entry.owner = entry;
        mention(submit(with_entry));

        no::BindOpenings lots;
        lots.openings = {first, second};
        lots.cycle = 1;
        no::Request later;
        later.intent = no::Reduce{no::ExplicitUnits{2.0}};
        later.trigger = no::Stop{95.0};
        later.owner = lots;
        const no::SubmitResult sent = submit(later);
        if (sent.handle) mention(replace(*sent.handle, later));
    }

    // Lots, money and settings of a host

    void read_account() {
        std::vector<PyramidEntry> lots(pyramid_entries_.begin(), pyramid_entries_.end());
        for (const PyramidEntry& lot : lots)
            mention(lot.sampled_max_runup_pct, lot.sampled_max_drawdown_pct);
        const Trade trade{};
        mention(trade.sampled_max_runup_pct, trade.sampled_max_drawdown_pct);
        mention(double(max_equity_), double(min_equity_), double(max_drawdown_),
                double(max_runup_), int(win_trades_count_), int(loss_trades_count_),
                int(eventrades_count_), equity_curve_.size());
        pf_equity_point_t point{};
        store_equity_point(point);
        if (last_equity_point()) replace_equity_point(0, point);
        mention(trail_best_price(), syminfo_.mintick);
    }

    void guard_native_mutation(const char*) override {}
};

void set_up_host(NativeRunSpec& spec, source::PineStrategyConfig& script) {
    spec.report_entry_fee_when_paid = true;
    spec.slippage_ticks = 1;
    script.slippage = 1;
    SymInfo symbol;
    symbol.country = "US";
    symbol.session_corrections.clear();
    symbol.session_holidays.clear();
    symbol.mintick = 0.25;
    NativeTimeframeSubscription series;
    series.authoritative_bars.clear();
    const auto hours = native_calendar::parse_session("0900-1700", "UTC");
    if (hours) mention(hours->day_mask(), hours->declared_days());
    mention(WindowCacheCapacity{WindowCacheCapacity::kKeepResident});
}

// The rules that the page names above its tables.
void choose_rules(NativeRunSpec& spec) {
    spec.order_rules.loss_days_count_open = true;
    spec.order_rules.priced_orders_on_close = true;
    spec.order_rules.market_trades_on_the_way = true;
    spec.order_rules.limit_distance_at_opening = true;
    spec.order_rules.limit_distance_behind_stop = true;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    NativeRiskLimits& risk = spec.risk.emplace();
    risk.max_consecutive_loss_days = 2;
    risk.action = NativeRiskAction::FlattenAndBlock;
    spec.calculation = NativeCalculationTrigger::EachStopWithFills;
    mention(NativeCalculationTrigger::EveryModeledPoint, NativeCalculationTrigger::EachPoint,
            NativeCalculationTrigger::EachFill);
}

// Other C++ names

// The friend of a file that named the old class.
class Friendly {
    friend class pineforge::NativeStrategyHost;
};

void read_records(const BacktestEngine& engine, DrawingArena<LineRec>& lines, Line line,
                  source::PineRiskState& risk) {
    static_assert(std::is_same_v<decltype(engine.stream_order_action_at(0)), StreamOrderAction>);
    static_assert(std::is_same_v<decltype(engine.output_event_at(0)),
                                 std::optional<BacktestEngine::OutputEvent>>);
    const std::optional<BacktestEngine::OutputEvent> event = engine.output_event_at(0);
    if (event) mention(event->value);
    const auto first = lines.at(line.id);
    const auto live = pf_require_live(lines, line);
    mention((*first).x1, live->x2, Friendly{});
    math::RandomStream draws;
    mention(draws.draw(0.0, 1.0, 42));
    risk.drawdown.amounts[0] = 10.0;
    risk.intraday_loss.amounts[1] = 5.0;
}

// Keeps a function or a host, with all that it calls, in the link of an optimized build.
template <class Kept>
void keep(Kept* kept) {
    Kept* volatile address = kept;
    (void)address;
}
}  // namespace

int main() {
    Host host;
    keep(&host);
    keep(&read_c_reports);
    keep(&set_margin);
    keep(&set_up_host);
    keep(&choose_rules);
    keep(&read_records);

    pf_native_callbacks_v1 callbacks{};
    callbacks.struct_size = sizeof(callbacks);
    callbacks.version = PF_NATIVE_API_VERSION;
    callbacks.on_margin_call = [](void* user, const pf_native_event_v1* notice) -> int {
        pf_native_margin_call_v1 call{};
        call.struct_size = sizeof(call);
        call.version = PF_NATIVE_API_VERSION;
        const int status = strategy_native_margin_call_v1(user, notice->ordinal, &call);
        mention(call.equity, call.required);
        return status;
    };
    return pf_native_validate_callbacks_v1(&callbacks, nullptr) == PF_NATIVE_OK ? 0 : 1;
}
