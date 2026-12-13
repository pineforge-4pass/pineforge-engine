#include <pineforge/pineforge.h>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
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

int pending(const source::PendingIntentView& view, const char* id) {
    int count = 0;
    for (int i = 0; i < view.size(); ++i) {
        pf_pending_order_v1_t row{};
        if (view.copy_v1(i, &row) != 0) throw std::runtime_error("unreadable pending order");
        count += std::string(row.id) == id;
    }
    return count;
}

no::RequestHandle working_handle(const NativeStrategyHost& host, const char* label, const char* comment = "") {
    for (const auto& row : host.native_working_requests()) {
        const auto& request = row.definition->request;
        if (request.label == label && request.comment == comment) return row.definition->handle;
    }
    return {};
}

no::RequestHandle working_entry(const NativeStrategyHost& host, const source::PendingIntentView& view) {
    // Derived from the rule; no TradingView recording.
    // The entry has its own handle as soon as it is called.
    const auto entry = working_handle(host, "next");
    const int count = pending(view, "next");
    if (!entry.incarnation || count != 1)
        throw std::runtime_error("next live=" + std::to_string(bool(entry.incarnation))
                                 + "/1 pending=" + std::to_string(count) + "/1");
    return entry;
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
        fixture_retain_all_events();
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
            const auto placed = submit({no::Flatten{}, "flatten", ""});
            if (!placed.handle) throw std::runtime_error("flatten was not accepted");
            flatten = *placed.handle;
            strategy_close("seed");
            strategy_entry("next", true);
            parent = working_handle(*this, "__close__seed");
            working_entry(*this, pending_intent_view());
        }
        if (i == hours - 1) body_read = pending_intent_view().size();
    }
    int bodies = 0, body_read = -1;
    no::RequestHandle parent{}, flatten{};
};

bool publication(bool suppress, const char* name) {
    const auto feed = prices();
    PublishedBook host(suppress);
    host.run(feed.data(), static_cast<int>(feed.size()), "10", "60", true);
    int close_ends = 0, close_fills = 0, flatten_fills = 0, child_fills = 0;
    std::uint64_t flatten_ordinal = 0, close_ordinal = 0, entry_ordinal = 0;
    bool accepted = false;
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* e = std::get_if<no::AcceptedEvent>(&*row.command))
            accepted |= e->handle() == host.parent && e->request().label == "__close__seed";
        if (const auto* e = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
            if (e->handle() == host.parent) {
                ++close_fills;
                if (e->closed_units == 0 && e->opened_units == 1
                    && e->interval_index() == hours - 1 && e->resolved_price == 104)
                    close_ordinal = e->ordinal;
            }
            if (e->request().label == "next") {
                ++child_fills;
                if (e->closed_units == 0 && e->opened_units == 1
                    && e->interval_index() == hours - 1 && e->resolved_price == 104)
                    entry_ordinal = e->ordinal;
            }
            if (e->handle() == host.flatten && e->closed_units == 1
                && e->interval_index() == hours - 1 && e->resolved_price == 104) {
                ++flatten_fills;
                flatten_ordinal = e->ordinal;
            }
        }
        if (const auto* e = std::get_if<no::NoEffectEvent>(&*row.command))
            close_ends += e->handle() == host.parent;
        if (const auto* e = std::get_if<no::CancelledEvent>(&*row.command))
            close_ends += e->handle() == host.parent;
    }
    if (host.last_run_status() != 0 || !host.last_error().empty() || !accepted
        || flatten_fills != 1 || host.bodies != hours - int(suppress)) {
        std::cerr << "NOT COMPARED " << name << ": bodies=" << host.bodies << '/' << hours - int(suppress)
                  << " accepted=" << accepted << "/1 flatten fills=" << flatten_fills
                  << "/1 status=" << host.last_run_status() << "/0 error=" << host.last_error() << '\n';
        return false;
    }
    // Derived, not measured: the close and entry each buy one after the host flattens.
    // expectation corrected: 0 -> 1 fill each, because the close keeps its units.
    const int read = suppress ? host.pending_intent_view().size() : host.body_read;
    if (close_ends || close_fills != 1 || child_fills != 1 || read != 0
        || close_ordinal <= flatten_ordinal || entry_ordinal <= close_ordinal) {
        std::cerr << "FAIL " << name << ": pending=" << read << "/0 close ends=" << close_ends
                  << "/0 close fills=" << close_fills << "/1 entry fills=" << child_fills
                  << "/1 expected flatten then two buys of one at 104, ordinals="
                  << flatten_ordinal << ',' << close_ordinal << ',' << entry_ordinal << '\n';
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
