#pragma once
// TradingView's ta.* calls whose length (or factor) is not a constant.
//
// A Pine length argument is qualified const, input, simple or series.
// TradingView compiles a series length only for the functions that declare
// it (ta.highest, ta.lowest, ta.highestbars, ta.lowestbars, ta.sma, ...):
// ta.rma, ta.ema, ta.rsi, ta.atr, ta.dmi, ta.macd, ta.kc, ta.hma, ta.tsi,
// ta.rci and ta.supertrend's atrPeriod refuse it at compile time (CE10123
// "An argument of series int type was used but a simple int is expected").
// Checked fixed-length Pine calls use the wrappers below.
//
// * A simple length is fixed for the whole run: TradingView answers exactly
//   the const-length call (rec-simple: ta.rsi/ema/rma/atr, chart and a
//   request.security("5") payload, 150/150 bars on BINANCE:BTCUSDT 15 and
//   NYSE:US_EQ_B 15; win-qual: a sparse ta.lowest / ta.highestbars / ta.sma with a
//   simple length equals the const one on 46/46 calls). FirstCallBound builds
//   the fixed-length class from the arguments of the site's first execution.
// * A series length re-windows every call: SeriesHighest, SeriesLowest,
//   SeriesHighestBars, SeriesLowestBars, SeriesPivotHigh and SeriesPivotLow
//   implement the rule documented at SeriesWindowExtreme.
// * ta.percentile_nearest_rank with a series length appends its source on
//   every call at the call site, including repeated calls in one bar, then
//   ranks the last `length` appended values. It answers na until that many
//   values have been appended. While the length stays constant, the position
//   of na values among the others follows the constant-length class; after a
//   length change, the new window is replayed in appended time order.
//   Re-execution of a bar containing a call site that runs more than once is
//   not modelled, as with the constant-length class. Pinned by one TradingView
//   number pair of a loop call; the shape of a call inside an `if` is not
//   pinned by a tape.
// * ta.supertrend accepts a series factor but uses the factor of its first
//   execution for the whole run (PineSupertrend).
//
// A length of 0, a negative length or an na length stops the run, as it
// stops TradingView's (the texts below are TradingView's own).
#include <pineforge/ta.hpp>
#include <pineforge/math.hpp>
#include <pineforge/na.hpp>
#include <pineforge/detail/ta_lookback.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta_compare_band.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge {
namespace source {

// The integer a simple-qualified length argument carries, checked the way
// TradingView checks it on the call's first execution: na stops the run with
// "Invalid value of the '<argument>' argument in the '<function>' function.
// It must not be na" (RE10003), zero or a negative value with "Invalid value
// of the '<argument>' argument (<value>) in the '<function>' function. It
// must be > 0." (RE10001) -- pinned on ta.rsi / ta.ema with a simple length
// of 0, -3 and na (tv/edge). A float value truncates toward zero, as Pine's
// int() does.
int simple_ta_length(double value, const char* function, const char* argument);
int simple_ta_length(int value, const char* function, const char* argument);
int simple_ta_length(std::int64_t value, const char* function, const char* argument);

// A missing numeric argument reaches a TA call as a double NaN, including
// either infinity or the integer na sentinel. The source value keeps its sign.
inline double ta_number(double value) { return is_na(value) ? na<double>() : value; }
inline double ta_number(int value) {
    return is_na(value) ? na<double>() : static_cast<double>(value);
}
inline double ta_number(std::int64_t value) {
    return is_na(value) ? na<double>() : static_cast<double>(value);
}

// A length argument of the checked adapters below as a double: ta_number for
// int, int64 and double, the only types whose integer na the adapters know.
// A length of another integer or floating type, including long long where
// std::int64_t is long (and the reverse), fails to compile by design; the
// codegen's own tests show which types generated code passes.
template <class T>
double ta_length_number(T value) {
    static_assert(std::is_same<T, int>::value || std::is_same<T, std::int64_t>::value ||
                      std::is_same<T, double>::value,
                  "a TA length is an int, an int64_t or a double");
    return ta_number(value);
}

// A fixed-length TA object built on the first execution of its call site
// from that execution's arguments (a simple length is the same on every
// bar, so the first execution's value is the run's value). `make` returns
// the object, or the checked int length it is built from. Later calls
// reuse it and never evaluate `make` again.
// compute(make, args...) / recompute(make, args...) bind, then forward.
template <class T>
class FirstCallBound {
    std::optional<T> object_;

public:
    template <class Make>
    T& bind(Make&& make) {
        if (!object_) object_.emplace(std::forward<Make>(make)());
        return *object_;
    }
    bool bound() const { return object_.has_value(); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }

    template <class Make, class... Args>
    decltype(auto) compute(Make&& make, Args&&... args) {
        return bind(std::forward<Make>(make)).compute(std::forward<Args>(args)...);
    }
    template <class Make, class... Args>
    decltype(auto) recompute(Make&& make, Args&&... args) {
        return bind(std::forward<Make>(make)).recompute(std::forward<Args>(args)...);
    }
};

// Checked EMA-family adapters: ta.ema, ta.tsi, ta.macd, ta.kc and ta.kcw with
// the length check of simple_ta_length. The constructor stores the length
// arguments and never throws, so an invalid length cannot stop a run before
// its first bar. The first compute() or recompute() checks every length
// argument with TradingView's function and argument names, in the
// signature's order (which of two invalid lengths TradingView reports first
// is not pinned: the signature's order is an assumption), and then builds the
// fixed-length class of <pineforge/ta.hpp> from the checked lengths. A failed
// check builds nothing, so the next call checks again. After a passed check
// every call delegates to that class, so the values for a valid length are
// the class's own. The ambient ta::ema_na_warmup_flag() is neither read nor
// changed here: the built class reads it as it always does. A length argument
// is taken as an int, int64 or double (ta_number keeps an integer na as na);
// the function names are written without "ta.", as simple_ta_length's other
// callers write them ("supertrend", "sma"). A length that simple_ta_length
// limits to INT_MAX (a larger double or int64 value) is passed on as it is,
// as for every other call of this header. The fixed-length class computes
// its own coefficients: ta::EMA converts the length to double before
// adding one in the denominator of its smoothing factor.
// Covered: the length constructor (explicit only for PineEma, as for the
// classes), compute, recompute and observe_owned_storage: the paired codegen
// maps ta.ema, ta.tsi, ta.macd, ta.kc and ta.kcw to these types and its shims
// call only those members. Not forwarded: the EmaSeeding constructor,
// input_ready overloads, ready(), save(), restore().
class PineEma {
    double length_;
    std::optional<ta::EMA> object_;

    ta::EMA& bound() {
        if (!object_) object_.emplace(simple_ta_length(length_, "ema", "length"));
        return *object_;
    }

public:
    // Arithmetic lengths only, so the copy constructor is never shadowed.
    template <class Length,
              class = std::enable_if_t<std::is_arithmetic<Length>::value>>
    explicit PineEma(Length length) : length_(ta_length_number(length)) {}
    double compute(double src) { return bound().compute(src); }
    double recompute(double src) { return bound().recompute(src); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

class PineTsi {
    double short_length_;
    double long_length_;
    std::optional<ta::TSI> object_;

    ta::TSI& bound() {
        if (!object_) {
            const int short_length = simple_ta_length(short_length_, "tsi", "short_length");
            const int long_length = simple_ta_length(long_length_, "tsi", "long_length");
            object_.emplace(short_length, long_length);
        }
        return *object_;
    }

public:
    template <class Short, class Long>
    PineTsi(Short short_length, Long long_length)
        : short_length_(ta_length_number(short_length)),
          long_length_(ta_length_number(long_length)) {}
    double compute(double src) { return bound().compute(src); }
    double recompute(double src) { return bound().recompute(src); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

class PineMacd {
    double fastlen_;
    double slowlen_;
    double siglen_;
    std::optional<ta::MACD> object_;

    ta::MACD& bound() {
        if (!object_) {
            const int fastlen = simple_ta_length(fastlen_, "macd", "fastlen");
            const int slowlen = simple_ta_length(slowlen_, "macd", "slowlen");
            const int siglen = simple_ta_length(siglen_, "macd", "siglen");
            object_.emplace(fastlen, slowlen, siglen);
        }
        return *object_;
    }

public:
    template <class Fast, class Slow, class Signal>
    PineMacd(Fast fastlen, Slow slowlen, Signal siglen)
        : fastlen_(ta_length_number(fastlen)), slowlen_(ta_length_number(slowlen)),
          siglen_(ta_length_number(siglen)) {}
    ta::MACDResult compute(double src) { return bound().compute(src); }
    ta::MACDResult recompute(double src) { return bound().recompute(src); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

class PineKc {
    double length_;
    double mult_;
    bool use_true_range_;
    std::optional<ta::KC> object_;

    ta::KC& bound() {
        if (!object_)
            object_.emplace(simple_ta_length(length_, "kc", "length"), mult_, use_true_range_);
        return *object_;
    }

public:
    template <class Length>
    PineKc(Length length, double mult, bool use_true_range = true)
        : length_(ta_length_number(length)), mult_(mult), use_true_range_(use_true_range) {}
    ta::KCResult compute(double src, double high, double low, double close) {
        return bound().compute(src, high, low, close);
    }
    ta::KCResult recompute(double src, double high, double low, double close) {
        return bound().recompute(src, high, low, close);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

class PineKcw {
    double length_;
    double mult_;
    bool use_true_range_;
    std::optional<ta::KCW> object_;

    ta::KCW& bound() {
        if (!object_)
            object_.emplace(simple_ta_length(length_, "kcw", "length"), mult_, use_true_range_);
        return *object_;
    }

public:
    template <class Length>
    PineKcw(Length length, double mult, bool use_true_range = true)
        : length_(ta_length_number(length)), mult_(mult), use_true_range_(use_true_range) {}
    double compute(double src, double high, double low, double close) {
        return bound().compute(src, high, low, close);
    }
    double recompute(double src, double high, double low, double close) {
        return bound().recompute(src, high, low, close);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

// The history a series-length window reads: one value per bar of the
// evaluation context, from the call site's first execution on. A bar the site
// executes holds its source; a bar it skips holds the value of the last
// execution before it. Keep 0 retains the whole history; a positive keep
// allows retirement in whole chunks. Numeric storage is copy-on-write; its
// resident cache size is independent of the retained lookback.
class HeldHistory {
public:
    static constexpr std::size_t kChunk = 1024;

    HeldHistory() : HeldHistory(WindowCacheScope::current()) {}
    explicit HeldHistory(WindowCacheCapacity cache)
        : values_(cache) {}
    bool empty() const { return count_ == 0; }
    long long first_bar() const { return first_bar_; }
    long long last_bar() const { return first_bar_ + count_ - 1; }
    // Appends bars up to and including `bar`, each skipped bar holding the
    // last value, then writes `value` for `bar`.
    void write(long long bar, double value, std::size_t keep);
    // The value held for `bar`; the caller keeps `bar` in
    // [first_bar(), last_bar()].
    double at(long long bar) const;
    WindowCacheCapacity cache_capacity() const { return values_.cache_capacity(); }
    WindowCacheStats cache_stats() const { return values_.cache_stats(); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        values_.observe_owned_storage(out);
    }

private:
    void ensure_slots(std::size_t minimum, std::size_t keep);
    std::size_t slot(std::size_t offset) const;
    void push(double value, std::size_t keep);
    void drop_front_chunks(std::size_t keep);

    ::pineforge::detail::WindowValues<double> values_;
    std::size_t head_ = 0;
    long long first_bar_ = 0;   // the bar at head_
    long long count_ = 0;       // bars held
};

// What the source of a site showed, for a length that changes by call: every
// number with its bar, oldest first, and one missing value for a stretch of
// them. Where `missing_counts`, a missing value is a value like any other and
// each call has its own. A bar without a sample of its own shows the sample
// before it, so a gap costs nothing, however long it is. The bars are stored
// only once two samples next to each other lie more than one bar apart. A
// lookback cap keeps the last cap + 2 numbers, one more than the longest window
// it admits.
class SourceHistory {
    template <class T>
    using Values = ::pineforge::detail::WindowValues<T>;
    static constexpr std::size_t kMostSlots =
        std::numeric_limits<std::size_t>::max() / sizeof(double);

public:
    SourceHistory(WindowCacheCapacity cache, std::int64_t maximum, bool missing_counts = false)
        : values_(cache), bars_(cache), missing_counts_(missing_counts) {
        if (maximum > 0 && static_cast<std::uint64_t>(maximum) < kMostSlots - 2)
            keep_ = static_cast<std::size_t>(maximum) + 2;
    }
    // Copy even from an rvalue: the counts still name the source's storage.
    SourceHistory(const SourceHistory&) = default;
    SourceHistory& operator=(const SourceHistory&) = default;

    WindowCacheCapacity cache_capacity() const { return values_.cache_capacity(); }
    std::size_t numbers() const noexcept { return numbers_; }
    // The latest call's bar, counted from the site's first call, and from the
    // chart's first bar.
    std::int64_t bar() const noexcept { return bar_; }
    std::int64_t chart_bar() const { return call_.bars(); }
    // The sample `back` places before the newest one, and how many bars before
    // the latest call it was given.
    double value(std::size_t back) const { return values_.read(slot(size_ - 1 - back)); }
    std::int64_t age(std::size_t back) const {
        if (bars_.size() != 0) return bar_ - bars_.read(slot(size_ - 1 - back));
        return bar_ - newest_ + static_cast<std::int64_t>(back);
    }
    // What the source showed `bars` bars before the latest call, na before the
    // site's first one.
    double shown(std::uint64_t bars) const {
        if (bars >= static_cast<std::uint64_t>(bar_)) return na<double>();
        const auto wanted = static_cast<std::int64_t>(bars);
        // Samples lie at least one bar apart, so the one shown is at most `bars`
        // places back, and exactly that many where every bar has its own.
        std::size_t back = std::min(static_cast<std::size_t>(bars), size_ - 1);
        std::size_t newer = back != 0 && age(back - 1) < wanted ? back : 0;
        while (newer < back) {
            const std::size_t middle = newer + (back - newer) / 2;
            if (age(middle) < wanted) newer = middle + 1;
            else back = middle;
        }
        return value(back);
    }
    // How many of the newest samples hold the last `count` numbers; the caller
    // keeps `count` at or below numbers().
    std::size_t holding(std::size_t count) const {
        if (count <= in_a_row_) return count;
        std::size_t samples = 0;
        for (; count != 0; ++samples) count -= !is_na(value(samples));
        return samples;
    }
    void give(double value, bool advance) {
        const long long bars = call_.step(advance);
        bar_ += bars;
        if (bars) {
            before_ = in_a_row_;
        } else if (added_) {
            // Another call on the same bar takes the place of the one before.
            numbers_ -= in_a_row_ != 0;
            in_a_row_ = before_;
            --newest_;
            --size_;
        }
        const bool number = missing_counts_ || !is_na(value);
        // A missing value that the source shows already adds nothing.
        added_ = number || in_a_row_ != 0 || size_ == 0;
        if (added_) append(value, number);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, values_, bars_);
    }

private:
    std::size_t slot(std::size_t index) const {
        const std::size_t remaining = values_.size() - oldest_;
        return index >= remaining ? index - remaining : oldest_ + index;
    }
    void append(double value, bool number) {
        if (number && keep_ != 0 && numbers_ == keep_) {
            // The oldest number leaves, and a missing value before it.
            for (bool left = false; !left; --size_) {
                left = in_a_row_ >= size_ || !is_na(values_.read(oldest_));
                oldest_ = oldest_ + 1 == values_.size() ? 0 : oldest_ + 1;
            }
            --numbers_;
        }
        if (size_ == values_.size()) grow();
        if (size_ != 0 && bars_.size() == 0 && bar_ != newest_ + 1) {
            Values<std::int64_t> bars(values_.size(), 0, cache_capacity());
            for (std::size_t back = 0; back < size_; ++back)
                bars.write(slot(size_ - 1 - back), newest_ - static_cast<std::int64_t>(back));
            bars_ = std::move(bars);
        }
        values_.write(slot(size_), value);
        if (bars_.size() != 0) bars_.write(slot(size_), bar_);
        newest_ = bar_;
        ++size_;
        numbers_ += number;
        in_a_row_ = number ? in_a_row_ + 1 : 0;
    }
    void grow() {
        const std::size_t held = values_.size();
        std::size_t capacity = held == 0 ? Values<double>::kChunk
                                         : (held > kMostSlots / 2 ? kMostSlots : 2 * held);
        if (held < keep_ && capacity > keep_) capacity = keep_;
        // One more than the representable extent is refused by the storage.
        if (capacity <= held) capacity = held + 1;
        Values<double> values(capacity, na<double>(), cache_capacity());
        Values<std::int64_t> bars(bars_.size() != 0 ? capacity : 0, 0, cache_capacity());
        for (std::size_t index = 0; index < size_; ++index) {
            values.write(index, values_.read(slot(index)));
            if (bars.size() != 0) bars.write(index, bars_.read(slot(index)));
        }
        values_ = std::move(values);
        bars_ = std::move(bars);
        oldest_ = 0;
    }

    Values<double> values_;
    Values<std::int64_t> bars_;    // empty while the samples lie one bar apart
    ::pineforge::detail::CallBar call_;
    std::size_t keep_ = 0;         // how many numbers stay, 0 for all of them
    std::size_t oldest_ = 0;       // the slot of the oldest sample
    std::size_t size_ = 0;
    std::size_t numbers_ = 0;
    std::size_t in_a_row_ = 0;     // numbers since the last missing value
    std::size_t before_ = 0;       // the same without the latest bar
    std::int64_t bar_ = 0;
    std::int64_t newest_ = 0;      // the newest sample's bar
    bool added_ = false;           // whether the latest call added the newest sample
    bool missing_counts_;
};

// What a fixed-length class remembers of its source, and so what a new object is
// given of the calls before.
enum class WindowReach {
    Numbers,   // the last `length` numbers, each on its bar, and one more:
               // another call on the same bar needs the number that has left
    Bars,      // what the source showed on each of the last `length` bars
    Ring       // `length` + 1 places that the chart's bars take in turn
};

// A fixed-length class at the length each call gives. While the length stays,
// every call goes to one object. Another length builds a new object and gives it
// what it would remember. A ring begins anew with the last `length` + 1 calls:
// a place that none of them wrote shows 0, whatever older rounds left there.
template <class Fixed, WindowReach Reach = WindowReach::Numbers>
class ReplayedWindow {
public:
    explicit ReplayedWindow(WindowCacheCapacity cache)
        : history_(cache, max_lookback_, Reach != WindowReach::Numbers) {}
    ReplayedWindow(const ReplayedWindow&) = default;
    ReplayedWindow& operator=(const ReplayedWindow&) = default;

    // The host's lookback cap, for the check of a length.
    std::int64_t max_lookback() const noexcept { return max_lookback_; }
    // The next call builds a new object, whatever its length.
    void renew() noexcept { length_ = 0; }

    // One call with its checked length: na while the window isn't full.
    double call(double source, std::uint64_t length, bool advance) {
        return call(source, length, advance,
                    [](Fixed& fixed, double value) { return fixed.compute(value); });
    }
    // The same where the object takes more: `compute` gives it one value, and
    // `arguments` are its constructor's after the length.
    template <class Compute, class... Arguments>
    double call(double source, std::uint64_t length, bool advance, Compute compute,
                Arguments... arguments) {
        history_.give(source, advance);
        // A call that doesn't come to its end leaves no object to go on with.
        const bool same = std::exchange(length_, 0) == length;
        if (filled() < length) {
            fixed_.reset();
            return na<double>();
        }
        // The object's own chart begins with the oldest bar it can be given.
        const ta::BarContextScope own_bars(history_.bar(),
                                           history_.bar() - static_cast<std::int64_t>(length));
        if (!same) replay(length, compute, arguments...);
        const double answer = compute(*fixed_, source);
        length_ = length;
        return answer;
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, history_, fixed_);
    }

private:
    // The longest window that is full: a ring goes by the chart's bars, the bars
    // before the site's first call included.
    std::uint64_t filled() const {
        if constexpr (Reach == WindowReach::Numbers) return history_.numbers();
        else if constexpr (Reach == WindowReach::Bars) return static_cast<std::uint64_t>(history_.bar());
        else return static_cast<std::uint64_t>(history_.chart_bar());
    }
    // A new object of `length` with what it would remember before the call.
    template <class Compute, class... Arguments>
    void replay(std::uint64_t length, Compute& compute, const Arguments&... arguments) {
        if (length > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
            throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                {{"resource", "layout"}}, "window length is not representable");
        {
            const WindowCacheScope scope(history_.cache_capacity());
            fixed_.emplace(static_cast<int>(length), arguments...);
        }
        const auto give = [&](std::uint64_t age, double value) {
            ta::bar_context().bar_index = history_.bar() - static_cast<std::int64_t>(age);
            compute(*fixed_, value);
        };
        if constexpr (Reach == WindowReach::Numbers) {
            const auto numbers = std::min(static_cast<std::size_t>(length) + 1, history_.numbers());
            for (std::size_t back = history_.holding(numbers); back-- != 0;)
                if (history_.age(back) != 0) give(history_.age(back), history_.value(back));
        } else if constexpr (Reach == WindowReach::Bars) {
            for (std::uint64_t age = length; --age != 0;) give(age, history_.shown(age));
        } else {
            // A place shows the newest of those calls that lies whole rounds back.
            const std::size_t places = static_cast<std::size_t>(length) + 1;
            ::pineforge::detail::WindowValues<double> ring(places, 0.0, history_.cache_capacity());
            for (std::size_t back = std::min(places, history_.numbers()); back-- != 0;)
                ring.write(static_cast<std::uint64_t>(history_.age(back)) % places,
                           history_.value(back));
            for (std::uint64_t age = length; age != 0; --age) give(age, ring.read(age));
        }
        ta::bar_context().bar_index = history_.bar();
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SourceHistory history_;
    std::optional<Fixed> fixed_;   // has taken every call up to the latest
    std::uint64_t length_ = 0;     // its length, 0 while there is none
};

using ExtremeCallWindow = ::pineforge::detail::ExtremeCallWindow;
using SeriesCallWindow = ::pineforge::detail::SeriesCallWindow;

template <bool Maximum, bool Offset>
using PineFixedExtremeCore = ::pineforge::detail::FixedExtremeCore<Maximum, Offset>;

using PineFixedHighestCore = PineFixedExtremeCore<true, false>;
using PineFixedLowestCore = PineFixedExtremeCore<false, false>;
using PineFixedHighestBarsCore = PineFixedExtremeCore<true, true>;
using PineFixedLowestBarsCore = PineFixedExtremeCore<false, true>;

// Each site stores the source value of each call unless it is na.
// Every call reads the newest `length` stored values (all of them if fewer),
// even when the source is na or the length exceeds every earlier request.
// The newest tied value wins; its offset counts chart bars back to that call.
// Both value and offset are na until the site has one value and chart warmup
// is over.
class SeriesWindowExtreme {
public:
    SeriesWindowExtreme() : SeriesWindowExtreme(WindowCacheScope::current()) {}
    explicit SeriesWindowExtreme(WindowCacheCapacity cache);
    struct Result {
        double value;     // na: warm-up, or no member
        double offset;    // -bars back of the extremum; na during warm-up
    };
    Result update(double src, long long length, bool advance, bool want_max,
                  const char* function);
    Result update_series(double src, double length, bool advance, bool want_max,
                         const char* function);
    // The extreme of the last left + right + 1 numbers where it stands exactly
    // `right` bars back, na elsewhere.
    double pivot(double src, double left, double right, bool advance, bool want_max,
                 const char* function);
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }

private:
    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SeriesCallWindow history_;
};

class SeriesHighest {
    SeriesWindowExtreme core_;

public:
    SeriesHighest() = default;
    explicit SeriesHighest(WindowCacheCapacity cache) : core_(cache) {}
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }
    double compute(double src, double length);
    double recompute(double src, double length);
};

class SeriesLowest {
    SeriesWindowExtreme core_;

public:
    SeriesLowest() = default;
    explicit SeriesLowest(WindowCacheCapacity cache) : core_(cache) {}
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }
    double compute(double src, double length);
    double recompute(double src, double length);
};

class SeriesHighestBars {
    SeriesWindowExtreme core_;

public:
    SeriesHighestBars() = default;
    explicit SeriesHighestBars(WindowCacheCapacity cache) : core_(cache) {}
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }
    double compute(double src, double length);
    double recompute(double src, double length);
};

class SeriesLowestBars {
    SeriesWindowExtreme core_;

public:
    SeriesLowestBars() = default;
    explicit SeriesLowestBars(WindowCacheCapacity cache) : core_(cache) {}
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }
    double compute(double src, double length);
    double recompute(double src, double length);
};

// ta.pivothigh(source, leftbars, rightbars) and ta.pivotlow with strengths that
// change by call. Both are the present call's, cut toward zero. A call with a
// strength that is na or below zero gives its source and answers na. A lookback
// cap bounds leftbars + rightbars, the bars the call reads back. With strengths
// that never change the answers are ta::PivotHigh's and ta::PivotLow's.
class SeriesPivotHigh {
    SeriesWindowExtreme core_;

public:
    SeriesPivotHigh() = default;
    explicit SeriesPivotHigh(WindowCacheCapacity cache) : core_(cache) {}
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }
    double compute(double src, double left, double right);
    double recompute(double src, double left, double right);
};

class SeriesPivotLow {
    SeriesWindowExtreme core_;

public:
    SeriesPivotLow() = default;
    explicit SeriesPivotLow(WindowCacheCapacity cache) : core_(cache) {}
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }
    double compute(double src, double left, double right);
    double recompute(double src, double left, double right);
};

// ta.percentile_nearest_rank(source, length, percentage) with a series
// length. Every compute() appends one source value to this call site's own
// ring, even when the site executes more than once in a bar. The answer is
// the nearest-rank percentile over the last `length` appended values and is
// na until that many values exist. While the length stays constant, the
// position of na values follows ta::PercentileNearestRank; after a length
// change, the requested window is rebuilt by replaying its retained values in
// time order. recompute() replaces the value appended by the previous call of
// this site. Re-execution of a bar containing a call site that runs more than
// once in a bar is not modelled, as with ta::PercentileNearestRank. The ring
// retains the full history when unlimited and at most cap + 1 values otherwise.
class SeriesPercentileNearestRank {
public:
    double compute(double src, double length, double percentage);
    double recompute(double src, double length, double percentage);
    void observe_owned_storage(OwnedStorage& out) const noexcept;

private:
    double evaluate(double src, std::uint64_t length, double percentage, bool replace);

    WindowCacheCapacity cache_ = WindowCacheScope::current();
    ::pineforge::detail::TaSamples history_{cache_};
    std::optional<ta::PercentileWindow> window_;
    std::size_t window_length_ = 0;
    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
};

// The same call with its length last, where every other class for a length that
// changes by call takes it.
class SeriesPercentileNearest {
public:
    double compute(double source, double percentage, double length) {
        return window_.compute(source, length, percentage);
    }
    double recompute(double source, double percentage, double length) {
        return window_.recompute(source, length, percentage);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        window_.observe_owned_storage(out);
    }

private:
    SeriesPercentileNearestRank window_;
};

// ta.supertrend(factor, atrPeriod) as TradingView computes it: the Pine
// reference implementation (hl2 +/- factor * ta.atr(atrPeriod), the bands
// ratcheted against nz(band[1]) and close[1], direction 1 while atr[1] is na)
// with the factor and atrPeriod of the call site's FIRST execution for the
// whole run. TradingView accepts a series factor but never reads it again:
// with factors 1, 1.75, 2, 4, 4.5 and 5.5 after a first bar at 3 the line and
// direction equal ta.supertrend(3, 10) on 330/330 bars of BINANCE:BTCUSDT 15
// and NYSE:US_EQ_B 15 (tv/val st-factor); a factor of 2 on bar 0 only reads as 2 on
// 112/112 bars; an na first factor reads as na: the lower band sticks at 0 and
// the answer alternates 0 / na with direction -1 / 1 once atr[1] is valid,
// 120/120 (st-latch A and B). The warm-up is the reference's too: bar 0
// answers the line 0, bars 1 .. atrPeriod - 1 na, direction 1 throughout.
// The values are those of the ta::Supertrend built from the two arguments.
class PineSupertrend {
public:
    ta::SupertrendResult compute(double factor, double atr_period, double high, double low,
                                 double close);
    ta::SupertrendResult recompute(double factor, double atr_period, double high, double low,
                                   double close);
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }

private:
    ta::Supertrend& bound(double factor, double atr_period);
    std::optional<ta::Supertrend> object_;
};

// Series-length SMA for one written site with one ordinary update per call.
// Validate current_length before updating: na/nonfinite, a nonpositive
// truncated length or a configured lookback cap exceeded stops the run.
// A valid call records only non-na sources, retaining them all by default
// or the last cap + 1 samples when capped. Warm-up returns na.
// Finite fractions truncate toward zero; changing length preserves the ring.
// The running order was recorded on TradingView in November 2026. Before
// inserting a source, remove or bring back older observations, oldest first,
// to keep length - 1 previous sources (or all that exist). With na, adjust
// to length instead and insert nothing. Each step adds its two-sum error to
// a separate double C. Emit (S + C) / length without folding C back into S.
// If a running addition overflows, this call returns na from that bar on.
// Recompute starts from the same pre-bar sum, correction, active count and
// history even when the length changes. Copies retain that checkpoint;
// storage detaches on mutation. Cache capacity controls residency only.
class SeriesSma {
public:
    SeriesSma() : SeriesSma(WindowCacheScope::current()) {}
    explicit SeriesSma(WindowCacheCapacity cache) : history_(cache) {}
    // Copy even from an rvalue: the source's counts still name its history.
    SeriesSma(const SeriesSma&) = default;
    SeriesSma& operator=(const SeriesSma&) = default;
    double compute(double source, double current_length);
    double recompute(double source, double current_length);
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }

private:
    friend class SeriesMathSum;
    enum class Output { Mean, Sum, ReplaySum };
    std::uint64_t checked_length(double current_length) const;
    void ensure_capacity(std::size_t count);
    double update(double source, std::uint64_t length, bool replace, Output output = Output::Mean);

    struct Window {
        double sum = 0.0;
        double correction = 0.0;
        std::size_t count = 0;
    };

    ::pineforge::detail::WindowValues<double> history_;
    std::size_t head_ = 0; // next write; one past storage if it has to grow
    std::size_t count_ = 0;
    Window active_;
    Window pre_update_active_;
    std::size_t pre_update_head_ = 0;
    std::size_t pre_update_count_ = 0;
    double pre_update_evicted_ = na<double>();
    bool current_pushed_ = false;
    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
};

// ta.mom(source, length) and ta.roc(source, length) on a source that has
// missing (na) bars.
//
// TradingView's reference defines ta.mom as `source - source[length]` and
// ta.roc as `100 * ta.change(source, length) / source[length]`. A history
// subscript counts bars, so a bar whose source is na still holds a position:
// the call reads the bar `length` positions back whatever lies between, and
// answers na when that bar or the current one is na. A bar that skipped the
// call shows the source of the last call before it. Measured on TradingView
// with owned scripts, 2026-12-22. ta::Change keeps the same history, one slot
// per bar, na included. ta::Mom and ta::ROC keep a window of non-missing
// samples instead, so after an na bar they read the length-th previous PRESENT
// sample, which is older than `source[length]`, until the na bar is more
// than `length` bars back. That window is those two classes' own contract
// and stays as it is; PineMom and PineRoc are the Pine call's objects.
//
// PositionalLag is the history the two share: one slot per bar, na included,
// the last `length + 1` of them. Another call on the same bar rewrites the
// newest slot, so a recalculation adds no position; a recompute() before the
// first compute() is that first compute().
//
// For a source with no na after its first value (leading na bars included)
// PineMom and PineRoc answer what ta::Mom and ta::ROC answer, bit for bit,
// for every length: na until `length` earlier values exist, then the same
// subtraction and the same `(source - previous) / previous * 100` with na
// for a previous value of zero. A length of 0 reads the current value
// (ta.mom 0, ta.roc 0 or na for a zero source) and a negative length answers
// na on every call, as the two classes do. The length is taken as the int
// the classes take; no length stops the run here.
class PositionalLag {
    ::pineforge::detail::HeldSamples lag_slots_;
    int length_;

public:
    explicit PositionalLag(int length) : length_(length) {}

    // One call of the site; `advance` is true for compute(). Returns false
    // while fewer than `length` earlier positions exist, and for a negative
    // length; otherwise `previous` is the value `length` positions back,
    // na if that position holds na.
    bool step(double src, bool advance, double& previous) {
        if (length_ < 0) return false;
        const std::size_t keep = static_cast<std::size_t>(length_) + 1;
        lag_slots_.give(src, keep, advance);
        if (lag_slots_.size() < keep) return false;
        previous = lag_slots_.front();
        return true;
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, lag_slots_);
    }
};

// ta.mom(source, length): `source - source[length]`, positions counted as
// PositionalLag counts them. A drop-in for ta::Mom in generated code: the
// same constructor argument, compute, recompute and observe_owned_storage.
class PineMom {
    PositionalLag lag_;

    double answer(double src, bool advance) {
        double previous = na<double>();
        if (!lag_.step(src, advance, previous) || is_na(src) || is_na(previous)) {
            return na<double>();
        }
        return src - previous;
    }

public:
    explicit PineMom(int length) : lag_(length) {}
    double compute(double src) { return answer(src, true); }
    double recompute(double src) { return answer(src, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        lag_.observe_owned_storage(out);
    }
};

// ta.roc(source, length): `100 * (source - source[length]) / source[length]`
// in ta::ROC's operation order, na for a zero `source[length]`, positions
// counted as PositionalLag counts them. A drop-in for ta::ROC in generated
// code, as PineMom is for ta::Mom.
class PineRoc {
    PositionalLag lag_;

    double answer(double src, bool advance) {
        double previous = na<double>();
        if (!lag_.step(src, advance, previous) || is_na(src) || is_na(previous) ||
            previous == 0.0) {
            return na<double>();
        }
        return (src - previous) / previous * 100.0;
    }

public:
    explicit PineRoc(int length) : lag_(length) {}
    double compute(double src) { return answer(src, true); }
    double recompute(double src) { return answer(src, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        lag_.observe_owned_storage(out);
    }
};

// The check ta.supertrend's two arguments get on the first execution of a
// call site, whatever their qualifier: PineSupertrend::compute makes it for a
// factor that is not a constant, PineFixedSupertrend below for a constant or
// input one. atrPeriod first, through simple_ta_length ("supertrend",
// "atrPeriod": na, zero or a negative period stops the run), then the factor:
// zero or a negative factor stops the run with "Invalid value of the 'factor'
// argument (<value>) in the 'supertrend' function. It must be > 0."; an na
// factor is accepted. Returns the checked atrPeriod.
int supertrend_first_execution_period(double factor, double atr_period);

// ta.supertrend(factor, atrPeriod) with a constant or input factor and
// atrPeriod: the checked form of ta::Supertrend, as PineEma is of ta::EMA.
// The constructor stores the two arguments and never throws, so an invalid
// one cannot stop a run before its first bar. The first compute() or
// recompute() makes the check above, the one a factor that is not a constant
// gets, and then builds ta::Supertrend from the checked arguments. A failed
// check builds nothing, so the next call checks again. After a passed check
// every call delegates to that class, so the line and direction for a valid
// pair are the class's own. The factor is taken as an int, int64 or double
// (ta_number keeps an integer na as na) and atrPeriod as a length
// (ta_length_number). Covered: the two-argument constructor, compute,
// recompute and observe_owned_storage.
class PineFixedSupertrend {
    double factor_;
    double atr_period_;
    std::optional<ta::Supertrend> object_;

    ta::Supertrend& bound() {
        if (!object_)
            object_.emplace(factor_, supertrend_first_execution_period(factor_, atr_period_));
        return *object_;
    }

public:
    template <class Factor, class Period>
    PineFixedSupertrend(Factor factor, Period atr_period)
        : factor_(ta_number(factor)), atr_period_(ta_length_number(atr_period)) {}
    ta::SupertrendResult compute(double high, double low, double close) {
        return bound().compute(high, low, close);
    }
    ta::SupertrendResult recompute(double high, double low, double close) {
        return bound().recompute(high, low, close);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

// ta.vwma(source, length) as the Pine reference manual defines it:
//     ta.sma(source * volume, length) / ta.sma(volume, length)
// with two ta::SMA windows that take their inputs separately. ta::VWMA keeps
// complete pairs instead: a bar whose source or volume is na enters neither
// of its windows and answers na. Here a bar whose source is na and whose
// volume is not still enters the volume window, and the product window holds
// its last mean, as ta::SMA does for an na input. So the answer on such a bar
// is the held product mean over the new volume mean, and the two windows
// cover different bars until `length` further complete pairs have arrived.
// An na volume is missing in both windows. On bars without na the values are
// those of the two ta::SMA calls, not ta::VWMA's running sums, and can differ
// from ta::VWMA in the last place. A zero volume mean answers na, as a zero
// total weight does in ta::VWMA. The definition is the manual's; no
// TradingView recording of a bar with an na source backs it yet.
// Members: the length constructor, compute, recompute (each window replays
// its own bar) and observe_owned_storage, the ones ta::VWMA has.
class PineVwma {
    ta::SMA product_;
    ta::SMA volume_;

    static double quotient(double product_mean, double volume_mean) {
        if (volume_mean == 0.0) return na<double>();
        return product_mean / volume_mean;
    }

public:
    explicit PineVwma(int length) : product_(length), volume_(length) {}
    double compute(double source, double volume) {
        const double product_mean = product_.compute(source * volume);
        return quotient(product_mean, volume_.compute(volume));
    }
    double recompute(double source, double volume) {
        const double product_mean = product_.recompute(source * volume);
        return quotient(product_mean, volume_.recompute(volume));
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, product_, volume_);
    }
};

// ta.dmi(diLength, adxSmoothing) by the Pine reference definition:
//
//   plus  = fixnan(100 * ta.rma(plusDM, diLength) / ta.rma(ta.tr, diLength))
//   minus = fixnan(100 * ta.rma(minusDM, diLength) / ta.rma(ta.tr, diLength))
//   sum   = plus + minus
//   adx   = 100 * ta.rma(math.abs(plus - minus) / (sum == 0 ? 1 : sum), adxSmoothing)
//
// The directional movements, the true range and the four averages are
// ta::DMI's, and so is every value on a bar the two rules below do not
// decide, bit for bit:
//
// * fixnan: a quotient that is na keeps the last value it had. The quotient
//   is na while the averages are, and on a zero averaged true range (0 / 0:
//   the averaged range is zero only while every directional movement is
//   zero too). On such a bar both indices read their last values and ADX
//   takes one more step from them, where ta::DMI answers three na and leaves
//   ADX where it was. Nothing is held before the first valid quotient, so
//   flat bars at the start of the series stay na and give ADX no input. With
//   diLength 1 the averaged range is the bar's own, so every bar whose high
//   and low equal the previous close is such a bar; with a longer diLength
//   the averaged range stays positive, short of underflow, once one bar has
//   had a range.
// The directional movements compare with the tolerant relational of
// <pineforge/ta_compare_band.hpp>, exactly as ta::DMI does, and the index sum
// is tested against zero exactly, as ta::DMI tests it.
//
// A TradingView capture of a synthetic script found the built-in's indices
// finite on bars whose own true range is zero. The scaling keeps ta::DMI's order
// (100 * |plus - minus| / divisor, then the average), which is what keeps
// the other bars' bits. An na high, low or close answers three na and
// changes nothing, as in ta::DMI. The lengths are the two ints ta::DMI
// takes and are not checked here, as they are not checked there.
// recompute() replaces the bar computed last: the held indices, the
// previous bar and the four averages return to what that bar found.
class PineDmiReference {
public:
    PineDmiReference(int di_length, int adx_smoothing);
    ta::DMIResult compute(double high, double low, double close);
    ta::DMIResult recompute(double high, double low, double close);
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, rma_plus_, rma_minus_, rma_tr_, rma_adx_);
    }

private:
    struct State {
        double prev_high = na<double>();
        double prev_low = na<double>();
        double held_plus = na<double>();    // fixnan: the last non-na +DI
        double held_minus = na<double>();   // fixnan: the last non-na -DI
    };
    ta::DMIResult sample(double high, double low, double close, bool advance);

    ta::RMA rma_plus_, rma_minus_, rma_tr_, rma_adx_;
    ::pineforge::detail::PreviousClose close_;
    State state_;
    State saved_state_;
};

// The relational comparisons inside PineSar. TradingView's built-in ta.sar
// compares its internal values the way a Pine relational does: two finite
// values at most 1e-10 apart are equal, whatever their size (the absolute band
// of <pineforge/ta_compare_band.hpp>; an na operand makes every relational
// false). On a synthetic script its output followed a banded copy of the
// reference definition on every bar where a banded and a raw copy disagreed.
// PineSar compares with float_band_gt / float_band_lt, so a projected SAR
// 6e-11 beyond the bar's low is a touch and keeps the side it was on. ta::SAR
// keeps the exact C++ comparisons: nothing here changes the kernel, and a call
// site chooses this class to get TradingView's comparisons. (ta.supertrend's
// built-in compares raw, as ta::Supertrend does, so it has no banded twin.)
//
// ta.sar(start, inc, max) with those comparisons, else ta::SAR's recipe and
// arithmetic, statement for statement. The line starts on the second bar of
// the chart or of the request: a call that this bar skips is na for the whole
// run. Without a bar context it starts on the second bar with values. It starts
// long when close is greater than close[1], at the previous low and with the
// bar's high as its extreme (short: at the high, with the low). Every bar
// projects it toward the extreme by the acceleration, reverses it when it
// passes the bar's low (long) or high (short), steps the acceleration when the
// bar sets a new extreme (never on a first trend bar), and holds it behind the
// lows (highs) of the two bars before. A bar that skips the call shows those of
// the last call before it. min and max are exact. With no compared pair inside
// the band, a call on every bar gives the bits of ta::SAR.
class PineSar {
public:
    PineSar(double start, double increment, double maximum)
        : start_(start), increment_(increment), maximum_(maximum) {}
    double compute(double high, double low, double close);
    double recompute(double high, double low, double close);
    // All retained fields are inline scalars.
    void observe_owned_storage(OwnedStorage&) const noexcept {}

private:
    struct State {
        double af = 0.0;
        double ep = 0.0;
        double sar = 0.0;
        bool is_long = true;
        bool initialized = false;
        double prev_high = na<double>();
        double prev_low = na<double>();
        double prev_close = na<double>();
        double prev_prev_high = na<double>();
        double prev_prev_low = na<double>();
    };
    double sample(double high, double low, double close, bool advance);

    double start_;
    double increment_;
    double maximum_;
    ::pineforge::detail::CallBar bar_;
    State state_;
    State saved_state_;  // the state before the current bar
};

// ta.mfi(series, length) with TradingView's first value. TradingView's
// built-in equals its published Pine definition
//   upper = math.sum(volume * (ta.change(src) <= 0 ? 0 : src), length)
//   lower = math.sum(volume * (ta.change(src) >= 0 ? 0 : src), length)
//   mfi   = 100 - 100 / (1 + upper / lower)
// on every bar from its first value (observed on a synthetic script, length
// 5). On the first bar of a series the change is na, so neither comparison
// holds and BOTH sums take that bar's source * volume; the first value is on
// bar length - 1 when every source is present. Only this first window can
// finish before ta::MFI is ready. A gap delays it, so ta::MFI then answers
// from the first full window onward. A missing source adds no flow, and the
// next price counts on both sides just like the first.
class PineMfi {
    struct Warmup {
        long long calls = 0;             // the length marks the end of warmup
        double prev_src = na<double>();  // the source of the call before
        double upper = 0.0;              // the first flow, then the rising flows
        double lower = 0.0;              // the first flow, then the falling flows
    };

    ta::MFI mfi_;
    long long length_;
    Warmup warmup_;
    Warmup saved_warmup_;                // the state before the last call

    double step(double kernel, double src, double vol) {
        if (warmup_.calls >= length_) return kernel;
        if (is_na(src)) {
            // The first window can no longer finish on bar length - 1.
            warmup_.calls = length_;
            return kernel;
        }
        ++warmup_.calls;
        const double flow = src * vol;
        if (warmup_.calls == 1) {
            warmup_.upper = flow;
            warmup_.lower = flow;
        } else if (float_band_gt(src, warmup_.prev_src)) {
            warmup_.upper += flow;
        } else if (float_band_lt(src, warmup_.prev_src)) {
            warmup_.lower += flow;
        }
        warmup_.prev_src = src;
        if (warmup_.calls < length_) return kernel;
        // A missing volume can make a sum NaN; a large flow can be infinite.
        // TradingView gives 100 for an infinite upper sum when the lower sum
        // is zero, and na when the lower sum is not zero.
        if (std::isnan(warmup_.upper) || std::isnan(warmup_.lower)) return na<double>();
        if (warmup_.lower == 0) return 100.0;
        if (is_na(warmup_.upper) || is_na(warmup_.lower)) return na<double>();
        return 100.0 - 100.0 / (1.0 + warmup_.upper / warmup_.lower);
    }

public:
    explicit PineMfi(int length) : mfi_(length), length_(length) {}
    double compute(double src, double vol) {
        saved_warmup_ = warmup_;
        return step(mfi_.compute(src, vol), src, vol);
    }
    double recompute(double src, double vol) {
        warmup_ = saved_warmup_;
        return step(mfi_.recompute(src, vol), src, vol);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        mfi_.observe_owned_storage(out);
    }
};

// ta.rci(source, length) with TradingView's first value. TradingView's value
// is the rank correlation ta::RCI computes, but it is na on bar length - 1,
// where the chart first has `length` bars, and starts on bar `length`
// (observed on a synthetic script, length 5). The adapter answers na until the
// chart has length + 1 bars and ta::RCI's own answer from then on. A call with
// an na source repeats the answer of the call before, where ta::RCI answers na
// (measured on TradingView with owned scripts, 2026-12-22).
// recompute() replaces the last call. The members are the ones generated code
// uses on ta::RCI: the length constructor, compute, recompute and
// observe_owned_storage.
class PineRci {
    ta::RCI rci_;
    long long length_;
    ::pineforge::detail::CallBar bar_;
    double answer_ = na<double>();  // of the latest call
    double before_ = na<double>();  // of the latest call on an earlier bar

    double answer(double kernel, double src, bool advance) {
        if (bar_.step(advance)) before_ = answer_;
        if (is_na(src)) answer_ = before_;
        else answer_ = bar_.bars() > length_ ? kernel : na<double>();
        return answer_;
    }

public:
    explicit PineRci(int length) : rci_(length), length_(length) {}
    double compute(double src) { return answer(rci_.compute(src), src, true); }
    double recompute(double src) { return answer(rci_.recompute(src), src, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        rci_.observe_owned_storage(out);
    }
};

// ta.rsi(source, length) with TradingView's answer after a quiet stretch.
// While the source stands still, the average of its rises and the average of
// its falls shrink bar by bar. TradingView's ta.rsi answers 100 once the
// average of the falls is at most 1e-10, and otherwise 0 once the average of
// the rises is (recorded on TradingView, 2026-12-13). ta::RSI has no such
// limit; it asks whether the average of the falls is exactly 0. Both averages
// are worked as ta::RSI works them, so every other value is that class's own,
// bit for bit. recompute() replaces the last call. The members are those of
// ta::RSI: the length constructor, compute, recompute and
// observe_owned_storage.
class PineRsi {
    ta::RMA rise_;
    ta::RMA fall_;
    double prev_src_ = na<double>();        // the previous bar, including a gap
    double saved_prev_src_ = na<double>();  // that source before the last call

public:
    explicit PineRsi(int length) : rise_(length), fall_(length) {}
    double compute(double src) {
        saved_prev_src_ = prev_src_;
        rise_.save();
        fall_.save();
        prev_src_ = src;
        if (is_na(src) || is_na(saved_prev_src_)) return na<double>();
        const double change = src - saved_prev_src_;
        const double rise = rise_.compute(change > 0.0 ? change : 0.0);
        const double fall = fall_.compute(change < 0.0 ? -change : 0.0);
        if (is_na(rise) || is_na(fall)) return na<double>();
        // The falls first: with both averages in the band the answer is 100.
        if (float_band_eq(fall, 0.0)) return 100.0;
        if (float_band_eq(rise, 0.0)) return 0.0;
        return 100.0 - 100.0 / (1.0 + rise / fall);
    }
    double recompute(double src) {
        prev_src_ = saved_prev_src_;
        rise_.restore();
        fall_.restore();
        return compute(src);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, rise_, fall_);
    }
};

// How TradingView words the error of an invalid constant or input length for
// one Pine call:
//
//   Invalid value of the '<argument>' argument (<value>) in the
//   <caller>'<function>' function. It must be <relation> 0.
//
// For most calls the argument is the signature's name, the function is the
// call's own and the relation is ">": "in the 'sma' function. It must be
// > 0.". Observed on TradingView, each call with a length of 0 as a constant
// and as an input (both give the same text):
//
//   ta.rma, ta.sma, ta.hma, ta.mfi, ta.highest, ta.lowest, ta.highestbars,
//   ta.lowestbars            'length' in the call's own function
//   ta.rsi                   'y' in 'rsi'
//   ta.atr                   'length' in 'atr'->'rma': the error is raised in
//                            the ta.rma that ta.atr calls
//   ta.vwma                  'length' in 'vwma'->'sma', likewise
//   ta.stdev                 'length' in 'stdev'->'variance', likewise
//   ta.alma, ta.variance, ta.percentile_nearest_rank,
//   ta.percentile_linear_interpolation, math.sum
//                            'length' in the call's own function
//   ta.dmi, diLength         'DI Length' in 'dmi'
//   ta.dmi, adxSmoothing     'ADX Smoothing' in 'dmi', with the relation
//                            "greater than": "It must be greater than 0."
//
// With a negative length, ta.linreg and ta.percentrank name 'length' in
// the call's own function.
//
// TradingView's reply carries the function part as a field of its own, with
// its quotes for most calls ('sma', 'atr'->'rma') and bare for ta.rsi and
// ta.mfi, inside a template that quotes the field again. This header writes
// one pair of quotes around each name, as its texts always did. An na length
// keeps the same names in "Invalid value of the '<argument>' argument in the
// <caller>'<function>' function. It must not be na"; that text was not
// observed for the calls above.
//
// pine_length_wording(function, argument) answers the wording for a Pine
// function and argument as generated code spells them ("atr", "length"); a
// pair that is not listed above answers the two names as given, with no
// caller and the relation ">". Only fixed_ta_length, the check of the checked
// fixed-length adapters below, words its error through it.
//
// simple_ta_length does not. Its text carries the function and argument names
// it is given and "> 0", byte for byte the text it gave before these adapters
// existed, for every one of its callers: a simple length in generated code,
// the checked EMA-family and supertrend adapters above, and the series-length
// classes that check their length with it. For example, a series length of
// ta.vwma reads 'length' in 'vwma'. The observation above covers a
// constant and an input length only: TradingView's text for a simple or a
// series length of those calls was not recorded with it, and the two paths
// keep the text they had. On every path the coded failure names the function
// and the argument as the compiled strategy spells them (function "atr",
// argument "length").
struct PineLengthWording {
    const char* caller;    // "'atr'->" where TradingView names a calling function, else ""
    const char* function;  // the function TradingView names, without quotes
    const char* argument;  // the argument TradingView names
    const char* relation;  // ">" or "greater than"
};
PineLengthWording pine_length_wording(const char* function, const char* argument) noexcept;

// The integer a constant or input length argument carries, checked as
// simple_ta_length checks a simple one: na, zero or a negative value stops
// the run with the same coded failure (pine_invalid_argument, the function
// and argument as given, the rule must_not_be_na or must_be_positive), and a
// float value truncates toward zero. Only the text differs: it words the call
// as TradingView does (pine_length_wording), so for most calls it is
// simple_ta_length's text and for ta.rsi, ta.atr, ta.vwma, ta.stdev and
// ta.dmi it is not. The checked fixed-length adapters below are its callers.
int fixed_ta_length(double value, const char* function, const char* argument);

// Both percentiles accept 0 through 100. A missing percentage gives na.
// Another one stops the run with TradingView's words, before the length is
// looked at: a call with two wrong arguments names its percentage.
double percentile_percentage(double percentage, const char* function);

// Checked fixed-length adapters: a call whose length is a constant or an
// input, with the length check of fixed_ta_length: simple_ta_length's rules
// and coded failure, in TradingView's wording of the call.
//
// A constant or input length reaches the object a call is built with through
// that object's constructor, and neither the fixed-length classes of
// <pineforge/ta.hpp> nor the Pine types above (PineVwma, PineMfi, PineRsi,
// PineDmiReference) hold a Pine argument rule there. With a length of 0 or
// less ta::RMA, PineRsi, ta::ATR and ta::HMA answer na on every bar;
// ta::Highest, ta::Lowest, ta::HighestBars and ta::LowestBars too (their
// empty-window rule); PineMfi answers 100, as the ta::MFI inside it does;
// PineDmiReference answers both directional indices beside an na ADX when
// only adxSmoothing is invalid, as ta::DMI does; ta::SMA, and so the two
// windows of PineVwma, are outside the positive length their windows assume.
// Those are the types' own contracts and stay as they are. A Pine call stops
// instead, on the bar where it first executes. The adapters apply the same
// rules and coded failure as simple_ta_length, with the fixed call's wording
// (PineLengthWording). For 0 and a negative value the error is also the
// one the series-length classes of this header raise for ta.highest,
// ta.lowest, ta.highestbars, ta.lowestbars and ta.sma. Those classes also
// enforce the lookback cap, which a fixed length is not held to here, and the
// four window extremes report an na length as 0.
//
// The wrapped type is the one a call with a valid constant or input length
// is built with, so the values of a valid length are that type's own: the
// fixed-length class of <pineforge/ta.hpp> for ta.rma, ta.sma, ta.atr,
// ta.hma, ta.highest, ta.lowest, ta.highestbars and ta.lowestbars, and the
// Pine type for ta.vwma (PineVwma), ta.mfi (PineMfi), ta.rsi (PineRsi) and
// ta.dmi (PineDmiReference).
//
// PineLengthCall<Object>::function is the Pine function name (without its namespace)
// the check is made under for the type Object; the argument is named
// "length" in every one of these signatures. The text names both as
// TradingView does (PineLengthWording above).
template <class Object>
struct PineLengthCall;
template <>
struct PineLengthCall<ta::RMA> {
    static constexpr const char* function = "rma";
};
template <>
struct PineLengthCall<ta::SMA> {
    static constexpr const char* function = "sma";
};
template <>
struct PineLengthCall<PineRsi> {
    static constexpr const char* function = "rsi";
};
template <>
struct PineLengthCall<ta::ATR> {
    static constexpr const char* function = "atr";
};
template <>
struct PineLengthCall<ta::HMA> {
    static constexpr const char* function = "hma";
};
template <>
struct PineLengthCall<PineVwma> {
    static constexpr const char* function = "vwma";
};
template <>
struct PineLengthCall<PineMfi> {
    static constexpr const char* function = "mfi";
};
template <>
struct PineLengthCall<ta::Highest> {
    static constexpr const char* function = "highest";
};
template <>
struct PineLengthCall<ta::Lowest> {
    static constexpr const char* function = "lowest";
};
template <>
struct PineLengthCall<ta::HighestBars> {
    static constexpr const char* function = "highestbars";
};
template <>
struct PineLengthCall<ta::LowestBars> {
    static constexpr const char* function = "lowestbars";
};
template <>
struct PineLengthCall<ta::Range> {
    static constexpr const char* function = "range";
};
template <>
struct PineLengthCall<ta::Stoch> {
    static constexpr const char* function = "stoch";
};
template <>
struct PineLengthCall<ta::WPR> {
    static constexpr const char* function = "wpr";
};
template <>
struct PineLengthCall<PineFixedHighestCore> {
    static constexpr const char* function = "highest";
};
template <>
struct PineLengthCall<PineFixedLowestCore> {
    static constexpr const char* function = "lowest";
};
template <>
struct PineLengthCall<PineFixedHighestBarsCore> {
    static constexpr const char* function = "highestbars";
};
template <>
struct PineLengthCall<PineFixedLowestBarsCore> {
    static constexpr const char* function = "lowestbars";
};
template <>
struct PineLengthCall<ta::ALMA> {
    static constexpr const char* function = "alma";
};
template <>
struct PineLengthCall<ta::Linreg> {
    static constexpr const char* function = "linreg";
};
template <>
struct PineLengthCall<ta::StdDev> {
    static constexpr const char* function = "stdev";
};
template <>
struct PineLengthCall<ta::Variance> {
    static constexpr const char* function = "variance";
};
template <>
struct PineLengthCall<ta::PercentRank> {
    static constexpr const char* function = "percentrank";
};
template <>
struct PineLengthCall<ta::PercentileNearestRank> {
    static constexpr const char* function = "percentile_nearest_rank";
};
template <>
struct PineLengthCall<ta::PercentileLinearInterpolation> {
    static constexpr const char* function = "percentile_linear_interpolation";
};
template <>
struct PineLengthCall<math::Sum> {
    static constexpr const char* function = "sum";
};

// The checked form of a type built from one length, as PineEma is of
// ta::EMA. The constructor stores the length and never throws, so an invalid
// length cannot stop a run before its first bar, nor a call site that is
// never reached. The first compute() or recompute() checks the length, then
// builds Object from the checked value. A failed check builds nothing, so the
// next call checks again. After a passed check every call delegates to that
// object with the arguments it was given (the three- and the four-argument
// form of ta::ATR alike), so the values for a valid length are Object's own.
// A length is taken as an int, int64 or double (ta_length_number keeps an
// integer na as na; a double truncates toward zero in the check). Covered:
// the length constructor (explicit), compute, recompute and
// observe_owned_storage, the members generated code calls on these types.
template <class Object>
class PineFixedLength {
    double length_;
    std::optional<Object> object_;

    Object& bound() {
        if (!object_)
            object_.emplace(fixed_ta_length(length_, PineLengthCall<Object>::function, "length"));
        return *object_;
    }

public:
    // Arithmetic lengths only, so the copy constructor is never shadowed.
    template <class Length,
              class = std::enable_if_t<std::is_arithmetic<Length>::value>>
    explicit PineFixedLength(Length length) : length_(ta_length_number(length)) {}
    template <class... Args>
    decltype(auto) compute(Args&&... args) {
        return bound().compute(std::forward<Args>(args)...);
    }
    template <class... Args>
    decltype(auto) recompute(Args&&... args) {
        return bound().recompute(std::forward<Args>(args)...);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

// Like PineFixedLength, but save the other constructor settings until the
// first call has checked the length.
template <class Object, class... Settings>
class PineFixedLengthWith {
    double length_;
    std::tuple<Settings...> settings_;
    std::optional<Object> object_;

    Object& bound() {
        if (!object_) {
            const int length =
                fixed_ta_length(length_, PineLengthCall<Object>::function, "length");
            std::apply(
                [&](const Settings&... settings) { object_.emplace(length, settings...); },
                settings_);
        }
        return *object_;
    }

public:
    template <class Length,
              class = std::enable_if_t<std::is_arithmetic<Length>::value>>
    explicit PineFixedLengthWith(Length length, Settings... settings)
        : length_(ta_length_number(length)), settings_(settings...) {}
    template <class... Args>
    decltype(auto) compute(Args&&... args) {
        return bound().compute(std::forward<Args>(args)...);
    }
    template <class... Args>
    decltype(auto) recompute(Args&&... args) {
        return bound().recompute(std::forward<Args>(args)...);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

// A percentile with a fixed length. Check the percentage before the length
// and before updating the window. When it is missing, keep the source but do
// not return the native nearest rank's first value.
template <class Percentile>
class PineFixedPercentile {
    PineFixedLength<Percentile> object_;

    double update(double source, double percentage, bool replace) {
        percentile_percentage(percentage, PineLengthCall<Percentile>::function);
        const double value = replace ? object_.recompute(source, percentage)
                                     : object_.compute(source, percentage);
        return is_na(percentage) ? na<double>() : value;
    }

public:
    // Arithmetic lengths only, so the copy constructor is never shadowed.
    template <class Length,
              class = std::enable_if_t<std::is_arithmetic<Length>::value>>
    explicit PineFixedPercentile(Length length) : object_(length) {}
    double compute(double source, double percentage) {
        return update(source, percentage, false);
    }
    double recompute(double source, double percentage) {
        return update(source, percentage, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

// ta.dmi(diLength, adxSmoothing) with constant or input lengths: the checked
// form of a type with ta::DMI's constructor and members, as PineTsi is of
// ta::TSI. Both lengths are checked on the first compute() or recompute(),
// diLength first (the signature's order; which of two invalid lengths
// TradingView reports first is not recorded), then Object is built from the
// two checked values and every call delegates to it. The text names the two
// 'DI Length' and 'ADX Smoothing', as TradingView does (PineLengthWording).
template <class Object>
class PineFixedDmiLengths {
    double di_length_;
    double adx_smoothing_;
    std::optional<Object> object_;

    Object& bound() {
        if (!object_) {
            const int di_length = fixed_ta_length(di_length_, "dmi", "diLength");
            const int adx_smoothing = fixed_ta_length(adx_smoothing_, "dmi", "adxSmoothing");
            object_.emplace(di_length, adx_smoothing);
        }
        return *object_;
    }

public:
    template <class DiLength, class AdxSmoothing>
    PineFixedDmiLengths(DiLength di_length, AdxSmoothing adx_smoothing)
        : di_length_(ta_length_number(di_length)),
          adx_smoothing_(ta_length_number(adx_smoothing)) {}
    ta::DMIResult compute(double high, double low, double close) {
        return bound().compute(high, low, close);
    }
    ta::DMIResult recompute(double high, double low, double close) {
        return bound().recompute(high, low, close);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_storage(out, object_);
    }
};

// The types a Pine call with constant or input lengths is built with.
using PineFixedRma = PineFixedLength<ta::RMA>;
class PineFixedSma;  // defined after the aliases below
using PineFixedRsi = PineFixedLength<PineRsi>;
using PineFixedAtr = PineFixedLength<ta::ATR>;
using PineFixedHma = PineFixedLength<ta::HMA>;
using PineFixedVwma = PineFixedLength<PineVwma>;
using PineFixedMfi = PineFixedLength<PineMfi>;
using PineFixedHighest = PineFixedLength<ta::Highest>;
using PineFixedLowest = PineFixedLength<ta::Lowest>;
using PineFixedHighestBars = PineFixedLength<ta::HighestBars>;
using PineFixedLowestBars = PineFixedLength<ta::LowestBars>;
using PineFixedRange = PineFixedLength<ta::Range>;
using PineFixedStoch = PineFixedLength<ta::Stoch>;
using PineFixedWpr = PineFixedLength<ta::WPR>;
using PineFixedLinreg = PineFixedLength<ta::Linreg>;
using PineFixedPercentrank = PineFixedLength<ta::PercentRank>;
using PineFixedPercentileNearest = PineFixedPercentile<ta::PercentileNearestRank>;
using PineFixedPercentileLinear =
    PineFixedPercentile<ta::PercentileLinearInterpolation>;
using PineFixedMathSum = PineFixedLength<math::Sum>;
using PineFixedDmi = PineFixedDmiLengths<PineDmiReference>;

// ta.sma with a constant or input length. SMA itself skips missing sources.
class PineFixedSma : public PineFixedLength<ta::SMA> {
public:
    using PineFixedLength<ta::SMA>::PineFixedLength;
    double compute(double source) {
        return PineFixedLength<ta::SMA>::compute(source);
    }
    double recompute(double source) {
        return PineFixedLength<ta::SMA>::recompute(source);
    }
};

class PineFixedStdev : public PineFixedLengthWith<ta::StdDev, bool> {
public:
    template <class Length,
              class = std::enable_if_t<std::is_arithmetic<Length>::value>>
    explicit PineFixedStdev(Length length, bool biased = true)
        : PineFixedLengthWith<ta::StdDev, bool>(length, biased) {}
};

class PineFixedVariance : public PineFixedLengthWith<ta::Variance, bool> {
public:
    template <class Length,
              class = std::enable_if_t<std::is_arithmetic<Length>::value>>
    explicit PineFixedVariance(Length length, bool biased = true)
        : PineFixedLengthWith<ta::Variance, bool>(length, biased) {}
};

class PineFixedAlma : public PineFixedLengthWith<ta::ALMA, double, double, bool> {
public:
    template <class Length,
              class = std::enable_if_t<std::is_arithmetic<Length>::value>>
    explicit PineFixedAlma(Length length, double offset, double sigma, bool floor = false)
        : PineFixedLengthWith<ta::ALMA, double, double, bool>(length, offset, sigma, floor) {}
};

}  // namespace source
}  // namespace pineforge

// Feature macro: the classes above exist.
#define PINEFORGE_HAS_TA_SERIES_LENGTH 1
// Feature macro: SeriesPivotHigh and SeriesPivotLow exist.
#define PINEFORGE_HAS_PINE_SERIES_PIVOT 1
// Feature macro: PineMom and PineRoc exist.
#define PINEFORGE_HAS_PINE_POSITIONAL_LAG 1
// Feature macro: PineFixedSupertrend exists.
#define PINEFORGE_HAS_PINE_FIXED_SUPERTREND 1
// Feature macro: PineVwma exists.
#define PINEFORGE_HAS_PINE_VWMA 1
// Feature macro: PineDmiReference exists.
#define PINEFORGE_HAS_PINE_DMI_REFERENCE 1
// Feature macro: PineSar exists.
#define PINEFORGE_HAS_PINE_SAR 1
// Feature macros: PineMfi and PineRci exist.
#define PINEFORGE_HAS_PINE_MFI 1
#define PINEFORGE_HAS_PINE_RCI 1
// Feature macro: PineFixedLength, PineFixedDmiLengths and their aliases exist.
#define PINEFORGE_HAS_PINE_FIXED_LENGTH 1
#define PINEFORGE_HAS_PINE_FIXED_RANGE_STOCH_WPR 1
