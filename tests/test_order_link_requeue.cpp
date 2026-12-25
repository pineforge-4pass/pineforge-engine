#include <pineforge/bar.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr double bid = 3, peer = 1;

class Orders final : public source::PineStrategyHost {
public:
    Orders() {
        source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_order("armed", true, 1, 90, 101);
            strategy_order("survivor", true, bid, 85, absent, "pair", 2);
            strategy_order("peer", true, peer, 99, absent, "pair", 2);
            break;
        case 1:
            link_.standing_orders([&](const auto& order) {
                if (order.id == "armed") working_limit = order.armed;
                if (order.id == "survivor") remaining = order.units;
                return true;
            });
            for (int i = 0; i < pending_order_count(); ++i) {
                pf_pending_order_v1_t row{};
                if (pending_intent_view().copy_v1(i, &row) != 0) break;
                if (std::string_view(row.id) == "armed") armed_ticket = row.incarnation;
                if (std::string_view(row.id) == "survivor") reduced_ticket = row.incarnation;
            }
            strategy_cancel("armed");
            // The waiting exit names the parent still working after the peer filled.
            strategy_exit("child", "survivor", absent, absent, absent, absent, absent,
                          absent, {}, absent, {}, 5);
            break;
        case 2:
            strategy_order("survivor", true, bid - peer, 80, absent, "pair", 2);
            break;
        case 3:
            for (const auto& row : native_events(0)) {
                if (!row.command) continue;
                const auto& event = *row.command;
                if (const auto* accepted = std::get_if<no::AcceptedEvent>(&event)) {
                    const auto& request = accepted->request();
                    if (request.label == "armed") armed.push_back(accepted->handle());
                    if (request.label == "survivor") survivors.push_back(accepted->handle());
                    if (request.label == "child" && survivors.size() == 1) {
                        if (const auto* waiting = std::get_if<no::WaitForApplied>(&request.owner))
                            parents.push_back(waiting->parent);
                    }
                }
                if (const auto* activation = std::get_if<no::ActivatedEvent>(&event))
                    activated.push_back(activation->definition->handle);
                if (const auto* cancel = std::get_if<no::CancelledEvent>(&event)) {
                    if (cancel->request().label == "armed") cancelled.push_back(cancel->handle());
                    if (cancel->request().label == "survivor" && survivors.size() == 1)
                        replaced.push_back(cancel->handle());
                }
            }
            break;
        }
    }

    bool working_limit = false;
    double remaining = absent;
    std::optional<std::uint64_t> armed_ticket, reduced_ticket;
    std::vector<no::RequestHandle> armed, activated, cancelled, survivors, parents, replaced;
};
} // namespace

int main() {
    const Bar bars[] = {
        {100, 100, 100, 100, 1000, 1704067200000LL},
        {100, 102, 98, 100, 1000, 1704067260000LL},
        {100, 100, 100, 100, 1000, 1704067320000LL},
        {100, 100, 100, 100, 1000, 1704067380000LL},
    };
    Orders orders;
    orders.run(bars, 4);
    if (!orders.last_error().empty()) {
        std::cerr << "NOT COMPARED: expected no run error, got " << orders.last_error() << '\n';
        return 1;
    }
    if (!orders.working_limit || orders.remaining != bid - peer) {
        std::cerr << "NOT COMPARED: armed " << orders.working_limit << "/1, reduced bid "
                  << orders.remaining << '/' << bid - peer << '\n';
        return 1;
    }
    if (orders.armed.size() != 1 || orders.activated.size() != 1
        || orders.survivors.size() != 2 || orders.parents.size() != 1) {
        std::cerr << "NOT COMPARED: stop-limit acceptances " << orders.armed.size()
                  << "/1, activations " << orders.activated.size() << "/1, bid acceptances "
                  << orders.survivors.size() << "/2, waiting parents " << orders.parents.size()
                  << "/1\n";
        return 1;
    }
    if (!orders.armed_ticket || !orders.reduced_ticket) {
        std::cerr << "NOT COMPARED: armed pending rows " << orders.armed_ticket.has_value()
                  << "/1, reduced pending rows " << orders.reduced_ticket.has_value() << "/1\n";
        return 1;
    }
    const bool mirror = *orders.armed_ticket == orders.armed.front().incarnation
                     && *orders.reduced_ticket == orders.survivors.front().incarnation;
    const bool cancel = orders.activated == orders.armed && orders.cancelled == orders.armed;
    const bool replace = orders.parents == orders.replaced
                      && orders.parents.front() == orders.survivors.front()
                      && orders.survivors.front() != orders.survivors.back();
    if (!mirror) std::cerr << "FAIL: pending/accepted tickets after arming " << *orders.armed_ticket
                           << '/' << orders.armed.front().incarnation << ", after reduction "
                           << *orders.reduced_ticket << '/' << orders.survivors.front().incarnation << '\n';
    if (!cancel) std::cerr << "FAIL: activation and cancel must name the accepted order\n";
    if (!replace) std::cerr << "FAIL: the replacement must retire the reduced parent\n";
    return mirror && cancel && replace ? 0 : 1;
}
