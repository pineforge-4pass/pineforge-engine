#include "waiting_exit_fixture.hpp"

#include <algorithm>

namespace {
using namespace waiting_exit;

class Reissue final : public Host {
public:
    explicit Reissue(bool split) : Host(false, 2), split(split) {}
    void issue(bool per_entry, const char* comment) {
        // The two lots filled at 100 and 102. Forty ticks place separate
        // targets ten points above those prices; 130 is one book order.
        strategy_exit("Guard", "", per_entry ? absent : 130, absent, absent, absent, absent, 100, comment,
                      absent, {}, per_entry ? 40 : absent);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        need(bar == callbacks++, "missing or repeated chart bar");
        if (bar == 0) strategy_entry("A", true, absent, absent, 2);
        if (bar == 1) strategy_entry("B", true, absent, absent, 3);
        if (bar == 2) {
            const auto lots = native_open_lots(100);
            need(lots.size() == 2 && lots[0].entry_label == "A" && lots[0].entry_price == 100
                 && lots[1].entry_label == "B" && lots[1].entry_price == 102,
                 "expected two distinct opening prices");
            issue(!split, "old");
        }
        if (bar == 3) {
            strategy_order("Park", true, 1, 50);
            park = working("Park");
            need(park && targets(!split, "old") == (split ? 1 : 2),
                 "wrong initial whole or per-entry bracket");
            issue(split, "new");
            new_live = targets(split, "new");
            need(working("Park") == park, "reissue changed the independent limit");
            pf_pending_order_v1_t first{};
            new_projected = projected("Guard", &first) > 0 && std::string(first.comment) == "new";
        }
    }
    void check(Checks& checks) const {
        need(last_run_status() == 0 && last_error().empty() && callbacks == 5 && park,
             "missing completed reissue");
        checks.equal("live new limits", new_live, split ? 2 : 1);
        checks.equal("new definition in projection", new_projected, true);
        checks.equal("surviving targets", targets(split, "new"), new_live);
    }
private:
    const bool split;
    // A whole target is one price across the two lots.
    int targets(bool per_entry, const char* comment) const {
        double lower = 0, upper = 0;
        link_.standing_orders([&](const auto& row) {
            if (row.id != "Guard") return true;
            need(row.comment == comment, "stale exit after replacement");
            need(per_entry ? row.limit == 110 || row.limit == 112 : row.limit == 130,
                 "wrong replacement price");
            (row.limit == 112 ? upper : lower) += row.units;
            return true;
        });
        need(lower == (per_entry ? 2 : 5) && upper == (per_entry ? 3 : 0),
             "targets did not cover both lots");
        return (lower > 0) + (upper > 0);
    }
    std::uint64_t park = 0;
    int callbacks = 0, new_live = 0;
    bool new_projected = false;
};
} // namespace

int main() {
    using namespace waiting_exit;
    int status = 0;
    for (bool split : {true, false}) {
        status = std::max(status, compare(split ? "hidden whole bracket split by entry"
                                               : "hidden per-entry bracket replaced by whole",
            [&](Checks& checks) {
                auto tape = bars<5>();
                tape[2] = {102, 103, 101, 102, 1000, tape[2].timestamp};
                Reissue host(split);
                host.run(tape.data(), static_cast<int>(tape.size()));
                need(host.last_error().empty(), host.last_error().c_str());
                host.check(checks);
            }));
    }
    return status;
}
