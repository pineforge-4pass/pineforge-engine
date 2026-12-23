// SPDX-License-Identifier: Apache-2.0
// A run with something in every table of its result file. A round takes seven bars: two lots of odd sizes, long in one
// round and short in the next, then a part of the first lot is closed, then the rest. With TEST_NO_TRADE there is no
// order. With TEST_TRACE the run records its trace and its hashes, for which no program has an option.
#include <pineforge/checked_settings.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
// What JSON spells in another way, characters of two and of four bytes, no text at all, and a character that is cut off.
// An order takes only whole characters, in its name and in its comment. So the last text is only in the column
// "message" of the events, for which nothing is checked.
const std::string texts[] = {"up", "\"a\\b\"\r\n\t", "\xC3\xA9 \xF0\x9F\x93\x88", "", "cut \xC3"};

// Five series of p, events of a, four constants of h.
const std::string manifest =
    R"({"constants":[{"index":0,"output":"h"},{"index":1,"output":"h"},{"index":2,"output":"h"},)"
    R"({"index":3,"output":"h"}],"message_format":"pineforge/v1","outputs":[{"id":"p","index":0,"kind":"plot"},)"
    R"({"freq":"once_per_bar","id":"a","index":1,"kind":"alert"},)"
    R"({"id":"h","index":2,"kind":"hline","price":{"constant":0}}],)"
    R"("schema_version":"pineforge-outputs-manifest/v1","series":[{"output":"p","slot":0},)"
    R"({"output":"p","slot":1},{"output":"p","slot":2},{"output":"p","slot":3},{"output":"p","slot":4}]})";

class EveryTable final : public source::PineStrategyHost {
    const bool trades_ = !std::getenv("TEST_NO_TRADE");

    void trade(int bar) {
        const int round = bar / 7;
        const bool is_long = round % 2 == 0;
        const double lot = .137 * (1 + round % 5);
        const std::string& id = texts[round % 4];
        const std::string& comment = texts[(round + 1) % 4];
        switch (bar % 7) {
        case 0: strategy_entry(id + "1", is_long, missing, missing, lot, comment); break;
        case 1: strategy_entry(id + "2", is_long, missing, missing, lot * 1.7, comment); break;
        case 3: strategy_close(id + "1", comment, lot / 3); break;
        case 5: strategy_close_all(comment); break;
        }
    }

    void record(const Bar& now, int bar) {
        output_bar(now.timestamp, chart_time_close());
        output_value(0, now.close);
        output_value(1, bar % 3 ? now.close / 7 : missing);
        output_value(2, bar % 2 ? -0. : 1e-310);
        output_value(3, bar % 2 ? 4294901760. : 16777215.); // two colours; the fifth series stays empty
        if (bar % 2) output_event(1, now.close, texts[bar % 5]);
        else if (bar % 4) output_event(1, missing);
    }

public:
    EveryTable() {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.pyramiding = 2;
        config.commission_value = .0415; // percent
        configure_pine_strategy(config);
        declare_outputs(5, 3, 4);
        if (std::getenv("TEST_TRACE")) {
            set_trace_enabled(true);
            set_broker_state_hash_recording(true);
        }
    }

    void on_source_bar(const Bar& now) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            output_run_begin();
            output_constant(0, 50.5);
            output_constant(1, -0.);
            output_constant(2, 4278190335.); // the last one is never written
        }
        if (trades_) trade(bar);
        trace("close", now.close);
        trace("\xC3\xA9 \"seventh\"", bar % 3 ? now.close / 7 : missing);
        if (outputs_enabled_) record(now, bar);
    }
};

EveryTable& host(pf_strategy_t state) {
    return *static_cast<EveryTable*>(static_cast<BacktestEngine*>(state));
}
} // namespace

extern "C" {
pf_strategy_t strategy_create(const char*) {
    try { return static_cast<BacktestEngine*>(new EveryTable); }
    catch (...) { return nullptr; }
}
void strategy_free(pf_strategy_t state) { delete &host(state); }
void strategy_set_input(pf_strategy_t, const char*, const char*) {}
void strategy_set_override(pf_strategy_t, const char*, const char*) {}

void run_backtest_full(pf_strategy_t state, pf_bar_t* bars, int count, const char* input_tf,
                       const char* script_tf, int magnifier, int samples,
                       pf_magnifier_distribution_t distribution, pf_report_t* report) {
    try {
        host(state).run(reinterpret_cast<const Bar*>(bars), count, input_tf, script_tf, magnifier != 0, samples,
                        static_cast<MagnifierDistribution>(distribution));
        host(state).fill_report(reinterpret_cast<ReportC*>(report));
    } catch (const std::exception& error) {
        note_run_failure(host(state), "run_backtest_full", error);
    }
}
void report_free(pf_report_t* report) {
    BacktestEngine::free_report(reinterpret_cast<ReportC*>(report));
}
uint32_t strategy_outputs_api_version() { return PF_OUTPUTS_API_VERSION; }
int strategy_outputs_manifest(pf_strategy_t state, char* json, size_t capacity,
                              size_t* required, char* error, size_t error_capacity) {
    return checked_settings::boundary(error, error_capacity, [&] {
        checked_settings::require(state != nullptr, "null strategy");
        checked_settings::receipt(manifest, json, capacity, required);
    });
}
} // extern "C"
