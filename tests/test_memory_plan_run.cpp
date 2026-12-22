// SPDX-License-Identifier: Apache-2.0
// What a run holds outside its stores stays within the parts of its plan. The
// stores get their smallest total, so every other byte is outside them. What a
// script makes up while it runs is counted up to a fixed number: a run that can
// go above it has a bit, and its plan is no larger.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/detail/list_limits.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/str_utils.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace heap = global_allocation;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t kIdBytes = 40; // longer than a string object holds itself
constexpr int kListRows = 100000;    // a list of a script ends here

// What the compiled module of the running script states.
struct Module {
    std::string orders, requests, ids, sites;
} module_text;

int answer(const std::string& text, char* json, std::size_t capacity, std::size_t* required) {
    *required = text.size() + 1;
    if (capacity < text.size() + 1) return PF_SETTINGS_BUFFER_TOO_SMALL;
    std::memcpy(json, text.c_str(), text.size() + 1);
    return PF_SETTINGS_OK;
}

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// A name that the script puts together.
std::string made(char letter, int i) {
    return std::string(kIdBytes - 5, letter) + std::to_string(10000 + i);
}

struct Script : source::PineStrategyHost {
    std::shared_ptr<detail::StoreMemory> stores;
    int bar = 0;
    explicit Script(int pyramiding = 1) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.pyramiding = pyramiding;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }
    virtual void calculate() {}
    void on_source_bar(const Bar&) override {
        stores = detail::StoreMemory::current();
        calculate();
        ++bar;
    }
};

// Opens one lot a bar, protects them all, and closes them with one fill.
struct Lots final : Script {
    int lots, exits;
    Lots(int count, int calls) : Script(count), lots(count), exits(calls) {}
    void calculate() override {
        if (bar < lots) strategy_entry(std::string(kIdBytes, 'L'), true, none, none, 10);
        if (bar == lots)
            for (int i = 0; i < exits; ++i)
                strategy_exit(std::string(kIdBytes - 1, 'X') + std::to_string(i), "", 1000 + i, none,
                              none, none, none, exits == 1 ? none : 30);
        if (bar == lots + 2) strategy_close_all();
    }
};

// Orders under made names wait for a price that never comes.
struct OrderNames final : Script {
    int names;
    explicit OrderNames(int count) : names(count) {}
    void calculate() override {
        for (int i = 0; bar == 0 && i < names; ++i)
            strategy_entry(made('N', i), true, 1, none, 10, made('C', i));
    }
};

// One lot with a waiting exit under each of the made names.
struct ExitNames final : Script {
    int names;
    explicit ExitNames(int count) : names(count) {}
    void calculate() override {
        if (bar == 0) strategy_entry("lot", true, none, none, 10.0 * names);
        for (int i = 0; bar == 1 && i < names; ++i)
            strategy_exit(made('X', i), "", 1000 + i, none, none, none, none, 100.0 / names,
                          made('C', i));
        if (bar == 3) strategy_close_all();
    }
};

// strategy.order adds a lot on every bar. One fill closes them all at the end.
struct Adds final : Script {
    int bars;
    explicit Adds(int count) : bars(count) {}
    void calculate() override {
        if (bar < bars - 2) strategy_order(std::string(kIdBytes, 'O'), true, 10);
        if (bar == bars - 2) strategy_close_all();
    }
};

struct Ahead final : Script {
    double seen = 0;
    Ahead() { register_security_eval(0, "2", "1", true); }
    void evaluate_security(int, const Bar& row, bool) override { seen = row.close; }
};

struct Product final : Script {
    double cell = 0;
    void calculate() override {
        const auto side = NumericMatrix::new_(316, 316, 1.5);
        cell = side.mult(side).get(0, 0);
    }
};

struct Text final : Script {
    std::size_t parts = 0;
    void calculate() override { parts = str_split(std::string(40960, ','), ",").size(); }
};

// Fills its lists to their end: numbers with one past copy, a var list with
// the two copies of a script that calculates again, and texts.
struct Lists final : Script {
    std::vector<double> numbers, past, kept, copy, undo;
    std::vector<std::string> texts;
    std::uint64_t used = 0;
    void calculate() override {
        if (bar) return;
        const auto before = heap::live_bytes;
        heap::peak_bytes = before;
        for (int i = 0; i < kListRows; ++i) numbers.push_back(i);
        past = numbers;
        for (int i = 0; i < kListRows; ++i) kept.push_back(i);
        copy = undo = kept;
        for (int i = 0; i < kListRows; ++i) texts.push_back("text");
        used = heap::peak_bytes - before;
    }
};

pf_memory_plan_v1 planned(BacktestEngine& host, std::size_t bars) {
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = static_cast<std::int64_t>(bars);
    input.input_tf = input.script_tf = "1";
    pf_memory_plan_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    require(strategy_memory_plan_v1(&host, &input, &plan) == 0, "NOT COMPARED plan refused");
    return plan;
}

struct Row {
    std::string name;
    std::uint64_t counted = 0, used = 0;
    void print() const {
        std::cout << name << " counted=" << counted << " used=" << used << " counted/used="
                  << static_cast<double>(counted) / static_cast<double>(used) << '\n';
    }
    bool within() const {
        if (used <= counted) return true;
        std::cerr << "FAIL " << name << ": used=" << used << " expected at most " << counted << '\n';
        return false;
    }
};

// `open`: the bits of the plan. `scripted`: the run makes a call whose work
// space script_bytes counts. The other runs must stay within the other parts.
Row measured(const std::string& name, Script& host, std::size_t count, int trades,
             std::uint32_t open, bool scripted = false) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < count; ++i)
        bars.push_back({100, 101, 99, 100, 1, 1704067200000LL + static_cast<std::int64_t>(i) * 60000});
    const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0,
                                         planned(host, count).store_minimum_bytes};
    const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
    BacktestEngine& handle = host;
    require(strategy_set_cache_policy_v1(&handle, &policy) == 0, "NOT COMPARED total refused");
    const auto plan = planned(host, count);
    require(plan.open_places == open, name + ": open_places=" + std::to_string(plan.open_places)
            + " expected " + std::to_string(open));

    heap::live_bytes = heap::peak_bytes = 0;
    heap::recording = true;
    host.run(bars.data(), static_cast<int>(count), "1", "1");
    heap::recording = false;
    require(!host.last_run_status() && host.stores && host.bar == static_cast<int>(count),
            "NOT COMPARED run failed: " + host.last_error());
    ReportC report{};
    host.fill_report(&report);
    const auto closed = report.total_trades;
    BacktestEngine::free_report(&report);
    require(closed == trades, "NOT COMPARED trades=" + std::to_string(closed) + "/"
            + std::to_string(trades));

    const Row row{name, plan.fixed_bytes + plan.feed_bytes + plan.request_bytes + plan.position_bytes
                            + plan.order_bytes + plan.list_bytes + (scripted ? plan.script_bytes : 0),
                  heap::peak_bytes - std::min(heap::peak_bytes, host.stores->peak())};
    row.print();
    std::cout << "    fixed=" << plan.fixed_bytes << " request=" << plan.request_bytes << " position="
              << plan.position_bytes << " order=" << plan.order_bytes << " script=" << plan.script_bytes
              << " lists=" << plan.list_bytes << '\n';
    return row;
}

// The plan counts the first run. The second one goes above that number.
bool counted_up_to(const Row& most, const Row& more) {
    if (more.counted <= most.counted) return most.within();
    std::cerr << "FAIL " << more.name << ": counted=" << more.counted << " expected at most "
              << most.counted << '\n';
    return false;
}

const std::string kEntry = R"({"call":"entry","comment":"absent","context":"straight","id":"literal"})";
const std::string kMadeEntry = R"({"call":"entry","comment":"series","context":"loop","id":"series"})";
const std::string kOrder = R"({"call":"order","comment":"absent","context":"straight","id":"literal"})";
const std::string kExit = R"({"call":"exit","from_entry":"absent","id":"literal"})";
const std::string kMadeExit = R"({"call":"exit","from_entry":"absent","id":"series"})";
const std::string kClose = R"({"call":"close_all"})";

// `label`: the longest id or comment. Without it the ids state their own length.
void state(const std::string& calls, const std::string& label = "null",
           const std::string& request = "", const std::string& lists = "") {
    module_text.orders = R"({"calls":[)" + calls + R"(],"unmodeled":[],"version":1})";
    module_text.requests = R"({"declarations":{"currency":"currency.NONE"},"requests":[)" + request
        + R"(],"unresolved":[],"version":1})";
    module_text.ids = R"({"strategy":{"ids":{"maxBytes":)" + std::to_string(kIdBytes) + R"(}},"version":1})";
    module_text.sites = R"({"version":1,"recalculates":true,"lists_in_objects":false,"longest_label":)"
        + label + R"(,"longest_pattern":null,"session_texts_made":false,"lists":[)" + lists + "]}";
}

std::string list(std::size_t bytes, bool text, bool var, int history) {
    return R"({"bytes":)" + std::to_string(bytes) + R"(,"text":)" + (text ? "true" : "false")
        + R"(,"var":)" + (var ? "true" : "false") + R"(,"history":)" + std::to_string(history) + "}";
}
} // namespace

// A document without a text has no version: the module does not state it.
extern "C" std::uint32_t strategy_capabilities_api_version() {
    return module_text.requests.empty() ? 0 : PF_CAPABILITIES_API_VERSION;
}
extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char*, std::size_t) {
    return answer(module_text.requests, json, capacity, required);
}
extern "C" std::uint32_t strategy_order_shapes_api_version() { return module_text.orders.empty() ? 0 : 1; }
extern "C" int strategy_order_shapes_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char*, std::size_t) {
    return answer(module_text.orders, json, capacity, required);
}
extern "C" std::uint32_t strategy_id_sites_api_version() { return module_text.ids.empty() ? 0 : 1; }
extern "C" int strategy_id_sites_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char*, std::size_t) {
    return answer(module_text.ids, json, capacity, required);
}
extern "C" std::uint32_t strategy_memory_sites_api_version() { return module_text.sites.empty() ? 0 : 1; }
extern "C" int strategy_memory_sites_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char*, std::size_t) {
    return answer(module_text.sites, json, capacity, required);
}

int main() try {
    bool ok = true;
    // The last row holds more lots than the fixed work space could hide.
    for (const int lots : {1, 10, 100, 1000})
        for (const int exits : {1, 3}) {
            auto calls = kEntry;
            for (int i = 0; i < exits; ++i) calls += "," + kExit;
            state(calls + "," + kClose);
            Lots host(lots, exits);
            ok &= measured(std::to_string(lots) + " lots, " + std::to_string(exits) + " exits", host,
                           static_cast<std::size_t>(lots) + 5, lots, 0).within();
        }
    {
        // A host without work files: the order tables are one block in memory.
        state(kEntry + "," + kExit + "," + kClose);
        Lots host(1, 1);
        BacktestEngine& handle = host;
        pf_scratch_tables_v1 tables{};
        tables.struct_size = sizeof tables;
        tables.version = 1;
        tables.backend = PF_SCRATCH_TABLE_BOUNDED_MEMORY;
        require(strategy_set_scratch_tables_v1(&handle, &tables) == 0, "NOT COMPARED tables refused");
        ok &= measured("order tables in memory", host, 6, 1, 0).within();
    }

    const auto label = std::to_string(kIdBytes);
    const auto orders = [](int names, std::uint32_t open) {
        OrderNames host(names);
        return measured(std::to_string(names) + " order names", host, 4, 0, open);
    };
    state(kMadeEntry, label);
    const auto most_orders = orders(1000, 128);
    ok &= counted_up_to(most_orders, orders(5000, 128));
    const auto exits = [](int names) {
        ExitNames host(names);
        return measured(std::to_string(names) + " exit names", host, 6, 1, 1 | 2);
    };
    state(kEntry + "," + kMadeExit + "," + kClose, label);
    const auto most_exits = exits(1000);
    ok &= counted_up_to(most_exits, exits(5000));
    const auto adds = [](int bars, std::uint32_t open) {
        Adds host(bars);
        return measured("strategy.order on " + std::to_string(bars) + " bars", host,
                        static_cast<std::size_t>(bars), bars - 2, open);
    };
    state(kOrder + "," + kClose);
    const auto most_adds = adds(999, 0);
    ok &= counted_up_to(most_adds, adds(1000, 16));

    {
        state(kEntry, "null", R"({"feed":"chart","function":"request.security","gaps":"barmerge.gaps_off",)"
                              R"("heikinashi":false,"lookahead":"barmerge.lookahead_on",)"
                              R"("symbol":"syminfo.tickerid","timeframe":"2"})");
        Ahead host;
        const auto one = planned(host, 2).request_bytes;
        if (!one || planned(host, 200000).request_bytes != one) {
            std::cerr << "FAIL the request part follows the number of bars\n";
            ok = false;
        }
        ok &= measured("100000 periods", host, 200000, 0, 0).within();
        // A module that names no request counts 64 of them, and every other
        // place at its fixed number with its bit.
        module_text = {};
        Ahead silent;
        if (planned(silent, 2).request_bytes != 64 * one) {
            std::cerr << "FAIL request_bytes=" << planned(silent, 2).request_bytes << " expected "
                      << 64 * one << '\n';
            ok = false;
        }
        ok &= orders(1000, 1 | 2 | 4 | 16 | 64 | 128 | 256).within();
    }
    state(kEntry);
    Product product;
    ok &= measured("matrix product", product, 2, 0, 0, true).within();
    Text text;
    ok &= measured("long text", text, 2, 0, 0, true).within();
    {
        state(kEntry, "null", "", list(sizeof(double), false, false, 1) + ","
              + list(sizeof(double), false, true, 0) + "," + list(sizeof(std::string), true, false, 0));
        Lists host;
        const auto counted = planned(host, 2).list_bytes;
        ok &= measured("three full lists in a run", host, 2, 0, 256).within();
        const Row lists{"three full lists", counted, host.used};
        lists.print();
        ok &= lists.within();
    }
    {
        // A list counts up to the end that the caller chose for the run, and an end that the
        // caller took away counts as before and is left open.
        const auto plan = [](std::int64_t array, std::int64_t matrix) {
            detail::ListLimits caller;
            caller.array.chosen = array;
            caller.matrix.chosen = matrix;
            const detail::ListLimitsScope in_force(caller);
            Script host;
            return planned(host, 2);
        };
        state(kEntry, "null", "", list(sizeof(double), false, false, 0));
        // One list of numbers has twice its places while it grows, and its old block: 3 x 8 bytes.
        const struct { const char* name; std::int64_t array, matrix; std::uint64_t bytes; std::uint32_t open; }
            rows[] = {{"the default ends", -1, -1, 24 * 100000, 0},
                      {"arrays that end at 60,000", 60000, -1, 24 * 60000, 0},
                      {"arrays without an end", 0, -1, 24 * 100000, 256},
                      {"matrices without an end", -1, 0, 24 * 100000, 256}};
        for (const auto& row : rows) {
            const auto found = plan(row.array, row.matrix);
            if (found.list_bytes == row.bytes && found.open_places == row.open) continue;
            std::cerr << "FAIL " << row.name << ": list_bytes=" << found.list_bytes << " open_places="
                      << found.open_places << " expected " << row.bytes << " and " << row.open << '\n';
            ok = false;
        }
        const auto usual = plan(-1, -1).script_bytes, larger = plan(-1, 400000).script_bytes,
                   endless = plan(-1, 0).script_bytes;
        if (larger <= usual || endless != usual) {
            std::cerr << "FAIL the work space of a matrix: " << usual << " by default, " << larger
                      << " with 400,000 cells, " << endless << " without an end\n";
            ok = false;
        }
    }
    return ok ? 0 : 1;
} catch (const std::exception& error) {
    heap::recording = false;
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
