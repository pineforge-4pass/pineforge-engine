/*
 * engine_metrics.cpp — pure metric computations (trade stats + equity
 * stats) consumed by fill_report. Conventions (NaN rules, sign/percent
 * bases, annualization) are pinned in the per-field doxygen of
 * <pineforge/pineforge.h>; docs/pages/report-schema.md summarizes them.
 */
#include <pineforge/metrics_stream.hpp>
#include <pineforge/metrics_fold.hpp>
#include <pineforge/native_calendar.hpp>

#include "report_scratch.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

#include "metrics_month_memo.hpp"
#include "metrics_annualization.hpp"
#include "native_execution_consumer.hpp"
#include "report_value_invalid.hpp"
#include "timezone.hpp"

namespace pineforge {
namespace metrics {

ArrayCurve::ArrayCurve(const pf_equity_point_t* data, std::int64_t point_count)
    : data_(data), point_count_(point_count) {}

std::int64_t ArrayCurve::size() const {
    return point_count_;
}

pf_equity_point_t ArrayCurve::operator[](std::int64_t index) const {
    return data_[index];
}

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
inline bool match(const TradeC& t, TradeFilter f) {
    return f == TradeFilter::ALL || (f == TradeFilter::LONG) == (t.is_long != 0);
}

// (year*12 + month) bucket key for ts in chart tz. Caller hoists ONE
// ScopedTimezone guard around the whole walk — per-point guards are a
// process-global setenv/tzset round trip each (see timezone.hpp). The UTC
// key is detail::month_key_utc below.
inline int64_t month_key_local(int64_t ts_ms) {   // call ONLY under ScopedTimezone
    // Preserve the report's whole-second truncation, including before 1970.
    const time_t secs = static_cast<time_t>(ts_ms / 1000);
    struct tm tb {};
    if (localtime_r(&secs, &tb) == nullptr)
        report::throw_unrepresentable_time("equity_curve.time_ms");
    return (static_cast<int64_t>(tb.tm_year) + 1900) * 12 + tb.tm_mon;
}

// Sharpe/Sortino over a series of simple returns. The series is seen twice in
// the same order: once for the plain left-fold mean/count, then again for the
// variance/downside fold. This preserves the old vector walk's operation order
// without retaining either the month-end values or the returns.
class ReturnRatios {
public:
    void count(double value) {
        sum_ += value;
        ++n_;
    }
    bool enough() const { return n_ >= 2; }
    void center(double rf_period) {
        mean_ = sum_ / (double)n_;
        rf_period_ = rf_period;
    }
    void spread(double value) {
        const double delta = value - mean_;
        var_ += delta * delta;
        const double d = std::min(0.0, value - rf_period_);
        down_ += d * d;
    }
    void finish(double ann, double* sharpe, double* sortino) const {
        const double sd = std::sqrt(var_ / (double)(n_ - 1));
        const double dd = std::sqrt(down_ / (double)n_);
        if (sd > 0.0)
            *sharpe = (mean_ - rf_period_) / sd * ann;
        if (dd > 0.0)
            *sortino = (mean_ - rf_period_) / dd * ann;
    }

private:
    std::size_t n_ = 0;
    double sum_ = 0.0, mean_ = 0.0, rf_period_ = 0.0, var_ = 0.0, down_ = 0.0;
};

template <class Generate>
void sharpe_sortino_generated(Generate generate, double rf_period, double ann,
                              double* sharpe, double* sortino) {
    *sharpe = kNaN;
    *sortino = kNaN;
    ReturnRatios ratios;
    generate([&](double value) { ratios.count(value); });
    if (!ratios.enough()) return;
    ratios.center(rf_period);
    generate([&](double value) { ratios.spread(value); });
    ratios.finish(ann, sharpe, sortino);
}

// One walk over a curve of at least one point, in its order: the equity of
// every point, the simple return of every bar and that of every civil month.
// A month closes at its last point and is compared with the month before it.
// A return whose preceding equity is not positive is skipped. The first month
// only seeds the preceding value, so a one-month curve has no monthly return.
template <class PointSource, class KeyFn, class Equity, class Bar, class Month>
void walk_returns(const PointSource& curve, std::int64_t n, KeyFn key_fn,
                  Equity equity, Bar bar, Month month) {
    const pf_equity_point_t first = curve[0];
    std::int64_t current_key = key_fn(first.time_ms);
    double previous = first.equity; // and the end of the current month so far
    double previous_month_end = 0.0;
    bool have_previous_month = false;
    equity(previous);

    for (std::int64_t i = 1; i < n; ++i) {
        const pf_equity_point_t point = curve[i];
        const std::int64_t key = key_fn(point.time_ms);
        if (key != current_key) {
            if (have_previous_month && previous_month_end > 0.0)
                month(previous / previous_month_end - 1.0);
            previous_month_end = previous;
            have_previous_month = true;
            current_key = key;
        }
        if (previous > 0.0)
            bar(point.equity / previous - 1.0);
        previous = point.equity;
        equity(previous);
    }

    if (have_previous_month && previous_month_end > 0.0)
        month(previous / previous_month_end - 1.0);
}

// Streaming-ratio arithmetic is report-only. No strategy callback, floating
// environment change, shared state, or regrouped downside sum enters it.
// Return bytes are copied through the run-owned positional scratch stream.
namespace streaming_v1 {
constexpr const char* sf = "metrics.equity.sharpe_bar";
constexpr const char* df = "metrics.equity.sortino_bar";

double years(const MetricsExtentV1& extent) {
    if (extent.empty) return 0.0;
    const auto first = extent.first_time_ms, last = extent.last_time_ms;
    const double span = last >= first
        ? static_cast<double>(static_cast<std::uint64_t>(last)
                              - static_cast<std::uint64_t>(first))
        : -static_cast<double>(static_cast<std::uint64_t>(first)
                               - static_cast<std::uint64_t>(last));
    return span / (365.25 * 86400.0 * 1000.0);
}
bool operands(const MetricsExtentV1& extent, double& rf, double& ann) {
    const double span_years = years(extent);
    if (extent.count < 3 || !(span_years > 0.0)) return false;
    const double bars_per_year = static_cast<double>(extent.count - 1) / span_years;
    rf = 0.02 / bars_per_year;
    ann = std::sqrt(bars_per_year);
    return true;
}
void trace(MetricsRatioTraceSinkV1 sink, std::int64_t i, const char* operation,
           const char* field, const char* stage = "bar") {
    if (sink.emit)
        sink.emit(sink.context, {stage, i, operation, nullptr, field, nullptr});
}

// Replay the same operations in the same order as the resident curve.
template<class Generate>
void legacy(Generate generate, const MetricsExtentV1& extent,
            MetricsStreamingResultV1& out, MetricsRatioTraceSinkV1 sink) {
    std::uint64_t m = 0;
    double sum = 0.0, rf = kNaN, ann = kNaN;
    generate([&](double r) {
        trace(sink, static_cast<std::int64_t>(m), "return.first_pass", sf,
              "bar.first_pass");
        sum += r;
        trace(sink, static_cast<std::int64_t>(m), "sum", sf, "bar.first_pass");
        ++m;
    });
    out.receipt.eligible_returns = m;
    if (!operands(extent, rf, ann) || m < 2) return;
    const auto check = [&](double value, std::int64_t i,
                           const char* operation, const char* field) {
        trace(sink, i, operation, field);
        return value;
    };
    {
        check(rf, -1, "rf", sf);
        check(ann, -1, "annualizer", sf);
        check(sum, -1, "sum.final", sf);
        const double mean = check(sum / static_cast<double>(m), -1, "mean", sf);
        std::int64_t i = 0;
        generate([&](double r) {
            check(r, i, "return.second_pass", sf);
            const double delta = check(r - mean, i, "delta", sf);
            out.centered_sum = check(out.centered_sum + delta * delta,
                                     i, "variance.add_square", sf);
            const double d = std::min(0.0, check(r - rf, i, "downside.subtract", df));
            out.downside_sum = check(out.downside_sum + d * d,
                                     i, "downside.add_square", df);
            ++i;
        });
        const double sd = check(std::sqrt(out.centered_sum / static_cast<double>(m - 1)),
                                -1, "sample.sd", sf);
        const double dd = check(std::sqrt(out.downside_sum / static_cast<double>(m)),
                                -1, "downside.sd", df);
        if (sd > 0.0)
            out.sharpe_bar = check((mean - rf) / sd * ann, -1, "sharpe", sf);
        if (dd > 0.0)
            out.sortino_bar = check((mean - rf) / dd * ann, -1, "sortino", df);
    }
}

// The metric route stores only the binary64 return values. One pending batch
// is both the append buffer and the readback window; no return cache or
// numerical certificate is retained in the fold state.
class PackedReturnStream {
public:
    static constexpr std::size_t kBatchDoubles =
        report_sink::kScratchWindowBytes / sizeof(double);
    static_assert(sizeof(double) == 8, "packed return stream requires binary64");
    static_assert(kBatchDoubles == 8192, "return stream batch is one 64 KiB window");

    PackedReturnStream()
        : file_("", ::pineforge::detail::ScratchStore::curve) {}
    PackedReturnStream(const PackedReturnStream&) = delete;
    PackedReturnStream& operator=(const PackedReturnStream&) = delete;

    void append(double value) {
        constexpr auto max_doubles = static_cast<std::uint64_t>(
            std::numeric_limits<std::int64_t>::max() / sizeof(double));
        if (count_ >= max_doubles)
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                "ordered return scratch offset exhausted");
        pending_[pending_count_++] = value;
        ++count_;
        if (pending_count_ == pending_.size()) flush();
    }

    template<class Emit>
    void replay(Emit emit) const {
        auto& stream = const_cast<PackedReturnStream&>(*this);
        stream.flush();
        if (stream.flushed_ != stream.count_)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "ordered return scratch extent differs from its append count");
        std::uint64_t first = 0;
        while (first < stream.count_) {
            const auto remaining = stream.count_ - first;
            const auto batch = static_cast<std::size_t>(
                std::min<std::uint64_t>(remaining, kBatchDoubles));
            stream.file_.read(stream.byte_offset(first), stream.pending_.data(),
                              batch * sizeof(double));
            for (std::size_t i = 0; i < batch; ++i)
                emit(stream.pending_[i]);
            first += batch;
        }
    }

    std::uint64_t count() const noexcept { return count_; }

private:
    static std::int64_t byte_offset(std::uint64_t first) {
        constexpr auto max_doubles = static_cast<std::uint64_t>(
            std::numeric_limits<std::int64_t>::max() / sizeof(double));
        if (first > max_doubles)
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                "ordered return scratch offset exhausted");
        return static_cast<std::int64_t>(first * sizeof(double));
    }

    void flush() {
        if (pending_count_ == 0) return;
        file_.write(byte_offset(flushed_), pending_.data(),
                    pending_count_ * sizeof(double));
        flushed_ += pending_count_;
        pending_count_ = 0;
    }

    mutable report_sink::ScratchFile file_;
    mutable std::array<double, kBatchDoubles> pending_{};
    std::uint64_t count_ = 0;
    std::uint64_t flushed_ = 0;
    mutable std::size_t pending_count_ = 0;
};

// The prefix excludes the editable held point. Store only the last equity of
// each closed chart-civil month, never bar points or provisional returns.
// Strictly increasing keys bound storage by observed months even on malformed
// clocks. A reversed key, unsupported timestamp, allocation failure or full
// month budget requests whole-report recovery, never bucket coalescing.
class MonthEndReplay {
public:
    void fold(const pf_equity_point_t& point, int key) {
        if (!available_) return;
        if (!monthly_replay_time_supported_v1(point.time_ms)) {
            available_ = false;
            return;
        }
        if (!have_current_) {
            have_current_ = true;
            current_key_ = key;
        } else if (key != current_key_) {
            if (key < current_key_ || !close_month()) {
                available_ = false;
                return;
            }
            current_key_ = key;
        }
        current_end_ = point.equity;
    }

    bool can_finish(bool have_held, const pf_equity_point_t& held, int key) const {
        return available_ && (!have_held
            || (monthly_replay_time_supported_v1(held.time_ms)
                && (!have_current_ || key >= current_key_)));
    }

    template<class Emit>
    void generate(bool have_held, const pf_equity_point_t& held, int key, Emit emit) const {
        bool have_previous = false;
        double previous = 0.0;
        const auto month_end = [&](double value) {
            if (have_previous && previous > 0.0)
                emit(value / previous - 1.0);
            previous = value;
            have_previous = true;
        };
        for (std::size_t i = 0; i < count_; ++i) month_end(closed_[i]);
        // A held point in the current month replaces its end. A new held
        // month closes the current end first. Neither is committed at finish.
        if (have_current_ && (!have_held || key != current_key_))
            month_end(current_end_);
        if (have_held) month_end(held.equity);
    }

    std::size_t state_size_bytes() const {
        return sizeof(*this) + capacity_ * sizeof(double);
    }

private:
    bool close_month() {
        if (count_ == kMetricsMonthEndLimitV1) return false;
        if (count_ == capacity_) {
            const auto next_capacity = capacity_ == 0 ? std::size_t{8}
                : std::min(capacity_ * 2, kMetricsMonthEndLimitV1);
            try {
                auto next = std::make_unique<double[]>(next_capacity);
                if (count_ != 0)
                    std::memcpy(next.get(), closed_.get(), count_ * sizeof(double));
                closed_.swap(next);
                capacity_ = next_capacity;
            } catch (const std::bad_alloc&) {
                return false;
            }
        }
        closed_[count_++] = current_end_;
        return true;
    }

    std::unique_ptr<double[]> closed_;
    std::size_t count_ = 0, capacity_ = 0;
    double current_end_ = 0.0;
    int current_key_ = 0;
    bool have_current_ = false, available_ = true;
};
static_assert(sizeof(MonthEndReplay) <= 64, "bounded monthly replay metadata");

struct Prefix {
    MetricsExtentV1 extent;
    std::uint64_t m = 0;
    double previous_equity = 0.0;
    std::uint64_t point_witness = 1469598103934665603ULL;
    PackedReturnStream returns;
    std::unique_ptr<MonthEndReplay> months;

    void fold(const pf_equity_point_t& point, int month) {
        if (extent.empty) {
            extent.empty = 0;
            extent.first_time_ms = point.time_ms;
        } else if (previous_equity > 0.0) {
            // This is deliberately the same expression and eligibility test
            // as walk_returns has. The bytes are the legacy r_i values.
            const double r = point.equity / previous_equity - 1.0;
            returns.append(r);
            ++m;
        }
        ++extent.count;
        extent.last_time_ms = point.time_ms;
        previous_equity = point.equity;
        if (months) months->fold(point, month);
        fold_detail::witness_word(point_witness, static_cast<std::uint64_t>(point.time_ms));
        fold_detail::witness_double(point_witness, point.equity);
        fold_detail::witness_double(point_witness, point.open_profit);
        fold_detail::witness_word(point_witness, static_cast<std::uint64_t>(month));
    }

    template<class Emit>
    void generate(Emit emit) const {
        returns.replay(emit);
    }
};

class Fold final : public StreamingEquityRatiosV1 {
public:
    Fold(MetricsStreamingConfigV1 config, MetricsExtentPlanV1 plan,
         MetricsRatioTraceSinkV1 sink)
        : config_(config), plan_(plan), sink_(sink) {
        // Existing curve providers and standalone bar-only folds keep their
        // established capture, fixed-state and trace contracts.
        if (!config.curve_available && (config.metrics_needed & kMetricsNeedMonthlyRatiosV1))
            prefix_.months = std::make_unique<MonthEndReplay>();
    }
    MetricsStreamingStatusV1 enable_months() {
        if (have_held_) return MetricsStreamingStatusV1::Busy;
        if (!prefix_.months) prefix_.months = std::make_unique<MonthEndReplay>();
        return MetricsStreamingStatusV1::Ok;
    }
    MetricsMonthlyResultV1 monthly_result() const { return monthly_result_; }
    MetricsStreamingStatusV1 append(const pf_equity_point_t& point, int month) override {
        monthly_result_ = {};
        if (have_held_) prefix_.fold(held_, held_month_);
        held_ = point;
        held_month_ = month;
        have_held_ = true;
        return MetricsStreamingStatusV1::Ok;
    }
    MetricsStreamingStatusV1 amend_held(
            std::int64_t index, const pf_equity_point_t& point, int month) override {
        // Deliberately not assert(): this invariant also binds Release.
        if (!have_held_ || index != prefix_.extent.count) std::abort();
        monthly_result_ = {};
        held_ = point;
        held_month_ = month;
        return MetricsStreamingStatusV1::Ok;
    }
    std::size_t state_size_bytes() const override {
        return sizeof(*this) + (prefix_.months ? prefix_.months->state_size_bytes() : 0);
    }
    MetricsStreamingStatusV1 finish(
            MetricsStreamingResultV1& out, MetricsRatioCurveV1 curve) const override {
        monthly_result_ = {}; // a failed scratch replay must not publish a stale result
        MetricsMonthlyResultV1 monthly;
        auto actual = prefix_.extent;
        if (have_held_) {
            if (actual.empty) {
                actual.empty = 0;
                actual.first_time_ms = held_.time_ms;
            }
            ++actual.count;
            actual.last_time_ms = held_.time_ms;
        }
        double tail_return = 0.0;
        const bool tail_eligible = have_held_ && !prefix_.extent.empty
            && prefix_.previous_equity > 0.0;
        if (tail_eligible)
            tail_return = held_.equity / prefix_.previous_equity - 1.0;
        const std::uint64_t total_returns = prefix_.m
            + (tail_eligible ? 1U : 0U);
        const auto generate = [this, tail_eligible, tail_return](auto emit) {
            prefix_.generate(emit);
            if (tail_eligible) emit(tail_return);
        };
        out = {};
        auto& receipt = out.receipt;
        receipt.extent_plan = plan_;
        receipt.actual_extent = actual;
        if (have_held_) {
            receipt.actual_last_equity = held_.equity;
            receipt.actual_last_equity_valid = 1;
        }
        receipt.actual_attempt = config_.attempt;
        receipt.actual_input_generation = config_.input_generation;
        receipt.actual_admitted_view = config_.admitted_view;
        receipt.actual_spec_identity = config_.spec_identity;
        receipt.authoritative_attempt = config_.attempt;
        receipt.eligible_returns = total_returns;
        receipt.metrics_needed = config_.metrics_needed;
        receipt.streaming_sharpe = config_.streaming_sharpe;
        receipt.mismatch_fields = fold_detail::extent_mismatch_v1(plan_, config_, actual);
        receipt.witness = !plan_.present ? MetricsExtentWitnessV1::NotEvaluated
            : receipt.mismatch_fields ? MetricsExtentWitnessV1::Mismatch
                                      : MetricsExtentWitnessV1::Match;
        const auto need = config_.metrics_needed;
        const bool sharpe = (need & kMetricsNeedSharpeBarV1) != 0;
        const bool sortino = (need & kMetricsNeedSortinoBarV1) != 0;
        auto reason = MetricsRouteReasonV1::None;
        if (need & kMetricsNeedCurveV1) reason = MetricsRouteReasonV1::CurveNeeded;
        else if (need & kMetricsNeedReturnsV1) reason = MetricsRouteReasonV1::ReturnsNeeded;
        else if (((need & kMetricsNeedMonthlyRatiosV1) || prefix_.months)
                 && (!prefix_.months
                     || !prefix_.months->can_finish(have_held_, held_, held_month_)))
            reason = MetricsRouteReasonV1::CurveNeeded;
        else if (sharpe && config_.streaming_sharpe == StreamingSharpeV1::Off)
            reason = MetricsRouteReasonV1::SharpeSwitchOff;
        else if (sortino && !plan_.present) reason = MetricsRouteReasonV1::NoExtentProof;
        else if (sortino && receipt.mismatch_fields) reason = MetricsRouteReasonV1::ExtentMismatch;
        else if (sortino && config_.deterministic_replay != 1)
            reason = MetricsRouteReasonV1::NoRecoveryProof;
        else if (prefix_.months && config_.deterministic_replay != 1)
            reason = MetricsRouteReasonV1::NoRecoveryProof;

        double rf = kNaN, ann = kNaN;
        const bool enabled = operands(actual, rf, ann) && total_returns >= 2;
        if (reason == MetricsRouteReasonV1::None && prefix_.months) {
            const auto month_returns = [this](auto emit) {
                prefix_.months->generate(have_held_, held_, held_month_, emit);
            };
            sharpe_sortino_generated(month_returns, 0.02 / 12.0, std::sqrt(12.0),
                                     &monthly.sharpe_monthly, &monthly.sortino_monthly);
            monthly.complete = 1;
        }
        if (reason == MetricsRouteReasonV1::None && enabled && (sharpe || sortino)) {
            // The packed stream is the authoritative source. `legacy` makes
            // the same two sequential passes and the same left-fold
            // operations as the former vector generator.
            legacy(generate, actual, out, sink_);
        }
        if (reason == MetricsRouteReasonV1::None) {
            monthly_result_ = monthly;
            receipt.route = MetricsRatioRouteV1::Streaming;
            receipt.route_reason = MetricsRouteReasonV1::OrderedReplay;
            return MetricsStreamingStatusV1::Ok;
        }
        // Drop ALL speculative arithmetic, not just planned downside.
        out.sharpe_bar = out.sortino_bar = kNaN;
        out.centered_sum = out.downside_sum = 0.0;
        receipt.route_reason = reason;
        if (!config_.curve_available) {
            receipt.route = MetricsRatioRouteV1::LegacyRerun;
            // This is a request for the host's one authoritative replay,
            // not a claim that this pure fold executed strategy callbacks.
            receipt.replay_attempts = config_.deterministic_replay == 1 ? 1u : 0u;
            receipt.authoritative_attempt = 0; // supplied by the resolving host
            return MetricsStreamingStatusV1::Ok;
        }
        receipt.route = MetricsRatioRouteV1::LegacyActualCurve;
        if (curve.read && curve.count >= 0) {
            auto& actual = receipt.actual_extent;
            actual = {};
            actual.count = curve.count;
            actual.empty = curve.count == 0;
            receipt.actual_last_equity = 0.0;
            receipt.actual_last_equity_valid = 0;
            if (curve.count > 0) {
                actual.first_time_ms = curve.read(curve.context, 0).time_ms;
                const auto last = curve.read(curve.context, curve.count - 1);
                actual.last_time_ms = last.time_ms;
                receipt.actual_last_equity = last.equity;
                receipt.actual_last_equity_valid = 1;
            }
            receipt.mismatch_fields = fold_detail::extent_mismatch_v1(plan_, config_, actual);
            receipt.witness = !plan_.present ? MetricsExtentWitnessV1::NotEvaluated
                : receipt.mismatch_fields ? MetricsExtentWitnessV1::Mismatch
                                          : MetricsExtentWitnessV1::Match;
            const auto generate = [&](auto emit) {
                if (curve.count <= 1) return;
                double previous = curve.read(curve.context, 0).equity;
                for (std::int64_t i = 1; i < curve.count; ++i) {
                    const double equity = curve.read(curve.context, i).equity;
                    if (previous > 0.0) emit(equity / previous - 1.0);
                    previous = equity;
                }
            };
            legacy(generate, actual, out, sink_);
        } else if (!(need & (kMetricsNeedCurveV1 | kMetricsNeedReturnsV1
                             | kMetricsNeedMonthlyRatiosV1))) {
            // The ordered stream is also an exact provider for a forced
            // legacy bar-ratio route when no equity curve was supplied.
            legacy(generate, actual, out, sink_);
        } else {
            // A caller promising a curve must supply its checked provider
            // when a curve/returns/monthly result was requested.
            return MetricsStreamingStatusV1::InvalidArgument;
        }
        return MetricsStreamingStatusV1::Ok;
    }
private:
    MetricsStreamingConfigV1 config_;
    MetricsExtentPlanV1 plan_;
    MetricsRatioTraceSinkV1 sink_;
    Prefix prefix_;
    pf_equity_point_t held_{};
    int held_month_ = 0;
    bool have_held_ = false;
    mutable MetricsMonthlyResultV1 monthly_result_;
};
static_assert(sizeof(Fold) <= report_sink::kScratchBlockBytes,
              "streaming-ratio state is one bounded scratch batch plus scalars");
} // namespace streaming_v1

}  // namespace

MetricsStreamingStatusV1 make_streaming_equity_ratios_v1(
        const MetricsStreamingConfigV1& config, const MetricsExtentPlanV1& plan,
        MetricsRatioTraceSinkV1 sink, std::unique_ptr<StreamingEquityRatiosV1>& out) {
    if ((config.streaming_sharpe != StreamingSharpeV1::Off
         && config.streaming_sharpe != StreamingSharpeV1::On)
        || (config.metrics_needed & ~kMetricsNeedAllV1))
        return MetricsStreamingStatusV1::InvalidArgument;
    out = std::make_unique<streaming_v1::Fold>(config, plan, sink);
    return MetricsStreamingStatusV1::Ok;
}

MetricsStreamingStatusV1 enable_streaming_monthly_replay_v1(StreamingEquityRatiosV1& fold) {
    auto* replay = dynamic_cast<streaming_v1::Fold*>(&fold);
    return replay ? replay->enable_months() : MetricsStreamingStatusV1::NotImplemented;
}

MetricsStreamingStatusV1 streaming_monthly_result_v1(
        const StreamingEquityRatiosV1& fold, MetricsMonthlyResultV1& out) {
    out = {};
    const auto* replay = dynamic_cast<const streaming_v1::Fold*>(&fold);
    if (!replay) return MetricsStreamingStatusV1::NotImplemented;
    out = replay->monthly_result();
    return MetricsStreamingStatusV1::Ok;
}

namespace detail {

// UTC civil-month key for the point's whole seconds, truncated toward zero.
// Every int64 millisecond stamp has a floor day within +/-106751991168:
// native_civil_date's intermediate arithmetic and year * 12 fit int64 here.
// External linkage lets the arithmetic test reach this internal helper.
int64_t month_key_utc(int64_t ts_ms) {
    const int64_t secs = ts_ms / 1000;
    const int64_t days = secs / 86400 - (secs % 86400 < 0 ? 1 : 0);
    const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(days);
    return date.year * 12 + date.month - 1;
}

// The walk below keys every equity point, and consecutive points
// share their month for weeks of bars, so the key is kept with the seconds of
// its month. The range is the civil month of the second's floor day,
// clamped to the cache span; it is kept only once both of its
// ends answer the key, and the key never decreases as the second increases (it
// is the civil order), so every second between the ends answers it too. A
// second outside the cache span is computed directly and is never kept.
int64_t keep_utc_month(UtcMonthMemo& memo, int64_t ts_ms) {
    const int64_t secs = ts_ms / 1000;
    const int64_t key = month_key_utc(ts_ms);
    constexpr int64_t kCivilSpan = int64_t{1} << 40;
    if (secs > -kCivilSpan && secs < kCivilSpan) {
        const int64_t days = secs / 86400 - (secs % 86400 < 0 ? 1 : 0);
        // The civil month of the floor day, and the first day of the next.
        const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(days);
        const int64_t first = native_calendar::native_civil_days(date.year, date.month, 1);
        const int64_t next = date.month < 12
            ? native_calendar::native_civil_days(date.year, date.month + 1, 1)
            : native_calendar::native_civil_days(date.year + 1, 1, 1);
        const int64_t lo = std::max(first * 86400, -kCivilSpan + 1);
        const int64_t hi = std::min(next * 86400, kCivilSpan);
        // Both probes are strictly inside +/-2^40 seconds, so * 1000 is safe.
        if (month_key_utc(lo * 1000) == key && month_key_utc((hi - 1) * 1000) == key) {
            memo.lo = lo;
            memo.hi = hi;
            memo.key = key;
        }
    }
    return key;
}

}  // namespace detail

std::int64_t equity_month_key(std::int64_t time_ms, const std::string& chart_timezone) {
    if (chart_timezone.empty() || chart_timezone == "UTC" || chart_timezone == "Etc/UTC")
        return detail::month_key_utc(time_ms);
    detail::UtcMonthMemo memo;
    if (const auto key = detail::month_key_in_every_zone(memo, time_ms)) return *key;
    // This scope contains only the civil-month lookup, never engine dispatch.
    tz_util::ScopedTimezone guard(chart_timezone);
    return month_key_local(time_ms);
}

pf_trade_stats_t compute_trade_stats(const TradeC* trades, int n,
                                     TradeFilter filter, double initial_capital,
                                     order_action::Arithmetic how) {
    TradeStatsAccumulator accumulator(filter, initial_capital, how);
    for (int i = 0; i < n; ++i) accumulator.fold(trades[i]);
    return accumulator.finish();
}

static void set_trade_totals(pf_trade_stats_t& s, double net, double loss, double fees,
                             double capital) {
    s.net_profit = net;
    s.gross_loss = loss;
    s.commission_paid += fees;
    const bool cap_ok = capital > 0.0;
    s.net_profit_pct = cap_ok ? s.net_profit / capital * 100.0 : kNaN;
    s.gross_profit_pct = cap_ok ? s.gross_profit / capital * 100.0 : kNaN;
    s.gross_loss_pct = cap_ok ? s.gross_loss / capital * 100.0 : kNaN;
    s.profit_factor = s.gross_loss > 0.0 ? s.gross_profit / s.gross_loss : kNaN;
    s.avg_trade = s.num_trades > 0 ? s.net_profit / s.num_trades : kNaN;
    s.avg_win = s.num_wins > 0 ? s.gross_profit / s.num_wins : kNaN;
    // The whole gross loss, with what open lots have paid at their entries.
    s.avg_loss = s.num_losses > 0 ? s.gross_loss / s.num_losses : kNaN;
    // A group without a trade has no average, and the ratio needs both.
    s.ratio_avg_win_avg_loss = s.num_wins > 0 && s.avg_loss > 0.0
        ? s.avg_win / s.avg_loss : kNaN;
    s.expectancy = s.num_trades > 0
        ? ((double)s.num_wins / s.num_trades) * (s.num_wins > 0 ? s.avg_win : 0.0)
          - ((double)s.num_losses / s.num_trades) * (s.num_losses > 0 ? s.avg_loss : 0.0)
        : kNaN;
}

static void finish_trade_totals(pf_trade_stats_t& s, double fees, double capital,
                                order_action::Arithmetic how) {
    const double loss = s.gross_loss + fees;
    // In ten digits the losses hold the fees before the net is taken.
    const double net = how == order_action::Arithmetic::Plain
        ? s.net_profit - fees : s.gross_profit - loss;
    set_trade_totals(s, net, loss, fees, capital);
}

// Report-only state. Each filter keeps its own totals in row order.
struct TradeStatsAccumulator::State {
    TradeFilter filter;
    double initial_capital;
    order_action::Arithmetic how;
    bool count_open_rows = true;
    pf_trade_stats_t stats{};
    double open_fees = 0.0;
    double pct_sum = 0.0, win_pct_sum = 0.0, loss_pct_sum = 0.0;
    double bars_sum = 0.0, win_bars_sum = 0.0, loss_bars_sum = 0.0;
    std::int32_t streak_w = 0, streak_l = 0;
    double largest_win = 0.0, largest_loss = 0.0;
    double best_return = 0.0, worst_return = 0.0;

    State(TradeFilter selected_filter, double capital, order_action::Arithmetic arithmetic)
        : filter(selected_filter), initial_capital(capital), how(arithmetic) {}

    void fold(const TradeC& t) {
        if (!match(t, filter)) return;
        pf_trade_stats_t& s = stats;
        if (t.open_at_end && !count_open_rows) {
            // Count the paid entry once, among all trades. The mark's profit includes an estimated exit.
            if (filter == TradeFilter::ALL) open_fees += t.entry_commission;
            return;
        }
        ++s.num_trades;
        s.net_profit += t.pnl;
        s.commission_paid += t.commission;
        // In ten digits a trade without a number for its profit and its return counts and adds no return (recorded).
        const bool known = how == order_action::Arithmetic::Plain || std::isfinite(t.pnl) || std::isfinite(t.pnl_pct);
        const double percent = known ? t.pnl_pct : 0.0;
        pct_sum += percent;
        // A negative cost turns the sign of the return against that of the profit. Zero marks a missing sign.
        best_return = std::max(best_return, percent);
        worst_return = std::min(worst_return, percent);
        const double bars = (double)(static_cast<int64_t>(t.exit_bar_index)
                                     - static_cast<int64_t>(t.entry_bar_index)) + 1.0;
        bars_sum += bars; // With the entry bar, as TV counts: 9 for a difference of 8 (its export of 2026-06-12).
        if (t.pnl > 0.0) {
            ++s.num_wins;
            s.gross_profit += t.pnl;
            win_pct_sum += percent;
            win_bars_sum += bars;
            streak_l = 0;
            if (++streak_w > s.max_consecutive_wins) s.max_consecutive_wins = streak_w;
            if (t.pnl > largest_win) largest_win = t.pnl;
        } else if (t.pnl < 0.0) {
            ++s.num_losses;
            s.gross_loss += -t.pnl;
            loss_pct_sum += -percent;
            loss_bars_sum += bars;
            streak_w = 0;
            if (++streak_l > s.max_consecutive_losses) s.max_consecutive_losses = streak_l;
            if (-t.pnl > largest_loss) largest_loss = -t.pnl;
        } else {
            // Like the account, include every non-winning result in the
            // second sum, even when neither sign comparison was true.
            s.gross_loss += -t.pnl;
            ++s.num_even;                      // even trades break both streaks
            streak_w = 0;
            streak_l = 0;
        }
    }

    pf_trade_stats_t finish() const {
        // Finalize a value copy: a subsequent fold, copy or report read must
        // still see the unfinalized prefix and its original left-fold sums.
        pf_trade_stats_t s = stats;
        finish_trade_totals(s, open_fees, initial_capital, how);
        s.percent_profitable = s.num_trades > 0
            ? (double)s.num_wins / (double)s.num_trades * 100.0 : kNaN;
        s.avg_trade_pct = s.num_trades > 0 ? pct_sum / s.num_trades : kNaN;
        s.avg_win_pct   = s.num_wins   > 0 ? win_pct_sum / s.num_wins : kNaN;
        s.avg_loss_pct  = s.num_losses > 0 ? loss_pct_sum / s.num_losses : kNaN;
        s.largest_win      = s.num_wins   > 0 ? largest_win      : kNaN;
        s.largest_win_pct  = best_return  > 0.0 ? best_return : kNaN;
        s.largest_loss     = s.num_losses > 0 ? largest_loss     : kNaN;
        s.largest_loss_pct = worst_return < 0.0 ? -worst_return : kNaN;
        s.avg_bars_in_trade  = s.num_trades > 0 ? bars_sum / s.num_trades : kNaN;
        s.avg_bars_in_wins   = s.num_wins   > 0 ? win_bars_sum / s.num_wins : kNaN;
        s.avg_bars_in_losses = s.num_losses > 0 ? loss_bars_sum / s.num_losses : kNaN;
        return s;
    }
};

TradeStatsAccumulator::TradeStatsAccumulator(TradeFilter filter, double initial_capital,
                                             order_action::Arithmetic how)
    : state_(std::make_unique<State>(filter, initial_capital, how)) {}

TradeStatsAccumulator::~TradeStatsAccumulator() = default;

TradeStatsAccumulator::TradeStatsAccumulator(const TradeStatsAccumulator& other)
    : state_(std::make_unique<State>(*other.state_)) {}

TradeStatsAccumulator& TradeStatsAccumulator::operator=(const TradeStatsAccumulator& other) {
    if (this != &other) *state_ = *other.state_;
    return *this;
}

void TradeStatsAccumulator::fold(const TradeC& trade) {
    state_->fold(trade);
}

void TradeStatsAccumulator::count_open_rows(bool value) noexcept {
    state_->count_open_rows = value;
}

pf_trade_stats_t TradeStatsAccumulator::finish() const {
    return state_->finish();
}

static void buy_and_hold(pf_equity_stats_t& equity, double capital, double first_open,
                         double last_close, const FirstFill* fill) {
    equity.buy_hold_return = equity.buy_hold_return_pct = kNaN;
    const double start = fill ? fill->price : first_open;
    if (!(fill || start > 0.0) || std::isnan(last_close)) return;
    if (!fill) {
        // Without a fill the benchmark still follows the full opening-price move.
        const double move = last_close / start - 1.0;
        if (capital > 0.0) equity.buy_hold_return_pct = move * 100.0;
        equity.buy_hold_return = capital * move;
        return;
    }
    // Buy whole size steps there, at least one, which is all at a price of zero (recorded). Unspent cash stays idle.
    // The size has the price's sign. As for an order, more steps than 64 bits count come back at the other end.
    const double cost = order_action::sizing_unit_value(start, fill->point_value, fill->fx);
    const double step = fill->step > 0.0 ? fill->step : order_action::quantity_unit;
    const double quantity = order_action::UnitCost{cost, cost}.units(order_action::budget_after_fee(capital, 0));
    const auto size = order_machine::whole_step_size(std::abs(quantity), step);
    double units = std::copysign(size.units, quantity);
    if (!size.steps && step != 1) units = order_machine::book_units(order_machine::step_count(quantity, step), step);
    if (units == 0) units = step;
    const double close = order_action::nearest_tick(last_close, fill->tick, 0, fill->unit).mark;
    equity.buy_hold_return = order_machine::position_profit(start, close, units, fill->point_value, fill->fx);
    if (capital > 0.0) equity.buy_hold_return_pct = equity.buy_hold_return / capital * 100.0;
}

pf_equity_stats_t finalize_equity_metrics(
        const EquityFoldSnapshot& first, const EquityMetricInputs& inputs,
        const EquityRatioResult* ratios) {
    return finalize_equity_metrics(first, inputs, ratios, nullptr);
}

pf_equity_stats_t finalize_equity_metrics(
        const EquityFoldSnapshot& first, const EquityMetricInputs& inputs,
        const EquityRatioResult* ratios, const double* closing_equity, const FirstFill* fill) {
    pf_equity_stats_t e{};
    e.sharpe_monthly = kNaN; e.sortino_monthly = kNaN; e.sharpe_bar = kNaN; e.sortino_bar = kNaN;
    e.cagr = kNaN; e.calmar = kNaN; e.recovery_factor = kNaN;
    e.time_in_market_pct = kNaN; e.open_pl = 0.0;

    buy_and_hold(e, inputs.initial_capital, inputs.first_open, inputs.last_close, fill);
    if (first.point_count > 0) {
        if (!closing_equity) e.open_pl = first.last.open_profit;
        e.time_in_market_pct = first.observation_count > 0
            ? static_cast<double>(first.bars_in_market)
                    / static_cast<double>(first.observation_count) * 100.0 : kNaN;
    }
    e.max_equity_drawdown = first.max_drawdown;
    e.max_equity_runup = first.max_runup;
    e.max_equity_drawdown_pct = first.max_drawdown_pct;
    e.max_equity_runup_pct = first.max_runup_pct;
    if (first.point_count <= 0) {
        if (e.max_equity_drawdown > 0.0)
            e.recovery_factor = inputs.net_profit / e.max_equity_drawdown;
        return e;
    }

    const double span_ms = first.span_ms();
    const double span_years = first.span_years();
    const double ending = closing_equity ? *closing_equity : first.last.equity;
    if (span_years > 0.0 && inputs.initial_capital > 0.0 && ending > 0.0) {
        const double ratio = ending / inputs.initial_capital;
        if (span_ms < static_cast<double>(detail::kMinAnnualizationSpanMs)) {
            e.cagr = (ratio - 1.0) * (1.0 / span_years) * 100.0;
        } else {
            const double compounded = (std::pow(ratio, 1.0 / span_years) - 1.0) * 100.0;
            e.cagr = std::isfinite(compounded) ? compounded
                           : (ratio - 1.0) * (1.0 / span_years) * 100.0;
        }
    }
    if (e.max_equity_drawdown > 0.0) {
        e.recovery_factor = inputs.net_profit / e.max_equity_drawdown;
        if (!std::isnan(e.cagr) && e.max_equity_drawdown_pct > 0.0)
            e.calmar = e.cagr / e.max_equity_drawdown_pct;
    }
    if (ratios && ratios->matches(first)) {
        e.sharpe_monthly = ratios->sharpe_monthly;
        e.sortino_monthly = ratios->sortino_monthly;
        e.sharpe_bar = ratios->sharpe_bar;
        e.sortino_bar = ratios->sortino_bar;
    }
    return e;
}

template <class PointSource, class>
pf_equity_stats_t compute_equity_stats(const PointSource& curve, int64_t n,
                                       double initial_capital,
                                       const std::string& chart_tz,
                                       double first_open, double last_close,
                                       int64_t bars_in_market, double net_profit) {
    return compute_equity_stats<PointSource>(
        curve, n, initial_capital, chart_tz, first_open, last_close,
        bars_in_market, net_profit, n);
}

template <class PointSource, class>
pf_equity_stats_t compute_equity_stats(const PointSource& curve, int64_t n,
                                       double initial_capital,
                                       const std::string& chart_tz,
                                       double first_open, double last_close,
                                       int64_t bars_in_market, double net_profit,
                                       int64_t observation_count) {
    return compute_equity_stats(curve, n, initial_capital, chart_tz, first_open, last_close,
                                bars_in_market, net_profit, observation_count, nullptr);
}

template <class PointSource>
pf_equity_stats_t compute_equity_stats(const PointSource& curve, int64_t n,
                                       double initial_capital,
                                       const std::string& chart_tz,
                                       double first_open, double last_close,
                                       int64_t bars_in_market, double net_profit,
                                       int64_t observation_count, const EquityExtremes* path) {
    return compute_equity_stats(curve, n, initial_capital, chart_tz, first_open, last_close,
                                bars_in_market, net_profit, observation_count, path, nullptr);
}

template <class PointSource>
pf_equity_stats_t compute_equity_stats(const PointSource& curve, int64_t n,
                                       double initial_capital,
                                       const std::string& chart_tz,
                                       double first_open, double last_close,
                                       int64_t bars_in_market, double net_profit,
                                       int64_t observation_count, const EquityExtremes* path,
                                       const double* closing_equity, const FirstFill* fill) {
    pf_equity_stats_t e{};
    e.sharpe_monthly = kNaN; e.sortino_monthly = kNaN; e.sharpe_bar = kNaN; e.sortino_bar = kNaN;
    e.cagr = kNaN; e.calmar = kNaN; e.recovery_factor = kNaN;
    e.time_in_market_pct = kNaN; e.open_pl = 0.0;

    buy_and_hold(e, initial_capital, first_open, last_close, fill);
    const auto apply_path = [&](const EquityExtremes& extremes) {
        e.max_equity_drawdown = extremes.drawdown;
        e.max_equity_runup = extremes.runup;
        e.max_equity_drawdown_pct = extremes.drawdown_percent();
        e.max_equity_runup_pct = extremes.runup_percent();
    };
    if (n <= 0) {
        if (path) apply_path(*path);
        if (e.max_equity_drawdown > 0.0)
            e.recovery_factor = net_profit / e.max_equity_drawdown;
        return e;
    }

    const pf_equity_point_t first = curve[0], last = curve[n - 1];
    if (!closing_equity) e.open_pl = last.open_profit;
    // Exposure is over observations, not curve points: a selected-window curve
    // carries its window anchor as point 0 (metrics.hpp), and the anchor is no
    // bar.
    e.time_in_market_pct = observation_count > 0
        ? (double)bars_in_market / (double)observation_count * 100.0 : kNaN;

    // --- Measured curve span on the UTC epoch-ms bar clock (ms -> years) ---
    // Unsigned differences avoid signed overflow even for the full int64
    // timestamp domain. For a representable old difference the conversion
    // and the floating-point operation order are unchanged.
    const int64_t first_time = first.time_ms, last_time = last.time_ms;
    const double span_ms = last_time >= first_time
        ? (double)(static_cast<uint64_t>(last_time) - static_cast<uint64_t>(first_time))
        : -(double)(static_cast<uint64_t>(first_time) - static_cast<uint64_t>(last_time));
    const double span_years = span_ms / (365.25 * 86400.0 * 1000.0);

    // The extremes, in the streaming fold's order. A run that also looks
    // between its points hands in what it saw there.
    double peak = first.equity, trough = first.equity;
    EquityExtremes walked;
    const auto extremes = [&](double equity) {
        if (!path) walked.close(equity, trough, peak);
    };

    // Two walks over the points: the extremes and the means of both series of
    // returns first, then what lies around those means.
    //
    // --- Monthly-resampled Sharpe/Sortino (sharpe_monthly / sortino_monthly,
    // the TV-calibrated construction): last point of each chart-tz
    // (year,month) bucket; simple returns between consecutive month-ends.
    // A UTC chart decomposes only at month boundaries (the key is kept with
    // its month's seconds, detail::month_key_utc); a chart timezone calls
    // localtime_r only for a point near one, under the one guard.
    //
    // --- Per-bar variant: density-annualized (observed bars/year, NOT the
    // calendar tf formula — that inflates Sharpe ~sqrt(5) on non-24/7
    // sessions; see spec).
    {
        const bool utc = chart_tz.empty() || chart_tz == "UTC" || chart_tz == "Etc/UTC";
        std::optional<tz_util::ScopedTimezone> guard;   // ONE guard for both walks
        if (!utc) guard.emplace(chart_tz);
        detail::UtcMonthMemo memo;
        const auto month_key = [&](int64_t ts_ms) -> int64_t {
            if (utc) return detail::month_key_utc(memo, ts_ms);
            const auto key = detail::month_key_in_every_zone(memo, ts_ms);
            return key ? *key : month_key_local(ts_ms);
        };
        ReturnRatios monthly, per_bar;
        walk_returns(curve, n, month_key, extremes,
                     [&](double value) { per_bar.count(value); },
                     [&](double value) { monthly.count(value); });

        const bool with_months = monthly.enough();
        const bool with_bars = n >= 3 && span_years > 0.0 && per_bar.enough();
        const double bars_per_year = with_bars ? (double)(n - 1) / span_years : 0.0;
        if (with_months) monthly.center(0.02 / 12.0);
        if (with_bars) per_bar.center(0.02 / bars_per_year);
        if (with_months || with_bars)
            walk_returns(curve, n,
                         // With too few months for their figures no point is asked for its own.
                         [&](int64_t ts_ms) { return with_months ? month_key(ts_ms) : 0; },
                         [](double) {},
                         [&](double value) { per_bar.spread(value); },
                         [&](double value) { monthly.spread(value); });
        if (with_months)
            monthly.finish(std::sqrt(12.0), &e.sharpe_monthly, &e.sortino_monthly);
        if (with_bars)
            per_bar.finish(std::sqrt(bars_per_year), &e.sharpe_bar, &e.sortino_bar);
    }
    apply_path(path ? *path : walked);

    const double ending = closing_equity ? *closing_equity : last.equity;
    if (span_years > 0.0 && initial_capital > 0.0 && ending > 0.0) {
        const double ratio = ending / initial_capital;
        if (span_ms < static_cast<double>(detail::kMinAnnualizationSpanMs)) {
            e.cagr = (ratio - 1.0) * (1.0 / span_years) * 100.0;
        } else {
            const double compounded = (std::pow(ratio, 1.0 / span_years) - 1.0) * 100.0;
            // A nonfinite compounded value alone permits the proportional
            // fallback. The simple/compounded switch can cause a rare ranking
            // inversion across the one-day boundary (compounded > simple).
            e.cagr = std::isfinite(compounded) ? compounded
                           : (ratio - 1.0) * (1.0 / span_years) * 100.0;
        }
    }
    if (e.max_equity_drawdown > 0.0) {
        e.recovery_factor = net_profit / e.max_equity_drawdown;
        if (!std::isnan(e.cagr) && e.max_equity_drawdown_pct > 0.0)
            e.calmar = e.cagr / e.max_equity_drawdown_pct;
    }
    return e;
}

// ArrayCurve and the L7c SpillCurve instantiations share this metric body.
template pf_equity_stats_t compute_equity_stats<ArrayCurve>(
    const ArrayCurve&, int64_t, double, const std::string&, double, double,
    int64_t, double);

template pf_equity_stats_t compute_equity_stats<ArrayCurve>(
    const ArrayCurve&, int64_t, double, const std::string&, double, double,
    int64_t, double, int64_t);

template pf_equity_stats_t compute_equity_stats<ArrayCurve>(
    const ArrayCurve&, int64_t, double, const std::string&, double, double,
    int64_t, double, int64_t, const EquityExtremes*);

template pf_equity_stats_t compute_equity_stats<ArrayCurve>(
    const ArrayCurve&, int64_t, double, const std::string&, double, double,
    int64_t, double, int64_t, const EquityExtremes*, const double*, const FirstFill*);

pf_equity_stats_t compute_equity_stats(const pf_equity_point_t* curve, int64_t n,
                                       double initial_capital,
                                       const std::string& chart_tz,
                                       double first_open, double last_close,
                                       int64_t bars_in_market, double net_profit,
                                       int64_t observation_count) {
    // Preserve the old pointer overload's early return for a null curve with
    // a positive count.  PointSource itself has a valid-range precondition.
    if (curve == nullptr && n > 0) {
        const ArrayCurve empty(nullptr, 0);
        return compute_equity_stats<ArrayCurve>(
            empty, 0, initial_capital, chart_tz, first_open, last_close,
            bars_in_market, net_profit, observation_count);
    }
    const ArrayCurve source(curve, n);
    return compute_equity_stats<ArrayCurve>(
        source, n, initial_capital, chart_tz, first_open, last_close,
        bars_in_market, net_profit, observation_count);
}

// The ordinary entry: every point of the curve is an observation.
pf_equity_stats_t compute_equity_stats(const pf_equity_point_t* curve, int64_t n,
                                       double initial_capital,
                                       const std::string& chart_tz,
                                       double first_open, double last_close,
                                       int64_t bars_in_market, double net_profit) {
    return compute_equity_stats(curve, n, initial_capital, chart_tz, first_open, last_close,
                                bars_in_market, net_profit, n);
}

// L7c: emit both scratch-source entry points from the SAME metric body and
// floating-point operation order as ArrayCurve.
template pf_equity_stats_t compute_equity_stats<SpillCurve>(
    const SpillCurve&, int64_t, double, const std::string&, double, double,
    int64_t, double);

template pf_equity_stats_t compute_equity_stats<SpillCurve>(
    const SpillCurve&, int64_t, double, const std::string&, double, double,
    int64_t, double, int64_t);

template pf_equity_stats_t compute_equity_stats<SpillCurve>(
    const SpillCurve&, int64_t, double, const std::string&, double, double,
    int64_t, double, int64_t, const EquityExtremes*);

template pf_equity_stats_t compute_equity_stats<SpillCurve>(
    const SpillCurve&, int64_t, double, const std::string&, double, double,
    int64_t, double, int64_t, const EquityExtremes*, const double*, const FirstFill*);

}  // namespace metrics

double BacktestEngine::terminal_open_profit() const {
    // Rows beside the totals carry their own price and conversion rate.
    if (range_end_trades_.present_ && !range_end_trades_.counted_)
        return open_profit_at(range_end_trades_.mark_price_, range_end_trades_.account_fx_);
    const auto& run = NativeExecutionConsumer::bound(*this);
    const double price = run.report_price(daily_stamp_calendar_, current_bar_.close);
    return open_profit_at(calculation_mark(price), active_account_currency_fx());
}

void BacktestEngine::account_unmarked_entries(ReportC& report) const {
    auto& blocks = report.metrics;
    // Measured at the closes only, the open profit is the last point's.
    if (report_every_look()) blocks.equity.open_pl = terminal_open_profit();
    // Terminal rows are optional. If none were generated, the folds saw
    // only closes. Charge the fees without manufacturing a trade.
    const double paid = report_paid_entry_fees();
    const bool listed = !range_end_trades_.empty();
    const auto how = arithmetic();
    if (!listed && paid != 0.0) metrics::finish_trade_totals(blocks.all, paid, initial_capital_, how);
    // Rows beside the totals left it to this place on which side their fees count. It is the
    // position's for all open lots, whichever way each was opened, and short at a size of zero.
    const double held = !listed ? paid : uncounted_open_rows() ? open_entry_fees(pyramid_entries_) : 0.0;
    if (held != 0.0 && !pyramid_entries_.empty())
        metrics::finish_trade_totals(live_position_size() > 0.0 ? blocks.longs : blocks.shorts,
                                     held, initial_capital_, how);
    // Settlement releases each fee share once. A difference between the row
    // and account nets reconciles commission only, even when every cut won.
    // Where the losses hold the open fees, each trade books the profit it shows. Only the
    // fees of open rows that stand beside the totals can differ from that sum.
    // The account has booked every profit, also one that the rows leave out. Then the block keeps
    // the sums of its rows, as the long and the short one do.
    const bool by_rows = trades_.hides_a_profit();
    const double net = by_rows ? blocks.all.net_profit : report_net_profit(&report);
    const double fee_adjustment = !losses_hold_open_fees() ? blocks.all.net_profit - net
        : uncounted_open_rows() ? paid - open_entry_fees(pyramid_entries_) : 0.0;
    const double loss = by_rows ? blocks.all.gross_loss : paid - counted_profit_sums(&report).losses;
    metrics::set_trade_totals(blocks.all, net, loss, fee_adjustment, initial_capital_);
    present_metrics(blocks);
}

}  // namespace pineforge

// Read-side binding. Keep the existing metric implementation and
// its array instantiations above unchanged; L7c owns the public SpillCurve
// instantiations. The internal window can exercise the real scratch reader
// before that downstream adapter is merged.
#include "report_scratch.hpp"

namespace pineforge {
namespace metrics {

template pf_equity_stats_t compute_equity_stats<report_sink::ScratchCurveWindow>(
    const report_sink::ScratchCurveWindow&, int64_t, double, const std::string&,
    double, double, int64_t, double);

template pf_equity_stats_t compute_equity_stats<report_sink::ScratchCurveWindow>(
    const report_sink::ScratchCurveWindow&, int64_t, double, const std::string&,
    double, double, int64_t, double, int64_t);

template pf_equity_stats_t compute_equity_stats<report_sink::ScratchCurveWindow>(
    const report_sink::ScratchCurveWindow&, int64_t, double, const std::string&,
    double, double, int64_t, double, int64_t, const EquityExtremes*);

template pf_equity_stats_t compute_equity_stats<report_sink::ScratchCurveWindow>(
    const report_sink::ScratchCurveWindow&, int64_t, double, const std::string&,
    double, double, int64_t, double, int64_t, const EquityExtremes*, const double*, const FirstFill*);

} // namespace metrics
} // namespace pineforge
