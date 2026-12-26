// L4e H07: a full source close must resolve against the live selected cohort,
// so repeated percent-of-equity round trips do not leave an unrepresentable
// binary64 dust lot for the next entry.
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;
#define CHECK(expr) do {                                                        \
    ++checks;                                                                   \
    if (!(expr)) {                                                              \
        ++failures;                                                             \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);         \
    }                                                                           \
} while (0)

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

class PercentRoundTrip final : public source::PineStrategyHost {
public:
    PercentRoundTrip() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 99.0;
        config.pyramiding = 0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const int phase = pine_bar_index() % 5;
        if (phase == 0) {
            strategy_entry("E", true, kNaN, kNaN, kNaN, "auto-sized");
        } else if (phase == 2 && signed_position_size() != 0.0) {
            strategy_close("E", "full source close");
        }
    }
};

} // namespace

int main() {
    PercentRoundTrip probe;
    // 24 round trips of five prices each: the entry is called at the first one
    // and fills at the second, the full close is called at the third and fills
    // at the fourth. Every entry takes 99 percent of the equity then held.
    // The remainder: as doubles, everything bought so far less everything sold
    // so far is no longer the size of the lot that is held, because the two
    // running sums lose its last bits. A close of that difference would leave a
    // lot of the remainder in the way of the next entry. The prices are made up.
    // expectation corrected: the prices of the old round trips -> those below,
    // because the prices are made up.
    const std::array<std::array<double, 5>, 24> trips{{
        {{120.10, 120.20, 121.30, 121.05, 120.60}},
        {{133.40, 133.30, 132.10, 132.70, 133.90}},
        {{147.30, 147.30, 148.90, 148.20, 147.70}},
        {{151.70, 151.90, 150.30, 149.80, 150.60}},
        {{168.90, 168.70, 170.10, 171.40, 170.30}},
        {{182.60, 182.60, 181.20, 180.70, 181.90}},
        {{196.30, 196.10, 197.80, 198.60, 197.20}},
        {{213.90, 214.30, 212.60, 211.70, 213.10}},
        {{227.70, 227.40, 229.30, 230.20, 228.60}},
        {{241.10, 241.10, 239.80, 238.30, 240.70}},
        {{256.30, 256.70, 258.10, 257.60, 259.40}},
        {{238.90, 238.60, 237.10, 236.30, 237.90}},
        {{219.70, 219.90, 221.30, 222.10, 220.70}},
        {{203.30, 203.30, 201.70, 202.30, 204.10}},
        {{187.90, 187.60, 189.10, 190.30, 188.70}},
        {{174.10, 174.30, 172.90, 171.70, 173.30}},
        {{163.70, 163.40, 164.90, 165.30, 164.30}},
        {{152.90, 152.90, 151.30, 150.70, 151.90}},
        {{141.30, 141.70, 142.90, 143.30, 142.10}},
        {{129.70, 129.40, 128.30, 127.90, 128.90}},
        {{118.30, 118.30, 119.70, 120.30, 119.10}},
        {{109.90, 110.30, 108.70, 107.90, 109.30}},
        {{123.70, 123.40, 124.90, 125.30, 124.10}},
        {{137.30, 137.90, 136.70, 136.10, 137.10}},
    }};
    std::vector<Bar> bars;
    bars.reserve(trips.size() * trips.front().size());
    std::int64_t timestamp = 900000LL;
    for (const auto& cycle : trips) {
        for (const double price : cycle) {
            bars.push_back({price, price, price, price, 1.0, timestamp});
            timestamp += 900000LL;
        }
    }
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(probe.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(probe.trade_count() == 24);
    CHECK(probe.physical_position().signed_units == 0.0);
    int remainders = 0;
    double bought = 0.0, sold = 0.0;
    for (int index = 0; index < probe.trade_count(); ++index) {
        const Trade& row = probe.get_trade(index);
        CHECK(std::isfinite(row.qty) && row.qty > 0.0);
        CHECK(row.entry_incarnation != 0);
        bought += row.qty;
        if (bought - sold != row.qty) ++remainders;
        sold += row.qty;
    }
    CHECK(remainders > 0);  // the prices bring what the test is about
    std::printf("L4e H07 source-full-close twin: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
