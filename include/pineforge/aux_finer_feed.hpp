#pragma once
/*
 * aux_finer_feed.hpp -- a second, finer auxiliary bar feed for one run.
 *
 * A host that already carries one auxiliary feed (bars finer than the chart)
 * may carry a second one that is finer still. This class is that second feed:
 * it keeps the bars, checks them, cuts them into one slice per chart bar and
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
#include <pineforge/detail/feed_projection.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pineforge {

namespace detail {
using AuxOffsets = FeedColumn<std::size_t>;

// The bars of a finer feed, read in place: the caller's own rows, or a copy.
class AuxBars {
public:
    AuxBars() = default;
    // Without a copy the caller keeps the rows alive and unchanged.
    AuxBars(const Bar* bars, std::size_t count, bool copy);

    std::size_t size() const noexcept { return count_; }
    bool empty() const noexcept { return !count_; }
    const Bar* data() const noexcept { return rows_; }
    const Bar& operator[](std::size_t index) const noexcept { return rows_[index]; }
    std::int64_t timestamp(std::size_t index) const noexcept { return rows_[index].timestamp; }
    // The first bar at or after `time`.
    std::size_t lower_bound_time(std::int64_t time) const noexcept;
    operator FeedTimes() const noexcept { return rows_; }

    // The copy; empty when the rows are the caller's.
    const std::vector<Bar>& copied() const noexcept;
    // One word over the bars. It reads every one of them, so it is taken when
    // someone asks and kept: a run without a state hash needs none.
    std::uint64_t digest() const;

private:
    std::shared_ptr<const std::vector<Bar>> copy_;
    const Bar* rows_ = nullptr;
    std::size_t count_ = 0;
    mutable std::uint64_t digest_ = 0;  // 0: not taken
};

std::uint64_t aux_digest(const AuxBars&, const std::string& timeframe,
                         const AuxOffsets&, const AuxOffsets&);

// Both inputs are ordered. Emit each completed pair once, including
// the missing pair for every chart interval the walk skipped.
class AuxRanges {
public:
    AuxRanges(std::size_t count, std::size_t bytes, const std::string& directory,
              ScratchIoPolicy io)
        : count_(count), starts_(count, bytes, directory, io),
          ends_(count, bytes, directory, io) {}
    void record(std::size_t chart, std::size_t row);
    void finish(AuxOffsets& starts, AuxOffsets& ends);
private:
    void advance(std::size_t chart);
    std::size_t count_, current_ = 0;
    std::size_t begin_ = std::numeric_limits<std::size_t>::max(), end_ = begin_;
    AuxOffsets::Builder starts_, ends_;
};
} // namespace detail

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
    const std::vector<Bar>& bars() const noexcept { return bars_.copied(); }
    const detail::AuxBars& rows() const noexcept { return bars_; }
    const std::string& timeframe() const noexcept { return timeframe_; }
    int seconds() const noexcept { return seconds_; }

    // Borrow the run's chart until clear_ranges() or the next preparation.
    // Its timestamps must stay valid and fixed. Each open starts a slice;
    // a fixed period also bounds it. The last bar ends at `chart_end`, and
    // one of a fixed period at the end of that if it comes first; without
    // it the bar's nominal period, if it has one, bounds it. Ignore wider
    // coverage outside the chart. On a refusal no range is left.
    Refusal prepare_ranges(const Bar* chart_bars, int n_chart,
                           const std::string& chart_timeframe,
                           const std::string& coarser_timeframe,
                           std::optional<std::int64_t> chart_end = std::nullopt);
    void clear_ranges() noexcept;
    // Forget the borrowed chart and the cursor when the run's batch input is
    // released, and keep the digest, so a state hash read afterwards does not
    // move. slice() answers false until the next preparation.
    void release_chart() noexcept;

    // The slice [begin, end) of chart bar `chart_index`. False when the chart
    // bar holds no bar of this feed, or no range was prepared.
    bool slice(std::size_t chart_index, std::size_t& begin,
               std::size_t& end) const;

    // One word over the bars, the timeframe and the ranges, taken whenever
    // one of them is set (never while a run reads them).
    std::uint64_t digest() const noexcept { return digest_; }

private:
    struct Chart {
        const Bar* bars = nullptr;
        std::size_t count = 0;
        std::uint64_t period_ms = 0;

        std::size_t slice_end(const detail::AuxBars& rows, std::size_t index,
                              std::size_t first) const;
    };

    detail::AuxBars bars_;
    std::string timeframe_;
    int seconds_ = 0;
    Chart chart_;
    // Derived lookup cursor. An empty slice still has a next starting row.
    mutable std::size_t chart_index_ = std::numeric_limits<std::size_t>::max();
    mutable std::size_t chart_begin_ = 0;
    mutable std::size_t chart_end_ = 0;
    std::uint64_t digest_ = 1469598103934665603ULL;
};

}  // namespace pineforge
