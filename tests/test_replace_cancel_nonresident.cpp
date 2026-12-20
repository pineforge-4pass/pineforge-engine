// A same-id call that replaces a waiting order ends that order in the run
// journal at the call, even when the journal no longer holds the order's
// acceptance where a reader of recent events finds it.
//
// One id, one order (docs/order-machine.md, rule 5d): a call of an id whose
// older order still waits makes a new order and removes the older one. The
// Pine order link keeps its own book and reports it to the run journal: an
// AcceptedEvent for each new order, and one CancelledEvent with reason User
// for the older order the call removed. That row must not depend on finding
// the older acceptance among the journal's recent events. Two runs of one
// script take the acceptance out of the journal's resident part in the two
// ways a run can:
//   "kept":   the host keeps the whole journal
//             (PineStrategyHost::fixture_retain_all_events). Past a fixed
//             resident bound the journal keeps its older events in external
//             pages (WorkingRequestCore::history, the JournalView); the run
//             commits far more events than that bound after the acceptance.
//   "window": the run keeps the default journal window, and this host
//             acknowledges every event it has read
//             (NativeStrategyHost::native_acknowledge_events). The kernel
//             then retires the acknowledged events at the next script bar, so
//             the acceptance has left the journal long before the call.
//
// The script, on bars of O 100, H 102, L 98, C 100 (no limit below 98 fills):
//   Bar 0:              strategy.entry "L", long, limit 90.
//   Bars 1 to kRecall - 1: strategy.entry "M", long, its limit alternating
//                       between 91 and 92: one new order of "M" every bar,
//                       each replacing the one before from bar 2 on.
//   Bar kRecall:        strategy.entry "L", long, limit 89: the order of bar 0
//                       still waits, so the call replaces it.
// Nothing fills, nothing else ends "L": the only end of the order of bar 0 is
// the call of bar kRecall. So the journal holds exactly one CancelledEvent
// for "L"; it names the request accepted on bar 0, has reason User, is
// committed during bar kRecall (read at bar kRecall + 1) and comes before the
// second acceptance of "L".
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
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
// The call of bar kRecall comes after some 2 * kRecall journal events: well
// past the journal's resident bound in the "kept" run.
constexpr int kRecall = 1500;
constexpr int kBars = kRecall + 3;
constexpr std::int64_t kStart = 1704067200000LL;  // 2024-01-01 00:00 UTC
constexpr std::int64_t kMinute = 60000LL;
constexpr double kMid = 100.0;   // every bar opens and closes here
constexpr double kRange = 2.0;   // bars: O 100, H 102, L 98, C 100
constexpr double kFirstLimit = 90.0;   // "L" on bar 0
constexpr double kSecondLimit = 89.0;  // "L" again on bar kRecall
const char* const kRecalledId = "L";
const char* const kFillerId = "M";

struct Checks {
    std::string context;
    int failures = 0;

    void require(bool value, const std::string& label) {
        if (!value) {
            ++failures;
            std::fprintf(stderr, "FAIL %s: %s\n", context.c_str(), label.c_str());
        }
    }
    void count(long long actual, long long expected, const std::string& label) {
        if (actual != expected) {
            ++failures;
            std::fprintf(stderr, "FAIL %s: %s expected %lld, got %lld\n",
                         context.c_str(), label.c_str(), expected, actual);
        }
    }
};

enum class Retention { Kept, Window };

const char* name_of(Retention retention) {
    switch (retention) {
    case Retention::Kept: return "kept";
    case Retention::Window: return "window";
    }
    return "unknown";
}

// What the run wrote to the journal about "L" and "M".
struct Journal {
    std::size_t recalled_accepts = 0;      // AcceptedEvents of "L"
    native_order::RequestHandle first_accept{};  // the request "L" was accepted under first
    std::uint64_t second_accept = 0;       // the ordinal of the second acceptance of "L"
    std::size_t recalled_cancels = 0;      // CancelledEvents of "L"
    native_order::RequestHandle cancelled{};     // the request the first such row ends
    std::uint64_t cancel = 0;              // its ordinal
    bool cancel_user = false;              // its reason is User
    int cancel_read_bar = -1;              // the bar whose callback read it
    std::size_t filler_accepts = 0;        // AcceptedEvents of "M"
};

class RecallHost final : public source::PineStrategyHost {
public:
    explicit RecallHost(Retention retention) : retention_(retention) {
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
        if (retention == Retention::Kept) fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == last_bar_) return;
        last_bar_ = i;
        read(i);
        if (i == 0) strategy_entry(kRecalledId, true, kFirstLimit, kNaN, 1.0);
        if (i >= 1 && i < kRecall)
            strategy_entry(kFillerId, true, i % 2 ? 91.0 : 92.0, kNaN, 1.0);
        if (i == kRecall) strategy_entry(kRecalledId, true, kSecondLimit, kNaN, 1.0);
    }

    int bars_calculated() const { return last_bar_ + 1; }

    Journal journal;

private:
    // Every command event since the last read. Under the window the kernel
    // may then retire what was read.
    void read(int bar) {
        for (const auto& row : native_events(cursor_)) {
            if (row.ordinal > cursor_) cursor_ = row.ordinal;
            if (!row.command) continue;
            const auto& command = *row.command;
            if (const auto* accepted = std::get_if<native_order::AcceptedEvent>(&command)) {
                const auto& label = accepted->request().label;
                if (label == kFillerId) ++journal.filler_accepts;
                if (label != kRecalledId) continue;
                if (++journal.recalled_accepts == 1) journal.first_accept = accepted->handle();
                else journal.second_accept = accepted->ordinal;
            }
            if (const auto* cancelled = std::get_if<native_order::CancelledEvent>(&command)) {
                if (cancelled->request().label != kRecalledId) continue;
                if (++journal.recalled_cancels > 1) continue;
                journal.cancelled = cancelled->handle();
                journal.cancel = cancelled->ordinal;
                journal.cancel_user = cancelled->reason == native_order::CancelReason::User;
                journal.cancel_read_bar = bar;
            }
        }
        if (retention_ == Retention::Window) native_acknowledge_events(cursor_);
    }

    const Retention retention_;
    std::uint64_t cursor_ = 0;
    int last_bar_ = -1;
};

void verify(const RecallHost& host, Checks& checks) {
    checks.require(host.last_error().empty(), "run error: " + host.last_error());
    checks.count(host.bars_calculated(), kBars, "bars calculated");
    checks.count(static_cast<long long>(host.closed_trade_count()), 0, "closed rows");

    const Journal& journal = host.journal;
    checks.count(static_cast<long long>(journal.filler_accepts), kRecall - 1,
                 "acceptances of the order re-placed every bar");
    checks.count(static_cast<long long>(journal.recalled_accepts), 2,
                 "acceptances of the recalled id");
    checks.count(static_cast<long long>(journal.recalled_cancels), 1,
                 "cancels of the recalled id");
    if (journal.recalled_cancels == 0 || journal.recalled_accepts != 2) return;
    checks.require(journal.cancelled == journal.first_accept,
                   "the cancel ends the request accepted on bar 0");
    checks.require(journal.cancel_user, "the cancel has reason User");
    checks.count(journal.cancel_read_bar, kRecall + 1, "bar whose callback read the cancel");
    checks.require(journal.cancel < journal.second_accept,
                   "the cancel comes before the second acceptance");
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
    for (const Retention retention : {Retention::Kept, Retention::Window}) {
        checks.context = name_of(retention);
        try {
            const std::vector<Bar> bars = bars_of(kRange);
            RecallHost host(retention);
            host.run(bars.data(), static_cast<int>(bars.size()));
            verify(host, checks);
        } catch (const std::exception& error) {
            checks.require(false, std::string("exception: ") + error.what());
        }
    }
    if (checks.failures == 0) std::puts("replace cancel nonresident: OK");
    return checks.failures == 0 ? 0 : 1;
}
