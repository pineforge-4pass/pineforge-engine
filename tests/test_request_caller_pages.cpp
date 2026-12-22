// SPDX-License-Identifier: Apache-2.0
// Ten request sites take turns and most of their caller numbers are on disk.
// The next slot of a site is in none of those rows. Asking for its number
// must not search them: every place a search reads stays mapped, and the
// process holds it as memory.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace pineforge::source {
struct RequestTextTestAccess {
    static std::uint64_t caller(PineStrategyHost& host, std::uint8_t kind, int site, std::int64_t slot) {
        return host.request_caller_id({kind, site, slot, 0, 0, {}});
    }
    static std::size_t rows(const PineStrategyHost& host) { return host.request_caller_ids_.size(); }
    static bool full(const PineStrategyHost& host) { return host.request_caller_ids_.full(); }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
using Access = source::RequestTextTestAccess;

struct Host final : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {}
};

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

// Resident bytes that belong to files, exact at the time of the call.
std::size_t file_bytes() {
    std::ifstream in("/proc/self/smaps_rollup");
    std::size_t resident = 0, anonymous = 0;
    for (std::string line; std::getline(in, line);) {
        std::istringstream row(line);
        std::string name;
        std::size_t kib = 0;
        if (!(row >> name >> kib)) continue;
        if (name == "Rss:") resident = kib;
        if (name == "Anonymous:") anonymous = kib;
    }
    require(resident > anonymous, "NOT COMPARED no page counts");
    return (resident - anonymous) * 1024;
}
} // namespace

int main() try {
    constexpr int sites = 10, warm = 2000, slots = 40000, sampled = 997;
    // The page window of a run that streams its report.
    const detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(
        CacheDefaults::default_history_bytes, std::string{}, 64 * 1024));
    Host host;
    std::vector<std::uint64_t> callers;
    std::size_t before = 0, peak = 0;
    for (int slot = 0; slot < slots; ++slot) {
        if (slot == warm) before = peak = file_bytes();
        else if (slot > warm && slot % 500 == 0) peak = std::max(peak, file_bytes());
        // One more number at every third slot, so no site keeps a fixed step.
        if (slot % 3 == 0) Access::caller(host, 5, sites, slot / 3);
        for (int site = 0; site < sites; ++site) {
            const auto caller = Access::caller(host, 3, site, slot);
            if (slot % sampled == 0) callers.push_back(caller);
        }
    }
    const std::size_t rows = Access::rows(host), table = rows * 64, grown = peak - before;
    require(rows == static_cast<std::size_t>(sites) * slots + (slots + 2) / 3 && Access::full(host),
            "NOT COMPARED rows=" + std::to_string(rows));
    std::cout << "rows=" << rows << " table bytes=" << table << " resident growth=" << grown << '\n';
    // Every number given out earlier is still found.
    std::size_t at = 0;
    for (int slot = 0; slot < slots; slot += sampled)
        for (int site = 0; site < sites; ++site)
            require(Access::caller(host, 3, site, slot) == callers[at++],
                    "site " + std::to_string(site) + " slot " + std::to_string(slot) + " changed its number");
    require(Access::rows(host) == rows, "a known slot got a second number");
    require(grown <= 3 * 1024 * 1024, "resident growth=" + std::to_string(grown) + " above 3145728");
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
