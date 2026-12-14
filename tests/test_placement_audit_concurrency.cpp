#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>
#include <thread>
#include <utility>

namespace {
namespace ps = pineforge::source;

// Reach the running host's placement table without adding a production accessor.
struct PlacementTag {
    using type = ps::PlacementTable ps::PineExecutionAdapter::*;
    friend type access(PlacementTag);
};
template<class Tag, typename Tag::type Member>
struct PrivateAccess {
    friend typename Tag::type access(Tag) { return Member; }
};
template struct PrivateAccess<PlacementTag, &ps::PineExecutionAdapter::placement_>;

class AuditHost final : public ps::PineStrategyHost {
public:
    explicit AuditHost(std::uint64_t key, AuditHost* peer = nullptr)
        : key_(key), peer_(peer) {}

    void execute() {
        const pineforge::Bar bar{1, 1, 1, 1, 1, 0};
        run(&bar, 1, "1", "1");
        assert(last_error().empty());
        assert(checked_);
    }

    void on_source_bar(const pineforge::Bar&) override {
        auto& table = adapter_.*access(PlacementTag{});
        ps::PlacementSnapshot row;
        row.source_id = "retired";
        row.command_sequence = key_;
        table.try_emplace(key_, std::move(row));
        const bool erased = table.erase(key_);
        assert(erased);
        const auto* view = ps::detail::placement_audit_tombstones(&table);
        assert(view && view->size() == 1 && view->front().first == key_);

        // Overlap the runs but order the accesses to the audit buffer. Even
        // on the broken build the failure does not depend on a data race.
        if (peer_) {
            std::thread worker(&AuditHost::execute, peer_);
            worker.join();
        }
        assert(view->size() == 1 && view->front().first == key_ &&
               "another run replaced the placement audit view");
        checked_ = true;
    }

private:
    std::uint64_t key_;
    AuditHost* peer_;
    bool checked_ = false;
};
} // namespace

int main() {
    AuditHost second(2);
    AuditHost first(1, &second);
    first.execute();
}
