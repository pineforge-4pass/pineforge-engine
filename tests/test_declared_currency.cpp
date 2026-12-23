// A live run takes a script whose account is in the symbol's currency, however the script writes
// it. An account in another currency needs a rate, and without one the refusal names both.
#include "capabilities.hpp"

#include <cstdio>
#include <stdexcept>
#include <string>

namespace {

// What the converter writes: fx_curve is true for every currency that the script names.
std::string receipt(const std::string& currency) {
    const std::string named = currency == "currency.NONE" ? "false" : "true";
    return R"({"version":1,"declarations":{"calc_on_every_tick":false,"calc_on_order_fills":false,)"
           R"("process_orders_on_close":false,"use_bar_magnifier":false,"fill_orders_on_standard_ohlc":false,)"
           R"("backtest_fill_limits_assumption":0,"currency":")" + currency + R"(","timeframe":"",)"
           R"("timeframe_gaps":true,"dynamic_requests":true,"calc_on_every_history_tick":false},"requests":[],)"
           R"("requirements":{"auxiliary_security_feeds":false,"native_security_feeds":false,"fx_curve":)" + named +
           R"(,"recorded_series":false,"historical_probe_overrides":false,"intrabar_persistence":false},)"
           R"("unresolved":[]})";
}

// What a live run answers: nothing when it takes the script.
std::string refusal(const std::string& currency, const std::string& symbol, bool has_rate) {
    const auto text = receipt(currency);
    try {
        pineforge::live::require_close_only_capabilities(text);
        pineforge::live::require_account_rate(text, symbol, has_rate);
    } catch (const std::runtime_error& error) {
        return error.what();
    }
    return {};
}

struct Row {
    const char* currency;
    const char* symbol;
    bool has_rate;
    const char* names;  // What the refusal has to say, nothing when the script is taken.
};

constexpr Row rows[] = {
    {"currency.NONE", "USD", false, ""},
    {"NONE", "USD", false, ""},
    {"currency.USD", "USD", false, ""},
    {"USD", "USD", false, ""},
    {"currency.EUR", "EUR", false, ""},
    {"EUR", "EUR", false, ""},
    {"currency.EUR", "USD", false, "currency (the account is in EUR and the symbol in USD"},
    {"EUR", "USD", false, "currency (the account is in EUR and the symbol in USD"},
    {"currency.USD", "EUR", false, "currency (the account is in USD and the symbol in EUR"},
    {"currency.EUR", "USD", true, ""},
};

}  // namespace

int main() {
    int failures = 0;
    for (const auto& row : rows) {
        const auto answer = refusal(row.currency, row.symbol, row.has_rate);
        const std::string names = row.names;
        if (names.empty() ? answer.empty() : answer.find(names) != std::string::npos) continue;
        ++failures;
        std::fprintf(stderr, "FAIL %s on a symbol in %s, %s a rate: expected \"%s\", got \"%s\"\n",
                     row.currency, row.symbol, row.has_rate ? "with" : "without", row.names, answer.c_str());
    }
    return failures != 0;
}
