// SPDX-License-Identifier: Apache-2.0
// The scripts in tests/data/saved_run by hand: strategies that tell what they keep from
// one calculation to the next. TEST_ORDERS chooses first.pine (nothing), market.pine
// ("market"), exits.pine ("exits") or requests.pine ("requests"), here with one more
// request, whose timeframe changes from bar to bar. With "unpaid" each bar asks for an entry
// that the account can't pay, and with "many" for 25 that stay open. Where TEST_CALCULATIONS names a file,
// every calculation adds a byte to it, so that a test sees how many a process made. With
// TEST_FORGETS the average has its first value again after a load.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <pineforge/save/strategy.hpp>
#include <pineforge/save/ta.hpp>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace saved_run_test {

std::string given(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

// A request that the script makes while it runs, as the converter writes it: an average of
// the closes of its bars.
struct Request final : pineforge::RuntimeContextEvaluator {
    pineforge::source::PineStrategyHost& script;
    pineforge::source::PineRuntimeSecurityCursor cursor;
    pineforge::ta::EMA average{5};
    double value = 0;
    double mark = 271828.1828; // a test finds a request in a saved state by it

    Request(pineforge::source::PineStrategyHost& owner, pineforge::source::PineRuntimeSecurityCursor made)
        : script(owner), cursor(std::move(made)) {}
    void consume(pineforge::RuntimeContextService&, pineforge::RuntimeContextHandle,
                 const pineforge::RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const pineforge::Bar& bar, bool) {
            value = cursor.slot_new ? average.compute(bar.close) : average.recompute(bar.close);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof *this; }
    bool save_state(pineforge::save::Writer& out) const override {
        script.save_runtime_security_cursor(out, cursor);
        pineforge::save::write_members(out, *this);
        return true;
    }
};

class Script final : public pineforge::source::PineStrategyHost {
public:
    Script() {
        pineforge::source::PineStrategyConfig config;
        if (orders == "many") config.pyramiding = 100000;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        if (!calculations.empty()) std::ofstream(calculations, std::ios::app) << '.';
        const double fast = average.compute(bar.close);
        if (bar.high > highest) highest = bar.high;
        if (cross.compute(bar.close, fast)) ++crossings;
        const double line = orders == "requests" ? (hours + ask(2, ++bars % 2 ? "240" : "480")) / 2 : fast;
        const bool up = over.compute(bar.close, line), down = under.compute(bar.close, line);
        if (orders.empty()) return;
        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        if (orders == "unpaid") return strategy_entry("Long", true, unset, unset, 1e6);
        if (orders == "many") {
            for (int entry = 0; entry < 25; ++entry) strategy_entry("Long " + std::to_string(entry), true);
            return;
        }
        if (up) strategy_entry("Long", true);
        if (down) strategy_close("Long");
        if (orders == "exits") strategy_exit("Out", "Long", bar.close + 1, bar.close - 1);
    }

    // An average of bars of four hours, in whose expression stands a request for two hours.
    void configure_security_evaluators() override {
        if (orders != "requests") return;
        runtime_contexts().enable_history();
        security_eval_states_.clear();
        register_security_eval(0, "240", input_tf_, false, false);
    }
    void evaluate_security(int, const pineforge::Bar& bar, bool) override {
        const double own = security_series_slot_is_new(0) ? of_hours.compute(bar.close) : of_hours.recompute(bar.close);
        hours = (own + ask(1, "120")) / 2;
    }
    double ask(std::uint64_t place, const std::string& timeframe) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Request>(*this, make_runtime_security_cursor(timeframe, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Request&>(service.published(handle)).value;
    }
    std::unique_ptr<pineforge::RuntimeContextEvaluator> load_runtime_request(
            std::uint64_t, pineforge::save::Reader& in) override {
        auto request = std::make_unique<Request>(*this, load_runtime_security_cursor(in));
        pineforge::save::read_members(in, *request);
        return request;
    }

    bool save_script_state(pineforge::save::Writer& out) const override {
        pineforge::save::write_members(out, *this);
        return true;
    }
    bool load_script_state(pineforge::save::Reader& in) override {
        pineforge::save::read_members(in, *this);
        if (!given("TEST_FORGETS").empty()) average = pineforge::ta::EMA(9); // as if no line named it
        return true;
    }

    const std::string orders = given("TEST_ORDERS"), calculations = given("TEST_CALCULATIONS");
    pineforge::ta::EMA average{9};
    pineforge::ta::Cross cross;
    pineforge::ta::Crossover over;
    pineforge::ta::Crossunder under;
    pineforge::ta::EMA of_hours{3};
    double highest = 0, hours = 0;
    int crossings = 0, bars = 0;
};

} // namespace saved_run_test

namespace pineforge::save {

PF_SAVED(saved_run_test::Request, average, value, mark);
PF_SAVED_NOT(saved_run_test::Request, cursor, "the host writes it ahead of the others");
PF_SAVED(saved_run_test::Script, average, cross, over, under, of_hours, highest, hours, crossings, bars);
PF_SAVED_NOT(saved_run_test::Script, orders, "a setting");
PF_SAVED_NOT(saved_run_test::Script, calculations, "a setting");

} // namespace pineforge::save

extern "C" {
PF_API void* strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new saved_run_test::Script);
}
PF_API void strategy_free(void* state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}
PF_API void strategy_set_input(void*, const char*, const char*) {}
PF_API void strategy_set_override(void*, const char*, const char*) {}
// Retain the archive object supplying the standard stream ABI.
PF_API int native_live_saved_run_abi_version() { return pf_abi_version(); }
}
