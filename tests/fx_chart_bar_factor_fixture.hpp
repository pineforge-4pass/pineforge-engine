#pragma once
// Shared pieces of the account-currency conversion rows: the check counters,
// the bar builder and the run wrappers. Each row is its own executable and
// owns its scenario; nothing here decides an expected value.
//
// Every row drives a source-layer host (PineStrategyHost) and installs its
// own synthetic rate series through set_account_currency_fx_series, the
// member the C ABI's strategy_set_account_currency_fx_series reaches. Step
// times are the row's own; nothing here knows a calendar, a currency or a
// market.
//
// Include after <pineforge/source/pine_strategy_host.hpp> and
// "oracle_fixture_config_shim.hpp", like the other source-layer rows.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>

namespace fx_rows {

inline int checks = 0;
inline int failures = 0;

#define FX_CHECK(expr)                                                         \
    do {                                                                       \
        ++fx_rows::checks;                                                     \
        if (!(expr)) {                                                         \
            ++fx_rows::failures;                                               \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
        }                                                                      \
    } while (0)

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kMinute = 60000;

inline pineforge::Bar bar_at(std::int64_t index, double open, double high, double low,
                             double close) {
    pineforge::Bar b;
    b.open = open;
    b.high = high;
    b.low = low;
    b.close = close;
    b.volume = 1.0;
    b.timestamp = index * kMinute;
    return b;
}

inline pineforge::Bar flat_at(std::int64_t index, double price) {
    return bar_at(index, price, price, price, price);
}

// Compares within a relative 1e-9 and prints both sides when it fails.
inline void near(const char* what, double actual, double expected) {
    const double scale = std::fabs(expected) > 1.0 ? std::fabs(expected) : 1.0;
    const bool ok = std::isfinite(actual) && std::fabs(actual - expected) <= 1e-9 * scale;
    if (!ok) std::printf("  %s: actual %.17g, expected %.17g\n", what, actual, expected);
    FX_CHECK(ok);
}

// The factor a closed row was booked at: its P&L over its raw price move
// times its quantity (no commission and point value 1 in every row).
inline double booked_factor(const pineforge::Trade& row) {
    const double move = row.is_long ? row.exit_price - row.entry_price
                                    : row.entry_price - row.exit_price;
    return row.pnl / (move * row.qty);
}

// Runs the host and records a thrown exception as a failure, so a refusal or
// an error is a red row and never a crash.
template <class Host>
void run_plain(Host& host, const std::vector<pineforge::Bar>& bars) {
    try {
        host.run(bars.data(), static_cast<int>(bars.size()));
    } catch (const std::exception& e) {
        std::printf("  run threw: %s\n", e.what());
        FX_CHECK(false);
    }
}

// The same on a magnified chart: one-minute child bars walked inside chart
// bars of `script_tf` minutes.
template <class Host>
void run_magnified(Host& host, const std::vector<pineforge::Bar>& bars,
                   const std::string& script_tf) {
    try {
        host.run(bars.data(), static_cast<int>(bars.size()), "1", script_tf, true, 4,
                 pineforge::MagnifierDistribution::ENDPOINTS);
    } catch (const std::exception& e) {
        std::printf("  run threw: %s\n", e.what());
        FX_CHECK(false);
    }
}

template <class Host>
void require_completed(const Host& host) {
    if (!host.last_error().empty()) std::printf("  last_error: %s\n", host.last_error().c_str());
    FX_CHECK(host.last_error().empty());
}

inline int finish(const char* row) {
    std::printf("%s: %d checks, %d failures\n", row, checks, failures);
    return failures ? 1 : 0;
}

}  // namespace fx_rows
