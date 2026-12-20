// A call that replaces a member of a cancel group ends the group's other
// waiting members in the run journal, in the calculation of that call.
//
// One id, one order (docs/order-machine.md, rule 5d): a call of an id whose
// older order still waits makes a new order and removes the older one. Its
// cancel group goes too unless the new order has units and the same
// function, kind and group. The Pine order link keeps its own book and
// reports it to the run journal: an AcceptedEvent for each new order, one
// CancelledEvent with reason User for the older order the call removed, and
// one CancelledEvent with reason Group for each accepted member that left
// with the removed order's cancel group. A call with the same function,
// group, prices and units keeps its order and its place (rule 5b): no new
// acceptance and no cancel.
//
// The script, on bars of O 100, H 102, L 98, C 100 (no long limit below 98
// and no long stop above 102 fills):
//   Bar 0:          strategy.entry "A", long, limit 90, cancel group "G";
//                   strategy.entry "B", long, limit 91, cancel group "G".
//   Every bar:      strategy.entry "C", long, limit 80, no group: the same
//                   order each time, so from bar 1 on each call keeps it.
//   Bar kReplace:   strategy.entry "A", long, stop 110, cancel group "G":
//                   another kind, so a new order replaces the one of bar 0
//                   and the group "G" goes with it, "B" included.
// Nothing fills. So the journal holds exactly one CancelledEvent for "A"
// (reason User, the request accepted on bar 0, before the second acceptance
// of "A") and one for "B" (reason Group, the request accepted on bar 0),
// both committed during bar kReplace (read at bar kReplace + 1), and none
// for "C", which is accepted once.
//
// What the test reads: the run's journal through the public event reader
// NativeStrategyHost::native_events (include/pineforge/native_host.hpp), read
// at every bar's source callback from the last ordinal read, as
// tests/test_adapter_live_state_equivalence.cpp reads it.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr int kReplace = 2;
constexpr int kBars = kReplace + 3;
constexpr std::int64_t kStart = 1704067200000LL;  // 2024-01-01 00:00 UTC
constexpr std::int64_t kMinute = 60000LL;
constexpr double kMid = 100.0;   // every bar opens and closes here
constexpr double kRange = 2.0;   // bars: O 100, H 102, L 98, C 100
constexpr int kCancelGroup = 1;  // oca_type: cancel
const char* const kGroup = "G";
const char* const kReplacedId = "A";
const char* const kSiblingId = "B";
const char* const kHeldId = "C";

struct Checks {
    int failures = 0;

    void require(bool value, const std::string& label) {
        if (!value) {
            ++failures;
            std::fprintf(stderr, "FAIL %s\n", label.c_str());
        }
    }
    void count(long long actual, long long expected, const std::string& label) {
        if (actual != expected) {
            ++failures;
            std::fprintf(stderr, "FAIL %s expected %lld, got %lld\n", label.c_str(), expected,
                         actual);
        }
    }
};

// What the run wrote to the journal about one id.
struct Rows {
    std::size_t accepts = 0;
    native_order::RequestHandle first_accept{};  // the request accepted first
    std::uint64_t second_accept = 0;             // the ordinal of the second acceptance
    std::size_t cancels = 0;
    native_order::RequestHandle cancelled{};     // the request the first cancel ends
    std::uint64_t cancel = 0;                    // its ordinal
    native_order::CancelReason reason = native_order::CancelReason::Superseded;
    int cancel_read_bar = -1;                    // the bar whose callback read it
};

class GroupHost final : public source::PineStrategyHost {
public:
    GroupHost() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.pyramiding = 1;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == last_bar_) return;
        last_bar_ = i;
        read(i);
        if (i == 0) {
            strategy_entry(kReplacedId, true, 90.0, kNaN, 1.0, {}, kGroup, kCancelGroup);
            strategy_entry(kSiblingId, true, 91.0, kNaN, 1.0, {}, kGroup, kCancelGroup);
        }
        strategy_entry(kHeldId, true, 80.0, kNaN, 1.0);
        if (i == kReplace)
            strategy_entry(kReplacedId, true, kNaN, 110.0, 1.0, {}, kGroup, kCancelGroup);
    }

    int bars_calculated() const { return last_bar_ + 1; }

    std::map<std::string, Rows> rows;
    std::size_t fills = 0;

private:
    // Every command event since the last read.
    void read(int bar) {
        for (const auto& row : native_events(cursor_)) {
            if (row.ordinal > cursor_) cursor_ = row.ordinal;
            if (!row.command) continue;
            const auto& command = *row.command;
            if (std::holds_alternative<native_order::ExecutionAppliedEvent>(command)) ++fills;
            if (const auto* accepted = std::get_if<native_order::AcceptedEvent>(&command)) {
                Rows& id = rows[accepted->request().label];
                if (++id.accepts == 1) id.first_accept = accepted->handle();
                else if (id.accepts == 2) id.second_accept = accepted->ordinal;
            }
            if (const auto* cancelled = std::get_if<native_order::CancelledEvent>(&command)) {
                Rows& id = rows[cancelled->request().label];
                if (++id.cancels > 1) continue;
                id.cancelled = cancelled->handle();
                id.cancel = cancelled->ordinal;
                id.reason = cancelled->reason;
                id.cancel_read_bar = bar;
            }
        }
    }

    std::uint64_t cursor_ = 0;
    int last_bar_ = -1;
};

Rows rows_of(const GroupHost& host, const char* id) {
    const auto found = host.rows.find(id);
    return found == host.rows.end() ? Rows{} : found->second;
}

void verify(const GroupHost& host, Checks& checks) {
    checks.require(host.last_error().empty(), "run error: " + host.last_error());
    checks.count(host.bars_calculated(), kBars, "bars calculated");
    checks.count(static_cast<long long>(host.fills), 0, "executions");
    checks.count(static_cast<long long>(host.closed_trade_count()), 0, "closed rows");

    const Rows replaced = rows_of(host, kReplacedId);
    checks.count(static_cast<long long>(replaced.accepts), 2, "acceptances of the replaced id");
    checks.count(static_cast<long long>(replaced.cancels), 1, "cancels of the replaced id");
    if (replaced.cancels == 1 && replaced.accepts == 2) {
        checks.require(replaced.cancelled == replaced.first_accept,
                       "the replaced id's cancel ends its request accepted on bar 0");
        checks.require(replaced.reason == native_order::CancelReason::User,
                       "the replaced id's cancel has reason User");
        checks.count(replaced.cancel_read_bar, kReplace + 1,
                     "bar whose callback read the replaced id's cancel");
        checks.require(replaced.cancel < replaced.second_accept,
                       "the replaced id's cancel comes before its second acceptance");
    }

    const Rows sibling = rows_of(host, kSiblingId);
    checks.count(static_cast<long long>(sibling.accepts), 1, "acceptances of the sibling");
    checks.count(static_cast<long long>(sibling.cancels), 1, "cancels of the sibling");
    if (sibling.cancels == 1 && sibling.accepts == 1) {
        checks.require(sibling.cancelled == sibling.first_accept,
                       "the sibling's cancel ends its request accepted on bar 0");
        checks.require(sibling.reason == native_order::CancelReason::Group,
                       "the sibling's cancel has reason Group");
        checks.count(sibling.cancel_read_bar, kReplace + 1,
                     "bar whose callback read the sibling's cancel");
    }

    const Rows held = rows_of(host, kHeldId);
    checks.count(static_cast<long long>(held.accepts), 1, "acceptances of the kept order");
    checks.count(static_cast<long long>(held.cancels), 0, "cancels of the kept order");
}

std::vector<Bar> bars_of(double range) {
    std::vector<Bar> bars;
    for (int i = 0; i < kBars; ++i)
        bars.push_back({kMid, kMid + range, kMid - range, kMid, 1000.0, kStart + i * kMinute});
    return bars;
}
} // namespace

int main() {
    Checks checks;
    try {
        const std::vector<Bar> bars = bars_of(kRange);
        GroupHost host;
        host.run(bars.data(), static_cast<int>(bars.size()));
        verify(host, checks);
    } catch (const std::exception& error) {
        checks.require(false, std::string("exception: ") + error.what());
    }
    if (checks.failures == 0) std::puts("replace cancel group siblings: OK");
    return checks.failures == 0 ? 0 : 1;
}
