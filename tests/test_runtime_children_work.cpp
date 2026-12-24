// SPDX-License-Identifier: Apache-2.0
// The work before the first finer bar doesn't grow with the number of them:
// the turning points are not looked for in every equal time.
#include <pineforge/runtime_children.hpp>

#include <cstdint>
#include <cstdio>

namespace pineforge::internal {
extern thread_local std::uint64_t child_time_quotients_for_test;
}

int main() {
    using namespace pineforge;
    // The turning points lie at one seventh and at five sevenths of the path.
    const Bar bar{100, 101, 97, 99, 1440, 0};
    int failures = 0;
    for (const int ratio : {5, 60, 1440, 1000000, 2147483647}) {
        const auto start = internal::child_time_quotients_for_test;
        const auto children = runtime_children(bar, {ratio, 60});
        const auto first = children.begin();
        const auto quotients = internal::child_time_quotients_for_test - start;
        std::printf("ratio %d: %llu quotients before the first child, which closes at %.17g\n", ratio,
                    static_cast<unsigned long long>(quotients), first->close);
        // Two turning points, a try and a finer time for each, and the first two equal times.
        if (quotients == 0 || quotients > 8) ++failures;
    }
    if (failures) std::fprintf(stderr, "%d ratios need too many quotients\n", failures);
    return failures ? 1 : 0;
}
