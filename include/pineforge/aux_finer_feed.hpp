#pragma once
/*
 * aux_finer_feed.hpp -- auxiliary bar feeds ordered by decreasing period.
 *
 * The host owns the first feed. For each finer feed, AuxFinerFeed
 * keeps the bars, checks them, cuts them into one slice per chart bar and
 * digests what it holds. It decides nothing about who reads a slice: the host
 * that owns the instance does.
 *
 * The rules it enforces:
 *   - install(): a fixed positive timeframe, at least one bar, and stamps
 *     that strictly increase;
 *   - prepare_ranges(): the timeframe is strictly finer than the coarser
 *     feed's and divides it, the chart stamps strictly increase, and every
 *     bar inside the chart's span belongs to exactly one chart bar.
 *
 * A host that never installs the feed never constructs this class, so a run
 * without it is the run it was before.
 */

#include <pineforge/bar.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pineforge {

class AuxFinerFeed {
public:
    // Why install() or prepare_ranges() refused. `none` is acceptance.
    enum class Refusal {
        none,
        shape,        // no bars, a negative count or an empty timeframe
        timeframe,    // the timeframe is not a fixed positive period
        order,        // the stamps do not strictly increase
        no_chart,     // no chart bar to cut the feed against
        not_finer,    // not strictly finer than the coarser feed
        not_divisor,  // does not divide the coarser feed's timeframe
        chart_order,  // the chart stamps do not strictly increase
        unmapped,     // a bar inside the chart's span belongs to no chart bar
    };

    // A refusal's `reason` value in the feed-refusal vocabulary of the
    // run-failure registry (the values the first auxiliary feed reports for
    // the same faults), and its sentence. `unmapped` has no reason value: it
    // is reported as an invariant, as the first feed reports it.
    static const char* reason(Refusal refusal) noexcept;
    static const char* text(Refusal refusal) noexcept;

    // Copies `n` bars of `timeframe`. On a refusal the feed keeps what it
    // held. clear() drops the bars and the ranges.
    Refusal install(const Bar* bars, int n, const std::string& timeframe);
    void clear() noexcept;

    bool enabled() const noexcept { return !bars_.empty(); }
    const std::vector<Bar>& bars() const noexcept { return bars_; }
    const std::string& timeframe() const noexcept { return timeframe_; }
    int seconds() const noexcept { return seconds_; }

    // Cuts the bars into one slice per chart bar: a bar belongs to the latest
    // chart bar that opens at or before it, for at most one chart period. A
    // bar before the first chart bar, or after the last one's period, is
    // outside the run and ignored. On a refusal no range is left.
    Refusal prepare_ranges(const Bar* chart_bars, int n_chart,
                           const std::string& chart_timeframe,
                           const std::string& coarser_timeframe);
    void clear_ranges() noexcept;

    // The slice [begin, end) of chart bar `chart_index`. False when the chart
    // bar holds no bar of this feed, or no range was prepared.
    bool slice(std::size_t chart_index, std::size_t& begin,
               std::size_t& end) const noexcept;

    // One word over the bars, the timeframe and the ranges, taken whenever
    // one of them is set (never while a run reads them).
    std::uint64_t digest() const noexcept { return digest_; }

private:
    void refresh_digest() noexcept;

    std::vector<Bar> bars_;
    std::string timeframe_;
    int seconds_ = 0;
    std::vector<std::size_t> chart_begin_;
    std::vector<std::size_t> chart_end_;
    std::uint64_t digest_ = 1469598103934665603ULL;
};

// Slot zero has its own chart mapping in the host. The remaining slots
// are contiguous and numbered from one, including in the public setter.
class AuxFinerFeeds {
public:
    using Refusal = AuxFinerFeed::Refusal;
    struct Failure {
        std::size_t slot;
        Refusal refusal;
        std::string text() const;
    };

    Failure install(std::size_t slot, const Bar* bars, int n, const std::string& timeframe);
    void clear_from(std::size_t slot);
    std::size_t size() const noexcept { return feeds_.size(); }
    const AuxFinerFeed& at(std::size_t slot) const { return feeds_.at(slot - 1); }

    // Zero keeps the original input. A two-feed run has always used that
    // input for requests at least as long as it, even off its grid.
    std::size_t route(int requested_seconds, int first_seconds) const noexcept;
    Failure prepare_ranges(const Bar* chart, int count, const std::string& chart_tf,
                           const std::string& first_tf);
    void clear_ranges() noexcept;

private:
    std::vector<AuxFinerFeed> feeds_;
};

}  // namespace pineforge
