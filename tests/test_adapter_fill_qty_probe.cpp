// Derived, not measured: compare the pending order's quantity and close-only status with its own fill.
// Track the same order across intervening closes, replacements and additions.
// The quantity comparison includes the fee reserve and lot step. The price
// budget for admission is a separate calculation, tested at a decimal tie.
/*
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
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/native_order.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_action.hpp>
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
        margin_long_ = 0.0;
        margin_short_ = 0.0;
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
    // A cash STOP entry is sized at its slipped fill as well.
    // Recorded on TradingView (2026-12-13), our own script: a cash size is fixed at the call at the price the order would get.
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
        // Both cash and equity budgets are converted when the order is placed.
        CHECK(probe.partition == PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT);
        CHECK(probe.close_only == 0);
        CHECK(booked > 0.0);
        CHECK(probe.rows().empty());
        CHECK(bits(probe.probed) == bits(booked));
        // Derived, not measured: 50000 / 101.02 floored to thousandths, with either commission.
        if (row.stop) CHECK(booked == 494.951);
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
        order_action::money_round(order_action::money_round(equity) / lots);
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
    // expectation corrected: 10000 -> 9999.99999996, because the money is not rounded before it is
    // divided (docs/design/native-feature-parity.md, SZ10a, and 1.16.0).
    CHECK(*kernel_lots == 999'999'999'996 * 1e-8);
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

class PendingHost : public source::PineStrategyHost {
public:
    std::uint64_t place_at(int index) const {
        std::uint64_t place = 0;
        link_.standing_orders([&](const auto& row) {
            if (index-- != 0) return true;
            place = row.place;
            return false;
        });
        return place;
    }
};

PendingProbe probe_order(const PendingHost& host, const char* id,
                         std::int32_t type, double price) {
    PendingProbe probe;
    pf_pending_order_v1_t row{};
    for (int i = 0; i < host.pending_order_count(); ++i) {
        if (host.observe_pending_copy_v1(i, &row) != 0 || row.type != type
            || std::strcmp(row.id, id) != 0) continue;
        probe.index = i;
        probe.incarnation = host.place_at(i);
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

class SameBarPredecessor final : public PendingHost {
public:
    explicit SameBarPredecessor(bool market_first) : market_first_(market_first) {
        set_syminfo_mintick(0.01);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        if (market_first_) strategy_entry("L", true, kNaN, kNaN, 1.0);
        strategy_entry("S", false, kNaN, 95.0);
        if (!market_first_) strategy_entry("L", true, kNaN, kNaN, 1.0);
        market = probe_order(*this, "L", kEntryRow, 100).incarnation;
    }
    std::uint64_t filled_s = 0;  // the S row's incarnation at its fill
    std::uint64_t market = 0;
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
    // Derived, not measured: the pending order and its fill must have the same identity.
    CHECK(f.filled_s != 0 && stop.incarnation == f.filled_s);
    CHECK(p.market != 0 && p.market != stop.incarnation && (p.market < stop.incarnation) == market_first);
    CHECK(near(before, 1.0) && closed > 0.0 && near(closed, before));
    CHECK(after <= 0.0);
    CHECK(stop.close_only == (after == 0.0 ? 1 : 0));
    // was engine-only; per #1374 the stop reports only the units left to open.
    CHECK(near(stop.qty, -after));
}

// Derived, not measured: both long lots become visible at the next open,
// after the order closing the initial short fills.
class ShortSeedReplay final : public PendingHost {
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
            strategy_close("Long", {}, kNaN, kNaN, false, 1);
            strategy_close("Short", {}, kNaN, kNaN, false, 2);
        }
    }
    PendingProbe at_final_short;
    double before_final = kNaN;
    double average_before_final = kNaN;
    std::uint64_t filled_short = 0;
    double opened_short = kNaN, closed_long = kNaN;

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.interval_index() != 2) return;
        if (event.request().label == "Close entry(s) order strategy.close_1") {
            before_final = live_position_size();
            average_before_final = position_avg_price();
            at_final_short = probe_order(*this, "Short", kEntryRow, event.resolved_price);
        } else if (event.request().label == "Short") {
            filled_short = event.handle().incarnation;
            opened_short = event.opened_units;
            closed_long = event.closed_units;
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
    const auto materialize = probe_order(p, "Close entry(s) order strategy.close_1", kExitRow, price);
    f.run(bars, 3);
    const auto& final_short = f.at_final_short;
    const double seed = closed_lot_qty(f, "Short", "Long", false, 1, price);
    const double first = closed_lot_qty(f, "Long", "Short", true, 2, price);
    // derived: the shown name of a close-opened lot
    const double second = closed_lot_qty(f, "Close entry(s) order Short", "Short", true, 2, price);
    const double after = f.live_position_size();
    const char* shape = fixed ? "fixed short seed" : "percent short seed";
    long_entry.print(shape, "Long queued");
    queued_short.print(shape, "Short queued");
    materialize.print(shape, "__close__Short queued");
    final_short.print(shape, "Short after Close entry(s) order strategy.close_0");
    std::fprintf(stderr, "%s fill: expected_open=%.17g seed=%.17g Long=%.17g Close entry(s) order strategy.close_0=%.17g "
                 "position_before_Short=%.17g avg_price=%.17g position_after_Short=%.17g "
                 "Short_incarnation=%llu probe_error='%s' fill_error='%s'\n", shape, price,
                 seed, first, second, f.before_final, f.average_before_final, after,
                 static_cast<unsigned long long>(f.filled_short), p.last_error().c_str(), f.last_error().c_str());

    // Derived, not measured: both long lots must be open before the final sell.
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
    // 1.16.0 prints here "Short after __close__Short: index=0 rc=0 qty=0 close_only=1" for the fixed size, and
    // "index=0 rc=0 qty=122.22222222222217 close_only=0" for the share of equity.
    // expectation corrected: absent -> waiting, because the program hears of that close before Short has its turn.
    CHECK(final_short.index == 0 && final_short.rc == 0);
    CHECK(final_short.close_only == (after == 0.0 ? 1 : 0) && near(final_short.qty, -after));
    CHECK(final_short.partition == PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT);
    CHECK(f.filled_short != 0 && queued_short.incarnation == f.filled_short
          && final_short.incarnation == f.filled_short);
    // The C header reports the "units left to open after covering the opposite balance". The order page
    // says "The buys fill, one after the other, then the sells.", so Short meets first + second.
    // expectation corrected: first + second - after -> -after, because both long lots open before it.
    CHECK(queued_short.close_only == (after == 0.0 ? 1 : 0) && near(queued_short.qty, -after));
    // Read the partition while queued and the actual split from that sell's journal event.
    CHECK(after <= 0.0 && near(-after, first - second));
    CHECK(queued_short.partition == PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT);
    CHECK(near(f.closed_long, first + second) && near(f.opened_short, after));
    CHECK((f.opened_short == 0.0) == (after == 0.0));
    if (fixed) {
        CHECK(near(first, seed) && near(after, 0.0));
    } else {
        CHECK(first > seed && after < 0.0);
    }
}

// Derived, not measured: the close-only answer must match the position
// after the pending order fills. Query the order after the preceding
// fill has changed the position. Bars start at a nonzero timestamp so
// the placement time is distinct from its default value of zero.

struct ShapeRecord {
    PendingProbe probe;
    double after = kNaN;    // position right after the row fills
    std::uint64_t filled = 0;
};

class ShapeReplay : public PendingHost {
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

// Derived, not measured: the queued sell reverses the long even when
// queried before submission. The queued copy has no recorded side yet;
// submission records the live position before the sell fills.

class QueuedReversal final : public PendingHost {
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
    // Derived from rule 5 (machine play); no TradingView reading; probe row.
    CHECK(host.probe.index >= 0 && host.probe.rc == 0 && host.probe.incarnation == host.filled);
    // Long 1 when S is queued; nothing fills before S (bar 13 low 94 crosses
    // 95). The flush stamps the live LONG side, so S's fill reverses: short 1.
    CHECK(near(host.before, 1.0));
    CHECK(host.filled != 0 && near(host.after, -1.0));
    CHECK(host.probe.close_only == 0);
}

// Recorded on TradingView in December 2026: a market sell, the same id again as
// a sell limit of two units, then a market buy of one. The buy still counts the
// replaced sell and buys two units. The limit closes both and opens nothing.
// expectation corrected: one entry per side -> two, because at one the recorded
// limit call is refused and the id is left without an order. The recording fills
// on the close; here the orders fill at the next open.
// The commission lets the first market order reach the book before the replacement.
class ReplacedMarketThenOpposite final : public ShapeReplay {
public:
    std::uint64_t market_place = 0;
    ReplacedMarketThenOpposite() : ShapeReplay("L", "X", kEntryRow, 2) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.commission_value = 0.01;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("X", false, kNaN, kNaN, 1.0);
        market_place = probe_order(*this, "X", kEntryRow, 100).incarnation;
        strategy_entry("X", false, 105.0, kNaN, 2.0);
        strategy_entry("L", true, kNaN, kNaN, 1.0);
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
    r.probe.print("replaced market", "X after L");
    std::printf("  replaced market: X position after its fill %.17g, error '%s'\n",
                r.after, host.last_error().c_str());
    CHECK(host.last_error().empty());
    CHECK(r.probe.index >= 0 && r.probe.rc == 0 && r.filled == r.probe.incarnation);
    // The pending limit must replace the earlier market order.
    // Rule 5d. expectation corrected: same place -> later place, because the first price changes the order kind.
    CHECK(r.probe.index >= 0 && host.market_place != 0 && r.probe.incarnation > host.market_place);
    CHECK(near(r.after, 0.0));
    CHECK(r.probe.close_only == 1);
}

// Derived, not measured: the later buy raises the long to two, so the two-unit sell closes both lots and opens nothing.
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
    // The two-unit sale exhausts the two longs and opens nothing.
    CHECK(near(r.probe.qty, 0.0));
}

// Derived, not measured: the first of two bracketed buys closes the 50-unit short and opens 200 long.
class SequentialPair final : public PendingHost {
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
    // Compare the pending-order estimate with that same order's fill.
    CHECK(r.probe.index >= 0 && r.probe.rc == 0 && r.probe.incarnation != 0
          && r.filled == r.probe.incarnation);
    // Derived from the rule: the first buy's size includes the 50 it closes as well as its own size; the old value had no TradingView reading.
    CHECK(near(r.after, 200.0));
    CHECK(r.probe.close_only == 0);
}

// Derived, not measured: when only longs are allowed, the sell stop can close the long but cannot open a short.
class DirectionGated final : public PendingHost {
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

// Derived, not measured: compare each report with the units closed, the units opened and the resulting position.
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
    CHECK(near(probe.qty, opened));
}

// Derived, not measured: after the first short closes, the one-unit buy stop closes a new half-unit short and opens half long.
class CloseShortThenStop final : public PendingHost {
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

// Derived, not measured: a buy with an explicit quantity spends one unit closing the short before it opens a long.
class OwnQuantityOrder final : public PendingHost {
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

// Derived, not measured: a buy equal to the short closes it and leaves the position flat.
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

// Derived, not measured: the one-unit buy in the cancel group also closes only the short.
void shape_own_quantity_oca_cancel_order_reports_its_close() {
    OwnQuantityOrder host(1.0, true);
    run_own_quantity_order(host, "own-quantity OCA cancel order");
    CHECK(near(host.fill.closed, 1.0) && near(host.fill.opened, 0.0));
    CHECK(near(host.fill.after, 0.0));
    check_reported_transaction(host.probe, host.fill);
}

// Derived, not measured: the two-unit buy closes the one-unit short
// and opens the remaining unit long.
void shape_own_quantity_oca_cancel_order_crosses_the_short() {
    OwnQuantityOrder host(2.0, true);
    run_own_quantity_order(host, "larger own-quantity OCA cancel order");
    CHECK(near(host.fill.closed, 1.0) && near(host.fill.opened, 1.0));
    CHECK(near(host.fill.after, 1.0));
    check_reported_transaction(host.probe, host.fill);
}

// The same order behind a same-bar close: the position is short 1 and, on one
// bar, the script closes the short and then places the long strategy.order of
// its own quantity 1. The report is read in that callback, while the close is
// still pending. The close is a market order placed first, so it fills at the
// next open, ahead of the order; the order then fills from flat and opens a
// long of 1. The report must say what that fill does: not close-only, 1.
class OwnQuantityOrderBehindClose final : public PendingHost {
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

// A waiting market order named Turn is asked in the calculation that sends it
// and again before the next open. The C header promises the "units left to open
// after covering the opposite balance"; both answers must be what the fill opens.
// Recorded on TradingView (2026-12-13, the replay in test_close_first_fill_qty.cpp):
// behind a full close of 5 an entry of 3 trades 3, closes nothing and opens 3.
// The other rows are derived, with the arithmetic beside them.
struct MarketTurn {
    using Host = source::PineStrategyHost;
    const char* name;
    double held;            // against Turn's side; 0 starts flat
    double closed, opened;  // what Turn's fill does
    void (*calls)(Host& host, bool buy);
    std::int32_t type = kEntryRow;
    int pyramiding = 1;
    bool any = false;
    bool sell_only = false;
};

class MarketTurnReplay final : public PendingHost {
public:
    MarketTurnReplay(const MarketTurn& row, bool buy) : row_(row), buy_(buy) {
        source::PineStrategyConfig config;
        config.pyramiding = row.pyramiding;
        config.close_entries_rule_any = row.any;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    PendingProbe at_call;
    BookedFill fill;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0 && row_.held > 0)
            strategy_entry("Held", !buy_, kNaN, kNaN, row_.held);
        if (pine_bar_index() != 1) return;
        row_.calls(*this, buy_);
        at_call = probe_order(*this, "Turn", row_.type, 100.0);
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "Turn" && fill.incarnation == 0)
            fill.record(event, live_position_size());
    }

private:
    MarketTurn row_;
    bool buy_;
};

void a_market_order_reports_the_position_it_meets() {
    using Host = MarketTurn::Host;
    const MarketTurn rows[] = {
        // The close takes the 1 held, so the entry meets 0 and opens its own 1.
        {"close, entry", 1, 0, 1, [](Host& host, bool buy) {
            host.strategy_close("Held");
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
        }},
        {"close_all, entry", 1, 0, 1, [](Host& host, bool buy) {
            host.strategy_close_all();
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
        }},
        // The entry covers the 1 held and opens its own 1. The close finds nothing left.
        {"entry, close", 1, 1, 1, [](Host& host, bool buy) {
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
            host.strategy_close("Held");
        }},
        // 2 held - 2 closed = 0 left to cover, so all 3 open.
        {"close, order", 2, 0, 3, [](Host& host, bool buy) {
            host.strategy_close("Held");
            host.strategy_order("Turn", buy, 3);
        }, kOrderRow},
        // First covers the 1 held and opens 1 on Turn's side. Turn adds its own 1.
        {"reversal, second entry", 1, 0, 1, [](Host& host, bool buy) {
            host.strategy_entry("First", buy, kNaN, kNaN, 1);
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
        }, kEntryRow, 2},
        // 4 held - 1 closed = 3 left to cover, and the entry opens its own 2.
        {"part closed, entry", 4, 3, 2, [](Host& host, bool buy) {
            host.strategy_close("Held", "", 1);
            host.strategy_entry("Turn", buy, kNaN, kNaN, 2);
        }},
        // The close names no lot, so the entry still covers the 1 held.
        {"close of no lot, entry", 1, 1, 1, [](Host& host, bool buy) {
            host.strategy_close("Nobody");
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
        }},
        // The limit and the stop stand 10 away. Neither has traded at the open of 100.
        {"priced exit, entry", 1, 1, 1, [](Host& host, bool buy) {
            host.strategy_exit("Exit", "Held", buy ? 90 : 110, buy ? 110 : 90);
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
        }},
        // The cancellation puts the 1 held back into the book, so the entry is sized
        // 1 + 1 = 2. The close still trades first, and both open.
        {"close, cancel, entry", 1, 0, 2, [](Host& host, bool buy) {
            host.strategy_exit("Exit", "Held", buy ? 90 : 110, buy ? 110 : 90);
            host.strategy_close("Held");
            host.strategy_cancel("Exit");
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
        }},
        // Under ANY the close is an exit of the lot instead of an order in the queue.
        {"close under ANY, entry", 1, 0, 1, [](Host& host, bool buy) {
            host.strategy_close("Held");
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
        }, kEntryRow, 1, true},
        // In the same recording, with a long held: closes called again after the entry
        // leave no close any units, so the entry's 3 only reduce the 5 held.
        {"closes again under ANY, entry", 5, 3, 0, [](Host& host, bool buy) {
            host.strategy_close_all();
            host.strategy_entry("Turn", buy, kNaN, kNaN, 3);
            host.strategy_close("Held", "", kNaN, kNaN, false, 1);
            host.strategy_close("Held", "", kNaN, kNaN, false, 2);
        }, kEntryRow, 1, true},
        // The order spends the lot in the book and puts the close to sleep. Only the
        // order trades before the entry: 2 held - 1 = 1, which the entry's 1 covers.
        {"close asleep under ANY, entry", 2, 1, 0, [](Host& host, bool buy) {
            host.strategy_close("Held", "", 1);
            host.strategy_order("Order", buy, 1);
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
        }, kEntryRow, 1, true},
        // "The buys fill, one after the other, then the sells." (docs/order-machine.md)
        // Buy is called second and goes first: it covers Turn's 1 in the book and is
        // sized 1 + 1 = 2. Turn's 1 then only reduces those 2.
        {"sell, then a buy", 0, 1, 0, [](Host& host, bool buy) {
            host.strategy_entry("Turn", buy, kNaN, kNaN, 1);
            host.strategy_entry("Buy", !buy, kNaN, kNaN, 1);
        }, kEntryRow, 1, false, true},
    };
    for (const auto& row : rows) {
        for (const bool buy : {true, false}) {
            if (buy && row.sell_only) continue;
            // One run ends while Turn still waits. The other goes on to the open.
            MarketTurnReplay waiting(row, buy), filled(row, buy);
            waiting.run(kShapeBars, 2);
            const auto before_open = probe_order(waiting, "Turn", row.type, 100.0);
            filled.run(kShapeBars, 3);
            const auto& fill = filled.fill;
            const std::string shape = std::string(row.name) + (buy ? "/buy" : "/sell");
            filled.at_call.print(shape.c_str(), "Turn at its call");
            before_open.print(shape.c_str(), "Turn before the open");
            std::fprintf(stderr, "%s fill: closed %.17g, opened %.17g, position after %.17g, errors '%s' '%s'\n",
                         shape.c_str(), fill.closed, fill.opened, fill.after,
                         waiting.last_error().c_str(), filled.last_error().c_str());
            CHECK(waiting.last_error().empty() && filled.last_error().empty());
            CHECK(near(fill.closed, row.closed) && near(std::abs(fill.opened), row.opened));
            check_reported_transaction(filled.at_call, fill);
            check_reported_transaction(before_open, fill);
        }
    }
}

// With calc_on_order_fills the calculation after Held's fill closes the 1 held
// and enters the other way. The next one, on the same bar, finds that entry's 1
// and turns it back. Each close trades first, so each entry opens its own 1.
class TwoTurnsOnOneBar final : public PendingHost {
public:
    explicit TwoTurnsOnOneBar(bool buy) : buy_(buy) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    PendingProbe probes[2];
    BookedFill fills[2];
    int asked = 0;
    void on_source_bar(const Bar&) override {
        if (!adapter_.fixture_coof_recalc_active()) {
            if (pine_bar_index() == 0) strategy_entry(kIds[0], !buy_);
        } else if (pine_bar_index() == 1 && asked < 2) {
            strategy_close(kIds[asked]);
            strategy_entry(kIds[asked + 1], asked == 0 ? buy_ : !buy_);
            probes[asked] = probe_order(*this, kIds[asked + 1], kEntryRow, 100.0);
            ++asked;
        }
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        for (int i : {0, 1})
            if (event.request().label == kIds[i + 1] && fills[i].incarnation == 0)
                fills[i].record(event, live_position_size());
    }

private:
    static constexpr const char* kIds[] = {"Held", "First", "Second"};
    bool buy_;
};

void each_question_on_a_bar_is_answered_as_of_its_moment() {
    const Bar bars[] = {
        mk_bar(10, 100, 100, 100, 100, 60'000),
        mk_bar(11, 100, 102, 98, 100, 60'000),
        mk_bar(12, 100, 100, 100, 100, 60'000),
    };
    for (const bool buy : {true, false}) {
        TwoTurnsOnOneBar host(buy);
        host.run(bars, 3);
        std::fprintf(stderr, "two turns on one bar%s: asked %d, error '%s'\n",
                     buy ? "/buy" : "/sell", host.asked, host.last_error().c_str());
        CHECK(host.last_error().empty() && host.asked == 2);
        for (int i : {0, 1}) {
            host.probes[i].print("two turns on one bar", i == 0 ? "First" : "Second");
            CHECK(near(host.fills[i].closed, 0.0) && near(std::abs(host.fills[i].opened), 1.0));
            check_reported_transaction(host.probes[i], host.fills[i]);
        }
    }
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
    double before_close_opened = kNaN; // Magnitude; default to the actual fill.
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

constexpr const char* close_labels[] = {"Close entry(s) order strategy.close_0",
                                        "Close entry(s) order strategy.close_1",
                                        "Close entry(s) order strategy.close_2"};

bool named_close_fill(const std::string& label) {
    return std::find(std::begin(close_labels), std::end(close_labels), label) != std::end(close_labels);
}

void print_close_event(const char* name, const char* side, const std::string& label,
                       const AppliedSample& close) {
    std::printf("FILL %s %s %s#%llu command=%s event=%llu bar=%d "
                "price=%.17g before=%.17g closed=%.17g opened=%.17g after=%.17g\n",
                name, side, label.c_str(), static_cast<unsigned long long>(close.incarnation), close.command.c_str(),
                static_cast<unsigned long long>(close.ordinal), close.bar, close.price,
                close.before, close.closed, close.opened, close.after);
}

class PendingFillReplay : public PendingHost {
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
                strategy_close("Named", "part", kNaN, 50.0, false, 1);
                [[fallthrough]];
            case NamedClose::Full: strategy_close("Named", "rest", kNaN, kNaN, false, 2); break;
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
            if ((std::strcmp(item.id, "Close entry(s) order strategy.close_0") == 0
                 || std::strcmp(item.id, "Close entry(s) order strategy.close_1") == 0
                 || std::strcmp(item.id, "Close entry(s) order strategy.close_2") == 0)
                && item.type == kExitRow)
                out.pending_closes.push_back({place_at(i), item.comment});
            if (std::strcmp(item.id, "Peer") == 0 && item.oca_type == 1) out.peer = true;
            if (std::strcmp(item.id, "Target") != 0
                || item.type != (row.command == Command::Entry ? kEntryRow : kOrderRow)
                || item.limit_price != limit) continue;
            ++out.matches;
            out.incarnation = place_at(i);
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
        if (named_close_fill(label)) {
            print_close_event(row.name, buy ? "buy" : "sell", label, fill);
            closes.push_back(fill);
            named_lots_only &= e.closed_trade_count != 0;
            for (std::size_t i = 0; i < e.closed_trade_count; ++i)
                named_lots_only &= get_trade(static_cast<int>(e.first_trade_index + i)).entry_id == "Named";
        }
    }
};

// Each read names the same live incarnation and forecasts what would open now.
void compare_report(const ReportCase& row, bool buy, const ReportSample& s,
                    const AppliedSample& f, const char* phase) {
    const double opened = std::abs(f.opened); // sell openings are negative
    const double booked_qty = opened + f.closed;
    // A fill may consume its entire transaction closing opposite units.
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
    // main's value: a plain order adds no position to its declared units.
    // expectation corrected: FROZEN_PLACEMENT -> AT_FILL, because only the cash default converts money.
    const int partition = row.command == Command::CashOrder ? PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT
        : std::isnan(row.own) ? PF_FILL_QTY_PARTITION_AT_FILL : PF_FILL_QTY_PARTITION_EXPLICIT;
    field("partition", s.partition, partition);
    field("side", s.buy, f.after > f.before);
    const double forecast = std::strcmp(phase, "before-close") == 0
        ? row.before_close_opened : kNaN;
    const double expected_opened = std::isnan(forecast) ? f.opened : (buy ? forecast : -forecast);
    field("qty", s.qty, std::abs(expected_opened));
    field("close_only", s.close_only, expected_opened == 0.0);
    if (row.command == Command::CancelGroup) {
        field("closed", row.closed, f.closed);
        field("opened", s.buy ? s.qty : -s.qty, expected_opened);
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
        const double filled = f.closed + std::abs(f.opened);
        // expectation corrected: subtraction of doubles -> whole-step balance, because rule 18 books counts.
        const auto steps = [](double units) { return std::llround(units * 1e8); };
        const auto balance = steps(f.before) + (buy ? steps(filled) : -steps(filled));
        reached &= f.incarnation == pre.incarnation && f.ordinal > post.last_fill
            && f.bar == 4 && f.price == host.limit && f.before == post.position
            && f.closed == row.closed && f.opened == (buy ? row.opened : -row.opened)
            && f.after == balance * 1e-8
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
        // Derived, not measured: the first close leaves three of four units,
        // so the four-unit order closes three and opens one.
        {"oca-partial", C::CancelGroup, 4, 0, N::Units, 1, 4, 1, 3, 1},
        {"oca-full", C::CancelGroup, 4, 0, N::Full, kNaN, 4, 1, 0, 4},
        {"oca-full-smaller", C::CancelGroup, 4, 0, N::Full, kNaN, 2, 1, 0, 2},
        {"plain-partial", C::Order, 4, 0, N::Units, 1, 3, 1, 3, 0},
        {"plain-excess", C::Order, 4, 0, N::Units, 1, 5, 1, 3, 2},
        {"plain-grid", C::Order, 4, 0, N::Units, 1, 3.75, 1, 3, 0, 1},
        // Derived, not measured: the order keeps all five units, closes
        // whatever the named closes leave and opens the difference.
        {"named-half", C::CancelGroup, 2, 3, N::Percent, 50, 5, 1, 4, 1},
        {"named-half-varied", C::CancelGroup, 4, 1, N::Percent, 50, 5, 1, 3, 2},
        {"named-units", C::CancelGroup, 2, 3, N::Units, 0.5, 5, 1, 4.5, 0.5},
        {"named-all", C::CancelGroup, 2, 3, N::Full, kNaN, 5, 1, 3, 2},
        // derived: the forecast reads the book (rule 6); a close made anew plays again (rules 7 and 10)
        // expectation corrected: 2 -> 3, because three plays leave 2 opposite units before the closes fill.
        {"named-half-rest", C::CancelGroup, 2, 3, N::HalfThenRest, kNaN, 5, 1, 3, 2, 0.0, 3},
        // Derived, not measured: the default size is five, so closing
        // the two held units leaves three to open.
        {"default-capped", C::Order, 2, 0, N::None, kNaN, kNaN, 5, 2, 3},
        {"default-small", C::Order, 2, 0, N::None, kNaN, kNaN, 1, 1, 0},
        {"default-full", C::Order, 2, 0, N::Full, kNaN, kNaN, 5, 0, 5},
        {"oca-no-close", C::CancelGroup, 4, 0, N::None, kNaN, 4, 1, 4, 0},
        {"entry-flat", C::Entry, 0, 0, N::None, kNaN, 2, 1, 0, 2},
        {"entry-reversal", C::Entry, 4, 0, N::None, kNaN, 2, 1, 4, 2},
    };
    for (const auto& row : rows)
        for (bool buy : {true, false}) compare_pending_fill(row, buy);
    // expectation corrected: 5.26315789 -> 5.26315 and 4.76190476 -> 4.76190,
    // because 500 / 95 and 500 / 105 cut at 0.00001. At 250 the same
    // limits give 2.63157894 -> 2.63157 and 2.38095238 -> 2.38095.
    for (bool buy : {true, false}) {
        compare_pending_fill({"cash-frozen", C::CashOrder, 10, 0, N::None,
                              kNaN, kNaN, 500, (buy ? 526'315'000 : 476'190'000) * 1e-8, 0}, buy);
        compare_pending_fill({"cash-frozen-varied", C::CashOrder, 10, 0, N::None,
                              kNaN, kNaN, 250, (buy ? 263'157'000 : 238'095'000) * 1e-8, 0}, buy);
    }
}

enum class CloseTiming { Pending, Immediate, AfterOrder, Fill, FillOnFinerInput };

bool placed_on_fill(CloseTiming timing) {
    return timing == CloseTiming::Fill || timing == CloseTiming::FillOnFinerInput;
}

// Derived, not measured: fills share one calculation at the end of each
// stretch. Its orders may fill from the start of the next stretch. The
// last stretch has only the closing calculation. Trigger buys at 97 on
// the way to 93. Waypoint sells at 93, so the calculation at 108 sends
// the market close and Target. The close buys at 108 before either limit.
// expectation corrected: close on bar 3 -> bar 2, because the low comes first.
// Target at 90 on bar 4 -> 95 on bar 2 on the way down, or 88 on bar 3
// -> 108 on bar 2 when the 110 limit is already through.
constexpr int fill_bar_index = 2;
const Bar fill_bar = mk_bar(12, 100, 108, 93, 94, 60'000);

struct CloseSchedule {
    ReportCase order;
    CloseTiming timing;
    double next_open = 100, second = kNaN;
    double target_limit = 95;
};

class CloseTimingReplay final : public PendingFillReplay {
public:
    explicit CloseTimingReplay(const CloseSchedule& s)
        : PendingFillReplay(s.order, true, 1, placed_on_fill(s.timing),
                            100 - s.target_limit), timing(s.timing), second(s.second) {}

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
            strategy_close("Named", "first", row.close_operand, kNaN, timing == CloseTiming::Immediate, 1);
            if (std::isfinite(second)) strategy_close("Named", "second", second, kNaN, false, 2);
        }
        strategy_order("Target", buy, row.own, limit, kNaN, "pair", 1);
        if (timing == CloseTiming::AfterOrder) strategy_close("Named", "later", kNaN, kNaN, false, 3);
        capture(placement);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext& context) override {
        PendingFillReplay::on_native_applied_event(e, context);
        const auto& id = e.request().label;
        if (id == "Trigger") {
            path_fills &= !trigger_fill && e.interval_index() == fill_bar_index && e.closed_units == 0.25
                && e.cursor.point.path_phase == NativePathPhase::Low && e.resolved_price == 97;
            trigger_fill = e.ordinal;
        } else if (id == "Waypoint") {
            // Derived from version 5 rule 1; the earlier phase was not measured.
            path_fills &= !waypoint_fill && e.interval_index() == fill_bar_index && e.opened_units == -0.25
                && e.cursor.point.path_phase == NativePathPhase::Low && e.cursor.t == 0.0
                && e.resolved_price == fill_bar.low;
            waypoint_fill = e.ordinal;
            if (timing == CloseTiming::FillOnFinerInput) {
                // The scheduler keeps 30-second inputs. The next input can still
                // be in this chart minute, so it cannot supply the next chart open.
                const int input = e.cursor.point.input_interval_index;
                path_fills &= !scheduler_.retained_input_is_chart() && !scheduler_.bar_magnifier_enabled()
                    && input >= 0 && static_cast<std::size_t>(input) + 1 < scheduler_.retained_input().size();
            }
        } else if (named_close_fill(id) && targets.empty()
                   && closes.size() == (std::isfinite(second) ? 2U : 1U)) {
            // Derived from version 5 rule 1; the earlier phase was not measured.
            if (placed_on_fill(timing))
                path_fills &= e.cursor.point.path_phase == NativePathPhase::High && e.cursor.t == 0.0;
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
    Bar bars[] = {
        mk_bar(10, 100, 100, 100, 100, 60'000), mk_bar(11, 100, 100, 100, 100, 60'000),
        mk_bar(12, 100, 100, 100, 100, 60'000), mk_bar(13, 100, 100, 94, 95, 60'000),
        mk_bar(14, 100, 100, 89, 90, 60'000), mk_bar(15, 90, 90, 90, 90, 60'000),
    };
    const bool same_bar = s.timing == CloseTiming::Pending && !two;
    if (from_fill) bars[fill_bar_index] = fill_bar;
    const int next = from_fill ? fill_bar_index + 1 : 2;
    bars[next] = mk_bar(10 + next, s.next_open, s.next_open, same_bar ? 94 : s.next_open,
                        same_bar ? 95 : s.next_open, 60'000);
    const int first_bar = from_fill ? fill_bar_index : next;
    const double first_price = from_fill ? fill_bar.high : s.next_open;
    const bool at_start = first_price <= host.limit;
    const int target_bar = from_fill || at_start || same_bar ? first_bar : next + 1;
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
    // Recorded on TradingView 2026-12-12: at the same open, market orders
    // fill before limits. If they cover the whole short, the limit buy
    // opens its full size.
    const std::size_t nclose = two ? 2 : 1;
    // expectation corrected: immediate fill inside the call -> after the calculation,
    // because even an immediate close waits for the closing round (rule 3a).
    bool reached = host.last_error().empty() && pre.matches == 1 && pre.rc == 0 && pre.group_matches
        && pre.incarnation != 0 && host.targets.size() == 1 && host.closes.size() == nclose
        && pre.position == -row.named && pre.pending_closes.size() == nclose
        && host.path_fills && (!from_fill || (host.trigger_fill > 0
            && host.waypoint_fill > host.trigger_fill && pre.last_fill == host.waypoint_fill));
    for (std::size_t i = 0; i < pre.pending_closes.size(); ++i) {
        const auto& key = pre.pending_closes[i];
        // expectation corrected: anonymous later close -> queue place, because rule 7 issues a FIFO order.
        reached &= key.command == (later ? "later" : i == 0 ? "first" : "second")
            && key.incarnation != 0;
    }
    double position = -row.named;
    auto ordinal = pre.last_fill;
    for (std::size_t i = 0; i < host.closes.size(); ++i) {
        const auto& c = host.closes[i];
        const double request = later ? row.named : i == 0 ? row.close_operand : s.second;
        const double units = std::floor(request * 1e8) * 1e-8;
        reached &= c.incarnation != 0 && c.incarnation != pre.incarnation && c.ordinal > ordinal
            && c.command == (later ? "later" : i == 0 ? "first" : "second")
            && c.closed == std::min(units, -position)
            && c.opened == 0 && c.before == position && c.bar == (immediate ? 1 : first_bar)
            && c.price == (immediate ? 100 : first_price);
        reached &= i < pre.pending_closes.size() && pre.pending_closes[i].incarnation == c.incarnation;
        position = c.after;
        ordinal = c.ordinal;
    }
    if (host.targets.size() == 1) {
        const auto& f = host.targets.front();
        reached &= f.incarnation == pre.incarnation && f.ordinal > pre.last_fill
            && f.bar == target_bar && f.price == (at_start ? first_price : host.limit)
            && f.closed == row.closed && f.opened == row.opened
            && f.closed + f.opened > 0 && f.after - f.before == f.closed + f.opened;
        // Recorded on TradingView 2026-12-12: Target covers the short left by
        // the market close even at the open. Check that order in the journal.
        // expectation corrected: absent -> waiting where both trade at one price, because the program
        // hears of the close in its turn, ahead of Target's, and no longer behind the whole round.
        reached &= post.pending_closes.empty() && post.last_fill == ordinal && f.ordinal > ordinal
            && post.position == position && f.before == position && post.matches == 1 && post.rc == 0
            && post.group_matches && post.incarnation == f.incarnation;
        if (at_start) reached &= f.before == -row.closed;
    }
    if (!reached) {
        std::printf("NOT COMPARED %s buy: replay did not reach its expected events; "
                    "target=%zu expected=1, closes=%zu expected=%zu, pending=%zu expected=%u, "
                    "pre/post rc=%d/%d pos=%.17g/%.17g error='%s'\n",
                    row.name, host.targets.size(), host.closes.size(), nclose,
                    pre.pending_closes.size(), two ? 2U : 1U,
                    pre.rc, post.rc, pre.position, post.position,
                    host.last_error().c_str());
        CHECK(reached);
        return;
    }
    const auto& f = host.targets.front();
    compare_report(row, true, pre, f, immediate ? "immediate-call" : "before-close");
    compare_report(row, true, post, f, "after-close");
}

void pending_reports_at_the_close_boundary() {
    constexpr double half = 1.0 - 5e-11, twice = 1.0 - 2e-10;
    using T = CloseTiming;
    const auto order = [](const char* name, double close, double own, double closed, double opened) {
        return ReportCase{name, Command::CancelGroup, 1, 0, NamedClose::Units, close, own, 1, closed, opened};
    };
    const CloseSchedule rows[] = {
        // A close sent at a calculation after fills works at once; it fills in the next stretch.
        {order("close-sent-after-fill", 0.5, 0.75, 0.5, 0.25), T::Fill, 100, kNaN, 95},
        {order("close-sent-after-fill-finer-input", 0.5, 0.75, 0.5, 0.25), T::FillOnFinerInput, 102, kNaN, 95},
        // Recorded on TradingView 2026-12-12 without recalculation on fills: market before limit.
        // With recalculation: derived from the rule; the old value had no TradingView reading.
        // expectation corrected: (0.75, 0) -> (0.5, 0.25), because the market close takes 0.5 first.
        {order("open-before-close-sent-after-fill", 0.5, 0.75, 0.5, 0.25), T::Fill, 88, kNaN, 110},
        // Recorded on TradingView 2026-12-12: market before limit at the open.
        // expectation corrected: (1, 1) -> (0, 2), because the market close flattens the short first.
        {order("order-before-staged-close", kNaN, 2, 0, 2), T::AfterOrder, 94},
        {order("decimal-closes", 0.7, 0.5, 0, 0.5), T::Pending, 100, 0.3},
        // expectation corrected: 0 or 2e-10 -> 1e-8 left, because rule 18 cuts both closes to 99,999,999 steps.
        {order("pending-half-tolerance", half, 1, 1e-8, 99999999 * 1e-8), T::Pending},
        {order("pending-twice-tolerance", twice, 1, 1e-8, 99999999 * 1e-8), T::Pending},
        {order("immediate-half-tolerance", half, 1, 1e-8, 99999999 * 1e-8), T::Immediate},
        {order("immediate-half-position", 0.5, 1, 0.5, 0.5), T::Immediate},
    };
    for (const auto& s : rows) compare_close_timing(s);
}

}  // namespace

int main() {
    std::printf("-- a default entry's fill-quantity probe answers its booked quantity\n");
    a_default_entry_probe_answers_its_booked_quantity();
    std::printf("-- the money band's price is not the kernel's conversion (SZ10)\n");
    the_money_band_price_is_not_the_kernel_conversion();
    std::printf("-- a priced entry after a same-bar opposite market reverses; without one it closes only\n");
    test_same_bar_predecessor(true);
    // Derived, not measured: a sell stop placed from flat closes a later long of the same size and opens nothing. Its mirror, a buy stop against a short, was measured on TradingView (2026-12-12).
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
    shape_own_quantity_oca_cancel_order_crosses_the_short();
    shape_own_quantity_order_behind_a_same_bar_close_opens();
    std::printf("-- a waiting market order reports the position it meets at its turn\n");
    a_market_order_reports_the_position_it_meets();
    each_question_on_a_bar_is_answered_as_of_its_moment();
    pending_reports_match_later_applied_events();
    pending_reports_at_the_close_boundary();
    std::printf("R5 B-ADAPTER fill-quantity probe: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
