// A script names its account's currency, the symbol has another one and nobody handed in a rate between the two. The
// broker counts 1 to 1 then, and the run says so once, at its start (docs/pages/report-schema.md,
// account_currency_rate_missing). No trade changes. Prices and rates are made up.
#include <pineforge/pineforge.h>
#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;

// What the module says of its script (strategy_capabilities_receipt). Empty: it has no such text.
std::string module_text;

std::string declares(const std::string& currency) {
    return R"({"declarations":{"currency":")" + currency + R"("},"unresolved":[],"version":1})";
}

constexpr std::int64_t kMinute = 60000;
const Bar bars[] = {{100, 100, 100, 100, 1, 0}, {100, 110, 100, 110, 1, kMinute},
                    {110, 110, 110, 110, 1, 2 * kMinute}};

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// Buys for a tenth of the equity on the first bar and sells on the second. It gives every fact of its symbol, but the
// currency only if `currency` says one.
struct Host final : source::PineStrategyHost {
    explicit Host(const char* currency) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        if (currency)
            require(strategy_set_syminfo_string(handle(), "currency", currency) == 0, "NOT COMPARED: its currency");
    }
    pf_strategy_t handle() { return static_cast<BacktestEngine*>(this); }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("Long", true);
        if (pine_bar_index() == 1) strategy_close("Long");
    }
    void play() {
        run(bars, 3, "1", "1");
        require(last_run_status() == 0, "NOT COMPARED: " + last_error());
    }
};

std::string missing(const std::string& account, const std::string& symbol, bool named = true) {
    return R"({"args":{"account_currency":")" + account
        + R"(","hint":"the script's account is in another currency than the symbol and the run has no rate between)"
          R"( them, so it counts 1 to 1: sizes, profits and the equity can be wrong. Give the rates as currency_rates)"
          R"( in the --syminfo file, or before the run with strategy_set_currency_rate_series; a rate of 1 says that)"
          R"( 1 to 1 is meant)"
        + (named ? "" : ". Nobody named the symbol's currency: if the run took the wrong one, give currency in that"
                        " file, or before the run with strategy_set_syminfo_string")
        + R"(","symbol_currency":")" + symbol + R"("},"code":"account_currency_rate_missing"})";
}

void expect(Host& host, const std::string& row, const std::string& warnings) {
    const char* got = strategy_get_run_warnings(host.handle());
    require(got && "[" + warnings + "]" == got,
            row + ": expected [" + warnings + "], got " + (got ? got : "null"));
}

void which_runs_say_it() {
    const struct {
        const char* name;
        std::string module;
        const char* symbol;
        std::string says;
    } rows[] = {
        {"another currency", declares("currency.EUR"), "USD", missing("EUR", "USD")},
        {"another currency, written as a text", declares("EUR"), "USD", missing("EUR", "USD")},
        // The most common one: a coin against USDT, which is another currency than USD.
        {"dollars on a symbol in USDT", declares("currency.USD"), "USDT", missing("USD", "USDT")},
        {"the symbol's own currency", declares("currency.EUR"), "EUR", ""},
        {"no currency in the script", declares("currency.NONE"), "USD", ""},
        {"a symbol without a currency", declares("currency.EUR"), "NONE", ""},
        {"a module without such a text", "", "USD", ""},
        {"a currency that the module can't tell",
         R"({"declarations":{"currency":null},"unresolved":["currency"],"version":1})", "USD", ""},
    };
    for (const auto& row : rows) {
        module_text = row.module;
        Host host(row.symbol);
        host.play();
        expect(host, row.name, row.says);
    }
}

// The symbol is in USD if nobody names another currency. The hint speaks of that, too.
void a_symbol_whose_currency_nobody_named() {
    const std::string facts = R"({"args":{"facts":{"currency":"USD"},"hint":"give them in the --syminfo file, or)"
        R"( before the run with the strategy_set_syminfo functions"},"code":"symbol_facts_by_default"})";
    module_text = declares("currency.EUR");
    Host euros(nullptr);
    euros.play();
    expect(euros, "an account in EUR", missing("EUR", "USD", false) + "," + facts);
    module_text = declares("currency.USD");
    Host dollars(nullptr);
    dollars.play();
    expect(dollars, "an account in USD", facts);
}

void a_rate_on_file_is_enough() {
    const auto of_pair = [](const char* from, const char* to, std::int64_t begins, double rate) {
        return [=](Host& host) {
            return strategy_set_currency_rate_series(host.handle(), from, to, &begins, &rate, 1);
        };
    };
    const auto series = [](std::int64_t begins, double rate) {
        return [=](Host& host) {
            return strategy_set_account_currency_fx_series(host.handle(), &begins, &rate, 1);
        };
    };
    const auto fixed = [](double rate) {
        return [=](Host& host) { return strategy_set_account_currency_fx_scalar(host.handle(), rate); };
    };
    const struct {
        const char* name;
        std::function<int(Host&)> hand_in;
        bool for_the_account;
    } rows[] = {
        {"one rate", fixed(0.5), true},
        // Whoever hands in 1 means 1 to 1.
        {"a rate of 1", fixed(1), true},
        {"a series", series(0, 0.5), true},
        {"the pair", of_pair("USD", "EUR", 0, 0.5), true},
        {"the pair turned round", of_pair("EUR", "USD", 0, 2), true},
        // Ahead of the first rate the account counts 1 to 1, as docs/pages/configuration.md says.
        {"a series that begins behind the last bar", series(60 * kMinute, 0.5), true},
        {"a pair that begins behind the last bar", of_pair("USD", "EUR", 60 * kMinute, 0.5), true},
        {"a pair of the symbol's currency and a third one", of_pair("USD", "JPY", 0, 128), false},
        {"a pair of a third currency and the account's", of_pair("JPY", "EUR", 0, 0.0078125), false},
    };
    module_text = declares("currency.EUR");
    for (const auto& row : rows) {
        Host host("USD");
        require(row.hand_in(host) == 0, std::string("NOT COMPARED: handing in ") + row.name);
        host.play();
        expect(host, row.name, row.for_the_account ? "" : missing("EUR", "USD"));
    }
}

// A tenth of 10000 buys 10 units at 100. They earn 10 * (110 - 100) = 100. That is so with a rate of 1 as well.
void no_trade_changes() {
    module_text = declares("currency.EUR");
    Host without("USD"), with_one("USD");
    require(strategy_set_account_currency_fx_scalar(with_one.handle(), 1) == 0, "NOT COMPARED: a rate of 1");
    for (Host* host : {&without, &with_one}) {
        host->play();
        require(host->trade_count() == 1, "expected one closed trade, got " + std::to_string(host->trade_count()));
        const Trade trade = host->get_trade(0);
        require(trade.qty == 10 && trade.entry_price == 100 && trade.exit_price == 110 && trade.pnl == 100,
                "expected 10 units from 100 to 110 and a profit of 100, got " + std::to_string(trade.qty) + " from "
                    + std::to_string(trade.entry_price) + " to " + std::to_string(trade.exit_price) + " and "
                    + std::to_string(trade.pnl));
    }
}

// Each run asks anew what is on file.
void the_same_handle_again() {
    module_text = declares("currency.EUR");
    Host host("USD");
    const std::int64_t begins = 0;
    const double rate = 0.5;
    host.play();
    expect(host, "the first run", missing("EUR", "USD"));
    require(strategy_set_currency_rate_series(host.handle(), "USD", "EUR", &begins, &rate, 1) == 0,
            "NOT COMPARED: handing in the pair");
    host.play();
    expect(host, "with the pair", "");
    require(strategy_set_currency_rate_series(host.handle(), "USD", "EUR", nullptr, nullptr, 0) == 0,
            "NOT COMPARED: taking the pair out");
    host.play();
    expect(host, "without the pair again", missing("EUR", "USD"));
}

void a_live_run() {
    module_text = declares("currency.EUR");
    Host host("USD");
    require(host.stream_begin(bars, 2, "1", "1"), "NOT COMPARED: starting the stream");
    expect(host, "at the start of a live run", missing("EUR", "USD"));
    require(host.stream_push_bar(bars[2]), "NOT COMPARED: adding a live bar");
    expect(host, "behind a live bar", missing("EUR", "USD"));
    require(host.stream_end(), "NOT COMPARED: ending the stream");
}
} // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() {
    return module_text.empty() ? 0 : PF_CAPABILITIES_API_VERSION;
}

extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity, std::size_t* required,
                                             char* error, std::size_t length) {
    return pineforge::checked_settings::boundary(
        error, length, [&] { pineforge::checked_settings::receipt(module_text, json, capacity, required); });
}

int main() {
    no_trade_changes();
    which_runs_say_it();
    a_symbol_whose_currency_nobody_named();
    a_rate_on_file_is_enough();
    the_same_handle_again();
    a_live_run();
}
