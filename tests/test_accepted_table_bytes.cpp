// SPDX-License-Identifier: Apache-2.0
#include "../src/source/memlink_a.hpp"

#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <variant>

namespace {
namespace om = pineforge::order_machine;
namespace no = pineforge::native_order;
using pineforge::source::memlink_a::Accepted;

no::DefinitionRef limit(om::Ticket place, om::Ticket parent, double price) {
    auto value = std::make_shared<no::RequestDefinition>();
    value->handle.run.run_number = 1;
    value->handle.incarnation = place;
    value->birth.acceptance_ordinal = place;
    auto& request = value->request;
    request.trigger = no::Limit{price};
    request.intent = no::Transact{1};
    if (parent) {
        request.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt};
        request.owner = no::WaitForApplied{{value->handle.run, parent},
            no::NativeArmVisibility::PendingUntilArmed, no::NativeArmFirstMatch::AfterArmPrint,
            no::NativeArmScope::Book};
        request.group = no::Member{place, -1, no::GroupEffect::Reduce};
    }
    return value;
}

bool matches(const no::DefinitionRef& value, om::Ticket place, double price) {
    const auto* trigger = value ? std::get_if<no::Limit>(&value->request.trigger) : nullptr;
    if (trigger && value->handle.incarnation == place && trigger->price == price) return true;
    std::cerr << "NOT COMPARED: incarnation " << (value ? value->handle.incarnation : 0)
              << '/' << place << " limit " << (trigger ? trigger->price : 0) << '/' << price << '\n';
    return false;
}

int measure(std::size_t window) {
    // Only the table uses this pool. Its next offset includes spilled bytes.
    auto pool = om::storage::make_pool(window);
    Accepted accepted(pool);
    om::Machine machine({1, 1});
    std::uint64_t first = 0;
    for (int cycle = 1; cycle <= 2000; ++cycle) {
        const auto previous = machine.state().tail;
        for (const auto* id : {"a", "b"})
            machine.place(machine.quote({id, id}, om::Side::Buy, 1, {om::Price::Limit, 10}));
        if (machine.orders().size() != 2) {
            std::cerr << "NOT COMPARED: placed " << machine.orders().size() << "/2\n";
            return 1;
        }
        accepted.retire(machine, previous, 2);
        const auto a = machine.orders()[0].place, b = machine.orders()[1].place;
        const auto x = machine.reserve_ticket(), y = machine.reserve_ticket();
        for (double price : {10., 11.}) {
            accepted.set(a, limit(a, 0, price));
            accepted.set(b, limit(b, 0, price));
            accepted.set(x, limit(x, a, price));
            accepted.set(y, limit(y, b, price));
        }
        accepted.published(y, 0);
        if (accepted.parents() != 2 || !accepted.contains(b)) {
            std::cerr << "NOT COMPARED: parents " << accepted.parents() << "/2 second parent "
                      << accepted.contains(b) << "/1\n";
            return 1;
        }
        if (!matches(accepted.take(a), a, 11) || !matches(accepted.child(x), x, 11)
            || !matches(accepted.child(y), y, 11)) return 1;
        om::Fill fill{};
        fill.owner = a;
        fill.place = x;
        accepted.filled(fill);
        machine.cancel_all();
        accepted.cancelled();
        accepted.retire(machine, y, 0);
        for (auto ticket : {a, b, x, y}) {
            if (accepted.count(ticket) || accepted.contains(ticket)) {
                std::cerr << "NOT COMPARED: ticket " << ticket << " still present, expected absent\n";
                return 1;
            }
        }
        if (cycle == 1000) first = pool->allocate(0);
    }
    const auto last = pool->allocate(0);
    if (!first || pool->usage().spilled != (window == 0)) {
        std::cerr << "NOT COMPARED: used " << first << "/>0 spilled " << pool->usage().spilled
                  << '/' << (window == 0) << '\n';
        return 1;
    }
    constexpr auto budget = 4 * 2048; // four definitions plus ticket indexes
    if (first > budget || last > budget || first != last) {
        std::cerr << "FAIL accepted pool bytes at 1000/2000: " << first << '/' << last
                  << ", expected equal and <= " << budget << '\n';
        return 1;
    }
    // Requeue keeps the definition. Only the next one at the new place replaces it.
    const auto child = machine.reserve_ticket(), moved = machine.reserve_ticket();
    accepted.set(child, limit(child, 1, 12));
    accepted.requeue(child, moved);
    if (!matches(accepted.child(child), child, 12)) return 1;
    accepted.set(moved, limit(child, 1, 13));
    if (!matches(accepted.child(moved), child, 13)) return 1;
    return 0;
}

// Ten open trades with two prices each for their exits. So few rows are looked through, and the pool has no index
// beside them that every bar would have to write over.
int twenty_prices() {
    auto pool = om::storage::make_pool(4 * 1024 * 1024);
    Accepted accepted(pool);
    constexpr om::Ticket prices = 20;
    for (om::Ticket place = 1; place <= prices; ++place) {
        Accepted::Record row;
        row.place = row.incarnation = place;
        row.parent = prices + place;
        accepted.set(row);
    }
    for (om::Ticket place = 1; place <= prices; ++place)
        if (!accepted.count(place) || !accepted.contains(place)) {
            std::cerr << "NOT COMPARED: price " << place << " isn't there\n";
            return 1;
        }
    const auto used = pool->allocate(0);
    constexpr auto rows = 32 * sizeof(Accepted::Record); // a list doubles, so one of 20 has room for 32
    if (used == rows) return 0;
    std::cerr << "FAIL: 20 accepted prices take " << used << " bytes of the pool, their rows alone take " << rows
              << '\n';
    return 1;
}
} // namespace

int main() {
    return measure(4 * 1024 * 1024) || measure(0) || twenty_prices();
}
