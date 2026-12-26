// SPDX-License-Identifier: Apache-2.0
// Reads the one-minute closes of as many other symbols as the test names, and the
// daily close of its own. When the test asks for it, it adds to a list of its own
// until no memory is left, or keeps as many bytes as the test names to the end of the
// run, in one block or in numbered small ones, or ends the run with an error of its own.
// Or it keeps as many waiting orders and open lots as the test names, and an exit for
// each lot, all under names as long as it says. Or it names as many exits of its one entry anew on every
// bar as the test says. Or it sends closes without a number of their own. Or its entries ask for as many units as the
// test says.
// Or it ends the run on its first bar and tells what this program has in files without a name then.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/log.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <list>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

// With this word of the test the script says that it never reads its closed trades.
extern "C" PF_API int strategy_reads_trade_history() { return !std::getenv("TEST_NEVER_READS_TRADES"); }

namespace {
namespace settings = pineforge::checked_settings;

std::string given(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}
int count(const char* name) { return given(name).empty() ? 0 : std::stoi(given(name)); }
// The limit for work files as it stands when this library is loaded.
const std::string work_limit = given("PINEFORGE_WORK_FILE_LIMIT_BYTES");
const int waiting_orders = count("TEST_WAITING_ORDERS"), open_lots = count("TEST_OPEN_LOTS");
const bool lot_exits = !given("TEST_LOT_EXITS").empty();
// So many bars go by before all of them are there.
const int filling_bars = given("TEST_FILLING_BARS").empty() ? 100 : count("TEST_FILLING_BARS");
// So many exits share the one entry of a script without these.
const int exits = count("TEST_EXITS");
// With this both come from strategy.order, whose lots no setting limits.
const bool raw_orders = !given("TEST_RAW_ORDERS").empty();
// With this every name has so many characters, and each order and exit a comment as long.
const int name_length = count("TEST_NAME_LENGTH");
// The closing rule of a script whose closes have no number of their own.
const std::string unnumbered_closes = given("TEST_CLOSES_WITHOUT_NUMBER");
// The units of each entry, 0 for one and the requested closes.
const double entry_units = given("TEST_ENTRY_UNITS").empty() ? 0 : std::stod(given("TEST_ENTRY_UNITS"));

std::string made(char letter, int number) {
    auto name = letter + std::to_string(number);
    if (name_length) name.resize(static_cast<std::size_t>(name_length), '-');
    return name;
}
// So many entries stand on one bar, each with a name of its own, and one call closes them all.
int lots() { return given("TEST_LOTS").empty() ? 1 : std::stoi(given("TEST_LOTS")); }
// The room that the open files without a name take. A disk has it back when the last one is closed.
std::int64_t in_nameless_files() {
    std::int64_t bytes = 0;
    for (int number = 0; number < 1024; ++number) {
        struct stat file{};
        if (!::fstat(number, &file) && S_ISREG(file.st_mode) && !file.st_nlink) bytes += file.st_blocks * 512;
    }
    return bytes;
}

class MemoryStrategy final : public pineforge::source::PineStrategyHost {
    std::vector<double> closes_; // of each other symbol, then the daily one
    std::list<std::array<double, 16>> list_; // small blocks, so that nothing is left at the end
    const std::string fills_ = given("TEST_FILL_MEMORY");
    const std::size_t holds_ = given("TEST_HOLD_MEMORY").empty() ? 0 : std::stoul(given("TEST_HOLD_MEMORY"));
    std::vector<char> held_;
    const int step_ = given("TEST_TRADE_STEP").empty() ? 4 : std::stoi(given("TEST_TRADE_STEP"));
    const int lots_ = lots();
    const std::size_t others_ = given("TEST_OTHER_SYMBOLS").empty() ? 0 : std::stoul(given("TEST_OTHER_SYMBOLS"));
    const bool daily_ = !given("TEST_DAILY_REQUEST").empty();
    const bool fails_ = !given("TEST_SCRIPT_ERROR").empty(), tells_files_ = !given("TEST_OPEN_FILES").empty();
    int placed_ = 0, bought_ = 0;

    void fill() { for (;;) list_.emplace_back(); }
    void fill_without_throwing() noexcept { fill(); }

    // So many MiB of numbered blocks, and each number is still there on a later bar.
    const std::size_t kept_ = static_cast<std::size_t>(count("TEST_KEEP_MEMORY")) * 8192;
    void keep() { while (list_.size() < kept_) list_.emplace_back().fill(static_cast<double>(list_.size())); }
    void find() const {
        double number = 0;
        for (const auto& block : list_) {
            ++number;
            if (block.front() != number || block.back() != number)
                pineforge::pine_runtime_error("a number that the script keeps has changed");
        }
    }

    // Each of the first bars, 100 by default, adds an equal part of the orders and of the lots, under
    // names made here. After that the oldest of each goes on every bar, and a new one comes.
    // The quantity is small, so that the starting capital pays for all lots.
    void keep_book(double price) {
        const double unset = std::numeric_limits<double>::quiet_NaN(), quantity = .01;
        const int parts = std::min(pine_bar_index() + 1, filling_bars);
        const int gone = std::max(pine_bar_index() + 1 - filling_bars, 0);
        if (gone && waiting_orders) strategy_cancel(made('W', gone - 1));
        if (gone && open_lots) strategy_close(made('L', gone - 1));
        const auto comment = [](int number) { return name_length ? made('c', number) : std::string(); };
        const auto buy = [&](char letter, int number, double limit) {
            const auto id = made(letter, number);
            if (raw_orders) strategy_order(id, true, quantity, limit, unset, {}, 0, comment(number));
            else strategy_entry(id, true, limit, unset, quantity, comment(number));
        };
        for (; waiting_orders && placed_ < waiting_orders / filling_bars * parts + gone; ++placed_)
            buy('W', placed_, price * .5);
        for (; open_lots && bought_ < open_lots / filling_bars * parts + gone; ++bought_) {
            buy('L', bought_, unset);
            if (lot_exits) strategy_exit(made('X', bought_), made('L', bought_), price * 10, price * .1,
                                         unset, unset, unset, unset, comment(bought_));
        }
    }

    // A half of one entry twice, by default in one calculation, with "ANY" on two bars.
    void close_without_numbers() {
        const double unset = std::numeric_limits<double>::quiet_NaN();
        const int bar = pine_bar_index(), again = unnumbered_closes == "ANY" ? 3 : 2;
        if (bar == 0) strategy_entry("A", true, unset, unset, 2);
        if (bar == 2) strategy_close("A", {}, unset, 50);
        if (bar == again) strategy_close("A", {}, unset, 50);
    }

public:
    MemoryStrategy() {
        pineforge::source::PineStrategyConfig config;
        // Waiting orders and exits have one common number, which no test means to reach.
        config.max_unfilled_orders = std::max<std::uint64_t>(config.max_unfilled_orders,
                                                             waiting_orders + 2 * open_lots);
        config.close_entries_rule_any = unnumbered_closes == "ANY";
        configure_pine_strategy(config);
        set_trade_history_streamable(!strategy_reads_trade_history());
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        closes_.resize(others_ + (daily_ ? 1 : 0));
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < others_; ++i)
            register_security_eval(static_cast<int>(i), "TEST:S" + std::to_string(i), "1", input_tf_,
                                   false, false, false);
        if (daily_) register_security_eval(static_cast<int>(others_), "D", input_tf_, false, false);
    }

    void evaluate_security(int id, const pineforge::Bar& bar, bool complete) override {
        if (complete) closes_.at(static_cast<std::size_t>(id)) = bar.close;
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        if (waiting_orders || open_lots) return keep_book(bar.close);
        if (!unnumbered_closes.empty()) return close_without_numbers();
        if (tells_files_)
            pineforge::pine_runtime_error("the script begins with " + std::to_string(in_nameless_files()) +
                                          " bytes in files without a name");
        if (pine_bar_index() == 5) {
            if (fills_ == "throws") fill();
            if (fills_ == "noexcept") fill_without_throwing();
            // Beside another thread, also one that does nothing, no memory goes to files.
            if (!given("TEST_SECOND_THREAD").empty()) std::thread([] { for (;;) ::pause(); }).detach();
            held_.assign(holds_, 1);
            keep();
            if (fails_) pineforge::pine_runtime_error("the script ends here, limit for work files: '" + work_limit + "'");
        }
        if (pine_bar_index() == 305) find();
        // Every requested close is in the size of a trade.
        double quantity = 1;
        for (const double close : closes_) quantity += close;
        if (entry_units > 0) quantity = entry_units;
        const double unset = std::numeric_limits<double>::quiet_NaN();
        // With step 1 the position turns on every bar, so a trade closes on every bar.
        const int phase = step_ == 1 ? 1 : pine_bar_index() % step_;
        for (int lot = 0; phase == 1 && lot < lots_; ++lot)
            strategy_entry(lot ? "lot" + std::to_string(lot) : "all",
                           step_ > 1 || pine_bar_index() % 2 == 1, unset, unset, quantity);
        // No bar comes near these prices.
        for (int number = 0; number < exits; ++number)
            strategy_exit(made('X', number), "all", bar.close * 10, bar.close * .1,
                          unset, unset, unset, 100. / exits);
        if (phase == 3) strategy_close_all();
    }
};

MemoryStrategy& host(pf_strategy_t state) {
    return *static_cast<MemoryStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}
} // namespace

extern "C" {
PF_API std::uint32_t strategy_settings_api_version() { return PF_SETTINGS_API_VERSION; }

PF_API int strategy_create_checked(const char*, pf_strategy_t* out, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::require(out, "null handle");
        *out = nullptr;
        settings::require(pf_abi_version() == PF_ABI_VERSION, "incompatible runtime");
        *out = static_cast<pineforge::BacktestEngine*>(new MemoryStrategy);
    });
}

PF_API pf_strategy_t strategy_create(const char*) {
    pf_strategy_t state = nullptr;
    strategy_create_checked(nullptr, &state, nullptr, 0);
    return state;
}

PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}

PF_API int strategy_get_effective_settings(pf_strategy_t, char* json, std::size_t capacity,
                                           std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(R"({"version":1,"inputs":[],"overrides":[]})", json, capacity, required);
    });
}

// The document about the lists of a script, when the test asks for it: one list of numbers.
PF_API std::uint32_t strategy_memory_sites_api_version() { return given("TEST_LISTS").empty() ? 0 : 1; }

PF_API int strategy_memory_sites_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(R"({"version":1,"recalculates":false,"lists_in_objects":false,)"
                          R"("longest_label":null,"longest_pattern":null,"session_texts_made":true,)"
                          R"("lists":[{"bytes":8,"text":false,"var":true,"history":0}]})",
                          json, capacity, required);
    });
}

// The order calls above, stated as a compiled script does it, so that the engine
// counts places for these calls only.
PF_API std::uint32_t strategy_order_shapes_api_version() { return 1; }
PF_API int strategy_order_shapes_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        const std::string comment = name_length ? R"("comment":"dynamic",)" : R"("comment":"absent",)";
        const std::string buy = (raw_orders ? R"({"call":"order",)" : R"({"call":"entry",)") + comment
            + R"("id":"dynamic","context":"repeatable"},)";
        if (waiting_orders || open_lots) // in a loop, with names made while it runs
            return settings::receipt(
                R"({"version":1,"calls":[{"call":"cancel","id":"dynamic"},{"call":"close","id":"dynamic"},)"
                    + buy + buy + R"({"call":"exit",)" + comment
                    + R"("id":"dynamic","from_entry":"dynamic","context":"repeatable"}]})",
                json, capacity, required);
        if (!unnumbered_closes.empty())
            return settings::receipt(
                R"({"version":1,"calls":[{"call":"entry","id":"literal","comment":"absent"},)"
                R"({"call":"close","id":"literal"},{"call":"close","id":"literal"}]})", json, capacity, required);
        std::string calls;
        for (int lot = 0; lot < lots(); ++lot) calls += R"({"call":"entry","id":"literal","comment":"absent"},)";
        for (int number = 0; number < exits; ++number)
            calls += R"({"call":"exit","comment":"absent","id":"literal","from_entry":"literal"},)";
        settings::receipt(R"({"version":1,"calls":[)" + calls + R"({"call":"close_all"}]})", json, capacity, required);
    });
}

PF_API void strategy_set_input(pf_strategy_t, const char*, const char*) {}
PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}
PF_API int strategy_set_input_checked(pf_strategy_t, const char*, const char*, char*, std::size_t) {
    return PF_SETTINGS_INVALID_ARGUMENT;
}
PF_API int strategy_set_override_checked(pf_strategy_t state, const char* key, const char* value,
                                         char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        const std::string name = key;
        pineforge::source::StrategyOverrides overrides;
        if (name == "pyramiding") overrides.pyramiding = std::stoi(value);
        else if (name == "max_unfilled_orders") overrides.max_unfilled_orders = std::stoll(value);
        else if (name == "commission_value") overrides.commission_value = std::stod(value);
        else if (name == "calc_on_order_fills") overrides.calc_on_order_fills = std::string(value) == "true";
        else settings::require(false, "unknown override key");
        host(state).set_strategy_override(overrides);
    });
}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf, int magnifier,
                              int samples, int distribution, pineforge::ReportC* report) {
    try {
        host(state).run(bars, count, input_tf, script_tf, magnifier != 0, samples,
                        static_cast<pineforge::MagnifierDistribution>(distribution));
        host(state).fill_report(report);
    } catch (const std::exception& error) {
        pineforge::note_run_failure(host(state), "run_backtest_full", error);
    } catch (...) {
        pineforge::note_run_failure_unknown(host(state), "run_backtest_full");
    }
}

PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}
} // extern "C"
