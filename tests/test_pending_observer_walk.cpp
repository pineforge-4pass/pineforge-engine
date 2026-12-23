// Submitted calls supply every expected row: its prices, or all its bytes.
// Direct runs: pending_walk_oracle, pending_walk_cost, pending_walk_growth.
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
using Adapter = source::PineExecutionAdapter;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;

#define CHECK(expression) do { ++checks; if (!(expression)) {                  \
    ++failures; std::fprintf(stderr, "FAIL %s:%d: %s\n",                      \
                             __FILE__, __LINE__, #expression);              \
} } while (false)

// Mirror string helpers are local to this TU. Hash the entire string even
// when the printable prefix truncates; the final memcmp includes padding.
std::uint64_t append_hash(std::uint64_t hash, std::string_view text) {
    for (const unsigned char byte : text) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return hash;
}
void copy_pending_string(std::string_view value, char* out,
                         std::uint8_t* truncated, std::uint64_t* hash) {
    *hash = append_hash(1469598103934665603ULL, value);
    const auto length = std::min<std::size_t>(value.size(), 63);
    if (length != 0) std::memcpy(out, value.data(), length);
    out[length] = '\0';
    *truncated = value.size() > length ? 1U : 0U;
}

struct Levels { double stop = kNaN, limit = kNaN, trail = kNaN; };

constexpr double kPriceScale = 100.0;
constexpr double kMinMove = 1.0;
constexpr double kTick = kMinMove / kPriceScale;
constexpr Bar kBars[] = {{100, 100, 100, 100, 1, 1'000},
                         {100, 100, 100, 100, 1, 2'000}};

// Rule 12a: measure the excess past the last tick in price steps.
double outward_tick(double price, bool above) {
    if (std::isnan(price)) return kNaN;
    const double y = price / (1.0 / kPriceScale);
    const double ticks = above ? std::floor(y / kMinMove) : std::ceil(y / kMinMove);
    const double k = ticks * kMinMove;
    const double excess = above ? y - k : k - y;
    return (excess <= 0.01 / kPriceScale ? ticks : ticks + (above ? 1 : -1)) * kTick;
}

// Rule 12a: choose the first price reached before moving it to the grid.
double first_level(double price, double distance, double booked, bool above) {
    if (!std::isnan(distance) && !std::isnan(booked)) {
        const double relative = booked + (above ? distance : -distance) * kTick;
        if (std::isnan(price) || (above ? relative < price : relative > price))
            price = relative;
    }
    return outward_tick(price, above);
}

Levels exit_prices(const source::PineExitLevels& call, bool long_lot,
                   double booked, double look) {
    Levels levels;
    // Rule 12a: profit counts in the lot's direction.
    levels.limit = first_level(call.limit, call.profit_ticks, booked, long_lot);
    // Rule 12a: loss counts in the opposite direction.
    levels.stop = first_level(call.stop, call.loss_ticks, booked, !long_lot);
    // Rule 12a: apply the raw points to this lot's booking, then round the start.
    // NO COUNTERPART: the distance tolerance is gone; test_trail_fractional_start.cpp
    // checks both sides of the price allowance.
    if (std::isnan(call.trail_points) || !std::isnan(booked))
        levels.trail = first_level(call.trail_price, call.trail_points, booked, long_lot);
    // Rule 12b: the only look before inspection is also the best if it starts the trail.
    if (!std::isnan(booked) && (long_lot ? look >= levels.trail : look <= levels.trail)) {
        const double offset = call.trail_offset * kTick;
        const double stop = outward_tick(long_lot ? look - offset : look + offset, !long_lot);
        if (std::isnan(levels.stop) || (long_lot ? stop > levels.stop : stop < levels.stop))
            levels.stop = stop;
    }
    return levels;
}

enum class WalkLeg { Entry, Order, Exit, Waiting };
struct PriceRow {
    std::string id, parent;
    bool buy;
    WalkLeg leg;
    Levels levels;

    bool identifies(const pf_pending_order_v1_t& row) const {
        if (id != row.id || parent != row.from_entry || buy != row.is_long) return false;
        if (leg == WalkLeg::Entry) return row.type == 1;
        if (leg == WalkLeg::Order) return row.type == 3;
        if (row.type != 2) return false;
        // Each named parent has at most one lot. The waiting cover has none.
        return leg == (std::isnan(row.qty) ? WalkLeg::Waiting : WalkLeg::Exit);
    }
};

bool same_double(const double& a, const double& b) {
    // Compare representations, including NaN payloads and signed zero.
    return std::memcmp(&a, &b, sizeof a) == 0;
}
void check_walk(const source::PendingIntentView& view, const std::vector<PriceRow>& expected,
                bool reverse) {
    const int count = view.size();
    if (expected.empty() || count != static_cast<int>(expected.size())) {
        std::fprintf(stderr, "NOT COMPARED: pending rows view=%d expected=%zu\n",
                     count, expected.size());
        CHECK(false);
        return;
    }
    std::vector<bool> seen(expected.size());
    for (int n = 0; n < count; ++n) {
        const int i = reverse ? count - 1 - n : n;
        pf_pending_order_v1_t got{};
        const int copied = view.copy_v1(i, &got);
        CHECK(copied == 0);
        if (copied != 0) {
            std::fprintf(stderr, "NOT COMPARED: row=%d copy status=%d expected=0\n", i, copied);
            continue;
        }
        const auto found = std::find_if(expected.begin(), expected.end(),
            [&](const PriceRow& row) { return row.identifies(got); });
        const auto index = static_cast<std::size_t>(found - expected.begin());
        if (found == expected.end() || seen[index]) {
            std::fprintf(stderr, "NOT COMPARED: row=%d id=%s parent=%s buy=%u identity=%s "
                                 "expected=one unused submission row\n",
                         i, got.id, got.from_entry, static_cast<unsigned>(got.is_long),
                         found == expected.end() ? "unknown" : "duplicate");
            CHECK(false);
            continue;
        }
        seen[index] = true;
        const auto& want = *found;
        Levels levels;
        const int status = view.effective_levels(i, &levels.stop, &levels.limit, &levels.trail);
        CHECK(status == 0);
        if (status != 0) {
            std::fprintf(stderr, "NOT COMPARED: row=%d levels status=%d expected=0\n", i, status);
            continue;
        }
        CHECK(same_double(levels.stop, want.levels.stop));
        CHECK(same_double(levels.limit, want.levels.limit));
        CHECK(same_double(levels.trail, want.levels.trail));
    }
}

void check_projection(const Adapter& adapter, const std::vector<PriceRow>& expected) {
    const auto& view = adapter.pending_intent_view();
    for (const bool reverse : {true, false}) check_walk(view, expected, reverse);
    const int count = view.size();
    for (const int i : {-1, count, count + 1, std::numeric_limits<int>::max()}) {
        pf_pending_order_v1_t got{};
        Levels levels;
        CHECK(view.copy_v1(i, &got) == -1);
        CHECK(view.effective_levels(i, &levels.stop, &levels.limit, &levels.trail) == -1);
        CHECK(view.level_resolved(i) == -1);
    }
    CHECK(view.copy_v1(0, nullptr) == -1);
}

// One call of the timed run, with the arguments that the script gives.
struct Submission {
    int type = 0; // as its row reports it: 1 entry, 2 exit, 3 plain order
    std::string id, parent, comment, group;
    int group_kind = 0;
    bool is_long = false;
    double limit = kNaN, stop = kNaN, trail_points = kNaN, trail_offset = kNaN;
    double qty = kNaN, percent = kNaN;

    void submit(source::PineStrategyHost& host) const {
        if (type == 1)
            host.strategy_entry(id, is_long, limit, kNaN, qty, comment, group, group_kind);
        else if (type == 3)
            host.strategy_order(id, is_long, qty, limit, kNaN, group, group_kind, comment);
        else
            host.strategy_exit(id, parent, limit, stop, trail_points, trail_offset, kNaN, percent,
                               comment, kNaN, group);
    }
};

// Four exits with three prices each, and q - 12 openings at a limit. A waiting exit has all its
// prices on one row, so each one names a parent that is still pending. The openings come first,
// as the view lists them.
std::vector<Submission> timed_calls(std::size_t q) {
    std::vector<Submission> calls;
    const auto labels = [](Submission& call, std::size_t serial) {
        call.comment = std::string(72, 'c') + std::to_string(serial);
        call.group = "oca-" + std::to_string(serial % 3);
        call.limit = 150.0 + static_cast<double>(serial % 9);
    };
    for (std::size_t n = 12; n < q; ++n) {
        Submission call;
        const bool entry = n % 2 == 0;
        call.type = entry ? 1 : 3;
        call.id = "row-" + std::to_string(n);
        labels(call, n);
        call.group_kind = static_cast<int>(n % 3);
        call.is_long = entry;
        const double units = 1.0 + static_cast<double>(n % 7);
        call.qty = entry ? units / 2.0 : units;
        calls.push_back(call);
    }
    for (std::size_t n = 0; n < 12; n += 3) {
        Submission call;
        call.type = 2;
        call.id = "cost-exit-" + std::to_string(n / 3);
        call.parent = "row-" + std::to_string(12 + 2 * (n / 3));
        labels(call, n);
        call.stop = 50.0 + static_cast<double>((n + 1) % 9);
        call.trail_points = 8.25 + static_cast<double>((n + 2) % 4);
        call.trail_offset = 2.0 + static_cast<double>((n + 2) % 3);
        call.percent = 25.0;
        calls.push_back(call);
    }
    return calls;
}

using Clock = std::chrono::steady_clock;
static_assert(Clock::is_steady, "pending walk measurement requires a monotonic clock");
constexpr double kMinimumSampleUs = 20'000.0;
struct Cost {
    double pass_us = 0.0, size_us = 0.0, copy_last_us = 0.0;
    double minimum_sample_us = 0.0;
};
double elapsed_us(Clock::time_point start) {
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count();
}
bool full_pass(const source::PendingIntentView& view,
               const std::vector<pf_pending_order_v1_t>& expected) {
    int copied = 0;
    for (int i = 0; i < view.size(); ++i) {
        pf_pending_order_v1_t got{};
        if (static_cast<std::size_t>(i) >= expected.size()
            || view.copy_v1(i, &got) != 0
            || std::memcmp(&got, &expected[static_cast<std::size_t>(i)],
                           sizeof got) != 0) {
            CHECK(false);
            return false;
        }
        ++copied;
    }
    CHECK(copied == static_cast<int>(expected.size()));
    return copied == static_cast<int>(expected.size());
}

struct TimedCall {
    PositionSide side;
    std::int64_t cycle;
};

// Expected bytes for the timed limit orders and waiting exits.
void cost_row(const Submission& made, pf_pending_order_v1_t& row,
              const TimedCall& call, std::uint64_t number) {
    std::memset(&row, 0, sizeof row);
    row.struct_version = 1;
    row.size = static_cast<std::uint32_t>(sizeof row);
    copy_pending_string(made.id, row.id, &row.id_truncated, &row.id_hash64);
    copy_pending_string(made.parent, row.from_entry, &row.from_entry_truncated,
                        &row.from_entry_hash64);
    copy_pending_string(made.comment, row.comment, &row.comment_truncated, &row.comment_hash64);
    row.type = made.type;
    row.limit_price = made.limit;
    row.stop_price = made.stop;
    row.trail_points = made.trail_points;
    row.trail_offset = made.trail_offset;
    row.trail_price = row.profit_ticks = row.loss_ticks = kNaN;
    row.qty_type = -1;
    row.qty_percent = made.percent;
    const bool waiting = made.type == 2;
    row.qty = made.qty;
    // main's value: the openings specify their working amount; the waiting exits specify only percent.
    // expectation corrected: 0 -> call quantity, because this slot now reports the request.
    row.market_admission_observation_requested_quantity = row.qty;
    row.is_long = made.is_long;
    if (waiting) {
        row.requested_partial = 1;
        row.quantity_intent_kind = 3;
        row.quantity_intent_numerator = made.percent;
        row.quantity_intent_denominator = 100.0;
    } else if (made.type == 3) {
        // derived: a plain order shows the request of its call
        row.quantity_intent_kind = 2;
        row.quantity_intent_units = made.qty;
    }
    // Named exits reduce. An entry or plain order with no group kind
    // joins no group, but its row shows the name the call supplied.
    row.oca_type = waiting ? 2 : made.group_kind;
    copy_pending_string(made.group, row.oca_name,
                        &row.oca_name_truncated, &row.oca_name_hash64);
    copy_pending_string("", row.pine_frozen_market_instruction_target_id,
                        &row.pine_frozen_market_instruction_target_id_truncated,
                        &row.pine_frozen_market_instruction_target_id_hash64);

    // expectation corrected: -1 -> 1, because every timed call follows the seed fill on bar 1.
    row.created_bar = 1;
    row.coof_cascade_seg_i = row.same_id_stop_deferred_close_all_bar = -1;
    row.created_position_side = static_cast<std::int32_t>(call.side);
    // The cycle id held at placement (pineforge.h :1559-:1562).
    row.created_position_cycle_seq = call.cycle;
    row.signal_close_mc_bar = row.dormant_hold_bar = row.dormant_reversal_kill_bar = -1;
    // expectation corrected: 0 -> number, because the seed took ticket 1 and each call took the next.
    row.incarnation = number;
    // expectation corrected: unattributed, -1 -> chart, 1. All calls follow the seed fill on bar 1.
    row.birth_cause = static_cast<std::int32_t>(OrderBirthCause::ChartEvaluation);
    row.birth_bar = 1;
    row.birth_cursor_index = -1;
    // Only the exits report the position at the call. The seed is still open.
    row.created_while_in_position = waiting;
    row.paired_flat_market_own_qty = row.paired_flat_market_signal_close = kNaN;
    row.paired_flat_market_signal_equity = row.paired_flat_market_signal_margin_pct = kNaN;
    row.paired_flat_market_signal_pointvalue = row.paired_flat_market_signal_fx = kNaN;
    row.paired_flat_market_transaction_qty = row.frozen_default_qty = kNaN;
    // Every call sees the one unit the seed holds, openings too.
    row.tv_carry_qty = 1.0;
    // expectation corrected: NaN -> the flat tape's mark and equity. Explicit
    // limits and waiting exits have no default size or currency conversion.
    row.default_stop_placement_qty = kNaN;
    row.default_stop_placement_equity = row.sizing_equity = 1'000'000.0;
    row.default_stop_placement_signal_close = row.sizing_mark = kBars[1].close;
    row.default_stop_sizing_price = row.sizing_price = kBars[1].close;
    row.sizing_fx = 1.0;
    row.explicit_placement_equity = row.explicit_slipped_signal_close = kNaN;
    row.affordability_placement_equity = row.affordability_signal_price = kNaN;
    row.affordability_held_qty = row.signal_close_mc_remaining_qty = kNaN;
    row.sbmt_own_qty = row.sbmt_tx_qty = row.sbmt_close_qty = kNaN;
    row.dormant_original_stop_price = row.dormant_trail_best = row.dormant_trail_best_start = kNaN;
    row.suppressed_close_consumed_ledger_qty = row.suppressed_close_retired_ledger_qty = kNaN;
    row.birth_cursor_price = row.pine_frozen_market_instruction_own_units = kNaN;
    row.pine_frozen_market_instruction_transaction_units = kNaN;
    row.cancellation_close_claim_consumed = row.cancellation_close_claim_retired = kNaN;
    // expectation corrected: absent -> submitted terms, because an exit can wait for its parent.
    row.legs_definition_value_present = waiting;
    row.legs_definition_incarnation = row.legs_definition_revision = waiting ? number : 0;
    row.legs_definition_limit_price = waiting ? made.limit : kNaN;
    row.legs_definition_stop_price = waiting ? made.stop : kNaN;
    row.legs_definition_trail_points = waiting ? made.trail_points : kNaN;
    row.legs_definition_trail_offset = waiting ? made.trail_offset : kNaN;
    row.legs_definition_trail_price = row.legs_definition_profit_ticks = row.legs_definition_loss_ticks = kNaN;
    row.legs_suspension_revival_definition_limit_price = kNaN;
    row.legs_suspension_revival_definition_stop_price = kNaN;
    row.legs_suspension_revival_definition_trail_points = kNaN;
    row.legs_suspension_revival_definition_trail_price = kNaN;
    row.legs_suspension_revival_definition_trail_offset = kNaN;
    row.legs_suspension_revival_definition_profit_ticks = kNaN;
    row.legs_suspension_revival_definition_loss_ticks = kNaN;
    row.legs_suspension_replacement_revival_definition_limit_price = kNaN;
    row.legs_suspension_replacement_revival_definition_stop_price = kNaN;
    row.legs_suspension_replacement_revival_definition_trail_points = kNaN;
    row.legs_suspension_replacement_revival_definition_trail_price = kNaN;
    row.legs_suspension_replacement_revival_definition_trail_offset = kNaN;
    row.legs_suspension_replacement_revival_definition_profit_ticks = kNaN;
    row.legs_suspension_replacement_revival_definition_loss_ticks = kNaN;
    row.legs_last_stage_revival_definition_limit_price = kNaN;
    row.legs_last_stage_revival_definition_stop_price = kNaN;
    row.legs_last_stage_revival_definition_trail_points = kNaN;
    row.legs_last_stage_revival_definition_trail_price = kNaN;
    row.legs_last_stage_revival_definition_trail_offset = kNaN;
    row.legs_last_stage_revival_definition_profit_ticks = kNaN;
    row.legs_last_stage_revival_definition_loss_ticks = kNaN;
    row.legs_suspension_window_best = row.legs_suspension_window_prefix = kNaN;
    row.legs_last_suspend_window_best = row.legs_last_suspend_window_prefix = kNaN;
    row.legs_last_observe_high = row.legs_last_observe_low = kNaN;
    row.legs_suspension_legs_item0 = row.legs_suspension_legs_item1 =
        row.legs_suspension_legs_item2 = UINT32_MAX;
    row.legs_last_suspend_legs_item0 = row.legs_last_suspend_legs_item1 =
        row.legs_last_suspend_legs_item2 = UINT32_MAX;
    row.legs_last_suspend_retire_item0 = row.legs_last_suspend_retire_item1 =
        row.legs_last_suspend_retire_item2 = UINT32_MAX;
    row.legs_last_restore_legs_item0 = row.legs_last_restore_legs_item1 =
        row.legs_last_restore_legs_item2 = UINT32_MAX;
    row.legs_last_cancel_legs_item0 = row.legs_last_cancel_legs_item1 =
        row.legs_last_cancel_legs_item2 = UINT32_MAX;
}

Cost measure(const Adapter& adapter, const std::vector<Submission>& made, std::size_t q,
             const TimedCall& call) {
    std::vector<pf_pending_order_v1_t> expected(made.size());
    // The seed entry took number one, then each submission took one number.
    for (std::size_t i = 0; i < made.size(); ++i) cost_row(made[i], expected[i], call, i + 2);
    CHECK(expected.size() == q - 8);
    Cost result;
    if (expected.empty()) return result;
    const auto& view = adapter.pending_intent_view();
    double best = std::numeric_limits<double>::infinity();
    result.minimum_sample_us = std::numeric_limits<double>::infinity();
    // Best of three samples. Each sample is whole full passes repeated
    // until >=20 ms, then normalized per pass; even a sub-ms Q=257 pass has
    // a >=20 ms timing denominator. Setup is outside.
    for (int trial = 0; trial < 3; ++trial) {
        const auto start = Clock::now();
        std::size_t passes = 0;
        double total = 0.0;
        do {
            if (!full_pass(view, expected)) return result;
            ++passes;
            total = elapsed_us(start);
        } while (total < kMinimumSampleUs);
        best = std::min(best, total / static_cast<double>(passes));
        result.minimum_sample_us = std::min(result.minimum_sample_us, total);
    }
    result.pass_us = best;
    auto start = Clock::now();
    const int size = view.size();
    result.size_us = elapsed_us(start);
    CHECK(size == static_cast<int>(expected.size()));
    pf_pending_order_v1_t last{};
    start = Clock::now();
    const int status = view.copy_v1(static_cast<int>(expected.size() - 1), &last);
    result.copy_last_us = elapsed_us(start);
    CHECK(status == 0);
    CHECK(std::memcmp(&last, &expected.back(), sizeof last) == 0);
    std::printf("pending-walk-cost q=%zu pass_us=%.3f size_us=%.3f copy_last_us=%.3f\n",
                q, result.pass_us, result.size_us, result.copy_last_us);
    std::fflush(stdout);
    return result;
}

class WalkHost final : public source::PineStrategyHost {
public:
    WalkHost(std::size_t q, bool timed, bool pooc = false, bool long_side = true,
             bool coof = false)
        : q_(q), timed_(timed), long_side_(long_side),
          // Rule 12a: "held" books at the first close or next open, with no slippage.
          held_price_(pooc ? kBars[0].close : kBars[1].open),
          // Rule 12b: the fill callback looks at the open; normal calculation at the close.
          look_(coof ? kBars[1].open : kBars[1].close) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 0.0;
        config.pyramiding = static_cast<int>(q + 16);
        config.process_orders_on_close = pooc;
        config.calc_on_order_fills = coof;
        configure_pine_strategy(config);
        set_syminfo_mintick(kTick);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            if (!seeded_) {
                seeded_ = true;
                strategy_entry("held", long_side_, kNaN, kNaN, 1.0);
            }
            return;
        }
        if (pine_bar_index() != 1 || captured) return;
        captured = true;
        CHECK(physical_position().signed_units != 0.0);
        if (timed_) {
            // All timed calls share the position held before submission.
            const TimedCall call{position_side_, position_cycle_seq_};
            const auto made = timed_calls(q_);
            for (const auto& submission : made) submission.submit(*this);
            cost = measure(adapter_, made, q_, call);
            return;
        }
        std::vector<PriceRow> expected;
        const auto submit_exit = [&](const std::string& id, const std::string& parent,
                                     const source::PineExitLevels& call, double booked) {
            strategy_exit(id, parent, call.limit, call.stop, call.trail_points, call.trail_offset,
                          call.trail_price, 100.0, {}, kNaN, {}, call.profit_ticks, call.loss_ticks);
            // Rule 12a: a waiting parent supplies no entry price for distances.
            const auto prices = exit_prices(call, long_side_, booked, look_);
            if (std::isnan(booked)) {
                // No transaction side yet; the waiting row's buy flag is clear.
                expected.push_back({id, parent, false, WalkLeg::Waiting, prices});
            } else {
                // expectation corrected: 2 -> 1, because the exit row includes limit, stop and trail.
                expected.push_back({id, parent, !long_side_, WalkLeg::Exit, prices});
            }
        };
        const auto submit_order = [&](const std::string& id, bool entry, double limit,
                                      double stop = kNaN) {
            if (entry) strategy_entry(id, long_side_, limit, stop, 1.0);
            else strategy_order(id, long_side_, 1.0, limit, stop);
            // Rule 12a: buy stops round up and buy limits down; sells reverse both.
            expected.push_back({id, "", long_side_, entry ? WalkLeg::Entry : WalkLeg::Order,
                                {outward_tick(stop, long_side_), outward_tick(limit, !long_side_),
                                 kNaN}});
        };
        const double limit = long_side_ ? 150.0 : 50.0;
        const double stop = long_side_ ? 50.0 : 150.0;
        submit_exit("public-X", "held", {limit, stop, 8.25, 2.0}, held_price_);
        for (std::size_t n = 0; n < q_; ++n) {
            const std::string id = "public-" + std::to_string(n);
            if (n % 2 == 0)
                submit_order(id, true, long_side_ ? 25.0 : 250.0);
            else submit_order(id, false, long_side_ ? 20.0 : 260.0);
        }
        submit_exit("public-P", "public-0", {limit, stop, 12.25, 3.0}, kNaN);
        submit_order("public-batch", true, kNaN);
        check_projection(adapter_, expected);
    }
    bool captured = false;
    Cost cost;
private:
    std::size_t q_;
    bool timed_, long_side_, seeded_ = false;
    double held_price_, look_;
};

void run_host(WalkHost& host) {
    host.run(kBars, 2, "1", "1");
    CHECK(host.last_error().empty());
    CHECK(host.captured);
}
void oracle_case() {
    for (const std::size_t q : {17U, 65U, 257U}) {
        WalkHost ordinary(q, false);
        run_host(ordinary);
        WalkHost close_short(q, false, true, false);
        run_host(close_short);
        WalkHost fill_recalc(q, false, false, true, true);
        run_host(fill_recalc);
    }
    source::PendingIntentView empty;
    CHECK(empty.size() == 0);
    pf_pending_order_v1_t row{};
    Levels levels;
    CHECK(empty.copy_v1(0, &row) == -1);
    CHECK(empty.effective_levels(0, &levels.stop, &levels.limit, &levels.trail) == -1);
    CHECK(empty.level_resolved(0) == -1);
}
// Same PINEFORGE_*_SCALING_GATE=0 convention as the P7/V19-E ratio rows.
// CMake disables only the final ratio comparison for non-Release libraries.
bool gated() {
    const char* gate = std::getenv("PINEFORGE_PENDING_WALK_SCALING_GATE");
    return !(gate && std::strcmp(gate, "0") == 0);
}
// Rows read by one full pass, for q - 12 openings and four exits with a row
// for each price. A size or a copy reads the rows once, or for each of them
// also all rows before it.
constexpr long double rows_once(long double q) { return 2 * q * q + 184 * q - 1902; }
constexpr long double rows_rescanned(long double q) {
    return 5 * q * q * q / 6 - q * q - 137 * q / 6 - 428;
}
void cost_case(bool growth) {
    WalkHost small(257, true);
    run_host(small);
    WalkHost large(4096, true);
    run_host(large);
    if (!growth) return;
    // This is a TIMING RATIO, not an observed deterministic fetch count.
    // Scans of the rows before each one make size/lookup Theta(Q^2); the
    // literal full pass is then Theta(Q^3). Without those scans each call is
    // Theta(Q) and the pass Theta(Q^2). The two counts above are exact for a
    // walk over separate queues, which is how the pending rows were once
    // found. They keep the bound at the value it was recorded with. Use their
    // finite-Q growth factors, not rounded asymptotes: Q2/Q1=4096/257 is
    // slightly below 16, so simply sqrt((Q2/Q1)^2 * (Q2/Q1)^3) would give
    // slightly LESS than 4x margin. The geometric mean of the two growth
    // factors gives >4x room on BOTH sides for this population.
    // Lab raw port growth was 160.5-166.1 versus bound 886.74 and model
    // 193.3; raw old growth was 4,043 (round-0 test) and 4,218 (prior scan
    // restored), versus model 4,068. The raw margins are at least 5.3x on
    // the green side and 4.56x on the red side.
    // A host whose memory hierarchy makes the 4096-row pass >5x worse per
    // row than the 257-row pass can make the gate flap. Enforce it only in
    // Release: Debug assertions and sanitizer instrumentation can distort
    // these timing margins. No measured timing chooses the threshold. Every
    // sample has >=20 ms of complete passes, best of three at both sizes.
    constexpr long double port_growth = rows_once(4096) / rows_once(257);
    constexpr long double old_growth = rows_rescanned(4096) / rows_rescanned(257);
    const long double threshold = std::sqrt(port_growth * old_growth);
    CHECK(small.cost.minimum_sample_us >= kMinimumSampleUs);
    CHECK(large.cost.minimum_sample_us >= kMinimumSampleUs);
    CHECK(small.cost.pass_us > 0.0 && large.cost.pass_us > 0.0);
    const double observed = large.cost.pass_us / small.cost.pass_us;
    std::printf("pending-walk-growth ratio=%.3f bound=%.3Lf "
                "model_port=%.3Lf model_old=%.3Lf minimum_sample_us=%.0f\n",
                observed, threshold, port_growth, old_growth, kMinimumSampleUs);
    if (!gated()) {
        std::printf("  (ratio not gated: non-Release library)\n");
        return;
    }
    CHECK(observed <= threshold);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s pending_walk_oracle|pending_walk_cost|"
                             "pending_walk_growth\n", argv[0]);
        return 2;
    }
    if (std::strcmp(argv[1], "pending_walk_oracle") == 0) oracle_case();
    else if (std::strcmp(argv[1], "pending_walk_cost") == 0) cost_case(false);
    else if (std::strcmp(argv[1], "pending_walk_growth") == 0) cost_case(true);
    else {
        std::fprintf(stderr, "unknown pending walk case: %s\n", argv[1]);
        return 2;
    }
    std::printf("%s: %d checks, %d failures\n", argv[1], checks, failures);
    return failures == 0 ? 0 : 1;
}
