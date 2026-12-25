// SPDX-License-Identifier: Apache-2.0
// A script whose account is in the chart's own currency takes no exchange rate, whatever
// the host has supplied. What was supplied waits for a run that needs it.
#include "native_current_fixture.hpp"

#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstring>

using namespace r4_test;

// This module's script declares an account in dollars.
extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }
extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char*, std::size_t) {
    static constexpr char text[] =
        R"({"declarations":{"currency":"currency.USD"},"unresolved":[],"version":1})";
    *required = sizeof text;
    if (!json || capacity < sizeof text) return PF_SETTINGS_BUFFER_TOO_SMALL;
    std::memcpy(json, text, sizeof text);
    return PF_SETTINGS_OK;
}

namespace {
struct Script final : source::PineStrategyHost {
    Script() {
        attach_pine_execution_adapter();
        configure_pine_strategy({});
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("open", true);
    }
    // One unit is bought at 100. The last price is 110.
    double play(const char* chart) {
        set_syminfo_string("currency", chart);
        std::vector<Bar> bars;
        for (double p : {100., 100., 110.})
            bars.push_back({p, p, p, p, 1, T + std::int64_t(bars.size()) * 60000});
        run(bars.data(), int(bars.size()));
        CHECK(last_error().empty() && last_run_status() == 0);
        return money();
    }
    double money() const { return open_trade_profit(0); }
};

void one_rate() {
    Script s;
    s.set_account_currency_fx_scalar(3);
    near(s.play("USD"), 10);
    // A new rate is for the next run. The one that has ended keeps its money.
    s.set_account_currency_fx_scalar(4);
    near(s.money(), 10);
    near(s.play("EUR"), 40);
    near(s.play("USD"), 10);
    near(s.play("EUR"), 40);
}

void curve() {
    Script s;
    const std::int64_t from = T;
    const double rate = 5;
    CHECK(s.set_account_currency_fx_series(&from, &rate, 1));
    near(s.play("USD"), 10);
    near(s.play("EUR"), 50);
    near(s.play("USD"), 10);
    CHECK(s.set_account_currency_fx_series(nullptr, nullptr, 0));
    near(s.play("EUR"), 10);
}

// Rates handed in by the names of two currencies come behind a rate without names. A run
// that left that one aside doesn't hide them from the next.
void named_pair() {
    Script s;
    const std::int64_t from = T;
    const double rate = 5;
    s.set_account_currency_fx_scalar(3);
    near(s.play("USD"), 10);
    CHECK(!s.set_account_currency_fx_scalar(std::numeric_limits<double>::quiet_NaN()));
    CHECK(s.set_currency_rate_series("EUR", "USD", &from, &rate, 1));
    near(s.play("EUR"), 50);
    near(s.play("USD"), 10);
    near(s.play("EUR"), 50);
}

// Two runs with the same trades differ in what the next one finds.
void state_hash() {
    Script a, b;
    a.set_account_currency_fx_scalar(3);
    b.set_account_currency_fx_scalar(4);
    near(a.play("USD"), 10);
    near(b.play("USD"), 10);
    CHECK(a.broker_state_hash() != b.broker_state_hash());
}
} // namespace

int main() {
    test("one rate", one_rate);
    test("a curve", curve);
    test("a named pair", named_pair);
    test("the state's hash", state_hash);
    return failures == 0 ? 0 : 1;
}
