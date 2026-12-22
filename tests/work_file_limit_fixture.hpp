#pragma once

// A strategy that closes one trade on every bar, the smallest stores that the engine accepts
// for it, and a directory of its own for the files of its runs.
#include "report_sink_failure_fixture.hpp"

#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

namespace work_file_test {
using cr150_w1::Environment;
using cr150_w1::require;

inline constexpr const char* limit_variable = "PINEFORGE_WORK_FILE_LIMIT_BYTES";
// A limit that no run of these tests comes near.
inline constexpr const char* out_of_reach = "1000000000000";

// TMPDIR has to lie on a disk: the engine writes no work file to a memory file system.
class Folder {
    Environment arena_{"PF_SCRATCH_ARENA_FD", nullptr};
    Environment commands_{"PINEFORGE_COMMAND_SCRATCH_DIR", nullptr};
    Environment command_bytes_{"PINEFORGE_COMMAND_SCRATCH_MAX_BYTES", nullptr};
    std::unique_ptr<Environment> temporary_;

public:
    std::string path;

    Folder() {
        const char* parent = std::getenv("TMPDIR");
        auto name = std::string(parent && *parent ? parent : "/tmp") + "/pineforge-work-files-XXXXXX";
        require(::mkdtemp(name.data()) != nullptr, "NOT COMPARED: no directory for the work files");
        char* whole = ::realpath(name.c_str(), nullptr);
        require(whole != nullptr, "NOT COMPARED: the directory has no path");
        path = whole;
        std::free(whole);
        temporary_ = std::make_unique<Environment>("TMPDIR", path.c_str());
    }
    ~Folder() {
        temporary_.reset();
        ::unlink(sink().c_str());
        ::rmdir(path.c_str());
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    std::string sink() const { return path + "/report.sink"; }
};

struct Turning final : pineforge::source::PineStrategyHost {
    std::function<void()> each_bar;
    int bar = 0;

    Turning() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }
    void on_source_bar(const pineforge::Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        const bool up = bar % 2 == 0;
        strategy_entry(up ? "long" : "short", up, none, none, 10);
        if (each_bar) each_bar();
        ++bar;
    }
};

// The first order fills on the second bar, and the last position stays open. So this many
// bars close `trades` trades, and the report has one row more.
inline std::vector<pineforge::Bar> bars_for(int trades) {
    std::vector<pineforge::Bar> bars;
    for (int i = 0; i < trades + 2; ++i) {
        const double price = 100 + i % 8;
        bars.push_back({price, price + 1, price - 1, price, 1,
                        INT64_C(1704067200000) + i * INT64_C(60000)});
    }
    return bars;
}

inline void take_smallest_stores(pineforge::BacktestEngine& host, std::size_t bars) {
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = static_cast<std::int64_t>(bars);
    input.input_tf = input.script_tf = "1";
    pf_memory_plan_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    require(strategy_memory_plan_v1(&host, &input, &plan) == 0, "NOT COMPARED: no plan for the run");
    const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0, plan.store_minimum_bytes};
    const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
    require(strategy_set_cache_policy_v1(&host, &policy) == 0, "NOT COMPARED: the smallest stores are refused");
}

} // namespace work_file_test
