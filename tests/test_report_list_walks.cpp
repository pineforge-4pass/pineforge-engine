// SPDX-License-Identifier: Apache-2.0
// A long list of trades lies in a mapped file, and a walk over it gives its
// pages back as it goes. All blocks of trade figures together take one walk,
// and publishing a row whose numbers are finite writes nothing.
#include "../src/engine_internal.hpp"
#include "../src/report_trade_rows.hpp"
#include "../src/report_value_invalid.hpp"

#include <csignal>
#include <cstddef>
#include <cstdint>
#include <dlfcn.h>
#include <iostream>
#include <memory>
#include <new>
#include <sys/mman.h>
#include <unistd.h>

namespace {

std::size_t given_back = 0;

} // namespace

// Count the pages a walk gives back.
extern "C" int madvise(void* start, std::size_t bytes, int advice) noexcept {
    static const auto real =
        reinterpret_cast<int (*)(void*, std::size_t, int)>(dlsym(RTLD_NEXT, "madvise"));
    if (advice == MADV_DONTNEED) given_back += bytes;
    return real(start, bytes, advice);
}

namespace {

using namespace pineforge;

int one_walk_for_all_blocks() {
    constexpr int count = 60000;
    internal::ReportTradeRows list(count, {1000 * sizeof(TradeC)}, {}, {});
    for (int i = 0; i < count; ++i) {
        TradeC row{};
        row.is_long = i % 3 == 0;
        row.pnl = static_cast<double>(i % 7) - 2.0;
        list.append(row);
    }
    const std::unique_ptr<TradeC[], internal::ReportTradeRows::Deleter> rows(list.finish());
    const auto window = internal::ReportTradeRows::window(rows.get());

    pf_metrics_t blocks{};
    given_back = 0;
    internal::compute_report_metrics(blocks, rows.get(), count, nullptr, 0, 0.0, 10000.0, "UTC",
                                     1.0, 1.0, 0, 0, nullptr, window);
    const double walks = static_cast<double>(given_back) / (count * sizeof(TradeC));
    if (!window || walks < 0.9) {
        std::cerr << "NOT COMPARED: the walk over the list gave back " << walks << " of its pages\n";
        return 1;
    }
    if (blocks.all.num_trades != count || blocks.longs.num_trades != count / 3
        || blocks.shorts.num_trades != count - count / 3 || walks > 1.1) {
        std::cerr << "FAIL: " << walks << " walks over a list of " << blocks.all.num_trades
                  << " trades, " << blocks.longs.num_trades << " long and "
                  << blocks.shorts.num_trades << " short\n";
        return 1;
    }
    return 0;
}

void written(int) {
    constexpr char text[] = "FAIL: publishing writes a finite number again\n";
    (void)!::write(STDERR_FILENO, text, sizeof(text) - 1);
    ::_exit(1);
}

int finite_rows_are_not_written() {
    const auto bytes = static_cast<std::size_t>(::getpagesize());
    void* const page =
        ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) {
        std::cerr << "NOT COMPARED: no page of memory\n";
        return 1;
    }
    auto* const trade = ::new (page) TradeC{};
    auto* const point = ::new (trade + 1) pf_equity_point_t{0, 10000.0, -1.5};
    if (::mprotect(page, bytes, PROT_READ) != 0) {
        std::cerr << "NOT COMPARED: the page stays open for writing\n";
        return 1;
    }
    std::signal(SIGSEGV, written);
    report::publish_trade(*trade);
    report::publish_point(*point);
    std::signal(SIGSEGV, SIG_DFL);
    ::munmap(page, bytes);
    return 0;
}

} // namespace

int main() {
    const int walked = one_walk_for_all_blocks();
    return finite_rows_are_not_written() | walked;
}
