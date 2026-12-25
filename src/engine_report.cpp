/*
 * engine_report.cpp — fill_report / free_report / trace recording
 */

#include "engine_internal.hpp"
#include "engine_settlement_stage.hpp"
#include <pineforge/cache_policy.hpp>
#include "native_execution_consumer.hpp"
#include "selected_report_view.hpp"
#include <pineforge/metrics_stream.hpp>
#include "report_scratch.hpp"
#include "report_trade_rows.hpp"
#include "recorded_rows.hpp"
#include "report_sink_writer.hpp"
#include "report_replay.hpp"
#include "strategy_history_policy.hpp"
#include <pineforge/metrics.hpp>
#include <pineforge/detail/scratch_sequence.hpp>
#include <pineforge/detail/id_pair_store.hpp>
#include "report_value_invalid.hpp"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace pineforge {
using namespace internal;

// The live reader pins the sink's four reserved doubles. Keep their type
// and offset. The last word records two independent facts: a live bar can
// have a pending lot while the preceding point still needs its close.
auto StrategyReport::curve_marks() const -> CurveMarks {
    (void)equity_curve_.size(); // the last of quiet bars that are over sets the closing equity
    const auto& slot = report_sink_state_.selected_released_extremes;
    const auto occupied = static_cast<unsigned>(slot[3]);
    return {slot[0], slot[1], slot[2], (occupied & 1u) != 0, (occupied & 2u) != 0};
}

void StrategyReport::set_curve_marks(const CurveMarks& marks) const {
    auto& slot = report_sink_state_.selected_released_extremes;
    slot[0] = marks.lot_equity;
    slot[1] = marks.lot_open;
    slot[2] = marks.closing_equity;
    slot[3] = (marks.pending ? 1u : 0u) | (marks.sampled_lot ? 2u : 0u);
}

const double* StrategyReport::closing_equity() const {
    return curve_marks().sampled_lot ? &report_sink_state_.selected_released_extremes[2] : nullptr;
}

pf_equity_point_t StrategyReport::sample_equity_point(int64_t script_bar_ts, ClosingValue close) {
    // The account at the close is still needed for annualization. Only
    // the return series samples the last lot, once per script bar.
    pf_equity_point_t last{};
    last.open_profit = close.open;
    auto marks = curve_marks();
    marks.closing_equity = close.equity;
    marks.sampled_lot = marks.pending;
    marks.pending = false;
    last.time_ms = script_bar_ts;
    last.equity = marks.closing_equity;
    if (marks.sampled_lot)
        last = {script_bar_ts, marks.lot_equity, marks.lot_open};
    set_curve_marks(marks);
    return last;
}

void StrategyReport::take_waiting_points() const noexcept {
    if (taken_.closes) return taken_.closes->make_points();
    // Those of a flat book are all alike, so one of them does for all.
    const std::size_t alike = equity_curve_.owes_ ? equity_curve_.count_owed() : 0;
    const std::size_t waiting = std::exchange(taken_.waiting, 0);
    const auto& rows = equity_curve_.points_;
    for (std::size_t left = waiting > alike ? waiting - alike : 0; left; --left)
        take_equity(rows[rows.size() - left].equity);
    if (waiting && alike) take_equity(equity_curve_.owes_->row_stores().flat.equity());
}

void StrategyReport::fold_closing_equity(double equity) {
    take_points();
    take_equity(equity);
}

void BacktestEngine::record_equity_point(int64_t script_bar_ts, ClosingValue close) {
    take_rows();
    if (!point_is_a_row()) return record_equity_point_by_mode(script_bar_ts, close);
    add_equity_row(script_bar_ts, close);
}

bool BacktestEngine::owes_closing_point(int64_t script_bar_ts, ClosingValue close) noexcept {
    if (!point_is_a_row() || !equity_curve_.owes_too({script_bar_ts, close.equity, close.open})) {
        equity_curve_.made();
        return false;
    }
    ++taken_.waiting;
    report_sink_state_.selected_released_extremes[2] = close.equity;
    metrics_streaming_.receipt_final = false;
    if (position_side_ != PositionSide::FLAT) ++bars_in_market_;
    return true;
}

// Of a flat book only the times of its points are kept. Any others go into the list, behind all
// that it lacks.
void BacktestEngine::add_equity_rows(const Bar* bars, std::size_t count, int64_t length,
                                     ClosingMark mark) noexcept {
    auto& closing_equity = report_sink_state_.selected_released_extremes[2];
    metrics_streaming_.receipt_final = false;
    taken_.waiting += count;
    if (!mark.held && length) {
        closing_equity = mark.at(bars->close).equity;
        if (equity_curve_.owes_->row_stores().flat.add(bars->timestamp, length, count, closing_equity))
            return;
    }
    equity_curve_.make_owed();
    order_action::count_work(&order_action::TradeWork::curve_rows, count);
    for (const Bar* const end = bars + count; bars != end; ++bars) {
        const auto close = mark.at(bars->close);
        equity_curve_.points_.push_back({bars->timestamp, close.equity, close.open});
    }
    closing_equity = equity_curve_.points_.back().equity;
}

// Every step from a close to the equity keeps the order of two closes, or turns it. So if
// neither the lowest nor the highest one moves an extreme, none between them does. With one
// close or two there is none between, so each is taken as it comes.
void StrategyReport::take_closes(const Bar* bars, std::size_t count,
                                 const ClosingMark& mark) const noexcept {
    taken_.closes = nullptr;
    taken_.waiting = 0;
    if (!mark.held) count = 1; // with a flat book each of them gives the same equity
    if (count > 2 && !std::isfinite(window_low_)) {
        double low = std::numeric_limits<double>::infinity(), high = -low;
        for (std::size_t i = 0; i < count; ++i) {
            low = std::min(low, bars[i].close);
            high = std::max(high, bars[i].close);
        }
        order_action::count_work(&order_action::TradeWork::running_values, 2);
        if (!moves_extremes(mark.at(low).equity) && !moves_extremes(mark.at(high).equity)) return;
    }
    for (std::size_t i = 0; i < count; ++i) take_equity(mark.at(bars[i].close).equity);
}

void BacktestEngine::record_closing_point_by_mode(int64_t script_bar_ts, ClosingValue close) {
    const bool waits = point_stays();
    if (!waits) fold_closing_equity(close.equity);
    record_equity_point_by_mode(script_bar_ts, close);
    if (waits) ++taken_.waiting;
}

metrics::MetricsStreamingStatusV1 BacktestEngine::set_metrics_streaming_v1(
        metrics::StreamingSharpeV1 mode, metrics::MetricsNeedMaskV1 needed) {
    using namespace metrics;
    if ((mode != StreamingSharpeV1::On && mode != StreamingSharpeV1::Off)
        || (needed & ~kMetricsNeedAllV1))
        return MetricsStreamingStatusV1::InvalidArgument;
    if (report_sink_setter_status() != 0) return MetricsStreamingStatusV1::Busy;
    auto& s = metrics_streaming_;
    s.configuration.streaming_sharpe = mode;
    s.configuration.metrics_needed = needed;
    // Changing preferences cannot renew another invocation's proof.
    s.pending_plain = s.prepared = false;
    s.pending_plan = {};
    s.pending_failed_plain_inputs = 0;
    if (!s.active) {
        s.receipt = {};
        s.receipt.streaming_sharpe = mode;
        s.receipt.metrics_needed = needed;
        s.receipt.route = MetricsRatioRouteV1::LegacyActualCurve;
        s.receipt.route_reason = MetricsRouteReasonV1::PlainNo;
    }
    return MetricsStreamingStatusV1::Ok;
}

metrics::MetricsStreamingStatusV1 BacktestEngine::metrics_extent_receipt_v1(
        metrics::MetricsExtentReceiptV1* out) const {
    using namespace metrics;
    if (!out || out->struct_size != sizeof(*out) || out->version != 1)
        return MetricsStreamingStatusV1::InvalidArgument;
    auto& s = metrics_streaming_;
    if (!s.receipt_final) trades_.check_not_released();
    if (s.no_curve && s.fold) {
        finish_metrics_streaming_v1({});
    } else if (s.active && !s.receipt_final) {
        // Obtain the existing presentation exactly once through its ordinary
        // report/capture gate. Recorded endpoints alone cannot witness a
        // custom presenter's final metric sequence.
        ReportC report{};
        try {
            fill_report(&report);
        } catch (...) {
            free_report(&report);
            throw;
        }
        free_report(&report);
    } else if (!s.active) {
        s.receipt.streaming_sharpe = s.configuration.streaming_sharpe;
        s.receipt.metrics_needed = s.configuration.metrics_needed;
        s.receipt.route = MetricsRatioRouteV1::LegacyActualCurve;
    }
    *out = s.receipt;
    return MetricsStreamingStatusV1::Ok;
}

metrics::MetricsStreamingStatusV1 BacktestEngine::prepare_metrics_streaming_v1(
        const metrics::MetricsStreamingConfigV1& config,
        const metrics::MetricsExtentPlanV1& plan) {
    using namespace metrics;
    if ((config.streaming_sharpe != StreamingSharpeV1::On
         && config.streaming_sharpe != StreamingSharpeV1::Off)
        || (config.metrics_needed & ~kMetricsNeedAllV1))
        return MetricsStreamingStatusV1::InvalidArgument;
    if (report_sink_setter_status() != 0) return MetricsStreamingStatusV1::Busy;
    auto& s = metrics_streaming_;
    const auto& admitted = s.pending_plan;
    const bool same_plan = plan.present == admitted.present
        && plan.extent.empty == admitted.extent.empty
        && plan.extent.count == admitted.extent.count
        && (plan.extent.empty
            || (plan.extent.first_time_ms == admitted.extent.first_time_ms
                && plan.extent.last_time_ms == admitted.extent.last_time_ms))
        && plan.attempt == admitted.attempt
        && plan.input_generation == admitted.input_generation
        && plan.admitted_view == admitted.admitted_view
        && plan.spec_identity == admitted.spec_identity;
    s.prepared_configuration = config;
    s.configuration.streaming_sharpe = config.streaming_sharpe;
    s.configuration.metrics_needed = config.metrics_needed;
    s.prepared = true;
    if (!same_plan) s.pending_plain = false;
    // Absence of a recovery certificate keeps the actual curve from bar 1;
    // it never introduces a run refusal or a guessed-prefix rf.
    if (!s.pending_plain || config.deterministic_replay != 1)
        s.prepared_configuration.curve_available = 1;
    return MetricsStreamingStatusV1::Ok;
}

void BacktestEngine::begin_metrics_streaming_v1(bool admitted_shape) {
    using namespace metrics;
    auto& s = metrics_streaming_;
    auto config = s.prepared ? s.prepared_configuration : s.configuration;
    const auto plan = s.pending_plan;
    const bool plain = s.pending_plain && admitted_shape;
    const auto failed = s.pending_failed_plain_inputs
        | (s.pending_plain && !admitted_shape ? 1ULL << 24 : 0);
    s.pending_plain = s.prepared = false; // proof is consumed by THIS begin
    s.pending_plan = {};
    s.pending_failed_plain_inputs = 0;
    s.fold.reset();
    s.active = true;
    s.plain = plain;
    s.no_curve = false;
    s.points = 0;
    s.receipt_final = false;
    s.result = {};
    s.receipt = {};
    s.receipt.extent_plan = plan;
    s.receipt.plain_subset = plain ? 1u : 0u;
    s.receipt.failed_plain_inputs = failed;
    s.receipt.streaming_sharpe = config.streaming_sharpe;
    s.receipt.metrics_needed = config.metrics_needed;
    s.receipt.route = MetricsRatioRouteV1::LegacyActualCurve;
    s.receipt.route_reason = MetricsRouteReasonV1::PlainNo;
    s.run_configuration = config;
    if (!plain) return;
    const auto needs_curve = kMetricsNeedReturnsV1 | kMetricsNeedCurveV1;
    const bool bound = plan.present == 1 && plan.attempt == config.attempt
        && plan.input_generation == config.input_generation
        && plan.admitted_view == config.admitted_view
        && plan.spec_identity == config.spec_identity
        && ((plan.extent.empty == 1 && plan.extent.count == 0)
            || (plan.extent.empty == 0 && plan.extent.count > 0));
    const bool off_needs_sharpe = config.streaming_sharpe == StreamingSharpeV1::Off
        && (config.metrics_needed & kMetricsNeedSharpeBarV1);
    const bool month_domain = plan.extent.empty
        || (monthly_replay_time_supported_v1(plan.extent.first_time_ms)
            && monthly_replay_time_supported_v1(plan.extent.last_time_ms));
    // A sink/observer or a legacy SUMMARY_ONLY provider keeps its own
    // existing capture contract. No speculative E bytes or private curve
    // are smuggled into a prepared no-curve attempt.
    s.no_curve = config.curve_available == 0 && config.deterministic_replay == 1 && bound
        && month_domain
        && !(config.metrics_needed & needs_curve) && !off_needs_sharpe
        && !report_sink_state_.enabled
        && !NativeExecutionConsumer::observer_registered(*this)
        && std::fegetround() == FE_TONEAREST
        && pending_equity_report_mode_ == ReportMode::FULL;
    if (!s.no_curve) {
        if (!month_domain) s.receipt.route_reason = MetricsRouteReasonV1::NumericGuard;
        // The exact ordered replay is only needed for the no-curve route.
        // Existing curve routes keep their established provider and do not
        // allocate a second scratch history.
        config.curve_available = 1;
        s.run_configuration = config;
        return;
    }
    s.run_configuration = config;
    try {
        if (make_streaming_equity_ratios_v1(config, plan, {}, s.fold)
                == MetricsStreamingStatusV1::Ok
            && enable_streaming_monthly_replay_v1(*s.fold) == MetricsStreamingStatusV1::Ok)
            return;
    } catch (const std::bad_alloc&) {
        // An allocation used ONLY by this optimization cannot replace an
        // otherwise readable run with a new resource failure.
    } catch (const detail::ReportScratchIoError&) {
        // An unjailed report scratch create failure can use the established
        // resident curve route. An attached arena failure is a typed run
        // failure: falling back to RAM would hide the jailed resource limit.
        if (detail::ScratchArena::attached()) throw;
        s.receipt.route_reason = MetricsRouteReasonV1::ScratchUnavailable;
    }
    s.fold.reset();
    s.no_curve = false;
    s.run_configuration.curve_available = 1;
    if (s.receipt.route_reason == MetricsRouteReasonV1::PlainNo
        || s.receipt.route_reason == MetricsRouteReasonV1::NoRecoveryProof)
        s.receipt.route_reason = MetricsRouteReasonV1::ScratchUnavailable;
}

void BacktestEngine::sync_metrics_streaming_held_v1() const {
    auto& s = metrics_streaming_;
    if (s.fold && s.points > 0) {
        if (const auto* held = last_equity_point())
            s.fold->amend_held(s.points - 1, *held,
                report_equity_month_key(held->time_ms));
    }
}

void BacktestEngine::finish_metrics_streaming_v1(
        metrics::MetricsRatioCurveV1 curve, pf_equity_stats_t* equity) const {
    using namespace metrics;
    auto& s = metrics_streaming_;
    const auto boundary = s.receipt.stop_boundary;
    const auto failed = s.receipt.failed_plain_inputs;
    const bool execution_failed = last_run_status_ != 0 || !last_error_.empty();
    if (s.fold && s.plain && (s.no_curve || (!execution_failed && curve.count == s.points))) {
        sync_metrics_streaming_held_v1();
        if (curve.read && curve.count > 0) {
            const auto tail = curve.read(curve.context, curve.count - 1);
            s.fold->amend_held(s.points - 1, tail,
                report_equity_month_key(tail.time_ms));
        }
        const auto status = s.fold->finish(s.result, curve);
        if (status == MetricsStreamingStatusV1::Ok) {
            s.receipt = s.result.receipt;
            s.receipt.plain_subset = 1;
            s.receipt.failed_plain_inputs = failed;
            s.receipt.stop_boundary = boundary;
            MetricsMonthlyResultV1 monthly;
            const bool monthly_complete = streaming_monthly_result_v1(*s.fold, monthly)
                == MetricsStreamingStatusV1::Ok && monthly.complete;
            // Monthly replay replaces the curve only when complete.
            // Interrupted attempts still need whole-report recovery because
            // their presentation/completion is unproved.
            if (s.no_curve && (execution_failed
                || (s.receipt.route == MetricsRatioRouteV1::Streaming && !monthly_complete))) {
                s.receipt.route = MetricsRatioRouteV1::LegacyRerun;
                s.receipt.route_reason = execution_failed
                    ? MetricsRouteReasonV1::ExistingFailure : MetricsRouteReasonV1::CurveNeeded;
                s.receipt.replay_attempts = 1; // host must resolve before publication
                s.receipt.authoritative_attempt = 0;
            }
            s.receipt_final = true;
            if (equity && s.receipt.route == MetricsRatioRouteV1::Streaming
                && !s.result.failure_code) {
                if (s.receipt.metrics_needed & kMetricsNeedSharpeBarV1)
                    equity->sharpe_bar = s.result.sharpe_bar;
                if (s.receipt.metrics_needed & kMetricsNeedSortinoBarV1)
                    equity->sortino_bar = s.result.sortino_bar;
            }
            return;
        }
    }
    // No trusted stream identity: observe the final authoritative curve
    // without changing ANY legacy computation or failure stage.
    auto& receipt = s.receipt;
    receipt.route = MetricsRatioRouteV1::LegacyActualCurve;
    if (execution_failed) receipt.route_reason = MetricsRouteReasonV1::ExistingFailure;
    if (receipt.route_reason == MetricsRouteReasonV1::None)
        receipt.route_reason = MetricsRouteReasonV1::PlainNo;
    receipt.actual_extent = {};
    receipt.actual_last_equity = 0.0;
    receipt.actual_last_equity_valid = 0;
    receipt.eligible_returns = 0;
    if (curve.count > 0 && curve.read) {
        receipt.actual_extent.empty = 0;
        receipt.actual_extent.count = curve.count;
        auto point = curve.read(curve.context, 0);
        receipt.actual_extent.first_time_ms = point.time_ms;
        for (std::int64_t i = 1; i < curve.count; ++i) {
            if (point.equity > 0.0) ++receipt.eligible_returns;
            point = curve.read(curve.context, i);
        }
        receipt.actual_extent.last_time_ms = point.time_ms;
        receipt.actual_last_equity = point.equity;
        receipt.actual_last_equity_valid = 1;
    }
    const auto& config = s.run_configuration;
    receipt.actual_attempt = config.attempt;
    receipt.actual_input_generation = config.input_generation;
    receipt.actual_admitted_view = config.admitted_view;
    receipt.actual_spec_identity = config.spec_identity;
    receipt.authoritative_attempt = config.attempt;
    receipt.mismatch_fields = fold_detail::extent_mismatch_v1(
        receipt.extent_plan, config, receipt.actual_extent);
    receipt.witness = !receipt.extent_plan.present ? MetricsExtentWitnessV1::NotEvaluated
        : receipt.mismatch_fields ? MetricsExtentWitnessV1::Mismatch : MetricsExtentWitnessV1::Match;
    s.receipt_final = true;
}

namespace {
using detail::TextExtent;

// The file owns NUL terminators too. Index reads share one mapping up to
// the next mutation; no per-borrow allocation or mapping directory.
class RecordedText {
    detail::ScratchFile file_;
    std::size_t end_ = 0;
    mutable std::size_t block_ = 0; // the 64 KiB that the last read text starts in
    mutable void* mapped_ = nullptr;
    void unmap() noexcept { if (mapped_) ::munmap(std::exchange(mapped_,nullptr),end_); }
public:
    RecordedText(const std::string& directory, ScratchIoPolicy io) {
        file_.set_directory(directory);
        file_.set_scratch_io_policy(io);
        file_.bound_cache();
    }
    ~RecordedText() { unmap(); }
    TextExtent append(std::string_view value) {
        if (value.size() >= std::numeric_limits<std::size_t>::max() - end_)
            throw std::length_error("recorded text extent exhausted");
        unmap();
        file_.open("pineforge-output-text");
        const auto start = end_;
        if (!value.empty()) file_.write_positional(start,value.data(),value.size());
        file_.write_positional(start+value.size(),"",1);
        end_ += value.size()+1;
        return {start,value.size()};
    }
    void rewind(std::size_t end) noexcept { unmap(); end_ = end; }
    std::string_view view(TextExtent range) const {
        if (!mapped_) mapped_ = file_.map_report_rows(end_);
        // A read maps the pages around its own too. Give all of them back before the next block.
        if (const auto block = range.offset >> 16; std::exchange(block_,block) != block) detail::give_back_pages(mapped_,end_);
        return {static_cast<const char*>(mapped_)+range.offset,range.length};
    }
};
}

struct detail::StreamActions::State {
    std::size_t bytes;
    std::string directory;
    ScratchIoPolicy policy;
    // Each row points into the text file. The caller owns the strings copied on read.
    OutputColumn<ActionRow> rows;
    RecordedText text;
    State(std::size_t budget,const std::string& dir,ScratchIoPolicy io)
        : bytes(budget),directory(dir),policy(io),text(dir,io) {
        rows.reset(bytes,dir,io);
    }
};

void detail::StreamActions::prepare(std::size_t extra,std::size_t bytes,
                                    const std::string& dir,const ScratchIoPolicy& io) {
    if (extra > std::numeric_limits<std::size_t>::max() - count_)
        throw std::length_error("execution effect capacity exhausted");
    if (extra && !state_) state_ = std::make_shared<State>(bytes,dir,io);
}

auto detail::StreamActions::edit() -> State& {
    if (!state_) prepare(1,CacheDefaults::default_order_bytes,{},{});
    if (!state_.unique()) {
        auto copy = std::make_shared<State>(state_->bytes,state_->directory,state_->policy);
        for (std::size_t i = 0; i < count_; ++i) {
            auto row = state_->rows[i];
            row.id = copy->text.append(state_->text.view(row.id));
            row.comment = copy->text.append(state_->text.view(row.comment));
            copy->rows.push_back(row);
        }
        state_ = std::move(copy);
    }
    return *state_;
}

void detail::StreamActions::reserve(std::size_t count) {
    edit().rows.reserve(count);
}

void detail::StreamActions::push_back(const StreamOrderAction& row) {
    auto& s = edit();
    s.rows.push_back({row.sequence,row.timestamp_ms,row.bar_index,row.is_entry,row.is_long,
        row.quantity,row.price,s.text.append(row.order_id),s.text.append(row.comment),
        row.entry_incarnation,row.closed_trade_index});
    ++count_;
}
std::optional<std::size_t> detail::StreamActions::exit_trade(std::size_t i) const {
    const auto row = state_->rows[i];
    if (row.entry) return std::nullopt;
    return row.trade;
}
void detail::StreamActions::comment(std::size_t i,const std::string& value) {
    auto& s = edit();
    auto row = s.rows[i];
    row.comment = s.text.append(value);
    s.rows.set(i,row);
}
std::size_t detail::StreamActions::resident_bytes() const noexcept {
    return state_ ? state_->rows.resident_bytes() : 0;
}
pf_stream_order_action_t detail::StreamActions::view(std::size_t i) const {
    if (i >= count_) throw std::out_of_range("stream action index");
    const auto row = state_->rows[i];
    return {row.sequence,row.timestamp,row.bar,row.entry,row.long_side,row.quantity,row.price,
            state_->text.view(row.id).data(),state_->text.view(row.comment).data(),row.incarnation};
}
StreamOrderAction detail::StreamActions::operator[](std::size_t i) const {
    if (i >= count_) throw std::out_of_range("stream action index");
    const auto row = state_->rows[i];
    return {row.sequence,row.timestamp,row.bar,row.entry,row.long_side,row.quantity,row.price,
            std::string(state_->text.view(row.id)),std::string(state_->text.view(row.comment)),
            row.incarnation,row.trade};
}
StreamOrderAction detail::StreamActions::at(std::size_t i) const {
    return (*this)[i];
}

struct detail::TraceNames::State {
    IdPairStore<std::uint64_t> index;
    OutputColumn<TextExtent> offsets;
    RecordedText text;
    State(std::size_t bytes,const std::string& dir,ScratchIoPolicy io)
        : index(CacheCapacity{bytes}), text(dir,io) {
        index.set_directory(dir);
        offsets.reset(bytes,dir,io);
    }
    void add(std::string_view name) {
        const auto id = offsets.size();
        offsets.push_back(text.append(name));
        index.insert_or_assign(name,id);
    }
};

std::string_view detail::TraceNames::view(std::size_t index) const {
    if (index >= count_) throw std::out_of_range("trace name index");
    return state_->text.view(state_->offsets[index]);
}

std::size_t detail::TraceNames::resident_bytes() const noexcept {
    return state_ ? state_->offsets.resident_bytes() : 0;
}

std::int32_t detail::TraceNames::intern(const std::string& name,std::size_t bytes,
                                       const std::string& dir,const ScratchIoPolicy& io) {
    if (state_) {
        if (auto id = state_->index.lookup(name)) return static_cast<int32_t>(*id);
    }
    if (!state_ || !state_.unique()) {
        auto copy = std::make_shared<State>(bytes,dir,io);
        for (std::size_t i = 0; i < count_; ++i) copy->add(view(i));
        state_ = std::move(copy);
    }
    state_->add(name);
    return static_cast<int32_t>(count_++);
}

int32_t BacktestEngine::intern_trace_name(const std::string& name) {
    auto it = trace_name_index_.find(name);
    if (it != trace_name_index_.end()) return it->second;
    const auto budget = cache_policy_for_run().name_cache_bytes;
    const auto id = trace_names_.intern(name,budget,report_scratch_directory(),scratch_io_policy_for_run());
    using Consumer = NativeExecutionConsumer;
    if (name.size() <= Consumer::traced_name_chars && trace_name_index_.size() < Consumer::traced_names(budget))
        trace_name_index_.emplace(name,id);
    return id;
}


void BacktestEngine::trace(const std::string& name, double value) {
    if (!trace_enabled_) return;
    TraceEntryC e;
    e.timestamp = current_bar_.timestamp;
    e.bar_index = bar_index_;
    e.name_id = 0;
    e.value = value;
    // A sink carries the name text in each X record, so the resident interned
    // name table is not consulted (R16: streaming is O(1) in distinct names).
    if (stream_report_sink_trace(name, e)) {
        fold_trace_leaf(sequence_witness_.traces, e.timestamp, e.bar_index, name, value);
        return;
    }
    if (optional_report_mode_ == report_sequence::ReportMode::SummaryOnly) {
        fold_trace_leaf(sequence_witness_.traces, e.timestamp, e.bar_index, name, value);
        return;
    }
    e.name_id = intern_trace_name(name);
    if (trace_buffer_.empty())
        trace_buffer_.reset(cache_policy_for_run().output_cache_bytes,
                            report_scratch_directory(), scratch_io_policy_for_run());
    trace_buffer_.push_back(e);
}


// The report of the latest run or stream_begin call this engine was given, or
// the empty report. The engine keeps the rows of the last run it BEGAN, and a
// call that never began (a begin outside Ready, a refused bar array or run
// option, a calendar or timezone refusal) leaves them in place on purpose, so
// the rows alone cannot say which call they answer. Every batch reader shares
// this one gate: strategy_native_run_v1, the native module wrappers and the
// generated run_backtest / run_backtest_full, which call run() and then this.
// Begun runs publish completed or partial rows unless report_sink_failed is latched,
// even at finish after run success: every later read gives empty ReportC (all arrays NULL,
// all counts zero), avoiding retries outside run()'s catch; status, code, arguments and
// message stay in the run-failure latch. Refused calls overwrite unowned storage without freeing.
// Recursive capture/observer reads are refused first; their terminal helper
// consumes the reentry latch. strategy_stream_fill_report uses this same
// gate via fill_snapshot_report but asks for rows_current_ instead of
// batch_current_, preserving a live stream's rows after a refused batch.
void BacktestEngine::fill_report(ReportC* out) const try {
    const detail::ScratchRun::Scope scratch(NativeExecutionConsumer::bound(*this).scratch_run());
    const ReportSinkCallScope sink_call(*this);
    if (NativeExecutionConsumer::refuse_report_in_dispatch(*this, out)) return;
    trades_.check_not_released();
    if (!NativeExecutionConsumer::rows_are_current(*this)
        || (last_run_status_ != 0
            && run_failure_value_of(*this).code == RunFailureCode::report_sink_failed)) {
        *out = ReportC{};
        return;
    }
    if (metrics_streaming_.no_curve) {
        finish_metrics_streaming_v1({});
        if (metrics_streaming_.receipt.route == metrics::MetricsRatioRouteV1::LegacyRerun) {
            // A prepared adapter owns this speculative attempt and must
            // resolve its receipt with the authoritative whole-run replay.
            // No partial ratio/report or sink publication escapes first.
            *out = ReportC{};
            return;
        }
    }
    const auto publish = [&] {
        finish_report_sink(out);
        if (report_replay_state()) finish_report_replay(out);
        report::publish_scalars(*out);
        ReportTradeRows::visit(out->trades, out->trades_len, report::publish_trade<TradeC>);
        for (int64_t i = 0; i < out->equity_curve_len; ++i)
            report::publish_point(out->equity_curve[i]);
        ReportRows<TraceEntryC>::visit(out->trace, out->trace_len, [](TraceEntryC& row) {
            row.value = report::number(row.value);
        });
    };
    // Sealed selected/observed generations use their capture (or the empty
    // report). A live selected sink cannot supply the ordinary full prefix.
    if (NativeExecutionConsumer::fill_selected_report(*this, out)) {
        publish();
        return;
    }
    if (report_sink_state_.selected_equity_stream) {
        // Refuse before allocating rows or staging a presented execution point.
        // A host may catch this read refusal and continue the same generation.
        *out = ReportC{};
        throw coded<std::logic_error>(RunFailureCode::report_shape_unsupported,
            {{"shape", "live_selected_sink"}},
            "native selected report: a live sink report is unavailable before capture");
    }
    // Finalize the optional sequences the run accumulated. Both calls are
    // idempotent: the summary witness counts each row/hash once, and the sink
    // path has already streamed and retired them.
    fold_pending_hashes_into_witness();
    fold_current_output_row_witness();
    fill_account_trades(out);

    out->input_bars_processed = diag_input_bars_processed_;
    out->script_bars_processed = diag_script_bars_processed_;
    out->magnifier_sub_bars_total = diag_magnifier_sub_bars_processed_;
    out->magnifier_sample_ticks_total = diag_magnifier_sample_ticks_processed_;
    out->input_tf_seconds = internal::tf_to_clock_seconds(input_tf_);
    out->script_tf_seconds = script_tf_seconds_;
    out->script_tf_ratio = diag_script_tf_ratio_;
    out->needs_aggregation = diag_needs_aggregation_ ? 1 : 0;
    out->bar_magnifier_enabled = bar_magnifier_enabled_ ? 1 : 0;

    fill_metrics_section(out);  // reads out->trades — keep after fill_trades_section
    account_unmarked_entries(*out);

    fill_security_diag_section(out);
    if (report_mode_ == ReportMode::FULL) {
        fill_trace_section(out);

        // ABI v4 task 6: per-script-bar broker-state hash, empty unless
        // recording was enabled via set_broker_state_hash_recording. Owns the
        // allocation; freed by free_report. SummaryOnly keeps the fixed ordered
        // witness and publishes no owning array (R14).
        if (optional_report_mode_ == report_sequence::ReportMode::SummaryOnly) {
            out->broker_state_hash_len = 0;
            out->broker_state_hash = nullptr;
        } else {
            fill_recorded_hashes(out);
        }
    } else {
        // SUMMARY_ONLY captures no optional history. STREAMED already emitted
        // trace entries as they were recorded and writes the hash sequence to
        // the sink at finish; neither keeps a resident report array here.
        out->trace = nullptr;
        out->trace_len = 0;
        out->trace_names = nullptr;
        out->trace_names_len = 0;
        out->broker_state_hash = nullptr;
        out->broker_state_hash_len = 0;
    }
    publish();
} catch (const std::exception& error) {
    // A C wrapper can ask for partial rows after execution already failed.
    // A later invalid metric must not replace that latched typed failure.
    if (!last_error().empty()
        && classify_run_failure(error).code == RunFailureCode::report_result_invalid) {
        throw coded<std::runtime_error>(run_failure_value_of(*this), last_error());
    }
    throw;
}

// Copy ``trades_`` — followed by ``range_end_trades_``, the report-only rows
// of a position still open after the final bar
// (NativeExecutionConsumer::append_open_position_report_rows) — into a
// freshly owned TradeC array on ``out``. Marks count towards the row
// extent; what they add to report net is report_net_profit's matter.
// A FULL sink allocates only the range-end view. The SUMMARY_ONLY and STREAMED
// routes allocate no TradeC array at all: they keep the logical total and fold
// the same rows one at a time. free_report owns the FULL arrays.
void BacktestEngine::fill_trades_section(ReportC* out) const {
    const std::size_t closed = trades_.size();
    const std::size_t open = range_end_trades_.size();
    if (closed > static_cast<std::size_t>(std::numeric_limits<int>::max())
        || open > static_cast<std::size_t>(std::numeric_limits<int>::max()) - closed)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report trade count exceeds the report row limit");
    const bool sink_generation = report_sink_state_.enabled || report_sink_state_.receipt.complete;
    if (!sink_generation && trades_.base() != 0)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "array report requires the sealed trade rows in the report sink");
    out->total_trades = 0;
    out->trades_len = 0;
    out->net_profit = 0.0;
    out->trades = nullptr;
    const auto count = report_mode_ == ReportMode::FULL ? (sink_generation ? open : closed + open) : 0;
    ReportTradeRows rows(count, trade_cache_policy_for_run().report_trade_pages,
                         report_scratch_directory(), scratch_io_policy_for_run());
    const auto append = [&](const Trade& row) {
        if (count) {
            rows.append(report_trade_row(row));
            ++out->trades_len;
        }
        ++out->total_trades;
    };
    try {
        if (sink_generation) {
            out->total_trades = static_cast<int>(closed);
        } else {
            for (std::size_t i = 0; i < closed; ++i) {
                const Trade trade = trades_.shown_at(i);
                append(trade);
                if (report_sink_state_.trade_totals_fd >= 0 && count)
                    write_trade_total(i, trade, trade.pnl);
            }
        }
        out->net_profit = report_net_profit();
        range_end_trades_.visit_marks(append);
    } catch (...) {
        out->trades_len = 0;
        throw;
    }
    out->trades = rows.finish();
}

void BacktestEngine::fill_account_trades(ReportC* out) const {
    fill_trades_section(out);
}

// An engine without a bound consumer has no run, so nothing asks for either.
bool BacktestEngine::report_every_look() const {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        execution_consumer_slot_.ptr.get());
    return consumer && consumer->report_every_look();
}

bool BacktestEngine::report_entry_fee_when_paid() const {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        execution_consumer_slot_.ptr.get());
    return consumer && consumer->report_entry_fee_when_paid();
}

internal::ProfitSums StrategyTrades::counted_profit_sums(const ReportC* presented) const {
    auto sums = closed_profit_rewritten() ? report_closed_profit_sums() : closed_profit_sums();
    if (!range_end_trades_.counted()) return sums;
    if (!presented || !presented->trades) {
        range_end_trades_.visit_marks([&](const Trade& row) { sums.add(row.pnl); });
        return sums;
    }
    // They end the list. A presenter may have edited them or hidden some.
    const auto shown = static_cast<std::size_t>(presented->trades_len);
    const auto count = std::min(range_end_trades_.size(), shown);
    ReportTradeRows::visit(presented->trades + (shown - count), count,
        ReportTradeRows::window(presented->trades), [&](const TradeC& row) {
            if (row.open_at_end) sums.add(row.pnl);
        });
    return sums;
}

double BacktestEngine::report_paid_entry_fees() const {
    // A row that counts has its entry fee in its profit. The others freeze
    // the remaining fee shares. A live read or a report without terminal
    // rows has the same fees in the current book.
    if (!range_end_trades_.empty())
        return range_end_trades_.counted() ? 0.0 : range_end_trades_.entry_fees_;
    return report_entry_fee_when_paid() ? paid_entry_fees() : 0.0;
}

double BacktestEngine::report_net_profit(const ReportC* presented) const {
    if (!range_end_trades_.empty() && range_end_trades_.counted())
        return counted_profit_sums(presented).net();
    return report_closed_net_profit();
}

internal::ProfitSums StrategyTrades::report_closed_profit_sums() const {
    // A script can ask for these on every bar, so the list adds them up with each close.
    const auto& fold = trades_.percent_fold();
    return {fold.gains, fold.losses, fold.pnl_sum, arithmetic()};
}

void BacktestEngine::compute_report_sink_trade_metrics(
        ReportC* out, const TradeC* open_rows, int count) const {
    // Keep each filter's original left-fold order: closed rows, then the
    // presented range-end rows. Interleaving independent filters changes none
    // of their additions. No TradeC history or separately summed tail exists.
    if (trades_.base() != 0) {
        const auto* consumer = static_cast<const NativeExecutionConsumer*>(
            execution_consumer_slot_.ptr.get());
        if (!consumer)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "report trade metrics are missing their sealed prefix");
        consumer->finish_streamed_trade_metrics(*this, out, open_rows, count);
        return;
    }
    const auto how = arithmetic();
    metrics::TradeStatsAccumulator all(metrics::TradeFilter::ALL, initial_capital_, how);
    metrics::TradeStatsAccumulator longs(metrics::TradeFilter::LONG, initial_capital_, how);
    metrics::TradeStatsAccumulator shorts(metrics::TradeFilter::SHORT, initial_capital_, how);
    for (auto* block : {&all, &longs, &shorts}) block->count_open_rows(range_end_trades_.counted());
    const auto fold = [&](const TradeC& row) {
        all.fold(row);
        longs.fold(row);
        shorts.fold(row);
    };
    for (std::size_t index = trades_.base(); index < trades_.size(); ++index)
        fold(report_trade_row(trades_.shown_at(index)));
    if (open_rows != nullptr || report_mode_ == ReportMode::FULL) {
        // FULL still folds the caller's presented rows (a selected capture
        // may deliberately publish none of them).
        ReportTradeRows::visit(open_rows, count, fold);
    } else {
        // O1 R12/R13: no resident open-row array in summary/streamed capture;
        // rebuild each terminal row from its lot in the same order and fold it
        // once.
        if (count != 0)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "report trade metrics lost their open rows");
        range_end_trades_.visit_marks([&](const Trade& row) { fold(report_trade_row(row)); });
    }
    out->metrics.all = all.finish();
    out->metrics.longs = longs.finish();
    out->metrics.shorts = shorts.finish();
}


namespace internal {

// One walk for the three blocks. Each adds its own rows in their order, so
// feeding them side by side changes none of their sums.
// A caller supplying an ordinary array leaves the window at zero.
static void fold_trade_rows(pf_metrics_t& result, const TradeC* trades, int count,
                            double capital, std::size_t window, bool count_open_rows,
                            order_action::Arithmetic how) {
    metrics::TradeStatsAccumulator all(metrics::TradeFilter::ALL, capital, how);
    metrics::TradeStatsAccumulator longs(metrics::TradeFilter::LONG, capital, how);
    metrics::TradeStatsAccumulator shorts(metrics::TradeFilter::SHORT, capital, how);
    for (auto* block : {&all, &longs, &shorts}) block->count_open_rows(count_open_rows);
    if (count > 0)
        ReportTradeRows::visit(trades, count, window, [&](const TradeC& row) {
            all.fold(row);
            longs.fold(row);
            shorts.fold(row);
        });
    result.all = all.finish();
    result.longs = longs.finish();
    result.shorts = shorts.finish();
}

// The metric blocks of a report from explicit values; see engine_internal.hpp.
// The statements are the ones fill_metrics_section ran inline after
// present_report, in the same order.
void compute_report_metrics(pf_metrics_t& result,
                            const TradeC* trades, int trades_len,
                            const pf_equity_point_t* equity_curve, int64_t equity_len,
                            double net_profit, double initial_capital,
                            const std::string& chart_timezone,
                            double first_bar_open, double last_close,
                            int64_t bars_in_market, int64_t observation_count,
                            const metrics::EquityExtremes* path, std::size_t trade_window,
                            const double* closing_equity, const metrics::FirstFill* fill,
                            bool count_open_rows, order_action::Arithmetic how) {
    fold_trade_rows(result, trades, trades_len, initial_capital, trade_window, count_open_rows, how);
    const auto count = equity_curve ? equity_len : 0;
    visit_report_curve(equity_curve, count, [&](const auto& curve) {
        result.equity = metrics::compute_equity_stats(
            curve, count, initial_capital, chart_timezone,
            first_bar_open, last_close, bars_in_market, net_profit, observation_count, path,
            closing_equity, fill);
    });
}

// The ordinary entry: every point of the curve is an observation, which is the
// expression compute_equity_stats' own ordinary overload evaluates.
void compute_report_metrics(pf_metrics_t& result,
                            const TradeC* trades, int trades_len,
                            const pf_equity_point_t* equity_curve, int64_t equity_len,
                            double net_profit, double initial_capital,
                            const std::string& chart_timezone,
                            double first_bar_open, double last_close,
                            int64_t bars_in_market) {
    compute_report_metrics(result, trades, trades_len, equity_curve, equity_len,
                           net_profit, initial_capital, chart_timezone,
                           first_bar_open, last_close, bars_in_market, equity_len);
}

}  // namespace internal


bool NativeExecutionConsumer::observer_registered(const BacktestEngine& engine) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    return consumer && consumer->selected_epoch_.observer_registered;
}

int BacktestEngine::set_equity_report_mode(ReportMode mode) {
    if (mode != ReportMode::FULL && mode != ReportMode::SUMMARY_ONLY
        && mode != ReportMode::STREAMED) return -1;
    if (report_sink_setter_status() != 0) return -3;
    if (mode == ReportMode::SUMMARY_ONLY && report_sink_state_.enabled) return -4;
    if (mode == ReportMode::SUMMARY_ONLY
        && NativeExecutionConsumer::observer_registered(*this))
        return PF_REPORT_MODE_REPLAY_UNAVAILABLE;
    pending_equity_report_mode_ = with_report_replay_flag(mode);
    return 0;
}

// Compute metrics after fill_trades_section. Sink-off owns its full arrays;
// a sink folds closed rows from the ledger plus its presented open-lot view
// and reads equity history from scratch. Summary uses only fixed folds.
// Metric history derives from recorded points, NOT script_bars_processed:
// an exception mid-run can truncate the curve (metrics then describe the
// truncated prefix; consumers must check strategy_get_last_error).
// No ScopedTimezone may be held here: compute_equity_stats takes the
// non-recursive global tz lock when chart_timezone_ is non-UTC.
void BacktestEngine::fill_metrics_section(ReportC* out) const {
    const auto extremes = report_every_look() ? equity_extremes() : metrics::EquityExtremes{};
    const auto* path = report_every_look() ? &extremes : nullptr;
    if (active_equity_report_mode_ == ReportMode::SUMMARY_ONLY || metrics_streaming_.no_curve) {
        // Only the independently held report point is presented. A whole-array
        // presenter requires an adapter at the versioned mode admission gate.
        auto presented_fold = summary_equity_fold_;
        pf_equity_point_t presented{};
        const auto* held = last_equity_point();
        if (held) presented = *held;
        out->equity_curve = held ? &presented : nullptr;
        out->equity_curve_len = held ? 1 : 0;
        try {
            present_report(out);
            if (out->equity_curve != (held ? &presented : nullptr)
                || out->equity_curve_len != (held ? 1 : 0))
                throw coded<std::logic_error>(RunFailureCode::report_shape_unsupported,
                    {{"shape", "summary_equity_tail"}},
                    "summary equity presentation must preserve its held-point view");
            if (held)
                presented_fold.replace_last(presented,
                    report_equity_month_key(presented.time_ms));
            summary_equity_snapshot_ = presented_fold.first_pass(path);
            summary_equity_snapshot_valid_ = true;
            const auto* ratios = summary_equity_ratios_
                && summary_equity_ratios_->matches(summary_equity_snapshot_)
                ? &*summary_equity_ratios_ : nullptr;
            metrics::EquityRatioResult streaming_ratios;
            if (metrics_streaming_.no_curve) {
                finish_metrics_streaming_v1({});
                if (metrics_streaming_.receipt.route == metrics::MetricsRatioRouteV1::Streaming) {
                    metrics::MetricsMonthlyResultV1 monthly;
                    metrics::streaming_monthly_result_v1(*metrics_streaming_.fold, monthly);
                    streaming_ratios.expected = streaming_ratios.replayed = summary_equity_snapshot_;
                    streaming_ratios.complete = true;
                    streaming_ratios.sharpe_monthly = monthly.sharpe_monthly;
                    streaming_ratios.sortino_monthly = monthly.sortino_monthly;
                    streaming_ratios.sharpe_bar = metrics_streaming_.result.sharpe_bar;
                    streaming_ratios.sortino_bar = metrics_streaming_.result.sortino_bar;
                    streaming_ratios.nonfinite_field = metrics_streaming_.result.failure_field;
                    ratios = &streaming_ratios;
                }
            } else {
                // The old SUMMARY_ONLY second-pass contract remains intact.
                auto& receipt = metrics_streaming_.receipt;
                receipt.actual_extent = {};
                receipt.actual_last_equity = 0.0;
                receipt.actual_last_equity_valid = 0;
                receipt.actual_extent.count = summary_equity_snapshot_.point_count;
                receipt.actual_extent.empty = summary_equity_snapshot_.point_count == 0;
                if (!receipt.actual_extent.empty) {
                    receipt.actual_extent.first_time_ms = summary_equity_snapshot_.first.time_ms;
                    receipt.actual_extent.last_time_ms = summary_equity_snapshot_.last.time_ms;
                    receipt.actual_last_equity = summary_equity_snapshot_.last.equity;
                    receipt.actual_last_equity_valid = 1;
                }
                receipt.eligible_returns = summary_equity_snapshot_.bar_returns.count;
                receipt.route = metrics::MetricsRatioRouteV1::LegacyActualCurve;
                metrics_streaming_.receipt_final = true;
            }
            summary_equity_ratios_ready_ =
                !summary_equity_snapshot_.needs_second_pass() || ratios;
            // While the legacy trade producer is present, use its presented
            // rows exactly once. R13's omitted-row producer supplies these
            // three fixed blocks before equity assembly instead.
            if (out->trades || out->total_trades == 0) {
                fold_trade_rows(out->metrics, out->trades, out->trades_len, initial_capital_,
                                ReportTradeRows::window(out->trades), range_end_trades_.counted(),
                                arithmetic());
            } else {
                compute_report_sink_trade_metrics(out, nullptr, 0);
            }
            if (out->metrics.all.num_trades != out->total_trades - uncounted_open_rows())
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                    "summary trade metrics differ from the logical trade count");
            const metrics::EquityMetricInputs inputs{
                initial_capital_, first_bar_open_, current_bar_.close, out->net_profit};
            out->metrics.equity = metrics::finalize_equity_metrics(
                summary_equity_snapshot_, inputs, ratios, closing_equity(), first_fill());
        } catch (...) {
            // Never let free_report delete the borrowed stack point.
            out->equity_curve = nullptr;
            out->equity_curve_len = 0;
            summary_equity_snapshot_valid_ = summary_equity_ratios_ready_ = false;
            throw;
        }
        // Omitted output is explicit in the envelope's capture flags and
        // logical count; this ABI-4 length describes only a resident array.
        out->equity_curve = nullptr;
        out->equity_curve_len = 0;
        return;
    }
    if (report_sink_state_.equity_scratch && !report_sink_state_.selected_equity_stream) {
        fill_report_sink_metrics_section(out);
        if (report_mode_ != ReportMode::FULL) {
            // The scratch curve owns the point sequence. The held one-point
            // array only carried the presented tail into the metric fold, so
            // summary/streamed capture returns no resident curve.
            internal::ReportArray<pf_equity_point_t>::release(out->equity_curve);
            out->equity_curve = nullptr;
            out->equity_curve_len = 0;
        }
        return;
    }
    const auto& stores = NativeExecutionConsumer::bound(*this).row_stores();
    // A full report takes the points of a flat book from where they are kept. The folds of
    // the other modes walk the list.
    if (report_mode_ != ReportMode::FULL) equity_curve_.made();
    const auto n = static_cast<int64_t>(stores.equity.disk_rows() + equity_curve_.size());
    const auto recorded = stores.equity.view(equity_curve_.points_);
    if (report_mode_ != ReportMode::FULL) {
        // O1 R13: no owning copy of the recorded points. The metric folds walk
        // the recorded sequence in place, in the same order and grouping the
        // FULL route folds its copy. Presentation of an owning array belongs
        // to the FULL route; an exact summary replay is a separate provider
        // contract (docs/design/o1-report-contract.md), not an array copy.
        out->equity_curve = nullptr;
        out->equity_curve_len = 0;
        const auto fold = [&](const auto& curve) {
            internal::fold_trade_rows(out->metrics, nullptr, 0, initial_capital_, 0, true, arithmetic());
            out->metrics.equity = metrics::compute_equity_stats(
                curve, n, initial_capital_, chart_timezone_, first_bar_open_, current_bar_.close,
                bars_in_market_, out->net_profit, n, path, closing_equity(), first_fill());
            compute_report_sink_trade_metrics(out, nullptr, 0);
            observe_metrics_curve_v1(curve, n, &out->metrics.equity);
        };
        if (stores.equity.disk_rows()) fold(metrics::SpillCurve(recorded.reader()));
        else fold(metrics::ArrayCurve(equity_curve_.data(), n));
        return;
    }
    out->equity_curve_len = n;
    internal::ReportArray<pf_equity_point_t> rows(n, stores.bytes, report_scratch_directory(),
                                                scratch_io_policy_for_run());
    rows.append_range(recorded, 0, recorded.size());
    stores.flat.visit([&](const pf_equity_point_t& point) { rows.append(point); });
    out->equity_curve = rows.finish();
    present_report_equity_tail(out);
    compute_report_metrics(out->metrics, out->trades, out->trades_len,
                           out->equity_curve, n, out->net_profit,
                           initial_capital_, chart_timezone_,
                           first_bar_open_, current_bar_.close, bars_in_market_, n, path,
                           ReportTradeRows::window(out->trades), closing_equity(), first_fill(),
                           range_end_trades_.counted(), arithmetic());
    if (report_sink_state_.enabled || report_sink_state_.receipt.complete)
        compute_report_sink_trade_metrics(out, out->trades, out->trades_len);
    internal::visit_report_curve(out->equity_curve, n, [&](const auto& curve) {
        observe_metrics_curve_v1(curve, n, &out->metrics.equity);
    });
}


// Heap-allocate and populate the per-evaluator security diagnostics array
// and the corresponding feed / complete-eval / partial-eval totals.
// Owns the allocation; freed by ``free_report``.
void BacktestEngine::fill_security_diag_section(ReportC* out) const {
    int sec_n = (int)security_eval_states_.size();
    out->security_diag_len = sec_n;
    out->security_feeds_total = 0;
    out->security_eval_complete_total = 0;
    out->security_eval_partial_total = 0;
    if (sec_n > 0) {
        internal::ReportRows<SecurityDiagC> rows(sec_n, {cache_policy_for_run().output_cache_bytes},
            report_scratch_directory(), scratch_io_policy_for_run());
        for (int i = 0; i < sec_n; ++i) {
            const auto& s = security_eval_states_[(size_t)i];
            rows.append({s.sec_id, s.feed_count, s.eval_complete_count, s.eval_partial_count});
            out->security_feeds_total += s.feed_count;
            out->security_eval_complete_total += s.eval_complete_count;
            out->security_eval_partial_total += s.eval_partial_count;
        }
        out->security_diag = rows.finish();
    } else {
        out->security_diag = nullptr;
    }
}


// The report owns the two arrays; labels remain borrowed from the engine.
void BacktestEngine::fill_trace_section(ReportC* out) const {
    // SummaryOnly keeps the ordered witness, not the sequence (R15). A sink
    // has already streamed every X record, so no resident array is owed.
    if (optional_report_mode_ == report_sequence::ReportMode::SummaryOnly) {
        out->trace = nullptr;
        out->trace_len = 0;
        out->trace_names = nullptr;
        out->trace_names_len = 0;
        return;
    }
    int trace_n = (int)trace_buffer_.size();
    out->trace_len = trace_n;
    if (trace_n > 0) {
        internal::ReportRows<TraceEntryC> rows(trace_n, {cache_policy_for_run().output_cache_bytes},
            report_scratch_directory(), scratch_io_policy_for_run());
        for (int i = 0; i < trace_n; ++i) {
            rows.append(trace_buffer_[(size_t)i]);
        }
        out->trace = rows.finish();
    } else {
        out->trace = nullptr;
    }

    int names_n = (int)trace_names_.size();
    out->trace_names_len = names_n;
    if (names_n > 0) {
        internal::ReportRows<const char*> rows(names_n, {cache_policy_for_run().output_cache_bytes},
            report_scratch_directory(), scratch_io_policy_for_run());
        for (int i = 0; i < names_n; ++i) {
            rows.append(trace_names_.view(i).data());
        }
        out->trace_names = rows.finish();
    } else {
        out->trace_names = nullptr;
    }
}

void StrategyHandle::free_report(ReportC* report) {
    if (report && report->trades) {
        ReportTradeRows::release(report->trades);
        report->trades = nullptr;
        report->trades_len = 0;
    }
    if (report && report->security_diag) {
        internal::ReportRows<SecurityDiagC>::release(report->security_diag);
        report->security_diag = nullptr;
        report->security_diag_len = 0;
    }
    if (report && report->trace) {
        internal::ReportRows<TraceEntryC>::release(report->trace);
        report->trace = nullptr;
        report->trace_len = 0;
    }
    if (report && report->trace_names) {
        internal::ReportRows<const char*>::release(report->trace_names);
        report->trace_names = nullptr;
        report->trace_names_len = 0;
    }
    if (report && report->equity_curve) {
        internal::ReportArray<pf_equity_point_t>::release(report->equity_curve);
        report->equity_curve = nullptr;
        report->equity_curve_len = 0;
    }
    if (report && report->broker_state_hash) {
        internal::ReportArray<std::uint64_t>::release(report->broker_state_hash);
        report->broker_state_hash = nullptr;
        report->broker_state_hash_len = 0;
    }
}

}  // namespace pineforge

extern "C" PF_API std::int32_t strategy_set_metrics_streaming_v1(
        void* strategy, std::uint32_t mode, std::uint64_t needed) noexcept {
    using namespace pineforge::metrics;
    if (!strategy) return static_cast<std::int32_t>(MetricsStreamingStatusV1::InvalidArgument);
    try {
        return static_cast<std::int32_t>(
            static_cast<pineforge::BacktestEngine*>(strategy)->set_metrics_streaming_v1(
                static_cast<StreamingSharpeV1>(mode), needed));
    } catch (...) {
        return static_cast<std::int32_t>(MetricsStreamingStatusV1::InvalidArgument);
    }
}

extern "C" PF_API std::int32_t strategy_metrics_extent_receipt_v1(
        const void* strategy, pineforge::metrics::MetricsExtentReceiptV1* out) noexcept {
    using namespace pineforge::metrics;
    if (!strategy) return static_cast<std::int32_t>(MetricsStreamingStatusV1::InvalidArgument);
    try {
        return static_cast<std::int32_t>(
            static_cast<const pineforge::BacktestEngine*>(strategy)->metrics_extent_receipt_v1(out));
    } catch (...) {
        return static_cast<std::int32_t>(MetricsStreamingStatusV1::InvalidArgument);
    }
}


// ---------------------------------------------------------------------------
// Recorded outputs (engine.hpp, docs/outputs.md). Kept after everything the
// file held before, so no line above moves. The consumer's private header is
// read for three facts only: whether the host is Running, the run's phase and
// the current point's completion. Every refusal carries its run-failure code
// (run_failure.hpp): a broken recorder contract is a host or generated-code
// defect, engine_invariant; a cap the run reached is outputs_limit; the
// two a caller causes (a switch it may not flip, a bar recalculated after it
// took that bar's events) are outputs_rejected.
#include "native_execution_consumer.hpp"

#include <pineforge/run_failure.hpp>

#include <climits>
#include <cstring>
#include <limits>
#include <string>

namespace pineforge {

namespace {

constexpr double kUnwrittenOutput = std::numeric_limits<double>::quiet_NaN();
// The optional operator limit is snapshotted before a host constructor runs.
// Its typed refusal remains readable even when the factory returns no handle.
[[noreturn]] void refuse_series_limit(std::int64_t maximum);

[[noreturn]] void refuse_output(const std::string& text) {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {}, "outputs: " + text);
}

[[noreturn]] void refuse_output_limit(const char* reason, const char* text, std::int64_t max = INT_MAX) {
    throw coded<std::runtime_error>(RunFailureCode::outputs_limit,
                                    {{"reason", reason}, {"max", max}}, text);
}

// A refused switch, recorded as the C boundary records a refused call: a
// handle whose last run failed keeps that run's own text and code.
void note_switch_refusal(BacktestEngine& engine, const char* text, const char* reason) {
    if (engine.last_run_status() != 0
        && run_failure_value_of(engine).code != RunFailureCode::none) {
        return;
    }
    note_run_failure(engine, text, RunFailureCode::outputs_rejected, {{"reason", reason}});
}

// FNV-1a 64 of the bytes, with the standard offset basis and prime.
uint64_t output_message_hash(const std::string& text) {
    uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

// Equal bit for bit, or both NaN.
bool same_output_constant(double a, double b) {
    if (std::isnan(a) && std::isnan(b)) return true;
    uint64_t x = 0;
    uint64_t y = 0;
    std::memcpy(&x, &a, sizeof(x));
    std::memcpy(&y, &b, sizeof(y));
    return x == y;
}

}  // namespace

bool BacktestEngine::output_host_running() const {
    return execution_consumer_slot_.ptr
        && as_native_consumer(*execution_consumer_slot_.ptr).state_kind()
               == NativeLifecycleKind::Running;
}

void BacktestEngine::clear_output_record() {
    reset_report_sink_outputs();
    output_series_.clear();
    auto& rows = NativeExecutionConsumer::bound(*this).row_stores();
    rows.opens.reset(output_open_ms_, rows.bytes);
    rows.ends.reset(output_close_ms_, rows.bytes);
    output_events_.clear();
    output_sequence_ = 0;
    output_row_seq_base_ = 0;
    output_cleared_sequence_ = 0;
    sequence_witness_.rows = report_sequence::SequenceWitness{};
    sequence_witness_.events = report_sequence::SequenceWitness{};
    sequence_row_folded_ = false;
    output_row_witness_base_ = report_sequence::SequenceWitness{};
    output_event_row_witness_ = report_sequence::SequenceWitness{};
    output_ordinals_.clear();
    output_constants_.clear();
    output_constant_written_.clear();
    if (outputs_enabled_) {
        const auto reset = [&](auto& column) {
            column.reset(cache_policy_for_run().output_cache_bytes,
                         report_scratch_directory(), scratch_io_policy_for_run());
        };
        reset(output_series_);
        reset(output_ordinals_);
        reset(output_constants_);
        reset(output_constant_written_);
        output_ordinals_.assign(outputs_count_,0u);
        output_constants_.assign(outputs_constants_,kUnwrittenOutput);
        output_constant_written_.assign(outputs_constants_,0);
    }
}
bool BacktestEngine::set_outputs_enabled(bool on) {
    if (on && !outputs_declared_) {
        note_switch_refusal(*this, "outputs: this module declares no outputs", "not_declared");
        return false;
    }
    if (on != outputs_enabled_) {
        if (output_host_running()) {
            note_switch_refusal(*this, "outputs: recording cannot change during a run",
                                "run_in_progress");
            return false;
        }
        outputs_enabled_ = on;
        clear_output_record();
    }
    // Success leaves the failure record as it is, as strategy_set_trace_enabled
    // and the checked settings setters do: a failed run's text and code survive.
    return true;
}

void BacktestEngine::declare_outputs(int series_slots, int outputs, int run_constants) {
    if (series_slots < 0 || outputs < 0 || run_constants < 0)
        refuse_output("declared counts must not be negative");
    if (output_host_running()) refuse_output("declare_outputs while a run is in progress");
    if (max_output_series_ && series_slots > *max_output_series_)
        refuse_series_limit(*max_output_series_);

    if (outputs_declared_) {
        if (series_slots != outputs_slots_ || outputs != outputs_count_
            || run_constants != outputs_constants_) {
            refuse_output("declare_outputs repeated with other counts");
        }
        return;
    }
    outputs_slots_ = series_slots;
    outputs_count_ = outputs;
    outputs_constants_ = run_constants;
    outputs_declared_ = true;
}

void BacktestEngine::output_run_begin() {
    clear_output_record();
    output_run_begun_ = true;
}

void BacktestEngine::output_bar(int64_t open_ms, int64_t close_ms) {
    if (!outputs_enabled_) return;
    if (!output_run_begun_) refuse_output("output_bar before any output_run_begin");
    const size_t slots = static_cast<size_t>(outputs_slots_);
    if (output_open_ms_.empty() || open_ms > output_open_ms_.back()) {
        if (report_sink_output_row() + 1 >= INT_MAX)
            refuse_output_limit("too_many_rows", "outputs: the row count is at its limit");
        // Closing the previous row: fold it into the ordered witness and drop
        // it (summary), or stream and drop it (sink). R17 keeps one row.
        finalize_summary_output_row();
        retire_report_sink_output_row();
        for (size_t i = 0; i < slots; ++i) output_series_.push_back(kUnwrittenOutput);
        const NativeExecutionConsumer::Unmoved run(*this);
        auto& rows = run.row_stores();
        const auto& io = run.scratch_io_policy_for_run();
        rows.opens.prepare(output_open_ms_, rows.bytes, report_scratch_directory(), io);
        rows.ends.prepare(output_close_ms_, rows.bytes, report_scratch_directory(), io);
        output_open_ms_.push_back(open_ms);
        output_close_ms_.push_back(close_ms);
        output_ordinals_.fill(0u);
        output_row_seq_base_ = output_sequence_;
        output_row_witness_base_ = sequence_witness_.rows;
        output_event_row_witness_ = sequence_witness_.events;
        return;
    }
    if (open_ms < output_open_ms_.back()) {
        refuse_output("bar opened at " + std::to_string(open_ms)
                      + " is before the last recorded bar");
    }
    // A recalculation of the last row. Its queued events are retracted and
    // their sequences issued again, unless a clear already handed one out.
    if (output_cleared_sequence_ > output_row_seq_base_) {
        throw coded<std::runtime_error>(
            RunFailureCode::outputs_rejected, {{"reason", "recalculated_after_clear"}},
            "outputs: bar " + std::to_string(report_sink_output_row())
                + " was recalculated after its events were cleared");
    }
    // A recalculation retracts this row's provisional events: the summary
    // witness returns to its value when the row opened (O(1) rollback).
    if (optional_report_mode_ == report_sequence::ReportMode::SummaryOnly
        && !report_sink_state_.writer) {
        sequence_witness_.events = output_event_row_witness_;
        // A report read may have folded this still-open row (a live stream
        // snapshot). Its values are about to change, so retire that fold and
        // let the next finalization fold the recalculated row.
        if (sequence_row_folded_) {
            sequence_witness_.rows = output_row_witness_base_;
            sequence_row_folded_ = false;
        }
    }
    for (size_t i = output_series_.size() - slots; i < output_series_.size(); ++i)
        output_series_.set(i,kUnwrittenOutput);
    output_close_ms_.back() = close_ms;
    output_ordinals_.fill(0u);
    output_events_.rollback(*this,output_row_seq_base_);
    output_sequence_ = output_row_seq_base_;
}

void BacktestEngine::output_value(int slot, double value) {
    if (!outputs_enabled_) return;
    if (output_open_ms_.empty()) refuse_output("output_value with no open bar");
    if (slot < 0 || slot >= outputs_slots_)
        refuse_output("series slot " + std::to_string(slot) + " is out of range");
    output_series_.set((output_bars_len() - 1) * static_cast<size_t>(outputs_slots_)
                       + static_cast<size_t>(slot),value);
}

void BacktestEngine::output_event(int output, double value) {
    record_output_event(output, value, nullptr);
}

void BacktestEngine::output_event(int output, double value, const std::string& message) {
    record_output_event(output, value, &message);
}

struct StrategyOutputs::RecordedEvents::State {
    // The C getter and sink read the message in place. The C++ caller gets a copy.
    detail::OutputColumn<detail::OutputEventRow> rows;
    RecordedText messages;
    State(std::size_t bytes,const std::string& dir,ScratchIoPolicy io) : messages(dir,io) {
        rows.reset(bytes,dir,io);
    }
};

auto StrategyOutputs::RecordedEvents::edit(const NativeStrategyHost& host) -> State& {
    if (!state || !state.unique()) {
        const NativeExecutionConsumer::Unmoved run(host);
        auto copy = std::make_shared<State>(run.cache_policy_for_run().output_cache_bytes,
                                            run.report_scratch_directory(host),
                                            run.scratch_io_policy_for_run());
        for (std::size_t i = 0; i < count; ++i) {
            auto row = state->rows[i];
            if (row.present) row.text = copy->messages.append(state->messages.view(row.text));
            copy->rows.push_back(row);
        }
        state = std::move(copy);
    }
    return *state;
}

void StrategyOutputs::RecordedEvents::append(const NativeStrategyHost& host,const OutputEvent& e,
                                            std::string_view message) {
    auto& s = edit(host);
    const auto text = e.has_message ? s.messages.append(message) : TextExtent{};
    s.rows.push_back({e.sequence,e.output_index,e.bar_index,e.bar_open_ms,e.bar_close_ms,
        e.ordinal_in_bar,e.phase,e.confirmed,e.value,e.message_hash64,e.has_message,text});
    ++count;
}

void StrategyOutputs::RecordedEvents::rollback(const NativeStrategyHost& host,uint64_t sequence) {
    if (!count || state->rows[count-1].sequence <= sequence) return;
    auto& s = edit(host);
    auto n = count;
    std::optional<std::size_t> rewind;
    while (n) {
        const auto row = s.rows[n-1];
        if (row.sequence <= sequence) break;
        if (row.present) rewind = row.text.offset;
        --n;
    }
    s.rows.shrink(n);
    if (rewind) s.messages.rewind(*rewind);
    count = n;
}

std::size_t StrategyOutputs::output_event_resident_bytes() const noexcept {
    if (!output_events_.state) return 0;
    return output_events_.state->rows.resident_bytes();
}

bool StrategyOutputs::output_event_view(int index,OutputEvent& fields,std::string_view& text) const {
    if (index < 0 || index >= output_events_len()) return false;
    const auto& s = *output_events_.state;
    const auto row = s.rows[static_cast<std::size_t>(index)];
    text = row.present ? s.messages.view(row.text) : std::string_view{};
    fields = {row.sequence,row.output,row.bar,row.open,row.close,row.ordinal,
              row.phase,row.confirmed,row.value,row.hash,row.present,{}};
    return true;
}

void BacktestEngine::record_output_event(int output, double value, const std::string* message) {
    if (!outputs_enabled_) return;
    if (output_open_ms_.empty()) refuse_output("output_event with no open bar");
    if (output < 0 || output >= outputs_count_)
        refuse_output("output " + std::to_string(output) + " is out of range");
    if (output_sequence_ == std::numeric_limits<uint64_t>::max())
        refuse_output("event sequence overflow");
    OutputEvent event;
    event.sequence = output_sequence_ + 1;
    event.output_index = output;
    event.bar_index = static_cast<int32_t>(report_sink_output_row());
    event.bar_open_ms = output_open_ms_.back();
    event.bar_close_ms = output_close_ms_.back();
    event.ordinal_in_bar = output_ordinals_[static_cast<size_t>(output)];
    const NativeExecutionConsumer::Unmoved run(*this);
    event.phase = static_cast<uint32_t>(run.state_phase());
    const NativeCurrentPointView* point = run.current_point();
    event.confirmed = point != nullptr
            && point->decision.coordinate.completion == NativeCompletionKind::PartialFinalized
        ? 0u : 1u;
    event.value = value;
    if (message != nullptr) {
        event.has_message = true;
        event.message_hash64 = output_message_hash(*message);
    }
    // SummaryOnly publishes no event array (R18): the record is folded into
    // the ordered witness at once, and a same-row recalculation restores the
    // witness snapshot, so the fixed state does not grow with events.
    if (optional_report_mode_ == report_sequence::ReportMode::SummaryOnly
        && !report_sink_state_.writer) {
        fold_event_leaf(sequence_witness_.events, event, message ? std::string_view(*message) : std::string_view{});
        output_sequence_ = event.sequence;
        output_ordinals_.set(output,event.ordinal_in_bar + 1);
        return;
    }
    if (output_events_.size() >= static_cast<size_t>(INT_MAX))
        refuse_output_limit("too_many_events", "outputs: the event queue is full");
    output_events_.append(*this,event,message ? std::string_view(*message) : std::string_view{});
    output_sequence_ = event.sequence;
    output_ordinals_.set(output,event.ordinal_in_bar + 1);
}

void StrategyOutputs::output_constant(int index, double value) {
    if (!outputs_enabled_) return;
    if (!output_run_begun_) refuse_output("output_constant before any output_run_begin");
    if (index < 0 || index >= outputs_constants_)
        refuse_output("run constant " + std::to_string(index) + " is out of range");
    const size_t at = static_cast<size_t>(index);
    if (!output_constant_written_[at]) {
        output_constants_.set(at,value);
        output_constant_written_.set(at,1);
        return;
    }
    if (!same_output_constant(output_constants_[at], value))
        refuse_output("run constant " + std::to_string(index) + " changed within a run");
}

int64_t BacktestEngine::output_bars_len() const {
    const auto& rows = NativeExecutionConsumer::Unmoved(*this).row_stores();
    return static_cast<int64_t>(rows.opens.view(output_open_ms_).size());
}

bool BacktestEngine::output_bar_times_copy(int64_t from_bar, int64_t* open_ms,
                                           int64_t* close_ms, int64_t capacity,
                                           int64_t* written) const {
    const int64_t rows = output_bars_len();
    if (written == nullptr || capacity < 0 || from_bar < 0 || from_bar > rows) return false;
    const int64_t n = std::min(capacity, rows - from_bar);
    const auto& stores = NativeExecutionConsumer::bound(*this).row_stores();
    if (open_ms) stores.opens.view(output_open_ms_).copy(from_bar, open_ms, n);
    if (close_ms) stores.ends.view(output_close_ms_).copy(from_bar, close_ms, n);
    *written = n;
    return true;
}

bool BacktestEngine::output_series_copy(int slot, int64_t from_bar, double* out,
                                        int64_t capacity, int64_t* written) const {
    const int64_t rows = output_bars_len();
    if (written == nullptr || slot < 0 || slot >= output_series_count() || capacity < 0
        || (capacity > 0 && out == nullptr) || from_bar < 0 || from_bar > rows) {
        return false;
    }
    const int64_t n = std::min(capacity, rows - from_bar);
    const size_t stride = static_cast<size_t>(outputs_slots_);
    for (int64_t i = 0; i < n; ++i)
        out[i] = output_series_[static_cast<size_t>(from_bar + i) * stride + static_cast<size_t>(slot)];
    *written = n;
    return true;
}

std::optional<StrategyOutputs::OutputEvent> StrategyOutputs::output_event_at(int index) const {
    OutputEvent event;
    std::string_view text;
    if (!output_event_view(index, event, text)) return std::nullopt;
    if (event.has_message) event.message.assign(text);
    return event;
}

void BacktestEngine::output_events_clear() {
    if (output_events_.empty()) {
        // SummaryOnly has no queue: the folded witness already holds the
        // cleared events, exactly as the sink published them before clearing.
        if (optional_report_mode_ == report_sequence::ReportMode::SummaryOnly
            && !report_sink_state_.writer) {
            output_cleared_sequence_ = std::max(output_cleared_sequence_, output_sequence_);
        }
        return;
    }
    write_report_sink_events();
    output_cleared_sequence_ = std::max(output_cleared_sequence_, output_sequence_);
    output_events_.clear();
}
double StrategyOutputs::output_constant_value(int index) const {
    if (index < 0 || index >= output_constants_count()) return kUnwrittenOutput;
    const size_t at = static_cast<size_t>(index);
    return output_constant_written_[at] ? output_constants_[at] : kUnwrittenOutput;
}

}  // namespace pineforge

// Sink runtime. Kept after the existing report/output code
// so the line-pinned documentation above retains its source coordinates.
#include <pineforge/detail/scratch_arena.hpp>
#include "report_sink_format.hpp"

namespace pineforge {

namespace {

struct BorrowedFdIdentity {
    bool valid = false;
    std::uint64_t device = 0;
    std::uint64_t inode = 0;
};

BorrowedFdIdentity capture_fd_identity(int fd) noexcept {
    struct stat info{};
    int result;
    do {
        result = ::fstat(fd, &info);
    } while (result < 0 && errno == EINTR);
    if (result != 0) return {};
    return {true, static_cast<std::uint64_t>(info.st_dev),
                  static_cast<std::uint64_t>(info.st_ino)};
}

bool fd_identity_matches(int fd, const BorrowedFdIdentity& expected,
                         int& error_number) noexcept {
    if (!expected.valid) {
        error_number = EBADF;
        return false;
    }
    const auto actual = capture_fd_identity(fd);
    if (!actual.valid) {
        error_number = errno == 0 ? EBADF : errno;
        return false;
    }
    if (actual.device != expected.device || actual.inode != expected.inode) {
        error_number = EINVAL;
        return false;
    }
    return true;
}

}  // namespace

StrategyReport::ReportSinkState::ReportSinkState() { report::initialize_replay_registry(); }
StrategyReport::ReportSinkState::~ReportSinkState() { report::erase_replay(this); }
StrategyReport::ReportSinkState::ReportSinkState(const ReportSinkState& other)
    : enabled(other.enabled), trade_history_streamable(other.trade_history_streamable),
      blocks(other.blocks), more(other.more), trade_totals_fd(other.trade_totals_fd),
      path(other.path), run_id(other.run_id), scratch_dir(other.scratch_dir), fd(other.fd),
      fd_device(other.fd_device), fd_inode(other.fd_inode),
      fd_identity_valid(other.fd_identity_valid) {
    std::copy_n(other.selected_released_extremes, 4, selected_released_extremes);
    report::copy_replay(&other, this);
}
StrategyReport::ReportSinkState&
StrategyReport::ReportSinkState::operator=(const ReportSinkState& other) {
    if (this != &other) *this = ReportSinkState(other);
    return *this;
}
// Move definitions live with the external replay owner in report_replay.cpp.
// They move every original member and rebind the side-table key without
// allocation; copies keep the marks with the copied curve, never a writer.

int BacktestEngine::report_sink_setter_status() const {
    const auto& sink = report_sink_state_;
    const auto* consumer = execution_consumer_slot_.ptr
        ? &as_native_consumer(*execution_consumer_slot_.ptr) : nullptr;
    if (sink.stream_calls != 0 || stream_phase_ == StreamPhase::REALTIME
        || (consumer && consumer->running() && consumer->state_phase() != NativeRunPhase::Batch))
        return -2;
    if (sink.active_calls != 0 || (consumer && consumer->running())) return -3;
    return 0;
}

void StrategyReport::release_report_scratch() noexcept {
    auto& sink = report_sink_state_;
    sink.equity_scratch.reset();
    sink.equity_tail_stored = false;
    sink.selected_equity_stream.reset();
    // Keep a completed writer's diagnostics without holding the output fd.
    if (sink.writer) {
        if (sink.receipt.complete) sink.writer->release();
        else sink.writer.reset();
    }
    metrics_streaming_.fold.reset();
    if (auto* replay = find_report_replay()) replay->release();
}

int BacktestEngine::set_trade_totals_fd_v1(int fd) {
    const int status = report_sink_setter_status();
    if (status != 0) return status;
    struct stat info{};
    if (fd != -1 && (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size != 0))
        return -1;
    report_sink_state_.trade_totals_fd = fd;
    return 0;
}

void BacktestEngine::write_trade_total(
        std::size_t index, const Trade& trade, double presented_pnl) const {
    const int fd = report_sink_state_.trade_totals_fd;
    if (fd < 0) return;
    // READ-running-1215: add each open row's profit to closed profits less
    // all entry fees still held at the end, including this row's own fee.
    // Replacing the terminal price changes only the presented profit.
    const double total = trade.open_at_end ? total_at_mark(presented_pnl) : trade.cumulative_pnl;
    struct Row { double total; std::uint64_t closes_before_entry; };
    static_assert(sizeof(Row) == 16);
    const Row row{report::number(total), trade.closes_before_entry};
    const auto* bytes = reinterpret_cast<const char*>(&row);
    std::size_t done = 0;
    while (done < sizeof row) {
        const auto n = ::pwrite(fd, bytes + done, sizeof row - done,
                                static_cast<off_t>(index) * 16 + static_cast<off_t>(done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0)
            throw report_sink::WriterError(report_sink::WriterFailure::io,
                "could not write trade totals", n < 0 ? errno : EIO);
        done += static_cast<std::size_t>(n);
    }
}

namespace {
// Keep a complete admissible field, or exactly the length that already
// fails in wire_string/open. Do not move those errors to the setter.
void copy_sink_name(std::string& name, const char* value) {
    if (value) name.assign(value, ::strnlen(value, CacheDefaults::TextWindows::run_name_bytes));
}
}

int BacktestEngine::set_report_sink_v1(const pf_report_sink_v1* descriptor) {
    const pf_report_sink_blocks_v1* blocks = nullptr;
    if (descriptor && (!report_sink::known_form(*descriptor, blocks)
        || !descriptor->path || !*descriptor->path)) return -1;
    const int status = report_sink_setter_status();
    if (status != 0) return status;
    if (!descriptor && report_sink_state_.fd >= 0 && report_sink_state_.receipt.complete
        && last_run_status_ == 0 && last_error_.empty()) {
        // A completed fd generation remains readable until the next begin.
        // Detach only its next-run configuration; keep the writer, receipt,
        // summary and scratch owner without closing or rehydrating anything.
        report_sink_state_.enabled = false;
        return 0;
    }
    // A scratch-backed generation cannot become an array report on removal.
    // Keep its sink and metric source intact, including an observer capture.
    // A nonzero ledger base likewise requires the streamed report: its sealed
    // rows are gone from RAM. A new begin clears size/base to zero, lifting
    // this guard; the scratch-owner guard still applies to ordinary runs.
    if (!descriptor && (report_sink_state_.equity_scratch || trades_.base() > 0)) return -3;
    // Construct the full replacement first. Allocation failure cannot erase
    // an installed sink, its receipt or its copied strings.
    ReportSinkState next;
    next.trade_history_streamable = report_sink_state_.trade_history_streamable;
    next.trade_totals_fd = report_sink_state_.trade_totals_fd;
    if (descriptor) {
        next.enabled = true;
        next.path.assign(descriptor->path, ::strnlen(descriptor->path, CacheDefaults::TextWindows::sink_path_bytes));
        copy_sink_name(next.run_id, descriptor->run_id);
        if (blocks) report_sink::keep_form(next, *blocks);
        if (descriptor->scratch_dir) next.scratch_dir = descriptor->scratch_dir;
        else {
            const std::string_view path(descriptor->path);
            const auto slash = path.find_last_of('/');
            next.scratch_dir = slash == std::string::npos ? "."
                : slash == 0 ? "/" : path.substr(0, slash);
        }
        detail::ScratchArena::attach_from_environment();
    }
    if (report_sink_state_.equity_scratch) {
        if (next.enabled) {
            // Replacing next-run configuration must not discard the current
            // generation's record-time curve and validation latches.
            next.equity_scratch = std::move(report_sink_state_.equity_scratch);
            next.equity_tail_stored = report_sink_state_.equity_tail_stored;
            next.selected_equity_stream = std::move(report_sink_state_.selected_equity_stream);
        }
    }
    next.equity_prefix = report_sink_state_.equity_prefix;
    std::copy_n(report_sink_state_.selected_released_extremes, 4, next.selected_released_extremes);
    report::move_replay(&report_sink_state_, &next); // begin() resets all moved run state
    report_sink_state_ = std::move(next);
    return 0;
}

int BacktestEngine::set_report_sink_fd_v1(const pf_report_sink_fd_v1* descriptor) {
    const pf_report_sink_fd_blocks_v1* blocks = nullptr;
    if (descriptor && (!report_sink::known_form(*descriptor, blocks)
        || descriptor->fd < 0)) return -1;
    const int status = report_sink_setter_status();
    if (status != 0) return status;
    if (!descriptor && report_sink_state_.fd >= 0 && report_sink_state_.receipt.complete
        && last_run_status_ == 0 && last_error_.empty())
        return set_report_sink_v1(nullptr);
    // NULL has the same generation-preserving guard through either setter.
    if (!descriptor && (report_sink_state_.equity_scratch || trades_.base() > 0)) return -3;
    ReportSinkState next;
    next.trade_history_streamable = report_sink_state_.trade_history_streamable;
    next.trade_totals_fd = report_sink_state_.trade_totals_fd;
    if (descriptor) {
        next.enabled = true;
        next.fd = descriptor->fd;
        copy_sink_name(next.run_id, descriptor->run_id);
        if (blocks) report_sink::keep_form(next, *blocks);
        const auto identity = capture_fd_identity(next.fd);
        next.fd_device = identity.device;
        next.fd_inode = identity.inode;
        next.fd_identity_valid = identity.valid;
        // No path parent or scratch directory exists for a borrowed stream.
        detail::ScratchArena::attach_from_environment();
    }
    if (report_sink_state_.equity_scratch) {
        // Replacing next-run configuration must not discard the current
        // generation's record-time curve and selected validation latches.
        next.equity_scratch = std::move(report_sink_state_.equity_scratch);
        next.equity_tail_stored = report_sink_state_.equity_tail_stored;
        next.selected_equity_stream = std::move(report_sink_state_.selected_equity_stream);
    }
    next.equity_prefix = report_sink_state_.equity_prefix;
    std::copy_n(report_sink_state_.selected_released_extremes, 4, next.selected_released_extremes);
    report::move_replay(&report_sink_state_, &next); // configuration survives; begin() resets run state
    report_sink_state_ = std::move(next);
    return 0;
}

int BacktestEngine::report_sink_receipt_v1(pf_report_sink_receipt_v1* out) const noexcept {
    if (!out || out->struct_size != sizeof(*out) || out->version != 1) return -1;
    pf_report_sink_receipt_v1 local{};
    // Share fill_report's attempt gate: a refusal before begin leaves the
    // preceding generation's storage intact, but cannot publish its receipt.
    if (NativeExecutionConsumer::rows_are_current(*this)
        && (report_sink_state_.enabled || report_sink_state_.receipt.complete))
        local = report_sink_state_.receipt;
    local.struct_size = sizeof local;
    local.version = 1;
    *out = local;
    return 0;
}

int BacktestEngine::report_sink_summary_v1(pf_report_sink_summary_v1* out) const noexcept {
    if (!out || out->struct_size != sizeof(*out) || out->version != 1) return -1;
    pf_report_sink_summary_v1 local{};
    if (NativeExecutionConsumer::rows_are_current(*this)
        && (report_sink_state_.enabled || report_sink_state_.receipt.complete)) {
        local = report_sink_state_.summary;
        local.complete = report_sink_state_.receipt.complete;
    }
    local.struct_size = sizeof local;
    local.version = 1;
    *out = local;
    return 0;
}

int BacktestEngine::report_sink_diagnostics_v1(
        pf_report_sink_diagnostics_v1* out) const noexcept {
    if (!out || out->struct_size != sizeof(*out) || out->version != 1) return -1;
    pf_report_sink_diagnostics_v1 local{};
    if (NativeExecutionConsumer::rows_are_current(*this)
        && report_sink_state_.receipt.complete && report_sink_state_.writer)
        local = report_sink_state_.writer->diagnostics();
    local.struct_size = sizeof local;
    local.version = 1;
    *out = local;
    return 0;
}
void BacktestEngine::set_trade_history_streamable(bool streamable) {
    if (report_sink_setter_status() != 0)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "trade history policy cannot change during a run");
    // Refuse before changing policy: ordinary reports need the sealed rows
    // that are gone from RAM. A new begin clears size/base to zero and allows
    // the policy to change again, without reading those rows back.
    if (!streamable && trades_.base() > 0)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "trade history policy cannot retain sealed trade rows");
    report_sink_state_.trade_history_streamable = streamable;
}
void BacktestEngine::begin_report_sink() {
    auto& sink = report_sink_state_;
    if (report_replay_state()) begin_report_replay();
    // A begin owns a fresh run: the optional-sequence witnesses start empty
    // beside the arrays the run resets.
    reset_optional_sequence_witness();
    sink.writer.reset();
    sink.equity_scratch.reset();
    sink.equity_tail_stored = false;
    sink.selected_equity_stream.reset();
    sink.receipt = {};
    sink.summary = {};
    sink.output_base = 0;
    // Run preparation, before callbacks/bar zero, also when no sink is set.
    active_equity_report_mode_ = pending_equity_report_mode();
    // Replay recording is library-owned; public STREAMED remains ordinary FULL capture.
    summary_equity_fold_ = {};
    summary_equity_snapshot_ = {};
    summary_equity_snapshot_valid_ = summary_equity_ratios_ready_ = false;
    summary_equity_ratios_.reset();
    if (active_equity_report_mode_ == ReportMode::SUMMARY_ONLY || metrics_streaming_.no_curve) {
        if (sink.enabled)
            throw coded<std::logic_error>(RunFailureCode::report_shape_unsupported,
                {{"shape", "summary_with_sequence_sink"}},
                "summary equity mode conflicts with a sequence sink");
        // SUMMARY_ONLY and a proved streaming attempt share this one held point.
        // Drop a prior FULL run's capacity before any callback can mark.
        std::vector<pf_equity_point_t> held;
        held.reserve(1);
        equity_curve_.points_.swap(held);
        return; // No curve writer, region, file, or sink publication.
    }
    if (!sink.enabled) return;
    trades_.set_history_retirement(sink.trade_history_streamable
        && !detail::strategy_reads_history_by_index(*this));
    // The new run owns these histories. Drop capacity left by a previous
    // sink-off run before callbacks, even if outputs are disabled this time.
    std::vector<uint64_t>().swap(broker_state_hashes_);
    trace_buffer_ = {};
    output_series_ = {};
    std::vector<int64_t>().swap(output_open_ms_);
    std::vector<int64_t>().swap(output_close_ms_);
    output_events_.clear();
    sink.receipt.trades_retained = sink.trade_history_streamable ? 0u : 1u;
    try {
        if (sink.fd >= 0) {
            const BorrowedFdIdentity expected{sink.fd_identity_valid,
                sink.fd_device, sink.fd_inode};
            int error_number = EBADF;
            if (!fd_identity_matches(sink.fd, expected, error_number))
                throw report_sink::WriterError(
                    report_sink::WriterFailure::io,
                    "borrowed report sink descriptor identity changed", error_number);
            const pf_report_sink_fd_v1 descriptor{sizeof(pf_report_sink_fd_v1), 1,
                sink.fd, sink.run_id.c_str()};
            sink.writer = report_sink::make_writer<pf_report_sink_fd_blocks_v1>(descriptor, sink);
        } else {
            const pf_report_sink_v1 descriptor{sizeof(pf_report_sink_v1), 1,
                sink.path.c_str(), sink.run_id.c_str(), sink.scratch_dir.c_str()};
            sink.writer = report_sink::make_writer<pf_report_sink_blocks_v1>(descriptor, sink);
        }
        sink.writer->write_header({outputs_enabled_, trace_enabled_, broker_state_hash_recording_,
                                   outputs_slots_, outputs_constants_});
        pf_selected_window_config_v1 window{};
        const bool selected = NativeExecutionConsumer::selected_window_admitted(*this, &window);
        const auto* consumer = execution_consumer_slot_.ptr
            ? &as_native_consumer(*execution_consumer_slot_.ptr) : nullptr;
        const auto* spec = consumer ? consumer->view().spec : nullptr;
        if (!selected || (spec && spec->report_policy != NativeReportPolicy::HostRecorded)) {
            // The kernel recorder owns only its editable tail in RAM, including
            // when this handle previously retained a full sink-off curve.
            std::vector<pf_equity_point_t>().swap(equity_curve_.points_);
            if (selected) equity_curve_.reserve(kReportSinkHeldEquityPoints);
            sink.equity_scratch =
                std::make_unique<report_sink::ScratchCurveWriter>(sink.scratch_dir);
            if (selected) {
                sink.selected_equity_stream = std::make_unique<report::SelectedReportStream>(
                    window.start_ms, window.end_ms, initial_capital_);
                sink.equity_scratch->append({window.start_ms, initial_capital_, 0.0});
            }
        }
    } catch (const report_sink::WriterError& error) {
        sink.writer.reset();
        throw coded<std::runtime_error>(error.run_failure(), error.what());
    }
}

pf_report_sink_summary_v1 NativeExecutionConsumer::finish_report_sink_summary(
        const BacktestEngine& engine) const {
    if (engine.trades_.base() != closed_trade_prefix_.base
        || (engine.trades_.base() != 0 && !closed_trade_report_))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report summary has no matching sealed prefix");
    // Resume a copy of the original left fold: sealed closed rows, resident
    // closed rows, then one rebuilt terminal row per lot. Never retain rows
    // or change the sealed prefix when a report is read again.
    auto summary = closed_trade_report_ ? closed_trade_report_->summary : ReportTradeSummary{};
    if (summary.value.count_t != static_cast<std::int64_t>(engine.trades_.base()))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report summary count differs from the sealed trade base");
    for (std::size_t index = engine.trades_.base();
         index < engine.trades_.size(); ++index)
        summary.fold(report_trade_row(engine.trades_.shown_at(index)));
    engine.range_end_trades_.visit_marks([&](const Trade& row) {
        summary.fold(report_trade_row(row), engine.range_end_trades_.counted());
    });
    if (!summary.has_trade)
        summary.value.best_trade = summary.value.worst_trade = std::numeric_limits<double>::quiet_NaN();
    return summary.value;
}

void BacktestEngine::finish_report_sink(ReportC* out) const {
    auto& sink = report_sink_state_;
    if (!sink.enabled && !sink.receipt.complete) {
        if (sink.trade_totals_fd >= 0 && out->trades) {
            auto i = trades_.size();
            const auto count = static_cast<std::size_t>(out->trades_len);
            if (count > i)
                internal::ReportTradeRows::visit(out->trades + i, count - i,
                    internal::ReportTradeRows::window(out->trades), [&](const TradeC& row) {
                        write_trade_total(i, range_end_trades_.marked_row(i - trades_.size()), row.pnl);
                        ++i;
                    });
        }
        return;
    }
    try {
        // Partial reports still answer as summaries, but never finish a sink.
        // The row/capture gates in fill_report already reject another attempt's
        // rows and a failed selected/observed generation's presentation.
        const auto* consumer = execution_consumer_slot_.ptr
            ? &as_native_consumer(*execution_consumer_slot_.ptr) : nullptr;
        if (sink.writer && !sink.receipt.complete && last_run_status_ == 0
            && last_error_.empty() && consumer
            && consumer->state_kind() == NativeLifecycleKind::Completed) {
            const auto publish = [&](const pf_equity_point_t& point) {
                sink.writer->write_e(point);
                if (report_replay_state()) write_report_replay_equity(point);
                ++sink.receipt.count_e;
            };
            if (sink.equity_scratch) {
                // Metrics/capture have already staged the presented copy.
                // region() flushes scratch before a trailer can claim success.
                const auto region = sink.equity_scratch->region();
                while (sink.receipt.count_e < region.point_count) {
                    std::array<pf_equity_point_t, 128> block;
                    const auto n = std::min<std::int64_t>(
                        block.size(), region.point_count - sink.receipt.count_e);
                    report_sink::read_scratch_points(region, sink.receipt.count_e, block.data(), n);
                    for (std::int64_t i = 0; i < n; ++i) publish(block[i]);
                }
            } else {
                internal::visit_report_curve(out->equity_curve, out->equity_curve_len,
                    [&](const auto& curve) {
                        for (auto i = sink.receipt.count_e; i < out->equity_curve_len; ++i)
                            publish(curve[i]);
                    });
            }
            const TradeC* open_rows = out->trades;
            int open_count = out->trades_len;
            NativeExecutionConsumer::report_sink_open_trades(*this, open_rows, open_count);
            auto summary = report_mode_ != ReportMode::FULL && open_rows == nullptr && open_count == 0
                ? consumer->finish_report_sink_summary(*this)
                : consumer->finish_report_sink_summary(*this, open_rows, open_count,
                      internal::ReportTradeRows::window(open_rows));
            if (summary.count_t != out->total_trades)
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                    "report summary count differs from the report trade count");
            write_report_sink_trades(open_rows, open_count);
            if (outputs_enabled_) {
                write_report_sink_output_row();
                sink.writer->write_k_from([&](std::size_t i) { return output_constants_[i]; },
                                          outputs_constants_);
                ++sink.receipt.count_k;
            }
            write_report_sink_hashes();
            if (summary.count_t != sink.receipt.count_t)
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                    "report summary count differs from the sink trade count");
            // The last input bar is already complete. A SIGTERM received
            // during report assembly still abandons a whole-record prefix,
            // before any success trailer or complete receipt is published.
            // Keep security diagnostics and scalars on abort; the common
            // cleanup below releases only the sink's sequence arrays.
            if (!NativeExecutionConsumer::abort_before_sink_trailer(
                    const_cast<BacktestEngine&>(*this))) {
                const auto trailer = sink.writer->write_trailer();
                sink.receipt.count_e = trailer.count_e;
                sink.receipt.count_t = trailer.count_t;
                sink.receipt.count_o = trailer.count_o;
                sink.receipt.count_v = trailer.count_v;
                sink.receipt.count_k = trailer.count_k;
                sink.receipt.count_x = trailer.count_x;
                sink.receipt.count_h = trailer.count_h;
                std::memcpy(sink.receipt.sha256_hex, trailer.sha256_hex, sizeof trailer.sha256_hex);
                sink.receipt.reserved[0] = trailer.tables;
                summary.struct_size = sizeof summary;
                summary.version = 1;
                summary.complete = 1;
                for (auto* v : {&summary.best_trade, &summary.worst_trade, &summary.max_drawdown})
                    *v = report::number(*v);
                sink.summary = summary;
                sink.receipt.complete = 1;
            }
        }
    } catch (const report_sink::WriterError& error) {
        sink.writer.reset();
        free_report(out);
        *out = {};
        auto& engine = const_cast<BacktestEngine&>(*this);
        engine.last_run_status_ = 1;
        const auto failure = coded<std::runtime_error>(error.run_failure(), error.what());
        note_run_failure(engine, failure.what(), classify_run_failure(failure));
        throw failure;
    } catch (const std::exception& error) {
        sink.writer.reset();
        free_report(out);
        *out = {};
        auto& engine = const_cast<BacktestEngine&>(*this);
        engine.last_run_status_ = 1;
        note_run_failure(engine, error.what(), classify_run_failure(error));
        throw;
    } catch (...) {
        sink.writer.reset();
        free_report(out);
        *out = {};
        const_cast<BacktestEngine&>(*this).last_run_status_ = 1;
        throw;
    }
    internal::ReportTradeRows::release(out->trades);
    internal::ReportArray<pf_equity_point_t>::release(out->equity_curve);
    internal::ReportArray<std::uint64_t>::release(out->broker_state_hash);
    internal::ReportRows<TraceEntryC>::release(out->trace);
    internal::ReportRows<const char*>::release(out->trace_names);
    out->trades = nullptr; out->trades_len = 0;
    out->equity_curve = nullptr; out->equity_curve_len = 0;
    out->broker_state_hash = nullptr; out->broker_state_hash_len = 0;
    out->trace = nullptr; out->trace_len = 0;
    out->trace_names = nullptr; out->trace_names_len = 0;
}

void BacktestEngine::write_report_sink_trades(const TradeC* open_rows, int count) const {
    auto& sink = report_sink_state_;
    const auto closed_count = static_cast<int64_t>(trades_.size());
    // A captured presentation supplies its own open rows; the summary and
    // streamed routes rebuild them from the terminal mark, one at a time.
    // Nothing here keeps a TradeC array for the range-end rows.
    const bool lazy_open_rows = report_mode_ != ReportMode::FULL && open_rows == nullptr;
    const int64_t open_count = lazy_open_rows
        ? static_cast<int64_t>(range_end_trades_.size())
        : static_cast<int64_t>(count);
    const int64_t total = closed_count + open_count;
    const auto window = internal::ReportTradeRows::window(open_rows);
    if (sink.receipt.count_t < static_cast<int64_t>(trades_.base())
        || sink.receipt.count_t > total)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report trade sink cursor is outside the resident window");
    for (int64_t i = sink.receipt.count_t; i < total; ++i) {
        const int64_t open_index = i - closed_count;
        // Value copies, never a pointer into the ledger: the row source owns
        // whatever representation its lane chooses, and a by-value accessor
        // would leave a pointer to a temporary here.
        Trade closed;
        Trade rebuilt;
        const Trade* identity = nullptr;
        TradeC row{};
        if (i < closed_count) {
            closed = presented_closed_trade(static_cast<std::size_t>(i));
            identity = &closed;
            row = report_trade_row(closed);
        } else if (lazy_open_rows) {
            rebuilt = range_end_trades_.row(static_cast<std::size_t>(open_index));
            identity = &rebuilt;
            row = report_trade_row(rebuilt);
        } else {
            // FULL: the presented row's values, with a detached identity from
            // the same terminal mark. Sink emission retains no legacy row.
            rebuilt = range_end_trades_.row(static_cast<std::size_t>(open_index));
            identity = &rebuilt;
            const auto index = static_cast<std::size_t>(open_index);
            row = open_rows[index];
            if (window && ((index + 1) % window == 0 || i + 1 == total)) {
                const auto start = index - index % window;
                internal::ReportTradeRows::drop(open_rows + start, index + 1 - start, true, open_rows);
            }
        }
        pf_trade_t wire{};
        wire.entry_time = row.entry_time;
        wire.exit_time = row.exit_time;
        wire.entry_price = row.entry_price;
        wire.exit_price = row.exit_price;
        wire.pnl = row.pnl;
        wire.pnl_pct = row.pnl_pct;
        wire.is_long = row.is_long;
        wire.max_runup = row.max_runup;
        wire.max_drawdown = row.max_drawdown;
        wire.qty = row.qty;
        wire.commission = row.commission;
        wire.entry_bar_index = row.entry_bar_index;
        wire.exit_bar_index = row.exit_bar_index;
        wire.open_at_end = row.open_at_end;
        wire.entry_commission = row.entry_commission;
        sink.writer->write_t(i + INT64_C(1), wire, identity->entry_incarnation,
            classify_report_close_cause(*identity), identity->entry_id,
            identity->exit_id, identity->exit_comment);
        write_trade_total(static_cast<std::size_t>(i), *identity, row.pnl);
        if (report_replay_state())
            write_report_replay_trade(static_cast<std::size_t>(i), i >= closed_count);
        ++sink.receipt.count_t;
    }
}

void StrategyReport::stage_report_sink_equity_point(const pf_equity_point_t& point) const {
    auto& sink = report_sink_state_;
    if (sink.equity_tail_stored) {
        sink.equity_scratch->replace_last(point);
    } else {
        sink.equity_scratch->append(point);
        sink.equity_tail_stored = true;
    }
}

void BacktestEngine::stage_report_sink_equity_tail(const ReportC* out) const {
    auto& sink = report_sink_state_;
    if (!sink.equity_scratch || !last_equity_point()) return;
    try {
        if (!out->equity_curve || out->equity_curve_len != 1)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "ordinary sink presentation lost its held equity point");
        stage_report_sink_equity_point(out->equity_curve[0]);
        sink.equity_scratch->flush();
    } catch (const std::exception& error) {
        sink.writer.reset();
        auto& engine = const_cast<BacktestEngine&>(*this);
        engine.last_run_status_ = 1;
        note_run_failure(engine, error.what(), classify_run_failure(error));
        throw;
    }
}

void BacktestEngine::compute_report_sink_metrics(ReportC* out,
                                                std::int64_t equity_count,
                                                CacheCapacity equity_capacity) const {
    try {
        const auto region = report_sink_state_.equity_scratch->region();
        if (region.point_count != equity_count)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "ordinary sink metric curve differs from its captured point count");
        compute_report_sink_trade_metrics(out, out->trades, out->trades_len);
        const report_sink::ScratchCurveWindow curve(region, equity_capacity);
        const auto extremes = equity_extremes();
        out->metrics.equity = metrics::compute_equity_stats(
            curve, equity_count, initial_capital_, chart_timezone_, first_bar_open_,
            current_bar_.close, bars_in_market_, out->net_profit, equity_count,
            report_every_look() ? &extremes : nullptr, closing_equity(), first_fill());
        observe_metrics_curve_v1(curve, equity_count, &out->metrics.equity);
    } catch (const std::exception& error) {
        report_sink_state_.writer.reset();
        auto& engine = const_cast<BacktestEngine&>(*this);
        engine.last_run_status_ = 1;
        note_run_failure(engine, error.what(), classify_run_failure(error));
        throw;
    }
}

void BacktestEngine::fill_report_sink_metrics_section(ReportC* out) const {
    try {
        const auto* held = last_equity_point();
        out->equity_curve_len = held ? 1 : 0;
        internal::ReportArray<pf_equity_point_t> rows(out->equity_curve_len,
            NativeExecutionConsumer::bound(*this).row_stores().bytes,
            report_scratch_directory(), scratch_io_policy_for_run());
        if (held) rows.append(*held);
        out->equity_curve = rows.finish();
        present_report_equity_tail(out);
        stage_report_sink_equity_tail(out);
        compute_report_sink_metrics(out, report_sink_state_.equity_scratch->size(),
                                    cache_policy_for_run().equity_curve_pages);
    } catch (...) {
        free_report(out);
        *out = {};
        throw;
    }
}

// Callback-time writes use the same failure codes as begin/fill. The writer
// poisons itself on any failed record, so no later read can add a trailer.
template<class Write>
void BacktestEngine::report_sink_record(Write write) const {
    try {
        write();
    } catch (const report_sink::WriterError& error) {
        const auto failure = coded<std::runtime_error>(error.run_failure(), error.what());
        auto& engine = const_cast<BacktestEngine&>(*this);
        engine.last_run_status_ = 1;
        note_run_failure(engine, failure.what(), classify_run_failure(failure));
        throw failure;
    }
}

bool BacktestEngine::stream_report_sink_trace(const std::string& name,
                                              const TraceEntryC& entry) {
    auto& sink = report_sink_state_;
    if (!sink.writer || sink.receipt.complete) return false;
    // The X record carries the name text itself; name_id is report-array
    // provenance and this streaming path keeps no resident name table (R16).
    // The caller's name view outlives the write.
    const pf_trace_entry_t wire{entry.timestamp, entry.bar_index, 0, entry.value};
    report_sink_record([&] {
        sink.writer->write_x(wire, name);
        ++sink.receipt.count_x;
    });
    return true;
}

void BacktestEngine::reset_report_sink_outputs() {
    auto& sink = report_sink_state_;
    if (sink.writer && !sink.receipt.complete && output_host_running()
        && (sink.receipt.count_o != 0 || sink.receipt.count_v != 0))
        refuse_output("cannot restart output recording after rows were written to the sink");
    sink.output_base = 0;
}

std::int64_t BacktestEngine::report_sink_output_row() const {
    return report_sink_state_.output_base + output_bars_len() - 1;
}

void BacktestEngine::write_report_sink_events() const {
    auto& sink = report_sink_state_;
    if (!sink.writer || sink.receipt.complete) return;
    report_sink_record([&] {
        for (int i = 0; i < output_events_len(); ++i) {
            OutputEvent event;
            std::string_view message;
            output_event_view(i,event,message);
            pf_output_event_v1_t wire{};
            wire.struct_version = 1;
            wire.size = sizeof wire;
            wire.sequence = event.sequence;
            wire.output_index = event.output_index;
            wire.bar_index = event.bar_index;
            wire.bar_open_ms = event.bar_open_ms;
            wire.bar_close_ms = event.bar_close_ms;
            wire.ordinal_in_bar = event.ordinal_in_bar;
            wire.phase = event.phase;
            wire.confirmed = event.confirmed;
            wire.value = event.value;
            wire.message_hash64 = event.message_hash64;
            wire.message = event.has_message ? message.data() : nullptr;
            sink.writer->write_v(wire, message);
            ++sink.receipt.count_v;
            fold_event_leaf(sequence_witness_.events, event, message);
        }
    });
}

void BacktestEngine::write_report_sink_output_row() const {
    auto& sink = report_sink_state_;
    if (!sink.writer || sink.receipt.complete || output_open_ms_.empty()) return;
    report_sink_record([&] {
        sink.writer->write_o_from(sink.output_base, output_open_ms_.back(), output_close_ms_.back(),
                                  [&](std::size_t i) { return output_series_[i]; }, outputs_slots_);
        ++sink.receipt.count_o;
        fold_row_leaf(sequence_witness_.rows, sink.output_base, output_open_ms_.back(),
                      output_close_ms_.back(), output_series_, outputs_slots_);
        write_report_sink_events();
    });
}

void BacktestEngine::retire_report_sink_output_row() {
    auto& sink = report_sink_state_;
    if (!sink.writer || sink.receipt.complete || output_open_ms_.empty()) return;
    // Only a newer open retires the row. Equal opens still run the existing
    // value/event rollback and reissue that row's original event sequences.
    write_report_sink_output_row();
    ++sink.output_base;
    output_series_.clear();
    output_open_ms_.clear();
    output_close_ms_.clear();
    output_events_.clear();
}

void BacktestEngine::write_report_sink_hashes() const {
    auto& sink = report_sink_state_;
    if (!sink.writer || sink.receipt.complete) return;
    // The witness covers exactly the leaves this call writes, in order, and a
    // repeated call after fill_report's fold adds nothing twice.
    fold_pending_hashes_into_witness();
    report_sink_record([&] {
        const auto hashes = NativeExecutionConsumer::bound(*this).row_stores().hashes.view(broker_state_hashes_);
        hashes.visit(0, hashes.size(), [&](std::uint64_t hash) {
            sink.writer->write_h(hash);
            ++sink.receipt.count_h;
        });
    });
}

void BacktestEngine::retire_report_sink_hashes() {
    auto& sink = report_sink_state_;
    if (sink.writer && !sink.receipt.complete) {
        // The previous point is now final, including any Pine terminal
        // rewrite. Its successor is appended by the existing native or
        // marking-host path.
        write_report_sink_hashes();
        broker_state_hashes_.clear();
        NativeExecutionConsumer::bound(*this).row_stores().hashes.clear();
        sequence_hash_folded_ = 0;
        sequence_hash_folded_leaf_ = 0;
        return;
    }
    if (!sink.writer && optional_report_mode_ == report_sequence::ReportMode::SummaryOnly) {
        // No stream requested: fold the finalized leaf into the ordered
        // witness and retire it, so the recorded vector stays one leaf deep.
        fold_pending_hashes_into_witness();
        broker_state_hashes_.clear();
        NativeExecutionConsumer::bound(*this).row_stores().hashes.clear();
        sequence_hash_folded_ = 0;
        sequence_hash_folded_leaf_ = 0;
    }
}

// ---------------------------------------------------------------------------
// Fixed ordered witnesses.
//
// Every fold below is over the record's semantic fields, in record order, on
// an explicit little-endian byte spelling. Nothing here reads the report mode
// or an array, so the same run folds the same digest whether the sequence was
// streamed to a sink or consumed as a summary. The witnesses are the only
// state the summary mode adds; each is O(1).
namespace {

// FNV-1a's prime over an explicit little-endian spelling. The digest starts at
// zero because a witness is an opaque ordered equality check, not a hash of
// independent bytes.
constexpr std::uint64_t kSequenceDigestPrime = 1099511628211ULL;

void sequence_fold_byte(std::uint64_t& digest, std::uint8_t byte) {
    digest ^= byte;
    digest *= kSequenceDigestPrime;
}

void sequence_fold_u64(std::uint64_t& digest, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8)
        sequence_fold_byte(digest, static_cast<std::uint8_t>(value >> shift));
}

std::uint64_t sequence_unfold_u64(std::uint64_t digest, std::uint64_t value) {
    // The FNV prime is odd, so multiplication by it is invertible modulo
    // 2^64. Six Newton steps produce its exact modular inverse.
    std::uint64_t inverse = 1;
    for (int step = 0; step < 6; ++step)
        inverse *= 2 - kSequenceDigestPrime * inverse;
    for (int shift = 56; shift >= 0; shift -= 8) {
        digest *= inverse;
        digest ^= static_cast<std::uint8_t>(value >> shift);
    }
    return digest;
}

void sequence_fold_i64(std::uint64_t& digest, std::int64_t value) {
    sequence_fold_u64(digest, static_cast<std::uint64_t>(value));
}

void sequence_fold_u32(std::uint64_t& digest, std::uint32_t value) {
    sequence_fold_u64(digest, value);
}

void sequence_fold_i32(std::uint64_t& digest, std::int32_t value) {
    sequence_fold_u64(digest, static_cast<std::uint32_t>(value));
}

void sequence_fold_f64(std::uint64_t& digest, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    sequence_fold_u64(digest, bits);
}

void sequence_fold_text(std::uint64_t& digest, std::string_view text) {
    sequence_fold_u64(digest, static_cast<std::uint64_t>(text.size()));
    for (const unsigned char byte : text) sequence_fold_byte(digest, byte);
}

}  // namespace

void StrategyReport::reset_optional_sequence_witness() {
    sequence_witness_ = report_sequence::OptionalSequenceSummary{};
    sequence_hash_folded_ = 0;
    sequence_hash_folded_leaf_ = 0;
    sequence_row_folded_ = false;
    output_row_witness_base_ = report_sequence::SequenceWitness{};
    output_event_row_witness_ = report_sequence::SequenceWitness{};
}

void BacktestEngine::fold_hash_leaf(report_sequence::SequenceWitness& witness,
                                    std::uint64_t hash) {
    ++witness.count;
    sequence_fold_u64(witness.digest, hash);
}

void BacktestEngine::fold_trace_leaf(report_sequence::SequenceWitness& witness,
                                     std::int64_t timestamp, std::int32_t bar_index,
                                     const std::string& name, double value) {
    ++witness.count;
    sequence_fold_i64(witness.digest, timestamp);
    sequence_fold_i32(witness.digest, bar_index);
    sequence_fold_text(witness.digest, name);
    sequence_fold_f64(witness.digest, value);
}

void BacktestEngine::fold_row_leaf(report_sequence::SequenceWitness& witness,
                                   std::int64_t row, std::int64_t open_ms,
                                   std::int64_t close_ms, const detail::OutputColumn<double>& values,
                                   std::int64_t count) {
    ++witness.count;
    sequence_fold_i64(witness.digest, row);
    sequence_fold_i64(witness.digest, open_ms);
    sequence_fold_i64(witness.digest, close_ms);
    sequence_fold_i64(witness.digest, count);
    for (std::int64_t i = 0; i < count; ++i)
        sequence_fold_f64(witness.digest, values[i]);
}

void BacktestEngine::fold_event_leaf(report_sequence::SequenceWitness& witness,
                                     const OutputEvent& event, std::string_view message) {
    ++witness.count;
    sequence_fold_u64(witness.digest, event.sequence);
    sequence_fold_i32(witness.digest, event.output_index);
    sequence_fold_i32(witness.digest, event.bar_index);
    sequence_fold_i64(witness.digest, event.bar_open_ms);
    sequence_fold_i64(witness.digest, event.bar_close_ms);
    sequence_fold_u32(witness.digest, event.ordinal_in_bar);
    sequence_fold_u32(witness.digest, event.phase);
    sequence_fold_u32(witness.digest, event.confirmed);
    sequence_fold_f64(witness.digest, event.value);
    sequence_fold_u64(witness.digest, event.message_hash64);
    sequence_fold_u32(witness.digest, event.has_message ? 1u : 0u);
    if (event.has_message) sequence_fold_text(witness.digest, message);
}

void BacktestEngine::prepare_recorded_hash() {
    auto& rows = NativeExecutionConsumer::bound(*this).row_stores();
    rows.hashes.prepare(broker_state_hashes_, rows.bytes, report_scratch_directory(),
                        scratch_io_policy_for_run());
}

void BacktestEngine::fill_recorded_hashes(ReportC* out) const {
    const auto& stores = NativeExecutionConsumer::bound(*this).row_stores();
    const auto hashes = stores.hashes.view(broker_state_hashes_);
    internal::ReportArray<std::uint64_t> rows(hashes.size(), stores.bytes,
        report_scratch_directory(), scratch_io_policy_for_run());
    rows.append_range(hashes, 0, hashes.size());
    out->broker_state_hash = rows.finish();
    out->broker_state_hash_len = static_cast<std::int64_t>(hashes.size());
}

void BacktestEngine::fold_pending_hashes_into_witness() const {
    const auto hashes = NativeExecutionConsumer::bound(*this).row_stores().hashes.view(broker_state_hashes_);
    if (sequence_hash_folded_ != 0
        && sequence_hash_folded_ <= hashes.size()) {
        const auto current = hashes[sequence_hash_folded_ - 1];
        if (sequence_hash_folded_leaf_ != current) {
            sequence_witness_.hashes.digest =
                sequence_unfold_u64(sequence_witness_.hashes.digest, sequence_hash_folded_leaf_);
            --sequence_witness_.hashes.count;
            fold_hash_leaf(sequence_witness_.hashes, current);
            sequence_hash_folded_leaf_ = current;
        }
    }
    if (sequence_hash_folded_ < hashes.size())
        hashes.visit(sequence_hash_folded_, hashes.size() - sequence_hash_folded_,
            [&](std::uint64_t hash) { fold_hash_leaf(sequence_witness_.hashes, hash); });
    sequence_hash_folded_ = hashes.size();
    sequence_hash_folded_leaf_ = broker_state_hashes_.empty() ? 0 : broker_state_hashes_.back();
}

void BacktestEngine::fold_current_output_row_witness() const {
    if (optional_report_mode_ != report_sequence::ReportMode::SummaryOnly
        || report_sink_state_.writer || output_open_ms_.empty() || sequence_row_folded_) {
        return;
    }
    fold_row_leaf(sequence_witness_.rows,
                  static_cast<std::int64_t>(sequence_witness_.rows.count),
                  output_open_ms_.back(), output_close_ms_.back(),
                  output_series_,
                  static_cast<std::int64_t>(outputs_slots_));
    sequence_row_folded_ = true;
}

void BacktestEngine::finalize_summary_output_row() {
    if (optional_report_mode_ != report_sequence::ReportMode::SummaryOnly
        || report_sink_state_.writer) {
        return;
    }
    fold_current_output_row_witness();
    // Discarding the resident row must preserve the next event's global row.
    report_sink_state_.output_base += static_cast<std::int64_t>(output_open_ms_.size());
    output_series_.clear();
    output_open_ms_.clear();
    output_close_ms_.clear();
    output_events_.clear();
    sequence_row_folded_ = false;
}

int BacktestEngine::set_optional_report_mode(report_sequence::ReportMode mode) {
    // A mode is run configuration: it cannot change under a live run, stream
    // or sink generation, and it starts a fresh witness.
    if (report_sink_setter_status() != 0) return -1;
    optional_report_mode_ = mode;
    reset_optional_sequence_witness();
    return 0;
}

report_sequence::OptionalSequenceSummary BacktestEngine::optional_sequence_summary() const {
    fold_pending_hashes_into_witness();
    fold_current_output_row_witness();
    return sequence_witness_;
}

} // namespace pineforge

// Selected report reads share these folds for the array and
// scratch sources. Formulae, return generation and floating-point order live
// in metrics::compute_equity_stats; this boundary supplies the selected facts.
namespace pineforge::internal {
namespace {

template<class PointSource>
void selected_report_metrics(
        pf_metrics_t& result, const TradeC* trades, int trades_len,
        const PointSource& curve, std::int64_t equity_len,
        double net_profit, double initial_capital, const std::string& chart_timezone,
        double first_window_open, double last_window_close,
        std::int64_t bars_in_market, std::int64_t observation_count,
        const metrics::EquityExtremes* path, std::size_t trade_window = 0,
        const double* closing_equity = nullptr, const metrics::FirstFill* fill = nullptr,
        bool count_open_rows = true,
        order_action::Arithmetic how = order_action::Arithmetic::Plain) {
    // The anchor always exists, including M=0. Presentation may shorten the
    // published curve, but cannot change either of these captured counts.
    if (equity_len <= 0 || curve.size() < equity_len
        || observation_count != equity_len - 1)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "native selected report: invalid metric curve counts");
    pf_metrics_t computed{};
    fold_trade_rows(computed, trades, trades_len, initial_capital, trade_window, count_open_rows, how);
    computed.equity = metrics::compute_equity_stats<PointSource>(
        curve, equity_len, initial_capital, chart_timezone,
        first_window_open, last_window_close, bars_in_market, net_profit,
        observation_count, path, closing_equity, fill);
    result = computed;
}

}  // namespace

void compute_selected_report_metrics(
        pf_metrics_t& result, const TradeC* trades, int trades_len,
        const metrics::ArrayCurve& curve, std::int64_t equity_len,
        double net_profit, double initial_capital, const std::string& chart_timezone,
        double first_window_open, double last_window_close,
        std::int64_t bars_in_market, std::int64_t observation_count,
        const metrics::EquityExtremes* path) {
    selected_report_metrics(result, trades, trades_len, curve, equity_len,
                            net_profit, initial_capital, chart_timezone,
                            first_window_open, last_window_close,
                            bars_in_market, observation_count, path);
}

void compute_selected_report_metrics(
        pf_metrics_t& result, const TradeC* trades, int trades_len,
        const metrics::SpillCurve& curve, std::int64_t equity_len,
        double net_profit, double initial_capital, const std::string& chart_timezone,
        double first_window_open, double last_window_close,
        std::int64_t bars_in_market, std::int64_t observation_count,
        const metrics::EquityExtremes* path, std::size_t trade_window,
        const double* closing_equity, const metrics::FirstFill* fill, bool count_open_rows,
        order_action::Arithmetic how) {
    selected_report_metrics(result, trades, trades_len, curve, equity_len,
                            net_profit, initial_capital, chart_timezone,
                            first_window_open, last_window_close,
                            bars_in_market, observation_count, path, trade_window, closing_equity, fill,
                            count_open_rows, how);
}

}  // namespace pineforge::internal


// ---------------------------------------------------------------------------
// The terminal range-end row source and the versioned
// report envelope. Appended at the end of the file, after every function the
// file held before.
namespace pineforge {

struct OpenReportRowSource::OwnedExcursions {
    struct Mark {
        std::uint64_t incarnation;
        ClosedLotExcursion excursion;
        double sampled_max_runup_pct, sampled_max_drawdown_pct;
    };
    detail::ScratchSequence<Mark> values;
};
std::uint64_t NativeExecutionConsumer::lot_marks_bytes() noexcept {
    return sizeof(OpenReportRowSource::OwnedExcursions);
}

struct OpenReportRowSource::Synthetic {
    TradeLedger ledger;
    internal::ProfitSums sums;
    explicit Synthetic(std::size_t bytes) { ledger.set_ledger_cache_max_bytes(bytes); }
};
void OpenReportRowSource::set_trade_view_cache_bytes(std::size_t bytes) {
    if (count_) throw std::logic_error("trade view policy changed after use");
    view_bytes_ = bytes;
}
void OpenReportRowSource::push_back(const Trade& row) {
    if (!synthetic_) synthetic_ = std::make_shared<Synthetic>(view_bytes_);
    else if (!synthetic_.unique()) synthetic_ = std::make_shared<Synthetic>(*synthetic_);
    synthetic_->ledger.push_back(row);
    synthetic_->sums.add(row.pnl);
    count_ = synthetic_->ledger.size();
}
double OpenReportRowSource::pnl() const noexcept {
    return synthetic_ ? synthetic_->sums.net() : pnl_;
}
std::size_t OpenReportRowSource::synthetic_cache_bytes() const {
    return synthetic_ ? synthetic_->ledger.cache_resident_bytes() - TradeLedger::resident_cache_bytes(0) : 0;
}

// A terminal mark replaces the previous generation wholesale, exactly as the
// row vector's clear + append did. Retained C-accessor rows belong to the
// replaced generation and are dropped with it.
void OpenReportRowSource::clear() noexcept {
    present_ = false;
    was_long_ = false;
    counted_ = true;
    mark_price_ = 0.0;
    mark_time_ms_ = 0;
    interval_index_ = 0;
    account_fx_ = 1.0;
    entry_fees_ = 0.0;
    count_ = 0;
    pnl_ = 0.0;
    excursions_.reset();
    materialized_.clear();
    synthetic_.reset();
}

void OpenReportRowSource::release() noexcept {
    excursions_.reset();
    materialized_.clear();
    // Keep the report count even for synthetic rows, without retaining
    // their contents. The engine's report row accessors now refuse.
    count_ = size();
    pnl_ = pnl();
    present_ = true;
    synthetic_.reset();
}

void OpenReportRowSource::begin(
        double mark_price, std::int64_t mark_time_ms, int interval_index,
        double account_fx, bool was_long, std::size_t count, bool counted) {
    auto previous = std::move(excursions_);
    clear();
    counted_ = counted;
    if (count == 0) return;
    if (!owner_ || count > owner_->pyramid_entries_.size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "range-end mark exceeds the open book");
    was_long_ = was_long;
    mark_price_ = mark_price;
    mark_time_ms_ = mark_time_ms;
    interval_index_ = interval_index;
    account_fx_ = account_fx;
    // Freeze the fee sum once for every reader of this mark.
    entry_fees_ = owner_->paid_entry_fees();
    auto excursions = previous.use_count() == 1
        ? std::const_pointer_cast<OwnedExcursions>(previous)
        : std::make_shared<OwnedExcursions>();
    excursions->values.clear();
    excursions->values.set_directory(owner_->trades_.scratch_directory());
    internal::ProfitSums marked;
    marked.how = owner_->arithmetic();
    for (std::size_t index = 0; index < count; ++index) {
        const Trade built = build_row(index, true);
        excursions->values.push_back({built.entry_incarnation, {built.max_runup, built.max_drawdown},
                                      built.sampled_max_runup_pct, built.sampled_max_drawdown_pct});
        marked.add(built.pnl);
    }
    // Publish only the complete, validated generation. A callback, row guard
    // or scratch failure leaves no terminal row addressable and no row PnL.
    excursions_ = std::move(excursions);
    pnl_ = marked.net();
    count_ = count;
    present_ = true;
}

// The lots come as a fill has cut them. The book has already closed up behind those that are gone.
void OpenReportRowSource::retain_survivors(const detail::StagedLot* lots, std::size_t count) {
    if (!excursions_) return;
    if (owner_->pyramid_entries_.empty()) return clear();

    // Settlement preserves book order. The old slot distinguishes even
    // fragments of one opening, and later openings have no mark yet.
    auto kept = std::make_shared<OwnedExcursions>();
    kept->values.set_directory(owner_->trades_.scratch_directory());
    double fees = 0;
    std::size_t cut = 0, place = 0;
    for (std::size_t slot = 0; slot < count_; ++slot) {
        if (cut < count && lots[cut].index == slot && lots[cut++].qty == 0) continue;
        kept->values.push_back(excursions_->values[slot]);
        fees += owner_->open_entry_commission(owner_->pyramid_entries_[place++]);
    }
    if (!place) return clear();
    materialized_.clear();
    excursions_ = std::move(kept);
    count_ = excursions_->values.size();
    entry_fees_ = owner_->losses_hold_open_fees() ? owner_->open_entry_fee_total_ : fees;
    internal::ProfitSums marked;
    marked.how = owner_->arithmetic();
    visit_marks([&](const Trade& row) { marked.add(row.pnl); });
    pnl_ = marked.net();
}

// The exact row the range-end append used to push: the same non-mutating
// builder, the same context fields and the same open_at_end mark. Only the
// storage changed; every field, including the four identity strings, is
// rebuilt from the lot, the frozen terminal mark and any retained host answer.
Trade OpenReportRowSource::marked_row(std::size_t index) const {
    if (!present_) {
        if (!synthetic_ || index >= count_)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "range-end report row index is outside the seeded rows");
        return synthetic_->ledger.read(index);
    }
    if (owner_ == nullptr || index >= count_)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "range-end report row index is outside the terminal mark");
    return build_row(index, false);
}

Trade OpenReportRowSource::row(std::size_t index) const {
    if (!present_ || index >= count_) return marked_row(index);
    auto trade = owner_->presented_closed_trade(owner_->trades_.size() + index);
    // The arrays apply their own presentation. Keep the mark's physical indices.
    trade.entry_bar_index = owner_->pyramid_entries_[index].entry_bar_index;
    trade.exit_bar_index = interval_index_;
    return trade;
}

Trade OpenReportRowSource::build_row(
        std::size_t index, bool consult_excursion_hook) const {
    if (owner_ == nullptr)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "range-end report row has no owner");
    const BacktestEngine& engine = *owner_;
    if (index >= engine.pyramid_entries_.size())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "range-end report lot was retired after its terminal mark");
    const PyramidEntry& lot = engine.pyramid_entries_[index];
    execution::PhysicalExecutionContext context;
    context.effective_time_ms = mark_time_ms_;
    context.interval_index = interval_index_;
    context.account_fx = account_fx_;
    OwnedExcursions::Mark retained{};
    if (excursions_) {
        retained = excursions_->values[index];
        if (retained.incarnation != lot.entry_incarnation)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "range-end mark belongs to another opening");
    }
    Trade built = engine.build_close_trade_with_costs(
        lot, lot.qty, mark_price_, was_long_,
        engine.allocated_entry_commission(lot, lot.qty),
        engine.calc_commission_at(mark_price_, lot.qty, account_fx_), context,
        excursions_ ? &retained.excursion : nullptr, consult_excursion_hook);
    if (excursions_) {
        built.sampled_max_runup_pct = retained.sampled_max_runup_pct;
        built.sampled_max_drawdown_pct = retained.sampled_max_drawdown_pct;
    }
    built.open_at_end = true;
    // Profit and return allow for an exit at the mark. A row that counts like
    // a close shows both fees, any other only the entry fee, the one paid.
    if (!counted_) built.commission = built.entry_commission;
    built.cumulative_pnl = engine.total_at_mark(built.pnl);
    return built;
}

void BacktestEngine::present_report_entry_comment(Trade& trade) const {
    if (!trade.entry_comment.empty()) return;
    // A blank comment takes its default from the displayed entry.
    PyramidEntry entry{};
    entry.entry_id.swap(trade.entry_id);
    source_stream_entry_comment(entry, trade.entry_comment);
    entry.entry_id.swap(trade.entry_id);
}

// Build only the requested row; the C getters own separate text slots.
const Trade& OpenReportRowSource::materialize(std::size_t index) const {
    auto trade = row(index);
    if (present_) owner_->present_report_entry_comment(trade);
    if (materialized_.empty()) materialized_.emplace_back(std::move(trade));
    else materialized_.front() = detail::TradeSlot(std::move(trade));
    return materialized_.front().row;
}

bool NativeExecutionConsumer::report_capture_needs_sink(
        const BacktestEngine& engine, bool include_pending) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (!consumer) return false;
    const auto& epoch = consumer->selected_epoch_;
    return epoch.admitted_selected || epoch.phase_observed
        || (include_pending && (epoch.window_configured || epoch.observer_registered));
}

int BacktestEngine::set_report_mode_v1(ReportMode mode) {
    switch (mode) {
        case ReportMode::FULL:
        case ReportMode::SUMMARY_ONLY:
        case ReportMode::STREAMED:
            break;
        default:
            // Unknown words are invalid, never aliases for FULL.
            return PF_REPORT_MODE_INVALID;
    }
    // A live execution, dispatch or stream owns the report configuration.
    if (report_sink_setter_status() != 0) return PF_REPORT_MODE_BUSY;
    const bool sink = report_sink_state_.enabled;
    if (mode == ReportMode::FULL && sink) return PF_REPORT_MODE_CONFLICT;
    if (mode == ReportMode::SUMMARY_ONLY && sink) return PF_REPORT_MODE_CONFLICT;
    if (mode == ReportMode::STREAMED && !sink) return PF_REPORT_MODE_CONFLICT;
    if (mode == ReportMode::SUMMARY_ONLY
        && NativeExecutionConsumer::report_capture_needs_sink(*this))
        return PF_REPORT_MODE_REPLAY_UNAVAILABLE;
    // A whole-array presenter cannot certify omitted or external rows without
    // an exact bounded-state adapter. Refuse before changing configuration.
    if (mode != ReportMode::FULL && !report_presenter_supports_non_full())
        return mode == ReportMode::SUMMARY_ONLY
            ? PF_REPORT_MODE_REPLAY_UNAVAILABLE : PF_REPORT_MODE_CONFLICT;
    report_mode_ = mode;
    return PF_REPORT_MODE_ACCEPTED;
}

namespace {

// One sequence's logical count and capture policy. Disabled optional sources
// carry zero in all three fields; a captured empty sequence keeps captured=1.
pf_report_sequence_v1 report_sequence_v1(std::int64_t logical_count,
                                         bool enabled, bool omitted, bool streamed) {
    pf_report_sequence_v1 sequence{};
    if (!enabled) return sequence;
    sequence.logical_count = logical_count;
    // Omitted resident history is uncaptured unless the sink still emits it.
    // A captured empty sequence still reports captured=1.
    sequence.captured = omitted && !streamed ? 0u : 1u;
    sequence.external = streamed ? 1u : 0u;
    return sequence;
}

}  // namespace

int BacktestEngine::fill_report_envelope_v1(ReportEnvelopeV1* out) const {
    if (out == nullptr || out->metadata.struct_size != sizeof(pf_report_metadata_v1)
        || out->metadata.version != PF_REPORT_ENVELOPE_VERSION)
        return PF_REPORT_MODE_INVALID;
    // Filling over an unfreed payload would lose its owner.
    const ReportC& existing = out->report;
    if (existing.trades != nullptr || existing.trades_len != 0
        || existing.security_diag != nullptr || existing.security_diag_len != 0
        || existing.trace != nullptr || existing.trace_len != 0
        || existing.trace_names != nullptr || existing.trace_names_len != 0
        || existing.equity_curve != nullptr || existing.equity_curve_len != 0
        || existing.broker_state_hash != nullptr || existing.broker_state_hash_len != 0)
        return PF_REPORT_MODE_INVALID;
    // A successful read reports a frozen generation; a live attempt refuses.
    if (report_sink_setter_status() != 0) return PF_REPORT_MODE_BUSY;
    // The capture policy and the configured sink must still agree; a sink
    // removed or installed after the setter makes the shape ambiguous.
    const bool sink_enabled = report_sink_state_.enabled || report_sink_state_.receipt.complete;
    if ((report_mode_ == ReportMode::FULL && sink_enabled)
        || (report_mode_ == ReportMode::SUMMARY_ONLY && sink_enabled)
        || (report_mode_ == ReportMode::STREAMED && !sink_enabled))
        return PF_REPORT_MODE_CONFLICT;
    // Pending windows/observers configure the next run; this read judges
    // only the admitted capture of the generation whose report it returns.
    if (report_mode_ == ReportMode::SUMMARY_ONLY
        && NativeExecutionConsumer::report_capture_needs_sink(*this, false))
        return PF_REPORT_MODE_REPLAY_UNAVAILABLE;

    ReportEnvelopeV1 local{};
    local.metadata.struct_size = sizeof(pf_report_metadata_v1);
    local.metadata.version = PF_REPORT_ENVELOPE_VERSION;
    local.metadata.mode = static_cast<pf_report_mode_v1_t>(report_mode_);
    local.report = ReportC{};
    try {
        fill_report(&local.report);
    } catch (...) {
        free_report(&local.report);
        throw;
    }

    const bool streamed = report_mode_ == ReportMode::STREAMED;
    const bool summary = report_mode_ == ReportMode::SUMMARY_ONLY;
    const bool current = NativeExecutionConsumer::rows_are_current(*this);
    const auto sequence = [current, summary, streamed](std::int64_t count, bool enabled,
                                                      bool omitted = false) {
        return report_sequence_v1(current ? count : 0, enabled, summary || omitted, streamed);
    };
    const auto& sink = report_sink_state_;
    // Before completion a retired row is counted at the cursor and a pending
    // one where it lives. The trailer includes the held row/event/hash too;
    // their still-resident buffers must not be counted again after finish.
    // Selected capture transfers scratch ownership before this read. A
    // completed receipt remains authoritative; without a sink the equity
    // recorder exposes its logical count even when only its tail is resident.
    std::int64_t equity_count = sink.receipt.complete ? sink.receipt.count_e
        : sink.equity_scratch ? sink.equity_scratch->size() : equity_logical_point_count();
    if (local.report.equity_curve_len > equity_count)
        equity_count = local.report.equity_curve_len;
    const bool optional_summary =
        optional_report_mode_ == report_sequence::ReportMode::SummaryOnly;
    const auto witness = current && optional_summary ? optional_sequence_summary()
        : report_sequence::OptionalSequenceSummary{};
    const std::int64_t trace_count = optional_summary
        ? static_cast<std::int64_t>(witness.traces.count)
        : sink.receipt.count_x + static_cast<std::int64_t>(trace_buffer_.size());
    const std::int64_t output_rows = optional_summary
        ? static_cast<std::int64_t>(witness.rows.count)
        : sink.receipt.count_o + (sink.receipt.complete ? 0
            : output_bars_len());
    const std::int64_t output_events = optional_summary
        ? static_cast<std::int64_t>(witness.events.count)
        : sink.receipt.count_v + (sink.receipt.complete ? 0
            : static_cast<std::int64_t>(output_events_.size()));
    const std::int64_t hash_count = broker_state_hash_recording_
        ? (optional_summary ? static_cast<std::int64_t>(witness.hashes.count)
            : sink.receipt.count_h + (sink.receipt.complete ? 0
                : static_cast<std::int64_t>(NativeExecutionConsumer::bound(*this)
                    .row_stores().hashes.view(broker_state_hashes_).size())))
        : 0;

    local.metadata.trades = sequence(local.report.total_trades, true);
    local.metadata.equity_curve = sequence(
        equity_count, equity_count > 0 || sink.equity_scratch != nullptr,
        active_equity_report_mode_ == ReportMode::SUMMARY_ONLY || metrics_streaming_.no_curve);
    local.metadata.broker_state_hash = sequence(
        hash_count, broker_state_hash_recording_, optional_summary);
    local.metadata.trace = sequence(trace_count, trace_enabled_, optional_summary);
    local.metadata.trace_names = sequence(
        static_cast<std::int64_t>(trace_names_.size()), trace_enabled_, optional_summary);
    local.metadata.output_rows = sequence(output_rows, outputs_enabled_, optional_summary);
    local.metadata.output_events = sequence(output_events, outputs_enabled_, optional_summary);

    const auto* consumer = execution_consumer_slot_.ptr && execution_consumer_slot_.native
        ? static_cast<const NativeExecutionConsumer*>(execution_consumer_slot_.ptr.get())
        : nullptr;
    const bool completed = current && last_run_status_ == 0 && last_error_.empty() && consumer
        && consumer->state_kind() == NativeLifecycleKind::Completed
        && ((active_equity_report_mode_ != ReportMode::SUMMARY_ONLY
             && !metrics_streaming_.no_curve) || equity_summary_ratios_ready())
        && (!metrics_streaming_.no_curve
            || metrics_streaming_.receipt.route == metrics::MetricsRatioRouteV1::Streaming);
    local.metadata.complete = completed && (!streamed || sink.receipt.complete) ? 1u : 0u;
    *out = local;
    return PF_REPORT_MODE_ACCEPTED;
}

}  // namespace pineforge

#include <pineforge/checked_settings.hpp>

namespace pineforge {
namespace {
thread_local std::optional<std::int64_t> output_series_default;
thread_local std::optional<std::int64_t> output_series_refused_max;

[[noreturn]] void refuse_series_limit(std::int64_t maximum) {
    output_series_refused_max = maximum;
    refuse_output_limit("too_many_series", "outputs: the series count is at its limit", maximum);
}
}  // namespace

int StrategyOutputs::set_output_series_limit_checked(
        const std::int64_t* maximum, char* error, std::size_t capacity) noexcept {
    return checked_settings::boundary(error, capacity, [&] {
        checked_settings::require(!maximum || *maximum >= 0,
                                  "max output series must not be negative");
        output_series_default = maximum && *maximum > 0
            ? std::optional<std::int64_t>(*maximum) : std::nullopt;
        output_series_refused_max.reset();
    });
}

int StrategyOutputs::output_series_limit_failure(std::int64_t* maximum) noexcept {
    if (!maximum) return -1;
    if (!output_series_refused_max) return 0;
    *maximum = *output_series_refused_max;
    return 1;
}

std::optional<std::int64_t> StrategyOutputs::default_output_series_limit() noexcept {
    return output_series_default;
}
}  // namespace pineforge

// How the report's rows of open lots are saved: their marks are known here only.
#include "save_open_rows.hpp"
