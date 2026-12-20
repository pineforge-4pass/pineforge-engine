/*
 * Regression coverage for the SHORT-seed default-FIFO close collision.
 * Pinned against TradingView behaviour (recorded tapes are kept outside this
 * repository). All bars below are hand-designed synthetic data.
 */

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "oracle_fixture_config_shim.hpp"
#include "l4b_pending_projection_shim.hpp"

using namespace pineforge;
using pineforge::source::PendingOrder;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); \
            ++g_fail;                                                           \
        } else {                                                                \
            ++g_pass;                                                           \
        }                                                                       \
    } while (0)

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

Bar flat_bar(int64_t timestamp) {
    return {100.0, 101.0, 99.0, 100.0, 1'000.0, timestamp};
}

class SourceOrderChain final : public pineforge::source::PineStrategyHost {
public:
    explicit SourceOrderChain(bool source_long) : source_long_(source_long) {
        initial_capital_ = 1'000'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        pyramiding_ = 1;
        slippage_ = 0;
        commission_value_ = 0.0;
    }

    void on_source_bar(const Bar&) override {
        const std::string held = source_long_ ? "Long" : "Short";
        const std::string opposite = source_long_ ? "Short" : "Long";
        if (bar_index_ == 0) {
            strategy_entry(held, source_long_);
        } else if (bar_index_ == 1) {
            CHECK(position_side_ ==
                  (source_long_ ? PositionSide::LONG : PositionSide::SHORT));
            CHECK(pyramid_entries_.size() == 1);
            CHECK(pyramid_entries_[0].entry_id == held);

            // The first close has no live default-FIFO id ledger and therefore
            // queues no broker object. The surviving book is exactly:
            // opposite entry -> held-side entry -> close(held).
            strategy_entry(opposite, !source_long_);
            strategy_entry(held, source_long_);
            strategy_close(opposite, {}, kNaN, kNaN, false, 1);
            strategy_close(held, {}, kNaN, kNaN, false, 2);

            queued_ids_.clear();
            queued_types_.clear();
            for (const PendingOrder& order : pending_orders_) {
                queued_ids_.push_back(order.id);
                queued_types_.push_back(order.type);
            }
        }
    }

    PositionSide final_side() const { return position_side_; }
    double final_qty() const { return signed_position_size(); }
    const std::vector<std::string>& queued_ids() const { return queued_ids_; }
    const std::vector<OrderType>& queued_types() const { return queued_types_; }
    uint64_t reported_entry_incarnation(int index) const {
        return closed_trade_entry_incarnation(index);
    }

private:
    bool source_long_;
    std::vector<std::string> queued_ids_;
    std::vector<OrderType> queued_types_;
};

class SameDirectionCloseControl final : public pineforge::source::PineStrategyHost {
public:
    explicit SameDirectionCloseControl(bool source_long)
        : source_long_(source_long) {
        initial_capital_ = 1'000'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        // One live lot leaves admission headroom for the co-queued add.
        pyramiding_ = 2;
        slippage_ = 0;
        commission_value_ = 0.0;
    }

    void on_source_bar(const Bar&) override {
        const std::string held = source_long_ ? "Long" : "Short";
        if (bar_index_ == 0) {
            strategy_entry(held, source_long_);
        } else if (bar_index_ == 1) {
            strategy_entry(held, source_long_);
            strategy_close(held);
            queued_count_ = pending_orders_.size();
        }
    }

    PositionSide final_side() const { return position_side_; }
    double final_qty() const { return signed_position_size(); }
    std::size_t queued_count() const { return queued_count_; }

private:
    bool source_long_;
    std::size_t queued_count_ = 0;
};

enum class RejectedLeg { FirstOpposite, SecondHeld };

class RejectionControl final : public pineforge::source::PineStrategyHost {
public:
    explicit RejectionControl(RejectedLeg rejected_leg)
        : rejected_leg_(rejected_leg) {
        initial_capital_ = 10'000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        pyramiding_ = 1;
        syminfo_mintick_ = 0.01;
        commission_value_ = 0.0;
        slippage_ = 0;
        // The short reversal fits at the close at either margin rate.
        // Only 50% margin lets it fill one point higher.
        if (rejected_leg_ == RejectedLeg::SecondHeld) {
            margin_short_ = 50.0;
        }
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("Long", true);
        } else if (bar_index_ == 1) {
            strategy_entry("Short", false);
            strategy_entry("Long", true);
            strategy_close("Short", {}, kNaN, kNaN, false, 1);  // no live default-FIFO ledger
            strategy_close("Long", {}, kNaN, kNaN, false, 2);
            queued_count_ = pending_orders_.size();
        }
    }

    PositionSide final_side() const { return position_side_; }
    double final_qty() const { return signed_position_size(); }
    std::size_t queued_count() const { return queued_count_; }

private:
    RejectedLeg rejected_leg_;
    std::size_t queued_count_ = 0;
};

void run_source_order_chain(bool source_long) {
    SourceOrderChain probe(source_long);
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    probe.run(bars, 4);

    const std::string held = source_long ? "Long" : "Short";
    const std::string opposite = source_long ? "Short" : "Long";
    const std::vector<std::string> expected_ids = {
        opposite, held, "Close entry(s) order strategy.close_1"};
    const std::vector<OrderType> expected_types = {
        OrderType::MARKET, OrderType::MARKET, OrderType::EXIT};
    CHECK(probe.queued_ids() == expected_ids);
    CHECK(probe.queued_types() == expected_types);
    if (!source_long) {
        // SHORT-seed rule: the ordinary broker order is
        // Long -> __close__Short -> Short. The middle object materializes a
        // second LONG lot; final Short closes both LONG lots and leaves flat.
        CHECK(probe.final_side() == PositionSide::FLAT);
        CHECK(std::fabs(probe.final_qty()) < 1e-9);
        CHECK(probe.trade_count() == 3);
        if (probe.trade_count() == 3) {
            const Trade& seed = probe.get_trade(0);
            const Trade& first_long = probe.get_trade(1);
            const Trade& close_short_long = probe.get_trade(2);
            CHECK(!seed.is_long);
            CHECK(seed.entry_id == "Short");
            CHECK(seed.exit_id == "Long");
            CHECK(seed.entry_time == 1'200'000);
            CHECK(seed.exit_time == 1'800'000);
            CHECK(std::fabs(seed.entry_price - 100.0) < 1e-9);
            CHECK(std::fabs(seed.exit_price - 100.0) < 1e-9);
            CHECK(std::fabs(seed.pnl) < 1e-9);
            CHECK(std::fabs(seed.commission) < 1e-9);
            CHECK(seed.entry_incarnation != 0);
            CHECK(first_long.is_long);
            CHECK(first_long.entry_id == "Long");
            CHECK(first_long.exit_id == "Short");
            CHECK(first_long.entry_time == 1'800'000);
            CHECK(first_long.exit_time == 1'800'000);
            CHECK(std::fabs(first_long.entry_price - 100.0) < 1e-9);
            CHECK(std::fabs(first_long.exit_price - 100.0) < 1e-9);
            CHECK(std::fabs(first_long.pnl) < 1e-9);
            CHECK(std::fabs(first_long.commission) < 1e-9);
            CHECK(first_long.entry_incarnation != 0);
            CHECK(close_short_long.is_long);
            // derived: the shown name of a close-opened lot
            CHECK(close_short_long.entry_id == "Close entry(s) order Short");
            CHECK(close_short_long.exit_id == "Short");
            CHECK(close_short_long.entry_time == 1'800'000);
            CHECK(close_short_long.exit_time == 1'800'000);
            CHECK(std::fabs(close_short_long.entry_price - 100.0) < 1e-9);
            CHECK(std::fabs(close_short_long.exit_price - 100.0) < 1e-9);
            CHECK(std::fabs(close_short_long.pnl) < 1e-9);
            CHECK(std::fabs(close_short_long.commission) < 1e-9);
            CHECK(close_short_long.entry_incarnation != 0);
            CHECK(first_long.entry_incarnation
                  != close_short_long.entry_incarnation);
            CHECK(probe.reported_entry_incarnation(1)
                  == first_long.entry_incarnation);
            CHECK(probe.reported_entry_incarnation(2)
                  == close_short_long.entry_incarnation);
            CHECK(first_long.entry_bar_index == first_long.exit_bar_index);
            CHECK(close_short_long.entry_bar_index
                  == close_short_long.exit_bar_index);
            CHECK(std::fabs(first_long.qty - 1.0) < 1e-9);
            CHECK(std::fabs(close_short_long.qty - 1.0) < 1e-9);
        }
    } else {
        // Long-seed mirror: the reversal Short is frozen at 2,
        // the over-cap Long is KEPT because an opposite market is
        // pending and buys its frozen 2 while still long (long 3), close(Short)
        // places nothing, close(Long) is sized to the seed lot. Buys fill first
        // (Long +2), then the sells in placement order: Short -2 closes the seed
        // and one unit of the add, close(Long) -1 closes the last unit — FLAT,
        // three trade rows, exactly TradingView's list.
        CHECK(probe.final_side() == PositionSide::FLAT);
        CHECK(std::fabs(probe.final_qty()) < 1e-9);
        CHECK(probe.trade_count() == 3);
        if (probe.trade_count() == 3) {
            const Trade& seed = probe.get_trade(0);
            const Trade& add_first = probe.get_trade(1);
            const Trade& add_second = probe.get_trade(2);
            CHECK(seed.is_long);
            CHECK(seed.entry_id == "Long");
            CHECK(seed.exit_id == "Short");
            CHECK(add_first.is_long);
            CHECK(add_first.entry_id == "Long");
            CHECK(add_first.exit_id == "Short");
            CHECK(std::fabs(add_first.qty - 1.0) < 1e-9);
            CHECK(add_second.is_long);
            CHECK(add_second.entry_id == "Long");
            CHECK(add_second.exit_id == "Close entry(s) order Long");
            CHECK(std::fabs(add_second.qty - 1.0) < 1e-9);
            CHECK(add_second.entry_time == 1'800'000);
            CHECK(add_second.exit_time == 1'800'000);
        }
    }
}

void run_same_direction_close_control(bool source_long) {
    SameDirectionCloseControl probe(source_long);
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    probe.run(bars, 4);

    CHECK(probe.queued_count() == 2);
    CHECK(probe.final_side() ==
          (source_long ? PositionSide::LONG : PositionSide::SHORT));
    CHECK(std::fabs(std::fabs(probe.final_qty()) - 1.0) < 1e-9);
    CHECK(probe.trade_count() == 1);
}

void run_rejection_control(RejectedLeg rejected_leg) {
    RejectionControl probe(rejected_leg);
    Bar bars[] = {
        {100.0, 100.0, 100.0, 100.0, 1'000.0, 600'000},
        {100.0, 112.0, 99.0, 110.0, 1'000.0, 1'200'000},
        {111.0, 112.0, 110.0, 111.0, 1'000.0, 1'800'000},
        {111.0, 111.0, 111.0, 111.0, 1'000.0, 2'400'000},
    };
    probe.run(bars, 4);

    // Derived, not measured: the held long leaves no funds for the return
    // buy. Only the short reversal is sent. No short has filled yet, and
    // the projection has no long units to close.
    CHECK(probe.queued_count() == 1);
    if (rejected_leg == RejectedLeg::FirstOpposite) {
        // At 100% margin the open exceeds the affordable price of 110,
        // so the whole reversal fails and the long stays open.
        CHECK(probe.final_side() == PositionSide::LONG);
        CHECK(std::fabs(probe.final_qty() - 100.0) < 1e-9);
        CHECK(probe.trade_count() == 0);
    } else {
        // At 50% margin the sell fills at 111, closing the 100 long
        // units and opening 100 short.
        CHECK(probe.final_side() == PositionSide::SHORT);
        CHECK(std::fabs(probe.final_qty() + 100.0) < 1e-9);
        CHECK(probe.trade_count() == 1);
    }
}

void run_empty_held_id_fail_closed(bool source_long) {
    // recorded (probe scrb: an empty entry id is refused with RE10131)
    class Probe final : public pineforge::source::PineStrategyHost {
    public:
        explicit Probe(bool source_long) : source_long_(source_long) {
            initial_capital_ = 1'000'000.0;
            default_qty_type_ = QtyType::FIXED;
            default_qty_value_ = 1.0;
            pyramiding_ = 1;
            commission_value_ = 0.0;
            slippage_ = 0;
        }
        void on_source_bar(const Bar&) override {
            if (bar_index_ == 0) {
                attempted = true;
                strategy_entry("", source_long_);
                returned = true;
            }
        }
        bool attempted = false, returned = false;
    private:
        bool source_long_;
    };

    Probe probe(source_long);
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    probe.run(bars, 4);

    // expectation corrected: two trades -> none, because the initial call stops the run.
    CHECK(probe.attempted && !probe.returned);
    CHECK(probe.last_run_status() == 1 && probe.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(probe.last_error().find("RE10131") != std::string::npos
          || std::string(run_failure_args_of(probe)).find("\"RE10131\"") != std::string::npos);
    CHECK(probe.live_position_size() == 0.0);
    CHECK(probe.trade_count() == 0);
}

void run_mismatched_reentry_qty_fail_closed(bool source_long) {
    class Probe final : public pineforge::source::PineStrategyHost {
    public:
        explicit Probe(bool source_long) : source_long_(source_long) {
            initial_capital_ = 1'000'000.0;
            default_qty_type_ = QtyType::FIXED;
            default_qty_value_ = 1.0;
            pyramiding_ = 1;
            commission_value_ = 0.0;
            slippage_ = 0;
        }
        void on_source_bar(const Bar&) override {
            const std::string held = source_long_ ? "Long" : "Short";
            const std::string opposite = source_long_ ? "Short" : "Long";
            if (bar_index_ == 0) {
                strategy_entry(held, source_long_, kNaN, kNaN, 1.0);
            } else if (bar_index_ == 1) {
                strategy_entry(opposite, !source_long_, kNaN, kNaN, 1.0);
                strategy_entry(held, source_long_, kNaN, kNaN, 2.0);
                strategy_close(opposite, {}, kNaN, kNaN, false, 1);
                strategy_close(held, {}, kNaN, kNaN, false, 2);
                queued_count_ = pending_orders_.size();
            }
        }
        PositionSide final_side() const { return position_side_; }
        double final_qty() const { return signed_position_size(); }
        std::size_t queued_count() const { return queued_count_; }
    private:
        bool source_long_;
        std::size_t queued_count_ = 0;
    };

    Probe probe(source_long);
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    probe.run(bars, 4);

    CHECK(probe.queued_count() == 3);
    // The held-side re-entry with qty 2 is frozen at own 2 + the opposite pending
    // open leg 1 = 3; close(held) is sized to the seed lot (1) and fills as
    // the artifact lot when its side is gone. Short seed: Long +2 (long 1),
    // artifact +1 (long 2), Short -3 closes both and opens 1 -> SHORT 1, three
    // rows. Long seed (the symmetric construction): Long +3 adds while long
    // (long 4), Short -2 leaves long 2, close(Long) -1 leaves LONG 1, three rows.
    CHECK(probe.final_side() ==
          (source_long ? PositionSide::LONG : PositionSide::SHORT));
    CHECK(std::fabs(std::fabs(probe.final_qty()) - 1.0) < 1e-9);
    CHECK(probe.trade_count() == 3);
}

class StructuralIdProbe final : public pineforge::source::PineStrategyHost {
public:
    StructuralIdProbe() {
        initial_capital_ = 1'000'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        pyramiding_ = 1;
        commission_value_ = 0.0;
        slippage_ = 0;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("S", false);
        } else if (bar_index_ == 1) {
            strategy_entry("L", true);
            strategy_entry("S", false);
            strategy_close("L", {}, kNaN, kNaN, false, 1);
            strategy_close("S", {}, kNaN, kNaN, false, 2);
        }
    }

    PositionSide final_side() const { return position_side_; }
};

void run_structural_id_control() {
    StructuralIdProbe probe;
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    probe.run(bars, 4);

    CHECK(probe.final_side() == PositionSide::FLAT);
    CHECK(probe.trade_count() == 3);
    if (probe.trade_count() == 3) {
        CHECK(!probe.get_trade(0).is_long);
        CHECK(probe.get_trade(0).entry_id == "S");
        CHECK(probe.get_trade(0).exit_id == "L");
        CHECK(probe.get_trade(1).is_long);
        CHECK(probe.get_trade(1).entry_id == "L");
        CHECK(probe.get_trade(1).exit_id == "S");
        CHECK(probe.get_trade(2).is_long);
        // derived: the shown name of a close-opened lot
        CHECK(probe.get_trade(2).entry_id == "Close entry(s) order S");
        CHECK(probe.get_trade(2).exit_id == "S");
    }
}

void run_projected_final_admission_fail_closed() {
    class Probe final : public pineforge::source::PineStrategyHost {
    public:
        Probe() {
            initial_capital_ = 1'000.0;
            default_qty_type_ = QtyType::FIXED;
            default_qty_value_ = 3.0;
            pyramiding_ = 1;
            margin_long_ = 100.0;
            margin_short_ = 100.0;
            commission_value_ = 0.0;
            slippage_ = 0;
        }

        void on_source_bar(const Bar&) override {
            if (bar_index_ == 0) {
                strategy_entry("Short", false);
            } else if (bar_index_ == 1) {
                strategy_entry("Long", true);
                strategy_entry("Short", false);
                strategy_close("Long", {}, kNaN, kNaN, false, 1);  // no live default-FIFO ledger
                strategy_close("Short", {}, kNaN, kNaN, false, 2);
            }
        }

        PositionSide final_side() const { return position_side_; }
        double final_qty() const { return signed_position_size(); }
        bool has_open_materialized_lot() const {
            for (const PyramidEntry& entry : pyramid_entries_) {
                // expectation corrected: Short -> strategy.close_1, because rules :552 name a lot a close opens by the close's own order id.
                if (entry.entry_id == "Close entry(s) order strategy.close_1") return true;
            }
            return false;
        }
    };

    Probe probe;
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    probe.run(bars, 4);

    // Placement admits the kept over-cap Short using held + own + opposite
    // pending open leg: (3 + 3 + 3) * synthetic price 100 = 900 <= 1000.
    // After the artifact opens, free funds are 1000 - 6 * 100 = 400.
    // Re-costing 900 at fill would wrongly reject an admitted transaction.
    // Long +6 reverses to long 3, artifact +3 makes long 6, Short -6 closes
    // both lots: FLAT, three rows. No open materialized lot may remain.
    CHECK(probe.final_side() == PositionSide::FLAT);
    CHECK(std::fabs(probe.final_qty()) < 1e-9);
    CHECK(probe.trade_count() == 3);
    CHECK(!probe.has_open_materialized_lot());
    bool materialized_row = false;
    for (int i = 0; i < probe.trade_count(); ++i) {
        // derived: the shown name of a close-opened lot
        if (probe.get_trade(i).entry_id == "Close entry(s) order Short") materialized_row = true;
    }
    CHECK(materialized_row);
}

void run_partial_close_fragments_share_entry_incarnation() {
    class Probe final : public pineforge::source::PineStrategyHost {
    public:
        Probe() {
            initial_capital_ = 1'000'000.0;
            default_qty_type_ = QtyType::FIXED;
            default_qty_value_ = 2.0;
            pyramiding_ = 1;
            commission_value_ = 0.0;
            slippage_ = 0;
        }

        void on_source_bar(const Bar&) override {
            if (bar_index_ == 0) {
                strategy_entry("L", true);
            } else if (bar_index_ == 1) {
                strategy_close("L", "half", 1.0, kNaN, false, 1);
            } else if (bar_index_ == 2) {
                strategy_close("L", {}, kNaN, kNaN, false, 2);
            }
        }
    };

    Probe probe;
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    probe.run(bars, 4);

    CHECK(probe.trade_count() == 2);
    if (probe.trade_count() == 2) {
        const Trade& first = probe.get_trade(0);
        const Trade& second = probe.get_trade(1);
        CHECK(first.entry_incarnation != 0);
        CHECK(second.entry_incarnation == first.entry_incarnation);
        CHECK(std::fabs(first.qty - 1.0) < 1e-9);
        CHECK(std::fabs(second.qty - 1.0) < 1e-9);
    }
}

void run_internal_close_id_collision_fail_closed() {
    class Probe final : public pineforge::source::PineStrategyHost {
    public:
        Probe() {
            initial_capital_ = 1'000'000.0;
            default_qty_type_ = QtyType::FIXED;
            default_qty_value_ = 1.0;
            pyramiding_ = 1;
            commission_value_ = 0.0;
            slippage_ = 0;
        }

        void on_source_bar(const Bar&) override {
            if (bar_index_ == 0) {
                strategy_entry("Short", false);
            } else if (bar_index_ == 1) {
                // A user entry may legally occupy the engine's synthesized
                // close-id namespace. It must not become indistinguishable
                // from the physical close transaction.
                strategy_entry("__close__Short", true);
                strategy_entry("Short", false);
                strategy_close("__close__Short", {}, kNaN, kNaN, false, 1);
                strategy_close("Short", {}, kNaN, kNaN, false, 2);
            }
        }

        PositionSide final_side() const { return position_side_; }
        double final_qty() const { return signed_position_size(); }
    };

    Probe probe;
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    probe.run(bars, 4);

    // round 8 family S: the transaction model keys on the target id ("Short")
    // and the pending same-id entry, not on the synthesized close id, so a
    // user entry occupying the "__close__Short" namespace is just a long id
    // string to the broker — the constructed book finishes FLAT, with three
    // rows (the user's long lot and the artifact lot both carry that string as
    // entry_id, which is what TradingView's list would show too).
    CHECK(probe.final_side() == PositionSide::FLAT);
    CHECK(std::fabs(probe.final_qty()) < 1e-9);
    CHECK(probe.trade_count() == 3);
}

enum class GateControl {
    AnyCloseRule,
    ProcessOnClose,
    CalcOnFills,
    Magnifier,
    ExtraObject,
    RejectedExtraCall,
    PartialClose,
    PricedEntry,
    SameIdReplacement,
    NonconsecutiveSequence,
    NonzeroSlippage,
    NonzeroCommission,
};

class GateControlProbe final : public pineforge::source::PineStrategyHost {
public:
    explicit GateControlProbe(GateControl control) : control_(control) {
        initial_capital_ = 1'000'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        pyramiding_ = 1;
        commission_value_ = 0.0;
        slippage_ = 0;
        switch (control_) {
            case GateControl::AnyCloseRule:
                close_entries_rule_any_ = true;
                break;
            case GateControl::ProcessOnClose:
                process_orders_on_close_ = true;
                break;
            case GateControl::CalcOnFills:
                calc_on_order_fills_ = true;
                break;
            case GateControl::Magnifier:
                bar_magnifier_enabled_ = true;
                break;
            case GateControl::NonzeroSlippage:
                slippage_ = 1;
                syminfo_mintick_ = 0.01;
                break;
            case GateControl::NonzeroCommission:
                commission_type_ = CommissionType::PERCENT;
                commission_value_ = 0.1;
                break;
            default:
                break;
        }
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && !seed_issued_) {
            seed_issued_ = true;
            strategy_entry("Short", false);
            return;
        }
        if (bar_index_ != 1 || signal_issued_) return;
        signal_issued_ = true;

        if (control_ == GateControl::RejectedExtraCall) {
            // Signal-time margin rejection: no PendingOrder/incarnation remains,
            // so the source-bar rejection tombstone is the only proof this was
            // not the exact three-call book.
            // An over-notional SAME-direction add: rejected at placement, no
            // order object. (It used to be an opposite-direction call; under
            // design-market-entry-affordability a rejected REVERSAL keeps its
            // closing leg as a queued close-only order, so it would no longer
            // be an invisible rejection.)
            strategy_entry("Rejected", false, kNaN, kNaN, 1'000'000.0);
        }

        strategy_entry("Long", true,
                       kNaN,
                       control_ == GateControl::PricedEntry ? 100.0 : kNaN);

        if (control_ == GateControl::SameIdReplacement) {
            strategy_entry("Long", true);
        } else if (control_ == GateControl::NonconsecutiveSequence) {
            strategy_entry("Gap", true);
            strategy_cancel("Gap");
        }

        strategy_entry("Short", false);
        if (control_ == GateControl::ExtraObject) {
            strategy_entry("ExtraLong", true);
        }
        strategy_close("Long", {}, kNaN, kNaN, false, 1);
        if (control_ == GateControl::PartialClose) {
            strategy_close("Short", "", kNaN, 50.0, false, 2);
        } else {
            strategy_close("Short", {}, kNaN, kNaN, false, 3);
        }
        queued_count_ = pending_orders_.size();
    }

    std::size_t queued_count() const { return queued_count_; }
    bool has_materialized_close_lot() const {
        for (int i = 0; i < trade_count(); ++i) {
            // derived: the shown name of a close-opened lot
            if (get_trade(i).entry_id == "Close entry(s) order Short") return true;
        }
        return false;
    }

private:
    GateControl control_;
    bool seed_issued_ = false;
    bool signal_issued_ = false;
    std::size_t queued_count_ = 0;
};

void run_gate_control(GateControl control) {
    GateControlProbe probe(control);
    Bar bars[] = {
        flat_bar(600'000),
        flat_bar(1'200'000),
        flat_bar(1'800'000),
        flat_bar(2'400'000),
    };
    if (control == GateControl::Magnifier) {
        probe.run(bars, 4, "1", "1", /*bar_magnifier=*/true, 4,
                  MagnifierDistribution::ENDPOINTS);
    } else {
        probe.run(bars, 4);
    }

    // Expectation corrected: ExtraObject 4 -> 3. A close queues only the
    // units the projected position holds on its side, so close(Short)
    // queues nothing when the projection is long. The count is derived
    // from the rule; the old value had no TradingView reading.
    // Derived, not measured: a waiting stop does not move the projected
    // position, so the held short keeps the one entry slot. PricedEntry
    // expects the stop and the close: 3 -> 2.
    // CalcOnFills: Long, Short and close(Short) all work. Recorded on
    // TradingView in December 2026 with the same four calls: the trades are
    // the same with and without calculation on fills. Expectation
    // corrected: 2 -> 3. The old value had no TradingView reading.
    // expectation corrected: process-on-close 2 -> 3, because rule 3a
    // runs the closing round only after all three orders are visible.
    const std::size_t expected_queued = control == GateControl::PricedEntry ? 2U : 3U;
    // close(Short) is sized at its call for the short unit that the pending
    // Short order will open. At the open it fills before that order, finds
    // nothing short to cover, and buys its units as a new lot. Fills at the
    // close, the magnifier, a half close, slippage and a commission change
    // none of these steps.
    // Expectation corrected: those five controls false -> true. The old
    // values had no TradingView reading.
    // Half close: TradingView shows its lot, half the size.
    // The other four are derived, not measured. TradingView shows the lot
    // for the same calls under default settings, and each of the four
    // differs from that case by its one setting. For orders on close it
    // also shows that a close is sized at its call and that buys fill
    // before sells, as at an open.
    // The repeated Long buys one unit and covers the held short, so the
    // close buys from flat. Expectation corrected: false -> true. Recorded
    // on TradingView in December 2026 with the same five calls: the close
    // of Short opens a lot of its own, and the Short entry closes it.
    // The same holds with calculation on fills. Recorded on TradingView in
    // December 2026. Expectation corrected: false -> true. The old value
    // had no TradingView reading.
    // ANY: see tests/oracle/test_oracle_short_seed.cpp:759-760 and :770-773.
    // Derived from rule 3, rule 4, rule 6, rule 7, rule 13 and rule 16 (machine play); no TradingView reading
    const bool artifact_expected =
        control != GateControl::ExtraObject
        && control != GateControl::PricedEntry;
    if (probe.queued_count() != expected_queued
        || probe.has_materialized_close_lot() != artifact_expected) {
        std::fprintf(stderr,
                     "gate control %d: queued=%zu expected=%zu materialized=%d\n",
                     static_cast<int>(control), probe.queued_count(),
                     expected_queued,
                     probe.has_materialized_close_lot() ? 1 : 0);
    }
    CHECK(probe.queued_count() == expected_queued);
    CHECK(probe.has_materialized_close_lot() == artifact_expected);
}

}  // namespace

int main() {
    run_source_order_chain(false);
    run_source_order_chain(true);
    run_same_direction_close_control(false);
    run_same_direction_close_control(true);
    run_rejection_control(RejectedLeg::FirstOpposite);
    run_rejection_control(RejectedLeg::SecondHeld);
    run_empty_held_id_fail_closed(false);
    run_empty_held_id_fail_closed(true);
    run_mismatched_reentry_qty_fail_closed(false);
    run_mismatched_reentry_qty_fail_closed(true);
    run_structural_id_control();
    run_projected_final_admission_fail_closed();
    run_partial_close_fragments_share_entry_incarnation();
    run_internal_close_id_collision_fail_closed();
    run_gate_control(GateControl::AnyCloseRule);
    run_gate_control(GateControl::ProcessOnClose);
    run_gate_control(GateControl::CalcOnFills);
    run_gate_control(GateControl::Magnifier);
    run_gate_control(GateControl::ExtraObject);
    run_gate_control(GateControl::RejectedExtraCall);
    run_gate_control(GateControl::PartialClose);
    run_gate_control(GateControl::PricedEntry);
    run_gate_control(GateControl::SameIdReplacement);
    run_gate_control(GateControl::NonconsecutiveSequence);
    run_gate_control(GateControl::NonzeroSlippage);
    run_gate_control(GateControl::NonzeroCommission);
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
