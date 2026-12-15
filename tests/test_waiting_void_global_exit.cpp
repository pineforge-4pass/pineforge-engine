#include "waiting_exit_fixture.hpp"

#include <algorithm>

namespace {
using namespace waiting_exit;
enum class Opening { Market, Priced, ParentFirst };

class VoidExit final : public Host {
public:
    explicit VoidExit(Opening opening) : Host(true), opening(opening) {}
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        need(bar == callbacks++, "missing or repeated chart bar");
        if (bar == 0) {
            need(physical_position().signed_units == 0 && pending_order_count() == 0,
                 "void exit requires a flat position and no pending parent");
            strategy_exit("Guard", "", 120, opening == Opening::ParentFirst ? 80 : absent);
            strategy_order("Park", true, 1, 50);
            park = working("Park");
            need(park != 0, "missing separate resting order");
        }
        if (bar == 1) {
            need(working("Park") == park, "unrelated resting order was withdrawn");
            strategy_entry("X", true, opening == Opening::Priced ? 96 : absent, absent, 3);
        }
    }
    void check(Checks& checks) const {
        need(last_run_status() == 0 && last_error().empty() && callbacks == 4 && openings == 1,
             "incomplete run or missing opening observation");
        const bool keep = opening == Opening::Priced;
        checks.equal("projected Guard at opening", projected_after, keep ? 1 : 0);
        checks.equal("original limit retained", waiting_after, keep);
        checks.equal("independent resting limit retained", working("Park"), park);
    }
private:
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != "X") return;
        need(fill.interval_index() == 2 && fill.opened_units == 3 && fill.closed_units == 0
             && working("Park") == park, "missing first entry beside separate resting parent");
        ++openings;
        pf_pending_order_v1_t row{};
        projected_after = projected("Guard", &row);
        waiting_after = projected_after == 1 && row.limit_price == 120 && row.from_entry[0] == '\0';
    }
    const Opening opening;
    std::uint64_t park = 0;
    int callbacks = 0, openings = 0, projected_after = -1;
    bool waiting_after = false;
};
} // namespace

int main() {
    using namespace waiting_exit;
    int status = 0;
    for (Opening opening : {Opening::Market, Opening::ParentFirst, Opening::Priced}) {
        const char* name = opening == Opening::Market ? "hidden void global at market opening"
            : opening == Opening::ParentFirst ? "void global parent cancelled first"
                                             : "hidden void global at priced opening";
        status = std::max(status, compare(name, [&](Checks& checks) {
            auto tape = bars<4>();
            if (opening == Opening::Priced)
                tape[2] = {95, 96, 94, 95, 1000, tape[2].timestamp};
            VoidExit host(opening);
            host.run(tape.data(), static_cast<int>(tape.size()));
            need(host.last_error().empty(), host.last_error().c_str());
            host.check(checks);
        }));
    }
    return status;
}
