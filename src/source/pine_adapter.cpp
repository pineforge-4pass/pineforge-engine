#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_input_domain.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/compat/pine/market_admission.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/quantity_intent.hpp>
#include "pine_cohort_exposure.hpp"
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../engine_internal.hpp"
#include "../engine_value_invalid.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_matching.hpp"
#include <pineforge/compat/pine/trail_ticks.hpp>
#include "../timezone.hpp"
#include "pine_host_reads.hpp"
#include "pine_quiet_bar.hpp"
#include "../compat/pine/callback_lifecycle_rules.hpp"
#include "pine_run_failure.hpp"
#include "pine_checked_arith.hpp"
#include "command_scratch_run.hpp"
#include "pine_command_scratch_production.hpp"
#include "../command_scratch_cache.hpp"
#include "pine_sequence_cache_observer.hpp"
#include "exit_scratch_versions_production.hpp"
#include "pine_value_admission.hpp"
#include "pine_position_tail.hpp"
#include "pine_position_tail_binding.hpp"
#include "pine_position_tail_summary.hpp"
#include "pine_source_key_test.hpp"
// Only an adapter TU using the existing observation seam selects the
// counting instantiations. Normal builds select the empty diagnostic tag.
#ifndef PINEFORGE_POSITION_TAIL_DIAGNOSTICS
#ifdef PINEFORGE_POSITION_TAIL_OBSERVE
#define PINEFORGE_POSITION_TAIL_DIAGNOSTICS \
    ::pineforge::source::detail::PositionTailDiagnostics
#else
#define PINEFORGE_POSITION_TAIL_DIAGNOSTICS \
    ::pineforge::source::detail::PositionTailNoDiagnostics
#endif
#endif

// Compile-time observation only, as for the position-tail seam above. No
// environment variable, strategy input or test population selects a path.
#ifndef PINEFORGE_TAIL_WORK
#define PINEFORGE_TAIL_WORK(site, count) ((void)0)
#endif
// Separate from the retirement-loop observer's fixed site vocabulary.
// Overrides observe lookup work only; the default has no storage or I/O.
#ifndef PINEFORGE_LOOKUP_INDEX_WORK
#define PINEFORGE_LOOKUP_INDEX_WORK(site, owner, run, count) ((void)0)
#endif
#ifndef PINEFORGE_RETIREMENT_OBSERVE
#define PINEFORGE_RETIREMENT_OBSERVE(rows, cycle, askable, roots, candidates, first) ((void)0)
#endif

#include <algorithm>
#include <atomic>
#include <array>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <typeinfo>
#include <utility>

namespace pineforge::source {

#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
namespace {
thread_local double (*adapter_execution_value_fixture)(const char*, double) = nullptr;
}
void fixture_adapter_execution_values(double (*fixture)(const char*, double)) noexcept {
    adapter_execution_value_fixture = fixture;
}
#endif
bool PineExecutionAdapter::modeled_input() const {
    if (input_scheduler_ && input_scheduler_->input_is_observed_ticks()) {
        return false;
    }
    const auto* point = host_ ? detail::callback_point(*host_) : nullptr;
    return modeled_pine_input(point
        ? point->decision.coordinate.provenance : NativePriceProvenance::Calculation);
}

namespace {

void throw_timeframe_refusal(const NativeRunSpec&, NativeRunSpecValidation);
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
bool source_stop_entry(const PlacementSnapshot&) noexcept;

using detail::ExitCommentOwner;
using detail::PineExitCommentDefinition;
using CommentLookup = detail::ExitCommentKey<std::string_view>;
CommentLookup comment_key(ExitCommentOwner owner, const SourceId& id, const SourceId& entry) {
    return {owner, id, entry, PineOrderFamily::Entry, 0, 0, 0};
}
CommentLookup comment_key(const PlacementSnapshot& row) {
    return {ExitCommentOwner::Placement, row.source_id, row.from_entry, row.family,
            row.command_sequence, row.command_ordinal, row.command_ordinal ? row.source_sequence : 0};
}



template<class Visit> void visit_bound_openings(const native_order::BindOpenings&, const Visit&);
void check_slippage_fill_price(double value, bool has_basis) {
    if (has_basis && !std::isfinite(value)) {
        engine_command_value_invalid_or_count("slippage.fill_price", EngineValueStage::slippage,
                                              EngineValueReason::numeric_overflow);
    }
}

#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
double fixture_adapter_execution_value(const char* site, double value) {
    return adapter_execution_value_fixture ? adapter_execution_value_fixture(site, value) : value;
}
#endif

bool same_double_bits(double left, double right) noexcept {
    std::uint64_t left_bits = 0;
    std::uint64_t right_bits = 0;
    std::memcpy(&left_bits, &left, sizeof(left_bits));
    std::memcpy(&right_bits, &right, sizeof(right_bits));
    return left_bits == right_bits;
}


// Every leg of an exit's lifecycle retired: the script withdrew the exit
// (strategy.cancel / strategy.cancel_all, retire_cancelled_exits), a state no
// suspension produces (Suspend retires at most the trail leg). No margin call
// revives such an exit.
bool withdrawn(const exit_legs::Lifecycle& legs) noexcept {
    return legs.retired(exit_legs::Leg::Stop) && legs.retired(exit_legs::Leg::Limit)
        && legs.retired(exit_legs::Leg::Trail);
}

native_order::CloseOrder lot_close_order(const PineStrategyConfig& config) noexcept {
    return config.close_entries_rule_any ? native_order::CloseOrder::OwnFirst
                                        : native_order::CloseOrder::OldestFirst;
}

// Named tick brackets settle FIFO unless the close rule selects the opening.
// Waiting percentage legs also carry per_entry_origin, but bind bracket_origin.
bool named_tick_child(const PlacementSnapshot& row) noexcept {
    return !row.from_entry.empty() && row.per_entry_origin != 0
        && row.bracket_origin.incarnation == 0;
}


// A filled named origin-free limit has no consumed-origin reader. Even if a
// later reversal suspends it, margin revival cannot execute it: both the placed
// and inherited lifecycle definitions lack a stop (and every loss/trail input).
// Global rows must stay: the revival's supersession walk reads them, while K3
// only supplies witnesses for named exits. Do not infer safety from !live alone:
// cancelled stops and dormant replacements can still revive. K2/K3 may
// nevertheless need a named filled limit as another row's supersessor.
bool unbound_limit_without_revival(const PlacementSnapshot& row) noexcept {
    const auto& levels = row.exit_levels;
    const auto no_protection = [](const exit_legs::Prices& prices) {
        return std::isnan(prices.stop_price) && std::isnan(prices.loss_ticks)
            && std::isnan(prices.trail_points) && std::isnan(prices.trail_price)
            && std::isnan(prices.trail_offset);
    };
    const auto& suspension = row.legs.suspension();
    return row.family == PineOrderFamily::ExitLimit && !row.from_entry.empty()
        && row.bracket_origin.incarnation == 0 && row.per_entry_origin == 0
        && !row.pending_bound_exit && !row.legs.pending_replacement()
        && std::isnan(levels.stop) && std::isnan(levels.loss_ticks)
        && std::isnan(levels.trail_points) && std::isnan(levels.trail_price)
        && std::isnan(levels.trail_offset)
        && no_protection(row.legs.prices())
        && (!suspension || !suspension->revival_definition
            || no_protection(suspension->revival_definition->prices()));
}

bool filled_limit_without_revival(const PlacementSnapshot& row) noexcept {
    return row.filled_exit && unbound_limit_without_revival(row);
}

// Order-independent keyed fold: only immutable archive records enter it.
// XOR permits exact removal on restore/cancel without replaying history.
std::uint64_t settled_bracket_hash(std::uint64_t key, const BracketRoster::Settled& row) {
    BrokerStateHashSink f;
    f.u(key); f.u(row.last); f.u(row.count); f.u(row.digest);
    return f.h;
}

// Temporary selections use positive scopes. A later cancellation or reissue
// can still name an ended order, so its prefix belongs to the run. Keep only
// the three scalar words; the run already owns the identity.
constexpr std::uint64_t kSettledScope = 0;
using SettledWords = std::array<std::uint64_t, 3>;

bool finite_positive(double value) noexcept {
    return std::isfinite(value) && value > 0.0;
}


// Only an entry can name a cash or equity budget instead of contracts.
bool has_requested_units(const PlacementSnapshot& row) noexcept {
    return std::isfinite(row.requested_qty)
        && (row.family != PineOrderFamily::Entry || row.qty_type < 0
            || row.qty_type == static_cast<int>(QtyType::FIXED));
}


// ab9714be pine_strategy_commands.cpp:533-537: a non-NaN limit/stop is a
// present price level, including 0.0.
bool price_present(double value) noexcept { return !std::isnan(value); }


bool source_stop_limit_order(const PlacementSnapshot& snapshot) noexcept {
    return (snapshot.family == PineOrderFamily::Entry
            || snapshot.family == PineOrderFamily::Order)
        && finite_positive(snapshot.exit_levels.limit)
        && finite_positive(snapshot.exit_levels.stop)
        && !finite_positive(snapshot.forced_execution_price);
}

std::uint64_t fnv_append(std::uint64_t value, const void* bytes, std::size_t size) noexcept {
    const auto* p = static_cast<const unsigned char*>(bytes);
    for (std::size_t i = 0; i < size; ++i) {
        value ^= p[i];
        value *= 1099511628211ULL;
    }
    return value;
}

std::uint64_t fnv_string(std::string_view value) noexcept {
    return fnv_append(1469598103934665603ULL, value.data(), value.size());
}

// java.lang.String.hashCode of a UTF-8 id: h = 31 * h + u over its UTF-16 code
// units, wrapping at 32 bits. False for a malformed UTF-8 sequence: a bad lead
// or continuation byte, an overlong form, an encoded surrogate or a code point
// past U+10FFFF (none of which a Pine string can hold).
bool java_string_hash(std::string_view text, std::uint32_t& hash) noexcept {
    std::uint32_t h = 0;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        std::uint32_t point = 0;
        std::size_t width = 0;
        if (lead < 0x80) { point = lead; width = 1; }
        else if ((lead & 0xE0) == 0xC0) { point = lead & 0x1FU; width = 2; }
        else if ((lead & 0xF0) == 0xE0) { point = lead & 0x0FU; width = 3; }
        else if ((lead & 0xF8) == 0xF0) { point = lead & 0x07U; width = 4; }
        else return false;
        if (i + width > text.size()) return false;
        for (std::size_t k = 1; k < width; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0) != 0x80) return false;
            point = (point << 6) | (next & 0x3FU);
        }
        if ((width == 2 && point < 0x80U) || (width == 3 && point < 0x800U)
            || (width == 4 && (point < 0x10000U || point > 0x10FFFFU))
            || (point >= 0xD800U && point <= 0xDFFFU)) {
            return false;
        }
        i += width;
        if (point >= 0x10000U) {
            point -= 0x10000U;
            h = 31U * h + (0xD800U + (point >> 10));
            h = 31U * h + (0xDC00U + (point & 0x3FFU));
        } else {
            h = 31U * h + point;
        }
    }
    hash = h;
    return true;
}

void copy_pending_string(std::string_view value, char* out, std::uint8_t* truncated,
                         std::uint64_t* hash) noexcept {
    *hash = fnv_string(value);
    const std::size_t size = std::min<std::size_t>(value.size(), 63U);
    if (size != 0) std::memcpy(out, value.data(), size);
    out[size] = '\0';
    *truncated = value.size() > size ? 1U : 0U;
}

void copy_pending_prefixed_string(std::string_view prefix, std::string_view value,
                                  char* out, std::uint8_t* truncated,
                                  std::uint64_t* hash) noexcept {
    // The public mirror is callable with allocation disabled. Hash and copy
    // the synthetic close prefix in-place instead of materializing a string.
    std::uint64_t digest = fnv_append(
        1469598103934665603ULL, prefix.data(), prefix.size());
    *hash = fnv_append(digest, value.data(), value.size());
    const std::size_t total = prefix.size() + value.size();
    const std::size_t prefix_size = std::min<std::size_t>(prefix.size(), 63U);
    if (prefix_size != 0) std::memcpy(out, prefix.data(), prefix_size);
    const std::size_t value_size = std::min<std::size_t>(
        value.size(), 63U - prefix_size);
    if (value_size != 0)
        std::memcpy(out + prefix_size, value.data(), value_size);
    out[prefix_size + value_size] = '\0';
    *truncated = total > prefix_size + value_size ? 1U : 0U;
}

int mirror_order_type(PineOrderFamily family) noexcept {
    switch (family) {
    case PineOrderFamily::Entry: return 1;
    case PineOrderFamily::Order: return 3;
    case PineOrderFamily::Close:
    case PineOrderFamily::CloseAll:
    case PineOrderFamily::ExitLimit:
    case PineOrderFamily::ExitStop:
    case PineOrderFamily::ExitTrail: return 2;
    case PineOrderFamily::Margin:
    case PineOrderFamily::Risk: return 0;
    }
    return 0;
}

std::uint64_t source_key(const SourceId& left, const SourceId& right) noexcept {
    std::uint64_t value = fnv_string(left);
    const char separator = '\0';
    value = fnv_append(value, &separator, sizeof(separator));
    return detail::source_key_test_mask(fnv_append(value, right.data(), right.size()));
}

double nearest_tick(double value, double tick) noexcept {
    return order_action::nearest_tick(value, tick, 0.0).mark;
}

// The grid index k = floor(p / mintick + 0.5) re-derived as the decimal
// quotient k / (1 / mintick), never the n * mintick product: a function of k
// alone, so two prints on one grid point compare equal and a limit level on
// the grid is never crossed by a ULP.
double source_decimal_tick(double value, double tick) noexcept {
    if (!std::isfinite(value) || !finite_positive(tick)) return value;
    return internal::decimal_tick_price(std::floor(value / tick + 0.5), tick);
}

double source_bar_fill_tick(double value, double tick) noexcept {
    if (!std::isfinite(value) || !finite_positive(tick)) return value;
    const double k = std::floor(value / tick + 0.5);
    // ab9714be include/pineforge/engine.hpp:1207-1210 and 1258-1266: the
    // legacy bar fill price is ``round_to_mintick`` = floor(p / mintick + 0.5)
    // * mintick, and it is IDEMPOTENT — a price that is already on the tick
    // grid comes back bit-identical (the comment there pins that the
    // downstream directional snap is an identity on such a result, because
    // n * mintick sits one binary64 ULP above the plain decimal quotient).
    // Re-deriving an already rounded price as k / (1 / tick) dropped that ULP,
    // so a same-bar reversal entry no longer booked on its own close's print.
    if (k * tick == value) return value;
    return source_decimal_tick(value, tick);
}


// Only raw door callers supply a literal field. Derived prices retain the
// original arithmetic; no source ownership is inferred from their bits.
double source_arith_value(const std::optional<double>& value, const char* field) {
    if (!value)
        throw_strategy_value_invalid(field, StrategyValueReason::numeric_overflow);
    return *value;
}

double directional_tick(double value, double tick, bool upward,
                        const char* field = nullptr) {
    if (!std::isfinite(value) || !finite_positive(tick)) return value;
    if (field) {
        const double scaled = source_arith_value(checked_div(value, tick), field);
        return source_arith_value(checked_mul(
            upward ? std::ceil(scaled - 1e-9) : std::floor(scaled + 1e-9), tick), field);
    }
    const double scaled = value / tick;
    return (upward ? std::ceil(scaled - 1e-9) : std::floor(scaled + 1e-9)) * tick;
}


int price_grid_decimals(double tick) noexcept {
    if (!finite_positive(tick)) return -1;
    double scaled = tick;
    for (int digits = 0; digits <= 10; ++digits) {
        const double k = std::floor(scaled + 0.5);
        if (k >= 1.0 && std::abs(scaled - k) <= 1e-6 * k) return digits;
        scaled *= 10.0;
    }
    return -1;
}

double source_level_on_price_grid(double level, double tick,
                                 const char* field = nullptr) {
    if (!std::isfinite(level)) return level;
    const int digits = price_grid_decimals(tick);
    if (digits < 0) return level;
    double price_scale = 1.0;
    for (int i = 0; i < digits; ++i) price_scale *= 10.0;
    const double point_size = 1.0 / price_scale;
    const double points = field
        ? source_arith_value(checked_div(level, point_size), field)
        : level / point_size;
    const double grid = std::floor(points + 0.5);
    if (std::abs(points - grid) <= 0.01 / price_scale)
        return grid / price_scale;
    return level;
}


int legacy_volume_weighted_max_samples(int samples) noexcept {
    constexpr int kMaxSamples = 1 << 20;
    const int nonnegative = std::max(samples, 0);
    const int scaled = nonnegative > kMaxSamples / 4
        ? kMaxSamples : nonnegative * 4;
    return std::max(scaled, 8);
}


double floor_quantity_grid(double units, const std::optional<double>& grid) noexcept {
    if (!std::isfinite(units) || units <= 0.0) return 0.0;
    if (!grid || !std::isfinite(*grid) || *grid <= 0.0) return units;
    const double floored = std::floor(units / *grid + 1e-6) * *grid;
    // Preserve the caller's exact representation when quantization is a
    // no-op.  Reconstructing an already-on-grid value can move it by one ULP
    // (ab9714be:engine.hpp:1547-1570).
    return floored < units ? floored : units;
}


double source_money_round(double value) noexcept {
    return order_action::money_round(value);
}


// A resting LIMIT entry's level on the tick in the order's own direction: a
// buy limit down, a sell limit up. A level already on the tick comes back
// bit for bit, so only a level between two ticks moves. It is the tick the
// fill check (source_trigger_threshold) and the touch fill (directional_tick)
// already use, so the size, the fill check and the fill price read one limit.
double source_entry_limit_on_tick(double level, double tick, bool is_long) {
    if (!finite_positive(level) || !finite_positive(tick)) return level;
    if (source_bar_fill_tick(level, tick) == level) return level;
    return directional_tick(level, tick, !is_long);
}

// Quote a fill at activation, or at the close if already active.
// The limit protects that price even when the stop is still ahead.
order_action::TickQuote submission_quote(double close, bool buy, double stop_price,
                                         double limit_price, double tick, int slippage,
                                         const char* stop_field = nullptr) {
    const double mark = nearest_tick(close, tick);
    const double stop = directional_tick(stop_price, tick, buy, stop_field);
    const double limit = source_entry_limit_on_tick(limit_price, tick, buy);
    const double direction = 2.0 * buy - 1.0;
    const double trigger = direction * stop > direction * mark ? stop : mark;
    const double fill = price_present(limit_price)
        ? nearest_tick(native_matching::protect_limit(trigger, limit, buy), tick)
        : order_action::nearest_tick(trigger, tick, direction * slippage).slipped;
    return {mark, fill};
}

// The power of ten `grid` is, as its exponent, or nullopt. The nineteen
// powers are formed once, by the same expressions, rather than at every
// call: the lot-grid scopes ask several times a bar.
std::optional<int> decimal_grid_exponent(double grid) noexcept {
    static const std::array<double, 19> powers = [] {
        std::array<double, 19> out{};
        for (int exponent = -12; exponent <= 6; ++exponent) {
            out[static_cast<std::size_t>(exponent + 12)] = exponent >= 0
                ? std::pow(10.0, exponent) : 1.0 / std::pow(10.0, -exponent);
        }
        return out;
    }();
    for (int exponent = -12; exponent <= 6; ++exponent) {
        if (powers[static_cast<std::size_t>(exponent + 12)] == grid) return exponent;
    }
    return std::nullopt;
}


// Margin rule 1: TradingView floors the SHORTEST round-trip decimal of the
// binary64 quotient to the lot, not the binary quotient, and keeps the
// nearest double of that decimal. Synthetic ETH quotient 0.0003 keeps 0.0003
// on a 0.0001 grid where a binary floor can take 0.0002; a quotient of
// 0.0002999999999999999 stays below 0.0003 and floors to 0.0002 (tests/fixtures/
// margin_call_rules sizing and boundary tapes). Nullopt off a power-of-ten
// lot grid, where the decimal floor is not pinned.
std::optional<double> decimal_floor_lot(double units, double grid) noexcept {
    const auto exponent = decimal_grid_exponent(grid);
    if (!exponent || !std::isfinite(units) || units <= 0.0) return std::nullopt;
    char text[40];
    int digits = 1;
    for (; digits <= 17; ++digits) {
        std::snprintf(text, sizeof text, "%.*e", digits - 1, units);
        if (std::strtod(text, nullptr) == units) break;
    }
    if (digits > 17) return std::nullopt;
    // text = d.ddd...e+XX: the integer of its digits and the power it scales.
    std::uint64_t mantissa = 0;
    const char* cursor = text;
    for (; *cursor != 'e' && *cursor != '\0'; ++cursor) {
        if (*cursor >= '0' && *cursor <= '9')
            mantissa = mantissa * 10 + static_cast<std::uint64_t>(*cursor - '0');
    }
    if (*cursor != 'e') return std::nullopt;
    const int shift = std::atoi(cursor + 1) - (digits - 1) - *exponent;
    std::uint64_t lots = mantissa;
    if (shift < 0) {
        for (int i = 0; i < -shift && lots > 0; ++i) lots /= 10;
    } else {
        for (int i = 0; i < shift; ++i) {
            if (lots > std::numeric_limits<std::uint64_t>::max() / 10) return std::nullopt;
            lots *= 10;
        }
    }
    std::snprintf(text, sizeof text, "%llue%d", static_cast<unsigned long long>(lots), *exponent);
    return std::strtod(text, nullptr);
}

// An explicit strategy.entry quantity on the lot grid. floor_quantity_grid's
// 1e-6 tolerance lifts a quotient just under a grid point to that point, finds
// it above the request and hands the raw, off-grid request back, which then
// never fills. TradingView floors the shortest decimal instead and never
// rounds up (a risk-sized (E/100)/0.3200000000000003 = 3124.9999999999973
// trades 3124, 1562 + 1562 after a 50% leg; literal 3124.9999995 trades 3124,
// 3125.0000000000005 trades 3125; tests/fixtures/explicit_qty_floor). Only that
// snap changes: an on-grid request, a floor below the request and a non-decimal
// grid keep the grid floor's result. Explicit strategy.order() quantities floor their
// executable units with it; source quantities remain verbatim. TradingView measured this
// boundary on 2026-12-11 (strategy.order opening on both sides and reducing). order() spares a request for exactly the opposite
// book's held total, on the grid but for binary64 residue: TradingView closes it whole (tests/fixtures/margin_residual w5b-pc-seen-size).
double explicit_entry_quantity_floor(double units, const std::optional<double>& grid) noexcept {
    const double floored = floor_quantity_grid(units, grid);
    if (floored != units
        || !grid || !std::isfinite(*grid) || *grid <= 0.0 || !std::isfinite(units)
        || units <= 0.0) {
        return floored;
    }
    if (!(std::floor(units / *grid + 1e-6) > std::floor(units / *grid))) return floored;
    const auto decimal = decimal_floor_lot(units, *grid);
    return decimal && *decimal < units ? *decimal : floored;
}


double source_money_floor_lot(double units, const std::optional<double>& grid) noexcept {
    if (!grid || !std::isfinite(*grid) || *grid <= 0.0) return units;
    if (!std::isfinite(units) || units <= 0.0) return units;
    double floored = std::floor(units / *grid) * *grid;
    if (*grid == 0.01) {
        const double cent_candidate = std::floor(units * 100.0) * *grid;
        if (cent_candidate > floored && cent_candidate <= units) floored = cent_candidate;
    }
    return floored < units ? floored : units;
}

NativeFeeKind fee_kind_for(int commission_type) noexcept {
    switch (static_cast<CommissionType>(commission_type)) {
    case CommissionType::CASH_PER_CONTRACT: return NativeFeeKind::CashPerUnit;
    case CommissionType::CASH_PER_ORDER: return NativeFeeKind::CashPerExecution;
    case CommissionType::PERCENT:
    default: return NativeFeeKind::Percent;
    }
}


} // namespace

namespace detail {
namespace {
std::atomic<bool> callback_lifecycle_rules[kPineCallbackLifecycleRuleCount] = {true};
} // namespace
void set_pine_callback_lifecycle_rule(PineCallbackLifecycleRule rule, bool on) noexcept {
    const int index = static_cast<int>(rule);
    if (index >= 0 && index < kPineCallbackLifecycleRuleCount)
        callback_lifecycle_rules[index].store(on, std::memory_order_relaxed);
}
bool pine_callback_lifecycle_rule(PineCallbackLifecycleRule rule) noexcept {
    const int index = static_cast<int>(rule);
    return index < 0 || index >= kPineCallbackLifecycleRuleCount
        || callback_lifecycle_rules[index].load(std::memory_order_relaxed);
}
}  // namespace detail

namespace {
// trail_points as whole ticks (compat::pine::trail_points_to_ticks): with
// the mintick-scaled tolerance TradingView applies, or the constant one when
// the trail switch is off.
double source_trail_points_ticks(double trail_points, double mintick,
                                 const char* field = nullptr) {
    if (field && finite_positive(mintick)
        && detail::pine_callback_lifecycle_rule(detail::PineCallbackLifecycleRule::TrailPointsMintickTolerance)) {
        const double tolerance = source_arith_value(checked_mul(
            compat::pine::kTrailPointsCeilMintickScale, mintick), field);
        return std::ceil(source_arith_value(checked_add(trail_points, -tolerance), field));
    }
    return detail::pine_callback_lifecycle_rule(detail::PineCallbackLifecycleRule::TrailPointsMintickTolerance)
        ? compat::pine::trail_points_to_ticks(trail_points, mintick)
        : compat::pine::trail_points_to_ticks(trail_points);
}
} // namespace

#if PINEFORGE_PINE_QUIET_BAR_PROBE
namespace detail {
QuietBarCounts& quiet_bar_counts() noexcept {
    static QuietBarCounts counts;
    return counts;
}
}  // namespace detail
#endif

// A named child's working request and queued references are roots. Once
// those go, only a suspension on its own opening can keep the order.
// FIFO debits that opening even when it reports an older trade. Other legs
// can still answer consumed-origin or global supersession queries. Under
// pyramiding above one without the any-close rule the opening is looked up
// in the pyramiding records.
bool PineExecutionAdapter::needs_retired_lifecycle(const PlacementSnapshot& row) const noexcept {
    if (!named_tick_child(row)) return true;
    if (!row.legs.dormant()) return false;
    const auto origin = row.per_entry_origin;
    if (config_.pyramiding > 1 && !config_.close_entries_rule_any)
        return std::any_of(pyramiding_records_.begin(), pyramiding_records_.end(),
            [&](const auto& lot) { return lot.incarnation == origin; });
    const auto* pine = pine_view_of(host_);
    return !pine || std::any_of(pine->pyramid_entries_.begin(), pine->pyramid_entries_.end(),
        [&](const auto& lot) { return lot.entry_incarnation == origin; });
}


// The retired-row compaction: the placement table's storage.
void PlacementTable::place(std::uint64_t incarnation, std::unique_ptr<PlacementSnapshot> node) { if (old_only_) return place_old(incarnation, std::move(node));
    if (window_rows_ == 0 && (old_.empty() || incarnation > old_.back().first)) {
        // An empty window restarts at the new row, above every older row.
        window_.clear();
        head_ = 0;
        base_ = incarnation;
    }
    if (incarnation < base_) {
        // Below the window (a request the core accepted before the rows the
        // window starts at, remembered only now): among the older rows.
        const auto at = std::lower_bound(old_.begin(), old_.end(), incarnation,
            [](const auto& entry, std::uint64_t key) { return entry.first < key; });
        placement_work_ += static_cast<std::uint64_t>(old_.end() - at) + 1U; old_.emplace(at, incarnation, std::move(node));
        return;
    }
    const auto index = head_ + static_cast<std::size_t>(incarnation - base_);
    if (index >= window_.size()) grow_window(index);
    ++placement_work_; window_[index] = std::move(node);
    ++window_rows_;
}

std::unique_ptr<PlacementSnapshot> PlacementTable::take(std::uint64_t incarnation) noexcept {
    if (!old_only_ && incarnation >= base_) {
        const std::uint64_t offset = incarnation - base_;
        if (offset >= window_.size() - head_) return nullptr;
        auto& slot = window_[head_ + static_cast<std::size_t>(offset)];
        if (slot) { --window_rows_; ++removal_work_; }
        return std::move(slot);
    }
    const auto found = std::lower_bound(old_.begin(), old_.end(), incarnation,
        [this](const auto& entry, std::uint64_t key) { ++lookup_work_; return entry.first < key; });
    if (found == old_.end() || found->first != incarnation) return nullptr;
    auto node = std::move(found->second);
    removal_work_ += static_cast<std::uint64_t>(old_.end() - found); old_.erase(found);
    return node;
}

void PlacementTable::remember_erased(const PlacementSnapshot& row) {
    if (row.family != PineOrderFamily::Margin && erased_foreign_ids_.size() < 3
        && std::find(erased_foreign_ids_.begin(), erased_foreign_ids_.end(), row.source_id)
            == erased_foreign_ids_.end()) {
        erased_foreign_ids_.push_back(row.source_id);
    }
    const auto family = static_cast<std::uint64_t>(row.family);
    erased_digest_ = fnv_append(erased_digest_, &family, sizeof family);
    const std::uint64_t id_size = row.source_id.size();
    erased_digest_ = fnv_append(erased_digest_, &id_size, sizeof id_size);
    erased_digest_ = fnv_append(erased_digest_, row.source_id.data(), row.source_id.size());
    const std::uint64_t from_size = row.from_entry.size();
    erased_digest_ = fnv_append(erased_digest_, &from_size, sizeof from_size);
    erased_digest_ = fnv_append(erased_digest_, row.from_entry.data(), row.from_entry.size());
    erased_digest_ = fnv_append(erased_digest_, &row.command_sequence,
                                sizeof row.command_sequence);
    if (row.sizing.placement_evaluation)
        erased_digest_ = fnv_append(erased_digest_, &row.sizing.placement_evaluation,
                                    sizeof row.sizing.placement_evaluation);
}

void PlacementTable::compact() { if (compact_old()) return;
    constexpr std::size_t kDenseFloor = 64;
    for (;;) {
        while (head_ < window_.size() && !window_[head_]) {
            ++head_;
            ++base_;
        }
        if (head_ == window_.size()) {
            window_.clear();
            head_ = 0;
            base_ = high_water_ + 1U;
            return;
        }
        if (head_ >= kDenseFloor && head_ >= window_.size() / 2) {
            window_.erase(window_.begin(), window_.begin() + static_cast<std::ptrdiff_t>(head_));
            head_ = 0;
        }
        const std::size_t span = window_.size() - head_;
        if (span <= kDenseFloor || span <= 4U * window_rows_) return;
        // Sparse: the older half's rows go below the window. They are above
        // every older row already there, so old_ stays ascending.
        const std::size_t half = head_ + span / 2U;
        for (std::size_t index = head_; index < half; ++index) {
            if (!window_[index]) continue;
            old_.emplace_back(base_ + static_cast<std::uint64_t>(index - head_),
                              std::move(window_[index]));
            --window_rows_;
        }
    }
}

std::uint64_t PlacementTable::command_sequence_for(const std::string& source_id,
                                                   const std::string& from_entry) const {
    constexpr auto absent = std::numeric_limits<std::uint64_t>::max();
    bool known = false;
    std::uint64_t any = absent;
    bool paired_known = false;
    std::uint64_t paired = absent;
    const auto retained = retained_sequences(source_id, from_entry);
    ++sequence_queries_;
    any = retained[0];
    paired = retained[1];
    known = any != absent;
    paired_known = paired != absent;
    // The backed index contains only current retained identities. Replacement
    // removes its predecessor rather than folding it into erased history.
    // Single and exact-pair domains remain distinct, including empty pairs.
    // Both minima still combine with the original erased evidence below.
    if (const auto minima = erased_minima_.lookup(source_id)) {
        known = true;
        any = std::min(any, *minima);
        if (const auto pair = erased_minima_.lookup(source_id, from_entry)) {
            paired_known = true;
            paired = std::min(paired, *pair);
        }
    }
    if (!known) return absent;
    if (paired_known && paired != absent) return paired;
    return any;
}

namespace detail {
namespace {
// The tombstone audit's state: every erased row, per table, and every read
// that reached one, per source line. One process-wide instance; the Pine
// adapter is single-threaded per host.
struct PlacementAudit {
    std::map<const PlacementTable*,
             std::map<std::uint64_t, std::unique_ptr<PlacementSnapshot>>> tombstones;
    std::map<std::pair<int, unsigned>, std::uint64_t> hits;
    std::vector<std::pair<std::uint64_t, const PlacementSnapshot*>> view;
    ~PlacementAudit() { // Audit builds report to stderr if no log is available.
        const char* path = std::getenv("PINEFORGE_PLACEMENT_AUDIT_LOG");
        std::FILE* out = path ? std::fopen(path, "a") : nullptr;
        std::uint64_t rows = 0;
        for (const auto& table : tombstones) rows += table.second.size();
        std::fprintf(out ? out : stderr,
                     "placement-audit: %zu sites hit, %llu tombstones retained at exit\n",
                     hits.size(), static_cast<unsigned long long>(rows));
        for (const auto& hit : hits) {
            std::fprintf(out ? out : stderr, "placement-audit: %s pine_adapter line %u: %llu\n",
                         hit.first.first == 0 ? "lookup" : "scan", hit.first.second,
                         static_cast<unsigned long long>(hit.second));
        }
        if (out) std::fclose(out);
    }
};
PlacementAudit& placement_audit() {
    static PlacementAudit audit;
    return audit;
}
} // namespace

void placement_audit_erase(const PlacementTable* table, std::uint64_t incarnation,
                           PlacementSnapshot&& row) {
    placement_audit().tombstones[table][incarnation] =
        std::make_unique<PlacementSnapshot>(std::move(row));
}

void placement_audit_forget(const PlacementTable* table) noexcept {
    placement_audit().tombstones.erase(table);
}

void placement_audit_miss(const PlacementTable* table, std::uint64_t incarnation,
                          unsigned line) noexcept {
    auto& audit = placement_audit();
    const auto stones = audit.tombstones.find(table);
    if (stones == audit.tombstones.end() || stones->second.count(incarnation) == 0) return;
    ++audit.hits[{0, line}];
}

void placement_audit_scan_hit(const PlacementTable*, std::uint64_t, unsigned line) noexcept {
    ++placement_audit().hits[{1, line}];
}

const std::vector<std::pair<std::uint64_t, const PlacementSnapshot*>>*
placement_audit_tombstones(const PlacementTable* table) {
    auto& audit = placement_audit();
    const auto stones = audit.tombstones.find(table);
    if (stones == audit.tombstones.end()) return nullptr;
    audit.view.clear();
    for (const auto& stone : stones->second) audit.view.emplace_back(stone.first, stone.second.get());
    return &audit.view;
}
} // namespace detail

namespace {
// A whole-table scan's audit: the scan reads only the retained rows, and in a
// PINEFORGE_PLACEMENT_AUDIT build every erased row its predicate would also
// have accepted is recorded against the scan's line.
#if PINEFORGE_PLACEMENT_AUDIT
template <class Predicate>
void audit_placement_scan(const PlacementTable& table, unsigned line, Predicate&& predicate) {
    const auto* stones = detail::placement_audit_tombstones(&table);
    if (!stones) return;
    const auto copy = *stones;
    for (const auto& stone : copy) {
        if (predicate(stone.first, *stone.second))
            detail::placement_audit_scan_hit(&table, stone.first, line);
    }
}
#define PINEFORGE_AUDIT_PLACEMENT_SCAN(table, ...) \
    audit_placement_scan((table), __LINE__, __VA_ARGS__)
#else
#define PINEFORGE_AUDIT_PLACEMENT_SCAN(table, ...) ((void)0)
#endif
} // namespace

PineExecutionAdapter::PineExecutionAdapter(compat::pine::CapAttachment attachment)
    : cap(attachment) {
    pending_view_.owner_ = this;
    cohorts_by_id_.set_store(::pineforge::detail::ScratchStore::cohort);
    exit_rank_keys_.set_store(::pineforge::detail::ScratchStore::exit_rank);
}

PineExecutionAdapter::PineExecutionAdapter(NativeStrategyHost& host,
                                           compat::pine::CapAttachment attachment)
    : PineExecutionAdapter(attachment) {
    bind(host);
}

namespace detail {
namespace {
// Share the production attached-arena/disk selection and per-run I/O policy.
struct ExitScratchStorage {
    // Fixed geometry, independent of bars, handles and text widths.
    static constexpr std::size_t page_size = 512;
    std::unique_ptr<pineforge::detail::ScratchBacking> backing;
    CommandScratchStore store;

    ExitScratchStorage(ScratchKeyOrder order, CacheCapacity capacity)
        : backing(make_command_scratch_backing(page_size, capacity)),
          store{{2, page_size, 1, 1, order,
                 pineforge::detail::ScratchOpenMode::create_empty}, backing.get()} {
        exit_scratch_check(store.status(), store);
    }
};

struct ExitScratchRun {
    ExitScratchStorage scratch;
    ExitScratchContext context;
    ExitScratchVersionsProduction versions{scratch.store};

    ExitScratchRun(const native_order::RunIdentity& run, CacheCapacity capacity)
        : scratch(exit_scratch_key_order(), capacity), context{scratch.store, run} {
        context.versions = &versions;
    }
};

std::shared_ptr<ExitScratchContext> make_exit_scratch(
        const native_order::RunIdentity& identity, CacheCapacity capacity) {
    auto run = std::make_shared<ExitScratchRun>(identity, capacity);
    return {run, &run->context};
}
} // namespace

ExitScratchContext& exit_scratch(const PineExecutionAdapter& adapter) {
    if (!adapter.exit_scratch_) exit_scratch_failure(ScratchStatus::programming_error);
    return *adapter.exit_scratch_;
}
ExitScratchError::ExitScratchError(ScratchStatus status)
    : coded<std::logic_error>(
          status == ScratchStatus::io_error ? RunFailureCode::scratch_io_failed
              : RunFailureCode::engine_invariant,
          {},
          "exit scratch operation failed"),
      status_(status) {}

[[noreturn]] void exit_scratch_failure(ScratchStatus status) {
    throw ExitScratchError(status);
}
} // namespace detail

namespace {
PineExitCommentDefinition saved_comments(const detail::CommandScratchRun* run, CommentLookup key) {
    if (!run) return {};
    const auto& rows = run->exit_comments.rows;
    const auto it = rows.find(key);
    return it == rows.end() ? nullptr : it->second;
}

// The hash borrows these operands from the book for the duration of its fold.
using CommentFields = std::array<const std::string*, 4>;
CommentFields comment_fields(const detail::CommandScratchRun* run, CommentLookup key) {
    const auto notes = saved_comments(run, key);
    if (!notes) return {};
    return {&notes->common, notes->profit ? &*notes->profit : nullptr,
            notes->loss ? &*notes->loss : nullptr, notes->trailing ? &*notes->trailing : nullptr};
}
} // namespace

namespace detail {
CommentFields placement_comment_fields(const CommandScratchRun* run, const PlacementSnapshot& row) {
    return comment_fields(run, comment_key(row));
}
CommentFields relative_comment_fields(const CommandScratchRun* run, const SourceId& id, const SourceId& entry) {
    return comment_fields(run, comment_key(ExitCommentOwner::Relative, id, entry));
}
CommentFields per_entry_comment_fields(const CommandScratchRun* run, const SourceId& id, const SourceId& entry) {
    return comment_fields(run, comment_key(ExitCommentOwner::PerEntry, id, entry));
}
CommentFields id_bound_comment_fields(const CommandScratchRun* run, const SourceId& id, const SourceId& entry) {
    return comment_fields(run, comment_key(ExitCommentOwner::IdBound, id, entry));
}
} // namespace detail

void PineExecutionAdapter::bind_exit_scratch(detail::ExitScratchContext& context) {
    detail::exit_scratch_check(context.store.status(), context.store);
    if (context.store.transaction_active())
        detail::exit_scratch_failure(detail::ScratchStatus::programming_error);
    if (exit_scratch_.get() == &context) return;
    exit_scratch_ = std::shared_ptr<detail::ExitScratchContext>(
        &context, [](detail::ExitScratchContext*) {});
}

void PineExecutionAdapter::bind(NativeStrategyHost& host) noexcept {
    if (position_tail_summary_)
        position_tail_summary_->invalidate(PositionTailGuard::Rebind,
                                           PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
    host_ = &host;
    exit_scratch_ = nullptr;
    pine_view_host_ = nullptr;
    const auto* pine_host = pine_view_of(host_);
    input_scheduler_ = pine_host ? &pine_host->scheduler_ : nullptr;
}

// The bound host's PineStrategyHost view: dynamic_cast's answer, taken once
// per host instead of at every call site (several a bar), and again at every
// bind and run begin. The handle-preserving reissue change: an adapter member; it was a thread_local
// memo (keyed by the host, its object and its dynamic type), and a strategy
// module is dlopen'd, where every thread_local read is a dynamic TLS lookup.
// The adapter is its host's own member, bound to it at construction, and a
// host's dynamic type is fixed once the adapter can be asked.
PineStrategyHost* PineExecutionAdapter::pine_view_of(NativeStrategyHost* host) const noexcept {
    if (host != pine_view_host_) {
        pine_view_host_ = host;
        pine_view_ = host ? dynamic_cast<PineStrategyHost*>(host) : nullptr;
    }
    return pine_view_;
}

int PineExecutionAdapter::projection_bar_index(
        const NativeDecisionContext& context) const noexcept {
    // Pine's pending projection historically keyed this source-side field to
    // the input slot the kernel presented (including magnifier sub-bars).
    // Keep that policy on the named input coordinate while the kernel's public
    // interval_index remains script-bar space.
    return context.coordinate.input_interval_index;
}

int PineExecutionAdapter::projection_bar_index(
        const NativeCoordinate& coordinate) const noexcept {
    NativeDecisionContext context;
    context.coordinate = coordinate;
    context.script_bar_open_ms = last_broker_open_ms_;
    return projection_bar_index(context);
}

namespace {
[[noreturn]] void refuse_unbound_adapter() {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                  "Pine execution adapter is not bound to a native host");
}
}  // namespace

// The refusal is out of line so this check is a test and a load wherever it
// inlines (the per-pump state cache: the adapter reads its host through it at every read).
NativeStrategyHost& PineExecutionAdapter::require_host() const {
    if (!host_) refuse_unbound_adapter();
    return *host_;
}


// The host bookkeeping index cache: the indexes the adapter reads its retained bookkeeping
// through. The native consumer keeps them for the adapter (a by-value member
// of PineStrategyHost, whose layout is the generated script's ABI, holds no
// index itself), drops them at every run begin, and never reads them. They
// are derived from state the adapter retains and hashes, folded into nothing,
// and each lookup answers what the walk it replaces answers.
// The kind of the cache below (pine_host_reads.hpp, the per-pump state cache).
const char detail::kPineRunCacheKind = 0;

namespace {

class AdapterLookupIndex final : public detail::PineRunCache {
public:

    // Per cohort, over its origin roster: how many roster entries are folded,
    // and whether a folded origin is an opening on each side. The roster only
    // grows (every accepted opening is appended once, after its placement row
    // exists), and an opening row's `opening` and `is_long` are never written
    // after it is remembered, so the two flags only ever turn on and a fold
    // over the entries appended since the last lookup keeps them exact. Keyed
    // by the durable cohort handle, not a resident row address: a row can
    // become empty outside retire_origin_prefixes and its storage can be
    // reused before the derived entry is explicitly erased. A restored empty
    // roster answers from its erased sides, and reset_for_run clears the index.
    struct CohortSides {
        std::size_t folded = 0;
        bool opened_long = false;
        bool opened_short = false;
    };

    std::uint64_t answers = 0;
    // Derived index, one entry (~24 payload bytes, plus hash-node/bucket
    // overhead) per id that exceeded 16 origins and needed this query.
    // Bound: ids that ever exceeded 16 origins, not live/held cohorts.
    // Prefix retirement can erase entries; the unjailed profile is unbounded.
    std::unordered_map<std::uint64_t, CohortSides> cohort_sides;

    // The lookup observer reads the sizes of these collections.
    std::vector<std::uint64_t> unbound;
    std::array<std::unordered_map<std::uint64_t, std::vector<std::uint64_t>>, 3> legs_by_origin;
    std::unordered_map<std::int32_t, std::vector<std::uint64_t>> immediate_closes_by_bar;

    // The UTC chart-day memo: chart_day_key's last day on a UTC chart -- the whole
    // seconds [day_lo, day_hi) of one floor day inside the civil arithmetic's
    // span, and the key they answer. That key is a function of the floor day
    // alone, so every second of the range answers it. Empty until the first
    // arithmetic read; never counted in `answers`.
    std::int64_t day_lo = 1;
    std::int64_t day_hi = 0;
    std::int64_t day_key = 0;

    std::uint64_t answered() const noexcept override { return answers; }

    void clear() noexcept {
        cohort_sides.clear();
        clear_rows();
        day_lo = 1;
        day_hi = 0;
        day_key = 0;
    }

    void clear_rows() noexcept {
        unbound.clear();
        for (auto& legs : legs_by_origin) legs.clear();
        immediate_closes_by_bar.clear();
    }

};


// The index `consumer` keeps for the adapter at `owner` in run `run`: the
// one it adopted in this run, else (when `create`) a fresh one, else null.
// Any other cache it holds (another adapter bound to the same host, an
// earlier run) is replaced, never read.
AdapterLookupIndex* adapter_lookup_index(IExecutionConsumer* consumer, const void* owner,
                                         std::uint64_t run, bool create = true) noexcept {
    if (!consumer) return nullptr;
    auto& native = as_native_consumer(*consumer);
    NativeHostCache* const cache = native.host_cache();
    auto* index = cache && cache->kind() == &detail::kPineRunCacheKind
        ? static_cast<AdapterLookupIndex*>(cache) : nullptr;
    if (index && index->owner == owner && index->run == run) return index;
    if (!create) return nullptr;
    try {
        auto fresh = std::make_unique<AdapterLookupIndex>();
        fresh->owner = owner;
        fresh->run = run;
        return static_cast<AdapterLookupIndex*>(native.adopt_host_cache(std::move(fresh)));
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

// A fresh index for the adapter at `owner` in run `run`, adopted by `native`,
// or null when it holds none. Out of line: the per-bar read below reaches it
// once a run.
[[gnu::noinline]] AdapterLookupIndex* adopt_lookup_index(NativeExecutionConsumer& native,
                                                         const void* owner,
                                                         std::uint64_t run) noexcept {
    try {
        auto fresh = std::make_unique<AdapterLookupIndex>();
        fresh->owner = owner;
        fresh->run = run;
        return static_cast<AdapterLookupIndex*>(native.adopt_host_cache(std::move(fresh)));
    } catch (...) {
        return nullptr;
    }
}

// The same index, reached for a read made on every bar (the UTC chart-day memo): the
// consumer straight off the host's engine slot (NativeExecutionConsumer::
// bound, which is what the host's own reads use) and the cache's exact type,
// instead of the host's Pine view and a dynamic_cast, which cost about what
// that read saves. AdapterLookupIndex is final, so the type test answers
// exactly what adapter_lookup_index's dynamic_cast does, and the index it
// finds or adopts is the one adapter_lookup_index answers for the same run.
AdapterLookupIndex* parked_lookup_index(NativeStrategyHost* host, const void* owner,
                                        std::uint64_t run) noexcept {
    if (host == nullptr) return nullptr;
    NativeExecutionConsumer* native = nullptr;
    try {
        native = &NativeExecutionConsumer::bound(*host);
    } catch (...) {
        return nullptr;
    }
    NativeHostCache* cache = native->host_cache();
    if (cache != nullptr && typeid(*cache) == typeid(AdapterLookupIndex)) {
        auto* index = static_cast<AdapterLookupIndex*>(cache);
        if (index->owner == owner && index->run == run) return index;
    }
    return adopt_lookup_index(*native, owner, run);
}

} // namespace

// The per-pump state cache (pine_host_reads.hpp): the running spec's facts the host reads
// every bar, taken once per run into the adapter's cache -- the P7 index, which
// the run's first lookup would otherwise create. Only a running spec is fixed
// for the run the cache belongs to.
void detail::take_run_facts(NativeExecutionConsumer& consumer,
                            const PineExecutionAdapter& adapter, std::uint64_t run) {
    if (!consumer.running()) return;
    if (auto* index = adapter_lookup_index(&consumer, &adapter, run))
        index->aggregates_input_bars = consumer.aggregates_input();
}

IExecutionConsumer* PineExecutionAdapter::bound_consumer() const noexcept {
    auto* pine = pine_view_of(host_);
    if (!pine) return nullptr;
    try {
        return &detail::run_consumer(*pine);
    } catch (...) {
        return nullptr;
    }
}


void PineExecutionAdapter::release_run_results() noexcept {
    position_tail_spill_.reset();
    if (position_tail_summary_) position_tail_summary_->release_scratch();
    // These lookup stores are separate from the retained placement rows and
    // their digests. The next begin clears and rebinds them.
    placement_.erased_minima_.clear();
    placement_.sequence_index_.reset();
}

void PineExecutionAdapter::reset_for_run() {
    trade_scratch_run_.reset();
    history_coverage_.clear();
    history_evaluation_ = 0;
    history_observations_digest_ = 1469598103934665603ULL;
    history_declared_pooc_ = history_declared_coof_ = false;
    position_tail_spill_.reset();
    position_tail_summary_ = std::make_shared<detail::AdapterPositionTailSummary>();
    exit_scratch_ = nullptr;
    pine_view_host_ = nullptr;
    // Incarnations start over with the run.
    retired_row_scratch_.unsuperseded.clear();
    retired_row_scratch_.reissues.clear();
    retired_row_scratch_.adopted_reissues.clear();
    retired_row_scratch_.reissue_high_water = 0;
    retired_row_scratch_.reissue_cycle = -1;
    retirement_gate_ = {};
    if (auto* index = adapter_lookup_index(bound_consumer(), this, run_counter_, false))
        index->clear();
    admission_journal.reset();
    cohort_opened_slot_count_ = 0;
    cohorts_by_id_.clear();
    pending_scan_work_ = {}; retirement_work_ = {};
    placement_.clear();
    live_by_source_key_.clear();
    clear_bracket_families();
    pending_write(pending_bracket_legs_).clear();
    pending_write(pending_entries_).clear();
    delayed_market_orders_.clear();
    pending_write(pending_same_bar_commands_).clear();
    pending_write(source_shadow_pending_).clear();
    pending_same_bar_close_qty_ = 0.0;
    pending_relative_exits_.clear();
    anchored_relative_legs_.clear();
    anchored_relative_stats_ = {};
    anchored_cohort_sequence_ = 0;
    per_entry_exits_.clear();
    pending_write(pending_coof_requests_).clear();
    pending_margin_revivals_.clear();
    clear_live();
    first_open_newborns_.clear();
    dropped_close_count_ = 0;
    dropped_close_digest_ = 1469598103934665603ULL;
    open_entry_fees_.clear();
    trade_exit_phase_.clear(); exit_group_certificate_ = {}; exit_group_work_ = {};
    exit_phase_final_ = 0;
    exit_phase_digest_ = 1469598103934665603ULL;
    exit_rank_keys_.clear();
    exit_rank_keys_digest_ = 1469598103934665603ULL;
    exit_rank_peak_ = 0;
    exit_rank_alt_peak_ = 0;
    admission_events_folded_ = 0;
    admission_events_last_ = 0;
    admission_events_digest_ = 1469598103934665603ULL;
    current_debited_applied_ordinals_.clear();
    intraday_loss_relabel_ordinals_.clear();
    consumed_partial_exit_cycles_.clear();
    opening_exit_facts_.clear();
    named_entry_cancel_tokens_.clear();
    id_bound_exits_.clear();
    close_logical_units_.clear();
    close_ledger_records_.clear();
    pyramiding_records_.clear();
    exit_tombstones_.clear();
    close_batch_callsites_.clear();
    close_batch_bar_ = -1;
    close_batch_queue_sequence_ = 0;
    close_batch_pending_debt_ = 0.0;
    close_batch_admitted_total_ = 0.0;
    receipt_cursor_ = 0;
    last_applied_ordinal_ = 0;
    terminal_receipt_cursor_ = 0;
    materializing_relative_ = false;
    whole_lot_qty_close_entry_seq_ = 0;
    next_sequential_group_ = 0;
    source_batch_mutated_ = false;
    coof_recalc_active_ = false;
    coof_first_open_ = false;
    coof_open_stop_next_waypoint_ = false;
    coof_fill_forced_ = false;
    coof_market_entry_recalc_incarnation_ = 0;
    coof_market_entry_recalc_fill_seq_ = 0;
    coof_current_fill_seq_ = 0;
    coof_fill_cursor_t_ = kNaN;
    coof_fill_target_print_ = kNaN;
    coof_context_ = {};
    coof_script_bar_ = {};
    coof_script_bar_valid_ = false;
    cancelled_close_exit_bar_ = -1;
    pooc_close_basis_last_bar_ = std::numeric_limits<std::int64_t>::min();
    pooc_close_basis_count_ = 0;
    pooc_close_basis_digest_ = 1469598103934665603ULL;
    pooc_open_basis_ = 0.0;
    pooc_open_script_bar_ = std::numeric_limits<std::int64_t>::min();
    close_all_pending_script_bar_ = std::numeric_limits<std::int64_t>::min();
    close_first_script_bar_ = std::numeric_limits<std::int64_t>::min();
    close_first_side_ = 0;
    whole_lot_qty_close_side_ = 0;
    last_fx_rate_ = kNaN;
    position_open_script_bar_ = std::numeric_limits<std::int64_t>::min();
    position_open_epoch_ = 0;
    position_open_bar_index_ = -1;
    position_open_phase_ = NativePathPhase::None;
    position_open_priced_ = false;
    last_margin_call_script_bar_ = std::numeric_limits<std::int64_t>::min();
    close_margin_open_bar_ = std::numeric_limits<std::int64_t>::min();
    long_tick_margin_active_ = false;
    long_tick_margin_bar_ = std::numeric_limits<std::int64_t>::min();
    long_tick_margin_point_ = -1;
    long_tick_margin_owed_units_ = 0.0;
    open_exit_first_bar_ = std::numeric_limits<std::int64_t>::min();
    open_exit_first_origin_ = 0;
    open_exit_first_id_.clear();
    open_exit_first_fill_ = 0.0;
    close_call_after_script_bar_ = std::numeric_limits<std::int64_t>::min();
    close_call_after_script_book_ = 0.0;
    close_call_after_script_units_ = 0.0;
    pooc_close_checkpoint_deferred_ms_ = std::numeric_limits<std::int64_t>::min();
    signal_close_mc_event_bar_ = -1;
    signal_close_mc_position_cycle_ = 0;
    signal_close_mc_entry_incarnation_ = 0;
    signal_close_mc_fill_seq_ = 0;
    signal_close_mc_before_qty_ = kNaN;
    signal_close_mc_remaining_qty_ = kNaN;
    last_margin_call_event_ordinal_ = 0;
    last_margin_call_entry_incarnation_ = 0;
    last_margin_call_position_cycle_ = 0;
    last_margin_call_at_script_close_ = false;
    last_margin_call_closed_units_ = 0.0;
    last_margin_call_remaining_units_ = 0.0;
    risk_coof_direct_script_bar_ = std::numeric_limits<std::int64_t>::min();
    cap_latest_fill_ = 0;
    day_ledger_ = {};
    risk_.observed_peak_equity = kNaN;
    risk_.observed_max_drawdown = 0.0;
    risk_.fill_peak_equity = kNaN;
    risk_.intraday_block_day = std::numeric_limits<std::int64_t>::min();
    policy_script_bar_ = {};
    policy_script_bar_valid_ = false;
    market_pyramid_adds_.clear();
    trail_state_at_open_.clear();
    carried_trail_retunes_.clear();
    stream_mode_ = false;
    bar_magnifier_ = false;
    short_seed_ = {};
    pending_short_seed_ = {};
    short_seed_long_candidate_ = {};
    last_bar_dual_entry_path_ = 0;
    last_bar_dual_entry_script_open_ms_ =
        std::numeric_limits<std::int64_t>::min();
    source_sequence_ = 0;
    command_ordinal_ = 0;
    projection_ = {};
    broker_open_epoch_ = 0;
    last_broker_open_ms_ = std::numeric_limits<std::int64_t>::min();
    source_command_sequence_ = 0;
    entry_attempt_bar_ = -1;
    entry_attempts_on_bar_ = 0;
    cap.reset_run();
    refresh_pending_view();
}



void PineExecutionAdapter::set_configuration(const PineStrategyConfig& config) noexcept {
    PineStrategyConfig normalized = config;
    history_declared_pooc_ = config.calc_on_every_history_tick && config.process_orders_on_close;
    history_declared_coof_ = config.calc_on_every_history_tick && config.calc_on_order_fills;
    if (config.calc_on_every_history_tick) {
        // This is the effective policy for every command and close pass.
        // The host keeps the declaration, including both original switches.
        normalized.process_orders_on_close = false;
        normalized.calc_on_order_fills = false;
    }
    if (normalized.backtest_fill_limits_assumption < 0) {
        std::fprintf(stderr,
                     "pineforge: warning: backtest_fill_limits_assumption=%d clamped to 0\n",
                     normalized.backtest_fill_limits_assumption);
        normalized.backtest_fill_limits_assumption = 0;
    }
    if (host_ && normalized.close_entries_rule_any != config_.close_entries_rule_any) {
        const auto& consumer = NativeExecutionConsumer::bound(*host_);
        if (consumer.running()) consumer.request_core().set_close_order(lot_close_order(normalized));
    }
    config_ = normalized;
}
void PineExecutionAdapter::set_staged_configuration(const StagedConfiguration& staged) {
    staged_ = staged;
}

void PineExecutionAdapter::reset_projection() noexcept {
    projection_ = {};
    if (trade_scratch_run_) {
        trade_scratch_run_->claims_released_through = 0;
        trade_scratch_run_->reserved_orders.clear();
    }
}

void PineExecutionAdapter::begin_source_evaluation() noexcept {
    reset_projection();
    named_entry_cancel_tokens_.clear();
    pending_same_bar_close_qty_ = 0.0;
    source_batch_mutated_ = false;
}

void PineExecutionAdapter::begin_history_evaluation(std::uint64_t ordinal) {
    if (ordinal == 0 || history_evaluation_ != 0)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "overlapping history executions");
    history_evaluation_ = ordinal;
}

void PineExecutionAdapter::end_history_evaluation() noexcept {
    // Expire statement order only. An accepted close, its ledger reservation
    // and a WaitForApplied dependency continue to belong to their handles.
    history_evaluation_ = 0;
    entry_attempt_bar_ = -1;
    entry_attempts_on_bar_ = 0;
    close_first_script_bar_ = close_all_pending_script_bar_ =
        std::numeric_limits<std::int64_t>::min();
    close_first_side_ = whole_lot_qty_close_side_ = 0;
    whole_lot_qty_close_entry_seq_ = 0;
    cancelled_close_exit_bar_ = -1;
    close_batch_bar_ = -1;
    close_batch_callsites_.clear();
    close_batch_queue_sequence_ = 0;
    close_batch_pending_debt_ = close_batch_admitted_total_ = 0.0;
    begin_source_evaluation();
}


void PineExecutionAdapter::set_begin_mode(bool is_stream, bool bar_magnifier) noexcept {
    stream_mode_ = is_stream;
    bar_magnifier_ = bar_magnifier;
}

const char* instrument_feed_field_name(NativeRunSpecField field) noexcept {
    switch (field) {
    case NativeRunSpecField::InstrumentFeedInstrument: return "instrument_feed_instrument";
    case NativeRunSpecField::InstrumentFeedTimeframe: return "instrument_feed_timeframe";
    case NativeRunSpecField::InstrumentFeedBars: return "instrument_feed_bars";
    case NativeRunSpecField::InstrumentFeedClose: return "instrument_feed_close";
    case NativeRunSpecField::InstrumentFeedColumns: return "instrument_feed_columns";
    case NativeRunSpecField::SubscriptionInstrument: return "subscription_instrument";
    default: return nullptr;
    }
}

static RunFailureValue run_spec_field_failure(NativeRunSpecField field,
                                              const char*& name) noexcept {
    using F = NativeRunSpecField;
    const char* symbol = nullptr;
    const char* setting = nullptr;
    const char* option = nullptr;
    const char* feed = instrument_feed_field_name(field);
    switch (field) {
    case F::Ticker: symbol = "ticker"; break;
    case F::TickerId: symbol = "ticker_id"; break;
    case F::Type: symbol = "type"; break;
    case F::Currency: symbol = "currency"; break;
    case F::BaseCurrency: symbol = "base_currency"; break;
    case F::Description: symbol = "description"; break;
    case F::VolumeType: symbol = "volume_type"; break;
    case F::Timezone: symbol = "timezone"; break;
    case F::Session: symbol = "session"; break;
    case F::ChartTimezone: symbol = "chart_timezone"; break;
    case F::PointValue: symbol = "point_value"; break;
    case F::AccountFx: symbol = "account_fx"; break;
    case F::PriceTick: symbol = "price_tick"; break;
    case F::QuantityGrid:
        name = nullptr;
        return make_run_failure(RunFailureCode::lot_grid_rejected, {});
    case F::InitialCapital: setting = "initial_capital"; break;
    case F::SlippageTicks: setting = "slippage_ticks"; break;
    case F::FeeKind: setting = "fee_kind"; break;
    case F::FeeValue: setting = "fee_value"; break;
    case F::CloseExecution: setting = "close_execution"; break;
    case F::MaxAbsUnits: setting = "max_abs_units"; break;
    case F::MaxOpenLots: setting = "max_open_lots"; break;
    case F::AllowedOpenDirections: setting = "allowed_open_directions"; break;
    case F::InitialMarginFraction: setting = "initial_margin_fraction"; break;
    case F::PriceGrid: setting = "price_grid"; break;
    case F::GridRounding: setting = "grid_rounding"; break;
    case F::MarginModel: setting = "margin_model"; break;
    case F::MarginInitial: setting = "margin_initial"; break;
    case F::MarginMaintenance: setting = "margin_maintenance"; break;
    case F::MarginSizing: setting = "margin_sizing"; break;
    case F::MarginShortfallMultiple: setting = "margin_shortfall_multiple"; break;
    case F::MarginMinUnits: setting = "margin_min_units"; break;
    case F::MarginCheck: setting = "margin_check"; break;
    case F::MarginEquityBasis: setting = "margin_equity_basis"; break;
    case F::MarginLevelBase: setting = "margin_level_base"; break;
    case F::Calculation: setting = "calculation"; break;
    case F::OpenBarView: setting = "open_bar_view"; break;
    case F::RiskLimits: setting = "risk_limits"; break;
    case F::RiskDrawdown: setting = "risk_drawdown"; break;
    case F::RiskIntradayLoss: setting = "risk_intraday_loss"; break;
    case F::RiskLossDays: setting = "risk_loss_days"; break;
    case F::RiskFillsPerDay: setting = "risk_fills_per_day"; break;
    case F::RiskDayBasis: setting = "risk_day_basis"; break;
    case F::RiskAction: setting = "risk_action"; break;
    case F::QuantityTolerance: setting = "quantity_tolerance"; break;
    case F::InputTimeframe: option = "input_timeframe"; break;
    case F::ScriptTimeframe: option = "script_timeframe"; break;
    case F::IntrabarTimeframe: option = "intrabar_timeframe"; break;
    case F::IntrabarSamples: option = "intrabar_samples"; break;
    case F::IntrabarDistribution: option = "intrabar_distribution"; break;
    case F::IntrabarVolumeSamples: option = "intrabar_volume_samples"; break;
    case F::IntrabarSampleEligibility: option = "intrabar_sample_eligibility"; break;
    case F::PathOrder: option = "path_order"; break;
    // The other symbols' feeds the harness installed (strategy_set_symbol_feed):
    // symbol_feeds_refused, named by instrument_feed_field_name above.
    case F::InstrumentFeedInstrument:
    case F::InstrumentFeedTimeframe:
    case F::InstrumentFeedBars:
    case F::InstrumentFeedClose:
    case F::InstrumentFeedColumns:
    case F::SubscriptionInstrument:
        break;
    // The fields the adapter builds itself: a refusal there is our bug.
    case F::None:
    case F::SessionKey:
    case F::RunNumber:
    case F::AbortReporting:
    case F::TimeframeUndetected:
    case F::SlotLabelPolicy:
    case F::LegacyTolerance:
    case F::ReportPolicy:
    case F::SubscriptionTimeframe:
    case F::SubscriptionBars:
    case F::AuxiliaryFeedTimeframe:
    case F::AuxiliaryFeedBars:
    case F::SubscriptionSource:
    case F::EventRetention:
        break;
    }
    name = symbol ? symbol : setting ? setting : option ? option : feed;
    try {
        if (symbol) {
            return make_run_failure(RunFailureCode::symbol_metadata_rejected,
                                    {{"field", symbol}});
        }
        if (setting) {
            return make_run_failure(RunFailureCode::strategy_settings_rejected,
                                    {{"field", setting}});
        }
        if (option) {
            return make_run_failure(RunFailureCode::run_options_rejected,
                                    {{"option", option}});
        }
        if (feed) {
            return make_run_failure(RunFailureCode::symbol_feeds_refused,
                                    {{"reason", "kernel_refused_series"}, {"field", feed}});
        }
    } catch (const std::bad_alloc&) {
        return RunFailureValue{RunFailureCode::out_of_memory, nullptr};
    }
    return make_run_failure(RunFailureCode::engine_invariant, {});
}

RunFailureValue run_spec_field_failure(NativeRunSpecField field) noexcept {
    const char* name = nullptr;
    return run_spec_field_failure(field, name);
}

bool PineExecutionAdapter::history_tick_falls_back(
        const PineStrategyConfig& config, const StagedConfiguration& staged,
        const NativeBeginArgs& args, const PineStrategyHost* host) noexcept {
    if (!config.calc_on_every_history_tick || args.is_stream
        || config.varip_storage != PineVaripStorage::OutsideStore) return false;
    const auto has_overrides = [](const StrategyOverrides& o) {
        return !std::isnan(o.initial_capital) || !std::isnan(o.commission_value)
            || !std::isnan(o.default_qty_value) || o.pyramiding >= 0 || o.slippage >= 0
            || o.commission_type >= 0 || o.default_qty_type >= 0
            || o.process_orders_on_close >= 0 || o.calc_on_order_fills >= 0
            || o.close_entries_rule >= 0;
    };
    const auto* overrides = static_cast<const StrategyOverrides*>(args.overrides_opaque);
    pf_selected_window_config_v1 window{};
    return (host && has_overrides(host->override_)) || (overrides && has_overrides(*overrides))
        || (host && (host->historical_tail_enabled()
                     || NativeExecutionConsumer::selected_window_pending(*host, &window)))
        || args.warmup_n != 0 || !staged.account_fx_effective_from_ms.empty();
}

NativeRunSpec PineExecutionAdapter::project(const PineStrategyConfig& declaration,
                                             const StagedConfiguration& staged,
                                             const NativeBeginArgs& args,
                                             NativePathOrder path_order,
                                             std::vector<NativeInstrumentFeed>* instrument_feeds) const {
    auto config = declaration;
    if (history_tick_falls_back(config, staged, args, pine_view_of(host_)))
        config.calc_on_every_history_tick = false;
    NativeRunSpec spec;
    history_coverage_.clear();
    if (run_counter_ == std::numeric_limits<std::uint64_t>::max()) {
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "Pine native run counter exhausted");
    }
    const std::string timezone = staged.syminfo.timezone.empty() ? "UTC" : staged.syminfo.timezone;
    const std::string session = staged.syminfo.session.empty() ? "24x7" : staged.syminfo.session;
    // Bind a stable identity only to staged session/timezone facts; labels and
    // source ids never cross this generic identity boundary.
    spec.identity = {session + "@" + timezone, ++run_counter_};

    // A11: sub-two-bar public starts retain the explicit undetected state and
    // intentionally leave both string fields empty.
    // A historical one-bar run has no detectable timeframe, but a stream
    // begin carries an explicit provider timeframe even when its warmup has
    // only one bar.  Preserve that public stream contract rather than
    // erasing the caller's labels into the undetected batch shape.
    // The simple begin has no timeframe argument to preserve when fewer than
    // two bars cannot establish one. A TF-aware public begin is explicit even
    // for one historical bar, and follows the legacy run_tf_impl path.
    spec.timeframe_undetected = args.n < 2 && !args.is_stream
        && args.input_tf.empty() && args.script_tf.empty();
    if (!spec.timeframe_undetected) {
        std::string effective_input = args.input_tf;
        if (effective_input.empty() && args.n >= 2 && args.bars != nullptr) {
            effective_input = detect_timeframe(args.bars, args.n);
        }
        spec.input_tf = std::move(effective_input);
        spec.script_tf = args.script_tf.empty() ? spec.input_tf : args.script_tf;
        // Legacy run_tf_impl used tf_ratio(), for which spelling aliases such
        // as D and 1D are passthrough.  When the input spelling was detected
        // (and therefore was not an explicit public argument), retain the
        // caller's equal-duration script spelling so the generic calendar
        // also takes its raw-label passthrough path.
        if (args.input_tf.empty() && !spec.input_tf.empty() && !spec.script_tf.empty()
            && tf_ratio(spec.input_tf, spec.script_tf) == 1) {
            spec.input_tf = spec.script_tf;
        }
    }
    spec.ticker = staged.syminfo.ticker;
    spec.tickerid = staged.syminfo.tickerid;
    spec.type = staged.syminfo.type;
    spec.currency = staged.syminfo.currency;
    spec.basecurrency = staged.syminfo.basecurrency;
    spec.description = staged.syminfo.description;
    spec.volumetype = staged.syminfo.volumetype;
    spec.timezone = timezone;
    spec.session = session;
    spec.chart_timezone = staged.chart_timezone;
    spec.initial_capital = config.initial_capital;
    spec.point_value = staged.syminfo.pointvalue;
    spec.account_fx = staged.account_fx;
    spec.price_tick = staged.syminfo.finest_tick();
    spec.slippage_ticks = config.slippage < 0 ? 0U : static_cast<std::uint32_t>(config.slippage);
    if (config.backtest_fill_limits_assumption > 0) {
        const auto count = static_cast<std::uint32_t>(config.backtest_fill_limits_assumption);
        // Tick bands use whole multiples of the finest step. Round the ratio
        // before multiplying so the distance is exact in native price ticks.
        const double ticks_per_mintick = staged.syminfo.tick_table.empty()
            ? 1.0 : std::round(staged.syminfo.tick_scale());
        if (!(ticks_per_mintick >= 1.0)
            || ticks_per_mintick > std::numeric_limits<std::uint32_t>::max() / count) {
            throw coded<std::overflow_error>(
                RunFailureCode::run_options_rejected,
                {{"option", "backtest_fill_limits_assumption"}},
                "backtest_fill_limits_assumption exceeds the native tick count");
        }
        spec.limit_fill_penetration_ticks =
            count * static_cast<std::uint32_t>(ticks_per_mintick);
    }
    spec.fee_kind = fee_kind_for(config.commission_type);
    spec.fee_value = config.commission_value;
    spec.quantity_grid = staged.quantity_grid;
    // Lane XSYM-D: another symbol's bars a request site reads are the
    // kernel's instrument feeds, merged by interval there. A run that
    // installs none leaves the field empty, which folds nothing. They are the
    // host's own, moved in rather than copied (AR-R4); a throw below, the
    // validation at the end included, moves them back.
    struct FeedsBack {
        std::vector<NativeInstrumentFeed>* home;
        NativeRunSpec& spec;
        int pending = std::uncaught_exceptions();
        ~FeedsBack() {
            if (home != nullptr && std::uncaught_exceptions() > pending)
                *home = std::exchange(spec.instrument_feeds, {});
        }
    } feeds_back{instrument_feeds, spec};
    if (instrument_feeds != nullptr) spec.instrument_feeds = std::exchange(*instrument_feeds, {});
    // A13: source hosts opt into the generic tolerant batch ingress.
    // Native-only hosts retain the strict Canonical/None defaults.
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    if (args.is_stream) {
        // A36: legacy stream warmups permit zero-valued interim OHLC bars;
        // the final close is checked by the stream preflight boundary.
        spec.legacy_tolerance = static_cast<NativeFeedTolerance>(
            static_cast<std::uint32_t>(spec.legacy_tolerance)
            | static_cast<std::uint32_t>(NativeFeedTolerance::WarmupNonNegativeOHLC));
    }
    spec.path_order = path_order;
    // The link runs both the fill calculations and the orders at the close.
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    // The host subscribes to completed stretches at run begin. The
    // calculation sees the complete chart bar at the decision quote.
    if (config.calc_on_every_history_tick) {
        if (args.is_stream)
            throw coded<std::runtime_error>(RunFailureCode::run_mode_unsupported,
                {{"feature", "calc_on_every_history_tick"}},
                "close-only stream cannot honour compiled declaration: calc_on_every_history_tick");
        // The bound host already captured this begin. Standalone projections
        // have the same borrowed input lifetime and use the same admission.
        std::optional<PineScheduler> standalone;
        const auto* pine = pine_view_of(host_);
        const bool retained = pine && &pine->adapter_ == this;
        if (!retained) standalone.emplace().capture_begin(args);
        auto input = (retained ? pine->scheduler_ : *standalone).retained_input();
        history_coverage_ = history_tick_window(input.data(), static_cast<int>(input.size()),
            spec.input_tf, spec.script_tf, session, timezone, args.bar_magnifier);
        const auto refuse = [&](RunFailureCode code, const std::string& reason,
                                const HistoryTickCoverage* at = nullptr) {
            const char* key = code == RunFailureCode::run_mode_unsupported ? "feature" : "option";
            RunFailureArgs facts{{key, "calc_on_every_history_tick"},
                                 {"chart_interval", spec.script_tf}};
            if (at) {
                facts.emplace_back("lower_clock", at->lower_clock);
                facts.emplace_back("phase", at->phase);
                if (at->chart_open_ms) facts.emplace_back("chart_open_ms", *at->chart_open_ms);
            }
            for (auto& row : history_coverage_)
                if (row.reason.empty()) row.reason = at ? "run refused before execution" : reason;
            facts.emplace_back("history_tick_coverage", history_tick_coverage_json(history_coverage_));
            throw coded<std::runtime_error>(code, std::move(facts), reason);
        };
        if (config.varip_storage != PineVaripStorage::OutsideStore)
            refuse(RunFailureCode::run_mode_unsupported,
                   "calc_on_every_history_tick does not support varip objects in the Store");
        for (const auto& row : history_coverage_) {
            if (!row.reason.empty())
                refuse(RunFailureCode::run_options_rejected, row.reason, &row);
        }
        if (args.bar_magnifier && (args.magnifier_samples != 4
            || args.magnifier_distribution != MagnifierDistribution::ENDPOINTS
            || args.magnifier_volume_weighted))
            refuse(RunFailureCode::run_options_rejected,
                   "history magnifier requires four literal lower OHLC points");
        spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
        spec.max_recalculations_per_point = 0;
        spec.exact_waypoint_execution = true;
    }
    // Pine's request_abort surface reports a cooperative cancellation through
    // status, not through last_error(). Native-only hosts retain Error.
    spec.abort_reporting = NativeAbortReporting::Quiet;
    // RP3/RP9 (L2): the kernel records the equity curve and its extremes; the
    // source host keeps only the Pine cadence that marks where the points
    // fall (pine_strategy_host.cpp scheduler_mark_report_point). TradingView's
    // range-end report — which re-marks the curve's last point and re-folds
    // every extreme from it (pine_strategy_host.cpp scheduler_record_range_end)
    // — is report shape, not a mark-to-market row, so the kernel's own
    // range-end producer stays off and report_open_position_at_end with it.
    //
    // R5 audit lane Q6 measured what that costs. The ROWS are no longer
    // duplicated: scheduler_record_range_end calls the kernel's generic
    // producer (NativeExecutionConsumer::append_open_position_report_rows),
    // and tests/test_adapter_range_end_relower.cpp asserts both sides get
    // the identical rows out of it (RE1 pnl=500/300 with no fee; RE2
    // pnl=479.5 comm=20.5 and 279.30000000000001/20.700000000000003 at
    // 0.1 %). What this policy value keeps out is the SHAPE, and each piece
    // is a named divergence in docs/design/native-feature-parity.md §3.7:
    // the equity re-mark off the NET row P&L (RE2: the curve's last point
    // reads eq=100758.8 op=0 here against the kernel's eq=100800 op=800 —
    // 41.2 apart, the round-trip commission of both lots), the extreme
    // re-fold that follows it (RE3: maxru=1758.8000000000029 against 1800),
    // the same-bar bracket re-sort, and three marks on the terminal bar
    // against the kernel's one at run end. RE4, the flat control, agrees on
    // both sides, so every divergence above belongs to the range end.
    spec.report_policy = NativeReportPolicy::KernelRecordedAtHostMarks;
    // The link supplies the entry limits and allowed direction to the machine.
    spec.allowed_open_directions = NativeOpenDirections::Both;
    if (host_ != nullptr)
        NativeExecutionConsumer::bound(*host_).stage_lower_path_source(nullptr);
    if (args.bar_magnifier) {
        // pine_scheduler.cpp:894-899/:1035-1041 supplied the legacy
        // volume-weighted bound.  The native API's generic default remains
        // 64; the source provider owns this policy projection.
        const int volume_weighted_cap =
            legacy_volume_weighted_max_samples(args.magnifier_samples);
        const bool synthesized = spec.timeframe_undetected || spec.input_tf == spec.script_tf;
        if (synthesized) {
            IntrabarPath::synthesized path;
            path.samples = args.magnifier_samples;
            path.distribution = args.magnifier_distribution;
            path.volume_weighted = args.magnifier_volume_weighted;
            path.volume_weighted_min_samples = args.magnifier_volume_weighted_min_samples;
            path.volume_weighted_max_samples = volume_weighted_cap;
            spec.intrabar.value = std::move(path);
        } else {
            // A18: a genuinely finer supplied feed uses a lower-timeframe
            // path. The generic validator owns duration and
            // divisibility rejection for any non-finer malformed pairing.
            // TradingView's magnifier walks its own intrabars at its table's
            // timeframe, not the feed: on a 15-minute chart 2-minute bars,
            // each owned by the chart bar holding its last minute, between
            // the chart bar's own open and close (the TradingView intrabar import,
            // tests/fixtures/magnifier_intrabars). The path is built from the
            // feed and stays on its grid, so its literal is the input's.
            IntrabarPath::lower_tf path;
            if (host_ != nullptr) {
                NativeExecutionConsumer::bound(*host_).stage_lower_path_source(
                    make_magnifier_path_source(args.bars, args.n, spec.input_tf,
                                               spec.script_tf, spec.session, spec.timezone));
            } else if (args.bars && args.n > 0) {
                // Standalone projection remains a value-only reference path.
                path.bars = tradingview_magnifier_bars(
                    args.bars, args.n, spec.input_tf, spec.script_tf, spec.session,
                    spec.timezone);
            }
            path.tf = spec.input_tf;
            path.samples = args.magnifier_samples;
            path.distribution = args.magnifier_distribution;
            path.volume_weighted = args.magnifier_volume_weighted;
            path.volume_weighted_min_samples = args.magnifier_volume_weighted_min_samples;
            path.volume_weighted_max_samples = volume_weighted_cap;
            // Real lower-timeframe bars already carry the legacy four
            // turning points.  Preserve the source broker's continuous
            // segment crossing over those points: a stop reached between the
            // open and an endpoint fills at its level, while synthesized
            // paths below retain the sampled one-price/gap semantics.
            path.sample_eligibility = IntrabarPath::SampleEligibility::ContinuousSegments;
            spec.intrabar.value = std::move(path);
        }
    } else if (!config.calc_on_every_history_tick && !spec.timeframe_undetected
               && (args.magnifier_samples != 4
                   || args.magnifier_distribution != MagnifierDistribution::ENDPOINTS)) {
        // Legacy TF-aware callers accept inactive sampler arguments. Preserve
        // that source-surface shape without relaxing the strict native public
        // API: an empty lower path is already defined to fall back to the
        // caller's confirmed script-bar path at delivery.
        IntrabarPath::lower_tf inert;
        inert.tf = spec.input_tf;
        inert.samples = 4;
        inert.distribution = MagnifierDistribution::ENDPOINTS;
        inert.volume_weighted = false;
        inert.volume_weighted_min_samples = 2;
        inert.volume_weighted_max_samples = 64;
        inert.sample_eligibility = IntrabarPath::SampleEligibility::ContinuousSegments;
        spec.intrabar.value = std::move(inert);
    }
    // Use the kernel's default journal window.
    spec.event_retention = NativeEventRetention::Window;
    const auto validation = host_ != nullptr
        ? NativeExecutionConsumer::bound(*host_).normalize_projected_spec(spec)
        : native_bar_views_v1::normalize_native_run_spec(spec, {});
    if (!validation) {
        throw_timeframe_refusal(spec, validation);
        const char* name = nullptr;
        auto failure = run_spec_field_failure(validation.field, name);
        const auto label = name ? name : std::to_string(static_cast<unsigned>(validation.field));
        throw coded<std::logic_error>(
            std::move(failure), "Pine adapter produced invalid native run spec field " + label);
    }
    // Projection owns only the standalone exit service. Trade and dependency
    // workspaces are installed once by the admitted run's consumer/host setup.
    const CacheDefaults defaults;
    const auto& cache_policy = host_ ? host_->cache_policy_for_run() : defaults;
    auto exit_scratch = detail::make_exit_scratch(spec.identity, cache_policy.projection_exit_pages);
    if (host_) {
        const auto& core = NativeExecutionConsumer::bound(*host_).request_core();
        core.stage_close_order(lot_close_order(config));
        core.stage_whole_tick_fills();
    }
    if (host_ && spec.limit_fill_penetration_ticks != 0u && finite_positive(spec.price_tick)
        && !args.is_stream && !args.bar_magnifier) {
        native_order::stage_limit_penetration_policy(
            NativeExecutionConsumer::bound(*host_).request_core(),
            {true, this, [](const void* context,
                            const native_order::RequestHandle& handle) noexcept {
                const auto& adapter = *static_cast<const PineExecutionAdapter*>(context);
                const auto row = adapter.placement_.find(handle.incarnation);
                return row != adapter.placement_.end() && source_stop_limit_order(row->second);
            }});
    }
    exit_scratch_ = std::move(exit_scratch);
    return spec;
}

std::uint64_t PineExecutionAdapter::key_for(const SourceId& left, const SourceId& right) const noexcept {
    return source_key(left, right);
}

PineSizingSnapshot PineExecutionAdapter::sizing_snapshot() const {
    PineSizingSnapshot snapshot;
    snapshot.placement_evaluation = history_evaluation_;
    const auto& host = require_host();
    if (const auto point = detail::callback_point(host)) {
        // The source broker captures its signal tuple at the tick-built close,
        // never at the raw sub-tick callback print.  Preserve that one basis
        // for frozen sizing, money-band admission and the paired FX fact.
        snapshot.mark = nearest_tick(point->price, staged_.syminfo.mintick);
        snapshot.price = snapshot.mark;
        mark_sizing_equity(snapshot, snapshot.mark);
    }
    snapshot.fx = staged_.account_fx;
    if (const auto point = detail::callback_point(host))
        snapshot.fx = active_staged_fx(point->decision.sub_bar_open_ms);
    return snapshot;
}

// TradingView sizes an order from flat at no more than 100 percent of equity
// when both margins are off (measured without commission). Apply the cap to
// the money, before taking any commission out of it.
double PineExecutionAdapter::default_percent_of_equity() const noexcept {
    if (config_.default_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
        && margins_disabled()) {
        return std::min(config_.default_qty_value, 100.0);
    }
    return config_.default_qty_value;
}

// The money a default-quantity declaration converts is either the declared
// cash or a percentage of the equity the snapshot marked. That money,
// not the equity it is a percentage of, is rounded before buying whole lots
// (lab tv tapes tests/fixtures/margin_residual w5b-sz-eur-p50-10m and -p33-10m:
// on ten million, whose equity carries more decimals than ten digits keep,
// rounding the equity first floors 44 of the 504 quantities at 50 % and 37 at
// 33 % one lot off TradingView's, and no rounding at all 8 and 18; at 100 %
// the two roundings are one number, w5b-sz-eur-p100-10m-0410, where no
// rounding misses 98 of 130; lane W5B-ENG-MARGIN-RESIDUAL). Which equity that
// is (ab9714be pine_fills.cpp:1411-1426, restated in
// percent_commission_live_equity) and this rounding are source policy the
// generic EquityFraction basis deliberately does not model, so the source
// hands the core the money and the core converts it.  Any other declaration
// has no money of its own and returns NaN.
//
// Under a cash commission the percentage is taken of strategy.equity -- every
// open entry fee charged, the cash fees percent_commission_live_equity
// restores included -- and the fee the order itself pays is left out of the
// money: the value per order, or the value per unit, so that the units' notional
// and their fee together spend the money (units = pct * E / (price * pointvalue
// + fee)).  The cash-sizing fee correction, `lab tv` tapes tests/fixtures/cash_fee_sizing:
// every sized entry of the thirteen tapes there (percentages 50, 100 and 200,
// long and short, flat, pyramided, after a partial close, reversing, priced
// entries and strategy.order, point values 1 and 50) and all 366 trades of
// corpus order-percent-equity-cash-commission-01.
double PineExecutionAdapter::default_sizing_cash(
        const PineSizingSnapshot& sizing) const {
    if (config_.default_qty_type == static_cast<int>(QtyType::CASH)) {
        if (!std::isfinite(config_.default_qty_value)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
        }
        return staged_.quantity_grid ? source_money_round(config_.default_qty_value)
                                     : config_.default_qty_value;
    }
    if (config_.default_qty_type != static_cast<int>(QtyType::PERCENT_OF_EQUITY)) return kNaN;
    return percent_sizing_cash(sizing, default_percent_of_equity());
}

// The default percentage and a typed one take their money from this one sum.
double PineExecutionAdapter::percent_sizing_cash(
        const PineSizingSnapshot& sizing, double percent) const {
    if (charges_cash_fee()) {
        if (!finite_positive(sizing.strategy_equity)) {
            if (!std::isfinite(sizing.strategy_equity)) {
                engine_command_value_invalid_or_count("sizing.basis", EngineValueStage::sizing,
                                                     EngineValueReason::nonfinite);
            }
            return kNaN;
        }
        const double equity = staged_.quantity_grid ? source_money_round(sizing.strategy_equity)
                                                    : sizing.strategy_equity;
        const double money = percent / 100.0 * equity;
        if (!std::isfinite(money)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
        }
        if (config_.commission_type == static_cast<int>(CommissionType::CASH_PER_ORDER)) {
            const double cash = money - config_.commission_value;
            if (!std::isfinite(cash)) {
                engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                     EngineValueReason::nonfinite);
            }
            return cash;
        }
        // The core converts cash / unit_cost; this cash leaves
        // units * (unit_cost + fee) == money.
        const double unit_cost = sizing.price * staged_.syminfo.pointvalue * sizing.fx;
        if (!finite_positive(unit_cost)) {
            if (!std::isfinite(unit_cost)) {
                engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                     EngineValueReason::nonfinite);
            }
            return kNaN;
        }
        const double divisor = unit_cost + config_.commission_value;
        if (!std::isfinite(divisor)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
        }
        const double cash = money * unit_cost / divisor;
        if (!std::isfinite(cash)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
        }
        return cash;
    }
    if (!finite_positive(sizing.equity)) {
        if (!std::isfinite(sizing.equity)) {
            engine_command_value_invalid_or_count("sizing.basis", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
        }
        return kNaN;
    }
    const double money = percent / 100.0 * sizing.equity;
    const double cash = staged_.quantity_grid ? source_money_round(money) : money;
    if (!std::isfinite(money) || !std::isfinite(cash)) {
        engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                             EngineValueReason::nonfinite);
    }
    return cash;
}

// A percentage declaration reserves a percentage commission out of its own
// money before converting; a cash declaration does not.  The divisor is the
// exact inverse of the charge, which is what native_order::Sized spells as
// reserve_percent_fee.
bool PineExecutionAdapter::default_sizing_reserves_percent_fee() const noexcept {
    return config_.default_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
        && config_.commission_type == static_cast<int>(CommissionType::PERCENT)
        && config_.commission_value > 0.0;
}

bool PineExecutionAdapter::charges_cash_fee() const noexcept {
    return (config_.commission_type == static_cast<int>(CommissionType::CASH_PER_ORDER)
            || config_.commission_type == static_cast<int>(CommissionType::CASH_PER_CONTRACT))
        && config_.commission_value > 0.0;
}

bool PineExecutionAdapter::default_sizing_reserves_cash_fee() const noexcept {
    return config_.default_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
        && charges_cash_fee();
}

// Floor the raw quotient of the rounded budget and the executable price.
// The core hands back that quotient (ExecutionGridPolicy::ExplicitUnits).
double PineExecutionAdapter::default_sizing_lot_floor(double units) const noexcept {
    if (staged_.quantity_grid) {
        // For a decimal step, floor the quotient's shortest decimal.
        if (!default_sizing_reserves_percent_fee() && !default_sizing_reserves_cash_fee()
            && staged_.syminfo.pointvalue == 1.0 && staged_.account_fx == 1.0
            && staged_.account_fx_effective_from_ms.empty()) {
            if (const auto floored = decimal_floor_lot(units, *staged_.quantity_grid))
                return *floored;
        }
        return source_money_floor_lot(units, staged_.quantity_grid);
    }
    return units;
}

// The core intent a default-quantity declaration spells: the source money as
// the CashValue basis, the core's fee reserve, the raw quotient for the source
// lot floor, frozen at acceptance against the signal rule.  No money, no shape.
std::optional<native_order::Sized> PineExecutionAdapter::default_sizing_shape(
        const PineSizingSnapshot& sizing) const {
    const double cash = default_sizing_cash(sizing);
    if (!finite_positive(cash)) return std::nullopt;
    native_order::Sized sized;
    sized.basis = native_order::CashValue{cash};
    sized.time = native_order::SizeTime::AtAcceptance;
    sized.price = native_order::SizePrice::SignalOnTick;
    sized.grid_policy = native_order::ExecutionGridPolicy::ExplicitUnits;
    sized.reserve_percent_fee = default_sizing_reserves_percent_fee();
    return sized;
}

// The placement-time default quantity: the source's money band and
// affordability gates consume it before any request exists (entry(): "The TV
// money band is a source policy"), so the source asks the core for its own
// conversion and floors it -- the arithmetic exists once (R5 N11).
double PineExecutionAdapter::default_sizing_units(const PineSizingSnapshot& sizing) const {
    if (!finite_positive(sizing.price) || !finite_positive(sizing.fx)) {
        if (!std::isfinite(sizing.price) || !std::isfinite(sizing.fx)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
        }
        return 0.0;
    }
    const auto sized = default_sizing_shape(sizing);
    if (!sized) return 0.0;
    const auto quotient = require_host().native_sized_units(
        *sized, sizing.price, sizing.equity, sizing.fx);
    return quotient ? default_sizing_lot_floor(*quotient) : 0.0;
}


std::optional<native_order::Sized> PineExecutionAdapter::default_sizing_intent(
        const PineSizingSnapshot& sizing, bool is_long) const {
    // The core converts at the run's own point value; whether it also converts
    // at the source's FX rate is decided where it accepts the command
    // (core_sizing_price_matches), so a staged FX series keeps this shape.
    if (!finite_positive(staged_.account_fx)
        || !finite_positive(sizing.price) || !finite_positive(staged_.syminfo.pointvalue)
        || !finite_positive(staged_.syminfo.mintick)) {
        return std::nullopt;
    }
    auto sized = default_sizing_shape(sizing);
    if (sized) sized->side = is_long ? native_order::Side::Long : native_order::Side::Short;
    return sized;
}

double PineExecutionAdapter::default_market_sizing_price(
        double mark, bool is_long) const noexcept {
    return submission_quote(mark, is_long, kNaN, kNaN, staged_.syminfo.mintick,
                            config_.slippage).slipped;
}

native_order::Group PineExecutionAdapter::group_for(const std::string& name, int type,
                                                     std::int64_t cohort,
                                                     bool exit_family) const {
    if (name.empty() || type == 0) return native_order::NoGroup{};
    // Key an OCA group by name, effect type (cancel vs reduce, #1182), and
    // family (entry vs exit, #1201) so an entry and an exit sharing oca_name
    // stay apart while two entries or two exits of the same name and type
    // still share a group.
    const auto effect = type == 1
        ? native_order::GroupEffect::Cancel
        : native_order::GroupEffect::Reduce;
    const char tag[3] = {
        '\0',
        type == 1 ? '\x01' : '\x02',
        exit_family ? '\x02' : '\x01',
    };
    const auto group = fnv_append(fnv_string(name), tag, sizeof(tag));
    return native_order::Member{group == 0 ? 1 : group, cohort, effect};
}

bool PineExecutionAdapter::core_sizes_default_opening(bool is_long) const {
    PineSizingSnapshot sizing = sizing_snapshot();
    if (!finite_positive(sizing.mark)) return false;
    sizing.price = default_market_sizing_price(sizing.mark, is_long);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    sizing.price = fixture_adapter_execution_value("slippage.default.core", sizing.price);
#endif
    check_slippage_fill_price(sizing.price, std::isfinite(sizing.mark));
    mark_sizing_equity(sizing, sizing.mark);
    const double units = default_sizing_units(sizing);
    return keeps_sequential_sizing(is_long, detail::run_position(require_host()).signed_units)
        && finite_positive(units)
        && default_sizing_intent(sizing, is_long).has_value()
        && core_sizing_price_matches(sizing, is_long);
}

bool PineExecutionAdapter::keeps_sequential_sizing(bool is_long, double position) const noexcept {
    // A bracketed pair can still be formed later in this execution. Its
    // first entry must remain eligible for the sequential fill rule.
    return config_.default_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
        && config_.pyramiding <= 1 && position != 0.0 && (position > 0.0) != is_long;
}

bool PineExecutionAdapter::core_sizing_price_matches(
        const PineSizingSnapshot& sizing, bool is_long) const {
    const double tick = staged_.syminfo.mintick;
    if (!finite_positive(tick) || !finite_positive(sizing.price)) return false;
    // The core freezes at its own live frame, never at a retained one a replay
    // is reading, so this prediction reads the live point.
    const auto point = detail::live_callback_point(require_host());
    if (!point || !finite_positive(point->price)) return false;
    // The core freezes the quotient at the FX of the acceptance coordinate (a
    // script calculation's coordinate is the next bar's open); the source
    // sized at its sub-bar open's. They differ only across a curve step.
    if (active_staged_fx(point->decision.coordinate.effective_time_ms) != sizing.fx) return false;
    // SizePrice::SignalOnTick in the core's own arithmetic -- its nearest tick
    // is std::round with ties away from zero, not this file's
    // floor(v / tick + 0.5) -- so this is a comparison against the core and
    // not a restatement of the source rule.  The two agree on every price a
    // tick ladder can present; where they would not, the command keeps its
    // host-resolved intent and its own frozen quantity.
    const auto on_tick = [tick](double value) { return std::round(value / tick) * tick; };
    const double ticks = config_.slippage < 0 ? 0.0 : static_cast<double>(config_.slippage);
    const double slipped = is_long ? on_tick(point->price) + ticks * tick
                                   : on_tick(point->price) - ticks * tick;
    return on_tick(slipped) == sizing.price;
}


bool PineExecutionAdapter::fixed_unmargined_market_batch_scope() const {
    return config_.pyramiding >= 2
        && config_.default_qty_type == static_cast<int>(QtyType::FIXED)
        && config_.margin_long == 0.0 && config_.margin_short == 0.0
        && config_.commission_value == 0.0 && !config_.calc_on_order_fills
        && same_point_pair_scope();
}

// The flat-entry pair handling: where the flat-pair rules of the entry/reversal fill ordering hold
// -- the order at one fill point, the later call's transaction of its own
// quantity plus the pending market's, and that transaction's admission. The
// zero-cost batch above is its subset; TradingView books a commissioned pair
// the same way, the admission leaving the commission out (lab tv w6-f10i,
// w6-f10j, w6b-p1b/p1c/p1d), a pair under any pyramiding, same-side lots by
// rank too (w6-f10c, w6b-p2a/p2b/p2c), and a pair under calc_on_order_fills
// placed outside a fill recalculation (w6-f10f, w6b-p4a/p4b;
// tests/fixtures/same_point_entries).
bool PineExecutionAdapter::same_point_pair_scope() const {
    const bool all_in_percent = config_.default_qty_type
        == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
        && config_.default_qty_value >= 100.0;
    const bool fixed_default = config_.default_qty_type == static_cast<int>(QtyType::FIXED);
    const bool variable_default = config_.default_qty_type == static_cast<int>(QtyType::CASH)
        || (config_.default_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
            && config_.default_qty_value < 100.0);
    const bool variable_short_seed = variable_default && short_seed_context_is_live();
    if (!host_ || config_.process_orders_on_close
        || coof_recalc_active_ || config_.close_entries_rule_any || all_in_percent
        || (!fixed_default && !variable_short_seed)
        || config_.slippage != 0
        || risk_.direction != 0 || risk_.max_cons_loss_days != 0
        || risk_.max_drawdown > 0.0 || risk_.max_intraday_loss > 0.0
        || risk_.max_position_size > 0.0 || risk_.halted || cap.active()) {
        return false;
    }
    const auto state = detail::run_state(require_host());
    const auto* inert = state.spec ? state.spec->intrabar.lower() : nullptr;
    const auto views = detail::run_consumer(require_host()).bar_views();
    const bool inactive_sampler_path = inert != nullptr && inert->bars.empty()
        && (views.lower_path == nullptr || views.lower_path->count() == 0)
        && inert->tf == state.spec->input_tf && inert->samples == 4
        && inert->distribution == MagnifierDistribution::ENDPOINTS
        && !inert->volume_weighted && inert->volume_weighted_min_samples == 2
        && inert->volume_weighted_max_samples == 64
        && inert->sample_eligibility == IntrabarPath::SampleEligibility::ContinuousSegments;
    return state.spec != nullptr
        && (state.spec->intrabar.is_none() || inactive_sampler_path);
}


namespace detail {
namespace {
// Process-wide, not thread_local: a strategy module is dlopen'd, and every
// thread_local it reads per bar is a dynamic TLS lookup.
std::atomic<bool> retain_rows{false};
std::atomic<std::uint64_t> rows_erased{0};
} // namespace
void set_retain_retired_rows(bool retain) noexcept {
    retain_rows.store(retain, std::memory_order_relaxed);
}
bool retain_retired_rows() noexcept { return retain_rows.load(std::memory_order_relaxed); }
std::uint64_t retired_rows_erased() noexcept { return rows_erased.load(std::memory_order_relaxed); }
} // namespace detail


// The retired-row compaction: which placement rows can go.
//
// retire() takes a request out of the live collections when it stops
// working; its row used to stay for the rest of the run. Here, at every bar
// open -- the start of an outermost native callback, after
// observe_terminal_receipts() has consumed every command event up to the
// high water (so the terminal receipt of every retired request has been
// observed, and no applied notification is still queued: the kernel drains
// them when the callback that caused them returns) -- each row whose request
// is not live is erased unless some reader can still reach it. The readers,
// by how they reach a row:
//   - by a live handle (live_handles_, live_by_source_key_,
//     first_open_newborns_, the precommit/terms target, a list the same call
//     built from those): a live row is never erased;
//   - by a kernel event (on_applied, observe_terminal_receipts, the commands
//     visited after the receipt cursor): consumed before the sweep;
//   - by a handle another collection holds: the roots below keep the row;
//   - by a whole-table scan: a row is kept while some scan could still accept
//     it (the pins below), or the scan reads a compact record instead
//     (PlacementTable: the per-id sequence minima, the non-margin source
//     ids; BracketRoster: the consumed legs; CohortFacts: the sides of the
//     erased openings; PlacementSnapshot::chain_origin_sequence).
// Roots: the cohorts' opened lists and the host's open lots (an opening
// while it holds units); every handle a queued command's snapshot or request
// names (bracket origin, paired reversal parent, close-all preservation,
// predecessor, lifecycle target, reservation owner, wait/bind owner); the
// anchored relative legs and the parent being materialized; the short-seed
// plans.
// Pins, one per scan that reads rows of requests that are no longer live:
//   K1 an unwithdrawn lifecycle for its owner: a suspended individual order
//      or a cycle-wide leg whose exposure may return; askable origins also keep
//      non-dormant rows and one dormant representative per family. Margin revival,
//      reversal suspension and pair hold read lifecycles; exit() asks whether
//      an opened origin's leg was consumed;
//   K2 a current-cycle row naming a revival candidate as its predecessor,
//   K3 the first later-bar current-cycle exit of the same family, source id
//      and from-entry id with different stop bits: the revival's superseded
//      test asks whether ANY such re-issue exists, and a row's family, ids, placement bar and stop
//      never change, so the lowest-incarnation one answers for every later
//      one (pinning them all kept two rows per exit per bar through a flat
//      cycle that re-issues its exits every bar, each walked at every bar
//      open);
//   K4 an immediate strategy.close placed on this bar or later
//      (immediate_close_placed_on asks about the current bar);
//   K5 an entry or raw order placed on the previous bar or later (the open
//      admission counts the previous bar's entry commands);
//   K7 an entry of a sequential group that still has a live or queued member
//      (resolve_terms pairs the group's ranks);
//   K8 an opening flat stop entry whose placement bar a live or queued entry
//      shares, or placed on this bar or later (the flat dual-stop test of
//      resolve_terms and on_applied).
// K1 leaves a leg of an ended cycle bound to an origin that can never open
// again: the revival never picks an ended cycle, and origin_leg_consumed only
// asks about opened origins, so its lifecycle is read by nobody.
//
// Nor does K1 keep a dormant leg bound to an askable origin,
// or an origin-free current-cycle leg, once the superseded test answers -- some
// row of the cycle names it (or its target) as its predecessor, or a later-bar
// exit of the same family and ids has a different stop. K2 and K3 keep one such row for as long
// as the leg is a candidate, so a leg superseded now stays superseded for the
// rest of its cycle: the revival never picks it again, and the suspension and
// the pair hold only rewrite its own lifecycle, which nothing else reads. A
// cycle that cancels and re-places its exits every bar at a moving level no
// longer holds a row per bar.
//
// The cancelled-origin retirement: nor a leg the script withdrew (every leg retired, by
// strategy.cancel or strategy.cancel_all whether it was live or dormant:
// retire_cancelled_exits), whatever its cycle, unless it is bound to an
// askable origin as its family's one representative. A withdrawn leg is no candidate
// and K2/K3 keep nothing for it; it answers no consumed-leg question either
// (origin_leg_consumed), so the script may place the exit again for the same
// origin. Among the non-dormant rows of a binding -- origin, exit id,
// from-entry and family -- the representative is therefore the newest
// withdrawn lifecycle, which a later leg of that binding supersedes; among
// its dormant rows it is the oldest (the origin pin). An origin so holds a
// bounded number of withdrawn rows however often its exit is cancelled and
// re-placed. A cycle that cancels and re-places an exit every bar at the same
// level -- no re-issue at another stop supersedes it -- no longer holds a row
// per bar either.
//
// O1W: a terminally filled named origin-free limit without any stop/loss/trail
// or inherited replacement definition is not a revival candidate. K2, K3 and
// the ordinary roots still keep it when another reader needs its identity.
// Global filled limits retain K1: they can supersede global dormant legs that
// are outside K3's named candidate population.
void PineExecutionAdapter::sweep_retired_rows(const NativeDecisionContext& context, RetirementWork& work) {
    // The previous bars' trades are final: their exit phases fold once.
    const std::size_t phase_base = detail::run_consumer(require_host()).closed_trade_prefix().base;
    if (exit_phase_final_ < phase_base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase fold precedes the sealed prefix");
    const auto finish_phases = [&] {
        for (; exit_phase_final_ < phase_base + trade_exit_phase_.size(); ++exit_phase_final_) {
            exit_phase_digest_ = fold_exit_phase(exit_phase_digest_,
                                                 trade_exit_phase_.at(exit_phase_final_ - phase_base));
        }
        detail::run_consumer(require_host()).finish_exit_phase_restart();
    };
    const bool retain_rows = detail::retain_retired_rows(); RetirementObservation observation(*this, work);
    // Every live handle has a row; nothing beyond them means nothing retired.
    if (placement_.size() <= live_handles_.size()) { finish_phases(); return; }
    const int interval = context.coordinate.interval_index;
    const std::int64_t cycle = NativeExecutionConsumer::last_opened_cycle(require_host());
    ++work.placement_sweeps;
    auto& sweep = retired_row_scratch_;
    sweep.clear();
    const auto contains = [](const std::vector<std::uint64_t>& sorted, std::uint64_t value) {
        return std::binary_search(sorted.begin(), sorted.end(), value);
    };
    const auto exit_family = [](PineOrderFamily family) {
        return family == PineOrderFamily::ExitLimit || family == PineOrderFamily::ExitStop
            || family == PineOrderFamily::ExitTrail;
    };
    // The origins a live leg or an opened entry answers for (K1, and the
    // consumed-leg facts pruned below).
    auto& askable_origins = sweep.askable_origins;
    for (const auto& handle : live_handles_) askable_origins.push_back(handle.incarnation);
    for (const auto& cohort : cohorts_by_id_.held_rows()) {
        for (const auto& opening : cohort.second.opened)
            askable_origins.push_back(opening.incarnation);
    }
    std::sort(askable_origins.begin(), askable_origins.end());
    askable_origins.erase(std::unique(askable_origins.begin(), askable_origins.end()),
                          askable_origins.end());
    // One dormant origin pin per (origin, exit id, from-entry, family), in
    // oldest incarnation order, withdrawn or not: the leg a declined pair
    // held stays the origin's record of that binding while the origin is
    // askable. Keep its lifecycle; do not replace it with a sticky bit.
    auto& origin_pins = sweep.origin_pins;
    placement_.visit_rows([&](std::uint64_t, const PlacementSnapshot& value) { ++work.row_visits; ++work.pin_rows; observe_retirement_expiry(value, interval);
        if (!exit_family(value.family) || !value.legs.dormant()
            || value.legs.target().incarnation == 0
            || !contains(askable_origins, value.bracket_origin.incarnation)) return false;
        const bool represented = std::any_of(origin_pins.begin(), origin_pins.end(),
            [&](const PlacementSnapshot* pin) {
                ++work.pin_comparisons; return pin->bracket_origin == value.bracket_origin && pin->family == value.family
                    && pin->source_id == value.source_id && pin->from_entry == value.from_entry;
            });
        if (!represented) origin_pins.push_back(&value);
        return false;
    });
    // A withdrawn leg answers no consumed-leg question and is never revived,
    // so a later leg of its binding -- the same origin, exit id, from-entry
    // and family -- leaves nothing to ask it: the origin keeps the newest
    // withdrawn lifecycle of a binding, not one per cancel.
    const auto superseded_withdrawal = [&](std::uint64_t incarnation,
                                           const PlacementSnapshot& value) {
        const PlacementTable& rows = placement_;
        for (auto it = rows.upper_bound(incarnation); it != rows.end(); ++it) {
            const PlacementSnapshot& peer = it->second; ++work.row_visits; ++work.peer_visits;
            if (peer.legs.target().incarnation != 0 && peer.family == value.family
                && peer.bracket_origin == value.bracket_origin
                && peer.source_id == value.source_id && peer.from_entry == value.from_entry) return true;
        }
        return false;
    };
    const auto pinned_by_itself = [&](std::uint64_t incarnation, const PlacementSnapshot& value) {
        // K1: a spent child has no cycle-wide claim.
        // Global legs need no named exposure; an empty named cohort may reopen.
        // Exposure at this sweep cannot decide what a later margin call reads.
        // Supersession below still releases legs the revival can no longer use.
        const bool askable = contains(askable_origins, value.bracket_origin.incarnation);
        if (value.legs.target().incarnation != 0 && needs_retired_lifecycle(value)
            && !filled_limit_without_revival(value)
            && ((value.last_opening_at_placement() >= cycle && !withdrawn(value.legs))
                || (askable && !value.legs.dormant()
                    && (!withdrawn(value.legs) || !superseded_withdrawal(incarnation, value)))
                || std::find_if(origin_pins.begin(), origin_pins.end(), [&](const auto* pin) { ++work.pin_comparisons; return pin == &value; }) != origin_pins.end())) return true;
        // K4
        if (value.family == PineOrderFamily::Close && value.immediately
            && value.projection_created_bar >= interval) {
            return true;
        }
        // K5: last_broker_open_ms_ is still the prior script bar's open (on_bar_open updates it after this sweep).
        return (value.family == PineOrderFamily::Entry || value.family == PineOrderFamily::Order)
            && value.placement_script_open_ms >= last_broker_open_ms_;
    };
    // An askable-origin leg, dormant or not, stays pinned for its cycle as
    // v1.6.3's K1 pinned it: releasing a dormant one let the sweep erase its
    // supersessor while K3 kept the released leg as a witness, and the margin
    // revival then restored the superseded leg.
    const auto held_by_cycle = [&](std::uint64_t incarnation, const PlacementSnapshot& value) {
        return pinned_by_itself(incarnation, value) && value.last_opening_at_placement() == cycle
            && exit_family(value.family) && !value.from_entry.empty()
            && !withdrawn(value.legs)
            && !contains(askable_origins, value.bracket_origin.incarnation);
    };
    auto& held = sweep.held;
    bool unpinned = false;
    // K5 ages in script-bar space even when a chart gathers finer input;
    // only the current and previous script bars keep their retired commands.
    auto askable_cursor = askable_origins.begin();
    placement_.visit_rows([&](std::uint64_t incarnation, const PlacementSnapshot& value) { ++work.row_visits; ++work.gate_rows;
        const bool cycle_held = held_by_cycle(incarnation, value);
        if (!cycle_held && pinned_by_itself(incarnation, value)) return false;
        while (askable_cursor != askable_origins.end() && *askable_cursor < incarnation)
            ++askable_cursor;
        if (askable_cursor != askable_origins.end() && *askable_cursor == incarnation)
            return false;
        if (cycle_held) {
            held.push_back({incarnation, &value});
            return false;
        }
        unpinned = true;
        return true;
    });
    // The revival's exact superseded test, over retained rows. Supersessors
    // are newer than their named leg/target, so start above the oldest name
    // or the memo's previously read high water.
    auto& released = sweep.released;
    auto& memo = sweep.unsuperseded;
    const auto release_superseded = [&] {
        if (held.empty()) return;
        const std::uint64_t top = placement_.high_water();
        std::uint64_t scan_from = std::numeric_limits<std::uint64_t>::max();
        std::size_t cursor = 0;
        for (auto& leg : held) {
            while (cursor < memo.size() && memo[cursor].first < leg.incarnation) ++cursor;
            if (cursor < memo.size() && memo[cursor].first == leg.incarnation) {
                leg.read_through = memo[cursor].second;
            } else {
                const std::uint64_t target = leg.row->legs.target().incarnation;
                leg.read_through = std::min(leg.incarnation, target) - 1;
            }
            scan_from = std::min(scan_from, leg.read_through);
        }
        // Every leg was read through the high water, and no row has been
        // placed since: nothing new to read, and the memo stands.
        if (scan_from >= top) return;
        const auto stop_bits = [](double value) {
            std::uint64_t out = 0;
            std::memcpy(&out, &value, sizeof(out));
            return out;
        };
        const PlacementTable& rows = placement_;
        for (auto it = rows.upper_bound(scan_from); it != rows.end(); ++it) {
            const PlacementSnapshot& peer = it->second; ++work.row_visits; ++work.peer_visits;
            if (peer.last_opening_at_placement() != cycle) continue;
            const bool reissue = exit_family(peer.family);
            const std::uint64_t named = peer.projection_predecessor;
            if (named == 0 && !reissue) continue;
            for (auto& leg : held) { ++work.held_comparisons;
                if (leg.released || it->first <= leg.read_through) continue;
                const PlacementSnapshot& own = *leg.row;
                if (named != 0
                    && (named == leg.incarnation || named == own.legs.target().incarnation)) {
                    leg.released = true;
                } else if (reissue && it->first > leg.incarnation && peer.family == own.family
                           && peer.placement_script_open_ms > own.placement_script_open_ms
                           && stop_bits(peer.exit_levels.stop) != stop_bits(own.exit_levels.stop)
                           && peer.source_id == own.source_id
                           && peer.from_entry == own.from_entry) {
                    leg.released = true;
                }
            }
        }
        std::size_t kept = 0;
        for (const auto& leg : held) kept += leg.released ? 0 : 1;
        memo.resize(kept);
        kept = 0;
        for (const auto& leg : held) {
            if (leg.released) released.push_back(leg.incarnation);
            else memo[kept++] = {leg.incarnation, top};
        }
    };
    // With every row walked, the held legs are all known.
    if (!unpinned) release_superseded();
    // Quiet bars stop before gathering roots. Market-add marks still need
    // the full pass to prune them against the roots.
    if (market_pyramid_adds_.empty() && !unpinned && released.empty()) { finish_phases(); return; }
    // Only a host whose kernel can say what it still works erases a row.
    IExecutionConsumer* consumer = bound_consumer();
    if (!consumer) { finish_phases(); return; }
    const auto& core = as_native_consumer(*consumer).request_core();

    auto& roots = sweep.roots;
    const auto root = [&](std::uint64_t incarnation) {
        ++work.root_visits; if (incarnation != 0) roots.push_back(incarnation);
    };
    for (const auto& handle : live_handles_) root(handle.incarnation);
    // A request the kernel still works may still be matched, filled or
    // refused, and every such event reads its row: the kernel liquidation the
    // adapter adopted on its first fill (on_applied) is one that is never a
    // live handle of the adapter's own.
    for (const auto& working : core.live()) root(working.definition->handle.incarnation);
    // Commands above receipt_cursor_ are unobserved; even cancels issued
    // during receipt observation name rows still needed at the next read.
    // V19-B retires only acknowledged events. The adapter acknowledges no
    // further than its monotone cursor, so the window includes every root.
    assert(as_native_consumer(*consumer).event_window_start() <= receipt_cursor_ + 1);
    as_native_consumer(*consumer).visit_commands_after(receipt_cursor_,
        [&](const native_order::CommandEvent& command) {
            std::visit([&](const auto& event) {
                using Event = std::decay_t<decltype(event)>;
                if constexpr (std::is_same_v<Event, native_order::RejectedEvent>) {
                    // No request exists.
                } else if constexpr (std::is_same_v<Event, native_order::ReplacedEvent>) {
                    root(event.predecessor().incarnation);
                    root(event.successor().incarnation);
                } else if constexpr (std::is_same_v<Event, native_order::ReplaceRejectedEvent>) {
                    root(event.target().incarnation);
                } else if constexpr (std::is_same_v<Event, native_order::NotWorkingEvent>
                                     || std::is_same_v<Event, native_order::InvalidHandleEvent>) {
                    root(event.target.incarnation);
                } else if constexpr (std::is_same_v<Event, native_order::NativeRiskEvent>) {
                    // An account fact; it names no request.
                } else {
                    if (event.definition) root(event.definition->handle.incarnation);
                    if constexpr (std::is_same_v<Event, native_order::ReservationReducedEvent>
                                  || std::is_same_v<Event,
                                                    native_order::DeferredGroupAdjustmentEvent>) {
                        root(event.recipient.incarnation);
                    }
                }
            }, command);
            return false;
        });
    for (const auto& cohort : cohorts_by_id_.held_rows()) {
        for (const auto& opening : cohort.second.opened) root(opening.incarnation);
    }
    if (auto* pine = pine_view_of(host_)) {
        for (const auto& lot : pine->pyramid_entries_) root(lot.entry_incarnation);
    }
    for (const auto& handle : first_open_newborns_) root(handle.incarnation);
    for (const auto& row : live_by_source_key_) root(row.second.incarnation);
    auto& live_groups = sweep.live_groups;
    auto& source_bars = sweep.source_bars;
    const auto queued_snapshot = [&](const PlacementSnapshot& snapshot) {
        root(snapshot.bracket_origin.incarnation);
        root(snapshot.paired_reversal_parent.incarnation);
        root(snapshot.preserved_by_close_all.incarnation);
        root(snapshot.projection_predecessor);
        root(snapshot.legs.target().incarnation);
        root(snapshot.reservation_growth_owner_incarnation);
        if (snapshot.sequential_group != 0) live_groups.push_back(snapshot.sequential_group);
        if (snapshot.projection_created_bar_pinned)
            source_bars.push_back(snapshot.projection_created_bar);
    };
    const auto queued_request = [&](const native_order::Request& request) {
        if (const auto* wait = std::get_if<native_order::WaitForApplied>(&request.owner)) {
            root(wait->parent.incarnation);
        } else if (const auto* opening = std::get_if<native_order::BindOpening>(&request.owner)) {
            root(opening->opening.incarnation);
        } else if (const auto* openings
                   = std::get_if<native_order::BindOpenings>(&request.owner)) {
            visit_bound_openings(*openings, root);
        }
    };
    for (const auto& leg : pending_bracket_legs_) {
        queued_snapshot(leg.snapshot);
        queued_request(leg.request);
    }
    for (const auto& entry : pending_entries_) {
        queued_snapshot(entry.snapshot);
        queued_request(entry.request);
    }
    for (const auto& order : delayed_market_orders_) {
        queued_snapshot(order.snapshot);
        queued_request(order.request);
    }
    for (const auto& command : pending_same_bar_commands_) {
        queued_snapshot(command.snapshot);
        queued_request(command.request);
    }
    for (const auto& shadow : source_shadow_pending_) queued_snapshot(shadow.snapshot);
    for (const auto& pending : pending_coof_requests_) {
        queued_snapshot(pending.snapshot);
        queued_request(pending.request);
    }
    for (const auto& revival : pending_margin_revivals_) queued_snapshot(revival.snapshot);
    for (const auto& leg : anchored_relative_legs_) {
        root(leg.handle.incarnation);
        root(leg.parent.incarnation);
        queued_request(leg.request);
    }
    root(materializing_parent_.incarnation);
    for (const ShortSeedPlan* plan : {&short_seed_, &pending_short_seed_.plan}) {
        root(plan->long_entry.incarnation);
        root(plan->materialize_long.incarnation);
        root(plan->final_short.incarnation);
    }
    root(short_seed_long_candidate_.incarnation);
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    // Live rows supply K7/K8; K1's unwithdrawn current-cycle lifecycles
    // supply the K2/K3 revival candidates.
    for (const auto& handle : live_handles_) {
        const auto found = placement_.find(handle.incarnation);
        if (found == placement_.end()) continue;
        if (found->second.sequential_group != 0)
            live_groups.push_back(found->second.sequential_group);
        if (found->second.family == PineOrderFamily::Entry)
            source_bars.push_back(found->second.projection_created_bar);
    }
    std::sort(live_groups.begin(), live_groups.end());
    std::sort(source_bars.begin(), source_bars.end());
    auto& candidates = sweep.candidates;
    auto& candidate_names = sweep.candidate_names;
    // A partial pre-pass needs its held legs gathered alongside candidates.
    if (unpinned) held.clear();
    auto candidate_origin_cursor = askable_origins.begin();
    placement_.visit_rows([&](std::uint64_t incarnation, const PlacementSnapshot& value) { ++work.row_visits; ++work.candidate_rows;
        if (value.legs.target().incarnation == 0 || value.last_opening_at_placement() != cycle
            || !exit_family(value.family) || value.from_entry.empty()
            || withdrawn(value.legs) || filled_limit_without_revival(value)
            || (!needs_retired_lifecycle(value) && !contains(roots, incarnation))) {
            return false;
        }
        if (unpinned) {
            while (candidate_origin_cursor != askable_origins.end()
                   && *candidate_origin_cursor < incarnation) ++candidate_origin_cursor;
            const bool askable = candidate_origin_cursor != askable_origins.end()
                && *candidate_origin_cursor == incarnation;
            if (!askable && !contains(askable_origins, value.bracket_origin.incarnation))
                held.push_back({incarnation, &value});
        }
        candidates.emplace_back(incarnation, &value);
        return false;
    });
    if (unpinned) release_superseded();
    // Only newly released askable-origin legs lose K2/K3; keep legacy certificates.
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const auto& c) {
        return !contains(roots, c.first) && contains(released, c.first)
            && contains(askable_origins, c.second->bracket_origin.incarnation);
    }), candidates.end());
    for (const auto& c : candidates) {
        candidate_names.push_back(c.first);
        candidate_names.push_back(c.second->legs.target().incarnation);
    }
    std::sort(candidate_names.begin(), candidate_names.end());
    // K3: preserve the first witness, but never repeat old-candidate x old-row
    // comparisons. Identity, stop bits and placement time do not change.
    // Rows appended since the last K3 pass can only add later witnesses.
    auto& first_reissues = sweep.first_reissues;
    auto& next_reissues = sweep.next_reissues;
    if (sweep.reissue_cycle != cycle) {
        sweep.reissues.clear();
        sweep.reissue_high_water = 0;
        sweep.reissue_cycle = cycle;
    }
    std::size_t prior = 0;
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto incarnation = candidates[index].first;
        while (prior < sweep.reissues.size() && sweep.reissues[prior].first < incarnation) ++prior;
        const bool known = prior < sweep.reissues.size()
            && sweep.reissues[prior].first == incarnation
            && (sweep.reissues[prior].second == 0
                || placement_.contains(sweep.reissues[prior].second));
        const auto witness = known ? sweep.reissues[prior].second : 0;
        next_reissues.emplace_back(incarnation, witness);
        if (!known) sweep.new_candidates.push_back(index);
        else {
            sweep.known_candidates.push_back(index);
            if (witness == 0) sweep.unresolved_candidates.push_back(index);
        }
    }
    const auto compare_reissue = [&](std::uint64_t incarnation, const PlacementSnapshot& value,
                                     std::size_t index) {
        ++work.k3_pairs; PINEFORGE_TAIL_WORK("k3_pairs", 1);
        auto& witness = next_reissues[index].second;
        const auto& c = candidates[index];
        if (incarnation <= c.first || (witness != 0 && incarnation >= witness)) return;
        const auto& q = *c.second;
        if (q.family == value.family
            && q.placement_script_open_ms < value.placement_script_open_ms
            && !same_double_bits(q.exit_levels.stop, value.exit_levels.stop)
            && q.source_id == value.source_id && q.from_entry == value.from_entry)
            witness = incarnation;
    };
    if (!sweep.new_candidates.empty()) {
        placement_.visit_rows([&](std::uint64_t incarnation, const PlacementSnapshot& value) { ++work.row_visits; ++work.peer_visits;
            if (value.last_opening_at_placement() == cycle && exit_family(value.family))
                for (const auto index : sweep.new_candidates) compare_reissue(incarnation, value, index);
            return false;
        });
    }
    if (!sweep.unresolved_candidates.empty()) {
        const PlacementTable& rows = placement_;
        for (auto it = rows.upper_bound(sweep.reissue_high_water); it != rows.end(); ++it) {
            const auto& value = it->second; ++work.row_visits; ++work.peer_visits;
            if (value.last_opening_at_placement() == cycle && exit_family(value.family))
                for (const auto index : sweep.unresolved_candidates)
                    compare_reissue(it->first, value, index);
        }
    }
    for (const auto incarnation : sweep.adopted_reissues) {
        const auto row = placement_.find(incarnation);
        if (row == placement_.end() || row->second.last_opening_at_placement() != cycle
            || !exit_family(row->second.family)) continue;
        ++work.row_visits; ++work.peer_visits; for (const auto index : sweep.known_candidates)
            compare_reissue(incarnation, row->second, index);
    }
    sweep.adopted_reissues.clear();
    for (const auto& answer : next_reissues)
        if (answer.second != 0) first_reissues.push_back(answer.second);
    std::sort(first_reissues.begin(), first_reissues.end());
    sweep.reissues.swap(next_reissues);
    sweep.reissue_high_water = placement_.high_water();
    PINEFORGE_RETIREMENT_OBSERVE(placement_, cycle, askable_origins, roots,
                                candidates, first_reissues);

    auto& doomed = sweep.doomed;
    auto root_cursor = roots.begin();
    placement_.visit_rows([&](std::uint64_t incarnation, const PlacementSnapshot& value) { ++work.row_visits; ++work.final_rows;
        // K1 (but for the legs it releases), K4, K5; then the roots. A row
        // either keeps is kept, so the cheaper test comes first.
        if (pinned_by_itself(incarnation, value)
            && (released.empty() || !contains(released, incarnation)))
            return false;
        while (root_cursor != roots.end() && *root_cursor < incarnation) ++root_cursor;
        if (root_cursor != roots.end() && *root_cursor == incarnation) return false;
        if (value.last_opening_at_placement() == cycle) {
            // K2
            if (value.projection_predecessor != 0
                && contains(candidate_names, value.projection_predecessor)) {
                return false;
            }
            // K3
            if (exit_family(value.family) && contains(first_reissues, incarnation)) return false;
        }
        // K7
        if (value.family == PineOrderFamily::Entry && value.sequential_group != 0
            && value.sequential_rank != 0
            && std::binary_search(live_groups.begin(), live_groups.end(),
                                  value.sequential_group)) {
            return false;
        }
        // K8
        if (value.opening && value.family == PineOrderFamily::Entry
            && value.projection_position_side == static_cast<std::int32_t>(PositionSide::FLAT)
            && finite_positive(value.exit_levels.stop) && !finite_positive(value.exit_levels.limit)
            && (value.projection_created_bar >= interval
                || std::binary_search(source_bars.begin(), source_bars.end(),
                                      value.projection_created_bar))) {
            return false;
        }
        doomed.push_back(incarnation);
        return false;
    });
    // The entire retirement workset, before phase/digest publication, mark
    // pruning, bracket consumed facts, cohort sides or the first row removal.
    // The workset contains handles only; the ticket borrows the retained rows.
    if (!retain_rows) {
        placement_.preflight_erased_rows([&](const auto& emit) {
            for (const auto incarnation : doomed) emit(placement_.at(incarnation));
        });
    }
    finish_phases();
    // Only an open lot or working request can still ask for a market-add mark.
    for (auto mark = market_pyramid_adds_.begin(); mark != market_pyramid_adds_.end();) {
        if (std::binary_search(roots.begin(), roots.end(), *mark)) ++mark;
        else mark = market_pyramid_adds_.erase(mark);
    }
    if (doomed.empty()) return;

    std::vector<std::uint64_t> expired;
    for (const auto incarnation : doomed) {
        const auto& value = placement_.at(incarnation);
        // A cancelled, suspended order can still revive in its own position.
        // Mark the end of its binding while the placement still names it.
        if (!retain_rows && value.legs.dormant()
            && value.cancellation.cause == PineCancellationCause::Explicit
            && value.legs.target().owner != require_host().position_cycle_seq()
            && !contains(askable_origins, value.bracket_origin.incarnation))
            expired.push_back(incarnation);
        // A leg of a bracket family stays its member (the bracket cancel still
        // names it); the consumed-leg question it answered is kept as a fact.
        // Only exit legs are ever members.
        if (exit_family(value.family) && !value.legs.dormant()
            && !withdrawn(value.legs)) {
            const auto record = [&](BracketRoster& family) {
                if (family.count(incarnation) == 0) return false;
                family.record_consumed(static_cast<std::uint8_t>(value.family),
                                       value.bracket_origin.incarnation);
                return true;
            };
            const auto keyed = bracket_families_.find(key_for(value.source_id, value.from_entry));
            if (keyed == bracket_families_.end() || !record(keyed->second)) {
                for (auto& family : bracket_families_) record(family.second);
            }
        }
        // An opening of a cohort's roster leaves its side behind.
        if (value.opening) {
            const auto cohort = cohorts_by_id_.find(value.source_id);
            if (cohort != cohorts_by_id_.end()
                && cohort->second.origins.positions_of(incarnation) != nullptr) {
                cohort->second.erased_opening_sides |= value.is_long ? 1U : 2U;
            }
        }
    }
    // Settle while the doomed rows still identify their owners. A spent
    // child's cancellation needs its place and count, not its handle.
    // A family that nothing but its fill facts kept ends with the last of
    // them; it has no prefix to archive.
    for (auto family = bracket_families_.begin(); family != bracket_families_.end();) {
        ++work.family_visits; PINEFORGE_TAIL_WORK("settle_families", 1);
        const auto& tail = family->second.working_tail();
        const bool ended = !expired.empty() && !tail.empty()
            && std::all_of(tail.begin(), tail.end(), [&](const auto& handle) {
                return contains(expired, handle.incarnation);
            });
        family->second.settle([&](std::uint64_t incarnation) {
            return contains(doomed, incarnation);
        }, [&](std::uint64_t incarnation) {
            return !named_tick_child(std::as_const(placement_).at(incarnation));
        });
        const bool kept_by_fill_facts = family->second.size() == 0 && !family->second.empty();
        family->second.prune_consumed([&](std::uint64_t origin) {
            return contains(askable_origins, origin);
        });
        if (ended && family->second.wholly_settled()) {
            const auto prefix = family->second.settled_record();
            const SettledWords words{prefix.last, prefix.count, prefix.digest};
            auto& scratch = detail::exit_scratch(*this);
            detail::exit_scratch_edit(scratch, [&] {
                detail::ScratchHandle handle = 0;
                return scratch.store.put(detail::ExitScratchKey{kSettledScope, 0, family->first},
                    detail::ExitScratchValue<SettledWords>::source(words), handle);
            });
            family = bracket_families_.erase(family);
        } else if (kept_by_fill_facts && family->second.empty()) family = bracket_families_.erase(family);
        else ++family;
    }
    // The existing every-row-retained reference also keeps family records
    // in their old table; normal runs archive only immutable prefixes.
    if (!retain_rows) {
        for (const auto incarnation : doomed) {
            erase_placement(incarnation);
            detail::rows_erased.fetch_add(1, std::memory_order_relaxed);
        }
        archive_settled_bracket_families();
        placement_.compact();
    }
}


void PineExecutionAdapter::archive_settled_bracket_families() {
    for (auto at = bracket_families_.begin(); at != bracket_families_.end();) {
        if (!at->second.wholly_settled()) {
            ++at;
            continue;
        }
        const auto value = at->second.settled_record();
        [[maybe_unused]] const auto inserted = settled_bracket_families_.emplace(at->first, value);
        assert(inserted.second);
        settled_bracket_digest_ ^= settled_bracket_hash(at->first, value);
        at = bracket_families_.erase(at);
    }
}

void PineExecutionAdapter::clear_bracket_families() noexcept {
    bracket_families_.clear();
    settled_bracket_families_.clear();
    settled_bracket_digest_ = 0;
}


bool PineExecutionAdapter::short_seed_context_is_live() const noexcept {
    if (!host_) return false;
    const auto physical = detail::run_position(*host_);
    if (!(physical.signed_units < 0.0) || physical.lot_count != 1U) return false;
    const double held = std::abs(physical.signed_units);
    for (const auto& cohort : cohorts_by_id_.held_rows()) {
        if (cohort_exposure_for(cohort.second) == held) return true;
    }
    return false;
}


double PineExecutionAdapter::cohort_exposure_for(const SourceId& id) const noexcept {
    const auto found = cohorts_by_id_.find_resident(id);
    return found == cohorts_by_id_.end() ? 0.0 : cohort_exposure_for(found->second);
}

double PineExecutionAdapter::cohort_exposure_for(const CohortFacts& facts) const noexcept {
    PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_call", this, run_counter_, 1);
    // Quantities follow source insertion order, never the lookup table's
    // hash buckets. Each retained position contributes separately.
    // Repeated incarnations contribute once per occurrence, in that order.
    // Allocation-free: pending-order readback calls this const noexcept member.
    // Finite/positive filtering and the final clamp preserve overflow to zero.
    // Reordering, regrouping or multiplying repeated units changes bits.
    // Diagnostic work belongs to the returned value, never adapter state.
    // The seam receives the original roster and map by const reference.
    // Global positions keep their order after prefix retirement.
    // A unit row without a retained position contributes no term.
    const auto folded = detail::fold_cohort_exposure(facts.origins,
                                                    facts.live_units_by_origin);
    PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_step", this, run_counter_, folded.steps);
    PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_window", this, run_counter_,
                               facts.origins.members().size());
    PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_rows", this, run_counter_,
                               facts.live_units_by_origin.size());
    if (folded.path == 2)
        PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_path_b", this, run_counter_, 1);
    if (folded.path == 3)
        PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_b_abandoned", this, run_counter_, 1);
#ifdef PINEFORGE_COHORT_EXPOSURE_FIXTURES
    detail::verify_cohort_exposure(facts.origins, facts.live_units_by_origin,
                                  folded.total);
#endif
    // The fixture oracle is independent of the selected production path.
    // It checks every call, including both empty-state early returns.
    // No aggregate or reservation state is updated by this read.
    // Callers receive only the clamped exposure value.
    return folded.total;
}

// The units of the position an exit's entry (from_entry) holds; none for an
// exit that names no entry, which acts on the whole position. An exit whose
// entry holds none is inert: it fills nothing until that entry fills. Each
// caller keeps its own test: the point order at the open counts an exit only
// above kQtyEpsilon, and the bracket ranking under process_orders_on_close
// (flush_pending_bracket_legs) drops one only while its entry also has no
// working order.
std::optional<double> PineExecutionAdapter::from_entry_units(
        const SourceId& from_entry) const noexcept {
    if (from_entry.empty()) return std::nullopt;
    return cohort_exposure_for(from_entry);
}

int PineExecutionAdapter::source_entry_slot_count() const noexcept {
    assert(cohorts_by_id_.resident_opened_slot_count() == cohort_opened_slot_count_);
    if (fixture_verify_source_entry_slots_) {
        std::size_t direct = 0;
        for (const auto& row : cohorts_by_id_.resident_rows()) direct += row.second.opened.size();
        if (direct != cohort_opened_slot_count_) std::abort();
    }
    return cohort_opened_slot_count_ > static_cast<std::size_t>(std::numeric_limits<int>::max())
        ? std::numeric_limits<int>::max()
        : static_cast<int>(cohort_opened_slot_count_);
}

PineExecutionAdapter::CohortHeapEstimate
PineExecutionAdapter::cohort_heap_estimate() const noexcept {
    // bytes_per_row counts PHYSICAL resident rows; deferred empty rows inflate
    // the estimate even though they carry no live cohort members.
    CohortHeapEstimate result;
    result.resident_rows = cohorts_by_id_.resident_size();
    result.row_bytes = result.resident_rows * CohortTable::resident_row_bytes();
    result.directory_bytes = cohorts_by_id_.resident_directory_heap_estimate();
    for (const auto& row : cohorts_by_id_.resident_rows()) {
        result.key_bytes += row.first.capacity() + 1;
        const auto& facts = row.second;
        result.origin_bytes += facts.origins.heap_bytes_estimate();
        result.opened_bytes += facts.opened.capacity() * sizeof(native_order::RequestHandle);
        // Session keys inside handles are shared run-level objects: not counted.
        result.live_unit_bytes += facts.live_units_by_origin.bucket_count() * sizeof(void*)
            + facts.live_units_by_origin.size()
                * (sizeof(decltype(facts.live_units_by_origin)::value_type) + 2 * sizeof(void*));
    }
    result.total_bytes = result.row_bytes + result.key_bytes + result.origin_bytes
        + result.opened_bytes + result.live_unit_bytes + result.directory_bytes;
    result.bytes_per_row = result.resident_rows == 0 ? 0 : result.total_bytes / result.resident_rows;
    return result;
}

double PineExecutionAdapter::percent_commission_live_equity(
        double mark, std::optional<double> fx) const noexcept {
    if (!host_) return std::numeric_limits<double>::quiet_NaN();
    const double marked = strategy_equity_at(mark, fx);
    if (!std::isfinite(marked)) return marked;
    // `marked_equity()` accounts for every open entry fee.  The legacy money
    // gates read an equity that subtracts only surviving PERCENT entry
    // commissions, so restore the adapter-recorded
    // cash-per-order/contract fees without changing generic accounting or
    // marked equity itself.  A percent-of-equity default QUANTITY does not
    // read this: TradingView sizes it from strategy.equity, cash fees charged
    // (default_sizing_cash, the cash-sizing fee correction).
    double restored = 0.0;
    for (const auto& fact : open_entry_fees_) {
        if (!std::isfinite(fact.nonpercent_fee))
            return std::numeric_limits<double>::quiet_NaN();
        restored += fact.nonpercent_fee;
    }
    return std::isfinite(restored) ? marked + restored
                                   : std::numeric_limits<double>::quiet_NaN();
}

double PineExecutionAdapter::strategy_equity_at(
        double mark, std::optional<double> fx) const noexcept {
    if (!host_) return std::numeric_limits<double>::quiet_NaN();
    const auto* pine = pine_view_of(host_);
    return fx && pine ? pine->marked_equity_at(mark, *fx) : host_->native_marked_equity(mark);
}

void PineExecutionAdapter::mark_sizing_equity(
        PineSizingSnapshot& sizing, double mark, std::optional<double> fx) const noexcept {
    sizing.equity = percent_commission_live_equity(mark, fx);
    // Every mark records it: a fill may size under a cash fee set after the call.
    sizing.strategy_equity = strategy_equity_at(mark, fx);
}


double PineExecutionAdapter::quantize_close_units(double basis, double percent) const noexcept {
    if (!std::isfinite(basis) || basis <= 0.0 || !std::isfinite(percent) || percent <= 0.0)
        return 0.0;
    // ab9714be pine_fills.cpp:6893-6896: `is_partial` is decided by
    // `qp < 100.0 - kFullPercentEps`, so a reservation percentage that only
    // misses 100 by the binary64 rounding of `reserved / live_basis * 100`
    // (pine_fills.cpp:7124) is a FULL exit and books the whole live basis.
    // Sizing it through the multiply/grid floor instead leaves a sub-lot dust
    // remainder that never flattens (ab9714be pine_fills.cpp:1618 spells the
    // same whole-position coverage as `qty - kQtyEpsilon`).
    if (percent >= 100.0 - internal::kFullPercentEps) {
        if (staged_.quantity_grid && *staged_.quantity_grid > 0.0) {
            const double nearest = std::round(basis / *staged_.quantity_grid) * *staged_.quantity_grid;
            if (std::abs(basis - nearest) <= internal::kQtyEpsilon) return nearest;
        }
        return basis;
    }
    double units = basis * percent / 100.0;
    if (!std::isfinite(units) || units <= 0.0) return 0.0;
    return quantize_percent_exit_units(units, basis);
}

double PineExecutionAdapter::quantize_percent_exit_units(
        double requested, double available) const noexcept {
    if (!std::isfinite(requested) || requested <= 0.0) return 0.0;
    if (!staged_.quantity_grid || !std::isfinite(*staged_.quantity_grid)
        || *staged_.quantity_grid <= 0.0) {
        return requested;
    }
    const double step = *staged_.quantity_grid;
    const double floored = std::floor(requested / step + 1e-6) * step;
    double result = floored < requested ? floored : requested;
    // ab9714be:engine.hpp:1587-1598.  A percentage exit keeps one minimum
    // unit while one full step of reservation capacity remains: 50 % of one
    // contract, and of one 0.01 lot of OANDA:XAUUSD, reserves the whole of it
    // on TradingView (lane TAIL-H rule PS, tape tailh-d1a).
    if (requested < step && available + internal::kQtyEpsilon >= step) result = step;
    return result;
}


// The account FX in force at an instant is the kernel's lookup: the staged
// scalar and series are the engine's own (staged_configuration copies them at
// begin), validated positive and finite by their setters.
double PineExecutionAdapter::active_staged_fx(std::int64_t timestamp_ms) const noexcept {
    const auto* pine = pine_view_of(host_);
    return pine ? pine->account_currency_fx_at(timestamp_ms) : staged_.account_fx;
}


// R4-D L10z review fix 6: the exit's placement row is selected by the
// (exit id, from_entry) pair, so two exits sharing a source id over different
// entries no longer tie-break on the wrong command sequence.  The pair-less
// minimum is kept as a documented fallback for a re-issued exit whose row was
// bound to no entry (it preserves the historical ordering of those rows);
// UINT64_MAX is returned only when the exit id has no placement row at all.
// ab9714be pine_fills.cpp:664-670: candidate exit fills tie-break by order creation sequence created_seq
std::uint64_t PineExecutionAdapter::command_sequence_for_exit(
        const SourceId& exit_id, const SourceId& from_entry) const {
    // The same-bar exit sort asks this on every script bar while its tail
    // group persists; the table scans retained placements and consults the
    // historical minima for erased rows.
    return placement_.command_sequence_for(exit_id, from_entry);
}

std::uint8_t PineExecutionAdapter::exit_phase_value(std::size_t trade_index) const {
    const std::size_t base = host_ ? detail::run_consumer(*host_).closed_trade_prefix().base : 0;
    if (trade_index < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase read precedes the sealed prefix");
    return trade_index - base < trade_exit_phase_.size()
        ? trade_exit_phase_[trade_index - base] : static_cast<std::uint8_t>(NativePathPhase::None);
}

bool PineExecutionAdapter::is_open_phase_exit(std::size_t trade_index) const {
    return exit_phase_value(trade_index) == static_cast<std::uint8_t>(NativePathPhase::Open);
}

void PineExecutionAdapter::permute_exit_phases(std::size_t start,
                                               const std::vector<std::size_t>& indices) {
    permute_exit_phase_rows(start, indices.size(),
                           [&](std::size_t i) { return indices[i]; });
}

void PineExecutionAdapter::permute_exit_phase_rows(
        std::size_t start, std::size_t count,
        const std::function<std::size_t(std::size_t)>& source_at) {
    // Tests use this permutation seam, including amendments which leave the
    // closed-row count unchanged. Production same-bar sorts and global-child
    // re-cuts read exit_phase_value and write set_exit_phase directly.
    if (position_tail_summary_)
        position_tail_summary_->invalidate(PositionTailGuard::Amendment,
                                           PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
    const auto none = static_cast<std::uint8_t>(NativePathPhase::None);
    const std::size_t base = host_ ? detail::run_consumer(*host_).closed_trade_prefix().base : 0;
    if (start < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase permutation precedes the sealed prefix");
    ::pineforge::detail::ScratchSequence<std::uint8_t> permuted;
    if (host_)
        permuted.set_directory(detail::run_consumer(*host_).report_scratch_directory(*host_));
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t index = source_at(i);
        if (index < base)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                           "exit-phase read precedes the sealed prefix");
        permuted.push_back(index - base < trade_exit_phase_.size()
            ? trade_exit_phase_[index - base] : none);
    }
    for (std::size_t i = 0; i < permuted.size(); ++i) {
        const std::size_t target = start + i;
        if (target - base >= trade_exit_phase_.size() && permuted[i] == none) continue;
        set_exit_phase(target, permuted[i]);
    }
}


std::optional<std::vector<std::uint32_t>> PineExecutionAdapter::global_exit_child_ranks(
        const std::vector<SourceId>& ids) const {
    const auto buckets_for = [](std::uint32_t peak) {
        std::uint32_t capacity = 16;
        while (static_cast<std::uint64_t>(peak) * 16U > static_cast<std::uint64_t>(capacity) * 13U)
            capacity *= 2;
        return capacity;
    };
    const std::uint32_t capacity = buckets_for(exit_rank_peak_);
    if (capacity > 32 || buckets_for(exit_rank_alt_peak_) != capacity) return std::nullopt;
    std::vector<std::uint32_t> bucket(exit_rank_keys_.size());
    std::vector<std::uint32_t> load(capacity, 0);
    bool supported = true;
    exit_rank_keys_.for_each_inserted([&](const auto& key, auto age) {
        std::uint32_t hash = 0;
        if (!java_string_hash(key, hash)) { supported = false; return; }
        bucket[age] = (hash ^ (hash >> 16)) & (capacity - 1);
        // A bin of eight would make java.util.HashMap treeify or resize. The
        // count is of entry ids only: a transient close key landing in a bin
        // of seven would do the same, which no tape reaches.
        if (++load[bucket[age]] >= 8) supported = false;
    });
    if (!supported) return std::nullopt;
    std::vector<std::size_t> ages;
    ages.reserve(ids.size());
    for (const auto& id : ids) {
        const auto found = exit_rank_keys_.find(id);
        if (!found) return std::nullopt;
        const auto age = static_cast<std::size_t>(exit_rank_keys_.get(*found));
        if (capacity > 16) {
            for (const auto other : ages)
                if (bucket[other] == bucket[age]) return std::nullopt;
        }
        ages.push_back(age);
    }
    std::vector<std::uint32_t> ranks;
    ranks.reserve(ids.size());
    for (const auto age : ages) {
        std::uint32_t rank = 0;
        for (std::size_t other = 0; other < bucket.size(); ++other) {
            if (bucket[other] < bucket[age] || (bucket[other] == bucket[age] && other > age))
                ++rank;
        }
        ranks.push_back(rank);
    }
    return ranks;
}

bool PineExecutionAdapter::other_exit_reaches(double price, bool closing_long,
                                              const SourceId& exit_id,
                                              const native_order::RequestHandle& filled) const {
    for (const auto& handle : live_handles_) {
        if (handle == filled) continue;
        const auto row = placement_.find(handle.incarnation);
        if (row == placement_.end()) continue;
        const auto& leg = row->second;
        // The filled exit's own other leg is one of the same children.
        if (leg.from_entry.empty() && leg.source_id == exit_id) continue;
        if (leg.family == PineOrderFamily::ExitTrail) return true;
        if (leg.family == PineOrderFamily::ExitLimit && finite_positive(leg.exit_levels.limit)
            && (closing_long ? price >= leg.exit_levels.limit : price <= leg.exit_levels.limit)) {
            return true;
        }
        if (leg.family == PineOrderFamily::ExitStop && finite_positive(leg.exit_levels.stop)
            && (closing_long ? price <= leg.exit_levels.stop : price >= leg.exit_levels.stop)) {
            return true;
        }
    }
    return false;
}

void PineExecutionAdapter::set_exit_phase(std::size_t trade_index, std::uint8_t phase) {
    const auto prefix = host_ ? detail::run_consumer(*host_).closed_trade_prefix()
                             : NativeExecutionConsumer::ClosedTradePrefix{};
    if (trade_index < prefix.base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase write precedes the sealed prefix");
    const std::size_t offset = trade_index - prefix.base;
    if (trade_exit_phase_.empty() && host_)
        trade_exit_phase_.set_directory(detail::run_consumer(*host_).report_scratch_directory(*host_));
    if (offset >= trade_exit_phase_.size())
        trade_exit_phase_.resize(offset + 1, static_cast<std::uint8_t>(NativePathPhase::None));
    if (trade_index < exit_phase_final_ && trade_exit_phase_[offset] != phase) {
        // A final phase rewritten: fold the prefix afresh at the next mark.
        exit_phase_final_ = prefix.base;
        exit_phase_digest_ = prefix.exit_phase_digest;
        if (host_) detail::run_consumer(*host_).restart_exit_phases();
    }
    if (trade_exit_phase_[offset] != phase) { invalidate_exit_group(trade_index); } trade_exit_phase_.set(offset, phase);
}


// The leg order the kernel walks `bar` in -- the run's declared
// NativeRunSpec::path_order, the open-proximity rule under Auto
// (NativeExecutionConsumer::path_high_first). The source layer asks rather
// than keeping a copy of the rule.
bool PineExecutionAdapter::source_path_uses_high_first(const Bar& bar) const noexcept {
    auto* pine = pine_view_of(host_);
    return pine != nullptr && detail::run_consumer(*pine).path_high_first(bar);
}



// The account the binding rule's tapes run on: margin requirements off
// (margin_long = margin_short = 0, Pine v5's default), so no margin call ever
// acts on the exits the rule keeps. Every tape and its reference model run
// there; with a margin requirement the rule is unpinned and the adapter
// keeps its former course.
bool PineExecutionAdapter::margins_disabled() const noexcept {
    return config_.margin_long == 0.0 && config_.margin_short == 0.0;
}


namespace {

bool source_stop_entry(const PlacementSnapshot& row) noexcept {
    return row.family == PineOrderFamily::Entry
        && !price_present(row.exit_levels.limit) && finite_positive(row.exit_levels.stop);
}

} // namespace





namespace {
double capped_entry_units(double units, native_order::OpeningShape shape, double held_on_side,
                          double cap, const std::optional<double>& grid) noexcept {
    if (!(cap > 0.0)) return units;
    const auto room = [&](double raw) {
        if (!finite_positive(raw)) return 0.0;
        if (!grid || !finite_positive(*grid)) return raw;
        const double snapped = std::floor(raw / *grid + 1e-9) * *grid;
        return snapped <= raw + 1e-9 * std::max(1.0, *grid)
            ? snapped : floor_quantity_grid(raw, grid);
    };
    if (shape == native_order::OpeningShape::ReverseTo) return std::min(units, room(cap));
    if (shape == native_order::OpeningShape::Transact) {
        if (held_on_side < 0.0) return std::min(units, -held_on_side + room(cap));
        if (held_on_side < cap) return std::min(units, room(cap - held_on_side));
    }
    // The existing entry admission rule owns a same-side add at a full cap.
    return units;
}

// The same remaining transaction that the core would execute at this point.
std::optional<native_order::Transact> working_stop_amount(
        const native_order::LiveRequest& live, const PlacementSnapshot& row, double held,
        double cap, const std::optional<double>& grid) {
    if (const auto* left = std::get_if<native_order::RemainingUnits>(&live.remaining))
        return left->slice(left->q, row.is_long);
    // A deferred request can already own units without publishing a
    // balance. An explicit balance includes any bound imposed at submit.
    const double placed = std::isnan(row.projection_remaining_qty)
        ? row.sizing.frozen_units : row.projection_remaining_qty;
    const double units = capped_entry_units(placed,
        native_order::OpeningShape::Transact, row.is_long ? held : -held, cap, grid);
    double deduction, remaining;
    bool exhausted;
    if (!native_order::WorkingRequestCore::effective_host_units(
            live.pending, units, &deduction, &remaining, &exhausted)) return std::nullopt;
    return native_order::Transact{row.is_long ? remaining : -remaining};
}
} // namespace


// The fill's shape decisions, shared by resolve_source_terms and the
// fill-quantity probe (PendingIntentView::probe_fill_qty), so that the shapes
// the probe models come from these rules instead of a second copy of them.
// The fill's earlier returns (money guards, fill-time affordability, the
// margin-call surplus, a refused signal price, unified admission) are not here
// and the probe does not model them.
// A priced reversal's frozen transaction is consumed exactly by the live book.
bool PineExecutionAdapter::frozen_reversal_closes(const PlacementSnapshot& source,
                                                  double signed_units) const noexcept {
    return finite_positive(source.frozen_reversal_transaction)
        && source.placement_cycle() == require_host().position_cycle_seq()
        && std::abs(signed_units - (source.is_long
            ? -source.frozen_reversal_transaction : source.frozen_reversal_transaction))
            < 1e-12;
}

// A bracketed member of a sequential pair whose other member is still kept.
bool PineExecutionAdapter::sequential_pair_member(const PlacementSnapshot& source) const {
    if (!(source.family == PineOrderFamily::Entry && source.sequential_group != 0
          && source.sequential_rank != 0 && source.has_full_entry_bracket)) return false;
    // The group's entries are kept while a member is live or queued
    // (erase_retired_rows, K7).
    const auto pairs = [&](const PlacementSnapshot& peer) {
        return peer.family == PineOrderFamily::Entry
            && peer.sequential_group == source.sequential_group
            && peer.sequential_rank != 0 && peer.sequential_rank != source.sequential_rank
            && peer.has_full_entry_bracket
            && !(source.is_long && peer.replaced_opening
                 && peer.replacement_predecessor_market);
    };
    PINEFORGE_AUDIT_PLACEMENT_SCAN(placement_,
        [&](std::uint64_t, const PlacementSnapshot& peer) { return pairs(peer); });
    return std::any_of(placement_.begin(), placement_.end(),
        [&](const auto& row) { return pairs(row.second); });
}

// The prior-cycle close-only predicate: a priced entry facing an opposite
// position of a cycle it was not created in, with no earlier same-bar
// opposite market. `created_side` is the PositionSide the order was placed on.
bool PineExecutionAdapter::prior_cycle_close_only(const PlacementSnapshot& source,
        double signed_units, std::int32_t created_side) noexcept {
    const bool opposite_at_fill = signed_units != 0.0
        && ((signed_units > 0.0) != source.is_long);
    const auto live_side = signed_units > 0.0
        ? PositionSide::LONG : (signed_units < 0.0 ? PositionSide::SHORT : PositionSide::FLAT);
    return opposite_at_fill
        && static_cast<PositionSide>(created_side) != live_side
        && !source.projection_opposite_market_predecessor
        && (finite_positive(source.exit_levels.stop)
            || finite_positive(source.exit_levels.limit));
}

bool PineExecutionAdapter::open_lots_include_raw_order() const {
    for (const auto& lot : require_host().native_open_lots(kNaN)) {
        const auto found = placement_.find(lot.entry_incarnation);
        if (found != placement_.end()
            && found->second.family == PineOrderFamily::Order) {
            return true;
        }
    }
    return false;
}


// The shape of a host-resolved entry reaching the end of resolve_source_terms
// against an opposite position; nullopt when the position is not opposite.
std::optional<native_order::OpeningShape> PineExecutionAdapter::opposite_opening_shape(
        const PlacementSnapshot& source, std::uint64_t target_incarnation, double signed_units,
        bool market_trigger, std::int32_t created_side, bool after_close, int fill_bar) const {
    const bool opposite_at_fill = signed_units != 0.0
        && ((signed_units > 0.0) != source.is_long);
    if (!opposite_at_fill) return std::nullopt;
    const bool closes_only = prior_cycle_close_only(source, signed_units, created_side);
    const bool source_close_precedes = after_close;
    const bool replacement_transaction = source.reverse_to
        && source.replaced_opening
        && source.replacement_predecessor_market
        && (market_trigger
            || (!source.is_long && !std::isfinite(source.requested_qty)
                && config_.default_qty_type
                    == static_cast<int>(QtyType::PERCENT_OF_EQUITY)));
    // A flat stop entry is kept while a live or queued entry shares its
    // placement bar (erase_retired_rows, K8).
    const auto dual_stop_peer = [&](std::uint64_t incarnation, const PlacementSnapshot& peer) {
        return incarnation != target_incarnation && peer.opening
            && same_evaluation(peer, source)
            && peer.family == PineOrderFamily::Entry
            && peer.projection_position_side
                == static_cast<std::int32_t>(PositionSide::FLAT)
            && peer.projection_created_bar == source.projection_created_bar
            && peer.is_long != source.is_long
            && finite_positive(peer.exit_levels.stop)
            && !finite_positive(peer.exit_levels.limit);
    };
    const bool flat_dual_candidate = created_side
            == static_cast<std::int32_t>(PositionSide::FLAT)
        && finite_positive(source.exit_levels.stop)
        && !finite_positive(source.exit_levels.limit);
    if (flat_dual_candidate)
        PINEFORGE_AUDIT_PLACEMENT_SCAN(placement_, dual_stop_peer);
    const bool flat_dual_stop = flat_dual_candidate
        && std::any_of(placement_.begin(), placement_.end(),
            [&](const auto& row) { return dual_stop_peer(row.first, row.second); });
    const bool non_stop_entry = !finite_positive(source.exit_levels.stop);
    const bool pooc_and_coof = config_.process_orders_on_close
        && config_.calc_on_order_fills;
    const bool non_pooc_cancel_flip = config_.calc_on_every_history_tick ? source.history_cancel_close
        : !config_.process_orders_on_close
        && cancelled_close_exit_bar_ >= 0
        && source.birth.bar() == cancelled_close_exit_bar_;
    const bool pooc_cancel_flip_pyr2 = config_.process_orders_on_close
        && config_.pyramiding >= 2
        && cancelled_close_exit_bar_ >= 0
        && source.birth.bar() == cancelled_close_exit_bar_;
    const auto open_lot_from_same_bar = [&]() {
        for (const auto& lot : require_host().native_open_lots(kNaN)) {
            const auto found = placement_.find(lot.entry_incarnation);
            if (found != placement_.end()
                && same_evaluation(found->second, source)
                && found->second.placement_script_open_ms
                    == source.placement_script_open_ms) {
                return true;
            }
        }
        return false;
    };
    const bool close_all_reopen = !source.reverse_to && open_lot_from_same_bar();
    const int effective_qty_type = std::isfinite(source.requested_qty)
        ? source.qty_type : config_.default_qty_type;
    const bool percent_of_equity_sizing =
        effective_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    const bool rested_limit_turn = finite_positive(source.exit_levels.limit)
        && fill_bar >= 0 && source.birth.bar() >= 0
        && fill_bar > source.birth.bar() + 1;
    const bool reopen_with_pending_relative_exit = open_lot_from_same_bar()
        && std::any_of(pending_relative_exits_.begin(), pending_relative_exits_.end(),
            [&](const PendingRelativeExit& rel_exit) {
                return rel_exit.from_entry == source.source_id;
            });
    // Under process_orders_on_close with pyramiding 0, an explicit fixed
    // quantity turn marked close-first can reverse the lots the close leaves,
    // including a strategy.order lot (#1155). A qualifying strategy.close(id)
    // or strategy.close_all() can supply the close-first mark. The other
    // reversal checks below still apply.
    const bool explicit_fixed_turn_after_close = config_.process_orders_on_close
        && config_.pyramiding == 0 && source.close_first_entry
        && std::isfinite(source.requested_qty)
        && (source.qty_type < 0 || source.qty_type == static_cast<int>(QtyType::FIXED));
    const bool read_reversal_shape = non_stop_entry
        && !config_.close_entries_rule_any
        && !(bar_magnifier_ && config_.calc_on_order_fills)
        && !pooc_and_coof
        && !non_pooc_cancel_flip
        && !pooc_cancel_flip_pyr2
        && !close_all_reopen
        && !percent_of_equity_sizing
        && !rested_limit_turn
        && !reopen_with_pending_relative_exit
        && (source.close_first_entry || source.history_whole_lot_close
            || (source.command_sequence != 0
                && source.command_sequence == whole_lot_qty_close_entry_seq_))
        && !(source_close_precedes && !explicit_fixed_turn_after_close
             && open_lots_include_raw_order());
    if ((source_close_precedes && !read_reversal_shape) || replacement_transaction)
        return native_order::OpeningShape::Transact;
    return closes_only
        ? native_order::OpeningShape::CloseOpposite
        : flat_dual_stop ? native_order::OpeningShape::Transact
        : native_order::OpeningShape::ReverseTo;
}

bool PineExecutionAdapter::partial_exit_sibling_live(
        const PlacementSnapshot& source, native_order::RequestHandle target) const {
    return std::any_of(live_handles_.begin(), live_handles_.end(), [&](const auto& handle) {
        if (handle == target) return false;
        const auto sibling = placement_.find(handle.incarnation);
        if (sibling == placement_.end()) return false;
        const auto family = sibling->second.family;
        // One bracket's stop/limit/trail legs are one owner order. Keep the
        // existing consumed-cycle predicate, shared with on_applied below.
        if (sibling->second.command_sequence == source.command_sequence
            && sibling->second.bracket_origin == source.bracket_origin) return false;
        return sibling->second.source_id == source.source_id
            && sibling->second.from_entry == source.from_entry
            && (family == PineOrderFamily::ExitLimit || family == PineOrderFamily::ExitStop
                || family == PineOrderFamily::ExitTrail);
    });
}

void PineExecutionAdapter::preflight_id_pair_precommit(const NativePrecommitView& view) const {
    if (view.settlement_readiness != execution::Status::Applied
        || !(view.inspected_closed_units > 0.0) || view.account.signed_units_after == 0.0)
        return;
    const auto found = placement_.find(view.target.incarnation);
    if (found == placement_.end()) return;
    const auto& source = found->second;
    if ((source.family != PineOrderFamily::ExitLimit && source.family != PineOrderFamily::ExitStop
         && source.family != PineOrderFamily::ExitTrail)
        || !((std::isfinite(source.requested_qty) && source.requested_qty > 0.0)
             || (std::isfinite(source.qty_percent) && source.qty_percent < 100.0 - 1e-9))
        || partial_exit_sibling_live(source, view.target)) return;
    // Still ONE single-string key with one separator. This borrowed view
    // performs no allocation, publication or financial/source mutation.
    consumed_partial_exit_cycles_.preflight_joined_single(source.source_id, '\x1f', source.from_entry);
}


namespace {
bool utc_day_zone(const std::string& tz) { return tz.empty() || tz == "UTC" || tz == "Etc/UTC"; }
constexpr std::int64_t kChartDayCivilSpan = std::int64_t{1} << 40;

// chart_day_key on a UTC chart for a second `secs` inside the arithmetic's
// span: gmtime_r's day and month, the kernel's civil date of the floor day
// (native_calendar::native_civil_date). Everything below reads the floor day
// alone, so the day's seconds all answer its key, and `index` (when there is
// one) keeps them with it.
[[gnu::noinline]] std::int64_t civil_chart_day_key(AdapterLookupIndex* index,
                                                   std::int64_t secs) noexcept {
    const std::int64_t days = secs / 86400 - (secs % 86400 < 0 ? 1 : 0);
    const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(days);
    const std::int64_t key = std::int64_t{date.day} * 100 + date.month;
    if (index != nullptr) {
        index->day_lo = std::max(days * 86400, -kChartDayCivilSpan + 1);
        index->day_hi = std::min(days * 86400 + 86400, kChartDayCivilSpan);
        index->day_key = key;
    }
    return key;
}

// Decompose on the exchange or chart clock, with a UTC fallback.
enum class DayFields { Unavailable, Utc, Local };

[[gnu::noinline]] DayFields libc_day_fields(const std::string& timezone, bool utc_chart,
                                           std::time_t seconds, std::tm& fields) {
    const auto utc = [&]() {
        return ::gmtime_r(&seconds, &fields) ? DayFields::Utc : DayFields::Unavailable;
    };
    if (utc_chart) return utc();
    bool local = false;
    try {
        tz_util::ScopedTimezone guard(timezone);
        local = ::localtime_r(&seconds, &fields) != nullptr;
    } catch (const std::exception& error) {
        if (tz_util::timezone_failure_is_resource(error)) throw;
    } catch (...) {  // Other conversion failures retain the UTC fallback.
    }
    return local ? DayFields::Local : utc();
}

std::int64_t libc_chart_day_key(const std::string& timezone, bool utc_chart,
                               std::time_t seconds) {
    std::tm fields{};
    if (libc_day_fields(timezone, utc_chart, seconds, fields) == DayFields::Unavailable)
        return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(fields.tm_mday) * 100
        + static_cast<std::int64_t>(fields.tm_mon + 1);
}

}  // namespace

std::int64_t PineExecutionAdapter::chart_day_key(std::int64_t timestamp_ms) const {
    const std::time_t seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    const std::string& timezone = staged_.chart_timezone;
    const bool utc_chart = utc_day_zone(timezone);
    if (utc_chart) {
        // gmtime_r's day and month without the libc call every bar paid:
        // civil arithmetic on the floor day, exact for every second within
        // +/-2^40 of the epoch. gmtime_r keeps the rest.
        const std::int64_t secs = static_cast<std::int64_t>(seconds);
        if (secs > -kChartDayCivilSpan && secs < kChartDayCivilSpan) {
            // A second of the day last read here answers that day's key: the
            // day is kept with the consumer that keeps this adapter's lookup
            // state for the run (the UTC chart-day memo). An unbound adapter, or a
            // consumer that holds no cache, computes every read as it always did.
            AdapterLookupIndex* index = parked_lookup_index(host_, this, run_counter_);
            if (index != nullptr && index->day_lo <= secs && secs < index->day_hi)
                return index->day_key;
            return civil_chart_day_key(index, secs);
        }
    }
    return libc_chart_day_key(timezone, utc_chart, seconds);
}

compat::pine::CapClock PineExecutionAdapter::cap_clock(
        const NativeDecisionContext& context) const {
    const auto& tz = staged_.syminfo.timezone;
    return {context.sub_bar_open_ms,
            staged_.syminfo.session.empty() ? "24x7" : staged_.syminfo.session,
            tz.empty() ? "UTC" : tz};
}

compat::pine::Calculation PineExecutionAdapter::cap_calculation(
        const NativeDecisionContext& context) const {
    const auto state = detail::run_state(require_host());
    const auto* pine_host = pine_view_of(&require_host());
    const bool magnifier = pine_host
        ? pine_host->scheduler_.bar_magnifier_enabled()
        : context.sub_count > 1;
    return {config_.process_orders_on_close, config_.calc_on_order_fills,
            coof_recalc_active_, magnifier,
            !modeled_input() && state.phase == NativeRunPhase::Warmup,
            modeled_input(),
            !config_.close_entries_rule_any,
            context.coordinate.interval_index};
}


// The driver chooses the points. Position maintenance supersedes the
// run-level check in the consumer itself.
bool PineExecutionAdapter::margin_check_allowed(const NativeMarginCheckPoint&) const {
    return true;
}

// The host forwards this hook even when the run has no position terms.
// Leave both sides of the comparison to the consumer.
std::optional<NativeMarginDecision> PineExecutionAdapter::resolve_margin_requirement(
        const NativeMarginRequirementView&) const {
    return std::nullopt;
}




// `bar` is the projection bar (projection_bar_index), the bar space of the
// command observations the review receipts name.
void PineExecutionAdapter::record_market_review(
        admission::Checkpoint checkpoint, int bar,
        const std::vector<native_order::RequestHandle>& handles) {
    std::vector<native_order::RequestHandle> selected;
    selected.reserve(handles.size());
    for (const auto& handle : handles) {
        const auto found = placement_.find(handle.incarnation);
        if (found == placement_.end()) continue;
        const auto& draft = found->second.market_admission;
        if (!draft.observation() || draft.review()) continue;
        const bool belongs = checkpoint == admission::Checkpoint::TerminalGross
            || (checkpoint == admission::Checkpoint::DefaultGross
                && compat::pine::awaits_default_review(draft))
            || (checkpoint == admission::Checkpoint::ExplicitPair
                && compat::pine::awaits_pair_review(draft));
        if (belongs) selected.push_back(handle);
    }
    if (selected.empty()) return;

    auto allocation = admission_journal.reserve();
    admission::ReviewEvent review;
    review.receipt = {allocation.sequence(), checkpoint, bar, 0};
    review.open_price = policy_script_bar_valid_ ? policy_script_bar_.open : kNaN;
    const auto physical = detail::run_position(require_host());
    review.position_side = physical.signed_units > 0.0
        ? static_cast<int>(PositionSide::LONG)
        : (physical.signed_units < 0.0 ? static_cast<int>(PositionSide::SHORT)
                                       : static_cast<int>(PositionSide::FLAT));
    review.position_cycle = require_host().position_cycle_seq();
    for (const auto& handle : selected) {
        auto found = placement_.find(handle.incarnation);
        if (found == placement_.end()) continue;
        auto& snapshot = found->second;
        const auto& origin = snapshot.market_admission.observation();
        if (!origin) continue;
        admission::BookObservation book;
        book.incarnation = handle.incarnation;
        book.priority = static_cast<std::int64_t>(snapshot.source_sequence);
        book.bar = snapshot.projection_created_bar;
        book.type = snapshot.family == PineOrderFamily::Order ? 3 : 0;
        book.placement_side = snapshot.projection_position_side;
        book.buy = snapshot.is_long;
        book.id = snapshot.source_id;
        book.oca_name = snapshot.oca_name;
        book.oca_type = snapshot.oca_type;
        book.birth = snapshot.birth;
        book.prices = {snapshot.exit_levels.limit, snapshot.exit_levels.stop,
                       snapshot.exit_levels.trail_points,
                       snapshot.exit_levels.trail_price,
                       snapshot.exit_levels.trail_offset};
        book.draft = snapshot.market_admission;
        review.book.push_back(book);
        review.reviewed.push_back(book);
        snapshot.market_admission.reviewed(
            {allocation.sequence(), checkpoint, bar, origin->command});
        if (review.reviewed.size() == 1U) review.configuration = origin->configuration;
    }
    admission_journal.append(std::move(review));
}

// A receipt describes the call for the pending view. It never supplies
// an order's quantity, whether the order or the call was published first.
void PineExecutionAdapter::copy_margin_receipt(PlacementSnapshot& row) const {
    if (!row.affordability_close_only || row.projection_created_bar != signal_close_mc_event_bar_
        || row.placement_cycle() != signal_close_mc_position_cycle_
        || !signal_close_mc_fill_seq_) return;
    row.signal_close_mc_bar = signal_close_mc_event_bar_;
    row.signal_close_mc_entry_incarnation = signal_close_mc_entry_incarnation_;
    row.signal_close_mc_fill_seq = signal_close_mc_fill_seq_;
    row.signal_close_mc_remaining_qty = signal_close_mc_remaining_qty_;
}

void PineExecutionAdapter::apply_open_market_admission(
        const NativeDecisionContext& context) {
    const int source_bar = context.coordinate.interval_index - 1;
    struct Candidate {
        native_order::RequestHandle handle;
        const PlacementSnapshot* snapshot = nullptr;
    };
    std::vector<Candidate> market;
    for (const auto& handle : live_handles_) {
        const auto found = placement_.find(handle.incarnation);
        if (found == placement_.end()) continue;
        const auto& snapshot = found->second;
        const bool unpriced_entry = snapshot.projection_created_bar == source_bar
            && snapshot.family == PineOrderFamily::Entry
            && !finite_positive(snapshot.exit_levels.limit)
            && !finite_positive(snapshot.exit_levels.stop)
            && !finite_positive(snapshot.exit_levels.trail_points)
            && !finite_positive(snapshot.exit_levels.trail_price)
            && !finite_positive(snapshot.exit_levels.trail_offset)
            && !snapshot.birth.from_fill() && !snapshot.birth.at_terminal_fill()
            && !compat::pine::historical_cascade_reach(snapshot.birth_reach);
        if (unpriced_entry) market.push_back({handle, &snapshot});
    }
    std::stable_sort(market.begin(), market.end(), [](const Candidate& left,
                                                      const Candidate& right) {
        return left.snapshot->command_ordinal < right.snapshot->command_ordinal;
    });

    std::vector<native_order::RequestHandle> review_handles;
    review_handles.reserve(market.size());
    for (const auto& candidate : market) review_handles.push_back(candidate.handle);
    record_market_review(admission::Checkpoint::DefaultGross,
                         projection_bar_index(context), review_handles);
    record_market_review(admission::Checkpoint::ExplicitPair,
                         projection_bar_index(context), review_handles);
}





void PineExecutionAdapter::finish_admission_bar() {
    fold_admission_events();
    admission_journal.retire_prefix(admission_events_folded_,
        admission_events_digest_, admission_events_last_);
}




int PineExecutionAdapter::short_seed_collision_role_v1(native_order::RequestHandle handle) const noexcept {
    // Only the plan actually selected at the qualifying broker open projects
    // executable roles. Retained immutable handles are lifecycle/hash facts,
    // not historical role authority.
    if (!short_seed_.active) return 0;
    if (handle == short_seed_.long_entry) return 1;
    if (handle == short_seed_.materialize_long) return 2;
    if (handle == short_seed_.final_short) return 3;
    return 0;
}

bool PineExecutionAdapter::take_intraday_loss_relabel(std::uint64_t ordinal) noexcept {
    const bool relabel = intraday_loss_relabel_ordinals_.erase(ordinal) != 0;
    // The host clears exit_id immediately after this receipt is taken.
    if (relabel && position_tail_summary_)
        position_tail_summary_->invalidate(PositionTailGuard::Relabel,
                                           PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
    return relabel;
}

std::vector<PineExecutionAdapter::FixturePendingSnapshot>
PineExecutionAdapter::fixture_pending_snapshots() const {
    std::vector<FixturePendingSnapshot> rows;
    rows.reserve(live_handles_.size() + pending_entries_.size()
                 + pending_bracket_legs_.size()
                 + pending_same_bar_commands_.size()
                 + pending_coof_requests_.size()
                 + source_shadow_pending_.size());
    // One above every incarnation a row was ever remembered under, erased
    // rows included (the retired-row compaction).
    std::uint64_t next_incarnation = std::max<std::uint64_t>(1, placement_.high_water() + 1);
    struct StagedParentProjection {
        SourceId id;
        std::uint64_t command_sequence = 0;
        std::uint64_t incarnation = 0;
    };
    std::vector<StagedParentProjection> staged_parents;
    for (const auto& handle : live_handles_) {
        const auto found = placement_.find(handle.incarnation);
        if (found != placement_.end()) rows.push_back({handle.incarnation, found->second, false});
    }
    for (const auto& pending : pending_entries_) {
        const std::uint64_t incarnation = next_incarnation++;
        rows.push_back({incarnation, pending.snapshot, true});
        staged_parents.push_back({pending.snapshot.source_id,
                                  pending.snapshot.command_sequence,
                                  incarnation});
    }
    std::vector<std::uint64_t> pending_bracket_families;
    for (const auto& pending : pending_bracket_legs_) {
        if (std::find(pending_bracket_families.begin(), pending_bracket_families.end(),
                      pending.family_key) != pending_bracket_families.end()) {
            continue;
        }
        pending_bracket_families.push_back(pending.family_key);
        std::uint64_t incarnation = 0;
        if (pending.snapshot.defer_until_post_parent_calculation
            && pending.snapshot.legs.target().incarnation != 0) {
            incarnation = pending.snapshot.legs.target().incarnation;
        } else {
            const auto parent = std::find_if(
                staged_parents.begin(), staged_parents.end(),
                [&](const StagedParentProjection& row) {
                    return row.id == pending.snapshot.from_entry
                        && pending.snapshot.command_sequence >= row.command_sequence;
                });
            if (parent != staged_parents.end()) {
                incarnation = parent->incarnation
                    + (pending.snapshot.command_sequence - parent->command_sequence);
                next_incarnation = std::max(next_incarnation, incarnation + 1);
            } else {
                incarnation = next_incarnation++;
            }
        }
        rows.push_back({incarnation, pending.snapshot, true});
    }
    for (const auto& pending : pending_same_bar_commands_)
        rows.push_back({0, pending.snapshot, true});
    for (const auto& pending : pending_coof_requests_)
        rows.push_back({0, pending.snapshot, true});
    for (const auto& shadow : source_shadow_pending_)
        rows.push_back({0, shadow.snapshot, true});
    return rows;
}

double PineExecutionAdapter::fixture_close_logical_units(
        const SourceId& id) const noexcept {
    const auto found = close_logical_units_.find(id);
    return found == close_logical_units_.end() ? 0.0 : found->second;
}

std::vector<PineExecutionAdapter::FixtureCloseCallsite>
PineExecutionAdapter::fixture_close_callsites() const {
    std::vector<FixtureCloseCallsite> result;
    result.reserve(close_batch_callsites_.size());
    for (const auto& row : close_batch_callsites_) {
        const auto& site = row.second;
        // Its place among the batch's waiting closes; the first one is 1.
        const auto place = std::count_if(
            close_batch_callsites_.begin(), close_batch_callsites_.end(),
            [&](const auto& other) {
                return other.second.active
                    && other.second.queue_sequence <= site.queue_sequence;
            });
        result.push_back({site.token, site.active, site.target, site.calls,
                          site.id, site.comment, static_cast<std::uint64_t>(place)});
    }
    return result;
}

PineCancellationReceipt*
PineExecutionAdapter::fixture_mutable_cancellation(int index) noexcept {
    if (index < 0 || index >= static_cast<int>(live_handles_.size())) return nullptr;
    const auto handle = live_handles_[static_cast<std::size_t>(index)];
    const auto found = placement_.find(handle.incarnation);
    return found == placement_.end() ? nullptr : &found->second.cancellation;
}


void PineExecutionAdapter::set_risk_direction(int direction) noexcept { risk_.direction = direction; }
void PineExecutionAdapter::set_risk_max_cons_loss_days(int value) noexcept { risk_.max_cons_loss_days = value; }
void PineExecutionAdapter::set_risk_max_drawdown(double value, bool percent) noexcept {
    risk_.max_drawdown = value;
    if (percent) risk_.max_drawdown_percent = true;
}
void PineExecutionAdapter::set_risk_max_intraday_loss(double value, bool percent) noexcept {
    risk_.max_intraday_loss = value;
    if (percent) risk_.max_intraday_loss_percent = true;
}
void PineExecutionAdapter::set_risk_max_position_size(double value) noexcept { risk_.max_position_size = value; }
PineReplayRiskConfig PineExecutionAdapter::capture_replay_risk_config() const noexcept {
    PineReplayRiskConfig snapshot;
    snapshot.direction = risk_.direction;
    snapshot.max_cons_loss_days = risk_.max_cons_loss_days;
    snapshot.max_drawdown = risk_.max_drawdown;
    snapshot.max_drawdown_percent = risk_.max_drawdown_percent;
    snapshot.max_intraday_loss = risk_.max_intraday_loss;
    snapshot.max_intraday_loss_percent = risk_.max_intraday_loss_percent;
    snapshot.max_position_size = risk_.max_position_size;
    snapshot.cap_attachment = cap.attachment();
    snapshot.cap_configuration = cap.configuration();
    snapshot.cap_declared = cap.declared();
    return snapshot;
}
void PineExecutionAdapter::restore_replay_risk_config(
    const PineReplayRiskConfig& snapshot) noexcept {
    risk_.direction = snapshot.direction;
    risk_.max_cons_loss_days = snapshot.max_cons_loss_days;
    risk_.max_drawdown = snapshot.max_drawdown;
    risk_.max_drawdown_percent = snapshot.max_drawdown_percent;
    risk_.max_intraday_loss = snapshot.max_intraday_loss;
    risk_.max_intraday_loss_percent = snapshot.max_intraday_loss_percent;
    risk_.max_position_size = snapshot.max_position_size;
    cap.restore_replay_configuration(snapshot.cap_attachment, snapshot.cap_configuration,
                                     snapshot.cap_declared);
}
void PineExecutionAdapter::set_margin_call_enabled(bool enabled) noexcept {
    source_margin_call_enabled_ = enabled;
}
void PineExecutionAdapter::enable_intraday_cap() noexcept { cap.attach(); }
void PineExecutionAdapter::attach_execution_adapter() noexcept { priority.attach(); }


void PineExecutionAdapter::refresh_pending_view() noexcept {
    ++pending_projection_version_;
    projected_pending_valid_ = false;
    std::vector<int>{}.swap(projected_pending_indexes_);
    std::vector<int>{}.swap(projected_pending_next_);
}

int PineExecutionAdapter::projected_raw_pending_size() const noexcept {
    const std::size_t total = live_handles_.size()
        + pending_same_bar_commands_.size() + pending_entries_.size()
        + pending_bracket_legs_.size() + pending_coof_requests_.size()
        + source_shadow_pending_.size();
    return total > static_cast<std::size_t>(std::numeric_limits<int>::max())
        ? std::numeric_limits<int>::max() : static_cast<int>(total);
}

bool PineExecutionAdapter::projected_raw_pending_at(
        int index, const PlacementSnapshot*& snapshot,
        native_order::RequestHandle& handle) const noexcept {
    ++projected_raw_pending_calls_; snapshot = nullptr;
    handle = {};
    if (index < 0) return false;
    std::size_t offset = static_cast<std::size_t>(index);
    if (offset < live_handles_.size()) {
        handle = live_handles_[offset];
        const auto found = placement_.find(handle.incarnation);
        if (found == placement_.end()) return false;
        snapshot = &found->second;
        return true;
    }
    offset -= live_handles_.size();
    const auto locate = [&](const auto& rows, auto read) {
        if (offset >= rows.size()) {
            offset -= rows.size();
            return false;
        }
        snapshot = &read(rows[offset]);
        return true;
    };
    if (locate(pending_same_bar_commands_,
               [](const PendingSameBarCommand& row) -> const PlacementSnapshot& {
                   return row.snapshot;
               })) return true;
    if (locate(pending_entries_,
               [](const PendingEntry& row) -> const PlacementSnapshot& {
                   return row.snapshot;
               })) return true;
    if (locate(pending_bracket_legs_,
               [](const PendingBracketLeg& row) -> const PlacementSnapshot& {
                   return row.snapshot;
               })) return true;
    if (locate(pending_coof_requests_,
               [](const PendingCoofRequest& row) -> const PlacementSnapshot& {
                   return row.snapshot;
               })) return true;
    return locate(source_shadow_pending_,
                  [](const SourceShadowPending& row) -> const PlacementSnapshot& {
                      return row.snapshot;
                  });
}

bool PineExecutionAdapter::same_projected_order(
        const PlacementSnapshot& left,
        const PlacementSnapshot& right) noexcept {
    const auto is_exit = [](PineOrderFamily family) {
        return family == PineOrderFamily::ExitLimit
            || family == PineOrderFamily::ExitStop
            || family == PineOrderFamily::ExitTrail;
    };
    if (!is_exit(left.family) || !is_exit(right.family)) return false;
    return left.source_id == right.source_id
        && left.from_entry == right.from_entry
        && left.bracket_origin == right.bracket_origin;
}

bool PineExecutionAdapter::ensure_projected_pending_index() const try {
    const auto placements_version = placement_.pending_observer_version_;
    if (projected_pending_valid_
        && projected_pending_version_ == pending_projection_version_
        && projected_placement_version_ == placements_version) return true;
    struct Key {
        std::string_view source, from, session;
        std::uint64_t run, origin;
        bool operator==(const Key& other) const noexcept {
            return source == other.source && from == other.from
                && session == other.session && run == other.run
                && origin == other.origin;
        }
    };
    struct Hash {
        std::size_t operator()(const Key& key) const noexcept {
            std::size_t hash = 0;
            const auto add = [&](std::size_t value) {
                hash ^= value + 0x9e3779b9U + (hash << 6U) + (hash >> 2U);
            };
            const std::hash<std::string_view> text;
            add(text(key.source)); add(text(key.from)); add(text(key.session));
            add(std::hash<std::uint64_t>{}(key.run));
            add(std::hash<std::uint64_t>{}(key.origin));
            return hash;
        }
    };
    const int raw_count = projected_raw_pending_size();
    std::vector<int> indexes;
    std::vector<int> next(static_cast<std::size_t>(raw_count), -1);
    std::unordered_map<Key, int, Hash> exits;
    indexes.reserve(static_cast<std::size_t>(raw_count));
    exits.reserve(static_cast<std::size_t>(raw_count));
    // A group's first raw slot survives; later slots form an ordered chain.
    for (int raw = 0; raw < raw_count; ++raw) {
        const PlacementSnapshot* row = nullptr;
        native_order::RequestHandle handle;
        if (!projected_raw_pending_at(raw, row, handle) || !row) continue;
        const bool exit = row->family == PineOrderFamily::ExitLimit
            || row->family == PineOrderFamily::ExitStop
            || row->family == PineOrderFamily::ExitTrail;
        if (exit) {
            const auto& origin = row->bracket_origin;
            const Key key{row->source_id, row->from_entry, std::string_view(origin.run.session_key.string()),
                          origin.run.run_number, origin.incarnation};
            auto inserted = exits.emplace(key, raw);
            if (!inserted.second) {
                next[static_cast<std::size_t>(inserted.first->second)] = raw;
                inserted.first->second = raw;
                continue;
            }
        }
        indexes.push_back(raw);
    }
    // Publish complete integer indexes only; failed allocation leaves exact scans in charge.
    projected_pending_indexes_.swap(indexes);
    projected_pending_next_.swap(next);
    projected_pending_version_ = pending_projection_version_;
    projected_placement_version_ = placements_version;
    projected_pending_valid_ = true; return true;
} catch (const std::bad_alloc&) { projected_pending_valid_ = false; return false; }

const OrderLink* PendingIntentView::link() const noexcept {
    const auto* host = owner_ ? dynamic_cast<const PineStrategyHost*>(owner_->host_) : nullptr;
    return host ? &host->link_ : nullptr;
}

int PendingIntentView::size() const noexcept {
    const auto* orders = link();
    return orders ? orders->standing_orders({}) : 0;
}

bool PendingIntentView::at(int index, OrderLink::StandingOrder& row) const noexcept {
    const auto* orders = link();
    if (!orders || index < 0) return false;
    const auto select = [&](const auto& current) {
        if (index-- != 0) return true;
        row = current;
        return false;
    };
    orders->standing_orders(std::cref(select));
    return index < 0;
}

int PendingIntentView::probe_fill_qty(int index, double, double* qty,
                                      int* close_only, int* partition) const noexcept {
    OrderLink::StandingOrder row;
    if (!qty || !close_only || !partition || !at(index, row)) return -1;
    // The machine fixed the transaction at the call. A quote cannot
    // resize it. Exits have no opening quantity or sizing partition.
    *qty = row.opening;
    *close_only = row.opening == 0.0;
    *partition = std::isnan(row.opening) ? -1 : 1;
    return std::isnan(row.opening) ? 1 : 0;
}

int PendingIntentView::level_resolved(int index) const noexcept {
    OrderLink::StandingOrder row;
    if (!at(index, row)) return -1;
    return std::isfinite(row.units);
}

int PendingIntentView::effective_levels(int index, double* stop, double* limit,
                                        double* trail_activation) const noexcept {
    OrderLink::StandingOrder row;
    if (!stop || !limit || !trail_activation || !at(index, row)) return -1;
    *stop = row.stop;
    *limit = row.limit;
    *trail_activation = row.activation;
    return 0;
}

int PendingIntentView::copy_v1(int index, pf_pending_order_v1_t* out) const noexcept {
    OrderLink::StandingOrder row;
    if (!out || !at(index, row)) return -1;
    std::memset(out, 0, sizeof(*out));
    out->struct_version = PF_PENDING_ORDER_STRUCT_VERSION;
    out->size = sizeof(*out);
    copy_pending_prefixed_string(row.prefix, row.id, out->id,
                                 &out->id_truncated, &out->id_hash64);
    copy_pending_string(row.from_entry, out->from_entry, &out->from_entry_truncated,
                        &out->from_entry_hash64);
    copy_pending_string(row.group, out->oca_name, &out->oca_name_truncated, &out->oca_name_hash64);
    copy_pending_string(row.comment, out->comment, &out->comment_truncated, &out->comment_hash64);
    out->type = mirror_order_type(row.family);
    out->is_long = row.buy;
    out->oca_type = row.group_kind;
    out->stop_limit_activated = row.armed;
    out->limit_price = row.limit;
    out->stop_price = row.stop;
    out->profit_ticks = row.profit_ticks;
    out->loss_ticks = row.loss_ticks;
    out->trail_points = row.trail_points;
    out->trail_price = row.trail_price;
    out->trail_offset = row.trail_offset;
    out->qty = row.units;
    out->qty_type = -1;
    out->qty_percent = row.percent;
    // A group can reduce one price without changing the exit's plan.
    // A waiting call only has its request, not a lot to compare it with.
    out->requested_partial = std::isfinite(row.basis)
        ? row.plan < row.basis : row.percent < 100.0;
    if (row.wish) {
        using Kind = QuantityIntent::Kind;
        switch (row.wish->kind()) {
        case Kind::All:
            out->quantity_intent_kind = 1;
            out->full_percent_exit_request = 1;
            break;
        case Kind::Units:
            out->quantity_intent_kind = 2;
            out->quantity_intent_units = row.wish->units();
            break;
        case Kind::Fraction:
            out->quantity_intent_kind = 3;
            out->quantity_intent_numerator = row.wish->numerator();
            out->quantity_intent_denominator = row.wish->denominator();
            out->full_percent_exit_request = row.wish->numerator() == row.wish->denominator();
            break;
        }
    }

    // A working market transaction and a close target survive the call.
    // Its original own amount, before a possible turn, does not.
    const bool targeted = row.family == PineOrderFamily::Close;
    out->pine_frozen_market_instruction_kind = targeted ? 2U : std::isfinite(row.market_units);
    out->pine_frozen_market_instruction_transaction_units = row.market_units;
    out->sbmt_tx_qty = row.market_units;
    out->sbmt_close_qty = targeted ? row.units : kNaN;
    out->sbmt_close_buy = targeted && row.buy;
    copy_pending_string(targeted ? row.from_entry : std::string_view{},
                        out->pine_frozen_market_instruction_target_id,
                        &out->pine_frozen_market_instruction_target_id_truncated,
                        &out->pine_frozen_market_instruction_target_id_hash64);

    // Queue places move. They cannot stand in for a birth, a source
    // sequence or an incarnation. Leave receipt presence bits clear.
    out->created_bar = out->birth_bar = out->birth_cursor_index = -1;
    out->coof_cascade_seg_i = out->same_id_stop_deferred_close_all_bar = -1;
    out->signal_close_mc_bar = out->dormant_hold_bar = out->dormant_reversal_kill_bar = -1;
    out->birth_cursor_price = out->signal_close_mc_remaining_qty = kNaN;
    out->frozen_default_qty = out->default_stop_placement_qty = kNaN;
    out->default_stop_placement_equity = out->default_stop_placement_signal_close = kNaN;
    out->default_stop_sizing_price = out->sizing_price = out->sizing_equity = kNaN;
    out->sizing_mark = out->sizing_fx = out->tv_carry_qty = kNaN;
    out->explicit_placement_equity = out->explicit_slipped_signal_close = kNaN;
    out->affordability_placement_equity = out->affordability_signal_price = kNaN;
    out->affordability_held_qty = out->pine_frozen_market_instruction_own_units = kNaN;
    out->sbmt_own_qty = out->paired_flat_market_transaction_qty = kNaN;
    out->paired_flat_market_own_qty = out->paired_flat_market_signal_close = kNaN;
    out->paired_flat_market_signal_equity = out->paired_flat_market_signal_margin_pct = kNaN;
    out->paired_flat_market_signal_pointvalue = out->paired_flat_market_signal_fx = kNaN;
    out->dormant_original_stop_price = out->dormant_trail_best = out->dormant_trail_best_start = kNaN;
    out->suppressed_close_consumed_ledger_qty = out->suppressed_close_retired_ledger_qty = kNaN;
    out->cancellation_close_claim_consumed = out->cancellation_close_claim_retired = kNaN;
    // Preserve the mirror's empty price and leg slots even for callers
    // that read the values before checking the presence bits.
    out->legs_definition_limit_price = out->legs_definition_stop_price = kNaN;
    out->legs_definition_trail_points = out->legs_definition_trail_price = kNaN;
    out->legs_definition_trail_offset = kNaN;
    out->legs_definition_profit_ticks = out->legs_definition_loss_ticks = kNaN;
    out->legs_suspension_revival_definition_limit_price = kNaN;
    out->legs_suspension_revival_definition_stop_price = kNaN;
    out->legs_suspension_revival_definition_trail_points = kNaN;
    out->legs_suspension_revival_definition_trail_price = kNaN;
    out->legs_suspension_revival_definition_trail_offset = kNaN;
    out->legs_suspension_revival_definition_profit_ticks = kNaN;
    out->legs_suspension_revival_definition_loss_ticks = kNaN;
    out->legs_suspension_replacement_revival_definition_limit_price = kNaN;
    out->legs_suspension_replacement_revival_definition_stop_price = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_points = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_price = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_offset = kNaN;
    out->legs_suspension_replacement_revival_definition_profit_ticks = kNaN;
    out->legs_suspension_replacement_revival_definition_loss_ticks = kNaN;
    out->legs_last_stage_revival_definition_limit_price = kNaN;
    out->legs_last_stage_revival_definition_stop_price = kNaN;
    out->legs_last_stage_revival_definition_trail_points = kNaN;
    out->legs_last_stage_revival_definition_trail_price = kNaN;
    out->legs_last_stage_revival_definition_trail_offset = kNaN;
    out->legs_last_stage_revival_definition_profit_ticks = kNaN;
    out->legs_last_stage_revival_definition_loss_ticks = kNaN;
    out->legs_suspension_window_best = out->legs_suspension_window_prefix = kNaN;
    out->legs_last_suspend_window_best = out->legs_last_suspend_window_prefix = kNaN;
    out->legs_last_observe_high = out->legs_last_observe_low = kNaN;
    out->legs_suspension_legs_item0 = out->legs_suspension_legs_item1 =
        out->legs_suspension_legs_item2 = UINT32_MAX;
    out->legs_last_suspend_legs_item0 = out->legs_last_suspend_legs_item1 =
        out->legs_last_suspend_legs_item2 = UINT32_MAX;
    out->legs_last_suspend_retire_item0 = out->legs_last_suspend_retire_item1 =
        out->legs_last_suspend_retire_item2 = UINT32_MAX;
    out->legs_last_restore_legs_item0 = out->legs_last_restore_legs_item1 =
        out->legs_last_restore_legs_item2 = UINT32_MAX;
    out->legs_last_cancel_legs_item0 = out->legs_last_cancel_legs_item1 =
        out->legs_last_cancel_legs_item2 = UINT32_MAX;
    return 0;
}

int PendingIntentView::short_seed_collision_role(int index) const noexcept {
    OrderLink::StandingOrder row;
    return at(index, row) ? 0 : -1;
}

int PendingIntentView::last_bar_dual_entry_path() const noexcept { return 0; }

double PendingIntentView::trail_best_price() const noexcept {
    double best = kNaN;
    if (const auto* orders = link()) {
        const auto read = [&](const auto& row) {
            if (std::isnan(row.best)) return true;
            // One scalar cannot report two different lot extremes.
            if (std::isfinite(best) && best != row.best) {
                best = kNaN;
                return false;
            }
            best = row.best;
            return true;
        };
        orders->standing_orders(std::cref(read));
    }
    return best;
}


// L18 dependency adapter. L8c supplies the approved global prefix end and
// L6b-4 supplies the bound scratch directory. No sink text/curve API is
// involved: DESIGN 3.8 permits a second private unlinked scratch file.
void PineExecutionAdapter::preserve_position_tail_before_seal(
        std::size_t global_end, const std::string& scratch_directory) {
    auto* pine = pine_view_of(host_);
    if (!pine || global_end < pine->trades_.base() || global_end > pine->trades_.size()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "invalid Pine position-tail seal prefix");
    }
    observe_position_tail_rows(); // never miss a row retired by the row source
    detail::PositionTailBinding::preserve(position_tail_spill_, pine->trades_, global_end,
        position_open_script_bar_, scratch_directory,
        pine->cache_policy_for_run().position_tail_pages);
}

PineExecutionAdapter::PositionTailWork
PineExecutionAdapter::position_tail_work() const noexcept {
    return position_tail_summary_ ? position_tail_summary_->work : PositionTailWork{};
}

void PineExecutionAdapter::observe_position_tail_rows() {
    if (!position_tail_summary_) return;
    auto* pine = pine_view_of(host_);
    // Short-seed presentation swaps incarnations after Applied returns.
    // Non-Pine hosts can amend rows without the Pine permutation seam.
    if (!pine || short_seed_.final_short.incarnation != 0) {
        position_tail_summary_->invalidate(
            !pine ? PositionTailGuard::NonPineHost : PositionTailGuard::ShortSeed,
            PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
        return;
    }
    const auto& host = require_host();
    position_tail_summary_->observe(pine->trades_.base(), host.closed_trade_count(),
        [&](std::size_t index) -> Trade { return host.get_trade(static_cast<int>(index)); },
        PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
}

void PineExecutionAdapter::begin_position_tail_summary() {
    if (!position_tail_summary_)
        position_tail_summary_ = std::make_shared<detail::AdapterPositionTailSummary>();
    auto* pine = pine_view_of(host_);
    if (!pine || short_seed_.final_short.incarnation != 0) {
        position_tail_summary_->invalidate(
            !pine ? PositionTailGuard::NonPineHost : PositionTailGuard::ShortSeed,
            PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
        return;
    }
    // L18 has just reset the old spill. Replay the resident reachable suffix
    // once, retaining equality at the opening mark, including old margin ids.
    const auto& host = require_host();
    position_tail_summary_->begin_position(position_open_script_bar_, pine->trades_.base(),
        host.closed_trade_count(),
        [&](std::size_t index) -> Trade { return host.get_trade(static_cast<int>(index)); },
        PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
    const bool is_long = detail::run_position(require_host()).signed_units > 0.0;
    for (const auto& cohort : cohorts_by_id_.held_rows()) {
        if (cohort.second.live_units_by_origin.empty()) continue;
        position_tail_summary_->live_cohort(&cohort, true);
        for (const auto& origin : cohort.second.live_units_by_origin)
            position_tail_summary_->open_origin(origin.first, is_long,
                                                PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
    }
}

double PineStrategyHost::default_entry_qty(double fill_price) const {
    // TradingView does not validate this query's hypothetical price before
    // applying the declared sizing mode: fixed sizing ignores it, while
    // money sizing returns zero for NaN/zero and a signed grid quantity for
    // a negative price. Observation only: no order or driver state changes.
    if (adapter_.config_.default_qty_type == static_cast<int>(QtyType::FIXED)) {
        return floor_quantity_grid(adapter_.config_.default_qty_value,
                                   adapter_.staged_.quantity_grid);
    }
    auto sizing = adapter_.sizing_snapshot();
    if (!std::isfinite(fill_price) || fill_price == 0.0) return 0.0;
    const double rounded_price =
        nearest_tick(std::abs(fill_price), adapter_.staged_.syminfo.mintick);
    if (!finite_positive(rounded_price)) return 0.0;
    sizing.price = rounded_price;
    if (fill_price > 0.0) return adapter_.default_sizing_units(sizing);
    const auto sized = adapter_.default_sizing_shape(sizing);
    if (!sized) return 0.0;
    const auto units = native_sized_units(
        *sized, rounded_price, sizing.equity, sizing.fx);
    // The core computes the positive-magnitude quotient once; apply the source
    // lot floor before restoring the negative hypothetical price's sign.
    return units ? -adapter_.default_sizing_lot_floor(*units) : 0.0;
}

} // namespace pineforge::source

#include "exit_payload_codec.inc"

namespace pineforge::source {

// These definitions are appended so existing source citations
// keep their line numbers. Only the retained window is addressable; the
// original count and append digest remain the source hash's logical words.
const native_order::RequestHandle& OriginRoster::operator[](std::size_t global) const {
    if (global < base_ || global >= size()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "origin roster read outside retained window");
    }
    return items_[global - base_];
}

void OriginRoster::append_positions_of(const native_order::RequestHandle& handle,
                                       std::vector<std::size_t>& out) const {
    const auto found = positions_.find(handle.incarnation);
    if (found == positions_.end()) return;
    for (const auto position : found->second)
        if ((*this)[position] == handle) out.push_back(position);
}

void OriginRoster::retire_before(std::size_t global) {
    if (global < base_ || global > size()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "origin roster retirement outside retained window");
    }
    if (global == base_) return;
    // Commit the non-allocating edits first. A compaction allocation failure
    // may abort the run, but cannot leave the index using the previous base.
    for (auto at = positions_.begin(); at != positions_.end();) {
        auto& positions = at->second;
        const auto kept = std::lower_bound(positions.begin(), positions.end(), global);
        positions.erase(positions.begin(), kept);
        if (positions.empty()) at = positions_.erase(at);
        else ++at;
    }
    items_.erase(items_.begin(), items_.begin() + static_cast<std::ptrdiff_t>(global - base_));
    base_ = global;
    if (items_.empty()) {
        decltype(items_){}.swap(items_);
        decltype(positions_){}.swap(positions_);
        return;
    }
    // An old peak must not leave a historical vector, inner vector or bucket
    // allocation resident. Slack is bounded by the current retained window.
    if (items_.capacity() / 4 > items_.size())
        decltype(items_)(items_).swap(items_);
    for (auto& row : positions_) {
        auto& positions = row.second;
        if (positions.capacity() / 4 > positions.size())
            std::vector<std::size_t>(positions).swap(positions);
    }
    if (positions_.bucket_count() / 4 > positions_.size())
        positions_.rehash(positions_.size());
}

// Called at an outermost bar open, after terminal receipts, placement-row
// erasure and cohort_remove. Keeping an origin's own retained row is more
// conservative than keeping only live placements, and preserves every old
// row reader. Explicit names in live/queued placements also pin an origin
// whose own row has gone. No persistent release bitmap or lookup is added.
void PineExecutionAdapter::retire_origin_prefixes() {
    RetirementObservation observation(*this);
    auto& work = retirement_work_;
    ++work.prefix_sweeps;
    cohorts_by_id_.spill_implicitly();
    if (detail::retain_retired_rows()) return;
    // Skip prefix retirement while every nonempty front still has a placement;
    // later name and ownership checks cannot release such a front. Erasure
    // invalidates this fact; new/restored cohorts are empty and origins append
    // after remember. Without that guarantee, run the full retirement walk.
    if (retired_row_scratch_.origin_fronts_pinned) return;
    // The front row alone can pin each retained window. Check before building
    // named, so a resting bracket/stop pair allocates no retirement scratch.
    if (std::all_of(cohorts_by_id_.begin(), cohorts_by_id_.end(), [this](const auto& row) {
            auto& counters = retirement_work_;
            ++counters.cohort_rows;
            ++counters.certificate_rows;
            const auto& members = row.second.origins.members();
            if (members.empty()) return true;
            ++counters.fronts_tested;
            const bool present = placement_.contains(members.front().incarnation);
            if (!present) ++counters.missing_fronts;
            return present;
        })) { retired_row_scratch_.origin_fronts_pinned = true; return; }
    IExecutionConsumer* consumer = bound_consumer();
    if (!consumer) return;
    const auto& core = as_native_consumer(*consumer).request_core();
    std::vector<std::uint64_t> named;
    const auto name = [&](std::uint64_t incarnation) {
        if (incarnation != 0) named.push_back(incarnation);
    };
    const auto snapshot_names = [&](const PlacementSnapshot& row) {
        name(row.bracket_origin.incarnation);
        name(row.paired_reversal_parent.incarnation);
        name(row.preserved_by_close_all.incarnation);
        name(row.projection_predecessor);
        name(row.legs.target().incarnation);
        name(row.reservation_growth_owner_incarnation);
    };
    const auto request_names = [&](const native_order::Request& request) {
        if (const auto* wait = std::get_if<native_order::WaitForApplied>(&request.owner)) {
            name(wait->parent.incarnation);
        } else if (const auto* opening = std::get_if<native_order::BindOpening>(&request.owner)) {
            name(opening->opening.incarnation);
        } else if (const auto* openings = std::get_if<native_order::BindOpenings>(&request.owner)) {
            visit_bound_openings(*openings, name);
        }
    };
    const auto live_names = [&](const native_order::RequestHandle& handle) {
        name(handle.incarnation);
        const auto at = placement_.find(handle.incarnation);
        if (at != placement_.end()) snapshot_names(at->second);
    };
    for (const auto& handle : live_handles_) live_names(handle);
    for (const auto& live : core.live()) {
        live_names(live.handle());
        request_names(live.definition->request);
        if (live.definition->root) name(live.definition->root->incarnation);
    }
    for (const auto& leg : pending_bracket_legs_) {
        snapshot_names(leg.snapshot); request_names(leg.request);
    }
    for (const auto& entry : pending_entries_) {
        snapshot_names(entry.snapshot); request_names(entry.request);
    }
    for (const auto& order : delayed_market_orders_) {
        snapshot_names(order.snapshot); request_names(order.request);
    }
    for (const auto& command : pending_same_bar_commands_) {
        snapshot_names(command.snapshot); request_names(command.request);
    }
    for (const auto& shadow : source_shadow_pending_) snapshot_names(shadow.snapshot);
    for (const auto& pending : pending_coof_requests_) {
        snapshot_names(pending.snapshot); request_names(pending.request);
    }
    for (const auto& revival : pending_margin_revivals_) snapshot_names(revival.snapshot);
    for (const auto& leg : anchored_relative_legs_) {
        name(leg.handle.incarnation); name(leg.parent.incarnation); request_names(leg.request);
    }
    std::sort(named.begin(), named.end());
    named.erase(std::unique(named.begin(), named.end()), named.end());
    for (auto& row : cohorts_by_id_) {
        ++work.cohort_rows;
        auto& facts = row.second;
        auto& origins = facts.origins;
        std::size_t through = origins.base();
        for (const auto& origin : origins) {
            ++work.fronts_tested;
            const bool present = placement_.contains(origin.incarnation);
            if (present
                || std::binary_search(named.begin(), named.end(), origin.incarnation)
                || facts.live_units_by_origin.find(origin.incarnation)
                    != facts.live_units_by_origin.end()
                || std::find(facts.opened.begin(), facts.opened.end(), origin) != facts.opened.end()
                || core.cohort_contains(facts.handle, origin)) {
                if (!present && through == origins.base()) ++work.missing_fronts_pinned;
                break;
            }
            ++through;
        }
        const auto old_base = origins.base();
        origins.retire_before(through);
        work.origins_retired += through - old_base;
        if (origins.members().empty()) {
            if (auto* index = adapter_lookup_index(consumer, this, run_counter_, false))
                index->cohort_sides.erase(facts.handle.value);
        }
    }
    cohorts_by_id_.spill_implicitly();
    if (auto* index = adapter_lookup_index(consumer, this, run_counter_, false)) {
        auto& sides = index->cohort_sides;
        if (sides.bucket_count() / 4 > sides.size()) sides.rehash(sides.size());
    }
}

PineExecutionAdapter::RetirementPopulation
PineExecutionAdapter::retirement_population() const {
    RetirementPopulation result;
    result.live = live_handles_.size();
    result.pending = pending_bracket_legs_.size() + pending_entries_.size()
        + delayed_market_orders_.size() + pending_same_bar_commands_.size()
        + source_shadow_pending_.size() + pending_coof_requests_.size()
        + pending_margin_revivals_.size() + anchored_relative_legs_.size();
    const auto owners = [&](const native_order::Request& request) {
        if (const auto* wait = std::get_if<native_order::WaitForApplied>(&request.owner))
            result.owners += wait->parent.incarnation != 0;
        else if (const auto* opening = std::get_if<native_order::BindOpening>(&request.owner))
            result.owners += opening->opening.incarnation != 0;
        else if (const auto* openings = std::get_if<native_order::BindOpenings>(&request.owner))
            visit_bound_openings(*openings,
                [&](std::uint64_t incarnation) { result.owners += incarnation != 0; });
    };
    for (const auto& leg : pending_bracket_legs_) owners(leg.request);
    for (const auto& entry : pending_entries_) owners(entry.request);
    for (const auto& order : delayed_market_orders_) owners(order.request);
    for (const auto& command : pending_same_bar_commands_) owners(command.request);
    for (const auto& request : pending_coof_requests_) owners(request.request);
    for (const auto& leg : anchored_relative_legs_) owners(leg.request);
    result.opened = cohort_opened_slot_count_;
    result.m = result.live + result.pending + result.owners + result.opened;
    result.R = placement_.size() - result.live;
    result.C = cohorts_by_id_.size();
    placement_.visit_rows([&](std::uint64_t incarnation, const PlacementSnapshot& row) {
        if (row.family == PineOrderFamily::ExitLimit || row.family == PineOrderFamily::ExitStop
            || row.family == PineOrderFamily::ExitTrail) {
            const bool live = std::any_of(live_handles_.begin(), live_handles_.end(),
                [&](const auto& handle) { return handle.incarnation == incarnation; });
            if (!live) ++result.retired_exit_rows;
        }
        return false;
    });
    return result;
}

} // namespace pineforge::source

namespace pineforge::source {

OriginRoster OriginRoster::from_retired(std::size_t count, std::uint64_t digest) {
    OriginRoster result;
    result.base_ = count;
    result.digest_ = digest;
    return result;
}

PineExecutionAdapter::CohortFacts::Record
PineExecutionAdapter::CohortFacts::retired_record() const noexcept {
    static_assert(sizeof(Record) == 40, "retired cohort scratch record");
    return {handle.value, cycle, origins.size(), origins.digest(), erased_opening_sides};
}

PineExecutionAdapter::CohortFacts
PineExecutionAdapter::CohortFacts::restore_record(const Record& row, bool /*arena_backed*/) {
    if (row.handle == 0 || static_cast<std::uint64_t>(
            static_cast<std::size_t>(row.origin_count)) != row.origin_count
        || row.erased_sides > 3) {
        ::pineforge::detail::raise_scratch_io_error(EIO, "scratch cohort invalid record");
    }
    CohortFacts facts;
    facts.handle.value = row.handle;
    facts.cycle = row.cycle;
    facts.origins = OriginRoster::from_retired(
        static_cast<std::size_t>(row.origin_count), row.origin_digest);
    facts.erased_opening_sides = static_cast<std::uint8_t>(row.erased_sides);
    return facts;
}

bool PineExecutionAdapter::CohortFacts::spillable() const noexcept {
    return origins.members().empty() && opened.empty() && live_units_by_origin.empty();
}

bool PineExecutionAdapter::CohortFacts::held() const noexcept {
    // Predicate and held-walk design credited to the contributor of external PR #458.
    return !opened.empty() || !live_units_by_origin.empty();
}

// The one place that binds the scratch
// directory of every adapter-owned L19l table -- part A's cohort and
// entry-rank tables, part C's placement-minima and consumed-cycle tables --
// the way set_successor_roots_directory binds every table of the kernel core.
// ScratchFile and IdPairStore accept the directory they already hold, so
// calling both public names (this and set_auxiliary_tables_directory) with
// one directory is harmless. A different directory once a table's file is
// open throws std::logic_error from that table: bind after reset_for_run and
// before the first id, as the declaration says.
void PineExecutionAdapter::set_id_tables_directory(const std::string& directory) {
    cohorts_by_id_.set_directory(directory);
    exit_rank_keys_.set_directory(directory);
    placement_.set_auxiliary_tables_directory(directory);
    consumed_partial_exit_cycles_.set_directory(directory);
    if (!position_tail_summary_)
        position_tail_summary_ = std::make_shared<detail::AdapterPositionTailSummary>();
    position_tail_summary_->set_directory(directory);
}

void PineExecutionAdapter::set_cache_policy_for_run(const CacheDefaults& policy) {
    cohorts_by_id_.set_cache_capacity(policy.cohort_id_pages);
    exit_rank_keys_.set_cache_capacity(policy.exit_rank_pages);
    placement_.set_cache_capacity(policy.erased_minima_pages, policy.retained_sequence_pages);
    consumed_partial_exit_cycles_.set_cache_capacity(policy.consumed_cycle_pages);
}

PineExecutionAdapter::CohortTable::iterator
PineExecutionAdapter::require_cohort(const SourceId& id) {
    auto found = cohorts_by_id_.find(id);
    if (found == cohorts_by_id_.end()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "accepted opening has no source cohort");
    }
    return found;
}

} // namespace pineforge::source

// Keep the new storage wiring together, away from part A's
// cohort / entry-id changes in this translation unit. These paths and file
// offsets describe storage of existing state, not additional broker state.
namespace pineforge::source {

void PlacementTable::set_auxiliary_tables_directory(const std::string& directory) {
    erased_minima_.set_directory(directory); sequence_index_.reset();
}

void PlacementTable::bind_auxiliary_scratch_tables(const std::shared_ptr<::pineforge::detail::ScratchSlab>& slab) {
    erased_minima_.bind_scratch_tables(slab, ::pineforge::detail::ScratchResource::erased_data,
                                      ::pineforge::detail::ScratchResource::erased_index);
    sequence_index_.reset();
}

void PlacementTable::fixture_use_memory_auxiliary_tables() {
    if (high_water_ != 0)
        throw coded<std::logic_error>(
            RunFailureCode::engine_invariant, {},
            "placement auxiliary fixture backend changed after use");
    erased_minima_.fixture_use_memory_reference(); sequence_index_.reset();
}

std::uint64_t PlacementTable::auxiliary_disk_bytes() const noexcept {
    return erased_minima_.disk_bytes();
}

// Part C's name for the merged binding: set_id_tables_directory above binds
// the placement minima and consumed-cycle tables together with part A's tables.
void PineExecutionAdapter::set_auxiliary_tables_directory(const std::string& directory) {
    set_id_tables_directory(directory);
}

void PineExecutionAdapter::fixture_use_memory_auxiliary_tables() {
    placement_.fixture_use_memory_auxiliary_tables();
    consumed_partial_exit_cycles_.fixture_use_memory_reference();
}

std::uint64_t PineExecutionAdapter::fixture_auxiliary_disk_bytes() const noexcept {
    return placement_.auxiliary_disk_bytes() + consumed_partial_exit_cycles_.disk_bytes();
}

} // namespace pineforge::source

#include "../scratch_table_binders.hpp"
#include <pineforge/run_failure.hpp>

namespace pineforge::detail {

// The tree and IdPair lanes fill their respective backend-owned seams;
// the foundation's begin calls and binder declarations remain unchanged.
void bind_tree_scratch_tables(source::PineExecutionAdapter& adapter,
                              const std::shared_ptr<ScratchSlab>& slab) {
    // Refuse a late rebind before either table can change backing/bytes.
    if (adapter.cohorts_by_id_.size() != 0 || adapter.exit_rank_keys_.size() != 0)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "tree scratch backend changed after use");
    adapter.cohorts_by_id_.bind_scratch(slab, ScratchResource::cohort);
    adapter.exit_rank_keys_.bind_scratch(slab, ScratchResource::exit_rank);
}

void bind_id_pair_scratch_tables(source::PineExecutionAdapter& adapter,
                                 const std::shared_ptr<ScratchSlab>& slab) {
    adapter.placement_.bind_auxiliary_scratch_tables(slab);
    adapter.consumed_partial_exit_cycles_.bind_scratch_tables(
        slab, ScratchResource::consumed_data, ScratchResource::consumed_index);
}

} // namespace pineforge::detail

namespace pineforge::source {

void PineExecutionAdapter::require_cohort_ticket(const SourceId* prospective) const {
    cohorts_by_id_.require_inserts([&](auto&& visit) {
        if (prospective) visit(*prospective);
        for (const auto& row : pending_same_bar_commands_)
            if (row.opening) visit(row.snapshot.source_id);
        for (const auto& row : pending_entries_) visit(row.snapshot.source_id);
        for (const auto& row : pending_coof_requests_)
            if (row.opening) visit(row.snapshot.source_id);
        for (const auto& row : delayed_market_orders_)
            if (row.snapshot.family == PineOrderFamily::Entry
                || row.snapshot.family == PineOrderFamily::Order)
                visit(row.snapshot.source_id);
    });
}

void PineExecutionAdapter::require_exit_rank_key(const SourceId& id) const {
    // Preserve the 27/28 cutoff: an ignored 28th key needs no ticket, even
    // when its string would exceed the admitted aggregate byte allowance.
    if (exit_rank_keys_.size() > 26) return;
    exit_rank_keys_.require_insert(id);
}

void PineExecutionAdapter::require_tree_precommit(const NativePrecommitView& view) const {
    // The kernel calls PRECOMMIT only for an Applied-ready candidate, before
    // financial effects. Capacity is a coded infrastructure exception, never
    // a trading Refuse. This mirrors note_exit_rank_key's on_applied predicate.
    if (!view.account.would_open || view.inspected_opened_units == 0.0) return;
    const auto row = placement_.find(view.target.incarnation);
    if (row != placement_.end()
        && (row->second.family == PineOrderFamily::Entry
            || row->second.family == PineOrderFamily::Order))
        require_exit_rank_key(row->second.source_id);
}

} // namespace pineforge::source

namespace pineforge::source {

std::uint64_t PineExecutionAdapter::checked_live_key(const SourceId& spelling) const {
    const auto key = key_for(spelling);
    const auto existing = live_by_source_key_.find(key);
    if (existing == live_by_source_key_.end()) return key;
    // Unrepresented keys retain the original hash-only insert/replace/read/erase.
    if (existing->second.identity.shape == detail::LiveSourceIdentity::Shape::Unverified)
        return key;
    const auto previous = placement_.find(existing->second.incarnation);
    if (previous == placement_.end()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "Pine live source key has no placement");
    }
    if (!existing->second.identity.matches(spelling, previous->second.source_id,
                                           previous->second.from_entry)) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant,
                                      {{"reason", "order_key_hash_collision"}},
                                      "Pine live source key collision");
    }
    return key;
}

detail::LiveSourceHandle PineExecutionAdapter::live_source_value(
        native_order::RequestHandle handle, const SourceId& spelling) const {
    const auto row = placement_.find(handle.incarnation);
    if (row == placement_.end()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "Pine live source key has no placement");
    }
    const auto& snapshot = row->second;
    const detail::LiveSourceHandle value{handle, spelling, snapshot.source_id, snapshot.from_entry};
#ifdef PINEFORGE_TEST_SOURCE_KEY_MASK
    // Only the test adapter objects define this seam; the shipped object has
    // no missing-spelling throw path, runtime switch, diagnostic state or log.
    if (value.identity.shape == detail::LiveSourceIdentity::Shape::Unverified) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "Pine live source key spelling is not represented");
    }
#endif
    return value;
}

} // namespace pineforge::source

namespace pineforge::source {


void PineExecutionAdapter::clear_live() noexcept {
    pending_write(live_handles_).clear();
    for (auto& count : retired_row_scratch_.live_families) count = 0;
    retired_row_scratch_.origin_fronts_pinned = true;
}

void PineExecutionAdapter::erase_placement(std::uint64_t incarnation) {
    assert(std::none_of(live_handles_.begin(), live_handles_.end(),
        [&](const auto& handle) { return handle.incarnation == incarnation; }));
    // A retained front might now be unpinned. Until a complete all-of proves
    // otherwise, run the original retirement algorithm on every call: queued
    // references, owners, opened lots and kernel membership can all change.
    retired_row_scratch_.origin_fronts_pinned = false;
    invalidate_retirement();
    if (placement_.erase(incarnation)) ++retirement_work_.rows_erased;
}

void PineExecutionAdapter::count_live(const PlacementSnapshot& row, bool adding) noexcept {
    const auto change = [&](std::size_t slot) {
        auto& count = retired_row_scratch_.live_families[slot];
        if (adding) ++count;
        else { assert(count != 0); --count; }
    };
    change(static_cast<std::size_t>(row.family));
    if (row.family == PineOrderFamily::Order
        && !finite_positive(row.exit_levels.limit) && !finite_positive(row.exit_levels.stop))
        change(RetiredRowScratch::market_order_slot);
    // submit_or_replace initializes dynamic quantity only for !opening;
    // initialize_l4c_policy captures expansion only for an exit family.
    // A replacement may carry an immutable capture into any family. Include
    // it too: close_population never erases a capture; any later creation is
    // on an exit-family row, which already belongs to this policy population.
    if (!row.opening || row.family == PineOrderFamily::ExitLimit
        || row.family == PineOrderFamily::ExitStop || row.family == PineOrderFamily::ExitTrail
        || row.reservation_expansion.capture().has_value())
        change(RetiredRowScratch::exit_policy_slot);
}

void PineExecutionAdapter::assert_live_counts() const noexcept {
#ifndef NDEBUG
    std::size_t actual[RetiredRowScratch::family_count + 2]{};
    for (const auto& handle : live_handles_) {
        const auto found = placement_.find(handle.incarnation);
        assert(found != placement_.end());
        if (found == placement_.end()) continue;
        const auto& row = found->second;
        ++actual[static_cast<std::size_t>(row.family)];
        if (row.family == PineOrderFamily::Order
            && !finite_positive(row.exit_levels.limit)
            && !finite_positive(row.exit_levels.stop))
            ++actual[RetiredRowScratch::market_order_slot];
        if (!row.opening || row.family == PineOrderFamily::ExitLimit
            || row.family == PineOrderFamily::ExitStop || row.family == PineOrderFamily::ExitTrail
            || row.reservation_expansion.capture().has_value())
            ++actual[RetiredRowScratch::exit_policy_slot];
    }
    for (std::size_t i = 0; i < RetiredRowScratch::family_count + 2; ++i)
        assert(actual[i] == retired_row_scratch_.live_families[i]);
#endif
}

bool PineExecutionAdapter::has_live_family(PineOrderFamily family) const noexcept {
    assert_live_counts();
    return retired_row_scratch_.live_families[static_cast<std::size_t>(family)] != 0;
}

bool PineExecutionAdapter::has_live_exit_policy() const noexcept {
    assert_live_counts();
    return retired_row_scratch_.live_families[RetiredRowScratch::exit_policy_slot] != 0;
}

bool PineExecutionAdapter::has_live_trail_policy() const noexcept {
    assert_live_counts();
    const auto& counts = retired_row_scratch_.live_families;
    return counts[static_cast<std::size_t>(PineOrderFamily::Entry)] != 0
        || counts[static_cast<std::size_t>(PineOrderFamily::ExitStop)] != 0
        || counts[static_cast<std::size_t>(PineOrderFamily::ExitTrail)] != 0;
}

// Original exact scans serve allocation failures and independent Debug checks.
int PineExecutionAdapter::scan_projected_pending_size(
        const PineExecutionAdapter& owner) noexcept {
    const int raw_count = owner.projected_raw_pending_size();
    int count = 0;
    for (int index = 0; index < raw_count; ++index) {
        const PlacementSnapshot* candidate = nullptr;
        native_order::RequestHandle handle;
        if (!owner.projected_raw_pending_at(index, candidate, handle) || !candidate) continue;
        bool duplicate = false;
        if (candidate->family == PineOrderFamily::ExitLimit
            || candidate->family == PineOrderFamily::ExitStop
            || candidate->family == PineOrderFamily::ExitTrail) {
            for (int prior = 0; prior < index; ++prior) {
                const PlacementSnapshot* earlier = nullptr;
                native_order::RequestHandle earlier_handle;
                if (owner.projected_raw_pending_at(prior, earlier, earlier_handle) && earlier
                    && same_projected_order(*candidate, *earlier)) {
                    duplicate = true;
                    break;
                }
            }
        }
        if (!duplicate && count != std::numeric_limits<int>::max()) ++count;
    }
    return count;
}

bool PineExecutionAdapter::scan_projected_pending_at(
        const PineExecutionAdapter& owner, int index, const PlacementSnapshot*& snapshot,
        native_order::RequestHandle& handle, int* raw_index) noexcept {
    snapshot = nullptr;
    handle = {};
    if (raw_index) *raw_index = -1;
    if (index < 0) return false;
    const int raw_count = owner.projected_raw_pending_size();
    int projected = 0;
    for (int raw = 0; raw < raw_count; ++raw) {
        const PlacementSnapshot* candidate = nullptr;
        native_order::RequestHandle candidate_handle;
        if (!owner.projected_raw_pending_at(raw, candidate, candidate_handle) || !candidate) continue;
        bool duplicate = false;
        if (candidate->family == PineOrderFamily::ExitLimit
            || candidate->family == PineOrderFamily::ExitStop
            || candidate->family == PineOrderFamily::ExitTrail) {
            for (int prior = 0; prior < raw; ++prior) {
                const PlacementSnapshot* earlier = nullptr;
                native_order::RequestHandle earlier_handle;
                if (owner.projected_raw_pending_at(prior, earlier, earlier_handle) && earlier
                    && same_projected_order(*candidate, *earlier)) {
                    duplicate = true;
                    break;
                }
            }
        }
        if (duplicate) continue;
        if (projected++ == index) {
            snapshot = candidate;
            handle = candidate_handle;
            if (raw_index) *raw_index = raw;
            return true;
        }
    }
    return false;
}

int PineExecutionAdapter::projected_pending_size() const noexcept {
    if (!ensure_projected_pending_index()) return scan_projected_pending_size(*this);
    const int count = static_cast<int>(projected_pending_indexes_.size());
#ifndef NDEBUG
    if (projected_raw_pending_size() <= 256)
        assert(count == scan_projected_pending_size(*this));
#endif
    return count;
}

bool PineExecutionAdapter::projected_pending_at(
        int index, const PlacementSnapshot*& snapshot,
        native_order::RequestHandle& handle) const noexcept {
    snapshot = nullptr;
    handle = {};
    bool found = false;
    if (index >= 0) {
        if (!ensure_projected_pending_index())
            return scan_projected_pending_at(*this, index, snapshot, handle);
        if (static_cast<std::size_t>(index) < projected_pending_indexes_.size())
            found = projected_raw_pending_at(
                projected_pending_indexes_[static_cast<std::size_t>(index)], snapshot, handle);
    }
#ifndef NDEBUG
    if (projected_raw_pending_size() <= 256) {
        const PlacementSnapshot* expected_snapshot = nullptr;
        native_order::RequestHandle expected_handle;
        const bool expected_found = scan_projected_pending_at(
            *this, index, expected_snapshot, expected_handle);
        assert(found == expected_found);
        assert(snapshot == expected_snapshot);
        assert(handle == expected_handle);
    }
#endif
    return found;
}

int PineExecutionAdapter::projected_pending_next(int index) const noexcept {
    if (!projected_pending_valid_) {
        const PlacementSnapshot* snapshot = nullptr;
        native_order::RequestHandle handle;
        int raw = -1;
        if (!scan_projected_pending_at(*this, index, snapshot, handle, &raw)) return -1;
        return projected_raw_pending_next(raw);
    }
    return projected_raw_pending_next(
        projected_pending_indexes_[static_cast<std::size_t>(index)]);
}

int PineExecutionAdapter::projected_raw_pending_next(int raw) const noexcept {
    // Stay on the scan for the whole observer call, including sibling merges.
    // The next independent accessor retries the index build.
    if (raw < 0) return -1;
    if (!projected_pending_valid_)
        return raw < projected_raw_pending_size() - 1 ? raw + 1 : -1;
    return projected_pending_next_[static_cast<std::size_t>(raw)];
}

int PineExecutionAdapter::projected_level_resolved(
        const PlacementSnapshot& snapshot) const noexcept {
    if (snapshot.from_entry.empty()) return 1;
    const auto cohort = cohorts_by_id_.find_resident(snapshot.from_entry);
    return cohort != cohorts_by_id_.end() && !cohort->second.opened.empty() ? 1 : 0;
}

} // namespace pineforge::source

namespace pineforge::source {

// Retained identities and the current tail's dependencies are derived evidence.
// The backed comparison index has logarithmic population cost and fixed
// resident workspace; small books can instead read authoritative rows and keep
// an inline certificate. Neither representation enters the broker hash.
struct PlacementTable::SequenceIndex {
    using Status = ::pineforge::detail::ScratchStatus;
    using Handle = ::pineforge::detail::ScratchHandle;
    using Buffer = ::pineforge::detail::ScratchBuffer;
    using Bytes = ::pineforge::detail::ScratchBytes;
    using Field = ::pineforge::detail::ScratchField;
    static constexpr auto absent = std::numeric_limits<std::uint64_t>::max();

    // A length-delimited exact identity, followed by big-endian sequence and
    // incarnation words. Domains 0 and 1 index retained singles and pairs.
    // Domain 3 watches query answers. Domain 2 orders fallback dependencies
    // by their answer before their from-entry bytes, for bounded range checks.
    class Key final : public ::pineforge::detail::ScratchByteSource {
    public:
        Key(unsigned domain, std::string_view id,
            std::optional<std::string_view> from = std::nullopt,
            std::uint64_t sequence = 0, std::uint64_t incarnation = 0)
            : domain_(domain), id_(id), from_(from),
              sequence_(sequence), incarnation_(incarnation) {
            if (id.size() > absent - 33
                || (from && from->size() > absent - 33 - id.size()))
                throw std::length_error("retained identity key is too long");
        }
        std::uint64_t prefix_size() const noexcept {
            return 9 + id_.size() + (from_ ? 8 + from_->size() : 0);
        }
        std::uint64_t id_prefix_size() const noexcept { return 9 + id_.size(); }
        std::uint64_t size() const noexcept override { return prefix_size() + 16; }
        Status read(std::uint64_t offset, Buffer destination) const noexcept override {
            if (offset > size() || destination.size > size() - offset
                || (destination.size && !destination.data)) return Status::programming_error;
            for (std::size_t index = 0; index < destination.size; ++index)
                destination.data[index] = static_cast<std::byte>(byte(offset + index));
            return Status::ok;
        }
    private:
        static unsigned char word(std::uint64_t value, std::uint64_t at) noexcept {
            return static_cast<unsigned char>(value >> (8 * (7 - at)));
        }
        unsigned char byte(std::uint64_t at) const noexcept {
            if (at == 0) return static_cast<unsigned char>(domain_);
            --at;
            if (at < 8) return word(id_.size(), at);
            at -= 8;
            if (at < id_.size()) return static_cast<unsigned char>(id_[at]);
            at -= id_.size();
            if (domain_ == 2) {
                if (at < 8) return word(sequence_, at);
                at -= 8;
            }
            if (from_) {
                if (at < 8) return word(from_->size(), at);
                at -= 8;
                if (at < from_->size()) return static_cast<unsigned char>((*from_)[at]);
                at -= from_->size();
            }
            if (domain_ == 2) return word(incarnation_, at);
            return at < 8 ? word(sequence_, at) : word(incarnation_, at - 8);
        }
        unsigned domain_;
        std::string_view id_;
        std::optional<std::string_view> from_;
        std::uint64_t sequence_, incarnation_;
    };

    static Status compare(void* context, const ::pineforge::detail::ScratchByteSource& a,
                          const ::pineforge::detail::ScratchByteSource& b, int& order) noexcept {
        ++static_cast<SequenceIndex*>(context)->operations;
        std::array<std::byte, 128> left{}, right{};
        const auto common = std::min(a.size(), b.size());
        for (std::uint64_t offset = 0; offset < common;) {
            const auto count = static_cast<std::size_t>(
                std::min<std::uint64_t>(left.size(), common - offset));
            auto status = a.read(offset, {left.data(), count});
            if (status != Status::ok) return status;
            status = b.read(offset, {right.data(), count});
            if (status != Status::ok) return status;
            const int compared = std::memcmp(left.data(), right.data(), count);
            if (compared != 0) { order = compared; return Status::ok; }
            offset += count;
        }
        order = a.size() < b.size() ? -1 : b.size() < a.size() ? 1 : 0;
        return Status::ok;
    }

    static std::unique_ptr<::pineforge::detail::ScratchBacking> make_backing(
            CacheCapacity capacity) {
        // Derived identities are not command scopes. The factory snapshots
        // the observer, so isolate their accounting without changing the
        // backing selection, shared byte budget or failure propagation.
        struct RestoreObserver {
            ::pineforge::detail::ScratchIoObserver previous =
                detail::set_command_scratch_io_observer({});
            ~RestoreObserver() { detail::set_command_scratch_io_observer(previous); }
        } restore;
        // One allowance sizes the shared slab in both prefix and read phases.
        auto backing = ::pineforge::detail::make_command_scratch_backing(512, capacity);
        const auto observer = detail::sequence_cache_observer;
        if (observer.created) observer.created(observer.context, *backing);
        return backing;
    }

    mutable std::uint64_t operations = 0;
    std::unique_ptr<::pineforge::detail::ScratchBacking> backing;
    std::unique_ptr<::pineforge::detail::CommandScratchStore> store;
    // Small retained books can answer readers directly. Keep their exact
    // query dependencies in one fixed workspace page, without opening the
    // backing/cache merely to certify an otherwise allocation-bounded sort.
    // Overflow promotes through the normal production factory.
    std::array<std::byte, ::pineforge::detail::scratch_min_page_size> dependencies{};
    std::size_t dependency_bytes = 0;
    bool certified = false;

    SequenceIndex() = default;
    SequenceIndex(SequenceIndex&&) = delete;
    SequenceIndex& operator=(SequenceIndex&&) = delete;
    explicit SequenceIndex(CacheCapacity capacity)
        : backing(make_backing(capacity)),
          store(std::make_unique<::pineforge::detail::CommandScratchStore>(
              ::pineforge::detail::ScratchStoreConfig{
                  2, 512, 1, 1, {0x6578697473657131ULL, this, compare},
                  ::pineforge::detail::ScratchOpenMode::create_empty}, backing.get())) {
        require(store->status());
    }
    template<class Visit>
    bool visit_inline_dependencies(const Visit& visit) const {
        std::size_t offset = 0;
        while (offset < dependency_bytes) {
            std::array<std::uint64_t, 3> header{};
            std::memcpy(header.data(), dependencies.data() + offset, sizeof header);
            offset += sizeof header;
            const std::string_view id(
                reinterpret_cast<const char*>(dependencies.data() + offset),
                static_cast<std::size_t>(header[0]));
            offset += id.size();
            const std::string_view from(
                reinterpret_cast<const char*>(dependencies.data() + offset),
                static_cast<std::size_t>(header[1]));
            offset += from.size();
            ++operations;
            if (visit(id, from, header[2])) return true;
        }
        return false;
    }
    bool watch_inline(std::string_view id, std::string_view from, std::uint64_t answer) {
        if (visit_inline_dependencies([&](auto watched_id, auto watched_from, auto) {
                return watched_id == id && watched_from == from;
            })) return true;
        const std::array<std::uint64_t, 3> header{id.size(), from.size(), answer};
        const auto remaining = dependencies.size() - dependency_bytes;
        if (remaining < sizeof header || id.size() > remaining - sizeof header
            || from.size() > remaining - sizeof header - id.size()) return false;
        auto* destination = dependencies.data() + dependency_bytes;
        std::memcpy(destination, header.data(), sizeof header);
        destination += sizeof header;
        if (!id.empty()) std::memcpy(destination, id.data(), id.size());
        destination += id.size();
        if (!from.empty()) std::memcpy(destination, from.data(), from.size());
        dependency_bytes += sizeof header + id.size() + from.size();
        return true;
    }
    void require(Status status) const {
        if (status == Status::ok) return;
        if (status == Status::io_error)
            ::pineforge::detail::rethrow_carried_scratch_failure(store->carried_failure());
        throw coded<std::logic_error>(
            status == Status::io_error ? RunFailureCode::scratch_io_failed
                                       : RunFailureCode::engine_invariant,
            {}, "retained sequence index operation failed");
    }
    struct Transaction {
        SequenceIndex& index;
        explicit Transaction(SequenceIndex& value) : index(value) {
            ++index.operations;
            index.require(index.store->begin());
        }
        ~Transaction() {
            if (index.store->transaction_active()) (void)index.store->rollback();
        }
        void commit() {
            ++index.operations;
            index.require(index.store->commit(::pineforge::detail::ScratchDurability::buffered));
        }
    };
    Handle seek(const Key& key) const {
        ++operations;
        Handle handle = ::pineforge::detail::scratch_no_handle;
        const auto status = store->lower_bound(key, handle);
        if (status != Status::end) require(status);
        return handle;
    }
    bool matches(Handle handle, const Key& key, std::uint64_t bytes) const {
        if (handle == ::pineforge::detail::scratch_no_handle) return false;
        ::pineforge::detail::ScratchRecordInfo info{};
        ++operations;
        require(store->point(handle, info));
        if (info.key_bytes < bytes || (bytes == key.size() && info.key_bytes != bytes))
            return false;
        std::array<std::byte, 128> left{}, right{};
        for (std::uint64_t offset = 0; offset < bytes;) {
            const auto count = static_cast<std::size_t>(
                std::min<std::uint64_t>(left.size(), bytes - offset));
            ++operations;
            require(store->read(handle, Field::key, offset, {left.data(), count}));
            require(key.read(offset, {right.data(), count}));
            if (std::memcmp(left.data(), right.data(), count) != 0) return false;
            offset += count;
        }
        return true;
    }
    Handle find(const Key& key) const {
        const auto handle = seek(key);
        return matches(handle, key, key.size()) ? handle : ::pineforge::detail::scratch_no_handle;
    }
    std::uint64_t minimum(unsigned domain, std::string_view id,
                          std::optional<std::string_view> from = std::nullopt) const {
        const Key probe(domain, id, from);
        const auto handle = seek(probe);
        if (!matches(handle, probe, probe.prefix_size())) return absent;
        std::array<std::byte, 8> bytes{};
        ++operations;
        require(store->read(handle, Field::key, probe.prefix_size(), {bytes.data(), bytes.size()}));
        std::uint64_t result = 0;
        for (const auto byte : bytes)
            result = (result << 8) | std::to_integer<unsigned char>(byte);
        return result;
    }
    void put(const Key& key, Bytes bytes = {}) {
        ::pineforge::detail::ScratchSpanSource value(bytes);
        Handle handle = ::pineforge::detail::scratch_no_handle;
        ++operations;
        require(store->put(key, value, handle));
    }
    void erase(const Key& key) {
        const auto handle = find(key);
        if (handle == ::pineforge::detail::scratch_no_handle)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "retained sequence identity is absent");
        ++operations;
        require(store->erase(handle));
    }
    void insert(std::uint64_t incarnation, const PlacementSnapshot& row) {
        put(Key(0, row.source_id, std::nullopt, row.command_sequence, incarnation));
        put(Key(1, row.source_id, row.from_entry, row.command_sequence, incarnation));
    }
    void remove(std::uint64_t incarnation, const PlacementSnapshot& row) {
        erase(Key(0, row.source_id, std::nullopt, row.command_sequence, incarnation));
        erase(Key(1, row.source_id, row.from_entry, row.command_sequence, incarnation));
    }
    void clear_dependencies() {
        certified = false;
        if (!store) { dependency_bytes = 0; return; }
        Transaction transaction(*this);
        const Key first(2, {});
        for (auto handle = seek(first); handle != ::pineforge::detail::scratch_no_handle;
             handle = seek(first)) {
            ++operations;
            require(store->erase(handle));
        }
        transaction.commit();
    }
    void watch(unsigned domain, std::string_view id,
               std::optional<std::string_view> from, std::uint64_t minimum) {
        const Key key(domain, id, from, domain == 2 ? minimum : 0);
        if (find(key) != ::pineforge::detail::scratch_no_handle) return;
        Transaction transaction(*this);
        put(key, {reinterpret_cast<const std::byte*>(&minimum), sizeof minimum});
        transaction.commit();
    }
    template<class Erased>
    std::uint64_t combined_minimum(unsigned domain, std::string_view id,
                                   std::optional<std::string_view> from,
                                   const Erased& erased) const {
        auto current = minimum(domain, id, from);
        const auto historical = from ? erased.lookup(id, *from) : erased.lookup(id);
        return historical ? std::min(current, *historical) : current;
    }
    template<class Erased>
    void check_pair(std::string_view id, std::string_view from, const Erased& erased) {
        if (!certified) return;
        const auto handle = find(Key(3, id, from));
        if (handle == ::pineforge::detail::scratch_no_handle) return;
        std::uint64_t previous = absent;
        ++operations;
        require(store->read(handle, Field::value, 0,
                           {reinterpret_cast<std::byte*>(&previous), sizeof previous}));
        const auto paired = combined_minimum(1, id, from, erased);
        const auto current = paired != absent
            ? paired : combined_minimum(0, id, std::nullopt, erased);
        if (previous != current) { certified = false; return; }
        // A pair can begin/end using the fallback while its final answer
        // stays identical. Maintain that dependency without dirtying the tail.
        const Key fallback(2, id, from, previous);
        const auto dependency = find(fallback);
        if (paired == absent && dependency == ::pineforge::detail::scratch_no_handle)
            put(fallback);
        else if (paired != absent && dependency != ::pineforge::detail::scratch_no_handle) {
            ++operations;
            require(store->erase(dependency));
        }
    }
    template<class Erased>
    void check_fallbacks(std::string_view id, const Erased& erased) {
        if (!certified) return;
        const Key first(2, id);
        const auto handle = seek(first);
        if (!matches(handle, first, first.id_prefix_size())) return;
        const auto current = combined_minimum(0, id, std::nullopt, erased);
        std::array<std::byte, 8> bytes{};
        ++operations;
        require(store->read(handle, Field::key, first.id_prefix_size(), {bytes.data(), bytes.size()}));
        std::uint64_t minimum = 0;
        for (const auto byte : bytes)
            minimum = (minimum << 8) | std::to_integer<unsigned char>(byte);
        if (minimum != current) { certified = false; return; }
        if (current == absent) return;
        // Every remaining fallback must have this exact answer. One lower
        // bound rules out the whole greater-answer range, without a tail walk.
        const Key greater(2, id, std::nullopt, current + 1);
        if (matches(seek(greater), greater, greater.id_prefix_size())) certified = false;
    }
};

PlacementTable::SequenceIndex& PlacementTable::sequence_index() const {
    if (!sequence_index_ || !sequence_index_->store) {
        auto next = std::make_shared<SequenceIndex>(sequence_cache_capacity_);
        SequenceIndex::Transaction transaction(*next);
        // Appends and erasures can precede the first sequence reader.
        // Build from the current retained rows, also on replacement or recovery.
        visit_rows([&](std::uint64_t incarnation, const PlacementSnapshot& row) {
            ++sequence_rows_;
            next->insert(incarnation, row);
            return false;
        });
        if (sequence_index_) {
            // Promotion preserves every exact answer, including absence and
            // pair-less fallbacks. Admit dependencies in the same transaction
            // as retained rows; watch() would open a nested transaction.
            sequence_index_->visit_inline_dependencies(
                [&](auto id, auto from, auto answer) {
                    const SequenceIndex::Bytes value{
                        reinterpret_cast<const std::byte*>(&answer), sizeof answer};
                    next->put(SequenceIndex::Key(3, id, from), value);
                    if (next->combined_minimum(1, id, from, erased_minima_)
                        == SequenceIndex::absent)
                        next->put(SequenceIndex::Key(2, id, from, answer), value);
                    return false;
                });
            next->certified = sequence_index_->certified;
            next->operations += sequence_index_->operations;
        }
        transaction.commit();
        sequence_index_ = std::move(next);
    }
    return *sequence_index_;
}

void PlacementTable::prepare_place(std::uint64_t incarnation) {
    // All allocation precedes the backed update. place() then only moves an
    // owning pointer into reserved storage, so it cannot fail after commit.
    const auto reserve = [](auto& rows, std::size_t required) {
        if (required <= rows.capacity()) return;
        const auto grown = rows.capacity()
            + std::min(rows.capacity(), rows.max_size() - rows.capacity());
        rows.reserve(std::max(required, grown));
    };
    if (old_only_) {
        reserve(old_, old_.size() + 1U);
        return;
    }
    if (window_rows_ == 0 && (old_.empty() || incarnation > old_.back().first)) {
        reserve(window_, 1);
    } else if (incarnation < base_) {
        reserve(old_, old_.size() + 1);
    } else {
        const auto index = head_ + static_cast<std::size_t>(incarnation - base_);
        constexpr std::size_t kDenseFloor = 64;
        const auto span = std::max(window_.size() - head_,
                                   static_cast<std::size_t>(incarnation - base_) + 1U);
        const bool dense = span <= kDenseFloor || span <= 4U * window_rows_;
        if (window_rows_ != 0 && !dense) {
            reserve(old_, old_.size() + window_rows_ + 1U);
            for (std::size_t slot = head_; slot < window_.size(); ++slot) {
                if (!window_[slot]) continue;
                old_.emplace_back(
                    base_ + static_cast<std::uint64_t>(slot - head_),
                    std::move(window_[slot]));
                ++placement_work_;
            }
            window_.clear();
            head_ = 0;
            window_rows_ = 0;
            base_ = std::numeric_limits<std::uint64_t>::max();
            old_only_ = true;
            return;
        }
        if (index >= window_.size()) reserve(window_, index + 1);
    }
}

void PlacementTable::change_sequences(std::uint64_t incarnation,
                                     const PlacementSnapshot* before,
                                     const PlacementSnapshot* after) {
    static_assert(std::is_nothrow_move_assignable_v<PlacementSnapshot>,
                  "placement publication must not fail after its identity update");
    // Appends and erasures need no index until a sequence reader asks for it:
    // retained placements and erased minima remain authoritative. Keep the
    // transactional identity replacement even before the first read, so a
    // failed backed publication cannot change a retained row.
    if (!sequence_index_ && (!before || !after)) return;
    // A retirement transfers the same answers into erased history. An
    // uncertified inline workset has no valid answer to maintain on append.
    // A certified workset is promoted before a potentially changing append;
    // replacements always retain the backed transaction/admission path.
    if (sequence_index_ && !sequence_index_->store
        && (!after || (!before && !sequence_index_->certified))) return;
    if (before && after && before->source_id == after->source_id
        && before->from_entry == after->from_entry
        && before->command_sequence == after->command_sequence) return;
    try {
        auto& index = sequence_index();
        SequenceIndex::Transaction transaction(index);
        if (before) index.remove(incarnation, *before);
        if (after) index.insert(incarnation, *after);
        // Erasure transfers the identical minima to erased_minima_; its
        // combined query answers therefore do not change at all.
        if (after) {
            if (before) index.check_pair(before->source_id, before->from_entry, erased_minima_);
            index.check_pair(after->source_id, after->from_entry, erased_minima_);
            if (before) index.check_fallbacks(before->source_id, erased_minima_);
            index.check_fallbacks(after->source_id, erased_minima_);
        }
        transaction.commit();
    } catch (...) {
        // Placements are still unchanged. Discard all possibly stale derived
        // handles; the next use reconstructs from the authoritative rows.
        sequence_index_.reset();
        throw;
    }
}

std::array<std::uint64_t, 2> PlacementTable::retained_sequences(
        const SourceId& id, const SourceId& from) const {
    constexpr auto absent = SequenceIndex::absent;
    if ((!sequence_index_ || !sequence_index_->store) && size_ <= kWindowReserve) {
        // Bound the direct read by the existing window reservation size.
        // These are authoritative rows, so identity rewrites and duplicate
        // minima need neither a second durable container nor speculative keys.
        std::array<std::uint64_t, 2> result{absent, absent};
        visit_rows([&](std::uint64_t, const PlacementSnapshot& row) {
            ++sequence_rows_;
            if (row.source_id == id) {
                result[0] = std::min(result[0], row.command_sequence);
                if (row.from_entry == from)
                    result[1] = std::min(result[1], row.command_sequence);
            }
            return false;
        });
        return result;
    }
    const auto& index = sequence_index();
    return {index.minimum(0, id), index.minimum(1, id, from)};
}

std::array<std::uint64_t, 5> PlacementTable::sequence_work() const noexcept {
    if (!sequence_index_) return {sequence_queries_, sequence_rows_, 0, 0, 0};
    const auto stats = sequence_index_->store
        ? sequence_index_->store->stats() : ::pineforge::detail::ScratchStoreStats{};
    return {sequence_queries_, sequence_rows_, sequence_index_->operations,
            stats.page_reads + stats.page_writes + stats.syncs,
            stats.resident_bytes + sizeof(SequenceIndex)};
}

bool PlacementTable::exit_sequences_certified() const noexcept {
    return sequence_index_ && sequence_index_->certified;
}

void PlacementTable::begin_exit_sequence_certificate() {
    if ((!sequence_index_ || !sequence_index_->store) && size_ > kWindowReserve)
        (void)sequence_index();
    if (!sequence_index_) sequence_index_ = std::make_shared<SequenceIndex>();
    sequence_index_->clear_dependencies();
}

void PlacementTable::watch_exit_sequence(const SourceId& id, const SourceId& from) {
    if (!sequence_index_) begin_exit_sequence_certificate();
    if (!sequence_index_->store) {
        const auto retained = retained_sequences(id, from);
        auto paired = retained[1];
        if (const auto historical = erased_minima_.lookup(id, from))
            paired = std::min(paired, *historical);
        auto answer = paired;
        if (paired == SequenceIndex::absent) {
            answer = retained[0];
            if (const auto historical = erased_minima_.lookup(id))
                answer = std::min(answer, *historical);
        }
        if (!sequence_index_->store && sequence_index_->watch_inline(id, from, answer)) return;
    }
    auto& index = sequence_index();
    const auto paired = index.combined_minimum(1, id, from, erased_minima_);
    const auto answer = paired != SequenceIndex::absent
        ? paired : index.combined_minimum(0, id, std::nullopt, erased_minima_);
    index.watch(3, id, from, answer);
    // A finite paired minimum masks the any-entry fallback completely.
    if (paired != SequenceIndex::absent) return;
    index.watch(2, id, from, answer);
}

void PlacementTable::certify_exit_sequences() noexcept {
    if (sequence_index_) sequence_index_->certified = true;
}

PineExecutionAdapter::ExitGroupWork PineExecutionAdapter::exit_group_work() const noexcept {
    auto result = exit_group_work_;
    const auto sequence = placement_.sequence_work();
    result.sequence_queries = sequence[0];
    result.sequence_rows = sequence[1];
    result.sequence_index_operations = sequence[2];
    result.sequence_index_pages = sequence[3];
    result.sequence_index_resident_bytes = sequence[4];
    result.retained_placements = placement_.size();
    return result;
}

bool PineExecutionAdapter::exit_group_certified(const TradeLedger& trades) const noexcept {
    const auto& certificate = exit_group_certificate_;
    return certificate.rows_valid && certificate.ledger == &trades
        && certificate.base == trades.base() && certificate.end == trades.size()
        && placement_.exit_sequences_certified();
}

void PineExecutionAdapter::invalidate_exit_group(std::size_t first, std::size_t count) noexcept {
    auto& certificate = exit_group_certificate_;
    // The preceding row is a dependency too: a key rewrite can merge it
    // into the formerly certified group without changing the ledger size.
    const auto boundary = certificate.start == 0 ? 0 : certificate.start - 1;
    if (count && first < certificate.end
        && (first >= boundary || count > boundary - first))
        certificate.rows_valid = false;
}

void PineExecutionAdapter::certify_exit_group(const TradeLedger& trades, std::size_t start, bool ordered) {
    exit_group_certificate_.rows_valid = false;
    placement_.begin_exit_sequence_certificate();
    for (std::size_t index = start; index < trades.size(); ++index) {
        ++exit_group_work_.tail_rows;
        const Trade& row = trades[index];
        placement_.watch_exit_sequence(row.exit_id, row.entry_id);
    }
    placement_.certify_exit_sequences();
    exit_group_certificate_ = {&trades, trades.base(), start, trades.size(), ordered};
}

void PineExecutionAdapter::finish_exit_group_sort(
        ::pineforge::detail::CommandScratchStore& scratch,
        const ::pineforge::detail::ScratchStoreStats& before) noexcept {
    const auto after = scratch.stats();
    exit_group_work_.scratch_operations += (after.page_reads - before.page_reads)
        + (after.page_writes - before.page_writes) + (after.syncs - before.syncs);
    // The permutation changes positions, preserving the watched key set.
    // Publish only after all replacements and scratch rollback succeeded.
    exit_group_certificate_.rows_valid = true;
}

} // namespace pineforge::source

namespace pineforge::source {
namespace {
template<class T>
bool retirement_capacity_excessive(const std::vector<T>& values) {
    // Express size * 4 < capacity without overflowing the size type.
    return values.capacity() != 0 && values.size() <= (values.capacity() - 1) / 4;
}

template<class T>
void compact_retirement_set(std::vector<T>& values) {
    if (retirement_capacity_excessive(values)) std::vector<T>(values).swap(values);
}

template<class T>
void canonical_retirement_set(std::vector<T>& values, bool compact) {
    // Refill includes duplicate references. Keep room for them after the
    // distinct set is formed, so an unchanged refill never has to regrow.
    if (compact) compact_retirement_set(values);
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
}
} // namespace

bool PineExecutionAdapter::capture_retirement_inputs(RetirementInputs& inputs) const {
    inputs.roots.clear();
    inputs.askable.clear();
    inputs.groups.clear();
    inputs.bar_numbers.clear();
    inputs.marks.clear();
    const auto root = [&](std::uint64_t value) {
        if (value != 0) inputs.roots.push_back(value);
    };
    const auto snapshot = [&](const PlacementSnapshot& value) {
        root(value.bracket_origin.incarnation);
        root(value.paired_reversal_parent.incarnation);
        root(value.preserved_by_close_all.incarnation);
        root(value.projection_predecessor);
        root(value.legs.target().incarnation);
        root(value.reservation_growth_owner_incarnation);
        if (value.sequential_group != 0) inputs.groups.push_back(value.sequential_group);
        if (value.projection_created_bar_pinned)
            inputs.bar_numbers.push_back(value.projection_created_bar);
    };
    const auto request = [&](const native_order::Request& value) {
        if (const auto* wait = std::get_if<native_order::WaitForApplied>(&value.owner)) {
            root(wait->parent.incarnation);
        } else if (const auto* opening = std::get_if<native_order::BindOpening>(&value.owner)) {
            root(opening->opening.incarnation);
        } else if (const auto* openings = std::get_if<native_order::BindOpenings>(&value.owner)) {
            visit_bound_openings(*openings, root);
        }
    };
    for (const auto& handle : live_handles_) {
        root(handle.incarnation);
        inputs.askable.push_back(handle.incarnation);
        const auto row = placement_.find(handle.incarnation);
        if (row == placement_.end()) continue;
        if (row->second.sequential_group != 0)
            inputs.groups.push_back(row->second.sequential_group);
        if (row->second.family == PineOrderFamily::Entry)
            inputs.bar_numbers.push_back(row->second.projection_created_bar);
    }
    for (const auto& cohort : cohorts_by_id_.held_rows()) {
        for (const auto& opening : cohort.second.opened) {
            root(opening.incarnation);
            inputs.askable.push_back(opening.incarnation);
        }
    }
    if (auto* pine = pine_view_of(host_))
        for (const auto& lot : pine->pyramid_entries_) root(lot.entry_incarnation);
    for (const auto& handle : first_open_newborns_) root(handle.incarnation);
    for (const auto& entry : live_by_source_key_) root(entry.second.incarnation);
    for (const auto& leg : pending_bracket_legs_) { snapshot(leg.snapshot); request(leg.request); }
    for (const auto& entry : pending_entries_) { snapshot(entry.snapshot); request(entry.request); }
    for (const auto& order : delayed_market_orders_) { snapshot(order.snapshot); request(order.request); }
    for (const auto& command : pending_same_bar_commands_) { snapshot(command.snapshot); request(command.request); }
    for (const auto& shadow : source_shadow_pending_) snapshot(shadow.snapshot);
    for (const auto& pending : pending_coof_requests_) { snapshot(pending.snapshot); request(pending.request); }
    for (const auto& revival : pending_margin_revivals_) snapshot(revival.snapshot);
    for (const auto& leg : anchored_relative_legs_) {
        root(leg.handle.incarnation); root(leg.parent.incarnation); request(leg.request);
    }
    root(materializing_parent_.incarnation);
    for (const auto* plan : {&short_seed_, &pending_short_seed_.plan}) {
        root(plan->long_entry.incarnation);
        root(plan->materialize_long.incarnation);
        root(plan->final_short.incarnation);
    }
    root(short_seed_long_candidate_.incarnation);
    for (const auto mark : market_pyramid_adds_) inputs.marks.push_back(mark);
    if (auto* consumer = bound_consumer()) {
        const auto& native = as_native_consumer(*consumer);
        for (const auto& working : native.request_core().live())
            root(working.definition->handle.incarnation);
        assert(native.event_window_start() <= receipt_cursor_ + 1);
        native.visit_commands_after(receipt_cursor_, [&](const native_order::CommandEvent& command) {
            std::visit([&](const auto& event) {
                using Event = std::decay_t<decltype(event)>;
                if constexpr (std::is_same_v<Event, native_order::RejectedEvent>
                              || std::is_same_v<Event, native_order::NativeRiskEvent>) {
                    // These events name no request.
                } else if constexpr (std::is_same_v<Event, native_order::ReplacedEvent>) {
                    root(event.predecessor().incarnation); root(event.successor().incarnation);
                } else if constexpr (std::is_same_v<Event, native_order::ReplaceRejectedEvent>) {
                    root(event.target().incarnation);
                } else if constexpr (std::is_same_v<Event, native_order::NotWorkingEvent>
                                     || std::is_same_v<Event, native_order::InvalidHandleEvent>) {
                    root(event.target.incarnation);
                } else {
                    if (event.definition) root(event.definition->handle.incarnation);
                    if constexpr (std::is_same_v<Event, native_order::ReservationReducedEvent>
                                  || std::is_same_v<Event, native_order::DeferredGroupAdjustmentEvent>)
                        root(event.recipient.incarnation);
                }
            }, command);
            return false;
        });
    }
    // Multiplicity can fall while the distinct sets stay equal. Report that
    // capacity debt before canonicalization so it can invalidate the gate.
    const bool excess_capacity = retirement_capacity_excessive(inputs.roots)
        || retirement_capacity_excessive(inputs.askable)
        || retirement_capacity_excessive(inputs.groups)
        || retirement_capacity_excessive(inputs.bar_numbers)
        || retirement_capacity_excessive(inputs.marks);
    const bool compact = !retirement_gate_.certified;
    canonical_retirement_set(inputs.roots, compact);
    canonical_retirement_set(inputs.askable, compact);
    canonical_retirement_set(inputs.groups, compact);
    canonical_retirement_set(inputs.bar_numbers, compact);
    canonical_retirement_set(inputs.marks, compact);
    return excess_capacity;
}

void PineExecutionAdapter::observe_retirement_expiry(
        const PlacementSnapshot& value, std::int64_t interval) noexcept {
    auto& gate = retirement_gate_;
    const bool close_age = value.family == PineOrderFamily::Close && value.immediately;
    const bool stop_age = value.opening && value.family == PineOrderFamily::Entry
        && value.projection_position_side == static_cast<std::int32_t>(PositionSide::FLAT)
        && finite_positive(value.exit_levels.stop) && !finite_positive(value.exit_levels.limit);
    if ((close_age || stop_age) && value.projection_created_bar >= interval)
        gate.interval_expiry = std::min(gate.interval_expiry,
            static_cast<std::int64_t>(value.projection_created_bar) + 1);
    if ((value.family == PineOrderFamily::Entry || value.family == PineOrderFamily::Order)
        && value.placement_script_open_ms >= last_broker_open_ms_)
        gate.broker_expiry = std::min(gate.broker_expiry, value.placement_script_open_ms);
}

void PineExecutionAdapter::finish_retirement_phases() {
    const std::size_t base = detail::run_consumer(require_host()).closed_trade_prefix().base;
    if (exit_phase_final_ < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase fold precedes the sealed prefix");
    for (; exit_phase_final_ < base + trade_exit_phase_.size(); ++exit_phase_final_)
        exit_phase_digest_ = fold_exit_phase(exit_phase_digest_,
                                             trade_exit_phase_.at(exit_phase_final_ - base));
    detail::run_consumer(require_host()).finish_exit_phase_restart();
}

void PineExecutionAdapter::erase_retired_rows(const NativeDecisionContext& context) {
    auto& gate = retirement_gate_;
    if (detail::retain_retired_rows() || !bound_consumer()
        || placement_.size() <= live_handles_.size()) {
        gate = {};
        sweep_retired_rows(context, retirement_work_);
        return;
    }
    const bool excess_capacity = capture_retirement_inputs(gate.current);
    const auto interval = static_cast<std::int64_t>(context.coordinate.interval_index);
    const auto cycle = NativeExecutionConsumer::last_opened_cycle(require_host());
    const bool unchanged = gate.certified && gate.cycle == cycle
        && interval >= gate.interval && interval < gate.interval_expiry
        && last_broker_open_ms_ >= gate.broker_open && last_broker_open_ms_ <= gate.broker_expiry
        && gate.current == gate.saved;
    if (unchanged && !excess_capacity) {
#ifndef NDEBUG
        // Use the original reader on these very inputs, including its phase
        // publication. Only retirement state must remain unchanged.
        const auto count = placement_.size();
        const auto erased = placement_.erased_rows();
        const auto digest = placement_.erased_digest();
        const auto before = retirement_validation_state();
        RetirementWork validation;
        sweep_retired_rows(context, validation);
        assert(placement_.size() == count && placement_.erased_rows() == erased
            && placement_.erased_digest() == digest
            && "unchanged retirement sweep erased a placement");
        assert(retired_row_scratch_.doomed.empty()
            && "unchanged retirement sweep found an erasable placement");
        assert(retirement_validation_state() == before
            && "unchanged retirement sweep changed placement, pin or cohort state");
        retirement_work_.validation_sweeps += validation.placement_sweeps;
        retirement_work_.validation_row_visits += validation.row_visits;
#else
        finish_retirement_phases();
#endif
        return;
    }
    gate.certified = false;
    std::swap(gate.saved, gate.current);
    // Saved inputs are only compared, so only their distinct values need
    // space. The refill buffer is compacted at its raw size during capture.
    compact_retirement_set(gate.saved.roots);
    compact_retirement_set(gate.saved.askable);
    compact_retirement_set(gate.saved.groups);
    compact_retirement_set(gate.saved.bar_numbers);
    compact_retirement_set(gate.saved.marks);
    gate.interval_expiry = gate.broker_expiry = std::numeric_limits<std::int64_t>::max();
    const auto erased = placement_.erased_rows();
    sweep_retired_rows(context, retirement_work_);
    // Refresh both buffers even after a removal, releasing obsolete capacity
    // while uncertified and warming the next refill before certification.
    capture_retirement_inputs(gate.current);
    // A removal can expose a new representative. Do not certify its result
    // until a later original sweep has proved there is no more work.
    if (placement_.erased_rows() != erased || !retired_row_scratch_.doomed.empty()) return;
    if (!(gate.current == gate.saved)) return;
    gate.cycle = cycle;
    gate.interval = interval;
    gate.broker_open = last_broker_open_ms_;
    gate.certified = true;
}

#ifndef NDEBUG
std::array<std::uint64_t, 3> PineExecutionAdapter::retirement_validation_state() const {
    // Bounded workspace: stream the same objects before and after, including
    // object bytes, owned names and lifecycle payloads. No historical copy.
    BrokerStateHashSink placements;
    placements.u(placement_.size());
    placements.u(placement_.high_water());
    placements.u(placement_.erased_rows());
    placements.u(placement_.erased_digest());
    placement_.visit_rows([&](std::uint64_t incarnation, const PlacementSnapshot& row) {
        placements.u(incarnation);
        placements.bytes(&row, sizeof(row));
        placements.s(row.source_id); placements.s(row.from_entry);
        placements.s(row.comment); placements.s(row.oca_name); placements.s(row.close_first_id);
        row.legs.visit(placements);
        return false;
    });
    std::uint64_t pins = 0, cohorts = 0;
    for (const auto& entry : bracket_families_) {
        BrokerStateHashSink row;
        row.u(entry.first); row.u(entry.second.settled_count()); row.u(entry.second.settled_digest());
        for (const auto& handle : entry.second.working_tail()) row.u(handle.incarnation);
        for (const auto& fact : entry.second.consumed_facts()) { row.u(fact.first); row.u(fact.second); }
        pins ^= row.h;
    }
    for (const auto mark : market_pyramid_adds_) {
        BrokerStateHashSink row;
        row.u(mark);
        pins ^= row.h;
    }
    BrokerStateHashSink witnesses;
    const auto& sweep = retired_row_scratch_;
    for (const auto* names : {&sweep.roots, &sweep.askable_origins,
                             &sweep.candidate_names, &sweep.first_reissues, &sweep.released}) {
        witnesses.u(names->size());
        for (const auto value : *names) witnesses.u(value);
    }
    witnesses.u(sweep.origin_pins.size());
    for (const auto* pin : sweep.origin_pins)
        witnesses.u(reinterpret_cast<std::uintptr_t>(pin));
    for (const auto* memo : {&sweep.unsuperseded, &sweep.reissues}) {
        witnesses.u(memo->size());
        for (const auto& value : *memo) { witnesses.u(value.first); witnesses.u(value.second); }
    }
    witnesses.u(sweep.reissue_high_water); witnesses.i(sweep.reissue_cycle);
    pins ^= witnesses.h;
    for (const auto& entry : cohorts_by_id_.resident_rows()) {
        const auto& facts = entry.second;
        BrokerStateHashSink row;
        row.s(entry.first); row.u(facts.handle.value); row.i(facts.cycle);
        row.u(facts.origins.base()); row.u(facts.origins.size()); row.u(facts.origins.digest());
        row.u(facts.origins.members().size());
        if (!facts.origins.members().empty()) row.u(facts.origins.members().front().incarnation);
        row.u(facts.erased_opening_sides);
        for (const auto& opening : facts.opened) row.u(opening.incarnation);
        std::uint64_t units = 0;
        for (const auto& value : facts.live_units_by_origin) {
            BrokerStateHashSink unit;
            unit.u(value.first); unit.d(value.second);
            units ^= unit.h;
        }
        row.u(units);
        cohorts ^= row.h;
    }
    BrokerStateHashSink summary;
    summary.u(cohorts_by_id_.size()); summary.u(cohorts);
    summary.u(settled_bracket_digest_); summary.u(settled_bracket_families_.size());
    summary.b(retired_row_scratch_.origin_fronts_pinned);
    return {placements.h, pins, summary.h};
}
#endif
} // namespace pineforge::source

#include "pine_adapter_probe.hpp"

namespace pineforge::source::detail {

CohortExposureFold fold_cohort_exposure(
        const OriginRoster& origins,
        const std::unordered_map<std::uint64_t, double>& live_units_by_origin) noexcept {
    if (live_units_by_origin.empty() || origins.members().empty()) return {0.0, 0, 0};
    std::uint64_t steps = 0;
    std::uint8_t path = 1;
    if (origins.members().size() > 4 * live_units_by_origin.size() + 16) {
        // Positions are disjoint across incarnations and ascending within
        // each row. Sorting all occurrences restores the roster's order.
        struct Term { std::size_t position; double units; };
        Term buf[kCohortFoldStack];
        std::size_t n = 0;
        std::size_t mapped = 0;
        bool abandoned = false;
        for (const auto& unit : live_units_by_origin) {
            ++steps;
            const auto* positions = origins.positions_of(unit.first);
            if (!positions) continue;
            for (const auto position : *positions) {
                ++steps;
                ++mapped;
                if (n == kCohortFoldStack) {
                    abandoned = true;
                    continue;
                }
                buf[n++] = {position, unit.second};
            }
        }
        if (!abandoned) {
            std::sort(buf, buf + n, [](const Term& a, const Term& b) noexcept {
                return a.position < b.position;
            });
            // Deterministic sort charge: P * ceil(log2 P), zero for P <= 1.
            std::uint64_t levels = 0;
            for (auto remaining = n > 0 ? n - 1 : 0; remaining; remaining >>= 1)
                ++levels;
            steps += static_cast<std::uint64_t>(n) * levels;
            double total = 0.0;
            for (std::size_t i = 0; i < n; ++i) {
                ++steps;
                const double units = buf[i].units;
                if (std::isfinite(units) && units > 0.0) total += units;
            }
            return {std::isfinite(total) && total > 0.0 ? total : 0.0, steps, 2};
        }
        // The partial stack gather is discarded. Comparing this charge with
        // M keeps either overflow completion bounded by the frozen selector.
        const auto mapped_count = static_cast<std::uint64_t>(mapped);
        const auto row_count =
            static_cast<std::uint64_t>(live_units_by_origin.size());
        // The selector has P + 1 passes. Each pass can inspect all R rows
        // and all P positions, including positions in exhausted rows.
        const auto charge_max = std::numeric_limits<std::uint64_t>::max();
        const auto charge_add = [charge_max](std::uint64_t left,
                                             std::uint64_t right) noexcept {
            return right > charge_max - left ? charge_max : left + right;
        };
        const auto charge_mul = [charge_max](std::uint64_t left,
                                             std::uint64_t right) noexcept {
            return left != 0 && right > charge_max / left
                ? charge_max : left * right;
        };
        const auto pass_count = mapped_count == charge_max
            ? charge_max : mapped_count + 1;
        const auto selector_charge =
            charge_mul(pass_count, charge_add(row_count, mapped_count));
        path = 3;
        if (static_cast<std::uint64_t>(origins.members().size()) >= selector_charge) {
            // Frozen selector, kept term-for-term so its acceptance-ordered
            // floating-point additions remain the old fold's additions.
            double total = 0.0;
            bool have_previous = false;
            std::size_t previous = 0;
            for (;;) {
                bool have_next = false;
                std::size_t next = 0;
                double units = 0.0;
                for (const auto& unit : live_units_by_origin) {
                    ++steps;
                    const auto* positions = origins.positions_of(unit.first);
                    if (!positions) continue;
                    for (const auto position : *positions) {
                        ++steps;
                        if (have_previous && position <= previous) continue;
                        if (!have_next || position < next) {
                            have_next = true;
                            next = position;
                            units = unit.second;
                        }
                        break;
                    }
                }
                if (!have_next) break;
                if (std::isfinite(units) && units > 0.0) total += units;
                have_previous = true;
                previous = next;
            }
            return {std::isfinite(total) && total > 0.0 ? total : 0.0, steps, path};
        }
    }
    double total = 0.0;
    for (const auto& origin : origins) {
        ++steps;
        const auto unit = live_units_by_origin.find(origin.incarnation);
        if (unit == live_units_by_origin.end()) continue;
        const double units = unit->second;
        if (std::isfinite(units) && units > 0.0) total += units;
    }
    return {std::isfinite(total) && total > 0.0 ? total : 0.0, steps, path};
}

#ifdef PINEFORGE_COHORT_EXPOSURE_FIXTURES
void verify_cohort_exposure(
        const OriginRoster& origins,
        const std::unordered_map<std::uint64_t, double>& live_units_by_origin,
        double actual) noexcept {
    // Frozen selector: deliberately independent of the production fold.
    double total = 0.0;
    // `live_units_by_origin` is a lookup table.  Quantities must follow the
    // cohort's deterministic source insertion order, never its hash buckets.
    // Only roster positions whose incarnation has a unit row can contribute:
    // step through just those, ascending, rather than the id's whole entry
    // history. Allocation-free (the pending-order readback calls this).
    bool have_previous = false;
    std::size_t previous = 0;
    for (;;) {
        bool have_next = false;
        std::size_t next = 0;
        double units = 0.0;
        for (const auto& unit : live_units_by_origin) {
            const auto* positions = origins.positions_of(unit.first);
            if (!positions) continue;
            for (const auto position : *positions) {
                if (have_previous && position <= previous) continue;
                if (!have_next || position < next) {
                    have_next = true;
                    next = position;
                    units = unit.second;
                }
                break;
            }
        }
        if (!have_next) break;
        if (std::isfinite(units) && units > 0.0) total += units;
        have_previous = true;
        previous = next;
    }
    const double expected = std::isfinite(total) && total > 0.0 ? total : 0.0;
    if (std::memcmp(&actual, &expected, sizeof expected) != 0) std::abort();
}
#endif

LookupIndexCounts probe_lookup_index(const NativeHostCache* cache) noexcept {
    if (cache == nullptr || typeid(*cache) != typeid(AdapterLookupIndex)) return {};
    const auto& index = static_cast<const AdapterLookupIndex&>(*cache);
    LookupIndexCounts counts{true, index.cohort_sides.size(), index.unbound.size()};
    std::size_t kind = 0;
    for (const auto& by_origin : index.legs_by_origin) {
        counts.legs_by_origin_keys[kind] = by_origin.size();
        for (const auto& row : by_origin)
            counts.legs_by_origin_ids[kind] += row.second.size();
        ++kind;
    }
    counts.immediate_closes_keys = index.immediate_closes_by_bar.size();
    for (const auto& row : index.immediate_closes_by_bar)
        counts.immediate_closes_ids += row.second.size();
    return counts;
}

} // namespace pineforge::source::detail

namespace pineforge::source {

// Storage policy and work counters are derived observers, outside broker
// state. Keep these bodies after the adapter's cited implementation regions.
void PlacementTable::reset_storage_work() noexcept {
    old_only_ = false;
    placement_work_ = 0;
    lookup_work_ = 0;
    removal_work_ = 0;
}

void PlacementTable::grow_window(std::size_t index) {
    placement_work_ += static_cast<std::uint64_t>(index + 1U - window_.size());
    window_.resize(index + 1U);
}

void PlacementTable::place_old(std::uint64_t incarnation,
                               std::unique_ptr<PlacementSnapshot> node) {
    // Monotone incarnations append; an earlier incarnation still uses the
    // same sorted representation and shifts only the rows above it.
    const auto at = old_.empty() || incarnation > old_.back().first
        ? old_.end()
        : std::lower_bound(old_.begin(), old_.end(), incarnation,
            [this](const auto& entry, std::uint64_t key) {
                ++lookup_work_;
                return entry.first < key;
            });
    placement_work_ += static_cast<std::uint64_t>(old_.end() - at) + 1U;
    old_.emplace(at, incarnation, std::move(node));
}

bool PlacementTable::compact_old() noexcept {
    if (!old_only_) return false;
    if (old_.empty()) {
        old_only_ = false;
        base_ = high_water_ + 1U;
    }
    return true;
}


namespace {

void throw_timeframe_refusal(const NativeRunSpec& spec,
                             NativeRunSpecValidation validation) {
    using E = NativeRunSpecError;
    using F = NativeRunSpecField;
    using P = native_calendar::TimeframePairing;
    const bool intrabar_failure = validation.error == E::InvalidIntrabarPath
        && validation.field == F::IntrabarTimeframe;
    const bool pairing_failure = validation.error == E::IncompatibleTimeframes
        && (validation.field == F::ScriptTimeframe
            || validation.field == F::IntrabarTimeframe);
    if (!intrabar_failure && !pairing_failure) return;

    const auto* lower = spec.intrabar.lower();
    if (intrabar_failure && lower == nullptr) return;
    const auto script = native_calendar::parse_timeframe(spec.script_tf);
    if (!script) return;
    const std::string& source_tf = intrabar_failure ? lower->tf : spec.input_tf;
    const auto source = native_calendar::parse_timeframe(source_tf);
    if (!source) return;
    const char* reason = nullptr;
    std::string rule;
    // Describe the validator's own calendar pairing, including calendar
    // counts and second/minute pairs, without changing its admission.
    switch (native_calendar::compatibility(*source, *script).pairing) {
    case P::ScriptFiner:
        reason = intrabar_failure ? "script_finer_than_intrabar" : "script_finer_than_input";
        rule = "script timeframe '" + spec.script_tf + "' is finer than "
            + (intrabar_failure ? "intrabar" : "input") + " timeframe '" + source_tf + "'";
        break;
    case P::IndivisibleFixed:
        reason = intrabar_failure ? "intrabar_not_divisible" : "not_divisible";
        rule = spec.script_tf + " is not a multiple of " + source_tf;
        break;
    default:
        return;
    }

    RunFailureArgs args{
        {"option", validation.field == F::IntrabarTimeframe
            ? "intrabar_timeframe" : "script_timeframe"},
        {"input_tf", spec.input_tf}, {"script_tf", spec.script_tf}, {"reason", reason}};
    std::string text = "input timeframe '" + spec.input_tf
        + "' cannot build script timeframe '" + spec.script_tf + "'";
    if (lower != nullptr) {
        args.emplace_back("intrabar_tf", lower->tf);
        text += " using intrabar timeframe '" + lower->tf + "'";
    }
    text += " (" + rule + "); pass bars whose timeframe divides the script timeframe '"
        + spec.script_tf + "'";
    text += script->unit() == native_calendar::TimeframeUnit::Second
        ? ", for example 1-second bars." : ", for example 1-minute bars.";
    throw coded<std::logic_error>(RunFailureCode::run_options_rejected, args, text);
}

template<class Visit>
void visit_bound_openings(const native_order::BindOpenings& owner, const Visit& visit) {
    const auto* external = owner.external_openings.get();
    const auto count = native_order::opening_count(owner.openings, external);
    for (std::uint64_t i = 0; i < count; ++i) {
        native_order::RequestHandle member;
        detail::exit_scratch_check(native_order::opening_at(owner.openings, external, i, member));
        visit(member.incarnation);
    }
}

} // namespace

} // namespace pineforge::source

namespace pineforge::compat::pine {

std::int64_t IntradayCap::exchange_day_key(std::int64_t timestamp_ms, const std::string& timezone) {
    const auto seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    if (source::utc_day_zone(timezone)) {
        const auto secs = static_cast<std::int64_t>(seconds);
        return secs / 86400 - (secs % 86400 < 0);
    }
    // Several risk checks use the same bar open. Reuse that second's date
    // without extending it across an offset change or a midnight boundary.
    const std::string_view zone(timezone);
    thread_local std::array<char, 64> zone_bytes{};
    thread_local std::string_view previous_zone;
    thread_local std::optional<std::pair<std::time_t, std::int64_t>> previous_day;
    if (previous_day && previous_day->first == seconds && previous_zone == zone)
        return previous_day->second;

    std::tm fields{};
    const auto converted = source::libc_day_fields(timezone, false, seconds, fields);
    if (converted == source::DayFields::Unavailable) return std::numeric_limits<std::int64_t>::min();
    const auto day = native_calendar::native_civil_days(fields.tm_year + 1900, fields.tm_mon + 1,
                                                       fields.tm_mday);
    if (converted == source::DayFields::Local && zone.size() <= zone_bytes.size()) {
        if (previous_zone != zone) {
            std::copy(zone.begin(), zone.end(), zone_bytes.begin());
            previous_zone = {zone_bytes.data(), zone.size()};
        }
        previous_day.emplace(seconds, day);
    }
    return day;
}

} // namespace pineforge::compat::pine
