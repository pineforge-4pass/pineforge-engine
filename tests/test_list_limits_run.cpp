// SPDX-License-Identifier: Apache-2.0
// Where a run's own matrices and maps end: at a converted script's defaults, nowhere in a
// native program, and where the caller says in both. The state hash of a run names a bound
// only when it isn't the default of its host.
#include <pineforge/map.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

int failures = 0;

template <class Value>
void expect(const std::string& name, const Value& found, const Value& expected) {
    if (found == expected) return;
    ++failures;
    std::cerr << "FAIL " << name << ": expected " << expected << ", got " << found << '\n';
}

// What the caller sets before it makes a strategy. Nothing leaves the default.
struct Caller {
    std::optional<std::int64_t> array, matrix, map;
};

void choose(const Caller& caller) {
    using Setter = int (*)(const std::int64_t*, char*, std::size_t);
    const std::pair<Setter, const std::optional<std::int64_t>&> settings[] = {
        {pf_array_elements_limit_set_checked, caller.array},
        {pf_matrix_elements_limit_set_checked, caller.matrix},
        {pf_map_pairs_limit_set_checked, caller.map}};
    for (const auto& [setter, number] : settings) {
        char error[256]{};
        if (setter(number ? &*number : nullptr, error, sizeof error) != PF_SETTINGS_OK)
            throw std::runtime_error(std::string("a setting was refused: ") + error);
    }
}

std::vector<Bar> minutes(int count) {
    std::vector<Bar> chart;
    for (int i = 0; i < count; ++i)
        chart.push_back({100, 101, 99, 100, 1, 1704067200000LL + i * 60000});
    return chart;
}

// The two plain hosts do their work on the first of three bars.
struct Script : source::PineStrategyHost {
    static constexpr int chart_bars = 3;
    const std::function<void()> work;
    int bars = 0;

    explicit Script(std::function<void()> first) : work(std::move(first)) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        if (bars++ == 0) work();
    }
    void start(const std::vector<Bar>& chart) {
        run(chart.data(), static_cast<int>(chart.size()), "1", "1");
    }
};

// One script that does its work in a request: in the first three-minute bar of its own symbol.
// The kernel steps the request on a plain chart, the script's host steps it itself when the
// bars are magnified.
template <bool magnified>
struct Request final : Script {
    static constexpr int chart_bars = 6;
    int requested = 0;
    bool by_kernel = false;

    using Script::Script;
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "3", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool complete) override {
        if (!complete || requested++ != 0) return;
        const auto view = native_state();
        by_kernel = view.spec && !view.spec->subscriptions.empty();
        work();
    }
    void on_source_bar(const Bar&) override { ++bars; }
    void start(const std::vector<Bar>& chart) {
        run(chart.data(), static_cast<int>(chart.size()), "1", "1", magnified, 4,
            MagnifierDistribution::ENDPOINTS);
        if (!requested || by_kernel == magnified)
            throw std::runtime_error("NOT COMPARED: the request did not go the way it should");
    }
};
using KernelStep = Request<false>;
using HostStep = Request<true>;

struct Native final : NativeStrategyHost {
    static constexpr int chart_bars = 3;
    const std::function<void()> work;
    int bars = 0;

    explicit Native(std::function<void()> first) : work(std::move(first)) {}
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bars++ == 0) work();
    }
    void start(const std::vector<Bar>& chart) {
        NativeRunSpec spec;
        spec.identity.session_key = "list-limits";
        spec.identity.run_number = 1;
        spec.input_tf = spec.script_tf = "1";
        spec.ticker = "MOCK";
        spec.tickerid = "TEST:MOCK";
        spec.type = "crypto";
        spec.currency = "USDT";
        spec.basecurrency = "ETH";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        if (configure_native(spec).status != NativeSetupStatus::Applied)
            throw std::runtime_error("NOT COMPARED: the native host was not set up");
        run(chart.data(), static_cast<int>(chart.size()));
    }
};

struct Outcome {
    std::string stop;  // code, arguments and text, or nothing
    std::uint64_t hash = 0;
};

// The caller takes its numbers back before the run, as both programs do.
template <class Host>
Outcome ran(const Caller& caller, std::function<void()> work, std::size_t* array_room = nullptr) {
    choose(caller);
    Host host(std::move(work));
    choose({});
    host.start(minutes(Host::chart_bars));
    if constexpr (std::is_same_v<Host, Script>)
        if (array_room) *array_room = host.array_elements_limit();

    BacktestEngine* handle = &host;
    Outcome end;
    end.hash = strategy_broker_state_hash(handle);
    if (const char* code = strategy_get_last_error_code(handle); code && *code)
        end.stop = std::string(code) + ' ' + strategy_get_last_error_args(handle) + ' '
            + strategy_get_last_error(handle);
    if (end.stop.empty() != (host.bars == Host::chart_bars))
        throw std::runtime_error("NOT COMPARED: " + std::to_string(host.bars) + " bars, " + end.stop);
    return end;
}

template <class Host>
std::string matrix_of(int cells, const Caller& caller) {
    return ran<Host>(caller, [cells] { (void)NumericMatrix::new_(1, cells); }).stop;
}

template <class Host>
std::string map_of(int pairs, const Caller& caller) {
    return ran<Host>(caller, [pairs] {
        auto map = PineMap<int, int>::new_();
        for (int i = 0; i < pairs; ++i) (void)map.put(i, i);
    }).stop;
}

// The bounds of an array, a matrix and a map that are made now.
std::string bounds() {
    const auto& limits = detail::list_limits();
    return std::to_string(limits.array.maximum()) + ' ' + std::to_string(limits.matrix.maximum())
        + ' ' + std::to_string(limits.map.maximum());
}

// The same, and the bar that a map names which is full now.
std::string here() {
    try {
        detail::map_capacity_error(1, 2);
    } catch (const MapCapacityError& full) {
        return bounds() + ", bar " + std::to_string(full.bar_index);
    }
}

// Those of the first bar.
template <class Host>
std::string in_force(const Caller& caller, std::size_t* array_room = nullptr) {
    std::string found;
    (void)ran<Host>(caller, [&found] { found = bounds(); }, array_room);
    return found;
}

std::string matrix_stop(const std::string& most) {
    return R"(pine_runtime_limit {"limit":"matrix_elements","max":)" + most
        + "} Matrix is too large. Maximum size of the matrix is " + most + " elements.";
}

std::string map_stop(int most) {
    const auto end = std::to_string(most), next = std::to_string(most + 1);
    return R"(pine_map_capacity_exceeded {"bar_index":0,"code":"RE10070","currSize":)" + next
        + ",\"maxSize\":" + end + "} Error on bar 0: A map cannot have more than " + end
        + " key-value pairs. The current size is " + next + '.';
}

const std::string goes_on;

// The script's defaults are the ends that TradingView has.
void script() {
    std::size_t room = 0;
    expect("script, no setting", in_force<Script>({}, &room), std::string("100000 100000 50000"));
    expect("script, no setting: room of an array", room, std::size_t{100000});
    expect("script, zeros", in_force<Script>({0, 0, 0}, &room), std::string("0 0 0"));
    expect("script, zeros: room of an array", room, std::numeric_limits<std::size_t>::max());
    expect("script, numbers", in_force<Script>({60001, 60002, 60003}, &room),
           std::string("60001 60002 60003"));
    expect("script, numbers: room of an array", room, std::size_t{60001});

    expect("script, matrix at its default", matrix_of<Script>(100000, {}), goes_on);
    expect("script, matrix past its default", matrix_of<Script>(100001, {}), matrix_stop("100000"));
    expect("script, matrix without an end", matrix_of<Script>(100001, {{}, 0, {}}), goes_on);
    expect("script, matrix at 60,000", matrix_of<Script>(60000, {{}, 60000, {}}), goes_on);
    expect("script, matrix past 60,000", matrix_of<Script>(60001, {{}, 60000, {}}),
           matrix_stop("60000"));
    expect("script, map at 3", map_of<Script>(3, {{}, {}, 3}), goes_on);
    expect("script, map past 3", map_of<Script>(4, {{}, {}, 3}), map_stop(3));
}

// A script's lists end at the same place whoever steps the request that makes them.
template <class Step>
void request(const std::string& step) {
    expect(step + ", no setting", in_force<Step>({}), std::string("100000 100000 50000"));
    expect(step + ", numbers", in_force<Step>({60001, 60002, 60003}),
           std::string("60001 60002 60003"));
    expect(step + ", matrix past its default", matrix_of<Step>(100001, {}), matrix_stop("100000"));
    expect(step + ", matrix without an end", matrix_of<Step>(100001, {{}, 0, {}}), goes_on);
    expect(step + ", map at 3", map_of<Step>(3, {{}, {}, 3}), goes_on);
    expect(step + ", map past 3", map_of<Step>(4, {{}, {}, 3}), map_stop(3));
}

// Two hosts that make their lists in the constructor.
struct EarlyScript final : Script {
    const std::string found = bounds();
    EarlyScript() : Script([] {}) {}
};
struct EarlyNative final : NativeStrategyHost {
    const std::string found = bounds();
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

// Such a list ends where those of the bars do, and a script leaves its ends to nobody else.
void constructor() {
    const std::string usual = "100000 100000 50000", none = "0 0 0";
    choose({});
    expect("constructor of a script", EarlyScript().found, usual);
    expect("constructor of a native host after it", EarlyNative().found, none);
    choose({0, 0, 0});
    expect("constructor of a script, zeros", EarlyScript().found, none);
    choose({1, 2, 3});
    expect("constructor of a native host, numbers", EarlyNative().found, std::string("1 2 3"));

    choose({});
    EarlyScript script;
    choose({});
    expect("the program after a setting", bounds(), none);
    EarlyScript second;
    second.start(minutes(EarlyScript::chart_bars));
    expect("the program after a run", bounds(), none);
}

// A native program has only the ends that it sets.
void native() {
    expect("native, no setting", in_force<Native>({}), std::string("0 0 0"));
    expect("native, numbers", in_force<Native>({60001, 60002, 60003}),
           std::string("60001 60002 60003"));
    expect("native, map past a script's default", map_of<Native>(50001, {}), goes_on);
    expect("native, matrix past a script's default", matrix_of<Native>(100001, {}), goes_on);
    expect("native, map past 3", map_of<Native>(4, {{}, {}, 3}), map_stop(3));
    expect("native, matrix past 3", matrix_of<Native>(4, {{}, 3, {}}), matrix_stop("3"));
}

// The order of the first bar fills inside the call of the second, and the script hears of the
// fill there, before it calculates.
struct Trader final : Script {
    std::string told, calculated;
    Trader() : Script([this] { strategy_entry("long", true); }) {}
    void on_native_applied_event(const native_order::ExecutionAppliedEvent&,
                                 const NativeDecisionContext&) override { told = here(); }
    void on_source_bar(const Bar& bar) override {
        Script::on_source_bar(bar);
        if (bars == 2) calculated = here();
    }
};

// A call inside a call has the bounds and the bar of its own run, and the outer one then has
// again what it had.
void inside() {
    const std::string usual = "100000 100000 50000, bar 1", outer = "1 0 3, bar 0";
    choose({});
    Trader script;
    script.start(minutes(Trader::chart_bars));
    expect("a script that hears of its fill", script.told, usual);
    expect("the same script behind the fill", script.calculated, usual);

    std::string before, within, after;
    (void)ran<Native>({1, {}, 3}, [&] {
        before = here();
        Trader inner;
        inner.start(minutes(Trader::chart_bars));
        within = inner.told;
        after = here();
    });
    expect("a native program", before, outer);
    expect("a script that it runs in its call", within, std::string("1 100000 3, bar 1"));
    expect("the native program behind that script", after, outer);
}

// A call that ends by an exception leaves the program what it had before the run.
void stopped() {
    const std::function<void()> stop = [] { throw std::runtime_error("stop"); };
    choose({1, 2, 3});
    Native native(stop);
    Script script(stop);
    choose({});
    const auto behind = [](auto& host) {
        host.start(minutes(3));
        return std::to_string(host.bars) + " bar, then " + here();
    };
    const std::string nothing = "1 bar, then 0 0 0, bar -1";
    expect("the program after a native run that stops", behind(native), nothing);
    expect("the program after a script that stops", behind(script), nothing);
}

template <class Host>
void hashes(const std::string& host, const Caller& defaults, const std::vector<Caller>& others) {
    const auto hash = [](const Caller& caller) { return ran<Host>(caller, [] {}).hash; };
    const auto usual = hash({});
    expect(host + ", the defaults as numbers", hash(defaults), usual);
    std::set<std::uint64_t> different{usual};
    for (const auto& caller : others) different.insert(hash(caller));
    expect(host + ", hashes that differ", different.size(), others.size() + 1);
}

// Each other bound of each kind has a hash of its own, and so has a script without one.
void hash() {
    hashes<Script>("script", {100000, 100000, 50000}, {
        {0, {}, {}}, {{}, 0, {}}, {{}, {}, 0},
        {60000, {}, {}}, {{}, 60000, {}}, {{}, {}, 60000}, {{}, {}, 60001}});
    hashes<Native>("native", {0, 0, 0}, {
        {60000, {}, {}}, {{}, 60000, {}}, {{}, {}, 60000}, {{}, {}, 60001}});
}
} // namespace

int main(int argc, char** argv) try {
    const std::string part = argc == 2 ? argv[1] : "";
    if (part == "script") script();
    else if (part == "request") {
        request<KernelStep>("request, the kernel's step");
        request<HostStep>("request, the host's own step");
    } else if (part == "constructor") constructor();
    else if (part == "native") native();
    else if (part == "inside") inside();
    else if (part == "stopped") stopped();
    else if (part == "hash") hash();
    else {
        std::cerr << "NOT COMPARED: name script, request, constructor, native, inside, stopped "
                     "or hash\n";
        return 2;
    }
    return failures ? 1 : 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
