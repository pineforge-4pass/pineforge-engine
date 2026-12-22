/*
 * ta_extremes_volume.cpp — range extremes + cumulative + volume: Highest, Lowest, HighestBars, LowestBars, AllTimeMax, AllTimeMin, Median, Range, Mode, Cum, PivotHigh, PivotLow, OBV, AccDist, NVI, PVI, PVT, WAD, WVAD, III, VWAP
 *
 * Carved out of ta.cpp during the v0.1 file-split (phase 6) so the
 * 66-class TA library becomes navigable. Every class declared in
 * <pineforge/ta.hpp> is implemented in exactly one of the ta_*.cpp
 * partitions.
 */

#include <pineforge/ta.hpp>
#include <pineforge/na.hpp>
#include <pineforge/timeframe.hpp>
#include <pineforge/detail/ta_lookback.hpp>
#include "runtime_ambient.hpp"
#include "ta_observation_count.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace pineforge {
namespace internal {

// The library's per-thread runtime state (runtime_ambient.hpp). Defined here,
// beside ta::bar_context, whose ring reads are its most frequent access.
thread_local ThreadRuntimeAmbient tl_runtime_ambient;

RuntimeAmbient* install_runtime_ambient(RuntimeAmbient& block) noexcept {
    ThreadRuntimeAmbient& thread = tl_runtime_ambient;
    RuntimeAmbient* const covered = thread.installed;
    block = covered ? *covered : thread.own;
    thread.installed = &block;
    return covered;
}

void uninstall_runtime_ambient(RuntimeAmbient& block, RuntimeAmbient* covered) noexcept {
    ThreadRuntimeAmbient& thread = tl_runtime_ambient;
#ifndef NDEBUG
    // Blocks leave in the reverse order they came: the block removed is the
    // one in force on this thread (a nested pump has handed its own back).
    // Debug builds hold that order; release builds pay nothing for it.
    if (thread.installed != &block) std::abort();
#endif
    (covered ? *covered : thread.own) = block;
    thread.installed = covered;
}

}  // namespace internal

namespace ta {

// --- Bar-addressed extremum ring (Highest / Lowest / HighestBars / LowestBars) ---
// The historical ring description below applies to BarRing.
//
// TradingView's rule (see <pineforge/ta.hpp> bar_context()): a window call site
// owns K = length + 1 slots addressed by bar_index % K; a call on bar b writes
// slot[b % K] = src and reads the extremum over the slots (b - k) % K, k in
// [0, length). Every-bar callers get the positional window; an na input is
// written and POISONS the ring: the answer is the extremum over the members
// newer than the newest na slot (na on the na bar itself), and na while the
// window has not formed — pinned 2026-09-04 on NYSE:US_EQ_B 1D (every-bar
// ta.lowest / ta.highest over `bar_index % 4 == 0 ? na : low`, 20/20: equal
// on the bar after each gap, a single live member). Conditional callers
// (inside an ``if`` that does not run every bar) keep stale values in the
// slots they did not rewrite, read never-written slots as 0, and are na iff
// bar_index < length - 1 — pinned 2026-09-03 on NYSE:US_EQ_B 1D (cadence-7 39/39,
// cadence-9 30/30 entry sizes) and 2026-09-04 on BTCUSDT / XAUUSD 1D
// (cadence 13, every source kind 13/13).
// The slots are read through a cached extremum with an implied bar: a src
// that strictly beats the cache takes it without reading the slots (aged or
// not); otherwise an aged-out cache (by bars, not calls) rescans the slots
// oldest first and re-caches (best, bar - k_best); otherwise the cache is
// kept, leaving aliased stale slots unread — pinned 2026-09-04 on NYSE:US_EQ_B 1D
// (8 tapes 696/696: t382 `m = bar_index % 49; m < 4 or 37 <= m < 47 or
// m == 48`, ta.lowest(low, 10) -> synthetic bars 48..51 keep 25.00 over bar 3's
// aliased 24.00, bar 52 rescans to 24.00), BINANCE:ETHUSDT.P 15 (82/82) and
// a third-party BBWP ETH replay (593/593; the plain ring 587).

BarContext& bar_context() {
    // Per thread (internal::runtime_ambient: the thread's own block, or the
    // one a running pump installed) so parallel in-process engines never
    // cross-contaminate; default "not installed" keeps standalone objects on
    // their own cadence.
    return internal::runtime_ambient().bar_context;
}

BarContextScope::BarContextScope(long long bar_index, long long origin)
    : previous_(bar_context()) {
    BarContext& ctx = bar_context();
    ctx.installed = true;
    // Sparse call windows use this chart index for offsets to the newest
    // equal extreme, and this origin for warmup even when calls skip bars.
    ctx.bar_index = bar_index;
    ctx.origin = origin;
}

BarContextScope::~BarContextScope() {
    bar_context() = previous_;
}

namespace {

inline std::size_t ring_slot(long long bar, long long K) {
    long long m = bar % K;
    if (m < 0) m += K;
    return static_cast<std::size_t>(m);
}

std::size_t mode_table_capacity(int length) {
    const std::size_t required =
        length > 0 ? static_cast<std::size_t>(length) * 2 + 1 : 8;
    return std::max<std::size_t>(8, required);
}

}  // namespace

ExtremeRing::ExtremeRing(int length, WindowCacheCapacity cache)
    : length_(length),
      values_(length > 0 ? static_cast<std::size_t>(length) + 1 : 0, 0.0, cache) {}

ExtremeRing::Result ExtremeRing::update(double src, bool advance, bool want_max) {
    Result out{na<double>(), 0};
    if (length_ <= 0) return out;

    long long bar;
    long long origin;
    const BarContext& ctx = bar_context();
    if (ctx.installed) {
        bar = ctx.bar_index;
        origin = ctx.origin;
    } else {
        // No context: every compute() is its own bar and recompute() rewrites
        // the current one (a pristine recompute() counts as the first bar) —
        // the previous positional-deque cadence, byte for byte.
        if (advance || !has_written_) ++own_bar_;
        bar = own_bar_;
        origin = 0;
    }

    const auto K = static_cast<std::size_t>(length_) + 1;
    values_.write(lap_.slot(bar, K), src);
    has_written_ = true;
    // The cached extremum {cval_, cbar_} is maintained on every call, warmup
    // included (r5g8: bar 13 answers bar 4's 9.00 cached while still na).
    // A recompute() on the bar the cache was last touched restores the
    // pre-bar cache first, so every tick of one bar re-applies from the same
    // starting point (magnifier compute -> recompute).
    if (bar != cache_seen_bar_) {
        if (bar != cache_seen_bar_ + 1) run_first_bar_ = bar;
        cache_seen_bar_ = bar;
        saved_cached_ = cached_;
        saved_cval_ = cval_;
        saved_cbar_ = cbar_;
    } else {
        cached_ = saved_cached_;
        cval_ = saved_cval_;
        cbar_ = saved_cbar_;
    }
    const auto rescan = [&]() {
        // Oldest slot first with a strict comparison: ties resolve to the
        // oldest member, exactly as the deque scan did (only the *Bars
        // offsets can tell).
        double best = na<double>();
        int best_k = 0;
        auto next = lap_.slot(bar - (length_ - 1), K);
        for (int k = length_ - 1; k >= 0; --k) {
            const std::size_t i = next;
            if (++next == K) next = 0;
            // Never written reads as 0 -- pinned 2026-09-04 on BINANCE:BTCUSDT
            // 1D (`if bar_index % 13 == 5: v = ta.lowest(low, 10)`: every call
            // answers 0 while the window holds never-written slots; the same
            // cadence's ta.highest(-close, 10) answers 0 too, ta.highest(high,
            // 10) is unaffected) and re-pinned on OANDA:XAUUSD 1D for every
            // source kind (low, close - 2000, sma(close, 5), low[1], hl2, the
            // sign-mixed sma(close, 5) - close: 13/13 each). Every reference
            // tape in the population is a deep-backtest run that starts
            // cold at the range start, so this is the rule the campaign
            // grades against (the round-5 "skip" reading was wrong:
            // shiroi-qqe's stops on five 1D lanes are TV's SL = 0 from
            // exactly these reads).
            const double v = values_.read(i);
            if (is_na(v)) {
                // A slot WRITTEN with na poisons the running extremum; the
                // next (newer) slot restarts it -- so the answer is the
                // extremum over the slots newer than the newest na slot in
                // the window, never-written 0s among them included, and na
                // when the newest slot is itself na (pinned 2026-09-04 on
                // OANDA:XAUUSD 1D: `ta.lowest(sma(close, 14), 10)` at cadence
                // 13 answers 0 on bars 31..70 -- never-written slots newer
                // than bar 5's na -- 3357.6 = src on bar 83 when the na slot
                // sits at k = 1, and 2998 on bars 109..148, the stale bar-18
                // write once it is newer than the na slot; leading-na sites
                // 7 x 13/13, the market-logic osc replica 32/32).
                best = na<double>();
                best_k = k;
                continue;
            }
            if (is_na(best) || (want_max ? v > best : v < best)) {
                best = v;
                best_k = k;
            }
        }
        cval_ = best;
        cbar_ = bar - best_k;    // the implied bar of an aliased slot
    };
    if (!cached_ || is_na(src)) {
        // The first call caches (src, b). An na src does the same on every
        // call: the na write POISONS the cache -- (na, b) -- so the call
        // answers na and the next valid call restarts from its own src
        // below, whatever the cache held and however young it was (pinned
        // 2026-09-04 on NYSE:US_EQ_B 1D, every-bar `x = bar_index % 4 == 0 ? na :
        // low`: ta.lowest(x, 5) == ta.highest(x, 5) on the bar after each na
        // bar, 20/20 -- a synthetic bar 9 answers 25.00, where the untouched
        // 3-bar-old cache would have said 24.00; and on OANDA:XAUUSD 15 the
        // inserted `ta.lowest(na, 10)` calls answer na, 34/34).
        cached_ = true;
        cval_ = src;
        cbar_ = bar;
    } else if (is_na(cval_) || (want_max ? src > cval_ : src < cval_)) {
        // A strictly new extremum takes the cache without reading the slots,
        // aged-out cache or not (ETH bar 4990). Ties never displace it. A
        // poisoned (na) cache is taken by any valid src -- the restart: bar
        // 18 of the sma(close, 14) site answers 2998, its own src, although
        // the never-written slot one behind it would read 0 in a rescan.
        cval_ = src;
        cbar_ = bar;
    } else if (bar - cbar_ >= static_cast<long long>(length_)) {
        // The cached extremum has aged out of the window (by bars, not
        // calls): rescan the slots, aliasing and poison included.
        // There is no else: a cache younger than `length` bars that src did
        // not beat is left exactly as it stands.
        rescan();
    }
    // na until the context has seen `length` bars (TV: bar_index < length - 1;
    // `origin` keeps a range-truncated feed warming up over its own bars).
    if (bar - origin < static_cast<long long>(length_) - 1) return out;
    out.value = cval_;
    out.bars_back = static_cast<int>(bar - cbar_);
    return out;
}

// --- Highest ---

Highest::Highest(int length, ExtremeWindow window) : core_(length, window) {}

double Highest::compute(double src) {
    // CallWindow ranks only present samples, so an na input leaves the
    // preceding high in the window. After chart warmup one present value
    // suffices even when fewer than length calls have supplied values.
    // With no present values there is still no high.
    if (auto* calls = core_.calls()) return calls->compute(src);
    auto& ring_ = core_.bars();
    return ring_.update(src, /*advance=*/true, /*want_max=*/true).value;
}

double Highest::recompute(double src) {
    if (auto* calls = core_.calls()) return calls->recompute(src);
    auto& ring_ = core_.bars();
    return ring_.update(src, /*advance=*/false, /*want_max=*/true).value;
}

// --- Lowest ---
// CallWindow skips missing inputs; BarRing retains the positional write.

Lowest::Lowest(int length, ExtremeWindow window) : core_(length, window) {}

double Lowest::compute(double src) {
    if (auto* calls = core_.calls()) return calls->compute(src);
    auto& ring_ = core_.bars();
    return ring_.update(src, /*advance=*/true, /*want_max=*/false).value;
}

double Lowest::recompute(double src) {
    if (auto* calls = core_.calls()) return calls->recompute(src);
    auto& ring_ = core_.bars();
    return ring_.update(src, /*advance=*/false, /*want_max=*/false).value;
}

namespace {

// A left neighbour can tie the pivot, but every right neighbour must
// confirm the turn. High and low differ only in the direction of order.
template<class Better>
double confirmed_pivot(const detail::TaSamples& window, int left, int right, Better better) {
    const auto at = static_cast<std::size_t>(left);
    const auto total = at + static_cast<std::size_t>(right) + 1;
    if (window.size() < total) return na<double>();
    const double pivot = window[at];
    if (is_na(pivot)) return na<double>();

    // Missing values in the left warmup do not compete with the pivot.
    auto value = window.begin();
    for (std::size_t i = 0; i < at; ++i, ++value) {
        if (!is_na(*value) && better(*value, pivot)) return na<double>();
    }
    ++value; // the pivot itself
    for (std::size_t i = at + 1; i < total; ++i, ++value) {
        if (is_na(*value) || !better(pivot, *value)) return na<double>();
    }
    return pivot;
}

}  // namespace

// --- PivotHigh ---

PivotHigh::PivotHigh(int left_bars, int right_bars)
    : left_bars_(left_bars), right_bars_(right_bars) {}

double PivotHigh::compute(double src) {
    // A negative bar count on either side describes no window: nothing is
    // kept, no candidate slot exists, and the value is na on every bar.
    if (left_bars_ < 0 || right_bars_ < 0) {
        return na<double>();
    }
    buffer_.push_back(src);

    const long long total = static_cast<long long>(left_bars_) + right_bars_ + 1;
    while (static_cast<long long>(buffer_.size()) > total) {
        buffer_.pop_front();
    }

    // Pivot candidate rules (validated against TradingView's `ta.pivothigh`
    // semantics by exporting per-bar pivot_high values from a TV indicator
    // and diffing against this engine).
    //
    // LEFT side: only a left VALUE above the candidate rejects it. Equal highs
    // are allowed (non-strict): TV reports the right-most bar of a flat-top, one
    // bar after the run. A left bar with no value (na: the source's own warm-up)
    // does not compete, as on TradingView -- tests/test_ta_pivot_na_left_window.cpp.
    //
    // RIGHT side: equal-high right bars invalidate the candidate (strict).
    // While the flat-top continues to the right, no pivot has yet been
    // confirmed; the pivot is reported only on the bar AFTER the
    // flat-top finishes.
    return confirmed_pivot(buffer_, left_bars_, right_bars_, std::greater<double>{});
}

// --- PivotLow ---

PivotLow::PivotLow(int left_bars, int right_bars)
    : left_bars_(left_bars), right_bars_(right_bars) {}

double PivotLow::compute(double src) {
    // A negative bar count on either side describes no window: nothing is
    // kept, no candidate slot exists, and the value is na on every bar.
    if (left_bars_ < 0 || right_bars_ < 0) {
        return na<double>();
    }
    buffer_.push_back(src);

    const long long total = static_cast<long long>(left_bars_) + right_bars_ + 1;
    while (static_cast<long long>(buffer_.size()) > total) {
        buffer_.pop_front();
    }

    return confirmed_pivot(buffer_, left_bars_, right_bars_, std::less<double>{});
}

// --- Cum (Cumulative Sum) ---
// saved_sum_ mirrors the initial committed sum_ (see RMA::RMA) so a
// recompute() before the first compute() restores a well-defined pristine
// state instead of reading uninitialized save-state.
Cum::Cum() : sum_(0.0), saved_sum_(0.0) {}

double Cum::compute(double src) {
    saved_sum_ = sum_;
    if (is_na(src)) return na<double>();
    sum_ += src;
    return sum_;
}

// --- All-time max/min (chart series) ---
// saved_* mirror the initial committed state (see RMA::RMA) so a recompute()
// before the first compute() restores a well-defined pristine state.
AllTimeMax::AllTimeMax()
    : max_(na<double>()), has_(false),
      saved_max_(na<double>()), saved_has_(false) {}

double AllTimeMax::compute(double src) {
    saved_max_ = max_;
    saved_has_ = has_;
    if (is_na(src)) {
        return has_ ? max_ : na<double>();
    }
    if (!has_) {
        max_ = src;
        has_ = true;
    } else if (src > max_) {
        max_ = src;
    }
    return max_;
}

// saved_* mirror the initial committed state (see RMA::RMA) so a recompute()
// before the first compute() restores a well-defined pristine state.
AllTimeMin::AllTimeMin()
    : min_(na<double>()), has_(false),
      saved_min_(na<double>()), saved_has_(false) {}

double AllTimeMin::compute(double src) {
    saved_min_ = min_;
    saved_has_ = has_;
    if (is_na(src)) {
        return has_ ? min_ : na<double>();
    }
    if (!has_) {
        min_ = src;
        has_ = true;
    } else if (src < min_) {
        min_ = src;
    }
    return min_;
}

// --- Median ---

Median::Median(int length)
    : length_(length),
      scratch_(length > 0 ? static_cast<std::size_t>(length) : 0, detail::ta_share(2, 1)) {}

namespace {

// Ascending values: `leaving`, one of them, goes and `entering` takes the
// place its size gives it. Only what stands between the two moves.
void exchange(double* values, std::size_t count, double leaving, double entering) {
    const auto below = [=](double value) {
        return static_cast<std::size_t>(std::lower_bound(values, values + count, value) - values);
    };
    auto from = below(leaving);
    // Of zeros with both signs the one with this sign goes.
    while (std::signbit(values[from]) != std::signbit(leaving)) ++from;
    auto to = below(entering);
    if (to > from) {
        --to;
        std::memmove(values + from, values + from + 1, (to - from) * sizeof(double));
    } else {
        std::memmove(values + to + 1, values + to, (from - to) * sizeof(double));
    }
    values[to] = entering;
}

bool zeros_of_both_signs(const double* values, std::size_t count) {
    const double* const end = values + count;
    const double* zero = std::lower_bound(values, end, 0.0);
    const bool negative = zero != end && std::signbit(*zero);
    for (; zero != end && *zero == 0.0; ++zero) {
        if (std::signbit(*zero) != negative) return true;
    }
    return false;
}

}  // namespace

double Median::middle() const {
    const auto n = buffer_.size();
    if (n % 2 == 1) {
        return scratch_[n / 2];
    }
    return (scratch_[n / 2 - 1] + scratch_[n / 2]) / 2.0;
}

// The bar put `entering` into the full window, where `leaving` was before.
double Median::calculate(double leaving, double entering) {
    const int n = static_cast<int>(buffer_.size());
    if (n <= 0) return na<double>();

    if (double* const held = ordered_ ? scratch_.flat() : nullptr) {
        exchange(held, n, leaving, entering);
        const double value = middle();
        // Which of two zeros stands in the middle, only the sort below says.
        if (value != 0.0 || !zeros_of_both_signs(held, n)) return value;
    }

    // Should a read fail on the way, the next bar sorts anew.
    ordered_ = false;
#ifdef PINEFORGE_READ_COUNTERS
    detail::read_counters::Scan scan("median.copy");
#endif
    for (int i = 0; i < n; ++i) scratch_.write(i, buffer_[i]);
    // Keep the same sort and input order: the sign of a tied zero is visible.
#ifdef PINEFORGE_READ_COUNTERS
    scan.phase("median.sort");
#endif
    scratch_.sort(std::less<double>{});
    ++sorts_;
    ordered_ = true;
#ifdef PINEFORGE_READ_COUNTERS
    scan.phase("median.select");
#endif
    return middle();
}

double Median::compute(double src) {
    // A push that fails half-way leaves a window the block doesn't belong to.
    const bool ordered = std::exchange(ordered_, false);
    const bool entered = bar_.push(buffer_, src, length_);
    ordered_ = ordered;
    if (!entered || (int)buffer_.size() < length_) {
        return na<double>();
    }

    return calculate(bar_.evicted(), src);
}

// --- HighestBars ---
// BarRing:
// Same ring as Highest; the result is the slot distance k of the extremum
// (0 = the current bar, negative offsets as TV reports them). An na input is
// written (it poisons the ring) and answers na on that bar; afterwards the
// offset is the bars-since of the extremum among the non-poisoned members --
// 0 on the restart bar, the rescan's k (a never-written 0 slot included)
// once the cache has aged.
// CallWindow returns the offset to the winning call's actual chart bar.

HighestBars::HighestBars(int length, ExtremeWindow window) : core_(length, window) {}

double HighestBars::compute(double src) {
    if (auto* calls = core_.calls()) return calls->compute(src);
    auto& ring_ = core_.bars();
    const ExtremeRing::Result r = ring_.update(src, /*advance=*/true, /*want_max=*/true);
    if (is_na(src) || is_na(r.value)) return na<double>();
    return -static_cast<double>(ring_.first_window_bars_back(r));
}

double HighestBars::recompute(double src) {
    if (auto* calls = core_.calls()) return calls->recompute(src);
    auto& ring_ = core_.bars();
    const ExtremeRing::Result r = ring_.update(src, /*advance=*/false, /*want_max=*/true);
    if (is_na(src) || is_na(r.value)) return na<double>();
    return -static_cast<double>(ring_.first_window_bars_back(r));
}

// --- LowestBars ---

LowestBars::LowestBars(int length, ExtremeWindow window) : core_(length, window) {}

double LowestBars::compute(double src) {
    if (auto* calls = core_.calls()) return calls->compute(src);
    auto& ring_ = core_.bars();
    const ExtremeRing::Result r = ring_.update(src, /*advance=*/true, /*want_max=*/false);
    if (is_na(src) || is_na(r.value)) return na<double>();
    return -static_cast<double>(ring_.first_window_bars_back(r));
}

double LowestBars::recompute(double src) {
    if (auto* calls = core_.calls()) return calls->recompute(src);
    auto& ring_ = core_.bars();
    const ExtremeRing::Result r = ring_.update(src, /*advance=*/false, /*want_max=*/false);
    if (is_na(src) || is_na(r.value)) return na<double>();
    return -static_cast<double>(ring_.first_window_bars_back(r));
}

// --- OBV ---
double OBV::compute(double close, double volume) {
    saved_sum_ = sum_;
    saved_prev_close_ = prev_close_;
    saved_bar_count_ = bar_count_;
    if (is_na(close) || is_na(volume)) return na<double>();
    // TradingView's OBV term needs the previous bar's close, so the first bar has no value.
    if (bar_count_ == 0) {
        prev_close_ = close;
        bar_count_ = 1;
        return na<double>();
    }
    if (close > prev_close_) sum_ += volume;
    else if (close < prev_close_) sum_ -= volume;
    prev_close_ = close;
    detail::advance_observation_count(bar_count_);
    return sum_;
}

// --- AccDist ---
double AccDist::compute(double high, double low, double close, double volume) {
    saved_sum_ = sum_;
    if (is_na(high) || is_na(low) || is_na(close) || is_na(volume)) return na<double>();
    double range = high - low;
    if (range == 0.0) return sum_;
    double mfm = ((close - low) - (high - close)) / range;
    sum_ += mfm * volume;
    return sum_;
}

// --- NVI ---
double NVI::compute(double close, double volume) {
    saved_nvi_ = nvi_;
    saved_prev_close_ = prev_close_;
    saved_prev_volume_ = prev_volume_;
    saved_bar_count_ = bar_count_;
    if (is_na(close) || is_na(volume)) return na<double>();
    if (volume < prev_volume_ && prev_close_ != 0.0) {
        nvi_ += (close - prev_close_) / prev_close_ * nvi_;
    }
    prev_close_ = close;
    prev_volume_ = volume;
    detail::advance_observation_count(bar_count_);
    return nvi_;
}

// --- PVI ---
double PVI::compute(double close, double volume) {
    saved_pvi_ = pvi_;
    saved_prev_close_ = prev_close_;
    saved_prev_volume_ = prev_volume_;
    saved_bar_count_ = bar_count_;
    if (is_na(close) || is_na(volume)) return na<double>();
    if (volume > prev_volume_ && prev_close_ != 0.0) {
        pvi_ += (close - prev_close_) / prev_close_ * pvi_;
    }
    prev_close_ = close;
    prev_volume_ = volume;
    detail::advance_observation_count(bar_count_);
    return pvi_;
}

// --- PVT ---
double PVT::compute(double close, double volume) {
    saved_pvt_ = pvt_;
    saved_prev_close_ = prev_close_;
    if (is_na(close) || is_na(volume)) return na<double>();
    // TradingView's PVT term needs the previous bar, so the first bar has no value.
    if (is_na(prev_close_)) { prev_close_ = close; return na<double>(); }
    if (prev_close_ != 0.0) {
        pvt_ += ((close - prev_close_) / prev_close_) * volume;
    }
    prev_close_ = close;
    return pvt_;
}

// --- WAD ---
double WAD::compute(double high, double low, double close) {
    saved_wad_ = wad_;
    saved_prev_close_ = prev_close_;
    if (is_na(high) || is_na(low) || is_na(close)) return na<double>();
    double true_high = std::max(high, prev_close_);
    double true_low = std::min(low, prev_close_);
    double gain = 0.0;
    if (close > prev_close_) gain = close - true_low;
    else if (close < prev_close_) gain = close - true_high;
    wad_ += gain;
    prev_close_ = close;
    return wad_;
}

// --- WVAD ---
double WVAD::compute(double open, double high, double low, double close, double volume) {
    if (is_na(open) || is_na(high) || is_na(low) || is_na(close) || is_na(volume))
        return na<double>();
    double range = high - low;
    if (range == 0.0) return 0.0;
    return (close - open) / range * volume;
}

// --- III ---
// Intraday Intensity Index. Pine's `ta.iii` per-bar formula
// (per the official reference manual):
//   ((close - low) - (high - close)) / (high - low) * volume
// = (2*close - high - low) / (high - low) * volume.
// Volume MULTIPLIES the close-position ratio; the previous version
// divided, producing values ~1e-6 instead of TV's ~1e+4 magnitudes
// (caught by the TA correctness sweep against TV — every bar diverged).
double III::compute(double high, double low, double close, double volume) {
    if (is_na(high) || is_na(low) || is_na(close) || is_na(volume))
        return na<double>();
    double range = high - low;
    if (range == 0.0) return 0.0;
    return (2.0 * close - high - low) / range * volume;
}

// --- VWAP ---
// Pine v6 `ta.vwap(source)` defaults to a Daily anchor — the cumulator
// resets at the start of every SESSION day of the symbol (the UTC day on
// a 24x7 UTC symbol; 17:00 ET on OANDA forex; 09:30 ET RTH on NASDAQ
// equities — `anchor = timeframe.change("1D")` evaluates on the symbol's
// own daily bar). Earlier the engine treated VWAP as a single chart-wide
// cumulator, which produced values that drifted from TV by ~30% on
// intra-day bars; then it reset on UTC-day boundaries, which is right for
// the crypto corpus only. A timestamp uses the bound input day or UTC; the
// tz/session overloads key on the bar's trading date where a day on file
// holds the bar (internal::TradingCalendarScope::held_in_force: the served
// daily feed, then the symbol calendar), so the sums restart on the first bar
// of the trading day, the evening reopen of a session that opens the evening
// before. A bar no day on file holds keys on session_day_index plus the
// session's trading-date shift (one constant per session, so those bars keep
// their boundaries), which is the identical integer division for tz="UTC" + no
// session. Even a missing price belongs to its day: it makes the weighted
// sums missing until the next day starts.
void VWAP::roll_anchor(int64_t day) {
    if (anchor_day_ == std::numeric_limits<int64_t>::min()) {
        anchor_day_ = day;
    } else if (day != anchor_day_) {
        cum_pv_ = 0.0;
        cum_vol_ = 0.0;
        cum_pv_sq_ = 0.0;
        anchor_day_ = day;
    }
}

namespace {
void add_vwap_sample(double src, double volume, double& pv, double& pv_sq, double& weight) {
    if (is_na(src)) src = na<double>();
    pv += src * volume;
    pv_sq += src * src * volume;
    weight += volume;
}
}  // namespace

double VWAP::compute(double src, double volume, int64_t timestamp_ms) {
    saved_cum_pv_ = cum_pv_;
    saved_cum_vol_ = cum_vol_;
    saved_cum_pv_sq_ = cum_pv_sq_;
    saved_anchor_day_ = anchor_day_;
    if (is_na(volume)) return na<double>();
    roll_anchor(internal::TradingCalendarScope::input_date(timestamp_ms).value_or(timestamp_ms / kMsPerDay - (timestamp_ms % kMsPerDay < 0)));
    add_vwap_sample(src, volume, cum_pv_, cum_pv_sq_, cum_vol_);
    if (cum_vol_ == 0.0) return na<double>();
    return cum_pv_ / cum_vol_;
}

double VWAP::compute(double src, double volume, int64_t timestamp_ms,
                     const std::string& tz, const std::string& session) {
    saved_cum_pv_ = cum_pv_;
    saved_cum_vol_ = cum_vol_;
    saved_cum_pv_sq_ = cum_pv_sq_;
    saved_anchor_day_ = anchor_day_;
    if (is_na(volume)) return na<double>();
    // A bar no day on file holds counts its session day on the trading-date
    // count: the session's shift is one constant, so its own boundaries stay.
    const auto trading_date = internal::TradingCalendarScope::held_in_force(timestamp_ms, tz, session);
    roll_anchor(trading_date ? *trading_date
                             : session_day_index(timestamp_ms, tz, session)
                                   + internal::session_trading_date_shift_days(session));
    add_vwap_sample(src, volume, cum_pv_, cum_pv_sq_, cum_vol_);
    if (cum_vol_ == 0.0) return na<double>();
    return cum_pv_ / cum_vol_;
}

namespace {
VWAPBandsResult vwap_bands(double mean, double sum_sq, double weight, double stdev_mult) {
    if (std::isnan(mean)) return {mean, mean, mean};
    double variance = sum_sq / weight - mean * mean;
    if (variance < 0.0) variance = 0.0;  // guard against floating-point underflow
    double stdev = std::sqrt(variance);
    double band_offset = stdev_mult * stdev;
    return {mean, mean + band_offset, mean - band_offset};
}
}  // namespace

VWAPBandsResult VWAP::compute_bands(double src, double volume, int64_t timestamp_ms, double stdev_mult,
                                    const std::string& tz, const std::string& session) {
    const double mean = compute(src, volume, timestamp_ms, tz, session);
    return vwap_bands(mean, cum_pv_sq_, cum_vol_, stdev_mult);
}

VWAPBandsResult VWAP::compute_bands(double src, double volume, int64_t timestamp_ms, double stdev_mult) {
    const double mean = compute(src, volume, timestamp_ms);
    return vwap_bands(mean, cum_pv_sq_, cum_vol_, stdev_mult);
}

// --- Anchored VWAP ---
// VWAP's sums, restarted by the caller's anchor instead of a calendar day:
// the anchored bar clears them and then enters them, so it starts the new
// accumulation, and nothing is answered before the first anchored bar. The
// sums use VWAP's exact expressions, which is what makes an anchor on VWAP's
// own reset bars reproduce it bit for bit.
bool AnchoredVWAP::accumulate(double src, double volume, bool anchor) {
    saved_cum_pv_ = cum_pv_;
    saved_cum_vol_ = cum_vol_;
    saved_cum_pv_sq_ = cum_pv_sq_;
    saved_started_ = started_;
    if (anchor) {
        cum_pv_ = 0.0;
        cum_vol_ = 0.0;
        cum_pv_sq_ = 0.0;
        started_ = true;
    }
    if (!started_ || is_na(volume)) return false;
    add_vwap_sample(src, volume, cum_pv_, cum_pv_sq_, cum_vol_);
    return cum_vol_ != 0.0;
}

double AnchoredVWAP::compute(double src, double volume, bool anchor) {
    if (!accumulate(src, volume, anchor)) return na<double>();
    return cum_pv_ / cum_vol_;
}

VWAPBandsResult AnchoredVWAP::compute_bands(double src, double volume, bool anchor,
                                            double stdev_mult) {
    const double mean = compute(src, volume, anchor);
    return vwap_bands(mean, cum_pv_sq_, cum_vol_, stdev_mult);
}

// --- Mode ---
Mode::Mode(int length)
    : length_(length), counts_(mode_table_capacity(length), detail::ta_share(2, 1)) {}

void Mode::add_count(double value) {
    if (counts_.empty()) return;

    const std::size_t slot_count = counts_.size();
    std::size_t slot = std::hash<double>{}(value) % slot_count;
    std::size_t first_deleted = slot_count;
    for (std::size_t probe = 0; probe < slot_count; ++probe) {
        auto entry = counts_[slot];
        if (entry.state == 1) {
            if (entry.value == value) {
                ++entry.count;
                counts_.write(slot, entry);
                return;
            }
        } else if (entry.state == 2) {
            if (first_deleted == slot_count) first_deleted = slot;
        } else {
            const std::size_t target =
                first_deleted == slot_count ? slot : first_deleted;
            counts_.write(target, {value, 1, 1});
            return;
        }
        slot = slot + 1 == slot_count ? 0 : slot + 1;
    }

    // The table has more than twice the number of slots a valid window can
    // hold. This branch is only a defensive reuse of a deleted slot.
    if (first_deleted != slot_count) {
        counts_.write(first_deleted, {value, 1, 1});
    }
}

void Mode::remove_count(double value) {
    if (counts_.empty()) return;

    const std::size_t slot_count = counts_.size();
    std::size_t slot = std::hash<double>{}(value) % slot_count;
    for (std::size_t probe = 0; probe < slot_count; ++probe) {
        auto entry = counts_[slot];
        if (entry.state == 0) return;
        if (entry.state == 1 && entry.value == value) {
            if (--entry.count == 0) entry.state = 2;
            counts_.write(slot, entry);
            return;
        }
        slot = slot + 1 == slot_count ? 0 : slot + 1;
    }
}

double Mode::current_mode() const {
    int max_count = 0;
    double mode_val = na<double>();
    for (std::size_t i = 0; i < counts_.size(); ++i) {
        const auto entry = counts_[i];
        if (entry.state != 1) continue;
        if (entry.count > max_count
            || (entry.count == max_count
                && (is_na(mode_val) || entry.value < mode_val))) {
            max_count = entry.count;
            mode_val = entry.value;
        }
    }

    // The count table picks the key, the live window supplies its first
    // representative. The original insertion may have aged out.
    for (double sample : buffer_) {
        if (sample == mode_val) return sample;
    }
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                  "mode key missing from sample window");
}

double Mode::compute(double src) {
    if (!bar_.push(buffer_, src, length_) || buffer_.empty()) return na<double>();
    if (!is_na(bar_.evicted())) remove_count(bar_.evicted());
    add_count(src);
    if ((int)buffer_.size() < length_) return na<double>();
    return current_mode();
}

// --- Range ---
double Range::sample(double src, bool advance) {
    const double h = highest_.sample(src, length_, length_, advance, true).value;
    const double l = lowest_.sample(src, length_, length_, advance, false).value;
    if (is_na(h) || is_na(l)) return na<double>();
    return h - l;
}

double Range::compute(double src) {
    return sample(src, true);
}

// --- PivotHigh ---
double PivotHigh::recompute(double src) {
    if (buffer_.empty()) return compute(src);
    buffer_.replace_back(src);
    return confirmed_pivot(buffer_, left_bars_, right_bars_, std::greater<double>{});
}

// --- PivotLow ---
double PivotLow::recompute(double src) {
    if (buffer_.empty()) return compute(src);
    buffer_.replace_back(src);
    return confirmed_pivot(buffer_, left_bars_, right_bars_, std::less<double>{});
}

// --- Cum ---
double Cum::recompute(double src) {
    sum_ = saved_sum_;
    return compute(src);
}

// --- AllTimeMax ---
double AllTimeMax::recompute(double src) {
    max_ = saved_max_;
    has_ = saved_has_;
    return compute(src);
}

// --- AllTimeMin ---
double AllTimeMin::recompute(double src) {
    min_ = saved_min_;
    has_ = saved_has_;
    return compute(src);
}

// --- Median ---
double Median::recompute(double src) {
    if (ordered_ && bar_.pushed()) {
        if (!is_na(src)) {
            // The window stays full: this bar's value alone changes.
            const double replaced = buffer_.back();
            ordered_ = false;
            buffer_.replace_back(src);
            ordered_ = true;
            return calculate(replaced, src);
        }
        ordered_ = false;
    }
    bar_.undo(buffer_);
    return compute(src);
}

// --- OBV ---
double OBV::recompute(double close, double volume) {
    sum_ = saved_sum_;
    prev_close_ = saved_prev_close_;
    bar_count_ = saved_bar_count_;
    return compute(close, volume);
}

// --- AccDist ---
double AccDist::recompute(double high, double low, double close, double volume) {
    sum_ = saved_sum_;
    return compute(high, low, close, volume);
}

// --- NVI ---
double NVI::recompute(double close, double volume) {
    nvi_ = saved_nvi_;
    prev_close_ = saved_prev_close_;
    prev_volume_ = saved_prev_volume_;
    bar_count_ = saved_bar_count_;
    return compute(close, volume);
}

// --- PVI ---
double PVI::recompute(double close, double volume) {
    pvi_ = saved_pvi_;
    prev_close_ = saved_prev_close_;
    prev_volume_ = saved_prev_volume_;
    bar_count_ = saved_bar_count_;
    return compute(close, volume);
}

// --- PVT ---
double PVT::recompute(double close, double volume) {
    pvt_ = saved_pvt_;
    prev_close_ = saved_prev_close_;
    return compute(close, volume);
}

// --- WAD ---
double WAD::recompute(double high, double low, double close) {
    wad_ = saved_wad_;
    prev_close_ = saved_prev_close_;
    return compute(high, low, close);
}

// --- WVAD (stateless) ---
double WVAD::recompute(double open, double high, double low, double close, double volume) {
    return compute(open, high, low, close, volume);
}

// --- III (stateless) ---
double III::recompute(double high, double low, double close, double volume) {
    return compute(high, low, close, volume);
}

// --- VWAP ---
double VWAP::recompute(double src, double volume, int64_t timestamp_ms) {
    cum_pv_ = saved_cum_pv_;
    cum_vol_ = saved_cum_vol_;
    cum_pv_sq_ = saved_cum_pv_sq_;
    anchor_day_ = saved_anchor_day_;
    return compute(src, volume, timestamp_ms);
}

VWAPBandsResult VWAP::recompute_bands(double src, double volume, int64_t timestamp_ms, double stdev_mult) {
    cum_pv_ = saved_cum_pv_;
    cum_vol_ = saved_cum_vol_;
    cum_pv_sq_ = saved_cum_pv_sq_;
    anchor_day_ = saved_anchor_day_;
    return compute_bands(src, volume, timestamp_ms, stdev_mult);
}

double VWAP::recompute(double src, double volume, int64_t timestamp_ms,
                       const std::string& tz, const std::string& session) {
    cum_pv_ = saved_cum_pv_;
    cum_vol_ = saved_cum_vol_;
    cum_pv_sq_ = saved_cum_pv_sq_;
    anchor_day_ = saved_anchor_day_;
    return compute(src, volume, timestamp_ms, tz, session);
}

VWAPBandsResult VWAP::recompute_bands(double src, double volume, int64_t timestamp_ms, double stdev_mult,
                                      const std::string& tz, const std::string& session) {
    cum_pv_ = saved_cum_pv_;
    cum_vol_ = saved_cum_vol_;
    cum_pv_sq_ = saved_cum_pv_sq_;
    anchor_day_ = saved_anchor_day_;
    return compute_bands(src, volume, timestamp_ms, stdev_mult, tz, session);
}

// --- Anchored VWAP ---
double AnchoredVWAP::recompute(double src, double volume, bool anchor) {
    cum_pv_ = saved_cum_pv_;
    cum_vol_ = saved_cum_vol_;
    cum_pv_sq_ = saved_cum_pv_sq_;
    started_ = saved_started_;
    return compute(src, volume, anchor);
}

VWAPBandsResult AnchoredVWAP::recompute_bands(double src, double volume, bool anchor,
                                              double stdev_mult) {
    cum_pv_ = saved_cum_pv_;
    cum_vol_ = saved_cum_vol_;
    cum_pv_sq_ = saved_cum_pv_sq_;
    started_ = saved_started_;
    return compute_bands(src, volume, anchor, stdev_mult);
}

// --- Mode ---
double Mode::recompute(double src) {
    if (bar_.pushed()) {
        const double replaced = buffer_.back();
        bar_.undo(buffer_);
        remove_count(replaced);
        if (!is_na(bar_.evicted())) add_count(bar_.evicted());
    }
    return compute(src);
}

// --- Range ---
double Range::recompute(double src) {
    return sample(src, false);
}

} // namespace ta
} // namespace pineforge

namespace pineforge::detail {

ExtremeCallWindow::ExtremeCallWindow(std::size_t keep, WindowCacheCapacity cache)
    : keep_(keep), values_(ta_share(2, 0, cache)), bars_(ta_share(2, 1, cache)) {}

void ExtremeCallWindow::store(long long position, double value, long long bar) {
    const auto size = values_.size();
    if (static_cast<std::uint64_t>(position) >= size && (!keep_ || size <= keep_)) {
        auto grown = size ? 2 * size : decltype(values_)::kChunk;
        if (keep_ && grown > keep_) grown = keep_ + 1;
        auto values = values_.grown(grown, 0.0);
        auto bars = bars_.grown(grown, 0);
        values_ = std::move(values);
        bars_ = std::move(bars);
        lap_ = {};
    }
    const auto i = slot(position);
    values_.write(i, value);
    bars_.write(i, bar);
}

ExtremeCallWindow::Result ExtremeCallWindow::sample(double src, long long length, long long minimum,
                                                    bool advance, bool want_max) {
    const Result missing{na<double>(), 0};
    if (length <= 0 || (keep_ && static_cast<std::uint64_t>(length) > keep_)) return missing;
    const ta::BarContext& ctx = ta::bar_context();
    const long long bar = ctx.installed ? ctx.bar_index : current_bar_ + (advance || !has_bar_);
    const long long origin = ctx.installed ? ctx.origin : 0;
    if (!has_bar_ || bar != current_bar_) {
        before_ = state_;
        current_bar_ = bar;
        has_bar_ = true;
    } else {
        state_ = before_;
    }

    // ExtremeRing::update's rules on another clock: `call`, the number of
    // present executions this site made before this one, addresses the slot
    // and ages the cache where the ring uses the chart bar. An na execution
    // does not advance this clock or rewrite a slot.
    const long long call = state_.count;
    if (!is_na(src)) {
        store(call, src, bar);
        ++state_.count;
    }

    const auto rescan = [&]() {
        // Oldest execution first with an inclusive comparison: the newest
        // equal value takes the place. The rescan runs once the cached
        // present execution is `length` executions old, so every slot it reads
        // was written by this site.
        double best = na<double>();
        long long best_at = call;
        auto at = slot(call - length + 1);
        for (long long i = call - length + 1; i <= call; ++i) {
            const double v = values_.read(at);
            if (++at == values_.size()) at = 0;
            // On a tie, replace the earlier extreme with this one.
            if (is_na(best) || (want_max ? v >= best : v <= best)) {
                best = v;
                best_at = i;
            }
        }
        state_.value = best;
        state_.value_at = best_at;
        state_.bar = bars_.read(slot(best_at));
    };
    if (!is_na(src) && state_.value_at < 0) {
        // The first present execution caches its input.
        state_.value = src;
        state_.value_at = call;
        state_.bar = bar;
    // Only a present input can replace the cached extreme.
    } else if (!is_na(src)
               && (is_na(state_.value)
                   || (want_max ? src >= state_.value : src <= state_.value))) {
        // A better or equal present input takes the cache; equal values go to
        // the newest holder.
        state_.value = src;
        state_.value_at = call;
        state_.bar = bar;
    } else if (!is_na(src) && call - state_.value_at >= length) {
        // The cached extreme has aged out by present executions, not by chart
        // bars. An na call writes no slot, so the window stays the last
        // `length` present executions [call - length, call - 1]; every present
        // call leaves call - value_at < length, so the cache is still valid.
        rescan();
    }
    // Warmup follows the chart, as in the ring. `minimum` counts present
    // executions. With no present value, the result remains na after chart
    // warmup as well.
    if (bar - origin < length - 1 || state_.count < minimum || state_.value_at < 0)
        return missing;
    return {state_.value, bar - state_.bar};
}

WindowCacheStats ExtremeCallWindow::cache_stats() const {
    auto total = values_.cache_stats();
    const auto bars = bars_.cache_stats();
    total.hits += bars.hits;
    total.misses += bars.misses;
    total.evictions += bars.evictions;
    total.bypass_reads += bars.bypass_reads;
    total.backing_reads += bars.backing_reads;
    total.backing_read_bytes += bars.backing_read_bytes;
    total.backing_read_attempts += bars.backing_read_attempts;
    total.backing_writes += bars.backing_writes;
    total.backing_write_bytes += bars.backing_write_bytes;
    total.backing_write_attempts += bars.backing_write_attempts;
    total.resident_payload_bytes += bars.resident_payload_bytes;
    total.resident_metadata_bytes += bars.resident_metadata_bytes;
    total.workspace_bytes += bars.workspace_bytes;
    total.page_looks += bars.page_looks;
    total.copied_values += bars.copied_values;
    return total;
}

SeriesCallWindow::SeriesCallWindow(std::size_t keep, WindowCacheCapacity cache)
    : keep_(keep), values_(ta_share(2, 0, cache)), bars_(ta_share(2, 1, cache)) {}

void SeriesCallWindow::store(long long position, double value, long long bar) {
    const auto size = values_.size();
    if (static_cast<std::uint64_t>(position) >= size && (!keep_ || size <= keep_)) {
        auto grown = size ? 2 * size : decltype(values_)::kChunk;
        if (keep_ && grown > keep_) grown = keep_ + 1;
        auto values = values_.grown(grown, 0.0);
        auto bars = bars_.grown(grown, 0);
        values_ = std::move(values);
        bars_ = std::move(bars);
        lap_ = {};
    }
    const auto i = slot(position);
    values_.write(i, value);
    bars_.write(i, bar);
}

SeriesCallWindow::Result SeriesCallWindow::sample(double src, long long length, long long minimum,
                                                  bool advance, bool want_max) {
    const Result missing{na<double>(), 0};
    if (length <= 0 || (keep_ && static_cast<std::uint64_t>(length) > keep_)) return missing;
    const ta::BarContext& ctx = ta::bar_context();
    const long long bar = ctx.installed ? ctx.bar_index : current_bar_ + (advance || !has_bar_);
    const long long origin = ctx.installed ? ctx.origin : 0;
    if (!has_bar_ || bar != current_bar_) {
        before_ = state_;
        current_bar_ = bar;
        has_bar_ = true;
    } else {
        state_ = before_;
    }

    // Only present inputs advance the call history.
    const bool present = !is_na(src);
    if (present) {
        store(state_.count, src, bar);
        ++state_.count;
    }
    // There is no candidate until a present input has been stored.
    if (state_.count == 0) return missing;
    const auto first = std::max(0LL, state_.count - length);
    const auto cached_at = state_.value_at;
    const auto consider = [&](long long i, double v) {
        // For equal extremes, keep the one with the later call index.
        if (state_.value_at < 0 || (want_max ? v > state_.value : v < state_.value)
            || (v == state_.value && i > state_.value_at)) {
            state_.value_at = i;
            state_.value = v;
        }
    };
    const auto walk = [&](long long from, long long to) {
        if (from >= to) return;
        auto at = slot(from);
        for (auto i = from; i < to; ++i) {
            consider(i, values_.read(at));
            if (++at == values_.size()) at = 0;
        }
    };
    if (state_.value_at < first) {
        state_.value_at = -1;
        walk(first, state_.count);
    } else {
        walk(first, state_.first);
        // A present input competes with the retained values after a gap.
        if (present) consider(state_.count - 1, src);
    }
    state_.first = first;
    if (state_.value_at != cached_at) {
        state_.bar = present && state_.value_at == state_.count - 1
            ? bar : bars_.read(slot(state_.value_at));
    }
    if (bar - origin < length - 1 || state_.count < minimum) return missing;
    return {state_.value, bar - state_.bar};
}

WindowCacheStats SeriesCallWindow::cache_stats() const {
    auto total = values_.cache_stats();
    const auto bars = bars_.cache_stats();
    total.hits += bars.hits;
    total.misses += bars.misses;
    total.evictions += bars.evictions;
    total.bypass_reads += bars.bypass_reads;
    total.backing_reads += bars.backing_reads;
    total.backing_read_bytes += bars.backing_read_bytes;
    total.backing_read_attempts += bars.backing_read_attempts;
    total.backing_writes += bars.backing_writes;
    total.backing_write_bytes += bars.backing_write_bytes;
    total.backing_write_attempts += bars.backing_write_attempts;
    total.resident_payload_bytes += bars.resident_payload_bytes;
    total.resident_metadata_bytes += bars.resident_metadata_bytes;
    total.workspace_bytes += bars.workspace_bytes;
    total.page_looks += bars.page_looks;
    total.copied_values += bars.copied_values;
    return total;
}

namespace {
thread_local std::int64_t current_ta_lookback_limit = 0;
}

std::int64_t ta_lookback_limit() noexcept { return current_ta_lookback_limit; }

std::int64_t exchange_ta_lookback_limit(std::int64_t maximum) noexcept {
    const auto previous = current_ta_lookback_limit;
    current_ta_lookback_limit = maximum;
    return previous;
}
} // namespace pineforge::detail

namespace pineforge::ta {

// *Bars offsets: at the end of a run's first full window, the newest slot equal to the answer.
int ExtremeRing::first_window_bars_back(const Result& r) const {
    const long long bar = cache_seen_bar_;
    if (bar == run_first_bar_ + length_ - 1) {
        const long long K = static_cast<long long>(length_) + 1;
        for (int k = 0; k < r.bars_back; ++k) {
            if (values_.read(ring_slot(bar - k, K)) == r.value) return k;
        }
    }
    return r.bars_back;
}

}  // namespace pineforge::ta
