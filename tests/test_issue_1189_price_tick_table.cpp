// An optional table describes price bands beside the run's declared tick.
//
// The synthetic table is 0.5 below 500, 1 below 1000 and 5 from 1000 up. The
// synthetic series visits five sides in turn -- 400, 700, 1200, 800, 440 -- so
// it crosses both thresholds upward and then downward. On every side the same
// script opens one long lot and leaves it through one order type.
//
// What each row holds:
//   k1  the table answers band queries, while fills use the declared tick;
//   k2  with no table the kernel reads its one tick at every price;
//   k3  the kernel refuses a table it cannot read, and keeps the one it has;
//   a1  syminfo.mintick keeps the declared tick across every band;
//   o1  a stop given in ticks (loss) counts the declared tick from the entry;
//   o2  a limit given in ticks (profit) counts the same tick;
//   o3  trail_points and trail_offset count the same tick;
//   p1  market fills at off-grid opens book on the declared grid, and the
//       run's net profit is the money those fills make;
//   h1  the adapter's state hash folds the table;
//   r1  table ticks need not share a grid;
//   b1  a stop bracket in ticks, placed in the same call as its stop entry,
//       counts the declared tick from the entry's fill;
//   b2  the same for a limit bracket;
//   b3  both legs of a bracket placed beside its entry count the same tick;
//   s1  a series that begins on the coarsest band reads and trades on the
//       declared grid from the first bar;
//   o4  the same trail issued again while it rides keeps its ride;
//   l1  the stream engine layout stamp is pinned across the header,
//       runtime export and measured pin table.
//
// The stop fills first on both bracket charts. Read both working prices
// at the entry fill so a wrong limit cannot hide behind the stop.
//
// The reference is the same run without the table. The three band ticks
// still serve as controls: their exits must differ on every side.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kCapital = 1000000.0;
constexpr double kPointValue = 2.0;
constexpr double kQty = 1.0;
// expectation corrected: the tick of each band -> 0.01 throughout, because
// the table no longer sets order prices.
// The symbol declares one syminfo.mintick for the entire history.
constexpr double kOrderTick = 0.01;
constexpr double kLossTicks = 6.0;
constexpr double kProfitTicks = 6.0;
constexpr double kTrailTicks = 4.0;
constexpr std::int64_t kStart = 1775088000000LL; // 2026-04-02 00:00 UTC
constexpr std::int64_t kStep = 900000LL;         // 15m bars

// 0.5 below 500, 1 below 1000, 5 at and above 1000.
const double kThresholds[] = {500.0, 1000.0};
const double kTicks[] = {0.5, 1.0, 5.0};
constexpr int kThresholdCount = 2;

// The five sides of the series and the tick of each.
const double kBases[] = {400.0, 700.0, 1200.0, 800.0, 440.0};
const double kSideTicks[] = {0.5, 1.0, 5.0, 1.0, 0.5};
constexpr int kSides = 5;
// Six bars of the side's own script, then one bridge bar to the next side.
constexpr int kBarsPerSide = 7;
constexpr int kBridgeStep = 6;
constexpr int kBarCount = kSides * kBarsPerSide;

bool near(double a, double b) { return std::fabs(a - b) <= 1e-9; }

Bar mk(int i, double o, double h, double l, double cl) {
    return Bar{o, h, l, cl, 1000.0, kStart + static_cast<std::int64_t>(i) * kStep};
}

// BracketStop and BracketLimit place the bracket in the same call as a stop
// entry; TrailAgain issues its trail a second time while it rides.
enum class Kind { Stop, Limit, Trail, Market, Idle, BracketStop, BracketLimit, TrailAgain };

// The price a side rests at after its exit, where the bridge bar opens.
double rest_offset(Kind kind) {
    if (kind == Kind::Stop || kind == Kind::BracketStop) return -35.0;
    if (kind == Kind::Limit || kind == Kind::BracketLimit) return 40.0;
    if (kind == Kind::Trail || kind == Kind::TrailAgain) return 12.0;
    if (kind == Kind::Market) return 8.0;
    return 0.0;
}

// The side a slot of the series visits. A series may begin on any side; it
// then takes the others in the order of kBases, wrapping round.
int side_at(int first, int slot) { return (first + slot) % kSides; }

std::vector<Bar> bars_for(Kind kind, int first, int side_count) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(side_count * kBarsPerSide));
    for (int side = 0; side < side_count; ++side) {
        const double b = kBases[side_at(first, side)];
        const int at = side * kBarsPerSide;
        const double rest = b + rest_offset(kind);
        // Step 0: a quiet bar on the side; the script places the entry.
        bars.push_back(mk(at, b, b + 2.0, b - 2.0, b));
        if (kind == Kind::Stop || kind == Kind::BracketStop) {
            // The entry fills at an open on every grid; the next bar opens
            // above every stop level and trades down through all of them.
            bars.push_back(mk(at + 1, b + 5.0, b + 7.0, b + 3.0, b + 5.0));
            bars.push_back(mk(at + 2, b + 5.0, b + 6.0, b - 40.0, rest));
            bars.push_back(mk(at + 3, rest, rest + 2.0, rest - 2.0, rest));
        } else if (kind == Kind::Limit || kind == Kind::BracketLimit) {
            // The next bar opens below every limit level and trades up
            // through all of them.
            bars.push_back(mk(at + 1, b + 5.0, b + 7.0, b + 3.0, b + 5.0));
            bars.push_back(mk(at + 2, b + 5.0, b + 45.0, b + 4.0, rest));
            bars.push_back(mk(at + 3, rest, rest + 2.0, rest - 2.0, rest));
        } else if (kind == Kind::Trail) {
            // One bar runs from its low to a close at its high, so the trail
            // arms and rides without a retrace; the next falls from that high.
            bars.push_back(mk(at + 1, b + 5.0, b + 7.0, b + 3.0, b + 5.0));
            bars.push_back(mk(at + 2, b + 5.0, b + 45.0, b + 5.0, b + 45.0));
            bars.push_back(mk(at + 3, b + 45.0, b + 45.0, b + 10.0, rest));
        } else if (kind == Kind::TrailAgain) {
            // The trail's bars, but the falling bar opens one point under the
            // high the trail rode to. A trail that kept its ride leaves from
            // that high; one that began again leaves from this open.
            bars.push_back(mk(at + 1, b + 5.0, b + 7.0, b + 3.0, b + 5.0));
            bars.push_back(mk(at + 2, b + 5.0, b + 45.0, b + 5.0, b + 45.0));
            bars.push_back(mk(at + 3, b + 44.0, b + 44.0, b + 10.0, rest));
        } else if (kind == Kind::Market) {
            // The entry and the close both fill at opens that lie on no grid
            // of the table.
            bars.push_back(mk(at + 1, b + 1.3, b + 3.0, b + 1.0, b + 2.0));
            bars.push_back(mk(at + 2, b + 2.0, b + 4.0, b + 1.0, b + 3.0));
            bars.push_back(mk(at + 3, b + 7.6, b + 9.0, b + 6.0, rest));
        } else {
            bars.push_back(mk(at + 1, b, b + 2.0, b - 2.0, b));
            bars.push_back(mk(at + 2, b, b + 2.0, b - 2.0, b));
            bars.push_back(mk(at + 3, b, b + 2.0, b - 2.0, b));
        }
        bars.push_back(mk(at + 4, rest, rest + 2.0, rest - 2.0, rest));
        bars.push_back(mk(at + 5, rest, rest + 2.0, rest - 2.0, rest));
        // Step 6, the bridge: it opens on this side and closes on the next
        // one's base. Nothing is working and the book is flat.
        const double next = side + 1 < side_count ? kBases[side_at(first, side + 1)] : rest;
        const double high = (rest > next ? rest : next) + 1.0;
        const double low = (rest < next ? rest : next) - 1.0;
        bars.push_back(mk(at + kBridgeStep, rest, high, low, next));
    }
    return bars;
}

struct Setup {
    Kind kind;
    bool banded;
    double tick;
    const double* thresholds = kThresholds;
    const double* ticks = kTicks;
    int threshold_count = kThresholdCount;
    // The side the series begins on (an index into kBases).
    int first = 0;
    bool two_sided_bracket = false;
};

struct BracketFill {
    std::string id;
    int bar;
    double price, opened, closed;
    int pending;
    std::vector<pf_pending_order_v1_t> orders;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Setup& setup) : setup_(setup) {
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = kQty;
        config.pyramiding = 1;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(setup_.tick);
        set_syminfo_pointvalue(kPointValue);
        if (setup_.banded) {
            set_price_tick_table(setup_.thresholds, setup_.ticks, setup_.threshold_count);
        }
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == previous_) return;
        previous_ = i;
        seen_ticks.emplace_back(i, syminfo_.mintick);
        if (setup_.kind == Kind::Idle || i < 0 || i >= kBarCount) return;
        const int side = i / kBarsPerSide;
        const int step = i % kBarsPerSide;
        const std::string entry_id = "e" + std::to_string(side);
        const std::string exit_id = "x" + std::to_string(side);
        if (step == 0 && (setup_.kind == Kind::BracketStop
                          || setup_.kind == Kind::BracketLimit)) {
            // A stop entry five points over this close, and its bracket in
            // the same call: the bracket waits for a fill it has no price for.
            strategy_entry(entry_id, true, kNaN, bar.close + 5.0, kQty);
            const double profit = setup_.two_sided_bracket || setup_.kind == Kind::BracketLimit
                ? kProfitTicks : kNaN;
            const double loss = setup_.two_sided_bracket || setup_.kind == Kind::BracketStop
                ? kLossTicks : kNaN;
            strategy_exit(exit_id, entry_id, kNaN, kNaN, kNaN, kNaN, kNaN,
                          100.0, {}, kNaN, {}, profit, loss);
        } else if (step == 0) {
            strategy_entry(entry_id, true, kNaN, kNaN, kQty);
        } else if (step == 1) {
            if (setup_.kind == Kind::Stop) {
                strategy_exit(exit_id, entry_id, kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kLossTicks);
            } else if (setup_.kind == Kind::Limit) {
                strategy_exit(exit_id, entry_id, kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kProfitTicks, kNaN);
            } else if (setup_.kind == Kind::Trail || setup_.kind == Kind::TrailAgain) {
                // trail_points and trail_offset, both in ticks.
                strategy_exit(exit_id, entry_id, kNaN, kNaN, kTrailTicks, kTrailTicks, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kNaN);
            }
        } else if (step == 2 && setup_.kind == Kind::Market) {
            strategy_close_all();
        } else if (step == 2 && setup_.kind == Kind::TrailAgain) {
            // The same trail, issued a second time while it rides.
            strategy_exit(exit_id, entry_id, kNaN, kNaN, kTrailTicks, kTrailTicks, kNaN,
                          100.0, {}, kNaN, {}, kNaN, kNaN);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (!setup_.two_sided_bracket) return;
        fills.push_back({event.request().label, event.interval_index(), event.resolved_price,
                         event.opened_units, event.closed_units, pending_order_count(), {}});
        auto& fill = fills.back();
        for (int i = 0; i < fill.pending; ++i) {
            pf_pending_order_v1_t order{};
            if (observe_pending_copy_v1(i, &order) != 0) break;
            fill.orders.push_back(order);
        }
    }

    // The kernel's own rounding, on this host.
    double kernel_round(double price) const { return round_to_mintick(price); }
    double kernel_grid(double price) const { return tick_grid_price(price); }
    std::uint64_t hash_now() { return static_cast<std::uint64_t>(broker_state_hash()); }
    double profit_now() const { return net_profit(); }
    // Installs a table; false and the refusal's text when the kernel refuses.
    bool install(const double* thresholds, const double* ticks, int threshold_count) {
        try {
            set_price_tick_table(thresholds, ticks, threshold_count);
            refusal.clear();
            return true;
        } catch (const std::exception& error) {
            refusal = error.what();
            return false;
        }
    }

    Setup setup_;
    int previous_ = -1;
    std::vector<std::pair<int, double>> seen_ticks;
    std::vector<BracketFill> fills;
    std::string refusal;
};

struct Outcome {
    bool ran = false;
    int status = -1;
    std::string error;
    std::vector<Trade> trades;
    double net_profit = kNaN;
    std::vector<std::pair<int, double>> seen_ticks;
    std::vector<BracketFill> fills;
    double position = kNaN;
    int pending = -1;
};

Outcome run_setup(const Setup& setup, int side_count = kSides) {
    Outcome out;
    const std::vector<Bar> bars = bars_for(setup.kind, setup.first, side_count);
    try {
        Host host(setup);
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
        out.ran = true;
        out.status = host.last_run_status();
        out.error = host.last_error();
        for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
            out.trades.push_back(host.get_trade(static_cast<int>(idx)));
        }
        out.net_profit = host.profit_now();
        out.seen_ticks = std::move(host.seen_ticks);
        out.fills = std::move(host.fills);
        out.position = host.live_position_size();
        out.pending = host.pending_order_count();
    } catch (const std::exception& error) {
        out.error = error.what();
    }
    return out;
}

bool clean(const Outcome& out) {
    return out.ran && out.status == 0 && out.error.empty()
        && out.trades.size() == static_cast<std::size_t>(kSides);
}

bool same_trade(const Trade& a, const Trade& b) {
    return a.entry_id == b.entry_id && a.exit_id == b.exit_id && a.is_long == b.is_long
        && near(a.qty, b.qty) && a.entry_bar_index == b.entry_bar_index
        && a.exit_bar_index == b.exit_bar_index && near(a.entry_price, b.entry_price)
        && near(a.exit_price, b.exit_price) && a.exit_from_bracket == b.exit_from_bracket
        && a.open_at_end == b.open_at_end;
}

double trade_money(const Trade& trade) {
    return (trade.exit_price - trade.entry_price) * trade.qty * kPointValue
        * (trade.is_long ? 1.0 : -1.0);
}

void print_trades(const char* label, const Outcome& out) {
    std::printf("  %s: ran=%d status=%d error='%s' net_profit=%.10g trades=%zu\n", label,
                out.ran ? 1 : 0, out.status, out.error.c_str(), out.net_profit,
                out.trades.size());
    for (std::size_t idx = 0; idx < out.trades.size(); ++idx) {
        const Trade& got = out.trades[idx];
        std::printf("    [%zu] entry=%s@bar%d:%.10g exit=%s@bar%d:%.10g qty=%g bracket=%d\n",
                    idx, got.entry_id.c_str(), got.entry_bar_index, got.entry_price,
                    got.exit_id.c_str(), got.exit_bar_index, got.exit_price, got.qty,
                    got.exit_from_bracket ? 1 : 0);
    }
}

int report(const char* tag, const char* name, int status) {
    std::printf("%s %s %s\n", status == 0 ? "PASS" : (status == 2 ? "NOT COMPARED" : "FAIL"),
                tag, name);
    return status;
}

// Run the same chart without a table at each band tick and the declared tick.
struct Twins {
    Outcome by_tick[3];
    Outcome declared;
};

Twins run_twins(Kind kind, int first = 0) {
    Twins twins;
    for (int t = 0; t < 3; ++t) {
        Setup setup{kind, false, kTicks[t]};
        setup.first = first;
        twins.by_tick[t] = run_setup(setup);
    }
    Setup reference{kind, false, kOrderTick};
    reference.first = first;
    twins.declared = run_setup(reference);
    return twins;
}

int compare_with_twins(const char* tag, const Outcome& banded, const Twins& twins) {
    if (!clean(twins.declared)) {
        std::printf("NOT COMPARED %s: expected %d trades at tick %g, got %zu, status %d/0\n",
                    tag, kSides, kOrderTick, twins.declared.trades.size(), twins.declared.status);
        print_trades("declared", twins.declared);
        return 2;
    }
    for (int t = 0; t < 3; ++t) {
        if (!clean(twins.by_tick[t])) {
            std::printf("NOT COMPARED %s: the constant-tick run at tick %g is not clean "
                        "(ran=%d status=%d trades=%zu, expected %d trades)\n",
                        tag, kTicks[t], twins.by_tick[t].ran ? 1 : 0, twins.by_tick[t].status,
                        twins.by_tick[t].trades.size(), kSides);
            print_trades("constant", twins.by_tick[t]);
            return 2;
        }
    }
    for (int side = 0; side < kSides; ++side) {
        const auto index = static_cast<std::size_t>(side);
        const double a = twins.by_tick[0].trades[index].exit_price;
        const double b = twins.by_tick[1].trades[index].exit_price;
        const double c = twins.by_tick[2].trades[index].exit_price;
        if (near(a, b) || near(b, c) || near(a, c)) {
            std::printf("NOT COMPARED %s: side %d exits do not differ by tick "
                        "(tick 0.5: %.10g, tick 1: %.10g, tick 5: %.10g)\n", tag, side, a, b, c);
            return 2;
        }
    }
    if (!clean(banded)) {
        std::printf("NOT COMPARED %s: expected %d trades with a table, got %zu, status %d/0\n",
                    tag, kSides, banded.trades.size(), banded.status);
        return 2;
    }
    int status = 0;
    for (int side = 0; side < kSides; ++side) {
        const auto index = static_cast<std::size_t>(side);
        const Trade& want = twins.declared.trades[index];
        const Trade& got = banded.trades[index];
        if (!same_trade(got, want)) {
            std::printf("FAIL %s: side %d (tick %g) entry %.10g exit %.10g, the constant-tick "
                        "run has entry %.10g exit %.10g\n", tag, side, kOrderTick,
                        got.entry_price, got.exit_price, want.entry_price, want.exit_price);
            status = 1;
        }
    }
    return status;
}

// The lookup still describes the table. Order prices use the declared cent.
int row_kernel_rounding_with_table() {
    Host host(Setup{Kind::Idle, true, kOrderTick});
    struct TickAt { double price; double tick; };
    const TickAt ticks[] = {
        {1.0, 0.5}, {499.99, 0.5}, {500.0, 1.0}, {999.5, 1.0}, {1000.0, 5.0}, {2500.0, 5.0},
    };
    // expectation corrected: band prices -> cent prices, because each
    // input already lies on a cent. The grid helper spells it as a decimal.
    struct Rounded { double price; double ticks; };
    const Rounded rounded[] = {
        {499.7, 49970}, {499.8, 49980}, {500.4, 50040}, {750.4, 75040}, {750.6, 75060},
        {999.6, 99960}, {1202.0, 120200}, {1203.0, 120300},
    };
    int status = 0;
    for (const auto& want : ticks) {
        const double got = host.price_tick_table().tick_at(want.price);
        if (got != want.tick) {
            std::printf("FAIL k1: tick at %.10g is %.10g, expected %.10g\n", want.price, got,
                        want.tick);
            status = 1;
        }
    }
    for (const auto& want : rounded) {
        const double got = host.kernel_round(want.price);
        const double grid = host.kernel_grid(want.price);
        if (got != want.ticks * kOrderTick || grid != want.price) {
            std::printf("FAIL k1: %.10g rounds to %.10g (grid %.10g), expected %.10g\n",
                        want.price, got, grid, want.ticks * kOrderTick);
            status = 1;
        }
    }
    if (!std::isnan(host.kernel_round(kNaN))) {
        std::printf("FAIL k1: a NaN price did not stay NaN\n");
        status = 1;
    }
    return report("k1", "kernel-rounds-with-the-declared-tick", status);
}

// k2: no table, one tick at every price; a removed table reads the same.
int row_kernel_single_tick_without_table() {
    Host host(Setup{Kind::Idle, false, 0.25});
    const double prices[] = {1.0, 499.99, 500.0, 999.5, 1000.0, 2500.0};
    int status = 0;
    for (int pass = 0; pass < 2; ++pass) {
        if (!host.price_tick_table().empty()) {
            std::printf("FAIL k2: pass %d expected an empty table, got %zu ticks\n",
                        pass, host.price_tick_table().ticks.size());
            status = 1;
        }
        for (const double price : prices) {
            const double got = host.kernel_round(price);
            const double want = std::round(price / host.setup_.tick) * host.setup_.tick;
            if (got != want) {
                std::printf("FAIL k2: pass %d %.10g rounds to %.10g, expected %.10g\n", pass,
                            price, got, want);
                status = 1;
            }
        }
        const double rounded = host.kernel_round(1203.1);
        if (rounded != 1203.0) {
            std::printf("FAIL k2: pass %d 1203.1 rounds to %.10g, expected 1203\n", pass,
                        rounded);
            status = 1;
        }
        if (pass == 0) {
            // expectation corrected: 1205 -> 1203, because the quarter tick stays.
            if (!host.install(kThresholds, kTicks, kThresholdCount)
                || host.kernel_round(1203.1) != 1203.0 || !host.install(nullptr, nullptr, 0)) {
                std::printf("NOT COMPARED k2: the table could not be installed and removed "
                            "(refusal '%s', 1203.1 rounds to %.10g)\n", host.refusal.c_str(),
                            host.kernel_round(1203.1));
                return report("k2", "kernel-reads-one-tick-without-a-table", 2);
            }
        }
    }
    return report("k2", "kernel-reads-one-tick-without-a-table", status);
}

// k3: the kernel's intake refusals.
int row_kernel_refuses_unreadable_tables() {
    Host host(Setup{Kind::Idle, true, 0.01});
    struct Bad {
        const char* name;
        std::vector<double> thresholds;
        std::vector<double> ticks;
        int count;
        bool null_thresholds;
        bool null_ticks;
    };
    const Bad bad[] = {
        {"negative-count", {500.0}, {0.5, 1.0}, -1, false, false},
        {"null-thresholds", {500.0}, {0.5, 1.0}, 1, true, false},
        {"null-ticks", {500.0}, {0.5, 1.0}, 1, false, true},
        {"descending-thresholds", {1000.0, 500.0}, {0.5, 1.0, 5.0}, 2, false, false},
        {"equal-thresholds", {500.0, 500.0}, {0.5, 1.0, 5.0}, 2, false, false},
        {"zero-threshold", {0.0, 500.0}, {0.5, 1.0, 5.0}, 2, false, false},
        {"infinite-threshold", {500.0, kInf}, {0.5, 1.0, 5.0}, 2, false, false},
        {"nan-threshold", {kNaN, 500.0}, {0.5, 1.0, 5.0}, 2, false, false},
        {"zero-tick", {500.0, 1000.0}, {0.5, 0.0, 5.0}, 2, false, false},
        {"negative-tick", {500.0, 1000.0}, {0.5, 1.0, -5.0}, 2, false, false},
        {"nan-tick", {500.0, 1000.0}, {kNaN, 1.0, 5.0}, 2, false, false},
        {"infinite-tick", {500.0, 1000.0}, {0.5, kInf, 5.0}, 2, false, false},
    };
    int status = 0;
    for (const auto& row : bad) {
        const bool installed = host.install(row.null_thresholds ? nullptr : row.thresholds.data(),
                                            row.null_ticks ? nullptr : row.ticks.data(),
                                            row.count);
        const bool named = host.refusal.find("price tick table") != std::string::npos;
        // The table the host already holds must still answer.
        const auto& table = host.price_tick_table();
        const bool kept = table.tick_at(1200.0) == 5.0 && table.tick_at(100.0) == 0.5;
        if (installed || !named || !kept) {
            std::printf("FAIL k3: %s: installed=%d refusal='%s' kept=%d\n", row.name,
                        installed ? 1 : 0, host.refusal.c_str(), kept ? 1 : 0);
            status = 1;
        }
    }
    return report("k3", "kernel-refuses-an-unreadable-table", status);
}

// expectation corrected: 0.5, 1 or 5 -> 0.01, because a band never sets the script tick.
// Derived from the recorded rule (one declared tick per run), not measured.
int check_script_ticks(const char* tag, const Outcome& out, double declared) {
    if (!out.ran || out.status != 0 || !out.error.empty()
        || out.seen_ticks.size() != static_cast<std::size_t>(kBarCount)) {
        std::printf("NOT COMPARED %s: expected ran=1 status=0 error='' bars=%d, "
                    "got ran=%d status=%d error='%s' bars=%zu\n", tag, kBarCount,
                    out.ran ? 1 : 0, out.status, out.error.c_str(), out.seen_ticks.size());
        return 2;
    }
    int status = 0;
    for (int i = 0; i < kBarCount; ++i) {
        const auto [bar, got] = out.seen_ticks[static_cast<std::size_t>(i)];
        if (bar != i) {
            std::printf("NOT COMPARED %s: expected bar %d, got %d\n", tag, i, bar);
            return 2;
        }
        if (got != declared) {
            std::printf("FAIL %s: bar %d reads mintick %.10g, expected %.10g\n",
                        tag, i, got, declared);
            status = 1;
        }
    }
    return status;
}

int row_mintick_reads_the_declared_tick() {
    int status = 0;
    for (const Setup& setup : {Setup{Kind::Idle, true, kOrderTick}, Setup{Kind::Idle, false, 0.25}}) {
        const int result = check_script_ticks("a1", run_setup(setup), setup.tick);
        if (result > status) status = result;
    }
    return report("a1", "mintick-keeps-the-declared-tick", status);
}

// o1 / o2: a stop and a limit given in ticks, placed after the entry filled.
// b1 / b2: the same two placed in the same call as their stop entry, so the
// adapter hands the kernel the distance as a tick count for the entry's fill.
// The entry fills at the same open on the same bar in both forms.
int row_tick_offset(Kind kind, const char* tag, const char* name, double signed_ticks) {
    const Outcome banded = run_setup(Setup{kind, true, kOrderTick});
    const Twins twins = run_twins(kind);
    int status = compare_with_twins(tag, banded, twins);
    if (status == 0) {
        for (int side = 0; side < kSides; ++side) {
            const Trade& got = banded.trades[static_cast<std::size_t>(side)];
            const double want_entry = kBases[side] + 5.0;
            // expectation corrected: 3, 6 or 30 -> 0.06, because six ticks are six cents.
            const double want_exit = want_entry + signed_ticks * kOrderTick;
            const int at = side * kBarsPerSide;
            // expectation corrected: bar 2 -> 1 for a bracket sent with the
            // entry, because the first bar already crosses its six-cent level.
            const int exit_bar = at + (kind == Kind::BracketStop || kind == Kind::BracketLimit ? 1 : 2);
            if (got.entry_id != "e" + std::to_string(side)
                || got.exit_id != "x" + std::to_string(side) || !got.is_long
                || !near(got.qty, kQty) || got.entry_bar_index != at + 1
                || got.exit_bar_index != exit_bar || !near(got.entry_price, want_entry)
                || !near(got.exit_price, want_exit) || !got.exit_from_bracket
                || got.open_at_end) {
                std::printf("FAIL %s: side %d (tick %g) expected entry %.10g and exit %.10g\n",
                            tag, side, kOrderTick, want_entry, want_exit);
                status = 1;
            }
        }
    }
    if (status != 0) {
        print_trades("banded", banded);
        for (int t = 0; t < 3; ++t) print_trades("constant", twins.by_tick[t]);
    }
    return report(tag, name, status);
}

// Both charts now reach the stop first on the entry bar: both extremes
// are two points away from the open, so the low comes first.
int row_anchored_bracket_uses_the_declared_tick() {
    constexpr int kFirst = 2; // 1200, tick 5
    const char* name = "anchored-bracket-uses-the-declared-tick";
    const double tick = kSideTicks[kFirst];
    if (!(tick > kTicks[0])) {
        std::printf("NOT COMPARED b3: band tick %g must exceed finest tick %g\n",
                    tick, kTicks[0]);
        return report("b3", name, 2);
    }
    const double want_entry = kBases[kFirst] + 5.0;
    const double entry_ticks = std::round(want_entry / kOrderTick);
    // These prices follow from the declared tick and the low-first path.
    // They are derived, not measured.
    // expectation corrected: 1175 or 1235 on bar 2 -> 1204.94 on bar 1,
    // because the six-cent stop is inside the first downward move.
    const double want_stop = (entry_ticks - kLossTicks) * kOrderTick;
    const double want_limit = (entry_ticks + kProfitTicks) * kOrderTick;
    int status = 0;
    for (const auto kind : {Kind::BracketStop, Kind::BracketLimit}) {
        const bool profit = kind == Kind::BracketLimit;
        const char* leg = profit ? "profit" : "loss";
        Setup setup{kind, true, kOrderTick};
        setup.first = kFirst;
        setup.two_sided_bracket = true;
        const Outcome out = run_setup(setup, 1);
        if (!out.ran || out.status != 0 || !out.error.empty() || out.trades.size() != 1
            || out.fills.size() != 2) {
            std::printf("NOT COMPARED b3: %s tape expected ran=1 status=0 error='' trades=1 "
                        "fills=2, got %zu fills\n", leg, out.fills.size());
            print_trades(leg, out);
            return report("b3", name, 2);
        }
        const auto& entry = out.fills.front();
        const auto& exit = out.fills.back();
        if (entry.pending != 2 || entry.orders.size() != 2) {
            std::printf("NOT COMPARED b3: %s tape expected two working prices at entry, "
                        "got %d orders and read %zu\n", leg, entry.pending, entry.orders.size());
            return report("b3", name, 2);
        }
        const Trade& got = out.trades.front();
        if (got.entry_id != "e0" || got.exit_id != "x0" || !got.is_long || got.qty != kQty
            || got.entry_bar_index != 1 || got.exit_bar_index != 1
            || got.entry_price != want_entry || got.exit_price != want_stop
            || !got.exit_from_bracket || got.open_at_end) {
            std::printf("FAIL b3: %s tape expected entry %.10g at bar 1 and exit %.10g at bar 1\n",
                        leg, want_entry, want_stop);
            print_trades(leg, out);
            status = 1;
        }
        // Both legs must work before either fills, in either book order.
        bool stop = false, limit = false;
        for (const auto& order : entry.orders) {
            if (order.id != got.exit_id || order.from_entry != got.entry_id
                || order.is_long || order.qty != kQty) continue;
            if (order.stop_price == want_stop && std::isnan(order.limit_price)) stop = true;
            if (order.limit_price == want_limit && std::isnan(order.stop_price)) limit = true;
        }
        if (!stop || !limit) {
            std::printf("FAIL b3: %s tape expected x0 sells for e0, qty %g, stop %.17g "
                        "and limit %.17g\n", leg, kQty, want_stop, want_limit);
            for (const auto& order : entry.orders)
                std::printf("  %s for %s buy=%d qty=%g stop=%.17g limit=%.17g\n",
                            order.id, order.from_entry, order.is_long, order.qty,
                            order.stop_price, order.limit_price);
            status = 1;
        }
        if (entry.id != got.entry_id || entry.bar != got.entry_bar_index
            || entry.price != got.entry_price || entry.opened != kQty || entry.closed != 0
            || exit.id != got.exit_id || exit.bar != got.exit_bar_index
            || exit.price != got.exit_price || exit.closed != kQty || exit.opened != 0
            || exit.pending != 0 || out.position != 0 || out.pending != 0) {
            std::printf("FAIL b3: %s tape expected the two trade fills, then flat with no "
                        "orders; final position=%g pending=%d\n", leg, out.position, out.pending);
            for (const auto& fill : out.fills)
                std::printf("  %s@bar%d:%.17g opened=%g closed=%g pending=%d\n", fill.id.c_str(),
                            fill.bar, fill.price, fill.opened, fill.closed, fill.pending);
            print_trades(leg, out);
            status = 1;
        }
    }
    return report("b3", name, status);
}

// o3: a trail given in ticks.
int row_trail_follows_the_declared_tick() {
    const Outcome banded = run_setup(Setup{Kind::Trail, true, kOrderTick});
    const Twins twins = run_twins(Kind::Trail);
    const int status = compare_with_twins("o3", banded, twins);
    if (status != 0) {
        print_trades("banded", banded);
        for (int t = 0; t < 3; ++t) print_trades("constant", twins.by_tick[t]);
    }
    return report("o3", "trail-in-ticks-follows-the-declared-tick", status);
}

// The opening band sets neither the script tick nor the order tick.
int row_series_beginning_on_a_coarser_band() {
    constexpr int kFirst = 2; // the sides in turn: 1200, 800, 440, 400, 700
    const char* name = "series-beginning-on-a-coarser-band-keeps-the-declared-grid";
    if (kSideTicks[side_at(kFirst, 0)] == kTicks[0]) {
        std::printf("NOT COMPARED s1: the series begins on the finest band (side tick %g, "
                    "finest tick %g)\n", kSideTicks[side_at(kFirst, 0)], kTicks[0]);
        return report("s1", name, 2);
    }
    Setup setup{Kind::Trail, true, kOrderTick};
    setup.first = kFirst;
    const Outcome banded = run_setup(setup);
    const Twins twins = run_twins(Kind::Trail, kFirst);
    int status = compare_with_twins("s1", banded, twins);
    if (status == 0) status = check_script_ticks("s1", banded, setup.tick);
    if (status != 0) {
        print_trades("banded", banded);
        for (int t = 0; t < 3; ++t) print_trades("constant", twins.by_tick[t]);
    }
    return report("s1", name, status);
}

// o4: the same trail issued a second time while it rides. The adapter reads
// the tick count of the second request back as a price distance to tell that
// it is the order already working. Told apart, the order would be placed anew
// and begin its ride again at the next open, one point under the high.
int row_trail_issued_again_keeps_its_ride() {
    const char* name = "trail-issued-again-keeps-its-ride";
    const Outcome banded = run_setup(Setup{Kind::TrailAgain, true, kOrderTick});
    const Twins twins = run_twins(Kind::TrailAgain);
    int status = compare_with_twins("o4", banded, twins);
    // The bars tell a kept ride from a new one only while the constant-tick
    // runs keep theirs. A run that leaves the trail's ticks under the open of
    // base + 44 began its ride again, and then the comparison proves nothing.
    for (int t = 0; t < 3 && status == 0; ++t) {
        for (int side = 0; side < kSides; ++side) {
            const Trade& twin = twins.by_tick[t].trades[static_cast<std::size_t>(side)];
            const double anew = kBases[side] + 44.0 - kTrailTicks * kTicks[t];
            if (near(twin.exit_price, anew)) {
                std::printf("NOT COMPARED o4: the constant-tick run at tick %g leaves side %d "
                            "at %.10g, the level of a ride begun again (a kept ride leaves at "
                            "%.10g)\n", kTicks[t], side, twin.exit_price, anew + 1.0);
                status = 2;
                break;
            }
        }
    }
    if (status != 0) {
        print_trades("banded", banded);
        for (int t = 0; t < 3; ++t) print_trades("constant", twins.by_tick[t]);
    }
    return report("o4", name, status);
}

// p1: fills at off-grid opens and the money they make.
int row_fills_and_net_profit_follow_the_declared_tick() {
    const Outcome banded = run_setup(Setup{Kind::Market, true, kOrderTick});
    const Twins twins = run_twins(Kind::Market);
    int status = compare_with_twins("p1", banded, twins);
    if (status == 0) {
        // expectation corrected: band offsets -> 1.3 and 7.6, because
        // the two opens already lie on the declared cent.
        constexpr double entry_offset = 1.3, exit_offset = 7.6;
        double money = 0.0;
        for (int side = 0; side < kSides; ++side) {
            const Trade& got = banded.trades[static_cast<std::size_t>(side)];
            const int at = side * kBarsPerSide;
            if (got.entry_bar_index != at + 1 || got.exit_bar_index != at + 3
                || !near(got.entry_price, kBases[side] + entry_offset)
                || !near(got.exit_price, kBases[side] + exit_offset)
                || got.exit_from_bracket || got.open_at_end) {
                std::printf("FAIL p1: side %d (tick %g) expected entry %.10g and exit %.10g\n",
                            side, kOrderTick, kBases[side] + entry_offset,
                            kBases[side] + exit_offset);
                status = 1;
            }
            money += trade_money(got);
        }
        // expectation corrected: 72 -> 63, because five trades make 6.3 each at point value 2.
        if (!near(banded.net_profit, 63.0) || !near(money, 63.0)) {
            std::printf("FAIL p1: net profit %.10g and trade money %.10g, expected 63\n",
                        banded.net_profit, money);
            status = 1;
        }
        // A constant tick makes 60, 70 or 100 on the same bars.
        for (int t = 0; t < 3; ++t) {
            if (near(twins.by_tick[t].net_profit, banded.net_profit)) {
                std::printf("NOT COMPARED p1: the constant-tick run at tick %g makes the same "
                            "net profit %.10g\n", kTicks[t], twins.by_tick[t].net_profit);
                if (status == 0) status = 2;
            }
        }
    }
    if (status != 0) {
        print_trades("banded", banded);
        for (int t = 0; t < 3; ++t) print_trades("constant", twins.by_tick[t]);
    }
    return report("p1", "fills-and-net-profit-follow-the-declared-tick", status);
}

// h1: the runs declare the same tick, 0.5; only the table differs.
int row_state_hash_folds_the_table() {
    std::vector<Bar> bars;
    for (int i = 0; i < 8; ++i) bars.push_back(mk(i, 300.0, 302.0, 298.0, 300.0));
    const double thresholds_a[] = {500.0};
    const double thresholds_b[] = {600.0};
    const double two_ticks[] = {0.5, 1.0};
    const auto hash_of = [&](bool banded, const double* thresholds, bool* ok) {
        Setup setup{Kind::Idle, banded, 0.5};
        setup.thresholds = thresholds;
        setup.ticks = two_ticks;
        setup.threshold_count = 1;
        Host host(setup);
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
        *ok = host.last_run_status() == 0 && host.last_error().empty();
        return host.hash_now();
    };
    bool ok_a = false, ok_a2 = false, ok_b = false, ok_none = false;
    const std::uint64_t a = hash_of(true, thresholds_a, &ok_a);
    const std::uint64_t a2 = hash_of(true, thresholds_a, &ok_a2);
    const std::uint64_t b = hash_of(true, thresholds_b, &ok_b);
    const std::uint64_t none = hash_of(false, thresholds_a, &ok_none);
    if (!ok_a || !ok_a2 || !ok_b || !ok_none || a != a2) {
        std::printf("NOT COMPARED h1: a run failed or one table hashed two ways "
                    "(ok %d %d %d %d, %016llx against %016llx)\n", ok_a ? 1 : 0, ok_a2 ? 1 : 0,
                    ok_b ? 1 : 0, ok_none ? 1 : 0, static_cast<unsigned long long>(a),
                    static_cast<unsigned long long>(a2));
        return report("h1", "state-hash-folds-the-table", 2);
    }
    int status = 0;
    if (a == b || a == none) {
        std::printf("FAIL h1: table 500 hashes %016llx, table 600 %016llx, no table %016llx\n",
                    static_cast<unsigned long long>(a), static_cast<unsigned long long>(b),
                    static_cast<unsigned long long>(none));
        status = 1;
    }
    return report("h1", "state-hash-folds-the-table", status);
}

// expectation corrected: refusal -> success, because no order uses the table's grid.
int row_host_accepts_a_table_off_its_finest_grid() {
    const double thresholds[] = {10.0};
    const double ticks[] = {0.02, 0.05};
    Setup setup{Kind::Idle, true, kOrderTick};
    setup.thresholds = thresholds;
    setup.ticks = ticks;
    setup.threshold_count = 1;
    const Outcome out = run_setup(setup);
    const bool accepted = out.ran && out.status == 0 && out.error.empty();
    if (!accepted) {
        std::printf("FAIL r1: ran=%d status=%d error='%s'\n", out.ran ? 1 : 0, out.status,
                    out.error.c_str());
    }
    return report("r1", "pine-host-accepts-a-table-off-its-finest-grid", accepted ? 0 : 1);
}

// l1: pin the stream engine layout across the header, runtime export and measured table.
// expectation corrected: 14u -> 15u, because BacktestEngine gains the virtual
// set_aux_security_finer_feed (#1339), and independently because NativeCoordinate
// gains distribution_point (#1262).
// expectation corrected: 15u -> 16u, because the merge carries both 15u raises.
// expectation corrected: 16u -> 17u, because ta::ExtremeRing keeps the first bar
// of the current run of calls (#1329).
// expectation corrected: 17u -> 18u, because native_calendar::SessionDay keeps the nominal
// date of a masked session (#1391).
// expectation corrected: 18u -> 19u, because PyramidEntry and Trade keep the sampled run-up
// and drawdown (#900).
// expectation corrected: 19u -> 20u, because native_calendar::FixedGridLeads keeps the stamp
// lead the declared day roll removed (#1530).
// expectation corrected: 20u -> 21u, because T1 changes the stream engine layout.
// expectation corrected: 21u -> 22u, because the header and measured table now use 22u.
// expectation corrected: 22u -> 23u, because the engine no longer stores a second tick.
// Stamp 24 adds the close count at entry, cumulative profit and the trade totals file descriptor.
int row_layout_stamp_matches_pinned_table() {
    // Derived from the header's layout stamp (include/pineforge/pineforge.h); not a TradingView value
    constexpr std::uint32_t kExpectedStamp = 24u;
    const std::uint32_t header_stamp = PF_STREAM_ENGINE_LAYOUT_VERSION;
    const std::uint32_t runtime_stamp = strategy_stream_engine_layout_version();
    std::uint32_t pin_stamp = 0u;
    int pin_stamp_rows = 0;
#define PF_STREAM_LAYOUT_STAMP(value) \
    do { pin_stamp = static_cast<std::uint32_t>(value); ++pin_stamp_rows; } while (0);
#define PF_STREAM_LAYOUT_SIZE(type, bytes)
#define PF_STREAM_LAYOUT_MEMBER(type, member, offset, bytes)
#include "stream_engine_layout_pins.inc"
#undef PF_STREAM_LAYOUT_MEMBER
#undef PF_STREAM_LAYOUT_SIZE
#undef PF_STREAM_LAYOUT_STAMP
    int status = 0;
    if (header_stamp != kExpectedStamp || runtime_stamp != kExpectedStamp
        || pin_stamp_rows != 1 || pin_stamp != kExpectedStamp) {
        std::printf("FAIL l1: header stamp %u, runtime stamp %u, pinned table "
                    "stamp %u (%d row(s)), expected %u\n",
                    static_cast<unsigned>(header_stamp),
                    static_cast<unsigned>(runtime_stamp),
                    static_cast<unsigned>(pin_stamp), pin_stamp_rows,
                    static_cast<unsigned>(kExpectedStamp));
        status = 1;
    }
    return report("l1", "stream-engine-layout-stamp-is-pinned", status);
}
} // namespace

int main() {
    int status = 0;
    const auto take = [&](int rc) { if (rc > status) status = rc; };
    take(row_kernel_rounding_with_table());
    take(row_kernel_single_tick_without_table());
    take(row_kernel_refuses_unreadable_tables());
    take(row_mintick_reads_the_declared_tick());
    take(row_tick_offset(Kind::Stop, "o1", "stop-in-ticks-follows-the-declared-tick", -kLossTicks));
    take(row_tick_offset(Kind::Limit, "o2", "limit-in-ticks-follows-the-declared-tick",
                         kProfitTicks));
    take(row_trail_follows_the_declared_tick());
    take(row_fills_and_net_profit_follow_the_declared_tick());
    take(row_state_hash_folds_the_table());
    take(row_host_accepts_a_table_off_its_finest_grid());
    take(row_tick_offset(Kind::BracketStop, "b1",
                         "stop-bracket-placed-with-its-entry-follows-the-declared-tick",
                         -kLossTicks));
    take(row_tick_offset(Kind::BracketLimit, "b2",
                         "limit-bracket-placed-with-its-entry-follows-the-declared-tick",
                         kProfitTicks));
    take(row_anchored_bracket_uses_the_declared_tick());
    take(row_series_beginning_on_a_coarser_band());
    take(row_trail_issued_again_keeps_its_ride());
    take(row_layout_stamp_matches_pinned_table());
    return status;
}
