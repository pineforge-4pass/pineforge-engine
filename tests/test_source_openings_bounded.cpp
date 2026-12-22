// SPDX-License-Identifier: Apache-2.0
#include "order_link_replay.hpp"

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

class Host final : public source::PineStrategyHost {
public:
    explicit Host(bool fifo) : fifo_(fifo) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        config.close_entries_rule_any = !fifo;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    const auto& state() const { return source::OrderLinkTest::active(link_); }

    void on_source_bar(const Bar&) override {
        const auto& run = state();
        const auto& machine = run.machine.lots();
        const auto& account = run.account.state().lots;
        const int i = pine_bar_index();
        const int last = pine_last_bar_index();
        if (!i || i == last || (!fifo_ && i % 2 == 0)) {
            if (machine.empty() && account.empty()) ++flat;
            if (i != last) strategy_entry("first", true, na, na, 1);
            return;
        }
        peak = std::max(peak, run.openings.size());
        if (machine.size() == 1 && account.size() == 1 && machine.front().id == "first"
            && (machine.front().number != account.front().number) == (fifo_ && i > 1)) {
            ++positions;
            if (run.openings.find(machine.front().number)
                && run.openings.find(account.front().number)) ++resolved;
        }
        if (fifo_ && i + 1 < last) {
            // Each add opens at 100 and exits at 101 in the same bar.
            // The machine keeps first while the account keeps the latest add.
            strategy_entry("add", true, na, na, 1);
            strategy_exit("take", "add", 101, na);
        } else {
            strategy_close("first");
        }
    }

    int flat = 0, positions = 0, resolved = 0;
    std::size_t peak = 0;
private:
    bool fifo_;
};

bool check(bool fifo, int n) {
    const int flats = fifo ? 2 : n + 1;
    const int count = fifo ? n + 2 : 2 * n + 1;
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i)
        bars.push_back({100, 102, 99, 100, 1, (i + 1) * 60'000LL});
    Host host(fifo);
    host.run(bars.data(), count, "1", "1", false);
    const char* mode = fifo ? "FIFO" : "ANY";
    if (host.last_run_status() || !host.last_error().empty() || host.trade_count() != n
        || host.flat != flats || host.positions != n) {
        std::cerr << "NOT COMPARED " << mode << ": status " << host.last_run_status()
                  << "/0 error '" << host.last_error() << "'/'' trades " << host.trade_count()
                  << '/' << n << " flat " << host.flat << '/' << flats
                  << " positions " << host.positions << '/' << n << '\n';
        return false;
    }
    const auto cells = host.state().openings.size();
    const std::size_t bound = fifo ? 2 : 1;
    if (cells == 0 && host.peak == bound && host.resolved == n) return true;
    std::cerr << "FAIL " << mode << " N=" << n << " cells " << cells << "/0 peak "
              << host.peak << '/' << bound << " resolved " << host.resolved << '/' << n << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (int n : {1000, 2000}) {
        ok &= check(false, n);
        ok &= check(true, n);
    }
    return ok ? 0 : 1;
}
