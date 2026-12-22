// SPDX-License-Identifier: Apache-2.0
// A run that streams its report keeps its shared pages and its order pools in
// small windows. A total limit, however high, must not make them larger.
#include "acceptance_sink_fixture.hpp"
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using detail::Store;

constexpr std::array<std::pair<Store, const char*>, 4> stores{{
    {Store::pages, "pages"}, {Store::orders, "orders"},
    {Store::matches, "matches"}, {Store::definitions, "definitions"}}};

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

class Turns final : public source::PineStrategyHost {
public:
    Turns() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        run_store = detail::ScratchRun::current();
        strategy_entry(bar_index_ % 2 ? "right" : "left", bar_index_ % 2 == 0);
    }
    std::shared_ptr<detail::ScratchRun> run_store;
};

struct Reading {
    std::array<std::size_t, stores.size()> peaks{};
    std::string report;
};

// A total of zero sets no limit.
Reading run(std::uint64_t total, const std::vector<Bar>& bars) {
    // Without a limit the stores are counted only while they are observed.
    struct Observe {
        bool previous = std::exchange(detail::StoreMemory::observe, true);
        ~Observe() { detail::StoreMemory::observe = previous; }
    } observe;
    Turns host;
    if (total) {
        const pf_cache_policy_entry_v1 entry{PF_CACHE_KIND_TOTAL_MEMORY, 0, total};
        const pf_cache_policy_v1 policy{sizeof(policy), 1, 1, &entry, {}};
        require(strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&host), &policy) == 0,
                "NOT COMPARED refused total=" + std::to_string(total));
    }
    const acceptance_sink::File sink;
    sink.install(host, true);
    host.run(bars.data(), static_cast<int>(bars.size()));
    acceptance_sink::Report report;
    host.fill_report(&report.value);
    require(!host.last_run_status() && host.last_error().empty(),
            "NOT COMPARED run status=" + std::to_string(host.last_run_status()) +
            " error='" + host.last_error() + "'");
    sink.completed(host);
    require(host.run_store && host.run_store->memory(), "NOT COMPARED missing run counters");
    Reading reading{{}, sink.bytes()};
    for (std::size_t i = 0; i < stores.size(); ++i)
        reading.peaks[i] = host.run_store->memory()->peak(stores[i].first);
    return reading;
}
} // namespace

int main() try {
    std::vector<Bar> bars;
    for (int i = 0; i < 384; ++i) {
        const auto p = 80.0 + (i % 17) * 0.25;
        bars.push_back({p, p + 1, p - 1, p + 0.125, 10, 1704067200000LL + i * 60000LL});
    }
    const auto unlimited = run(0, bars);
    bool ok = true;
    for (const std::uint64_t mib : {64, 256, 1024, 8192}) {
        const auto limited = run(mib * 1024 * 1024, bars);
        require(limited.report == unlimited.report, "report differs, MiB=" + std::to_string(mib));
        for (std::size_t i = 0; i < stores.size(); ++i) {
            const auto usual = unlimited.peaks[i], held = limited.peaks[i];
            std::cout << "MiB=" << mib << " store=" << stores[i].second
                      << " peak=" << held << " without a limit=" << usual << '\n';
            require(usual > 0, std::string("NOT COMPARED unused store ") + stores[i].second);
            if (held > usual) {
                std::cerr << "FAIL MiB=" << mib << ' ' << stores[i].second << " peak=" << held
                          << " above " << usual << " without a limit\n";
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
