#include "adapter_rule_inputs.hpp"
#include "../src/source/pine_cohort_exposure.hpp"

#include <limits>
#include <unordered_map>

namespace {
using namespace adapter_inputs;
namespace exposure = pineforge::source::detail;

void sum(const char* name, std::size_t occurrences, std::size_t length,
         int path, std::optional<double> expected) {
    pineforge::source::OriginRoster origins;
    for (std::size_t i = 0; i < length; ++i)
        origins.push_back({{"entry", 1}, i < occurrences ? 1U : 2U});
    std::unordered_map<std::uint64_t, double> units{{1, 1.0}};
    const auto control = exposure::fold_cohort_exposure(origins, units);
    require(control.path == path && control.total == static_cast<double>(occurrences),
            "finite exposure did not count every matching opening on the requested path");
    units.at(1) = std::numeric_limits<double>::max();
    const auto result = exposure::fold_cohort_exposure(origins, units);
    require(result.path == path, "large units changed the fold path");
    compare(name, result.total, expected);
}
} // namespace

int main() {
    // expected value waits for the reading
    constexpr std::optional<double> absent{}, direct{}, sorted{}, selected{};
    const Adapter adapter;
    compare("missing entry", adapter.source_unclosed_qty_for("absent"), absent);
    sum("direct sum", 2, 2, 1, direct);
    sum("sorted sum", 2, 32, 2, sorted);
    // A single live ID with more occurrences than the sorting buffer.
    // Leave enough unmatched positions to exercise selection, not a scan.
    constexpr auto n = exposure::kCohortFoldStack + 1;
    sum("selected sum", n, (n + 1) * (n + 1), 3, selected);
}
