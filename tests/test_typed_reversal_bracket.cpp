// Compare the working stop before the entry call and at the next open.
// A refusal at that open leaves the original lot without its old stop.
// The declined case and its re-call were recorded on TradingView on 2026-12-13.
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;
using Phase = NativePathPhase;
using Event = std::uint64_t;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double capital = 3030, entry_price = 60, signal = 64, seed = 1.5;
constexpr double point_value = 4, fx = 1.25, step = 0.5, tick = 0.125;
constexpr double stop = 58, high = 67, low = 56;
constexpr int entry_bar = 1, arm_bar = 2, signal_bar = 3, decision_bar = 4, last_bar = 5;

struct Scenario {
    const char* name;
    std::optional<QtyType> type;
    double amount;
    double open;
    double margin_pct;
    bool recall = false;
};

double equity_at(double price) {
    return capital + seed * (price - entry_price) * point_value * fx;
}

// The new side is an opening, after closing the seed. No fees or slippage.
// Convert the input money at the sending close; the fill quote only prices margin.
double contracts(const Scenario& s, double price) {
    if (!s.type) return 0;
    const double money = *s.type == QtyType::PERCENT_OF_EQUITY
        ? equity_at(price) * s.amount / 100 : s.amount;
    const double units = *s.type == QtyType::FIXED ? s.amount : money / (price * point_value * fx);
    return step * std::floor(units / step);
}

double required(const Scenario& s, double price) {
    return contracts(s, signal) * price * point_value * fx * s.margin_pct / 100;
}

std::array<Bar, last_bar + 1> feed(double open, double last_low) {
    constexpr std::int64_t start = 1'767'225'600'000LL; // 2026-01-01 00:00 UTC
    const auto bar = [&](int i, double o, double h, double l, double c) -> Bar {
        return {o, h, l, c, 240, start + 60'000LL * i};
    };
    return {{bar(0,60,61,59,60), bar(1,60,61,59,60), bar(2,60,64,59,64),
             bar(3,64,65,63,64), bar(4,open,high,low,64), bar(5,64,65,last_low,64)}};
}

void need(bool condition, const char* evidence) {
    if (!condition) throw std::runtime_error(evidence);
}

struct Book {
    NativeCoordinate point;
    double quote, exposure, equity;
    std::vector<NativeOpenLot> lots;
    std::vector<pf_pending_order_v1_t> pending;

    const pf_pending_order_v1_t* order(const char* id) const {
        const pf_pending_order_v1_t* found = nullptr;
        for (const auto& p : pending) if (std::strcmp(p.id, id) == 0) {
            need(!found, "ambiguous pending order ID");
            found = &p;
        }
        return found;
    }

    bool holds_seed(Event parent) const {
        return exposure == seed && lots.size() == 1 && lots[0].entry_label == "L"
            && lots[0].entry_incarnation == parent && lots[0].entry_bar_index == entry_bar
            && lots[0].entry_price == entry_price && lots[0].signed_units == seed;
    }
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Scenario& s) : s_(s) {
        source::PineStrategyConfig c;
        c.calc_on_order_fills = true;
        c.initial_capital = capital;
        c.default_qty_type = static_cast<int>(QtyType::FIXED);
        c.default_qty_value = 3; // both entries supply their own quantity
        c.margin_long = c.margin_short = s.margin_pct;
        configure_pine_strategy(c);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(point_value);
        set_syminfo_metadata("qty_step", step);
        need(set_account_currency_fx_scalar(fx), "scalar FX setup");
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const auto p = current_execution_point();
        if (!p || p->decision.coordinate.provenance != NativePriceProvenance::Calculation) return;
        const int i = p->decision.coordinate.interval_index;
        if (i < 0 || i > last_bar || pine_bar_index() != i) {
            wrong_bar = true;
            return;
        }
        ++calculations[i];
        if (i == 0) strategy_entry("L", true, na, na, seed, "", "", 0, static_cast<int>(QtyType::FIXED));
        if (i == arm_bar) strategy_exit("X", "L", na, stop);
        if (i == signal_bar) {
            standing = book(*p); // before submitting R
            if (s_.type) strategy_entry("R", false, na, na, s_.amount, "", "", 0, static_cast<int>(*s_.type));
        }
        if (i == decision_bar) {
            after = book(*p);
            if (s_.recall) strategy_exit("X", "L", na, stop);
        }
    }

    // The opening checkpoint precedes the order walk.
    void snapshot_script_state() override {
        const auto p = current_execution_point();
        if (p && p->decision.coordinate.interval_index == decision_bar
            && p->decision.coordinate.path_phase == Phase::Open
            && p->decision.coordinate.provenance == NativePriceProvenance::ModeledOHLCOpen) {
            ++checkpoints;
            opening = book(*p);
        }
    }

    bool wrong_bar = false;
    int checkpoints = 0;
    std::array<int, last_bar + 1> calculations{};
    std::optional<Book> standing, opening, after;

private:
    const Scenario& s_;
    Book book(const NativeCurrentPointView& p) const {
        Book b{p.decision.coordinate, p.price, physical_position().signed_units,
               native_marked_equity(p.price), native_open_lots(p.price), {}};
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            need(view.copy_v1(i, &row) == 0 && row.struct_version == PF_PENDING_ORDER_STRUCT_VERSION
                 && row.size == sizeof(row), "pending read failed");
            b.pending.push_back(row);
        }
        return b;
    }
};

struct Tape {
    std::vector<no::ExecutionAppliedEvent> fills;
    std::vector<NativeDriverPoint> path;

    Event waypoint(Phase phase, double price) const {
        Event found = 0;
        for (const auto& p : path) if (p.coordinate.path_phase == phase && p.raw_price == price) {
            need(!found, "ambiguous driver phase");
            found = p.coordinate.ordinal;
        }
        need(found != 0, "missing driver phase or wrong price");
        return found;
    }
};

Tape read_tape(const Host& h) {
    Tape t;
    for (const auto& e : h.native_events(0)) {
        if (e.driver && e.driver->coordinate.interval_index == decision_bar) t.path.push_back(*e.driver);
        if (!e.command) continue;
        if (auto* f = std::get_if<no::ExecutionAppliedEvent>(&*e.command)) t.fills.push_back(*f);
    }
    return t;
}

bool fill_is(const no::ExecutionAppliedEvent& e, const char* id, int bar, Phase phase,
             double price, double opened, double closed) {
    return e.request().label == id && e.interval_index() == bar && e.cursor.point.path_phase == phase
        && e.resolved_price == price && e.opened_units == opened && e.closed_units == closed && e.terminal;
}

void check_stop(const Book& b, Event parent) {
    const auto* x = b.order("X");
    need(x && std::strcmp(x->from_entry, "L") == 0 && !x->is_long && x->qty == seed
         && x->stop_price == stop && std::isnan(x->limit_price), "working X stop attached to L");
    need(b.holds_seed(parent), "X owner and seed exposure");
}

void compare(const Scenario& s) {
    const auto bars = feed(s.open, s.recall ? 57 : 63);
    Host h(s);
    h.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (!h.last_error().empty()) throw std::runtime_error(h.last_error());
    const auto state = h.native_state();
    need(state.kind == NativeLifecycleKind::Completed && state.completion == NativeCompletion::BatchComplete
         && state.spec && state.spec->account_fx == fx
         && state.spec->point_value == point_value && state.spec->quantity_grid == step, "completed run and sizing inputs");
    for (int n : h.calculations) need(n == 1, "missing or repeated ordinary bar calculation");
    need(!h.wrong_bar && h.checkpoints == 1 && h.standing && h.opening && h.after, "missing or ambiguous observation");
    const auto& prior = *h.standing;
    const auto& open = *h.opening;
    const auto& after = *h.after;
    const auto tape = read_tape(h);
    const Event o = tape.waypoint(Phase::Open, s.open);
    const Event hi = tape.waypoint(Phase::High, high);
    const Event lo = tape.waypoint(Phase::Low, low);
    need(prior.point.ordinal < o && o == open.point.ordinal && o < hi && hi < lo && lo < after.point.ordinal
         && prior.quote == signal && open.quote == s.open && prior.equity == equity_at(signal)
         && open.equity == equity_at(s.open), "signal, pre-match open, high, stop-crossing low, close");
    need(!tape.fills.empty() && fill_is(tape.fills.front(), "L", entry_bar, Phase::Open, entry_price, seed, 0)
         && tape.fills.front().ordinal < prior.point.ordinal, "seed fill ID/bar/phase/price/size");
    const auto parent = tape.fills.front().opened_lot_incarnation;
    check_stop(prior, parent);
    need(!prior.order("R"), "X was armed before the entry call");
    need(open.holds_seed(parent) && open.lots[0].cycle == prior.lots[0].cycle,
         "original lot and seed exposure before matching");

    const auto* r = open.order("R");
    const double units = contracts(s, signal);
    const double cost = required(s, s.open);
    const bool funded = cost <= equity_at(signal);
    if (s.type) {
        need(required(s, signal) <= equity_at(signal) && funded == (cost <= equity_at(s.open)),
             "placement must fit; signal and marked equity must agree on open funding");
        // The pending order is the whole sell, already sized at the signal.
        need(r && !r->is_long && r->qty == seed + units && r->sbmt_tx_qty == seed + units
             && std::isnan(r->stop_price) && std::isnan(r->limit_price) && !open.order("X"),
             "R must replace the working stop with a sell for the seed plus the new short");
    } else {
        need(!r, "unexpected R in bracket-only control");
        check_stop(open, parent);
    }
    std::cout << "OBS " << s.name << " bar=" << decision_bar << "/Open price=" << open.quote << " L=" << open.exposure
              << " stop=" << prior.order("X")->stop_price << " sell=" << (r ? r->qty : 0)
              << " equity=" << open.equity << " units=" << units << " required=" << cost
              << " open-event=" << o
              << " fills=" << tape.fills.size() << " funded=" << funded
              << " close-position=" << after.exposure << '\n';
    for (const auto& f : tape.fills)
        std::cout << "  fill " << f.request().label << '#' << f.handle().incarnation << " event=" << f.ordinal
                  << " bar=" << f.interval_index() << " phase=" << static_cast<int>(f.cursor.point.path_phase)
                  << " price=" << f.resolved_price << " opened=" << f.opened_units << " closed=" << f.closed_units << '\n';
    need(!after.order("R") && !after.order("X")
         && h.physical_position().signed_units == (s.recall ? 0 : after.exposure),
         "no working sell or old stop at the decision close; final physical exposure");
    // The chart callback plays the whole bar. Its fills carry their own
    // path phase; their journal ordinals follow the driver's waypoints.
    if (!r) {
        need(tape.fills.size() == 2
             && fill_is(tape.fills[1], "X", decision_bar, Phase::Low, stop, 0, seed)
             && tape.fills[1].ordinal > lo && after.exposure == 0 && after.lots.empty(),
             "bracket-only control: X must actually fill on the low");
    } else if (!funded) {
        // An unfunded sell leaves no fill and does not wake the old stop.
        need(after.holds_seed(parent) && after.lots[0].cycle == prior.lots[0].cycle,
             "decline control: original L remains through the low");
        if (!s.recall) {
            need(tape.fills.size() == 1 && h.trade_count() == 0,
                 "decline control: only the seed filled");
        } else {
            need(tape.fills.size() == 2
                 && fill_is(tape.fills[1], "X", last_bar, Phase::Low, stop, 0, seed),
                 "decline recall: X closes L on the next low");
        }
    } else {
        need(tape.fills.size() == 2, "funded control: seed, reversal, bracket cancellation");
        const auto& rev = tape.fills[1];
        need(fill_is(rev, "R", decision_bar, Phase::Open, s.open, -units, seed)
             && rev.interval_open_ms() == bars[decision_bar].timestamp
             && rev.cursor.point.provenance == NativePriceProvenance::ModeledOHLCOpen
             && std::get<no::Transact>(rev.request().intent).signed_units == -r->qty
             && after.exposure == -units && after.lots.size() == 1 && after.lots[0].entry_label == "R"
             && after.lots[0].entry_incarnation == rev.opened_lot_incarnation
             && after.lots[0].entry_price == s.open && after.lots[0].signed_units == -units,
             "funded R must actually close L and open the sized short");
    }
    if (tape.fills.size() == 2) {
        need(h.trade_count() == 1, "exactly one closed seed trade");
        const auto trade = h.get_trade(0);
        const auto& exit = tape.fills[1];
        need(trade.entry_id == "L" && trade.entry_incarnation == parent && trade.qty == seed
             && trade.entry_bar_index == entry_bar && trade.entry_price == entry_price
             && trade.exit_id == exit.request().label && trade.exit_bar_index == exit.interval_index()
             && trade.exit_price == exit.resolved_price && trade.exit_from_bracket == (!r || s.recall),
             "the closed trade must match both fills and the exit that took the seed");
    }
}
} // namespace

int main() {
    const Scenario cash{"cash", QtyType::CASH, 2420, 64, 50};
    const Scenario fixed{"fixed", QtyType::FIXED, contracts(cash, cash.open), cash.open, cash.margin_pct};
    const Scenario stop_only{"stop-only", std::nullopt, 0, 65, 50};
    const Scenario declined{"cash-declined", QtyType::CASH, 6200, 65, 50};
    need(declined.open == stop_only.open && declined.margin_pct == stop_only.margin_pct,
         "decline and stop-only controls must share open and margin");
    const Scenario controls[] = {
        stop_only, fixed,
        declined,
        {"cash-declined-recall", declined.type, declined.amount, declined.open, declined.margin_pct, true},
        {"cash-margin-rescue", QtyType::CASH, 6200, 65, 0.125},
        {"percent-small", QtyType::PERCENT_OF_EQUITY, 15, 64, 50},
        {"percent-lower-margin", QtyType::PERCENT_OF_EQUITY, 40, 64, 20},
    };
    const Scenario candidates[] = {
        cash, {"percent", QtyType::PERCENT_OF_EQUITY, 40, 64, 50},
        {"percent-equity-basis", QtyType::PERCENT_OF_EQUITY, 42, 64, 50},
        // Check the entire cash turn and cancellation through the high.
        {"cash-level-open", QtyType::CASH, 6200, 64, 0},
    };
    bool comparable = true;
    const auto run = [&](const Scenario& s) {
        try {
            compare(s);
        } catch (const std::exception& e) {
            comparable = false;
            std::cerr << "NOT COMPARED " << s.name << ": " << e.what() << '\n';
        }
    };
    for (const auto& s : controls) run(s);
    for (const auto& s : candidates) run(s);
    if (!comparable) return 2;
    std::cout << "PASS entry calls ended the old stop before the open; decline and touch controls passed\n";
}
