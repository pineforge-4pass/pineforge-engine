// SPDX-License-Identifier: Apache-2.0
// A call of a script notes which position the book shows it, and how much is left there of
// the held lots. Both stand in the sums that the book keeps. So a call reads no row of the
// book for them, however many calls of its calculation came before it, and it notes what a
// walk over all rows gives.
#include "order_link_replay.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using order_action::TradeWork;
using order_machine::Steps;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Noted {
    std::int32_t side = 0;
    std::int64_t cycle = 0;
    double carry = 0;
};

// The price stands at 100, and one step is one unit.
struct Host final : source::PineStrategyHost {
    std::function<void()> calculation;

    explicit Host(bool any) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = 5'000;
        config.margin_long = config.margin_short = 0;
        config.close_entries_rule_any = any;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override { calculation(); }
    const auto& desk() const { return source::OrderLinkTest::active(link_).machine; }

    bool play(int count) {
        std::vector<Bar> bars;
        for (int i = 0; i < count; ++i) bars.push_back({100, 100, 100, 100, 1, 60'000LL * (i + 1)});
        run(bars.data(), count, "1", "1");
        if (last_error().empty()) return true;
        std::fprintf(stderr, "NOT COMPARED: expected no error, got '%s'\n", last_error().c_str());
        return false;
    }

    // What a call finds, by a walk over the rows. The number of a position without a held lot
    // follows from the orders at market: each open from flat and each turn has a new one.
    Noted walked() const {
        Noted shown;
        Steps net = 0, left = 0;
        bool held = false;
        for (const auto& lot : desk().book()) {
            net += lot.steps;
            if (!lot.lot) continue;
            left += lot.steps;
            held = true;
        }
        shown.carry = static_cast<double>(std::abs(left));
        if (!net) return shown;
        shown.side = static_cast<std::int32_t>(net > 0 ? PositionSide::LONG : PositionSide::SHORT);
        Steps position = desk().held();
        std::int64_t openings = 0;
        for (const auto& order : desk().orders()) {
            if (order.price.kind != order_machine::Price::Market) continue;
            const Steps before = position;
            position += order.change();
            if (position && (!before || (before > 0) != (position > 0))) ++openings;
        }
        shown.cycle = held ? position_cycle_seq_
                           : next_position_cycle_seq_ + std::max<std::int64_t>(openings, 1) - 1;
        return shown;
    }
    bool turned(const Noted& shown) const { return shown.cycle > next_position_cycle_seq_; }
};

// So many purchases in one calculation, from flat or on top of a held lot.
bool rows(int calls, bool held) {
    Host host(false);
    TradeWork work;
    host.calculation = [&] {
        const int bar = host.pine_bar_index();
        if (!bar && held) host.strategy_entry("held", true, none, none, 1);
        if (bar != 1) return;
        TradeWork::active = &work;
        for (int i = 0; i < calls; ++i) host.strategy_entry("L" + std::to_string(i), true, none, none, 1);
        TradeWork::active = nullptr;
    };
    if (!host.play(3)) return false;
    const auto lots = host.desk().lots().size(), wanted = static_cast<std::size_t>(calls + held);
    if (lots != wanted) {
        std::fprintf(stderr, "NOT COMPARED: %zu lots, expected %zu\n", lots, wanted);
        return false;
    }
    // Each call writes the row of its opening.
    const auto most = static_cast<std::uint64_t>(2 * calls);
    const bool good = work.played_rows <= most;
    std::printf("%s %d calls %s: %llu rows of the book, at most %llu\n", good ? "PASS" : "FAIL", calls,
                held ? "on top of a lot" : "from flat", static_cast<unsigned long long>(work.played_rows),
                static_cast<unsigned long long>(most));
    return good;
}

// Purchases, sales, closes and cancels, several in one calculation, with lots held and without.
bool notes(bool any) {
    Host host(any);
    std::uint32_t seed = 1;
    const auto below = [&](std::uint32_t n) {
        seed = seed * 1103515245u + 12345u;
        return (seed >> 16) % n;
    };
    int compared = 0, turned = 0, wrong = 0;
    host.calculation = [&] {
        for (auto calls = below(12); calls; --calls) {
            const bool buys = below(2) == 0;
            // An ID that waits in one direction can't be sent in the other.
            const std::string id(1, static_cast<char>((buys ? 'a' : 'A') + below(3)));
            const double units = 1 + below(5);
            const auto last = host.desk().state().tail;
            auto want = host.walked();
            const auto kind = below(9);
            if (!kind) host.strategy_cancel(id);
            else if (kind == 1) host.strategy_close_all();
            else if (kind < 4) host.strategy_close(id);
            else if (kind < 6) host.strategy_order(id, buys, units);
            else host.strategy_entry(id, buys, none, none, units);
            const auto& orders = host.desk().orders();
            if (orders.empty() || orders.back().place <= last) continue;
            // A close carries the whole position.
            if (kind < 4) want.carry = static_cast<double>(std::abs(host.desk().held()));
            const auto got = host.desk().placement(orders.back()).origin;
            ++compared;
            turned += host.turned(want);
            if (got.position_side == want.side && got.position_cycle_seq == want.cycle && got.carry == want.carry)
                continue;
            if (++wrong > 3) continue;
            std::fprintf(stderr, "FAIL bar %d: side %d/%d, position %lld/%lld, carry %g/%g\n",
                         host.pine_bar_index(), got.position_side, want.side,
                         static_cast<long long>(got.position_cycle_seq), static_cast<long long>(want.cycle),
                         got.carry, want.carry);
        }
    };
    if (!host.play(1'000)) return false;
    if (compared < 1'000 || turned < 100) {
        std::fprintf(stderr, "NOT COMPARED: %d calls, expected 1000; %d behind a turn, expected 100\n",
                     compared, turned);
        return false;
    }
    std::printf("%s %d calls, closes %s: %d noted otherwise than a walk gives\n", wrong ? "FAIL" : "PASS",
                compared, any ? "by entry" : "from the oldest lot on", wrong);
    return !wrong;
}
} // namespace

int main() {
    bool good = true;
    for (const bool held : {false, true}) good &= rows(1'000, held);
    for (const bool any : {false, true}) good &= notes(any);
    return good ? 0 : 1;
}
