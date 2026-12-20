#include <orders/call.hpp>
#include <pineforge/order_run.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pineforge::QuantityIntent;

constexpr double tick = 0.01;
constexpr std::size_t swing = 6;
constexpr std::size_t window = 1000;
constexpr std::size_t windows = 5;

struct Desk final : Host {
    explicit Desk(Scope from_entry) : scope(from_entry) {}

    Scope scope;
    Machine machine{{1, tick},
                    [](const std::string&, std::size_t, std::size_t) -> std::size_t {
                        return 0;
                    }};
    Run run{machine, {}, *this};
    std::size_t bar = 0;
    std::size_t closed = 0;

    bool passed(double) override { return false; }

    void calculate(double, bool) override {
        if (bar % swing == 2 && machine.lots().empty())
            machine.entry({"entry", "entry"}, Side::Buy, 1, 1);
        // Keep both levels five ticks from the opening, even on a repeat call.
        machine.exit({"exit", "exit"}, scope, QuantityIntent::all(),
                     {{Price::Stop, 5 * tick, true}, {Price::Limit, 5 * tick, true}});
    }

    void filled(const Fill& fill) override {
        // A lot is one step, so every take closes a whole trade.
        closed += fill.taken.size();
    }
};

struct History {
    std::array<std::size_t, windows> peak{}, last{};

    void record(std::size_t bar, std::size_t size) {
        const auto i = (bar - 1) / window;
        peak[i] = std::max(peak[i], size);
        last[i] = size;
    }

    void print() const {
        for (std::size_t i = 0; i < windows; ++i)
            std::cerr << "  bar " << (i + 1) * window << ": " << last[i]
                      << " (window peak " << peak[i] << ")\n";
    }
};

bool bounded(Scope scope) {
    Desk desk(scope);
    History orders, book, cover, seen, lots, exits, done, cover_legs, exit_legs, work, closed;
    int ticks = 10000;
    for (std::size_t bar = 1; bar <= windows * window; ++bar) {
        desk.bar = bar;
        // Rise for six bars, then fall for six. The fifth bar of each
        // swing crosses the limit on the way up or the stop on the way down.
        const int direction = ((bar - 1) / swing) % 2 == 0 ? 1 : -1;
        desk.run.open(ticks * tick);
        desk.run.move((ticks - direction) * tick);
        ticks += 2 * direction;
        desk.run.close(ticks * tick);

        const auto& state = desk.machine.state();
        orders.record(bar, state.orders.size());
        book.record(bar, state.book.size());
        cover.record(bar, state.cover.size());
        seen.record(bar, state.seen.size());
        lots.record(bar, state.lots.size());
        std::size_t waiting = 0, attached = 0, finished = 0, legs = 0, working = 0;
        for (const auto& call : state.cover) waiting += call.legs.size();
        for (const auto& lot : state.lots) {
            attached += lot.exits.size();
            finished += desk.machine.done(lot).size();
            for (const auto& exit : lot.exits) {
                legs += exit.legs.size();
                working += exit.work.size();
            }
        }
        cover_legs.record(bar, waiting);
        exits.record(bar, attached);
        done.record(bar, finished);
        exit_legs.record(bar, legs);
        work.record(bar, working);
        closed.record(bar, desk.closed);
    }

    const char* mode = scope.id.empty() ? "without from_entry" : "with from_entry";
    bool ok = true;
    if (desk.closed < 500) {
        std::cerr << mode << ": closed trades " << desk.closed << ", expected at least 500\n";
        closed.print();
        ok = false;
    }
    const auto check = [&](const char* part, const History& sizes, std::size_t bound) {
        const auto largest = *std::max_element(sizes.peak.begin(), sizes.peak.end());
        const auto first = sizes.peak.front(), last = sizes.peak.back();
        if (last <= first && largest <= bound) return;
        std::cerr << mode << ": " << part;
        if (last > first)
            std::cerr << " peak grew from " << first << " to " << last << " (+" << last - first << ')';
        if (largest > bound)
            std::cerr << " peak " << largest << " exceeds bound " << bound << " by " << largest - bound;
        std::cerr << '\n';
        sizes.print();
        ok = false;
    };

    // One entry id, at most one waiting entry or one open lot. The same
    // exit covers it with two legs. A full close leaves no partial lot.
    check("orders", orders, 1);
    check("book", book, 1);
    check("cover", cover, 1);
    check("seen", seen, 1);
    check("lots", lots, 1);
    check("lot.exits", exits, 1);
    check("lot.done", done, 0);
    check("cover.legs", cover_legs, 2);
    check("exit.legs", exit_legs, 2);
    check("exit.work", work, 2);
    return ok;
}
} // namespace

int main() {
    const bool named = bounded({"entry"});
    const bool all = bounded({});
    return named && all ? 0 : 1;
}
