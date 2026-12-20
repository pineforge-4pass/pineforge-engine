#include <pineforge/pineforge.h>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr std::int64_t start = 1'736'683'200'000LL, hour = 3'600'000;
constexpr int hours = 5, per_hour = 6;

std::vector<Bar> prices() {
    std::vector<Bar> feed;
    for (int i = 0; i < hours * per_hour; ++i) {
        const double p = 100 + i / per_hour;
        feed.push_back({p, p, p, p, 1, start + i * (hour / per_hour)});
    }
    return feed;
}

bool waiting_buy(const source::PendingIntentView& view, int index, const char* id) {
    pf_pending_order_v1_t row{};
    // Rule 18: all three buys transact one unit. The entry's default size is
    // made at the call, so the view shows its 1 unit as well.
    // expectation corrected: NaN -> 1 for next.
    return view.copy_v1(index, &row) == 0 && std::string(row.id) == id
        && row.is_long && row.pine_frozen_market_instruction_transaction_units == 1
        && row.qty == 1;
}

// The host's flatten is first in the next open's queue.
class PublishedBook final : public source::PineStrategyHost {
public:
    explicit PublishedBook(bool suppress) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 0.25);
        set_probe_suppress_tail_logic(suppress);
    }
    void on_source_bar(const Bar& b) override {
        const int i = pine_bar_index();
        if (i != bodies++ || b.timestamp != start + i * hour)
            throw std::runtime_error("unexpected script bar");
        if (i == 0) strategy_entry("seed", false);
        if (i == hours - 2) {
            const auto lots = native_open_lots(103);
            if (lots.size() != 1 || lots[0].entry_label != "seed" || lots[0].signed_units != -1
                || lots[0].entry_price != 101 || lots[0].entry_bar_index != 1)
                throw std::runtime_error("missing one-unit short");
            // Cancelling a resting order restores the actual short to the
            // projection. The earlier flatten stays first in the queue.
            strategy_order("rest", true, 1, 10);
            strategy_close_all("flatten");
            strategy_cancel("rest");
            strategy_close("seed");
            strategy_entry("next", true);
            const auto& orders = pending_intent_view();
            queued = orders.size() == 3 && waiting_buy(orders, 0, "Close position order")
                && waiting_buy(orders, 1, "Close entry(s) order strategy.close_0")
                && waiting_buy(orders, 2, "next");
        }
        if (i == hours - 1) body_read = pending_intent_view().size();
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.interval_index() == hours - 1) fills.push_back(event);
    }
    int bodies = 0, body_read = -1;
    bool queued = false;
    std::vector<no::ExecutionAppliedEvent> fills;
};

bool publication(bool suppress, const char* name) {
    const auto feed = prices();
    PublishedBook host(suppress);
    host.run(feed.data(), static_cast<int>(feed.size()), "10", "60", true);
    if (host.last_run_status() != 0 || !host.last_error().empty() || !host.queued
        || host.fills.size() != 3 || host.bodies != hours - int(suppress)) {
        std::cerr << "NOT COMPARED " << name << ": bodies=" << host.bodies << '/' << hours - int(suppress)
                  << " queued=" << host.queued << "/1 fills=" << host.fills.size()
                  << "/3 status=" << host.last_run_status() << "/0 error=" << host.last_error() << '\n';
        return false;
    }
    const auto matches = [&](int i, const char* id, double closed, double opened) {
        const auto& fill = host.fills[i];
        return fill.request().label == id && fill.cursor.point.path_phase == NativePathPhase::Open
            && fill.resolved_price == 104 && fill.closed_units == closed && fill.opened_units == opened;
    };
    const int read = suppress ? host.pending_intent_view().size() : host.body_read;
    if (!matches(0, "Close position order", 1, 0)
        || !matches(1, "Close entry(s) order strategy.close_0", 0, 1)
        || !matches(2, "next", 0, 1) || read != 0
        || host.fills[0].ordinal >= host.fills[1].ordinal || host.fills[1].ordinal >= host.fills[2].ordinal
        || host.live_position_size() != 2 || host.closed_trade_count() != 1
        || host.closed_trade(0).exit_comment != "flatten") {
        std::cerr << "FAIL " << name << ": pending=" << read << "/0 position="
                  << host.live_position_size() << "/2; expected flatten then two buys of one at 104\n";
        return false;
    }
    std::cout << "PASS " << name << '\n';
    return true;
}

} // namespace

int main() {
    bool ok = true;
    for (bool suppress : {false, true}) {
        const char* name = suppress ? "suppressed final bar" : "next script read";
        try { ok &= publication(suppress, name); }
        catch (const std::exception& e) {
            std::cerr << "NOT COMPARED " << name << ": " << e.what() << '\n';
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
