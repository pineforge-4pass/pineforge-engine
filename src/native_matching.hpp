#pragma once

// Private R2 path geometry. Driver delivery and the consumer matcher include
// this header; it is not a public native API and does not own working-request
// state, fees, or settlement.

#include <pineforge/native_order.hpp>
#include <pineforge/native_run_spec.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>

namespace pineforge {
inline namespace engine_script_run_v23 {
namespace native_matching {

inline std::uint64_t double_bits(double value) noexcept {
    static_assert(sizeof(double) == sizeof(std::uint64_t), "native binary64 width");
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

inline bool finite_positive(double v) noexcept {
    return std::isfinite(v) && v > 0.0;
}

inline std::optional<double> t_for_price(double from, double to, double price) noexcept {
    const double denom = to - from;
    if (denom == 0.0) {
        if (price == from) return 0.0;
        return std::nullopt;
    }
    const double t = (price - from) / denom;
    if (!std::isfinite(t)) return std::nullopt;
    return t;
}

// --- Instrument price grid (NativeRunSpec::price_grid) ---------------------
// Generic tick-ladder arithmetic. Every entry point is an identity on a
// nonfinite price or a nonpositive tick, so a host that leaves the grid unset
// keeps the kernel's unquantized prices.
//
// The allowance on the directional forms is a billionth of a tick: a computed
// level that lands one rounding step off an exact tick keeps that tick instead
// of jumping a whole one. Nearest rounding needs none, a billionth being far
// inside the half tick it would have to cross.
//
// A ladder price is a fixed point of the grid. A level that is bit for bit one
// of the two spellings of its ladder point -- k * tick, or k / n for a decimal
// tick 1 / n, which is what a decimal literal parses to -- has the index k
// without a look at the quotient's last bit (the allowance alone misses it from
// k ~ 1.7e7 on), and the directional forms hand such a price back unchanged
// instead of spelling it as k * tick, one rounding step away. Off the ladder
// the allowance decides.
inline constexpr double kGridBoundaryTicks = 1e-9;

inline bool grid_active(double tick) noexcept {
    return std::isfinite(tick) && tick > 0.0;
}

// The ladder index of a price that IS a ladder point, NaN otherwise. Both
// spellings of the point are recognized; the decimal one only when 1 / tick
// is an integer to within a band of 1e-6.
inline double grid_exact_index(double price, double tick) noexcept {
    if (!std::isfinite(price) || !grid_active(tick)) return std::numeric_limits<double>::quiet_NaN();
    const double k = std::round(price / tick);
    if (k * tick == price) return k;
    const double inverse = 1.0 / tick;
    const double n = std::round(inverse);
    if (n > 0.0 && std::abs(inverse - n) <= 1e-6 * n && k / n == price) return k;
    return std::numeric_limits<double>::quiet_NaN();
}

inline double grid_index_up(double price, double tick) noexcept {
    const double exact = grid_exact_index(price, tick);
    if (!std::isnan(exact)) return exact;
    return std::ceil(price / tick - kGridBoundaryTicks);
}

inline double grid_index_down(double price, double tick) noexcept {
    const double exact = grid_exact_index(price, tick);
    if (!std::isnan(exact)) return exact;
    return std::floor(price / tick + kGridBoundaryTicks);
}

// A ladder point, spelled so that no rounding step hides it from the side it is
// reached from. Its two spellings, k * tick and k / n for a decimal tick 1 / n,
// can differ by one step. A level the kernel puts ON the ladder names the outer
// of the two on the reachable side (the higher for a `price <= level` region,
// the lower for a `price >= level` one), so a print that IS the point lies
// inside the region under either spelling. The band is for a tick that has come
// through a float: 0.01f misses 1 / 100 by 2e-8 of it, and 100 is its tick 10,000
// all the same. internal::decimal_tick_price has none and spells that tick k * tick.
inline double grid_ladder_price(double index, double tick, bool le) noexcept {
    const double product = index * tick;
    if (!grid_active(tick) || !std::isfinite(product)) return product;
    const double inverse = 1.0 / tick;
    const double n = std::round(inverse);
    if (!(n > 0.0) || std::abs(inverse - n) > 1e-6 * n) return product;
    const double quotient = index / n;
    if (!std::isfinite(quotient)) return product;
    return le ? std::max(product, quotient) : std::min(product, quotient);
}

// Nearest tick, ties away from zero. Spelled as the product on purpose: the
// sizing rule SizePrice::SignalOnTick pins this exact form.
inline double grid_round_half_up(double price, double tick) noexcept {
    if (!std::isfinite(price) || !grid_active(tick)) return price;
    return std::round(price / tick) * tick;
}

// The tick on one named side of the price; a ladder price is its own tick.
inline double grid_round_directional(double price, double tick, bool up) noexcept {
    if (!std::isfinite(price) || !grid_active(tick)) return price;
    if (!std::isnan(grid_exact_index(price, tick))) return price;
    return (up ? grid_index_up(price, tick) : grid_index_down(price, tick)) * tick;
}

// The tick on which a level stands, the next one that a price on its way up (or down)
// comes to. Below zero the size of the level counts in the same way and the sign is
// turned: on a tick of 1 a level of -18.4 stands on -19 on the way up and on -18 down.
inline double grid_level_tick(double level, double tick, bool up) noexcept {
    return std::copysign(grid_round_directional(std::abs(level), tick, up), level);
}

// Quantized-path trigger test. A zero tick leaves every raw level as its own
// threshold, so the default matcher arithmetic is unchanged by construction.
struct GridThreshold {
    double tick = 0.0;
    bool half_up = true;
};

// The grid on which a run counts its levels and its prints. Only the trigger
// grid has one.
inline GridThreshold trigger_grid(const NativeRunSpec& spec) noexcept {
    return {spec.price_grid == NativePriceGrid::QuantizeFillsAndTriggers ? spec.price_tick : 0.0,
            spec.grid_rounding == NativeGridRounding::HalfUp};
}

// Region is price <= level when le is true, otherwise price >= level.
inline bool in_region(double price, double level, bool le) noexcept {
    return le ? price <= level : price >= level;
}

// The last raw price, seen from inside, that its own rounding still puts into the closed
// region bounded by this tick (index <= for le, >= otherwise). So to compare a raw price
// with it is to count that price. With HalfUp the region goes half a tick beyond the tick,
// and a tie goes away from zero. With Directional it goes on to the next tick, but for a
// billionth of a tick.
inline double grid_tick_threshold(double index, bool le, const GridThreshold& grid) noexcept {
    const double out = le ? 1.0 : -1.0, next = index + out;
    const double outward = out * std::numeric_limits<double>::infinity();
    // The last quotient of a price with the tick that counts inside.
    double last = grid.half_up ? index + out * 0.5 : next - out * kGridBoundaryTicks;
    if (!grid.half_up || std::round(last) != index) last = std::nextafter(last, index);
    // Its product with the tick is the last price that has it, or a neighbour of that price:
    // both are rounded only once.
    const auto inside = [&](double price) noexcept { return in_region(price / grid.tick, last, le); };
    double price = last * grid.tick;
    if (!inside(price)) price = std::nextafter(price, -outward);
    else if (const double beyond = std::nextafter(price, outward); inside(beyond)) price = beyond;
    // The next tick has its own count in either spelling. Past 2^53 ticks there is none.
    if (grid.half_up || next == index) return price;
    const double before = std::nextafter(grid_ladder_price(next, grid.tick, !le), -outward);
    return le ? std::min(price, before) : std::max(price, before);
}

// The raw price from which a level is reached: the threshold of the tick on
// which it stands (grid_level_tick).
inline double grid_region_threshold(
        double level, bool le, const GridThreshold& grid) noexcept {
    if (!std::isfinite(level) || !grid_active(grid.tick)) return level;
    const double size = std::abs(level);
    const double index = le ? grid_index_down(size, grid.tick) : grid_index_up(size, grid.tick);
    return grid_tick_threshold(std::copysign(index, level), le, grid);
}

// --- What an activation reports ---------------------------------------------
// Whether a level is reached is asked once, by the order machine. The journal
// writes the print of that answer.
//
// The quantized print of a reached activation. On a crossing (the print is
// the level) it is the level's own ladder point: the level when it is one,
// else the enclosing tick on the region's side, which is where a quantized
// path first stands inside the region under either rounding. Otherwise it is
// the print's tick: the nearest under HalfUp, the enclosing tick on the
// region's side under Directional. Identity without a grid.
inline double grid_reached_print(double reached, double level, bool le,
                                 const GridThreshold& grid = {}) noexcept {
    if (!std::isfinite(reached) || !grid_active(grid.tick)) return reached;
    if (reached == level) return grid_level_tick(level, grid.tick, !le);
    if (grid.half_up) return grid_round_half_up(reached, grid.tick);
    return grid_round_directional(reached, grid.tick, !le);
}

// A trail's running best on the quantized path: a sell trail's best is a high
// and extends upward, a buy trail's best is a low and extends downward, so
// the Directional tick is on the favourable side. Identity without a grid.
inline double grid_best_print(double price, bool buy, const GridThreshold& grid = {}) noexcept {
    if (!std::isfinite(price) || !grid_active(grid.tick)) return price;
    if (grid.half_up) return grid_round_half_up(price, grid.tick);
    return grid_round_directional(price, grid.tick, !buy);
}

// The print with which a trail starts: the one that reached its start, or with
// no start of its own the first one it sees.
inline double trail_start_print(const native_order::Trail& trail, double reached, bool buy,
                                const GridThreshold& grid = {}) noexcept {
    return trail.arm_price ? grid_reached_print(reached, *trail.arm_price, /*le=*/buy, grid)
                           : grid_best_print(reached, buy, grid);
}

// A trail's best at its start. A seed is one more price that it has seen: the
// favourable one of the two counts.
inline double first_trail_best(const native_order::Trail& trail, double start_print, bool buy,
                               const GridThreshold& grid = {}) noexcept {
    if (!trail.best_seed) return start_print;
    const double seed = grid_best_print(*trail.best_seed, buy, grid);
    return buy ? std::min(start_print, seed) : std::max(start_print, seed);
}

inline double protect_limit(double slipped, double limit, bool buy) noexcept {
    return buy ? std::min(slipped, limit) : std::max(slipped, limit);
}

// A trailing stop that stands a whole number of ticks from a best that is
// itself a ladder point IS the ladder point that many ticks away (the
// integer-tick trailing stop). The subtraction cannot name it: 11.44 - 5 * 0.01 is
// 11.389999999999998792, one binary64 ULP under 11.390000000000000568, so a
// print that IS 11.39 never reaches a stop the run put five ticks under
// 11.44. Both ends are decimal numbers the host measured on its own ladder,
// and the ladder index is the only exact arithmetic between them.
//
// It is the LEVEL that moves, not the comparison, and only where the ladder
// names it: a best inside a tick cell, an offset that is not a whole number
// of ticks, and a run that declares no price tick are not ladder distances
// and keep the raw subtraction. Nor is this a quantization of the stop --
// nothing is rounded ONTO the ladder, a level already on it is merely spelled
// without the ULP. Returns false when the ladder does not name the level,
// leaving the caller's raw arithmetic in force.
inline bool ladder_trail_stop(double best, double offset, bool buy, double tick,
                              double* stop_out) noexcept {
    if (!grid_active(tick)) return false;
    const double best_index = grid_exact_index(best, tick);
    if (std::isnan(best_index)) return false;
    const double offset_index = grid_exact_index(offset, tick);
    if (std::isnan(offset_index) || !(offset_index >= 1.0)) return false;
    const double stop = grid_ladder_price(
        buy ? best_index + offset_index : best_index - offset_index, tick, !buy);
    if (!std::isfinite(stop)) return false;
    if (stop_out) *stop_out = stop;
    return true;
}

// Sell trail: stop = best - offset. Buy trail: stop = best + offset.
// A zero offset is the "ride the best" spelling, and an offset too small to
// move the stop is another: the stop IS the best, and the exit is the first
// move strictly past it (grid_stop_threshold). Returns false on a nonfinite or
// negative offset or an overflowed level. A finite nonpositive stop
// is still reported; callers do not clamp it.
// `ladder_tick` is the run's own declared price tick (NativeRunSpec::price_tick),
// whatever the quantization mode: a stop it names a whole number of ticks away
// from a best on the ladder is that ladder point (ladder_trail_stop). Zero --
// the default every caller without a ladder keeps -- is the raw subtraction.
inline bool checked_trail_stop(double best, double offset, bool buy, double* stop_out,
                               double ladder_tick = 0.0) noexcept {
    if (stop_out) *stop_out = std::numeric_limits<double>::quiet_NaN();
    if (!std::isfinite(best) || !std::isfinite(offset) || offset < 0.0) return false;
    double stop = buy ? best + offset : best - offset;
    if (!std::isfinite(stop)) return false;
    double ladder = 0.0;
    if (ladder_trail_stop(best, offset, buy, ladder_tick, &ladder)) stop = ladder;
    if (stop_out) *stop_out = stop;
    return true;
}

// The ladder index of a best on the quantized path (grid_best_print's index):
// exact on the ladder, else the nearest under HalfUp and the favourable
// enclosing tick under Directional.
inline double grid_best_index(double best, bool buy, const GridThreshold& grid) noexcept {
    const double exact = grid_exact_index(best, grid.tick);
    if (!std::isnan(exact)) return exact;
    if (grid.half_up) return std::round(best / grid.tick);
    return buy ? grid_index_down(best, grid.tick) : grid_index_up(best, grid.tick);
}

// The raw price from which a stop counts. That of a trail can lie on the tick of
// its best price, with no distance or one too small to leave that tick. It then
// rides the best: only a price strictly past it ends the ride, on a grid one that
// counts as the next tick beyond the best.
inline double grid_stop_threshold(double stop, std::optional<double> best, bool buy,
                                  const GridThreshold& grid) noexcept {
    const bool le = !buy;
    const double own = grid_region_threshold(stop, le, grid);
    if (!best || !grid_active(grid.tick) || !in_region(*best, own, le)) return own;
    return grid_tick_threshold(grid_best_index(*best, buy, grid) + (buy ? 1.0 : -1.0), le, grid);
}

// A transaction can reduce a position without being a closing request.
// Use the declared intent, including when an owner supplies the price.
inline bool closes_only(const native_order::OrderIntent& intent) noexcept {
    const auto* sized = std::get_if<native_order::HostSized>(&intent);
    return std::holds_alternative<native_order::Reduce>(intent)
        || std::holds_alternative<native_order::Flatten>(intent)
        || (sized && sized->kind == native_order::HostSizedKind::Close);
}

// The units that an order names itself, if it names any: those of a trade, with their sign,
// or those of a close.
template <class Intent>
auto named_units(Intent& intent) noexcept {
    auto* flow = std::get_if<native_order::Transact>(&intent);
    auto* reduce = std::get_if<native_order::Reduce>(&intent);
    auto* part = reduce ? std::get_if<native_order::ExplicitUnits>(&reduce->size) : nullptr;
    return flow ? &flow->signed_units : part ? &part->units : nullptr;
}

// A trail only closes, also on an order that names units.
inline bool closes_only(const native_order::Request& request) noexcept {
    return closes_only(request.intent)
        || (std::holds_alternative<native_order::Transact>(request.intent)
            && std::holds_alternative<native_order::Trail>(request.trigger));
}

// Is this order in no group, no child and no close of named openings, alone in its batch and
// without a rank?
inline bool alone_in_queue(const native_order::Request& request) noexcept {
    const auto& rank = request.fill_priority;
    return std::holds_alternative<native_order::Independent>(request.owner)
        && std::holds_alternative<native_order::NoGroup>(request.group)
        && !(request.batch | rank.open | rank.path);
}

// Such an order at market: a trade in units of its own, or a close of so many units or of
// everything.
inline bool alone_at_market(const native_order::Request& request) noexcept {
    return std::holds_alternative<native_order::Market>(request.trigger) && alone_in_queue(request)
        && std::holds_alternative<native_order::Absolute>(request.anchor)
        && (std::holds_alternative<native_order::Flatten>(request.intent)
            || named_units(request.intent));
}

// The order_trait bits of an order, for the row that its definition is written into.
inline std::uint8_t order_traits(const native_order::RequestDefinition& definition) noexcept {
    namespace no = native_order;
    const auto& r = definition.request;
    const auto* reduce = std::get_if<no::Reduce>(&r.intent);
    const auto* limit = std::get_if<no::Limit>(&r.trigger);
    const bool closes = closes_only(r);
    const bool stop_limit = std::holds_alternative<no::StopLimit>(r.trigger);
    const bool host_sized = std::holds_alternative<no::HostSized>(r.intent);
    unsigned traits = closes ? no::order_trait::closes : 0;
    if (host_sized || std::holds_alternative<no::Sized>(r.intent)
        || std::holds_alternative<no::ReverseTo>(r.intent)
        || (reduce && std::holds_alternative<no::ScopeFraction>(reduce->size)))
        traits |= no::order_trait::sized_at_fill;
    if (host_sized || std::holds_alternative<no::BindOpenings>(r.owner)
        || std::holds_alternative<no::WaitForApplied>(r.owner))
        traits |= no::order_trait::cut_at_turn;
    if (stop_limit || (limit && !limit->fill_through)) traits |= no::order_trait::limited;
    if (reduce && std::holds_alternative<no::ExplicitUnits>(reduce->size))
        traits |= no::order_trait::names_cut;
    if (definition.origin == no::RequestOrigin::KernelLiquidation)
        traits |= no::order_trait::margin_sale;
    return static_cast<std::uint8_t>(traits);
}

inline bool has_trait(const native_order::LiveRequest& live, std::uint8_t trait) noexcept {
    assert(live.traits == order_traits(*live.definition));
    return (live.traits & trait) != 0;
}

inline bool closes_only(const native_order::LiveRequest& live) noexcept {
    return has_trait(live, native_order::order_trait::closes);
}

// Can this close take what is held on that side? One that names units closes
// the other side of its own alone: a sale what is long, a purchase what is short.
inline bool closes_side(const native_order::OrderIntent& intent, bool held_long) noexcept {
    const auto* units = std::get_if<native_order::Transact>(&intent);
    return !units || (units->signed_units < 0.0) == held_long;
}

// The price of an order that waits for one price alone.
template <class Words>
auto* own_price(Words& trigger) noexcept {
    auto* limit = std::get_if<native_order::Limit>(&trigger);
    auto* stop = std::get_if<native_order::Stop>(&trigger);
    return limit ? &limit->price : stop ? &stop->price : nullptr;
}

// What a call for nothing new but a price writes over in the definition of its order.
// Everything else there stays as it was.
struct CallWords {
    // That of the handle, or of an order that has kept its handle its priority. And that of
    // the handle before it; 0: there was none.
    std::uint64_t number, predecessor;
    native_order::Birth birth;
    std::uint64_t call_ordinal;
    double price; // 0 for an order without one of its own
};
[[gnu::always_inline]] inline CallWords call_words(const native_order::RequestDefinition& words) noexcept {
    const double* const price = own_price(words.request.trigger);
    return {words.priority ? words.priority : words.handle.incarnation,
            words.predecessor ? words.predecessor->incarnation : 0,
            words.birth, words.request.call_ordinal, price ? *price : 0.0};
}
// The number of the handle under such a call. No call writes over a handle that was kept.
inline std::uint64_t handle_number(const native_order::RequestDefinition& words,
                                   const CallWords& call) noexcept {
    return words.priority ? words.handle.incarnation : call.number;
}

}  // namespace native_matching
}  // inline namespace engine_script_run_v23
}  // namespace pineforge
