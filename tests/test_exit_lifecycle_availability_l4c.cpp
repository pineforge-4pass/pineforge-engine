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
int failed = 0;

#define CHECK(x) do { ++checks; if (!(x)) { ++failed; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)

constexpr double na = std::numeric_limits<double>::quiet_NaN();

class PublicRoute final : public pineforge::source::PineStrategyHost {
public:
    PublicRoute() {
        initial_capital_ = 100000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        margin_long_ = margin_short_ = 0.0;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", true, na, na, 1.0);
        if (bar_index_ == 1) {
            strategy_exit("X", "E", na, 95.0);
            const auto& view = pending_intent_view();
            snapshot.resize(view.size());
            for (int i = 0; i < view.size(); ++i)
                CHECK(view.copy_v1(i, &snapshot[i]) == 0);
        }
    }

    std::vector<pf_pending_order_v1_t> snapshot;
};

void public_route_contract() {
    PublicRoute host;
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 0},
        {100, 100, 100, 100, 1, 60000},
        {100, 101, 94, 96, 1, 120000},
    };
    host.run(bars, 3);
    CHECK(host.last_error().empty());
    CHECK(host.snapshot.size() == 1);
    if (host.snapshot.size() == 1) {
        const auto& pending = host.snapshot.front();
        CHECK(std::string_view(pending.id) == "X");
        CHECK(std::string_view(pending.from_entry) == "E");
        CHECK(pending.type == static_cast<int>(pineforge::source::L4cOrderType::EXIT));
        CHECK(std::abs(pending.stop_price - 95.0) < 1e-9);
    }
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) {
        const auto& trade = host.get_trade(0);
        CHECK(trade.exit_id == "X");
        CHECK(std::abs(trade.exit_price - 95.0) < 1e-9);
    }
}

} // namespace

int main() {
    public_route_contract();
    std::printf("exit lifecycle availability: %d checks, %d failures\n", checks, failed);
    return failed == 0 ? 0 : 1;
}
