/*
 * aux_finer_feed.cpp -- a second, finer auxiliary bar feed for one run.
 * See include/pineforge/aux_finer_feed.hpp for the contract.
 */

#include <pineforge/aux_finer_feed.hpp>

#include <pineforge/engine.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <limits>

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

detail::AuxBars::AuxBars(const Bar* bars, std::size_t count, bool copy)
    : rows_(bars), count_(count) {
    if (copy) {
        copy_ = std::make_shared<const std::vector<Bar>>(bars, bars + count);
        rows_ = copy_->data();
    }
}

std::uint64_t detail::AuxBars::digest() const {
    if (digest_) return digest_;
    BrokerStateHashSink f;
    f.u(count_);
    for (std::size_t i = 0; i < count_; ++i) {
        const auto& bar = rows_[i];
        f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close);
        f.d(bar.volume); f.i(bar.timestamp);
    }
    return digest_ = f.h;
}

std::size_t detail::AuxBars::lower_bound_time(std::int64_t time) const noexcept {
    const auto first = std::lower_bound(rows_, rows_ + count_, time,
        [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
    return static_cast<std::size_t>(first - rows_);
}

const std::vector<Bar>& detail::AuxBars::copied() const noexcept {
    static const std::vector<Bar> none;
    return copy_ ? *copy_ : none;
}

std::uint64_t detail::aux_digest(const AuxBars& bars, const std::string& timeframe,
                                 const AuxOffsets& starts, const AuxOffsets& ends) {
    BrokerStateHashSink f;
    f.h = bars.digest();
    f.s(timeframe);
    for (const auto* column : {&starts, &ends}) {
        f.u(column->size());
        for (std::size_t i = 0; i < column->size(); ++i) f.u((*column)[i]);
    }
    return f.h;
}

void detail::AuxRanges::advance(std::size_t chart) {
    while (current_ < chart) {
        starts_.append(begin_);
        ends_.append(end_);
        ++current_;
        begin_ = end_ = kNoBar;
    }
}

void detail::AuxRanges::record(std::size_t chart, std::size_t row) {
    advance(chart);
    if (begin_ == kNoBar) begin_ = row;
    end_ = row + 1;
}

void detail::AuxRanges::finish(AuxOffsets& starts, AuxOffsets& ends) {
    advance(count_);
    auto first = starts_.finish();
    ends = ends_.finish();
    starts = std::move(first);
}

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
    bars_ = {bars, static_cast<std::size_t>(n), true};
    timeframe_ = timeframe;
    seconds_ = seconds;
    clear_ranges();
    return Refusal::none;
}

void AuxFinerFeed::clear() noexcept {
    bars_ = {};
    timeframe_.clear();
    seconds_ = 0;
    clear_ranges();
}

void AuxFinerFeed::clear_ranges() noexcept {
    chart_ = {};
    chart_index_ = kNoBar;
    chart_begin_ = chart_end_ = 0;
    digest_ = detail::aux_digest(bars_, timeframe_, {}, {});
}

void AuxFinerFeed::release_chart() noexcept {
    chart_ = {};
    chart_index_ = kNoBar;
    chart_begin_ = chart_end_ = 0;
}

std::size_t AuxFinerFeed::Chart::slice_end(const detail::AuxBars& rows,
        std::size_t index, std::size_t first) const {
    // Subtract ordered timestamps as unsigned values so even the last
    // interval need not form an open + period beyond the timestamp range.
    const auto open = static_cast<std::uint64_t>(bars[index].timestamp);
    const auto width = index + 1 < count
        ? static_cast<std::uint64_t>(bars[index + 1].timestamp) - open : period_ms;
    if (!width) return rows.size();
    auto end = first;
    while (end < rows.size() && static_cast<std::uint64_t>(rows.timestamp(end)) - open < width)
        ++end;
    return end;
}

AuxFinerFeed::Refusal AuxFinerFeed::prepare_ranges(
        const Bar* chart_bars, int n_chart, const std::string& chart_timeframe,
        const std::string& coarser_timeframe, std::optional<std::int64_t> chart_end) {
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
    // up to the next chart bar's open, and the last one the time up to
    // chart_end. Only without it is the last one's nominal period taken.
    // On a fixed chart the last one ends there if that comes first.
    const int chart_seconds = fixed_seconds(chart_timeframe);
    const bool fixed_chart = chart_seconds > 0
        && calendar_period_for(chart_timeframe) == CalendarPeriod::NONE;
    const auto period_ms = static_cast<std::uint64_t>(chart_seconds) * 1000;
    Chart chart{chart_bars, static_cast<std::size_t>(n_chart), period_ms};
    if (chart_end) {
        const auto last_ms = static_cast<std::uint64_t>(*chart_end)
            - static_cast<std::uint64_t>(chart_bars[n_chart - 1].timestamp);
        chart.period_ms = fixed_chart ? std::min(period_ms, last_ms) : last_ms;
    }
    const auto first = bars_.lower_bound_time(chart_bars[0].timestamp);

    // Preserve aux_digest's column order without materializing either column.
    BrokerStateHashSink f;
    f.h = bars_.digest();
    f.s(timeframe_);
    for (bool ends : {false, true}) {
        f.u(chart.count);
        auto row = first;
        for (std::size_t i = 0; i < chart.count; ++i) {
            const auto begin = row;
            row = chart.slice_end(bars_, i, begin);
            if (row == begin) {
                f.u(kNoBar);
                continue;
            }
            // Rows are ordered. If any falls in a gap before the next
            // fixed open, the last row in this slice also falls there.
            if (!ends && fixed_chart && i + 1 < chart.count
                && static_cast<std::uint64_t>(bars_.timestamp(row - 1))
                     - static_cast<std::uint64_t>(chart_bars[i].timestamp) >= period_ms)
                return Refusal::unmapped;
            f.u(ends ? row : begin);
        }
    }
    chart_ = chart;
    digest_ = f.h;
    return Refusal::none;
}

bool AuxFinerFeed::slice(std::size_t chart_index, std::size_t& begin,
                         std::size_t& end) const {
    if (chart_index >= chart_.count) return false;
    if (chart_index != chart_index_) {
        const auto first = chart_index_ != kNoBar && chart_index == chart_index_ + 1
            ? chart_end_ : bars_.lower_bound_time(chart_.bars[chart_index].timestamp);
        chart_end_ = chart_.slice_end(bars_, chart_index, first);
        chart_begin_ = first;
        chart_index_ = chart_index;
    }
    if (chart_begin_ == chart_end_) return false;
    begin = chart_begin_;
    end = chart_end_;
    return true;
}

}  // namespace pineforge
