// A hand-written strategy library that docker/run_json.py runs as a process,
// in the form of outputs_fixture_strategy.cpp: the entry points the harness
// binds over a source-layer host, and the three per-library exports of group
// pf_outputs. The host makes one request, written as a bare ticker in its
// listing's own letter case, at a daily timeframe, and records the requested
// close on every chart bar:
//
//   slot 0  output o0's value: the close the request reads on the chart bar
//
// run_json.py --outputs writes it as the report's "outputs" block.
//
// The request is placed as generated code places a request of a string
// symbol. The two run-time lookups and the request-site block below are the
// code generator's emitted text (its emit_top.py, the lookups at :2129-:2175
// and :2195, the shared key step at :2121-:2126, the configure opening at
// :2037-:2038 and the request-site block at :2234-:2247), copied line for
// line with the engine's macro branches as emitted. The step that spells a
// one-letter timeframe with a leading 1 (:2165-:2166) lists the units of the
// generator's PINE_TF_SUFFIXES (its support_checker.py :98-:100) in that
// table's order. Where the engine defines its pro_name macro, the chart test
// asks chart_reads_bare_ticker() for the chart's bare ticker; without the
// macro the test is the comparison it was.
//
// The flag the request-site block sets is declared here by hand: the
// generator declares it, and reads it where the request's value is read, in
// code outside the copied text. This host reads it nowhere.
//
// The chart's tickerid is set here to another listing of the ticker; a run
// may set another through the chart's --syminfo. The chart's ticker and its
// pro_name come from the run.
#include <pineforge/pineforge.h>
#include <pineforge/checked_settings.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace pineforge;

// The chart's own listing, another listing of the requested ticker.
constexpr const char* kChartListing = "LISTB:MADEUP";

constexpr const char* kManifest =
    R"({"changes_trading":[],"constants":[],)"
    R"("declaration":{"kind":"strategy","overlay":false,"title":"Requested close"},)"
    R"("message_format":"pineforge/v1","not_outputs":[],)"
    R"("outputs":[{"id":"o0","index":0,"kind":"plot","line":1,"series":[0],"title":"Requested close"}],)"
    R"("schema_version":"pineforge-outputs-manifest/v1",)"
    R"("series":[{"output":"o0","role":"value","slot":0}],)"
    R"("source_sha256":"0000000000000000000000000000000000000000000000000000000000000000"})";

class RequestHost final : public source::PineStrategyHost {
public:
    RequestHost() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
        set_syminfo_string("tickerid", kChartListing);
        declare_outputs(1, 1);
    }

    // The emitted lookups, as emitted (emit_top.py :2129-:2175 and :2195,
    // with :2121-:2126 in each lookup).
#ifdef PINEFORGE_HAS_SYMBOL_SECURITY_EVAL_V1
    // A request of another symbol reads the chart when its symbol string is the
    // chart's: the one the requests manifest resolves it to, else the chart's
    // ticker id or ticker (syminfo.ticker reads the chart). The symbol's facts
    // and feeds are found under the key the engine resolves the written string
    // to, the written string itself on an engine without the resolver.
    bool _pf_symbol_is_chart(const std::string& symbol) const {
#ifdef PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1
        const std::string _pf_symbol_key = pineforge::source::PineStrategyHost::resolve_symbol_key(symbol);
#else
        const std::string& _pf_symbol_key = symbol;
#endif
        const auto facts = symbol_facts_.find(_pf_symbol_key);
        if (facts != symbol_facts_.end() && !facts->second.canonical.empty())
            return facts->second.canonical == syminfo_.tickerid;
#ifdef PINEFORGE_HAS_SYMBOL_PRO_NAME_V1
        // The chart's ticker reads the chart unless the chart's pro_name fact
        // names another listing of it.
        return symbol == syminfo_.tickerid || (symbol == syminfo_.ticker
            && pineforge::source::PineStrategyHost::chart_reads_bare_ticker());
#else
        return symbol == syminfo_.tickerid || symbol == syminfo_.ticker;
#endif
    }
    // Otherwise it reads the feed installed for (symbol, timeframe), in the
    // engine's timeframe spelling ("D" is "1D"), holding the named
    // column it reads (a footprint's), or the symbol's facts say it is
    // invalid (na under ignore_invalid_symbol, a stopped run without it).
    bool _pf_symbol_data_installed(const std::string& symbol,
                                   const std::string& timeframe,
                                   const char* column = nullptr) const {
#ifdef PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1
        const std::string _pf_symbol_key = pineforge::source::PineStrategyHost::resolve_symbol_key(symbol);
#else
        const std::string& _pf_symbol_key = symbol;
#endif
        const auto facts = symbol_facts_.find(_pf_symbol_key);
        if (facts != symbol_facts_.end() && facts->second.valid && !*facts->second.valid)
            return true;
        std::string tf = timeframe.empty() ? script_tf_ : timeframe;
        if (tf.size() == 1 && (tf[0] == 'D' || tf[0] == 'W' || tf[0] == 'M' || tf[0] == 'S'))
            tf = "1" + tf;
        for (const auto& feed : symbol_feeds_) {
            if (feed.instrument != _pf_symbol_key || feed.tf != tf) continue;
            if (column == nullptr) return true;
            for (const auto& named : feed.columns) {
                if (named.name == column) return true;
            }
        }
        return false;
    }
#endif

    // The emitted configure opening (emit_top.py :2037-:2038), then the
    // emitted request-site block (:2234-:2247) for request 0: a string
    // literal symbol, the timeframe "1D", lookahead and gaps off, no
    // ignore_invalid_symbol argument.
    void configure_security_evaluators() override {
        security_eval_states_.clear();
#ifdef PINEFORGE_HAS_SYMBOL_SECURITY_EVAL_V1
        {
            const std::string _pf_symbol = std::string("MADEUP");
            if (_pf_symbol_is_chart(_pf_symbol)) {
                register_security_eval(0, "1D", input_tf_, false, false);
                _pf_sec_missing_0 = false;
            } else if (_pf_symbol_data_installed(_pf_symbol, "1D")) {
                register_security_eval(0, _pf_symbol, "1D", input_tf_, false, false, false);
                _pf_sec_missing_0 = false;
            } else {
                _pf_sec_missing_0 = true;
            }
        }
#else
        _pf_sec_missing_0 = true;
#endif
        requested_close_ = std::numeric_limits<double>::quiet_NaN();
        run_begun_ = false;
    }

    void evaluate_security(int, const Bar& bar, bool) override {
        requested_close_ = bar.close;
    }

    void on_source_bar(const Bar& bar) override {
        if (!run_begun_) {
            output_run_begin();
            run_begun_ = true;
        }
        if (!outputs_enabled_) return;
        output_bar(bar.timestamp, chart_time_close());
        output_value(0, requested_close_);
    }

private:
    // The flag the copied request-site block sets. Generated code declares it
    // in code outside the copied text and stops the run where a request left
    // missing is read; this host reads it nowhere, so such a request records
    // na here.
    bool _pf_sec_missing_0 = false;
    double requested_close_ = std::numeric_limits<double>::quiet_NaN();
    bool run_begun_ = false;
};

RequestHost* host_of(pf_strategy_t s) {
    return static_cast<RequestHost*>(static_cast<BacktestEngine*>(s));
}

}  // namespace

extern "C" {

pf_strategy_t strategy_create(const char*) {
    try {
        return static_cast<BacktestEngine*>(new RequestHost());
    } catch (...) {
        return nullptr;
    }
}

void strategy_free(pf_strategy_t s) {
    delete host_of(s);
}

void strategy_set_input(pf_strategy_t, const char*, const char*) {}

void strategy_set_override(pf_strategy_t, const char*, const char*) {}

void run_backtest_full(pf_strategy_t s, pf_bar_t* bars, int n, const char* input_tf,
                       const char* script_tf, int bar_magnifier, int magnifier_samples,
                       pf_magnifier_distribution_t magnifier_distribution, pf_report_t* out) {
    if (out) std::memset(out, 0, sizeof(*out));
    if (!s || n < 0 || (n > 0 && !bars)) return;
    try {
        RequestHost* host = host_of(s);
        std::vector<Bar> input;
        for (int i = 0; i < n; ++i)
            input.push_back({bars[i].open, bars[i].high, bars[i].low, bars[i].close,
                             bars[i].volume, bars[i].timestamp});
        host->run(input.data(), n, input_tf ? input_tf : "", script_tf ? script_tf : "",
                  bar_magnifier != 0, magnifier_samples,
                  static_cast<MagnifierDistribution>(magnifier_distribution));
        if (out) host->fill_report(reinterpret_cast<ReportC*>(out));
    } catch (...) {
    }
}

void run_backtest(pf_strategy_t s, pf_bar_t* bars, int n, pf_report_t* out) {
    run_backtest_full(s, bars, n, "", "", 0, 4, PF_MAGNIFIER_ENDPOINTS, out);
}

void report_free(pf_report_t* report) {
    BacktestEngine::free_report(reinterpret_cast<ReportC*>(report));
}

uint32_t strategy_outputs_api_version(void) {
    return PF_OUTPUTS_API_VERSION;
}

int strategy_outputs_manifest(pf_strategy_t s, char* json, size_t capacity, size_t* required,
                              char* error, size_t error_capacity) {
    if (required) *required = 0;
    return checked_settings::boundary(error, error_capacity, [&] {
        checked_settings::require(s != nullptr, "null strategy");
        checked_settings::receipt(kManifest, json, capacity, required);
    });
}

int strategy_signal_safety_receipt(pf_strategy_t s, char*, size_t, size_t* required,
                                   char* error, size_t error_capacity) {
    if (required) *required = 0;
    return checked_settings::boundary(error, error_capacity, [&] {
        checked_settings::require(s != nullptr, "null strategy");
        checked_settings::require(false, "this module carries no safety receipt",
                                  PF_SETTINGS_UNSUPPORTED);
    });
}

}  // extern "C"
