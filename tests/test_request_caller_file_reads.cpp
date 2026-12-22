// SPDX-License-Identifier: Apache-2.0
// A million request numbers lie on disk, 64 bytes each. A walk over all of them,
// ten thousand lookups at random places and a merge of the whole table must not
// bring the file into the memory of the process.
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
    static constexpr int sites = 10;
    using Key = PineStrategyHost::RequestCallerKey;

    // Every second slot of one of ten sites, so each number is a row of its own.
    static Key key(std::size_t number) {
        return {3, static_cast<std::int64_t>(number % sites), static_cast<std::int64_t>(number / sites * 2)};
    }
    static void add(PineStrategyHost& host, std::vector<std::uint64_t>& callers) {
        callers.push_back(host.request_caller_id(key(callers.size())));
    }
    static const auto& table(const PineStrategyHost& host) { return host.request_caller_ids_; }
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

struct Peak {
    std::size_t before = file_bytes(), most = before;
    void look() { most = std::max(most, file_bytes()); }
    std::size_t grown() const { return most - before; }
};

// The most that the walk and the lookups added to the resident file bytes.
std::size_t read_all(const Host& host, const std::vector<std::uint64_t>& callers) {
    const auto& table = Access::table(host);
    Peak peak;
    std::size_t rows = 0;
    table.for_each([&](const Access::Key& key, std::int64_t second, std::uint64_t caller) {
        const auto number = static_cast<std::size_t>(second / 2) * Access::sites + static_cast<std::size_t>(key.first);
        require(number < callers.size() && callers[number] == caller, "the walk changed a number");
        if (++rows % 100'000 == 0) peak.look();
    });
    require(rows == callers.size(), "walked rows=" + std::to_string(rows));
    peak.look();
    std::cout << "rows=" << rows << " walk added=" << peak.grown();
    std::uint64_t random = 4711;
    for (int i = 0; i < 10'000; ++i) {
        random = random * 6364136223846793005ULL + 1442695040888963407ULL;
        const auto number = static_cast<std::size_t>((random >> 20) % callers.size());
        require(table.find(Access::key(number)) == callers[number], "a lookup changed a number");
        if (i % 500 == 499) peak.look();
    }
    std::cout << " lookups added=" << peak.grown() << '\n';
    return peak.grown();
}
} // namespace

int main() try {
    constexpr std::size_t small = 20'000, large = 1'000'000, merged = (std::size_t{1} << 20) + 20'000;
    constexpr std::size_t allowed = 1024 * 1024;
    // The page window of a run that streams its report.
    const detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(
        CacheDefaults::default_history_bytes, std::string{}, 64 * 1024));
    Host host;
    std::vector<std::uint64_t> callers;
    while (callers.size() < small) Access::add(host, callers);
    read_all(host, callers); // brings in the code of all three steps
    while (callers.size() < large) Access::add(host, callers);
    const auto read = read_all(host, callers);

    // Past the next power of two every row is written once more.
    Peak merge;
    while (callers.size() < merged) {
        Access::add(host, callers);
        if (callers.size() % 1000 == 0) merge.look();
    }
    std::cout << "merge added=" << merge.grown() << '\n';
    require(Access::table(host).size() == merged && Access::table(host).full(),
            "NOT COMPARED rows=" + std::to_string(Access::table(host).size()));
    require(read <= allowed && merge.grown() <= allowed,
            "resident file bytes grew by " + std::to_string(std::max(read, merge.grown())) + ", allowed "
                + std::to_string(allowed));
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
