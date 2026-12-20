// C hosts use the kernel's fill admission. Only a host that supplies
// lot excursions needs to observe the closing rows of a settlement preview.
#include "native_c_table_fixture.hpp"
#include "native_run_outcome_compare.hpp"

int main() {
    outcome_compare::Tally tally;
    for (std::uint64_t seed = 83001; seed < 83011; ++seed) {
        k3_book::BookConfig config;
        config.seed = seed;
        config.bars = 120;
        const auto tape = k3_book::make_tape(config);
        for (const bool excursions : {false, true}) {
            c_table::Hooks hooks;
            hooks.lot_excursion = excursions;
            const auto out = c_table::run(tape, seed, hooks);
            OUTCOME_CHECK(tally, out.rc == PF_NATIVE_OK && out.completed);
            OUTCOME_CHECK(tally, out.applied > 0 && out.trades > 0);
            OUTCOME_CHECK(tally, excursions ? out.previews > 0 : out.previews == 0);
            OUTCOME_CHECK(tally, excursions ? out.excursions > 0 : out.excursions == 0);
            if (tally.failures) {
                std::fprintf(stderr, "  seed=%llu excursions=%d rc=%d\n",
                             static_cast<unsigned long long>(seed), excursions, out.rc);
                return 1;
            }
        }
    }
    return tally.failures ? 1 : 0;
}
