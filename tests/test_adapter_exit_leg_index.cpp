// Compare each working bracket leg by callback, lot, price, size and queue
// place across cache modes. A filled exit cannot spend its lot twice.
#include "adapter_lookup_index_fixture.hpp"

#include <cstdio>

namespace {

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

constexpr int kSeeds = 36;

} // namespace

int main() {
    using namespace p7_stream;
    long runs = 0;
    long trades = 0;
    long commands = 0;
    std::uint64_t selected = 0;
    for (const auto& config : configurations(Family::Brackets, kSeeds)) {
        const Outcome indexed = run_stream(config, true);
        const Outcome scanned = run_stream(config, false);
        const std::string difference = first_difference(indexed, scanned);
        if (!difference.empty()) {
            std::fprintf(stderr, "seed=%llu magnifier=%d margin=%d pyramiding=%d pooc=%d "
                         "coof=%d: %s differs\n",
                         static_cast<unsigned long long>(config.seed), config.magnifier ? 1 : 0,
                         config.margin ? 1 : 0, config.pyramiding,
                         config.process_on_close ? 1 : 0, config.calc_on_fills ? 1 : 0,
                         difference.c_str());
        }
        CHECK(difference.empty());
        CHECK(indexed.error.empty());
        ++runs;
        trades += indexed.trades;
        commands += indexed.commands;
        CHECK(indexed.selected_legs == scanned.selected_legs);
        selected += indexed.selected_legs.size();
    }
    CHECK(trades > runs * 10);
    CHECK(selected > static_cast<std::uint64_t>(runs) * 20);
    std::printf("test_adapter_exit_leg_index: %ld configurations, %ld commands, %ld trades, "
                "%llu working legs; %d checks, %d failures\n",
                runs, commands, trades, static_cast<unsigned long long>(selected), checks,
                failures);
    return failures == 0 ? 0 : 1;
}
