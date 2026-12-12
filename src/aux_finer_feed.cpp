/*
 * aux_finer_feed.cpp -- auxiliary feeds finer than the first one.
 * See include/pineforge/aux_finer_feed.hpp for the contract.
 */

#include <pineforge/aux_finer_feed.hpp>

#include <pineforge/engine.hpp>
#include <pineforge/timeframe.hpp>

#include <limits>
#include <utility>

namespace pineforge {

namespace {

const std::size_t kNoBar = std::numeric_limits<std::size_t>::max();

// A fixed period in seconds, 0 for a timeframe that has none or does not parse.
int fixed_seconds(const std::string& timeframe) noexcept {
    try {
        const int seconds = internal::tf_to_clock_seconds(timeframe);
        return seconds > 0 ? seconds : 0;
    } catch (...) {
        return 0;
    }
}

}  // namespace

const char* AuxFinerFeed::reason(Refusal refusal) noexcept {
    switch (refusal) {
        case Refusal::none: return "";
        case Refusal::shape: return "aux_feed_shape";
        case Refusal::timeframe: return "aux_feed_timeframe";
        case Refusal::order: return "aux_feed_order";
        case Refusal::no_chart: return "aux_feed_no_chart";
        case Refusal::not_finer: return "aux_feed_not_finer";
        case Refusal::not_divisor: return "aux_feed_not_divisor";
        case Refusal::chart_order: return "aux_chart_order";
        case Refusal::unmapped: return "";
    }
    return "";
}

const char* AuxFinerFeed::text(Refusal refusal) noexcept {
    switch (refusal) {
        case Refusal::none: return "";
        case Refusal::shape:
            return "second auxiliary feed requires bars, a positive count, and input_tf";
        case Refusal::timeframe:
            return "second auxiliary feed requires a fixed positive input_tf";
        case Refusal::order:
            return "second auxiliary feed timestamps must be strictly increasing";
        case Refusal::no_chart:
            return "second auxiliary feed requires at least one chart bar";
        case Refusal::not_finer:
            return "second auxiliary feed input_tf must be fixed and strictly finer than the first auxiliary feed's";
        case Refusal::not_divisor:
            return "second auxiliary feed input_tf must evenly divide the first auxiliary feed's";
        case Refusal::chart_order:
            return "chart feed timestamps must be strictly increasing with a second auxiliary feed";
        case Refusal::unmapped:
            return "second auxiliary feed bar does not map to a chart bar";
    }
    return "";
}

AuxFinerFeed::Refusal AuxFinerFeed::install(const Bar* bars, int n,
                                            const std::string& timeframe) {
    if (n <= 0 || bars == nullptr || timeframe.empty()) return Refusal::shape;
    const int seconds = fixed_seconds(timeframe);
    if (seconds <= 0) return Refusal::timeframe;
    for (int i = 1; i < n; ++i) {
        if (bars[i].timestamp <= bars[i - 1].timestamp) return Refusal::order;
    }
    bars_.assign(bars, bars + n);
    timeframe_ = timeframe;
    seconds_ = seconds;
    clear_ranges();
    return Refusal::none;
}

void AuxFinerFeed::clear() noexcept {
    bars_.clear();
    timeframe_.clear();
    seconds_ = 0;
    clear_ranges();
}

void AuxFinerFeed::clear_ranges() noexcept {
    chart_begin_.clear();
    chart_end_.clear();
    refresh_digest();
}

AuxFinerFeed::Refusal AuxFinerFeed::prepare_ranges(
        const Bar* chart_bars, int n_chart, const std::string& chart_timeframe,
        const std::string& coarser_timeframe) {
    clear_ranges();
    if (!enabled()) return Refusal::none;
    if (chart_bars == nullptr || n_chart <= 0) return Refusal::no_chart;
    const int coarser_seconds = fixed_seconds(coarser_timeframe);
    if (coarser_seconds <= 0 || seconds_ >= coarser_seconds) return Refusal::not_finer;
    if (coarser_seconds % seconds_ != 0) return Refusal::not_divisor;
    for (int i = 1; i < n_chart; ++i) {
        if (chart_bars[i].timestamp <= chart_bars[i - 1].timestamp) {
            return Refusal::chart_order;
        }
    }

    // A chart of a fixed period owns exactly that period from each open. A
    // calendar chart's bars are the partition themselves: each owns the time
    // up to the next chart bar's open, and its nominal period bounds only the
    // last one.
    const int chart_seconds = fixed_seconds(chart_timeframe);
    const bool fixed_chart = chart_seconds > 0
        && calendar_period_for(chart_timeframe) == CalendarPeriod::NONE;
    const std::uint64_t chart_ms = static_cast<std::uint64_t>(chart_seconds) * 1000;
    const std::size_t chart_count = static_cast<std::size_t>(n_chart);
    std::vector<std::size_t> begin(chart_count, kNoBar);
    std::vector<std::size_t> end(chart_count, kNoBar);
    std::size_t chart_index = 0;
    for (std::size_t i = 0; i < bars_.size(); ++i) {
        const std::int64_t stamp = bars_[i].timestamp;
        if (stamp < chart_bars[0].timestamp) continue;
        while (chart_index + 1 < chart_count
               && chart_bars[chart_index + 1].timestamp <= stamp) {
            ++chart_index;
        }
        const bool past_period = chart_ms > 0
            && static_cast<std::uint64_t>(stamp)
                   - static_cast<std::uint64_t>(chart_bars[chart_index].timestamp)
               >= chart_ms;
        if (past_period) {
            if (chart_index + 1 == chart_count) break;
            if (fixed_chart) return Refusal::unmapped;
        }
        if (begin[chart_index] == kNoBar) begin[chart_index] = i;
        end[chart_index] = i + 1;
    }
    chart_begin_.swap(begin);
    chart_end_.swap(end);
    refresh_digest();
    return Refusal::none;
}

bool AuxFinerFeed::slice(std::size_t chart_index, std::size_t& begin,
                         std::size_t& end) const noexcept {
    if (chart_index >= chart_begin_.size() || chart_index >= chart_end_.size()) {
        return false;
    }
    if (chart_begin_[chart_index] == kNoBar || chart_end_[chart_index] == kNoBar) {
        return false;
    }
    begin = chart_begin_[chart_index];
    end = chart_end_[chart_index];
    return begin < end;
}

void AuxFinerFeed::refresh_digest() noexcept {
    BrokerStateHashSink f;
    f.u(bars_.size());
    for (const auto& bar : bars_) {
        f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close);
        f.d(bar.volume); f.i(bar.timestamp);
    }
    f.s(timeframe_);
    f.u(chart_begin_.size());
    for (const auto value : chart_begin_) f.u(value);
    f.u(chart_end_.size());
    for (const auto value : chart_end_) f.u(value);
    digest_ = f.h;
}

AuxFinerFeeds::Failure AuxFinerFeeds::install(
        std::size_t slot, const Bar* bars, int n, const std::string& timeframe) {
    if (!slot || slot > feeds_.size() + 1) return {0, Refusal::shape};
    AuxFinerFeed next;
    const auto refusal = next.install(bars, n, timeframe);
    if (refusal != Refusal::none) return {slot, refusal};
    if (slot > feeds_.size()) feeds_.push_back(std::move(next));
    else feeds_[slot - 1] = std::move(next);
    return {0, Refusal::none};
}

void AuxFinerFeeds::clear_from(std::size_t slot) {
    if (slot && slot <= feeds_.size()) feeds_.resize(slot - 1);
}

std::size_t AuxFinerFeeds::route(int requested_seconds, int first_seconds) const noexcept {
    if (requested_seconds <= 0 || first_seconds <= 0
        || requested_seconds % first_seconds == 0
        || (feeds_.size() == 1 && requested_seconds >= first_seconds)) return 0;
    for (std::size_t i = 0; i < feeds_.size(); ++i) {
        if (requested_seconds % feeds_[i].seconds() == 0) return i + 1;
    }
    return 0;
}

std::string AuxFinerFeeds::Failure::text() const {
    if (refusal == Refusal::none) return {};
    if (slot == 0) return "auxiliary feed requires a positive slot and the preceding feed";
    if (slot == 1) return AuxFinerFeed::text(refusal);
    const auto name = "auxiliary feed at slot " + std::to_string(slot);
    switch (refusal) {
        case Refusal::shape: return name + " requires bars, a positive count, and input_tf";
        case Refusal::timeframe: return name + " requires a fixed positive input_tf";
        case Refusal::order: return name + " timestamps must be strictly increasing";
        case Refusal::not_finer: return name + " must be strictly finer than the preceding feed";
        case Refusal::not_divisor: return name + " must evenly divide the preceding feed's period";
        case Refusal::unmapped: return name + " has a bar that does not map to a chart bar";
        default: return AuxFinerFeed::text(refusal);
    }
}

AuxFinerFeeds::Failure AuxFinerFeeds::prepare_ranges(
        const Bar* chart, int count, const std::string& chart_tf,
        const std::string& first_tf) {
    for (std::size_t i = 0; i < feeds_.size(); ++i) {
        const auto& previous = i == 0 ? first_tf : feeds_[i - 1].timeframe();
        const auto refusal = feeds_[i].prepare_ranges(chart, count, chart_tf, previous);
        if (refusal != Refusal::none) return {i + 1, refusal};
    }
    return {0, Refusal::none};
}

void AuxFinerFeeds::clear_ranges() noexcept {
    for (auto& feed : feeds_) feed.clear_ranges();
}

}  // namespace pineforge
