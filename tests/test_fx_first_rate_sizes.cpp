/*
 * The size of an order of 10 percent of the equity, before the first rate of
 * an account in another currency and after each later one.
 *
 * Recorded on TradingView: where each of the three runs begins, when its
 * sessions open, and the bars with a new rate. The ends of the sessions in
 * Asia, the prices and the rates are made up.
 *
 * The curve holds one point for each daily bar of the currency pair that began
 * at or after the run's first bar, at the time that bar ends. Until the first
 * point the rate counts as 1. A point counts from the next bar that opens.
 *
 * The price stays at 100, so the equity stays at 10000 and a size is
 *   10000 * 10 % / (100 * rate) = 10 / rate units:
 *   10 at 1, 8 at 1.25, 5 at 2, 4 at 2.5 and 2.5 at 4.
 */

#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"
#include "fx_chart_bar_factor_fixture.hpp"

using namespace pineforge;
using namespace fx_rows;

namespace {

// Turns the position on every bar, so closed trade i has the size of the order
// sent on bar i.
class Host : public pineforge::source::PineStrategyHost {
public:
    Host() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 10.0;
        commission_value_ = 0.0;
        margin_long_ = 100.0;
        margin_short_ = 100.0;
        qty_step_ = 0.0001;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const bool is_long = calcs_++ % 2 == 0;
        strategy_entry(is_long ? "L" : "S", is_long);
    }

private:
    int calcs_ = 0;
};

// Minutes since 1970 of a UTC time in January 2026. The 1st is day 20454.
constexpr std::int64_t at(int day, int hour, int minute = 0) {
    return ((20453LL + day) * 24 + hour) * 60 + minute;
}

struct Step {
    std::int64_t minute;
    double value;
};

template <class Open>
std::vector<Bar> chart(std::int64_t first, std::int64_t last, int step, Open is_open) {
    std::vector<Bar> bars;
    for (auto minute = first; minute <= last; minute += step)
        if (is_open(minute)) bars.push_back(flat_at(minute, 100.0));
    return bars;
}

void check_sizes(const char* name, const std::string& timeframe, const std::vector<Bar>& bars,
                 const std::vector<Step>& curve, const std::vector<Step>& expected,
                 const char* chart_currency = "GBP") {
    std::printf("-- %s\n", name);
    std::vector<std::int64_t> times;
    std::vector<double> rates;
    for (const auto& point : curve) {
        times.push_back(point.minute * kMinute);
        rates.push_back(point.value);
    }
    Host host;
    BacktestEngine* handle = &host;
    FX_CHECK(strategy_set_syminfo_string(handle, "currency", chart_currency) == 0);
    FX_CHECK(host.set_account_currency_fx_series(times.data(), rates.data(),
                                                 static_cast<int>(times.size())));
    const int count = static_cast<int>(bars.size());
    try {
        host.run(bars.data(), count, timeframe, timeframe, 0);
    } catch (const std::exception& e) {
        std::printf("  run threw: %s\n", e.what());
        FX_CHECK(false);
    }
    require_completed(host);
    // The order of the last bar never fills, and the one before it stays open.
    FX_CHECK(host.trade_count() == count - 2);
    if (host.trade_count() != count - 2) return;

    std::vector<Step> found;
    for (int i = 0; i < count - 2; ++i) {
        const double units = host.get_trade(i).qty;
        if (found.empty() || units != found.back().value)
            found.push_back({bars[i].timestamp / kMinute, units});
    }
    FX_CHECK(found.size() == expected.size());
    for (std::size_t i = 0; i < found.size() && i < expected.size(); ++i) {
        FX_CHECK(found[i].minute == expected[i].minute);
        near("units", found[i].value, expected[i].value);
    }
}

// The run and the pair's day both begin at midnight UTC. That day ends 96 bars later.
void around_the_clock(const char* name, const std::vector<Step>& expected,
                      const char* chart_currency = "GBP") {
    check_sizes(name, "15", chart(at(6, 0), at(8, 1), 15, [](std::int64_t) { return true; }),
                {{at(7, 0), 1.25}, {at(8, 0), 2.0}}, expected, chart_currency);
}

// Day session 09:15 to 16:30 and evening session 17:15 to 03:00, eight hours
// ahead of UTC, from Thursday the 8th at 09:15. The pair's day ends at 17:00 in
// New York, 22:00 UTC. Friday's is the first that began after the run did, and
// no bar opens between its end and Monday at 09:15.
void sessions_in_asia() {
    const auto is_open = [](std::int64_t minute) {
        const auto clock = minute % 1440;
        const bool weekend = minute >= at(10, 0) && minute < at(12, 0);
        return !weekend && ((clock >= 75 && clock < 510) || (clock >= 555 && clock < 1140));
    };
    check_sizes("day and evening session in Asia", "15",
                chart(at(8, 1, 15), at(14, 2), 15, is_open),
                {{at(9, 22), 1.25}, {at(12, 22), 2.0}, {at(13, 22), 2.5}},
                {{at(8, 1, 15), 10.0},     // Thursday 09:15
                 {at(12, 1, 15), 8.0},     // Monday 09:15
                 {at(13, 1, 15), 5.0},     // Tuesday 09:15
                 {at(14, 1, 15), 4.0}});   // Wednesday 09:15
}

// 18:00 to 17:00 New York, five hours behind UTC, from Tuesday the 6th at 19:00.
// The pair's day ends at 17:00 there. Wednesday's began two hours before the run.
void session_in_new_york() {
    const auto is_open = [](std::int64_t minute) {
        const bool weekend = minute >= at(9, 22) && minute < at(11, 23);
        return !weekend && minute % 1440 != 22 * 60;
    };
    check_sizes("18:00 to 17:00 New York", "60", chart(at(7, 0), at(14, 2), 60, is_open),
                {{at(8, 22), 1.25}, {at(9, 22), 2.0}, {at(12, 22), 2.5}, {at(13, 22), 4.0}},
                {{at(7, 0), 10.0},      // Tuesday 19:00
                 {at(8, 23), 8.0},      // Thursday 18:00
                 {at(11, 23), 5.0},     // Sunday 18:00
                 {at(12, 23), 4.0},     // Monday 18:00
                 {at(13, 23), 2.5}});   // Tuesday 18:00
}

const char* declared_account = "currency.EUR";

}  // namespace

// The account's currency, as a compiled script declares it.
extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char* error,
                                             std::size_t length) {
    return pineforge::checked_settings::boundary(error, length, [&] {
        pineforge::checked_settings::receipt(
            std::string(R"({"declarations":{"currency":")") + declared_account
                + R"("},"unresolved":[],"version":1})",
            json, capacity, required);
    });
}

int main() {
    around_the_clock("around the clock",
                     {{at(6, 0), 10.0}, {at(7, 0), 8.0}, {at(8, 0), 5.0}});
    sessions_in_asia();
    session_in_new_york();
    around_the_clock("the account in the chart's currency reads no rate", {{at(6, 0), 10.0}}, "EUR");
    declared_account = "EUR";  // strategy(currency = "EUR") names the same currency.
    around_the_clock("nor does one that is named as a plain text", {{at(6, 0), 10.0}}, "EUR");
    return finish("sizes around the first account rate");
}
