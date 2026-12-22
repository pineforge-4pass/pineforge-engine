// SPDX-License-Identifier: Apache-2.0
// The caller holds a finer feed in memory until its run is over, so no bar of
// it may go through a file. Reading it from there took most of the time of such
// a run on a disk.

#include <pineforge/bar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t kStart = 1704067200000, kMinute = 60000;
// The chart uses the first rows of a feed. All others lie behind it.
constexpr int kChart = 1000, kWidth = 5, kUsed = kChart * kWidth, kLong = 100 * kUsed;
// Reading the count itself takes some hundred bytes.
constexpr std::uint64_t kNothing = 4096;

struct Host final : source::PineStrategyHost {
    int seen = 0;
    double last = 0;
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        ++seen;
        last = bar.close;
    }
    void on_source_bar(const Bar&) override {}
};

// The bytes that this process has read and written up to now, as the system counts them.
std::uint64_t moved() {
    char text[256] = {};
    const int file = ::open("/proc/self/io", O_RDONLY | O_CLOEXEC);
    const auto size = file < 0 ? -1 : ::read(file, text, sizeof text - 1);
    if (file >= 0) ::close(file);
    unsigned long long read = 0, written = 0;
    if (size <= 0 || std::sscanf(text, "rchar: %llu wchar: %llu", &read, &written) != 2)
        throw std::runtime_error("NOT COMPARED: /proc/self/io cannot be read");
    return read + written;
}

struct Bytes {
    std::uint64_t installed, run;
};
using Install = int (*)(pf_strategy_t, const pf_bar_t*, int, const char*);

Bytes play(Install install, const std::vector<Bar>& chart, const std::vector<Bar>& rows, int count) {
    Host host;
    const auto before = moved();
    const int refused = install(static_cast<BacktestEngine*>(&host),
                                reinterpret_cast<const pf_bar_t*>(rows.data()), count, "1");
    const auto installed = moved();
    host.run(chart.data(), kChart, "5", "5");
    const auto after = moved();
    if (refused || !host.last_error().empty() || host.seen != kUsed
        || host.last != rows[kUsed - 1].close)
        throw std::runtime_error("NOT COMPARED: " + host.last_error());
    return {installed - before, after - installed};
}
} // namespace

int main() try {
    std::vector<Bar> rows, chart;
    rows.reserve(kLong);
    for (int i = 0; i < kLong; ++i) {
        const double price = 100 + i % 7;
        rows.push_back(Bar{price, price + 1, price - 1, price, 1, kStart + i * kMinute});
    }
    for (int i = 0; i < kUsed; i += kWidth)
        chart.push_back(Bar{100, 107, 99, 100, kWidth, rows[i].timestamp});

    struct Road {
        const char* name;
        Install install;
    };
    const Road roads[] = {
        {"copied", strategy_set_aux_security_feed},
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_BORROWED_V1
        {"lent", strategy_set_aux_security_feed_borrowed_v1},
#endif
    };
    int failures = 0;
    for (const auto& road : roads) {
        play(road.install, chart, rows, kUsed);  // what only the first run of a process reads
        const auto few = play(road.install, chart, rows, kUsed);
        const auto many = play(road.install, chart, rows, kLong);
        const bool ok = few.installed < kNothing && many.installed < kNothing
            && many.run < few.run + kNothing;
        failures += !ok;
        std::cout << (ok ? "ok   " : "FAIL ") << road.name << ": bytes through files at the install and in"
                  << " the run: " << few.installed << " and " << few.run << " for " << kUsed
                  << " finer bars, " << many.installed << " and " << many.run << " for " << kLong << '\n';
    }
    return failures != 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
