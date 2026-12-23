#pragma once
#include "na.hpp"
#include "series.hpp"
#include "detail/memseries_b.hpp"
#include "window_sum.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <cmath>
#include <vector>
#include <string>
#include <optional>
#include <type_traits>

namespace pineforge {

namespace detail {

template<class I>
using ExtremeIntegerResult = std::enable_if_t<
    std::is_same_v<I, int> || std::is_same_v<I, std::int64_t>, double>;

// An integer's missing value must be recognized before widening it to double.
template<class I>
ExtremeIntegerResult<I> extreme_number(I src) noexcept {
    return is_na(src) ? na<double>() : static_cast<double>(src);
}

// Position modulo size. Positions come one after the other, so the division
// is made once a lap of the ring and not at each of them.
class RingLap {
    long long start_ = 0; // the position that lies in slot 0

public:
    std::size_t slot(long long position, std::size_t size) noexcept {
        const auto ahead = static_cast<std::uint64_t>(position - start_);
        if (ahead < size) return static_cast<std::size_t>(ahead);
        auto rest = position % static_cast<long long>(size);
        if (rest < 0) rest += static_cast<long long>(size);
        start_ = position - rest;
        return static_cast<std::size_t>(rest);
    }
};

// Correlation uses three independent histories. A bounded history keeps
// one spare observation so withdrawing its latest input can reveal a full
// window again. Zero capacity here means unlimited history.
class CorrelationWindow {
    std::size_t keep_;
    TaSamples x_, y_, products_;
    bool pushed_x_ = false, pushed_y_ = false;

public:
    CorrelationWindow(std::size_t keep, WindowCacheCapacity cache)
        : keep_(keep), x_(ta_share(3, 0, cache)), y_(ta_share(3, 1, cache)),
          products_(ta_share(3, 2, cache)) {}
    double sample(double x, double y, std::uint64_t length, bool replace);
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, x_, y_, products_);
    }
};

// Store every sample in call order and remember the chart bar of each one.
class ExtremeCallWindow {
public:
    struct Result {
        double value;
        long long bars_back;
    };
    ExtremeCallWindow(std::size_t keep, WindowCacheCapacity cache);
    Result sample(double src, long long length, long long minimum, bool advance, bool want_max);
    std::size_t size() const noexcept {
        const auto count = static_cast<std::size_t>(state_.count);
        return keep_ && count > keep_ ? keep_ : count;
    }
    WindowCacheStats cache_stats() const;
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, values_, bars_);
    }

private:
    struct State {
        long long count = 0;       // present executions of the call site so far
        long long value_at = -1;   // execution that holds the cached extreme
        double value = na<double>(); // the cached extreme; na before a present input
        long long bar = 0;         // chart bar of that execution
    };
    std::size_t keep_;
    WindowValues<double> values_;
    WindowValues<std::int64_t> bars_;
    State state_, before_;
    long long current_bar_ = -1;
    bool has_bar_ = false;
    RingLap lap_;
    void store(long long position, double value, long long bar);
    std::size_t slot(long long position) { return lap_.slot(position, values_.size()); }
};

// The present-sample store of the series-length windows (source layer): the
// last `length` present inputs of a call site in call order, each with its
// chart bar. When the length grows, the values the longer window adds are
// walked into the cached extreme (`first` marks the previous window's start),
// so a growing length reads values older than the previous window, as
// measured on TradingView with owned scripts (2026-12-02 and 2026-12-03).
// ExtremeCallWindow serves the fixed-length call window and keeps no start.
class SeriesCallWindow {
public:
    struct Result {
        double value;
        long long bars_back;
    };
    SeriesCallWindow(std::size_t keep, WindowCacheCapacity cache);
    Result sample(double src, long long length, long long minimum, bool advance, bool want_max);
    WindowCacheStats cache_stats() const;
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, values_, bars_);
    }

private:
    struct State {
        long long count = 0;
        long long first = 0;
        long long value_at = -1;
        double value = 0.0;
        long long bar = 0;
    };
    std::size_t keep_;
    WindowValues<double> values_;
    WindowValues<std::int64_t> bars_;
    State state_, before_;
    long long current_bar_ = -1;
    bool has_bar_ = false;
    RingLap lap_;
    void store(long long position, double value, long long bar);
    std::size_t slot(long long position) { return lap_.slot(position, values_.size()); }
};

template <bool Maximum, bool Offset>
class FixedExtremeCore {
    int length_;
    ExtremeCallWindow history_;

public:
    explicit FixedExtremeCore(int length, WindowCacheCapacity cache = WindowCacheScope::current())
        : length_(length),
          history_(length > 0 ? static_cast<std::size_t>(length) : 0, cache) {}
    double compute(double src) {
        const auto result = history_.sample(src, length_, 1, true, Maximum);
        return Offset
            ? (is_na(result.value) ? na<double>() : -static_cast<double>(result.bars_back))
            : result.value;
    }
    double recompute(double src) {
        const auto result = history_.sample(src, length_, 1, false, Maximum);
        return Offset
            ? (is_na(result.value) ? na<double>() : -static_cast<double>(result.bars_back))
            : result.value;
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }
};

// A pivot: the extreme of the last left + right + 1 numbers a site was given
// stands exactly `right` bars back. Of equal values the newest wins, so a flat
// top or bottom gives its last bar. A count below zero describes no window:
// nothing is kept, and the answer is na.
template <bool Maximum>
class PivotCore {
    int left_, right_;
    ExtremeCallWindow history_;

    long long width() const { return static_cast<long long>(left_) + right_ + 1; }
    double sample(double src, bool advance) {
        if (left_ < 0 || right_ < 0) return na<double>();
        const auto extreme = history_.sample(src, width(), 1, advance, Maximum);
        return extreme.bars_back == right_ ? extreme.value : na<double>();
    }

public:
    PivotCore(int left, int right, WindowCacheCapacity cache = WindowCacheScope::current())
        : left_(left), right_(right),
          history_(left < 0 || right < 0 ? 0 : static_cast<std::size_t>(width()), cache) {}
    double compute(double src) { return sample(src, true); }
    double recompute(double src) { return sample(src, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }
};

}  // namespace detail

namespace ta {

// How an ``EMA`` seeds its recursion. A per-instance option
// (``EMA(length, seeding)``); an instance that names none latches the
// ambient default below on its first ``compute()``.
enum class EmaSeeding : unsigned char {
    // ``ema := src`` on the first finite input, so the output is never na.
    // The default, and byte-identical to every EMA before the option existed.
    FirstValue = 0,
    // na until ``length`` finite inputs have accumulated, then their simple
    // average (the exact sum rounded once, then divided by length), then the
    // ordinary recursion.
    SimpleAverage = 1,
};

// Ambient default seeding for ``EMA`` instances constructed without one
// (thread-local; ``false`` = ``EmaSeeding::FirstValue``, ``true`` =
// ``EmaSeeding::SimpleAverage``; default ``false``).
//
// An instance reads it once, on its first ``compute()``, and keeps that
// seeding for life, so a host that wants the instances of one evaluation
// context SMA-seeded without naming the seeding at each construction raises
// the reference around that context and restores it on exit (an RAII scope;
// the restore must also run during unwinding). Thread-local so parallel
// in-process engines never cross-contaminate. Nothing in the kernel raises
// it: with the default, every EMA that names no seeding is the first-value
// recursion, byte-identical to the behaviour before the option existed.
bool& ema_na_warmup_flag();

// The bar a calculation runs on, per thread. The engine sets it around every
// calculation: the chart's bar index around the script's bar, a request's own
// around each of its bars. `origin` is the first bar the context has data
// for; a warm-up counted in bars starts there. With no context every
// compute() is its own bar.
//
// A call site can skip bars, so an indicator has two clocks. What it
// accumulates itself (a sum, an average, the last values it was given) moves
// when it is called. The history of its source moves with the bars, and a
// skipped bar shows the value given last.
//
// Highest, Lowest, HighestBars, LowestBars, Stoch, WPR and Range read the
// last `length` numbers the site was given, each with its bar. A missing
// input takes no place. Of equal values the newest wins, and an offset is its
// bar minus the current one, so after skipped bars it can reach further back
// than the length. The answer is na while bar_index - origin < length - 1 and
// before the first number; Range also waits for `length` numbers.
struct BarContext {
    bool installed = false;
    long long bar_index = 0;   // the context's current bar
    long long origin = 0;      // the context's first bar
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};
BarContext& bar_context();

// The close of the bar before the current one, whether or not that bar reached
// the call site. na without a context, on a context's first bar, and where the
// scope was given none.
double previous_bar_close();

// RAII installer: sets the thread-local BarContext for the enclosed dispatch
// and restores the previous one on exit (also during stack unwinding), so
// chart and request.security evaluation never see each other's index.
class BarContextScope {
    BarContext previous_;
    double before_;

public:
    BarContextScope(long long bar_index, long long origin, double previous_close = na<double>());
    ~BarContextScope();
    BarContextScope(const BarContextScope&) = delete;
    BarContextScope& operator=(const BarContextScope&) = delete;
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

}  // namespace ta

namespace detail {

// The bar of a call site's latest call.
class CallBar {
    long long bar_ = 0;
    bool called_ = false;

public:
    // How many bars the site moved on since the call before: 0 for another
    // call on the same bar, whose sample takes that one's place, and 1 for the
    // first call. Anything above 1 means that the bars between skipped it.
    long long step(bool advance) {
        const ta::BarContext& context = ta::bar_context();
        const long long bar = context.installed ? context.bar_index
                                                : bar_ + (advance || !called_);
        const long long bars = called_ ? bar - bar_ : 1;
        bar_ = bar;
        called_ = true;
        return bars < 0 ? 1 : bars;
    }
    // How many bars the chart has, the latest call's included.
    long long bars() const {
        const ta::BarContext& context = ta::bar_context();
        return context.installed ? bar_ - context.origin + 1 : bar_;
    }
};

// The close one bar back, as a call site reads it: the one it was given with
// the call before, or the context's where the bars between skipped the site or
// it has none yet. A context that knows no close leaves the site its own.
class PreviousClose {
    CallBar bar_;
    double given_ = na<double>();
    double value_ = na<double>();

public:
    // Whether the call opens a bar. Another call on the same bar takes the
    // place of the one before and reads the same close.
    bool step(bool advance) {
        const long long bars = bar_.step(advance);
        if (!bars) {
            given_ = value_;
            return false;
        }
        value_ = given_;
        if (bars > 1 || is_na(given_)) {
            const double close = ta::previous_bar_close();
            if (!is_na(close)) value_ = close;
        }
        return true;
    }
    double value() const noexcept { return value_; }
    void give(double close) noexcept { given_ = close; }
    long long bars() const { return bar_.bars(); }
};

// The history of a call site's source, oldest first: one sample a bar, the
// last call's. A bar that skipped the call holds the sample before it, so a
// gap costs at most `limit` samples, however long it is.
class HeldSamples {
    TaSamples samples_;
    CallBar bar_;

public:
    explicit HeldSamples(WindowCacheCapacity cache = WindowCacheScope::current())
        : samples_(cache) {}
    // Oldest first.
    auto begin() const { return samples_.begin(); }
    std::size_t size() const noexcept { return samples_.size(); }
    double operator[](std::size_t i) const { return samples_[i]; }
    double front() const { return samples_.front(); }
    double back() const { return samples_.back(); }
    void give(double value, std::size_t limit, bool advance) {
        if (!limit) return;
        auto bars = std::min(bar_.step(advance), static_cast<long long>(limit));
        if (!bars) {
            samples_.replace_back(value);
            return;
        }
        while (--bars) append_window_sample(samples_, samples_.back(), limit);
        append_window_sample(samples_, value, limit);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        samples_.observe_owned_storage(out);
    }
};

// The source of Linreg and RCI in length + 1 places, one for each bar in turn.
// A bar that skipped the call writes nothing: its place shows what an older
// round left there, and 0 before the first. The newest `length` places are
// read, oldest first.
class RingSamples {
    std::size_t length_;
    TaSamples samples_;
    CallBar bar_;
    double stood_ = 0.0;   // what the latest bar's place showed before its call

    // The place of the next bar comes up and shows what stands there.
    double turn() {
        if (samples_.size() <= length_) return 0.0;
        const double stood = samples_.front();
        samples_.pop_front();
        return stood;
    }
    void skip(long long bars) {
        for (; bars > 0 && samples_.size() <= length_; --bars) samples_.push_back(0.0);
        // After length + 1 bars every place shows the same again.
        for (bars %= static_cast<long long>(length_) + 1; bars > 0; --bars) samples_.push_back(turn());
    }

public:
    explicit RingSamples(int length, WindowCacheCapacity cache = WindowCacheScope::current())
        : length_(length > 0 ? static_cast<std::size_t>(length) : 0), samples_(cache) {}
    std::size_t size() const noexcept { return std::min(samples_.size(), length_); }
    double operator[](std::size_t i) const { return samples_[i + (samples_.size() > length_)]; }
    void give(double value, bool advance) {
        const bool first = !samples_.size();
        const long long bars = bar_.step(advance);
        if (!bars) {
            samples_.replace_back(value);
            return;
        }
        const long long skipped = (first ? bar_.bars() : bars) - 1;
        if (skipped > 0) skip(skipped);
        stood_ = turn();
        samples_.push_back(value);
    }
    // The latest call leaves the place of its bar as it stood.
    void take_back() { samples_.replace_back(stood_); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        samples_.observe_owned_storage(out);
    }
};

// The two windows of a site whose mean moves with the calls and whose other sum
// moves with the bars: the last `length` numbers it was given, and what its
// source showed on the last `length` bars, a missing value included, both
// oldest first. While every bar gives a number the two are one. A bar that
// skips the call or gives no number opens the second window, and it is given
// up once the two are one again.
class TwoClockSamples {
    std::size_t length_;
    TaSamples numbers_{ta_share(2, 0)}, bars_{ta_share(2, 1)};
    CallBar bar_;
    std::size_t before_ = 0;       // bars in a row that gave a number, without the latest
    std::size_t in_a_row_ = 0;     // and with it
    bool numbered_ = false;        // whether the latest call gave a number
    double left_ = na<double>();   // the number that left the window for it

public:
    explicit TwoClockSamples(int length)
        : length_(length > 0 ? static_cast<std::size_t>(length) : 0) {}
    // Whether `length` numbers were given; then both windows have that many.
    bool full() const noexcept { return length_ && numbers_.size() == length_; }
    const TaSamples& numbers() const noexcept { return numbers_; }
    const TaSamples& bars() const noexcept { return bars_.empty() ? numbers_ : bars_; }
    void give(double value, bool advance) {
        if (!length_) return;
        long long bars = bar_.step(advance);
        if (bars) {
            before_ = bars == 1 ? in_a_row_ : 0;
        } else if (numbered_) {
            // Another call on the same bar takes the place of the one before.
            numbers_.pop_back();
            if (!is_na(left_)) numbers_.push_front(left_);
        }
        numbered_ = !is_na(value);
        in_a_row_ = numbered_ ? before_ + 1 : 0;
        if (in_a_row_ >= std::min(numbers_.size() + numbered_, length_)) {
            if (!bars_.empty()) bars_.release();
        } else if (bars || bars_.empty()) {
            if (bars_.empty()) for (const double number : numbers_) bars_.push_back(number);
            for (bars = std::min(bars, static_cast<long long>(length_)); bars > 1; --bars)
                append_window_sample(bars_, bars_.back(), length_);
            append_window_sample(bars_, value, length_);
        } else {
            bars_.replace_back(value);
        }
        if (!numbered_) return;
        left_ = full() ? numbers_.front() : na<double>();
        append_window_sample(numbers_, value, length_);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, numbers_, bars_);
    }
};

}  // namespace detail

namespace ta {

class RMA {
    double output_val;
    int length;
    int bar_count;
    // The first `length` valid sources, summed like a fixed SMA. Its emitted
    // sum divided by length seeds the recursion. Nothing enters the window
    // after that bar.
    KahanWindowSum seed_window_;
    // Whether the bar computed last entered the window; restore() takes it out.
    bool seed_pushed_ = false;

    // saved state for recompute
    double saved_output_val_;
    int saved_bar_count_;

public:
    explicit RMA(int length);
    double compute(double src);
    void save();
    void restore();
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, seed_window_);
    }
};

class RSI {
    RMA rma_up;
    RMA rma_down;
    double prev_src;
    int bar_count;

    // saved state for recompute
    double saved_prev_src_;
    int saved_bar_count_;

public:
    explicit RSI(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, rma_up, rma_down);
    }
};

class Crossover {
    double prev_a;
    double prev_b;

    double saved_prev_a_, saved_prev_b_;

public:
    Crossover();
    bool compute(double a, double b);
    bool recompute(double a, double b);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class Crossunder {
    double prev_a;
    double prev_b;

    double saved_prev_a_, saved_prev_b_;

public:
    Crossunder();
    bool compute(double a, double b);
    bool recompute(double a, double b);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- SMA ---

class SMA {
    // The window also owns the warm-up count, so replacing a source can
    // move the current bar across the seed boundary in either direction.
    KahanWindowSum window_;

public:
    explicit SMA(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, window_);
    }
};

// --- EMA ---

class EMA {
    double output_val;
    double alpha;
    double sum;
    int bar_count;
    // The numerical FirstValue recursion uses `alpha` alone; the length
    // also sets the observation requirement for composition readiness.
    int length_;

    // Readiness is independent of numerical seeding. A composed stage may
    // consume provisional values while only counting ready upstream inputs.
    int ready_count_ = 0;
    int saved_ready_count_ = 0;

    // saved state for recompute
    double saved_output_val_;
    double saved_sum_;
    int saved_bar_count_;

    // The instance's seeding (true = EmaSeeding::SimpleAverage): named by the
    // two-argument constructor, or latched from ema_na_warmup_flag() on the
    // first compute() and never revisited, so recompute()'s restore() (which
    // rewinds the numerical and readiness state) cannot flip the seeding
    // mid-series. Deliberately NOT part of save()/restore().
    bool na_warmup_ = false;
    bool warmup_latched_ = false;
    // The seed is made and length_ ready inputs are counted, also in the saved
    // state. From there on a bar changes output_val and nothing else.
    bool settled_ = false;

    // Only SimpleAverage retains sources, through the last replayable seed
    // bar. Each warm-up observation adds one source after save().
    detail::TaSamples seed_sources_;

public:
    explicit EMA(int length);
    // Names the seeding at construction; the ambient default is never read.
    EMA(int length, EmaSeeding seeding);
    double compute(double src);
    // Keeps the ordinary numerical recursion; input_ready controls only the
    // availability clock. The one-argument form counts every finite input.
    double compute(double src, bool input_ready);
    bool ready() const noexcept { return ready_count_ >= length_; }
    // Whether a bar takes the step alone, with no question about the seed.
    bool settled() const noexcept { return settled_; }
    void save();
    void restore();
    double recompute(double src);
    double recompute(double src, bool input_ready);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        if (seed_sources_.capacity() != 0)
            observe_owned_members(out, seed_sources_);
    }
};

// --- MACD ---

struct MACDResult {
    double macd_line;
    double signal_line;
    double histogram;
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class MACD {
    EMA fast_ema;
    EMA slow_ema;
    EMA signal_ema;

public:
    MACD(int fast_length, int slow_length, int signal_length);
    MACDResult compute(double src);
    MACDResult recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, fast_ema, slow_ema, signal_ema);
    }
};

// --- Highest ---

class Highest {
    ::pineforge::detail::FixedExtremeCore<true, false> core_;

public:
    explicit Highest(int length);
    double compute(double src);
    double recompute(double src);
    template<class I> ::pineforge::detail::ExtremeIntegerResult<I> compute(I src) {
        return compute(::pineforge::detail::extreme_number(src));
    }
    template<class I> ::pineforge::detail::ExtremeIntegerResult<I> recompute(I src) {
        return recompute(::pineforge::detail::extreme_number(src));
    }
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, core_);
    }
};

// --- Lowest ---

class Lowest {
    ::pineforge::detail::FixedExtremeCore<false, false> core_;

public:
    explicit Lowest(int length);
    double compute(double src);
    double recompute(double src);
    template<class I> ::pineforge::detail::ExtremeIntegerResult<I> compute(I src) {
        return compute(::pineforge::detail::extreme_number(src));
    }
    template<class I> ::pineforge::detail::ExtremeIntegerResult<I> recompute(I src) {
        return recompute(::pineforge::detail::extreme_number(src));
    }
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, core_);
    }
};

// --- ATR ---
//
// The average moves with the calls. The true range reads the close one bar
// back, never that of the last call: skipped bars move it too.
class ATR {
    RMA rma;
    int bar_count;
    int saved_bar_count_;
    detail::PreviousClose close_;

    double sample(double high, double low, double close, bool advance);

public:
    explicit ATR(int length);
    double compute(double high, double low, double close);
    double recompute(double high, double low, double close);
    // The same with that close handed in, na where there is none.
    double compute(double high, double low, double close, double prev_chart_close);
    double recompute(double high, double low, double close, double prev_chart_close);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, rma);
    }
};

// --- Stoch ---

class StochResultHistory {
    double current_ = na<double>();
    double previous_ = na<double>();
    long long bar_ = -1;
    bool has_bar_ = false;

public:
    bool begin_bar(bool advance) {
        const auto& ctx = bar_context();
        const long long bar = ctx.installed ? ctx.bar_index : bar_ + (advance || !has_bar_);
        if (has_bar_ && bar == bar_) return false;
        previous_ = current_;
        bar_ = bar;
        has_bar_ = true;
        return true;
    }

    double finish(bool hold, double source, double high, double low) {
        if (hold) return current_ = previous_;
        if (is_na(source) || is_na(high) || is_na(low)) return current_ = na<double>();
        const double range = high - low;
        // Zero range: 0 / 0 holds the previous result (none: na, not measured on TradingView); x / 0 is +/- infinity.
        if (range == 0.0 && source == low) return current_ = previous_;
        // Multiply first to preserve the rounding of the stochastic formula.
        return current_ = 100.0 * (source - low) / range;
    }
};

class Stoch {
    Highest highest;
    Lowest lowest;
    StochResultHistory result_;
    double sample(double src, double high, double low, bool advance);

public:
    // The window counts present highs and lows independently.
    explicit Stoch(int length);
    double compute(double src, double high, double low);
    double recompute(double src, double high, double low);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, highest, lowest);
    }
};

// --- Change ---

class Change {
    // Newest first, in one independently owned checkpoint buffer: one slot a
    // bar, and a skipped bar holds the value given last. Grow only
    // as calls require history; a smaller requested length still trims it.
    detail::TaSlots<double> history_;
    std::size_t head_ = 0;
    std::size_t size_ = 0;
    int max_length_;
    detail::CallBar bar_;

    std::size_t index(std::size_t offset) const noexcept {
        const auto position = head_ + offset;
        return position < history_.size() ? position : position - history_.size();
    }
    void ensure_room(std::size_t keep);
    double sample(double src, int length, bool advance);

public:
    explicit Change(int max_length = 1);
    Change(const Change&) = default;
    Change& operator=(const Change&) = default;
    double compute(double src, int length = 1);
    double recompute(double src, int length = 1);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, history_);
    }
};

// --- Cross ---

class Cross {
    double prev_a;
    double prev_b;
    // Skip-tie state: TV's `ta.cross` tracks the last NON-TIED sign of
    // (a - b) so that intermediate "tied" bars (a == b) are transparent.
    // ta.crossover/ta.crossunder use the simpler immediate-prev rule and
    // need no skip-tie state.
    int last_nonzero_sign_;  // -1, 0 (uninitialised), +1

    double saved_prev_a_, saved_prev_b_;
    int saved_last_nonzero_sign_;

public:
    Cross();
    bool compute(double a, double b);
    bool recompute(double a, double b);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- WMA (Weighted Moving Average) ---
//
// The weights go over the last `length` bars. A bar that skipped the call or gave
// no number shows the last number given, and a call without a number answers na.
// The first value waits for `length` numbers.
class WMA {
    int length_;
    // Ring buffer (capacity == length_) instead of std::deque to avoid
    // per-bar node allocation. Newest sample at offset 0, oldest at
    // offset length_-1. The per-bar O(length) weighted-sum recompute is
    // unchanged — see WMA::weighted_mean for the oldest→newest weight 1..length
    // accumulation order that parity depends on.
    DynamicRingBuffer<double> buffer_;
    detail::CallBar bar_;
    int numbers_ = 0, saved_numbers_ = 0;     // numbers given, at most length_
    // The number that stands on the latest bar, and on the one before it.
    double shown_ = na<double>(), saved_shown_ = na<double>();

    double sample(double src, bool advance);
    double weighted_mean() const;

public:
    explicit WMA(int length, WindowCacheCapacity cache = WindowCacheScope::current());
    double compute(double src);
    double recompute(double src);
    WindowCacheStats cache_stats() const { return buffer_.cache_stats(); }
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_);
    }
};

// --- HMA (Hull Moving Average) ---

class HMA {
    WMA wma_half_;
    WMA wma_full_;
    WMA wma_sqrt_;

public:
    explicit HMA(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, wma_half_, wma_full_, wma_sqrt_);
    }
};

// --- StdDev: historical note, 2026-11-17; see the current rule at sum_x_ ---
// TradingView's ta.stdev (biased, the default) is NOT the two-pass
// sum-of-squared-deviations of its documentation: it is
//     sqrt(Sxx / n - m * m),  m = Sx / n,
// with Sx = math.sum(src, n) and Sxx = math.sum(src * src, n) the same
// sliding-window sums as ta.sma (window_sum.hpp) -- so the value carries the
// cancellation error of that form. Pinned 2026-09-05 (round 9, family W) on
// a full-precision NYSE:US_EQ_B@15 oracle (its evidence is kept privately;
// 7,029/7,029 bars bit-exact; the two-pass form is exact on none of them),
// when those sums were the compensated running sums of that month. Since
// 2026-11 they are the exact sum of the window, rounded once; this form over
// the exact sums has NOT been measured against TradingView again. The
// unbiased variant (biased = false) divides the same sum of squares by n - 1
// instead of n; its last digits have NOT been measured either.
class StdDev {
    int length_;
    bool biased_;
    // What the current bar's compute() did to buffer_, so that recompute()
    // can undo it before running the bar again.
    bool pushed_ = false;
    bool evicted_ = false;
    std::optional<detail::TaSamples> buffer_; // squares too large for sum_xx_, from the first one on
    // The later November captures checked these compensated sums separately, not the final deviation.
    KahanWindowSum sum_x_;           // src
    KahanWindowSum sum_xx_;          // src * src
    double evicted_value_ = 0.0;     // the value the current bar pushed out

public:
    explicit StdDev(int length, bool biased = true);
    double compute(double src);
    double recompute(double src);
    // ta.sma of the same source and length: the deviation keeps exactly
    // that sum. na before the window is full.
    double mean() const;

private:
    double value() const;
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_, sum_x_, sum_xx_);
    }
};

// --- Supertrend ---

struct SupertrendResult {
    double value;
    double direction;
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// The bands and the line before are those of the last call. The close they are
// held against and the true range's are the one a bar back.
class Supertrend {
    double factor_;
    int atr_period_;
    ATR atr_;
    detail::PreviousClose close_;
    double prev_upper_, prev_lower_, prev_st_;
    int missing_ = 0;            // calls without a value
    bool initialized_ = false;   // whether the direction follows the bands

    // saved state
    double saved_prev_upper_, saved_prev_lower_, saved_prev_st_;
    int saved_missing_ = 0;

    SupertrendResult sample(double high, double low, double close, bool advance);

public:
    Supertrend(double factor, int atr_period);
    SupertrendResult compute(double high, double low, double close);
    SupertrendResult recompute(double high, double low, double close);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, atr_);
    }
};

// --- DMI (Directional Movement Index) ---

struct DMIResult {
    double diplus;
    double diminus;
    double adx;
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// The movements are from the high and low of the last call, the averages move
// with the calls. The true range reads the close one bar back.
class DMI {
    RMA rma_plus_, rma_minus_, rma_tr_;
    RMA rma_adx_;
    detail::PreviousClose close_;
    double prev_high_, prev_low_;

    // saved state
    double saved_prev_high_, saved_prev_low_;

    DMIResult sample(double high, double low, double close, bool advance);

public:
    DMI(int di_length, int adx_smoothing);
    DMIResult compute(double high, double low, double close);
    DMIResult recompute(double high, double low, double close);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, rma_plus_, rma_minus_, rma_tr_, rma_adx_);
    }
};

// --- SAR (Parabolic SAR) ---

class SAR {
    double start_, increment_, maximum_;
    double af_, ep_, sar_;
    bool is_long_;
    bool initialized_;
    double prev_high_, prev_low_, prev_close_;
    double prev_prev_high_, prev_prev_low_;

    // saved state
    double saved_af_, saved_ep_, saved_sar_;
    bool saved_is_long_, saved_initialized_;
    double saved_prev_high_, saved_prev_low_, saved_prev_close_;
    double saved_prev_prev_high_, saved_prev_prev_low_;

public:
    SAR(double start, double increment, double maximum);
    double compute(double high, double low, double close);
    double recompute(double high, double low, double close);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- BB (Bollinger Bands) ---

struct BBResult {
    double middle;
    double upper;
    double lower;
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class BB {
    double mult_;
    StdDev stdev_; // and its mean, the middle band

    BBResult bands(double sd) const;

public:
    BB(int length, double mult);
    BBResult compute(double src);
    BBResult recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, stdev_);
    }
};

// --- KC (Keltner Channels) ---

struct KCResult {
    double middle;
    double upper;
    double lower;
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// middle = EMA(src); the bands are middle +/- mult * EMA(range), where the
// range is the true range against the close one bar back (na where that close
// is) or, with use_true_range = false, high - low. Omitting the flag is the
// true range, value for value. Both averages move with the calls.
class KC {
    friend class KCW;

    double mult_;
    bool use_true_range_;
    EMA ema_;
    EMA range_ema_;
    detail::PreviousClose close_;

    KC(int length, double mult, bool use_true_range, const char* function);
    double range_of(double high, double low) const;
    KCResult sample(double src, double high, double low, double close, bool advance);

    template <class Int>
    using EnableIntMultiplier = std::enable_if_t<
        std::is_same_v<Int, int> || std::is_same_v<Int, std::int64_t>, int>;

    template <class Int>
    static double integer_multiplier(Int mult) {
        // Recognize the sentinel before conversion makes it a finite double.
        return mult == na<Int>() ? na<double>() : static_cast<double>(mult);
    }

public:
    // An na multiplier leaves the outer bands na. Refuses invalid lengths
    // and multipliers at or below zero.
    KC(int length, double mult, bool use_true_range = true);
    template <class Int, EnableIntMultiplier<Int> = 0>
    KC(int length, Int mult, bool use_true_range = true)
        : KC(length, integer_multiplier(mult), use_true_range) {}
    KCResult compute(double src, double high, double low, double close);
    KCResult recompute(double src, double high, double low, double close);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, ema_, range_ema_);
    }
};

// --- PivotHigh ---

class PivotHigh {
    ::pineforge::detail::PivotCore<true> core_;

public:
    PivotHigh(int left_bars, int right_bars);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, core_);
    }
};

// --- PivotLow ---

class PivotLow {
    ::pineforge::detail::PivotCore<false> core_;

public:
    PivotLow(int left_bars, int right_bars);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, core_);
    }
};

// --- Linreg (Linear Regression) ---

class Linreg {
    int length_;
    detail::RingSamples buffer_;

    double sample(double src, double offset, bool advance);

public:
    explicit Linreg(int length);
    double compute(double src, double offset);
    double recompute(double src, double offset);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_);
    }
};

// --- PercentRank ---

class PercentRank {
    int length_;
    detail::HeldSamples buffer_;

public:
    explicit PercentRank(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_);
    }
};

// --- VWMA (Volume-Weighted Moving Average) ---

class VWMA {
    int length_;
    bool pushed_ = false;
    bool evicted_ = false;
    bool saw_na_ = false;
    detail::TaSamples sv_buffer_{detail::ta_share(2, 0)};
    detail::TaSamples v_buffer_{detail::ta_share(2, 1)};
    double sv_sum_, v_sum_;
    double saved_sv_sum_ = 0.0, saved_v_sum_ = 0.0;
    double evicted_sv_ = 0.0, evicted_v_ = 0.0;
    // What the steps of each running sum have rounded away since that sum
    // was last rebuilt from its window, and the same before the current bar.
    double sv_lost_ = 0.0, v_lost_ = 0.0;
    double saved_sv_lost_ = 0.0, saved_v_lost_ = 0.0;

public:
    explicit VWMA(int length);
    double compute(double src, double vol);
    double recompute(double src, double vol);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, sv_buffer_, v_buffer_);
    }
};

// Undo just the last bar of a window of non-missing samples. No evicted
// sample can itself be na, so na marks the absence of an eviction.
class ValidWindowBar {
    bool pushed_ = false;
    double evicted_ = na<double>();

    template<class Window>
    bool append(Window& window, double src, long long limit) {
        const bool present = !is_na(src);
        if (!present || limit <= 0) {
            pushed_ = false;
            evicted_ = na<double>();
            return present && limit == 0; // An empty span can still be evaluated.
        }
        window.push_back(src);
        pushed_ = true;
        evicted_ = na<double>();
        if (static_cast<long long>(window.size()) > limit) {
            evicted_ = window.front();
            window.pop_front();
        }
        return true;
    }

    template<class Window>
    void rewind(Window& window) {
        if (!pushed_) return;
        if (!is_na(evicted_)) window.push_front(evicted_);
        window.pop_back();
        pushed_ = false;
    }

public:
    bool push(OwnedDeque<double>& window, double src, long long limit) {
        return append(window, src, limit);
    }
    bool push(detail::TaSamples& window, double src, long long limit) {
        return append(window, src, limit);
    }
    void undo(OwnedDeque<double>& window) { rewind(window); }
    void undo(detail::TaSamples& window) { rewind(window); }
    bool pushed() const { return pushed_; }
    double evicted() const { return evicted_; }
};

// --- Mom (Momentum) ---

class Mom {
    int length_;
    detail::TaSamples buffer_;
    ValidWindowBar bar_;

public:
    explicit Mom(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_);
    }
};

// --- ROC (Rate of Change) ---

class ROC {
    int length_;
    detail::TaSamples buffer_;
    ValidWindowBar bar_;

public:
    explicit ROC(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_);
    }
};

// How many times in a row the value has risen from one call to the next; a tie or
// a fall starts again at 0. A call without a value leaves the count as it is, and
// so does the call right behind it. Falls are the rises of the mirrored value.
class RisingRun {
    double previous_ = na<double>(), saved_previous_ = na<double>();
    long long moves_ = 0, saved_moves_ = 0;

public:
    long long compute(double src) {
        saved_previous_ = previous_;
        saved_moves_ = moves_;
        if (!is_na(src) && !is_na(previous_)) moves_ = src > previous_ ? moves_ + 1 : 0;
        previous_ = src;
        return moves_;
    }
    long long recompute(double src) {
        previous_ = saved_previous_;
        moves_ = saved_moves_;
        return compute(src);
    }
};

// --- Rising ---

class Rising {
    int length_;
    RisingRun run_;

public:
    explicit Rising(int length);
    double compute(double src);
    double recompute(double src);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- Falling ---

class Falling {
    int length_;
    RisingRun run_;

public:
    explicit Falling(int length);
    double compute(double src);
    double recompute(double src);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- CCI (Commodity Channel Index) ---
//
// The mean is that of the last `length` numbers, the deviation from it that of
// the last `length` bars.
class CCI {
    int length_;
    detail::TwoClockSamples samples_;
    double mean_deviation_ = na<double>();

    double sample(double src, bool advance);

public:
    explicit CCI(int length);
    double compute(double src);
    double recompute(double src);
    // ta.dev of the same calls: what the last value was divided by.
    double mean_deviation() const { return mean_deviation_; }
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, samples_);
    }
};

// --- Cum (Cumulative Sum) ---

class Cum {
    double sum_;

    double saved_sum_;

public:
    Cum();
    double compute(double src);
    double recompute(double src);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- Chart all-time max/min of a series (ta.max / ta.min single-arg) ---

class AllTimeMax {
    double max_;
    bool has_;

    double saved_max_;
    bool saved_has_;

public:
    AllTimeMax();
    double compute(double src);
    double recompute(double src);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class AllTimeMin {
    double min_;
    bool has_;

    double saved_min_;
    bool saved_has_;

public:
    AllTimeMin();
    double compute(double src);
    double recompute(double src);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- RCI (Rank Correlation Index, Spearman × 100) ---

class RCI {
#ifdef PINEFORGE_READ_COUNTERS
    friend struct detail::read_counters::Probe;
#endif
    int length_;
    detail::RingSamples buffer_;
    std::vector<double> prices_;
    detail::TaSlots<int> order_;
    detail::TaSlots<double> price_rank_;

    double calculate();
    double sample(double src, bool advance);

public:
    explicit RCI(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_, prices_, order_, price_rank_);
    }
};

// --- Variance ---

class Variance {
    int length_;
    bool biased_;
    detail::TaSamples buffer_;
    ValidWindowBar bar_;

public:
    explicit Variance(int length, bool biased = true);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_);
    }
};

// --- Median ---

class Median {
#ifdef PINEFORGE_READ_COUNTERS
    friend struct detail::read_counters::Probe;
#endif
    int length_;
    detail::TaSamples buffer_{detail::ta_share(2, 0)};
    // The window in ascending order once `ordered_`. In one block it is kept
    // from bar to bar, elsewhere each bar sorts it anew.
    detail::TaSlots<double> scratch_;
    ValidWindowBar bar_;
    bool ordered_ = false;
    std::uint64_t sorts_ = 0;

    double middle() const;
    double calculate(double leaving, double entering);

public:
    explicit Median(int length);
    Median(const Median&) = default;
    Median(Median&&) = default;
    Median& operator=(Median&&) = default;
    // Without memory for one of its parts a copy stops half-way. The next bar
    // then sorts the window anew.
    Median& operator=(const Median& other) {
        const bool ordered = other.ordered_;
        ordered_ = false;
        length_ = other.length_;
        buffer_ = other.buffer_;
        scratch_ = other.scratch_;
        bar_ = other.bar_;
        sorts_ = other.sorts_;
        ordered_ = ordered;
        return *this;
    }
    double compute(double src);
    double recompute(double src);
    // How often the whole window was sorted.
    std::uint64_t sorts() const { return sorts_; }
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_, scratch_);
    }
};

// --- HighestBars ---

class HighestBars {
    ::pineforge::detail::FixedExtremeCore<true, true> core_;

public:
    explicit HighestBars(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, core_);
    }
};

// --- LowestBars ---

class LowestBars {
    ::pineforge::detail::FixedExtremeCore<false, true> core_;

public:
    explicit LowestBars(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, core_);
    }
};

// --- ALMA (Arnaud Legoux Moving Average) ---
// The Gaussian's centre is m = offset * (length - 1); with `floor` it is
// floor(offset * (length - 1)) ("whether the offset calculation is floored
// before ALMA is calculated", default false). Omitting floor is the unfloored
// ALMA, value for value.
class ALMA {
    int length_;
    double offset_, sigma_;
    bool floor_;
    detail::HeldSamples buffer_{detail::ta_share(2, 0)};
    detail::TaSlots<double> weights_{0, detail::ta_share(2, 1)};
    double norm_ = 0.0; // the weights added up in their order

    double weighted_mean() const;

    double sample(double src, bool advance);

public:
    ALMA(int length, double offset = 0.85, double sigma = 6.0, bool floor = false);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_, weights_);
    }
};

// Feature macro: ALMA takes the floor input (a fourth constructor argument).
#define PF_ALMA_HAS_FLOOR 1

// --- SWMA (Symmetrically Weighted Moving Average, period=4) ---

class SWMA {
    detail::HeldSamples buffer_;

    double sample(double src, bool advance);

public:
    SWMA();
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_);
    }
};

// --- MFI (Money Flow Index) ---

class MFI {
#ifdef PINEFORGE_READ_COUNTERS
    friend struct detail::read_counters::Probe;
#endif
    int length_;
    DynamicRingBuffer<double> pos_buffer_, neg_buffer_;
    double prev_src_;
    int bar_count_;

    // saved state for recompute
    double saved_prev_src_;
    int saved_bar_count_;
    DynamicRingBuffer<double> saved_pos_buffer_, saved_neg_buffer_;

public:
    explicit MFI(int length);
    double compute(double src, double vol);
    double recompute(double src, double vol);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, pos_buffer_, neg_buffer_, saved_pos_buffer_, saved_neg_buffer_);
    }
};

// --- CMO (Chande Momentum Oscillator) ---

class CMO {
    int length_;
    DynamicRingBuffer<double> up_buffer_, down_buffer_;
    double prev_src_;
    int bar_count_;

    // saved state for recompute
    double saved_prev_src_;
    int saved_bar_count_;
    DynamicRingBuffer<double> saved_up_buffer_, saved_down_buffer_;

public:
    explicit CMO(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, up_buffer_, down_buffer_, saved_up_buffer_, saved_down_buffer_);
    }
};

// --- TSI (True Strength Index) ---

class TSI {
    EMA ema_long_;
    EMA ema_short_;
    EMA ema_abs_long_;
    EMA ema_abs_short_;
    double prev_src_;
    int bar_count_;

    double saved_prev_src_;
    int saved_bar_count_;

public:
    TSI(int short_length, int long_length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, ema_long_, ema_short_, ema_abs_long_, ema_abs_short_);
    }
};

// --- WPR (Williams %R) ---

class WPR {
    Highest highest_;
    Lowest lowest_;

public:
    explicit WPR(int length);
    double compute(double close, double high, double low);
    double recompute(double close, double high, double low);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, highest_, lowest_);
    }
};

// --- COG (Center of Gravity) ---
//
// The weights go over the last `length` bars, the sum they are divided by over
// the last `length` numbers.
class COG {
    int length_;
    detail::TwoClockSamples samples_;

    double sample(double src, bool advance);

public:
    explicit COG(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, samples_);
    }
};

// --- BBW (Bollinger Bands Width) ---

class BBW {
    BB bb_;

public:
    BBW(int length, double mult);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, bb_);
    }
};

// --- KCW (Keltner Channel Width) ---

class KCW {
    KC kc_;

public:
    // Uses the same argument checks as KC, with its own function name.
    KCW(int length, double mult, bool use_true_range = true);
    template <class Int, KC::EnableIntMultiplier<Int> = 0>
    KCW(int length, Int mult, bool use_true_range = true)
        : KCW(length, KC::integer_multiplier(mult), use_true_range) {}
    double compute(double src, double high, double low, double close);
    double recompute(double src, double high, double low, double close);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, kc_);
    }
};

// Feature macro: KC and KCW take the range choice (a third constructor
// argument, use_true_range).
#define PF_KC_HAS_USE_TRUE_RANGE 1

// --- BarsSince ---

class BarsSince {
    int count_;
    bool ever_true_;

    int saved_count_;
    bool saved_ever_true_;

public:
    BarsSince();
    double compute(bool condition);
    double recompute(bool condition);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- ValueWhen ---

class ValueWhen {
    OwnedDeque<double> values_;
    long long max_occurrence_; // occurrences kept: max_occurrence + 1, at least 1

    // What the current bar did to values_, for recompute().
    double evicted_value_ = 0.0;
    bool pushed_ = false, evicted_ = false;

public:
    explicit ValueWhen(int max_occurrence = 1);
    double compute(bool condition, double source, int occurrence);
    double recompute(bool condition, double source, int occurrence);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, values_);
    }
};

// --- Correlation ---

class Correlation {
    std::size_t length_;
    detail::CorrelationWindow window_;

public:
    explicit Correlation(int length);
    double compute(double src1, double src2);
    double recompute(double src1, double src2);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        window_.observe_owned_storage(out);
    }
};

// --- TR (True Range as function) ---
//
// The range reads the close one bar back, never that of the last call. Where
// there is none, handle_na decides between high - low and na.
class TR {
    int bar_count_;
    bool handle_na_;
    int saved_bar_count_;
    detail::PreviousClose close_;

    double sample(double high, double low, double close, bool advance);

public:
    explicit TR(bool handle_na = false);
    double compute(double high, double low, double close);
    double recompute(double high, double low, double close);
    // The same with that close handed in.
    double compute(double high, double low, double close, double prev_chart_close);
    double recompute(double high, double low, double close, double prev_chart_close);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- PercentileWindow ---
// Both percentiles keep one ranked array across calls. The first held
// value >= the incoming number determines its rank before the oldest
// input leaves at its first match. A missing input enters last and matches
// the first missing rank on the way out.
class PercentileWindow {
    std::size_t length_;
    detail::TaSamples history_{detail::ta_share(2, 0)};
    // Small windows rank in the vector itself. With paged ranks the
    // vector exists only for callers requesting the entire result.
    std::vector<double> ranked_;
    std::optional<detail::TaSlots<double>> paged_;
    // Undo one interval shift. A missing value can itself be evicted.
    struct RankChange {
        std::size_t entered_at = 0, removed_at = 0;
        std::optional<double> evicted;
    } last_;
    void update(double src, bool replace);
    const std::vector<double>* export_ranked();

public:
    explicit PercentileWindow(int length);
    struct ObservedLength {};
    PercentileWindow(std::size_t length, ObservedLength);
    PercentileWindow(const PercentileWindow& other);
    PercentileWindow& operator=(const PercentileWindow& other);
    PercentileWindow(PercentileWindow&&) noexcept = default;
    PercentileWindow& operator=(PercentileWindow&&) noexcept = default;

    // Borrowed until the next update. Empty until the window is full.
    class RankedView {
        friend class PercentileWindow;
        const PercentileWindow* window_;
        std::size_t size_;
        explicit RankedView(const PercentileWindow& window)
            : window_(&window),
              size_(window.history_.size() == window.length_ ? window.length_ : 0) {}
    public:
        std::size_t size() const { return size_; }
        double operator[](std::size_t index) const {
            return window_->paged_ ? (*window_->paged_)[index] : window_->ranked_[index];
        }
        double nearest_rank(double percentage) const;
        double linear_interpolation(double percentage) const;
    };
    RankedView push_paged(double src);
    RankedView repush_paged(double src);

    // The ranked array once `length` values are held, else null.
    const std::vector<double>* push(double src);
    // The bar's value replaced by `src` (a push when nothing was pushed yet).
    const std::vector<double>* repush(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, history_, ranked_, paged_);
    }
};

// Shared nearest-rank selection for percentile windows. A null ranked window
// answers na, and a non-null window is already sorted as PercentileWindow
// maintains it.
double nearest_rank_of(const std::vector<double>* ranked, double percentage);

// --- PercentileNearestRank ---

class PercentileNearestRank {
    PercentileWindow window_;

public:
    explicit PercentileNearestRank(int length);
    double compute(double src, double percentage);
    double recompute(double src, double percentage);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, window_);
    }
};

// --- PercentileLinearInterpolation ---

class PercentileLinearInterpolation {
    PercentileWindow window_;

public:
    explicit PercentileLinearInterpolation(int length);
    double compute(double src, double percentage);
    double recompute(double src, double percentage);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, window_);
    }
};

// --- Volume indicators ---
class OBV {
    double sum_ = 0.0;
    double prev_close_ = na<double>();
    int bar_count_ = 0;

    // Mirror the initial committed state (see RMA::RMA) so a recompute()
    // before the first compute() restores a well-defined pristine state.
    double saved_sum_ = 0.0, saved_prev_close_ = na<double>();
    int saved_bar_count_ = 0;

public:
    OBV() = default;
    double compute(double close, double volume);
    double recompute(double close, double volume);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class AccDist {
    double sum_ = 0.0;

    // Mirror the initial committed sum_ (see RMA::RMA) so a recompute()
    // before the first compute() restores a well-defined pristine state.
    double saved_sum_ = 0.0;

public:
    AccDist() = default;
    double compute(double high, double low, double close, double volume);
    double recompute(double high, double low, double close, double volume);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class NVI {
    double nvi_ = 1.0;
    double prev_close_ = na<double>();
    double prev_volume_ = na<double>();
    int bar_count_ = 0;

    // Mirror the initial committed state (see RMA::RMA) so a recompute()
    // before the first compute() restores a well-defined pristine state.
    double saved_nvi_ = 1.0, saved_prev_close_ = na<double>(),
           saved_prev_volume_ = na<double>();
    int saved_bar_count_ = 0;

public:
    NVI() = default;
    double compute(double close, double volume);
    double recompute(double close, double volume);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class PVI {
    double pvi_ = 1.0;
    double prev_close_ = na<double>();
    double prev_volume_ = na<double>();
    int bar_count_ = 0;

    // Mirror the initial committed state (see RMA::RMA) so a recompute()
    // before the first compute() restores a well-defined pristine state.
    double saved_pvi_ = 1.0, saved_prev_close_ = na<double>(),
           saved_prev_volume_ = na<double>();
    int saved_bar_count_ = 0;

public:
    PVI() = default;
    double compute(double close, double volume);
    double recompute(double close, double volume);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class PVT {
    double pvt_ = 0.0;
    double prev_close_ = na<double>();

    // Mirror the initial committed state (see RMA::RMA) so a recompute()
    // before the first compute() restores a well-defined pristine state.
    double saved_pvt_ = 0.0, saved_prev_close_ = na<double>();

public:
    PVT() = default;
    double compute(double close, double volume);
    double recompute(double close, double volume);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class WAD {
    double wad_ = 0.0;
    double prev_close_ = na<double>();

    // Mirror the initial committed state (see RMA::RMA) so a recompute()
    // before the first compute() restores a well-defined pristine state.
    double saved_wad_ = 0.0, saved_prev_close_ = na<double>();

public:
    WAD() = default;
    double compute(double high, double low, double close);
    double recompute(double high, double low, double close);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class WVAD {
public:
    WVAD() = default;
    double compute(double open, double high, double low, double close, double volume);
    double recompute(double open, double high, double low, double close, double volume);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class III {
public:
    III() = default;
    double compute(double high, double low, double close, double volume);
    double recompute(double high, double low, double close, double volume);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// --- VWAP Bands result (3-tuple: vwap, upper_band, lower_band) ---
struct VWAPBandsResult {
    double vwap;
    double upper;
    double lower;
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

class VWAP {
    double cum_pv_ = 0.0;
    double cum_vol_ = 0.0;
    // Sum of (price^2 * volume) for running variance computation used by
    // compute_bands(). Variance = cum_pv_sq_ / cum_vol_ - mean^2.
    double cum_pv_sq_ = 0.0;
    // Anchor day index: the SESSION day of the bar (session_day_index —
    // timestamp_ms / 86_400_000 on a UTC/24x7 symbol, the 17:00-ET-keyed
    // trading day on forex, the 09:30 RTH day on equities). On the first
    // compute() call we record this from the bar timestamp; on every
    // subsequent compute() the cumulator is reset whenever the day index
    // advances. Pine v6 `ta.vwap(source)` defaults to a Daily anchor
    // (`anchor = timeframe.change("1D")` on the SYMBOL's daily bar); the
    // engine matches that when the codegen threads syminfo tz + session.
    int64_t anchor_day_ = std::numeric_limits<int64_t>::min();

    // Mirror the initial committed state (see RMA::RMA) so a recompute()
    // before the first compute() restores a well-defined pristine state.
    double saved_cum_pv_ = 0.0, saved_cum_vol_ = 0.0, saved_cum_pv_sq_ = 0.0;
    int64_t saved_anchor_day_ = std::numeric_limits<int64_t>::min();

    void roll_anchor(int64_t day);

public:
    VWAP() = default;
    // A timestamp alone uses the bound input day when it holds the bar,
    // otherwise the UTC day. The explicit forms take the clock here.
    // Feature macro PF_VWAP_HAS_SESSION_ANCHOR (below the class) lets
    // generated code compile the (tz, session) tail out on older engines.
    double compute(double src, double volume, int64_t timestamp_ms);
    double recompute(double src, double volume, int64_t timestamp_ms);
    double compute(double src, double volume, int64_t timestamp_ms,
                   const std::string& tz, const std::string& session);
    double recompute(double src, double volume, int64_t timestamp_ms,
                     const std::string& tz, const std::string& session);
    VWAPBandsResult compute_bands(double src, double volume, int64_t timestamp_ms, double stdev_mult);
    VWAPBandsResult recompute_bands(double src, double volume, int64_t timestamp_ms, double stdev_mult);
    VWAPBandsResult compute_bands(double src, double volume, int64_t timestamp_ms, double stdev_mult,
                                  const std::string& tz, const std::string& session);
    VWAPBandsResult recompute_bands(double src, double volume, int64_t timestamp_ms, double stdev_mult,
                                    const std::string& tz, const std::string& session);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// Feature macro: the emitted prelude's PF_VWAP_SESSION_ANCHOR_ARGS(tz, s)
// expands to `, tz, s` only when this is defined (see VWAP overloads above).
#define PF_VWAP_HAS_SESSION_ANCHOR 1

// --- VWAP Bands wrapper class (3-tuple form: ta.vwap(src, anchor, stdev_mult)) ---
// Wraps VWAP and routes compute/recompute to compute_bands/recompute_bands with
// a fixed stdev_mult supplied at construction time. This lets the codegen use
// the standard .compute()/.recompute() dispatch pattern for tuple returns.
class VWAPBands {
    VWAP vwap_;
    double stdev_mult_;
public:
    explicit VWAPBands(double stdev_mult) : stdev_mult_(stdev_mult) {}
    VWAPBandsResult compute(double src, double volume, int64_t timestamp_ms) {
        return vwap_.compute_bands(src, volume, timestamp_ms, stdev_mult_);
    }
    VWAPBandsResult recompute(double src, double volume, int64_t timestamp_ms) {
        return vwap_.recompute_bands(src, volume, timestamp_ms, stdev_mult_);
    }
    VWAPBandsResult compute(double src, double volume, int64_t timestamp_ms,
                            const std::string& tz, const std::string& session) {
        return vwap_.compute_bands(src, volume, timestamp_ms, stdev_mult_, tz, session);
    }
    VWAPBandsResult recompute(double src, double volume, int64_t timestamp_ms,
                              const std::string& tz, const std::string& session) {
        return vwap_.recompute_bands(src, volume, timestamp_ms, stdev_mult_, tz, session);
    }
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, vwap_);
    }
};

// --- Anchored VWAP (the accumulation restarts where the caller says) ---
// VWAP over the bars since the most recent bar whose `anchor` was true, that
// bar included: an anchored bar starts a new accumulation, and until the first
// anchored bar the value is na (ta.vwap's anchor: "When true, calculations
// reset"; "Calculations only begin the first time the anchor condition
// becomes true. Until then, the function returns na"). The arithmetic is
// VWAP's -- running sums of src * volume, src * src * volume and volume, the
// bands mean +/- stdev_mult * sqrt(max(0, sum(src*src*volume) / sum(volume) -
// mean * mean)) -- so an anchor raised on the bars where VWAP's session day
// changes, and on the first bar, reproduces VWAP bit for bit. A missing price
// makes the weighted sums missing until the next anchor. Missing volume skips
// the bar after any reset. A zero summed volume answers na. recompute()
// re-runs the current bar from the state its first compute() found, anchor included.
class AnchoredVWAP {
    double cum_pv_ = 0.0;
    double cum_vol_ = 0.0;
    double cum_pv_sq_ = 0.0;
    bool started_ = false;   // an anchored bar has been seen

    // Mirror the initial committed state (see RMA::RMA) so a recompute()
    // before the first compute() restores a well-defined pristine state.
    double saved_cum_pv_ = 0.0, saved_cum_vol_ = 0.0, saved_cum_pv_sq_ = 0.0;
    bool saved_started_ = false;

    // Folds one bar into the sums; false when the bar has no value.
    bool accumulate(double src, double volume, bool anchor);

public:
    AnchoredVWAP() = default;
    double compute(double src, double volume, bool anchor);
    double recompute(double src, double volume, bool anchor);
    VWAPBandsResult compute_bands(double src, double volume, bool anchor, double stdev_mult);
    VWAPBandsResult recompute_bands(double src, double volume, bool anchor, double stdev_mult);
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// The 3-tuple form with a construction-time stdev_mult, for the standard
// compute()/recompute() dispatch (VWAPBands' shape). A per-bar multiplier goes
// through AnchoredVWAP::compute_bands directly.
class AnchoredVWAPBands {
    AnchoredVWAP vwap_;
    double stdev_mult_;
public:
    explicit AnchoredVWAPBands(double stdev_mult) : stdev_mult_(stdev_mult) {}
    VWAPBandsResult compute(double src, double volume, bool anchor) {
        return vwap_.compute_bands(src, volume, anchor, stdev_mult_);
    }
    VWAPBandsResult recompute(double src, double volume, bool anchor) {
        return vwap_.recompute_bands(src, volume, anchor, stdev_mult_);
    }
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, vwap_);
    }
};

// Feature macro: AnchoredVWAP / AnchoredVWAPBands exist (generated code may
// compile an anchored call site out on older engines, as with
// PF_VWAP_HAS_SESSION_ANCHOR).
#define PF_VWAP_HAS_ANCHOR_INPUT 1

// --- Statistical ---
class Mode {
    struct CountEntry {
        double value = na<double>();
        int count = 0;
        unsigned char state = 0;  // 0 empty, 1 occupied, 2 deleted
        void observe_owned_storage(OwnedStorage&) const noexcept {} // scalar record
    };

    int length_;
    detail::TaSamples buffer_{detail::ta_share(2, 0)};
    detail::TaSlots<CountEntry> counts_;
    ValidWindowBar bar_;

    void add_count(double value);
    void remove_count(double value);
    double current_mode() const;

public:
    explicit Mode(int length);
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, buffer_, counts_);
    }
};

class Range {
    int length_;
    ::pineforge::detail::ExtremeCallWindow highest_, lowest_;
    double sample(double src, bool advance);

public:
    explicit Range(int length)
        : length_(length > 0 ? length : 0),
          highest_(static_cast<std::size_t>(length_), WindowCacheScope::current()),
          lowest_(static_cast<std::size_t>(length_), WindowCacheScope::current()) {}
    double compute(double src);
    double recompute(double src);
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, highest_, lowest_);
    }
};

// The mean is that of the last `length` numbers, the distances from it are those
// of the last `length` bars.
class Dev {
    int length_;
    detail::TwoClockSamples samples_;
    double sample(double src, bool advance);
public:
    explicit Dev(int length) : length_(length), samples_(length) {}
    double compute(double src);
    double recompute(double src);
public:
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, samples_);
    }
};

// --- pivot_point_levels (free function) ---
// The 11 pivot levels [P, R1, S1, R2, S2, R3, S3, R4, S4, R5, S5] of one
// period's high, low and close, na for the levels a type does not define and
// all na for a missing input; an unknown name answers P alone. Traditional,
// Fibonacci, Classic and Camarilla are PivotPointLevels' formulas bit for bit.
// Woodie and DM are a historical approximation kept for source compatibility:
// this signature carries neither the next period's open, which Woodie's pivot
// weights (it weights the close, and spaces R3..S4 as Classic does), nor the
// period's open, which DM compares with the close (it branches on the close
// meeting the high or the low). The overload below takes both, and
// ta::PivotPointLevels is the TradingView form.
std::vector<double> pivot_point_levels(const std::string& method,
                                       double high, double low, double close);

// The same 11 levels from the period's open, high, low and close and the open
// of the period after it -- the period the levels are for -- for every type as
// PivotPointLevels computes them: anchored on every bar with developing =
// false, its levels on a bar are this overload's of the bar before (open,
// high, low, close) and the bar's own open, bit for bit. Only Woodie reads
// next_open and only DM reads open; a formula missing an input it reads leaves
// all eleven na. The type by name: pivot_levels_type(), which throws
// std::invalid_argument for any other.
std::vector<double> pivot_point_levels(const std::string& method, double open, double high,
                                       double low, double close, double next_open);

// --- Pivot point levels of an anchored period ---
// The six pivot types. DM is DeMark's.
enum class PivotLevelsType : unsigned char {
    Traditional = 0,
    Fibonacci = 1,
    Woodie = 2,
    Classic = 3,
    DM = 4,
    Camarilla = 5,
};

// The type spelled "Traditional", "Fibonacci", "Woodie", "Classic", "DM" or
// "Camarilla"; std::invalid_argument for any other name.
PivotLevelsType pivot_levels_type(const std::string& name);

// The 11 pivot levels [P, R1, S1, R2, S2, R3, S3, R4, S4, R5, S5] of a
// period of bars, na for the levels a type does not define. A period runs
// from an anchored bar (bar 0 before the first anchor) to the bar before the
// next anchored bar; a period is aggregated as its first finite open, highest
// finite high, lowest finite low and last finite close.
//
// developing = false: the levels computed on the last anchored bar, from the
// period that bar closed (and, for Woodie, that bar's own open -- the open of
// the period the levels are for), held until the next anchored bar; all na
// before the first anchored bar that closes a non-empty period.
// developing = true: the levels of the period in progress, this bar included,
// recomputed on every bar (DM reads the period's own open). Woodie has no
// developing levels -- its levels need the open of the period after the one
// measured -- so compute() and recompute() throw std::runtime_error for that
// pair, which fails a run as any exception out of a script callback does.
//
// The formulas are the standard pivot definitions, Traditional's R3..S5 and
// Woodie's among them, evaluated operation by operation as written: P =
// (H + L + C) / 3, R1 = P * 2 - L, ..., R3 = P * 2 + (H - 2 * L), ..., R5 =
// P * 4 + (H - 4 * L); Woodie P = (H + L + 2 * O_next) / 4, R3 = H + 2 * (P -
// L), R4 = R3 + (H - L); DM X = O == C ? H + L + 2 * C : C > O ? 2 * H + L +
// C : 2 * L + H + C, P = X / 4, R1 = X / 2 - L, S1 = X / 2 - H; Camarilla R1 =
// C + 1.1 * (H - L) / 12, ..., R5 = (H / L) * C (na on a zero low), S5 = C -
// (R5 - C). Anchored on every bar with developing = false, this is the
// six-argument free function above for every type, and the four-argument one
// for every type but Woodie and DM.
// recompute() re-runs the current bar from the state its first compute()
// found.
class PivotPointLevels {
public:
    PivotPointLevels() = default;
    std::vector<double> compute(PivotLevelsType type, bool anchor, bool developing,
                                double open, double high, double low, double close);
    std::vector<double> recompute(PivotLevelsType type, bool anchor, bool developing,
                                  double open, double high, double low, double close);
    // The type by name (pivot_levels_type()).
    std::vector<double> compute(const std::string& type, bool anchor, bool developing,
                                double open, double high, double low, double close);
    std::vector<double> recompute(const std::string& type, bool anchor, bool developing,
                                  double open, double high, double low, double close);

private:
    struct Period {
        double open = na<double>();
        double high = na<double>();
        double low = na<double>();
        double close = na<double>();
        void enter(double o, double h, double l, double c);
    };
    struct Levels {
        double v[11];
    };
    static Levels no_levels();

    Period period_;                        // the period in progress
    Levels held_ = no_levels();            // the levels of the last closed period
    Period saved_period_;
    Levels saved_held_ = no_levels();
public:
    // All retained fields are inline scalars (or scalar-only aggregates).
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

// Feature macro: PivotPointLevels / PivotLevelsType / pivot_levels_type exist.
#define PF_PIVOT_LEVELS_HAS_ANCHOR 1

} // namespace ta

} // namespace pineforge
