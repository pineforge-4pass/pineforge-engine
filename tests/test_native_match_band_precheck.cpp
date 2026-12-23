// Randomized books at the edges of the bar's way: the list of working orders
// against the events of the same run.
//
// The books (native_match_band_fixture.hpp) put their levels on the next bars'
// opens, highs, lows and closes and one tick either side of them (and an eighth
// of a tick under the quantizing grid), with gaps through them, ties at one
// level, every trigger kind and intent, brackets and requests born in the fill
// callback, under every intrabar path, calculate-on-fills and the quantizing
// grid. An order that the path reaches or misses by one tick must be gone from
// the list, or stand in it, as its events say: at every bar the host reads its
// working orders and replays the events since the last one. Six such books have
// all their values pinned in test_native_match_band_witness.
#include "native_match_band_fixture.hpp"

#include <cstdint>
#include <cstdio>

namespace {
using k3_book::BookConfig;
using k3_book::Outcome;
using k3_book::Path;

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

void describe(const BookConfig& config) {
    std::fprintf(stderr, "  seed=%llu live=%d bars=%d path=%s calc_on_fills=%d quantize=%d\n",
                 static_cast<unsigned long long>(config.seed), config.live, config.bars,
                 k3_book::path_name(config.path), config.calc_on_fills ? 1 : 0,
                 config.quantize ? 1 : 0);
}

// 2 to 60 live requests, each under every intrabar path, with and without
// calculate-on-fills and the quantizing grid.
void edge_books_agree_with_their_events() {
    long runs = 0, trades = 0, applied = 0, replaced = 0, accepted = 0;
    const int sizes[] = {2, 3, 5, 8, 9, 13, 20, 32, 60};
    std::uint64_t seed = 7001;
    for (const int live : sizes) {
        for (const Path path : {Path::None, Path::Synthesized, Path::Lower}) {
            for (int variant = 0; variant < 4; ++variant) {
                BookConfig config;
                config.seed = seed++;
                config.live = live;
                config.bars = live >= 32 ? 30 : (live >= 13 ? 45 : 70);
                config.path = path;
                config.calc_on_fills = (variant & 1) != 0;
                config.quantize = (variant & 2) != 0;
                const k3_book::Tape tape = k3_book::make_tape(config);
                l5_band::EdgeHost host(config, tape);
                const Outcome outcome = l5_band::run_edges(host, config, tape);
                CHECK(outcome.completed);
                CHECK(outcome.unordered == 0);
                if (failures) {
                    describe(config);
                    if (!outcome.error.empty()) std::fprintf(stderr, "  error: %s\n", outcome.error.c_str());
                    return;
                }
                ++runs;
                trades += outcome.trades;
                applied += outcome.applied;
                replaced += outcome.replaced;
                accepted += outcome.accepted;
            }
        }
    }
    std::printf("edge books: %ld configurations, %ld requests accepted, %ld replaced, "
                "%ld fills applied, %ld trades\n", runs, accepted, replaced, applied, trades);
    // The books must trade and churn, or the comparison is vacuous.
    CHECK(trades > 1000);
    CHECK(applied > 2000);
    CHECK(replaced > 1000);
}

}  // namespace

int main() {
    edge_books_agree_with_their_events();
    std::printf("%d checks\n", checks);
    if (failures == 0) std::printf("test_native_match_band_precheck: ok\n");
    return failures == 0 ? 0 : 1;
}
