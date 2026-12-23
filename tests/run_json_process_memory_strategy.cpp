// The strategy that test_run_json_process_memory.py runs under a memory limit.
// Its inputs choose what the run holds:
//   symbols  the closes of this many other symbols, TEST:S0 up, on one-minute bars
//   daily    1 for the chart's own daily close, read ahead
//   trades   this many closed trades, one for each bar from the second bar on
//   list     this many numbers added to the script's own list on every bar
//   stop     the script ends with its own error on this bar, counted from 1
//   waiting  this many orders that wait far below the market
//   lots     this many open lots
//   exits    1 for an exit of its own for each lot or reversing entry
#include <pineforge/engine.hpp>
#include <pineforge/log.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <string>
#include <vector>

namespace {

// A compiled strategy states its requests once for all settings, so the daily
// one is stated also when its input switches it off.
constexpr char kRequests[] =
    R"({"declarations":{"currency":"currency.NONE"},"requests":[)"
    R"({"feed":"chart","function":"request.security","gaps":"barmerge.gaps_off",)"
    R"("heikinashi":false,"lookahead":"barmerge.lookahead_on",)"
    R"("symbol":"syminfo.tickerid","timeframe":"1D"}],"unresolved":[],"version":1})";

// The calls that keep the waiting orders and the open lots: in a loop, with names
// that are made while it runs.
constexpr char kBook[] =
    R"({"version":1,"calls":[{"call":"cancel","id":"dynamic"},{"call":"close","id":"dynamic"},)"
    R"({"call":"entry","id":"dynamic","comment":"absent","context":"repeatable"},)"
    R"({"call":"entry","id":"dynamic","comment":"absent","context":"repeatable"},)"
    R"({"call":"exit","id":"dynamic","from_entry":"dynamic","comment":"absent","context":"repeatable"}]})";

// What the environment says about the work files while this library is loaded.
const std::string kWorkFileBytes = [] {
    const char* most = std::getenv("PINEFORGE_WORK_FILE_LIMIT_BYTES");
    return std::string(most ? most : "any number of");
}();

class MemoryStrategy final : public pineforge::source::PineStrategyHost {
public:
    int symbols = 0;
    int daily = 0;
    int trades = 0;
    int list = 0;
    int stop = 0;
    int waiting = 0;
    int lots = 0;
    int exits = 0;

    MemoryStrategy() {
        configure_pine_strategy({});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        closes_.assign(static_cast<std::size_t>(symbols + daily), 0.0);
        own_list_.clear();
        // On a target above the input's timeframe the engine gives the finer
        // bars of another symbol only as the list of one target bar.
        const bool coarser = script_tf_ != input_tf_;
        for (int i = 0; i < symbols; ++i) {
            const std::string symbol = "TEST:S" + std::to_string(i);
            if (coarser)
                register_security_lower_tf_eval(i, symbol, "1", input_tf_);
            else
                register_security_eval(i, symbol, "1", input_tf_, false, false, false);
        }
        if (daily) register_security_eval(symbols, "1D", input_tf_, true);
    }

    void evaluate_security(int request, const pineforge::Bar& bar, bool) override {
        closes_[static_cast<std::size_t>(request)] = bar.close;
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        if (waiting || lots) keep_book(bar.close);
        if (bar_index_ + 1 == stop)
            pineforge::pine_runtime_error("the script stops here, its work files may hold "
                                          + kWorkFileBytes + " bytes");
        own_list_.insert(own_list_.end(), static_cast<std::size_t>(list), 1.0);
        if (bar_index_ < trades) {
            // Every entry reverses the one before it and closes its trade. The
            // quantity comes from the requested closes, so the report shows them.
            double quantity = 1.0;
            for (const double close : closes_) quantity += close;
            constexpr double unset = std::numeric_limits<double>::quiet_NaN();
            const bool is_long = bar_index_ % 2 == 0;
            const char* entry = is_long ? "L" : "S";
            strategy_entry(entry, is_long, unset, unset, quantity);
            if (exits) {
                // Each side takes profit two price units from the signal close.
                strategy_exit(is_long ? "XL" : "XS", entry,
                              bar.close + (is_long ? 2.0 : -2.0), unset);
            }
        } else if (trades > 0 && bar_index_ == trades) {
            strategy_close(trades % 2 != 0 ? "L" : "S");
        }
    }

private:
    // Each of the first 100 bars adds a hundredth of the orders and of the lots. After
    // that the oldest of each goes on every bar, and a new one comes. The quantity is
    // small, so that the starting capital pays for all lots.
    void keep_book(double price) {
        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        constexpr double quantity = 0.01;
        const int parts = std::min(bar_index_ + 1, 100);
        const int gone = std::max(bar_index_ - 99, 0);
        if (gone && waiting) strategy_cancel("W" + std::to_string(gone - 1));
        if (gone && lots) strategy_close("L" + std::to_string(gone - 1));
        for (; waiting && placed_ < waiting / 100 * parts + gone; ++placed_)
            strategy_entry("W" + std::to_string(placed_), true, price / 2, unset, quantity);
        for (; lots && bought_ < lots / 100 * parts + gone; ++bought_) {
            const std::string lot = std::to_string(bought_);
            strategy_entry("L" + lot, true, unset, unset, quantity);
            if (exits) strategy_exit("X" + lot, "L" + lot, price * 10, price / 10);
        }
    }

    std::vector<double> closes_;
    std::vector<double> own_list_;
    int placed_ = 0;
    int bought_ = 0;
};

MemoryStrategy& host(pf_strategy_t state) {
    return *static_cast<MemoryStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}

}  // namespace

extern "C" {

PF_API pf_strategy_t strategy_create(const char*) {
    try {
        return static_cast<pineforge::BacktestEngine*>(new MemoryStrategy);
    } catch (...) {
        return nullptr;
    }
}

PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}

PF_API void strategy_set_input(pf_strategy_t state, const char* key, const char* value) {
    const std::string name = key;
    if (name == "symbols") host(state).symbols = std::atoi(value);
    if (name == "daily") host(state).daily = std::atoi(value);
    if (name == "trades") host(state).trades = std::atoi(value);
    if (name == "list") host(state).list = std::atoi(value);
    if (name == "stop") host(state).stop = std::atoi(value);
    if (name == "waiting") host(state).waiting = std::atoi(value);
    if (name == "lots") host(state).lots = std::atoi(value);
    if (name == "exits") host(state).exits = std::atoi(value);
}

PF_API void strategy_set_override(pf_strategy_t state, const char* key, const char* value) {
    if (std::string(key) != "pyramiding") return;
    pineforge::source::StrategyOverrides changed;
    changed.pyramiding = std::atoi(value);
    host(state).set_strategy_override(changed);
}

PF_API std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

PF_API int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char*, std::size_t) {
    *required = sizeof kRequests;
    if (capacity < sizeof kRequests) return PF_SETTINGS_BUFFER_TOO_SMALL;
    std::memcpy(json, kRequests, sizeof kRequests);
    return PF_SETTINGS_OK;
}

PF_API std::uint32_t strategy_order_shapes_api_version() { return 1; }

// Without the orders and lots that it keeps, the strategy states nothing of its calls.
PF_API int strategy_order_shapes_receipt(pf_strategy_t state, char* json, std::size_t capacity,
                                         std::size_t* required, char*, std::size_t) {
    if (!host(state).waiting && !host(state).lots) return PF_SETTINGS_UNSUPPORTED;
    *required = sizeof kBook;
    if (capacity < sizeof kBook) return PF_SETTINGS_BUFFER_TOO_SMALL;
    std::memcpy(json, kBook, sizeof kBook);
    return PF_SETTINGS_OK;
}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf,
                              int magnifier, int samples, int distribution,
                              pineforge::ReportC* out) {
    auto& strategy = host(state);
    try {
        strategy.run(bars, count, input_tf, script_tf, magnifier != 0, samples,
                     static_cast<pineforge::MagnifierDistribution>(distribution));
        strategy.fill_report(out);
    } catch (const std::exception& error) {
        pineforge::note_run_failure(strategy, "run_backtest_full", error);
    } catch (...) {
        pineforge::note_run_failure_unknown(strategy, "run_backtest_full");
    }
}

PF_API void report_free(pineforge::ReportC* out) {
    pineforge::BacktestEngine::free_report(out);
}

}  // extern "C"
