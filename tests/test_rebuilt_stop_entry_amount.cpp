// A stop keeps its original order and amount until its turn to fill.
#include "entry_amount_fixture.hpp"

#include <variant>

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
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            if (view.copy_v1(i, &row) != 0) {
                ++copy_errors;
                continue;
            }
            if (std::string(row.id) != "stop") continue;
            ++stops;
            if (row.type == 1 && std::isnan(row.limit_price)) {
                level = row.stop_price;
                quantity = row.qty;
                double opening = missing;
                int close_only = -1, partition = -1;
                if (view.probe_fill_qty(i, level, &opening, &close_only, &partition) != 0 || close_only)
                    ++copy_errors;
                units = row.is_long ? opening : -opening;
            }
        }
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        Host::on_native_applied_event(event, context);
        const auto& request = event.request();
        if (request.label != "stop") return;
        const auto* stop = std::get_if<no::Stop>(&request.trigger);
        const auto* transaction = std::get_if<no::Transact>(&request.intent);
        same_stop = stop && stop->price == level && transaction && transaction->signed_units == units;
    }
    const Schedule schedule;
    int stops = 0, copy_errors = 0;
    double level = missing, quantity = missing, units = missing;
    bool same_stop = false;
};

bool check(Amount a, Schedule s) {
    Probe p(a, s);
    const bool sell = s == Schedule::OpeningSell;
    const char* label = sell ? "opening sell" : "buy after exit";
    const std::vector<Bar> bars = sell
        ? std::vector<Bar>{flat(0, 120), flat(1, 80), flat(2, 80)}
        : std::vector<Bar>{flat(0, 100), bar(1, 100, 126, 95, 110), flat(2, 140), flat(3, 140)};
    const bool complete = p.completed(bars);
    if (!complete || p.copy_errors || p.stops != 1) {
        std::fprintf(stderr, "NOT COMPARED %s / %s: complete=%d/1 last bar=%d/%zu "
                     "copy errors=%d/0 stop rows=%d/1 error='%s'\n", label, name(a),
                     complete, p.last_bar, bars.size() - 1, p.copy_errors, p.stops, p.last_error().c_str());
        return false;
    }
    const auto* seed = p.only_fill("seed");
    const auto* protect = p.only_fill("protect");
    // Rule 18, derived, not measured: size once at the call.
    // The sell is already through at the signal close. The buy waits for 120.
    const double price = 120.0;
    const double money = a == Amount::Cash ? 825.0 : 20'000.0 * 0.0425;
    const double contracts = std::floor(money / (price * 2) / 0.25) * 0.25;
    const double opened = sell ? -(contracts - 1) : contracts;
    const auto* fill = p.only_fill("stop");
    // Rule 18: the default equity stop omits qty but is sized at the call,
    // 20,000 * 0.0425 / (120 * 2) = 3.54 cut to 3.5, and the view shows it.
    // expectation corrected: NaN -> 3.5 for the default equity stop.
    const bool qty_matches = p.quantity == contracts;
    // expectation corrected: buy on bar 2 at 140 -> bar 1 at 120, because the exit frees the book first.
    const bool ok = seed && seed->bar == 1 && seed->opened == 1 && seed->price == (sell ? 80 : 100)
        && qty_matches && p.level == (sell ? 124 : 120) && p.units == (sell ? -contracts : contracts)
        && fill && p.same_stop && fill->ordinal > seed->ordinal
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
