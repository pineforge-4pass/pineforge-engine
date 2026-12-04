#include <pineforge/bar.hpp>
#include <pineforge/detail/scratch_backing.hpp>
#include <pineforge/source/exit_payload_readback.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/exit_scratch_versions_production.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace pd = pineforge::detail;
namespace sd = source::detail;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

struct Case {
    const char* name;
    bool on_close, magnifier, reissue_exit, shared_oca;
};

class Host final : public source::PineStrategyHost {
public:
    Host(const Case& c, bool buy) : c_(c), buy_(buy) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = 1;
        config.process_orders_on_close = c.on_close;
        config.calc_on_order_fills = false;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == last_bar_) return;
        last_bar_ = bar;
        positions.push_back(live_position_size());
        if (bar == 0) {
            const char* group = c_.shared_oca ? "entries" : "";
            const int effect = c_.shared_oca ? 1 : 0;
            strategy_entry("market", buy_, kNaN, kNaN, kNaN, {}, group, effect);
            strategy_entry("stop", buy_, kNaN, buy_ ? 108 : 92, kNaN, {}, group, effect);
        }
        if (c_.reissue_exit)
            strategy_exit("market-exit", "market", kNaN, buy_ ? 80 : 120);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back(fill.request().label);
    }

    std::vector<double> positions;
    std::vector<std::string> fills;

private:
    const Case& c_;
    bool buy_;
    int last_bar_ = -1;
};

int trade_row(const Case& c, bool buy) {
    const auto bar = [](int i, double high, double low) {
        return Bar{100, high, low, 100, 1000, 1775088000000LL + i * 900000LL};
    };
    // The market can fill at bar 0's close or bar 1's open. Neither entry
    // stop is reached until bar 3; the market exit stays outside every bar.
    const std::array<Bar, 5> bars{
        bar(0, 101, 99), bar(1, 101, 99), bar(2, 101, 99),
        bar(3, 110, 90), bar(4, 110, 90)};
    Host host(c, buy);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", c.magnifier);
    const std::string row = std::string(c.name) + (buy ? "/long" : "/short");
    const double held = buy ? 1 : -1;
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.positions.size() != bars.size() || host.positions[0] != 0
        || host.positions[1] != held) {
        std::cerr << "NOT COMPARED " << row << ": expected status=0 error='' bars=" << bars.size()
                  << " initial=0 before touch=" << held << "; actual status=" << host.last_run_status()
                  << " error='" << host.last_error() << "' bars=" << host.positions.size()
                  << " initial=" << (host.positions.empty() ? kNaN : host.positions[0])
                  << " before touch=" << (host.positions.size() < 2 ? kNaN : host.positions[1]) << '\n';
        return 2;
    }
    if (host.fills.size() != 1 || host.fills.front() != "market"
        || !std::all_of(host.positions.begin() + 1, host.positions.end(),
                        [held](double pos) { return pos == held; })
        || host.live_position_size() != held) {
        std::cerr << "FAIL " << row << ": expected only market, held=" << held << "; actual fills:";
        for (const auto& id : host.fills) std::cerr << ' ' << id;
        std::cerr << "; positions:";
        for (double pos : host.positions) std::cerr << ' ' << pos;
        std::cerr << "; final=" << host.live_position_size() << '\n';
        return 1;
    }
    std::cout << "PASS " << row << ": only market filled, held=" << held << '\n';
    return 0;
}

struct MemoryStore {
    explicit MemoryStore(pd::ScratchKeyOrder order)
        : bytes(512 * 1024), backing({bytes.data(), bytes.size()}, 512),
          store({2, 512, 1, 1, order, pd::ScratchOpenMode::create_empty}, &backing) {}
    std::vector<std::byte> bytes;
    pd::FixedMemoryScratchBacking backing;
    pd::CommandScratchStore store;
};

// A saved pending order has both an owning snapshot and a named-field readback.
int saved_order_row(bool flagged, std::uint64_t evaluation) {
    MemoryStore owning{sd::exit_scratch_key_order()};
    MemoryStore named{sd::exit_payload_key_order()};
    using Status = pd::ScratchStatus;
    if (owning.store.status() != Status::ok || named.store.status() != Status::ok) {
        std::cerr << "NOT COMPARED saved order: expected both stores=" << int(Status::ok)
                  << "; actual=" << int(owning.store.status()) << ',' << int(named.store.status()) << '\n';
        return 2;
    }
    sd::ExitScratchVersionsProduction versions(owning.store);
    sd::ExitScratchContext context{named.store, {"saved-order", 1}};
    source::PlacementSnapshot placed;
    placed.family = source::PineOrderFamily::Entry;
    placed.source_id = "stop";
    placed.coplaced_stop_over_pyramiding = flagged;
    placed.sizing.placement_evaluation = evaluation;
    native_order::Request request;
    request.label = "stop";
    const std::string key = "stop";
    const auto version = versions.pending(1, request, placed, key);
    source::PlacementSnapshot restored;
    native_order::Request restored_request;
    std::string restored_key;
    const auto& reader = versions;
    reader.pending(version, restored_request, restored, restored_key);

    pd::ScratchHandle payload = 0;
    auto status = sd::freeze_pending(context, 1, request, placed, sd::exit_scratch_text(key), payload);
    source::PlacementReadback view;
    if (status == Status::ok) status = source::PendingReadback(named.store, payload).placement(view);
    if (status != Status::ok || restored.source_id != placed.source_id
        || restored_request.label != request.label || restored_key != key) {
        std::cerr << "NOT COMPARED saved order: expected status=" << int(Status::ok)
                  << " id=stop label=stop key=stop; actual status=" << int(status)
                  << " id=" << restored.source_id << " label=" << restored_request.label
                  << " key=" << restored_key << '\n';
        return 2;
    }
    pd::PayloadField field;
    bool named_flag = !flagged;
    status = view.find("coplaced_stop_over_pyramiding", field);
    if (status == Status::ok) status = field.boolean_value(named_flag);
    if (restored.coplaced_stop_over_pyramiding != flagged || status != Status::ok
        || named_flag != flagged || restored.sizing.placement_evaluation != evaluation) {
        std::cerr << "FAIL saved order: expected flag=" << flagged << " status=" << int(Status::ok)
                  << " evaluation=" << evaluation << "; actual owning=" << restored.coplaced_stop_over_pyramiding
                  << " named=" << named_flag << " status=" << int(status)
                  << " evaluation=" << restored.sizing.placement_evaluation << '\n';
        return 1;
    }
    std::cout << "PASS saved order: owning and named flag=" << flagged
              << " evaluation=" << evaluation << '\n';
    return 0;
}
} // namespace

int main() {
    const Case cases[] = {
        {"r1/reissued exit", true, true, true, false},   // measured on TradingView with owned scripts (2026-12-05)
        {"r2/OCA cancel", true, true, false, true},      // measured on TradingView with owned scripts (2026-12-05)
        {"r3/next open", false, false, false, false},    // measured on TradingView with owned scripts (2026-12-05)
        {"r3/reissued exit", false, false, true, false}, // measured on TradingView with owned scripts (2026-12-05)
    };
    int result = 0;
    for (const auto& c : cases) {
        for (bool buy : {true, false}) {
            const int rc = trade_row(c, buy);
            if (rc == 2) return rc;
            result |= rc;
        }
    }
    try {
        for (bool flagged : {true, false}) {
            for (unsigned evaluation : {0U, 7U}) {
                const int rc = saved_order_row(flagged, evaluation);
                if (rc == 2) return rc;
                result |= rc;
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "NOT COMPARED saved order: expected readable pending order; actual=" << e.what() << '\n';
        return 2;
    }
    return result;
}
