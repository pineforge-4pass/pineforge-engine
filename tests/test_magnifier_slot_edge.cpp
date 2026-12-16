#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {
struct Minute {
    int offset;
    double open, high = open, low = open, close = open;
};
struct Repeat {
    double price;
    std::size_t count = 1;
};
struct Tick {
    int chart;
    double price;
};

struct Reader : PineStrategyHost {
    std::vector<Tick> ticks;

    Reader() {
        PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar& bar) override {
        ticks.push_back({pine_bar_index(), bar.close});
    }
};

int failures = 0;
void check(const char* name, std::initializer_list<Minute> minutes,
           std::initializer_list<Repeat> first, std::initializer_list<Repeat> second) {
    constexpr std::int64_t minute = 60000;
    std::vector<Bar> bars;
    for (const auto& m : minutes)
        bars.push_back({m.open, m.high, m.low, m.close, 1, m.offset * minute});

    std::vector<Tick> expected;
    for (const auto& r : first) expected.insert(expected.end(), r.count, Tick{0, r.price});
    for (const auto& r : second) expected.insert(expected.end(), r.count, Tick{1, r.price});

    Reader reader;
    reader.run(bars.data(), static_cast<int>(bars.size()), "1", "15", true);
    if (!reader.last_error().empty() || reader.last_run_status() != 0
        || reader.ticks.size() != expected.size()) {
        ++failures;
        std::fprintf(stderr, "FAIL %s: NOT COMPARED: expected success with %zu ticks, "
                     "got %zu (status %d, %s)\n", name, expected.size(), reader.ticks.size(),
                     reader.last_run_status(), reader.last_error().c_str());
        return;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& want = expected[i];
        const auto& got = reader.ticks[i];
        if (got.chart == want.chart && got.price == want.price) continue;
        ++failures;
        std::fprintf(stderr, "FAIL %s at tick %zu: expected chart %d price %g, got chart %d price %g\n",
                     name, i, want.chart, want.price, got.chart, got.price);
        return;
    }
}
} // namespace

int main() {
    // Gap read-off, lines 4–5: offsets start at the first chart open. Each
    // example uses a new price ladder with the same distances in ticks.
    // Lines 7–9: the second chart opens once before the crossing slot.
    check("complete",
          {{0,72,72,71,71}, {1,71}, {2,72}, {3,72,72,71,71}, {4,71}, {5,71}, {6,71},
           {7,71}, {8,71,72,71,72}, {9,72}, {10,72}, {11,72}, {12,72}, {13,72}, {14,72},
           {15,73,73,72,73}, {16,72,73,72,73}, {17,72,73,71,72}, {18,72,73,71,72},
           {19,72}, {20,72}, {21,73,73,72,73}, {22,73,73,72,73}, {23,73,73,72,72},
           {24,72}, {25,73}, {26,73,74,73,74}, {27,74}, {28,74}, {29,74,74,73,73}},
          {{72,2}, {71,2}, {72,2}, {71,12}, {72,10}},
          {{73}, {72,2}, {73,2}, {72}, {71}, {73}, {72,2}, {71}, {73}, {72,3},
           {73,4}, {72,4}, {73,4}, {74,4}, {73,2}});

    // Lines 11–13: only the earlier minute of the crossing traded.
    check("missing opening minute",
          {{0,72}, {1,72,72,71,71}, {2,72}, {3,72}, {4,72}, {5,72}, {6,72}, {7,72},
           {8,72}, {9,72}, {10,72}, {11,72,73,72,72}, {12,72}, {13,72}, {14,72},
           {16,73}, {17,73}, {18,73,73,72,73}, {19,73,73,72,73}, {20,73,74,73,74},
           {21,73}, {22,73}, {23,73}, {24,73}, {25,73}, {26,73}, {27,73}, {28,73}, {29,73}},
          {{72,2}, {71,2}, {72,18}, {73}, {72,5}},
          {{73}, {72,4}, {73,6}, {72}, {73,3}, {74}, {73,17}});

    // Lines 15–17: gaps inside both bars, with a complete crossing.
    check("interior gaps",
          {{0,73}, {2,73}, {3,73}, {4,73}, {5,73}, {6,73}, {7,73}, {8,73,73,72,73},
           {9,73}, {10,73}, {11,73}, {12,73}, {13,73}, {14,73}, {15,72,73,72,72},
           {16,72}, {17,72}, {19,72}, {20,72}, {22,72}, {23,72}, {24,72}, {25,72,73,72,73},
           {26,72}, {27,72}, {28,72,72,71,72}, {29,72,72,71,71}},
          {{73,18}, {72}, {73,9}},
          {{72}, {73,2}, {72,20}, {73,2}, {72,6}, {71,2}});

    // Lines 19–21: successive partial slots trade at different prices.
    check("price change across a gap",
          {{0,72,73,71,71}, {1,72}, {2,72}, {3,72}, {7,73}, {9,73}, {10,72}, {11,72},
           {15,73}, {17,72}, {18,72}, {19,73}, {21,72,73,72,73}, {22,73}, {23,72},
           {24,72}, {26,72}, {27,72}, {28,72}, {29,72,73,72,73}},
          {{72}, {71}, {73}, {72,5}, {73,8}, {72,4}},
          {{73,4}, {72,6}, {73,2}, {72,2}, {73,4}, {72,12}, {73,2}});

    // Lines 23–25: neither minute of the crossing traded.
    check("empty crossing",
          {{6,73}, {7,72}, {8,71}, {9,71}, {10,72,73,72,73}, {11,73}, {12,73},
           {16,74,75,74,75}, {17,75,75,74,74}, {18,74}, {19,75}, {20,75}, {21,76},
           {22,76}, {23,76,77,76,77}, {24,77,77,76,76}, {25,76}, {26,76}, {27,77},
           {28,77}, {29,77}},
          {{73,2}, {72,2}, {71,4}, {72,2}, {73,6}},
          {{74,2}, {75}, {74,3}, {75,4}, {76,4}, {77,4}, {76,4}, {77,6}});
    return failures != 0;
}
