#define PINEFORGE_TEST_ALLOCATION_BYTES
#define PINEFORGE_TEST_ALLOCATION_CENSUS
#include "global_allocation_replacement.hpp"
#include <pineforge/native_order.hpp>

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace {
namespace no = pineforge::native_order;
using Operation = no::CohortReceiptOperation;
using Status = no::CohortReceiptStatus;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

bool same(const no::CohortReceipt& a, const no::CohortReceipt& b) {
    return a.operation == b.operation && a.status == b.status
        && a.cohort == b.cohort && a.origin == b.origin;
}

void population(std::size_t count) {
    const pineforge::CacheDefaults::NativeWindows policy;
    no::WorkingRequestCore core({"cohort budget", count});
    std::uint64_t number = 1, ordinal = 1;
    no::Request order{no::Transact{1}, "waiting", ""};
    order.trigger = no::Limit{10};
    std::vector<no::RequestHandle> roots;
    for (std::size_t i = 0; i < count; ++i) {
        roots.push_back(core.submit(order, 0, number, ordinal).handle.value());
        core.retire_history(core.last_ordinal());
    }
    const auto wide = core.cohort_open();
    std::vector<no::CohortReceipt> expected;
    expected.reserve(2 * count + 8);
    const auto before = global_allocation::live_bytes;
    // Count only the core's retained allocations, including the first cold read.
    global_allocation::recording = true;
    for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
        core.cohort_add(wide, *it);
        require(same(core.cohort_receipt_view().back(), {Operation::Add, Status::Applied, wide, *it}),
                "wide roster receipt");
        require(core.retire_cohort_receipts(core.cohort_receipt_count()) == 1, "window drain");
    }
    const auto wide_bytes = global_allocation::live_bytes - before;
    require(wide_bytes <= policy.order_cache_bytes + sizeof(no::CohortReceipt),
            "one roster exceeded the order byte budget");
    for (std::size_t i = 0; i < count; ++i) {
        const auto group = core.cohort_open();
        require(group.value == i + 2, "group sequence");
        core.cohort_add(group, roots[i]);
        expected.push_back({Operation::Add, Status::Applied, group, roots[i]});
        core.cohort_add(group, roots[i]);
        expected.push_back(expected.back());
    }
    global_allocation::recording = false;
    const auto root = roots[count / 2];
    const auto alias = core.replace(root, order, 0, number, ordinal).successor.value();
    require(core.cancel(alias, ordinal).status == no::CancelStatus::Cancelled, "end alias");
    core.retire_history(core.last_ordinal());
    global_allocation::recording = true;
    require(core.cohort_contains(wide, alias) && core.cohort_contains(wide, root),
            "ended alias lost its root");
    core.cohort_add(wide, alias);
    expected.push_back({Operation::Add, Status::TerminalOrigin, wide, alias});
    core.cohort_remove(wide, alias);
    expected.push_back({Operation::Remove, Status::Applied, wide, alias});
    core.cohort_remove(wide, root);
    expected.push_back({Operation::Remove, Status::Applied, wide, root});
    const no::RequestHandle foreign{{core.identity().session_key, count + 1}, 1};
    core.cohort_add(wide, foreign);
    expected.push_back({Operation::Add, Status::UnknownOrigin, wide, foreign});
    core.cohort_remove({}, foreign);
    expected.push_back({Operation::Remove, Status::InvalidHandle, {}, foreign});
    require(!core.cohort_contains(wide, alias), "removed alias still present");
    const no::CohortHandle first{2};
    core.cohort_remove(first, roots.front());
    expected.push_back({Operation::Remove, Status::Applied, first, roots.front()});
    require(core.cohort_origins(first).empty() && !core.cohort_contains(first, roots.front()),
            "empty group still answers a member");
    core.cohort_add(first, roots.front());
    expected.push_back({Operation::Add, Status::Applied, first, roots.front()});
    const auto again = core.cohort_lookup().at(first.value);
    require(again.origins.size() == 1 && *again.origins.begin() == roots.front(),
            "reopened membership");

    std::size_t row = 0;
    for (const auto& roster : core.cohort_lookup()) {
        require(roster.handle.value == row + 1, "roster order");
        if (row == 0) {
            auto position = roots.begin();
            for (const auto& origin : roster.origins) {
                if (position != roots.end() && *position == root) ++position;
                require(position != roots.end() && origin == *position++, "wide member order");
            }
            require(position == roots.end() && roster.origins.size() == count - 1, "wide size");
        } else {
            require(row <= count && roster.origins.size() == 1
                    && *roster.origins.begin() == roots[row - 1], "singleton roster");
            require(core.cohort_contains(roster.handle, roots[row - 1]), "singleton membership");
        }
        ++row;
    }
    require(row == count + 1, "missing roster");
    for (const auto& origin : roots)
        require(core.cohort_contains(wide, origin) == (origin != root), "wide membership");
    const auto compare = [&](std::size_t first) {
        require(core.cohort_receipt_base() == count + first
                && core.cohort_receipt_count() == count + expected.size(), "receipt positions");
        std::size_t i = first;
        for (const auto& receipt : core.cohort_receipt_view())
            require(i < expected.size() && same(receipt, expected[i++]), "retained receipt");
        require(i == expected.size(), "missing receipt");
    };
    compare(0);
    const auto kept = global_allocation::live_bytes - before;
    require(kept <= policy.order_cache_bytes + policy.request_window_bytes,
            "groups and retained receipts exceeded their byte budgets");
    require(core.retire_cohort_receipts(2 * count + 1) == count + 1, "partial drain");
    compare(count + 1);
    const auto end = core.cohort_receipt_count();
    require(core.retire_cohort_receipts(end) == expected.size() - count - 1, "full drain");
    core.cohort_remove(first, roots.front());
    require(core.cohort_receipt_base() == end && core.cohort_receipt_count() == end + 1
            && same(core.cohort_receipt_view().front(),
                    {Operation::Remove, Status::Applied, first, roots.front()}), "append after drain");
    global_allocation::recording = false;
}
} // namespace

int main() {
    constexpr std::size_t small = 384;
    population(small);
    population(10 * small);
}
