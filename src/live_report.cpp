#include "live_report.hpp"
#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include "report_scratch.hpp"
#include "report_trade_rows.hpp"
#include "report_value_invalid.hpp"
#include "save_engine.hpp"
#include <pineforge/metrics_stream.hpp>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace pineforge {
inline namespace engine_script_run_v23 {

struct LiveReportAccumulator::State {
    const BacktestEngine* owner = nullptr;
    const NativeExecutionConsumer* consumer = nullptr;
    std::uint64_t generation = 0, cursor = 0, interval;
    std::uint64_t first = 0; // the input of the first read; not 0 in a run that was loaded
    std::size_t closed = 0, hashes = 0, names = 0, reported_points = 0;
    double capital = 0.0;
    std::unique_ptr<metrics::TradeStatsAccumulator> all, longs, shorts;
    metrics::EquityMetricsFold equity_fold;
    // Raw engine points staged so far, including its held point. Presentation
    // is confined to a value copy of the fold and the ratio workspace.
    std::size_t points = 0;
    // Reuse the batch ratio workspace on each
    // read. The workspace carries the raw prefix and a presented held point:
    // a resident array, or (scratch) the engine's binary curve scratch file,
    // which keeps one fixed batch of points in the process.
    const report::LiveReportVisitor* visitor = nullptr;
    std::vector<pf_equity_point_t> ratio_curve;
    const bool scratch = false;
    std::unique_ptr<report_sink::ScratchCurveWriter> scratch_curve;
    // The stream's engine when the points this reader has taken leave its own
    // vector too. engine.equity_curve_[k] is then report point retired + k.
    BacktestEngine* const released = nullptr;
    std::size_t retired = 0;
    pf_equity_stats_t ratios{};
    bool have_ratios = false;
    std::uint64_t ratios_cursor = 0;
    report::LiveReportWork work;

    explicit State(std::uint64_t k) : interval(k) {}
    // Opens the scratch file here, so a directory that cannot back it (a
    // memory filesystem, no permission) is refused before any report read.
    State(std::uint64_t k, const std::string& directory, BacktestEngine* engine)
        : interval(k), scratch(true),
          scratch_curve(std::make_unique<report_sink::ScratchCurveWriter>(directory)),
          released(engine) {}

    report_sink::ScratchCurveWriter& writer() { return *scratch_curve; }
    void stage_append(const pf_equity_point_t& point, std::size_t limit) {
        if (scratch) writer().append(point);
        else if (points < limit) {
            if (points == ratio_curve.capacity() && points > limit / 2)
                ratio_curve.reserve(limit);
            ratio_curve.push_back(point);
        } else if (!ratio_curve.empty()) std::vector<pf_equity_point_t>().swap(ratio_curve);
        ++points;
    }
    void stage_last(const pf_equity_point_t& point) {
        if (scratch) writer().replace_last(point);
        else if (!ratio_curve.empty()) ratio_curve.back() = point;
    }
};

LiveReportAccumulator::LiveReportAccumulator(std::uint64_t ratio_interval)
    : state_(std::make_unique<State>(ratio_interval)) {
    if (!ratio_interval) throw std::invalid_argument("ratio-interval must be positive");
}
LiveReportAccumulator::LiveReportAccumulator(
        std::uint64_t ratio_interval, const std::string& scratch_directory,
        BacktestEngine* released)
    : state_(std::make_unique<State>(ratio_interval, scratch_directory, released)) {
    if (!ratio_interval) throw std::invalid_argument("ratio-interval must be positive");
}
LiveReportAccumulator::~LiveReportAccumulator() = default;
const report::LiveReportWork& LiveReportAccumulator::work() const noexcept { return state_->work; }
std::uint64_t LiveReportAccumulator::ratios_as_of_input() const noexcept {
    return state_->ratios_cursor;
}
pf_equity_stats_t& LiveReportAccumulator::committed_ratios(std::uint64_t input_index) noexcept {
    state_->ratios_cursor = input_index;
    return state_->ratios;
}
LiveReportPlace LiveReportAccumulator::place() const noexcept {
    const auto& ratios = state_->ratios;
    return {state_->cursor, state_->have_ratios, state_->ratios_cursor, ratios.sharpe_monthly,
            ratios.sortino_monthly, ratios.sharpe_bar, ratios.sortino_bar};
}
void LiveReportAccumulator::go_on_from(const LiveReportPlace& place) noexcept {
    state_->first = state_->cursor = place.cursor;
    state_->have_ratios = place.has_ratios;
    state_->ratios_cursor = place.ratios_cursor;
    auto& ratios = state_->ratios;
    ratios.sharpe_monthly = place.sharpe_monthly;
    ratios.sortino_monthly = place.sortino_monthly;
    ratios.sharpe_bar = place.sharpe_bar;
    ratios.sortino_bar = place.sortino_bar;
}
std::size_t LiveReportAccumulator::released_points() const noexcept { return state_->retired; }
void LiveReportAccumulator::visit_released(const std::function<void(const pf_equity_point_t&)>& visit) const {
    if (!state_->retired) return;
    const auto region = state_->writer().region();
    pf_equity_point_t points[256];
    for (std::size_t at = 0; at < state_->retired;) {
        const auto count = std::min(std::size(points), state_->retired - at);
        report_sink::read_scratch_points(region, static_cast<std::int64_t>(at), points,
                                         static_cast<std::int64_t>(count));
        for (std::size_t i = 0; i < count; ++i) visit(points[i]);
        at += count;
    }
}
report::LiveReportPatch LiveReportAccumulator::update(
        const BacktestEngine& engine, std::uint64_t input_index, bool final_input) {
    return NativeExecutionConsumer::fill_live_report_patch(engine, *this, input_index, final_input);
}

report::LiveReportPatch LiveReportAccumulator::visit_update(
        const BacktestEngine& engine, std::uint64_t input_index,
        const report::LiveReportVisitor& visitor, bool final_input) {
    if (state_->visitor || !visitor.trade || !visitor.security || !visitor.name || !visitor.point || !visitor.hash)
        throw std::invalid_argument("live patch needs one complete visitor");
    struct Reset {
        State& state;
        ~Reset() { state.visitor = nullptr; }
    } reset{*state_};
    state_->visitor = &visitor;
    return update(engine,input_index,final_input);
}

void keep_live_event_window(BacktestEngine& engine, NativeEventRetention retention) {
    // A configured native host has bound its consumer: nothing is created here.
    NativeExecutionConsumer::bound(engine).set_retention_override(retention);
}

report::LiveReportPatch NativeExecutionConsumer::fill_live_report_patch(
        const BacktestEngine& engine, LiveReportAccumulator& accumulator,
        std::uint64_t input_index, bool final_input) try {
    const BacktestEngine::ReportSinkCallScope call(engine, true);
    report::LiveReportPatch patch;
    ReportC gate{};
    if (refuse_report_in_dispatch(engine, &gate)) return patch;
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    auto& state = *accumulator.state_;
    if (state.released && state.released != &engine)
        throw std::logic_error("live report scratch is bound to another engine");
    // Use the report's gross open profit once, with the balance and fees
    // after every fill, even when the curve still shows the previous bar.
    // Measured at the closes only, the account is shown at its last point.
    const auto marked_equity = [&engine](double open, const pf_equity_point_t* last) {
        if (!engine.report_every_look()) return last ? report::number(last->equity) : 0.0;
        return report::number(engine.reported_equity(open, engine.report_entry_fee_when_paid()));
    };
    const auto fallback = [&] {
        if (state.retired) {
            // A whole-report read needs the whole curve: put the points this
            // reader took back in front of the ones the engine still holds.
            const auto prefix = state.writer().region();
            auto& stores = NativeExecutionConsumer::bound(engine).row_stores();
            auto& curve = state.released->equity_curve_.points_;
            const auto suffix = stores.equity.view(curve);
            internal::RowPrefix<pf_equity_point_t> cold;
            auto restored = cold.restore(state.retired + suffix.size(), stores.bytes,
                engine.report_scratch_directory(), engine.scratch_io_policy_for_run(),
                [&](std::size_t at, pf_equity_point_t* dst, std::size_t n) {
                    const auto m = at < state.retired ? std::min(n, state.retired - at) : 0;
                    if (m) report_sink::read_scratch_points(prefix, at, dst, m);
                    if (m < n) suffix.copy(at + m - state.retired, dst + m, n - m);
                });
            curve.swap(restored);
            stores.equity = std::move(cold);
            state.retired = 0;
        }
        ReportC full{};
        struct Release {
            ReportC& value;
            ~Release() { BacktestEngine::free_report(&value); }
        } release{full};
        ++state.work.fallback_report_reads;
        fill_snapshot_report(engine, &full);
        report::LiveReportPatch result;
        result.marked_equity = marked_equity(full.metrics.equity.open_pl,
            full.equity_curve_len ? &full.equity_curve[full.equity_curve_len - 1] : nullptr);
        std::memcpy(&result.scalars, &full, sizeof result.scalars);
        result.scalars.trades = nullptr; result.scalars.equity_curve = nullptr;
        result.scalars.security_diag = nullptr; result.scalars.broker_state_hash = nullptr;
        if (full.trace_len)
            throw std::runtime_error("cumulative report deltas require tracing to remain disabled");
        result.scalars.trace = nullptr; result.scalars.trace_names = nullptr;
        const report::PatchWriter writer{result,state.visitor};
        const auto suffix = [&](auto& to, const auto* rows, std::size_t n, std::size_t start,
                               std::uint64_t& counter) {
            to.offset = std::min(start, n);
            to.logical_length = n;
            for (auto i = to.offset; i < n; ++i) {
                using Row = typename std::decay_t<decltype(to.rows)>::value_type;
                static_assert(sizeof(Row) == sizeof rows[i], "report row wire layout");
                Row value{};
                std::memcpy(&value, &rows[i], sizeof rows[i]);
                if constexpr (std::is_same_v<Row,pf_trade_t>) writer.trade(i,value);
                else if constexpr (std::is_same_v<Row,pf_security_diag_t>) writer.security(i,value);
                else if (!writer.take(i,value)) to.rows.push_back(value);
                ++counter;
            }
        };
        suffix(result.trades, full.trades, static_cast<std::size_t>(full.trades_len),
               state.closed ? state.closed - 1 : 0, state.work.trade_rows_materialized);
        suffix(result.equity, full.equity_curve, static_cast<std::size_t>(full.equity_curve_len),
               state.reported_points ? state.reported_points - 1 : 0, state.work.equity_rows_materialized);
        suffix(result.security, full.security_diag, static_cast<std::size_t>(full.security_diag_len),
               0, state.work.security_rows_materialized);
        suffix(result.hashes, full.broker_state_hash, static_cast<std::size_t>(full.broker_state_hash_len),
               state.hashes ? state.hashes - 1 : 0, state.work.hash_rows_materialized);
        result.trace_names.offset = std::min(state.names ? state.names - 1 : 0,
                                             static_cast<std::size_t>(full.trace_names_len));
        result.trace_names.logical_length = static_cast<std::size_t>(full.trace_names_len);
        for (auto i = result.trace_names.offset; i < result.trace_names.logical_length; ++i) {
            writer.name(i,full.trace_names[i] ? full.trace_names[i] : "");
            ++state.work.trace_names_materialized;
        }
        result.closed_trades = state.closed;
        for (std::size_t i = state.closed; i < static_cast<std::size_t>(full.trades_len); ++i) {
            ++state.work.trade_rows_materialized;
            if (full.trades[i].open_at_end) break;
            ++result.closed_trades;
        }
        state.closed = result.closed_trades;
        state.reported_points = result.equity.logical_length;
        state.hashes = result.hashes.logical_length;
        state.names = result.trace_names.logical_length;
        // Captured/omitted reports retain their original complete semantics.
        // Interval deferral is confined to the ordinary live reader below.
        return result;
    };
    // Route the read before touching any ledger. Only current rows
    // outside a selected epoch can belong to this live reader.
    if ((consumer && (!consumer->rows_current_
                      || consumer->selected_epoch_.admitted_selected
                      || consumer->selected_epoch_.phase_observed))
        || (engine.last_run_status_ != 0
            && run_failure_value_of(engine).code == RunFailureCode::report_sink_failed))
        return fallback();
    if (engine.report_sink_state_.selected_equity_stream) {
        throw coded<std::logic_error>(RunFailureCode::report_shape_unsupported,
            {{"shape", "live_selected_sink"}},
            "native selected report: a live sink report is unavailable before capture");
    }
    // A snapshot does not extend the incremental folds. They can only
    // describe a stream read as deltas continuously from its first row.
    if (state.work.fallback_report_reads || !engine.stream_is_realtime()
        || engine.report_mode_ != ReportMode::FULL
        || engine.active_equity_report_mode_ != ReportMode::FULL
        || engine.report_sink_state_.enabled || engine.report_sink_state_.receipt.complete
        || engine.trades_.base() != 0 || !engine.report_presenter_supports_non_full()) {
        return fallback();
    }
    if (!engine.trace_buffer_.empty())
        throw std::runtime_error("cumulative report deltas require tracing to remain disabled");

    const auto generation = consumer ? consumer->selected_epoch_.generation_counter : 0;
    const std::size_t closed = engine.trades_.size();
    const std::size_t open = engine.range_end_trades_.size();
    // Report points: the ones this reader took out of the engine, then its own.
    auto& stores = NativeExecutionConsumer::bound(engine).row_stores();
    const auto recorded = stores.equity.view(engine.equity_curve_);
    const auto hashes = stores.hashes.view(engine.broker_state_hashes_);
    const std::size_t engine_points = state.retired + recorded.size();
    if (closed > static_cast<std::size_t>(std::numeric_limits<int>::max())
        || open > static_cast<std::size_t>(std::numeric_limits<int>::max()) - closed)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report trade count exceeds the report row limit");
    if (!state.owner) {
        if (input_index != state.first)
            throw std::logic_error("carried live report must begin at the warmup cursor");
        state.owner = &engine;
        state.consumer = consumer;
        state.generation = generation;
        state.capital = engine.initial_capital_;
        const auto how = engine.arithmetic();
        state.all = std::make_unique<metrics::TradeStatsAccumulator>(
            metrics::TradeFilter::ALL, state.capital, how);
        state.longs = std::make_unique<metrics::TradeStatsAccumulator>(
            metrics::TradeFilter::LONG, state.capital, how);
        state.shorts = std::make_unique<metrics::TradeStatsAccumulator>(
            metrics::TradeFilter::SHORT, state.capital, how);
    } else if (state.owner != &engine || state.consumer != consumer
               || state.generation != generation || input_index < state.cursor
               || closed < state.closed || engine_points < state.points
               || hashes.size() < state.hashes) {
        throw std::logic_error("carried live report stream or immutable prefix changed");
    }

    engine.fold_pending_hashes_into_witness();
    engine.fold_current_output_row_witness();
    const auto trade_start = state.closed ? state.closed - 1 : 0;
    patch.closed_trades = closed;
    patch.trades.offset = std::min(trade_start, closed + open);
    patch.trades.logical_length = closed + open;
    const auto staged = state.visitor && closed ? closed - 1 : trade_start, row_count = closed + open - staged;
    internal::ReportTradeRows staging(row_count,{engine.cache_policy_for_run().output_cache_bytes},
        engine.report_scratch_directory(),engine.scratch_io_policy_for_run());
    const auto append = [&](const Trade& row) {
        ++state.work.trade_rows_materialized;
        staging.append(internal::report_trade_row(row));
    };
    // For a visitor the closed rows before the last one are not staged: they go
    // over in small groups below.
    for (std::size_t i = staged; i < closed; ++i) append(engine.trades_.numeric_at(i));
    engine.range_end_trades_.visit_marks(append);
    std::unique_ptr<TradeC[],internal::ReportTradeRows::Deleter> rows(staging.finish());

    const auto extremes = engine.equity_extremes();
    const auto old_points = state.points;
    patch.equity.offset = old_points ? old_points - 1 : 0;
    patch.equity.logical_length = engine_points;
    auto point_index = patch.equity.offset;
    recorded.visit(point_index - state.retired, engine_points - point_index,
                   [&](const pf_equity_point_t& point) {
        ++state.work.equity_rows_materialized;
        const auto key = metrics::equity_month_key(point.time_ms, engine.chart_timezone_);
        if (point_index++ < old_points) {
            state.equity_fold.replace_last(point, key);
            // Restore the previous presented tail before it becomes prefix.
            state.stage_last(point);
            ++state.work.ratio_points_supplied;
        } else {
            state.equity_fold.fold(point, key, true, false);
            state.stage_append(point, stores.equity.capacity(stores.bytes));
            ++state.work.ratio_points_supplied;
        }
        ++state.work.equity_rows_folded;
        if (state.visitor && !patch.equity.rows.empty()) {
            // Keep one point here: the last is still to be presented. The point
            // before it is settled and goes to the visitor.
            auto& kept = patch.equity.rows.back();
            report::publish_point(kept);
            state.visitor->point(point_index - 2, kept);
            kept = point;
        } else patch.equity.rows.push_back(point);
    });

    ReportC presented{};
    presented.total_trades = static_cast<int>(closed + open);
    presented.trades = rows.get();
    presented.trades_len = static_cast<int>(row_count);
    presented.net_profit = engine.report_net_profit();
    presented.input_bars_processed = engine.diag_input_bars_processed_;
    presented.script_bars_processed = engine.diag_script_bars_processed_;
    presented.magnifier_sub_bars_total = engine.diag_magnifier_sub_bars_processed_;
    presented.magnifier_sample_ticks_total = engine.diag_magnifier_sample_ticks_processed_;
    presented.input_tf_seconds = internal::tf_to_clock_seconds(engine.input_tf_);
    presented.script_tf_seconds = engine.script_tf_seconds_;
    presented.script_tf_ratio = engine.diag_script_tf_ratio_;
    presented.needs_aggregation = engine.diag_needs_aggregation_ ? 1 : 0;
    presented.bar_magnifier_enabled = engine.bar_magnifier_enabled_ ? 1 : 0;
    // The live presentation sees the independent held point. Completed-batch
    // whole-array presenters are never called through this entry.
    pf_equity_point_t tail{};
    if (!patch.equity.rows.empty()) tail = patch.equity.rows.back();
    presented.equity_curve = patch.equity.rows.empty() ? nullptr : &tail;
    presented.equity_curve_len = patch.equity.rows.empty() ? 0 : 1;
    const auto equity_count = presented.equity_curve_len;
    const auto present = [&](ReportC& part) {
        const auto* trade_pointer = part.trades;
        const auto trade_count = part.trades_len;
        const auto* point_pointer = part.equity_curve;
        const auto point_count = part.equity_curve_len;
        engine.present_report(&part);
        if (part.trades != trade_pointer || part.trades_len != trade_count
            || part.equity_curve != point_pointer || part.equity_curve_len != point_count)
            throw coded<std::logic_error>(RunFailureCode::report_shape_unsupported,
                {{"shape", "live_report_tail"}},
                "live report presentation must preserve its suffix and held-point views");
    };
    const report::PatchWriter writer{patch,state.visitor};
    const auto hand_over = [&](std::size_t index, const TradeC& row) {
        pf_trade_t value{};
        static_assert(sizeof value == sizeof row, "trade wire layout");
        std::memcpy(&value, &row, sizeof value);
        report::publish_trade(value);
        writer.trade(index,value);
        ++state.work.trade_rows_materialized;
    };
    // Retain the prefix BEFORE the last closed row. Its report replacement
    // never needs a subtraction or a reassociated partial sum.
    const auto fold_trade = [&](auto& all, auto& longs, auto& shorts, const TradeC& row) {
        all.fold(row); ++state.work.trade_rows_folded;
        longs.fold(row); ++state.work.trade_rows_folded;
        shorts.fold(row); ++state.work.trade_rows_folded;
    };
    const auto seal_trade = [&](const TradeC& row) {
        fold_trade(*state.all, *state.longs, *state.shorts, row);
    };
    // The rows a visitor takes before the staged ones, in report order. Each
    // group is presented by itself, with the scalars of the whole report and no
    // equity point, so the number of trades does not decide how many are held.
    for (auto at = trade_start; at < staged;) {
        TradeC group[64];
        ReportC part = presented;
        part.trades = group;
        part.trades_len = 0;
        part.equity_curve = nullptr;
        part.equity_curve_len = 0;
        const auto from = at;
        for (; at < staged && at - from < std::size(group); ++at) {
            group[part.trades_len++] = internal::report_trade_row(engine.trades_.numeric_at(at));
            ++state.work.trade_rows_materialized;
        }
        present(part);
        for (auto i = from; i < at; ++i) {
            seal_trade(group[i - from]);
            hand_over(i, group[i - from]);
        }
    }
    present(presented);
    if (!patch.equity.rows.empty()) {
        patch.equity.rows.back() = tail;
        state.stage_last(tail);
        ++state.work.ratio_points_supplied;
    }
    for (std::size_t i = staged; i + 1 < closed; ++i) seal_trade(rows[i - staged]);
    auto all = *state.all, longs = *state.longs, shorts = *state.shorts;
    for (auto* block : {&all, &longs, &shorts})
        block->count_open_rows(engine.range_end_trades_.counted());
    const auto unsealed = closed ? closed - 1 : 0;
    for (std::size_t i = unsealed; i < closed + open; ++i)
        fold_trade(all, longs, shorts, rows[i - staged]);
    presented.metrics.all = all.finish();
    presented.metrics.longs = longs.finish();
    presented.metrics.shorts = shorts.finish();

    auto equity = state.equity_fold;
    if (equity_count) {
        equity.replace_last(tail, metrics::equity_month_key(tail.time_ms, engine.chart_timezone_));
        ++state.work.equity_rows_folded;
    }
    auto first = equity.first_pass(engine.report_every_look() ? &extremes : nullptr);
    if (equity_count) ++state.work.equity_rows_folded;
    first.bars_in_market = engine.bars_in_market_;
    const auto* fill = engine.first_fill();
    // The ratio-only pass has no use for the opening-price fallback after a fill.
    const metrics::EquityMetricInputs inputs{state.capital, fill ? metrics::fold_detail::nan : engine.first_bar_open_,
                                            engine.current_bar_.close, presented.net_profit};
    presented.metrics.equity = metrics::finalize_equity_metrics(
        first, inputs, nullptr, engine.closing_equity(), fill);
    engine.account_unmarked_entries(presented);
    patch.marked_equity = marked_equity(presented.metrics.equity.open_pl,
                                        equity_count ? &tail : nullptr);
    const bool boundary = input_index % state.interval == 0 || final_input;
    if (!state.have_ratios || (boundary && state.ratios_cursor != input_index)) {
        // Use precisely the batch routine, including both generated-return
        // passes and their validation/NaN rules. Its cost is accounted apart.
        if (input_index == 0) ++state.work.warmup_ratio_recomputations;
        else ++state.work.ratio_recomputations;
        if (state.points && state.ratio_curve.empty()) {
            // The same metric body and operation order as the array entry
            // point, reading the scratch curve through its one fixed window.
            const auto ratios = [&](const metrics::SpillCurve& curve) {
                return metrics::compute_equity_stats<metrics::SpillCurve>(
                    curve, curve.size(), state.capital, engine.chart_timezone_,
                    inputs.first_open, inputs.last_close, engine.bars_in_market_, presented.net_profit);
            };
            if (state.scratch) {
                state.ratios = ratios(metrics::SpillCurve(state.writer().region()));
            } else {
                // The engine still owns this prefix. Only the presented last
                // point differs; overlay it in the reader's transfer window.
                struct Presented {
                    metrics::ScratchCurveReader source;
                    pf_equity_point_t last;
                } view{recorded.reader(), tail};
                const metrics::ScratchCurveReader reader{&view, view.source.point_count,
                    [](const void* context, std::int64_t at, std::int64_t n, pf_equity_point_t* dst) {
                        const auto& v = *static_cast<const Presented*>(context);
                        v.source.read(v.source.context, at, n, dst);
                        if (at + n == v.source.point_count) dst[n - 1] = v.last;
                    }};
                state.ratios = ratios(metrics::SpillCurve(reader));
            }
        } else {
            // Only the four return ratios are read from this pass.
            const pf_equity_point_t* ratio_points =
                state.ratio_curve.empty() ? nullptr : state.ratio_curve.data();
            state.ratios = metrics::compute_equity_stats(
                ratio_points,
                static_cast<std::int64_t>(state.ratio_curve.size()), state.capital,
                engine.chart_timezone_, inputs.first_open, inputs.last_close,
                engine.bars_in_market_, presented.net_profit);
        }
        state.ratios_cursor = input_index;
        state.have_ratios = true;
    }
    auto& e = presented.metrics.equity;
    e.sharpe_monthly = state.ratios.sharpe_monthly;
    e.sortino_monthly = state.ratios.sortino_monthly;
    e.sharpe_bar = state.ratios.sharpe_bar;
    e.sortino_bar = state.ratios.sortino_bar;

    report::publish_scalars(presented);
    for (auto& point : patch.equity.rows) report::publish_point(point);
    if (!patch.equity.rows.empty() && writer.take(engine_points - 1, patch.equity.rows.back()))
        patch.equity.rows.clear();
    auto trade_index = staged;
    internal::ReportTradeRows::visit(rows.get(),row_count,[&](const TradeC& row) { hand_over(trade_index++,row); });
    patch.security.logical_length = engine.security_eval_states_.size();
    std::size_t security_index = 0;
    for (const auto& s : engine.security_eval_states_) {
        pf_security_diag_t diag{};
        diag.sec_id = s.sec_id; diag.feed_count = s.feed_count;
        diag.complete_count = s.eval_complete_count; diag.partial_count = s.eval_partial_count;
        writer.security(security_index++,diag);
        ++state.work.security_rows_materialized;
        presented.security_feeds_total += s.feed_count;
        presented.security_eval_complete_total += s.eval_complete_count;
        presented.security_eval_partial_total += s.eval_partial_count;
    }
    const auto hash_count = engine.optional_report_mode_ == report_sequence::ReportMode::SummaryOnly
        ? std::size_t{0} : hashes.size();
    patch.hashes.offset = state.hashes ? state.hashes - 1 : 0;
    patch.hashes.logical_length = hash_count;
    auto hash_index = patch.hashes.offset;
    hashes.visit(patch.hashes.offset, hash_count - patch.hashes.offset, [&](std::uint64_t value) {
        if (!writer.take(hash_index++, value)) patch.hashes.rows.push_back(value);
        ++state.work.hash_rows_materialized;
    });
    const auto name_count = engine.optional_report_mode_ == report_sequence::ReportMode::SummaryOnly
        ? std::size_t{0} : engine.trace_names_.size();
    patch.trace_names.offset = state.names ? state.names - 1 : 0;
    patch.trace_names.logical_length = name_count;
    for (std::size_t i = patch.trace_names.offset; i < name_count; ++i) {
        writer.name(i,engine.trace_names_.view(i));
        ++state.work.trace_names_materialized;
    }
    presented.trades = nullptr;
    presented.trades_len = static_cast<int>(patch.trades.logical_length);
    presented.equity_curve = nullptr;
    presented.equity_curve_len = static_cast<std::int64_t>(patch.equity.logical_length);
    presented.security_diag_len = static_cast<int>(patch.security.logical_length);
    presented.broker_state_hash_len = static_cast<std::int64_t>(patch.hashes.logical_length);
    presented.trace_names_len = static_cast<int>(patch.trace_names.logical_length);
    std::memcpy(&patch.scalars, &presented, sizeof patch.scalars);
    patch.interval_ratios = state.interval > 1;
    patch.ratios_as_of_input = state.ratios_cursor;
    patch.chart_timezone = engine.chart_timezone_;
    state.closed = closed;
    state.hashes = hash_count;
    state.names = name_count;
    state.reported_points = patch.equity.logical_length;
    state.cursor = input_index;
    if (state.released && recorded.size() > 1) {
        // Every point below the held one is in this patch and in the scratch
        // curve. Keep only the held point; the vector's own storage stays.
        // Nothing else walks the whole vector in a realtime stream: a
        // whole-report read comes through fallback() above, which puts the
        // points back first, and the range-end refold of the curve runs only
        // before the stream is realtime (this route requires realtime).
        // Points may leave only a realtime stream: erased before it, a later
        // range-end refold (pine_strategy_host.cpp, stream_phase_ != REALTIME)
        // would walk a curve that is no longer whole.
        // Readers of the whole engine curve, and why none sees it released:
        // fill_report (src/engine_report.cpp), through fill_snapshot_report
        // (src/native_execution_consumer.cpp), is reached on this stream
        // only through fallback() above (the runner's direct
        // strategy_stream_fill_report serves modules without the stamp,
        // which never release); the selected and observer captures
        // (capture_presentation, same file, from terminal_success) run only
        // with a window or observer registered, which the runner never
        // sets; the full refolds (same file) run from the range-end refold
        // (src/source/pine_strategy_host.cpp) only outside realtime, or
        // with a report sink, which this route refuses
        // (report_sink_state_.enabled, above), as does the sink restore
        // (same file). The envelope's count (include/pineforge/engine.hpp)
        // is read only by fill_report_envelope_v1 (src/engine_report.cpp),
        // which the runner never calls; other readers take the held point
        // only (last_equity_point, src/native_execution_consumer.cpp).
        if (!engine.stream_is_realtime())
            throw std::logic_error("live report released equity points before the stream is realtime");
        auto& curve = state.released->equity_curve_.points_;
        const auto taken = recorded.size() - 1;
        curve.erase(curve.begin(), curve.end() - 1);
        stores.equity.clear();
        state.retired += taken;
    }
    return patch;
} catch (const std::exception& error) {
    if (!engine.last_error().empty()
        && classify_run_failure(error).code == RunFailureCode::report_result_invalid)
        throw coded<std::runtime_error>(run_failure_value_of(engine), engine.last_error());
    throw;
}

}

namespace save {

PF_SAVED(LiveReportPlace, cursor, has_ratios, ratios_cursor, sharpe_monthly, sortino_monthly, sharpe_bar,
         sortino_bar);

void save_run(const BacktestEngine& run, FileWriter& file, const LiveReportAccumulator& reader) {
    save_run(run, file, [&reader](Writer& out) {
        out.count(reader.released_points());
        reader.visit_released([&out](const pf_equity_point_t& point) { save::write(out, point); });
    });
    file.part("reader", [&reader](Writer& out) { save::write(out, reader.place()); });
}

LiveReportPlace load_reader(FileReader& file) {
    LiveReportPlace place;
    file.part("reader", [&place](Reader& in) { save::read(in, place); });
    return place;
}

}
}
