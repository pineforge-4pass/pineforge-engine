// Randomized Pine command streams that reverse run without an error, and come
// out the same with and without what the adapter keeps for a run.
//
// Every configuration runs twice on fresh hosts, once with the adapter's cache
// and once without, and the continuation at every bar, the
// broker-state hash every eighth bar (it folds the adapter's whole retained
// source state), the final values, every trade and the error must be equal. The
// streams (adapter_lookup_index_fixture.hpp) reverse between cohorts on most
// bars, open one id on both sides, rest priced entries in OCA groups of both
// effects, keep brackets live on the side a reversal closes, close by id and by
// quantity, cancel, and under leverage take margin calls -- on the chart and
// magnifier paths, with one and two pyramiding slots, and under
// process_orders_on_close and calc_on_order_fills.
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
    for (const auto& config : configurations(Family::Reversals, kSeeds)) {
        const Outcome kept = run_stream(config, true);
        const Outcome asked = run_stream(config, false);
        const std::string difference = first_difference(kept, asked);
        if (!difference.empty() || !kept.error.empty() || !asked.error.empty()) {
            std::fprintf(stderr, "seed=%llu magnifier=%d margin=%d pyramiding=%d pooc=%d "
                         "coof=%d: FAIL first difference='%s' error with the cache='%s' "
                         "without it='%s' expected errors=''/''\n",
                         static_cast<unsigned long long>(config.seed), config.magnifier ? 1 : 0,
                         config.margin ? 1 : 0, config.pyramiding,
                         config.process_on_close ? 1 : 0, config.calc_on_fills ? 1 : 0,
                         difference.c_str(), kept.error.c_str(), asked.error.c_str());
        }
        CHECK(difference.empty());
        CHECK(kept.error.empty());
        ++runs;
        trades += kept.trades;
        commands += kept.commands;
    }
    // The streams are not trivial.
    CHECK(trades > runs * 20);
    std::printf("test_adapter_purge_index: %ld configurations, %ld commands, %ld trades; "
                "%d checks, %d failures\n",
                runs, commands, trades, checks, failures);
    return failures == 0 ? 0 : 1;
}
