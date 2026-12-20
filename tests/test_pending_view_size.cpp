// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include "order_link_replay.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>

namespace {
using pineforge::Bar;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr Bar bars[] = {
    {100, 100, 100, 100, 1, 60'000},
    {100, 100, 100, 100, 1, 120'000},
    {100, 100, 100, 100, 1, 180'000},
    {100, 100, 100, 100, 1, 240'000},
};

template<class T>
bool require(const char* name, const char* field, T actual, T wanted) {
    if (actual == wanted) return true;
    std::cerr << "NOT COMPARED " << name << ": " << field << " actual " << actual
              << ", wanted " << wanted << '\n';
    return false;
}

bool expect(const char* name, const char* field, double actual, double wanted) {
    if (actual == wanted) return true;
    std::cerr << "FAIL " << name << ": " << field << " actual " << actual
              << ", wanted " << wanted << '\n';
    return false;
}

struct Book : pineforge::source::PineStrategyHost {
    Book() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 25;
        config.pyramiding = 2;
        config.slippage = 0;
        config.commission_value = 0;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1.0);
    }

    pf_pending_order_v1_t row{};
    int count = -1, copied = -1;
    double held = missing;

    void capture(int index) {
        held = live_position_size();
        count = strategy_pending_orders_len(this);
        copied = strategy_pending_order_get(this, index, &row, sizeof row);
    }

    bool read(const char* name, int length, double position, int rows, std::string_view id) {
        run(bars, length, "1", "1");
        return require(name, "run error", std::string_view(last_error()), std::string_view{})
            && require(name, "position", held, position)
            && require(name, "pending rows", count, rows)
            && require(name, "copy result", copied, 0)
            && require(name, "order id", std::string_view(row.id), id);
    }
};

bool exit_percent_after_first_leg() {
    struct Strategy final : Book {
        void on_source_bar(const Bar&) override {
            const int bar = pine_bar_index();
            if (bar == 0) strategy_entry("E", true, missing, missing, 1);
            if (bar == 1) strategy_entry("E", true, missing, missing, 2);
            if (bar == 2) {
                strategy_exit("X", "E", 150, missing, missing, missing, missing, 100);
                // Spending the first E retires the shared cover, but not the second E's exit.
                strategy_order("trim", false, 1);
            }
            if (bar == 3) capture(0);
        }
    } book;
    return book.read(__func__, 4, 2, 1, "X")
        && require(__func__, "surviving lot units", book.row.qty, 2.0)
        && expect(__func__, "qty_percent", book.row.qty_percent, 100);
}

bool waiting_exit_units() {
    struct Strategy final : Book {
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() == 0) {
                strategy_entry("E", true, missing, 125, 4);
                strategy_exit("X", "E", 150, missing, missing, missing, missing, missing, "", 3);
            }
            if (pine_bar_index() == 1) capture(1);
        }
    } book;
    return book.read(__func__, 2, 0, 2, "X") && expect(__func__, "qty", book.row.qty, 3);
}

bool default_sized_stop_entry_units() {
    struct Strategy final : Book {
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() == 0) strategy_entry("E", true, missing, 125);
            if (pine_bar_index() == 1) capture(0);
        }
    } book;
    // Rule 18: the call buys 25% of 10,000 at the stop price of 125, sized at
    // the call: 2,500 / 125 = 20. This checks the engine's value; the
    // platform reading waits for the pending size probe.
    return book.read(__func__, 2, 0, 1, "E") && expect(__func__, "qty", book.row.qty, 20);
}

// Read the existing scratch counter, as in test_memlink_a's fixture access.
// With both windows bypassed every note lookup reaches the backing store.
struct NoteFile { friend auto member(NoteFile); };
template<auto Field> struct Access {
    friend auto member(NoteFile) { return Field; }
};
template struct Access<&pineforge::order_machine::storage::Pool::file_>;

struct Walk final : Book {
    int n;
    bool arm;
    const char* name;
    std::uint64_t count_reads = 0, reads = 0;
    bool complete = false;

    Walk(int size, bool reorder) : n(size), arm(reorder), name(arm ? "armed" : "ordered") {
        pineforge::CacheDefaults policy;
        policy.ta_history_pages = pineforge::CacheCapacity{0};
        pineforge::CacheDefaults::LinkWindows windows;
        windows.note_window_bytes = 0;
        policy.apply_link(*this, windows);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            for (int i = 0; i < n; ++i)
                strategy_order(std::to_string(i), true, 1, 50, i == 0 ? 105 : missing);
            capture(0); // Warm the original order before a possible change of turn.
            return;
        }
        const auto& active = pineforge::source::OrderLinkTest::active(link_);
        const auto& orders = active.machine.orders();
        const auto earlier = [](const auto& a, const auto& b) { return a.place < b.place; };
        const auto& file = (*active.note_pool).*member(NoteFile{});
        if (!require(name, "initial count", count, n) || !require(name, "initial get", copied, 0)
            || !require(name, "initial id", std::string_view(row.id), std::string_view("0"))
            || !require(name, "orders", static_cast<int>(orders.size()), n)
            || !require(name, "ticket inversion", !std::is_sorted(orders.begin(), orders.end(), earlier), arm)
            || !require(name, "uncached note backing", file.run_owned(), true)) return;
        const auto before = file.backing_reads();
        if (!require(name, "pending rows", strategy_pending_orders_len(this), n)) return;
        count_reads = file.backing_reads() - before;
        for (int i = n - 1; i >= 0; --i) {
            if (!require(name, "get", strategy_pending_order_get(this, i, &row, sizeof row), 0))
                return;
            const auto id = (i + static_cast<int>(arm)) % n;
            if (!require(name, "id", std::string(row.id), std::to_string(id))
                || !require(name, "activated", row.stop_limit_activated != 0, arm && id == 0))
                return;
        }
        reads = file.backing_reads() - before;

        // Same callback, same size, but the last ticket is no longer the armed order.
        strategy_cancel("1");
        strategy_order("tail", true, 1, 50);
        capture(n - 1);
        complete = require(name, "replacement count", count, n)
            && require(name, "replacement get", copied, 0)
            && require(name, "replacement id", std::string_view(row.id), std::string_view("tail"));
    }

    bool measure() {
        const Bar path[] = {bars[0], {100, arm ? 110.0 : 100.0, 100, 100, 1, 120'000}};
        run(path, 2, "1", "1");
        return require(name, "run error", std::string_view(last_error()), std::string_view{})
            && require(name, "complete walk", complete, true)
            && require(name, "positive note reads", reads > 0, true);
    }
};

bool linear_pending_walk(bool arm) {
    Walk small(64, arm), large(256, arm);
    if (!small.measure() || !large.measure()) return false;
    if (!small.count_reads && !large.count_reads && large.reads == 4 * small.reads) return true;
    std::cerr << "FAIL " << small.name << " count note reads " << small.count_reads << '/'
              << large.count_reads << " expected 0/0; walk reads " << small.reads << '/'
              << large.reads << " expected " << small.reads << '/' << 4 * small.reads << '\n';
    return false;
}
} // namespace

int main() {
    const bool percent = exit_percent_after_first_leg();
    const bool waiting = waiting_exit_units();
    const bool entry = default_sized_stop_entry_units();
    const bool ordered = linear_pending_walk(false);
    const bool armed = linear_pending_walk(true);
    return percent && waiting && entry && ordered && armed ? 0 : 1;
}
