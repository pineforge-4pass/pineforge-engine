#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

using namespace pineforge;
using namespace pineforge::exit_legs;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)
const double nan = std::numeric_limits<double>::quiet_NaN();

Action action(const Lifecycle& state, std::uint64_t event, int bar, Operation op) {
    return {state.target(), state.revision(), {event, bar, Domain::Ordinary,
            Phase::Observation}, std::move(op)};
}

void lifecycle_replacement_contract() {
    Lifecycle state;
    state.attach(50, 7);
    state.set_stop_price(95);
    CHECK(state.target().incarnation == 50 && state.prices().stop_price == 95);
    CHECK(state.apply(state.target(), action(state, 1, 0,
        Suspend{{Leg::Stop, Leg::Limit}, {}, {}, {}})) == Result::Applied);
    CHECK(state.dormant());
    CHECK(state.apply(state.target(), action(state, 2, 1,
        Restore{{Leg::Stop, Leg::Limit}})) == Result::Applied);
    CHECK(!state.dormant());
    const auto staged = action(state, 3, 2,
        StageReplacement{{49, state.definition(50), {{2, 1, Domain::Ordinary,
            Phase::Observation}, {}, 0}}});
    CHECK(state.apply(state.target(), staged) == Result::Applied);
    CHECK(state.pending_replacement());
    CHECK(state.release_barrier().has_value());
    const auto completed = action(state, 4, 2,
        CompleteBarrier{{3, 2, Domain::Ordinary, Phase::Observation}, state.release_barrier()});
    CHECK(state.apply(state.target(), completed) == Result::Applied);
    CHECK(!state.pending_replacement() && state.last_action().has_value());
}

class Route final : public pineforge::source::PineStrategyHost {
public:
    Route() {
        initial_capital_ = 100000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        margin_long_ = margin_short_ = 0.0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", true, nan, nan, 1.0);
        if (bar_index_ == 1) {
            strategy_exit("X", "E", nan, 96.0);
            strategy_exit("X", "E", nan, 95.0);
            // A standing stop has no placement incarnation. Read it before the next bar.
            const auto& view = pending_intent_view();
            const int count = view.size();
            pending.resize(count);
            for (int i = 0; i < count; ++i)
                CHECK(view.copy_v1(i, &pending[i]) == 0);
        }
    }
    std::vector<pf_pending_order_v1_t> pending;
};

void public_reissue_contract() {
    Route route;
    const Bar bars[] = {
        {100,100,100,100,1,0}, {100,100,100,100,1,60000},
        {100,101,94,96,1,120000},
    };
    route.run(bars, 3);
    CHECK(route.last_error().empty());
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-stop-reissue filed
    CHECK(route.pending.size() == 1);
    if (route.pending.size() == 1) {
        const auto& row = route.pending.front();
        CHECK(std::string_view(row.id) == "X" && std::string_view(row.from_entry) == "E");
        CHECK(!row.dormant_reissue_pending);
        CHECK(std::abs(row.stop_price - 95.0) < 1e-9);
    }
    CHECK(route.trade_count() == 1);
    if (route.trade_count() == 1) {
        CHECK(route.get_trade(0).exit_id == "X");
        CHECK(std::abs(route.get_trade(0).exit_price - 95.0) < 1e-9);
    }
}
void replacement_prices_and_release() {
    Lifecycle old;
    old.attach(1, 1);
    old.set_stop_price(95);
    Lifecycle next;
    next.attach(2, 1);
    next.set_stop_price(90);
    const Frame frame{1, 0, Domain::Ordinary, Phase::Observation};
    const auto stage = StageReplacement{{1, old.definition(1), {frame, {}, 0}}};
    CHECK(next.apply(next.target(), action(next, 1, 0, stage)) == Result::Applied);
    // Recorded on TradingView (PBX reading). Staging alone does not suspend a leg.
    CHECK(next.available(Leg::Trail, 0));

    auto copy = next;
    copy.fork(3, 1);
    // Derived from rule 11 and rule 16 (machine play); no TradingView reading
    CHECK(std::isnan(copy.original_stop()) && copy.prices().stop_price == 90);
    CHECK(next.apply(next.target(), action(next, 2, 0, CancelDeferredActivation{}))
          == Result::Applied);
    // Derived from rule 8 and rule 11 (machine play); no TradingView reading
    CHECK(std::isnan(next.original_stop()) && !next.pending_replacement());

    CHECK(next.apply(next.target(), action(next, 3, 1,
        Suspend{{Leg::Stop}, {}, {}, {Leg::Trail}})) == Result::Applied);
    CHECK(next.apply(next.target(), action(next, 4, 1, stage)) == Result::Applied);
    const Frame completed{5, 1, Domain::Ordinary, Phase::Observation};
    CHECK(next.apply(next.target(), action(next, 5, 1,
        CompleteBarrier{completed, next.release_barrier()})) == Result::Applied);
    // Derived from rule 10 and rule 11 (machine play); no TradingView reading
    CHECK(next.available(Leg::Stop, 1) && next.retired(Leg::Trail));
    CHECK(next.generation(Leg::Limit) == 1);
}
} // namespace

int main() {
    lifecycle_replacement_contract();
    replacement_prices_and_release();
    public_reissue_contract();
    std::printf("exit lifecycle integration: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
