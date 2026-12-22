#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using namespace pineforge::source;

class FeeHost : public PineStrategyHost {
public:
    FeeHost(CommissionType kind, double fee, std::initializer_list<double> entries)
        : sizes(entries) {
        PineStrategyConfig config;
        config.pyramiding = static_cast<int>(sizes.size());
        config.commission_type = static_cast<int>(kind);
        config.commission_value = fee;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        constexpr double market = std::numeric_limits<double>::quiet_NaN();
        if (next < sizes.size())
            strategy_entry("entry", true, market, market, sizes[next]);
        else if (next == sizes.size())
            strategy_close_all();
        ++next;
    }

    std::vector<double> sizes;
    std::size_t next = 0;
};

int failures = 0;

void check(const char* name, FeeHost& host, double expected_net = std::numeric_limits<double>::quiet_NaN()) {
    pf_strategy_t handle = static_cast<BacktestEngine*>(&host);
    std::vector<pf_bar_t> bars(host.sizes.size() + 2);
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double price = i + 1 == bars.size() ? 100.0 : 1.0;
        auto& bar = bars[i];
        bar.timestamp = 1736121600000LL + i * 60000LL;
        bar.open = bar.high = bar.low = bar.close = price;
        bar.volume = 1.0;
    }
    int rc = strategy_stream_begin(handle, bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (!rc) rc = strategy_stream_end(handle, 0);
    ReportC report{};
    if (!rc) host.fill_report(&report);
    const std::string actual = strategy_get_last_error_code(handle);
    const std::string args = strategy_get_last_error_args(handle);
    const std::string message = host.last_error();
    const bool match = rc == 0 && strategy_last_run_status(handle) == 0 && actual.empty()
        && host.next == bars.size() && report.trades_len == static_cast<int>(host.sizes.size())
        && (std::isnan(expected_net) ? std::isnan(report.net_profit) : report.net_profit == expected_net);
    BacktestEngine::free_report(&report);
    if (!match) {
        std::fprintf(stderr, "FAIL %s: rc=%d code=%s args=%s message=%s\n",
                     name, rc, actual.c_str(), args.c_str(), message.c_str());
        ++failures;
    }
}

} // namespace

int main() {
    // Outstanding fees of 1e308 + 1e308 overflow before the closing fill.
    FeeHost outstanding(CommissionType::CASH_PER_CONTRACT, 1e308, {1, 1});
    check("outstanding fees", outstanding);

    // At 1 each entry pays 1e306. At 100 only the closing ticket overflows: 2 * 1e308.
    FeeHost closing(CommissionType::PERCENT, 1e308, {1, 1});
    check("closing ticket", closing);

    // At 100 the closing ticket is the largest double. Adding the two smaller
    // shares to the first rounds up twice, overflowing on the last addition.
    FeeHost shares(CommissionType::PERCENT, std::numeric_limits<double>::max() / 11, {9, 1, 1});
    check("closing fee sum", shares);

    // Two moves from 1 to 100 less four charges of 1 give 194.
    FeeHost finite(CommissionType::CASH_PER_CONTRACT, 1.0, {1, 1});
    check("finite close", finite, 194.0);

    // Two contracts at 1e308 each overflow on the opening fill.
    FeeHost opening(CommissionType::CASH_PER_CONTRACT, 1e308, {2});
    check("opening ticket", opening);
    return failures ? 1 : 0;
}
