// An order reader reads at every bar, stops after bar 100 and reads on at bar
// 200. Until then the journal keeps every row above its mark: at a fill, and
// when more rows wait than the host keeps for itself.
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/native_execution_consumer.hpp"
#include "native_event_rows_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr int bar_count = 260, last_read = 100, next_read = 200, market_bar = 150;

struct Orders final : source::PineStrategyHost {
    const int orders;
    const bool whole; // reads once, at the last bar, from a journal that keeps all rows
    int calls = 0;
    std::uint64_t mark = 0;
    bool ascending = true, start_held = true;
    std::size_t paused_rows = 0, rows_left = 0;
    std::vector<std::uint64_t> seen;

    Orders(int count, bool keep) : orders(count), whole(keep) {
        configure_pine_strategy({});
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        if (whole) fixture_retain_all_events();
    }
    void read_on() {
        for (const auto& row : native_order_events(mark)) {
            ascending &= row.ordinal > mark;
            mark = row.ordinal;
            seen.push_back(event_rows::row_value(row));
        }
    }
    void on_source_bar(const Bar&) override {
        const int i = calls++;
        const auto& journal = NativeExecutionConsumer::bound(*this).request_core();
        rows_left = journal.history_end() - journal.history_base();
        if (whole) {
            if (i == bar_count - 1) read_on();
        } else if (i <= last_read || i >= next_read) {
            if (i == next_read) {
                paused_rows = rows_left;
                start_held = native_order_event_window_start() == mark + 1;
            }
            read_on();
            native_acknowledge_order_events(mark);
        }
        // Each call moves the price, so each writes a cancellation and a placement.
        for (int k = 0; k < orders; ++k)
            strategy_order("again" + std::to_string(k), true, 1, 50 + i % 2);
        if (orders == 1 && i == market_bar) strategy_order("buy", true, 1);
    }
};

bool compare(const char* name, int orders, std::size_t least_paused) {
    std::vector<Bar> tape;
    for (int i = 0; i < bar_count; ++i)
        tape.push_back({100, 102, 96, 99, 10, std::int64_t{i} * 60000});
    Orders paused(orders, false), whole(orders, true);
    const double units = orders == 1 ? 1 : 0;
    for (auto* host : {&paused, &whole}) {
        host->run(tape.data(), bar_count, "1", "1", false);
        if (host->last_run_status() || !host->last_error().empty() || host->calls != bar_count
            || host->physical_position().signed_units != units)
            throw std::runtime_error("NOT COMPARED: calculations " + std::to_string(host->calls)
                + ", units " + std::to_string(host->physical_position().signed_units)
                + ", error '" + host->last_error() + '\'');
    }
    if (whole.seen.size() < static_cast<std::size_t>(orders * bar_count) || !whole.ascending)
        throw std::runtime_error("NOT COMPARED: rows in the whole journal "
                                 + std::to_string(whole.seen.size()));
    const auto [a, b] = std::mismatch(paused.seen.begin(), paused.seen.end(),
                                      whole.seen.begin(), whole.seen.end());
    const bool same = a == paused.seen.end() && b == whole.seen.end();
    const bool ok = same && paused.ascending && paused.start_held
        && paused.paused_rows >= least_paused && paused.rows_left <= 32;
    (ok ? std::cout << "PASS " : std::cerr << "FAIL ") << name << ": rows read " << paused.seen.size()
        << '/' << whole.seen.size() << ", first difference at " << b - whole.seen.begin()
        << ", ascending " << paused.ascending << "/1, window start held " << paused.start_held
        << "/1, rows waiting after the pause " << paused.paused_rows << " (at least " << least_paused
        << "), rows left at the end " << paused.rows_left << " (at most 32)\n";
    return ok;
}
} // namespace

int main() try {
    // The market order of the first script fills inside the pause.
    const bool fill = compare("fill", 1, 200);
    // Six orders a bar write more than 1,024 rows in the pause.
    const bool many = compare("many orders", 6, 1025);
    return fill && many ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
