/*
 * test_adapter_fill_qty_probe.cpp -- R5 lane B-ADAPTER, item 2 (AUDIT3-opus2 H4).
 *
 * strategy_pending_order_fill_qty (PendingIntentView::probe_fill_qty) reports
 * quantity and whether the planned fill opens any units. The quantity can be
 * the opening leg or the transaction, depending on the order and its sizing
 * rule (include/pineforge/pineforge.h). Its partition 3
 * (AT_FILL) is a default cash / percent-of-equity entry the adapter sizes at
 * its fill: resolve_terms books default_sizing_units() there -- the kernel's
 * native_sized_units() (CashValue, the percentage fee reserve) under the
 * source lot floor, on the source's own sizing equity. Until this lane the
 * probe divided locally: no fee reserve, marked equity instead of the sizing
 * equity, the plain grid floor for a percentage. AUDIT3-opus2's probe printed
 * 500 where the run books 499.5 (50 % of 100 000 at 100 with a 0.1 % fee).
 *
 * The differential: every combination of fee 0 / 0.1 %, quantity grid none /
 * 0.001 and default cash / percent, on a default-sized LIMIT entry (and a cash
 * STOP entry carrying slippage) probed at the price it then fills at. The
 * probe must answer the booked quantity bit for bit.
 *
 * The local quotients H4 left beside the kernel's conversion are ruled in
 * docs/design/native-feature-parity.md (SZ10a): the typed quantity's own
 * conversion now goes through the kernel (test_adapter_typed_entry_admission),
 * and the four "affordable price" quotients -- sig10( sig10(E) / notional per
 * price ) at the placement money band, the paired-reversal whole drop, the
 * terms-time default money candidate and the carried money scope -- stay the
 * source's: they are not a units conversion but TradingView's ten-significant-
 * digit whole-drop PRICE (445 famr3 tapes, test_tv_money_band_l4b; 202 famr
 * tapes, test_tv_money_precision_l4b). Section 2 measures why no kernel query
 * can stand in for them: on a seven-digit decimal tie the kernel's conversion
 * and plain binary64 both refuse the lot the source's rule admits.
 *
 * Sections 3 to 5 compare the probe's close_only with the shape the fill of
 * the same row books in the same run: (3) a same-bar opposite market
 * predecessor, (4) the short-seed final Short, and (5) the fill's shapes the
 * probe models, the shape_* tests: a close before a pyramiding stop, a frozen
 * reversal, a host-sized strategy.order, a row probed in the callback that
 * queued it, a priced replacement of a market entry, a sequential pair member
 * and an entry against the allowed risk direction.
 *
 * Section 6 replays issue 910's shapes 1 and 3 as the issue words them -- a
 * stop entry placed behind a same-bar close of a SHORT, and a strategy.order
 * with its OWN quantity placed against a short, alone, in an OCA cancel group
 * and behind a same-bar close -- and compares the report's close_only and
 * quantity with the units the fill of the same row closes and opens and the
 * position it leaves.
 *
 * The pending-order matrix also follows the same working incarnation across
 * placement, the close (where present), and the target's applied event.
 * The close timing cases distinguish a close ahead of the target from one
 * staged after it. These are engine observations on synthetic bars.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/native_order.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/source/pine_policy_support.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        ++checks;                                                              \
        if (!(expr)) {                                                         \
            ++failures;                                                        \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
        }                                                                      \
    } while (0)

std::uint64_t bits(double value) {
    std::uint64_t out = 0;
    std::memcpy(&out, &value, sizeof out);
    return out;
}

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

Bar mk_bar(int index, double o, double h, double l, double c, std::int64_t interval_ms = 300'000) {
    Bar b;
    b.open = o;
    b.high = h;
    b.low = l;
    b.close = c;
    b.volume = 1.0;
    b.timestamp = interval_ms * index;
    return b;
}

struct Row {
    const char* name;
    QtyType type;
    double value;
    double fee_percent;
    double qty_step;
    int slippage;
    bool stop;          // a pure STOP entry at `level`, else a LIMIT entry
    double level;
};

class Probe : public pineforge::source::PineStrategyHost {
public:
    explicit Probe(const Row& row) : row_(row) {
        initial_capital_ = 100000.0;
        syminfo_mintick_ = 0.01;
        qty_step_ = row.qty_step;
        default_qty_type_ = row.type;
        default_qty_value_ = row.value;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = row.fee_percent;
        slippage_ = row.slippage;
        pyramiding_ = 1;
        margin_call_enabled_ = false;
    }
    double probed = kNaN;
    int rc = -9;
    int close_only = -1;
    int partition = -9;
    void on_source_bar(const Bar&) override {
        if (bar_index_ != 0) return;
        if (row_.stop) strategy_entry("L", true, kNaN, row_.level);
        else strategy_entry("L", true, row_.level);
        const int index = pending_order_count() - 1;
        rc = probe_fill_qty(index, row_.level, &probed, &close_only, &partition);
    }
    double held() const { return physical_position().signed_units; }
    const TradeLedger& rows() const { return trades_; }
private:
    Row row_;
};

void a_default_entry_probe_answers_its_booked_quantity() {
    std::vector<Row> rows;
    for (const bool percent : {false, true}) {
        for (const double fee : {0.0, 0.1}) {
            for (const double step : {0.0, 0.001}) {
                Row row{};
                row.name = percent ? "percent limit" : "cash limit";
                row.type = percent ? QtyType::PERCENT_OF_EQUITY : QtyType::CASH;
                row.value = percent ? 50.0 : 50000.0;
                row.fee_percent = fee;
                row.qty_step = step;
                row.slippage = 0;
                row.stop = false;
                row.level = 100.0;
                rows.push_back(row);
            }
        }
    }
    // A cash STOP entry is sized at its slipped fill as well (the percentage
    // stop is the frozen default-stop partition, not this one).
    for (const double fee : {0.0, 0.1}) {
        Row row{};
        row.name = "cash stop slip 2";
        row.type = QtyType::CASH;
        row.value = 50000.0;
        row.fee_percent = fee;
        row.qty_step = 0.001;
        row.slippage = 2;
        row.stop = true;
        row.level = 101.0;
        rows.push_back(row);
    }
    // bar 0 places the entry above/below the market; bar 1 reaches the level.
    const std::vector<Bar> bars = {
        mk_bar(0, 100.5, 100.6, 100.4, 100.5),
        mk_bar(1, 100.5, 101.5, 99.5, 100.2),
        mk_bar(2, 100.2, 100.3, 100.1, 100.2),
    };
    for (const Row& row : rows) {
        Probe probe(row);
        probe.run(bars.data(), static_cast<int>(bars.size()));
        const double booked = probe.held();
        std::printf("  [%-16s fee %.1f%% grid %-5g] probe rc=%d partition=%d qty=%.17g"
                    " | booked %.17g%s\n",
                    row.name, row.fee_percent, row.qty_step, probe.rc, probe.partition,
                    probe.probed, booked, probe.last_error().empty() ? "" : " (error)");
        CHECK(probe.last_error().empty());
        CHECK(probe.rc == 0);
        // A percent-of-equity limit asked at its limit answers its placement
        // size: a derived row, no TradingView side; the expected value follows
        // from the measured rule. The cash rows are sized at the fill.
        CHECK(probe.partition == (row.type == QtyType::PERCENT_OF_EQUITY
                                      ? PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT
                                      : PF_FILL_QTY_PARTITION_AT_FILL));
        CHECK(probe.close_only == 0);
        CHECK(booked > 0.0);
        CHECK(probe.rows().empty());
        CHECK(bits(probe.probed) == bits(booked));
    }
}

class CoreHost : public pineforge::NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

// The whole-drop band's arithmetic against the kernel's conversion on one
// decimal tie of the famr3 F7 shape (seven-digit money): a 10 000-lot order at
// tick(close) = 0.9999 with a sizing equity of 9 998.99999996. The source's
// rule rounds the money to ten significant digits first: sig10(E) = 9 999,
// P = sig10(9 999 / 10 000) = 0.9999, which is not below the price -- the
// order stands. The kernel's conversion of the same money at the same price
// buys 9 999.99999996 lots, fewer than 10 000, and so does plain binary64
// (E / Q = 0.999899999996 < 0.9999): neither can answer the source's decision.
void the_money_band_price_is_not_the_kernel_conversion() {
    NativeRunSpec spec;
    spec.identity.session_key = "b-adapter-sz10";
    spec.identity.run_number = 1;
    spec.input_tf = "5";
    spec.script_tf = "5";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "forex";
    spec.currency = "USD";
    spec.basecurrency = "EUR";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.0001;
    CoreHost core;
    const auto configured = core.configure_native(spec);
    CHECK(configured.status == NativeSetupStatus::Applied);
    if (configured.status != NativeSetupStatus::Applied) return;
    const double equity = 9998.99999996;
    const double lots = 10000.0;
    const double price = 9999.0 * 0.0001;
    const double band_price =
        source::tv_money_round(source::tv_money_round(equity) / lots);
    native_order::Sized sized;
    sized.basis = native_order::CashValue{equity};
    sized.grid_policy = native_order::ExecutionGridPolicy::ExplicitUnits;
    const auto kernel_lots = core.native_sized_units(sized, price, equity, 1.0);
    CHECK(kernel_lots.has_value());
    if (!kernel_lots) return;
    std::printf("  [sz10 tie] band price %.17g vs tick(close) %.17g -> %s | kernel buys %.17g"
                " of %.0f lots | binary64 E/Q %.17g\n",
                band_price, price, band_price < price ? "drop" : "admit", *kernel_lots, lots,
                equity / lots);
    CHECK(!(band_price < price));
    CHECK(*kernel_lots < lots);
    CHECK(equity / lots < price);
}

bool near(double a, double b) { return std::fabs(a - b) <= 1e-9; }

// mirror_order_type exports the command family: even a market strategy.entry is an ENTRY.
constexpr std::int32_t kEntryRow = 1, kExitRow = 2;

struct PendingProbe {
    int index = -1, rc = -1;
    double qty = kNaN;
    int close_only = -1, partition = -1, predecessor = -1;
    std::uint64_t incarnation = 0, replaced_market = 0;

    void print(const char* shape, const char* order) const {
        std::fprintf(stderr, "%s %s: index=%d rc=%d qty=%.17g close_only=%d partition=%d "
                     "predecessor=%d incarnation=%llu replaced_market=%llu\n", shape, order, index, rc, qty,
                     close_only, partition, predecessor, static_cast<unsigned long long>(incarnation),
                     static_cast<unsigned long long>(replaced_market));
    }
};

PendingProbe probe_order(const source::PineStrategyHost& host, const char* id,
                         std::int32_t type, double price) {
    PendingProbe probe;
    pf_pending_order_v1_t row{};
    for (int i = 0; i < host.pending_order_count(); ++i) {
        if (host.observe_pending_copy_v1(i, &row) != 0 || row.type != type
            || std::strcmp(row.id, id) != 0) continue;
        probe.index = i;
        probe.incarnation = row.incarnation;
        probe.predecessor = row.reverses_same_bar_market_from_flat;
        probe.replaced_market = row.replaced_default_market_incarnation;
        probe.rc = host.probe_fill_qty(i, price, &probe.qty, &probe.close_only, &probe.partition);
        break;
    }
    return probe;
}

// These replays close each named lot once on bar 2.
double closed_lot_qty(const source::PineStrategyHost& host, const char* entry, const char* exit,
                      bool is_long, int entry_bar, double fill_price) {
    for (int i = 0; i < host.trade_count(); ++i) {
        const Trade t = host.get_trade(i);
        if (t.entry_id == entry && t.exit_id == exit && t.is_long == is_long
            && t.entry_bar_index == entry_bar && t.exit_bar_index == 2) {
            std::fprintf(stderr, "bar 2 fill %s->%s: qty=%.17g price=%.17g\n",
                         entry, exit, t.qty, t.exit_price);
            CHECK(near(t.exit_price, fill_price));
            return t.qty;
        }
    }
    return kNaN;
}

class SameBarPredecessor final : public pineforge::source::PineStrategyHost {
public:
    explicit SameBarPredecessor(bool market_first) : market_first_(market_first) {
        set_syminfo_mintick(0.01);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        if (market_first_) strategy_entry("L", true, kNaN, kNaN, 1.0);
        strategy_entry("S", false, kNaN, 95.0);
        if (!market_first_) strategy_entry("L", true, kNaN, kNaN, 1.0);
    }
    std::uint64_t filled_s = 0;  // the S row's incarnation at its fill
protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "S" && filled_s == 0) filled_s = event.handle().incarnation;
    }
private:
    bool market_first_;
};

void test_same_bar_predecessor(bool market_first) {
    // Bars start at index 10: a same-bar placement time is never the
    // field's default of 0 (placement_script_open_ms).
    const Bar bars[] = {
        mk_bar(10, 100, 100, 100, 100, 60'000),
        mk_bar(11, 100, 100, 100, 100, 60'000),
        mk_bar(12, 100, 101, 94, 96, 60'000),
    };
    SameBarPredecessor p(market_first), f(market_first);
    p.run(bars, 2);
    const auto stop = probe_order(p, "S", kEntryRow, 95.0);
    f.run(bars, 3);
    const double closed = closed_lot_qty(f, "L", "S", true, 1, 95.0);
    const double before = p.live_position_size(), after = f.live_position_size();
    const char* shape = market_first ? "market then stop" : "stop then market";
    stop.print(shape, "S at 95");
    std::fprintf(stderr, "%s fill: L->S closed=%.17g position_before=%.17g position_after=%.17g "
                 "probe_error='%s' fill_error='%s'\n", shape, closed, before, after,
                 p.last_error().c_str(), f.last_error().c_str());
    CHECK(p.last_error().empty() && f.last_error().empty());
    CHECK(stop.index >= 0 && stop.rc == 0);
    // The probed row is the row that fills (same script, same incarnation).
    CHECK(f.filled_s != 0 && stop.incarnation == f.filled_s);
    CHECK(stop.predecessor == (market_first ? 1 : 0));
    CHECK(near(before, 1.0) && closed > 0.0 && near(closed, before));
    CHECK(after <= 0.0);
    CHECK(stop.close_only == (after == 0.0 ? 1 : 0));
    CHECK(near(stop.qty, after == 0.0 ? closed : -after));
}

// At placement the seed is still short. Only after __close__Short fills at the
// next open can the probe see the two long lots the final Short will face.
class ShortSeedReplay final : public pineforge::source::PineStrategyHost {
public:
    explicit ShortSeedReplay(QtyType sizing) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(sizing);
        config.default_qty_value = sizing == QtyType::FIXED ? 1.0 : 10.0;
        config.pyramiding = 1;
        config.commission_value = 0.0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("Short", false);
        if (pine_bar_index() == 1) {
            strategy_entry("Long", true);
            strategy_entry("Short", false);
            strategy_close("Long");
            strategy_close("Short");
        }
    }
    PendingProbe at_final_short;
    double before_final = kNaN;
    double average_before_final = kNaN;
    std::uint64_t filled_short = 0;

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.interval_index() != 2) return;
        if (event.request().label == "__close__Short") {
            before_final = live_position_size();
            average_before_final = position_avg_price();
            at_final_short = probe_order(*this, "Short", kEntryRow, event.resolved_price);
        } else if (event.request().label == "Short") {
            filled_short = event.handle().incarnation;
        }
    }
};

void test_short_seed_replay(QtyType sizing) {
    const bool fixed = sizing == QtyType::FIXED;
    const Bar bars[] = {
        mk_bar(1, 100, 100, 100, 100, 600'000),
        fixed ? mk_bar(2, 100, 100, 100, 100, 600'000) : mk_bar(2, 100, 100.5, 89.5, 90, 600'000),
        fixed ? mk_bar(3, 100, 100, 100, 100, 600'000) : mk_bar(3, 90, 90.5, 89.5, 90, 600'000),
    };
    const double price = bars[2].open;
    ShortSeedReplay p(sizing), f(sizing);
    p.run(bars, 2);
    const auto long_entry = probe_order(p, "Long", kEntryRow, price);
    const auto queued_short = probe_order(p, "Short", kEntryRow, price);
    const auto materialize = probe_order(p, "__close__Short", kExitRow, price);
    f.run(bars, 3);
    const auto& final_short = f.at_final_short;
    const double seed = closed_lot_qty(f, "Short", "Long", false, 1, price);
    const double first = closed_lot_qty(f, "Long", "Short", true, 2, price);
    const double second = closed_lot_qty(f, "__close__Short", "Short", true, 2, price);
    const double after = f.live_position_size();
    const char* shape = fixed ? "fixed short seed" : "percent short seed";
    long_entry.print(shape, "Long queued");
    queued_short.print(shape, "Short queued");
    materialize.print(shape, "__close__Short queued");
    final_short.print(shape, "Short after __close__Short");
    std::fprintf(stderr, "%s fill: expected_open=%.17g seed=%.17g Long=%.17g __close__Short=%.17g "
                 "position_before_Short=%.17g avg_price=%.17g position_after_Short=%.17g "
                 "Short_incarnation=%llu probe_error='%s' fill_error='%s'\n", shape, price,
                 seed, first, second, f.before_final, f.average_before_final, after,
                 static_cast<unsigned long long>(f.filled_short), p.last_error().c_str(), f.last_error().c_str());

    // Scenario setup (the collision's own shape is the target of
    // test_short_seed_collision_percent and test_short_seed_close_collision):
    // these lines only confirm the replay reached the shape under probe.
    CHECK(p.last_error().empty() && f.last_error().empty());
    CHECK(p.pine_bar_index() == 1);
    CHECK(long_entry.index >= 0 && long_entry.rc == 0);
    CHECK(queued_short.index >= 0 && queued_short.rc == 0);
    CHECK(materialize.index >= 0 && materialize.rc == 1);
    CHECK(std::isnan(materialize.qty) && materialize.close_only == 0 && materialize.partition == -1);
    CHECK(seed > 0.0 && first > 0.0 && second > 0.0);
    CHECK(near(p.live_position_size(), -seed));
    CHECK(long_entry.close_only == 0 && near(long_entry.qty, first));
    CHECK(near(second, std::min(seed, first)));
    CHECK(near(f.before_final, first + second));
    CHECK(near(f.average_before_final, price));
    CHECK(final_short.index >= 0 && final_short.rc == 0);
    CHECK(f.filled_short != 0 && queued_short.incarnation == f.filled_short
          && final_short.incarnation == f.filled_short);
    // On the seed side the queued Short reports the whole frozen transaction.
    CHECK(queued_short.close_only == 0 && near(queued_short.qty, first + second - after));
    // Against both longs it reports only what that same sell reopens.
    CHECK(after <= 0.0 && near(-after, first - second));
    CHECK(final_short.partition == PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT && near(final_short.qty, -after));
    CHECK(final_short.close_only == (after == 0.0 ? 1 : 0));
    if (fixed) {
        CHECK(near(first, seed) && near(after, 0.0));
    } else {
        CHECK(first > seed && after < 0.0);
    }
}

// The probe's close_only against the shape the fill books, in one run: the
// host probes the row inside a callback (on_native_applied_event, after the
// named fill has moved the position) and records what the row's own fill
// then does to the position. Bars start at a non-zero timestamp so a
// same-bar placement time is never the field's default of 0.
struct ShapeRecord {
    PendingProbe probe;
    double after = kNaN;    // position right after the row fills
    std::uint64_t filled = 0;
};

class ShapeReplay : public pineforge::source::PineStrategyHost {
public:
    ShapeReplay(const char* probe_after, const char* row, std::int32_t type, int pyramiding)
        : probe_after_(probe_after), row_(row), type_(type) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = pyramiding;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    ShapeRecord rec;

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        const std::string& label = event.request().label;
        if (label == probe_after_ && rec.probe.index < 0)
            rec.probe = probe_order(*this, row_, type_, kProbePrice);
        if (label == row_ && rec.filled == 0) {
            rec.filled = event.handle().incarnation;
            rec.after = live_position_size();
        }
    }
    static constexpr double kProbePrice = 95.0;

private:
    const char* probe_after_;
    const char* row_;
    std::int32_t type_;
};

const Bar kShapeBars[] = {
    mk_bar(10, 100, 100, 100, 100, 60'000),
    mk_bar(11, 100, 100, 100, 100, 60'000),
    mk_bar(12, 100, 100, 100, 100, 60'000),
    mk_bar(13, 100, 100, 94, 95, 60'000),
    mk_bar(14, 95, 95, 95, 95, 60'000),
};

// (a) pyramiding 2: strategy.close("L") then a default-sized buy stop L2 on
// the same bar is stamped after-close with the LONG created side; a 0.5 short
// opens later. L2's fill is a Transact of its own unit (long 0.5 after it),
// where the prior-cycle predicate alone (LONG != SHORT, priced) says 1.
class CloseThenStop final : public ShapeReplay {
public:
    CloseThenStop() : ShapeReplay("S", "L2", kEntryRow, 2) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, kNaN, kNaN, 1.0);
        if (pine_bar_index() == 1) {
            strategy_close("L");
            strategy_entry("L2", true, kNaN, 105.0);
        }
        if (pine_bar_index() == 2) strategy_entry("S", false, kNaN, kNaN, 0.5);
    }
};

void shape_close_then_stop_reports_the_fills_transaction() {
    CloseThenStop host;
    const Bar bars[] = {
        mk_bar(10, 100, 100, 100, 100, 60'000),
        mk_bar(11, 100, 100, 100, 100, 60'000),
        mk_bar(12, 100, 100, 100, 100, 60'000),
        mk_bar(13, 100, 106, 100, 105, 60'000),
        mk_bar(14, 105, 105, 105, 105, 60'000),
    };
    host.run(bars, 5);
    const auto& r = host.rec;
    r.probe.print("close then stop", "L2 after S");
    std::printf("  close then stop: L2 position after its fill %.17g, error '%s'\n",
                r.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    CHECK(r.probe.index >= 0 && r.probe.rc == 0 && r.filled == r.probe.incarnation);
    CHECK(near(r.after, 0.5));
    CHECK(r.probe.close_only == 0);
}

// (c) a host-sized strategy.order against an opposite position books
// CloseOpposite (resolve_source_terms, the Order branch).
class OrderAgainstShort final : public ShapeReplay {
public:
    OrderAgainstShort() : ShapeReplay("S", "O", 3, 1) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("S", false, kNaN, kNaN, 1.0);
        strategy_order("O", true, kNaN, 95.0);
    }
};

void shape_host_sized_order_reports_close_opposite() {
    OrderAgainstShort host;
    host.run(kShapeBars, 5);
    const auto& r = host.rec;
    r.probe.print("host-sized order", "O after S");
    std::printf("  host-sized order: O position after its fill %.17g, error '%s'\n",
                r.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    CHECK(r.probe.index >= 0 && r.probe.rc == 0 && r.filled == r.probe.incarnation);
    CHECK(near(r.after, 0.0));
    CHECK(r.probe.close_only == 1);
}

// (d) a priced reversal queued in the callback that placed it (pending_entries_,
// flushed after the script) is probed in that same callback: its queued copy
// still carries the default FLAT created side, but its flush stamps the live
// side, so the fill reverses through it (ReverseTo), never close-only.
class QueuedReversal final : public pineforge::source::PineStrategyHost {
public:
    QueuedReversal() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    PendingProbe probe;
    double before = kNaN;   // position in the callback that queued S
    double after = kNaN;    // position right after S's own fill
    std::uint64_t filled = 0;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true);
        if (pine_bar_index() == 2) {
            strategy_entry("S", false, kNaN, 95.0);
            before = live_position_size();
            probe = probe_order(*this, "S", kEntryRow, 95.0);
        }
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "S" && filled == 0) {
            filled = event.handle().incarnation;
            after = live_position_size();
        }
    }
};

void shape_queued_row_is_probed_on_its_flush_side() {
    QueuedReversal host;
    host.run(kShapeBars, 5);
    host.probe.print("queued reversal", "S in its own callback");
    std::printf("  queued reversal: position before S %.17g, after S's fill %.17g, error '%s'\n",
                host.before, host.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    CHECK(host.probe.index >= 0 && host.probe.rc == 0 && host.probe.incarnation == 0);
    // Long 1 when S is queued; nothing fills before S (bar 13 low 94 crosses
    // 95). The flush stamps the live LONG side, so S's fill reverses: short 1.
    CHECK(near(host.before, 1.0));
    CHECK(host.filled != 0 && near(host.after, -1.0));
    CHECK(host.probe.close_only == 0);
}

// The 0-to-1 direction of the prior-cycle predicate: a priced entry that
// replaced a same-id market entry (replaced_default_market_incarnation), then an
// opposite market entry on the same bar. Once the short is live the fill of X
// only closes it; the probe says 1.
// A nonzero commission keeps every same-bar market batch scope off
// (same_bar_market_tx_scope needs commission 0, the p2 and fixed-batch scopes
// pyramiding 2): the market X is then submitted live, so the priced X finds it
// in live_by_source_key_ and replaces it (replaced_opening,
// projection_predecessor_market). Under the batch scope the market X was only
// staged, the priced X found no predecessor, and the market X filled long 1.
class ReplacedMarketThenOpposite final : public ShapeReplay {
public:
    ReplacedMarketThenOpposite() : ShapeReplay("S", "X", kEntryRow, 1) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        config.commission_value = 0.01;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("X", true, kNaN, kNaN, 1.0);
        strategy_entry("X", true, kNaN, 105.0, 1.0);
        strategy_entry("S", false, kNaN, kNaN, 1.0);
    }
};

void shape_priced_replacement_of_a_market_entry_closes_only() {
    ReplacedMarketThenOpposite host;
    const Bar bars[] = {
        mk_bar(10, 100, 100, 100, 100, 60'000),
        mk_bar(11, 100, 100, 100, 100, 60'000),
        mk_bar(12, 100, 106, 100, 105, 60'000),
        mk_bar(13, 105, 105, 105, 105, 60'000),
    };
    host.run(bars, 4);
    const auto& r = host.rec;
    r.probe.print("replaced market", "X after S");
    std::printf("  replaced market: X position after its fill %.17g, error '%s'\n",
                r.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    CHECK(r.probe.index >= 0 && r.probe.rc == 0 && r.filled == r.probe.incarnation);
    // The shape was built: the probed row is the replacement of the market X.
    CHECK(r.probe.index >= 0 && r.probe.replaced_market != 0);
    CHECK(near(r.after, 0.0));
    CHECK(r.probe.close_only == 1);
}

// (c1) a frozen reversal transaction (construction of
// test_same_cycle_frozen_transaction_exactly_flattens_long,
// tests/oracle/test_oracle_reversal_close_only.cpp): long 1, a priced FIXED
// short stop S of 1 freezes the transaction 2, a same-bar long add L2 makes
// the book long 2. S's fill books CloseOpposite of the frozen 2
// (resolve_source_terms, frozen_reversal_closes) and ends flat; the probe,
// after L2 has filled, must say close_only 1 and that 2.
class FrozenReversal final : public ShapeReplay {
public:
    FrozenReversal() : ShapeReplay("L2", "S", kEntryRow, 2) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L1", true, kNaN, kNaN, 1.0);
        if (pine_bar_index() == 1) {
            strategy_entry("S", false, kNaN, 95.0, 1.0);
            strategy_entry("L2", true, kNaN, kNaN, 1.0);
        }
    }
};

void shape_frozen_reversal_reports_its_close() {
    FrozenReversal host;
    host.run(kShapeBars, 5);
    const auto& r = host.rec;
    r.probe.print("frozen reversal", "S after L2");
    std::printf("  frozen reversal: S position after its fill %.17g, error '%s'\n",
                r.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    CHECK(r.probe.index >= 0 && r.probe.rc == 0 && r.filled == r.probe.incarnation);
    CHECK(near(r.after, 0.0));
    CHECK(r.probe.close_only == 1);
    CHECK(near(r.probe.qty, 2.0));
}

// (b) a sequential bracketed pair (construction of RaceProbe,
// tests/test_same_tick_multi_entry_race.cpp: seed short 50, then two default
// market longs on one bar, each with its own full bracket). The first member's
// fill is the pair's Transact of max(|position|, own) = 200 (position +150
// after it), never close-only; the probe, inside the callback that placed the
// pair, reports 0.
class SequentialPair final : public pineforge::source::PineStrategyHost {
public:
    SequentialPair() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 2.0;
        config.pyramiding = 1;
        config.commission_value = 0.0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    ShapeRecord rec;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("Seed", false, kNaN, kNaN, 50.0);
        if (pine_bar_index() != 2) return;
        strategy_entry("Long", true);
        strategy_exit("Long Exit", "Long", 105.0, 90.0, kNaN, kNaN, kNaN, 100.0, "", kNaN, "");
        strategy_entry("Wyckoff Long", true);
        strategy_exit("Wyckoff Long Exit", "Wyckoff Long", 110.0, 88.0, kNaN, kNaN, kNaN,
                      100.0, "", kNaN, "");
        rec.probe = probe_order(*this, "Long", kEntryRow, 100.0);
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "Long" && rec.filled == 0) {
            rec.filled = event.handle().incarnation;
            rec.after = live_position_size();
        }
    }
};

void shape_sequential_pair_member_is_not_close_only() {
    SequentialPair host;
    const Bar bars[] = {
        mk_bar(10, 100, 100.5, 99.5, 100, 900'000),
        mk_bar(11, 100, 100.5, 99.5, 100, 900'000),
        mk_bar(12, 100, 100.5, 99.5, 100, 900'000),
        mk_bar(13, 100, 100.5, 99.5, 100, 900'000),
        mk_bar(14, 100, 100.5, 99.5, 100, 900'000),
    };
    host.run(bars, 5);
    const auto& r = host.rec;
    r.probe.print("sequential pair", "Long in its own callback");
    std::printf("  sequential pair: Long position after its fill %.17g, error '%s'\n",
                r.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    // The pair groups only against a LIVE prior member (place_entry scans
    // live_handles_), so "Long" is live when the callback probes it: the
    // probed incarnation is the one that fills.
    CHECK(r.probe.index >= 0 && r.probe.rc == 0 && r.probe.incarnation != 0
          && r.filled == r.probe.incarnation);
    CHECK(near(r.after, 150.0));
    CHECK(r.probe.close_only == 0);
}

// An entry against the allowed risk direction (strategy.risk.allow_entry_in
// long only) can only close: live_direction_gate in resolve_source_terms books
// CloseOpposite of the opposite book against an opposite position, and the
// probe's direction branch reports `opposite`. Long 1 by market on bar 0, a
// short stop S at 95 placed on bar 1 against it, probed on bar 2 with S
// resting; bar 13's low 94 fills S, which ends flat.
class DirectionGated final : public pineforge::source::PineStrategyHost {
public:
    DirectionGated() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    ShapeRecord rec;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            set_pine_risk_direction(1);
            strategy_entry("L", true, kNaN, kNaN, 1.0);
        }
        if (pine_bar_index() == 1) strategy_entry("S", false, kNaN, 95.0, 1.0);
        if (pine_bar_index() == 2) rec.probe = probe_order(*this, "S", kEntryRow, 95.0);
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "S" && rec.filled == 0) {
            rec.filled = event.handle().incarnation;
            rec.after = live_position_size();
        }
    }
};

void shape_direction_gated_entry_closes_only() {
    DirectionGated host;
    host.run(kShapeBars, 5);
    const auto& r = host.rec;
    r.probe.print("direction gated", "S against long only");
    std::printf("  direction gated: S position after its fill %.17g, error '%s'\n",
                r.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    CHECK(r.probe.index >= 0 && r.probe.rc == 0 && r.filled != 0
          && r.filled == r.probe.incarnation);
    CHECK(near(r.after, 0.0));
    CHECK(r.probe.close_only == 1);
}

// Issue #910's shapes 1 and 3 as the issue words them. Besides the report,
// each replay records what the row's own fill then books: the units it closes
// and opens (ExecutionAppliedEvent) and the position it leaves.
struct BookedFill {
    std::uint64_t incarnation = 0;  // of the row that filled
    double closed = kNaN, opened = kNaN, after = kNaN;

    void record(const native_order::ExecutionAppliedEvent& event, double position) {
        incarnation = event.handle().incarnation;
        closed = event.closed_units;
        opened = event.opened_units;
        after = position;
    }
};

void check_reported_transaction(const PendingProbe& probe, const BookedFill& fill) {
    const double opened = std::abs(fill.opened);
    const double booked_qty = fill.closed + opened;
    const bool aligned = probe.index >= 0 && probe.rc == 0 && fill.incarnation != 0
        && probe.incarnation == fill.incarnation && std::isfinite(booked_qty) && booked_qty > 0.0;
    if (!aligned) {
        std::printf("NOT COMPARED transaction: index=%d expected>=0 rc=%d expected=0 "
                    "report/fill incarnation=%llu/%llu expected equal and nonzero, "
                    "booked qty=%.17g expected>0 report qty=%.17g\n",
                    probe.index, probe.rc, static_cast<unsigned long long>(probe.incarnation),
                    static_cast<unsigned long long>(fill.incarnation), booked_qty, probe.qty);
        CHECK(aligned);
        return;
    }
    CHECK(probe.close_only == (opened == 0.0));
    CHECK(near(probe.qty, booked_qty));
}

// Shape 1 as worded: the position is SHORT and, on one bar, the script closes
// the short and then places a long stop entry with the default quantity
// (CloseThenStop above closes a LONG, so its L2 is on the held side and is
// submitted at once). Here L2 opposes the position it is placed against: it
// waits behind the close and is submitted when the close fills, stamped
// after-close. The issue's numbers -- a reported quantity of 1 that leaves 0.5
// long -- need a 0.5 short at the fill, which opens on the next bar. L2's fill
// is then a Transact of its own unit: it closes 0.5 and opens 0.5, and the
// report, read while that short is open, says quantity 1 and not close-only.
class CloseShortThenStop final : public pineforge::source::PineStrategyHost {
public:
    CloseShortThenStop() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    PendingProbe probe;
    BookedFill fill;
    double closed_against = kNaN;  // position when the script closes it
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false, kNaN, kNaN, 1.0);
        if (pine_bar_index() == 1) {
            closed_against = live_position_size();
            strategy_close("S");
            strategy_entry("L2", true, kNaN, 105.0);
        }
        if (pine_bar_index() == 2) strategy_entry("S2", false, kNaN, kNaN, 0.5);
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        const std::string& label = event.request().label;
        if (label == "S2" && probe.index < 0) probe = probe_order(*this, "L2", kEntryRow, 105.0);
        if (label == "L2" && fill.incarnation == 0) fill.record(event, live_position_size());
    }
};

void shape_close_short_then_stop_reports_the_fills_transaction() {
    CloseShortThenStop host;
    const Bar bars[] = {
        mk_bar(10, 100, 100, 100, 100, 60'000),
        mk_bar(11, 100, 100, 100, 100, 60'000),
        mk_bar(12, 100, 100, 100, 100, 60'000),
        mk_bar(13, 100, 106, 100, 105, 60'000),
        mk_bar(14, 105, 105, 105, 105, 60'000),
    };
    host.run(bars, 5);
    const auto& fill = host.fill;
    host.probe.print("close short then stop", "L2 after S2");
    std::printf("  close short then stop: L2's fill closed %.17g, opened %.17g, position after "
                "%.17g, error '%s'\n", fill.closed, fill.opened, fill.after,
                host.last_error().c_str());
    CHECK(host.last_error().empty());
    // The shape was built: the script closed a short of 1.
    CHECK(near(host.closed_against, -1.0));
    // The fill: a transaction of L2's own unit against the 0.5 short.
    CHECK(near(fill.closed, 0.5) && near(fill.opened, 0.5));
    CHECK(near(fill.after, 0.5));
    check_reported_transaction(host.probe, fill);
}

// mirror_order_type exports a strategy.order row as 3.
constexpr std::int32_t kOrderRow = 3;

// Shape 3 as worded: the position is short and the script places a long
// strategy.order WITH ITS OWN QUANTITY (OrderAgainstShort above gives none and
// places its order while still flat). The order is placed on bar 1, against the
// short of 1 that bar 0's market entry opened, and is probed on bar 2 while it
// rests; bar 13's low of 94 fills its limit at 95.
//   - Outside an OCA cancel group the request is an explicit Transact: the
//     fill takes no shape decision and the kernel books the units as one
//     signed transaction, closing the short and opening only what exceeds it.
//   - In an OCA cancel group (oca_type 1) the request is host-sized and the
//     fill closes the smaller of its quantity and the short, opening nothing.
class OwnQuantityOrder final : public pineforge::source::PineStrategyHost {
public:
    OwnQuantityOrder(double qty, bool oca_cancel) : qty_(qty), oca_cancel_(oca_cancel) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    PendingProbe probe;
    BookedFill fill;
    double placed_against = kNaN;  // position when the script places O
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false, kNaN, kNaN, 1.0);
        if (pine_bar_index() == 1) {
            placed_against = live_position_size();
            if (oca_cancel_) strategy_order("O", true, qty_, 95.0, kNaN, "G", 1);
            else strategy_order("O", true, qty_, 95.0);
        }
        if (pine_bar_index() == 2) probe = probe_order(*this, "O", kOrderRow, 95.0);
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "O" && fill.incarnation == 0)
            fill.record(event, live_position_size());
    }

private:
    double qty_;
    bool oca_cancel_;
};

// Runs the replay and checks what every variant shares: no error, the order
// was placed against the short of 1, and the report uses the explicit partition.
void run_own_quantity_order(OwnQuantityOrder& host, const char* shape) {
    host.run(kShapeBars, 5);
    host.probe.print(shape, "O against the short");
    std::printf("  %s: O's fill closed %.17g, opened %.17g, position after %.17g, error '%s'\n",
                shape, host.fill.closed, host.fill.opened, host.fill.after,
                host.last_error().c_str());
    CHECK(host.last_error().empty());
    CHECK(near(host.placed_against, -1.0));
    CHECK(host.probe.partition == PF_FILL_QTY_PARTITION_EXPLICIT);
}

// The issue's shape 3: an own quantity equal to the short. The fill only
// closes and ends flat; the report must say so, with that quantity.
void shape_own_quantity_order_reports_its_close() {
    OwnQuantityOrder host(1.0, false);
    run_own_quantity_order(host, "own-quantity order");
    CHECK(near(host.fill.closed, 1.0) && near(host.fill.opened, 0.0));
    CHECK(near(host.fill.after, 0.0));
    check_reported_transaction(host.probe, host.fill);
}

// The other branch of the same transaction: an own quantity of 2 against the
// short of 1 closes 1 and opens the remaining 1, so it is not close-only and
// the reported quantity is the whole transaction.
void shape_own_quantity_order_larger_than_the_short_opens_the_remainder() {
    OwnQuantityOrder host(2.0, false);
    run_own_quantity_order(host, "larger own-quantity order");
    CHECK(near(host.fill.closed, 1.0) && near(host.fill.opened, 1.0));
    CHECK(near(host.fill.after, 1.0));
    check_reported_transaction(host.probe, host.fill);
}

// The OCA cancel-group variant of shape 3: host-sized, it closes only.
void shape_own_quantity_oca_cancel_order_reports_its_close() {
    OwnQuantityOrder host(1.0, true);
    run_own_quantity_order(host, "own-quantity OCA cancel order");
    CHECK(near(host.fill.closed, 1.0) && near(host.fill.opened, 0.0));
    CHECK(near(host.fill.after, 0.0));
    check_reported_transaction(host.probe, host.fill);
}

// An OCA cancel-group order of 2 against the short of 1 still closes only the
// short: the reported quantity is the 1 its fill transacts, not the 2 asked.
void shape_own_quantity_oca_cancel_order_closes_at_most_the_short() {
    OwnQuantityOrder host(2.0, true);
    run_own_quantity_order(host, "larger own-quantity OCA cancel order");
    CHECK(near(host.fill.closed, 1.0) && near(host.fill.opened, 0.0));
    CHECK(near(host.fill.after, 0.0));
    check_reported_transaction(host.probe, host.fill);
}

// The same order behind a same-bar close: the position is short 1 and, on one
// bar, the script closes the short and then places the long strategy.order of
// its own quantity 1. The report is read in that callback, while the close is
// still pending. The close is a market order placed first, so it fills at the
// next open, ahead of the order; the order then fills from flat and opens a
// long of 1. The report must say what that fill does: not close-only, 1.
class OwnQuantityOrderBehindClose final : public pineforge::source::PineStrategyHost {
public:
    OwnQuantityOrderBehindClose() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    PendingProbe probe;
    BookedFill fill;
    double before_close = kNaN;  // position when the script closes it
    double at_probe = kNaN;      // position when the report is read
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false, kNaN, kNaN, 1.0);
        if (pine_bar_index() == 1) {
            before_close = live_position_size();
            strategy_close("S");
            strategy_order("O", true, 1.0, 95.0);
            at_probe = live_position_size();
            probe = probe_order(*this, "O", kOrderRow, 95.0);
        }
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "O" && fill.incarnation == 0)
            fill.record(event, live_position_size());
    }
};

void shape_own_quantity_order_behind_a_same_bar_close_opens() {
    OwnQuantityOrderBehindClose host;
    host.run(kShapeBars, 5);
    const auto& fill = host.fill;
    host.probe.print("own-quantity order behind a close", "O before the close fills");
    std::printf("  own-quantity order behind a close: O's fill closed %.17g, "
                "opened %.17g, position after %.17g, error '%s'\n",
                fill.closed, fill.opened, fill.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    // The shape was built: short 1 when the script closed it, and still short 1
    // when the report was read, before the close filled.
    CHECK(near(host.before_close, -1.0) && near(host.at_probe, -1.0));
    CHECK(host.probe.partition == PF_FILL_QTY_PARTITION_EXPLICIT);
    // The fill: the close filled first, so the order opens a long of 1 from flat.
    CHECK(near(fill.closed, 0.0) && near(fill.opened, 1.0));
    CHECK(near(fill.after, 1.0));
    check_reported_transaction(host.probe, fill);
}

enum class Command { Order, CancelGroup, Entry, CashOrder };
enum class NamedClose { None, Units, Percent, Full, HalfThenRest };

struct ReportCase {
    const char* name;
    Command command;
    double named, other; // starting lots; Other, if present, is older
    NamedClose close;
    double close_operand, own, default_value;
    // Fixture preconditions on the target event (magnitudes), not report answers.
    double closed, opened;
    double grid = 0.0;
};

struct CloseKey { std::uint64_t incarnation; std::string command; };

struct ReportSample {
    int matches = 0, rc = -1, partition = -2, close_only = -1;
    bool buy = false, peer = false, group_matches = true;
    double qty = kNaN, position = kNaN;
    std::uint64_t incarnation = 0, last_fill = 0;
    std::vector<CloseKey> pending_closes;
};

struct AppliedSample {
    std::uint64_t incarnation, ordinal;
    int bar;
    double price, closed, opened, before, after;
    std::string command;
};

void print_close_event(const char* name, const char* side, const AppliedSample& close) {
    std::printf("FILL %s %s __close__Named#%llu command=%s event=%llu bar=%d "
                "price=%.17g before=%.17g closed=%.17g opened=%.17g after=%.17g\n",
                name, side, static_cast<unsigned long long>(close.incarnation), close.command.c_str(),
                static_cast<unsigned long long>(close.ordinal), close.bar, close.price,
                close.before, close.closed, close.opened, close.after);
}

class PendingFillReplay : public source::PineStrategyHost {
public:
    PendingFillReplay(const ReportCase& row, bool buy, int pyramiding = 2,
                      bool recalculate = false, double distance = 5.0)
        : row(row), buy(buy), limit(100 + (buy ? -distance : distance)) {
        source::PineStrategyConfig config;
        config.default_qty_value = row.default_value;
        if (row.command == Command::CashOrder) config.default_qty_type = static_cast<int>(QtyType::CASH);
        config.pyramiding = pyramiding;
        config.calc_on_order_fills = recalculate;
        config.close_entries_rule_any = row.other > 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        qty_step_ = row.grid;
    }

    const ReportCase& row;
    const bool buy;
    const double limit;
    ReportSample placement, resting;
    std::vector<AppliedSample> closes, targets;
    bool named_lots_only = true, peer_filled = false, peer_left = false;

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            if (row.other > 0) strategy_entry("Other", !buy, kNaN, kNaN, row.other);
            else if (row.named > 0) strategy_entry("Named", !buy, kNaN, kNaN, row.named);
            break;
        case 1:
            if (row.other > 0) strategy_entry("Named", !buy, kNaN, kNaN, row.named);
            // A priced reversal can queue during placement. Read it on bar 2,
            // when it has its own published incarnation.
            if (row.command == Command::Entry) strategy_entry("Target", buy, limit, kNaN, row.own);
            break;
        case 2:
            switch (row.close) {
            case NamedClose::None: break;
            case NamedClose::Units: strategy_close("Named", "units", row.close_operand); break;
            case NamedClose::Percent:
                strategy_close("Named", "part", kNaN, row.close_operand); break;
            case NamedClose::HalfThenRest:
                strategy_close("Named", "part", kNaN, 50.0);
                [[fallthrough]];
            case NamedClose::Full: strategy_close("Named", "rest"); break;
            }
            if (row.command == Command::Order || row.command == Command::CashOrder)
                strategy_order("Target", buy, row.own, limit);
            if (row.command == Command::CancelGroup) {
                strategy_order("Target", buy, row.own, limit, kNaN, "pair", 1);
                strategy_order("Peer", buy, 1.0, buy ? 85.0 : 115.0, kNaN, "pair", 1);
            }
            capture(placement);
            break;
        case 3: capture(resting); break;
        case 4:
            for (int i = 0; i < pending_order_count(); ++i) {
                pf_pending_order_v1_t item{};
                CHECK(strategy_pending_order_get(this, i, &item, sizeof item) == 0);
                if (std::strcmp(item.id, "Peer") == 0) peer_left = true;
            }
            break;
        }
    }

protected:
    double position = 0.0;
    std::uint64_t last_fill = 0;

    void capture(ReportSample& out) {
        out.last_fill = last_fill;
        out.position = live_position_size();
        const int count = strategy_pending_orders_len(this);
        for (int i = 0; i < count; ++i) {
            pf_pending_order_v1_t item{};
            CHECK(strategy_pending_order_get(this, i, &item, sizeof item) == 0);
            if (std::strcmp(item.id, "__close__Named") == 0 && item.type == kExitRow)
                out.pending_closes.push_back({item.incarnation, item.comment});
            if (std::strcmp(item.id, "Peer") == 0 && item.oca_type == 1) out.peer = true;
            if (std::strcmp(item.id, "Target") != 0
                || item.type != (row.command == Command::Entry ? kEntryRow : kOrderRow)
                || item.limit_price != limit) continue;
            ++out.matches;
            out.incarnation = item.incarnation;
            out.buy = item.is_long != 0;
            out.group_matches &= item.oca_type == (row.command == Command::CancelGroup ? 1 : 0);
            out.rc = strategy_pending_order_fill_qty(this, i, limit, &out.qty,
                                                     &out.close_only, &out.partition);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        const AppliedSample fill{e.handle().incarnation, e.ordinal, e.interval_index(),
            e.resolved_price, e.closed_units, e.opened_units, position, live_position_size(),
            e.request().comment};
        position = fill.after;
        last_fill = e.ordinal;
        const auto& label = e.request().label;
        if (label == "Target") targets.push_back(fill);
        if (label == "Peer") peer_filled = true;
        if (label == "__close__Named") {
            closes.push_back(fill);
            named_lots_only &= e.closed_trade_count != 0;
            for (std::size_t i = 0; i < e.closed_trade_count; ++i)
                named_lots_only &= get_trade(static_cast<int>(e.first_trade_index + i)).entry_id == "Named";
        }
    }
};

// Each read names the same live incarnation. The report's quantity for a raw
// order covers both booked legs; an ordinary reversing entry reports its opening leg.
void compare_report(const ReportCase& row, bool buy, const ReportSample& s,
                    const AppliedSample& f, const char* phase) {
    const double opened = std::abs(f.opened); // sell openings are negative
    const double booked_qty = opened + (row.command == Command::Entry ? 0.0 : f.closed);
    // This matrix exercises positive report quantities. For an entry it
    // needs an opening leg; comparing a zero report with none would not
    // exercise its sizing rule.
    if (!std::isfinite(booked_qty) || booked_qty <= 0.0) {
        std::printf("NOT COMPARED %s %s phase=%s: booked qty=%.17g expected>0, "
                    "report qty=%.17g closed=%.17g opened=%.17g\n",
                    row.name, buy ? "buy" : "sell", phase, booked_qty, s.qty, f.closed, f.opened);
        CHECK(std::isfinite(booked_qty) && booked_qty > 0.0);
        return;
    }
    const auto field = [&](const char* name, double reported, double booked) {
        ++checks;
        if (reported != booked) ++failures;
        std::printf("%s %s %s phase=%s field=%s reported=%.17g actual=%.17g "
                    "Target#%llu after_event=%llu fill_event=%llu bar=%d "
                    "price=%.17g closed=%.17g opened=%.17g\n",
                    reported == booked ? "PASS" : "FAIL", row.name, buy ? "buy" : "sell",
                    phase, name, reported, booked, static_cast<unsigned long long>(f.incarnation),
                    static_cast<unsigned long long>(s.last_fill),
                    static_cast<unsigned long long>(f.ordinal), f.bar, f.price, f.closed, f.opened);
    };
    const int partition = row.command == Command::CashOrder ? PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT
        : std::isnan(row.own) ? PF_FILL_QTY_PARTITION_AT_FILL : PF_FILL_QTY_PARTITION_EXPLICIT;
    field("partition", s.partition, partition);
    field("side", s.buy, f.after > f.before);
    field("qty", s.qty, booked_qty);
    field("close_only", s.close_only, opened == 0.0);
    if (row.command == Command::CancelGroup) {
        // An OCA cancel order either reduces the opposite book or opens its own size.
        field("closed", s.close_only ? s.qty : 0.0, f.closed);
        field("opened", s.close_only ? 0.0 : (s.buy ? s.qty : -s.qty), f.opened);
    }
}

void compare_pending_fill(const ReportCase& row, bool buy) {
    const Bar bars[] = {
        mk_bar(10, 100, 100, 100, 100, 60'000), mk_bar(11, 100, 100, 100, 100, 60'000),
        mk_bar(12, 100, 100, 100, 100, 60'000), mk_bar(13, 100, 100, 100, 100, 60'000),
        mk_bar(14, 100, 106, 94, 100, 60'000), mk_bar(15, 100, 100, 100, 100, 60'000),
    };
    PendingFillReplay host(row, buy);
    host.run(bars, 6);
    const char* side = buy ? "buy" : "sell";
    const double held = (buy ? -1 : 1) * (row.named + row.other);
    const bool group = row.command == Command::CancelGroup;
    const auto& pre = host.placement;
    const auto& post = host.resting;
    const std::size_t count = row.close == NamedClose::None ? 0 :
                              row.close == NamedClose::HalfThenRest ? 2 : 1;
    bool reached = host.last_error().empty() && host.targets.size() == 1
        && pre.position == held && pre.matches == 1 && post.matches == 1 && pre.rc == 0 && post.rc == 0
        && pre.incarnation != 0 && pre.incarnation == post.incarnation
        && pre.group_matches && post.group_matches
        && pre.pending_closes.size() == count && host.closes.size() == count
        && post.pending_closes.empty() && host.named_lots_only && !host.peer_filled
        && pre.peer == group && post.peer == group;
    auto prior_position = held;
    auto prior_ordinal = pre.last_fill;
    for (std::size_t i = 0; i < host.closes.size(); ++i) {
        const auto& close = host.closes[i];
        const char* command = row.close == NamedClose::Units ? "units"
            : row.close == NamedClose::Percent || (row.close == NamedClose::HalfThenRest && i == 0)
            ? "part" : "rest";
        const bool identified = close.incarnation != 0
            && close.command == command && std::count_if(pre.pending_closes.begin(), pre.pending_closes.end(),
                [&](const CloseKey& key) { return key.incarnation == close.incarnation && key.command == command; }) == 1;
        print_close_event(row.name, side, close);
        const double expected = row.close == NamedClose::Units ? row.close_operand
            : row.close == NamedClose::Percent ? row.named * row.close_operand / 100.0
            : row.close == NamedClose::HalfThenRest ? row.named / 2.0 : row.named;
        reached &= identified && close.bar == 3 && close.price == 100 && close.ordinal > prior_ordinal
            && close.before == prior_position && close.closed == expected && close.opened == 0.0
            && close.after == prior_position + (buy ? expected : -expected);
        prior_ordinal = close.ordinal;
        prior_position = close.after;
    }
    reached &= post.last_fill == prior_ordinal && post.position == prior_position;
    if (host.targets.size() == 1) {
        const auto& f = host.targets.front();
        reached &= f.incarnation == pre.incarnation && f.ordinal > post.last_fill
            && f.bar == 4 && f.price == host.limit && f.before == post.position
            && f.closed == row.closed && f.opened == (buy ? row.opened : -row.opened)
            && std::abs(f.after - f.before) == f.closed + std::abs(f.opened)
            && f.after != f.before && host.live_position_size() == f.after;
        if (group) reached &= host.peer_left == (f.closed + std::abs(f.opened) < row.own);
    }
    if (!reached) {
        std::printf("NOT COMPARED %s %s: replay did not reach its expected events; "
                    "target=%zu expected=1, close=%zu expected=%zu, pre/post rc=%d/%d expected=0/0, "
                    "inc=%llu/%llu pos=%.17g/%.17g error='%s'\n",
                    row.name, side, host.targets.size(), host.closes.size(), count, pre.rc, post.rc,
                    static_cast<unsigned long long>(pre.incarnation),
                    static_cast<unsigned long long>(post.incarnation),
                    pre.position, post.position, host.last_error().c_str());
        CHECK(reached);
        return;
    }
    const auto& f = host.targets.front();
    compare_report(row, buy, pre, f, count ? "before-close" : "no-close");
    compare_report(row, buy, post, f, count ? "after-close" : "still-resting");
}

void pending_reports_match_later_applied_events() {
    using C = Command;
    using N = NamedClose;
    const ReportCase rows[] = {
        // name, command, Named, Other, close, operand, own, default, booked close/open
        {"oca-partial", C::CancelGroup, 4, 0, N::Units, 1, 4, 1, 3, 0},
        {"oca-full", C::CancelGroup, 4, 0, N::Full, kNaN, 4, 1, 0, 4},
        {"oca-full-smaller", C::CancelGroup, 4, 0, N::Full, kNaN, 2, 1, 0, 2},
        {"plain-partial", C::Order, 4, 0, N::Units, 1, 3, 1, 3, 0},
        {"plain-excess", C::Order, 4, 0, N::Units, 1, 5, 1, 3, 2},
        {"plain-grid", C::Order, 4, 0, N::Units, 1, 3.75, 1, 3, 0, 1},
        {"named-half", C::CancelGroup, 2, 3, N::Percent, 50, 5, 1, 4, 0},
        {"named-half-varied", C::CancelGroup, 4, 1, N::Percent, 50, 5, 1, 3, 0},
        {"named-units", C::CancelGroup, 2, 3, N::Units, 0.5, 5, 1, 4.5, 0},
        {"named-all", C::CancelGroup, 2, 3, N::Full, kNaN, 5, 1, 3, 0},
        {"named-half-rest", C::CancelGroup, 2, 3, N::HalfThenRest, kNaN, 5, 1, 3, 0},
        {"default-capped", C::Order, 2, 0, N::None, kNaN, kNaN, 5, 2, 0},
        {"default-small", C::Order, 2, 0, N::None, kNaN, kNaN, 1, 1, 0},
        {"default-full", C::Order, 2, 0, N::Full, kNaN, kNaN, 5, 0, 5},
        {"cash-frozen", C::CashOrder, 10, 0, N::None, kNaN, kNaN, 500, 5, 0},
        {"cash-frozen-varied", C::CashOrder, 10, 0, N::None, kNaN, kNaN, 250, 2.5, 0},
        {"oca-no-close", C::CancelGroup, 4, 0, N::None, kNaN, 4, 1, 4, 0},
        {"entry-flat", C::Entry, 0, 0, N::None, kNaN, 2, 1, 0, 2},
        {"entry-reversal", C::Entry, 4, 0, N::None, kNaN, 2, 1, 4, 2},
    };
    for (const auto& row : rows)
        for (bool buy : {true, false}) compare_pending_fill(row, buy);
}

enum class CloseTiming { Pending, Immediate, AfterOrder, Fill, FillOnFinerInput };

bool placed_on_fill(CloseTiming timing) {
    return timing == CloseTiming::Fill || timing == CloseTiming::FillOnFinerInput;
}

struct CloseSchedule {
    ReportCase order;
    CloseTiming timing;
    double next_open = 100, second = kNaN;
};

class CloseTimingReplay final : public PendingFillReplay {
public:
    explicit CloseTimingReplay(const CloseSchedule& s)
        : PendingFillReplay(s.order, true, 1, placed_on_fill(s.timing),
                            placed_on_fill(s.timing) ? 10 : 5), timing(s.timing), second(s.second) {}

    void on_source_bar(const Bar&) override {
        if (placed_on_fill(timing)) {
            if (!seeded) {
                seeded = true;
                strategy_entry("Named", false, kNaN, kNaN, row.named);
                strategy_order("Trigger", true, 0.25, 97.0);
            } else if (adapter_.fixture_coof_recalc_active()) {
                if (trigger_fill == last_fill && trigger_fill != 0)
                    strategy_order("Waypoint", false, 0.25);
                if (waypoint_fill == last_fill && waypoint_fill != 0 && !placed)
                    place();
            }
        } else if (pine_bar_index() == 0) {
            strategy_entry("Named", false, kNaN, kNaN, row.named);
        } else if (pine_bar_index() == 1) {
            place();
        }
    }

    std::uint64_t trigger_fill = 0, waypoint_fill = 0;
    bool path_fills = true;

private:
    CloseTiming timing;
    double second;
    bool seeded = false, placed = false;

    void place() {
        placed = true;
        if (timing != CloseTiming::AfterOrder) {
            strategy_close("Named", "first", row.close_operand, kNaN, timing == CloseTiming::Immediate);
            if (std::isfinite(second)) strategy_close("Named", "second", second);
        }
        strategy_order("Target", buy, row.own, limit, kNaN, "pair", 1);
        if (timing == CloseTiming::AfterOrder) strategy_close("Named", "later");
        capture(placement);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext& context) override {
        PendingFillReplay::on_native_applied_event(e, context);
        const auto& id = e.request().label;
        if (id == "Trigger") {
            path_fills &= !trigger_fill && e.interval_index() == 2 && e.closed_units == 0.25;
            trigger_fill = e.ordinal;
        } else if (id == "Waypoint") {
            path_fills &= !waypoint_fill && e.interval_index() == 2 && e.opened_units == -0.25;
            waypoint_fill = e.ordinal;
            if (timing == CloseTiming::FillOnFinerInput) {
                // The scheduler keeps 30-second inputs. The next input can still
                // be in this chart minute, so it cannot supply the next chart open.
                const int input = e.cursor.point.input_interval_index;
                path_fills &= !scheduler_.retained_input_is_chart() && !scheduler_.bar_magnifier_enabled()
                    && input >= 0 && static_cast<std::size_t>(input) + 1 < scheduler_.retained_input().size()
                    && !scheduler_.next_source_bar(input);
            }
        } else if (id == "__close__Named" && targets.empty()
                   && closes.size() == (std::isfinite(second) ? 2U : 1U)) {
            if (timing == CloseTiming::FillOnFinerInput)
                path_fills &= e.cursor.point.path_phase == NativePathPhase::Open;
            capture(resting);
        }
    }
};

void compare_close_timing(const CloseSchedule& s) {
    const bool from_fill = placed_on_fill(s.timing);
    const bool immediate = s.timing == CloseTiming::Immediate;
    const bool later = s.timing == CloseTiming::AfterOrder;
    const bool two = std::isfinite(s.second);
    CloseTimingReplay host(s);
    const bool at_open = s.next_open <= host.limit;
    Bar bars[] = {
        mk_bar(10, 100, 100, 100, 100, 60'000), mk_bar(11, 100, 100, 100, 100, 60'000),
        mk_bar(12, 100, 100, 100, 100, 60'000), mk_bar(13, 100, 100, 94, 95, 60'000),
        mk_bar(14, 100, 100, 89, 90, 60'000), mk_bar(15, 90, 90, 90, 90, 60'000),
    };
    const bool same_bar = s.timing == CloseTiming::Pending && !two;
    if (from_fill) bars[2] = mk_bar(12, 100, 101, 94, 100, 60'000);
    const int next = from_fill ? 3 : 2;
    bars[next] = mk_bar(10 + next, s.next_open, s.next_open, same_bar ? 94 : s.next_open,
                        same_bar ? 95 : s.next_open, 60'000);
    if (s.timing == CloseTiming::FillOnFinerInput) {
        std::vector<Bar> input;
        for (const Bar& b : bars) {
            input.push_back({b.open, b.high, b.open, b.open, b.volume / 2, b.timestamp});
            input.push_back({b.open, std::max(b.open, b.close), b.low, b.close,
                             b.volume / 2, b.timestamp + 30'000});
        }
        host.run(input.data(), static_cast<int>(input.size()), "30S", "1", false);
    } else {
        host.run(bars, 6);
    }
    const auto& row = s.order;
    const auto& pre = host.placement;
    const auto& post = host.resting;
    const std::size_t nclose = later ? 0 : two ? 2 : 1;
    bool reached = host.last_error().empty() && pre.matches == 1 && pre.rc == 0 && pre.group_matches
        && pre.incarnation != 0 && host.targets.size() == 1 && host.closes.size() == nclose
        && pre.position == (immediate ? row.close_operand - row.named : -row.named)
        && pre.pending_closes.size() == (immediate ? 0U : two ? 2U : 1U)
        && host.path_fills && (!from_fill || (host.trigger_fill > 0
            && host.waypoint_fill > host.trigger_fill && pre.last_fill == host.waypoint_fill));
    for (std::size_t i = 0; i < pre.pending_closes.size(); ++i) {
        const auto& key = pre.pending_closes[i];
        reached &= key.command == (later ? "later" : i == 0 ? "first" : "second")
            && (key.incarnation == 0) == (later || from_fill);
    }
    double position = -row.named;
    auto ordinal = pre.last_fill;
    for (std::size_t i = 0; i < host.closes.size(); ++i) {
        const auto& c = host.closes[i];
        print_close_event(row.name, "buy", c);
        const double units = i == 0 ? row.close_operand : s.second;
        const bool after_target = from_fill && at_open;
        if (after_target && host.targets.size() == 1) {
            position = host.targets.front().after;
            ordinal = host.targets.front().ordinal;
        }
        reached &= c.incarnation != 0 && c.incarnation != pre.incarnation && c.ordinal > ordinal
            && c.command == (i == 0 ? "first" : "second") && c.closed == std::min(units, -position)
            && c.opened == 0 && c.before == position && c.bar == (immediate ? 1 : next)
            && c.price == (immediate ? 100 : s.next_open);
        if (!immediate && !from_fill)
            reached &= i < pre.pending_closes.size() && pre.pending_closes[i].incarnation == c.incarnation;
        position = c.after;
        ordinal = c.ordinal;
    }
    if (host.targets.size() == 1) {
        const auto& f = host.targets.front();
        reached &= f.incarnation == pre.incarnation && f.ordinal > pre.last_fill
            && f.bar == (at_open || same_bar ? next : next + 1)
            && f.price == (at_open ? s.next_open : host.limit)
            && f.closed == row.closed && f.opened == row.opened
            && f.closed + f.opened > 0 && f.after - f.before == f.closed + f.opened;
        if (at_open) {
            reached &= f.before == -row.named && post.matches == 0;
        } else {
            reached &= post.matches == 1 && post.rc == 0 && post.group_matches && post.incarnation == f.incarnation
                && post.pending_closes.empty() && post.last_fill == ordinal && f.ordinal > ordinal
                && post.position == position && f.before == position;
        }
    }
    if (!reached) {
        std::printf("NOT COMPARED %s buy: replay did not reach its expected events; "
                    "target=%zu expected=1, closes=%zu expected=%zu, pending=%zu expected=%u, "
                    "pre/post rc=%d/%d pos=%.17g/%.17g error='%s'\n",
                    row.name, host.targets.size(), host.closes.size(), nclose,
                    pre.pending_closes.size(), immediate ? 0U : two ? 2U : 1U,
                    pre.rc, post.rc, pre.position, post.position,
                    host.last_error().c_str());
        CHECK(reached);
        return;
    }
    const auto& f = host.targets.front();
    compare_report(row, true, pre, f, immediate ? "immediate-call" : at_open ? "order-first" : "before-close");
    if (!at_open) compare_report(row, true, post, f, "after-close");
}

void pending_reports_at_the_close_boundary() {
    constexpr double half = 1.0 - 5e-11, twice = 1.0 - 2e-10;
    using T = CloseTiming;
    const auto order = [](const char* name, double close, double own, double closed, double opened) {
        return ReportCase{name, Command::CancelGroup, 1, 0, NamedClose::Units, close, own, 1, closed, opened};
    };
    const CloseSchedule rows[] = {
        {order("fill-queued-close", 0.5, 0.75, 0.5, 0), T::Fill},
        {order("fill-queued-close-finer-input", 0.5, 0.75, 0.5, 0), T::FillOnFinerInput, 102},
        {order("open-before-fill-queued-close", 0.5, 0.75, 0.75, 0), T::Fill, 88},
        // The later close is staged when we read Target. Deducting it
        // incorrectly would predict a buy of 2 from flat instead of a
        // close of 1, so both report fields distinguish the order.
        {order("order-before-staged-close", kNaN, 2, 1, 0), T::AfterOrder, 94},
        {order("decimal-closes", 0.7, 0.5, 0, 0.5), T::Pending, 100, 0.3},
        {order("pending-half-tolerance", half, 1, 0, 1), T::Pending},
        {order("pending-twice-tolerance", twice, 1, 1 - twice, 0), T::Pending},
        {order("immediate-half-tolerance", half, 1, 0, 1), T::Immediate},
        {order("immediate-half-position", 0.5, 1, 0.5, 0), T::Immediate},
    };
    for (const auto& s : rows) compare_close_timing(s);
}

}  // namespace

int main() {
    std::printf("-- a default entry's fill-quantity probe answers its booked quantity\n");
    a_default_entry_probe_answers_its_booked_quantity();
    std::printf("-- the money band's affordable price is not the kernel conversion (SZ10)\n");
    the_money_band_price_is_not_the_kernel_conversion();
    std::printf("-- a priced entry after a same-bar opposite market reverses; without one it closes only\n");
    test_same_bar_predecessor(true);
    // Control: the same target as test_prior_cycle_close_only
    // (test_live_order_derived.cpp), kept here as the replay's other branch.
    test_same_bar_predecessor(false);
    std::printf("-- a short seed's final Short reports what its fill reopens\n");
    test_short_seed_replay(QtyType::FIXED);
    test_short_seed_replay(QtyType::PERCENT_OF_EQUITY);
    std::printf("-- the probe reports the fill's modelled shapes\n");
    shape_close_then_stop_reports_the_fills_transaction();
    shape_frozen_reversal_reports_its_close();
    shape_host_sized_order_reports_close_opposite();
    shape_queued_row_is_probed_on_its_flush_side();
    shape_priced_replacement_of_a_market_entry_closes_only();
    shape_sequential_pair_member_is_not_close_only();
    shape_direction_gated_entry_closes_only();
    std::printf("-- compare reports with booked transactions for the stop and own-quantity orders\n");
    shape_close_short_then_stop_reports_the_fills_transaction();
    shape_own_quantity_order_reports_its_close();
    shape_own_quantity_order_larger_than_the_short_opens_the_remainder();
    shape_own_quantity_oca_cancel_order_reports_its_close();
    shape_own_quantity_oca_cancel_order_closes_at_most_the_short();
    shape_own_quantity_order_behind_a_same_bar_close_opens();
    pending_reports_match_later_applied_events();
    pending_reports_at_the_close_boundary();
    std::printf("R5 B-ADAPTER fill-quantity probe: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
