#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>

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

void check(const char* name, FeeHost& host, const char* code, const char* field, const char* stage) {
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
    const std::string actual = strategy_get_last_error_code(handle);
    const std::string args = strategy_get_last_error_args(handle);
    const std::string message = host.last_error();
    const bool failed = *code != '\0';
    // include/pineforge/pineforge.h:850: "@return 0 on success, -1 on failure. Inspect #strategy_get_last_error."
    // include/pineforge/pineforge.h:1138: "1 = NOT_COMPLETED (failed/aborted run or void setter failure); -1 = NULL handle."
    bool match = rc == (failed ? -1 : 0) && strategy_last_run_status(handle) == failed && actual == code;
    if (field) {
        match = match && args.find(std::string("\"field\":\"") + field + "\"") != std::string::npos
                      && args.find(std::string("\"stage\":\"") + stage + "\"") != std::string::npos;
    }
    if (!match) {
        std::fprintf(stderr, "FAIL %s: rc=%d code=%s args=%s message=%s\n",
                     name, rc, actual.c_str(), args.c_str(), message.c_str());
        ++failures;
    }
}

void check_fee(FeeHost& host, const char* name, const char* fill) {
    // Ruling: "A fee that is not finite on any fill of the source order path fails
    // the run as engine_command_value_invalid with field "fee.commission" and stage
    // fee, on a closing fill as on an opening fill; never as engine_invariant."
    check(name, host, "engine_command_value_invalid", "fee.commission", "fee");
    const std::string submitted = host.next > host.sizes.size() ? "close" : "open";
    if (submitted != fill) {
        std::fprintf(stderr, "FAIL %s: last request was to %s\n", name, submitted.c_str());
        ++failures;
    }
}
} // namespace

int main() {
    // Ruling: "a source run that opens a position on fills whose fees are finite
    // and closes it with ONE close-only fill whose fee is not finite."
    // expectation corrected: fee.commission -> risk.equity, because 1e308 + 1e308
    // in outstanding fees makes the second entry's mark infinite before the close fills.
    FeeHost outstanding(CommissionType::CASH_PER_CONTRACT, 1e308, {1, 1});
    check("outstanding fees", outstanding, "engine_command_value_invalid", "risk.equity", "risk");

    // At 1 each entry pays 1e306. At 100 only the closing ticket overflows: 2 * 1e308.
    FeeHost closing(CommissionType::PERCENT, 1e308, {1, 1});
    check_fee(closing, "closing ticket", "close");

    // At 100 the closing ticket is the largest double. Adding the two smaller
    // shares to the first rounds up twice, overflowing on the last addition.
    FeeHost shares(CommissionType::PERCENT, std::numeric_limits<double>::max() / 11, {9, 1, 1});
    check_fee(shares, "closing fee sum", "close");

    // Ruling: "the same run with a fee per contract of 1: it completes without a run failure"
    // include/pineforge/pineforge.h:2026: the code is the empty string when the last run had no failure.
    FeeHost finite(CommissionType::CASH_PER_CONTRACT, 1.0, {1, 1});
    check("finite close", finite, "", nullptr, nullptr);

    // Ruling: "an opening fill whose fee is not finite (one entry of 2 contracts
    // at a fee per contract of 1e308)"
    FeeHost opening(CommissionType::CASH_PER_CONTRACT, 1e308, {2});
    check_fee(opening, "opening ticket", "open");
    return failures ? 1 : 0;
}
