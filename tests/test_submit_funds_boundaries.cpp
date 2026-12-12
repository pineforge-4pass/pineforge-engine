#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

enum class Action { Reverse, Open, AddStop };

class Probe final : public Host {
public:
    explicit Probe(Action action) : Host(Amount::Fixed, false, 3, 100), action(action) {
        if (action == Action::Open) {
            source::StrategyOverrides settings;
            settings.initial_capital = std::nextafter(20'000.0, 0.0);
            set_strategy_override(settings);
        }
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 && action != Action::Open)
            strategy_entry("seed", true, missing, missing, 40);
        if (last_bar != 1) return;
        held = live_position_size();
        before = pending_order_count();
        if (action == Action::AddStop)
            strategy_entry("next", true, missing, 101, 70);
        else
            strategy_entry("next", action == Action::Open, missing, missing, 100);
        after = pending_order_count();
        if (action == Action::Reverse && after == 1) {
            pf_pending_order_v1_t row{};
            if (pending_intent_view().copy_v1(0, &row) == 0 && std::string(row.id) == "next")
                close_only = row.affordability_close_only;
        }
    }

    Action action;
    double held = missing;
    int before = -1, after = -1, close_only = -1;
};

bool check(const char* name, Action action, double close) {
    Probe p(action);
    const bool done = p.completed({flat(0, 100), bar(1, 100, 100, close, close),
                                   flat(2, 100), flat(3, 100)});
    const double held = action == Action::Open ? 0 : 40;
    const auto* seed = p.only_fill("seed");
    const bool seeded = held == 0 ? !seed
        : seed && seed->bar == 1 && seed->price == 100 && seed->opened == held;
    if (!done || !seeded || p.held != held || p.before != 0 || p.after < 0
        || (action == Action::Reverse && p.after == 1 && p.close_only < 0)) {
        std::printf("NOT COMPARED %s: completed=%d/1 error='%s'/'' seed=%d/1 held=%g/%g "
                    "before=%d/0 after=%d/observed close-only=%d/readable when reversing\n",
                    name, int(done), p.last_error().c_str(), int(seeded), p.held, held,
                    p.before, p.after, p.close_only);
        return false;
    }
    const auto* next = p.only_fill("next");
    const bool turn = action == Action::Reverse;
    const double expected = turn ? -100 : held;
    const bool ok = p.after == int(turn) && p.live_position_size() == expected
        && (turn ? p.close_only == 0 && next && next->bar == 2 && next->price == 100
                       && next->closed == held && next->opened == expected
                 : !next);
    std::printf("%s %s: pending at submit=%d/%d close-only=%d/%d position=%g/%g\n",
                ok ? "PASS" : "FAIL", name, p.after, int(turn), p.close_only, turn ? 0 : -1,
                p.live_position_size(), expected);
    return ok;
}
} // namespace

int main() {
    // (a) 100% margin, tick .25, point value 2. Long 40 at 100: raw 99.875
    // marks equity at 19990; tick 100 gives 20000, exactly short 100 at 100.
    bool ok = check("half-tick reversal", Action::Reverse, 99.875);
    // (b) 100% margin, tick .25, point value 2. Entry, close and fill all
    // at 100: both equity marks and the cost of short 100 are 20000.
    ok &= check("on-grid reversal", Action::Reverse, 100);
    // (c) 100% margin, tick .25, point value 2, close and open 100. Flat,
    // equity one step below 20000 rounds up to the cost of 100 units.
    ok &= check("equity below rounded cost", Action::Open, 100);
    // (d) 100% margin, tick .25, point value 2, equity 20000. Long 40 at
    // 100, close 100: buy stop 101 costs 14000 alone and 22000 with the lot.
    ok &= check("stop beside held long", Action::AddStop, 100);
    return ok ? 0 : 1;
}
