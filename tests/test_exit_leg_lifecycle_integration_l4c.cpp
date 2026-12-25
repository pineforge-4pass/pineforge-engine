#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>
#include <vector>

using namespace pineforge;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)
const double nan = std::numeric_limits<double>::quiet_NaN();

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
} // namespace

int main() {
    public_reissue_contract();
    std::printf("exit lifecycle integration: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
