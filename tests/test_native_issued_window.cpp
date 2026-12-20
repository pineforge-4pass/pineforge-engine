#include <pineforge/cache_policy.hpp>
#include <pineforge/native_order.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace no = pineforge::native_order;

namespace {
using Range = std::pair<std::uint64_t, std::uint64_t>;
constexpr auto budget = pineforge::CacheDefaults::id_window_bytes;
constexpr auto rows = budget / sizeof(Range);

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void compare(const no::WorkingRequestCore& core, no::CohortHandle cohort,
             const std::vector<Range>& plain) {
    const auto& ranges = core.issued_incarnations();
    if (ranges.size() != plain.size())
        throw std::runtime_error("NOT COMPARED: issued count " + std::to_string(ranges.size())
                                 + ", plain count " + std::to_string(plain.size()));
    const auto bytes = ranges.capacity() * sizeof(Range);
    if (bytes > budget)
        throw std::runtime_error("issued ranges retained " + std::to_string(bytes)
                                 + " bytes, budget " + std::to_string(budget));
    for (std::size_t i = 0; i < plain.size(); ++i)
        require(ranges[i] == plain[i], "issued range differs from the plain list");

    // Every successor belongs to the first order's cohort. A priority never does.
    auto it = plain.begin();
    for (std::uint64_t n = 0; n <= plain.back().second + 1; ++n) {
        if (it != plain.end() && n > it->second) ++it;
        const bool issued = it != plain.end() && n >= it->first;
        require(core.cohort_contains(cohort, {core.identity(), n}) == issued,
                "issued lookup differs from the plain list");
    }
}
} // namespace

int main() {
    no::WorkingRequestCore core({"issued", 1});
    no::Request order{no::Transact{1.0}, "leg", ""};
    order.trigger = no::Limit{90.0};
    std::uint64_t next = 1, ordinal = 1;
    const auto first = core.submit(order, 0, next, ordinal);
    require(first.handle && first.handle->incarnation == 1, "missing first handle");
    auto live = *first.handle;
    const auto cohort = core.cohort_open();
    core.cohort_add(cohort, live);
    std::vector<Range> plain{{1, 1}};

    auto replace = [&](bool keep, bool direct) {
        no::ReplaceOptions options;
        options.keep_handle = keep;
        const auto expected = keep ? live.incarnation : next;
        no::ReplaceResult result;
        if (direct) {
            result = core.apply_replace(live, order, {}, next, ordinal, options).result;
            ++next;
            ++ordinal;
        } else {
            result = core.replace(live, order, 0, next, ordinal, std::nullopt, options);
        }
        require(result.successor && result.successor->incarnation == expected,
                "replacement reused a priority or skipped a handle");
        live = *result.successor;
    };

    for (std::size_t i = 1; i < 10 * rows; ++i) {
        const bool direct = i % 2 == 0;
        replace(true, !direct);
        const auto start = plain.back().second + 2;
        replace(false, direct);
        const bool extend = i % 3 == 1;
        if (extend) replace(false, !direct);
        plain.emplace_back(start, start + extend);
        require(next == plain.back().second + 1 && core.last_incarnation() == plain.back().second,
                "priority gap changed the next order number");
        core.retire_history(core.last_ordinal());
        if (plain.size() == rows) compare(core, cohort, plain);
    }
    no::WorkingRequestCore moved(std::move(core));
    compare(moved, cohort, plain);
    moved.reset({"issued", 2});
    require(moved.issued_incarnations().empty(), "reset retained an issued range");
}
