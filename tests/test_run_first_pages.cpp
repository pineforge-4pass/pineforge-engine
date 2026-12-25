// SPDX-License-Identifier: Apache-2.0
//
// The pages of a run's work files, for a run that returns its report: it begins with a few
// of them and keeps a long record of fills in its file. It takes more when it reads a store
// back on every bar, and it goes on in memory when no file can be made. The report is the
// same in all of them.
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::size_t few = 256 * 1024, many = CacheDefaults::default_spill_bytes;
constexpr std::uint64_t page = detail::ScratchRun::page_bytes;

std::vector<Bar> some_bars(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i)
        bars.push_back({100, 101, 99, 100.0 + i % 2, 1, 1'704'067'200'000 + i * 60'000LL});
    return bars;
}

// Goes in on one bar and out on the next one, thousands of times.
class Turns : public source::PineStrategyHost {
public:
    Turns() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        if (!files) files = detail::ScratchRun::current()->memory();
        const int bar = pine_bar_index();
        if (bar % 2) strategy_close("in");
        else strategy_order("in", true, 1);
    }
    std::shared_ptr<detail::StoreMemory> files;
};

// Keeps more waiting orders than the first pages hold and renews one of them on every bar, so
// every bar looks at all of them.
class Book final : public Turns {
public:
    static constexpr int waiting = 4000, built = 100, last = 299;
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (!files) files = detail::ScratchRun::current()->memory();
        if (bar == last - 20) before = files->read();
        if (bar == last) after = files->read();
        if (bar >= built) strategy_cancel("W" + std::to_string(placed_ - waiting));
        for (int i = bar < built ? waiting / built : 1; i; --i, ++placed_)
            strategy_order("W" + std::to_string(placed_), true, 1, 50 - 0.01 * (placed_ % 1000));
    }
    std::uint64_t before = 0, after = 0;

private:
    int placed_ = 0;
};

struct Result {
    bool good = false;
    int trades = 0;
    double net = 0;
    std::size_t peak = 0;
    std::uint64_t written = 0;
};

Result run(Turns& host, int count) {
    Result result;
    const auto bars = some_bars(count);
    host.run(bars.data(), count);
    ReportC report{};
    host.fill_report(&report);
    if (host.last_run_status() || !host.last_error().empty()) {
        std::fprintf(stderr, "FAIL the run ended with status %d, error '%s'\n", host.last_run_status(),
                     host.last_error().c_str());
    } else {
        result = {true, report.total_trades, report.net_profit, host.files->peak(detail::Store::pages),
                  host.files->written()};
    }
    pineforge::BacktestEngine::free_report(&report);
    return result;
}

bool check(bool good, const char* what, unsigned long long got, const char* wanted) {
    std::printf("%s %s: %llu, %s wanted\n", good ? "PASS" : "FAIL", what, got, wanted);
    return good;
}
} // namespace

int main() try {
    // A run counts its files only while somebody observes them.
    struct Observe {
        bool previous = std::exchange(detail::StoreMemory::observe, true);
        ~Observe() { detail::StoreMemory::observe = previous; }
    } observe;
    bool good = true;

    constexpr int count = 40'000;
    Turns plain;
    const auto usual = run(plain, count);
    good &= usual.good && check(usual.trades == count / 2 || usual.trades == count / 2 - 1, "trades of a long run",
                                static_cast<unsigned long long>(usual.trades), "one for every second bar");
    good &= check(usual.peak <= few, "bytes of its pages", usual.peak, "no more than the first ones");
    good &= check(usual.written > few, "bytes that it wrote to its file", usual.written, "more than its pages hold");

    Book book;
    const auto read_back = run(book, Book::last + 1);
    const auto a_bar = (book.after - book.before) / 20;
    good &= read_back.good && check(read_back.peak > few && read_back.peak <= many, "bytes of pages with 4,000 waiting orders",
                                    read_back.peak, "more than the first ones and no more than the default");
    good &= check(a_bar < 4 * page, "bytes that each of its last bars reads from the file", a_bar, "less than four pages");

    // No folder here takes a file, so the run has to go on in memory. Its report is the same.
    const char* const folder = std::getenv("TMPDIR");
    const std::string held = folder ? folder : "";
    ::setenv("TMPDIR", "/proc/self/fdinfo", 1);
    Turns nowhere;
    const auto kept = run(nowhere, count);
    if (folder) ::setenv("TMPDIR", held.c_str(), 1);
    else ::unsetenv("TMPDIR");
    good &= kept.good && check(kept.trades == usual.trades && kept.net == usual.net, "trades without a folder for work files",
                               static_cast<unsigned long long>(kept.trades), "the same as with one");
    good &= check(kept.peak > few, "bytes of its pages", kept.peak, "more than the first ones");
    return good ? 0 : 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
}
