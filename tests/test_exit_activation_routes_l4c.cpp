#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"

#include <pineforge/compat/pine/exit_activation.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;
using namespace pineforge::compat::pine;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(value) do { ++checks; if (!(value)) { ++failures; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #value); } } while (0)
constexpr double na = std::numeric_limits<double>::quiet_NaN();

class Route final : public pineforge::source::PineStrategyHost {
public:
    Route(bool long_side, bool stop_leg) : long_side_(long_side), stop_leg_(stop_leg) {
        initial_capital_ = 100000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        margin_long_ = margin_short_ = 0.0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", long_side_, na, na, 1.0);
        if (bar_index_ == 1) {
            const double level = long_side_ == stop_leg_ ? 95.0 : 105.0;
            strategy_exit("X", "E", stop_leg_ ? na : level, stop_leg_ ? level : na);
            pending = l4c_pending_orders();
        }
    }
    bool long_side_;
    bool stop_leg_;
    std::vector<pineforge::source::L4cPendingOrder> pending;
};

void public_routes() {
    for (const bool long_side : {false, true}) {
        for (const bool stop_leg : {false, true}) {
            Route route(long_side, stop_leg);
            const Bar bars[] = {
                {100,100,100,100,1,0}, {100,100,100,100,1,60000},
                {100,106,94,100,1,120000},
            };
            route.run(bars, 3);
            CHECK(route.last_error().empty());
            CHECK(route.pending.size() == 1);
            if (route.pending.size() == 1) {
                CHECK(route.pending.front().id == "X");
                CHECK(route.pending.front().from_entry == "E");
                CHECK(route.pending.front().type == pineforge::source::L4cOrderType::EXIT);
            }
            CHECK(route.trade_count() == 1);
            if (route.trade_count() == 1) {
                const auto& trade = route.get_trade(0);
                CHECK(trade.exit_id == "X");
                CHECK(trade.is_long == long_side);
                CHECK(std::isfinite(trade.exit_price));
            }
        }
    }
}
} // namespace

int main() {
    public_routes();
    std::printf("native activation routes: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
