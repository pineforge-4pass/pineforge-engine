// A market order placed on a run of a historical bar fills at that run's own
// price. Recorded on TradingView with calculation on every history tick: an
// order placed on the open, the nearer extreme or the farther extreme fills
// at that same execution's price in the same bar, with or without the
// magnifier. One row per point and per magnifier setting.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { ++failures; \
    std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr); } } while (false)

struct Client final : PineStrategyHost {
    explicit Client(int entry_run) : entry_run_(entry_run) {
        PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    int entry_run_;
    int runs_on_first_bar = 0;
    double entry_quote = 0;
    std::vector<native_order::ExecutionAppliedEvent> fills;

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() != 0) return;
        // The run is counted by its order, never by the bar state flags.
        if (++runs_on_first_bar == entry_run_) {
            entry_quote = bar.close;
            strategy_entry("early", true, na<double>(), na<double>(), 1);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back(event);
    }
};

// entry_run: 1 = the opening run, 2 = the nearer extreme, 3 = the farther extreme.
void run_fill(bool magnify, int entry_run) {
    // Each minute contains either one chart bar or six ten-second bars.
    const int slots = magnify ? 6 : 1;
    std::vector<Bar> bars;
    for (int i = 0; i < 2 * slots; ++i) {
        const double open = 40 + 3 * i;
        bars.push_back({open, open + 2, open - 4, open + 1, 10, i * (60000 / slots)});
    }
    Client client(entry_run);
    client.run(bars.data(), static_cast<int>(bars.size()), magnify ? "10S" : "1", "1", magnify);
    if (!client.last_error().empty() || client.runs_on_first_bar < entry_run || client.fills.empty()) {
        ++failures;
        std::fprintf(stderr, "NOT COMPARED: magnifier %d run %d: error '%s', runs %d, fills %zu\n",
                     int(magnify), entry_run, client.last_error().c_str(),
                     client.runs_on_first_bar, client.fills.size());
        return;
    }
    // The nearer extreme of the first ten-second bar is its high (two ticks
    // away against four), so the runs see 40, 42 and 36 in that order.
    const double points[]{bars.front().open, bars.front().high, bars.front().low};
    CHECK(client.entry_quote == points[entry_run - 1]);
    const auto& fill = client.fills.front();
    CHECK(fill.interval_open_ms() == bars.front().timestamp);
    CHECK(fill.resolved_price == client.entry_quote);
    if (fill.resolved_price != client.entry_quote)
        std::fprintf(stderr, "magnifier %d run %d: filled at %.10g, the run saw %.10g\n",
                     int(magnify), entry_run, fill.resolved_price, client.entry_quote);
}
} // namespace

constexpr int kSliceCount = 6;

// One slice per row: the open, the nearer and the farther extreme, without and
// with the magnifier.
struct Row { const char* name; bool magnify; int run; int slice; };
const Row kRows[] = {
    {"plain open", false, 1, 1}, {"plain near", false, 2, 2}, {"plain far", false, 3, 3},
    {"magnified open", true, 1, 4}, {"magnified near", true, 2, 5}, {"magnified far", true, 3, 6},
};

int main(int argc, char** argv) {
    int slice = 0;  // No argument runs every row.
    if (argc != 1) {
        if (argc != 3 || std::strcmp(argv[1], "--slice") != 0
                || std::strlen(argv[2]) != 3
                || argv[2][0] < '1' || argv[2][0] > '0' + kSliceCount
                || argv[2][1] != '/' || argv[2][2] != '0' + kSliceCount) {
            std::fprintf(stderr, "usage: %s [--slice I/%d], 1 <= I <= %d\n",
                         argv[0], kSliceCount, kSliceCount);
            return 2;
        }
        slice = argv[2][0] - '0';
    }

    for (const auto& row : kRows) {
        if (slice != 0 && row.slice != slice) continue;
        std::fprintf(stderr, "row %s\n", row.name);
        run_fill(row.magnify, row.run);
    }
    return failures != 0;
}
