// SPDX-License-Identifier: Apache-2.0
// What a run holds outside its stores stays within the parts of its plan. The
// stores get their smallest total, so every other byte is outside them. What a
// script or a program makes up while it runs is counted up to a fixed number: a
// run that can go above it has a bit, and its plan is no larger.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/detail/list_limits.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/drawing.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/native_host.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/str_utils.hpp>
#include <pineforge/trade_ledger.hpp>

#include <orders/call.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
namespace heap = global_allocation;
namespace om = pineforge::order_machine;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t kIdBytes = 40; // longer than a string object holds itself
constexpr int kListRows = 100000;    // a list of a script ends here

// What the compiled module of the running script states.
struct Module {
    std::string orders, requests, ids, sites;
} module_text;
bool reads_closed_trades = true;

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
    explicit Script(int pyramiding = 1, std::uint64_t limit = om::kDefaultMaxUnfilledOrders,
                    bool each_lot = false, double margin = none) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.pyramiding = pyramiding;
        config.max_unfilled_orders = limit;
        config.close_entries_rule_any = each_lot;
        config.margin_long = config.margin_short = margin;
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

// Every lot is closed by itself. Each close takes a part of all lots, so it puts an exit on every
// one of them, and all still wait when the run ends.
struct Closes final : Script {
    int lots, closes;
    Closes(int count, int calls)
        : Script(count, om::kDefaultMaxUnfilledOrders, true), lots(count), closes(calls) {}
    void calculate() override {
        if (bar < lots) strategy_entry(std::string(kIdBytes, 'L'), true, none, none, 100);
        for (int i = 1; bar == lots && i <= closes; ++i)
            strategy_close(std::string(kIdBytes, 'L'), "", none, 5, false, static_cast<std::uint64_t>(i));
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

// A native program with one open lot. Its orders wait for a price that never comes, and so do
// its trails on the lot. When the orders are due, each takes a part of the lot at the same price.
struct Program final : NativeStrategyHost {
    std::shared_ptr<detail::StoreMemory> stores;
    int bar = 0, orders, trails;
    bool due = false;
    Program(int waiting, int behind, std::uint64_t limit = 100000, std::optional<std::uint64_t> lots = 1)
        : orders(waiting), trails(behind) {
        NativeRunSpec spec;
        spec.identity = {"program", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:PLAN";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1e9;
        spec.point_value = spec.account_fx = spec.price_tick = 1;
        spec.max_unfilled_orders = limit;
        spec.max_open_lots = lots;
        require(configure_native(spec).status == NativeSetupStatus::Applied, "NOT COMPARED setup refused");
    }
    void send(int i, const native_order::OrderIntent& intent, const native_order::Trigger& trigger) {
        native_order::Request request{intent, made('N', i), made('C', i)};
        request.trigger = trigger;
        require(submit(request).status == native_order::SubmitStatus::Accepted, "NOT COMPARED order refused");
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        stores = detail::StoreMemory::current();
        if (bar == 0) send(0, native_order::Transact{1000}, native_order::Market{});
        for (int i = 0; bar == 1 && i < orders; ++i) {
            if (due) send(i, native_order::Reduce{native_order::ExplicitUnits{1}}, native_order::Limit{101});
            else send(i, native_order::Transact{1}, native_order::Limit{1});
        }
        for (int i = 0; bar == 1 && i < trails; ++i)
            send(i, native_order::Reduce{native_order::ExplicitUnits{1}}, native_order::Trail{50, std::nullopt});
        ++bar;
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
// `days`: the run joins its bars into a chart of so many days.
template<class Host>
Row measured(const std::string& name, Host& host, std::size_t count, int trades,
             std::uint32_t open, bool scripted = false, int days = 0) {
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
    host.run(bars.data(), static_cast<int>(count), "1", days ? "D" : "1");
    heap::recording = false;
    require(!host.last_run_status() && host.stores && host.bar == (days ? days : static_cast<int>(count)),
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
const std::string kNamedClose = R"({"call":"close","id":"literal"})";
const std::string kMadeClose = R"({"call":"close","id":"series"})";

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
extern "C" int strategy_reads_trade_history() { return reads_closed_trades; }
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
        // The ninth close doubles the room for the exits of every lot once more. The lots are still
        // open at the end, and the report has a row for each.
        auto calls = kEntry;
        for (int i = 0; i < 9; ++i) calls += "," + kNamedClose;
        state(calls);
        Closes host(1000, 9);
        ok &= measured("1000 lots, each with 9 closes", host, 1001, 1000, 0).within();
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
    {
        // A chart of days leaves out the bars outside the hours. The plan counts the caller's bars
        // once, so a list of the other ones has its room in the stores or in a work file.
        constexpr int days = 250;
        state(kEntry);
        Script host;
        host.set_syminfo_session("0100-2300");
        ok &= measured("a chart of days with bars outside the hours", host, days * 1440, 0, 0, false, days).within();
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

    const auto check = [&](bool right, const std::string& what) {
        if (!right) std::cerr << "FAIL " << what << '\n';
        ok &= right;
    };
    const auto asked = [](int pyramiding = 1, std::uint64_t limit = om::kDefaultMaxUnfilledOrders) {
        Script host(pyramiding, limit);
        return planned(host, 2);
    };
    {
        // A limit for waiting orders that was set for the run counts whole, for orders and for the
        // names of exits. Without one the names that the script makes count up to 1,000.
        state(kMadeEntry + "," + kMadeExit, label);
        const auto few = asked(1, 1), usual = asked(), many = asked(10000, 10000);
        check(usual.open_places == (1u | 2u | 128u) && few.open_places == 2 && many.open_places == 2,
              "a limit that was set closes the places of orders and of exit names");
        check(many.order_bytes - few.order_bytes > 9 * (usual.order_bytes - few.order_bytes),
              "10,000 waiting orders count whole");
        check(few.open_lots == 1 + 1 && many.open_lots == 10000 + 10000,
              "every waiting entry can open a lot above pyramiding");
        check(few.live_file_bytes < usual.live_file_bytes && usual.live_file_bytes < many.live_file_bytes,
              "work files follow the orders, lots and exits");
        // Each has at least its row in the list of calls.
        check(many.live_file_bytes - few.live_file_bytes > (10000 - 1) * pine::orders::Desk::call_slot_bytes,
              "10,000 waiting orders count whole in work files");
    }
    {
        // Where every lot is closed by itself, a close and the account's own call put an exit on each
        // of them. With the oldest lot first each of the two is one order.
        constexpr std::uint64_t lots = 1000 + 1; // pyramiding, and the entry that waits
        const auto closed = [](bool each_lot, double margin) {
            Script host(1000, om::kDefaultMaxUnfilledOrders, each_lot, margin);
            return planned(host, 2);
        };
        state(kEntry + "," + kClose, label);
        const auto oldest = closed(false, none), close = closed(true, 0), both = closed(true, none);
        check(oldest.open_lots == lots
                  && close.position_bytes >= oldest.position_bytes + lots * sizeof(om::Exit)
                  && both.position_bytes >= close.position_bytes + lots * sizeof(om::Exit),
              "a close and a margin call have an exit on every lot");
        using pine::orders::Desk;
        check(close.live_file_bytes >= oldest.live_file_bytes + lots * Desk::exit_slot_bytes
                  && both.live_file_bytes >= close.live_file_bytes + lots * Desk::exit_slot_bytes,
              "and each has its row in work files");
        // Under a name that the script makes up the close is a call of its own for each lot.
        state(kEntry + "," + kMadeClose, label);
        const auto made = closed(true, 0);
        check(made.position_bytes >= close.position_bytes + lots * sizeof(om::Cover)
                  && made.live_file_bytes >= close.live_file_bytes + lots * Desk::call_slot_bytes,
              "a close by a made-up name has a call for every lot");
    }
    // The generator's words for a written from_entry, for an open one and for one that the script makes.
    for (const std::string from : {"named", "global", "dynamic"}) {
        state(kEntry + R"(,{"call":"exit","from_entry":")" + from + R"(","id":"literal"})");
        check(asked().open_places == (from == "dynamic" ? 1u | 2u : 0u), "an exit whose from_entry is " + from);
    }
    {
        // The names of a closed trade: short ones have room in its row, twelve texts are the long
        // ones, and of a lot whose name the script makes the machine keeps that too.
        const auto names = [&](const std::string& call, std::size_t longest) {
            state(call, std::to_string(longest));
            return asked().trade_name_bytes;
        };
        const auto written = names(kEntry, kIdBytes);
        check(names(kEntry, 8) == 0 && written == 12 * (kIdBytes + 1) && names(kMadeEntry, kIdBytes) > written,
              "the names of a closed trade");
        // A program says nothing of their length, so they count with 64 characters.
        Program host(0, 0, 1000, 2);
        const auto plan = planned(host, 2);
        check(plan.trade_name_bytes == 12 * (64 + 1) && plan.open_lots == 2 && plan.trade_returned_bytes == 0,
              "the names of a program's closed trade");
        Program larger(0, 0, 10000, 2);
        check(planned(larger, 2).live_file_bytes > plan.live_file_bytes, "work files follow a program's orders");
    }
    {
        // A run with a report sink gives the row of a closed trade back, with the four names in it,
        // but only for a script that never reads its closed trades.
        const auto returned = [&](bool streamable, bool reads, std::size_t longest) {
            state(kEntry, std::to_string(longest));
            reads_closed_trades = reads;
            Script host;
            host.set_trade_history_streamable(streamable);
            const auto bytes = planned(host, 2).trade_returned_bytes;
            reads_closed_trades = true;
            return bytes;
        };
        check(returned(true, false, 8) == TradeLedger::kRecordBytes
                  && returned(true, false, kIdBytes) == TradeLedger::kRecordBytes + 4 * (kIdBytes + 1)
                  && returned(true, true, 8) == 0 && returned(false, false, 8) == 0,
              "what goes back of a closed trade");
    }
    {
        // The tables of a large book count in memory up to 64 MiB, with half of what they have above
        // 256 MiB, and with 256 MiB at most. The rest counts in work files, so nothing of it is lost.
        const auto plan = [](std::uint64_t orders) {
            Program host(0, 0, orders);
            return planned(host, 2);
        };
        const auto memory = [&](std::uint64_t orders) {
            const auto counted = plan(orders);
            return counted.position_bytes + counted.order_bytes;
        };
        const auto all = [&](std::uint64_t orders) { return memory(orders) + plan(orders).live_file_bytes; };
        // From one power of two to the next each table and each file grows with the orders alone.
        check(all(65536) - all(16384) == 6 * (all(16384) - all(8192)), "what is left out in memory counts in files");
        check(memory(16384) > memory(8192) && memory(32768) == memory(16384), "64 MiB of the tables count in memory");
        check(memory(120000) - memory(80000) == 10 * (memory(8000) - memory(6000)),
              "half of what the tables have above 256 MiB counts in memory");
        check(memory(1000000) == memory(500000), "no more than 256 MiB of the tables count in memory");

        // Below that a script's orders and lots have the rows of their lists there, with the old block of
        // each while it grows, and two turns for each order.
        state(kMadeEntry, "10");
        const auto script = [](std::uint64_t orders) {
            Script host(1, orders);
            return planned(host, 2);
        };
        const auto few = script(4095), many = script(8191);
        constexpr std::uint64_t more = 8191 - 4095;
        check(many.order_bytes - few.order_bytes
                      >= more * (3 * om::OrderQueue::row_bytes + om::Machine::member_bytes()
                                 + sizeof(native_order::RequestDefinition) + 2 * om::Machine::turn_bytes())
                  && many.position_bytes - few.position_bytes
                         >= more * 3 * (sizeof(om::Lot) + sizeof(om::Account::Lot) + sizeof(PyramidEntry)),
              "the tables of a script's orders and lots count");
    }

    {
        // What more orders add to the run of a program lies within the two parts that count
        // them. Against the whole plan the fixed work space could hide one that is left out.
        // Orders that are due at one price all have their turn there, each with a copy of its row.
        const auto program = [](int waiting, int trails, bool due = false) {
            Program host(waiting, trails);
            host.due = due;
            const auto name = "a program with " + std::to_string(waiting) + (due ? " due orders and " : " orders and ")
                + std::to_string(trails) + " trails";
            const auto plan = planned(host, 4);
            return Row{name, plan.position_bytes + plan.order_bytes,
                       measured(name, host, 4, due ? waiting : 0, plan.open_places).used};
        };
        const auto one = program(1, 1).used;
        for (auto row : {program(1000, 1), program(1, 1000), program(1000, 1, true)}) {
            row.name += ", beside one of each";
            row.used -= std::min(row.used, one);
            row.print();
            ok &= row.within();
        }
        // expectation corrected: 1 | 2 | 16 | 64 | 128 -> 16 | 64 | 128 and 2 | 64 -> 64, because a
        // program has no exits any more. docs/order-machine.md: "A program's trail is one order for
        // all the lots it closes."
        const struct { std::uint64_t limit; std::optional<std::uint64_t> lots; std::uint32_t open; }
            rows[] = {{100000, {}, 16 | 64 | 128}, {1000, 2, 64}, {1000, 1, 64}};
        for (const auto& row : rows) {
            Program host(0, 0, row.limit, row.lots);
            const auto open = planned(host, 4).open_places;
            if (open == row.open) continue;
            std::cerr << "FAIL a program with at most " << row.limit << " orders: open_places=" << open
                      << " expected " << row.open << '\n';
            ok = false;
        }
    }
    {
        // Each member of a group has a row in a list of the order machine. The machine runs alone
        // here, with one order more than a power of two, where the list of its orders is fullest.
        // So no room that the plan has for something else can hide the rows of the group.
        // `children`: as many waited for one another to open before, under numbers that lie far
        // apart. Their links have gone, but the room of the links stays.
        const auto waiting = [](std::uint64_t orders, bool children) {
            heap::live_bytes = heap::peak_bytes = 0;
            heap::recording = true;
            om::Machine machine({1, 1});
            machine.start_calculation(100);
            for (std::uint64_t i = 1; children && i <= orders; ++i) machine.wait_for_parent(64 * (i + 1), 64 * i);
            for (std::uint64_t i = 1; children && i <= orders; ++i) machine.leave_parent(64 * (i + 1));
            for (std::uint64_t i = 1; i <= orders; ++i)
                machine.place(machine.quote({om::Name(i), om::Name(i), om::From::NextPoint,
                                             {om::Group::Cancel, "group"}},
                                            om::Side::Buy, 1, {om::Price::Limit, 1}));
            heap::recording = false;
            require(machine.orders().size() == orders, "NOT COMPARED order refused");
            return heap::peak_bytes;
        };
        const auto used = waiting(513, false) - waiting(1, false);
        // From the one limit to the other the plan grows by what each order adds: the list of all
        // turns keeps its size, and so does the number of a program's requests in memory. In a
        // script each order has its request beside it, which is no room for these rows.
        const auto compare = [&](const char* name, BacktestEngine& one, BacktestEngine& more,
                                 std::uint64_t requests, std::uint64_t taken) {
            const Row row{name, planned(more, 4).order_bytes - planned(one, 4).order_bytes - requests, taken};
            row.print();
            ok &= row.within();
        };
        Program program(0, 0, 5000), larger_program(0, 0, 5512);
        compare("512 more orders of one group in a program", program, larger_program, 0, used);
        compare("512 more orders of one group in a program, which waited for one another before", program,
                larger_program, 0, waiting(513, true) - waiting(1, true));
        state(kMadeEntry, "10");
        Script script(1, 5000), larger_script(1, 5512);
        compare("512 more orders of one group in a script", script, larger_script,
                512 * (sizeof(native_order::RequestDefinition) + 20 * sizeof(void*)), used);
    }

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
    {
        // An arena of standing drawings has room for what stands. Both other kinds keep each drawing
        // that the script removes, and no plan can know how many that will be.
        struct Labels final : Script {
            DrawingArena<LabelRec> labels;
            explicit Labels(DrawingArena<LabelRec> arena) : labels(std::move(arena)) {}
        };
        state(kEntry);
        const auto open = [](auto kind) {
            detail::keeps_removed_drawings = false; // as in a program that has made no arena yet
            Labels host{DrawingArena<LabelRec>{kind}};
            return planned(host, 2).open_places;
        };
        const std::uint32_t standing = open(StandingDrawings{}), counted = open(1000),
                            slots = open(drawing_bound(10));
        if (standing != 0 || counted != 512 || slots != 512) {
            std::cerr << "FAIL drawings: open_places=" << standing << " for standing ones, " << counted
                      << " with a count, " << slots << " in slots, expected 0, 512 and 512\n";
            ok = false;
        }
    }
    return ok ? 0 : 1;
} catch (const std::exception& error) {
    heap::recording = false;
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
