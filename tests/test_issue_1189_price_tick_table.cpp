// Issue #1189: an optional price-banded tick table (ascending thresholds, the
// tick below each, the tick at and above the last) beside the run's one tick.
//
// The synthetic table is 0.5 below 500, 1 below 1000 and 5 from 1000 up. The
// synthetic series visits five sides in turn -- 400, 700, 1200, 800, 440 -- so
// it crosses both thresholds upward and then downward. On every side the same
// script opens one long lot and leaves it through one order type.
//
// What each row holds:
//   k1  the kernel rounds a price with the tick of the band that holds it;
//   k2  with no table the kernel reads its one tick at every price;
//   k3  the kernel refuses a table it cannot read, and keeps the one it has;
//   a1  syminfo.mintick is the tick of the band of the reference price, the
//       chart bar's open (a bridge bar opens on one side and closes on the
//       next, so it tells the open from the close);
//   o1  a stop given in ticks (loss) lies that side's ticks from the entry;
//   o2  a limit given in ticks (profit) lies that side's ticks from the entry;
//   o3  a trail given in ticks (trail_points, trail_offset) follows that
//       side's tick;
//   p1  market fills at off-grid opens book on that side's grid, and the
//       run's net profit is the money those fills make;
//   h1  the adapter's state hash folds the table;
//   r1  the Pine host refuses a table whose ticks do not share its finest
//       grid;
//   b1  a stop bracket in ticks, placed in the same call as its stop entry,
//       lies that side's ticks from the entry's fill (the adapter hands the
//       kernel a tick count for a fill it has no price for yet);
//   b2  the same for a limit bracket;
//   b3  both legs of a bracket placed beside its entry are adopted on a
//       coarser band and book that band's tick distances;
//   s1  a series that begins on the coarsest band still runs on the table's
//       finest grid, and its first bar reads the band it opens on;
//   o4  the same trail issued again while it rides keeps its ride;
//   l1  the stream engine layout stamp is pinned across the header,
//       runtime export and measured pin table.
//
// expectation corrected: b1, b2 -> b1, b2, b3, because fills alone can hide
// an incorrect anchor when the adapter submits a fresh exit at the fill.
//
// Rows o1, o2, o3 and p1 compare each side of the banded run with the same
// side of a run that has no table and that side's tick as its one tick: the
// trade must be the same trade. They first check that the three constant-tick
// runs disagree on that side; when they agree, the row prints NOT COMPARED.
// TradingView was not read for this file: the reference price is the choice
// of this change, held by row a1 until a recorded crossing confirms or
// changes it.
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
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kCapital = 1000000.0;
constexpr double kPointValue = 2.0;
constexpr double kQty = 1.0;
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

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Setup& setup)
        : setup_(setup), seen_ticks(static_cast<std::size_t>(kBarCount), kNaN) {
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
        if (i >= 0 && i < kBarCount) seen_ticks[static_cast<std::size_t>(i)] = syminfo_.mintick;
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

    // The kernel's own rounding and band reads, on this host.
    double kernel_round(double price) const { return round_to_mintick(price); }
    double kernel_grid(double price) const { return tick_grid_price(price); }
    double kernel_tick_at(double price) const { return price_tick_at(price); }
    std::uint64_t hash_now() { return static_cast<std::uint64_t>(broker_state_hash()); }
    double profit_now() const { return net_profit(); }
    std::uint64_t adopted_anchors() const { return adapter_.anchored_relative_stats().adopted; }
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
    std::vector<double> seen_ticks;
    std::string refusal;
};

struct Outcome {
    bool ran = false;
    int status = -1;
    std::string error;
    std::vector<Trade> trades;
    double net_profit = kNaN;
    std::vector<double> seen_ticks;
    std::uint64_t adopted_anchors = 0;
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
        out.seen_ticks = host.seen_ticks;
        out.adopted_anchors = host.adopted_anchors();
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

// The three constant-tick runs of a scenario, by the table's ticks.
struct Twins {
    Outcome by_tick[3];
};

Twins run_twins(Kind kind, int first = 0) {
    Twins twins;
    for (int t = 0; t < 3; ++t) {
        Setup setup{kind, false, kTicks[t]};
        setup.first = first;
        twins.by_tick[t] = run_setup(setup);
    }
    return twins;
}

int tick_slot(double tick) {
    for (int t = 0; t < 3; ++t) {
        if (kTicks[t] == tick) return t;
    }
    return -1;
}

// 0 when every side of the banded run is that side of the constant-tick run
// of the side's own tick; 2 when the twins cannot tell the ticks apart.
// `first` is the side the series begins on.
int compare_with_twins(const char* tag, const Outcome& banded, const Twins& twins,
                       int first = 0) {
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
        std::printf("FAIL %s: the banded run is not clean\n", tag);
        return 1;
    }
    int status = 0;
    for (int side = 0; side < kSides; ++side) {
        const auto index = static_cast<std::size_t>(side);
        const double side_tick = kSideTicks[side_at(first, side)];
        const int slot = tick_slot(side_tick);
        const Trade& want = twins.by_tick[slot].trades[index];
        const Trade& got = banded.trades[index];
        if (!same_trade(got, want)) {
            std::printf("FAIL %s: side %d (tick %g) entry %.10g exit %.10g, the constant-tick "
                        "run has entry %.10g exit %.10g\n", tag, side, side_tick,
                        got.entry_price, got.exit_price, want.entry_price, want.exit_price);
            status = 1;
        }
    }
    return status;
}

// k1: the band lookup for rounding.
int row_kernel_rounding_by_band() {
    Host host(Setup{Kind::Idle, true, 0.01});
    struct TickAt { double price; double tick; };
    const TickAt ticks[] = {
        {1.0, 0.5}, {499.99, 0.5}, {500.0, 1.0}, {999.5, 1.0}, {1000.0, 5.0}, {2500.0, 5.0},
    };
    struct Rounded { double price; double rounded; };
    const Rounded rounded[] = {
        {499.7, 499.5}, {499.8, 500.0}, {500.4, 500.0}, {750.4, 750.0}, {750.6, 751.0},
        {999.6, 1000.0}, {1202.0, 1200.0}, {1203.0, 1205.0},
    };
    int status = 0;
    for (const auto& want : ticks) {
        const double got = host.kernel_tick_at(want.price);
        if (got != want.tick) {
            std::printf("FAIL k1: tick at %.10g is %.10g, expected %.10g\n", want.price, got,
                        want.tick);
            status = 1;
        }
    }
    for (const auto& want : rounded) {
        const double got = host.kernel_round(want.price);
        const double grid = host.kernel_grid(want.price);
        if (got != want.rounded || grid != want.rounded) {
            std::printf("FAIL k1: %.10g rounds to %.10g (grid %.10g), expected %.10g\n",
                        want.price, got, grid, want.rounded);
            status = 1;
        }
    }
    if (!std::isnan(host.kernel_round(kNaN))) {
        std::printf("FAIL k1: a NaN price did not stay NaN\n");
        status = 1;
    }
    return report("k1", "kernel-rounds-with-the-band-of-the-price", status);
}

// k2: no table, one tick at every price; a removed table reads the same.
int row_kernel_single_tick_without_table() {
    Host host(Setup{Kind::Idle, false, 0.25});
    const double prices[] = {1.0, 499.99, 500.0, 999.5, 1000.0, 2500.0};
    int status = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (const double price : prices) {
            const double got = host.kernel_tick_at(price);
            if (got != 0.25) {
                std::printf("FAIL k2: pass %d tick at %.10g is %.10g, expected 0.25\n", pass,
                            price, got);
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
            // Install the table, see it act, then remove it again.
            if (!host.install(kThresholds, kTicks, kThresholdCount)
                || host.kernel_round(1203.1) != 1205.0 || !host.install(nullptr, nullptr, 0)) {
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
        const bool kept = host.kernel_tick_at(1200.0) == 5.0 && host.kernel_tick_at(100.0) == 0.5;
        if (installed || !named || !kept) {
            std::printf("FAIL k3: %s: installed=%d refusal='%s' kept=%d\n", row.name,
                        installed ? 1 : 0, host.refusal.c_str(), kept ? 1 : 0);
            status = 1;
        }
    }
    return report("k3", "kernel-refuses-an-unreadable-table", status);
}

// a1: the reference price of syminfo.mintick.
int row_mintick_reads_the_reference_band() {
    const Outcome banded = run_setup(Setup{Kind::Idle, true, 0.01});
    if (!banded.ran || banded.status != 0 || !banded.error.empty()
        || banded.seen_ticks.size() != static_cast<std::size_t>(kBarCount)) {
        std::printf("FAIL a1: the banded run is not clean (ran=%d status=%d error='%s')\n",
                    banded.ran ? 1 : 0, banded.status, banded.error.c_str());
        return report("a1", "mintick-reads-the-band-of-the-bar-open", 1);
    }
    int status = 0;
    for (int i = 0; i < kBarCount; ++i) {
        // Every bar opens on its own side, the bridge bar included: its close
        // is the next side's base.
        const double want = kSideTicks[i / kBarsPerSide];
        const double got = banded.seen_ticks[static_cast<std::size_t>(i)];
        if (got != want) {
            std::printf("FAIL a1: bar %d (step %d) reads mintick %.10g, expected %.10g\n", i,
                        i % kBarsPerSide, got, want);
            status = 1;
        }
    }
    // The control: with no table every bar reads the one tick.
    const Outcome constant = run_setup(Setup{Kind::Idle, false, 0.25});
    for (int i = 0; i < kBarCount && constant.ran; ++i) {
        const double got = constant.seen_ticks[static_cast<std::size_t>(i)];
        if (got != 0.25) {
            std::printf("FAIL a1: without a table bar %d reads mintick %.10g, expected 0.25\n",
                        i, got);
            status = 1;
        }
    }
    if (!constant.ran || constant.status != 0) status = 1;
    return report("a1", "mintick-reads-the-band-of-the-bar-open", status);
}

// o1 / o2: a stop and a limit given in ticks, placed after the entry filled.
// b1 / b2: the same two placed in the same call as their stop entry, so the
// adapter hands the kernel the distance as a tick count for the entry's fill.
// The entry fills at the same open on the same bar in both forms.
int row_tick_offset(Kind kind, const char* tag, const char* name, double signed_ticks) {
    const Outcome banded = run_setup(Setup{kind, true, 0.01});
    const Twins twins = run_twins(kind);
    int status = compare_with_twins(tag, banded, twins);
    if (status == 0) {
        for (int side = 0; side < kSides; ++side) {
            const Trade& got = banded.trades[static_cast<std::size_t>(side)];
            const double want_entry = kBases[side] + 5.0;
            const double want_exit = want_entry + signed_ticks * kSideTicks[side];
            const int at = side * kBarsPerSide;
            if (got.entry_id != "e" + std::to_string(side)
                || got.exit_id != "x" + std::to_string(side) || !got.is_long
                || !near(got.qty, kQty) || got.entry_bar_index != at + 1
                || got.exit_bar_index != at + 2 || !near(got.entry_price, want_entry)
                || !near(got.exit_price, want_exit) || !got.exit_from_bracket
                || got.open_at_end) {
                std::printf("FAIL %s: side %d (tick %g) expected entry %.10g and exit %.10g\n",
                            tag, side, kSideTicks[side], want_entry, want_exit);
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

// b3: reuse the stop and limit tapes, each on just the coarsest side. Both
// children must be adopted even though the tape reaches only one of them.
int row_anchored_bracket_uses_the_coarser_band_tick() {
    constexpr int kFirst = 2; // 1200, tick 5
    const char* name = "anchored-bracket-uses-the-coarser-band-tick";
    const double tick = kSideTicks[kFirst];
    if (!(tick > kTicks[0])) {
        std::printf("NOT COMPARED b3: band tick %g must exceed finest tick %g\n",
                    tick, kTicks[0]);
        return report("b3", name, 2);
    }
    const double want_entry = kBases[kFirst] + 5.0;
    int status = 0;
    for (const auto kind : {Kind::BracketStop, Kind::BracketLimit}) {
        const bool profit = kind == Kind::BracketLimit;
        const char* leg = profit ? "profit" : "loss";
        Setup setup{kind, true, 0.01};
        setup.first = kFirst;
        setup.two_sided_bracket = true;
        const Outcome out = run_setup(setup, 1);
        if (!out.ran || out.status != 0 || !out.error.empty() || out.trades.size() != 1) {
            std::printf("NOT COMPARED b3: %s tape expected ran=1 status=0 error='' trades=1\n",
                        leg);
            print_trades(leg, out);
            return report("b3", name, 2);
        }
        const Trade& got = out.trades.front();
        const double want_exit = want_entry + (profit ? kProfitTicks : -kLossTicks) * tick;
        if (got.entry_id != "e0" || got.exit_id != "x0" || !got.is_long || !near(got.qty, kQty)
            || got.entry_bar_index != 1 || got.exit_bar_index != 2
            || !near(got.entry_price, want_entry) || !near(got.exit_price, want_exit)
            || !got.exit_from_bracket || got.open_at_end) {
            std::printf("FAIL b3: %s tape expected entry %.10g at bar 1 and exit %.10g at bar 2\n",
                        leg, want_entry, want_exit);
            print_trades(leg, out);
            status = 1;
        }
        if (out.adopted_anchors != 2) {
            std::printf("FAIL b3: %s tape adopted %llu anchored legs, expected 2\n",
                        leg, static_cast<unsigned long long>(out.adopted_anchors));
            status = 1;
        }
    }
    return report("b3", name, status);
}

// o3: a trail given in ticks.
int row_trail_follows_the_side_tick() {
    const Outcome banded = run_setup(Setup{Kind::Trail, true, 0.01});
    const Twins twins = run_twins(Kind::Trail);
    const int status = compare_with_twins("o3", banded, twins);
    if (status != 0) {
        print_trades("banded", banded);
        for (int t = 0; t < 3; ++t) print_trades("constant", twins.by_tick[t]);
    }
    return report("o3", "trail-in-ticks-follows-the-side-tick", status);
}

// s1: a series that begins on the coarsest band. The run's one kernel grid is
// the table's finest tick whatever band the first bar opens on, so every side
// still trails as its constant-tick run does, and the first bar already reads
// the band it opens on.
int row_series_beginning_on_a_coarser_band() {
    constexpr int kFirst = 2; // the sides in turn: 1200, 800, 440, 400, 700
    const char* name = "series-beginning-on-a-coarser-band-keeps-the-finest-grid";
    if (kSideTicks[side_at(kFirst, 0)] == kTicks[0]) {
        std::printf("NOT COMPARED s1: the series begins on the finest band (side tick %g, "
                    "finest tick %g)\n", kSideTicks[side_at(kFirst, 0)], kTicks[0]);
        return report("s1", name, 2);
    }
    Setup setup{Kind::Trail, true, 0.01};
    setup.first = kFirst;
    const Outcome banded = run_setup(setup);
    const Twins twins = run_twins(Kind::Trail, kFirst);
    int status = compare_with_twins("s1", banded, twins, kFirst);
    if (status == 0) {
        for (int i = 0; i < kBarCount; ++i) {
            const double want = kSideTicks[side_at(kFirst, i / kBarsPerSide)];
            const double got = banded.seen_ticks[static_cast<std::size_t>(i)];
            if (got != want) {
                std::printf("FAIL s1: bar %d reads mintick %.10g, expected %.10g\n", i, got,
                            want);
                status = 1;
            }
        }
    }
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
    const Outcome banded = run_setup(Setup{Kind::TrailAgain, true, 0.01});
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
int row_fills_and_net_profit_follow_the_side_tick() {
    const Outcome banded = run_setup(Setup{Kind::Market, true, 0.01});
    const Twins twins = run_twins(Kind::Market);
    int status = compare_with_twins("p1", banded, twins);
    if (status == 0) {
        // The opens are base + 1.3 and base + 7.6: on a 0.5 grid they book at
        // +1.5 and +7.5, on a 1 grid at +1 and +8, on a 5 grid at +0 and +10.
        const double entry_offset[] = {1.5, 1.0, 0.0, 1.0, 1.5};
        const double exit_offset[] = {7.5, 8.0, 10.0, 8.0, 7.5};
        double money = 0.0;
        for (int side = 0; side < kSides; ++side) {
            const Trade& got = banded.trades[static_cast<std::size_t>(side)];
            const int at = side * kBarsPerSide;
            if (got.entry_bar_index != at + 1 || got.exit_bar_index != at + 3
                || !near(got.entry_price, kBases[side] + entry_offset[side])
                || !near(got.exit_price, kBases[side] + exit_offset[side])
                || got.exit_from_bracket || got.open_at_end) {
                std::printf("FAIL p1: side %d (tick %g) expected entry %.10g and exit %.10g\n",
                            side, kSideTicks[side], kBases[side] + entry_offset[side],
                            kBases[side] + exit_offset[side]);
                status = 1;
            }
            money += trade_money(got);
        }
        // 12 + 14 + 20 + 14 + 12 at point value 2.
        if (!near(banded.net_profit, 72.0) || !near(money, 72.0)) {
            std::printf("FAIL p1: net profit %.10g and trade money %.10g, expected 72\n",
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
    return report("p1", "fills-and-net-profit-follow-the-side-tick", status);
}

// h1: the state-hash fold. Three runs stage the same tick, 0.5, on every bar
// (every price is under both tables' only threshold); only the table differs.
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

// r1: the Pine host's own rule: every tick a whole multiple of the finest.
int row_host_refuses_a_table_off_its_finest_grid() {
    const double thresholds[] = {10.0};
    const double ticks[] = {0.02, 0.05};
    Setup setup{Kind::Idle, true, 0.01};
    setup.thresholds = thresholds;
    setup.ticks = ticks;
    setup.threshold_count = 1;
    const Outcome out = run_setup(setup);
    const bool refused = !out.ran || out.status != 0;
    const bool named = out.error.find("price tick table") != std::string::npos;
    if (!refused || !named) {
        std::printf("FAIL r1: ran=%d status=%d error='%s'\n", out.ran ? 1 : 0, out.status,
                    out.error.c_str());
    }
    return report("r1", "pine-host-refuses-a-table-off-its-finest-grid",
                  refused && named ? 0 : 1);
}

// l1: the stream engine layout stamp is pinned at 21u across the header, runtime export
// and measured pin table (expectation corrected: 13u -> 14u -> 15u -> 16u -> 17u -> 18u -> 19u -> 20u -> 21u).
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
int row_layout_stamp_matches_pinned_table() {
    constexpr std::uint32_t kExpectedStamp = 21u;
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
    take(row_kernel_rounding_by_band());
    take(row_kernel_single_tick_without_table());
    take(row_kernel_refuses_unreadable_tables());
    take(row_mintick_reads_the_reference_band());
    take(row_tick_offset(Kind::Stop, "o1", "stop-in-ticks-follows-the-side-tick", -kLossTicks));
    take(row_tick_offset(Kind::Limit, "o2", "limit-in-ticks-follows-the-side-tick",
                         kProfitTicks));
    take(row_trail_follows_the_side_tick());
    take(row_fills_and_net_profit_follow_the_side_tick());
    take(row_state_hash_folds_the_table());
    take(row_host_refuses_a_table_off_its_finest_grid());
    take(row_tick_offset(Kind::BracketStop, "b1",
                         "stop-bracket-placed-with-its-entry-follows-the-side-tick",
                         -kLossTicks));
    take(row_tick_offset(Kind::BracketLimit, "b2",
                         "limit-bracket-placed-with-its-entry-follows-the-side-tick",
                         kProfitTicks));
    take(row_anchored_bracket_uses_the_coarser_band_tick());
    take(row_series_beginning_on_a_coarser_band());
    take(row_trail_issued_again_keeps_its_ride());
    take(row_layout_stamp_matches_pinned_table());
    return status;
}
