// SPDX-License-Identifier: Apache-2.0
// The limit that a run has for its waiting orders, its open lots and their exits. It
// follows the plan and the total for the stores. A run with many more of them than the
// plan counts keeps this limit under the smallest total: the rest lies in its work file,
// goes back to the system at the end of each bar, and the report is the same as without
// any total. Long names stay in memory: the rows make room for them, and a run whose names
// alone find no room goes on.
#include "kept_pages.hpp"

#include "../src/memory_plan.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../src/source/order_link_run.hpp"
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <tuple>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static const auto& machine(const OrderLink& link) { return link.run_->machine; }
};
} // namespace pineforge::source

namespace {
// How often the page at this address went back to the system.
const unsigned char* watched = nullptr;
int went_back = 0;
} // namespace

#if defined(__linux__)
extern "C" int __real_madvise(void* start, std::size_t bytes, int advice);
extern "C" int __wrap_madvise(void* start, std::size_t bytes, int advice) {
    const auto* first = static_cast<const unsigned char*>(start);
    if (advice == MADV_DONTNEED && first <= watched && watched < first + bytes) ++went_back;
    return __real_madvise(start, bytes, advice);
}
#endif

namespace {
using namespace pineforge;
using detail::LiveMemory;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t mib = std::size_t{1} << 20;

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

// Where the calls that give pages back are counted, and the engine makes them.
bool counts_pages() {
#if defined(__linux__)
    return !kept_pages::stay();
#else
    return false;
#endif
}

constexpr int length = 24, reached = 10, low = 14, last_call = 20;
// With the eight exits of a Book, as many as may wait in a run that sets no limit of its own.
constexpr int most_waiting = static_cast<int>(order_machine::kDefaultMaxUnfilledOrders) - 8;

std::vector<Bar> tape() {
    std::vector<Bar> bars;
    for (int i = 0; i < length; ++i)
        bars.push_back({100, i == reached ? 130.5 : 101, i == low ? 88.0 : 99, 100, 1,
                        INT64_C(1704067200000) + i * INT64_C(60000)});
    return bars;
}

// So many orders that wait, and so many lots with eight exits each. The price reaches the
// first exit of every lot on one bar, and one order in a thousand on a later one. On each
// bar one order goes, one gets another price, and a part of the oldest lots is sold.
struct Book final : source::PineStrategyHost {
    const int waiting, lots;
    const std::size_t letters; // of each name, and then a comment for each lot; 0: short names
    int bar = 0, bars_in_file = 0;
    std::size_t limit = 0, held = 0, mapped = 0;
    std::size_t names = 0, share = 0; // the most that long names took, and what is theirs alone
    bool crowded = false;             // a bar began without room for them
    int ends = -1;                    // the bar on which the script finds no memory
    std::size_t beside = 0; // with open lots and no exit: what counts beside the machine's rows

    Book(int orders, int open, int pyramiding = 50, std::size_t length_of_names = 0)
        : waiting(orders), lots(open), letters(length_of_names) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.pyramiding = pyramiding;
        configure_pine_strategy(config); // no number of orders is told: the plan counts its usual one
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(.25);
        set_broker_state_hash_recording(true);
    }

    std::string made(char letter, int i) const {
        auto name = std::string(1, letter) + std::to_string(i);
        if (letters) name.resize(letters, '-');
        return name;
    }

    void on_source_bar(const Bar&) override {
        look(true);
        const int now = bar++;
        if (now == ends) throw std::bad_alloc();
        if (now == 0)
            for (int i = 0; i < waiting; ++i)
                strategy_order(made('W', i), true, 1, i % 1000 ? 50 - i % 40 : 90);
        if (now == 1)
            for (int i = 0; i < lots; ++i)
                strategy_order(made('L', i), true, 10, none, none, {}, 0, letters ? made('C', i) : std::string());
        if (now == 2) {
            const auto& machine = source::OrderLinkTest::machine(link_);
            require(machine.lots().size() == std::size_t(lots), "NOT COMPARED: the lots are not open");
            beside = LiveMemory::current()->held() - machine.lots().capacity() * sizeof(order_machine::Lot)
                   - machine.orders().capacity() * order_machine::OrderQueue::row_bytes;
        }
        if (now == 3)
            for (int i = 0; i < 8; ++i)
                strategy_exit(made('X', i), "", 130 + i, 70 - i, none, none, none, 10);
        if (now > 3 && now < last_call) {
            strategy_cancel(made('W', 7 * now + 1));
            strategy_order(made('W', 11 * now + 2), true, 2, 49);
            strategy_order(made('S', now), false, 5);
        }
        if (now == last_call) strategy_close_all();
        look(false);
    }

private:
    int seen_ = 0;

    void look(bool first) {
        const auto* living = LiveMemory::current();
        require(living != nullptr, "NOT COMPARED: the script runs outside the run's memory");
        limit = living->limit();
        const auto now = living->held();
        held = std::max(held, now);
        mapped = std::max(mapped, living->mapped());
        names = std::max(names, living->names());
        if (living->counts_names()) share = living->name_room() + now - limit;
        crowded = crowded || living->crowded();
        // Without a long name the tables have every byte of their limit.
        require(letters || (!living->names() && LiveMemory::fits(limit - now)
                            && !LiveMemory::fits(limit - now + 1)),
                "FAIL: names that are not there take room from the tables");
        const auto& orders = source::OrderLinkTest::machine(link_).orders();
        const auto* table = reinterpret_cast<const unsigned char*>(orders.table());
        // The table lies in the file, and there is more of it than may stay mapped. The bar
        // before is over.
        if (first && table == watched && counts_pages()
            && orders.capacity() * order_machine::OrderQueue::row_bytes > LiveMemory::least_limit
            && !LiveMemory::on_heap(table)) {
            require(went_back > seen_, "FAIL: the pages of a bar that is over stay in the process");
            ++bars_in_file;
        }
        watched = table;
        seen_ = went_back;
    }
};

// The total that both programs set for a limit so far above the smallest one: no more than
// the plan says a run can use.
std::size_t total_for(BacktestEngine& host, std::size_t above) {
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = length;
    input.input_tf = input.script_tf = "1";
    pf_memory_plan_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    require(strategy_memory_plan_v1(&host, &input, &plan) == 0, "NOT COMPARED: no plan for the run");
    return std::min<std::uint64_t>(plan.store_minimum_bytes + above, plan.store_bytes);
}

struct Outcome {
    using Trade = std::tuple<std::int64_t, std::int64_t, double, double, double, double, int, double,
                             double, double, double, std::int32_t, std::int32_t, std::int32_t>;
    std::vector<Trade> trades;
    std::vector<pf_equity_point_t> equity;
    std::vector<std::uint64_t> hashes;
    double profit = 0;

    bool operator==(const Outcome& other) const {
        return trades == other.trades && hashes == other.hashes && profit == other.profit
            && equity.size() == other.equity.size()
            && !std::memcmp(equity.data(), other.equity.data(), equity.size() * sizeof(equity[0]));
    }
};

// `above`: the total for the stores, counted from the smallest one. Without it no total is set.
void start(Book& host, std::optional<std::size_t> above) {
    watched = nullptr;
    went_back = 0;
    if (above) {
        const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0, total_for(host, *above)};
        const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
        require(strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&host), &policy) == 0,
                "NOT COMPARED: the total is refused: " + host.last_error());
    }
    const auto bars = tape();
    host.run(bars.data(), length, "1", "1");
}

Outcome walk(Book& host, std::optional<std::size_t> above) {
    start(host, above);
    require(!host.last_run_status() && host.bar == length, "FAIL: the run ends early: " + host.last_error());

    ReportC report{};
    host.fill_report(&report);
    Outcome out;
    for (int i = 0; i < report.trades_len; ++i) {
        const auto& row = report.trades[i];
        out.trades.emplace_back(row.entry_time, row.exit_time, row.entry_price, row.exit_price, row.pnl,
                                row.pnl_pct, row.is_long, row.max_runup, row.max_drawdown, row.qty,
                                row.commission, row.entry_bar_index, row.exit_bar_index, row.open_at_end);
    }
    out.equity.assign(report.equity_curve, report.equity_curve + report.equity_curve_len);
    out.hashes.assign(report.broker_state_hash, report.broker_state_hash + report.broker_state_hash_len);
    out.profit = report.net_profit;
    BacktestEngine::free_report(&report);
    require(!out.equity.empty() && out.hashes.size() == length, "NOT COMPARED: a report without its rows");
    return out;
}

// What the plan counts, and half of the room that a limit for the whole program keeps
// free: as much as the total has above the smallest one, but no more than 16 MiB.
void follows_the_plan() {
    const auto limit = [](std::optional<std::size_t> above, int pyramiding = 1) {
        Book host(1, 1, pyramiding);
        walk(host, above);
        return host.limit;
    };
    const auto least = limit(0);
    require(limit({}) == LiveMemory::default_limit, "FAIL: the limit of a run without a total");
    require(least > LiveMemory::least_limit && least < 32 * mib,
            "FAIL: the smallest total gives a limit of " + std::to_string(least));
    require(limit(2 * mib) == least + mib && limit(16 * mib) == least + 8 * mib
                && limit(64 * mib) == least + 8 * mib,
            "FAIL: the limit takes another part of the free room");
    require(limit(4096 * mib) == LiveMemory::default_limit, "FAIL: a total for every store gives a smaller limit");
    require(limit(0, 5000) > least + mib, "FAIL: the limit does not follow the plan");
    // The tables for so many lots count with more than that, and 64 MiB of them count in memory.
    const auto large = limit(0, 20000);
    require(large == 64 * mib, "FAIL: the smallest total gives the tables of a large book " + std::to_string(large)
            + " bytes");
}

// To the byte: the smallest total gives the tables what the plan counts for them. The names
// that the plan counts beside them have a share of their own, which a script without a long
// name leaves unused.
void names_have_their_own_share() {
    Book host(1000, 1000);
    detail::MemoryRun run;
    run.bars = length;
    const auto counted = NativeExecutionConsumer::bound(host).memory_parts(host, run);
    walk(host, 0);
    require(counted.names != 0 && host.limit == counted.living && host.share == counted.names && !host.names,
            "FAIL: the plan counts " + std::to_string(counted.living) + " bytes for the tables and "
                + std::to_string(counted.names) + " for names, the run has " + std::to_string(host.limit)
                + " and " + std::to_string(host.share));
}

// With the free room of a usual limit a thousand of each open no file.
void usual() {
    Book host(1000, 1000);
    walk(host, 32 * mib);
    require(host.held != 0 && host.mapped == 0, "FAIL: a usual run has " + std::to_string(host.mapped)
            + " bytes of living tables in a file");
}

// An open lot has a row in the order machine, one in the account and one in the engine. All
// three count.
void every_book_counts() {
    constexpr int lots = 2000;
    Book host(0, lots);
    walk(host, {});
    require(host.beside >= lots * (sizeof(order_machine::Account::Lot) + sizeof(PyramidEntry)),
            "FAIL: beside the machine's rows " + std::to_string(host.beside) + " bytes count for "
                + std::to_string(lots) + " open lots");
}

void many() {
    constexpr int waiting = 36000, lots = 2000;
    Book plain(waiting, lots), small(waiting, lots);
    const auto expected = walk(plain, {});
    require(expected.trades.size() > std::size_t{lots} && !plain.mapped, "NOT COMPARED: trades "
            + std::to_string(expected.trades.size()) + ", in a file " + std::to_string(plain.mapped));
    const bool same = walk(small, 0) == expected;
    std::cout << waiting << " waiting orders and " << lots << " lots with 8 exits each: " << plain.held
              << " bytes without a total; under the smallest one limit " << small.limit << ", held "
              << small.held << ", mapped " << small.mapped << "; " << expected.trades.size() << " trades\n";
    require(same, "FAIL: another report under the smallest total");
    require(small.held <= small.limit, "FAIL: the tables hold more than the limit");
    require(small.limit < plain.held && small.limit + small.mapped >= plain.held,
            "FAIL: what is above the limit does not lie in the file");
    require(!counts_pages() || small.bars_in_file > length / 2,
            "NOT COMPARED: the table of orders does not lie in the file");
}

// A limit that the run never comes near costs nothing: as many orders as a run may have stay in
// memory with what 2 GiB leave for the stores. With the usual total the same run needs its file.
void far_limit() {
    Book far(most_waiting, 0), near(most_waiting, 0);
    const auto expected = walk(far, 2048 * mib);
    require(far.mapped == 0 && far.limit == LiveMemory::default_limit,
            "FAIL: under 2 GiB " + std::to_string(far.mapped) + " bytes of orders lie in a file, limit "
                + std::to_string(far.limit));
    require(walk(near, 48 * mib) == expected, "FAIL: another report under the usual total");
    require(near.mapped != 0 && near.held <= near.limit, "NOT COMPARED: the usual total has room for all orders");
}

// Names of 40 characters lie outside their rows and stay on the heap. When they take more
// than their share, rows go to the file for them at the end of a bar.
void long_names() {
    constexpr int waiting = 20000, lots = 2000;
    constexpr std::size_t letters = 40;
    Book plain(waiting, lots, 50, letters), small(waiting, lots, 50, letters);
    const auto expected = walk(plain, {});
    const bool same = walk(small, 0) == expected;
    std::cout << waiting << " waiting orders and " << lots << " lots with 8 exits each, long names: under the "
              << "smallest total limit " << small.limit << ", held " << small.held << ", names " << small.names
              << " with a share of " << small.share << ", mapped " << small.mapped << '\n';
    require(!plain.names, "FAIL: a run without a total counts names");
    require(small.names > small.share, "NOT COMPARED: the names fit into their own share");
    require(!small.crowded, "FAIL: a bar begins without room for the names");
    require(same, "FAIL: another report with long names under the smallest total");
}

// Where the names alone find no room they take more than their share, and the tables lie in the
// file. Expectation corrected: the run ended with out_of_memory after its first bar -> it goes on
// with the same report, because docs/pages/memory-management.md now says that no limit of memory
// ends a run for its long names.
void names_without_room() {
    constexpr int waiting = most_waiting;
    constexpr std::size_t letters = 96;
    Book plain(waiting, 0, 50, letters), small(waiting, 0, 50, letters);
    const auto expected = walk(plain, {});
    const bool same = walk(small, 0) == expected;
    std::cout << waiting << " waiting orders, longer names: under the smallest total limit " << small.limit
              << ", held " << small.held << ", names " << small.names << " with a share of " << small.share
              << ", mapped " << small.mapped << '\n';
    require(small.names >= std::size_t{waiting} * 2 * order_machine::Name(small.made('W', 0)).heap_bytes(),
            "FAIL: two names for each order take more than " + std::to_string(small.names) + " bytes");
    require(small.crowded, "NOT COMPARED: the names found room");
    require(same, "FAIL: another report where the names have no room");
}

// A run that ends for want of memory while names crowd it says with both sizes how much they take. So
// it can be where nothing may go to a disk, as in the closed profile.
void names_at_the_end() {
    constexpr int waiting = most_waiting;
    constexpr std::size_t letters = 96;
    Book small(waiting, 0, 50, letters);
    small.ends = 3;
    start(small, 0);
    const auto told = small.last_error();
    std::cout << told << '\n';
    const std::string first = LiveMemory::names_reason + std::to_string(std::string().capacity())
        + " characters stay in memory: those of " + std::to_string(waiting) + " waiting orders and 0 open lots take ";
    const std::string second = " bytes, and this run has room for ";
    const auto middle = told.find(second);
    require(small.last_run_status() && small.bar == small.ends + 1 && told.rfind(first, 0) == 0
                && middle != std::string::npos,
            "FAIL: the run ends on bar " + std::to_string(small.bar) + " and does not name its names: " + told);
    const auto take = std::stoull(told.substr(first.size())), room = std::stoull(told.substr(middle + second.size()));
    require(take == std::size_t{waiting} * 2 * order_machine::Name(small.made('W', 0)).heap_bytes() && room < take,
            "FAIL: two names for each order do not take " + std::to_string(take) + " bytes");
    require(!std::strcmp(strategy_get_last_error_code(static_cast<BacktestEngine*>(&small)), "out_of_memory"),
            "FAIL: another code for the end of the memory");
}
} // namespace

int main() try {
    follows_the_plan();
    names_have_their_own_share();
    usual();
    every_book_counts();
    many();
    far_limit();
    long_names();
    names_without_room();
    names_at_the_end();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
