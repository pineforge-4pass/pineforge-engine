// A stop keeps its original order and amount until its turn to fill.
#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;
enum class Schedule { OpeningSell, BuyAfterExit };

class Probe final : public Host {
public:
    Probe(Amount a, Schedule schedule) : Host(a), schedule(schedule) {}
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        if (schedule == Schedule::OpeningSell) {
            // Both stops are through at 80. Buy first, then sell at that open.
            entry("stop", false, missing, 124);
            strategy_entry("seed", true, missing, 75, 1);
        } else {
            strategy_entry("seed", true, missing, missing, 1);
            strategy_exit("protect", "seed", missing, 96);
            entry("stop", true, missing, 120);
        }
        for (const auto& p : adapter_.fixture_pending_snapshots())
            if (!p.staged && p.snapshot.source_id == "stop") original = p.incarnation;
    }
    const Schedule schedule;
    std::uint64_t original = 0;
};

bool check(Amount a, Schedule s) {
    Probe p(a, s);
    const bool sell = s == Schedule::OpeningSell;
    const char* label = sell ? "opening sell" : "buy after exit";
    const std::vector<Bar> bars = sell
        ? std::vector<Bar>{flat(0, 120), flat(1, 80), flat(2, 80)}
        : std::vector<Bar>{flat(0, 100), bar(1, 100, 126, 95, 110), flat(2, 140), flat(3, 140)};
    if (!p.completed(bars) || !p.original) {
        std::fprintf(stderr, "expected last bar %zu and a live stop; got bar %d, stop %s, error '%s'\n",
                     bars.size() - 1, p.last_bar, p.original ? "present" : "absent", p.last_error().c_str());
        return report("NOT COMPARED", label, a);
    }
    const auto* seed = p.only_fill("seed");
    const auto* protect = p.only_fill("protect");
    // Derived from the rule; no TradingView recording.
    // The sell is already through at the signal close. The buy waits for 120.
    const double price = 120.0;
    const double money = a == Amount::Cash ? 825.0 : 20'000.0 * 0.0425;
    const double contracts = std::floor(money / (price * 2) / 0.25) * 0.25;
    const double opened = sell ? -(contracts - 1) : contracts;
    const auto* fill = p.only_fill("stop");
    // expectation corrected: buy on bar 2 at 140 -> bar 1 at 120, because the exit frees the book first.
    const bool ok = seed && seed->bar == 1 && seed->opened == 1 && seed->price == (sell ? 80 : 100)
        && fill && fill->incarnation == p.original && fill->ordinal > seed->ordinal
        && fill->bar == 1 && fill->price == (sell ? 80 : 120)
        && (sell ? fill->phase == NativePathPhase::Open
                 : protect && protect->bar == 1 && protect->price == 96 && protect->closed == 1
                     && seed->ordinal < protect->ordinal && protect->ordinal < fill->ordinal)
        && fill->closed == (sell ? 1 : 0) && fill->opened == opened
        && p.fills.size() == (sell ? 2U : 3U) && p.live_position_size() == opened;
    return report(ok ? "PASS" : "FAIL", label, a);
}
} // namespace

int main() {
    bool ok = true;
    for (auto s : {Schedule::OpeningSell, Schedule::BuyAfterExit})
        for (auto a : {Amount::Cash, Amount::Equity, Amount::DefaultEquity}) ok &= check(a, s);
    return ok ? 0 : 1;
}
