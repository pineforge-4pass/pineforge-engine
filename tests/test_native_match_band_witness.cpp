// Six books place orders at the edges of the next bars. Check the trades,
// fill and activation prices, event order and command counts, and follow
// each lot, at every calculation and behind the run, through just the part
// of the path it lived through.
#include "native_match_band_fixture.hpp"
#include "lot_extremes.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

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

struct Pin {
    int trades;
    std::uint64_t trades_digest;
    unsigned long events;
    std::uint64_t events_digest;
    long accepted;
    long replaced;
    long applied;
};

BookConfig scenario(int index) {
    BookConfig config;
    switch (index) {
    case 0:
        config.seed = 11; config.live = 6; config.bars = 120;
        config.path = Path::None;
        break;
    case 1:
        config.seed = 22; config.live = 12; config.bars = 90;
        config.path = Path::Synthesized; config.calc_on_fills = true;
        break;
    case 2:
        config.seed = 33; config.live = 20; config.bars = 70;
        config.path = Path::Lower; config.quantize = true;
        break;
    case 3:
        config.seed = 44; config.live = 40; config.bars = 50;
        config.path = Path::None; config.calc_on_fills = true; config.quantize = true;
        break;
    case 4:
        config.seed = 55; config.live = 9; config.bars = 100;
        config.path = Path::Synthesized; config.quantize = true;
        break;
    default:
        config.seed = 66; config.live = 60; config.bars = 40;
        config.path = Path::Lower;
        break;
    }
    return config;
}

constexpr int kScenarios = 6;

// expectation corrected (kPins, 6 of 6 rows), because the engine that wrote them made other trades
// than 1.16.0. The second and the fifth book have 1.16.0's trades again, the first has all but one
// price. In the first, fourth and sixth an order that comes into being on a bar's way also trades
// where another order has just traded; 1.16.0 passed it by until the next corner. In the third a
// trail with a distance of zero trades at its best price; 1.16.0 gave it the price of the order
// before it (CHANGELOG.md).
const Pin kPins[kScenarios] = {
    {282, 0xa2d83b80de4efbd2ull, 2649, 0x2db1fc95587df838ull, 545, 182, 381},
    {228, 0x41ed3cd6464ccec4ull, 3140, 0x5f496f2dde9b321dull, 719, 490, 308},
    {408, 0x6d0f3d684fcc09ebull, 3272, 0xcf6c20be6109bef4ull, 819, 141, 532},
    {456, 0x56630f70ed268f44ull, 6009, 0x1e95aab8eeffdbf4ull, 1592, 864, 636},
    {274, 0xc018a4493f223c35ull, 2768, 0xed7b7d6a4a586c17ull, 632, 175, 396},
    {567, 0xf37f5aa632315ddaull, 4138, 0x26fabe58f0cae29full, 1137, 130, 734},
};

namespace no = pineforge::native_order;
using Labels = std::vector<std::string>;

class QueueHost final : public pineforge::NativeStrategyHost {
public:
    Labels placed, triggered, replaced;

    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {
        const no::Transact buy{1.0};
        if (!b_) {
            submit({buy, "A", "", no::StopLimit{105, 95}});
            b_ = submit({buy, "B", "", no::Limit{90}}).handle;
            submit({buy, "C", "", no::Limit{85}});
            placed = labels();
            return;
        }
        triggered = labels();
        replace(*b_, {buy, "B", "", no::Limit{89}});
        replaced = labels();
    }

private:
    std::optional<no::RequestHandle> b_;

    Labels labels() const {
        Labels result;
        for (const auto& row : native_working_requests())
            result.push_back(row.definition->request.label);
        return result;
    }
};

void only_replacing_moves_an_order_to_the_back() {
    QueueHost host;
    const auto setup = host.configure_native(k3_book::make_spec({}, {}));
    CHECK(setup.status == pineforge::NativeSetupStatus::Applied);
    if (setup.status != pineforge::NativeSetupStatus::Applied) return;
    // The second bar reaches A's stop but stays above every buy limit.
    const pineforge::Bar bars[] = {
        {100, 100, 100, 100, 1, 1736121600000LL},
        {100, 106,  99, 104, 1, 1736121900000LL},
    };
    host.run(bars, 2);
    CHECK(host.native_state().kind == pineforge::NativeLifecycleKind::Completed);
    CHECK((host.placed == Labels{"A", "B", "C"}));
    // expectation corrected: B, C, A -> A, B, C and then C, A, B -> A, C, B, because an order
    // stands by "the number its command took" (RequestDefinition::priority in
    // include/pineforge/native_order.hpp), and meeting a stop is no command.
    CHECK((host.triggered == Labels{"A", "B", "C"}));
    CHECK((host.replaced == Labels{"A", "C", "B"}));
}

// Looks at the lots at every calculation, those on a fill included.
class LookingHost final : public l5_band::EdgeHost {
public:
    lot_extremes::NativeWalk walk;

    LookingHost(const BookConfig& config, const k3_book::Tape& tape, const std::string& run)
        : EdgeHost(config, tape), walk(run) {}

    void on_native_recalculate(const pineforge::Bar& bar, const pineforge::NativeDecisionContext& context,
                               pineforge::NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        walk.look(*this, reason != pineforge::NativeCalculationReason::OrderFill);
        EdgeHost::on_native_recalculate(bar, context, reason, cause);
    }
};

void check_edge_books() {
    for (int index = 0; index < kScenarios; ++index) {
        const BookConfig config = scenario(index);
        const k3_book::Tape tape = k3_book::make_tape(config);
        const std::string run = "scenario " + std::to_string(index);
        LookingHost host(config, tape, run);
        const Outcome outcome = l5_band::run_edges(host, config, tape);
        CHECK(outcome.completed);
        CHECK(outcome.error.empty());
        CHECK(outcome.unordered == 0);
        const Pin& pin = kPins[index];
        const int before = failures;
        CHECK(host.walk.look(host));
        CHECK(lot_extremes::NativeWalk(run + " afterwards").look(host));
        CHECK(outcome.trades == pin.trades);
        CHECK(outcome.trades_digest == pin.trades_digest);
        CHECK(outcome.events == pin.events);
        CHECK(outcome.events_digest == pin.events_digest);
        CHECK(outcome.accepted == pin.accepted);
        CHECK(outcome.replaced == pin.replaced);
        CHECK(outcome.applied == pin.applied);
        if (failures != before) {
            std::fprintf(stderr, "  scenario %d (seed %llu, %d live, path %s) moved\n", index,
                         static_cast<unsigned long long>(config.seed), config.live,
                         k3_book::path_name(config.path));
        }
    }
}

}  // namespace

int main() {
    only_replacing_moves_an_order_to_the_back();
    check_edge_books();
    std::printf("%d checks\n", checks);
    if (failures == 0) std::printf("test_native_match_band_witness: ok\n");
    return failures == 0 ? 0 : 1;
}
