// SPDX-License-Identifier: Apache-2.0
//
// A run that streams its report keeps the pages of all its work files in one window. A book
// of waiting orders that fits into it is not read from the files again bar by bar, and the
// window takes no more than its size.
#include "acceptance_sink_fixture.hpp"
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr int waiting = 600, built = 60, last = 259;

class Book final : public source::PineStrategyHost {
public:
    Book() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        configure_pine_strategy(config);
    }

    // Once all orders wait, each bar cancels the oldest one and places another. Every one has
    // a name of its own and a limit far below the market.
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (!files) files = detail::ScratchRun::current()->memory();
        if (bar == built) before = files->read();
        if (bar == last) after = files->read();
        if (bar < 2) strategy_order("turn", bar == 0, 1); // the report has a closed trade
        if (bar >= built) strategy_cancel("W" + std::to_string(placed_ - waiting));
        for (int i = bar < built ? waiting / built : 1; i; --i, ++placed_)
            strategy_order("W" + std::to_string(placed_), true, 1, 50 - 0.01 * (placed_ % 1000));
    }

    std::shared_ptr<detail::StoreMemory> files;
    std::uint64_t before = 0, after = 0;

private:
    int placed_ = 0;
};
} // namespace

int main() try {
    // A run counts its files only while somebody observes them.
    struct Observe {
        bool previous = std::exchange(detail::StoreMemory::observe, true);
        ~Observe() { detail::StoreMemory::observe = previous; }
    } observe;
    std::vector<Bar> bars;
    for (int i = 0; i <= last; ++i) bars.push_back({100, 101, 99, 100, 1, 1'704'067'200'000 + i * 60'000LL});
    Book book;
    const acceptance_sink::File sink;
    sink.install(book, true);
    book.run(bars.data(), static_cast<int>(bars.size()));
    acceptance_sink::Report report;
    book.fill_report(&report.value);
    if (book.last_run_status() || !book.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED: status %d/0, error '%s'/''\n", book.last_run_status(),
                     book.last_error().c_str());
        return 1;
    }
    sink.completed(book);
    constexpr std::uint64_t page = detail::ScratchRun::page_bytes;
    constexpr auto window = CacheDefaults::streamed_spill_bytes;
    const auto a_bar = (book.after - book.before) / (last - built);
    const auto peak = book.files->peak(detail::Store::pages);
    // More than one page: the book does lie in the pages. All of it fits, so none has to be
    // written out.
    const bool good = a_bar < page && peak > page && peak <= window;
    std::printf("%s %d waiting orders, one renewed on every bar: %llu bytes read from the work files for each bar, "
                "less than %llu wanted; at most %zu bytes of pages, more than %llu and no more than %zu wanted\n",
                good ? "PASS" : "FAIL", waiting, static_cast<unsigned long long>(a_bar),
                static_cast<unsigned long long>(page), peak, static_cast<unsigned long long>(page), window);
    return good ? 0 : 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
}
