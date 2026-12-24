// The order and the script must use the same rate, even when the account
// happens to have the same code as the symbol's default currency.
#include <pineforge/pineforge.h>
#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>

namespace {
using namespace pineforge;

constexpr std::int64_t start = 1704067200000;
constexpr double rate = 0.5;
const Bar bars[] = {
    {100, 100, 100, 100, 1, start},
    {100, 100, 100, 100, 1, start + 60000},
    {100, 100, 100, 100, 1, start + 120000},
};

struct Host final : source::PineStrategyHost {
    Host(const char* spelling, const char* code) : declaration(spelling), account(code) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.margin_long = 50;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1);
    }

    const std::string declaration, account;
    double to_account = 0, to_symbol = 0, same_code = 0;

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0) {
            const auto& code = account.empty() ? chart_currency() : account;
            if (has_account_currency_fx_at(bar.timestamp)) {
                to_account = strategy_convert_to_account(1, code, bar.timestamp);
                to_symbol = strategy_convert_to_symbol(1, code, bar.timestamp);
            } else {
                using Direction = CurrencyConversionDirection;
                to_account = strategy_convert_identity_or_warn(1, Direction::to_account, 0, code, bar.timestamp);
                to_symbol = strategy_convert_identity_or_warn(1, Direction::to_symbol, 1, code, bar.timestamp);
            }
            same_code = request_currency_rate(code, code, code, bar.timestamp);
            strategy_entry("Long", true);
        }
        if (pine_bar_index() == 1) strategy_close("Long");
    }
};

int failures = 0;

bool expect(const char* row, const char* field, double actual, double wanted,
            const char* verdict = "FAIL") {
    if (actual == wanted) return true;
    ++failures;
    std::cerr << verdict << " [" << row << "] " << field << ": expected " << wanted
              << ", got " << actual << '\n';
    return false;
}

void check_run(Host& host, const char* row, double factor, const SymInfo* record = nullptr) {
    host.to_account = host.to_symbol = host.same_code = 0;
    if (record) host.run(bars, 3, "1", "1", {}, *record);
    else host.run(bars, 3, "1", "1");
    if (!expect(row, "run status", host.last_run_status(), 0, "NOT COMPARED")) {
        std::cerr << host.last_error() << '\n';
        return;
    }
    if (!expect(row, "closed trades", host.trade_count(), 1, "NOT COMPARED")) return;
    // Spending all the equity buys 10000 / (100 * 0.5) = 200 units, or 100 without conversion.
    expect(row, "first order", host.get_trade(0).qty, 10000 / (100 * factor));
    expect(row, "one unit in the account", host.to_account, factor);
    expect(row, "one unit in the symbol", host.to_symbol, 1 / factor);
    expect(row, "one currency quoted in itself", host.same_code, 1);
}
} // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t handle, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t length) {
    return pineforge::checked_settings::boundary(error, length, [&] {
        const auto* host = static_cast<Host*>(static_cast<pineforge::BacktestEngine*>(handle));
        pineforge::checked_settings::receipt(
            R"({"declarations":{"currency":")" + host->declaration + R"("},"unresolved":[],"version":1})",
            json, capacity, required);
    });
}

int main() {
    Host reused("currency.USD", "USD");
    if (expect("currency.USD", "set series",
               strategy_set_account_currency_fx_series(&reused, &start, &rate, 1), 0, "NOT COMPARED")) {
        check_run(reused, "currency.USD without a symbol currency", rate);
        const auto converted = reused.broker_state_hash();
        if (expect("second run", "set currency", strategy_set_syminfo_string(&reused, "currency", "USD"),
                   0, "NOT COMPARED")) {
            check_run(reused, "same handle after naming USD", 1);
            expect("second run", "different broker state", converted != reused.broker_state_hash(), true);
        }
    }

    const struct {
        const char* row;
        const char* declaration;
        const char* account;
        const char* symbol;
        double factor;
    } rows[] = {
        {"plain USD", "USD", "USD", nullptr, rate},
        {"currency.EUR", "currency.EUR", "EUR", nullptr, rate},
        {"matching currencies", "currency.USD", "USD", "USD", 1},
        {"different currencies", "currency.USD", "USD", "USDT", rate},
        // The compiled declaration for an omitted account currency is currency.NONE.
        {"no account currency", "currency.NONE", "", nullptr, 1},
    };
    for (const auto& row : rows) {
        Host host(row.declaration, row.account);
        if (row.symbol && !expect(row.row, "set currency",
                strategy_set_syminfo_string(&host, "currency", row.symbol), 0, "NOT COMPARED")) continue;
        if (!expect(row.row, "set scalar", strategy_set_account_currency_fx_scalar(&host, rate),
                    0, "NOT COMPARED")) continue;
        check_run(host, row.row, row.factor);
    }

    // A program can hand run() the whole record of its symbol. That names every fact in it.
    const struct { const char* row; const char* symbol; double factor; } records[] = {
        {"a record with the account's currency", "USD", 1},
        {"a record with another currency", "USDT", rate},
    };
    for (const auto& [row, symbol, factor] : records) {
        Host host("currency.USD", "USD");
        SymInfo record;
        record.currency = symbol;
        if (expect(row, "set scalar", strategy_set_account_currency_fx_scalar(&host, rate),
                   0, "NOT COMPARED"))
            check_run(host, row, factor, &record);
    }

    // A named pair says both of its currencies. The orders use it where the first one is the
    // symbol's, and that is USD as long as nobody names another.
    const struct { const char* from; const char* to; double unnamed; } pairs[] = {
        {"USDT", "USD", 1}, {"USD", "EUR", rate}};
    for (const auto& [from, to, unnamed] : pairs) {
        Host pair(to, to);
        if (!expect(from, "set pair", strategy_set_currency_rate_series(&pair, from, to, &start, &rate, 1),
                    0, "NOT COMPARED")) continue;
        expect(from, "rate by name", pair.request_currency_rate(from, to, to, start), rate);
        check_run(pair, "pair without a symbol currency", unnamed);
        if (expect(from, "set currency", strategy_set_syminfo_string(&pair, "currency", from),
                   0, "NOT COMPARED"))
            check_run(pair, "pair after naming the symbol currency", rate);
    }
    return failures != 0;
}
