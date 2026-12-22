#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000;
constexpr Stamp saturday = 1'893'542'400'000 + 3 * 24 * hour;  // 2030-01-05 UTC

struct Reader final : source::PineStrategyHost {
    int count = 0;
    Stamp at = 0, open = 0, close = 0;
    bool market = false, trades = false;

    void on_source_bar(const Bar& bar) override {
        ++count;
        at = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        open = pine_time(at, "D", "", "", session_timeframe(), tz, hours);
        close = pine_time_close(at, "D", "", "", session_timeframe(), tz, hours);
        market = session_in_market(hours, tz, at);
        trades = session_trades_at(hours, tz, at);
    }
};
}  // namespace

int main() {
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("0930-1600:23456");
    const int rc = strategy_add_syminfo_session_correction(
        static_cast<pineforge::BacktestEngine*>(&reader), 20300105, "1100-1400");
    if (rc != 0) {
        std::cerr << "NOT COMPARED: expected correction result 0, got " << rc << '\n';
        return 1;
    }
    pineforge::Bar bar{32, 32, 32, 32, 1, saturday + 12 * hour};
    reader.run(&bar, 1, "30", "30");
    if (reader.last_run_status() || !reader.last_error().empty()
        || reader.count != 1 || reader.at != bar.timestamp) {
        std::cerr << "NOT COMPARED: expected status 0, no error, 1 bar at " << bar.timestamp
                  << "; got " << reader.last_run_status() << ", '" << reader.last_error()
                  << "', " << reader.count << " bars at " << reader.at << '\n';
        return 1;
    }

    // Rule: each day keeps its own dated entry, and session.ismarket reads the
    // recurring hours only, which hold no Saturday; made-up dates and prices
    constexpr Stamp open = saturday + 11 * hour, close = saturday + 14 * hour;
    if (reader.open != open || reader.close != close || reader.market || !reader.trades) {
        std::cerr << "FAIL: expected open/close/market/trades " << open << '/' << close
                  << "/0/1, got "<< reader.open << '/' << reader.close << '/'
                  << reader.market << '/' << reader.trades << '\n';
        return 1;
    }
    return 0;
}
