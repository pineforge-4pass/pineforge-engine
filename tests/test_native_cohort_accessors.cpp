#include <pineforge/native_order.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::native_order;

constexpr std::vector<RequestHandle> CohortRoster::*members = &CohortRoster::origins;
constexpr std::vector<CohortReceipt> (WorkingRequestCore::*receipts)() const noexcept
    = &WorkingRequestCore::cohort_receipts;
constexpr std::map<std::uint64_t, CohortRoster> (WorkingRequestCore::*populated)() const noexcept
    = &WorkingRequestCore::nonempty_cohorts;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

bool same(const CohortReceipt& a, const CohortReceipt& b) {
    return a.operation == b.operation && a.status == b.status
        && a.cohort == b.cohort && a.origin == b.origin;
}

void compare(const WorkingRequestCore& core) {
    const auto r = core.cohort_receipts();
    const auto m = core.nonempty_cohorts();
    const auto view = core.cohort_receipt_view();
    require(std::equal(r.begin(), r.end(), view.begin(), view.end(), same), "retained receipts");
    const auto again = (core.*receipts)();
    const auto repeated = (core.*populated)();
    require(std::equal(r.begin(), r.end(), again.begin(), again.end(), same)
            && std::equal(m.begin(), m.end(), repeated.begin(), repeated.end(),
                [](const auto& a, const auto& b) {
                    return a.first == b.first && a.second.handle == b.second.handle
                        && a.second.origins == b.second.origins;
                }), "repeated calls return equal lists");

    auto entry = m.begin();
    std::size_t index = 0;
    for (const CohortRoster& row : core.cohorts()) {
        const std::vector<RequestHandle>& roots = row.origins;
        const auto origins = core.cohort_origins(row.handle);
        require(std::equal(roots.begin(), roots.end(), origins.begin(), origins.end()), "origins");
        const CohortRoster copy = core.cohorts()[index++];
        require(copy.handle == row.handle && copy.*members == roots, "indexed roster");
        if (roots.empty()) continue;
        require(entry != m.end() && entry->first == row.handle.value, "populated keys");
        const auto found = core.cohort_lookup().at(entry->first);
        require(entry->second.handle == row.handle && found.handle == row.handle
                && found.origins == entry->second.origins && entry->second.origins == roots,
                "populated origins");
        ++entry;
    }
    require(entry == m.end(), "extra populated keys");
}
} // namespace

int main() {
    WorkingRequestCore core({"accessors", 1});
    std::uint64_t number = 1, ordinal = 1;
    Request order{Transact{1}, "waiting", ""};
    order.trigger = Limit{10};
    const auto first = core.submit(order, 0, number, ordinal).handle.value();
    const auto second = core.submit(order, 0, number, ordinal).handle.value();
    const auto pair = core.cohort_open();
    core.cohort_add(pair, second);
    core.cohort_add(pair, first);
    core.cohort_open();
    compare(core);

    const pineforge::CacheDefaults::NativeWindows policy;
    const auto count = 1 + std::max(policy.order_cache_bytes / sizeof(RequestHandle),
                                    policy.request_window_bytes / sizeof(CohortReceipt));
    for (std::size_t i = 0; i < count; ++i) core.cohort_add(core.cohort_open(), first);
    const auto window = core.cohort_receipt_view();
    require(window.size() > window.capacity() && core.cohort_origins(pair).capacity() == 0,
            "both stores must spill");
    compare(core);
    require(core.retire_cohort_receipts(count / 2) == count / 2, "partial drain");
    compare(core);
    core.cohort_remove(pair, first);
    core.cohort_remove(pair, second);
    compare(core);
    core.retire_cohort_receipts(core.cohort_receipt_count());
    compare(core);
    core.cohort_add(pair, first);
    compare(core);
    WorkingRequestCore moved(std::move(core));
    compare(core);
    compare(moved);
    moved.reset({"accessors", 2});
    compare(moved);
}
