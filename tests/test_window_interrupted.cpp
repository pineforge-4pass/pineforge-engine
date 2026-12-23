// One target: a window whose values went along with a move, whose copy was
// refused memory half-way or whose work file failed inside a bar goes on with
// right answers, and so do the indicators that keep notes beside such a window.
#include "fail_alloc_seam.hpp"

#include <pineforge/na.hpp>
#include <pineforge/series.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
#include <utility>

using namespace pineforge;

namespace {

void require(bool holds, const char* what, std::size_t at) {
    if (holds) return;
    std::fprintf(stderr, "FAIL: %s (%zu)\n", what, at);
    std::exit(1);
}

// The nth transfer of a work file from now on fails, 0: none does.
std::size_t failing = 0;
bool writes_fail = false, failed = false;

bool fails_now() {
    if (failing == 0 || --failing != 0) return false;
    failed = true;
    errno = EIO;
    return true;
}

}  // namespace

// The engine is linked into this program, so its calls come here.
extern "C" ssize_t pread(int file, void* values, std::size_t bytes, off_t at) {
    const iovec place{values, bytes};
    return fails_now() ? -1 : ::preadv(file, &place, 1, at);
}
// A write that fails has stored its bytes all the same.
extern "C" ssize_t pwrite(int file, const void* values, std::size_t bytes, off_t at) {
    const iovec place{const_cast<void*>(values), bytes};
    const auto written = ::pwritev(file, &place, 1, at);
    return writes_fail && fails_now() ? -1 : written;
}

namespace {

// The ring holds what is pushed after the move and nothing from before it.
template <class T, class Value>
void ring_after_a_move(std::size_t length, Value value) {
    DynamicRingBuffer<T> ring(length);
    for (std::size_t i = 0; i != 3; ++i) ring.push_front(value(i));
    const auto moved = std::move(ring);
    for (std::size_t pushed = 1; pushed != length + 3; ++pushed) {
        ring.push_front(value(10 + pushed));
        for (std::size_t offset = 0; offset != std::min<std::size_t>(length, 5); ++offset)
            require(offset < pushed ? ring[offset] == value(10 + pushed - offset)
                                    : is_na(ring[offset]), "a ring after a move", offset);
    }
    require(moved[0] == value(2), "the ring that took the window", length);
}

// The way back to a saved window needs memory for both pages it writes.
void window_after_a_refused_copy() {
    std::size_t nth = 0;
    for (bool refused = true; refused;) {
        ++nth;
        detail::WindowValues<double> window(2048, 0.0);
        window.write(0, 1.0);
        window.write(1500, 1.0);
        auto saved = window;
        auto third = window;
        saved.write(0, 2.0);
        saved.write(1500, 2.0);
        {
            const fail_alloc::Scope memory(nth);
            try {
                window = saved;
                refused = false;
            } catch (const std::bad_alloc&) {
            }
        }
        // Whatever it holds now, a copy of it holds the same.
        third = window;
        for (const std::size_t place : {std::size_t{0}, std::size_t{1500}})
            require(third.read(place) == window.read(place), "a copy after a refused one", nth);
        window = saved;
        for (const std::size_t place : {std::size_t{0}, std::size_t{1500}})
            require(window.read(place) == 2.0, "the refused copy made again", nth);
    }
    require(nth > 1, "a window's copy that was refused memory", nth);
}

void highest_after_a_move() {
    ta::Highest highest(1);
    highest.compute(1.0);
    const auto moved = std::move(highest);
    require(highest.compute(2.0) == 2.0, "the highest after a move", 1);
}

void valuewhen_after_a_move() {
    ta::ValueWhen when(1);
    when.compute(true, 5.0, 0);
    const auto moved = std::move(when);
    require(when.recompute(true, 7.0, 0) == 7.0, "the last value after a move", 0);
    require(is_na(when.recompute(true, 8.0, 1)), "the last value after a move", 1);
}

void valuewhen_after_a_refused_push() {
    std::size_t nth = 0;
    for (bool refused = true; refused;) {
        ++nth;
        ta::ValueWhen when(1);
        {
            const fail_alloc::Scope memory(nth);
            try {
                when.compute(true, 5.0, 0);
                refused = false;
            } catch (const std::bad_alloc&) {
            }
        }
        require(when.recompute(true, 7.0, 0) == 7.0, "the last value after a refused push", nth);
    }
    require(nth > 1, "a value that was refused memory", nth);
}

void median_after_a_refused_copy() {
    std::size_t nth = 0;
    for (bool refused = true; refused;) {
        ++nth;
        ta::Median median(3);
        for (const double value : {1.0, 2.0, 3.0}) median.compute(value);
        // With another share of the memory a copy brings blocks of its own.
        WindowCacheCapacity share;
        share.pages = 8;
        const WindowCacheScope scope(share);
        ta::Median saved(3);
        for (const double value : {10.0, 20.0, 30.0}) saved.compute(value);
        {
            const fail_alloc::Scope memory(nth);
            try {
                median = saved;
                refused = false;
            } catch (const std::bad_alloc&) {
            }
        }
        // The middle of its own window or of the saved one, never of a mixture.
        const double middle = median.compute(40.0);
        require(middle == 30.0 || (refused && middle == 3.0), "the median after a refused copy", nth);
    }
    require(nth > 1, "a median's copy that was refused memory", nth);
}

// The window lies on the work file, the ordered values in one block. Each
// transfer of one bar fails in turn, and the bar is played again.
void median_after_a_failed_transfer(int length, std::size_t pages, bool zeros) {
    WindowCacheCapacity share;
    share.pages = pages;
    const WindowCacheScope scope(share);
    const auto value = [=](int bar) {
        const double drawn = bar * 7919 % 10007 - 5003;
        return zeros && bar % 3 != 1 ? std::copysign(0.0, drawn) : drawn;
    };
    // The first full bar of a fresh one sorts its window.
    const auto right = [&](int last) {
        ta::Median fresh(length);
        double middle = na<double>();
        for (int bar = last - length + 1; bar <= last; ++bar) middle = fresh.compute(value(bar));
        return middle;
    };
    const auto same = [](double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; };
    const double now = right(length), next = right(length + 1);
    for (const bool again : {false, true}) {
        std::size_t nth = 0;
        do {
            ++nth;
            ta::Median median(length);
            for (int bar = 0; bar != length; ++bar) median.compute(value(bar));
            if (again) median.compute(-9999.0);
            failed = false;
            writes_fail = again;
            failing = nth;
            double middle = na<double>();
            try {
                middle = again ? median.recompute(value(length)) : median.compute(value(length));
            } catch (const std::exception&) {
                middle = median.recompute(value(length));
            }
            failing = 0;
            require(same(middle, now), "the median of a bar whose transfer failed", nth);
            require(same(median.compute(value(length + 1)), next), "the median of the bar after it", nth);
        } while (failed);
        require(nth > 1, "a transfer that failed", nth);
    }
}

}  // namespace

int main() {
    for (const std::size_t length : {1, 3, 1024, 1500}) {
        ring_after_a_move<double>(length, [](std::size_t i) { return static_cast<double>(i); });
        ring_after_a_move<std::string>(length, [](std::size_t i) { return std::to_string(i); });
    }
    window_after_a_refused_copy();
    highest_after_a_move();
    valuewhen_after_a_move();
    valuewhen_after_a_refused_push();
    median_after_a_refused_copy();
    // A window that grows needs more than its pages, the ordered values don't.
    // In the second case the file is read while the block is filled anew.
    median_after_a_failed_transfer(600, 2, false);
    median_after_a_failed_transfer(1100, 4, true);
    std::puts("what a move, a refused copy or a failed transfer left behind goes on");
}
