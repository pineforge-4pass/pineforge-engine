// Native-route twin for the observable derived-order literals in
// test_live_order_derived. It deliberately reads only the public C projection.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

using namespace pineforge;

namespace {
int failures = 0;
#define CHECK(expression) do { if (!(expression)) { \
    std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #expression); ++failures; } } while (false)

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
Bar flat(double price, std::int64_t timestamp) { return {price, price, price, price, 1, timestamp}; }
bool near(double left, double right) { return std::abs(left - right) < 1e-9; }

class DerivedProbe final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("L", true, kNaN, kNaN, 2.0);
            strategy_exit("x", "L", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0, "",
                          kNaN, "", 300.0, 200.0);
            int waiting = 0;
            const int count = strategy_pending_orders_len(this);
            for (int i = 0; i < count; ++i) {
                pf_pending_order_v1_t row{};
                CHECK(strategy_pending_order_get(this, i, &row, sizeof row) == 0);
                if (std::strcmp(row.id, "x") != 0) continue;
                ++waiting;
                CHECK(std::strcmp(row.from_entry, "L") == 0);
                CHECK(strategy_pending_order_level_resolved(this, i) == 0);
                CHECK(near(row.profit_ticks, 300.0) && near(row.loss_ticks, 200.0));
                CHECK(std::isnan(row.limit_price) && std::isnan(row.stop_price));
            }
            // Derived from the general path (no special case); no TradingView reading; probe P-LL-tick-bracket filed
            CHECK(waiting == 1);
        }
    }
};
}

int main() {
    const std::vector<Bar> bars = {flat(100, 0), flat(100, 60'000)};
    DerivedProbe probe;
    probe.set_syminfo_mintick(0.01);
    probe.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(probe.last_error().empty());
    // expectation corrected: 1 -> 2, because the waiting instruction now has
    // two working orders (derived from rule 11). Rule 12a prices both from L.
    CHECK(strategy_pending_orders_len(&probe) == 2);
    double stops[2]{kNaN, kNaN}, limits[2]{kNaN, kNaN};
    for (int i = 0; i < 2; ++i) {
        pf_pending_order_v1_t row{};
        CHECK(strategy_pending_order_get(&probe, i, &row, sizeof row) == 0);
        CHECK(std::strcmp(row.id, "x") == 0 && std::strcmp(row.from_entry, "L") == 0);
        CHECK(strategy_pending_order_level_resolved(&probe, i) == 1);
        double trail = kNaN;
        CHECK(strategy_pending_order_effective_levels(&probe, i, &stops[i], &limits[i], &trail) == 0);
        CHECK(std::isnan(trail));
    }
    const int stop = std::isfinite(stops[0]) ? 0 : 1;
    CHECK(near(stops[stop], 98.0) && std::isnan(limits[stop]));
    CHECK(near(limits[1 - stop], 103.0) && std::isnan(stops[1 - stop]));
    std::printf("native live-order-derived twin: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
