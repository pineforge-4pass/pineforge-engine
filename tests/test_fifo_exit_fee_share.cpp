// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

struct Host final : source::PineStrategyHost {
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1);
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = 3;
        config.close_entries_rule_any = false;
        config.calc_on_order_fills = false;
        config.process_orders_on_close = false;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.3333333334;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        constexpr double missing = std::numeric_limits<double>::quiet_NaN();
        switch (pine_bar_index()) {
        case 0: strategy_entry("Z", true, missing, missing, 3); break;
        case 1: strategy_entry("A", true, missing, missing, 2); break;
        case 2: strategy_exit("global", "", 100, missing); break;
        }
    }
};

// A's child takes two units of Z: 2 * 0.3333333334 = 0.6666666668 either way.
// Z's child takes the last Z and both A units. At 100 its three-unit ticket
// rounds from 1.0000000002 to 1 at ten significant digits. The shares sum to
// 0.3333333333 + 0.6666666667 = 1; alone, 0.3333333334 + 0.6666666668 = 1.0000000002.
struct Row { const char* entry; double units, shared, alone; };
constexpr Row expected[] = {
    {"Z", 2, 0.6666666668, 0.6666666668},
    {"Z", 1, 0.3333333333, 0.3333333334},
    {"A", 2, 0.6666666667, 0.6666666668},
};
} // namespace

int main() {
    Host host;
    constexpr auto start = 1736121600000LL;
    Bar bars[4];
    for (int i = 0; i < 4; ++i)
        bars[i] = {99, 99.25, 98.75, 99, 1, start + i * 60000};
    bars[3].high = 101;
    host.run(bars, 4, "1", "1");

    const int count = host.trade_count();
    bool shape = host.last_run_status() == 0 && host.last_error().empty() && count == 3;
    for (int i = 0; i < count; ++i) {
        const auto row = host.get_trade(i);
        if (i >= 3 || row.entry_id != expected[i].entry || row.qty != expected[i].units
            || row.exit_id != "global" || row.exit_price != 100) shape = false;
    }
    if (!shape) {
        std::printf("NOT COMPARED expected status=0 rows=3 Z:2 Z:1 A:2 global@100; got status=%d rows=%d error=%s\n",
                    host.last_run_status(), count, host.last_error().c_str());
        for (int i = 0; i < count; ++i) {
            const auto row = host.get_trade(i);
            std::printf("row=%d entry=%s units=%.17g exit=%s@%.17g exit_fee=%.17g\n",
                        i, row.entry_id.c_str(), row.qty, row.exit_id.c_str(), row.exit_price, row.exit_commission);
        }
        return 1;
    }
    bool failed = false;
    for (int i = 0; i < count; ++i) {
        const auto row = host.get_trade(i);
        const auto& want = expected[i];
        if (i > 0 && want.shared == want.alone) {
            std::printf("NOT COMPARED row=%d expected distinct Z fees; got shared=%.17g alone=%.17g\n",
                        i, want.shared, want.alone);
            return 1;
        }
        const bool shared = row.exit_commission == want.shared;
        const bool alone = row.exit_commission == want.alone;
        const char* match = shared ? (alone ? "both" : "shared") : (alone ? "alone" : "neither");
        std::printf("%srow=%d entry=%s units=%.17g exit_fee=%.10f shared=%.10f alone=%.10f match=%s\n",
                    shared ? "" : "FAIL ", i, want.entry, row.qty, row.exit_commission,
                    want.shared, want.alone, match);
        failed |= !shared;
    }
    return failed ? 1 : 0;
}
