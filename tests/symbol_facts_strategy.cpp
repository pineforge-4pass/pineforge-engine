// A strategy that writes down, on its first bar, which facts of its symbol have reached it: the fields of the engine's
// record, both lists of days, the table of price steps, a rate, and what a script reads under a name.
// PINEFORGE_TEST_FACTS names the file, PINEFORGE_TEST_NAMES the names, with commas between them. It sends no order.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

namespace {

using pineforge::live::Json;

Json number(double value) {
    return std::isnan(value) ? Json{} : Json::number(pineforge::live::number_text(value));
}

template<class Rows, class Make>
Json list(const Rows& rows, Make make) {
    Json all;
    all.kind = Json::Kind::Array;
    for (const auto& row : rows) all.items.push_back(make(row));
    return all;
}

class FactsStrategy final : public pineforge::source::PineStrategyHost {
public:
    FactsStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_value = 1;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        if (written_) return;
        written_ = true;
        if (const char* const file = std::getenv("PINEFORGE_TEST_FACTS"))
            std::ofstream(file) << facts(bar.timestamp).dump() << '\n';
    }

private:
    Json facts(std::int64_t now) {
        const auto& symbol = syminfo_;
        const std::set<int> days_off(symbol.session_holidays.begin(), symbol.session_holidays.end()); // by their dates
        auto all = Json::object({
            {"ticker", Json::string(symbol.ticker)},
            {"tickerid", Json::string(symbol.tickerid)},
            {"type", Json::string(symbol.type)},
            {"currency", Json::string(symbol.currency)},
            {"basecurrency", Json::string(symbol.basecurrency)},
            {"description", Json::string(symbol.description)},
            {"country", Json::string(symbol.country)},
            {"timezone", Json::string(symbol.timezone)},
            {"session", Json::string(symbol.session)},
            {"session_kind", Json::string(symbol.session_kind)},
            {"regular_hours", Json::string(symbol.regular_hours)},
            {"extended_hours", Json::string(symbol.extended_hours)},
            {"mintick", number(symbol.mintick)},
            {"pointvalue", number(symbol.pointvalue)},
            {"qty_step", number(symbol.qty_step)},
            {"session_holidays", list(days_off, number)},
            {"session_corrections", list(symbol.session_corrections, [](const auto& day) {
                return Json::string(std::to_string(day.first) + " " + day.second);
            })},
            {"price_steps", list(symbol.tick_table.ticks, number)},
            {"price_limits", list(symbol.tick_table.thresholds, number)},
            {"one GBP in JPY", number(request_currency_rate("GBP", "JPY", symbol.currency, now, true))},
        });
        const char* const names = std::getenv("PINEFORGE_TEST_NAMES");
        std::istringstream wanted(names ? names : "");
        for (std::string name; std::getline(wanted, name, ',');) {
            all.members["text " + name] = Json::string(get_syminfo_text(name));
            all.members["number " + name] = number(get_syminfo_metadata(name));
        }
        return all;
    }

    bool written_ = false;
};

FactsStrategy* host_of(pf_strategy_t state) {
    return static_cast<FactsStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}

}  // namespace

extern "C" {
PF_API pf_strategy_t strategy_create(const char*) {
    try {
        return static_cast<pineforge::BacktestEngine*>(new FactsStrategy);
    } catch (...) {
        return nullptr;
    }
}

PF_API void strategy_free(pf_strategy_t state) { delete host_of(state); }

PF_API void strategy_set_input(pf_strategy_t state, const char* key, const char* value) {
    host_of(state)->set_input(key, value);
}

PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf, int magnifier,
                              int samples, int distribution, pineforge::ReportC* report) {
    auto* host = host_of(state);
    host->run(bars, count, input_tf, script_tf, magnifier != 0, samples,
              static_cast<pineforge::MagnifierDistribution>(distribution));
    host->fill_report(report);
}

PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}

// Keeps the object of the engine's library that exports its C functions, those of a live run among them.
PF_API int symbol_facts_abi_version() { return pf_abi_version(); }
}
