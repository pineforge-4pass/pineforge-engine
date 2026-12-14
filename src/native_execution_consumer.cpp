#include "native_execution_consumer.hpp"
#include "native_feed_period.hpp"
#include "canonical_json.hpp"
#include "native_issued_range_state.hpp"
#include "engine_internal.hpp"
#include "engine_value_invalid.hpp"
#include "engine_settlement_stage.hpp"
#include "native_matching.hpp"
#include "selected_report_view.hpp"
#include "selected_capture_latches.hpp"
#include "presentation_capture_window.hpp"
#include "report_sink_writer.hpp"
#include "run_abort.hpp"
#include <pineforge/execution_close_scope.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/timeframe.hpp>
#include <pineforge/detail/scratch_defaults.hpp>
#include "report_scratch.hpp"
#include "command_scratch_production.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cassert> // assert
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include "native_cohort_target_work.hpp"
#include "native_opening_membership.hpp"
namespace pineforge {
inline namespace engine_script_run_v20 {
namespace {
static_assert(sizeof(NativeCoordinate) == 80
              && offsetof(NativeCoordinate, completion) == 74
              && offsetof(NativeCoordinate, distribution_point) == 75);
static_assert(sizeof(NativeDecisionContext) == 232
              && offsetof(NativeDecisionContext, coordinate) == 0
              && offsetof(NativeDecisionContext, decision_floor_ms) == 80
              && offsetof(NativeDecisionContext, driver_statistics) == 200);

template<class T>
void reserve_next(std::vector<T>& values) {
    if (values.size() == values.max_size())
        throw std::length_error("native observation capacity exhausted");
    if (values.size() < values.capacity()) return;
    const auto grown = values.capacity() > values.max_size() / 2
        ? values.max_size() : std::max<std::size_t>(1, values.capacity() * 2);
    values.reserve(grown);
}

// FNV-1a's prime and its powers p^k for k in [0, 8]. A zero byte leaves the
// accumulator untouched under the XOR (h ^ 0 == h), so a run of k zero bytes
// is exactly one multiplication by p^k: the same digest, folded with fewer
// dependent multiplies.
constexpr uint64_t kFnvPrime = 1099511628211ULL;

constexpr uint64_t fnv_power(unsigned exponent) noexcept {
    uint64_t value = 1;
    for (unsigned step = 0; step < exponent; ++step) value *= kFnvPrime;
    return value;
}

constexpr uint64_t kFnvPowers[9] = {
    fnv_power(0), fnv_power(1), fnv_power(2), fnv_power(3), fnv_power(4),
    fnv_power(5), fnv_power(6), fnv_power(7), fnv_power(8),
};

// A little-endian host can read an eight-byte field's object representation
// out of the value itself, which is what lets the zero runs collapse without
// touching memory. Anywhere else every fold goes through bytes() unchanged.
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) \
    && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define PINEFORGE_FNV_SCALAR_FOLD 1
#endif

// FNV-1a 64 over the canonical bytes of each value: the run-spec digest's fold
// (native_run_spec_digest, the portable spec identity). The continuation no
// longer folds through it since v19 (StateFold below).
struct Fnv {
    uint64_t h = 1469598103934665603ULL;
    // Native run generations (`RunIdentity::run_number`, the consumed
    // high-water) are anti-stale counters that advance on every begin of a
    // reused host.  The continuation digest folds them relative to the run
    // it describes so a reused host's Nth run and a fresh host's first run
    // share one continuation identity while a leaked prior-generation handle
    // or event still folds a non-zero distance (A41(1)).
    uint64_t run_base = 0;
    void bytes(const void* p, size_t n) noexcept {
        const auto* c = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= c[i]; h *= kFnvPrime; }
    }
    // The eight object bytes of a scalar field, folded as bytes() would fold
    // them: byte zero first, every zero byte a bare multiplication. The runs
    // of zero bytes the kernel's encodings are full of -- the high bytes of
    // ordinals, enum words, millisecond stamps and sizes, the low mantissa
    // bytes of a round double -- collapse into one multiplication by
    // kFnvPowers[run] each, because XOR with zero is the identity and the
    // multiplications are associative. 62 % of the 94.1 MB a 43k-bar replay
    // folds are such zero bytes (lane E24).
    void scalar(uint64_t bits) noexcept {
#ifdef PINEFORGE_FNV_SCALAR_FOLD
        if (bits == 0) { h *= kFnvPowers[8]; return; }
        unsigned folded = static_cast<unsigned>(__builtin_ctzll(bits)) / 8u;
        if (folded != 0) { h *= kFnvPowers[folded]; bits >>= 8u * folded; }
        while (bits != 0) {
            h = (h ^ static_cast<unsigned char>(bits)) * kFnvPrime;
            bits >>= 8u;
            ++folded;
        }
        if (folded != 8) h *= kFnvPowers[8 - folded];
#else
        bytes(&bits, sizeof bits);
#endif
    }
    void u(uint64_t v) noexcept { scalar(v); }
    void i(int64_t v) noexcept {
        uint64_t bits = 0; std::memcpy(&bits, &v, sizeof bits); scalar(bits);
    }
    // Exact attempted IEEE-754 bits. Does not canonicalize NaN payloads or
    // signed zero; rejected request quantities keep their original encoding.
    void d(double v) noexcept {
        uint64_t bits = 0; std::memcpy(&bits, &v, sizeof bits); scalar(bits);
    }
    void b(bool v) noexcept { h = (h ^ (v ? 1ULL : 0ULL)) * kFnvPrime; }
    void s(const std::string& v) noexcept { u(v.size()); bytes(v.data(), v.size()); }
};

// The v19 continuation's fold (native-consumer/v9, the v19 live-state hash change): one
// multiply-xorshift per 64-bit word, in fold order, where Fnv above takes one
// multiply per byte (the word-at-a-time scalar fold). A scalar is one word; a
// string is its length, then its bytes eight at a time, the last word
// zero-padded. Every step is a bijection of the accumulator for a fixed word,
// and of the word for a fixed accumulator, so two folds of one length that
// differ in a single word never collide. WordSink spells every value as
// words; StateFold mixes them.
template <class Sink>
struct WordSink {
    void bytes(const void* p, size_t n) noexcept {
        const auto* c = static_cast<const unsigned char*>(p);
        size_t at = 0;
        for (; at + sizeof(uint64_t) <= n; at += sizeof(uint64_t)) {
            uint64_t w = 0;
            std::memcpy(&w, c + at, sizeof w);
            sink().word(w);
        }
        if (at < n) {
            uint64_t w = 0;
            std::memcpy(&w, c + at, n - at);
            sink().word(w);
        }
    }
    void u(uint64_t v) noexcept { sink().word(v); }
    void i(int64_t v) noexcept {
        uint64_t bits = 0; std::memcpy(&bits, &v, sizeof bits); sink().word(bits);
    }
    // Exact attempted IEEE-754 bits, as Fnv::d.
    void d(double v) noexcept {
        uint64_t bits = 0; std::memcpy(&bits, &v, sizeof bits); sink().word(bits);
    }
    void b(bool v) noexcept { sink().word(v ? 1U : 0U); }
    void s(const std::string& v) noexcept { u(v.size()); bytes(v.data(), v.size()); }
    void s(const char* value) noexcept {
        const std::size_t size = std::strlen(value);
        u(size); bytes(value, size);
    }

private:
    Sink& sink() noexcept { return static_cast<Sink&>(*this); }
};

constexpr uint64_t kStateFoldSeed = 1469598103934665603ULL;

struct StateFold : WordSink<StateFold> {
    uint64_t h = kStateFoldSeed;
    // As Fnv's: run generations fold relative to the run the digest describes.
    uint64_t run_base = 0;
    void word(uint64_t w) noexcept {
        h ^= w;
        h *= 0x9E3779B97F4A7C15ULL;
        h ^= h >> 32;
    }
};

template <class F>
void hash_coordinate(F& f, const NativeCoordinate& c) noexcept;
template <class F>
void hash_birth(F& f, const native_order::Birth& birth) noexcept;
template <class F>
void hash_optional_handle(F& f, const std::optional<native_order::RequestHandle>& handle) noexcept;

// L8 price grid. Generic hosts opt in through the run spec; the kernel
// otherwise keeps price_tick a pure slippage multiplier, so a spec that
// leaves price_grid at None books exactly the prices it books today.
bool price_grid_on(const NativeRunSpec& spec) noexcept {
    return spec.price_grid != NativePriceGrid::None;
}

// The pre-slippage fill basis. Directional rounds toward the region a resting
// order needs: a limit toward its own favorable side, a stop or a market fill
// toward the adverse one.
double grid_fill_basis(const NativeRunSpec& spec, double price, double tick, bool buy,
                       bool limit_governed) noexcept {
    if (!price_grid_on(spec)) return price;
    if (spec.grid_rounding == NativeGridRounding::Directional) {
        return native_matching::grid_round_directional(
            price, tick, limit_governed ? !buy : buy);
    }
    return native_matching::grid_round_half_up(price, tick);
}

// Limit-or-better survives the grid: the protection cap moves to the tick on
// the order's own side, never past its level. A level that already is a
// ladder point is its own cap (grid_round_directional is a fixed point there,
// R7): the half-up basis spells that point as k * tick, one ULP past a
// decimal literal, and the cap clamps it back onto the level instead of
// booking a fill the terms check below then refuses.
double grid_limit_cap(const NativeRunSpec& spec, double level, double tick, bool buy) noexcept {
    if (!price_grid_on(spec)) return level;
    return native_matching::grid_round_directional(level, tick, !buy);
}

// Only the second mode tests triggers against the quantized path; an
// inactive threshold is the matcher's existing raw-level arithmetic.
native_matching::GridThreshold grid_threshold(const NativeRunSpec& spec) noexcept {
    native_matching::GridThreshold grid;
    if (spec.price_grid != NativePriceGrid::QuantizeFillsAndTriggers) return grid;
    grid.tick = spec.price_tick;
    grid.half_up = spec.grid_rounding == NativeGridRounding::HalfUp;
    return grid;
}

// The same facts for the core's activation re-validation (L8b): the matcher
// tests a trigger on this ladder, so the core must judge the reached print on
// it too. Inactive (the raw rule) in every mode but the second.
native_order::ActivationGrid activation_grid(const NativeRunSpec& spec) noexcept {
    const auto threshold = grid_threshold(spec);
    native_order::ActivationGrid grid;
    grid.price_tick = threshold.tick;
    grid.half_up = threshold.half_up;
    // The declared ladder is a separate fact from the quantization mode: a
    // trailing stop spelled a whole number of ticks from a best on it names
    // that ladder point under every mode (the integer-tick trailing stop).
    grid.ladder_tick = spec.price_tick;
    return grid;
}

// L5 calculation timing. A spec that leaves both the trigger and the
// open-bar view at their defaults is exactly the pre-lane surface: no
// recalculation is driven, no bar is masked, and nothing of this block is
// folded into the continuation digest.
bool calc_timing_on(const NativeRunSpec& spec) noexcept {
    return spec.calculation != NativeCalculationTrigger::BarClose
        || spec.open_bar_view != NativeOpenBarView::Complete;
}

// `cached`, when given, carries the three bar-array digests this fold takes,
// already taken of this same spec (NativeExecutionConsumer::spec_bar_digests).
// The three local digests below answer them instead of re-walking the arrays,
// so the fold itself is written, and folds, exactly as without a cache.
template <class F>
void hash_spec(F& f, const NativeRunSpec& spec,
               const NativeExecutionConsumer::SpecBarDigests* cached = nullptr) noexcept {
    const auto native_intrabar_path_digest = [cached](const IntrabarPath& path) noexcept {
        return cached ? cached->intrabar : pineforge::native_intrabar_path_digest(path);
    };
    const auto native_timeframe_subscriptions_digest =
        [cached](const std::vector<NativeTimeframeSubscription>& series) noexcept {
            return cached ? cached->subscriptions
                          : pineforge::native_timeframe_subscriptions_digest(series);
        };
    const auto native_auxiliary_feed_digest =
        [cached](const NativeAuxiliaryFeed& feed) noexcept {
            return cached ? cached->auxiliary : pineforge::native_auxiliary_feed_digest(feed);
        };
    const auto native_instrument_feeds_digest =
        [cached](const std::vector<NativeInstrumentFeed>& feeds) noexcept {
            return cached ? cached->instruments
                          : pineforge::native_instrument_feeds_digest(feeds);
        };
    f.s(spec.identity.session_key); f.u(spec.identity.run_number - f.run_base);
    f.s(spec.input_tf); f.s(spec.script_tf);
    f.b(spec.timeframe_undetected);
    f.u(static_cast<uint64_t>(spec.slot_label_policy));
    f.u(static_cast<uint64_t>(spec.legacy_tolerance));
    f.u(static_cast<uint64_t>(spec.path_order));
    f.s(spec.ticker); f.s(spec.tickerid); f.s(spec.type);
    f.s(spec.currency); f.s(spec.basecurrency); f.s(spec.description); f.s(spec.volumetype);
    f.s(spec.timezone); f.s(spec.session); f.s(spec.chart_timezone);
    f.d(spec.initial_capital); f.d(spec.point_value); f.d(spec.account_fx); f.d(spec.price_tick);
    f.u(spec.slippage_ticks); f.u(static_cast<uint64_t>(spec.fee_kind)); f.d(spec.fee_value);
    f.b(spec.quantity_grid.has_value()); if (spec.quantity_grid) f.d(*spec.quantity_grid);
    f.u(static_cast<uint64_t>(spec.close_execution));
    f.u(static_cast<uint64_t>(spec.abort_reporting));
    f.b(spec.max_abs_units.has_value()); if (spec.max_abs_units) f.d(*spec.max_abs_units);
    f.b(spec.max_open_lots.has_value()); if (spec.max_open_lots) f.u(*spec.max_open_lots);
    f.u(static_cast<uint64_t>(spec.allowed_open_directions));
    f.b(spec.initial_margin_fraction.has_value());
    if (spec.initial_margin_fraction) f.d(*spec.initial_margin_fraction);
    f.u(native_intrabar_path_digest(spec.intrabar));
    // Report recording folds only when the consumer records of its own
    // initiative: a spec that leaves the kernel out of its report keeps the
    // continuation identity it had before the policy existed (same
    // conditional shape as the precommit digest below).  A host-marked report
    // (KernelRecordedAtHostMarks) is the same case: the consumer decides
    // nothing and does nothing between two points of the run, so it folds
    // nothing, exactly as HostRecorded folds nothing.
    if (spec.report_policy == NativeReportPolicy::KernelRecorded) {
        f.u(static_cast<uint64_t>(spec.report_policy));
        f.b(spec.report_open_position_at_end);
    }
    // A38/L8: the price grid is folded only where a host actually opted in.
    // A defaulted grid folds nothing, so every established continuation hash
    // survives this spec extension unchanged.
    if (price_grid_on(spec)) {
        f.u(static_cast<uint64_t>(spec.price_grid));
        f.u(static_cast<uint64_t>(spec.grid_rounding));
    }
    // Declared higher-timeframe series fold only when there are any, so a
    // spec that declares none keeps its pre-subscription continuation
    // identity byte for byte (the precommit_digest_ precedent).
    if (!spec.subscriptions.empty()) {
        f.u(native_timeframe_subscriptions_digest(spec.subscriptions));
    }
    // The auxiliary finer feed folds only where a host declared one, so a
    // spec that declares none keeps its pre-feed continuation identity.
    if (spec.auxiliary_feed) {
        f.u(native_auxiliary_feed_digest(*spec.auxiliary_feed));
    }
    // XSYM-D: other instruments' feeds fold only where a host installed one,
    // so every spec that installs none keeps its digest; a tag word first, so
    // the digest's bits can never read as another optional fold's word.
    if (!spec.instrument_feeds.empty()) {
        f.u(0x5853594d46454544ULL);  // "XSYMFEED"
        f.u(native_instrument_feeds_digest(spec.instrument_feeds));
    }
    // L4: the generic margin model folds only where a host declared one. An
    // absent model folds nothing, so every continuation hash established
    // before it existed survives this spec extension unchanged.
    if (spec.margin) {
        f.u(native_margin_model_digest(*spec.margin));
    }
    // L9: the generic risk limits fold only where a host declared them. An
    // absent block folds nothing, so every continuation hash established
    // before it existed survives this spec extension unchanged.
    if (spec.risk) {
        f.u(native_risk_limits_digest(*spec.risk));
    }
    // L5: the calculation cadence folds only where a host actually moved it
    // off BarClose/Complete. A defaulted cadence folds nothing, including its
    // inert recalculation bound, so every established continuation hash
    // survives this spec extension unchanged.
    if (calc_timing_on(spec)) {
        f.u(static_cast<uint64_t>(spec.calculation));
        f.u(spec.max_recalculations_per_point);
        f.u(static_cast<uint64_t>(spec.open_bar_view));
    }
    // V19-B: event retention folds only where a host moved it off the
    // Window default, so every spec that leaves it keeps its digest.
    if (spec.event_retention != NativeEventRetention::Window) {
        f.u(static_cast<uint64_t>(spec.event_retention));
    }
    // K-ULP4: the quantity tolerance folds only where a host declared one, so
    // every spec that declares none keeps its digest; a tag word first, so the
    // value's bits can never read as another optional fold's word.
    if (spec.quantity_tolerance) {
        f.u(0x4b554c5034544f4cULL);  // "KULP4TOL"
        f.d(*spec.quantity_tolerance);
    }
    // Limit fill penetration folds only when nonzero, so every spec at the
    // default 0 keeps its digest; a tag word first keeps it distinct from
    // every other optional fold.
    if (spec.limit_fill_penetration_ticks != 0u) {
        f.u(0x4c494d495450454eULL);  // "LIMITPEN"
        f.u(spec.limit_fill_penetration_ticks);
    }
    if (spec.exact_waypoint_execution) f.u(0x574159504f494e54ULL);  // "WAYPOINT"
}

template <class F>
void hash_handle(F& f, const native_order::RequestHandle& handle) noexcept {
    f.s(handle.run.session_key);
    f.u(handle.run.run_number - f.run_base);
    f.u(handle.incarnation);
}

template <class F>
void hash_cohort_handle(F& f, native_order::CohortHandle handle) noexcept {
    f.u(handle.value);
}

template <class F>
void hash_event_id(F& f, const native_order::EventId& id) noexcept {
    f.s(id.run.session_key);
    f.u(id.run.run_number - f.run_base);
    f.u(id.ordinal);
}

template <class F>
void hash_cursor(F& f, const native_order::MatchCursor& cursor) noexcept {
    hash_coordinate(f, cursor.point);
    f.d(cursor.t);
}

template <class F>
void hash_surface(F& f, native_order::CommandSurface surface) noexcept {
    f.u(static_cast<uint64_t>(surface));
}

template <class F>
void hash_intent(F& f, const native_order::OrderIntent& intent) noexcept {
    f.u(intent.index());
    std::visit([&](const auto& payload) {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, native_order::Flatten>) {
        } else if constexpr (std::is_same_v<T, native_order::Reduce>) {
            f.u(payload.size.index());
            if (const auto* units = std::get_if<native_order::ExplicitUnits>(&payload.size)) {
                f.d(units->units);
            } else if (const auto* fraction =
                           std::get_if<native_order::ScopeFraction>(&payload.size)) {
                f.d(fraction->fraction);
                f.u(static_cast<uint64_t>(fraction->claim));
                // L3b: the scope basis folds only where a caller moved it off
                // AtMatch, so every established fraction hash survives.
                if (fraction->basis != native_order::ScopeBasis::AtMatch) {
                    f.u(static_cast<uint64_t>(fraction->basis));
                }
            }
        } else if constexpr (std::is_same_v<T, native_order::Transact>) {
            f.d(payload.signed_units);
            if (payload.roundoff != 0.0) {
                f.s("quantity remainder");
                f.d(payload.roundoff);
            }
        } else if constexpr (std::is_same_v<T, native_order::ReverseTo>) {
            f.d(payload.signed_units);
        } else if constexpr (std::is_same_v<T, native_order::HostSized>) {
            f.u(static_cast<uint64_t>(payload.kind));
            f.b(payload.side.has_value());
            if (payload.side) f.u(static_cast<uint64_t>(*payload.side));
        } else if constexpr (std::is_same_v<T, native_order::Sized>) {
            f.u(static_cast<uint64_t>(payload.side));
            f.u(payload.basis.index());
            if (const auto* cash = std::get_if<native_order::CashValue>(&payload.basis)) {
                f.d(cash->cash);
            } else {
                f.d(std::get<native_order::EquityFraction>(payload.basis).fraction);
            }
            f.u(static_cast<uint64_t>(payload.time));
            f.u(static_cast<uint64_t>(payload.grid_policy));
            f.b(payload.reserve_percent_fee);
            // L3b: the sizing-price rule folds only where a caller moved it
            // off Resolved, so every established Sized hash survives.
            if (payload.price != native_order::SizePrice::Resolved) {
                f.u(static_cast<uint64_t>(payload.price));
            }
        } else {
            static_assert(!sizeof(T), "unhashed native order intent");
        }
    }, intent);
}

template <class F>
void hash_execution_terms(F& f, const native_order::ExecutionTerms& terms) noexcept {
    f.d(terms.resolved_price);
    f.b(terms.units.has_value());
    if (terms.units) f.d(*terms.units);
    f.u(static_cast<uint64_t>(terms.shape));
    f.u(static_cast<uint64_t>(terms.grid_policy));
}

template <class F>
void hash_optional_execution_terms(F& f,
                                   const std::optional<native_order::ExecutionTerms>& terms) noexcept {
    f.b(terms.has_value());
    if (terms) hash_execution_terms(f, *terms);
}

bool same_double_bits(double left, double right) noexcept {
    return native_matching::double_bits(left) == native_matching::double_bits(right);
}

bool identity_terms(const native_order::ExecutionTerms& terms, double default_price) noexcept {
    return same_double_bits(terms.resolved_price, default_price)
        && !terms.units.has_value()
        && terms.shape == native_order::OpeningShape::Transact
        && terms.grid_policy == native_order::ExecutionGridPolicy::SnapToGrid;
}

bool valid_execution_grid_policy(native_order::ExecutionGridPolicy policy) noexcept {
    switch (policy) {
    case native_order::ExecutionGridPolicy::SnapToGrid:
    case native_order::ExecutionGridPolicy::ExplicitUnits:
        return true;
    }
    return false;
}

bool explicit_reduction_units_representable(double units, double exposure,
                                            order_action::BookSteps book) noexcept {
    if (!std::isfinite(units) || !std::isfinite(exposure)
        || !(units > 0.0) || !(exposure > 0.0)) {
        return false;
    }
    const auto cut = order_action::plan(exposure, order_action::Reduce{units}, book);
    return cut && cut->close_units() == units;
}

// A request that settles its units in one fill, all of them: no point budget
// splits them and no group deduction is pending against them that takes any
// -- an outstanding total `units` absorb takes none (the absorbed-deduction rule), so it
// settles them all (the stable group-recipient ordering). Only such a request's units can be
// the book's own quantity, closed as it stands (the representable-quantity refusal change).
bool settles_in_one_fill(const native_order::LiveRequest& live, double units, double step) noexcept {
    if (!std::holds_alternative<native_order::ImmediateRemaining>(live.request().capacity)) {
        return false;
    }
    if (!std::holds_alternative<native_order::PendingDeferred>(live.pending)) return true;
    double deduction = 0.0;
    double after = 0.0;
    bool exhausted = false;
    return native_order::WorkingRequestCore::effective_host_units_at_step(
               live.pending, units, &deduction, &after, &exhausted, step)
        && !exhausted && deduction == 0.0;
}

// `own_quantity`: the answered units are the book's own -- a closing size,
// settled in one fill, equal to its scope's held total (which a fraction of one
// resolves to) -- which the quantity grid admits as they stand (the representable-quantity refusal change).
bool execution_terms_grid_representable(
        const native_order::ExecutionTerms& terms,
        const native_order::HostSized* host_sized, bool unresolved,
        double scope_exposure_units, const NativeRunSpec* spec,
        bool own_quantity, order_action::BookSteps scope_steps) noexcept {
    if (!valid_execution_grid_policy(terms.grid_policy)) return false;
    if (terms.grid_policy == native_order::ExecutionGridPolicy::ExplicitUnits) {
        return unresolved && host_sized
            && host_sized->kind == native_order::HostSizedKind::Close
            && terms.shape == native_order::OpeningShape::Transact
            && terms.units
            && explicit_reduction_units_representable(*terms.units, scope_exposure_units, scope_steps);
    }
    if (!terms.units || !(*terms.units > 0.0)) return true;
    return spec && (!spec->quantity_grid
        || native_order::quantity_on_grid(*terms.units, *spec->quantity_grid)
        || own_quantity);
}

bool path_uses_high_first(const Bar& bar, NativePathOrder order) noexcept {
    switch (order) {
    case NativePathOrder::HighFirst:
        return true;
    case NativePathOrder::LowFirst:
        return false;
    case NativePathOrder::Auto:
        return std::abs(bar.high - bar.open) < std::abs(bar.open - bar.low);
    }
    return false;
}

native_order::PathPoint path_point(const NativeCoordinate& coordinate, int sub,
                                   bool high_first) noexcept {
    const int sample = std::abs(static_cast<int>(coordinate.distribution_point));
    // A live print walks no modeled path. The bar's first one is its open.
    const int slot = coordinate.provenance == NativePriceProvenance::ObservedPrint ? 0
        : sample == 5 ? -1 : sample ? sample - 1
        : native_order::PathPoint::slot_of(coordinate.path_phase, high_first);
    return {coordinate.interval_index, sub, slot};
}

bool remaining_path_coordinate(const NativeCoordinate& coordinate) noexcept {
    const bool continuous_provenance = coordinate.provenance == NativePriceProvenance::Confirmed
        || coordinate.provenance == NativePriceProvenance::ModeledOHLCClose;
    return continuous_provenance
        && coordinate.path_phase != NativePathPhase::None
        && coordinate.path_phase != NativePathPhase::Open;
}

double allowance_left_at(const native_order::Allowance& allowance, uint64_t point) noexcept {
    if (const auto* units = std::get_if<native_order::AllowanceUnits>(&allowance)) {
        return units->point_ordinal == point ? units->left : 0.0;
    }
    if (const auto* all = std::get_if<native_order::AllowanceAllScope>(&allowance)) {
        return all->point_ordinal == point ? std::numeric_limits<double>::infinity() : 0.0;
    }
    return 0.0;
}

// The live Remaining alternatives map one-to-one onto their projection
// spelling, which is what leaves the engine in a receipt or a snapshot.
native_order::RemainingProjection project_live_remaining(
        const native_order::Remaining& remaining) noexcept {
    if (std::holds_alternative<native_order::RemainingFlattenAll>(remaining)) {
        return native_order::RemainingProjectionFlattenAll{};
    }
    if (const auto* units = std::get_if<native_order::RemainingUnits>(&remaining)) {
        return native_order::RemainingProjectionUnits{units->q, units->roundoff};
    }
    if (std::holds_alternative<native_order::RemainingDeferred>(remaining)) {
        return native_order::RemainingProjectionDeferred{};
    }
    if (std::holds_alternative<native_order::NoTarget>(remaining)) {
        return native_order::RemainingProjectionNoTarget{};
    }
    return native_order::RemainingProjectionUnbound{};
}

bool same_allowance_bits(const native_order::Allowance& left,
                         const native_order::Allowance& right) noexcept {
    if (left.index() != right.index()) return false;
    if (const auto* a = std::get_if<native_order::AllowanceUnits>(&left)) {
        const auto& b = std::get<native_order::AllowanceUnits>(right);
        return a->point_ordinal == b.point_ordinal
            && same_double_bits(a->initial, b.initial)
            && same_double_bits(a->left, b.left);
    }
    if (const auto* a = std::get_if<native_order::AllowanceAllScope>(&left)) {
        return a->point_ordinal
            == std::get<native_order::AllowanceAllScope>(right).point_ordinal;
    }
    if (const auto* a = std::get_if<native_order::AllowanceDeferred>(&left)) {
        return a->point_ordinal
            == std::get<native_order::AllowanceDeferred>(right).point_ordinal;
    }
    return true;
}

// L3 sizing bases. The quantity grid is a floor in the same kind as the money
// floor a source layer applies to its own sizing quotient
// (pine_adapter.cpp source_money_floor_lot): the LARGEST grid multiple that is
// less than or equal to the quotient, never one above it. A basis that does
// not buy one whole step is not representable.
//
// The only tolerance is the engine's existing on-grid predicate
// (native_order.hpp quantity_on_grid, ~4 ulp and strictly inside half a step):
// a quotient already on the grid keeps its own binary64 representation rather
// than being rebuilt one ulp away (engine.hpp apply_exit_qty_step). A
// proportional epsilon is deliberately NOT applied here. floor(u/step + 1e-6)
// can land ABOVE the quotient — 2.9999995 on a one-unit grid became 3 — which
// the old `floored < units` guard then turned back into the raw quotient that
// representable_units refused as off-grid, so a perfectly fundable basis
// booked nothing at all instead of the two units it can afford.
//
// n is corrected in both directions because one divide plus one multiply can
// land on either side of the exact quotient by an ulp or two.
double floor_to_quantity_grid(double units, double step) noexcept {
    if (!std::isfinite(units) || units <= 0.0) return 0.0;
    if (!std::isfinite(step) || step <= 0.0) return units;
    if (native_order::quantity_on_grid(units, step)) return units;
    double n = std::floor(units / step);
    if (!std::isfinite(n)) return 0.0;
    for (int guard = 0; guard < 4 && std::isfinite((n + 1.0) * step)
                        && (n + 1.0) * step <= units; ++guard) {
        n += 1.0;
    }
    for (int guard = 0; guard < 4 && n >= 1.0 && n * step > units; ++guard) n -= 1.0;
    if (!(n >= 1.0)) return 0.0;
    const double floored = n * step;
    if (!std::isfinite(floored) || floored <= 0.0 || floored > units) return 0.0;
    return floored;
}

std::optional<double> representable_units(double units,
                                          native_order::ExecutionGridPolicy policy,
                                          const std::optional<double>& grid) {
    if (!std::isfinite(units) || units <= 0.0) {
        if (!std::isfinite(units)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::numeric_overflow);
        }
        return std::nullopt;
    }
    if (policy != native_order::ExecutionGridPolicy::SnapToGrid || !grid) return units;
    const double snapped = floor_to_quantity_grid(units, *grid);
    if (!(snapped > 0.0) || !native_order::quantity_on_grid(snapped, *grid)) return std::nullopt;
    return snapped;
}

// units = cash / (price * point_value * fx); cash is the basis value or
// fraction * marked equity at the sizing point, optionally net of a percent
// fee reserve.
//
// NativeRunSpec::fee_value is a PERCENT for NativeFeeKind::Percent
// (native_run_spec.hpp:589): the charge is fee_value / 100 of the account
// notional. The reserve is the exact inverse of
// that charge, so it divides by 1 + fee_value / 100 and a 0.1 % fee reserves
// 0.1 %, not 10 %.
std::optional<double> sized_basis_units(const native_order::Sized& sized, double price,
                                        double equity, double fx,
                                        const NativeRunSpec& spec) {
    double cash = 0.0;
    if (const auto* value = std::get_if<native_order::CashValue>(&sized.basis)) {
        cash = value->cash;
    } else {
        if (!std::isfinite(equity)) {
            engine_command_value_invalid_or_count("sizing.basis", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
        }
        cash = std::get<native_order::EquityFraction>(sized.basis).fraction * equity;
    }
    if (sized.reserve_percent_fee && spec.fee_kind == NativeFeeKind::Percent) {
        const double divisor = 1.0 + spec.fee_value / 100.0;
        if (!std::isfinite(divisor) || divisor <= 0.0) {
            if (!std::isfinite(divisor)) {
                engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                     EngineValueReason::nonfinite);
            }
            return std::nullopt;
        }
        cash /= divisor;
    }
    const double denominator = price * spec.point_value * fx;
    if (!std::isfinite(cash) || !std::isfinite(denominator) || denominator <= 0.0) {
        if (!std::isfinite(cash) || !std::isfinite(denominator)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
        }
        return std::nullopt;
    }
    return representable_units(cash / denominator, sized.grid_policy, spec.quantity_grid);
}

const native_order::Sized* sized_intent(const native_order::LiveRequest& live) noexcept {
    return std::get_if<native_order::Sized>(&live.request().intent);
}

const native_order::ScopeFraction* scope_fraction_intent(
        const native_order::LiveRequest& live) noexcept {
    const auto* reduce = std::get_if<native_order::Reduce>(&live.request().intent);
    return reduce ? std::get_if<native_order::ScopeFraction>(&reduce->size) : nullptr;
}

// Only installed membership is read here. A failed read cannot stand in for
// a different opening, or for an opening that is no longer live.
native_order::RequestHandle frozen_opening_at(const native_order::OpeningReadback& roster,
                                              std::uint64_t index) {
    native_order::RequestHandle handle;
    if (roster.opening_at(index, handle) != detail::ScratchStatus::ok)
        throw detail::ReportScratchIoError(EIO, "native opening readback");
    return handle;
}

// Two reduces share a scope when their authorities name the same physical
// target. The keys are opaque request/cohort handles and position cycles,
// never source identifiers. An unbound book close already names the book.
bool same_reduction_scope(const native_order::Authority& left,
                          const native_order::Authority& right) {
    const auto book = [](const native_order::Authority& value) {
        return std::holds_alternative<native_order::UnboundBookClose>(value)
            || std::holds_alternative<native_order::BookClose>(value);
    };
    if (book(left) || book(right)) {
        if (!book(left) || !book(right)) return false;
        const auto* a = std::get_if<native_order::BookClose>(&left);
        const auto* b = std::get_if<native_order::BookClose>(&right);
        if (a && b) return a->cycle == b->cycle && a->side == b->side;
        return true;
    }
    if (left.index() != right.index()) return false;
    if (const auto* a = std::get_if<native_order::OpeningClose>(&left)) {
        const auto& b = std::get<native_order::OpeningClose>(right);
        return a->opening == b.opening && a->cycle == b.cycle;
    }
    if (const auto* a = std::get_if<native_order::OpeningsClose>(&left)) {
        const auto& b = std::get<native_order::OpeningsClose>(right);
        if (a->cycle != b.cycle) return false;
        const native_order::OpeningMembership left_members(*a);
        const native_order::OpeningMembership right_members(b);
        if (left_members.is_inline() && right_members.is_inline())
            return a->openings == b.openings;
        const auto count = left_members.size();
        if (count != right_members.size()) return false;
        // Both spellings are canonical at enrollment; an unreadable handle is an error.
        for (std::uint64_t i = 0; i < count; ++i) {
            if (left_members[i] != right_members[i]) return false;
        }
        return true;
    }
    if (const auto* a = std::get_if<native_order::CohortClose>(&left)) {
        return a->cohort == std::get<native_order::CohortClose>(right).cohort;
    }
    return false;
}

const native_order::HostSized* host_sized_intent(
        const native_order::LiveRequest& live) noexcept {
    return std::get_if<native_order::HostSized>(&live.request().intent);
}

template <class F>
void hash_terms_input(F& f, const native_order::TermsResolvedInput& input) noexcept {
    f.u(static_cast<uint64_t>(input.price_kind));
    f.b(input.shared_cursor_collision);
    f.d(input.raw_price);
    f.d(input.default_resolved_price);
    hash_execution_terms(f, input.terms);
}

template <class F>
void hash_trigger(F& f, const native_order::Trigger& trigger) noexcept {
    f.u(trigger.index());
    if (const auto* limit = std::get_if<native_order::Limit>(&trigger)) {
        f.d(limit->price);
        // Folded only when set, so every bounded limit keeps its prior digest.
        if (limit->fill_through) f.b(true);
        // Folded only when set, under its own tag so it cannot collide with
        // fill_through and default limits keep their prior digest.
        if (limit->ignore_penetration) {
            f.s("ignore_penetration");
            f.b(true);
        }
    }
    if (const auto* stop = std::get_if<native_order::Stop>(&trigger)) f.d(stop->price);
    if (const auto* sl = std::get_if<native_order::StopLimit>(&trigger)) {
        f.d(sl->stop);
        f.d(sl->limit);
    }
    if (const auto* trail = std::get_if<native_order::Trail>(&trigger)) {
        f.d(trail->offset);
        f.b(trail->arm_price.has_value());
        if (trail->arm_price) f.d(*trail->arm_price);
        // Folded only when the tick spelling is still present, so every
        // price-spelled trail keeps its prior digest. Acceptance resolves the
        // spelling away, so only an attempted request can carry one.
        if (trail->ticks) f.d(trail->ticks->ticks);
        // Likewise the seeded start of the running best, under its own tag so
        // it can never read as an arm price: every trail without a seed keeps
        // the digest it had before the field existed.
        if (trail->best_seed) {
            f.s("best_seed");
            f.d(*trail->best_seed);
        }
    }
}

template <class F>
void hash_capacity(F& f, const native_order::Capacity& capacity) noexcept {
    f.u(capacity.index());
    if (const auto* budget = std::get_if<native_order::PointBudget>(&capacity)) f.d(budget->units);
}

void hash_owner(OpeningMembershipFold<StateFold>& f, const native_order::Owner& owner) noexcept {
    f.u(owner.index());
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, native_order::Independent>) {
        } else if constexpr (std::is_same_v<T, native_order::WaitForApplied>) {
            hash_handle(f, value.parent);
            // Default visibility, first match and scope contribute no words.
            if (value.visibility != native_order::NativeArmVisibility::Working) {
                f.u(static_cast<uint64_t>(value.visibility));
            }
            if (value.first_match != native_order::NativeArmFirstMatch::AtArmPrint) {
                f.s("first_match");
                f.u(static_cast<uint64_t>(value.first_match));
            }
            if (value.scope != native_order::NativeArmScope::OwnerLot) {
                f.s("scope");
                f.u(static_cast<uint64_t>(value.scope));
            }
        } else if constexpr (std::is_same_v<T, native_order::BindOpening>) {
            hash_handle(f, value.opening);
            f.i(value.cycle);
        } else if constexpr (std::is_same_v<T, native_order::BindOpenings>) {
            f.i(value.cycle);
            if (value.external_openings) {
                f.hash_external(*value.external_openings,
                    [&](const auto& member) noexcept { hash_handle(f, member); });
            } else {
                f.u(value.openings.size());
                for (const auto& handle : value.openings) hash_handle(f, handle);
            }
        } else if constexpr (std::is_same_v<T, native_order::BindCohort>) {
            hash_cohort_handle(f, value.cohort);
        } else {
            static_assert(!sizeof(T), "unhashed native owner");
        }
    }, owner);
}

template <class F>
void hash_group(F& f, const native_order::Group& group) noexcept {
    f.u(group.index());
    if (const auto* member = std::get_if<native_order::Member>(&group)) {
        f.u(member->group);
        f.i(member->cohort);
        f.u(static_cast<uint64_t>(member->effect));
    }
}

void hash_request(OpeningMembershipFold<StateFold>& f, const native_order::Request& request) noexcept {
    hash_intent(f, request.intent);
    f.s(request.label);
    f.s(request.comment);
    if (request.fill_priority.open || request.fill_priority.path) {
        f.s("fill priority");
        f.u(request.fill_priority.open);
        f.u(request.fill_priority.path);
    }
    if (request.call_ordinal) f.u(request.call_ordinal);
    hash_trigger(f, request.trigger);
    hash_capacity(f, request.capacity);
    hash_owner(f, request.owner);
    hash_group(f, request.group);
    if (request.destination) {
        f.s("destination");
        f.i(request.destination->interval_index);
        f.i(request.destination->sub_index);
        f.i(request.destination->slot);
    }
    // Absolute requests contribute no anchor; Raw rounding contributes no word.
    if (const auto* anchor = std::get_if<native_order::FromOwnerFill>(&request.anchor)) {
        f.d(anchor->offset);
        f.b(anchor->ticks);
        if (anchor->rounding != native_order::NativeAnchorRounding::Raw) {
            f.u(static_cast<uint64_t>(anchor->rounding));
        }
    }
}

template <class F>
void hash_remaining(F& f, const native_order::Remaining& remaining) noexcept {
    f.u(remaining.index());
    if (const auto* units = std::get_if<native_order::RemainingUnits>(&remaining)) {
        f.d(units->q);
        if (units->roundoff != 0.0) f.d(units->roundoff);
    }
}

template <class F>
void hash_remaining_projection(F& f, const native_order::RemainingProjection& remaining) noexcept {
    f.u(remaining.index());
    if (const auto* units = std::get_if<native_order::RemainingProjectionUnits>(&remaining)) {
        f.d(units->q);
        if (units->roundoff != 0.0) f.d(units->roundoff);
    }
}

void hash_authority(OpeningMembershipFold<StateFold>& f, const native_order::Authority& authority) noexcept {
    f.u(authority.index());
    const auto hash_enrollment = [&](const native_order::Enrollment& enrollment) {
        f.u(enrollment.index());
        std::visit([&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, native_order::EnrollmentFromCommand>) {
                hash_event_id(f, value.accepted);
            } else if constexpr (std::is_same_v<T, native_order::EnrollmentFromApplied>) {
                hash_event_id(f, value.cause);
                hash_cursor(f, value.cursor);
            } else {
                static_assert(!sizeof(T), "unhashed native enrollment");
            }
        }, enrollment);
    };
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, native_order::BookTransaction>) {
        } else if constexpr (std::is_same_v<T, native_order::Wait>) {
            hash_handle(f, value.parent);
        } else if constexpr (std::is_same_v<T, native_order::ArmedTransaction>) {
            hash_handle(f, value.parent);
            hash_event_id(f, value.cause);
            hash_cursor(f, value.cause_cursor);
        } else if constexpr (std::is_same_v<T, native_order::UnboundBookClose>) {
        } else if constexpr (std::is_same_v<T, native_order::BookClose>) {
            f.i(value.cycle);
            f.u(static_cast<uint64_t>(value.side));
            hash_event_id(f, value.binding_event);
            hash_cursor(f, value.binding_cursor);
        } else if constexpr (std::is_same_v<T, native_order::OpeningClose>) {
            hash_handle(f, value.opening);
            f.i(value.cycle);
            f.u(static_cast<uint64_t>(value.side));
            hash_enrollment(value.enrollment);
        } else if constexpr (std::is_same_v<T, native_order::OpeningsClose>) {
            f.i(value.cycle); f.u(static_cast<uint64_t>(value.side));
            if (value.external_openings) {
                f.hash_external(*value.external_openings,
                    [&](const auto& member) noexcept { hash_handle(f, member); });
            } else {
                f.u(value.openings.size());
                for (const auto& handle : value.openings) hash_handle(f, handle);
            }
            hash_enrollment(value.enrollment);
        } else if constexpr (std::is_same_v<T, native_order::CohortClose>) {
            hash_cohort_handle(f, value.cohort);
        } else {
            static_assert(!sizeof(T), "unhashed native authority");
        }
    }, authority);
}

// Rosters are live matching authority, walked at each read. Their append-only
// receipts fold separately, once per commit.
template <class F>
void hash_cohorts(F& f, const native_order::WorkingRequestCore& requests) noexcept {
    const auto& cohorts = requests.cohorts();
    f.u(cohorts.size());
    for (const auto& roster : cohorts) {
        hash_cohort_handle(f, roster.handle);
        f.u(roster.origins.size());
        for (const auto& origin : roster.origins) hash_handle(f, origin);
    }
}

template <class F>
void hash_cohort_receipt(F& f, const native_order::CohortReceipt& receipt) noexcept {
    f.u(static_cast<std::uint64_t>(receipt.operation));
    f.u(static_cast<std::uint64_t>(receipt.status));
    hash_cohort_handle(f, receipt.cohort);
    hash_handle(f, receipt.origin);
}

// One group-effect receipt, as the running digest folds it at its commit.
template <class F>
void hash_group_effect_receipt(F& f, const native_order::GroupEffectReceipt& receipt) noexcept {
    hash_event_id(f, receipt.cause);
    hash_handle(f, receipt.recipient);
    f.u(static_cast<std::uint64_t>(receipt.effect));
    f.u(receipt.outcome_ordinal);
}

// The compact record of one committed event (v19): its kind, and the reason a
// refusal, a cancel, a rejected match, a terminal fill, an activation or a risk
// event carries. The live table, the core's counters and the receipts already
// fold whatever an event changed; this keeps the one difference that leaves no
// other trace -- why a request ended, or why a command was refused -- and
// nothing of an event's payload or timing, so two histories that reach one
// state through the same outcomes share a continuation.
template <class F>
void hash_event_record(F& f, const native_order::CommandEvent& event) noexcept {
    f.u(event.index());
    f.u(std::visit([](const auto& payload) -> std::uint64_t {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, native_order::RejectedEvent>
                      || std::is_same_v<T, native_order::ReplaceRejectedEvent>
                      || std::is_same_v<T, native_order::MatchRejectedEvent>) {
            return static_cast<std::uint64_t>(payload.reason);
        } else if constexpr (std::is_same_v<T, native_order::CancelledEvent>) {
            return static_cast<std::uint64_t>(payload.reason)
                | (payload.cause ? std::uint64_t{1} << 32 : std::uint64_t{0});
        } else if constexpr (std::is_same_v<T, native_order::ExecutionAppliedEvent>) {
            return (payload.terminal ? std::uint64_t{1} : std::uint64_t{0})
                | (payload.terminal_reason
                       ? (static_cast<std::uint64_t>(*payload.terminal_reason) + 1) << 8
                       : std::uint64_t{0});
        } else if constexpr (std::is_same_v<T, native_order::ActivatedEvent>
                             || std::is_same_v<T, native_order::NativeRiskEvent>) {
            return static_cast<std::uint64_t>(payload.kind);
        } else {
            return 0;
        }
    }, event));
}

template <class F>
void hash_trigger_state(F& f, const native_order::TriggerState& state) noexcept {
    f.u(state.index());
    // v19-B: a trail's arm ordinal is state now (it outlives the journal
    // window that holds its TrailArm event). It folds only where a trail
    // armed itself; a retaining successor's 0 folds nothing.
    if (const auto* track = std::get_if<native_order::TrailTrack>(&state)) {
        f.d(track->best);
        if (track->activation_ordinal != 0) {
            f.u(1);
            f.u(track->activation_ordinal);
        }
    }
    if (const auto* active = std::get_if<native_order::TrailActive>(&state)) {
        f.d(active->best_at_trigger);
        if (active->activation_ordinal != 0) {
            f.u(1);
            f.u(active->activation_ordinal);
        }
    }
}

template <class F>
void hash_allowance(F& f, const native_order::Allowance& allowance) noexcept {
    f.u(allowance.index());
    if (const auto* units = std::get_if<native_order::AllowanceUnits>(&allowance)) {
        f.u(units->point_ordinal);
        f.d(units->initial);
        f.d(units->left);
    }
    if (const auto* all = std::get_if<native_order::AllowanceAllScope>(&allowance)) {
        f.u(all->point_ordinal);
    }
    if (const auto* deferred = std::get_if<native_order::AllowanceDeferred>(&allowance)) {
        f.u(deferred->point_ordinal);
    }
}

template <class F>
void hash_pending(F& f, const native_order::PendingAdjustments& pending) noexcept {
    f.u(pending.index());
    if (const auto* deferred = std::get_if<native_order::PendingDeferred>(&pending)) {
        f.d(deferred->total);
        f.u(deferred->count);
        hash_event_id(f, deferred->tail_receipt);
    }
}

void hash_definition(
        OpeningMembershipFold<StateFold>& f,
        const native_order::DefinitionRef& definition) noexcept {
    f.b(static_cast<bool>(definition));
    if (!definition) return;
    hash_handle(f, definition->handle);
    hash_request(f, definition->request);
    hash_birth(f, definition->birth);
    hash_optional_handle(f, definition->predecessor);
    // Every host request is RequestOrigin::Host, so the authorship of the
    // established population folds nothing. Only a kernel-originated request
    // moves the digest, and only a run with a margin model has one.
    if (definition->origin != native_order::RequestOrigin::Host) {
        f.u(static_cast<uint64_t>(definition->origin));
    }
    // V19-D: a re-price's place in the queue and a carried binding fold where
    // a definition has them, each behind its own tag, so every definition a
    // replace without those options made keeps the digest it had.
    if (definition->priority != 0) {
        f.u(0xD1D0'0001ULL);
        f.u(definition->priority);
    }
    if (definition->kept_binding) {
        f.u(0xD1D0'0002ULL);
        f.i(definition->kept_binding->cycle);
        f.u(static_cast<uint64_t>(definition->kept_binding->side));
    }
}

template <class F>
void hash_scope(F& f, const native_order::ExecutionScope& scope) noexcept {
    f.u(scope.index());
    if (const auto* opening = std::get_if<execution::OpeningExposure>(&scope)) {
        f.u(opening->incarnation);
        f.i(opening->cycle);
    }
    if (const auto* selected = std::get_if<native_order::SelectedExposure>(&scope)) {
        f.i(selected->cycle); f.u(selected->incarnations.size());
        for (auto incarnation : selected->incarnations) f.u(incarnation);
    }
}

template <class F>
void hash_birth(F& f, const native_order::Birth& birth) noexcept {
    f.u(birth.acceptance_ordinal);
    f.i(birth.decision_time_lower_bound);
}

template <class F>
void hash_optional_request(F& f, const std::optional<native_order::Request>& request) noexcept {
    f.b(request.has_value());
    if (request) hash_request(f, *request);
}

template <class F>
void hash_optional_handle(F& f, const std::optional<native_order::RequestHandle>& handle) noexcept {
    f.b(handle.has_value());
    if (handle) hash_handle(f, *handle);
}

template <class F>
void hash_failure(F& f, const NativeFailure& failure) noexcept {
    f.u(static_cast<uint64_t>(failure.code));
    f.u(static_cast<uint64_t>(failure.operation));
    f.u(failure.ordinal);
    f.u(failure.discriminator);
    f.u(static_cast<uint64_t>(failure.context.kind));
    f.u(failure.context.cause.ordinal);
    f.u(failure.context.recipient.incarnation);
    hash_coordinate(f, failure.context.cursor.point);
    f.d(failure.context.cursor.t);
}

template <class F>
void hash_coordinate(F& f, const NativeCoordinate& c) noexcept {
    f.u(c.ordinal);
    f.i(c.interval_index);
    f.i(c.input_interval_index);
    f.i(c.open_ms);
    f.i(c.eligible_open_ms);
    f.i(c.last_traded_close_ms);
    f.i(c.next_period_open_ms);
    f.i(c.next_input_open_ms);
    f.i(c.effective_time_ms);
    f.i(c.source_price_time_ms);
    f.u(static_cast<uint64_t>(c.provenance));
    f.u(static_cast<uint64_t>(c.path_phase));
    f.u(static_cast<uint64_t>(c.completion));
}

template <class F>
void hash_interval(F& f, const native_calendar::NativeInterval& interval) noexcept {
    f.i(interval.open_ms);
    f.i(interval.eligible_open_ms);
    f.i(interval.last_traded_close_ms);
    f.i(interval.next_period_open_ms);
    f.i(interval.next_input_open_ms);
}

template <class F>
void hash_driver_statistics(F& f, const NativeDriverStatistics& statistics) noexcept {
    f.b(statistics.intrabar_path_enabled);
    f.i(statistics.sub_bars_per_script_bar);
    f.i(statistics.samples_per_sub_bar);
    f.u(statistics.sub_bars_processed);
    f.u(statistics.sample_ticks_processed);
}

template <class F>
void hash_current_point(F& f, const NativeCurrentPointView& point) noexcept {
    hash_coordinate(f, point.decision.coordinate);
    f.i(point.decision.decision_floor_ms);
    hash_interval(f, point.decision.input_interval);
    hash_interval(f, point.decision.script_interval);
    f.i(point.decision.sub_index);
    f.i(point.decision.sub_count);
    f.b(point.decision.is_terminal_sub_bar);
    f.i(point.decision.sub_bar_open_ms);
    f.i(point.decision.script_bar_open_ms);
    hash_driver_statistics(f, point.decision.driver_statistics);
    f.d(point.price);
    f.u(static_cast<uint64_t>(point.quote_kind));
    f.u(point.quote_origin_ordinal);
}

template <class F>
void hash_input_context(F& f, const NativeInputContext& context) noexcept {
    hash_interval(f, context.input_interval);
    hash_interval(f, context.script_interval);
    f.i(context.input_index);
    f.b(context.completes_script_interval);
}

template <class F>
void hash_tick_context(F& f, const NativeTickContext& context) noexcept {
    hash_coordinate(f, context.decision.coordinate);
    f.i(context.decision.decision_floor_ms);
    hash_interval(f, context.decision.input_interval);
    hash_interval(f, context.decision.script_interval);
    f.i(context.decision.sub_index);
    f.i(context.decision.sub_count);
    f.b(context.decision.is_terminal_sub_bar);
    f.i(context.decision.sub_bar_open_ms);
    f.i(context.decision.script_bar_open_ms);
    hash_driver_statistics(f, context.decision.driver_statistics);
    f.u(context.sequence);
}

template <class F>
void hash_bar(F& f, const Bar& bar) noexcept {
    f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close); f.d(bar.volume);
    f.i(bar.timestamp);
}

// The digest names the run's INPUTS, and where a zone file lives
// on this machine is not one of them. What the run read is: the kind of source
// the zone is, the definition it resolved to, and the CONTENT of the resources
// the resolver opened (`resource_digest`, folded at identity time). The
// descriptor keeps `zoneinfo_root` and `resource_paths` as diagnostics and
// this fold ignores both, so one run digests the same value on every host
// carrying the same tzdata release -- while a tzdata update that rewrites the
// zone's rules still moves it, because then the run read different rules.
template <class F>
void hash_tz_identity(
        F& f, const std::optional<native_calendar::TimezoneIdentityDescriptor>& id) noexcept {
    f.b(id.has_value());
    if (!id) return;
    f.u(id->semantics_version);
    f.u(static_cast<uint64_t>(id->kind));
    f.s(id->input);
    f.s(id->effective_definition);
    f.u(id->resource_digest);
}

CommissionType fee_to_commission(NativeFeeKind kind) {
    switch (kind) {
    case NativeFeeKind::Percent: return CommissionType::PERCENT;
    case NativeFeeKind::CashPerUnit: return CommissionType::CASH_PER_CONTRACT;
    case NativeFeeKind::CashPerExecution: return CommissionType::CASH_PER_ORDER;
    }
    return CommissionType::PERCENT;
}

// The host's run attachment and the opening terms have the same lifetime.
// Keeping them together leaves both the consumer and the host object sizes fixed.
class PositionMarginState final : public NativeHostState {
public:
    inline static const char tag = 0;
    explicit PositionMarginState(order_action::MaintenanceTerms agreed)
        : NativeHostState(&tag), terms(agreed) {}
    std::unique_ptr<NativeHostState> host;
    order_action::MaintenanceTerms terms;
    struct Call {
        std::uint64_t sent = 0;
        double units = 0.0;
        double price_limit = 0.0;
    };
    Call waiting;

    // A lot's open profit is the price change times its units, in plain
    // doubles. Only the requirement is rounded.
    static double gain(const NativeRunSpec& spec, double qty, double entry, double mark, double fx) {
        return (mark - entry) * qty * spec.point_value * fx;
    }

    // The balance includes the results of all completed trades. A fill
    // is observed before charging its new lot's own entry fee.
    static double equity(const NativeRunSpec& spec, const std::vector<PyramidEntry>& lots,
                         double held, double balance, double price, double fx,
                         std::uint64_t opening = 0) {
        const double direction = std::copysign(1.0, held);
        for (const auto& lot : lots) {
            const double fee = lot.entry_incarnation == opening ? 0.0 : lot.entry_commission_account;
            balance += direction * gain(spec, lot.qty, lot.price, price, fx) - fee;
        }
        return balance;
    }

    // Each look prices the waiting order. Only a shortage sends a new
    // amount. Once the round takes the order, later looks cannot price it.
    void check(const NativeRunSpec& spec, std::uint64_t sent, double held, double price,
               double fx, double funds, order_action::BookSteps book) {
        const double units = terms.slice(held, price, spec.point_value, fx, funds,
                                         spec.quantity_grid, book);
        if (units > 0.0) waiting = {sent, std::copysign(units, -held)};
        if (waiting.units == 0.0) return;
        const double left = order_action::StepBalance::difference(
            std::abs(held), std::abs(waiting.units), book);
        waiting.price_limit = left > 0.0
            ? order_action::price_budget(funds, left, spec.point_value * fx * terms.rate,
                                         spec.quantity_grid)
            : std::numeric_limits<double>::infinity();
    }

    void at_fill(const NativeRunSpec& spec, const std::vector<PyramidEntry>& lots,
                 double held, double balance, const native_order::ExecutionAppliedEvent& fill,
                 double fx) {
        const double price = order_action::booked_fill_price(fill);
        check(spec, fill.ordinal, held, price, fx,
              equity(spec, lots, held, balance, price, fx, fill.opened_lot_incarnation),
              order_action::BookSteps::from(lots, spec.quantity_grid.value_or(0.0)));
    }
};

// Only the first print of a bar has an opening round. Later prints can
// also carry the Open phase for matching.
NativeMarginCheckKind print_margin_check(bool opens_bar) {
    return opens_bar ? NativeMarginCheckKind::BarOpen : NativeMarginCheckKind::IntrabarSample;
}

// The calculation and any fills it produces share one end of the path.
// This is a valuation point, not another matching opportunity.
NativeDriverPoint margin_close(NativeCoordinate calculation, double close) {
    NativeDriverPoint point;
    point.coordinate = calculation;
    point.coordinate.provenance = NativePriceProvenance::Calculation;
    point.coordinate.path_phase = NativePathPhase::Close;
    point.raw_price = close;
    return point;
}

// The confirmed driver consumes one stretch at a time. Keep just its
// latest receipt, by value: a later command can retire the journal page.
// The host can still install its own state, including while a position
// owns the outer slot. No receipt survives the stretch.
struct FillStretches final : NativeHostState {
    inline static const char tag = 0;
    FillStretches() : NativeHostState(&tag) {}
    std::unique_ptr<NativeHostState> host;
    std::optional<native_order::ExecutionAppliedEvent> last;
};

// Keep only the part of the price range lost by flooring gross
// drawdown at zero. It is needed only for lots with an entry fee.
struct FeeBook final : NativeHostState {
    inline static const char tag = 0;
    FeeBook() : NativeHostState(&tag) {}
    std::unique_ptr<NativeHostState> host;
    // A look can retire the marks without removing the lot. Only physical
    // removal (including dust) shifts later slots to a lower index.
    std::vector<std::optional<NativeExecutionConsumer::FeeMarks>> lots;
};

template<class Slot>
auto& position_payload(Slot& state) noexcept {
    return state && state->kind() == &PositionMarginState::tag
        ? static_cast<PositionMarginState&>(*state).host : state;
}

FillStretches* fill_stretches(const std::unique_ptr<NativeHostState>& state) noexcept {
    auto* payload = position_payload(state).get();
    return payload && payload->kind() == &FillStretches::tag
        ? static_cast<FillStretches*>(payload) : nullptr;
}

template<class Slot>
Slot& stretch_payload(Slot& state) noexcept {
    if (auto* stretches = fill_stretches(state)) return stretches->host;
    return position_payload(state);
}

FeeBook* fee_book(const std::unique_ptr<NativeHostState>& state) noexcept {
    auto* payload = stretch_payload(state).get();
    return payload && payload->kind() == &FeeBook::tag ? static_cast<FeeBook*>(payload) : nullptr;
}

// The request origin distinguishes these default names from host orders.
constexpr char kNativeLiquidationLabel[] = "__kernel_liquidation__";
constexpr char kNativeLiquidationComment[] = "Margin liquidation";

// L9: the risk block's own flatten, under the same engine-owned convention.
constexpr char kNativeRiskLabel[] = "__kernel_risk__";
constexpr char kNativeRiskComment[] = "Risk limit";

// The kernel/source boundary extraction (2.ii l): the settling row records why it closed. Authorship is
// the generic fact — a host request never carries a kernel cause, and a host
// that runs its own forced-close policy records its own cause afterwards.
// So is the parent relation. A host request its parent's fill armed
// (WaitForApplied, the one relation that arms: what native_toolkit's bracket
// builds and what an anchored FromOwnerFill level requires) and whose intent
// only closes is a bracket leg. An armed OPENING transaction that reverses the
// book is not one, and neither is a close with no owner relation; both leave
// the row to the generic classification (closed_trade_close_cause).
execution::CloseCause close_cause_for(const native_order::RequestDefinition& definition) {
    switch (definition.origin) {
        case native_order::RequestOrigin::KernelLiquidation:
            return execution::CloseCause::Liquidation;
        case native_order::RequestOrigin::KernelRisk:
            return execution::CloseCause::RiskLimit;
        case native_order::RequestOrigin::Host:
            break;
    }
    const auto& request = definition.request;
    if (!std::holds_alternative<native_order::WaitForApplied>(request.owner))
        return execution::CloseCause::Unspecified;
    const auto* host_sized = std::get_if<native_order::HostSized>(&request.intent);
    const bool closes_only = std::holds_alternative<native_order::Reduce>(request.intent)
        || std::holds_alternative<native_order::Flatten>(request.intent)
        || (host_sized && host_sized->kind == native_order::HostSizedKind::Close);
    return closes_only ? execution::CloseCause::Bracket : execution::CloseCause::Unspecified;
}

uint64_t command_ordinal(const native_order::CommandEvent& event) {
    return std::visit([](const auto& payload) { return payload.ordinal; }, event);
}

// A resident row in the held form WorkingRequestCore::hold_live answers: it
// owns nothing and is valid, as a find_live pointer is, until the next command.
std::shared_ptr<const native_order::LiveRequest> unowned_live(
        const native_order::LiveRequest& row) noexcept {
    return std::shared_ptr<const native_order::LiveRequest>(
            std::shared_ptr<const native_order::LiveRequest>(), &row);
}
std::unique_ptr<detail::ScratchBacking> make_book_scratch_backing(
    std::size_t page_size, CacheCapacity capacity);
}  // namespace

struct NativeExecutionConsumer::RunCommandScratch {
    // Fixed command geometry; Book defers its backing/cache until admission.
    static constexpr std::size_t page_size = 512;
    std::unique_ptr<detail::ScratchBacking> backing;
    std::unique_ptr<detail::CommandScratchStore> store;
    detail::CommandScratchStore** borrower = nullptr;
    std::array<std::byte, page_size> digest_page{};
    CommandScratchSnapshot snapshot;

    RunCommandScratch(detail::ScratchKeyOrder order, bool book, CacheCapacity capacity)
        : backing(book ? make_book_scratch_backing(page_size, capacity)
                       : detail::make_command_scratch_backing(page_size, capacity)),
          store(std::make_unique<detail::CommandScratchStore>(
              detail::ScratchStoreConfig{2, page_size, 1, 1, order,
                                        detail::ScratchOpenMode::create_empty},
              backing.get())) {
        if (store->status() != detail::ScratchStatus::ok) {
            if (store->status() == detail::ScratchStatus::io_error) // the store carries a refused workspace allocation
                detail::rethrow_carried_scratch_failure(store->carried_failure() ? store->carried_failure() : backing->carried_failure());
            throw coded<std::logic_error>(
                store->status() == detail::ScratchStatus::io_error
                    ? RunFailureCode::scratch_io_failed : RunFailureCode::engine_invariant,
                {}, "run command scratch store failed to open");
        }
    }

    void release() noexcept {
        if (!store) return;
        snapshot.status = store->state_digest(
            {digest_page.data(), digest_page.size()}, snapshot.digest);
        if (snapshot.status == detail::ScratchStatus::io_error)
            if (const auto* failure = store->carried_failure()) snapshot.failure = *failure;
        if (borrower && *borrower == store.get()) *borrower = nullptr;
        borrower = nullptr;
        store.reset();
        backing.reset();
    }
    // Destruction during a live stream only destroys owned resources. The
    // derived host's borrowed slot may already have died with that host.
};

void NativeExecutionConsumer::provision_run_command_scratch(
        CommandScratchBinding binding, detail::ScratchKeyOrder order,
        detail::CommandScratchStore*& borrower) {
    const auto index = static_cast<std::size_t>(binding);
    if (index >= run_command_scratch_.size()
        || (run_command_scratch_[index] && run_command_scratch_[index]->store))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "run command scratch already provisioned or invalid binding");
    if (borrower && borrower->transaction_active())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "run command scratch borrower has an active transaction");
    const auto& policy = cache_policy_for_run();
    const CacheCapacity capacities[] = {
        policy.trade_pages, policy.dependency_pages, policy.book_pages, policy.exit_pages};
    auto run = std::make_shared<RunCommandScratch>(
        order, binding == CommandScratchBinding::Book, capacities[index]);
    run->borrower = &borrower;
    borrower = run->store.get();
    run_command_scratch_[index] = std::move(run);
}

void NativeExecutionConsumer::release_run_command_scratch() noexcept {
    for (const auto& run : run_command_scratch_) if (run) run->release();
    match_book_rebind_scratch();
}

std::optional<NativeExecutionConsumer::CommandScratchSnapshot>
NativeExecutionConsumer::released_command_scratch(CommandScratchBinding binding) const noexcept {
    const auto index = static_cast<std::size_t>(binding);
    if (index >= run_command_scratch_.size()) return std::nullopt;
    const auto& run = run_command_scratch_[index];
    if (!run || run->store) return std::nullopt;
    return run->snapshot;
}

std::unique_ptr<IExecutionConsumer> make_native_execution_consumer() {
    return std::make_unique<NativeExecutionConsumer>();
}

detail::NativeHistoryRegistryStats NativeExecutionConsumer::managed_history_registry_stats() const {
    // All current/retained/nested cores, including UNSUPPLIED registrations
    // and older context snapshots. Private source facts, not physical fields.
    return detail::native_history_registry.stats();
}

bool NativeExecutionConsumer::failed() const noexcept {
    return std::holds_alternative<NativeFailed>(state_);
}

bool NativeExecutionConsumer::recoverable_abort() const noexcept {
    const auto* failed_state = std::get_if<NativeFailed>(&state_);
    return failed_state != nullptr && failed_state->failure.code == NativeFailureCode::Aborted;
}

void NativeExecutionConsumer::latch_failure(NativeFailure failure) noexcept {
    if (std::holds_alternative<NativeFailed>(state_)) return;
    leave_running();
    std::optional<NativeRunSpec> spec;
    if (auto* r = std::get_if<NativeReady>(&state_)) spec = std::move(r->spec);
    else if (auto* n = std::get_if<NativeRunning>(&state_)) spec = std::move(n->spec);
    else if (auto* c = std::get_if<NativeCompleted>(&state_)) spec = std::move(c->spec);
    NativeFailed failed;
    failed.spec = std::move(spec);
    failed.failure = failure;
    state_.emplace<NativeFailed>(std::move(failed));
}

void NativeExecutionConsumer::fail(BacktestEngine& engine, NativeFailure failure) noexcept {
    latch_failure(failure);
    engine.last_run_status_ = 1;
}

void NativeExecutionConsumer::store_rendered(BacktestEngine& engine, const char* text,
                                             RunFailureValue value) const {
    cabi_run_results_release_refused_ = false;
    if (setup_failure_pending_) return;
    engine.last_error_ = text ? text : "";
    run_failure_.code = value.code;
    run_failure_.args = std::move(value.args);
    run_failure_.text = engine.last_error_;
}

void NativeExecutionConsumer::render(BacktestEngine& engine, const char* text,
                                     RunFailureCode code, const RunFailureArgs& args) const {
    store_rendered(engine, text, make_run_failure(code, args));
}

void NativeExecutionConsumer::render_exception(BacktestEngine& engine,
                                               const std::exception& error) const {
    store_rendered(engine, error.what(), classify_run_failure(error));
}

void NativeExecutionConsumer::render_unclassified(BacktestEngine& engine,
                                                  const char* text) const {
    store_rendered(engine, text,
                   RunFailureValue{RunFailureCode::engine_unclassified_error, nullptr});
}

void NativeExecutionConsumer::clear_rendered(BacktestEngine& engine) const noexcept {
    cabi_run_results_release_refused_ = false;
    if (setup_failure_pending_) return;
    engine.last_error_.clear();
    run_failure_.code = RunFailureCode::none;
    run_failure_.args.reset();
    run_failure_.text.clear();
}

void NativeExecutionConsumer::note_failure_record(BacktestEngine& engine, std::string text,
                                                  RunFailureValue value) {
    NativeExecutionConsumer& consumer = bound(engine);
    consumer.cabi_run_results_release_refused_ = false;
    if (consumer.setup_failure_pending_) return;
    engine.last_error_ = std::move(text);
    consumer.run_failure_.code = value.code;
    consumer.run_failure_.args = std::move(value.args);
    consumer.run_failure_.text = engine.last_error_;
}

void NativeExecutionConsumer::latch_void_setter_refusal(
        BacktestEngine& engine, const std::exception* error) noexcept {
    try {
        NativeExecutionConsumer& consumer = bound(engine);
        // Preserve a durable/in-flight run's cause or an unconsumed setup cause.
        // A prior admission refusal or consumed setup record is replaceable.
        if (consumer.failed() || consumer.in_attempt_call_
            || std::holds_alternative<NativeRunning>(consumer.state_)
            || consumer.setup_failure_pending_) return;
        consumer.cabi_run_results_release_refused_ = false;
        const auto value = error ? classify_run_failure(*error)
            : RunFailureValue{RunFailureCode::engine_unclassified_error, nullptr};
        engine.last_run_status_ = 1;
        consumer.setup_failure_pending_ = true;
        auto& record = consumer.run_failure_;
        record.code = value.code;
        record.args = value.args;
        try {
            engine.last_error_ = run_error_bar_prefix()
                + (error ? error->what() : "unknown C++ exception");
            record.text = engine.last_error_;
        } catch (...) {
            // Prefix rendering can be the allocation that failed. Keep this
            // fallback unprefixed so its short text fits the small-string buffer.
            engine.last_error_.clear();
            record.text.clear();
            engine.last_error_ = "setter failed";
            record.text = engine.last_error_;
        }
    } catch (...) {
        engine.last_run_status_ = 1;
    }
}

void native_latch_void_setter_refusal(
        BacktestEngine* engine, const std::exception* error) noexcept {
    NativeExecutionConsumer::latch_void_setter_refusal(*engine, error);
}

void NativeExecutionConsumer::clear_failure_record(BacktestEngine& engine) noexcept {
    if (auto* consumer = engine.execution_consumer_slot_.ptr.get()) {
        static_cast<NativeExecutionConsumer*>(consumer)->clear_rendered(engine);
    } else {
        engine.last_error_.clear();
    }
}

bool NativeExecutionConsumer::cabi_run_results_release_refused(
        const BacktestEngine& engine) noexcept {
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get());
    return consumer && consumer->cabi_run_results_release_refused_;
}

void NativeExecutionConsumer::note_cabi_run_results_release_refusal(
        BacktestEngine& engine) noexcept {
    try {
        bound(engine).cabi_run_results_release_refused_ = true;
    } catch (...) {
    }
}

void NativeExecutionConsumer::clear_cabi_run_results_release_refusal(
        const BacktestEngine& engine) noexcept {
    if (auto* consumer =
            static_cast<NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get()))
        consumer->cabi_run_results_release_refused_ = false;
}

const char* NativeExecutionConsumer::failure_code_of(const BacktestEngine& engine) noexcept {
    if (const auto* consumer = engine.execution_consumer_slot_.ptr.get()) {
        const RunFailureRecord& record =
            static_cast<const NativeExecutionConsumer*>(consumer)->run_failure_;
        if (record.code != RunFailureCode::none && record.text == engine.last_error_) {
            return run_failure_code_name(record.code);
        }
    }
    return engine.last_error_.empty()
        ? "" : run_failure_code_name(RunFailureCode::engine_unclassified_error);
}

const char* NativeExecutionConsumer::failure_args_of(const BacktestEngine& engine) noexcept {
    if (const auto* consumer = engine.execution_consumer_slot_.ptr.get()) {
        const RunFailureRecord& record =
            static_cast<const NativeExecutionConsumer*>(consumer)->run_failure_;
        if (record.code != RunFailureCode::none && record.text == engine.last_error_) {
            return record.args ? record.args->c_str() : "{}";
        }
    }
    return engine.last_error_.empty() ? "" : "{}";
}

const char* NativeExecutionConsumer::run_warnings_of(const BacktestEngine& engine) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (consumer == nullptr || !consumer->rows_current_) return "[]";
    if (consumer->run_warnings_unavailable_)
        return "[{\"args\":{},\"code\":\"run_warnings_unavailable\"}]";
    return consumer->run_warnings_text().c_str();
}

const char* native_run_warnings(const BacktestEngine* engine) noexcept {
    return engine ? NativeExecutionConsumer::run_warnings_of(*engine) : nullptr;
}

void NativeExecutionConsumer::mark_run_warnings_unavailable(BacktestEngine& engine) noexcept {
    if (auto* consumer = engine.execution_consumer_slot_.ptr.get())
        static_cast<NativeExecutionConsumer*>(consumer)->run_warnings_unavailable_ = true;
}

void NativeExecutionConsumer::record_run_warning(
        int sec_id, std::string code, std::string args_json) {
    run_warning_records_.try_emplace(
        std::make_pair(sec_id, std::move(code)), std::move(args_json));
}

void NativeExecutionConsumer::finish_run_warnings() {
    std::string json = "[";
    bool first = true;
    for (const auto& record : run_warning_records_) {
        if (!first) json.push_back(',');
        first = false;
        json += "{\"args\":";
        json += record.second;
        json += ",\"code\":";
        internal::canonical_json::append_json_string(json, record.first.second);
        json.push_back('}');
    }
    json.push_back(']');
    run_warnings_json_.swap(json);
}

RunFailureValue NativeExecutionConsumer::failure_value_of(const BacktestEngine& engine) noexcept {
    if (const auto* consumer = engine.execution_consumer_slot_.ptr.get()) {
        const RunFailureRecord& record =
            static_cast<const NativeExecutionConsumer*>(consumer)->run_failure_;
        if (record.code != RunFailureCode::none && record.text == engine.last_error_) {
            return RunFailureValue{record.code, record.args};
        }
    }
    if (engine.last_error_.empty()) return RunFailureValue{};
    return RunFailureValue{RunFailureCode::engine_unclassified_error, nullptr};
}

NativeExecutionConsumer::AttemptScope::AttemptScope(NativeExecutionConsumer& c) noexcept
    : c_(c), nested_(c.in_attempt_call_), over_live_(!nested_ && (c.running_spec_
          || c.in_callback_ || c.processing_input_ || c.preparing_begin_)) {
    if (!nested_) c_.in_attempt_call_ = true;
    if (!nested_ && !over_live_) c_.rows_current_ = c_.batch_current_ = false;
}

NativeExecutionConsumer::AttemptScope::~AttemptScope() {
    if (!nested_) c_.in_attempt_call_ = false;
    c_.batch_current_ = !nested_ && !over_live_ && c_.rows_current_;
}

namespace {

// Holds the epoch's dispatch barrier for the length of one host call the kernel
// itself makes -- the capture's present_report and the observer -- and releases
// it on every exit, normal or unwinding, before anything is validated or
// rendered.
class EpochDispatchScope {
public:
    explicit EpochDispatchScope(NativeSelectedEpoch& epoch) noexcept : epoch_(epoch) {
        epoch_.dispatching = true;
    }
    ~EpochDispatchScope() { epoch_.dispatching = false; }
    EpochDispatchScope(const EpochDispatchScope&) = delete;
    EpochDispatchScope& operator=(const EpochDispatchScope&) = delete;

private:
    NativeSelectedEpoch& epoch_;
};

// The frozen receipt contract (execution_observer.h), judged after the
// callback returned 0 without an exception: the boundary and the receipt keep
// the size, version and generation the kernel gave them (and the boundary its
// owner serial), reserved is 0, export_requested is exactly 0 or 1, the
// callback overwrote the UINT32_MAX frame_bytes sentinel, a request for nothing
// leaves both byte counts 0, and a request for a frame is a whole frame of
// 1..1024 bytes all of which was handed over.
bool observer_receipt_accepted(const pf_execution_boundary_v1& issued,
                               const pf_execution_boundary_v1& boundary,
                               const pf_boundary_receipt_v1& receipt) noexcept {
    if (boundary.struct_size != issued.struct_size || boundary.version != issued.version
        || boundary.run_generation != issued.run_generation
        || boundary.attempt_serial != issued.attempt_serial) {
        return false;
    }
    if (receipt.struct_size != sizeof(pf_boundary_receipt_v1) || receipt.version != 1
        || receipt.run_generation != issued.run_generation || receipt.reserved != 0) {
        return false;
    }
    if (receipt.export_requested == 0) {
        return receipt.frame_bytes == 0 && receipt.handed_bytes == 0;
    }
    if (receipt.export_requested != 1) return false;
    return receipt.frame_bytes >= 1 && receipt.frame_bytes <= 1024
        && receipt.handed_bytes == receipt.frame_bytes;
}

}  // namespace

// The selected epoch's lifecycle (declared after selected_epoch_ in the header,
// with EntryExitGuard). Everything here is gated on selected_epoch_tracked(), so
// a handle that never opted in takes none of it.

bool NativeExecutionConsumer::mint_attempt(BacktestEngine& engine, bool nested) {
    if (nested || !selected_epoch_tracked()) return true;
    NativeSelectedEpoch& epoch = selected_epoch_;
    if (epoch.attempt_counter == std::numeric_limits<std::uint64_t>::max()) {
        present_refusal(engine, "native attempt serial counter exhausted");
        return false;
    }
    pf_execution_observation_v1& seen = epoch.observation;
    seen.attempt_serial = ++epoch.attempt_counter;
    seen.attempt_generation = 0;
    seen.attempt_outcome = kEpochOutcomeRefused;
    return true;
}

void NativeExecutionConsumer::admit_selected_generation(BacktestEngine& engine) noexcept {
    if (!selected_epoch_tracked()) return;
    NativeSelectedEpoch& epoch = selected_epoch_;
    // A new generation never inherits the capture, the latch or the counts of
    // an older one.
    drop_presentation();
    epoch.admitted_selected = epoch.window_configured;
    epoch.admitted_window = epoch.admitted_selected ? epoch.pending_window
                                                    : pf_selected_window_config_v1{};
    epoch.phase_observed = epoch.observer_registered;
    epoch.dispatch_reentry_refused = false;
    pf_execution_observation_v1& seen = epoch.observation;
    epoch.owner_serial = seen.attempt_serial;
    seen.run_generation = ++epoch.generation_counter;
    seen.attempt_generation = seen.run_generation;
    seen.phase = kEpochExecuting;
    seen.fault_stage = kEpochFaultNone;
    seen.attempt_outcome = kEpochOutcomeLive;
    seen.boundary_delivered = 0;
    epoch.counts = pf_selected_window_counts_v1{};
    epoch.counts.struct_size = static_cast<std::uint32_t>(sizeof epoch.counts);
    epoch.counts.version = 1;
    // The selected-only buy-and-hold facts start empty with the counts.
    selected_has_window_input_ = false;
    selected_first_open_ = std::numeric_limits<double>::quiet_NaN();
    selected_last_close_ = std::numeric_limits<double>::quiet_NaN();
    selected_query_begin_admitted(engine, epoch.admitted_selected);
}

void NativeExecutionConsumer::close_epoch_failed(std::uint32_t fault_stage) noexcept {
    pf_execution_observation_v1& seen = selected_epoch_.observation;
    selected_query_seal();
    drop_presentation();
    seen.phase = kEpochSealed;
    seen.fault_stage = fault_stage;
    seen.boundary_delivered = 0;
    // The observation's outcome row is the LATEST attempt's: a later refused
    // attempt keeps its own Refused, and only the generation's phase, fault and
    // boundary move.
    if (seen.attempt_serial == selected_epoch_.owner_serial) {
        seen.attempt_outcome = recoverable_abort() ? kEpochOutcomeAborted : kEpochOutcomeFailed;
    }
}

void NativeExecutionConsumer::close_open_epoch_at_exit(BacktestEngine& engine, bool unwinding,
                                                       bool allow_live) noexcept {
    // Keyed on the generation's own open phase, never on state_: a refused
    // attempt can latch NativeFailed before any admission, and must leave an
    // earlier Sealed or Results generation as it was.
    const std::uint32_t phase = selected_epoch_.observation.phase;
    if (phase != kEpochExecuting && phase != kEpochCapturing) return;
    // The one open exit: an admitted stream that returned normally still Running.
    if (!unwinding && allow_live && std::holds_alternative<NativeRunning>(state_)) return;
    close_epoch_failed(kEpochFaultExecution);
    engine.last_run_status_ = 1;
    // A close with no failure latched and no text (nothing reached fail() or
    // render) still must not read as success: an empty-text record with a code
    // is what failure_code_of answers as engine_unclassified_error. A failure
    // that is already there -- a latched NativeFailed (an abort included), a
    // code or any text -- keeps its code and text.
    if (!failed() && run_failure_.code == RunFailureCode::none && engine.last_error_.empty()) {
        run_failure_.code = RunFailureCode::engine_unclassified_error;
        run_failure_.args.reset();
        run_failure_.text.clear();
    }
}

void NativeExecutionConsumer::terminal_success(BacktestEngine& engine,
                                               NativeFailureOperation operation) {
    NativeSelectedEpoch& epoch = selected_epoch_;
    pf_execution_observation_v1& seen = epoch.observation;
    if (seen.phase == kEpochSealed && seen.fault_stage != kEpochFaultNone) {
        // The generation closed failed before its run completed: a stream_end
        // that was refused without failing the run left the stream Running and
        // its epoch closed (the exit guard), and a retry lands here. It can open
        // no results, and the call must not acknowledge success.
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, operation});
            render(engine, "native generation was closed before its run completed");
        }
        return;
    }
    if (seen.phase != kEpochExecuting) return;
    // Only a generation with a window or an observer is captured; any other
    // tracked generation just seals and its original report path remains.
    const bool capture = epoch.admitted_selected || epoch.phase_observed;
    if (capture) {
        seen.phase = kEpochCapturing;
        {
            const EpochDispatchScope dispatch(epoch);
            if (!capture_selected_sink(engine)) capture_presentation(engine);
        }
        // The barrier is released. Abort and first cause first (check_abort
        // answers false for either), then the reentry latch, which is consumed
        // here whatever the answer.
        const bool proceed = check_abort(engine, operation);
        const bool reentered = epoch.dispatch_reentry_refused;
        epoch.dispatch_reentry_refused = false;
        if (!proceed) {
            close_epoch_failed(kEpochFaultExecution);
            return;
        }
        if (reentered) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, operation});
            close_epoch_failed(kEpochFaultExecution);
            render(engine, "native entry refused during the results dispatch");
            return;
        }
    }
    selected_query_seal();
    seen.phase = kEpochSealed;
    if (epoch.phase_observed && !call_execution_observer(engine, operation)) return;
    seen.phase = kEpochResults;
    if (seen.attempt_serial == epoch.owner_serial) seen.attempt_outcome = kEpochOutcomeResultsOpen;
    if (capture) selected_results_open_ = true;
}

bool NativeExecutionConsumer::call_execution_observer(BacktestEngine& engine,
                                                      NativeFailureOperation operation) {
    NativeSelectedEpoch& epoch = selected_epoch_;
    pf_execution_observation_v1& seen = epoch.observation;
    const pf_before_results_fn_v1 callback = epoch.observer.before_results;
    void* const context = epoch.observer.context;

    // The exact frozen initialisation: the boundary carries the serial that
    // OWNS the epoch (never a later refused attempt's), and the receipt starts
    // with the sentinel the callback must overwrite.
    pf_execution_boundary_v1 boundary{};
    boundary.struct_size = static_cast<std::uint32_t>(sizeof boundary);
    boundary.version = 1;
    boundary.run_generation = seen.run_generation;
    boundary.attempt_serial = epoch.owner_serial;
    const pf_execution_boundary_v1 issued = boundary;
    pf_boundary_receipt_v1 receipt{};
    receipt.struct_size = static_cast<std::uint32_t>(sizeof receipt);
    receipt.version = 1;
    receipt.run_generation = seen.run_generation;
    receipt.frame_bytes = std::numeric_limits<std::uint32_t>::max();
    receipt.handed_bytes = 0;
    receipt.export_requested = 0;
    receipt.reserved = 0;

    int rc = -1;
    std::exception_ptr thrown;
    if (callback != nullptr) {
        const EpochDispatchScope dispatch(epoch);
        try {
            rc = callback(context, &boundary, &receipt);
        } catch (...) {
            thrown = std::current_exception();
        }
    }
    // The barrier is released; nothing below runs host code.
    const bool reentered = epoch.dispatch_reentry_refused;
    epoch.dispatch_reentry_refused = false;

    // The first cause wins, in the order it happened: a failure already latched,
    // then a reentry the barrier refused during the call, then what the call
    // itself did. `refusal` is the English of an engine_invariant refusal;
    // `render_thrown` renders the callback's own exception, classified.
    const char* refusal = nullptr;
    bool render_thrown = false;
    NativeFailure failure{NativeFailureCode::Contract, operation};
    if (failed()) {
        // An earlier cause is latched: its code and text stay.
    } else if (reentered) {
        refusal = "native entry refused during the results dispatch";
    } else if (thrown) {
        failure = NativeFailure{NativeFailureCode::CallbackException,
                                NativeFailureOperation::Callback};
        render_thrown = true;
    } else if (rc != 0) {
        failure = NativeFailure{NativeFailureCode::CallbackException,
                                NativeFailureOperation::Callback};
        refusal = "native execution observer returned non-zero";
    } else if (!observer_receipt_accepted(issued, boundary, receipt)) {
        refusal = "native execution observer receipt rejected";
    } else {
        seen.boundary_delivered = 1;
        return true;
    }
    // Latch and close first (neither can throw), render last: a render that
    // throws leaves the epoch already Sealed, faulted and without a capture.
    fail(engine, failure);
    close_epoch_failed(kEpochFaultAfterExecution);
    if (refusal != nullptr) {
        render(engine, refusal);
    } else if (render_thrown) {
        try {
            std::rethrow_exception(thrown);
        } catch (const std::exception& e) {
            render_exception(engine, e);
        } catch (...) {
            render_unclassified(engine, "native execution observer exception");
        }
    }
    return false;
}

void NativeExecutionConsumer::fail_from_exception(BacktestEngine& engine,
                                                  NativeFailureOperation operation,
                                                  const std::exception& error) {
    // Every public try enters with no input in flight. History acceptance can
    // throw on untracked handles too; restore the next entry's nesting state
    // before applying the selected epoch's existing first-failure policy.
    processing_input_ = false;
    if (selected_epoch_tracked()) {
        // The first latched cause stays: its code and text are not overwritten.
        if (failed()) {
            engine.last_run_status_ = 1;
            return;
        }
    }
    fail(engine, NativeFailure{NativeFailureCode::Unexpected, operation});
    render_exception(engine, error);
}

void NativeExecutionConsumer::fail_unclassified(BacktestEngine& engine,
                                                NativeFailureOperation operation) {
    processing_input_ = false;
    if (failed()) {
        engine.last_run_status_ = 1;
        return;
    }
    fail(engine, NativeFailure{NativeFailureCode::Unexpected, operation});
    render_unclassified(engine, "native non-standard exception");
}

void NativeExecutionConsumer::present_refusal(BacktestEngine& engine, const char* text,
                                              RunFailureCode code,
                                              const RunFailureArgs& args) {
    render(engine, text, code, args);
    engine.last_run_status_ = 1;
}

bool NativeExecutionConsumer::refuse_mixed_input_mode(BacktestEngine& engine, InputMode requested) {
    if (input_mode_ != InputMode::Unselected && input_mode_ != requested) {
        present_refusal(engine, "native stream cannot mix confirmed bars and ticks",
                        RunFailureCode::stream_input_rejected);
        return true;
    }
    return false;
}

void NativeExecutionConsumer::select_input_mode(InputMode requested) {
    if (input_mode_ == InputMode::Unselected) input_mode_ = requested;
}

bool NativeExecutionConsumer::admit_public_begin(BacktestEngine& engine, const char* not_ready_text) {
    if (failed()) {
        render(engine, "native host already failed");
        return false;
    }
    // v10 §4: begin outside Ready refuses without consuming identity/history.
    // Unconfigured/Completed stay put. A begin while Running is a contract
    // failure, including reentry from on_native_run_begin / on_native_bar.
    if (preparing_begin_ || in_callback_ || processing_input_
        || std::holds_alternative<NativeRunning>(state_)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "native begin is forbidden while running");
        return false;
    }
    if (!std::holds_alternative<NativeReady>(state_)) {
        present_refusal(engine, not_ready_text);
        return false;
    }
    if (detached_bar_views_) {
        present_refusal(engine, "native Ready bar binding was detached",
                        RunFailureCode::engine_invariant);
        return false;
    }
    return true;
}

bool NativeExecutionConsumer::apply_staged_ingress(BacktestEngine& engine) {
    if (!std::holds_alternative<NativeReady>(state_)) return true;
    // Keep the installed inputs on the handle. Only the curve in use belongs
    // in the execution clock; the next provider begin can use the inputs again.
    if (engine.account_fx_identity_) {
        staged_fx_curve_.reset();
        return true;
    }
    if (engine.account_currency_fx_timestamps_.empty() && engine.account_currency_fx_rates_.empty())
        return true;
    NativeFxCurve curve;
    curve.effective_from_ms = engine.account_currency_fx_timestamps_;
    curve.account_per_quote = engine.account_currency_fx_rates_;
    const auto result = configure_fx_curve(curve);
    if (result.status == NativeSetupStatus::Applied) return true;
    fail(engine, NativeFailure{NativeFailureCode::InvalidSpecification,
                               NativeFailureOperation::Configure,
                               0, static_cast<std::uint32_t>(result.validation.error)});
    render(engine, "native staged account-currency FX was rejected");
    return false;
}

bool NativeExecutionConsumer::prepare_public_begin(
        BacktestEngine& engine, const NativeBeginArgs& args) {
    if (preparing_begin_ || in_callback_ || processing_input_
        || std::holds_alternative<NativeRunning>(state_)) {
        const char* text = preparing_begin_ ? "native prepare_native_begin cannot reenter"
                                            : "native begin is forbidden while running";
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, text);
        return false;
    }
    if (setup_failure_pending_) {
        setup_failure_pending_ = false;
        engine.last_run_status_ = 1;
        return false;
    }
    cache_policy_attempt_ = cache_policy_config_;
    scratch_io_policy_attempt_ = scratch_io_policy_config_;
    struct RestorePolicyPreparation {
        bool& flag;
        bool previous;
        ~RestorePolicyPreparation() { flag = previous; }
    } restore_policy{cache_policy_preparing_, cache_policy_preparing_};
    cache_policy_preparing_ = true;
    try {
        auto config = engine.scratch_table_config_;
        const auto& m = config.manifest;
        if (config.backend == detail::ScratchTableBackend::bounded_memory
            && m.K_q == 0 && m.B_q == 0 && m.K_e == 0 && m.B_e == 0
            && m.K_c == 0 && m.B_c == 0 && m.U == 0 && m.B_U == 0
            && m.V == 0 && m.B_V == 0 && m.R == 0) {
            // Stream n is warmup, not a declared lifetime input-bar count.
            if (args.is_stream)
                config.manifest = detail::default_scratch_manifest();
            else if (args.n >= 0)
                config.manifest = detail::default_scratch_manifest(
                    static_cast<std::uint64_t>(args.n));
            // Invalid negative batch n keeps its existing input-validation path.
        }
        engine.prepare_scratch_table_run(config, scratch_live_order_ids_limit_);
    } catch (const std::exception& e) {
        render_exception(engine, e);
        return false;
    }
    interval_cache_.clear();
    day_labels_.clear();
    script_period_ = {};
    batch_script_tail_ = false;
    begin_bars_ = args.bars;
    begin_n_ = args.n;
    begin_is_stream_ = run_is_stream_ = args.is_stream;
    downcast_engine_ = &engine;
    downcast_host_ = dynamic_cast<NativeStrategyHost*>(&engine);
    if (requests_.instance_) {
        requests_.instance_->staged_limit_penetration = {};
        requests_.instance_->staged_close_order = native_order::CloseOrder::OwnFirst;
        requests_.instance_->staged_whole_tick_fills = false;
    }
    auto* host = downcast_host_;
    if (!host) return true;
    preparing_begin_ = true;
    try {
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        const int before_first_bar = -1;
        detail::MapBarContextScope map_bar(&before_first_bar);
        host->prepare_native_begin(args);
    } catch (const std::exception& e) {
        pending_bar_views_ = {};
        preparing_begin_ = false;
        render_exception(engine, e);
        return false;
    } catch (...) {
        pending_bar_views_ = {};
        preparing_begin_ = false;
        render_unclassified(engine, "native pre-begin provider exception");
        return false;
    }
    preparing_begin_ = false;
    if (failed() || !apply_staged_ingress(engine)) return false;
    return validate_undetected_begin(engine, args);
}

bool NativeExecutionConsumer::admit_public_stream_input(BacktestEngine& engine,
                                                        NativeFailureOperation operation) {
    if (failed()) {
        render(engine, "native host already failed");
        return false;
    }
    // Public stream/run inputs are serialized. Nested calls from a native
    // callback or an in-flight input are a Running contract failure, not a
    // second pump and not a Completed downgrade. Internal pump_batch and
    // deliver_tick are not public entry points.
    if (in_callback_ || processing_input_) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, operation});
        render(engine, "native public input cannot reenter an active callback or input");
        return false;
    }
    return true;
}

void NativeExecutionConsumer::latch_abort(BacktestEngine& engine,
                                          NativeFailureOperation operation,
                                          uint64_t ordinal) {
    fail(engine, NativeFailure{NativeFailureCode::Aborted, operation, ordinal});
    const auto* spec = spec_ptr();
    if (!spec || spec->abort_reporting == NativeAbortReporting::Error) {
        render(engine, "native run aborted", RunFailureCode::run_aborted);
    } else {
        clear_rendered(engine);
    }
}

bool NativeExecutionConsumer::check_sigterm_abort(BacktestEngine& engine,
                                                 bool strategy_started) {
    if (failed()) return false;
    if (!run_sigterm_requested()) return true;
    const auto* running = std::get_if<NativeRunning>(&state_);
    const auto* finished = std::get_if<NativeCompleted>(&state_);
    if ((!running || running->phase != NativeRunPhase::Batch)
        && (!finished || finished->completion != NativeCompletion::BatchComplete)) return true;
    // The existing runner's bars_processed population is input bars. This
    // counter advances at the end of contribute_input, after all work that
    // this input drove, including any completed script calculation/matching.
    const std::int64_t completed = engine.diag_input_bars_processed_;
    auto& sink = engine.report_sink_state_;
    if (sink.writer) sink.writer->abandon();
    latch_abort(engine, NativeFailureOperation::Input, 0);
    // SIGTERM is a typed invocation outcome even for a Quiet native host.
    render(engine, "native run aborted", RunFailureCode::run_aborted,
           {{"bars_count", completed}, {"strategy_started", strategy_started}});
    return false;
}

bool NativeExecutionConsumer::abort_before_sink_trailer(BacktestEngine& engine) {
    return !bound(engine).check_sigterm_abort(engine, true);
}

void NativeExecutionConsumer::latch_projection_mismatch(BacktestEngine& engine,
                                                        NativeFailureOperation operation,
                                                        uint64_t ordinal) {
    fail(engine, NativeFailure{NativeFailureCode::ProjectionMismatch, operation, ordinal});
    render(engine, "native projection mismatch");
}

double NativeExecutionConsumer::ladder_tick() const {
    const auto* spec = spec_ptr();
    return spec ? spec->price_tick : 0.0;
}

const NativeRunSpec* NativeExecutionConsumer::lifecycle_spec() const {
    if (const auto* n = std::get_if<NativeRunning>(&state_)) return &n->spec;
    if (const auto* r = std::get_if<NativeReady>(&state_)) return &r->spec;
    if (const auto* c = std::get_if<NativeCompleted>(&state_)) return &c->spec;
    if (const auto* f = std::get_if<NativeFailed>(&state_)) {
        if (f->spec) return &*f->spec;
    }
    return nullptr;
}

bool NativeExecutionConsumer::path_high_first(const Bar& bar) const {
    const auto* spec = spec_ptr();
    return path_uses_high_first(bar, spec ? spec->path_order : NativePathOrder::Auto);
}

double NativeExecutionConsumer::executable_level(double price, double tick, bool upward) noexcept {
    return native_matching::grid_round_directional(price, tick, upward);
}

bool NativeExecutionConsumer::reaches_level(double price, double level, double tick,
                                            bool upward) noexcept {
    const auto threshold = native_matching::grid_region_threshold(level, !upward, {tick, true});
    return native_matching::in_region(price, threshold, !upward);
}

bool NativeExecutionConsumer::commands_allowed() const {
    // A command asked for from inside a capture or an observer call is refused
    // and latched, so the terminal helper rejects that generation; every
    // ordinary admission below is unchanged.
    if (refuse_dispatch_reentry()) return false;
    if (failed() || consuming_request_) return false;
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running) return false;
    if (in_callback_) return true;
    if (processing_input_) return false;
    return running->phase == NativeRunPhase::Realtime;
}

void NativeExecutionConsumer::probe_lifecycle(NativeStateView& v) const {
    v.spec = spec_ptr();
    if (std::holds_alternative<NativeUnconfigured>(state_)) {
        v.kind = NativeLifecycleKind::Unconfigured;
    } else if (auto* r = std::get_if<NativeReady>(&state_)) {
        v.kind = NativeLifecycleKind::Ready;
        v.spec = &r->spec;
    } else if (auto* n = std::get_if<NativeRunning>(&state_)) {
        v.kind = NativeLifecycleKind::Running;
        v.spec = &n->spec;
        v.phase = n->phase;
    } else if (auto* c = std::get_if<NativeCompleted>(&state_)) {
        v.kind = NativeLifecycleKind::Completed;
        v.spec = &c->spec;
        v.completion = c->completion;
    } else if (auto* f = std::get_if<NativeFailed>(&state_)) {
        v.kind = NativeLifecycleKind::Failed;
        v.failure = f->failure;
        if (f->spec) v.spec = &*f->spec;
    }
}

void NativeExecutionConsumer::refuse_source_mutation(const char* operation) {
    // Source-free ingress is staging while no run is active: before a first
    // begin, between completed runs, and after a cooperative abort. The
    // existing in-run refusal stays fail-closed.
    if (recoverable_abort()
        || (!failed() && (std::holds_alternative<NativeUnconfigured>(state_)
                          || std::holds_alternative<NativeReady>(state_)
                          || std::holds_alternative<NativeCompleted>(state_)
                          || preparing_begin_
                          // The kernel's own registration of the declared
                          // higher-timeframe series, which runs after the run
                          // is Running and calls no host callback inside its
                          // scope. It is the consumer writing the engine's
                          // feed store, never a source host mutating a run.
                          || wiring_subscriptions_))) {
        return;
    }
    NativeFailure failure;
    failure.code = NativeFailureCode::UnsupportedSource;
    failure.operation = NativeFailureOperation::Mutation;
    latch_failure(failure);
    throw std::runtime_error(std::string("native host refuses source mutation: ") +
                             (operation ? operation : ""));
}

void NativeExecutionConsumer::stage_instrument_feed_views(
        const NativeInstrumentFeedView* const* views, std::size_t count) {
    if (count != 0 && views == nullptr)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "nonempty feed view table is null");
    std::vector<std::optional<NativeInstrumentFeedView>> descriptors(count);
    std::vector<const NativeInstrumentFeedView*> slots(count, nullptr);
    for (std::size_t i = 0; i < count; ++i) {
        if (views[i] == nullptr) continue;
        descriptors[i] = *views[i];
        slots[i] = &*descriptors[i];
    }
    pending_bar_views_.descriptors.swap(descriptors);
    pending_bar_views_.slots.swap(slots);
}

void NativeExecutionConsumer::stage_lower_path_source(
        std::unique_ptr<NativeLowerPathSource> source) noexcept {
    pending_bar_views_.lower_path = std::move(source);
}

NativeBarViews NativeExecutionConsumer::bar_views() const noexcept {
    if (!std::holds_alternative<NativeReady>(state_) && !running()) return {};
    return active_bar_views_.context();
}

void NativeExecutionConsumer::detach_bar_views() noexcept {
    detached_bar_views_ = detached_bar_views_ || active_bar_views_.borrowed();
    // Keep only borrowed row counts in the copied descriptors. Their data
    // pointers and table are inaccessible after detachment; owned counts stay
    // in the retained spec. Component digests already include these counts.
    for (auto& descriptor : active_bar_views_.descriptors) {
        if (!descriptor) continue;
        descriptor->bars.data = nullptr;
        descriptor->close_ms = nullptr;
    }
    active_bar_views_.slots.clear();
    active_bar_views_.lower_path.reset();
    active_bar_views_.lower_segment = {nullptr, 0};
    pending_bar_views_ = {};
}

bool NativeExecutionConsumer::stage_account_currency_fx_series(
        const std::vector<std::int64_t>& timestamps, const std::vector<double>& rates) {
    if (timestamps.size() != rates.size()) return false;
    NativeFxCurve candidate;
    try {
        candidate.effective_from_ms = timestamps;
        candidate.account_per_quote = rates;
    } catch (...) {
        return false;
    }
    if (validate_native_fx_curve(candidate).error != NativeFxCurveError::None) return false;
    if (candidate.effective_from_ms.empty()) {
        staged_fx_curve_.reset();
        staged_ingress_fx_ = true;
        return true;
    }
    try {
        std::optional<NativeFxCurve> replacement;
        replacement.emplace(std::move(candidate));
        staged_fx_curve_.swap(replacement);
        staged_ingress_fx_ = true;
        return true;
    } catch (...) {
        return false;
    }
}

// The spec's bar arrays are fixed from the configure that stages them to the
// next one, except where a run-begin declaration rewrites the series or the
// feed; each of those clears the cache, so the digests are always this spec's.
const NativeExecutionConsumer::SpecBarDigests& NativeExecutionConsumer::spec_bar_digests(
        const NativeRunSpec& spec) const noexcept {
    if (!spec_bar_digests_) {
        SpecBarDigests digests = bound_bar_components_.value_or(SpecBarDigests{});
        if (!bound_bar_components_)
            digests.intrabar = native_intrabar_path_digest(spec.intrabar);
        if (!spec.subscriptions.empty())
            digests.subscriptions = native_timeframe_subscriptions_digest(spec.subscriptions);
        if (spec.auxiliary_feed)
            digests.auxiliary = native_auxiliary_feed_digest(*spec.auxiliary_feed);
        if (!bound_bar_components_ && !spec.instrument_feeds.empty())
            digests.instruments = native_instrument_feeds_digest(spec.instrument_feeds);
        spec_bar_digests_ = digests;
    }
    return *spec_bar_digests_;
}

uint64_t NativeExecutionConsumer::continuation_hash() const noexcept {
    // The v19 continuation (native-consumer/v9, the v19 live-state hash change) folds what a
    // resume continues from -- the consumer's live state -- and nothing that
    // only records how the run got there: the command history, the driver log
    // and the account log are readbacks, never inputs, so a read costs the
    // live state, whatever the run's length, and two runs that reach one
    // state share one continuation. What the order core carries forward
    // beyond its live table and rosters folds as its two counters and three
    // running digests, each row folded once, at its commit: the group-effect
    // receipts, the cohort receipts, and the compact record of every
    // committed event (hash_event_record), which keeps visible a difference
    // that leaves no other trace, such as a Cancelled receipt's reason. The
    // spec folds as a digest taken once per applied spec and run
    // (spec_digest).
#ifndef NDEBUG
    // Debug builds hold the running digests to the rows they cover: every
    // committed event, group-effect receipt and cohort receipt is folded.
    if (event_records_.count != requests_.history_end()
        || group_receipts_.count != requests_.group_effect_receipt_count()
        || cohort_receipts_.count != requests_.cohort_receipt_count()) {
        std::abort();
    }
#endif
    OpeningMembershipFold<StateFold> f;
    f.run_base = requests_.identity().run_number;
    f.s(kNativeConsumerSemanticVersion);
    f.s(kNativeDriverSemanticVersion);
    f.s(kNativeCalendarSemanticVersion);
    if (script_period_.source) {
        f.s("script-period-partition/v1");
        f.i(script_period_.first_ms);
        f.i(script_period_.last_ms);
        f.u(script_period_.digest);
    }
    if (batch_script_tail_) {
        f.s("batch-script-tail/v1");
        f.b(batch_script_tail_);
    }
    // Only explicit creation policies add fields to the continuation fold.
    if (map_pair_limit_ != 0) { f.s("map-pair-limit/v1"); f.u(map_pair_limit_); }
    if (ta_lookback_limit_ != 0) {
        f.s("ta-lookback-limit/v1");
        f.i(ta_lookback_limit_);
    }
    if (run_live_order_ids_limit_ != 0) {
        f.s("live-order-ids-limit/v1");
        f.u(run_live_order_ids_limit_);
    }
    f.u(static_cast<uint64_t>(state_.index()));
    if (const auto* running = std::get_if<NativeRunning>(&state_)) {
        f.u(static_cast<uint64_t>(running->phase));
    }
    if (const auto* completed = std::get_if<NativeCompleted>(&state_)) {
        f.u(static_cast<uint64_t>(completed->completion));
    }
    if (const auto* failed_state = std::get_if<NativeFailed>(&state_)) {
        hash_failure(f, failed_state->failure);
    }
    f.s(bound_session_key_);
    f.i(decision_floor_ms_);
    f.b(has_floor_);
    f.u(next_timeline_ordinal_);
    f.b(in_callback_);
    f.u(static_cast<uint64_t>(callback_phase_));
    f.b(preparing_begin_);
    f.b(input_callback_context_.has_value());
    if (input_callback_context_) hash_input_context(f, *input_callback_context_);
    f.b(input_callback_bar_.has_value());
    if (input_callback_bar_) hash_bar(f, *input_callback_bar_);
    f.b(tick_callback_context_.has_value());
    if (tick_callback_context_) hash_tick_context(f, *tick_callback_context_);
    f.b(tick_callback_bar_.has_value());
    if (tick_callback_bar_) hash_bar(f, *tick_callback_bar_);
    hash_coordinate(f, callback_context_.coordinate);
    f.i(callback_context_.decision_floor_ms);
    hash_interval(f, callback_context_.input_interval);
    hash_interval(f, callback_context_.script_interval);
    f.i(callback_context_.sub_index);
    f.i(callback_context_.sub_count);
    f.b(callback_context_.is_terminal_sub_bar);
    f.i(callback_context_.sub_bar_open_ms);
    f.i(callback_context_.script_bar_open_ms);
    hash_driver_statistics(f, callback_context_.driver_statistics);
    // The four session-day facts are not folded, here or in the frames and
    // notifications below: each is a function of the label and calendar this
    // digest already folds and of the run's input around the bar (the kernel session-day integration,
    // present_session_day), so folding them would move every established
    // continuation value for nothing it does not already identify.
    f.b(consuming_request_);
    f.b(draining_notifications_);
    f.b(current_frame_.has_value());
    if (current_frame_) {
        hash_current_point(f, current_frame_->point);
        f.u(current_frame_->acceptance_cutoff);
    }
    f.u(pre_open_birth_point_ordinal_);
    f.i(pre_open_birth_time_ms_);
    f.u(pre_open_births_.size());
    for (const auto& handle : pre_open_births_) hash_handle(f, handle);
    // The open activation grants fold only while one is held, a tag word first
    // so their bits can never read as another optional fold's word: a run that
    // never opens the scope, and every state after the Open the grants were
    // recorded for, keeps its pre-scope continuation identity. The scope's own
    // open bit is call-stack state and never folds.
    if (!activation_births_.empty()) {
        f.u(0x4f50454e41435456ULL);  // "OPENACTV"
        f.u(activation_birth_point_ordinal_);
        f.i(activation_birth_time_ms_);
        f.u(activation_births_.size());
        for (const auto& handle : activation_births_) hash_handle(f, handle);
    }
    f.u(applied_notifications_.size() - notification_head_);
    for (std::size_t i = notification_head_; i < applied_notifications_.size(); ++i) {
        const auto& notification = applied_notifications_[i];
        f.u(notification.history_index);
        f.u(notification.ordinal);
        hash_current_point(f, notification.point);
        // Conditional: only a kernel-originated fill carries a margin receipt,
        // so a host-only queue folds exactly what it folded before L4.
        if (notification.margin_call_index) {
            f.u(1);
            f.u(*notification.margin_call_index);
        }
    }
    f.b(processing_input_);
    f.u(static_cast<uint64_t>(input_mode_));
    f.i(next_interval_index_);
    f.i(next_script_index_);
    // Declared higher-timeframe series carry their own delivery cursors, and
    // a stream's warmup boundary is where its live phase starts -- neither is
    // recoverable from the input count alone. Folded only for a run that
    // declares a series, so every spec without one keeps the pre-subscription
    // continuation identity (the same rule hash_spec's digest follows).
    if (!subscriptions_.empty()) {
        f.i(subscription_warmup_inputs_);
        for (const auto& subscription : subscriptions_) {
            f.u(subscription.index);
            f.b(subscription.lookahead);
            f.b(subscription.latest.has_value());
            if (subscription.latest) hash_bar(f, *subscription.latest);
            f.i(subscription.bucket_first_index);
            f.i(subscription.bucket_first_ms);
            f.u(subscription.projected_bars.size());
            f.u(subscription.projected_cursor);
            // Only a series built from the auxiliary feed has a feed cursor;
            // a series built from the input folds exactly what it did.
            if (subscription.auxiliary) f.u(subscription.auxiliary_cursor);
            // Likewise only an instrument series has its feed cursor.
            if (subscription.instrument) f.u(subscription.instrument_cursor);
        }
    }
    // Bars a realtime stream appended to its declared auxiliary feed are
    // durable input no spec digest covers. Folded only for a run that
    // declares a feed.
    if (auxiliary_tf_) {
        f.u(auxiliary_appended_.size());
        f.u(auxiliary_appended_digest_);
    }
    const native_order::LimitPenetrationPolicy* penetration_policy = nullptr;
    if (const auto* spec = spec_ptr()) {
        f.u(spec_digest(*spec, f.run_base));
        if (requests_.instance_ && spec->limit_fill_penetration_ticks != 0u) {
            penetration_policy = &requests_.instance_->limit_penetration;
            if (penetration_policy->require_at_open || penetration_policy->for_activated_stop) {
                f.s("limit-penetration-policy/v1");
                f.b(penetration_policy->require_at_open);
                f.b(penetration_policy->for_activated_stop != nullptr);
            }
        }
        // L5: the recalculation cadence is durable decision state only for a
        // spec that opted into it. Folding it conditionally keeps a default
        // run's continuation identity byte-identical to the pre-lane tree.
        if (calc_timing_on(*spec)) {
            if (const auto* stretches = fill_stretches(host_state_)) {
                f.s("fill-stretches/v1");
                f.u(stretches->last ? stretches->last->ordinal : 0);
            }
            f.u(recalc_epoch_);
            f.u(recalc_epoch_count_);
            f.u(recalculations_);
            f.u(recalculations_skipped_);
            f.b(partial_has_);
            if (partial_has_) {
                hash_bar(f, partial_);
                f.i(partial_script_open_ms_);
            }
        }
    }
    f.b(staged_ingress_fx_);
    f.b(staged_fx_curve_.has_value());
    if (staged_fx_curve_) f.u(native_fx_curve_digest(*staged_fx_curve_));
    hash_tz_identity(f, tz_identity_);
    f.s(requests_.identity().session_key);
    f.u(requests_.live().size());
    // A resident opening list can require scratch I/O just like a spilled row.
    // Stop at the first failure, even if the authority shares the owner's reader.
    try {
        for (const auto& live : requests_.live()) {
            hash_definition(f, live.definition);
            if (f.read_failure) break;
            if (penetration_policy && penetration_policy->for_activated_stop
                && std::holds_alternative<native_order::StopLimit>(live.request().trigger)
                && penetration_policy->for_activated_stop(
                    penetration_policy->context, live.handle())) {
                f.s("activated-stop-limit-penetration/v1");
            }
            hash_remaining(f, live.remaining);
            hash_authority(f, live.authority);
            if (f.read_failure) break;
            hash_trigger_state(f, live.trigger_state);
            hash_allowance(f, live.allowance);
            hash_pending(f, live.pending);
            // L3b: a placement-time sizing measurement is durable decision
            // state only for the request that froze one. Folding it
            // conditionally keeps every pre-lane request table byte-identical.
            if (live.sizing_units) { f.u(1); f.d(*live.sizing_units); }
            if (live.sizing_scope) { f.u(2); f.d(*live.sizing_scope); }
            if (live.sizing_price) { f.u(3); f.d(*live.sizing_price); }
        }
    } catch (...) {
        f.read_failure = std::current_exception();
    }
    if (f.read_failure) {
        requests_.carry_live_read_failure(std::move(f.read_failure));
        return 0;
    }
    hash_cohorts(f, requests_);
    f.u(cohort_receipts_.count);
    f.u(cohort_receipts_.h);
    // The order core's durable state beyond its tables: the two counters a
    // later command must exceed, the group-effect receipts a later drain
    // consults, and the committed events' compact records.
    f.u(requests_.last_ordinal());
    f.u(requests_.last_incarnation());
    f.u(group_receipts_.count);
    f.u(group_receipts_.h);
    f.u(event_records_.count);
    f.u(event_records_.h);
    // v19-B: the core's chain index, the cohort state the journal window no
    // longer carries. Every replace successor's root folds once, at its
    // commit (note_committed_events); a run that never replaced folds
    // nothing. The issued incarnations are one dense range [1,
    // last_incarnation] under a consumer, which the counter above already
    // folds, and fold here only where they are not: where a re-price kept
    // its handle and took a number no handle was issued under (the
    // handle-preserving reissue change). Then the closed ranges fold as their running digest and the
    // open one as itself, so a read costs the same at any length of run.
    if (chain_roots_.count != 0) {
        f.u(chain_roots_.count);
        f.u(chain_roots_.h);
    }
    {
        const auto& issued = requests_.issued_incarnations();
        const bool dense = issued.empty()
            || (issued.size() == 1 && issued.front().first == 1
                && issued.front().second == requests_.last_incarnation());
        if (!dense) {
            // The ranges closed since the last read fold into the running
            // digest now, each once: only the last range still grows.
            if (issued.size() > issued_ranges_.count + 1) {
                StateFold ranges;
                ranges.run_base = f.run_base;
                ranges.h = issued_ranges_.h;
                for (std::size_t index = issued_ranges_.count; index + 1 < issued.size();
                     ++index) {
                    ranges.u(issued[index].first);
                    ranges.u(issued[index].second);
                }
                issued_ranges_.h = ranges.h;
                issued_ranges_.count = issued.size() - 1;
            }
            f.u(issued.size());
            f.u(issued_ranges_.h);
            f.u(issued.back().first);
            f.u(issued.back().second);
        }
    }
    f.b(current_input_open_.has_value());
    if (current_input_open_) f.i(*current_input_open_);
    f.b(observed_input_cursor_.has_value());
    if (observed_input_cursor_) f.i(*observed_input_cursor_);
    f.b(next_tradable_synthesis_cursor_.has_value());
    if (next_tradable_synthesis_cursor_) f.i(*next_tradable_synthesis_cursor_);
    f.b(last_accepted_input_.has_value());
    if (last_accepted_input_) hash_interval(f, *last_accepted_input_);
    f.b(last_observed_slot_open_.has_value());
    if (last_observed_slot_open_) f.i(*last_observed_slot_open_);
    f.b(last_finalized_input_.has_value());
    if (last_finalized_input_) hash_interval(f, *last_finalized_input_);
    f.b(has_tick_sequence_);
    f.u(last_tick_sequence_);
    f.i(script_.key);
    f.b(script_.has_data);
    f.b(script_.sealed);
    hash_interval(f, script_.interval);
    hash_bar(f, script_.agg);
    f.i(script_.first_open_ms);
    f.i(script_.first_source_time_ms);
    f.i(script_.latest_close_ms);
    f.i(script_.script_index);
    f.i(script_.first_index);
    f.i(script_.last_index);
    f.b(script_.modeled_ohlc);
    f.b(has_forming_);
    if (has_forming_) hash_bar(f, forming_);
    const auto has_tick_volume_extension = [](const TickVolume& volume, double published_volume) {
        return volume.units != 0 || (volume.sum != 0.0 && volume.sum != published_volume)
            || volume.compensation != 0.0 || volume.divisor != 1.0
            || volume.decimal_places != 0 || volume.exact;
    };
    if (input_mode_ == InputMode::ObservedTicks
        && (has_tick_volume_extension(forming_tick_volume_, has_forming_ ? forming_.volume : 0.0)
            || has_tick_volume_extension(partial_tick_volume_, partial_has_ ? partial_.volume : 0.0))) {
        const auto hash_volume = [&f](const TickVolume& volume) {
            f.i(volume.units);
            f.d(volume.sum);
            f.d(volume.compensation);
            f.d(volume.divisor);
            f.i(volume.decimal_places);
            f.b(volume.exact);
        };
        hash_volume(forming_tick_volume_);
        hash_volume(partial_tick_volume_);
        f.b(partial_has_);
        if (partial_has_) {
            hash_bar(f, partial_);
            f.i(partial_script_open_ms_);
        }
    }
    f.b(has_last_price_);
    f.d(last_price_);
    f.i(last_print_time_ms_);
    if (const auto* book = fee_book(host_state_); book && !book->lots.empty()) {
        const auto count = std::count_if(book->lots.begin(), book->lots.end(),
                                         [](const auto& marks) { return marks.has_value(); });
        if (count != 0) {
            f.s("lot-fee-marks/v1");
            f.u(static_cast<uint64_t>(count));
            for (std::size_t index = 0; index < book->lots.size(); ++index) {
                const auto& marks = book->lots[index];
                if (!marks) continue;
                f.u(index);
                f.d(marks->last);
                f.d(marks->least_gain);
            }
        }
    }
    hash_driver_statistics(f, driver_statistics_);
    f.u(static_cast<uint64_t>(pairing_.pairing));
    f.i(pairing_.group_factor);
    if (precommit_digest_.count != 0) {
        f.u(precommit_digest_.count);
        f.u(precommit_digest_.h);
    }
    // L4 durable liquidation state. It exists only under a declared margin
    // model, and folds only there, so no pre-L4 continuation identity moves.
    if (margin_model() != nullptr) {
        if (has_position_margin()) {
            const auto& position = *static_cast<const PositionMarginState*>(host_state_.get());
            f.s("position-margin/v1");
            f.d(position.terms.rate); f.d(position.terms.multiple);
            f.u(position.waiting.sent); f.d(position.waiting.units);
            f.d(position.waiting.price_limit);
        }
        f.b(margin_liquidation_.has_value());
        if (margin_liquidation_) {
            hash_handle(f, margin_liquidation_->handle);
            f.d(margin_liquidation_->level);
            f.d(margin_liquidation_->units);
        }
        f.b(has_margin_path_);
        if (has_margin_path_) {
            hash_bar(f, margin_path_bar_);
            f.b(margin_path_high_first_);
        }
        f.u(margin_point_ordinal_);
        f.u(margin_point_calls_);
        // v19-B: the last two walked driver points' instants, which the FX-roll
        // check reads for its previous point now that no driver log is
        // kept. Only a staged curve reads them, so only it folds them.
        if (staged_fx_curve_) {
            f.u(driver_mark_count_);
            for (std::size_t i = 0; i < driver_mark_count_; ++i) {
                f.u(driver_marks_[i].ordinal);
                f.i(driver_marks_[i].effective_time_ms);
            }
        }
    }
    // L9 durable risk ledger. It exists only under declared risk limits, and
    // folds only there, so no pre-L9 continuation identity moves.
    if (risk_limits() != nullptr) {
        f.b(risk_.has_day);
        if (risk_.has_day) f.i(risk_.day_ordinal);
        f.u(risk_.fills_today);
        f.u(risk_.consecutive_loss_days);
        f.b(risk_.has_peak);
        if (risk_.has_peak) f.d(risk_.peak_equity);
        f.d(risk_.day_open_equity);
        f.d(risk_.day_open_realized);
        f.b(risk_.run_block.has_value());
        if (risk_.run_block) f.u(static_cast<uint64_t>(*risk_.run_block));
        f.b(risk_.day_block.has_value());
        if (risk_.day_block) {
            f.u(static_cast<uint64_t>(*risk_.day_block));
            f.i(risk_.day_block_day);
        }
    }
    if (downcast_engine_) downcast_engine_->price_tick_table().hash_into(f);
    if (downcast_host_) {
        BrokerStateHashSink clocks;
        if (downcast_host_->hash_fixed_security_clocks(clocks)) {
            f.s("native-fixed-security-clocks/v1");
            f.u(clocks.h);
        }
    }
    return f.h;
}

// The spec folds as one word: its digest, taken once per applied spec and run
// generation (the fold folds a run number relative to the run it describes).
// A pure cache of values the continuation folds; forget_spec_digests clears it
// wherever the applied spec changes.
uint64_t NativeExecutionConsumer::spec_digest(const NativeRunSpec& spec,
                                              uint64_t run_base) const noexcept {
    if (!spec_digest_ || spec_digest_run_base_ != run_base) {
        StateFold f;
        f.run_base = run_base;
        hash_spec(f, spec, &spec_bar_digests(spec));
        spec_digest_ = f.h;
        spec_digest_run_base_ = run_base;
    }
    return *spec_digest_;
}

void NativeExecutionConsumer::forget_spec_digests() const noexcept {
    spec_bar_digests_.reset();
    spec_digest_.reset();
}

bool NativeExecutionConsumer::timeframe_args_ok(const std::string& input_tf,
                                                const std::string& script_tf) const {
    const auto* spec = spec_ptr();
    if (!spec) return false;
    if (spec->timeframe_undetected) return input_tf.empty() && script_tf.empty();
    if (!input_tf.empty() && input_tf != spec->input_tf) return false;
    if (!script_tf.empty() && script_tf != spec->script_tf) return false;
    return true;
}

bool NativeExecutionConsumer::spec_undetected_timeframe() const noexcept {
    const auto* spec = spec_ptr();
    return spec && spec->timeframe_undetected;
}

bool NativeExecutionConsumer::spec_tolerant_slot_labels() const noexcept {
    const auto* spec = spec_ptr();
    return spec && spec->slot_label_policy == NativeSlotLabelPolicy::FeedTolerant;
}

bool NativeExecutionConsumer::spec_raw_label_partition() const noexcept {
    return has_undetected_timeframe()
        || (legacy_tolerant_slot_labels()
            && pairing_.pairing == native_calendar::TimeframePairing::Passthrough);
}

void NativeExecutionConsumer::cache_running_policy() noexcept {
    // Derived by the probing path, with the cache still empty.
    running_spec_ = nullptr;
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running) return;
    running_undetected_ = has_undetected_timeframe();
    running_tolerant_labels_ = legacy_tolerant_slot_labels();
    running_raw_labels_ = uses_raw_label_partition();
    running_spec_ = &running->spec;
}

std::optional<native_calendar::NativeInterval>
NativeExecutionConsumer::script_calendar_interval(std::int64_t stamp) const {
    if (!spec_ptr() || has_undetected_timeframe() || !script_tf_.valid())
        return std::nullopt;
    if (uses_raw_label_partition() && !script_period_.source)
        return native_calendar::interval_containing(
            calendar_, script_tf_, input_tf_, stamp, calendar_memo_);
    return script_interval_at(stamp);
}

// A lookup the slot missed: the prior's answer when it is for this instant,
// else a resolution; either way the slot takes the answer as it always did,
// and the answer the slot held becomes the prior (IntervalCache).
std::optional<native_calendar::NativeInterval>
NativeExecutionConsumer::input_interval_resolved(std::int64_t timestamp) const {
    auto& cache = interval_cache_;
    std::optional<native_calendar::NativeInterval> interval;
    if (cache.input_prior.held && cache.input_prior.ts == timestamp) {
        interval = cache.input_prior.interval;
    } else {
        interval = native_calendar::interval_containing(
            calendar_, input_tf_, day_label_origin(timestamp), calendar_memo_);
        if (!interval && legacy_tolerant_slot_labels()) interval = timestamp_partition(timestamp);
    }
    if (cache.input_held) cache.input_prior = {true, cache.input_ts, cache.input_interval};
    cache.input_ts = timestamp;
    cache.input_interval = interval;
    cache.input_held = true;
    return interval;
}

std::optional<native_calendar::NativeInterval>
NativeExecutionConsumer::script_interval_resolved(std::int64_t timestamp) const {
    auto& cache = interval_cache_;
    std::optional<native_calendar::NativeInterval> interval;
    if (cache.script_prior.held && cache.script_prior.ts == timestamp) {
        interval = cache.script_prior.interval;
    } else {
        if (script_period_.source) {
            native_calendar::PeriodBounds bounds;
            if (script_period_.source->period_bounds(
                    timestamp, bounds.open_ms, bounds.next_open_ms))
                interval = native_calendar::interval_containing(
                    calendar_, script_tf_, input_tf_, timestamp, bounds);
        } else {
            interval = native_calendar::interval_containing(
                calendar_, script_tf_, day_label_origin(timestamp), calendar_memo_);
        }
        if (!interval && !script_period_.source && legacy_tolerant_slot_labels())
            interval = timestamp_partition(timestamp);
        // A D bar the installed daily feed dates is labelled by its stamp
        // (prepare_day_labels), and a lookup by that label is the bar's own
        // (day_label_origin); its span, closes and successors stay the
        // calendar's.
        if (interval && !day_labels_.empty()) {
            const auto found = std::lower_bound(
                day_labels_.begin(), day_labels_.end(), interval->open_ms,
                [](const std::pair<std::int64_t, std::int64_t>& entry, std::int64_t open) {
                    return entry.first < open;
                });
            if (found != day_labels_.end() && found->first == interval->open_ms)
                interval->open_ms = found->second;
        }
    }
    if (cache.script_held) cache.script_prior = {true, cache.script_ts, cache.script_interval};
    cache.script_ts = timestamp;
    cache.script_interval = interval;
    cache.script_held = true;
    return interval;
}

// A venue dates its own daily bars. When an intraday input aggregates into
// "D" script bars and the run installs the venue's daily feed (the feed store,
// engine_aux_security.cpp), each of the feed's stamps labels the D bar holding
// the session instant it covers: the stamp itself inside a session, else the
// next session's open -- a stamp in a session break covers the session about
// to open, the instant the store keys the feed's bars by
// (session_covered_instant_ms). OANDA stamps its XAUUSD daily bars at 17:00 ET,
// in the break of the 1800-1700 session, so that D bar is labelled 17:00 ET,
// not the session's 18:00 open; a stamp at the calendar's own open (09:30 ET,
// 17:00 CT, 00:00 UTC) changes nothing. Only the label moves: the bar's span,
// its closes and its successor stay the calendar's, a bar no stamp covers keeps
// the calendar's label, and a bar two stamps cover takes the earlier. A label
// never passes an input bar the run holds: a stamp with an input between it
// and its bar's calendar open labels nothing -- a later stamp would follow the
// bar's own first input (a day that opened late, NSE's 13:45 Muhurat stamp, is
// labelled by it: no input of that day comes before it), an earlier one would
// take an input of another bar. A lookup by a moved label is the bar's own
// (day_label_origin): its intervals, its sub-bars and its session day are the
// calendar's. No daily feed, a calendar or raw-label input, or a script
// timeframe other than one day: no label moves, and no calendar lookup is made.
void NativeExecutionConsumer::prepare_day_labels(const BacktestEngine& engine,
                                                 const Bar* input_bars, int n_input) {
    day_labels_.clear();
    if (!script_tf_.valid() || internal::native_feed_period(script_tf_) != internal::daily_feed_period
        || !input_tf_.is_fixed() || uses_raw_label_partition()) return;
    const std::vector<Bar>* daily = nullptr;
    for (const auto& feed : engine.native_security_feeds_) {
        if (feed.seconds == kSecPerDay && !feed.bars.empty()) {
            if (internal::native_feed_period(feed.tf) != internal::daily_feed_period) continue;
            daily = &feed.bars;
            break;
        }
    }
    if (daily == nullptr) return;
    // The first in-session instant at or after `ms`, walking at most a
    // fortnight of session days.
    const auto covered_instant = [&](std::int64_t ms) -> std::optional<std::int64_t> {
        std::int64_t at = ms;
        for (int guard = 0; guard < 16; ++guard) {
            const auto day = native_calendar::session_day_at(calendar_, at, calendar_memo_);
            if (!day) return std::nullopt;
            for (const auto& span : day->spans) {
                if (span.second > ms) return std::max(ms, span.first);
            }
            if (day->next_origin_ms <= at) return std::nullopt;
            at = day->next_origin_ms;
        }
        return std::nullopt;
    };
    std::int64_t last_open = std::numeric_limits<std::int64_t>::min();
    for (const Bar& bar : *daily) {
        const auto covered = covered_instant(bar.timestamp);
        if (!covered) continue;
        const auto interval = native_calendar::interval_containing(
            calendar_, script_tf_, *covered, calendar_memo_);
        if (!interval || interval->open_ms <= last_open) continue;
        last_open = interval->open_ms;
        if (interval->open_ms == bar.timestamp) continue;
        if (input_bars != nullptr && n_input > 0) {
            const std::int64_t from = std::min(bar.timestamp, interval->open_ms);
            const std::int64_t to = std::max(bar.timestamp, interval->open_ms);
            const Bar* first = std::lower_bound(
                input_bars, input_bars + n_input, from,
                [](const Bar& input, std::int64_t at) { return input.timestamp < at; });
            if (first != input_bars + n_input && first->timestamp < to) continue;
        }
        day_labels_.emplace_back(interval->open_ms, bar.timestamp);
    }
    // A D interval resolved before the labels existed is resolved again.
    if (!day_labels_.empty()) interval_cache_.clear();
}

std::int64_t NativeExecutionConsumer::day_label_origin(std::int64_t timestamp) const {
    if (day_labels_.empty()) return timestamp;
    const auto found = std::lower_bound(
        day_labels_.begin(), day_labels_.end(), timestamp,
        [](const std::pair<std::int64_t, std::int64_t>& entry, std::int64_t label) {
            return entry.second < label;
        });
    if (found != day_labels_.end() && found->second == timestamp && found->first > timestamp)
        return found->first;
    return timestamp;
}

bool NativeExecutionConsumer::validate_undetected_begin(
        BacktestEngine& engine, const NativeBeginArgs& args) {
    if (!has_undetected_timeframe()) return true;
    if (!args.input_tf.empty() || !args.script_tf.empty()) {
        present_refusal(engine, "native undetected timeframe requires empty timeframe arguments",
                        RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
        return false;
    }
    if (args.n >= 2) {
        present_refusal(engine, "native undetected timeframe requires fewer than two bars",
                        RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
        return false;
    }
    if (args.is_stream) {
        present_refusal(engine, "native stream requires a detected timeframe",
                        RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
        return false;
    }
    return true;
}

bool NativeExecutionConsumer::apply_spec(BacktestEngine& engine, const NativeRunSpec& spec) {
    engine.initial_capital_ = spec.initial_capital;
    engine.syminfo_.pointvalue = spec.point_value;
    if (!engine.account_fx_identity_) {
        engine.account_currency_fx_ = spec.account_fx;
        if (staged_fx_curve_) {
            engine.account_currency_fx_timestamps_ = staged_fx_curve_->effective_from_ms;
            engine.account_currency_fx_rates_ = staged_fx_curve_->account_per_quote;
        } else {
            engine.account_currency_fx_timestamps_.clear();
            engine.account_currency_fx_rates_.clear();
        }
    }
    engine.syminfo_.mintick = spec.price_tick;
    engine.commission_type_ = fee_to_commission(spec.fee_kind);
    engine.commission_value_ = spec.fee_value;
    engine.native_quantity_tolerance_ = spec.quantity_tolerance ? *spec.quantity_tolerance : 0.0;
    engine.syminfo_.ticker = spec.ticker;
    engine.syminfo_.tickerid = spec.tickerid;
    engine.syminfo_.type = spec.type;
    engine.syminfo_.currency = spec.currency;
    engine.syminfo_.basecurrency = spec.basecurrency;
    engine.syminfo_.description = spec.description;
    engine.syminfo_.volumetype = spec.volumetype;
    engine.syminfo_.timezone = spec.timezone;
    engine.syminfo_.session = spec.session;
    engine.chart_timezone_ = spec.chart_timezone;
    engine.slippage_ = 0;
    auto parsed_session = native_calendar::parse_session(spec.session, spec.timezone);
    if (!parsed_session) return false;
    intrabar_tf_.reset();
    if (!spec.timeframe_undetected) {
        auto parsed_input = native_calendar::parse_timeframe(spec.input_tf);
        auto parsed_script = native_calendar::parse_timeframe(spec.script_tf);
        if (!parsed_input || !parsed_script) return false;
        input_tf_ = std::move(*parsed_input);
        script_tf_ = std::move(*parsed_script);
    } else {
        input_tf_ = native_calendar::Timeframe{};
        script_tf_ = native_calendar::Timeframe{};
    }
    if (const auto* lower = spec.intrabar.lower()) {
        auto parsed_intrabar = native_calendar::parse_timeframe(lower->tf);
        if (!parsed_intrabar) return false;
        intrabar_tf_ = std::move(*parsed_intrabar);
    }
    calendar_ = std::move(*parsed_session);
    reset_calendar_memos();
    // L9: a CalendarDayInTimezone risk day keys on the plain civil date of the
    // spec's scheduling timezone, which is the trading date of an all-day
    // session there. Built once per run, and only for the basis that needs it.
    risk_day_calendar_.reset();
    if (spec.risk && spec.risk->day_basis == NativeRiskDay::CalendarDayInTimezone) {
        auto plain_day = native_calendar::parse_session("", spec.timezone);
        if (!plain_day) return false;
        risk_day_calendar_ = std::move(*plain_day);
    }
    pairing_ = spec.timeframe_undetected ? native_calendar::TimeframeCompatibility{}
                                         : native_calendar::compatibility(input_tf_, script_tf_);
    tz_identity_ = native_calendar::timezone_identity_descriptor(spec.timezone);
    return true;
}

namespace {

template <typename Word>
inline Word load_word(const char* p) noexcept {
    Word word;
    std::memcpy(&word, p, sizeof word);
    return word;
}

// std::string's own equality -- the same length and the same bytes -- with
// every byte inside one of a few word loads, the last overlapping the word
// before it: no byte loop and no library call. projection_ok runs it over ten
// short strings at every input and callback boundary.
inline bool same_text(const std::string& a, const std::string& b) noexcept {
    const std::size_t n = a.size();
    if (n != b.size()) return false;
    const char* x = a.data();
    const char* y = b.data();
    if (n >= 8) {
        for (std::size_t i = 0; i + 8 < n; i += 8) {
            if (load_word<std::uint64_t>(x + i) != load_word<std::uint64_t>(y + i)) return false;
        }
        return load_word<std::uint64_t>(x + n - 8) == load_word<std::uint64_t>(y + n - 8);
    }
    if (n >= 4) {
        return load_word<std::uint32_t>(x) == load_word<std::uint32_t>(y)
            && load_word<std::uint32_t>(x + n - 4) == load_word<std::uint32_t>(y + n - 4);
    }
    // Three bytes or fewer: the first, the middle and the last are all of them.
    return n == 0 || (x[0] == y[0] && x[n / 2] == y[n / 2] && x[n - 1] == y[n - 1]);
}

}  // namespace

bool NativeExecutionConsumer::same_bytes(const std::string& a, const std::string& b) noexcept {
    return same_text(a, b);
}

bool NativeExecutionConsumer::projection_ok(const BacktestEngine& engine) const {
    const auto* spec = spec_ptr();
    if (!spec) return false;
    if (engine.initial_capital_ != spec->initial_capital) return false;
    if (engine.syminfo_.pointvalue != spec->point_value) return false;
    if (engine.account_fx_identity_) {
        if (spec->account_fx != 1.0 || staged_fx_curve_) return false;
    } else if (engine.account_currency_fx_ != spec->account_fx) return false;
    else if (staged_fx_curve_) {
        if (engine.account_currency_fx_timestamps_ != staged_fx_curve_->effective_from_ms ||
            engine.account_currency_fx_rates_ != staged_fx_curve_->account_per_quote) return false;
    } else if (!engine.account_currency_fx_timestamps_.empty() || !engine.account_currency_fx_rates_.empty()) {
        return false;
    }

    if (engine.syminfo_.mintick != spec->price_tick) return false;
    if (engine.commission_type_ != fee_to_commission(spec->fee_kind)) return false;
    if (engine.commission_value_ != spec->fee_value) return false;
    // The ten strings, in the order they have always been compared.
    using Text = std::pair<std::string SymInfo::*, std::string NativeRunSpec::*>;
    static constexpr Text kSymbolTexts[] = {
        {&SymInfo::ticker, &NativeRunSpec::ticker},
        {&SymInfo::tickerid, &NativeRunSpec::tickerid},
        {&SymInfo::type, &NativeRunSpec::type},
        {&SymInfo::currency, &NativeRunSpec::currency},
        {&SymInfo::basecurrency, &NativeRunSpec::basecurrency},
        {&SymInfo::description, &NativeRunSpec::description},
        {&SymInfo::volumetype, &NativeRunSpec::volumetype},
        {&SymInfo::timezone, &NativeRunSpec::timezone},
        {&SymInfo::session, &NativeRunSpec::session},
    };
    for (const Text& text : kSymbolTexts) {
        if (!same_text(engine.syminfo_.*text.first, spec->*text.second)) return false;
    }
    return same_text(engine.chart_timezone_, spec->chart_timezone);
}

NativeSetupResult NativeExecutionConsumer::configure(BacktestEngine& engine,
                                                     const NativeRunSpec& spec) {
    return configure_spec(engine, &spec, nullptr);
}

NativeSetupResult NativeExecutionConsumer::configure(BacktestEngine& engine,
                                                     NativeRunSpec&& spec) {
    return configure_spec(engine, nullptr, &spec);
}

// Exactly one of `borrowed` and `owned` is set. A borrowed spec is copied at
// the point a candidate is needed; an owned one is the candidate itself.
NativeSetupResult NativeExecutionConsumer::configure_spec(BacktestEngine& engine,
                                                          const NativeRunSpec* borrowed,
                                                          NativeRunSpec* owned) {
    // Every exit consumes pending, including a phase refusal or a digest
    // exception. The active binding is changed only at the Applied commit.
    struct DiscardPending {
        BarViewBinding& pending;
        ~DiscardPending() { pending = {}; }
    } discard{pending_bar_views_};
    const NativeBarViews views = pending_bar_views_.context();
    NativeSetupResult result;
    const NativeRunSpec* prior_spec = nullptr;
    // A refusal for the host's phase judges no field: it is WrongPhase at
    // None, the same word configure_native_fx_curve answers for its phase.
    const NativeRunSpecValidation wrong_phase{NativeRunSpecError::WrongPhase,
                                              NativeRunSpecField::None};
    if (failed() && !recoverable_abort()) {
        result.validation = wrong_phase;
        render(engine, "native host already failed");
        return result;
    }
    if (recoverable_abort()) {
        const auto* aborted = std::get_if<NativeFailed>(&state_);
        if (!aborted || !aborted->spec) {
            result.validation = {NativeRunSpecError::AbortedHostNoReusableRunSpec,
                                 NativeRunSpecField::None};
            render(engine, "native aborted host has no reusable run spec");
            return result;
        }
        prior_spec = &*aborted->spec;
    }
    if (std::holds_alternative<NativeRunning>(state_)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Configure});
        render(engine, "configure refused while running");
        result.validation = wrong_phase;
        return result;
    }
    if (std::holds_alternative<NativeReady>(state_)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Configure});
        render(engine, "configure refused while ready; use a fresh host");
        result.validation = wrong_phase;
        return result;
    }
    std::optional<NativeRunSpec> copied;
    NativeRunSpec& candidate = owned != nullptr ? *owned : copied.emplace(*borrowed);
    const auto validation = native_bar_views_v1::normalize_native_run_spec(candidate, views);
    result.validation = validation;
    if (!validation) {
        fail(engine, NativeFailure{NativeFailureCode::InvalidSpecification,
                                   NativeFailureOperation::Configure});
        render(engine, "native run spec rejected");
        return result;
    }
    if (const auto* completed = std::get_if<NativeCompleted>(&state_)) {
        prior_spec = &completed->spec;
    }
    if (prior_spec) {
        if (candidate.identity.session_key != prior_spec->identity.session_key
            && candidate.identity.session_key != bound_session_key_) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Configure});
            result.validation = {NativeRunSpecError::SessionKeyChangedOnReuse,
                                 NativeRunSpecField::SessionKey};
            render(engine, "native session key cannot change on a reused host");
            return result;
        }
        if (candidate.identity.run_number <= consumed_high_water_) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Configure});
            result.validation = {NativeRunSpecError::RunNumberNotAboveConsumedHighWater,
                                 NativeRunSpecField::RunNumber};
            render(engine, "native run number must exceed consumed high-water");
            return result;
        }
    }
    SpecBarDigests components;
    components.intrabar = native_bar_views_v1::native_intrabar_path_digest(
        candidate.intrabar, views.lower_path);
    if (!candidate.instrument_feeds.empty())
        components.instruments = native_bar_views_v1::native_instrument_feeds_digest(
            candidate.instrument_feeds, views);
    const std::size_t lower_count = views.lower_path == nullptr ? 0 : views.lower_path->count();
    auto parsed_session = native_calendar::parse_session(candidate.session, candidate.timezone);
    if (!parsed_session) {
        fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Configure});
        render(engine, "native calendar parse failed at configure",
               RunFailureCode::symbol_metadata_rejected, {{"field", "session"}});
        return result;
    }
    if (!candidate.timeframe_undetected) {
        auto parsed_input = native_calendar::parse_timeframe(candidate.input_tf);
        auto parsed_script = native_calendar::parse_timeframe(candidate.script_tf);
        if (!parsed_input || !parsed_script) {
            fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Configure});
            render(engine, "native calendar parse failed at configure",
                   RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
            return result;
        }
        input_tf_ = std::move(*parsed_input);
        script_tf_ = std::move(*parsed_script);
    } else {
        input_tf_ = native_calendar::Timeframe{};
        script_tf_ = native_calendar::Timeframe{};
    }
    intrabar_tf_.reset();
    if (const auto* lower = candidate.intrabar.lower()) {
        auto parsed_intrabar = native_calendar::parse_timeframe(lower->tf);
        if (!parsed_intrabar) {
            fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Configure});
            render(engine, "native intrabar timeframe parse failed at configure",
                   RunFailureCode::run_options_rejected, {{"option", "intrabar_timeframe"}});
            return result;
        }
        intrabar_tf_ = std::move(*parsed_intrabar);
    }
    calendar_ = std::move(*parsed_session);
    reset_calendar_memos();
    pairing_ = candidate.timeframe_undetected ? native_calendar::TimeframeCompatibility{}
                                              : native_calendar::compatibility(input_tf_, script_tf_);
    // Direct native FX setup is per-ready-spec as before. C/C++ staged ingress
    // persists across a completed/aborted handle and is reapplied by the next
    // provider begin, so it must survive that provider's configure call.
    if (!staged_ingress_fx_) staged_fx_curve_.reset();
    active_bar_views_ = std::move(pending_bar_views_);
    active_bar_views_.lower_count = lower_count;
    bound_bar_components_ = components;
    detached_bar_views_ = false;
    forget_spec_digests();
    leave_running();
    state_ = NativeReady{std::move(candidate)};
    result.status = NativeSetupStatus::Applied;
    clear_rendered(engine);
    return result;
}

NativeFxCurveSetupResult NativeExecutionConsumer::configure_fx_curve(
        const NativeFxCurve& curve) {
    NativeFxCurveSetupResult result;
    if (!std::holds_alternative<NativeReady>(state_)) {
        result.validation = {NativeFxCurveError::WrongPhase, 0};
        return result;
    }

    result.validation = validate_native_fx_curve(curve);
    if (result.validation.error != NativeFxCurveError::None) return result;

    if (curve.effective_from_ms.empty()) {
        staged_fx_curve_.reset();
        result.status = NativeSetupStatus::Applied;
        return result;
    }

    try {
        std::optional<NativeFxCurve> replacement;
        replacement.emplace(curve);
        staged_fx_curve_.swap(replacement);
    } catch (...) {
        result.validation = {NativeFxCurveError::AllocationFailure, 0};
        return result;
    }
    result.status = NativeSetupStatus::Applied;
    return result;
}

bool NativeExecutionConsumer::begin_ready(BacktestEngine& engine, NativeRunPhase phase,
                                          int64_t initial_floor_ms) {
    auto* ready = std::get_if<NativeReady>(&state_);
    if (!ready) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "native begin requires Ready");
        return false;
    }
    const NativeRunSpec& spec = ready->spec;
    if (bound_session_key_.empty()) bound_session_key_ = spec.identity.session_key;
    else if (spec.identity.session_key != bound_session_key_) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "native session key already bound");
        return false;
    }
    if (spec.identity.run_number <= consumed_high_water_) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "native run number does not exceed high-water");
        return false;
    }
    consumed_high_water_ = spec.identity.run_number;
    if (!apply_spec(engine, spec)) {
        fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Begin});
        render(engine, "native calendar apply failed");
        return false;
    }
    // The continuation names the zone by its identity, and a
    // zone whose resources cannot be read back -- one past any zone file's
    // size, or a POSIX default-DST rule with no posixrules to read -- has none
    // to name. Such a run is refused, never run under an identity-less hash
    // that a run over different zone data would share.
    if (!tz_identity_) {
        fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Begin});
        render(engine, "native timezone identity cannot be derived from its zone data",
               RunFailureCode::symbol_metadata_rejected, {{"field", "timezone"}});
        return false;
    }
    // Capture needs full trade/equity rows or a sink. Check both mode settings
    // before reset/admission and the first host callback.
    if ((engine.report_mode_ == ReportMode::SUMMARY_ONLY
         || engine.pending_equity_report_mode() == ReportMode::SUMMARY_ONLY)
        && !engine.report_sink_state_.enabled
        && (selected_epoch_.observer_registered || selected_epoch_.window_configured)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "unsupported report mode: SUMMARY_ONLY "
                       "(a selected window or execution observer cannot be captured exactly "
                       "under pineforge-report/v1 in this mode: drop it or select FULL; "
                       "bounded capture uses STREAMED with a sink)",
               RunFailureCode::report_mode_unsupported,
               {{"mode", "SUMMARY_ONLY"}, {"contract", "pineforge-report/v1"}});
        return false;
    }
    // The selected epoch's last refusal, before anything is reset: a tracked
    // handle whose generation counter is spent admits no run, so the counter
    // never wraps and the previous closure stays as it was.
    if (selected_epoch_tracked()
        && selected_epoch_.generation_counter == std::numeric_limits<std::uint64_t>::max()) {
        fail(engine,
             NativeFailure{NativeFailureCode::CounterExhausted, NativeFailureOperation::Begin});
        render(engine, "native run generation counter exhausted");
        return false;
    }
    cache_policy_run_ = cache_policy_attempt_;
    scratch_io_policy_run_ = scratch_io_policy_attempt_;
    release_run_command_scratch();
    for (auto& run : run_command_scratch_) run.reset();
    dependency_scratch_stats_ = {};
    run_cache_diagnostics_.begin_run();
    run_warning_records_.clear(); run_warnings_live_.clear();
    run_warnings_json_ = "[]";
    run_warnings_unavailable_ = false;
    engine.reset_run_state();
    engine.runtime_contexts().reset();
    engine.reset_trade_percent_prefix();
    closed_trade_prefix_ = {};
    closed_trade_seal_bar_.reset();
    closed_trade_report_.reset();
    for (std::size_t index = 0; index < sealed_exit_phase_basis_.size(); ++index)
        sealed_exit_phase_basis_[index] = index;
    exit_phases_restarted_ = false;
    // The rows are this attempt's from here on, whether it completes or fails.
    rows_current_ = batch_current_ = true;
    // The generation is admitted here: after the reset and the last refusal,
    // before the first host callback of the run.
    admit_selected_generation(engine);
    // All existing option/bar/calendar refusals precede this read. PLAIN's
    // external declaration is necessary but cannot override the actual
    // admitted cadence, selection, path, or stream family.
    const bool metrics_shape = phase == NativeRunPhase::Batch && !begin_is_stream_
        && !spec.timeframe_undetected && !spec.input_tf.empty()
        && spec.input_tf == spec.script_tf
        && pairing_.pairing == native_calendar::TimeframePairing::Passthrough
        && spec.slot_label_policy == NativeSlotLabelPolicy::FeedTolerant
        && (spec.report_policy == NativeReportPolicy::KernelRecordedAtHostMarks
            || spec.report_policy == NativeReportPolicy::KernelRecorded)
        && (spec.calculation == NativeCalculationTrigger::BarClose
            || spec.calculation == NativeCalculationTrigger::BarCloseAndFills)
        && spec.intrabar.is_none() && spec.subscriptions.empty()
        && !selected_epoch_.window_configured && !selected_epoch_.admitted_selected;
    engine.begin_metrics_streaming_v1(metrics_shape);
    if (phase != NativeRunPhase::Batch)
        engine.metrics_streaming_.receipt.route_reason =
            metrics::MetricsRouteReasonV1::LiveSnapshot;
    engine.begin_report_sink();
    // RULING A48: the host's closing-row excursion capability is wired once
    // per run; the kernel then keeps no excursion model of its own.
    if (auto* excursion_owner = native_host(engine)) {
        if (excursion_owner->owns_lot_excursions()) {
            engine.lot_excursion_hook_ =
                [excursion_owner](const ClosedLotExcursionFacts& facts) {
                    return excursion_owner->closed_lot_excursion(facts);
                };
        }
    }
    engine.diag_input_bars_processed_ = 0;
    engine.diag_script_bars_processed_ = 0;
    // The magnifier counters are kernel report facts. The Pine adapter may
    // still mirror them from its callback context, but a bare host gets the
    // same values from this generic driver.
    engine.diag_magnifier_sub_bars_processed_ = 0;
    engine.diag_magnifier_sample_ticks_processed_ = 0;
    // Report-only: did this spec declare an intrabar path? The consumer walks
    // that path (driver_statistics_.intrabar_path_enabled below) for any host.
    engine.bar_magnifier_enabled_ = !spec.intrabar.is_none();
    const auto limit_penetration_policy = requests_.instance_
        ? std::exchange(requests_.instance_->staged_limit_penetration, {})
        : native_order::LimitPenetrationPolicy{};
    const auto close_order = requests_.instance_
        ? requests_.instance_->staged_close_order : native_order::CloseOrder::OwnFirst;
    whole_tick_fills_ = price_grid_on(spec)
        || (requests_.instance_ && requests_.instance_->staged_whole_tick_fills);
    requests_ = native_order::WorkingRequestCore(spec.identity,
        cache_policy_run_.successor_root_pages,
        cache_policy_run_.receipt_tail_pages,
        cache_policy_run_.chain_segment_pages);
    requests_.instance_->limit_penetration = limit_penetration_policy;
    requests_.instance_->quantity_step = spec.quantity_grid.value_or(0.0);
    requests_.set_close_order(close_order);
    requests_.instance_->trigger_tick = grid_threshold(spec).tick;
    const auto& slab = engine.scratch_table_run_.slab;
    run_live_order_ids_limit_ = slab ? slab->live_order_ids_limit() : 0;
    requests_.bind_scratch_slab(slab);
    host_cache_.reset();
    clear_cohort_target_cache();
    terminal_receipt_high_water_ = 0;
    events_acknowledged_ = false;
    acknowledged_through_ = 0;
    dropped_commands_ = 0;
    dropped_drivers_ = 0;
    dropped_accounts_ = 0;
    next_timeline_ordinal_ = 1;
    decision_floor_ms_ = initial_floor_ms;
    has_floor_ = true;
    input_mode_ = InputMode::Unselected;
    current_frame_.reset();
    callback_phase_ = CallbackPhase::None;
    pre_open_birth_point_ordinal_ = 0;
    pre_open_birth_time_ms_ = 0;
    pre_open_births_.clear();
    open_activation_scope_ = false;
    activation_birth_point_ordinal_ = 0;
    activation_birth_time_ms_ = 0;
    activation_births_.clear();
    applied_notifications_.clear();
    notification_head_ = 0;
    consuming_request_ = false;
    draining_notifications_ = false;
    next_interval_index_ = 0;
    next_script_index_ = 0;
    current_input_open_.reset();
    observed_input_cursor_.reset();
    next_tradable_synthesis_cursor_.reset();
    last_accepted_input_.reset();
    last_observed_slot_open_.reset();
    last_finalized_input_.reset();
    last_tick_sequence_ = 0;
    has_tick_sequence_ = false;
    script_ = ScriptBucket{};
    has_forming_ = false;
    forming_tick_volume_ = TickVolume{};
    partial_tick_volume_ = TickVolume{};
    has_last_price_ = false;
    // Stream print state is run-scoped: a reused host must not carry the
    // previous run's last print into the next run's decision coordinates
    // (source_price_time/effective_time fallbacks) or its continuation digest.
    last_price_ = 0.0;
    last_print_time_ms_ = 0;
    driver_log_.clear();
    account_log_.clear();
    // v19-B: a log the run's retention does not keep holds no storage either
    // (a reservation made before this begin, for another retention, is
    // returned here).
    const NativeEventRetention kept = retention_override_.value_or(spec.event_retention);
    if (kept != NativeEventRetention::Full) {
        std::vector<NativeDriverPoint>().swap(driver_log_);
    }
    if (kept == NativeEventRetention::Window) {
        std::vector<NativeAccountObservation>().swap(account_log_);
    }
    last_driver_ordinal_ = 0;
    last_account_ordinal_ = 0;
    driver_marks_ = {};
    driver_mark_count_ = 0;
    applied_events_ = 0;
    // The v19 running digests restart with the request core they cover and
    // with the closed rows reset_run_state cleared above.
    event_records_.reset();
    group_receipts_.reset();
    cohort_receipts_.reset();
    chain_roots_.reset();
    issued_ranges_.reset();
    closed_rows_digest_ = BrokerStateHashSink{}.h;
    closed_rows_digested_ = 0;
    closed_rows_final_ = 0;
    if (streams_closed_rows(engine)) {
        closed_row_prefix_.clear();
        closed_trade_report_ = std::make_unique<ClosedTradeReport>(engine.initial_capital_);
    } else {
        closed_row_prefix_.clear();
    }
    engine.trades_.set_scratch_directory(engine.report_sink_state_.scratch_dir);
    // Reset above closed the previous generation before its new allowance is
    // applied. Sink and array runs share the same internal default.
    cache_policy_run_.apply_ledger_cache(engine.trades_);
    precommit_digest_.reset();
    margin_liquidation_.reset();
    has_margin_path_ = false;
    margin_path_bar_ = Bar{};
    margin_path_high_first_ = false;
    margin_point_ordinal_ = 0;
    margin_point_calls_ = 0;
    risk_ = RiskLedger{};
    driver_statistics_ = NativeDriverStatistics{};
    driver_statistics_.intrabar_path_enabled = !spec.intrabar.is_none();
    clear_partial();
    calculating_bar_ = Bar{};
    calculating_bar_has_ = false;
    point_epoch_ = 0;
    recalc_epoch_ = 0;
    recalc_epoch_count_ = 0;
    recalculations_ = 0;
    recalculations_skipped_ = 0;
    reset_match_counters();
    ambient_installs_ = 0;
    carried_settlements_ = 0;
    callback_context_ = NativeDecisionContext{};
    callback_context_.driver_statistics = driver_statistics_;
    input_callback_context_.reset();
    input_callback_bar_.reset();
    tick_callback_context_.reset();
    tick_callback_bar_.reset();
    // The begin input, borrowed for the length of this call, is consumed once
    // by the series registration at the end of this function.
    const Bar* const begin_bars = begin_bars_;
    const int begin_n = begin_n_;
    const bool begin_is_stream = begin_is_stream_;
    begin_bars_ = nullptr;
    begin_n_ = 0;
    begin_is_stream_ = false;
    state_ = NativeRunning{std::move(ready->spec), phase};
    cache_running_policy();
    if (!check_abort_or_projection(engine, NativeFailureOperation::Begin)) return false;
    if (phase == NativeRunPhase::Batch && !check_sigterm_abort(engine, false)) return false;
    // The host's opaque state is dropped here: after the final pre-host check has
    // passed and before the run-begin callback, so state the host adopts from
    // on_native_run_begin or later survives this run. A begin that returns before
    // this line never reaches it. Not hashed; no switch.
    host_state_.reset();
    // The previous run's declared series are torn down BEFORE the host's
    // run-begin callback: whatever evaluator states that callback registers
    // -- even ones identical to the kernel's last registration, as a host
    // moving a series from the kernel's drive to its own does -- are the
    // host's and are never mistaken for the kernel's tail. This run's
    // declaration is registered after the callback (below).
    clear_timeframe_subscriptions(engine);
    provision_run_command_scratch_for_run(); // Both command stores are run-owned before the callback.
    if (auto* host = native_host(engine)) {
        in_callback_ = true;
        in_run_begin_ = true;
        try {
            detail::MapPairLimitScope map_policy(map_pair_limit_);
            const int before_first_bar = -1;
            detail::MapBarContextScope map_bar(&before_first_bar);
            host->on_native_run_begin();
        } catch (const std::exception& e) {
            in_callback_ = false;
            in_run_begin_ = false;
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback});
            render_exception(engine, e);
            return false;
        } catch (...) {
            in_callback_ = false;
            in_run_begin_ = false;
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback});
            render_unclassified(engine, "native callback exception");
            return false;
        }
        in_callback_ = false;
        in_run_begin_ = false;
        if (!check_abort_or_projection(engine, NativeFailureOperation::Callback)) return false;
    }
    // Declared higher-timeframe series are wired LAST, after the host's own
    // run-begin work. A host that registers its evaluators there (a generated
    // configure_security_evaluators() opens with security_eval_states_.clear())
    // would otherwise erase the kernel's registration, and a host that names
    // its series through declare_timeframe_subscriptions() has only just named
    // them -- the staged spec the registration reads back is the list that
    // call left. Installing their authoritative bars still goes through the
    // ordinary public feed setter, whose in-run mutation refusal is inert for
    // exactly this kernel-owned wiring (refuse_source_mutation).
    if (const auto* running = spec_ptr()) {
        // Install inside any fill stretches the host requested at run begin.
        // Prime small books here; larger ones grow before settlement and
        // retain that capacity even when the position goes flat.
        if (running->fee_value > 0 && !engine.lot_excursion_hook_) {
            auto book = std::make_unique<FeeBook>();
            book->lots.reserve(8);
            auto& slot = stretch_payload(host_state_);
            book->host = std::move(slot);
            slot = std::move(book);
        }
        if (!begin_timeframe_subscriptions(engine, *running, begin_bars, begin_n,
                                           begin_is_stream)) {
            return false;
        }
    }
    // Every feed this run reads is installed by now, the host's and the
    // declared series' alike: the daily feed's stamps label the D bars.
    prepare_day_labels(engine, begin_bars, begin_n);
    return true;
}

bool NativeExecutionConsumer::preflight_bars(BacktestEngine& engine, const Bar* bars, int n,
                                             bool stream, bool preserve_status) {
    const auto* spec = spec_ptr();
    if (!spec) {
        present_refusal(engine, "native preflight requires a staged spec");
        return false;
    }
    const auto result = preflight_native_inputs(
        *spec, bars, n,
        stream ? NativeInputPolicy::StreamWarmup : NativeInputPolicy::Batch);
    if (result) return true;
    const int status_before = engine.last_run_status_;
    const auto refuse = [&](const char* text,
                            RunFailureCode code = RunFailureCode::engine_invariant,
                            const RunFailureArgs& args = {}) {
        present_refusal(engine, text, code, args);
        if (preserve_status) engine.last_run_status_ = status_before;
    };
    // A refused bar is chart_bars_rejected: its row in the caller's array
    // (the request's own bars), the field the text names and the closed
    // reason its detail states.
    const auto indexed = [&](const char* field, const char* detail, const char* reason) {
        std::string message = "bar[" + std::to_string(result.index) + "]." + field;
        if (detail) message += detail;
        refuse(message.c_str(), RunFailureCode::chart_bars_rejected,
               {{"index", result.index}, {"field", field}, {"reason", reason}});
    };
    const auto timestamped = [&](const char* detail, const char* reason) {
        indexed("timestamp", detail, reason);
    };
    switch (result.error) {
    case NativeInputPreflightError::NullArray:
        // The warmup stage names itself so an invalid warmup request still
        // carries the warmup word through the generic field/index renderer.
        refuse(stream ? "native warmup bars require a non-null array"
                      : "native bars require a non-null array");
        break;
    case NativeInputPreflightError::InvalidCount:
        refuse(stream ? "native warmup bar count is invalid"
                      : "native bar count is invalid");
        break;
    case NativeInputPreflightError::StructuralInvalid:
        if (bars != nullptr && result.index >= 0 && result.index < n) {
            const Bar& bar = bars[result.index];
            if (!std::isfinite(bar.open)) {
                indexed("open", " must be finite", "not_finite");
            } else if (!std::isfinite(bar.high)) {
                indexed("high", " must be finite", "not_finite");
            } else if (!std::isfinite(bar.low)) {
                indexed("low", " must be finite", "not_finite");
            } else if (!std::isfinite(bar.close)) {
                indexed("close", " must be finite", "not_finite");
            } else if (bar.open < 0.0 && stream) {
                indexed("open", " must be non-negative", "negative");
            } else if (bar.high < 0.0 && stream) {
                indexed("high", " must be non-negative", "negative");
            } else if (bar.low < 0.0 && stream) {
                indexed("low", " must be non-negative", "negative");
            } else if (bar.close < 0.0 && stream) {
                indexed("close", " must be non-negative", "negative");
            } else if (bar.low > std::min(bar.open, bar.close)) {
                indexed("low", " must not exceed open or close", "low_above_body");
            } else if (bar.high < std::max(bar.open, bar.close)) {
                indexed("high", " must not be below open or close", "high_below_body");
            } else if (std::isnan(bar.volume)
                       || (std::isfinite(bar.volume) && bar.volume >= 0.0)) {
                // A valid volume: the spec refused something else (a
                // non-positive price); the text keeps its volume wording.
                std::string message = "bar[" + std::to_string(result.index)
                    + "].volume must be non-negative finite or NaN (unavailable)";
                refuse(message.c_str(), RunFailureCode::chart_bars_rejected,
                       {{"index", result.index}, {"reason", "structural"}});
            } else {
                indexed("volume", " must be non-negative finite or NaN (unavailable)",
                        "volume_invalid");
            }
        } else {
            refuse("native bar failed structural validation",
                   RunFailureCode::chart_bars_rejected, {{"reason", "structural"}});
        }
        break;
    case NativeInputPreflightError::Unaligned:
        timestamped(" is not aligned to the configured calendar", "not_aligned");
        break;
    case NativeInputPreflightError::OffGridLabel:
        if (spec->slot_label_policy == NativeSlotLabelPolicy::Canonical) {
            refuse(
                "native confirmed bar timestamp is not a canonical slot label",
                RunFailureCode::chart_bars_rejected,
                {{"index", result.index}, {"field", "timestamp"},
                 {"reason", "not_canonical_slot"}});
        } else {
            timestamped(" is not a canonical slot label", "not_canonical_slot");
        }
        break;
    case NativeInputPreflightError::NotStrictlyIncreasing:
        timestamped(" must be strictly increasing", "not_increasing");
        break;
    case NativeInputPreflightError::OverlappingSlot:
        timestamped(" overlaps the previous input slot", "overlaps_previous_slot");
        break;
    case NativeInputPreflightError::InSessionGap:
        timestamped(" follows an in-session gap", "in_session_gap");
        break;
    case NativeInputPreflightError::CalendarFailure:
        refuse("native calendar parse failed during input preflight");
        break;
    case NativeInputPreflightError::TimestampDeltaOverflow:
        timestamped(" delta exceeds int64 range", "delta_overflow");
        break;
    case NativeInputPreflightError::None:
        break;
    }
    return false;
}

bool NativeExecutionConsumer::preflight_intrabar_path(BacktestEngine& engine) {
    const auto* spec = spec_ptr();
    if (!spec || spec->intrabar.is_none() || spec->intrabar.synthesized_path()) return true;
    const auto& lower = *spec->intrabar.lower();
    const auto* source = active_bar_views_.lower_path.get();
    const auto count = source ? active_bar_views_.lower_count : lower.bars.size();
    if (!intrabar_tf_ || count > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        present_refusal(engine, "native intrabar path timeframe or bar count is invalid",
                        RunFailureCode::run_options_rejected, {{"option", "intrabar_path"}});
        return false;
    }
    // preflight_native_inputs reads the calendar and tolerance facts alone, so
    // the copy it is handed is taken with the Ready spec's other-instrument
    // feeds swapped out (and back) rather than duplicated.
    NativeRunSpec path_spec = [&] {
        auto* ready = std::get_if<NativeReady>(&state_);
        if (ready == nullptr || &ready->spec != spec) return *spec;
        struct Aside {
            std::vector<NativeInstrumentFeed>& home;
            std::vector<NativeInstrumentFeed> held;
            ~Aside() { home.swap(held); }
        } aside{ready->spec.instrument_feeds, {}};
        aside.home.swap(aside.held);
        return ready->spec;
    }();
    path_spec.input_tf = lower.tf;
    path_spec.script_tf = lower.tf;
    if (source != nullptr) {
        // Each batch repeats its predecessor's final row. Every structural,
        // calendar and adjacent-pair judgement is therefore the vector's.
        // The noexcept visitor transports exceptions back out of the walk.
        struct Chunks {
            const NativeRunSpec& spec;
            std::array<Bar, 256> buffer{};
            int used = 0;
            std::size_t seen = 0, expected;
            bool valid = true;
            std::exception_ptr exception;
            bool judge() noexcept {
                try {
                    valid = static_cast<bool>(preflight_native_inputs(
                        spec, used == 0 ? nullptr : buffer.data(), used, NativeInputPolicy::Batch));
                } catch (...) { exception = std::current_exception(); return false; }
                return valid;
            }
        } chunks{path_spec, {}, 0, 0, count, true, {}};
        const bool complete = source->for_each([](void* context, const Bar& bar) noexcept {
            auto& chunk = *static_cast<Chunks*>(context);
            if (chunk.seen == chunk.expected) return false;
            ++chunk.seen;
            chunk.buffer[static_cast<std::size_t>(chunk.used++)] = bar;
            if (chunk.used != static_cast<int>(chunk.buffer.size())) return true;
            if (!chunk.judge()) return false;
            chunk.buffer[0] = chunk.buffer.back();
            chunk.used = 1;
            return true;
        }, &chunks);
        if (chunks.exception) std::rethrow_exception(chunks.exception);
        if (chunks.valid && (!complete || chunks.seen != count))
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "lower source count and preflight walk disagree");
        if (chunks.valid) (void)chunks.judge();
        if (chunks.exception) std::rethrow_exception(chunks.exception);
        if (chunks.valid) return true;
        present_refusal(engine, "native intrabar path failed validation",
                        RunFailureCode::run_options_rejected, {{"option", "intrabar_path"}});
        return false;
    }
    const auto result = preflight_native_inputs(
        path_spec, lower.bars.empty() ? nullptr : lower.bars.data(),
        static_cast<int>(lower.bars.size()), NativeInputPolicy::Batch);
    if (result) {
        active_bar_views_.lower_count = count;
        return true;
    }
    present_refusal(engine, "native intrabar path failed validation",
                    RunFailureCode::run_options_rejected, {{"option", "intrabar_path"}});
    return false;
}

void NativeExecutionConsumer::exhaust_ordinals() {
    // An exhausted counter is an engine invariant (run-failure codes).
    throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                     "native timeline ordinal exhausted");
}

void NativeExecutionConsumer::raise_floor(int64_t t) {
    if (!has_floor_ || t > decision_floor_ms_) {
        decision_floor_ms_ = t;
        has_floor_ = true;
    }
}

NativeCoordinate NativeExecutionConsumer::coordinate_from(
        const native_calendar::NativeInterval& interval,
        int script_index, int input_index, int64_t effective,
        NativePriceProvenance provenance,
        NativePathPhase phase) const {
    NativeCoordinate c;
    c.interval_index = script_index;
    c.input_interval_index = input_index;
    c.open_ms = interval.open_ms;
    c.eligible_open_ms = interval.eligible_open_ms;
    c.last_traded_close_ms = interval.last_traded_close_ms;
    c.next_period_open_ms = interval.next_period_open_ms;
    c.next_input_open_ms = interval.next_input_open_ms;
    c.effective_time_ms = effective;
    c.source_price_time_ms = effective;
    c.provenance = provenance;
    c.path_phase = phase;
    return c;
}

int NativeExecutionConsumer::script_index_for_input(
        const native_calendar::NativeInterval& interval) const noexcept {
    const auto script = script_interval_at(interval.open_ms);
    if (script && script_.has_data && script_.key == script->open_ms)
        return script_.script_index;
    return next_script_index_;
}

void NativeExecutionConsumer::record_driver(const NativeDriverPoint& point) {
    // Every driver point is a point the journal window may close at under the
    // stress switch (set_retire_every_point); by default it closes at
    // script-bar boundaries only.
    if (retire_every_point_) retire_journal();
    // FX rolls compare successive walked path points. A synchronous current
    // execution has its own cursor (sometimes at the decision floor ahead of
    // this path point), so it cannot become the path's FX predecessor.
    if (point.coordinate.provenance != NativePriceProvenance::CurrentExecution) {
        driver_marks_[0] = driver_marks_[1];
        driver_marks_[1] = DriverMark{point.coordinate.ordinal, point.coordinate.effective_time_ms};
        if (driver_mark_count_ < 2) ++driver_mark_count_;
    }
    last_driver_ordinal_ = point.coordinate.ordinal;
    // The driver log is an owning readback surface (native_events), kept only
    // under NativeEventRetention::Full; since v19 no hash folds it.
    if (retention() == NativeEventRetention::Full) driver_log_.push_back(point);
    else ++dropped_drivers_;
}

void NativeExecutionConsumer::reserve_driver_log(std::size_t expected_points) {
    // The driver log alone. The command history is sized by pump_batch from
    // what the batch records; a reservation made here before begin_ready
    // never reached a run anyway, since begin_ready resets the request core.
    // A run that keeps no driver points reserves none.
    if (retention() != NativeEventRetention::Full) return;
    if (expected_points > driver_log_.max_size()) {
        throw std::length_error("native driver-log capacity exhausted");
    }
    if (expected_points > driver_log_.capacity()) driver_log_.reserve(expected_points);
}

NativeEventRetention NativeExecutionConsumer::retention() const noexcept {
    if (retention_override_) return *retention_override_;
    const auto* spec = spec_ptr();
    return spec ? spec->event_retention : NativeEventRetention::Window;
}

// Close the window at each script bar (each driver point under stress), up to
// the host's acknowledgement, or everything for a callback-only host. Queued
// applied notifications, including the current one, pin their causes; the core
// also pins live deferred chains. Event and group-receipt folds run at commit,
// before this retires either journal rows or their group-effect keys.
void NativeExecutionConsumer::retire_journal() noexcept {
    if (retention() != NativeEventRetention::Window || failed()) return;
    uint64_t through = events_acknowledged_ ? acknowledged_through_
                                            : std::numeric_limits<uint64_t>::max();
    for (const auto& notification : applied_notifications_) {
        if (notification.ordinal == 0) return;
        through = std::min(through, notification.ordinal - 1);
    }
    const std::size_t retired = requests_.retire_history(through);
    // A host that has acknowledged retires only what it acknowledged; before
    // any acknowledgement every retired command leaves unread.
    if (!events_acknowledged_) dropped_commands_ += retired;
#ifndef NDEBUG
    if (group_receipts_.count != requests_.group_effect_receipt_count()) std::abort();
#endif
}

const NativeExecutionConsumer::FeeMarks* NativeExecutionConsumer::fee_marks(
        std::size_t index) const noexcept {
    const auto* book = fee_book(host_state_);
    if (!book || index >= book->lots.size()) return nullptr;
    const auto& marks = book->lots[index];
    return marks ? &*marks : nullptr;
}

void NativeExecutionConsumer::clear_fee_marks() noexcept {
    if (auto* book = fee_book(host_state_)) book->lots.clear();
}

void NativeExecutionConsumer::forget_fee_marks(std::size_t index) noexcept {
    auto* book = fee_book(host_state_);
    if (book && index < book->lots.size())
        book->lots.erase(book->lots.begin() + static_cast<std::ptrdiff_t>(index));
}

void NativeExecutionConsumer::apply_excursion(
        BacktestEngine& engine, double price, Mark kind) {
    // RULING A48: a host that declared ownership of per-lot excursion
    // accounting samples its own lots, so the kernel keeps no excursion
    // model for this run — neither at a matched trigger price nor at any
    // point of the delivered path.
    if (engine.pyramid_entries_.empty() || engine.lot_excursion_hook_) return;
    const bool fill = kind == Mark::Fill || kind == Mark::OpeningFill;
    if (!fill && whole_tick_fills_) price = engine.round_to_mintick(price);
    if (!std::isfinite(price)) return;
    const bool is_long = engine.position_side_ == PositionSide::LONG;
    auto& lots = engine.pyramid_entries_;
    auto* book = fee_book(host_state_);
    const std::size_t end = lots.size() - (kind == Mark::OpeningFill ? 1 : 0);
    if (book && kind == Mark::OpeningFill && lots.back().entry_commission_account > 0) {
        book->lots.resize(lots.size());
        book->lots[end] = FeeMarks{lots.back().price};
    }
    for (std::size_t i = kind == Mark::NewestLook ? end - 1 : 0; i < end; ++i) {
        auto& lot = lots[i];
        const double move = is_long ? price - lot.price : lot.price - price;
        if (book && i < book->lots.size() && book->lots[i]) {
            auto& marks = book->lots[i];
            if (fill && price == marks->last) continue;
            if (move > 0.0) {
                marks->last = price;
                marks->least_gain = std::min(marks->least_gain, move);
            } else {
                // The gross adverse extreme now gives the exact loss
                // before fees. No positive price floor is needed.
                marks.reset();
            }
        }
        const double fav = move * lot.qty;
        lot.max_runup = std::max(lot.max_runup, std::max(0.0, fav));
        lot.max_drawdown = std::max(lot.max_drawdown, std::max(0.0, -fav));
        // The sampled copy, kept only once a host has re-expressed the
        // carried pair (PyramidEntry::sampled_max_runup): the same sample.
        if (!std::isnan(lot.sampled_max_runup))
            lot.sampled_max_runup = std::max(lot.sampled_max_runup, std::max(0.0, fav));
        if (!std::isnan(lot.sampled_max_drawdown))
            lot.sampled_max_drawdown = std::max(lot.sampled_max_drawdown, std::max(0.0, -fav));
    }
}

native_order::DriverEligibilityClass NativeExecutionConsumer::classify_driver(
        const NativeDriverPoint& point, bool continuous) const noexcept {
    using Class = native_order::DriverEligibilityClass;
    switch (point.coordinate.provenance) {
    case NativePriceProvenance::CurrentExecution:
        return Class::CurrentExecution;
    case NativePriceProvenance::ObservedPrint:
        return Class::ObservedPrint;
    case NativePriceProvenance::CarriedOpen:
        return Class::CarriedOpen;
    case NativePriceProvenance::AfterCalculationClose:
        return input_mode_ == InputMode::ObservedTicks
            ? Class::TickAfterCalculation
            : Class::ConfirmedAfterCalculationClose;
    case NativePriceProvenance::ModeledOHLCOpen:
        return Class::ConfirmedOpen;
    case NativePriceProvenance::Confirmed:
        return continuous ? Class::ConfirmedExcursion : Class::ConfirmedOpen;
    case NativePriceProvenance::ModeledOHLCClose:
        return continuous ? Class::ConfirmedExcursion : Class::ConfirmedAfterCalculationClose;
    case NativePriceProvenance::PartialFinalized:
    case NativePriceProvenance::Calculation:
        return Class::ConfirmedAfterCalculationClose;
    }
    return static_cast<Class>(255); // unknown is never an observed print
}

native_order::MatchCursor NativeExecutionConsumer::make_cursor(
        const NativeDriverPoint& point, double t) const noexcept {
    native_order::MatchCursor cursor;
    cursor.point = point.coordinate;
    cursor.t = t;
    return cursor;
}

native_order::PositionIdentity NativeExecutionConsumer::read_position(
        const BacktestEngine& engine) const {
    if (engine.position_side_ == PositionSide::FLAT || engine.pyramid_entries_.empty()
        || engine.position_cycle_seq_ <= 0) {
        return native_order::PositionFlat{};
    }
    const native_order::Side side = engine.position_side_ == PositionSide::SHORT
        ? native_order::Side::Short : native_order::Side::Long;
    return native_order::PositionNonflat{engine.position_cycle_seq_, side};
}

native_order::OpeningObservation NativeExecutionConsumer::read_opening(
        const BacktestEngine& engine, const native_order::RequestHandle& opening,
        int64_t cycle) const {
    native_order::OpeningObservation out;
    out.queried_opening = opening;
    out.queried_cycle = cycle;
    out.current_position = read_position(engine);
    out.has_live_matching_lot = false;
    if (opening.run != requests_.identity()) return out;
    if (cycle != engine.position_cycle_seq_ || engine.position_cycle_seq_ <= 0) return out;
    if (engine.position_side_ == PositionSide::FLAT) return out;
    for (const auto& lot : engine.pyramid_entries_) {
        if (lot.entry_incarnation == opening.incarnation) {
            out.has_live_matching_lot = true;
            break;
        }
    }
    return out;
}

native_order::TargetObservation NativeExecutionConsumer::read_target(
        const BacktestEngine& engine, const native_order::LiveRequest* live) const {
    native_order::TargetObservation out;
    std::vector<native_order::RequestHandle> handles;
    read_target_into(engine, live, out, handles);
    return out;
}

// read_target, written over `out` (and the cohort's lot handles over
// `handles`) so a caller that keeps both reuses their capacity (the
// trigger-band and scratch reuse). Every field of `out` is rewritten.
void NativeExecutionConsumer::read_target_into(
        const BacktestEngine& engine, const native_order::LiveRequest* live,
        native_order::TargetObservation& out,
        std::vector<native_order::RequestHandle>& handles) const {
    PF_COHORT_WORK(Target); out.current_position = read_position(engine);
    out.opening.reset();
    out.openings.clear();
    if (!live) return;
    if (const auto* opening = std::get_if<native_order::OpeningClose>(&live->authority)) {
        out.opening = read_opening(engine, opening->opening, opening->cycle);
    } else if (const auto* openings = std::get_if<native_order::OpeningsClose>(&live->authority)) {
        read_openings_into(engine, openings->openings, openings->cycle, out.openings,
                           openings->external_openings.get());
    } else if (const auto* cohort = std::get_if<native_order::CohortClose>(&live->authority)) {
        const auto cohort_handle = cohort->cohort; const auto* position = std::get_if<native_order::PositionNonflat>(&out.current_position);
        if (!position || read_indexed_cohort_target(engine, cohort_handle, *position, out.openings)) return;
        handles.clear();
        handles.reserve(engine.pyramid_entries_.size());
        for (const auto& lot : engine.pyramid_entries_) { PF_COHORT_WORK(TargetLot);
            native_order::RequestHandle handle{requests_.identity(), lot.entry_incarnation};
            if (requests_.cohort_contains(cohort_handle, handle)) {
                handles.push_back(std::move(handle));
            }
        }
        read_openings_into(engine, handles, position->cycle, out.openings);
        // An opening that filled in several slices holds one lot per slice.
        // The roster selects each opening once -- settlement closes all of its
        // lots and refuses an opening named twice -- and the rows arrive in
        // incarnation order, so one opening's rows sit together.
        out.openings.erase(std::unique(out.openings.begin(), out.openings.end(),
                                       [](const auto& a, const auto& b) {
                                           return a.queried_opening == b.queried_opening;
                                       }),
                           out.openings.end());
    } else if (const auto* bind = std::get_if<native_order::BindOpenings>(&live->request().owner)) {
        read_openings_into(engine, bind->openings, bind->cycle, out.openings,
                           bind->external_openings.get());
    } else if (const auto* bind = std::get_if<native_order::BindOpening>(&live->request().owner)) {
        out.opening = read_opening(engine, bind->opening, bind->cycle);
    }
}

// cohort_side and request_is_buy for the matcher, reading the target into its
// scratch (match_target_): the same values, without a target built per read.
// match_path and observe_trails are the only callers, and neither holds the
// scratch across a call to either.
std::optional<native_order::Side> NativeExecutionConsumer::scratch_cohort_side(
        const BacktestEngine& engine, const native_order::LiveRequest& live) {
    if (!std::holds_alternative<native_order::CohortClose>(live.authority)) {
        return std::nullopt;
    }
    read_target_into(engine, &live, match_target_, match_target_handles_);
    for (const auto& opening : match_target_.openings) {
        if (!opening.has_live_matching_lot) continue;
        if (const auto* position = std::get_if<native_order::PositionNonflat>(
                &opening.current_position)) {
            return position->side;
        }
    }
    return std::nullopt;
}

bool NativeExecutionConsumer::scratch_request_is_buy(
        const BacktestEngine& engine, const native_order::LiveRequest& live) {
    if (std::holds_alternative<native_order::CohortClose>(live.authority)) {
        const auto side = scratch_cohort_side(engine, live);
        return side && *side == native_order::Side::Short;
    }
    return requests_.working_is_buy(live);
}

const native_order::TargetObservation* NativeExecutionConsumer::cached_cohort_target(
        const BacktestEngine& engine, const native_order::LiveRequest& live) {
    const auto* spec = spec_ptr();
    if (!spec || !spec->intrabar.is_none()
        || !std::holds_alternative<native_order::CohortClose>(live.authority)) {
        return nullptr;
    }
    for (std::size_t index = 0; index < cohort_target_cache_size_; ++index) {
        if (cohort_target_cache_[index].handle == live.handle())
            return &cohort_target_cache_[index].target;
    }
    if (cohort_target_cache_size_ == cohort_target_cache_.size()) return nullptr;
    auto& entry = cohort_target_cache_[cohort_target_cache_size_++];
    entry.handle = live.handle();
    entry.target = read_target(engine, &live);
    return &entry.target;
}

void NativeExecutionConsumer::clear_cohort_target_cache() noexcept {
    cohort_target_cache_size_ = 0; cohort_opening_index_valid_ = false; cohort_opening_index_attempted_ = false; cohort_opening_index_.clear();
}

void NativeExecutionConsumer::retarget_cohort_target_cache(
        const native_order::RequestHandle& predecessor,
        const native_order::RequestHandle& successor) noexcept {
    for (std::size_t index = 0; index < cohort_target_cache_size_; ++index) {
        if (cohort_target_cache_[index].handle == predecessor)
            cohort_target_cache_[index].handle = successor;
    }
}

std::optional<native_order::Side> NativeExecutionConsumer::cohort_side(
        const BacktestEngine& engine, const native_order::LiveRequest& live) const {
    if (!std::holds_alternative<native_order::CohortClose>(live.authority)) {
        return std::nullopt;
    }
    const auto target = read_target(engine, &live);
    for (const auto& opening : target.openings) {
        if (!opening.has_live_matching_lot) continue;
        if (const auto* position = std::get_if<native_order::PositionNonflat>(
                &opening.current_position)) {
            return position->side;
        }
    }
    return std::nullopt;
}

bool NativeExecutionConsumer::request_is_buy(
        const BacktestEngine& engine, const native_order::LiveRequest& live) const {
    if (std::holds_alternative<native_order::CohortClose>(live.authority)) {
        const auto side = cohort_side(engine, live);
        return side && *side == native_order::Side::Short;
    }
    return requests_.working_is_buy(live);
}

// The command core may reread a member while validating and freezing the
// selection. This view belongs to that submit/replace call, including nested
// calls; it never becomes part of the accepted definition or a match target.
class NativeExecutionConsumer::CommandOpeningObservations final
        : public native_order::OpeningObservationReadback {
public:
    CommandOpeningObservations(const NativeExecutionConsumer& consumer, const BacktestEngine& engine,
                               const native_order::Request& request)
        : consumer_(consumer), engine_(engine),
          bind_(std::get_if<native_order::BindOpenings>(&request.owner)) {}

    std::uint64_t count() const noexcept override { return bind_->external_openings->count(); }
    detail::ScratchStatus observation_at(std::uint64_t i, native_order::OpeningObservation& out)
            const noexcept override {
        native_order::RequestHandle handle;
        const auto status = bind_->external_openings->opening_at(i, handle);
        if (status == detail::ScratchStatus::ok)
            out = consumer_.read_opening(engine_, handle, bind_->cycle);
        return status;
    }
private:
    const NativeExecutionConsumer& consumer_;
    const BacktestEngine& engine_;
    const native_order::BindOpenings* bind_;
};

native_order::CommandContext NativeExecutionConsumer::make_command_context(
        const BacktestEngine& engine, const native_order::Request& request,
        native_order::CommandSurface surface, CommandOpeningObservations& external) const {
    native_order::CommandContext ctx;
    // A request submitted by the generic pre-open provider is born at this
    // open rather than at the prior decision floor.  Its one-point delivery
    // authorization is carried separately and consumed by match_discrete.
    const bool applied_point_is_current = callback_phase_ == CallbackPhase::Applied
        && current_frame_
        && (request.destination || applied_open_is_current(current_frame_->point.decision.coordinate)
            || (remaining_path_coordinate(current_frame_->point.decision.coordinate)
                && !std::holds_alternative<native_order::Market>(request.trigger)));
    ctx.decision_time_ms = (callback_phase_ == CallbackPhase::PreOpen || applied_point_is_current)
            && current_frame_
        ? current_frame_->point.decision.coordinate.effective_time_ms : decision_floor();
    ctx.decision_bar_index = current_decision_bar_index();
    if (current_frame_) {
        ctx.decision_event_time_ms =
            current_frame_->point.decision.coordinate.effective_time_ms;
    }
    if (const auto* spec = spec_ptr()) {
        ctx.quantity_grid = spec->quantity_grid;
        // A Reduce whose units are a FIFO boundary of its scope is on the grid
        // as it stands (CommandContext::units_are_scope_boundary; the
        // representable-quantity refusal change) -- one that closes in one fill, so the candidate can hold
        // what it settles to the same test (grid_boundary_holds).
        if (spec->quantity_grid && engine.position_side_ != PositionSide::FLAT
            && std::holds_alternative<native_order::ImmediateRemaining>(request.capacity)) {
            if (const auto* reduce = std::get_if<native_order::Reduce>(&request.intent)) {
                if (const auto* units = std::get_if<native_order::ExplicitUnits>(&reduce->size)) {
                    ctx.units_are_scope_boundary =
                        scope_boundary_units(engine, request, units->units, false);
                }
            }
        }
        // A Sized request freezes its sizing price here when it asked for the
        // signal rule, and a Sized{AtAcceptance} additionally freezes its
        // units against that price, the marked equity there and the activated
        // FX. AtMatch{Resolved} and any command outside a callback frame stay
        // deferred to the candidate.
        const auto* native_sized = std::get_if<native_order::Sized>(&request.intent);
        if (native_sized) {
            if (const auto point = current_execution_point()) {
                const double price = sizing_point_price(engine, *spec, *native_sized, point->price);
                if (native_sized->price != native_order::SizePrice::Resolved) {
                    ctx.sizing_price = price;
                }
                if (native_sized->time == native_order::SizeTime::AtAcceptance) {
                    // E21: the freeze and its placement gate are one
                    // measurement at the acceptance point, taken at that
                    // point's rate: the equity basis and the units'
                    // conversion here, the gate's notional, marked equity and
                    // percent ticket below. The rate is threaded, never the
                    // clock -- in an applied callback drained at its script
                    // bar's calculation the engine presents that bar's close,
                    // not the print the fill landed on, and nothing here
                    // reads or moves that clock. With no curve every instant
                    // has one rate.
                    const double fx = engine.account_currency_fx_at(
                        point->decision.coordinate.effective_time_ms);
                    ctx.sizing_units = sized_basis_units(
                        *native_sized, price, engine.marked_equity_at(price, fx), fx, *spec);
                    // The frozen quantity is an admission input at placement,
                    // not only at the candidate.
                    if (ctx.sizing_units) {
                        ctx.sizing_admissible = admit_placement_units(
                            engine, *native_sized, *ctx.sizing_units, price, fx);
                    }
                }
            }
        } else if (const auto* reduce = std::get_if<native_order::Reduce>(&request.intent)) {
            // A ScopeBasis::AtAcceptance fraction freezes the exposure of the
            // scope it is about to bind to, measured exactly as the candidate
            // would measure it.
            const auto* fraction = std::get_if<native_order::ScopeFraction>(&reduce->size);
            if (fraction && fraction->basis == native_order::ScopeBasis::AtAcceptance) {
                ctx.sizing_scope = placement_scope_units(engine, request);
            }
        }
        ctx.price_tick = spec->price_tick;
    }
    ctx.surface = surface;
    if (const auto* bind = std::get_if<native_order::BindOpening>(&request.owner)) {
        ctx.opening = read_opening(engine, bind->opening, bind->cycle);
    } else if (const auto* bind = std::get_if<native_order::BindOpenings>(&request.owner)) {
        if (bind->external_openings) ctx.external_openings = &external;
        else ctx.openings = read_openings(engine, bind->openings, bind->cycle);
    }
    return ctx;
}

void NativeExecutionConsumer::refresh_target_scalars(
        const BacktestEngine& engine, native_order::TargetObservation& target) const noexcept {
    target.current_position = read_position(engine);
    refresh_openings(engine, target.openings);
    if (!target.opening) return;
    target.opening->current_position = target.current_position;
    target.opening->has_live_matching_lot = false;
    const auto& opening = target.opening->queried_opening;
    if (opening.run != requests_.identity()) return;
    if (target.opening->queried_cycle != engine.position_cycle_seq_
        || engine.position_cycle_seq_ <= 0) {
        return;
    }
    if (engine.position_side_ == PositionSide::FLAT) return;
    for (const auto& lot : engine.pyramid_entries_) {
        if (lot.entry_incarnation == opening.incarnation) {
            target.opening->has_live_matching_lot = true;
            break;
        }
    }
}

bool NativeExecutionConsumer::admit_opening_inspect(
        const BacktestEngine& engine, double resolved_price, double fx,
        const execution::SettlementInspection& inspect,
        bool skip_initial_margin,
        native_order::MatchRejectReason* reason) const {
    const auto* spec = spec_ptr();
    if (!spec || !inspect.would_open) return true;
    // L9: a blocking risk limit refuses every opening of the run, ahead of the
    // per-opening caps, which keep their own reasons and semantics. Reduces
    // and the kernel's own requests never reach this gate: it tests
    // would_open only.
    if (risk_blocked()) {
        if (reason) *reason = native_order::MatchRejectReason::RiskLimit;
        return false;
    }
    const auto mask = static_cast<uint32_t>(spec->allowed_open_directions);
    if (inspect.incoming_short && (mask & 2u) == 0) {
        if (reason) *reason = native_order::MatchRejectReason::OpeningDirection;
        return false;
    }
    if (!inspect.incoming_short && (mask & 1u) == 0) {
        if (reason) *reason = native_order::MatchRejectReason::OpeningDirection;
        return false;
    }
    if (spec->max_abs_units && inspect.resulting_abs_units > *spec->max_abs_units) {
        if (reason) *reason = native_order::MatchRejectReason::MaxAbsUnits;
        return false;
    }
    if (spec->max_open_lots && inspect.resulting_lot_count > *spec->max_open_lots) {
        if (reason) *reason = native_order::MatchRejectReason::MaxOpenLots;
        return false;
    }
    // L4: a declared margin model replaces the one-scalar gate for this run
    // with its own per-side initial fraction. The two spellings are mutually
    // exclusive by configure, so exactly one of these branches can apply.
    // A model's per-side fraction of ZERO is the maintenance-only spelling:
    // the side enforces no opening requirement here (the host owns opening
    // admission) and keeps only its liquidation. That is the `> 0.0` below,
    // which is also what the placement gate reads through this same function.
    const double fraction = spec->margin
        ? (inspect.incoming_short ? spec->margin->initial_short : spec->margin->initial_long)
        : (spec->initial_margin_fraction ? *spec->initial_margin_fraction : 0.0);
    // Every FX-bearing term converts at `fx`, the rate of the gate's own point
    // (E21): the inspection's notional and ticket were taken at it by the
    // caller, and the equity is marked at it here.
    if (!skip_initial_margin && fraction > 0.0) {
        const double equity = engine.marked_equity_at(resolved_price, fx) - inspect.current_ticket;
        const double required = inspect.resulting_abs_notional * fraction;
        if (!std::isfinite(equity) || !std::isfinite(required) || required > equity) {
            if (!std::isfinite(equity) || !std::isfinite(required)) {
                engine_command_value_invalid_or_count("margin.required", EngineValueStage::margin,
                                                     EngineValueReason::nonfinite);
            }
            if (reason) *reason = native_order::MatchRejectReason::InitialMargin;
            return false;
        }
    }
    return true;
}

std::optional<double> NativeExecutionConsumer::maintenance_fraction(
        bool short_side) const noexcept {
    const auto* margin = margin_model();
    if (!margin) return std::nullopt;
    return short_side ? margin->maintenance_short : margin->maintenance_long;
}

// equity(P) = base + dir * (P * Q - W) * pv * fx and requirement(P) =
// Q * P * pv * fx * m are both affine in P, so the breach has exactly one
// solution unless their slopes coincide: (m - dir) == 0, which is a LONG at
// full maintenance. That case has no liquidation price at all and is reported
// as such rather than as a very large or negative one.
std::optional<double> NativeExecutionConsumer::liquidation_level(
        const BacktestEngine& engine, double fx) const {
    if (engine.position_side_ == PositionSide::FLAT || engine.pyramid_entries_.empty()) {
        return std::nullopt;
    }
    const bool short_side = engine.position_side_ == PositionSide::SHORT;
    const auto fraction = maintenance_fraction(short_side);
    if (!fraction) return std::nullopt;
    const double point_value = engine.syminfo_.pointvalue;
    if (!std::isfinite(point_value) || !(point_value > 0.0)
        || !std::isfinite(fx) || !(fx > 0.0)) {
        return std::nullopt;
    }
    double units = 0.0;
    double cost = 0.0;
    double commissions = 0.0;
    for (const auto& lot : engine.pyramid_entries_) {
        if (!std::isfinite(lot.qty) || lot.qty <= 0.0 || !std::isfinite(lot.price)) {
            return std::nullopt;
        }
        units += lot.qty;
        cost += engine.accounting_price(lot.price) * lot.qty;
        commissions += engine.open_entry_commission(lot);
    }
    if (!(units > 0.0) || !std::isfinite(commissions)) return std::nullopt;
    const double direction = short_side ? -1.0 : 1.0;
    const double slope = *fraction - direction;
    if (!std::isfinite(slope) || slope == 0.0) return std::nullopt;
    // RealizedOnly solves from closed money alone: the open entries' paid
    // commission is a cost the level does not answer for. MarkedEquity keeps
    // the intercept of marked_equity(), which is this run's default.
    const auto* margin = margin_model();
    const bool realized_only = margin
        && margin->level_base == NativeLiquidationLevelBase::RealizedOnly;
    const double base = engine.current_equity() - (realized_only ? 0.0 : commissions);
    const double level = (base - direction * cost * point_value * fx)
        / (units * point_value * fx * slope);
    if (!std::isfinite(level)) return std::nullopt;
    return level;
}

// E3: the account-currency rate ONE margin check point converts at. Every
// term of the maintenance test is FX-bearing -- the requirement
// Q * P * pv * fx * m, the marked equity it is compared with, and the level
// solved from the two -- so the rate has to be the one the declared curve has
// in force at the instant being checked. BacktestEngine::active_account_
// currency_fx() reads the PRESENTED bar clock instead, which is a later
// instant whenever the walk has moved past the point: an applied fill drained
// at its script bar's calculation is presented that bar's close coordinate
// while its cursor still stands at the opening print it filled on, and a
// requirement measured there is the rate of a bar the account has not reached.
//
// The rest of the kernel already converts at the cursor -- a Sized request
// freezes its units at account_currency_fx_at(the acceptance coordinate), an
// execution term records active_fx at its own cursor -- so this is the margin
// model joining a rule the run already keeps everywhere else. Inert by
// construction for a run that declares no timestamped curve: with no curve
// account_currency_fx_at() answers the run's scalar rate at every instant.
double NativeExecutionConsumer::margin_check_fx(
        const BacktestEngine& engine,
        const native_order::MatchCursor& cursor) const noexcept {
    return engine.account_currency_fx_at(cursor.point.effective_time_ms);
}

// The equity one maintenance test is made against. The default IS the
// account's marked equity -- BacktestEngine::marked_equity_at at the check
// point's own rate, the engine's one implementation of it -- which has already
// been reduced by the open entries' commission; MarkedEquityBeforeOpenCommission
// adds that term back, for a broker that does not charge a still-open entry's
// fee against the margin equity. Neither spelling books anything: this is one
// term of one comparison.
double NativeExecutionConsumer::margin_equity(const BacktestEngine& engine,
                                              double mark, double fx) const {
    const double equity = engine.marked_equity_at(mark, fx);
    const auto* margin = margin_model();
    if (!margin || !std::isfinite(equity)
        || margin->basis != NativeMarginEquityBasis::MarkedEquityBeforeOpenCommission) {
        return equity;
    }
    double commissions = 0.0;
    for (const auto& lot : engine.pyramid_entries_) {
        commissions += engine.open_entry_commission(lot);
    }
    if (!std::isfinite(commissions)) return std::numeric_limits<double>::quiet_NaN();
    return equity + commissions;
}

// The host's gate over one kernel check point, consulted before anything is
// evaluated there. A refused point is not a no-op check: nothing is measured,
// nothing is re-armed and nothing is withdrawn, so the margin state stays
// exactly as the last admitted point left it.
bool NativeExecutionConsumer::margin_check_admitted(
        const BacktestEngine& engine, NativeMarginCheckKind kind,
        const native_order::MatchCursor& cursor, double mark) const {
    const auto* host = native_host(engine);
    if (!host) return true;
    NativeMarginCheckPoint point;
    point.kind = kind;
    point.position = position(engine);
    point.mark = mark;
    point.cursor = cursor;
    point.liquidation_resting = margin_liquidation_.has_value()
        && requests_.find_live(margin_liquidation_->handle) != nullptr;
    return host->margin_check_allowed(point);
}

// The most adverse price the modeled script path still reaches after `phase`,
// including the cursor price itself so a point with no remaining waypoint
// still has a finite mark. A run with an intrabar path has no whole-bar
// waypoint model here: it re-evaluates at each delivered sample of a
// continuous path instead (NativeMarginCheckKind::IntrabarSample).
double NativeExecutionConsumer::margin_sizing_price(
        bool short_side, NativePathPhase phase, double fallback) const noexcept {
    if (!has_margin_path_) return fallback;
    // The waypoints in walk order -- open, the first extreme, the second,
    // close -- and the position of `phase` among them. Spelled without local
    // arrays (the reused per-pump storage), which hardened toolchains stack-protect at
    // every bar-open check: the same order, the same scan.
    const NativePathPhase first = margin_path_high_first_ ? NativePathPhase::High
                                                          : NativePathPhase::Low;
    const NativePathPhase second = margin_path_high_first_ ? NativePathPhase::Low
                                                           : NativePathPhase::High;
    int current = -1;
    if (phase == NativePathPhase::Open) current = 0;
    else if (phase == first) current = 1;
    else if (phase == second) current = 2;
    else if (phase == NativePathPhase::Close) current = 3;
    if (current < 0) return fallback;
    const auto price_at = [&](int index) {
        switch (index) {
        case 1: return margin_path_high_first_ ? margin_path_bar_.high : margin_path_bar_.low;
        case 2: return margin_path_high_first_ ? margin_path_bar_.low : margin_path_bar_.high;
        default: return margin_path_bar_.close;
        }
    };
    double adverse = fallback;
    for (int index = current + 1; index < 4; ++index) {
        const double price = price_at(index);
        if (!std::isfinite(price) || !(price > 0.0)) continue;
        if (!std::isfinite(adverse) || (short_side ? price > adverse : price < adverse)) {
            adverse = price;
        }
    }
    return adverse;
}

NativePathPhase NativeExecutionConsumer::margin_segment_origin(
        NativePathPhase phase) const noexcept {
    const NativePathPhase first = margin_path_high_first_ ? NativePathPhase::High
                                                          : NativePathPhase::Low;
    const NativePathPhase second = margin_path_high_first_ ? NativePathPhase::Low
                                                           : NativePathPhase::High;
    if (phase == first) return NativePathPhase::Open;
    if (phase == second) return first;
    if (phase == NativePathPhase::Close) return second;
    return phase;
}

std::optional<double> NativeExecutionConsumer::margin_call_units(
        const BacktestEngine& engine, double mark, const native_order::MatchCursor& cursor,
        NativeMarginCheckKind kind, double* out_equity, double* out_required) const {
    const auto* margin = margin_model();
    if (!margin || engine.position_side_ == PositionSide::FLAT) return std::nullopt;
    const bool short_side = engine.position_side_ == PositionSide::SHORT;
    const auto fraction = maintenance_fraction(short_side);
    if (!fraction) return std::nullopt;
    const auto book = position(engine);
    const double held = std::abs(book.signed_units);
    const double point_value = engine.syminfo_.pointvalue;
    const double fx = margin_check_fx(engine, cursor);
    if (!std::isfinite(held) || !std::isfinite(mark)
        || !std::isfinite(point_value) || !std::isfinite(fx)) {
        engine_command_value_invalid_or_count("margin.maintenance", EngineValueStage::margin,
                                             EngineValueReason::nonfinite);
    }
    if (!(held > 0.0) || !std::isfinite(mark) || !(mark > 0.0)
        || !std::isfinite(point_value) || !(point_value > 0.0)
        || !std::isfinite(fx) || !(fx > 0.0)) {
        return std::nullopt;
    }
    const double unit_margin = engine.accounting_price(mark) * point_value * fx * *fraction;
    double equity = margin_equity(engine, mark, fx);
    double required = held * unit_margin;
    if (!std::isfinite(unit_margin) || !std::isfinite(equity) || !std::isfinite(required)) {
        engine_command_value_invalid_or_count("margin.maintenance", EngineValueStage::margin,
                                             EngineValueReason::nonfinite);
    }
    const auto* host = native_host(engine);
    // The host's money rule, BEFORE the breach test. The kernel still owns
    // the mechanism; the two numbers it compares are where brokers differ, so
    // a host may raise a call this kernel would not make or veto one it
    // would. Nonfinite answers are refused rather than silently ignored.
    bool forced = false;
    if (host && std::isfinite(unit_margin) && unit_margin > 0.0) {
        NativeMarginRequirementView view;
        view.kind = kind;
        view.position = book;
        view.mark = mark;
        view.equity = equity;
        view.required = required;
        view.cursor = cursor;
        if (const auto decision = host->resolve_margin_requirement(view)) {
            if (!std::isfinite(decision->required) || !std::isfinite(decision->equity)) {
                engine_command_value_invalid_or_count("margin.maintenance", EngineValueStage::margin,
                                                     EngineValueReason::nonfinite);
                return std::nullopt;
            }
            equity = decision->equity;
            required = decision->required;
            forced = decision->force_breach;
        }
    }
    if (out_equity) *out_equity = equity;
    if (out_required) *out_required = required;
    if (!std::isfinite(unit_margin) || !(unit_margin > 0.0)
        || !std::isfinite(equity) || !std::isfinite(required)
        || !(required > equity || forced)) {
        return std::nullopt;
    }
    const double restore = (required - equity) / unit_margin;
    if (!std::isfinite(restore)) {
        engine_command_value_invalid_or_count("margin.restore", EngineValueStage::margin,
                                             EngineValueReason::numeric_overflow);
    }
    double units = 0.0;
    switch (margin->sizing) {
    case NativeLiquidationSizing::RestoreMinimum:
        units = restore;
        break;
    case NativeLiquidationSizing::ShortfallMultiple:
        units = restore * margin->shortfall_multiple;
        break;
    case NativeLiquidationSizing::Flatten:
        units = held;
        break;
    }
    if (!std::isfinite(units) || !(units > 0.0)) {
        if (!std::isfinite(units) && std::isfinite(restore)) {
            engine_command_value_invalid_or_count("margin.restore", EngineValueStage::margin,
                                                 EngineValueReason::numeric_overflow);
        }
        // A breach the kernel's own numbers do not see has no restore of its
        // own. Only a forced one survives it, and then the units hook is the
        // whole sizing authority.
        if (!forced) return std::nullopt;
        units = 0.0;
    }
    if (units > 0.0) {
        units = std::min(units, held);
        // A restore below the broker's minimum trade is not a broker action:
        // the position is closed instead of nibbled.
        if (margin->liquidation_min_units && units < *margin->liquidation_min_units) {
            units = held;
        }
    }
    // The host sees the kernel's own facts and has the last word on the size.
    if (host) {
        NativeMarginCallView view;
        view.position = book;
        view.mark = mark;
        view.equity = equity;
        view.required = required;
        view.cursor = cursor;
        if (const auto override_units = host->resolve_margin_call_units(view)) {
            if (!std::isfinite(*override_units) || !(*override_units > 0.0)) {
                if (!std::isfinite(*override_units)) {
                    engine_command_value_invalid_or_count("margin.restore", EngineValueStage::margin,
                                                         EngineValueReason::nonfinite);
                }
                return std::nullopt;
            }
            units = std::min(*override_units, held);
        }
    }
    if (!std::isfinite(units) || !(units > 0.0)) return std::nullopt;
    return units;
}

void NativeExecutionConsumer::withdraw_margin_liquidation(
        BacktestEngine& engine, std::int64_t decision_time_ms, int decision_bar_index) {
    if (!margin_liquidation_) return;
    const auto handle = margin_liquidation_->handle;
    margin_liquidation_.reset();
    if (!requests_.find_live(handle)) return;
    native_order::CommandInstalled<native_order::CancelResult> ok;
    native_order::EventId predicted;
    if (direct_mutation_) {
        ok = requests_.apply_cancel(handle, next_timeline_ordinal_,
                                    native_order::CancelReason::Superseded,
                                    decision_time_ms, decision_bar_index);
        predicted = native_order::EventId{requests_.identity(), ok.result.event_ordinal};
    } else {
        auto prepared = requests_.prepare_cancel(handle, next_timeline_ordinal_,
                                                 native_order::CancelReason::Superseded,
                                                 decision_time_ms, decision_bar_index);
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Settlement});
            render(engine, "native liquidation withdrawal produced no preparation");
            return;
        }
        predicted = prepared.predicted_event_id();
        auto installed = requests_.install_cancel(std::move(prepared));
        if (const auto* error = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Settlement, predicted.ordinal,
                                       static_cast<uint32_t>(*error)});
            render(engine, "native liquidation withdrawal install failed");
            return;
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::CancelResult>>(
                installed));
    }
    note_install(ok.events);
    if (ok.result.status == native_order::CancelStatus::Cancelled) {
        drain_parent_terminal(engine, predicted, handle, NativeFailureOperation::Settlement);
    }
}

// A kernel-originated reduction. A finite positive `level` rests it as a
// Stop; a nonpositive one makes it a market command the caller executes at the
// current point. A slice that would take the whole book becomes a Flatten, so
// a quantity grid can never refuse the broker's own liquidation. `origin`
// names which kernel authority issued it — the margin model's liquidation or
// (L9) the risk block's flatten. A resting liquidation or a signed order
// keeps its handle while it stands in the book.
bool NativeExecutionConsumer::kernel_submit_liquidation(
        BacktestEngine& engine, double level, double units,
        std::int64_t decision_time_ms, int decision_bar_index,
        native_order::RequestHandle* out_handle,
        native_order::RequestOrigin origin, const char* label, const char* comment,
        std::optional<order_action::Transact> transaction, std::uint64_t sent) {
    const auto* spec = spec_ptr();
    if (!spec) return false;
    const bool resting = std::isfinite(level) && level > 0.0;
    const double held = std::abs(position(engine).signed_units);
    native_order::Request request;
    // A signed order retains its quantity even if another fill changes
    // the book before its turn in the queue.
    if (transaction) {
        request.intent = *transaction;
        request.fill_priority = native_order::fill_point_priority(request.trigger, transaction->signed_units > 0.0);
        // Host call numbers and timeline ordinals are different clocks.
        // Tie the last call already in the book at the look: queue order
        // puts this request just behind it, ahead of later calls.
        for (const auto& live : requests_.live()) {
            if (live.birth().acceptance_ordinal <= sent)
                request.call_ordinal = std::max(request.call_ordinal, live.request().call_ordinal);
        }
    } else if (order_action::StepBalance::difference(
                   held, units, book_steps(engine, spec->quantity_grid, held)) <= 0.0) {
        request.intent = native_order::Flatten{};
    } else {
        double sized = units;
        if (spec->quantity_grid && *spec->quantity_grid > 0.0) {
            // A quantity that is ALREADY on the broker's grid is left exactly
            // as it is. Reconstructing it as floor(q/step)*step can move it a
            // whole step down, because the quotient of two on-grid binary64
            // values need not be the integer it represents: 0.0392/0.0001 is
            // 391.99999999999994, whose floor is 391, i.e. one lot short of
            // the size the sizing policy (or the host's units hook) decided
            // on. Only an off-grid quantity is floored onto the grid.
            if (!native_order::quantity_on_grid(sized, *spec->quantity_grid)) {
                sized = std::floor(units / *spec->quantity_grid) * *spec->quantity_grid;
                if (!native_order::quantity_on_grid(sized, *spec->quantity_grid)) return false;
            }
        }
        if (!std::isfinite(sized) || !(sized > 0.0)) return false;
        request.intent = native_order::Reduce{native_order::ExplicitUnits{sized}};
    }
    // A caller that names the ticket owns it -- (L9) the risk block's flatten
    // is not a margin liquidation and carries its own id. Otherwise the broker
    // names its own liquidation ticket where it has one, and the kernel's
    // constants are the default. This is the id a reporting layer classifies
    // the closed row by, so it must be the broker's.
    const auto* ticket = margin_model();
    request.label = label != nullptr
        ? label
        : (ticket && !ticket->liquidation_label.empty()
               ? ticket->liquidation_label : kNativeLiquidationLabel);
    request.comment = comment != nullptr
        ? comment
        : (ticket && !ticket->liquidation_comment.empty()
               ? ticket->liquidation_comment : kNativeLiquidationComment);
    if (resting) request.trigger = native_order::Stop{level};
    // The kernel is born AT the point it decided on, exactly as a request
    // submitted from the pre-open callback is. It never inherits the input
    // path's already-raised future decision floor, which would make it
    // ineligible for the very bar it was armed for.
    native_order::CommandContext ctx;
    ctx.decision_time_ms = decision_time_ms;
    ctx.decision_bar_index = decision_bar_index;
    ctx.quantity_grid = spec->quantity_grid;
    ctx.surface = native_order::CommandSurface::General;
    native_order::PreparedSubmit prepared;
    native_order::CommandInstalled<native_order::SubmitResult> ok;
    try {
        if (direct_mutation_) {
            ok = requests_.apply_submit(request, ctx, engine.next_order_incarnation_,
                                        next_timeline_ordinal_, origin);
        } else {
            prepared = requests_.prepare_submit(request, ctx, engine.next_order_incarnation_,
                                                next_timeline_ordinal_, origin);
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Settlement});
        render_exception(engine, e);
        return false;
    }
    if (!direct_mutation_) {
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Settlement});
            render(engine, "native liquidation submit produced no preparation");
            return false;
        }
        auto installed = requests_.install_submit(std::move(prepared));
        if (const auto* error = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Settlement, 0,
                                       static_cast<uint32_t>(*error)});
            render(engine, "native liquidation submit install failed");
            return false;
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::SubmitResult>>(
                installed));
    }
    note_install(ok.events);
    if (ok.result.status != native_order::SubmitStatus::Accepted || !ok.result.handle) {
        return false;
    }
    ++engine.next_order_incarnation_;
    record_pre_open_birth(request, *ok.result.handle);
    if ((resting || transaction) && origin == native_order::RequestOrigin::KernelLiquidation) {
        margin_liquidation_ = MarginLiquidation{*ok.result.handle, level, units};
    }
    if (out_handle) *out_handle = *ok.result.handle;
    return true;
}

void collect_fill_stretches(NativeExecutionConsumer& consumer) {
    consumer.adopt_host_state(std::make_unique<FillStretches>());
}

NativeHostState* NativeExecutionConsumer::host_state() const noexcept {
    if (auto* book = fee_book(host_state_)) return book->host.get();
    return stretch_payload(host_state_).get();
}

NativeHostState* NativeExecutionConsumer::adopt_host_state(std::unique_ptr<NativeHostState> state) noexcept {
    auto* result = state.get();
    if (auto* book = fee_book(host_state_)) book->host = std::move(state);
    else stretch_payload(host_state_) = std::move(state);
    return result;
}

bool NativeExecutionConsumer::has_position_margin() const noexcept {
    return host_state_ && host_state_->kind() == &PositionMarginState::tag;
}

double NativeExecutionConsumer::position_for_price_check(
        double held, double price, std::uint64_t rank, std::uint64_t call,
        order_action::BookSteps book) const {
    if (!margin_liquidation_ || !has_position_margin()) return held;
    const auto* live = requests_.find_live(margin_liquidation_->handle);
    if (!live) return held;
    const auto& prior = live->request();
    // Within a rank the older call goes first. Equal call numbers keep
    // queue order, so a working order precedes the one being submitted.
    if (prior.fill_priority.path != rank || prior.call_ordinal > call) return held;
    if (!margin_liquidation_->price_fits(price, spec_ptr()->quantity_grid)) return held;
    const auto move = order_action::plan(held, std::get<order_action::Transact>(prior.intent), book);
    return move ? move->after() : held;
}

void NativeExecutionConsumer::set_position_margin(BacktestEngine& engine, order_action::MaintenanceTerms terms,
                                                  const native_order::ExecutionAppliedEvent& opening) {
    const auto& cursor = opening.cursor;
    withdraw_margin_liquidation(engine, cursor.point.effective_time_ms, cursor.point.interval_index);
    if (!host_state_ || host_state_->kind() != &PositionMarginState::tag) {
        auto state = std::make_unique<PositionMarginState>(terms);
        state->host = std::move(host_state_);
        host_state_ = std::move(state);
    }
    auto& state = static_cast<PositionMarginState&>(*host_state_);
    state.terms = terms;
    state.at_fill(*spec_ptr(), engine.pyramid_entries_, position(engine).signed_units,
                  engine.initial_capital_ + (engine.gross_profit() + engine.gross_loss()),
                  opening, margin_check_fx(engine, cursor));
}

void NativeExecutionConsumer::end_position_margin() noexcept {
    if (!has_position_margin()) return;
    // A signed order can outlive the last lot, both before and after
    // it enters the book. Its terms still govern the funds check.
    if (margin_liquidation_ || static_cast<const PositionMarginState&>(*host_state_).waiting.units != 0.0)
        return;
    auto host = std::move(static_cast<PositionMarginState&>(*host_state_).host);
    host_state_ = std::move(host);
}

void NativeExecutionConsumer::withdraw_waiting_margin(BacktestEngine& engine) {
    // A withdrawal relinquishes the pending order's place in the batch.
    if (!has_position_margin()) return;
    static_cast<PositionMarginState&>(*host_state_).waiting = {};
    if (!margin_liquidation_) return;
    const auto* point = current_point();
    withdraw_margin_liquidation(engine, point ? point->decision.coordinate.effective_time_ms
                                              : engine.current_bar_.timestamp, engine.bar_index_);
}

void NativeExecutionConsumer::settle_point_margin(BacktestEngine& engine, const NativeDriverPoint& point) {
    if (!has_position_margin() || failed() || in_callback_ || consuming_request_) return;
    const auto& at = point.coordinate;
    // The calculation trades its older call directly. A matching round
    // has already taken its call into the book before its first fill.
    if (at.provenance == NativePriceProvenance::Calculation
        && static_cast<const PositionMarginState&>(*host_state_).waiting.sent < at.ordinal) {
        trade_waiting_margin(engine, point);
        if (failed() || !has_position_margin()) return;
    }
    const auto& spec = *spec_ptr();
    const double mark = engine.round_to_mintick(point.raw_price);
    const double fx = margin_check_fx(engine, make_cursor(point, 1.0));
    auto& state = static_cast<PositionMarginState&>(*host_state_);
    const double held = position(engine).signed_units;
    if (held == 0.0) {
        // A flat point ends the wait. A fill within a round does not.
        state.waiting = {};
        end_position_margin();
        return;
    }
    const double balance = engine.initial_capital_ + (engine.gross_profit() + engine.gross_loss());
    // The calculation or the fills at this point may already have sent
    // orders after the driver took its ordinal. The look follows them.
    state.check(spec, next_timeline_ordinal_ - 1, held, mark, fx,
                state.equity(spec, engine.pyramid_entries_, held, balance, mark, fx),
                book_steps(engine, spec.quantity_grid, held));
}

// Limit the call to what it can close when it joins the book. A carried
// call joins before the round's fills; a call they send joins afterwards.
std::optional<native_order::RequestHandle> NativeExecutionConsumer::queue_waiting_margin(
        BacktestEngine& engine, const NativeCoordinate& at) {
    if (!has_position_margin() || failed()) return std::nullopt;
    auto& waiting = static_cast<PositionMarginState&>(*host_state_).waiting;
    if (waiting.units == 0.0) return std::nullopt;
    auto call = std::exchange(waiting, {});
    const double held = position(engine).signed_units;
    const auto book = book_steps(engine, spec_ptr()->quantity_grid, held);
    const double cap = book.step() > 0.0 ? book.count * book.step() : std::abs(held);
    if (cap == 0.0 || (held > 0.0) == (call.units > 0.0)) return std::nullopt;
    if (std::abs(call.units) > cap) call.units = std::copysign(cap, call.units);
    native_order::RequestHandle target;
    if (!kernel_submit_liquidation(engine, 0.0, std::abs(call.units), at.effective_time_ms,
            at.interval_index, &target, native_order::RequestOrigin::KernelLiquidation,
            nullptr, nullptr, order_action::Transact{call.units}, call.sent)) return std::nullopt;
    // A market liquidation has no trigger level. Its level is the price
    // limit from the last look before it joined this round.
    margin_liquidation_->level = call.price_limit;
    return target;
}

// The closing calculation's batch, and a driver that knows no next
// stretch, take the order at the point itself. At the end of the path
// it still has to wait for the closing calculation.
void NativeExecutionConsumer::trade_waiting_margin(BacktestEngine& engine, const NativeDriverPoint& point) {
    if (!has_position_margin() || failed() || in_callback_ || consuming_request_) return;
    if (static_cast<const PositionMarginState&>(*host_state_).waiting.units == 0.0) return;
    const auto& at = point.coordinate;
    if (at.provenance != NativePriceProvenance::Calculation
        && at.provenance != NativePriceProvenance::AfterCalculationClose
        && at.path_phase == NativePathPhase::Close && callback_context_.is_terminal_sub_bar) return;
    const auto old_context = callback_context_;
    const auto old_time = engine.current_bar_.timestamp;
    try {
        auto frame = point_frame_view(point);
        frame.price = engine.round_to_mintick(point.raw_price);
        enter_point_frame(engine, frame, CallbackPhase::Tick);
        if (const auto target = queue_waiting_margin(engine, at))
            (void)execute_current(engine, {*target, NativeCurrentPriceRule::AsPresented});
        finish_callback(engine, at.ordinal);
        // A closing pass still to come ends this print with its own.
        if (at.provenance != NativePriceProvenance::Calculation
            || spec_ptr()->close_execution != NativeCloseExecution::AfterCalculation)
            finish_fill_print(engine);
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        callback_context_ = old_context;
        engine.current_bar_.timestamp = old_time;
        throw;
    }
    callback_context_ = old_context;
    engine.current_bar_.timestamp = old_time;
}

void NativeExecutionConsumer::maintain_margin_at(
        BacktestEngine& engine, const native_order::MatchCursor& cursor,
        NativePathPhase phase, double fallback_price, NativeMarginCheckKind kind) {
    const auto* margin = margin_model();
    if (!margin || failed() || consuming_request_ || has_position_margin()) return;
    // PathAdverseExtremeMark measures the same breach at the same mark and
    // rests AT that mark: the period-mark broker, which never solves a level.
    const bool at_mark = margin->check == NativeLiquidationCheck::PathAdverseExtremeMark;
    if (!at_mark && margin->check != NativeLiquidationCheck::PathAdverseExtreme) return;
    try {
        const bool short_side = engine.position_side_ == PositionSide::SHORT;
        const double mark = margin_sizing_price(short_side, phase, fallback_price);
        // The host's gate owns the whole point, including its withdrawal.
        if (!margin_check_admitted(engine, kind, cursor, mark)) return;
        if (failed()) return;
        if (engine.position_side_ == PositionSide::FLAT) {
            withdraw_margin_liquidation(engine, cursor.point.effective_time_ms,
                                        cursor.point.interval_index);
            return;
        }
        std::optional<double> level;
        if (!at_mark) {
            // A slope that solves no level rests nothing here -- there is no
            // price to rest at. A host that needs a call where the level does
            // not exist (a LONG at full maintenance) selects the mark check,
            // whose breach test and requirement hook run either way.
            level = liquidation_level(engine, margin_check_fx(engine, cursor));
            if (!level || !std::isfinite(*level) || !(*level > 0.0)) {
                withdraw_margin_liquidation(engine, cursor.point.effective_time_ms,
                                            cursor.point.interval_index);
                return;
            }
        }
        const auto units = margin_call_units(engine, mark, cursor, kind, nullptr, nullptr);
        if (!units) {
            withdraw_margin_liquidation(engine, cursor.point.effective_time_ms,
                                        cursor.point.interval_index);
            return;
        }
        // Bound the re-arm chain at one driver point (see the member note).
        if (cursor.point.ordinal == margin_point_ordinal_ && margin_point_calls_ >= 8) {
            withdraw_margin_liquidation(engine, cursor.point.effective_time_ms,
                                        cursor.point.interval_index);
            return;
        }
        // The resting price: the adverse mark itself under the mark check,
        // the solved level otherwise. margin_call_units has already refused a
        // nonfinite or nonpositive mark.
        const double resting = at_mark ? mark : *level;
        if (margin_liquidation_ && requests_.find_live(margin_liquidation_->handle) != nullptr
            && native_matching::double_bits(margin_liquidation_->level)
                == native_matching::double_bits(resting)
            && native_matching::double_bits(margin_liquidation_->units)
                == native_matching::double_bits(*units)) {
            return;
        }
        withdraw_margin_liquidation(engine, cursor.point.effective_time_ms,
                                    cursor.point.interval_index);
        if (failed()) return;
        const bool grant_at_point =
            (kind == NativeMarginCheckKind::BarOpen
             && (cursor.point.provenance == NativePriceProvenance::ObservedPrint
                 || cursor.point.provenance == NativePriceProvenance::CarriedOpen))
            || (kind == NativeMarginCheckKind::IntrabarSample
                && cursor.point.provenance == NativePriceProvenance::ObservedPrint);
        if (kernel_submit_liquidation(engine, resting, *units, cursor.point.effective_time_ms,
                                      cursor.point.interval_index)
            && grant_at_point
            && margin_liquidation_) {
            grant_bar_open_liquidation(engine, margin_liquidation_->handle, cursor.point);
        }
    } catch (const std::exception& e) {
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement,
                                       cursor.point.ordinal});
            render_exception(engine, e);
        }
    } catch (...) {
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement,
                                       cursor.point.ordinal});
            render_unclassified(engine, "native margin maintenance callback exception");
        }
    }
}

void NativeExecutionConsumer::calculation_margin_check_at(
        BacktestEngine& engine, const NativeCoordinate& calc, double mark) {
    const auto* margin = margin_model();
    if (!margin || failed() || consuming_request_ || has_position_margin()) return;
    if (margin->check != NativeLiquidationCheck::CalculationOnly) return;
    if (engine.position_side_ == PositionSide::FLAT) return;
    const bool short_side = engine.position_side_ == PositionSide::SHORT;
    if (!maintenance_fraction(short_side)) return;
    native_order::MatchCursor cursor;
    cursor.point = calc;
    std::optional<double> units;
    try {
        if (!margin_check_admitted(engine, NativeMarginCheckKind::Calculation, cursor, mark)) {
            return;
        }
        if (failed()) return;
        units = margin_call_units(engine, mark, cursor, NativeMarginCheckKind::Calculation,
                                  nullptr, nullptr);
    } catch (const std::exception& e) {
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement, calc.ordinal});
            render_exception(engine, e);
        }
        return;
    }
    if (!units) return;
    native_order::RequestHandle target;
    if (!kernel_submit_liquidation(engine, 0.0, *units, calc.effective_time_ms,
                                   calc.interval_index, &target)) return;
    (void)execute_current(engine, {target, NativeCurrentPriceRule::AsPresented});
}

// MG9: a step of the declared FX curve is a check point of its own. The
// requirement Q * P * pv * fx * m is FX-bearing, so the account can cross its
// maintenance line with every price exactly where it was; the bar open and
// the post-fill re-arm would only see that at the NEXT point of their own.
//
// The account converts at account_currency_fx_at(effective time), so the rate
// a driver point is walked under is a function of the immutable curve and of
// that point alone. A roll is a walked point whose rate is not its walked
// predecessor's -- both already durable, digested state, so the detection
// adds no new state. Its existing folded predecessor marks change in v19
// only when a current execution occurred under a staged curve. The point is
// offered immediately before it is matched, where the walk still stands: a
// discrete point at its own price, a segment at its origin with its
// destination among the waypoints that remain, so a level the new rate moved
// inside the segment is rested in time for that same segment to reach it.
//
// N6 took this one check under a temporarily swapped engine clock, because
// the margin model still converted at whatever bar was being presented. E3
// moved every check kind onto its own cursor's rate (margin_check_fx), so the
// roll needs no clock of its own any more: the point it is offered at IS the
// instant it is measured at, and nothing but the margin state can differ from
// a walk that was never offered the point. Inert without a staged curve and a
// declared model; a CalculationOnly model returns from
// maintain_margin_liquidation before its gate, as at every other path point.
void NativeExecutionConsumer::fx_roll_margin_check_at(
        BacktestEngine& engine, const NativeDriverPoint& point,
        bool continuous, double from_price) {
    if (!staged_fx_curve_ || margin_model() == nullptr || failed()) return;
    // The previous point: the newest recorded driver point other than this
    // one (which may already be recorded), from the two marks record_driver
    // keeps whatever the retention.
    std::size_t walked = driver_mark_count_;
    if (walked != 0 && driver_marks_[1].ordinal == point.coordinate.ordinal) --walked;
    if (walked == 0) return;
    const DriverMark& previous = walked == driver_mark_count_ ? driver_marks_[1]
                                                              : driver_marks_[0];
    const double before = engine.account_currency_fx_at(previous.effective_time_ms);
    const double after = engine.account_currency_fx_at(point.coordinate.effective_time_ms);
    if (native_matching::double_bits(before) == native_matching::double_bits(after)) return;
    NativePathPhase standing = point.coordinate.path_phase;
    double price = point.raw_price;
    if (continuous) {
        price = from_price;
        const NativePathPhase order[4] = {
            NativePathPhase::Open,
            margin_path_high_first_ ? NativePathPhase::High : NativePathPhase::Low,
            margin_path_high_first_ ? NativePathPhase::Low : NativePathPhase::High,
            NativePathPhase::Close,
        };
        for (int index = 1; index < 4; ++index) {
            if (order[index] == point.coordinate.path_phase) standing = order[index - 1];
        }
    }
    maintain_margin_liquidation(engine, make_cursor(point, 0.0), standing, price,
                                NativeMarginCheckKind::FxRoll);
}

std::optional<std::size_t> NativeExecutionConsumer::record_margin_call(
        BacktestEngine& engine, const native_order::ExecutionAppliedEvent& applied,
        const native_order::DefinitionRef& definition, double position_before,
        double position_after) {
    if (!definition || definition->origin != native_order::RequestOrigin::KernelLiquidation) {
        return std::nullopt;
    }
    native_order::MarginCallEvent event;
    event.definition = definition;
    event.applied = native_order::EventId{applied.handle().run, applied.ordinal};
    event.cursor = applied.cursor;
    event.side = position_before < 0.0 ? native_order::Side::Short : native_order::Side::Long;
    event.mark = applied.resolved_price;
    // The receipt reports the equity on the model's own basis, which is the
    // number the check was made on, at the rate in force where the fill that
    // booked it landed (E3). Default basis = marked_equity().
    const double fx = margin_check_fx(engine, applied.cursor);
    event.equity = std::holds_alternative<native_order::Transact>(definition->request.intent)
        ? engine.marked_equity_at(applied.resolved_price, fx)
        : margin_equity(engine, applied.resolved_price, fx);
    auto fraction = maintenance_fraction(position_before < 0.0);
    if (!fraction && has_position_margin())
        fraction = static_cast<const PositionMarginState&>(*host_state_).terms.rate;
    event.required = fraction
        ? std::abs(position_after) * engine.accounting_price(applied.resolved_price) * engine.syminfo_.pointvalue
              * fx * *fraction
        : 0.0;
    if (const auto level = liquidation_level(engine, fx)) event.liquidation_price = *level;
    event.units = applied.closed_units + std::abs(applied.opened_units);
    event.position_before = position_before;
    event.position_after = position_after;
    if (applied.cursor.point.ordinal == margin_point_ordinal_) {
        ++margin_point_calls_;
    } else {
        margin_point_ordinal_ = applied.cursor.point.ordinal;
        margin_point_calls_ = 1;
    }
    const std::size_t index = requests_.history_end();
    CoreStep step = direct_mutation_
        ? core_step(requests_.apply_margin_call(event, next_timeline_ordinal_))
        : core_step(requests_.prepare_margin_call(event, next_timeline_ordinal_));
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return std::nullopt;
    }
    if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                     applied.ordinal)) {
        return std::nullopt;
    }
    return index;
}

// ── L9 generic risk limits ───────────────────────────────────────────────
// Everything below is inert for a spec that leaves NativeRunSpec::risk unset,
// which is every source-projected spec: risk_limits() answers nullptr, the
// ledger stays at its zero, no event is appended and admission is unchanged.

bool NativeExecutionConsumer::risk_blocked() const noexcept {
    if (risk_limits() == nullptr) return false;
    if (risk_.run_block) return true;
    return risk_.day_block.has_value() && risk_.has_day
        && risk_.day_ordinal == risk_.day_block_day;
}

std::optional<std::int64_t> NativeExecutionConsumer::risk_day(
        std::int64_t timestamp_ms) const {
    const auto* risk = risk_limits();
    if (!risk) return std::nullopt;
    // A D bar's moved label keys the bar's own day (day_label_origin).
    timestamp_ms = day_label_origin(timestamp_ms);
    try {
        if (risk->day_basis == NativeRiskDay::CalendarDayInTimezone) {
            if (!risk_day_calendar_) return std::nullopt;
            return native_calendar::session_day_ordinal(*risk_day_calendar_, timestamp_ms);
        }
        return native_calendar::session_day_ordinal(calendar_, timestamp_ms);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::length_error& error) {
        // Calendar strings and spans exhausting their capacity are resource
        // failures, not an instant the calendar cannot key.
        throw coded<std::length_error>(RunFailureCode::out_of_memory, {}, error);
    } catch (const std::system_error& error) {
        if (error.code() == std::errc::not_enough_memory
            || error.code() == std::errc::resource_unavailable_try_again) {
            throw coded<std::system_error>(RunFailureCode::out_of_memory, {}, error);
        }
        return std::nullopt;
    } catch (...) {
        // A day the calendar cannot key is not a new day: the ledger keeps
        // the one it is on rather than inventing an ordinal.
        return std::nullopt;
    }
}

void NativeExecutionConsumer::risk_roll_day(const BacktestEngine& engine, std::int64_t day,
                                            double mark, double fx) {
    if (risk_limits() == nullptr) return;
    // The closing day's realized result decides the streak: a finite loss
    // extends it, a finite zero or gain resets it, and a nonfinite result
    // leaves it as it was.
    if (risk_.has_day) {
        const double realized = engine.net_profit() - risk_.day_open_realized;
        if (std::isfinite(realized) && realized < 0.0) {
            if (risk_.consecutive_loss_days < std::numeric_limits<std::uint32_t>::max()) {
                ++risk_.consecutive_loss_days;
            }
        } else if (std::isfinite(realized)) {
            risk_.consecutive_loss_days = 0;
        }
    }
    risk_.day_ordinal = day;
    risk_.has_day = true;
    risk_.fills_today = 0;
    risk_.day_open_realized = engine.net_profit();
    const double equity = engine.marked_equity_at(mark, fx);
    risk_.day_open_equity = std::isfinite(equity)
        ? equity : engine.current_equity();
}

void NativeExecutionConsumer::risk_note_fill(const BacktestEngine& engine,
                                             const NativeCoordinate& coordinate,
                                             double price, double fx) {
    if (risk_limits() == nullptr) return;
    if (const auto day = risk_day(coordinate.open_ms)) {
        if (!risk_.has_day || *day != risk_.day_ordinal) risk_roll_day(engine, *day, price, fx);
    }
    if (risk_.fills_today < std::numeric_limits<std::uint64_t>::max()) ++risk_.fills_today;
    const double equity = engine.marked_equity_at(price, fx);
    if (std::isfinite(equity) && (!risk_.has_peak || equity > risk_.peak_equity)) {
        risk_.peak_equity = equity;
        risk_.has_peak = true;
    }
}

void NativeExecutionConsumer::risk_evaluate(BacktestEngine& engine,
                                            const NativeCurrentPointView& point,
                                            CallbackPhase phase, bool owns_frame) {
    const auto* risk = risk_limits();
    if (!risk || failed() || consuming_request_) return;
    const double price = point.price;
    if (const auto day = risk_day(point.decision.coordinate.open_ms)) {
        if (!risk_.has_day || *day != risk_.day_ordinal)
            risk_roll_day(engine, *day, price, engine.active_account_currency_fx());
    }
    const double equity = engine.marked_equity(price);
    if (std::isfinite(equity) && (!risk_.has_peak || equity > risk_.peak_equity)) {
        risk_.peak_equity = equity;
        risk_.has_peak = true;
    }
    // A run block is terminal: nothing further is measured or reported.
    if (!risk_.run_block && !std::isfinite(equity)) {
        engine_command_value_invalid_or_count("risk.equity",
            EngineValueStage::risk, EngineValueReason::nonfinite);
    }
    if (risk_.run_block || !std::isfinite(equity)) return;
    const bool day_blocked = risk_.day_block.has_value() && risk_.has_day
        && risk_.day_ordinal == risk_.day_block_day;
    // Declaration order, one breach per evaluation: the first limit that is
    // reached owns this point's event.
    if (risk->max_drawdown && risk_.has_peak) {
        const double limit = risk->max_drawdown->percent
            ? risk_.peak_equity * risk->max_drawdown->value / 100.0
            : risk->max_drawdown->value;
        if (std::isfinite(risk->max_drawdown->value) && !std::isfinite(limit)) {
            engine_command_value_invalid_or_count("risk.threshold", EngineValueStage::risk,
                std::isfinite(risk_.peak_equity) ? EngineValueReason::numeric_overflow
                                               : EngineValueReason::nonfinite);
        }
        const double observed = risk_.peak_equity - equity;
        if (std::isfinite(limit) && limit > 0.0 && observed >= limit) {
            risk_fire(engine, native_order::RiskLimitKind::MaxDrawdown, limit, observed,
                      point, phase, owns_frame);
            return;
        }
    }
    if (risk->max_intraday_loss && risk_.has_day && !day_blocked) {
        const double limit = risk->max_intraday_loss->percent
            ? risk_.day_open_equity * risk->max_intraday_loss->value / 100.0
            : risk->max_intraday_loss->value;
        if (std::isfinite(risk->max_intraday_loss->value) && !std::isfinite(limit)) {
            engine_command_value_invalid_or_count("risk.threshold", EngineValueStage::risk,
                std::isfinite(risk_.day_open_equity) ? EngineValueReason::numeric_overflow
                                                   : EngineValueReason::nonfinite);
        }
        const double observed = risk_.day_open_equity - equity;
        if (std::isfinite(limit) && limit > 0.0 && observed >= limit) {
            risk_fire(engine, native_order::RiskLimitKind::MaxIntradayLoss, limit, observed,
                      point, phase, owns_frame);
            return;
        }
    }
    if (risk->max_consecutive_loss_days
        && risk_.consecutive_loss_days >= *risk->max_consecutive_loss_days) {
        risk_fire(engine, native_order::RiskLimitKind::MaxConsecutiveLossDays,
                  static_cast<double>(*risk->max_consecutive_loss_days),
                  static_cast<double>(risk_.consecutive_loss_days), point, phase, owns_frame);
        return;
    }
    if (risk->max_fills_per_day && risk_.has_day && !day_blocked
        && risk_.fills_today >= *risk->max_fills_per_day) {
        risk_fire(engine, native_order::RiskLimitKind::MaxFillsPerDay,
                  static_cast<double>(*risk->max_fills_per_day),
                  static_cast<double>(risk_.fills_today), point, phase, owns_frame);
    }
}

void NativeExecutionConsumer::risk_fire(BacktestEngine& engine,
                                        native_order::RiskLimitKind kind, double limit,
                                        double observed, const NativeCurrentPointView& point,
                                        CallbackPhase phase, bool owns_frame) {
    const auto* risk = risk_limits();
    if (!risk) return;
    // The block latches BEFORE anything else happens at this point, so the
    // kernel's own flatten cannot re-enter this breach through the fill it
    // drives, and a further evaluation at the same point sees a blocked run.
    const bool day_scope = kind == native_order::RiskLimitKind::MaxIntradayLoss
        || kind == native_order::RiskLimitKind::MaxFillsPerDay;
    if (day_scope) {
        risk_.day_block = kind;
        risk_.day_block_day = risk_.day_ordinal;
    } else {
        risk_.run_block = kind;
    }
    native_order::NativeRiskEvent event;
    event.kind = kind;
    event.limit = limit;
    event.observed = observed;
    event.day_ordinal = risk_.has_day ? risk_.day_ordinal : 0;
    event.cursor.point = point.decision.coordinate;
    CoreStep step = direct_mutation_
        ? core_step(requests_.apply_risk_event(event, next_timeline_ordinal_))
        : core_step(requests_.prepare_risk_event(event, next_timeline_ordinal_));
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return;
    }
    if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                     point.decision.coordinate.ordinal)) {
        return;
    }
    if (risk->action != NativeRiskAction::FlattenAndBlock) return;
    const double held = std::abs(position(engine).signed_units);
    if (!(held > 0.0)) return;
    // One kernel-originated Flatten, executed at this very point inside the
    // breach's own frame. finish_callback closes that frame and delivers the
    // fill, exactly as the callback that could have driven it would. At the
    // close calculation the caller still holds its own frame and closes it
    // afterwards, so this borrows it rather than nesting a second one.
    if (owns_frame) enter_point_frame(engine, point, phase);
    native_order::RequestHandle target;
    if (kernel_submit_liquidation(engine, 0.0, held,
                                  point.decision.coordinate.effective_time_ms,
                                  point.decision.coordinate.interval_index, &target,
                                  native_order::RequestOrigin::KernelRisk,
                                  kNativeRiskLabel, kNativeRiskComment)) {
        (void)execute_current(engine, {target, NativeCurrentPriceRule::AsPresented});
    }
    if (owns_frame) finish_callback(engine, point.decision.coordinate.ordinal);
}

void NativeExecutionConsumer::fail_preparation(
        BacktestEngine& engine, const native_order::PreparationError& error,
        NativeFailureOperation operation) {
    NativeFailureCode code = NativeFailureCode::Contract;
    switch (error.code) {
    case native_order::CoreFailure::NonrepresentableQuantity:
    case native_order::CoreFailure::UnrepresentableReservation:
    case native_order::CoreFailure::InvalidProposal:
    case native_order::CoreFailure::InvalidScope:
        code = NativeFailureCode::SettlementFailure;
        break;
    case native_order::CoreFailure::MissingObservation:
    case native_order::CoreFailure::ObservationMismatch:
        code = NativeFailureCode::SettlementFailure;
        break;
    default:
        code = NativeFailureCode::Contract;
        break;
    }
    NativeFailure failure{code, operation, error.cause.ordinal,
                          static_cast<uint32_t>(error.code)};
    failure.context = native_failure_context_in_run(
            requests_.identity(), &error.cause, &error.target, nullptr);
    fail(engine, failure);
    render(engine, "native working-request preparation failed");
}

void NativeExecutionConsumer::catch_up_timeline() noexcept {
    // The core's last committed ordinal, which a retired journal prefix does
    // not move (0 before the first commit, which catches nothing up).
    const uint64_t last = requests_.last_ordinal();
    if (last >= next_timeline_ordinal_) next_timeline_ordinal_ = last + 1;
}

bool NativeExecutionConsumer::install_mutation(
        BacktestEngine& engine, native_order::PreparedMutation&& prepared,
        NativeFailureOperation operation, uint64_t ordinal) {
    if (!prepared) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, operation, ordinal});
        render(engine, "native mutation install missing preparation");
        return false;
    }
    const auto result = requests_.install_mutation(std::move(prepared));
    if (const auto* err = std::get_if<native_order::InstallError>(&result)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, operation, ordinal,
                                   static_cast<uint32_t>(*err)});
        render(engine, "native mutation install failed");
        return false;
    }
    note_install(std::get<native_order::Installed>(result).events);
    return true;
}

bool NativeExecutionConsumer::apply_execution(
        BacktestEngine& engine, const native_order::RequestHandle& target,
        const native_order::ExecutionProposal& proposal,
        const native_order::CommittedExecutionFacts& facts, uint64_t ordinal,
        bool open_activation_grant) {
    const auto result = requests_.apply_execution(target, proposal, facts, next_timeline_ordinal_,
                                                  open_activation_grant);
    if (const auto* err = std::get_if<native_order::InstallError>(&result)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract,
                                   NativeFailureOperation::Settlement, ordinal,
                                   static_cast<uint32_t>(*err)});
        render(engine, "native execution install failed after settlement");
        return false;
    }
    note_install(std::get<native_order::Installed>(result).events);
    return true;
}

void NativeExecutionConsumer::note_install(const native_order::EventRange& events) noexcept {
    note_committed_events(events);
    clear_cohort_target_cache();
    catch_up_timeline();
}

NativeExecutionConsumer::CoreStep NativeExecutionConsumer::core_step(
        native_order::Preparation<native_order::PreparedMutation>&& prepared) {
    if (auto* token = std::get_if<native_order::PreparedMutation>(&prepared)) {
        return std::move(*token);
    }
    if (const auto* none = std::get_if<native_order::NoChange>(&prepared)) return *none;
    return std::get<native_order::PreparationError>(prepared);
}

NativeExecutionConsumer::CoreStep NativeExecutionConsumer::core_step(
        native_order::Preparation<native_order::Installed>&& applied) {
    if (const auto* done = std::get_if<native_order::Installed>(&applied)) return *done;
    if (const auto* none = std::get_if<native_order::NoChange>(&applied)) return *none;
    return std::get<native_order::PreparationError>(applied);
}

bool NativeExecutionConsumer::settle_step(BacktestEngine& engine, CoreStep&& step,
                                          NativeFailureOperation operation, uint64_t ordinal) {
    if (const auto* done = std::get_if<native_order::Installed>(&step)) {
        note_install(done->events);
        return true;
    }
    auto* token = std::get_if<native_order::PreparedMutation>(&step);
    return token && install_mutation(engine, std::move(*token), operation, ordinal);
}

NativeExecutionConsumer::CoreStep NativeExecutionConsumer::trigger_step(
        const NativeRunSpec* spec, const native_order::RequestHandle& target,
        const native_order::TriggerTransition& transition,
        native_order::DriverEligibilityClass driver_class,
        std::optional<native_order::Side> side, bool open_grant) {
    const native_order::ActivationGrid trigger_grid = activation_grid(*spec);
    return direct_mutation_
        ? core_step(requests_.apply_trigger(target, transition, driver_class,
                                            next_timeline_ordinal_, side, trigger_grid,
                                            open_grant))
        : core_step(requests_.prepare_trigger(target, transition, driver_class,
                                              next_timeline_ordinal_, side, trigger_grid,
                                              open_grant));
}

bool NativeExecutionConsumer::install_execution(
        BacktestEngine& engine, native_order::PreparedExecution&& prepared,
        const native_order::CommittedExecutionFacts& facts, uint64_t ordinal) {
    if (!prepared) {
        fail(engine, NativeFailure{NativeFailureCode::Contract,
                                   NativeFailureOperation::Settlement, ordinal});
        render(engine, "native execution install missing preparation");
        return false;
    }
    const auto result = requests_.install_execution(std::move(prepared), facts);
    if (const auto* err = std::get_if<native_order::InstallError>(&result)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract,
                                   NativeFailureOperation::Settlement, ordinal,
                                   static_cast<uint32_t>(*err)});
        render(engine, "native execution install failed after settlement");
        return false;
    }
    note_install(std::get<native_order::Installed>(result).events);
    return true;
}

namespace {
using DependencyScratchKey = std::array<std::uint64_t, 4>;
enum : std::uint64_t { dependency_edge, dependency_pending };

detail::ScratchBytes dependency_bytes(const void* data, std::size_t size) noexcept {
    return {static_cast<const std::byte*>(data), size};
}

detail::ScratchBuffer dependency_buffer(void* data, std::size_t size) noexcept {
    return {static_cast<std::byte*>(data), size};
}

detail::ScratchStatus compare_dependency_scratch(
        void*, const detail::ScratchByteSource& a, const detail::ScratchByteSource& b,
        int& order) noexcept {
    DependencyScratchKey ka{}, kb{};
    if (a.size() != sizeof ka || b.size() != sizeof kb)
        return detail::ScratchStatus::programming_error;
    auto status = a.read(0, dependency_buffer(ka.data(), sizeof ka));
    if (status != detail::ScratchStatus::ok) return status;
    status = b.read(0, dependency_buffer(kb.data(), sizeof kb));
    if (status != detail::ScratchStatus::ok) return status;
    order = ka < kb ? -1 : kb < ka ? 1 : 0;
    return detail::ScratchStatus::ok;
}

void require_dependency_scratch(detail::ScratchStatus status, const detail::ScratchReadback& store) {
    if (status != detail::ScratchStatus::ok) {
        if (status == detail::ScratchStatus::io_error) detail::rethrow_carried_scratch_failure(store.carried_failure());
        if (status == detail::ScratchStatus::io_error) throw coded<std::logic_error>(RunFailureCode::scratch_io_failed, {}, "dependency scratch contract operation failed");
        throw std::logic_error("dependency scratch contract operation failed");
    }
}

class DependencyScratchTransaction {
public:
    explicit DependencyScratchTransaction(detail::CommandScratchStore& store) : store_(store) {
        require_dependency_scratch(store_.begin(), store_);
    }
    ~DependencyScratchTransaction() {
        if (store_.transaction_active()) (void)store_.rollback();
    }
    void finish() { require_dependency_scratch(store_.rollback(), store_); }
private:
    detail::CommandScratchStore& store_;
};
} // namespace

detail::ScratchKeyOrder NativeExecutionConsumer::dependency_scratch_order() noexcept {
    return {0x5830380000000001ULL, nullptr, compare_dependency_scratch};
}

void NativeExecutionConsumer::set_dependency_scratch(detail::CommandScratchStore& store) {
    require_dependency_scratch(store.status(), store);
    if (store.transaction_active() || store.record_count() != 0
        || (dependency_scratch_ && dependency_scratch_->transaction_active()))
        throw std::logic_error("dependency scratch must be exclusively owned and empty");
    dependency_scratch_ = &store;
}

void NativeExecutionConsumer::drain_dependency_queue(
        BacktestEngine& engine,
        const std::vector<std::pair<native_order::EventId, native_order::RequestHandle>>& seeds,
        NativeFailureOperation operation) {
    if (failed() || seeds.empty()) return;
    try {
        if (!dependency_scratch_)
            throw std::logic_error("run owner did not provision dependency scratch");
        auto& scratch = *dependency_scratch_;
        DependencyScratchTransaction transaction(scratch);
        auto& census = dependency_scratch_stats_;
        census = {};
        const auto put = [&](const DependencyScratchKey& key, detail::ScratchBytes value) {
            detail::ScratchSpanSource k(dependency_bytes(key.data(), sizeof key)), v(value);
            detail::ScratchHandle handle = detail::scratch_no_handle;
            require_dependency_scratch(scratch.put(k, v, handle), scratch);
        };
        const auto key_at = [&](detail::ScratchHandle handle) {
            DependencyScratchKey key{};
            require_dependency_scratch(scratch.read(handle, detail::ScratchField::key, 0,
                dependency_buffer(key.data(), sizeof key)), scratch);
            return key;
        };
        const auto seek = [&](const DependencyScratchKey& key,
                              detail::ScratchHandle current = detail::scratch_no_handle) {
            detail::ScratchSpanSource probe(dependency_bytes(key.data(), sizeof key));
            detail::ScratchHandle result = detail::scratch_no_handle;
            const auto before = scratch.stats().page_reads;
            const auto status = current == detail::scratch_no_handle
                ? scratch.lower_bound(probe, result) : scratch.next(current, result);
            ++census.lookups;
            census.max_lookup_reads = std::max(census.max_lookup_reads,
                                               scratch.stats().page_reads - before);
            if (status != detail::ScratchStatus::end) require_dependency_scratch(status, scratch);
            return result;
        };
        // Parent-terminal settlement only erases live rows, without callbacks.
        // Index their frozen book priorities once, then visit only one parent's
        // edges per enqueue. Every accepted Wait parent belongs to this run.
        for (const auto& live : requests_.live()) {
            ++census.book_rows;
            const auto* wait = std::get_if<native_order::Wait>(&live.authority);
            if (!wait) continue;
            ++census.waiting_rows;
            put({dependency_edge, wait->parent.incarnation, live.priority(),
                 live.handle().incarnation}, {});
        }
        std::uint64_t sequence = 0;
        const auto enqueue = [&](const native_order::EventId& cause,
                                 const native_order::RequestHandle& parent,
                                 std::size_t seed) {
            if (parent.run != requests_.identity()) return;
            auto handle = seek({dependency_edge, parent.incarnation, 0, 0});
            while (handle != detail::scratch_no_handle) {
                const auto key = key_at(handle);
                ++census.edge_rows;
                if (key[0] != dependency_edge || key[1] != parent.incarnation) break;
                const native_order::RequestHandle child{requests_.identity(), key[3]};
                const auto* live = requests_.find_live(child);
                const auto* wait = live ? std::get_if<native_order::Wait>(&live->authority) : nullptr;
                if (wait && wait->parent == parent) {
                    // The cause's run identity is borrowed from the original
                    // seed, including for descendants. No identity bytes or
                    // request payload are copied into queue scratch.
                    const std::array<std::uint64_t, 2> item{seed, key[3]};
                    put({dependency_pending, cause.ordinal, key[2], sequence++},
                        dependency_bytes(item.data(), sizeof item));
                    ++census.queued_rows;
                }
                handle = seek({}, handle);
            }
        };
        for (std::size_t seed = 0; seed < seeds.size(); ++seed) {
            ++census.seed_rows;
            enqueue(seeds[seed].first, seeds[seed].second, seed);
        }
        while (!failed()) {
            const auto handle = seek({dependency_pending, 0, 0, 0});
            if (handle == detail::scratch_no_handle) break;
            const auto key = key_at(handle);
            std::array<std::uint64_t, 2> item{};
            require_dependency_scratch(scratch.read(handle, detail::ScratchField::value, 0,
                dependency_buffer(item.data(), sizeof item)), scratch);
            ++census.popped_rows;
            auto cause = seeds[static_cast<std::size_t>(item[0])].first;
            cause.ordinal = key[1];
            const native_order::RequestHandle child{requests_.identity(), item[1]};
            require_dependency_scratch(scratch.erase(handle), scratch);
            const int64_t fallback_time = current_decision_time_ms();
            const int fallback_bar = current_decision_bar_index();
            CoreStep step = direct_mutation_
                ? core_step(requests_.apply_parent_terminal(
                      cause, child, next_timeline_ordinal_, fallback_time, fallback_bar))
                : core_step(requests_.prepare_parent_terminal(
                      cause, child, next_timeline_ordinal_, fallback_time, fallback_bar));
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, operation);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) continue;
            if (!settle_step(engine, std::move(step), operation, cause.ordinal)) return;
            if (!requests_.find_live(child) && requests_.last_ordinal() != 0) {
                cause.ordinal = requests_.last_ordinal();
                enqueue(cause, child, static_cast<std::size_t>(item[0]));
            }
        }
        transaction.finish();
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, operation,
                                   seeds.empty() ? 0 : seeds.front().first.ordinal});
        render_exception(engine, e);
    }
}

void NativeExecutionConsumer::drain_parent_terminal(
        BacktestEngine& engine, const native_order::EventId& cause,
        const native_order::RequestHandle& parent,
        NativeFailureOperation operation) {
    // Most source replacements have no WaitForApplied descendants.  Avoid
    // constructing the dependency queue (and its seed allocation) for that
    // ordinary no-op while retaining the exact queue path once a child exists.
    if (!requests_.has_waiting_children(parent)) return;
    std::vector<std::pair<native_order::EventId, native_order::RequestHandle>> seeds;
    try {
        seeds.push_back({cause, parent});
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, operation, cause.ordinal});
        render_exception(engine, e);
        return;
    }
    drain_dependency_queue(engine, seeds, operation);
}

void NativeExecutionConsumer::drain_after_applied(
        BacktestEngine& engine, const native_order::EventId& applied,
        const native_order::RequestHandle& filler) {
    try {
        auto& seeds = drain_seeds_;
        seeds.clear();
        auto note_absent = [&](const native_order::RequestHandle& parent) {
            if (requests_.find_live(parent) != nullptr || requests_.last_ordinal() == 0) return;
            native_order::EventId cause = applied;
            cause.ordinal = requests_.last_ordinal();
            seeds.push_back({std::move(cause), parent});
        };

        // The three lists below are read into the consumer's scratch, one
        // after another; each is consumed before the next is read.
        auto& recipients = drain_handles_;
        requests_.group_recipients(applied, recipients);
        for (const auto& recipient : recipients) {
            if (failed()) return;
            CoreStep step = direct_mutation_
                ? core_step(requests_.apply_group_effect(applied, recipient,
                                                         next_timeline_ordinal_))
                : core_step(requests_.prepare_group_effect(applied, recipient,
                                                           next_timeline_ordinal_));
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, NativeFailureOperation::Settlement);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) continue;
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                             applied.ordinal)) {
                return;
            }
            note_absent(recipient);
        }

        auto& children = drain_handles_;
        requests_.waiting_children(filler, children);
        // The arm of an anchored leg reads the run's price tick (the ladder a
        // rounded anchor snaps to) exactly as acceptance does through
        // CommandContext::price_tick, and offers the host its one level
        // restatement; the core itself stays host-free and sees both as
        // values. A throwing hook latches CallbackException exactly like
        // resolve_execution_terms and the arm below is not installed. Only an
        // anchored leg's arm reads either, so the hook is built only when a
        // waiting child is anchored.
        native_order::ArmContext arm;
        if (const auto* spec = spec_ptr()) arm.price_tick = spec->price_tick;
        auto* host = native_host(engine);
        const bool anchored_child = std::any_of(
            children.begin(), children.end(), [this](const native_order::RequestHandle& child) {
                const auto* waiting = requests_.find_live(child);
                return waiting && std::holds_alternative<native_order::FromOwnerFill>(
                                      waiting->request().anchor);
            });
        if (host && anchored_child) {
            arm.resolve_level = [this, &engine, host, &applied](
                    const native_order::LiveRequest& leg,
                    const native_order::ExecutionAppliedEvent& owner_fill,
                    native_order::Side leg_side, double offset,
                    double kernel_level) -> std::optional<double> {
                NativeAnchoredLevelView view;
                view.owner = owner_fill.handle();
                view.owner_applied_ordinal = applied.ordinal;
                view.owner_lot_incarnation = owner_fill.opened_lot_incarnation;
                view.owner_fill_price = owner_fill.resolved_price;
                view.owner_cursor = owner_fill.cursor;
                view.leg = leg.handle();
                view.leg_side = leg_side;
                view.trigger = std::holds_alternative<native_order::Stop>(leg.request().trigger)
                    ? NativeAnchoredTrigger::Stop
                    : std::holds_alternative<native_order::Trail>(leg.request().trigger)
                        ? NativeAnchoredTrigger::TrailArm
                        : NativeAnchoredTrigger::Limit;
                view.offset = offset;
                view.price_tick = spec_ptr() ? spec_ptr()->price_tick : 0.0;
                view.kernel_level = kernel_level;
                try {
                    return host->resolve_anchored_level(view);
                } catch (const std::exception& e) {
                    fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                               NativeFailureOperation::Settlement,
                                               applied.ordinal});
                    render_exception(engine, e);
                } catch (...) {
                    fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                               NativeFailureOperation::Settlement,
                                               applied.ordinal});
                    render_unclassified(engine, "native anchored level callback exception");
                }
                return std::nullopt;
            };
        }
        for (const auto& child : children) {
            if (failed()) return;
            std::optional<native_order::OpeningObservation> observation;
            if (requests_.find_live(child)) {
                observation = read_opening(engine, filler, engine.position_cycle_seq_);
            }
            // An anchored leg's arm consults the host's restatement, and a
            // hook that fails the run leaves the arm uninstalled: that arm is
            // prepared, and installed only if the run is still going. Every
            // other arm consults nothing and is applied at once.
            const auto* waiting = requests_.find_live(child);
            const bool restated = arm.resolve_level && waiting
                && std::holds_alternative<native_order::FromOwnerFill>(
                       waiting->request().anchor);
            CoreStep step;
            if (direct_mutation_ && !restated) {
                step = core_step(requests_.apply_owner_applied(applied, child, observation,
                                                               next_timeline_ordinal_, arm));
            } else {
                auto prep = requests_.prepare_owner_applied(applied, child, observation,
                                                            next_timeline_ordinal_, arm);
                step = core_step(std::move(prep));
            }
            if (failed()) return;
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, NativeFailureOperation::Settlement);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) continue;
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                             applied.ordinal)) {
                return;
            }
            note_absent(child);
        }

        auto& bound = drain_handles_;
        requests_.bound_close_handles(bound);
        for (const auto& handle : bound) {
            if (failed()) return;
            // Held: the target read may read other spilled rows.
            const auto held = requests_.hold_live(handle);
            const auto* live = held.get();
            auto target = read_target(engine, live);
            CoreStep step = direct_mutation_
                ? core_step(requests_.apply_bound_expiry(applied, handle, target,
                                                         next_timeline_ordinal_))
                : core_step(requests_.prepare_bound_expiry(applied, handle, target,
                                                           next_timeline_ordinal_));
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, NativeFailureOperation::Settlement);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) continue;
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                             applied.ordinal)) {
                return;
            }
            note_absent(handle);
        }

        // The queue drains the waiting children of its seeds: with no other
        // seed and none waiting on the filler it would drain nothing, so the
        // filler's seed is not built (the trigger-band and scratch reuse), as drain_parent_terminal
        // already does for a single parent.
        if (seeds.empty() && !requests_.has_waiting_children(filler)) return;
        seeds.push_back({applied, filler});
        drain_dependency_queue(engine, seeds, NativeFailureOperation::Settlement);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Settlement, applied.ordinal});
        render_exception(engine, e);
    }
}

void NativeExecutionConsumer::observe_trails(
        BacktestEngine& engine, const NativeDriverPoint& point,
        const native_order::MatchCursor& cursor, bool continuous, double price) {
    if (!std::isfinite(price) || failed()) return;
    const auto* spec = spec_ptr();
    if (!spec) return;
    // A path with only market/limit/stop requests has no trailing state to
    // advance. The collector checks resident active rows when every spilled
    // row is dormant; it otherwise makes the same eager entry snapshot.
    const bool has_trails = collect_match_trails(point, cursor, continuous);
    if (!has_trails) {
        return;
    }
    const auto here = path_point(point.coordinate, callback_context_.sub_index, margin_path_high_first_);
    // Snapshot collection precedes target/eligibility reads as in the base.
    // Dormant rows are non-cohort, ungrouped requests with a fixed side.
    native_order::EvaluationContext evaluation;
    evaluation.cursor = cursor;
    evaluation.driver_class = classify_driver(point, continuous);
    evaluation.existing_matching_bit = point.matching;
    // The book as it stood on entry, in the consumer's scratch: match_path is
    // the only caller, and nothing below reaches either function again.
    auto& handles = match_trail_handles_;
    // The collector reuses this buffer's capacity without decoding spilled
    // dormant rows. Active rows retain priority order and every active trail
    // is included, so the mutation loop below is the eager loop.
    for (const auto& handle : handles) {
        if (failed()) return;
        // Held: the cohort side read below may read other spilled rows.
        const auto held = requests_.hold_live(handle);
        const auto* live = held.get();
        if (!live) continue;
        const auto& target = live->request().destination;
        if (target && (here < *target || (here == *target && continuous && cursor.t < 1.0)))
            continue;
        evaluation.cohort_side = scratch_cohort_side(engine, *live);
        if (std::holds_alternative<native_order::CohortClose>(live->authority)
            && !evaluation.cohort_side) {
            continue;
        }
        // The open activation grant of this handle at this cursor, for the
        // eligibility test and the trigger transition below.
        const bool open_grant = open_activation_granted(handle, cursor.point);
        if (!requests_.evaluation_eligible(*live, evaluation, open_grant)) continue;
        const auto* track = std::get_if<native_order::TrailTrack>(&live->trigger_state);
        if (!track) continue;
        const bool buy = scratch_request_is_buy(engine, *live);
        if (!native_matching::trail_best_improves(track->best, price, buy)) continue;
        CoreStep step;
        try {
            const native_order::TriggerTransition extremum =
                native_order::ObserveTrailExtremum{cursor, price};
            const native_order::ActivationGrid trigger_grid = activation_grid(*spec);
            step = direct_mutation_
                ? core_step(requests_.apply_trigger(
                      handle, extremum, evaluation.driver_class, next_timeline_ordinal_,
                      evaluation.cohort_side, trigger_grid, open_grant))
                : core_step(requests_.prepare_trigger(
                      handle, extremum, evaluation.driver_class, next_timeline_ordinal_,
                      evaluation.cohort_side, trigger_grid, open_grant));
        } catch (const std::exception& e) {
            fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                       NativeFailureOperation::Settlement, cursor.point.ordinal});
            render_exception(engine, e);
            return;
        }
        if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *err, NativeFailureOperation::Settlement);
            return;
        }
        if (std::holds_alternative<native_order::NoChange>(step)) continue;
        if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                         cursor.point.ordinal)) {
            return;
        }
    }
}

void NativeExecutionConsumer::match_point(BacktestEngine& engine, const NativeDriverPoint& point) {
    match_discrete(engine, point, point.coordinate.path_phase == NativePathPhase::Open
        ? NativeMarginCheckKind::BarOpen : NativeMarginCheckKind::Calculation);
}

bool NativeExecutionConsumer::match_discrete(
        BacktestEngine& engine, const NativeDriverPoint& point, NativeMarginCheckKind kind) {
    const auto& at = point.coordinate;
    if (kind == NativeMarginCheckKind::BarOpen && has_position_margin() && !failed()
        && static_cast<const PositionMarginState&>(*host_state_).waiting.sent < at.ordinal) {
        if (const auto target = queue_waiting_margin(engine, at))
            grant_bar_open_liquidation(engine, *target, at);
    }
    if (!match_quiet_point(engine, point))
        match_path(engine, point, false, point.raw_price, point.raw_price);
    // The opening, tick or calculation callback can have executed the
    // only orders itself, leaving nothing for the matcher to visit.
    if (!applied_notifications_.empty()) finish_fill_print(engine);
    if (pre_open_birth_point_ordinal_ == point.coordinate.ordinal) {
        pre_open_birth_point_ordinal_ = 0;
        pre_open_birth_time_ms_ = 0;
        pre_open_births_.clear();
    }
    // The open activation grants end with the match of the Open they were
    // recorded for, exactly as the pre-open births above do.
    if (activation_birth_point_ordinal_ == point.coordinate.ordinal) {
        activation_birth_point_ordinal_ = 0;
        activation_birth_time_ms_ = 0;
        activation_births_.clear();
    }
    // A fill on the way can send a call, but only the next point can
    // size and trade it. Test its age before the point check replaces it.
    if (kind == NativeMarginCheckKind::IntrabarSample && has_position_margin()
        && static_cast<const PositionMarginState&>(*host_state_).waiting.sent >= at.ordinal)
        return false;
    settle_point_margin(engine, point);
    return true;
}

bool NativeExecutionConsumer::pre_open_birth_eligible(
        const native_order::RequestHandle& handle, const NativeDriverPoint& point) const noexcept {
    if (pre_open_birth_point_ordinal_ != point.coordinate.ordinal
        || pre_open_birth_time_ms_ != point.coordinate.effective_time_ms
        || (point.coordinate.path_phase != NativePathPhase::Open
            && point.coordinate.provenance != NativePriceProvenance::ObservedPrint)) {
        return false;
    }
    return std::find(pre_open_births_.begin(), pre_open_births_.end(), handle)
        != pre_open_births_.end();
}

void NativeExecutionConsumer::record_pre_open_birth(
        const native_order::Request& request, const native_order::RequestHandle& handle) {
    if (callback_phase_ != CallbackPhase::PreOpen || !current_frame_
        || !std::holds_alternative<native_order::Market>(request.trigger)
        || !std::holds_alternative<native_order::ImmediateRemaining>(request.capacity)) {
        return;
    }
    const auto& coordinate = current_frame_->point.decision.coordinate;
    if (coordinate.path_phase != NativePathPhase::Open
        && coordinate.provenance != NativePriceProvenance::ObservedPrint) {
        return;
    }
    pre_open_birth_point_ordinal_ = coordinate.ordinal;
    pre_open_birth_time_ms_ = coordinate.effective_time_ms;
    if (std::find(pre_open_births_.begin(), pre_open_births_.end(), handle)
        == pre_open_births_.end()) {
        pre_open_births_.push_back(handle);
    }
}

bool NativeExecutionConsumer::begin_open_activation(BacktestEngine& engine) {
    // Every refusal is made before anything is written; the caller owns the
    // typed failure. `current_point` is non-null exactly for a running
    // consumer inside a callback with a frame, and the engine must be the one
    // this run began on. Nothing here reaches the host.
    const auto* point = current_point();
    // One scope per Open: the first begin at this point set the marker, even when
    // no command followed, and end_open_activation leaves it, so a second begin
    // at the same Open is refused here -- before anything is written -- and the
    // first scope's grants stay for the match of this Open, which clears the
    // marker with them (match_discrete; begin_ready resets both for a new run).
    // A later Open has another ordinal and begins normally.
    if (open_activation_scope_ || point == nullptr || &engine != downcast_engine_
        || callback_phase_ != CallbackPhase::PreOpen
        || point->decision.coordinate.path_phase != NativePathPhase::Open
        || activation_birth_point_ordinal_ == point->decision.coordinate.ordinal) {
        return false;
    }
    // The grants of any earlier scope end here; the point is the one the open
    // match will present, so the helper can match it exactly.
    activation_births_.clear();
    activation_birth_point_ordinal_ = point->decision.coordinate.ordinal;
    activation_birth_time_ms_ = point->decision.coordinate.effective_time_ms;
    open_activation_scope_ = true;
    return true;
}

void NativeExecutionConsumer::end_open_activation() noexcept {
    // The capture scope alone. The grants it recorded stay for the Open match
    // that follows (match_discrete clears them at its end).
    open_activation_scope_ = false;
}

bool NativeExecutionConsumer::open_activation_granted(
        const native_order::RequestHandle& handle, const NativeCoordinate& at) const noexcept {
    if (activation_births_.empty() || activation_birth_point_ordinal_ != at.ordinal
        || activation_birth_time_ms_ != at.effective_time_ms) {
        return false;
    }
    const bool phase_ok = at.path_phase == NativePathPhase::Open
        || (at.provenance == NativePriceProvenance::ObservedPrint
            && margin_liquidation_ && margin_liquidation_->handle == handle);
    if (!phase_ok) return false;
    return std::find(activation_births_.begin(), activation_births_.end(), handle)
        != activation_births_.end();
}

void NativeExecutionConsumer::record_activation_birth(
        BacktestEngine& engine, const native_order::RequestHandle& handle) {
    if (!open_activation_scope_) return;
    if (std::find(activation_births_.begin(), activation_births_.end(), handle)
        != activation_births_.end()) {
        return;
    }
    try {
        activation_births_.push_back(handle);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

void NativeExecutionConsumer::grant_bar_open_liquidation(
        BacktestEngine& engine, const native_order::RequestHandle& handle,
        const NativeCoordinate& at) {
    if (activation_birth_point_ordinal_ != at.ordinal
        || activation_birth_time_ms_ != at.effective_time_ms) {
        activation_births_.clear();
        activation_birth_point_ordinal_ = at.ordinal;
        activation_birth_time_ms_ = at.effective_time_ms;
    }
    if (std::find(activation_births_.begin(), activation_births_.end(), handle)
        != activation_births_.end()) {
        return;
    }
    try {
        activation_births_.push_back(handle);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Settlement});
        render_exception(engine, e);
    }
}

void NativeExecutionConsumer::revoke_activation_birth(const native_order::RequestHandle& handle) {
    if (activation_births_.empty()) return;
    activation_births_.erase(
        std::remove(activation_births_.begin(), activation_births_.end(), handle),
        activation_births_.end());
}

void NativeExecutionConsumer::match_segment(
        BacktestEngine& engine, const NativeDriverPoint& dest, double from_price) {
    if (!match_quiet_point(engine, dest))
        match_path(engine, dest, true, from_price, dest.raw_price);
    settle_point_margin(engine, dest);
}

std::vector<native_order::OpeningObservation> NativeExecutionConsumer::read_openings(
        const BacktestEngine& engine, const std::vector<native_order::RequestHandle>& handles,
        int64_t cycle) const {
    std::vector<native_order::OpeningObservation> out;
    read_openings_into(engine, handles, cycle, out);
    return out;
}

// read_openings, written over `out` so a caller that keeps it reuses its
// capacity. The rows are ordered by incarnation, ties in handle order: a
// stable sort, whose result is unique. A short list is sorted by stable
// insertion instead of std::stable_sort, whose libstdc++ spelling allocates
// a merge buffer on every call; a long one keeps std::stable_sort.
void NativeExecutionConsumer::read_openings_into(
        const BacktestEngine& engine, const std::vector<native_order::RequestHandle>& handles,
        int64_t cycle, std::vector<native_order::OpeningObservation>& out,
        const native_order::OpeningReadback* frozen) const {
    out.clear();
    if (frozen) {
        const auto count = frozen->count();
        if (count > out.max_size()) throw std::length_error("native opening observations too large");
        out.reserve(static_cast<std::size_t>(count));
        // The freeze already sorted the handles. Keep one owned observation
        // per member so prepare and the post-settlement refresh see the same set.
        for (std::uint64_t i = 0; i != count; ++i) {
            native_order::OpeningObservation row;
            row.queried_opening = frozen_opening_at(*frozen, i);
            row.queried_cycle = cycle;
            out.push_back(std::move(row));
        }
        refresh_openings(engine, out);
        return;
    }
    out.reserve(handles.size());
    for (const auto& handle : handles) {
        native_order::OpeningObservation row;
        row.queried_opening = handle;
        row.queried_cycle = cycle;
        out.push_back(std::move(row));
    }
    const auto by_incarnation = [](const native_order::OpeningObservation& a,
                                   const native_order::OpeningObservation& b) {
        return a.queried_opening.incarnation < b.queried_opening.incarnation;
    };
    constexpr std::size_t kInsertionSortRows = 32;
    if (out.size() <= kInsertionSortRows) {
        for (std::size_t i = 1; i < out.size(); ++i) {
            if (!by_incarnation(out[i], out[i - 1])) continue;
            native_order::OpeningObservation row = std::move(out[i]);
            std::size_t j = i;
            for (; j > 0 && by_incarnation(row, out[j - 1]); --j) out[j] = std::move(out[j - 1]);
            out[j] = std::move(row);
        }
    } else {
        std::stable_sort(out.begin(), out.end(), by_incarnation);
    }
    refresh_openings(engine, out);
}

void NativeExecutionConsumer::refresh_openings(const BacktestEngine& engine,
        std::vector<native_order::OpeningObservation>& openings) const noexcept {
    PF_COHORT_WORK(Refresh); const auto position = read_position(engine);
    for (auto& row : openings) {
        row.current_position = position;
        row.has_live_matching_lot = false;
    }
    if (engine.position_side_ == PositionSide::FLAT || engine.position_cycle_seq_ <= 0) return;
    for (const auto& lot : engine.pyramid_entries_) { PF_COHORT_WORK(RefreshLot);
        auto it = std::lower_bound(openings.begin(), openings.end(), lot.entry_incarnation,
            [](const auto& row, uint64_t incarnation) {
                return row.queried_opening.incarnation < incarnation;
            });
        for (; it != openings.end()
               && it->queried_opening.incarnation == lot.entry_incarnation; ++it) {
            if (it->queried_opening.run == requests_.identity()
                && it->queried_cycle == engine.position_cycle_seq_)
                it->has_live_matching_lot = true;
        }
    }
}

execution::Action NativeExecutionConsumer::narrow_action(
        const native_order::ExecutionPlan& plan) {
    return std::visit([](const auto& payload) -> execution::Action {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, execution::Flatten>
                      || std::is_same_v<T, order_action::Reduce>
                      || std::is_same_v<T, order_action::Transact>) {
            return payload;
        } else {
            throw std::logic_error("native reversal plan reached an action-only settlement");
        }
    }, plan);
}

NativeExecutionTermsFacts NativeExecutionConsumer::build_terms_facts(
        const BacktestEngine& engine, const native_order::LiveRequest& live,
        const native_order::EvaluationContext& evaluation, ExecutionBooks& books,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, double raw_price,
        double default_resolved_price, bool shared_cursor_collision) const {
    NativeExecutionTermsFacts out;
    out.target = live.handle();
    out.definition = live.definition;
    out.cursor = evaluation.cursor;
    out.driver_class = evaluation.driver_class;
    out.trigger_state = live.trigger_state;
    out.remaining = live.remaining;
    out.allowance = evaluation.driver_class == native_order::DriverEligibilityClass::CurrentExecution
        ? native_order::WorkingRequestCore::evaluated_allowance(
              live, evaluation.cursor.point.ordinal)
        : live.allowance;
    out.position = position(engine);
    out.is_buy = std::holds_alternative<native_order::UnboundBookClose>(live.authority)
        ? engine.position_side_ == PositionSide::SHORT : request_is_buy(engine, live);
    out.price_kind = price_kind;
    out.shared_cursor_collision = shared_cursor_collision;
    out.raw_price = raw_price;
    out.default_resolved_price = default_resolved_price;
    out.price_rule = price_rule;
    out.quote_kind = evaluation.driver_class == native_order::DriverEligibilityClass::CurrentExecution
        && current_frame_ ? current_frame_->point.quote_kind
        : NativeCurrentQuoteKind::MarketDecision;
    out.fx_effective_time_ms = evaluation.cursor.point.effective_time_ms;
    out.active_fx = engine.account_currency_fx_at(out.fx_effective_time_ms);
    if (const auto* pending = std::get_if<native_order::PendingDeferred>(&live.pending)) {
        out.pending_group_deduction = pending->total;
    }

    const double step = requests_.instance_->quantity_step;
    books.position = {step};
    double roster_units = 0.0;
    for (const auto& lot : engine.pyramid_entries_) {
        roster_units += lot.qty;
        books.position.add(lot.qty);
        if (!std::isfinite(roster_units)) {
            throw std::logic_error("native terms roster units are not finite");
        }
    }
    const bool opposite = (out.is_buy && engine.position_side_ == PositionSide::SHORT)
        || (!out.is_buy && engine.position_side_ == PositionSide::LONG);
    out.opposite_book_units = opposite ? roster_units : 0.0;

    books.scope = {step};
    const auto target = read_target(engine, &live);
    if (const auto* opening = std::get_if<native_order::OpeningClose>(&live.authority)) {
        const execution::OpeningExposure scope{opening->opening.incarnation, opening->cycle};
        out.scope = scope;
        for (const auto& lot : engine.pyramid_entries_) {
            if (lot.entry_incarnation == opening->opening.incarnation) {
                out.scope_exposure_units += lot.qty;
                books.scope.add(lot.qty);
            }
        }
    } else if (const auto* openings = std::get_if<native_order::OpeningsClose>(&live.authority)) {
        native_order::SelectedExposure scope;
        scope.cycle = openings->cycle;
        for (const auto& row : target.openings) {
            if (row.has_live_matching_lot) scope.incarnations.push_back(row.queried_opening.incarnation);
        }
        out.scope = scope;
        for (const auto& lot : engine.pyramid_entries_) {
            if (std::find(scope.incarnations.begin(), scope.incarnations.end(),
                          lot.entry_incarnation) != scope.incarnations.end()) {
                out.scope_exposure_units += lot.qty;
                books.scope.add(lot.qty);
            }
        }
    } else if (std::holds_alternative<native_order::CohortClose>(live.authority)) {
        native_order::SelectedExposure scope;
        if (const auto* position = std::get_if<native_order::PositionNonflat>(
                &target.current_position)) {
            scope.cycle = position->cycle;
        }
        for (const auto& row : target.openings) {
            if (row.has_live_matching_lot) scope.incarnations.push_back(row.queried_opening.incarnation);
        }
        out.scope = scope;
        for (const auto& lot : engine.pyramid_entries_) {
            if (std::find(scope.incarnations.begin(), scope.incarnations.end(),
                          lot.entry_incarnation) != scope.incarnations.end()) {
                out.scope_exposure_units += lot.qty;
                books.scope.add(lot.qty);
            }
        }
    } else {
        out.scope = execution::Book{};
        out.scope_exposure_units = roster_units;
        books.scope = books.position;
    }

    const auto& trigger = live.request().trigger;
    if (std::holds_alternative<native_order::LimitReady>(live.trigger_state)
        || std::holds_alternative<native_order::StopLimitLive>(live.trigger_state)) {
        if (const auto* limit = std::get_if<native_order::Limit>(&trigger)) {
            out.trigger_level = limit->price;
        } else if (const auto* stop_limit = std::get_if<native_order::StopLimit>(&trigger)) {
            out.trigger_level = stop_limit->limit;
        } else {
            throw std::logic_error("native limit state has no limit trigger");
        }
    } else if (std::holds_alternative<native_order::StopActive>(live.trigger_state)) {
        const auto* stop = std::get_if<native_order::Stop>(&trigger);
        if (!stop) throw std::logic_error("native stop state has no stop trigger");
        out.trigger_level = stop->price;
    } else if (const auto* active = std::get_if<native_order::TrailActive>(&live.trigger_state)) {
        const auto* trail = std::get_if<native_order::Trail>(&trigger);
        double stop = 0.0;
        if (!trail || !native_matching::checked_trail_stop(
                active->best_at_trigger, trail->offset, out.is_buy, &stop, ladder_tick())) {
            throw std::logic_error("native active trail has no representable trigger");
        }
        out.trigger_level = stop;
    } else if (!std::holds_alternative<native_order::MarketReady>(live.trigger_state)
               && evaluation.driver_class != native_order::DriverEligibilityClass::CurrentExecution) {
        throw std::logic_error("native nonfillable state reached terms coordinator");
    }
    return out;
}

native_order::ExecutionPlan NativeExecutionConsumer::plan_from_terms(
        native_order::HostSizedKind kind, std::optional<native_order::Side> side,
        native_order::OpeningShape shape, double after, double allowance_left,
        double opposite_book_units) {
    if (kind == native_order::HostSizedKind::Close) {
        return order_action::Reduce{std::min(after, allowance_left)};
    }
    if (!side) throw std::logic_error("native host-sized opening has no side");
    const double signed_after = *side == native_order::Side::Long ? after : -after;
    switch (shape) {
    case native_order::OpeningShape::Transact:
        return order_action::Transact{*side == native_order::Side::Long
            ? std::min(after, allowance_left) : -std::min(after, allowance_left)};
    case native_order::OpeningShape::ReverseTo:
        return execution::ReverseTo{signed_after};
    case native_order::OpeningShape::CloseOpposite:
        if (after == opposite_book_units) return execution::Flatten{};
        return order_action::Reduce{after};
    }
    throw std::logic_error("native host-sized opening shape is unknown");
}

NativeExecutionConsumer::ResolvedCandidate NativeExecutionConsumer::inspect_candidate(
        const BacktestEngine& engine, const native_order::LiveRequest& live,
        const native_order::MatchCursor& cursor, double resolved, double fx,
        const native_order::ExecutionPlan* plan_override) const {
    ResolvedCandidate candidate;
    candidate.target = read_target(engine, &live);
    if (const auto* opening = std::get_if<native_order::OpeningClose>(&live.authority)) {
        if (opening->opening.run != requests_.identity())
            throw std::logic_error("native opening scope identity mismatch");
        const execution::OpeningExposure scope{opening->opening.incarnation, opening->cycle};
        candidate.scope = scope;
        candidate.financial_scope = scope;
    } else if (const auto* openings = std::get_if<native_order::OpeningsClose>(&live.authority)) {
        native_order::SelectedExposure scope;
        scope.cycle = openings->cycle;
        scope.incarnations.reserve(candidate.target.openings.size());
        for (const auto& row : candidate.target.openings) {
            if (row.queried_opening.run != requests_.identity())
                throw std::logic_error("native selected scope identity mismatch");
            if (row.has_live_matching_lot) scope.incarnations.push_back(row.queried_opening.incarnation);
        }
        candidate.selected = execution::SelectedOpeningSet{scope.cycle, scope.incarnations};
        candidate.scope = std::move(scope);
    } else if (std::holds_alternative<native_order::CohortClose>(live.authority)) {
        const auto* position = std::get_if<native_order::PositionNonflat>(
            &candidate.target.current_position);
        if (!position) throw std::logic_error("native cohort selection is flat");
        native_order::SelectedExposure scope;
        scope.cycle = position->cycle;
        scope.incarnations.reserve(candidate.target.openings.size());
        for (const auto& row : candidate.target.openings) {
            if (row.queried_opening.run != requests_.identity()) {
                throw std::logic_error("native cohort scope identity mismatch");
            }
            if (row.has_live_matching_lot) scope.incarnations.push_back(row.queried_opening.incarnation);
        }
        if (scope.incarnations.empty()) throw std::logic_error("native cohort selection is empty");
        candidate.scope = requests_.cohort_fill_scope(std::move(scope));
        if (const auto* own = std::get_if<native_order::SelectedExposure>(&candidate.scope)) {
            candidate.selected = execution::SelectedOpeningSet{own->cycle, own->incarnations};
        }
    } else if (!std::holds_alternative<native_order::BookTransaction>(live.authority)
               && !std::holds_alternative<native_order::ArmedTransaction>(live.authority)
               && !std::holds_alternative<native_order::BookClose>(live.authority)
               && !std::holds_alternative<native_order::UnboundBookClose>(live.authority)) {
        throw std::logic_error("native unresolved execution authority");
    }
    if (plan_override) {
        candidate.physical = *plan_override;
        if (std::holds_alternative<native_order::Sized>(live.request().intent)) {
            const auto* slice = std::get_if<native_order::Transact>(plan_override);
            const auto* remaining = std::get_if<native_order::RemainingUnits>(&live.remaining);
            if (slice && remaining)
                candidate.physical = remaining->slice(std::abs(slice->signed_units), slice->signed_units > 0.0);
        }
    } else if (!std::holds_alternative<native_order::RemainingFlattenAll>(live.remaining)
        && !std::holds_alternative<native_order::Flatten>(live.request().intent)) {
        const auto* remaining = std::get_if<native_order::RemainingUnits>(&live.remaining);
        if (!remaining) throw std::logic_error("native unresolved execution quantity");
        double qty = remaining->q;
        if (const auto* allowance = std::get_if<native_order::AllowanceUnits>(&live.allowance)) {
            if (allowance->point_ordinal == cursor.point.ordinal) qty = std::min(qty, allowance->left);
        }
        if (std::holds_alternative<native_order::Transact>(live.request().intent)
            || std::holds_alternative<native_order::Sized>(live.request().intent)) {
            candidate.physical = remaining->slice(qty, request_is_buy(engine, live));
        } else if (const auto* reverse = std::get_if<native_order::ReverseTo>(&live.request().intent))
            candidate.physical = execution::ReverseTo{reverse->signed_units};
        else
            candidate.physical = order_action::Reduce{qty};
    }
    candidate.fill = execution::Fill{resolved, live.request().label, live.request().comment,
                                    live.handle().incarnation, std::nullopt,
                                    close_cause_for(*live.definition)};
    if (const auto* reversal = std::get_if<execution::ReverseTo>(&candidate.physical)) {
        candidate.inspect = engine.inspect_native_reversal_at(*reversal, candidate.fill, fx);
    } else {
        const auto action = narrow_action(candidate.physical);
        candidate.inspect = candidate.selected
            ? engine.inspect_native_settlement_selected_at(action, candidate.fill,
                                                           *candidate.selected, fx)
            : engine.inspect_native_settlement_scoped_at(action, candidate.fill,
                                                         candidate.financial_scope, fx);
    }
    // Carry the inspection's binary64 ticket through every preview and the
    // real settlement commit; proportional allocation must not replace it.
    const double inspected_ticket = candidate.inspect.current_ticket;
    candidate.fill.commission_account = inspected_ticket;
    return candidate;
}

double NativeExecutionConsumer::sibling_claimed_units(
        const native_order::LiveRequest& live) const {
    double claimed = 0.0;
    // A spilled row can leave the book's ring during this walk. Keep what
    // we compare, and let either a row or a frozen membership read fail the
    // candidate before the caller sees any part of the claim.
    const native_order::RequestHandle handle = live.handle();
    const native_order::Authority authority = live.authority;
    for (const auto& other : requests_.live()) {
        if (other.handle() == handle) continue;
        const auto* units = std::get_if<native_order::RemainingUnits>(&other.remaining);
        if (!units || !std::isfinite(units->q) || units->q <= 0.0) continue;
        if (!same_reduction_scope(authority, other.authority)) continue;
        claimed += units->q;
        if (!std::isfinite(claimed)) return std::numeric_limits<double>::quiet_NaN();
    }
    return claimed;
}

// The price a Sized basis converts at when the request is accepted.
// SizePrice::Resolved keeps the acceptance point's own price, which is what
// the candidate would otherwise divide by. SizePrice::Signal carries that
// decision price to the expected market fill: the run's slippage on the
// request's own side first, then the run's price grid when one is declared
// (NativePriceGrid::None leaves it alone). SizePrice::SignalOnTick measures
// the same rule on the instrument's own tick ladder instead of the run's fill
// grid, and quantizes BEFORE the slippage as well as after, because a whole
// number of ticks carries a ladder price to another ladder price. Neither
// names a source language; a nearest-tick, slippage-adjusted signal price on
// an otherwise unquantized run is {SignalOnTick, price_tick, slippage}.
double NativeExecutionConsumer::sizing_point_price(
        const BacktestEngine& engine, const NativeRunSpec& spec,
        const native_order::Sized& sized, double decision_price) const noexcept {
    if (sized.price == native_order::SizePrice::Resolved) return decision_price;
    const bool buy = sized.side == native_order::Side::Long;
    const double slip = static_cast<double>(spec.slippage_ticks) * spec.price_tick;
    if (sized.price == native_order::SizePrice::SignalOnTick) {
        const double on_tick = native_matching::grid_round_half_up(
            decision_price, engine.price_tick_at(decision_price));
        const double slipped = native_matching::apply_slippage(on_tick, slip, buy);
        return native_matching::grid_round_half_up(slipped, engine.price_tick_at(slipped));
    }
    const double slipped = native_matching::apply_slippage(decision_price, slip, buy);
    return grid_fill_basis(spec, slipped, engine.price_tick_at(slipped), buy, false);
}

// A placement-time readback need not be sorted yet. The core checks the run,
// uniqueness and every member's liveness before it accepts this measurement.
// An unreadable member cannot establish a sizing or grid boundary.
static std::optional<bool> external_selects_lot(const native_order::OpeningReadback& openings,
                                                std::uint64_t incarnation) {
    const auto count = openings.count();
    for (std::uint64_t i = 0; i != count; ++i) {
        native_order::RequestHandle handle;
        if (openings.opening_at(i, handle) != detail::ScratchStatus::ok) return std::nullopt;
        if (handle.incarnation == incarnation) return true;
    }
    return false;
}

// The exposure a ScopeBasis::AtAcceptance fraction freezes. It mirrors the
// scope build_terms_facts measures at the candidate, derived from the owner
// the request declares because acceptance has not bound an authority yet.
std::optional<double> NativeExecutionConsumer::placement_scope_units(
        const BacktestEngine& engine, const native_order::Request& request) const {
    double units = 0.0;
    const auto sum_incarnations = [&](const std::vector<native_order::OpeningObservation>& rows) {
        std::vector<std::uint64_t> incarnations;
        incarnations.reserve(rows.size());
        for (const auto& row : rows) {
            if (row.has_live_matching_lot) incarnations.push_back(row.queried_opening.incarnation);
        }
        double total = 0.0;
        for (const auto& lot : engine.pyramid_entries_) {
            if (std::find(incarnations.begin(), incarnations.end(), lot.entry_incarnation)
                != incarnations.end()) {
                total += lot.qty;
            }
        }
        return total;
    };
    if (const auto* bind = std::get_if<native_order::BindOpening>(&request.owner)) {
        for (const auto& lot : engine.pyramid_entries_) {
            if (lot.entry_incarnation == bind->opening.incarnation) units += lot.qty;
        }
    } else if (const auto* bind = std::get_if<native_order::BindOpenings>(&request.owner)) {
        if (bind->external_openings) {
            if (bind->cycle != engine.position_cycle_seq_) return 0.0;
            for (const auto& lot : engine.pyramid_entries_) {
                const auto selected = external_selects_lot(*bind->external_openings, lot.entry_incarnation);
                if (!selected) return std::nullopt;
                if (*selected) units += lot.qty;
            }
        } else {
            units = sum_incarnations(read_openings(engine, bind->openings, bind->cycle));
        }
    } else if (const auto* bind = std::get_if<native_order::BindCohort>(&request.owner)) {
        const auto position = read_position(engine);
        const auto* nonflat = std::get_if<native_order::PositionNonflat>(&position);
        if (!nonflat) return 0.0;
        std::vector<native_order::RequestHandle> handles;
        handles.reserve(engine.pyramid_entries_.size());
        for (const auto& lot : engine.pyramid_entries_) {
            native_order::RequestHandle handle{requests_.identity(), lot.entry_incarnation};
            if (requests_.cohort_contains(bind->cohort, handle)) handles.push_back(handle);
        }
        units = sum_incarnations(read_openings(engine, handles, nonflat->cycle));
    } else {
        // Independent and WaitForApplied both bind the whole book.
        for (const auto& lot : engine.pyramid_entries_) units += lot.qty;
    }
    if (!std::isfinite(units)) return std::nullopt;
    return units;
}

// The run's opening admission, run at placement against an acceptance-resolved
// quantity instead of waiting for the candidate. It is the same gate the
// candidate applies (allowed directions, max_abs_units, max_open_lots, initial
// margin), fed by the same pure settlement inspection, at the sizing price and
// at `fx`, the acceptance point's rate make_command_context hands in. A
// host that owns its own margin rule declares no kernel margin, exactly as it
// does for the candidate gate, and only the caps apply here.
bool NativeExecutionConsumer::admit_placement_units(
        const BacktestEngine& engine, const native_order::Sized& sized,
        double units, double price, double fx) const {
    if (!spec_ptr() || !std::isfinite(units) || units <= 0.0) return true;
    if (!std::isfinite(price) || price <= 0.0) return true;
    const double signed_units = sized.side == native_order::Side::Long ? units : -units;
    execution::Fill fill;
    fill.price = price;
    const auto inspect = engine.inspect_native_settlement_scoped_at(
        order_action::Transact{signed_units}, fill, execution::Book{}, fx);
    if (inspect.status != execution::Status::Applied) return true;
    return admit_opening_inspect(engine, price, fx, inspect, /*skip_initial_margin=*/false,
                                 nullptr);
}

bool NativeExecutionConsumer::grid_boundary_holds(const BacktestEngine& engine,
                                                  const native_order::LiveRequest& live,
                                                  const native_order::MatchCursor& cursor) const {
    const auto* spec = spec_ptr();
    if (!spec || !spec->quantity_grid) return true;
    const auto* reduce = std::get_if<native_order::Reduce>(&live.request().intent);
    const auto* units = reduce ? std::get_if<native_order::ExplicitUnits>(&reduce->size) : nullptr;
    if (!units || native_order::quantity_on_grid(units->units, *spec->quantity_grid)) return true;
    // Admitted only as a FIFO boundary of its scope. What this candidate
    // settles -- the remaining units, which an OCA-Reduce sibling's fill can
    // lower, capped as inspect_candidate caps them -- must still close whole
    // lots: be on the grid, a boundary of the scope as it stands, or at least
    // its whole held total.
    const auto* remaining = std::get_if<native_order::RemainingUnits>(&live.remaining);
    if (!remaining) return true;
    double qty = remaining->q;
    if (const auto* allowance = std::get_if<native_order::AllowanceUnits>(&live.allowance)) {
        if (allowance->point_ordinal == cursor.point.ordinal) qty = std::min(qty, allowance->left);
    }
    if (native_order::quantity_on_grid(qty, *spec->quantity_grid)) return true;
    return scope_boundary_units(engine, live.request(), qty, /*or_whole_scope=*/true);
}

bool NativeExecutionConsumer::scope_boundary_units(const BacktestEngine& engine,
                                                   const native_order::Request& request,
                                                   double units, bool or_whole_scope) {
    const auto* one = std::get_if<native_order::BindOpening>(&request.owner);
    const auto* many = std::get_if<native_order::BindOpenings>(&request.owner);
    if (!one && !many && !std::holds_alternative<native_order::Independent>(request.owner)) {
        return false;
    }
    if ((one && one->cycle != engine.position_cycle_seq_)
        || (many && many->cycle != engine.position_cycle_seq_)) {
        return false;
    }
    double sum = 0.0;
    for (const auto& lot : engine.pyramid_entries_) {
        const std::uint64_t incarnation = lot.entry_incarnation;
        if (one && incarnation != one->opening.incarnation) continue;
        if (many && many->external_openings) {
            const auto selected = external_selects_lot(*many->external_openings, incarnation);
            if (!selected) {
                if (or_whole_scope) throw detail::ReportScratchIoError(EIO, "native opening readback");
                return false;
            }
            if (!*selected) continue;
        } else if (many && std::none_of(many->openings.begin(), many->openings.end(),
                                 [&](const native_order::RequestHandle& opening) {
                                     return opening.incarnation == incarnation;
                                 })) {
            continue;
        }
        sum += lot.qty;
        if (sum == units) return true;
    }
    // At least the scope's whole held total closes every lot of it whole: the
    // walk takes each lot while the rest exceeds it, and a bound scope's close
    // is capped to what the scope holds.
    return or_whole_scope && units >= sum;
}

std::optional<double> NativeExecutionConsumer::resolve_sized_units(
        const BacktestEngine& engine, const native_order::LiveRequest& live,
        const NativeExecutionTermsFacts& facts) const {
    const auto* spec = spec_ptr();
    if (!spec) return std::nullopt;
    if (const auto* native_sized = sized_intent(live)) {
        // An acceptance-time basis was resolved at the command boundary, so the
        // candidate republishes that frozen number rather than re-resolving it.
        // An acceptance the producer could not resolve never becomes resolvable.
        if (native_sized->time != native_order::SizeTime::AtMatch) {
            return live.sizing_units;
        }
        // A signal rule converts at the price frozen when the request was
        // accepted, at this and at every later candidate. A signal request
        // accepted with no decision point has no price to convert at.
        double price = facts.default_resolved_price;
        if (native_sized->price != native_order::SizePrice::Resolved) {
            if (!live.sizing_price) return std::nullopt;
            price = *live.sizing_price;
        }
        return sized_basis_units(*native_sized, price,
                                 engine.marked_equity_at(price, facts.active_fx),
                                 facts.active_fx, *spec);
    }
    const auto* fraction = scope_fraction_intent(live);
    if (!fraction) return std::nullopt;
    double scope = facts.scope_exposure_units;
    if (fraction->basis == native_order::ScopeBasis::AtAcceptance) {
        // The placement-time live basis, frozen when the request was accepted.
        // A request accepted with no measurable scope never becomes resolvable.
        if (!live.sizing_scope) return std::nullopt;
        scope = *live.sizing_scope;
    }
    if (fraction->claim == native_order::ScopeClaim::NetOfSiblings) {
        requests_.rethrow_book_read_failure();
        // Floor the requested fraction, not the balance it draws from.
        scope -= sibling_claimed_units(live);
    }
    if (!std::isfinite(scope) || scope <= 0.0) return std::nullopt;
    // The caller converts percent to a fraction; one binary64 multiplication sizes it.
    const double units = scope * fraction->fraction;
    // A fraction whose product is its scope's own held total -- fraction 1,
    // "close it all", of the gross scope as it stands -- resolves to that
    // total, which the grid does not floor, for a request that settles it in
    // one fill. The total is the binary64 fold of the book's own lots, which
    // settlement arithmetic moves off any decimal grid: floored, the close fell
    // up to a whole step short, left a dust lot, or found nothing to close. A
    // scope net of siblings' claims or frozen at another total, a point budget
    // and a pending group deduction that takes any settle something else, and
    // are floored as before (the representable-quantity refusal change); an outstanding total the units absorb
    // takes none (the stable group-recipient ordering).
    if (units == scope && scope == facts.scope_exposure_units
        && settles_in_one_fill(live, units, requests_.instance_->quantity_step)) {
        return scope;
    }
    return representable_units(units, native_order::ExecutionGridPolicy::SnapToGrid,
                               spec->quantity_grid);
}

NativeCurrentPointView NativeExecutionConsumer::execution_anchor(
        const native_order::MatchCursor& cursor, double resolved) const {
    NativeCurrentPointView out;
    out.decision.coordinate = cursor.point;
    out.decision.decision_floor_ms = std::max(decision_floor(), cursor.point.effective_time_ms);
    if (auto input = input_interval_at(cursor.point.open_ms))
        out.decision.input_interval = *input;
    if (auto script = script_interval_at(cursor.point.open_ms))
        out.decision.script_interval = *script;
    out.decision.sub_index = callback_context_.sub_index;
    out.decision.sub_count = callback_context_.sub_count;
    out.decision.is_terminal_sub_bar = callback_context_.is_terminal_sub_bar;
    out.decision.sub_bar_open_ms = callback_context_.sub_bar_open_ms;
    out.decision.script_bar_open_ms = callback_context_.script_bar_open_ms;
    out.decision.driver_statistics = callback_context_.driver_statistics;
    out.decision.in_session = callback_context_.in_session;
    out.decision.opens_session_day = callback_context_.opens_session_day;
    out.decision.closes_session_day = callback_context_.closes_session_day;
    out.decision.closes_session_day_open_ended =
        callback_context_.closes_session_day_open_ended;
    out.price = resolved;
    out.quote_kind = NativeCurrentQuoteKind::ExecutionAnchor;
    return out;
}

std::optional<NativeCurrentExecutionResult> NativeExecutionConsumer::terminal_from_history(
        BacktestEngine& engine, const native_order::RequestHandle& cause_handle,
        NativeFailureOperation operation) {
    if (requests_.history().empty()) {
        throw std::logic_error("native terminal history is empty");
    }
    const auto event = requests_.history().back();
    NativeCurrentExecutionResult outcome;
    if (const auto* rejected = std::get_if<native_order::MatchRejectedEvent>(&event)) {
        outcome = *rejected;
    } else if (const auto* no_effect = std::get_if<native_order::NoEffectEvent>(&event)) {
        outcome = *no_effect;
    } else if (const auto* cancelled = std::get_if<native_order::CancelledEvent>(&event)) {
        outcome = *cancelled;
    } else {
        throw std::logic_error("native terminal outcome missing");
    }
    const native_order::EventId cause{cause_handle.run, command_ordinal(event)};
    drain_parent_terminal(engine, cause, cause_handle, operation);
    if (failed()) return std::nullopt;
    return outcome;
}

std::optional<NativeCurrentExecutionResult> NativeExecutionConsumer::consume_matched_request(
        BacktestEngine& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation, double raw_price,
        double default_resolved_price, const NativeCurrentPointView& notification_point,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, bool shared_cursor_collision) {
    const auto P = evaluation.cursor.point.ordinal;
    const bool current = evaluation.driver_class == native_order::DriverEligibilityClass::CurrentExecution;
    try {
        // Held: a matched row may stand outside the heap (a bound close is
        // refreshed where it stands), and the reads below walk other rows --
        // a NetOfSiblings fraction's sibling claims read the whole book, a
        // cohort target reads its lots' rows -- through the small ring that
        // would let a bare copy go.
        auto held = requests_.hold_live(handle);
        const native_order::LiveRequest* live = held.get();
        if (!live) return std::nullopt;
        // Every resolver, inspection, admission and financial read converts at
        // the execution coordinate's FX activation instant: the rate is
        // threaded (the terms facts' active_fx, the inspection, the preview and
        // settlement contexts, the account observation, the risk note). A
        // driver point's matching also presents that instant, which is its own
        // point; a current execution presents nothing and leaves the host's
        // clock where its frame put it (the execution-rate and clock correction; the opening-gate rule -- thread
        // the rate, never the clock).
        const double execution_fx =
            engine.account_currency_fx_at(evaluation.cursor.point.effective_time_ms);
        if (!current) engine.current_bar_.timestamp = evaluation.cursor.point.effective_time_ms;
        auto terminal = [&](std::optional<native_order::MatchRejectReason> rejection,
                            std::optional<native_order::ExecutionTerms> attempted = std::nullopt)
                -> std::optional<NativeCurrentExecutionResult> {
            CoreStep step;
            if (direct_mutation_) {
                step = rejection
                    ? core_step(requests_.apply_match_rejected(handle, evaluation, *rejection,
                                                               std::move(attempted),
                                                               next_timeline_ordinal_))
                    : core_step(requests_.apply_no_effect(handle, evaluation,
                                                          next_timeline_ordinal_));
            } else {
                step = rejection
                    ? core_step(requests_.prepare_match_rejected(handle, evaluation, *rejection,
                                                                 std::move(attempted),
                                                                 next_timeline_ordinal_))
                    : core_step(requests_.prepare_no_effect(handle, evaluation,
                                                            next_timeline_ordinal_));
            }
            if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *error, NativeFailureOperation::Settlement);
                return std::nullopt;
            }
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement, P))
                return std::nullopt;
            return terminal_from_history(engine, handle, NativeFailureOperation::Settlement);
        };

        const auto* host_sized = host_sized_intent(*live);
        const auto* native_sized = sized_intent(*live);
        const auto* scope_fraction = scope_fraction_intent(*live);
        const bool unresolved = (host_sized || native_sized || scope_fraction)
            && (std::holds_alternative<native_order::RemainingDeferred>(live->remaining)
                || std::holds_alternative<native_order::NoTarget>(live->remaining));
        // Only an OPENING may name a nondefault physical shape; a host-sized
        // close and a scope fraction settle through the ordinary
        // Transact/Reduce plan. A kernel-sized opening serves the same
        // ReverseTo / CloseOpposite shapes a HostSized{Open} does: the units
        // are the sized opening on the declared side, and the reversal
        // transaction closes the opposite book and opens them.
        const bool opening_shapes = (host_sized
            && host_sized->kind == native_order::HostSizedKind::Open)
            || native_sized != nullptr;
        const bool closing_size = (host_sized
                && host_sized->kind == native_order::HostSizedKind::Close)
            || scope_fraction != nullptr;
        const native_order::HostSizedKind terms_kind = opening_shapes || native_sized
            ? native_order::HostSizedKind::Open : native_order::HostSizedKind::Close;
        const std::optional<native_order::Side> terms_side = host_sized
            ? host_sized->side
            : (native_sized ? std::optional<native_order::Side>{native_sized->side}
                            : std::nullopt);
        // This is the lone terms pre-resolver shortcut. The ordinary queued
        // evaluation path already owns the equivalent terminal.
        if (unresolved && closing_size
            && std::holds_alternative<native_order::UnboundBookClose>(live->authority)
            && engine.position_side_ == PositionSide::FLAT) {
            return terminal(std::nullopt);
        }

        ExecutionBooks books;
        auto terms_facts = build_terms_facts(engine, *live, evaluation, books, price_kind,
                                             price_rule, raw_price, default_resolved_price,
                                             shared_cursor_collision);
        // The kernel owns the L3 bases. It resolves them before the host hook
        // and publishes the result as the facts' remaining units, so a host
        // override of resolve_execution_terms still has the last word.
        std::optional<double> kernel_units;
        if (unresolved && (native_sized || scope_fraction)) {
            kernel_units = resolve_sized_units(engine, *live, terms_facts);
            if (kernel_units) {
                terms_facts.remaining = native_order::RemainingUnits{*kernel_units};
            }
        }
        native_order::ExecutionTerms terms;
        try {
            auto* host = native_host(engine);
            if (!host) throw std::logic_error("native terms require a native host");
            terms = host->resolve_execution_terms(terms_facts);
        } catch (const std::exception& e) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement, P});
            render_exception(engine, e);
            return std::nullopt;
        } catch (...) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement, P});
            render_unclassified(engine, "native terms callback exception");
            return std::nullopt;
        }
        // A virtual can invoke a guarded public entry point and latch the run,
        // request abort, or perturb projection state without throwing.
        if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P)) {
            return std::nullopt;
        }
        if (unresolved && (native_sized || scope_fraction) && !terms.units) {
            terms.units = kernel_units;
        }

        const bool identity = identity_terms(terms, default_resolved_price);
        const auto nonidentity_attempt = identity
            ? std::optional<native_order::ExecutionTerms>{}
            : std::optional<native_order::ExecutionTerms>{terms};
        if (!unresolved && (terms.units || terms.shape != native_order::OpeningShape::Transact)) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        if (unresolved && !terms.units) {
            return terminal(native_order::MatchRejectReason::TermsUnresolved, terms);
        }
        if (unresolved && !opening_shapes
            && terms.shape != native_order::OpeningShape::Transact) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        if (unresolved && terms.shape != native_order::OpeningShape::Transact
            && terms.shape != native_order::OpeningShape::ReverseTo
            && terms.shape != native_order::OpeningShape::CloseOpposite) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        if (terms.units && (!std::isfinite(*terms.units) || *terms.units < 0.0)) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        const bool own_quantity = closing_size && terms.units
            && settles_in_one_fill(*live, *terms.units, requests_.instance_->quantity_step)
            && *terms.units == terms_facts.scope_exposure_units;
        if (!execution_terms_grid_representable(
                terms, host_sized, unresolved, terms_facts.scope_exposure_units,
                spec_ptr(), own_quantity, books.scope)) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }

        double after = 0.0;
        double deduction = 0.0;
        bool exhausted = false;
        double binding_allowance = 0.0;
        if (unresolved) {
            if (!native_order::WorkingRequestCore::effective_host_units_at_step(
                    live->pending, *terms.units, &deduction, &after, &exhausted,
                    requests_.instance_->quantity_step)) {
                engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                     EngineValueReason::numeric_overflow);
                native_order::TermsResolvedInput probe;
                probe.price_kind = price_kind;
                probe.shared_cursor_collision = shared_cursor_collision;
                probe.raw_price = raw_price;
                probe.default_resolved_price = default_resolved_price;
                probe.terms = terms;
                auto prepared = requests_.prepare_terms(handle, evaluation, probe,
                                                        next_timeline_ordinal_);
                if (const auto* error = std::get_if<native_order::PreparationError>(&prepared)) {
                    fail_preparation(engine, *error, NativeFailureOperation::Settlement);
                } else {
                    fail(engine, NativeFailure{NativeFailureCode::Contract,
                                               NativeFailureOperation::Settlement, P});
                    render(engine, "native host-sized arithmetic probe did not fail");
                }
                return std::nullopt;
            }
            if (const auto* budget = std::get_if<native_order::PointBudget>(&live->request().capacity)) {
                binding_allowance = std::min(after, budget->units);
            } else {
                binding_allowance = after;
            }
        }

        const bool explicit_reversal = std::holds_alternative<native_order::ReverseTo>(
            live->request().intent);
        const bool shape_requires_opposite = explicit_reversal || (unresolved
            && (terms.shape == native_order::OpeningShape::ReverseTo
                || terms.shape == native_order::OpeningShape::CloseOpposite));
        if (shape_requires_opposite && terms_facts.opposite_book_units == 0.0) {
            return terminal(native_order::MatchRejectReason::NoOppositeExposure,
                            unresolved ? std::optional<native_order::ExecutionTerms>{terms}
                                       : nonidentity_attempt);
        }
        if (unresolved && terms.shape == native_order::OpeningShape::CloseOpposite
            && *terms.units > terms_facts.opposite_book_units) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        if (unresolved && terms.shape != native_order::OpeningShape::Transact
            && after > binding_allowance) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }

        std::optional<native_order::ExecutionPlan> plan;
        if (host_sized || native_sized || scope_fraction) {
            if (unresolved) {
                if (after > 0.0) {
                    plan = plan_from_terms(terms_kind, terms_side, terms.shape,
                                           after, binding_allowance, terms_facts.opposite_book_units);
                }
            } else if (const auto* remaining = std::get_if<native_order::RemainingUnits>(
                           &live->remaining)) {
                plan = plan_from_terms(terms_kind, terms_side,
                    native_order::OpeningShape::Transact, remaining->q,
                    allowance_left_at(terms_facts.allowance, P),
                terms_facts.opposite_book_units);
            }
        }

        const double resolved_price = terms.resolved_price;
        const bool zero_units_terminal = unresolved && *terms.units == 0.0;
        // A group-exhausting binding has no executable plan, just like the
        // zero-units terminal.  The current finite-price boundary must not
        // attempt its provisional inspection on the still-deferred row: the
        // receipt itself installs the terminal Cancelled{Group} outcome.
        const bool no_plan_terminal = zero_units_terminal
            || (unresolved && after == 0.0 && deduction > 0.0);
        // Price rejection is deliberately ahead of receipt installation. The
        // sole finite-current exception needs a stack-only plan inspection to
        // distinguish a pure close from an opening plan.
        if (!std::isfinite(resolved_price)) {
            if (current) {
                engine_command_value_invalid_or_count("slippage.fill_price", EngineValueStage::slippage,
                                                      EngineValueReason::nonfinite);
                throw std::overflow_error("native current price is not finite");
            }
            return terminal(native_order::MatchRejectReason::NonpositivePrice, nonidentity_attempt);
        }
        if (!current && resolved_price <= 0.0 && !zero_units_terminal) {
            return terminal(native_order::MatchRejectReason::NonpositivePrice, nonidentity_attempt);
        }
        if (current && resolved_price <= 0.0 && !no_plan_terminal) {
            const auto provisional = inspect_candidate(engine, *live, evaluation.cursor,
                                                       resolved_price, execution_fx,
                                                       plan ? &*plan : nullptr);
            if (provisional.inspect.would_open) {
                return terminal(native_order::MatchRejectReason::NonpositivePrice,
                                nonidentity_attempt);
            }
        }
        if (!no_plan_terminal
            && (std::holds_alternative<native_order::LimitReady>(live->trigger_state)
            || std::holds_alternative<native_order::StopLimitLive>(live->trigger_state))) {
            std::optional<double> level;
            bool fill_through = false;
            if (const auto* limit = std::get_if<native_order::Limit>(&live->request().trigger)) {
                level = limit->price;
                fill_through = limit->fill_through;
            } else if (const auto* stop_limit = std::get_if<native_order::StopLimit>(
                           &live->request().trigger)) {
                level = stop_limit->limit;
            }
            // A fill-through limit is a touch trigger: its terms may settle
            // past the level.
            if (!level || (!fill_through
                           && ((terms_facts.is_buy && resolved_price > *level)
                               || (!terms_facts.is_buy && resolved_price < *level)))) {
                return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
            }
        }

        native_order::TermsResolvedInput terms_input;
        terms_input.price_kind = price_kind;
        terms_input.shared_cursor_collision = shared_cursor_collision;
        terms_input.raw_price = raw_price;
        terms_input.default_resolved_price = default_resolved_price;
        terms_input.terms = terms;
        if (unresolved || !identity) {
            CoreStep step = direct_mutation_
                ? core_step(requests_.apply_terms(handle, evaluation, terms_input,
                                                  next_timeline_ordinal_))
                : core_step(requests_.prepare_terms(handle, evaluation, terms_input,
                                                    next_timeline_ordinal_));
            if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *error, NativeFailureOperation::Settlement);
                return std::nullopt;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) {
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Settlement, P});
                render(engine, "native terms preparation did not produce a mutation");
                return std::nullopt;
            }
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement, P)) {
                return std::nullopt;
            }
            live = requests_.find_live(handle);
            if (!live) {
                return terminal_from_history(engine, handle, NativeFailureOperation::Settlement);
            }
            if (host_sized && !plan) {
                const auto* remaining = std::get_if<native_order::RemainingUnits>(&live->remaining);
                if (!remaining) {
                    fail(engine, NativeFailure{NativeFailureCode::Contract,
                                               NativeFailureOperation::Settlement, P});
                    render(engine, "native bound terms have no remaining quantity");
                    return std::nullopt;
                }
                plan = plan_from_terms(host_sized->kind, host_sized->side,
                    native_order::OpeningShape::Transact, remaining->q,
                    allowance_left_at(live->allowance, P), terms_facts.opposite_book_units);
            }
        }

        // An off-grid Reduce the grid admitted at submit as a FIFO boundary of
        // its scope settles only what still closes whole lots: if its book or
        // remaining units changed so that closing them would split a lot off
        // the grid, it ends here with the same typed refusal (the representable-quantity refusal change).
        if (!grid_boundary_holds(engine, *live, evaluation.cursor)) {
            return terminal(native_order::MatchRejectReason::UnrepresentableQuantity,
                            nonidentity_attempt);
        }
        auto candidate = inspect_candidate(engine, *live, evaluation.cursor, resolved_price,
                                           execution_fx, plan ? &*plan : nullptr);
        const auto& inspect = candidate.inspect;
        if (inspect.status == execution::Status::NoEffect) return terminal(std::nullopt);
        // A quantity the settlement cannot book exactly on this book is that
        // request's refusal, not the run's failure: the request ends with a
        // typed MatchRejected and nothing moves (the representable-quantity refusal change). Every other
        // non-Applied inspection is a broken book, price or accounting, and
        // still stops the run.
        if (inspect.status == execution::Status::UnrepresentableQuantity) {
            return terminal(native_order::MatchRejectReason::UnrepresentableQuantity,
                            nonidentity_attempt);
        }
        if (inspect.status != execution::Status::Applied) {
            fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                NativeFailureOperation::Settlement, P, static_cast<uint32_t>(inspect.status)});
            render(engine, "native settlement inspection failed");
            return std::nullopt;
        }
        if (inspect.would_open && resolved_price <= 0.0)
            return terminal(native_order::MatchRejectReason::NonpositivePrice, nonidentity_attempt);

        // Read the grant while the request still owns its turn.
        const bool open_grant = open_activation_granted(handle, evaluation.cursor.point);
        // Inspection settles the live position. The price test belongs
        // to the order taken into the round, even if it now opens a lot.
        if (has_position_margin() && margin_liquidation_ && margin_liquidation_->handle == handle) {
            const bool fits = margin_liquidation_->price_fits(resolved_price, spec_ptr()->quantity_grid);
            margin_liquidation_.reset();
            if (!fits)
                return terminal(native_order::MatchRejectReason::InitialMargin, nonidentity_attempt);
        }

        native_order::ExecutionProposal proposal;
        proposal.cursor = evaluation.cursor;
        proposal.pre_open_birth_eligible = evaluation.pre_open_birth_eligible;
        // The handle's open activation grant at this cursor, read once: the
        // direct form's check and its apply, and the prepared form's prepare,
        // each make the birth test, and each is handed this same bool (the
        // token holds none: install_execution never reads the birth gate). A
        // current execution's cursor is a point of its own, so it reads false.
        proposal.raw_price = raw_price;
        proposal.resolved_price = resolved_price;
        proposal.physical_action = candidate.physical;
        proposal.scope = std::move(terms_facts.scope);
        proposal.pre_fill = read_position(engine);
        proposal.pre_target = candidate.target;
        proposal.inspected_closed_units = inspect.closed_units;
        proposal.inspected_opened_units = inspect.opened_units;
        proposal.inspected_current_ticket = *candidate.fill.commission_account;
        if (books.position.step() > 0.0) proposal.inspected_book_steps = books.position.count;
        const int64_t cycle_before = engine.position_cycle_seq_;
        const double signed_units_before = position(engine).signed_units;
        const native_order::EventId applied_id{handle.run, next_timeline_ordinal_};
        // The execution's direct form checks now and writes after the
        // settlement; the pair holds a token across it.
        std::optional<native_order::PreparedExecution> token;
        bool ready = false;
        // A fill the request's own units cannot absorb -- a scope of dust
        // closed by a far larger request, whose remaining units the close
        // cannot move -- is the same typed refusal, before anything is
        // written: the request core checks and prepares without a mutation
        // (the representable-quantity refusal change).
        const auto unrepresentable = [](const native_order::PreparationError& error) {
            return error.code == native_order::CoreFailure::NonrepresentableQuantity;
        };
        if (direct_mutation_) {
            auto checked = requests_.check_execution(handle, proposal, next_timeline_ordinal_,
                                                     open_grant);
            if (const auto* error = std::get_if<native_order::PreparationError>(&checked)) {
                if (unrepresentable(*error)) {
                    return terminal(native_order::MatchRejectReason::UnrepresentableQuantity,
                                    nonidentity_attempt);
                }
                fail_preparation(engine, *error, NativeFailureOperation::Settlement);
                return std::nullopt;
            }
            ready = std::holds_alternative<std::monostate>(checked);
        } else {
            auto prepared = requests_.prepare_execution(handle, proposal, next_timeline_ordinal_,
                                                        open_grant);
            if (const auto* error = std::get_if<native_order::PreparationError>(&prepared)) {
                if (unrepresentable(*error)) {
                    return terminal(native_order::MatchRejectReason::UnrepresentableQuantity,
                                    nonidentity_attempt);
                }
                fail_preparation(engine, *error, NativeFailureOperation::Settlement);
                return std::nullopt;
            }
            if (auto* prepared_token = std::get_if<native_order::PreparedExecution>(&prepared)) {
                token.emplace(std::move(*prepared_token));
                ready = true;
            }
        }
        if (!ready) {
            if (host_sized) {
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Settlement, P});
                render(engine, "native host-sized candidate silently skipped after binding");
            }
            return std::nullopt;
        }
        execution::PhysicalExecutionContext ctx;
        ctx.effective_time_ms = evaluation.cursor.point.effective_time_ms;
        ctx.interval_index = evaluation.cursor.point.interval_index;
        ctx.account_fx = execution_fx;
        // The consumer's view, reused fill after fill (capacity only): every
        // field is written here or by the preview below, as for a fresh one.
        NativePrecommitView& view = precommit_view_;
        view.account = execution::AccountEffectProjection{};
        view.closed_row_pnl.clear();
        view.settlement_readiness = execution::Status::Applied;
        view.target = handle;
        view.definition = live->definition;
        view.cursor = evaluation.cursor;
        view.plan = candidate.physical;
        view.scope = candidate.scope;
        view.raw_price = raw_price;
        view.resolved_price = resolved_price;
        view.inspected_closed_units = inspect.closed_units;
        view.inspected_opened_units = inspect.opened_units;
        view.inspected_current_ticket = proposal.inspected_current_ticket;
        view.current = current;
        // A host that declared no precommit hook (declare_precommit_hook, R5
        // lane D2-A) is not consulted: its verdict is the default Admit. The
        // preview moves no state and is read by the hook alone, except that
        // building its closing rows consults a host that owns lot excursions,
        // so it is still built for such a host, which is asked exactly as
        // often as before.
        //
        // A preview's one-lot stage is kept for this fill's settlement (R5
        // lane D2-C), stamped with the settlements so far: the settlement
        // takes it only if no fill settled in between, and otherwise stages
        // the fill again.
        using OneLot = BacktestEngine::NativeSettlementStage::OneLot;
        std::optional<OneLot> staged;
        const uint64_t staged_generation = settlement_generation_;
        const bool consulted = precommit_hook_;
        if (consulted || engine.lot_excursion_hook_) {
            std::optional<OneLot>* const keep = settlement_carry_ ? &staged : nullptr;
            if (const auto* reversal = std::get_if<execution::ReverseTo>(&candidate.physical)) {
                view.settlement_readiness = OneLot::preview_keeping(
                    engine, *reversal, candidate.fill, ctx, view.account, view.closed_row_pnl,
                    keep);
            } else {
                const auto action = narrow_action(candidate.physical);
                view.settlement_readiness = OneLot::preview_keeping(
                    engine, action, candidate.fill, ctx, candidate.financial_scope,
                    candidate.selected ? &*candidate.selected : nullptr,
                    view.account, view.closed_row_pnl, keep);
            }
        }
        NativePrecommitVerdict verdict = NativePrecommitVerdict::Admit;
        if (!consulted) {
            // The check that follows the hook stays, for every candidate: the
            // preview's readiness is unknown here, and that the hook's call
            // reached it only after an Applied preview shows only to a run
            // whose abort another thread requests at this very point.
            if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P)) {
                return std::nullopt;
            }
        } else if (view.settlement_readiness == execution::Status::Applied) {
            try {
                auto* host = native_host(engine);
                if (!host) throw std::logic_error("native precommit requires a native host");
                verdict = host->validate_execution_precommit(view);
            } catch (const std::exception& e) {
                fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                           NativeFailureOperation::Settlement, P});
                render_exception(engine, e);
                return std::nullopt;
            } catch (...) {
                fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                           NativeFailureOperation::Settlement, P});
                render_unclassified(engine, "native precommit callback exception");
                return std::nullopt;
            }
            if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P)) {
                return std::nullopt;
            }
            if (verdict == NativePrecommitVerdict::AdmitWithHostMargin) {
                const auto* admitted_spec = spec_ptr();
                if (admitted_spec
                    && (admitted_spec->initial_margin_fraction || admitted_spec->margin)) {
                    StateFold digest;
                    digest.run_base = requests_.identity().run_number;
                    digest.h = precommit_digest_.h;
                    digest.u(P);
                    digest.u(static_cast<std::uint64_t>(verdict));
                    hash_handle(digest, handle);
                    precommit_digest_.h = digest.h;
                    ++precommit_digest_.count;
                }
            }
            if (verdict == NativePrecommitVerdict::Refuse) {
                return terminal(native_order::MatchRejectReason::HostPrecommit,
                                nonidentity_attempt);
            }
        }
        native_order::MatchRejectReason reason{};
        // The candidate gate converts at its cursor's rate: the inspection
        // above was taken at the instant this function presents, the cursor's.
        if (inspect.would_open
            && !admit_opening_inspect(
                engine, resolved_price, margin_check_fx(engine, evaluation.cursor), inspect,
                verdict == NativePrecommitVerdict::AdmitWithHostMargin, &reason)) {
            return terminal(reason, nonidentity_attempt);
        }
        // Allocate before financial effects, with geometric growth rather than
        // recopying the complete observation/notification prefix on each fill.
        if (retention() != NativeEventRetention::Window) reserve_next(account_log_);
        reserve_next(applied_notifications_);
        if (inspect.would_open) {
            auto* book = fee_book(host_state_);
            if (book && inspect.resulting_lot_count > book->lots.capacity())
                book->lots.reserve(std::max(inspect.resulting_lot_count, book->lots.capacity() * 2));
        }
        AppliedNotification notification;
        notification.history_index = requests_.history_end();
        notification.ordinal = applied_id.ordinal;
        notification.point = notification_point;
        if (!current) {
            notification.point.price = resolved_price;
            notification.point.quote_origin_ordinal = applied_id.ordinal;
        }
        // The settlement's rows are FIFO. Capture the marked account
        // while the opening fees of all those lots are still in it.
        const double before = has_position_margin() && inspect.closed_units > 0.0
            ? PositionMarginState::equity(*spec_ptr(), engine.pyramid_entries_, signed_units_before,
                                          engine.initial_capital_ + (engine.gross_profit() + engine.gross_loss()),
                                          resolved_price, execution_fx)
            : 0.0;
        const bool carry_current = staged && staged_generation == settlement_generation_;
        ++settlement_generation_;
        std::optional<execution::Result> carried;
        if (carry_current) {
            carried = staged->settle_kept(engine, candidate.fill, ctx);
            if (carried) ++carried_settlements_;
        }
        const auto settled = carried ? *carried : std::get_if<execution::ReverseTo>(&candidate.physical)
            ? engine.settle_native_reversal_at_v1(*std::get_if<execution::ReverseTo>(
                  &candidate.physical), candidate.fill, ctx)
            : candidate.selected
                ? engine.settle_native_execution_selected_at(
                    narrow_action(candidate.physical), candidate.fill, ctx, *candidate.selected)
                : engine.settle_native_execution_scoped_at(
                    narrow_action(candidate.physical), candidate.fill, ctx, candidate.financial_scope);
        if (settled.status != execution::Status::Applied) {
            fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                NativeFailureOperation::Settlement, P, static_cast<uint32_t>(settled.status)});
            render(engine, "native settlement commit failed");
            return std::nullopt;
        }
        refresh_target_scalars(engine, candidate.target);
        native_order::CommittedExecutionFacts committed;
        committed.result = settled;
        committed.cycle_before = cycle_before;
        committed.cycle_after = engine.position_cycle_seq_;
        committed.post_target = std::move(candidate.target);
        committed.committed_action = candidate.physical;
        const bool installed = direct_mutation_
            ? apply_execution(engine, handle, proposal, committed, P, open_grant)
            : install_execution(engine, std::move(*token), committed, P);
        if (!installed) return std::nullopt;
        const auto& applied = std::get<native_order::ExecutionAppliedEvent>(
            requests_.history_at(notification.history_index));
        if (applied.ordinal != applied_id.ordinal || (current && !applied.terminal))
            throw std::logic_error("native execution receipt mismatch");
        NativeCurrentExecutionResult outcome{applied};
        // The fill marks earlier lots. Settlement appends a new lot
        // last; its own price is only the starting comparison.
        apply_excursion(engine, resolved_price,
                        applied.opened_units != 0.0 ? Mark::OpeningFill : Mark::Fill);
        if (applied.cycle_before != applied.cycle_after && has_position_margin()) {
            // A sent order belongs to the queue, even when a preceding
            // order has closed the position that caused it.
            auto& state = static_cast<PositionMarginState&>(*host_state_);
            const auto rate = applied.opened_units != 0.0
                ? maintenance_fraction(applied.opened_units < 0.0) : std::nullopt;
            if (rate) state.terms.rate = *rate;
            else end_position_margin();
        }
        if (has_position_margin()) {
            auto& state = static_cast<PositionMarginState&>(*host_state_);
            const auto& spec = *spec_ptr();
            const double held = position(engine).signed_units;
            if (applied.opened_units != 0.0) {
                state.at_fill(spec, engine.pyramid_entries_, held,
                              engine.initial_capital_ + (engine.gross_profit() + engine.gross_loss()),
                              applied, execution_fx);
            } else if (held != 0.0) {
                // Earlier rows have exchanged open profit for realized
                // profit at this same quote. Only their exit fees change
                // the marked account. The current row's gross profit is
                // no longer open and is not yet realized.
                double paid = 0.0;
                double closed = 0.0;
                auto& margin_book = books.position;
                for (std::size_t i = 0; i < applied.closed_trade_count; ++i) {
                    const auto& row = engine.trades_[applied.first_trade_index + i];
                    closed += row.qty;
                    // Before the last row each cut has taken a whole lot.
                    // Only the final cut can leave part of a lot behind.
                    const bool last = i + 1 == applied.closed_trade_count;
                    if (last) margin_book = book_steps(engine, spec.quantity_grid, held);
                    else margin_book.remove(row.qty);
                    const double left = last ? std::abs(held)
                        : margin_book.units(std::abs(signed_units_before) - closed);
                    const double profit = state.gain(spec, std::copysign(row.qty, signed_units_before),
                                                     row.entry_price, resolved_price, execution_fx);
                    state.check(spec, applied.ordinal, std::copysign(left, held),
                                resolved_price, execution_fx, before - paid - profit, margin_book);
                    paid += applied.current_ticket * (row.qty / applied.closed_units);
                }
            }
        }
        const auto observation = record_execution_account(engine, applied, execution_fx);
        engine.bar_index_ = ctx.interval_index;
        // L9: one applied fill of its risk day. Counting only — settlement is
        // not a decision point, so no limit is evaluated here.
        risk_note_fill(engine, notification.point.decision.coordinate, resolved_price,
                       execution_fx);
        // L4: the margin receipt of a kernel-issued liquidation follows its
        // own fill directly, before any dependency mutation of that fill. The
        // owning event is read from the outcome copy because recording it
        // appends to the history the borrowed reference points into.
        {
            const auto& booked = std::get<native_order::ExecutionAppliedEvent>(outcome);
            if (booked.definition
                && booked.definition->origin != native_order::RequestOrigin::Host) {
                notification.margin_call_index = record_margin_call(
                    engine, booked, booked.definition, signed_units_before,
                    observation.signed_units);
                if (failed()) return std::nullopt;
            }
        }
        drain_after_applied(engine, applied_id, handle);
        if (failed()) return std::nullopt;
        enqueue_applied_notification(std::move(notification));
        return outcome;
    } catch (const std::bad_alloc& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Settlement, P});
        render_exception(engine, e);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::SettlementFailure, NativeFailureOperation::Settlement, P});
        render_exception(engine, e);
    } catch (...) {
        fail(engine, NativeFailure{NativeFailureCode::Unexpected, NativeFailureOperation::Settlement, P});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native settlement exception");
    }
    return std::nullopt;
}

// A heap on precedes keeps the row that precedes every other on top.
void NativeExecutionConsumer::MatchRows::sift_up() {
    std::push_heap(rows_.begin(), rows_.end(),
                   [](const MatchCandidate& a, const MatchCandidate& b) { return precedes(b, a); });
}

void NativeExecutionConsumer::MatchRows::keep(const MatchCandidate& row) {
    if (ascending_) {
        // The run stays ascending with the row after its last one or, once a
        // row was taken, before its front, in the slot that row left.
        if (head_ == rows_.size() || !precedes(row, rows_.back())) {
            rows_.push_back(row);
            return;
        }
        if (head_ > 0 && precedes(row, rows_[head_])) {
            rows_[--head_] = row;
            return;
        }
        // Out of order: the rows still to take become the heap. A scan that
        // has taken none arranges it at its first take, as before.
        const bool taken = head_ > 0;
        rows_.erase(rows_.begin(), rows_.begin() + static_cast<std::ptrdiff_t>(head_));
        head_ = 0;
        ascending_ = false;
        if (taken) {
            std::make_heap(rows_.begin(), rows_.end(),
                           [](const MatchCandidate& a, const MatchCandidate& b) {
                               return precedes(b, a);
                           });
            heaped_ = true;
        }
    }
    rows_.push_back(row);
    if (heaped_) sift_up();
}

std::size_t NativeExecutionConsumer::MatchRows::take_first() {
    if (ascending_) return rows_[head_++].live_index;
    const auto below = [](const MatchCandidate& a, const MatchCandidate& b) {
        return precedes(b, a);
    };
    if (!heaped_) {
        std::make_heap(rows_.begin(), rows_.end(), below);
        heaped_ = true;
    }
    const std::size_t live_index = rows_.front().live_index;
    std::pop_heap(rows_.begin(), rows_.end(), below);
    rows_.pop_back();
    return live_index;
}

void NativeExecutionConsumer::match_path(
        BacktestEngine& engine, const NativeDriverPoint& point,
        bool continuous, double from_price, double to_price) {
    if (failed()) return;
    // Every matching cursor is its own recalculation budget (L5).
    open_match_point_epoch();
    if (point.coordinate.provenance == NativePriceProvenance::CurrentExecution) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Settlement,
                                   point.coordinate.ordinal});
        render(engine, "current execution points require a guarded target");
        return;
    }
    const auto* spec = spec_ptr();
    if (!spec) return;
    // MG9: a step of the declared FX curve is measured before this point is
    // matched, so a liquidation it rests is live for the point itself.
    fx_roll_margin_check(engine, point, continuous, from_price);
    if (failed()) return;
    // With no live request there is no trigger, allowance, trail, receipt or
    // callback work to perform. Keep the one physical excursion effect the
    // regular path would have applied to an already-open position.
    if (requests_.live().empty()) {
        apply_excursion(engine, to_price);
        return;
    }
    const auto driver_class = classify_driver(point, continuous);
    const auto grid = grid_threshold(*spec);
    const auto& limit_penetration_policy = requests_.instance_->limit_penetration;
    const uint64_t P = point.coordinate.ordinal;
    const bool exact_endpoint = continuous && point.matching && spec->exact_waypoint_execution;
    const auto here = path_point(point.coordinate, callback_context_.sub_index, margin_path_high_first_);
    // A queued call is due at the origin. It grants no other request a
    // matching point, and does not inherit the driver's next destination.
    const auto due_at_origin = [&](const native_order::RequestHandle& handle) {
        return margin_liquidation_ && margin_liquidation_->handle == handle && has_position_margin();
    };
    const auto matches_here = [&](const native_order::LiveRequest& live) {
        const auto& target = live.request().destination;
        return point.matching || (target && here == *target) || due_at_origin(live.handle());
    };
    // A market close must evaluate against the book at the destination. On
    // these legs let each request refresh its allowance at its candidate.
    if (!exact_endpoint) requests_.refresh_point_allowances(P, read_position(engine));
    MatchBookSpillScope retained_candidates(*this, false);
    MatchDormantPoint dormant(*this, engine, point, driver_class, from_price, to_price);
    double t_cursor = 0.0, cursor_price = from_price;
    std::optional<double> pending_look = to_price;
    std::optional<uint64_t> first_ordinal_at_endpoint;
    native_order::MatchCursor path_cursor = make_cursor(point, t_cursor);
    dormant.start();
    observe_trails(engine, point, path_cursor, continuous,
                   native_matching::price_at(from_price, to_price, t_cursor));
    using Kind = MatchKind;
    using Candidate = MatchCandidate;
    using CandidateProvenance = MatchProvenance;
    auto& candidate_provenance = match_provenance_;
    candidate_provenance.clear();
    auto same_optional_bits = [](const std::optional<double>& left,
                                 const std::optional<double>& right) {
        return left.has_value() == right.has_value()
            && (!left || native_matching::double_bits(*left)
                         == native_matching::double_bits(*right));
    };
    auto same_provenance_key = [&](const CandidateProvenance& row,
                                   const native_order::LiveRequest& live,
                                   Kind kind, bool buy,
                                   const std::optional<double>& level,
                                   double t) {
        return row.handle == live.handle()
            && row.point_ordinal == P
            && row.kind == kind
            && row.trigger_state_index == live.trigger_state.index()
            && row.is_buy == buy
            && same_optional_bits(row.trigger_level, level)
            && native_matching::double_bits(row.t) == native_matching::double_bits(t);
    };
    auto retained_origin = [&](const native_order::LiveRequest& live, Kind kind, bool buy,
                               const std::optional<double>& level, double t)
            -> CandidateProvenance* {
        for (auto it = candidate_provenance.rbegin(); it != candidate_provenance.rend(); ++it) {
            if (same_provenance_key(*it, live, kind, buy, level, t)) return &*it;
        }
        return nullptr;
    };
    auto level_for = [&](const native_order::LiveRequest& live, Kind kind,
                         bool buy) -> std::optional<double> {
        const auto& trigger = live.request().trigger;
        const auto& state = live.trigger_state;
        if (std::holds_alternative<native_order::LimitReady>(state)
            || std::holds_alternative<native_order::StopLimitLive>(state)) {
            if (const auto* limit = std::get_if<native_order::Limit>(&trigger)) return limit->price;
            if (const auto* stop_limit = std::get_if<native_order::StopLimit>(&trigger)) {
                return stop_limit->limit;
            }
        }
        if (std::holds_alternative<native_order::StopIdle>(state)
            || std::holds_alternative<native_order::StopActive>(state)) {
            if (const auto* stop = std::get_if<native_order::Stop>(&trigger)) return stop->price;
        }
        if (std::holds_alternative<native_order::StopLimitPending>(state)) {
            if (const auto* stop_limit = std::get_if<native_order::StopLimit>(&trigger)) {
                return stop_limit->stop;
            }
        }
        if (std::holds_alternative<native_order::TrailWaitArm>(state)) {
            if (const auto* trail = std::get_if<native_order::Trail>(&trigger)) return trail->arm_price;
        }
        if (const auto* tracking = std::get_if<native_order::TrailTrack>(&state)) {
            const auto* trail = std::get_if<native_order::Trail>(&trigger);
            double stop = 0.0;
            if (trail && native_matching::checked_trail_stop(
                    tracking->best, trail->offset, buy, &stop, ladder_tick())) return stop;
        }
        if (const auto* active = std::get_if<native_order::TrailActive>(&state)) {
            const auto* trail = std::get_if<native_order::Trail>(&trigger);
            double stop = 0.0;
            if (trail && native_matching::checked_trail_stop(
                    active->best_at_trigger, trail->offset, buy, &stop,
                    ladder_tick())) return stop;
        }
        (void)kind;
        return std::nullopt;
    };
    auto erase_provenance_for = [&](const native_order::RequestHandle& handle) {
        candidate_provenance.erase(
            std::remove_if(candidate_provenance.begin(), candidate_provenance.end(),
                [&](const CandidateProvenance& row) { return row.handle == handle; }),
            candidate_provenance.end());
    };
    auto cause_floor = [&](const native_order::LiveRequest& live) {
        double t_min = t_cursor;
        if (const auto* armed = std::get_if<native_order::ArmedTransaction>(&live.authority)) {
            if (armed->cause_cursor.point.ordinal == P) t_min = std::max(t_min, armed->cause_cursor.t);
        }
        if (const auto* opening = std::get_if<native_order::OpeningClose>(&live.authority)) {
            if (const auto* from = std::get_if<native_order::EnrollmentFromApplied>(&opening->enrollment)) {
                if (from->cursor.point.ordinal == P) t_min = std::max(t_min, from->cursor.t);
            }
        }
        return t_min;
    };

    // The driver point is allocated before matching this monotonic segment.
    // Therefore an acceptance ordinal after P can only have been created by a
    // callback at the current path cursor. Admit that birth at t_cursor; the
    // ordinary geometric search then sees only the unconsumed suffix. Requests
    // accepted before this segment and discrete points retain the existing gate.
    auto born_on_remaining_path = [&](const native_order::LiveRequest& live) {
        return continuous && live.birth().acceptance_ordinal > P
            && remaining_path_coordinate(point.coordinate)
            && point.coordinate.effective_time_ms >= live.birth().decision_time_lower_bound;
    };

    // NativeArmFirstMatch::AfterArmPrint: on the driver point whose fill armed
    // it, the request has the callback-born rule above -- the print that armed
    // it is consumed, only a later crossing on this point matches. On a
    // discrete point that is no match at all; the next point is ordinary.
    auto armed_after_print_here = [&](const native_order::LiveRequest& live) {
        const auto* wait = std::get_if<native_order::WaitForApplied>(&live.request().owner);
        if (!wait || wait->first_match != native_order::NativeArmFirstMatch::AfterArmPrint) {
            return false;
        }
        if (const auto* armed = std::get_if<native_order::ArmedTransaction>(&live.authority)) {
            return armed->cause_cursor.point.ordinal == P;
        }
        if (const auto* opening = std::get_if<native_order::OpeningClose>(&live.authority)) {
            if (const auto* from = std::get_if<native_order::EnrollmentFromApplied>(
                    &opening->enrollment)) {
                return from->cursor.point.ordinal == P;
            }
        }
        // NativeArmScope::Book: the arm is the book binding.
        if (const auto* book = std::get_if<native_order::BookClose>(&live.authority)) {
            return book->binding_cursor.point.ordinal == P;
        }
        return false;
    };

    // Whether a request's allowance was already evaluated at this point. Every
    // Allowance alternative but AllowanceUnset carries the point it was
    // evaluated at.
    auto allowance_at_point = [&](const native_order::LiveRequest& live) {
        if (const auto* units = std::get_if<native_order::AllowanceUnits>(&live.allowance)) {
            return units->point_ordinal == P;
        }
        if (const auto* all = std::get_if<native_order::AllowanceAllScope>(&live.allowance)) {
            return all->point_ordinal == P;
        }
        if (const auto* deferred = std::get_if<native_order::AllowanceDeferred>(&live.allowance)) {
            return deferred->point_ordinal == P;
        }
        return false;
    };
    auto needs_evaluation = [&](const native_order::LiveRequest& live,
                                const native_order::EligibilityFacts& facts) {
        return facts.needs_close_bind || !allowance_at_point(live);
    };

    // The hit a priced trigger gets on the rest of this segment from `start`,
    // and the transition that hit would be (the trigger-band and scratch reuse). One computation
    // for the band pre-check and the full evaluation below, so the pre-check
    // passes a row over exactly when the full evaluation would find no hit:
    //   Absent          no hit, or a trigger that does not price the state it
    //                   is in; the full evaluation passes the row over.
    //   Hit             `hit` and `kind` hold the next crossing. A stop-limit
    //                   gets a new search as a limit once its stop activates.
    //   Unpriced        a state no level gates (a market request, an activated
    //                   stop or trail); it is due at its eligible start.
    //   Unrepresentable a tracked trail whose offset names no stop from its
    //                   best; the full evaluation fails the run on it.
    enum class TriggerReach : std::uint8_t { Absent, Hit, Unpriced, Unrepresentable };
    const bool intrabar_active = !spec->intrabar.is_none()
        && (spec->intrabar.synthesized_path() != nullptr
            || (spec->intrabar.lower() != nullptr && active_bar_views_.lower_count > 0));
    const bool is_open_point = !continuous && point.coordinate.path_phase == NativePathPhase::Open;
    const auto limit_hit = [&](const native_order::LiveRequest& live, bool buy,
                               bool include_current, const native_matching::GeometricHit& start)
            -> std::optional<native_matching::GeometricHit> {
        const auto& trigger = live.request().trigger;
        double level = 0.0;
        std::uint32_t penetration = 0u;
        if (const auto* limit = std::get_if<native_order::Limit>(&trigger)) {
            level = limit->price;
            if (!limit->fill_through && !limit->ignore_penetration && !intrabar_active)
                penetration = spec->limit_fill_penetration_ticks;
        } else if (const auto* sl = std::get_if<native_order::StopLimit>(&trigger)) {
            level = sl->limit;
            const auto select = limit_penetration_policy.for_activated_stop;
            if (spec->limit_fill_penetration_ticks != 0u && !intrabar_active
                && select && select(limit_penetration_policy.context, live.handle()))
                penetration = spec->limit_fill_penetration_ticks;
        } else {
            return std::nullopt;
        }
        return native_matching::first_limit_entry(
            from_price, to_price, start, level, buy, include_current, grid,
            penetration, spec->price_tick, is_open_point, limit_penetration_policy.require_at_open);
    };
    auto reach_trigger = [&](const native_order::LiveRequest& live, bool buy,
                             bool include_current, const native_matching::GeometricHit& start,
                             std::optional<native_matching::GeometricHit>& hit,
                             Kind& kind) -> TriggerReach {
        const auto& trigger = live.request().trigger;
        const auto& state = live.trigger_state;
        if (std::holds_alternative<native_order::StopIdle>(state)) {
            const auto* stop = std::get_if<native_order::Stop>(&trigger);
            if (!stop) return TriggerReach::Absent;
            hit = native_matching::first_region_entry(
                from_price, to_price, start, stop->price, !buy, include_current, grid);
            kind = Kind::ActivateStop;
        } else if (std::holds_alternative<native_order::StopLimitPending>(state)) {
            const auto* sl = std::get_if<native_order::StopLimit>(&trigger);
            if (!sl) return TriggerReach::Absent;
            hit = native_matching::first_region_entry(
                from_price, to_price, start, sl->stop, !buy, include_current, grid);
            kind = Kind::ActivateStopLimit;
        } else if (std::holds_alternative<native_order::TrailWaitArm>(state)) {
            const auto* trail = std::get_if<native_order::Trail>(&trigger);
            if (!trail) return TriggerReach::Absent;
            if (!trail->arm_price) {
                hit = start;
            } else {
                hit = native_matching::first_region_entry(
                    from_price, to_price, start, *trail->arm_price, buy,
                    include_current, grid);
            }
            kind = Kind::BeginTrail;
        } else if (const auto* track = std::get_if<native_order::TrailTrack>(&state)) {
            const auto* trail = std::get_if<native_order::Trail>(&trigger);
            if (!trail) return TriggerReach::Absent;
            double stop = 0.0;
            if (!native_matching::checked_trail_stop(track->best, trail->offset, buy,
                                                    &stop, ladder_tick())) {
                return TriggerReach::Unrepresentable;
            }
            hit = native_matching::trail_stop_hit(
                from_price, to_price, start, track->best, trail->offset, buy, grid,
                ladder_tick());
            kind = Kind::ActivateTrail;
        } else if (std::holds_alternative<native_order::LimitReady>(state)
                   || std::holds_alternative<native_order::StopLimitLive>(state)) {
            hit = limit_hit(live, buy, include_current, start);
            kind = Kind::FillLimit;
        } else if (std::holds_alternative<native_order::MarketReady>(state)
                   || std::holds_alternative<native_order::StopActive>(state)
                   || std::holds_alternative<native_order::TrailActive>(state)) {
            hit = start;
            kind = Kind::FillMarket;
            return TriggerReach::Unpriced;
        } else {
            return TriggerReach::Absent;
        }
        return hit ? TriggerReach::Hit : TriggerReach::Absent;
    };

    auto side_from_target = [](const native_order::TargetObservation& target)
            -> std::optional<native_order::Side> {
        for (const auto& opening : target.openings) {
            if (!opening.has_live_matching_lot) continue;
            if (const auto* position = std::get_if<native_order::PositionNonflat>(
                    &opening.current_position)) {
                return position->side;
            }
        }
        return std::nullopt;
    };

    auto provenance_still_matches = [&](const CandidateProvenance& row) {
        // Held: a cohort close's target read looks up other spilled rows.
        const auto held = requests_.hold_live(row.handle);
        const auto* live = held.get();
        if (!live) return false;
        const auto* target = cached_cohort_target(engine, *live);
        const bool buy = target ? requests_.working_is_buy(*live, side_from_target(*target))
                                : scratch_request_is_buy(engine, *live);
        return row.is_buy == buy
            && row.trigger_state_index == live->trigger_state.index()
            && same_optional_bits(row.trigger_level, level_for(*live, row.kind, buy));
    };

    // The (priority, kind) keys passed over at the current cursor: a set,
    // kept as a sorted run in the consumer's scratch. A request's priority
    // names it once (a re-price that keeps its handle takes a new one, as a
    // replace successor takes a new incarnation).
    auto& skipped = match_skipped_;
    skipped.clear();
    double skip_t = t_cursor;
    auto skip_key = [](uint64_t priority, Kind kind) {
        return std::pair<uint64_t, std::uint8_t>{priority, static_cast<std::uint8_t>(kind)};
    };
    auto is_skipped = [&](const std::pair<uint64_t, std::uint8_t>& key) {
        return std::binary_search(skipped.begin(), skipped.end(), key);
    };
    auto skip = [&](const std::pair<uint64_t, std::uint8_t>& key) {
        const auto at = std::lower_bound(skipped.begin(), skipped.end(), key);
        if (at == skipped.end() || *at != key) skipped.insert(at, key);
    };
    // Whether a provenance row names this request. Without one, every way the
    // full evaluation passes the request over leaves the provenance as it was.
    auto has_provenance = [&](const native_order::RequestHandle& handle) {
        for (const auto& row : candidate_provenance) {
            if (row.handle == handle) return true;
        }
        return false;
    };
    // A row the band pre-check may pass over: a priced trigger state whose
    // allowance is already this point's, so the row is not an Evaluate row.
    auto banded = [&](const native_order::LiveRequest& live) {
        if (std::holds_alternative<native_order::UnboundBookClose>(live.authority)
            || !allowance_at_point(live)) {
            return false;
        }
        const auto& state = live.trigger_state;
        return std::holds_alternative<native_order::StopIdle>(state)
            || std::holds_alternative<native_order::StopLimitPending>(state)
            || std::holds_alternative<native_order::TrailWaitArm>(state)
            || std::holds_alternative<native_order::TrailTrack>(state)
            || std::holds_alternative<native_order::LimitReady>(state)
            || std::holds_alternative<native_order::StopLimitLive>(state);
    };
    const bool band_precheck = match_band_precheck_;

    // Rows survive an allowance refresh (the retained request-candidate index). Every live request
    // refresh_point_allowances did not refresh in bulk is an Evaluate winner
    // of its own at each point, and each winner used to be followed by a scan
    // of the whole book: K such requests cost K scans of K rows per point.
    // When the winner is an Evaluate row whose refresh_allowance succeeds at
    // an unmoved cursor -- the same t, bit for bit, so the same cursor price
    // and path cursor -- the next scan differs from the last in that row only:
    //  - refresh_allowance writes the winner's allowance and the core's epoch
    //    and nothing else -- and, for an unbound close carrying a binding
    //    the book still has (ReplaceOptions::keep_binding, the handle-preserving reissue change),
    //    the winner's own authority, which no other row reads. It moves no
    //    request, trigger state, roster, position or pre-open birth and
    //    installs nothing, so the cohort target cache is not cleared either.
    //  - A row reads its own request (eligibility_facts, cause_floor,
    //    needs_evaluation, level_for, working_is_buy; none reads another
    //    request or the epoch), the unchanged cursor and engine, the cohort
    //    target cache, which the last full scan already consulted for every
    //    request, and the skip set, which is cleared only when the cursor
    //    moves.
    //  - Its provenance lookup reads its own request's rows, and rescanning
    //    it would find the same crossing it already left. The erase at
    //    the loop head would drop nothing: every row it tests passed at the
    //    last head or was pushed since from the same state.
    // So after such a refresh only the winner is rescanned, and the next
    // winner comes from the rows already built. Their priorities are
    // distinct (the book holds each request once) and every row's t is
    // finite, so the cursor, point rank and queue order them totally and a heap on the
    // scan's own comparison yields exactly the row the full rescan would
    // pick. Any other outcome -- a fill, a trigger, a mutation, a skip, a
    // moved cursor -- scans the whole book again. Rows are kept from four
    // live requests on; below that a scan is as cheap as keeping them.
    constexpr std::size_t kKeepRowsFrom = 4;
    auto& rows = match_rows_;
    rows.clear();
    // Only the first limit can fill before a fresh scan. Keep it apart
    // from the queue so a market or stop at its price can go first.
    std::optional<Candidate> first_limit;
    bool rescan_winner_only = false;
    // The request a row was scanned from, held for its reader. In a book that
    // is all resident a refresh updates its row in place, so between a scan
    // and its winner's first use the row's own index names it. Once part of
    // the book is outside the heap an index walks the book from its front: a
    // row the scan found outside the heap is read where the scan found it
    // (book_at, see the winner's row below), and a row it found resident is
    // looked up by its handle. That lookup stays in the heap only while the
    // row does: every row a refresh brings into the heap spills the heap's
    // back row to make room, so the row that stood at the back at the scan
    // (one per point, unless a rebuild rescanned the book first) is outside
    // the heap by its reuse and is found by a keyed search of the spilled
    // table, O(log N) table steps (book_lookup_reads counts it as one row read
    // back). The core's handle lookup also answers whenever the reuse is
    // switched off. Held: a spilled row's copy lives as long as the answer,
    // whatever the book reads meanwhile.
    auto scanned_request = [&](const Candidate& row)
            -> std::shared_ptr<const native_order::LiveRequest> {
        if (match_row_reuse_ && !requests_.book_spilled()) {
            const auto& book = requests_.live();
            if (row.live_index < book.size() && book[row.live_index].handle() == row.handle) {
                return unowned_live(book[row.live_index]);
            }
        }
        return requests_.hold_live(row.handle);
    };
    // The refreshed winner a winner-only rescan reads again (see below).
    native_order::RequestHandle rescan_handle{};
    // A whole scan that stands in for a reuse whose kept rows name entries of
    // a spilled table rebuilt since (see the winner below).
    bool rescan_after_rebuild = false;

    while (!failed()) {
        const bool winner_only = dormant.scan() && rescan_winner_only;
        rescan_winner_only = false;
        const bool after_rebuild = rescan_after_rebuild;
        rescan_after_rebuild = false;
        if (!winner_only && !after_rebuild) {
            candidate_provenance.erase(
                std::remove_if(candidate_provenance.begin(), candidate_provenance.end(),
                    [&](const CandidateProvenance& row) {
                        return row.kind == Kind::Evaluate || row.point_ordinal != P || row.t < t_cursor
                            || !provenance_still_matches(row);
                    }),
                candidate_provenance.end());
        }
        native_order::EvaluationContext eval;
        eval.cursor = make_cursor(point, t_cursor);
        eval.driver_class = driver_class;
        eval.existing_matching_bit = point.matching;
        std::optional<Candidate> winner;
        assert(!match_book_middle_spill_ && "native retained candidates require back-only spills");
        // Candidate selection is read-only; only its winner can mutate later rows.
        // The selection walks the book itself and reads each row where the
        // view's iterator stands on it: the iterator keeps that row alive. A
        // row outside the heap is a copy the book's small ring of recent reads
        // lets go a few reads later, so no row is read through a pointer saved
        // before the walk moved on. The winner's row is held past the walk.
        const auto& live_requests = requests_.live();
        std::size_t snapshot_size = dormant.fast() ? requests_.live_.size() : live_requests.size();
        std::size_t winner_index = 0;
        auto book_row = live_requests.end();
        std::shared_ptr<const native_order::LiveRequest> rescanned;
        std::shared_ptr<const native_order::LiveRequest> winner_held;
        std::shared_ptr<const native_order::LiveRequest> limit_held;
        if (winner_only) {
            // The refreshed winner's row is the first one: take it off and
            // scan that one request again. Its index names it in a book that
            // is all resident; otherwise its handle does (the refresh brought
            // it back into the heap, so the lookup reads no spilled row).
            winner_index = rows.take_first();
            // Resolve a fast row's current resident index before its flag.
            rescanned = dormant.rescan(winner_index, rescan_handle);
            snapshot_size = rescanned ? 1 : 0;
        } else if (!dormant.fast()) {
            book_row = live_requests.begin();
        }
        const bool keep_rows = winner_only || (match_row_reuse_
            && (dormant.fast() ? dormant.active_rows() : live_requests.size()) >= kKeepRowsFrom);
        if (!winner_only) {
            rows.clear();
            first_limit.reset();
        }
        const uint64_t scan_generation = requests_.book_generation();
        for (std::size_t snapshot_index = 0; snapshot_index < snapshot_size; ++snapshot_index) {
            if (!winner_only && dormant.skip(snapshot_index)) continue;
            if (!winner_only && !dormant.fast() && snapshot_index != 0) ++book_row;
            const auto* live = winner_only ? rescanned.get() : dormant.row(snapshot_index, book_row);
            if (!live) continue;
            const auto& target = live->request().destination;
            if (target && here < *target) continue;
            const bool at_destination = target && here == *target;
            ++match_dormant_counts_.scanned;
            const auto& handle = live->handle();
            // A full scan dropped provisional hits above. On a single-row
            // refresh only this order's allowance has become known.
            if (winner_only) erase_provenance_for(handle);
            const bool cohort_close =
                std::holds_alternative<native_order::CohortClose>(live->authority);
            const native_order::TargetObservation* candidate_target = nullptr;
            std::optional<native_order::Side> cohort_side;
            if (cohort_close) {
                // Candidate selection is read-only. Reuse its complete target
                // observation for the side and trigger calculations, then
                // rebuild at the selected mutation boundary below.
                candidate_target = cached_cohort_target(engine, *live);
                if (!candidate_target) {
                    read_target_into(engine, live, match_target_, match_target_handles_);
                    candidate_target = &match_target_;
                }
                cohort_side = side_from_target(*candidate_target);
                if (!cohort_side) {
                    erase_provenance_for(handle);
                    continue;
                }
            }
            // #1223: a stop or limit already marketable when placed fills at the
            // placement quote, the next eligible leg's start, at t=0 on the later
            // driver (measured on TradingView with owned scripts).
            // A callback-born priced request begins immediately after the
            // birth print. It may cross a later level on this suffix, but
            // it does not inherit an already-consumed/equal crossing from
            // the request that produced the callback.
            const bool include_current = at_destination || (!born_on_remaining_path(*live)
                && !armed_after_print_here(*live));
            // A destination makes just this request eligible at that point,
            // after any earlier crossings on the approach leg.
            const bool endpoint_market = ((exact_endpoint && !due_at_origin(handle))
                                          || (at_destination && continuous))
                && std::holds_alternative<native_order::MarketReady>(live->trigger_state);
            if (endpoint_market && first_ordinal_at_endpoint
                && live->birth().acceptance_ordinal >= *first_ordinal_at_endpoint) {
                // No suffix remains for a market born at the destination.
                erase_provenance_for(handle);
                continue;
            }
            // The band pre-check (the trigger-band and scratch reuse). A priced trigger whose
            // allowance is already this point's is not an Evaluate row, so
            // the full evaluation below decides it on reach_trigger alone: no
            // hit, and it passes the row over. Every other way it can pass
            // the row over -- an ineligible request, a cause floor past the
            // point -- erases the request's provenance and nothing else, and
            // a request with no provenance row has nothing to erase. For such
            // a request, a trigger the rest of the segment cannot reach is
            // therefore passed over here with exactly the effect of the full
            // evaluation, before its eligibility is read: the same start, the
            // same side and the same geometry, computed as below. A hit, an
            // unrepresentable trail or an unpriced state goes on to the full
            // evaluation, which computes them again.
            if (!at_destination && band_precheck && banded(*live) && !has_provenance(handle)) {
                const double t_floor = cause_floor(*live);
                if (t_floor > 1.0) continue;
                const native_matching::GeometricHit floor_start{
                    t_floor, t_floor == t_cursor
                                 ? cursor_price
                                 : native_matching::price_at(from_price, to_price, t_floor)};
                const bool floor_buy = cohort_close
                    ? requests_.working_is_buy(*live, cohort_side)
                    : request_is_buy(engine, *live);
                std::optional<native_matching::GeometricHit> reach;
                Kind reach_kind = Kind::FillMarket;
                if (reach_trigger(*live, floor_buy, include_current, floor_start, reach, reach_kind)
                    == TriggerReach::Absent) {
                    continue;
                }
            }
            native_order::EvaluationContext candidate_eval = eval;
            candidate_eval.existing_matching_bit = matches_here(*live);
            candidate_eval.pre_open_birth_eligible = pre_open_birth_eligible(handle, point)
                || born_on_remaining_path(*live);
            candidate_eval.cohort_side = cohort_side;
            const auto facts = requests_.eligibility_facts(
                *live, candidate_eval, open_activation_granted(handle, point.coordinate));
            if (!facts.birth_ok || facts.waiting || !facts.driver_ok) {
                erase_provenance_for(handle);
                continue;
            }
            const double t_min = cause_floor(*live);
            if (t_min > 1.0) {
                erase_provenance_for(handle);
                continue;
            }
            // Both Evaluate (including a first close binding) and Fill join
            // the normal priority queue at the endpoint. A priced winner at
            // an earlier fraction settles and invalidates these candidates.
            const native_matching::GeometricHit start = (at_destination && continuous) || endpoint_market
                ? native_matching::GeometricHit{1.0, to_price}
                : native_matching::GeometricHit{t_min, t_min == t_cursor ? cursor_price
                    : native_matching::price_at(from_price, to_price, t_min)};
            Candidate row;
            row.handle = handle;
            row.priority = live->priority();
            row.point_priority = point.coordinate.path_phase == NativePathPhase::Open
                ? live->request().fill_priority.open : live->request().fill_priority.path;
            if (!winner_only) {
                row.book_at = dormant.fast() ? 0 : book_row.spilled_at();
                row.book_generation = scan_generation;
            }
            // A point reaches the whole batch before its first turn. Read
            // the geometry even for an order still awaiting its allowance;
            // its refresh, binding and journal entries stay in queue order.
            const bool buy = facts.needs_close_bind
                ? engine.position_side_ == PositionSide::SHORT : facts.is_buy;
            std::optional<native_matching::GeometricHit> hit;
            Kind kind = Kind::FillMarket;
            const auto reach = reach_trigger(*live, buy, include_current, start, hit, kind);
            if (needs_evaluation(*live, facts)) {
                erase_provenance_for(handle);
                // Refresh the binding before taking a ranked turn.
                row.point_priority = 0;
                row.t = start.t;
                row.price = start.price;
                row.kind = Kind::Evaluate;
                if (hit && hit->t == start.t && joins_batch(kind)) {
                    candidate_provenance.push_back({handle, P, row.kind,
                        live->trigger_state.index(), buy, level_for(*live, row.kind, buy),
                        start.t, start.price, false});
                }
            } else {
                switch (reach) {
                case TriggerReach::Absent:
                    continue;
                case TriggerReach::Unrepresentable:
                    fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                                               NativeFailureOperation::Settlement, P});
                    render(engine, "native trailing offset is not representable");
                    return;
                case TriggerReach::Unpriced:
                    if (!facts.ready_to_match) {
                        erase_provenance_for(handle);
                        continue;
                    }
                    break;
                case TriggerReach::Hit:
                    break;
                }
                if (is_fill(kind)) {
                    if (const auto* units = std::get_if<native_order::AllowanceUnits>(&live->allowance)) {
                        if (units->point_ordinal == P && units->left == 0.0) {
                            erase_provenance_for(handle);
                            continue;
                        }
                    }
                    if (std::holds_alternative<native_order::RemainingUnbound>(live->remaining)) {
                        erase_provenance_for(handle);
                        continue;
                    }
                }
                row.t = hit->t;
                row.price = hit->price;
                row.kind = kind;
                row.trigger_level = level_for(*live, kind, buy);
                row.at_level = hit->at_level;
            }
            if (!std::isfinite(row.price) || row.t < t_cursor || row.t > 1.0) {
                erase_provenance_for(handle);
                continue;
            }
            if (row.t == t_cursor && is_skipped(skip_key(row.priority, row.kind))) {
                erase_provenance_for(handle);
                continue;
            }
            if (row.kind != Kind::Evaluate) {
                if (!row.trigger_level) row.trigger_level = level_for(*live, row.kind, buy);
                if (row.point_priority != 0) {
                    // The hardest level leads, even when already passed.
                    // A stop-limit competes at its limit while arming.
                    const auto& trigger = live->request().trigger;
                    row.call_ordinal = live->request().call_ordinal;
                    const auto* coupled = std::get_if<native_order::StopLimit>(&trigger);
                    const double side = buy ? 1.0 : -1.0;
                    const double level = side
                        * (coupled ? coupled->limit : row.trigger_level.value_or(row.price));
                    const double levels[] = {0.0, level, -level, level, -level};
                    static_assert(std::size(levels) == std::variant_size_v<native_order::Trigger>);
                    row.level_priority = levels[trigger.index()];
                    // A trail armed here takes its rank from the arm price
                    // on the profit side. Its trigger is still a stop.
                    const auto* trail = std::get_if<native_order::Trail>(&trigger);
                    const auto* tracking =
                        std::get_if<native_order::TrailTrack>(&live->trigger_state);
                    const auto* active =
                        std::get_if<native_order::TrailActive>(&live->trigger_state);
                    if (trail && trail->arm_price
                        && ((tracking && tracking->activation_ordinal > P)
                            || (active && active->activation_ordinal > P))) {
                        row.point_priority
                            = native_order::fill_point_priority(native_order::Limit{}, buy).open;
                        row.level_priority = side * *trail->arm_price;
                    }
                }
                // An allowance refresh or a preceding fill can rescan the
                // same crossing. Keep one origin per request at this cursor.
                if (auto* retained = retained_origin(
                        *live, row.kind, buy, row.trigger_level, row.t)) {
                    row.at_level = row.at_level || retained->at_level;
                    retained->at_level = row.at_level;
                } else {
                    candidate_provenance.push_back({handle, P, row.kind,
                        live->trigger_state.index(), buy, row.trigger_level,
                        row.t, row.price, row.at_level});
                }
                if (row.at_level && row.trigger_level) {
                    row.shared_cursor_collision = native_matching::double_bits(row.price)
                        != native_matching::double_bits(*row.trigger_level);
                }
            }
            row.live_index = winner_only ? winner_index : snapshot_index;
            const bool limit = row.kind == Kind::FillLimit;
            if (keep_rows && !limit) rows.keep(row);
            auto& best = limit ? first_limit : winner;
            if (!best || MatchRows::precedes(row, *best)) {
                best = row;
                if (!winner_only) {
                    auto& held = limit ? limit_held : winner_held;
                    held = dormant.fast() ? unowned_live(*live) : book_row.hold();
                }
            }
        }
        if (winner_only) {
            // Every other request's row is the one the last scan built.
            winner.reset();
            if (const auto* first = rows.first()) winner = *first;
        }
        if (first_limit && (!winner || MatchRows::precedes(*first_limit, *winner))) {
            // An allowance refresh can stand ahead of a market or stop.
            // Only a hit at this same cursor makes the limit wait.
            const bool batch_waiting = winner && winner->t == first_limit->t
                && std::any_of(candidate_provenance.begin(), candidate_provenance.end(),
                    [&](const CandidateProvenance& row) { return row.due_at(first_limit->t); });
            if (!batch_waiting) {
                winner = *first_limit;
                winner_held = std::move(limit_held);
            }
        }
        limit_held.reset();
        // Only the next scan knows that this price is spent. An activation
        // or a refused order at the same cursor is still part of this print.
        if (!applied_notifications_.empty() && (!winner || winner->t > t_cursor)) {
            rows.clear();
            winner_held.reset();
            rescanned.reset();
            book_row = live_requests.end();
            finish_fill_print(engine);
            if (failed()) return;
            // The host may have withdrawn the winner or placed a request
            // on the remaining path. Never advance on a stale selection.
            continue;
        }
        if (!winner) { dormant.complete(); break; }
        // A row kept from an earlier scan names the spilled-table entry that
        // scan read its request from, and the refresh it is reused after may
        // have rebuilt the table (BookSpill::compact), which leaves no entry
        // where it was. Then the whole book is scanned again instead: that
        // scan picks the winner the reuse would have (see above) and reads
        // every row where it now stands. Nothing has moved at this cursor
        // since the head that scan replaces the reuse of, so its own head
        // would drop no provenance row and is passed over, as a reuse does.
        if (winner_only && winner->book_at != 0
            && winner->book_generation != requests_.book_generation()) {
            rescan_after_rebuild = true;
            continue;
        }
        if (!dormant.before_winner(winner->priority, winner->t)) return;
        if (continuous && t_cursor < 1.0 && winner->t == 1.0)
            first_ordinal_at_endpoint = next_timeline_ordinal_;
        const bool cursor_unmoved = native_matching::double_bits(winner->t) == native_matching::double_bits(t_cursor);
        if (continuous && winner->t > t_cursor) {
            path_cursor = make_cursor(point, winner->t);
            const uint64_t book_epoch = requests_.epoch_;
            observe_trails(engine, point, path_cursor, continuous, winner->price);
            // A trail the observation improves may stand outside the heap, and
            // bringing it back (classify, promote_book_row) spills the heap's
            // back row and shifts the rest, so a resident row the scan held
            // can name another request by now. Every such move raises the
            // book's epoch: the winner is then held again by its handle (lane
            // matching round 7).
            if (winner_held && requests_.epoch_ != book_epoch) {
                winner_held = requests_.hold_live(winner->handle);
            }
        }
        t_cursor = winner->t;
        cursor_price = winner->price;
        path_cursor = make_cursor(point, t_cursor);
        if (skip_t != t_cursor) {
            skipped.clear();
            skip_t = t_cursor;
        }
        eval.cursor = path_cursor;
        // The winner's row: the one the walk held; for a row kept from an
        // earlier scan, the request read at the table entry that scan found it
        // at outside the heap -- one entry and one row, in a book of any size
        // -- or else its lookup. Held until this winner is done with. That
        // read is the matcher's own, and it is O(1) in the book only for a row
        // the scan found outside the heap; the refresh an Evaluate winner then
        // asks of the core (refresh_allowance: classify, promote_book_row)
        // finds the row in the spilled table and spills the heap's back row,
        // O(log N) table operations per spilled winner per point, which
        // book_lookup_reads does not count (lane b1 round 4, the real bound).
        std::shared_ptr<const native_order::LiveRequest> winner_row;
        if (winner_held) {
            winner_row = std::move(winner_held);
        } else if (winner->book_at != 0) {
            winner_row = requests_.hold_scanned(winner->handle, winner->book_at,
                                                winner->book_generation);
        } else {
            winner_row = scanned_request(*winner);
        }
        const auto* live = winner_row.get();
        if (!live) continue;
        eval.existing_matching_bit = matches_here(*live);
        eval.pre_open_birth_eligible = pre_open_birth_eligible(winner->handle, point)
            || born_on_remaining_path(*live);
        // The winner's open activation grant, read once for every core call
        // this row makes below (refresh, evaluation, trigger, execution): the
        // same bool each time, so a check and its apply never disagree.
        const bool open_grant = open_activation_granted(winner->handle, point.coordinate);
        const auto* winner_target = cached_cohort_target(engine, *live);
        eval.cohort_side = winner_target ? side_from_target(*winner_target)
                                         : scratch_cohort_side(engine, *live);
        if (std::holds_alternative<native_order::CohortClose>(live->authority)
            && !eval.cohort_side) {
            skip(skip_key(winner->priority, winner->kind));
            continue;
        }
        if (winner->kind == Kind::Evaluate) {
            // A refresh at this cursor leaves every other row as it is.
            const bool reuse_after_refresh = keep_rows && cursor_unmoved;
            rescan_handle = winner->handle;
            try {
                if (winner_target) {
                    // The cohort refresh: the core's context-bearing form under
                    // the grant (refresh_cohort_allowance forwards to the same
                    // body without one).
                    if (requests_.refresh_allowance(winner->handle, eval, *winner_target,
                                                    open_grant)) {
                        rescan_winner_only = reuse_after_refresh;
                        continue;
                    }
                } else if (std::holds_alternative<native_order::BookClose>(live->authority)) {
                    native_order::TargetObservation obs;
                    obs.current_position = read_position(engine);
                    if (requests_.refresh_allowance(winner->handle, eval, obs, open_grant)) {
                        rescan_winner_only = reuse_after_refresh;
                        continue;
                    }
                } else {
                    read_target_into(engine, live, match_target_, match_target_handles_);
                    // A kept unbound-close binding binds here, taking an
                    // ordinal (ReplaceOptions::keep_binding, the handle-preserving reissue change).
                    if (requests_.refresh_allowance(winner->handle, eval, match_target_,
                                                    next_timeline_ordinal_, open_grant)) {
                        catch_up_timeline();
                        dormant.join(winner->handle);
                        rescan_winner_only = reuse_after_refresh;
                        continue;
                    }
                }
            } catch (const std::exception& e) {
                fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                           NativeFailureOperation::Settlement, P});
                render_exception(engine, e);
                return;
            }
            CoreStep step;
            try {
                if (!winner_target) {
                    read_target_into(engine, live, match_target_, match_target_handles_);
                }
                const native_order::TargetObservation& observed =
                    winner_target ? *winner_target : match_target_;
                step = direct_mutation_
                    ? core_step(requests_.apply_evaluation(
                          winner->handle, eval, observed, next_timeline_ordinal_, open_grant))
                    : core_step(requests_.prepare_evaluation(
                          winner->handle, eval, observed, next_timeline_ordinal_, open_grant));
            } catch (const std::exception& e) {
                fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                           NativeFailureOperation::Settlement, P});
                render_exception(engine, e);
                return;
            }
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, NativeFailureOperation::Settlement);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) {
                skip(skip_key(winner->priority, winner->kind));
                continue;
            }
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement, P)) {
                return;
            }
            if (requests_.find_live(winner->handle) == nullptr && requests_.last_ordinal() != 0) {
                try {
                    drain_parent_terminal(
                            engine,
                            native_order::EventId{winner->handle.run, requests_.last_ordinal()},
                            winner->handle, NativeFailureOperation::Settlement);
                } catch (const std::exception& e) {
                    fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                               NativeFailureOperation::Settlement, P});
                    render_exception(engine, e);
                    return;
                }
            }
            continue;
        }
        if (!is_fill(winner->kind)) {
            native_order::TriggerTransition transition;
            if (winner->kind == Kind::ActivateStop) {
                transition = native_order::ActivateStop{path_cursor, winner->price};
            } else if (winner->kind == Kind::ActivateStopLimit) {
                transition = native_order::ActivateStopLimit{path_cursor, winner->price};
            } else if (winner->kind == Kind::BeginTrail) {
                transition = native_order::BeginTrailTracking{path_cursor, winner->price};
            } else {
                transition = native_order::ActivateTrail{path_cursor, winner->price};
            }
            CoreStep step;
            try {
                step = trigger_step(spec, winner->handle, transition, driver_class,
                                    eval.cohort_side, open_grant);
            } catch (const std::exception& e) {
                fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                           NativeFailureOperation::Settlement, P});
                render_exception(engine, e);
                return;
            }
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, NativeFailureOperation::Settlement);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) {
                skip(skip_key(winner->priority, winner->kind));
                continue;
            }
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement, P)) {
                return;
            }
            if (winner->kind == Kind::ActivateStop || winner->kind == Kind::ActivateTrail) {
                // Held: the side read below may read other spilled rows.
                const auto activated_row = requests_.hold_live(winner->handle);
                const auto* activated = activated_row.get();
                if (activated) {
                    const bool buy = scratch_request_is_buy(engine, *activated);
                    CandidateProvenance transfer;
                    transfer.handle = winner->handle;
                    transfer.point_ordinal = P;
                    transfer.kind = Kind::FillMarket;
                    transfer.trigger_state_index = activated->trigger_state.index();
                    transfer.is_buy = buy;
                    transfer.trigger_level = level_for(*activated, transfer.kind, buy);
                    transfer.t = winner->t;
                    transfer.raw_price = winner->price;
                    transfer.at_level = winner->at_level;
                    candidate_provenance.push_back(std::move(transfer));
                }
            }
            continue;
        }

        // Nothing has changed the book since the winner's row was read above.
        const bool buy = scratch_request_is_buy(engine, *live);
        const bool limit_governed =
            std::holds_alternative<native_order::LimitReady>(live->trigger_state)
            || std::holds_alternative<native_order::StopLimitLive>(live->trigger_state);
        const double slip = static_cast<double>(spec->slippage_ticks) * spec->price_tick;
        // An opted-in grid books on the tick ladder BEFORE slippage, which is
        // itself a whole number of ticks.
        const double basis = grid_fill_basis(*spec, winner->price,
                                             engine.price_tick_at(winner->price), buy, limit_governed);
        double resolved = native_matching::apply_slippage(basis, slip, buy);
        const auto& trigger = live->request().trigger;
        // Limit protection applies only after finite slippage arithmetic.
        // min/max must not turn an overflowed price into an executable limit.
        if (std::isfinite(resolved) && limit_governed) {
            double level = 0.0;
            bool fill_through = false;
            if (const auto* limit = std::get_if<native_order::Limit>(&trigger)) {
                level = limit->price;
                fill_through = limit->fill_through;
            } else if (const auto* sl = std::get_if<native_order::StopLimit>(&trigger)) {
                level = sl->limit;
            }
            if (!fill_through) {
                resolved = native_matching::protect_limit(
                    resolved, grid_limit_cap(*spec, level, engine.price_tick_at(level), buy), buy);
            }
        }
        native_order::NativeCandidatePriceKind price_kind =
            native_order::NativeCandidatePriceKind::PointPrice;
        if (std::holds_alternative<native_order::LimitReady>(live->trigger_state)
            || std::holds_alternative<native_order::StopLimitLive>(live->trigger_state)
            || std::holds_alternative<native_order::StopActive>(live->trigger_state)
            || std::holds_alternative<native_order::TrailActive>(live->trigger_state)) {
            price_kind = winner->at_level
                ? native_order::NativeCandidatePriceKind::TriggerLevel
                : native_order::NativeCandidatePriceKind::PointPrice;
        } else if (!std::holds_alternative<native_order::MarketReady>(live->trigger_state)) {
            throw std::logic_error("native nonfillable state reached matched coordinator");
        }
        // Only markets and stops reached here leave the working queue.
        // Limits and the winner's unspent quantity can still be changed.
        auto& due = requests_.instance_->due;
        struct BatchScope {
            std::vector<native_order::RequestHandle>& handles;
            ~BatchScope() { handles.clear(); }
        } batch{due};
        for (const auto& reached : candidate_provenance) {
            if (reached.due_at(t_cursor) && reached.handle != winner->handle)
                due.push_back(reached.handle);
        }
        const auto anchor = execution_anchor(path_cursor, resolved);
        consuming_request_ = true;
        auto outcome = consume_matched_request(engine, winner->handle, eval, winner->price,
            resolved, anchor, price_kind, NativeCurrentPriceRule::AsPresented,
            price_kind == native_order::NativeCandidatePriceKind::TriggerLevel
                && winner->shared_cursor_collision);
        consuming_request_ = false;
        if (failed()) return;
        if (!outcome) skip(skip_key(winner->priority, winner->kind));
        // An individual calculation may have taken the look while a
        // tied order was still due. Its new lot belongs to the same
        // round, but lots added by that calculation do not.
        if (!pending_look && outcome) {
            const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*outcome);
            if (fill && fill->opened_units != 0.0)
                apply_excursion(engine, to_price, Mark::NewestLook);
        }
        // A fill never reuses this scan. Release its indices and resident
        // aliases before callbacks may make room by spilling a middle row.
        rows.clear();
        winner_row.reset();
        rescanned.reset();
        book_row = live_requests.end();
        live = nullptr;
        // Only the destination has a look. Neither a crossing nor the
        // start of the next leg supplies another one.
        drain_applied_notifications(engine, !continuous || t_cursor == 1.0 ? &pending_look : nullptr);
    }
    if (failed()) return;
    if (pending_look) apply_excursion(engine, *pending_look);
    if (continuous && t_cursor < 1.0) {
        observe_trails(engine, point, make_cursor(point, 1.0), continuous, to_price);
    }
}

std::optional<NativeTrailState> NativeExecutionConsumer::trail_state(
        const BacktestEngine& engine, const native_order::RequestHandle& target) const {
    // Held: a cohort close's side (request_is_buy below) reads the rows of its
    // lots, which can let a bare copy of a spilled row go.
    const auto held = requests_.hold_live(target);
    const auto* live = held.get();
    if (!live || !std::holds_alternative<native_order::Trail>(live->request().trigger)) {
        return std::nullopt;
    }

    NativeTrailState state;
    if (std::holds_alternative<native_order::TrailWaitArm>(live->trigger_state)) {
        return state;
    }

    if (const auto* tracking = std::get_if<native_order::TrailTrack>(&live->trigger_state)) {
        state.best_price = tracking->best;
        state.activation_ordinal = tracking->activation_ordinal;
    } else if (const auto* active = std::get_if<native_order::TrailActive>(
                   &live->trigger_state)) {
        state.best_price = active->best_at_trigger;
        state.activation_ordinal = active->activation_ordinal;
    } else {
        return std::nullopt;
    }
    state.activated = true;

    const auto& trail = std::get<native_order::Trail>(live->request().trigger);
    if (!native_matching::checked_trail_stop(
            state.best_price, trail.offset, request_is_buy(engine, *live),
            &state.current_level, ladder_tick())) {
        return std::nullopt;
    }
    return state;
}

std::optional<NativeCurrentRefusal> NativeExecutionConsumer::validate_current_execution(
        const BacktestEngine& engine, const NativeCurrentExecution& command) const {
    using Refusal = NativeCurrentRefusal;
    if (!std::holds_alternative<NativeRunning>(state_)) return Refusal::NoExecutionContext;
    if (consuming_request_) return Refusal::Reentrant;
    if (!current_execution_point()) return Refusal::NoExecutionContext;
    if (callback_phase_ != CallbackPhase::PreOpen
        && callback_phase_ != CallbackPhase::Bar
        && callback_phase_ != CallbackPhase::Applied
        && callback_phase_ != CallbackPhase::Tick) {
        return Refusal::NoExecutionContext;
    }
    if (!projection_ok(engine)) return Refusal::ConfigurationMismatch;
    if (command.target.incarnation == 0 || command.target.run != requests_.identity())
        return Refusal::InvalidHandle;
    const auto* live = requests_.find_live(command.target);
    if (!live) return Refusal::NotWorking;
    if (live->birth().acceptance_ordinal <= current_frame_->acceptance_cutoff)
        return Refusal::NotAcceptedInCallback;
    if (command.price_rule != NativeCurrentPriceRule::AsPresented
        && command.price_rule != NativeCurrentPriceRule::NearestTick)
        return Refusal::UnsupportedRequest;
    const auto& request = live->request();
    if (!std::holds_alternative<native_order::Market>(request.trigger) || request.destination
        || !std::holds_alternative<native_order::ImmediateRemaining>(request.capacity))
        return Refusal::UnsupportedRequest;
    if (std::holds_alternative<native_order::WaitForApplied>(request.owner)
        || std::holds_alternative<native_order::Wait>(live->authority)
        || std::holds_alternative<native_order::RemainingUnbound>(live->remaining))
        return Refusal::UnreadyOwner;
    if (const auto* reduce = std::get_if<native_order::Reduce>(&request.intent)) {
        if (std::holds_alternative<native_order::OwnerOpenedUnits>(reduce->size))
            return Refusal::UnsupportedRequest;
    } else if (std::holds_alternative<native_order::Sized>(request.intent)) {
        if (!std::holds_alternative<native_order::Independent>(request.owner))
            return Refusal::UnsupportedRequest;
    } else if (std::holds_alternative<native_order::Transact>(request.intent)) {
        if (!std::holds_alternative<native_order::Independent>(request.owner))
            return Refusal::UnsupportedRequest;
    } else if (std::holds_alternative<native_order::ReverseTo>(request.intent)) {
        if (!std::holds_alternative<native_order::Independent>(request.owner))
            return Refusal::UnsupportedRequest;
    } else if (const auto* sized = std::get_if<native_order::HostSized>(&request.intent)) {
        if (sized->kind == native_order::HostSizedKind::Open
            && !std::holds_alternative<native_order::Independent>(request.owner)) {
            return Refusal::UnsupportedRequest;
        }
    } else if (!std::holds_alternative<native_order::Flatten>(request.intent)) {
        return Refusal::UnsupportedRequest;
    }
    // A BindCohort roster is read at the match, never fixed at the command:
    // the evaluation's current shape (native_order.cpp current_shape) admits
    // no such owner, so a cohort close is refused here, before its point is
    // taken, rather than left unevaluated there (the recalculation fill-order correction).
    if (!std::holds_alternative<native_order::Independent>(request.owner)
        && !std::holds_alternative<native_order::BindOpening>(request.owner)
        && !std::holds_alternative<native_order::BindOpenings>(request.owner))
        return Refusal::UnsupportedRequest;
    const auto target = read_target(engine, live);
    if (std::holds_alternative<native_order::OpeningClose>(live->authority)) {
        if (!target.opening || !target.opening->has_live_matching_lot) return Refusal::UnreadyOwner;
    } else if (std::holds_alternative<native_order::OpeningsClose>(live->authority)) {
        if (target.openings.empty()) return Refusal::InvalidSelection;
        bool any_live = false;
        for (const auto& row : target.openings) any_live |= row.has_live_matching_lot;
        if (!any_live) return Refusal::UnreadyOwner;
    }
    return std::nullopt;
}

NativeCoordinate NativeExecutionConsumer::current_execution_coordinate(uint64_t ordinal) const {
    auto coordinate = current_frame_->point.decision.coordinate;
    coordinate.ordinal = ordinal;
    coordinate.provenance = NativePriceProvenance::CurrentExecution;
    // A31(b): an applied notification keeps its exact decision coordinate
    // current. A newborn command in that callback must therefore both be born
    // and execute there, even if input delivery has already raised the future
    // decision floor. Other current-execution sites retain the floor rule.
    const bool applied_point_is_current = callback_phase_ == CallbackPhase::Applied
        && current_frame_
        && current_frame_->point.decision.coordinate.effective_time_ms >= decision_floor();
    if (!applied_point_is_current) {
        coordinate.effective_time_ms = std::max(coordinate.effective_time_ms, decision_floor());
    }
    return coordinate;
}

double NativeExecutionConsumer::current_price(const BacktestEngine& engine,
        const native_order::LiveRequest& live, NativeCurrentPriceRule rule) const {
    const double raw = current_frame_->point.price;
    const double basis = rule == NativeCurrentPriceRule::NearestTick ? engine.bar_fill_price(raw) : raw;
    // An Independent close has not yet been bound during read-only preview.
    const bool buy = std::holds_alternative<native_order::UnboundBookClose>(live.authority)
        ? engine.position_side_ == PositionSide::SHORT : request_is_buy(engine, live);
    const auto* spec = spec_ptr();
    // Current execution is a market fill by contract, so the grid rounds it
    // on the adverse side before the same single slippage step.
    const double on_grid = grid_fill_basis(*spec, basis, engine.price_tick_at(raw), buy, false);
    return native_matching::apply_slippage(on_grid,
        static_cast<double>(spec->slippage_ticks) * spec->price_tick, buy);
}

NativeCurrentExecutionPreview NativeExecutionConsumer::inspect_current_execution(
        const BacktestEngine& engine, const NativeCurrentExecution& command) const {
    NativeCurrentExecutionPreview out;
    out.refusal = validate_current_execution(engine, command);
    if (out.refusal) return out;
    // Held: the cohort side read below may read other spilled rows.
    const auto held = requests_.hold_live(command.target);
    const auto* live = held.get();
    native_order::MatchCursor cursor;
    cursor.point = current_execution_coordinate(next_timeline_ordinal_);
    native_order::EvaluationContext evaluation;
    evaluation.cursor = cursor;
    evaluation.driver_class = native_order::DriverEligibilityClass::CurrentExecution;
    evaluation.existing_matching_bit = true;
    evaluation.cohort_side = cohort_side(engine, *live);
    const auto* host_sized = host_sized_intent(*live);
    const auto* native_sized = sized_intent(*live);
    const auto* scope_fraction = scope_fraction_intent(*live);
    const bool unresolved = (host_sized || native_sized || scope_fraction)
        && (std::holds_alternative<native_order::RemainingDeferred>(live->remaining)
            || std::holds_alternative<native_order::NoTarget>(live->remaining));
    const bool opening_shapes = (host_sized
        && host_sized->kind == native_order::HostSizedKind::Open)
        || native_sized != nullptr;
    const bool closing_size = (host_sized
            && host_sized->kind == native_order::HostSizedKind::Close)
        || scope_fraction != nullptr;
    const native_order::HostSizedKind terms_kind = opening_shapes || native_sized
        ? native_order::HostSizedKind::Open : native_order::HostSizedKind::Close;
    const std::optional<native_order::Side> terms_side = host_sized
        ? host_sized->side
        : (native_sized ? std::optional<native_order::Side>{native_sized->side}
                        : std::nullopt);
    if (unresolved && closing_size
        && std::holds_alternative<native_order::UnboundBookClose>(live->authority)
        && engine.position_side_ == PositionSide::FLAT) {
        out.settlement_readiness = execution::Status::NoEffect;
        return out;
    }
    const double raw_price = current_frame_->point.price;
    const double default_resolved = current_price(engine, *live, command.price_rule);
    ExecutionBooks books;
    auto facts = build_terms_facts(engine, *live, evaluation, books,
        native_order::NativeCandidatePriceKind::CurrentQuote, command.price_rule,
        raw_price, default_resolved);
    std::optional<double> kernel_units;
    if (unresolved && (native_sized || scope_fraction)) {
        kernel_units = resolve_sized_units(engine, *live, facts);
        if (kernel_units) facts.remaining = native_order::RemainingUnits{*kernel_units};
    }
    native_order::ExecutionTerms terms;
    struct PreviewSeal {
        bool& value;
        explicit PreviewSeal(bool& v) : value(v) { value = true; }
        ~PreviewSeal() { value = false; }
    };
    {
        PreviewSeal seal(consuming_request_);
        const auto* host = native_host(engine);
        if (!host) throw std::logic_error("native terms require a native host");
        terms = host->resolve_execution_terms(facts);
    }
    // A hook-owned public call may latch or perturb configuration. Preview
    // reports the refusal without adding another mutation of its own.
    if (failed() || engine.abort_requested_.load(std::memory_order_relaxed)
        || !projection_ok(engine)) {
        out.refusal = NativeCurrentRefusal::ConfigurationMismatch;
        return out;
    }
    if (unresolved && (native_sized || scope_fraction) && !terms.units) {
        terms.units = kernel_units;
    }
    if (!unresolved && (terms.units || terms.shape != native_order::OpeningShape::Transact)) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (unresolved && !terms.units) {
        out.terms_rejection = native_order::MatchRejectReason::TermsUnresolved;
        return out;
    }
    if (unresolved && !opening_shapes
        && terms.shape != native_order::OpeningShape::Transact) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (unresolved && terms.shape != native_order::OpeningShape::Transact
        && terms.shape != native_order::OpeningShape::ReverseTo
        && terms.shape != native_order::OpeningShape::CloseOpposite) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (terms.units && (!std::isfinite(*terms.units) || *terms.units < 0.0)) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    const bool own_quantity = closing_size && terms.units
        && settles_in_one_fill(*live, *terms.units, requests_.instance_->quantity_step)
        && *terms.units == facts.scope_exposure_units;
    if (!execution_terms_grid_representable(
            terms, host_sized, unresolved, facts.scope_exposure_units, spec_ptr(),
            own_quantity, books.scope)) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    double after = 0.0;
    double deduction = 0.0;
    bool exhausted = false;
    double binding_allowance = 0.0;
    if (unresolved) {
        if (!native_order::WorkingRequestCore::effective_host_units_at_step(
                live->pending, *terms.units, &deduction, &after, &exhausted,
                requests_.instance_->quantity_step)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::numeric_overflow);
            throw std::overflow_error("native host-sized deduction is not representable");
        }
        if (const auto* budget = std::get_if<native_order::PointBudget>(&live->request().capacity)) {
            binding_allowance = std::min(after, budget->units);
        } else {
            binding_allowance = after;
        }
    }
    const bool explicit_reversal = std::holds_alternative<native_order::ReverseTo>(
        live->request().intent);
    const bool requires_opposite = explicit_reversal || (unresolved
        && (terms.shape == native_order::OpeningShape::ReverseTo
            || terms.shape == native_order::OpeningShape::CloseOpposite));
    if (requires_opposite && facts.opposite_book_units == 0.0) {
        out.terms_rejection = native_order::MatchRejectReason::NoOppositeExposure;
        return out;
    }
    if (unresolved && terms.shape == native_order::OpeningShape::CloseOpposite
        && *terms.units > facts.opposite_book_units) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (unresolved && terms.shape != native_order::OpeningShape::Transact
        && after > binding_allowance) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (unresolved && *terms.units == 0.0) {
        out.settlement_readiness = execution::Status::NoEffect;
        return out;
    }
    if (unresolved && after == 0.0 && deduction > 0.0) {
        out.terms_cancellation = native_order::CancelReason::Group;
        return out;
    }
    std::optional<native_order::ExecutionPlan> plan;
    if (host_sized || native_sized || scope_fraction) {
        if (unresolved) {
            plan = plan_from_terms(terms_kind, terms_side, terms.shape,
                                   after, binding_allowance, facts.opposite_book_units);
        } else if (const auto* remaining = std::get_if<native_order::RemainingUnits>(
                       &live->remaining)) {
            plan = plan_from_terms(terms_kind, terms_side,
                native_order::OpeningShape::Transact, remaining->q,
                allowance_left_at(facts.allowance, cursor.point.ordinal),
                facts.opposite_book_units);
        }
    }
    const auto candidate = inspect_candidate(engine, *live, cursor, terms.resolved_price,
                                             engine.active_account_currency_fx(),
                                             plan ? &*plan : nullptr);
    execution::PhysicalExecutionContext context;
    context.effective_time_ms = cursor.point.effective_time_ms;
    context.interval_index = cursor.point.interval_index;
    if (const auto* reversal = std::get_if<execution::ReverseTo>(&candidate.physical)) {
        out.settlement_readiness = engine.preview_native_settlement_commit(
            *reversal, candidate.fill, context, out.account, out.closed_row_pnl);
    } else {
        out.settlement_readiness = engine.preview_native_settlement_commit(
            narrow_action(candidate.physical), candidate.fill, context, candidate.financial_scope,
            candidate.selected ? &*candidate.selected : nullptr, out.account, out.closed_row_pnl);
    }
    return out;
}

NativeCurrentExecutionResult NativeExecutionConsumer::execute_current(
        BacktestEngine& engine, const NativeCurrentExecution& command) {
    if (!std::holds_alternative<NativeRunning>(state_)) return NativeCurrentRefusal::NoExecutionContext;
    if (consuming_request_) return NativeCurrentRefusal::Reentrant;
    if (!current_execution_point()) return NativeCurrentRefusal::NoExecutionContext;
    // The in-callback guard must run before allocating a point or inspecting a
    // temporarily modified fee, FX, price tick, calendar or admission setting.
    // It is the execution's own precondition, not a callback boundary, so a
    // pump does not defer it (V19-C).
    // A failure this frame raises after an inner site recorded its cause
    // carries that cause's code under the frame's own text (run_aborted after
    // an abort whose report was cleared).
    const auto recorded_cause = [this, &engine]() {
        RunFailureValue cause = run_failure_value_of(engine);
        if (cause.code == RunFailureCode::none) {
            cause = RunFailureValue{recoverable_abort() ? RunFailureCode::run_aborted
                                                        : RunFailureCode::engine_invariant,
                                    nullptr};
        }
        return cause;
    };
    if (!check_abort(engine, NativeFailureOperation::Command)
        || !check_projection(engine, NativeFailureOperation::Command))
        throw coded<std::runtime_error>(recorded_cause(),
                                        "native current execution projection/abort failure");
    // The open activation scope (begin_open_activation) is a capture window, not
    // a point to execute at: a current execution inside it would take an ordinal
    // and settle against a book the window has not finished building. That is
    // the caller's sequencing violation, not a refusal it may ignore, so the run
    // fails and the call throws, before an ordinal is taken or the book is
    // touched. A cause the run already carries stays the first: it is not
    // rendered over, and it is the one the thrown error carries.
    if (open_activation_scope_) {
        const bool first_cause = !failed();
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
        if (first_cause) {
            render(engine,
                   "native current execution is refused while the open activation scope is open",
                   RunFailureCode::engine_invariant);
        }
        throw coded<std::runtime_error>(
            recorded_cause(), "native current execution inside the open activation scope");
    }
    try {
        if (auto refusal = validate_current_execution(engine, command)) return *refusal;
        consuming_request_ = true;
        NativeDriverPoint point;
        const auto ordinal = take_ordinal(engine);
        if (failed()) {
            throw coded<std::runtime_error>(RunFailureCode::out_of_memory, {},
                                            "native current point allocation failed");
        }
        point.coordinate = current_execution_coordinate(ordinal);
        point.raw_price = current_frame_->point.price;
        point.matching = true;
        record_driver(point);
        native_order::EvaluationContext evaluation;
        evaluation.cursor = make_cursor(point, 0.0);
        evaluation.driver_class = native_order::DriverEligibilityClass::CurrentExecution;
        evaluation.existing_matching_bit = true;
        // Held: the cohort side and target reads below may read other
        // spilled rows.
        auto held = requests_.hold_live(command.target);
        const auto* live = held.get();
        evaluation.cohort_side = live ? cohort_side(engine, *live) : std::nullopt;
        const auto history_before = requests_.history_end();
        const auto target = read_target(engine, live);
        CoreStep step = direct_mutation_
            ? core_step(requests_.apply_evaluation(command.target, evaluation, target,
                                                   next_timeline_ordinal_))
            : core_step(requests_.prepare_evaluation(command.target, evaluation, target,
                                                     next_timeline_ordinal_));
        if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *error, NativeFailureOperation::Settlement);
            throw coded<std::runtime_error>(recorded_cause(), "native current evaluation failed");
        }
        if (!std::holds_alternative<native_order::NoChange>(step)) {
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                             point.coordinate.ordinal))
                throw coded<std::runtime_error>(recorded_cause(),
                                                "native current evaluation install failed");
        }
        held = requests_.hold_live(command.target);
        live = held.get();
        if (live && !same_allowance_bits(
                native_order::WorkingRequestCore::evaluated_allowance(
                    *live, point.coordinate.ordinal), live->allowance)) {
            throw std::logic_error("native current evaluated allowance mismatch");
        }
        if (!live) {
            // Flat Independent closes terminate during the existing evaluation.
            if (requests_.history_end() <= history_before)
                throw std::logic_error("native current evaluation lost target without outcome");
            const auto* no_effect = std::get_if<native_order::NoEffectEvent>(&requests_.history().back());
            if (!no_effect) throw std::logic_error("native current evaluation has no terminal outcome");
            NativeCurrentExecutionResult outcome{*no_effect};
            const native_order::EventId cause{command.target.run, no_effect->ordinal};
            drain_parent_terminal(engine, cause, command.target, NativeFailureOperation::Settlement);
            if (failed()) {
                throw coded<std::runtime_error>(recorded_cause(),
                                                "native current terminal drain failed");
            }
            consuming_request_ = false;
            return outcome;
        }
        const auto anchor = current_frame_->point;
        const double resolved = current_price(engine, *live, command.price_rule);
        // The execution settles at its own cursor: consume_matched_request
        // threads that instant's rate to the terms, the inspection, the
        // admission and the settlement, and presents no clock. The clock the
        // calling frame presents is the host's, and a host command never
        // writes it (the host excursion and bracket-cause integration and the execution-rate and clock correction), as submit and replace do not.
        auto outcome = consume_matched_request(engine, command.target, evaluation,
            anchor.price, resolved, anchor,
            native_order::NativeCandidatePriceKind::CurrentQuote, command.price_rule);
        if (failed() || !outcome) {
            throw coded<std::runtime_error>(recorded_cause(), "native current execution failed");
        }
        consuming_request_ = false;
        return std::move(*outcome);
    } catch (const std::bad_alloc& e) {
        consuming_request_ = false;
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Settlement});
        render_exception(engine, e);
        throw;
    } catch (const std::exception& e) {
        consuming_request_ = false;
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                                                NativeFailureOperation::Settlement});
        render_exception(engine, e);
        throw;
    } catch (...) {
        consuming_request_ = false;
        fail(engine, NativeFailure{NativeFailureCode::Unexpected, NativeFailureOperation::Settlement});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native current execution exception");
        throw;
    }
}

std::optional<NativeCurrentRefusal> NativeExecutionConsumer::activate_current_stop_limit(
        BacktestEngine& engine, const native_order::RequestHandle& target) {
    using Refusal = NativeCurrentRefusal;
    if (!std::holds_alternative<NativeRunning>(state_)) return Refusal::NoExecutionContext;
    if (consuming_request_ || open_activation_scope_) return Refusal::Reentrant;
    if (!current_execution_point()) return Refusal::NoExecutionContext;
    if (callback_phase_ != CallbackPhase::PreOpen && callback_phase_ != CallbackPhase::Bar
        && callback_phase_ != CallbackPhase::Applied && callback_phase_ != CallbackPhase::Tick)
        return Refusal::NoExecutionContext;
    const auto recorded_cause = [this, &engine]() {
        auto cause = run_failure_value_of(engine);
        if (cause.code == RunFailureCode::none)
            cause = RunFailureValue{recoverable_abort() ? RunFailureCode::run_aborted
                                                       : RunFailureCode::engine_invariant, nullptr};
        return cause;
    };
    if (!check_abort(engine, NativeFailureOperation::Command)
        || !check_projection(engine, NativeFailureOperation::Command))
        throw coded<std::runtime_error>(recorded_cause(),
                                        "native current activation projection/abort failure");
    try {
        if (target.incarnation == 0 || target.run != requests_.identity())
            return Refusal::InvalidHandle;
        // Held while cohort-side observation may read other spilled requests.
        const auto held = requests_.hold_live(target);
        if (!held) return Refusal::NotWorking;
        const auto* stop_limit = std::get_if<native_order::StopLimit>(&held->request().trigger);
        if (!stop_limit) return Refusal::UnsupportedRequest;
        if (std::holds_alternative<native_order::StopLimitLive>(held->trigger_state))
            return std::nullopt;
        if (!std::holds_alternative<native_order::StopLimitPending>(held->trigger_state))
            return Refusal::UnsupportedRequest;
        if (std::holds_alternative<native_order::Wait>(held->authority)
            || std::holds_alternative<native_order::UnboundBookClose>(held->authority))
            return Refusal::UnreadyOwner;
        const auto* spec = spec_ptr();
        if (!spec) return Refusal::NoExecutionContext;
        const auto side = cohort_side(engine, *held);
        const bool buy = requests_.working_is_buy(*held, side);
        const double price = current_frame_->point.price;
        // Same predicate as the core's stop_price_reached: pre-check before
        // taking an ordinal, since a core PreparationError fails the run.
        const auto stop_price_reached = [](bool is_buy, double level, double reached,
                                          const native_matching::GridThreshold& grid) {
            if (!std::isfinite(reached) || !std::isfinite(level) || level < 0.0) return false;
            return native_matching::region_reached(reached, level, /*le=*/!is_buy, grid);
        };
        if (!stop_price_reached(buy, stop_limit->stop, price, grid_threshold(*spec)))
            return Refusal::UnsupportedRequest;
        consuming_request_ = true;
        const auto ordinal = take_ordinal(engine);
        if (failed())
            throw coded<std::runtime_error>(recorded_cause(), "native current activation point failed");
        NativeDriverPoint point;
        point.coordinate = current_execution_coordinate(ordinal);
        point.raw_price = price;
        point.matching = true;
        record_driver(point);
        const native_order::ActivateStopLimit transition{make_cursor(point, 0.0), price};
        const auto driver = native_order::DriverEligibilityClass::CurrentExecution;
        CoreStep step = trigger_step(spec, target, transition, driver, side,
                                     /*open_grant=*/false);
        if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *error, NativeFailureOperation::Settlement);
            throw coded<std::runtime_error>(recorded_cause(), "native current activation failed");
        }
        // All ordinary refusals were checked before recording the point.
        // A missing transition here is an internal sequencing failure.
        if (std::holds_alternative<native_order::NoChange>(step)
            || !settle_step(engine, std::move(step), NativeFailureOperation::Settlement, ordinal))
            throw coded<std::runtime_error>(recorded_cause(), "native current activation install failed");
        consuming_request_ = false;
        return std::nullopt;
    } catch (const std::bad_alloc& e) {
        consuming_request_ = false;
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Settlement});
        render_exception(engine, e);
        throw;
    } catch (const std::exception& e) {
        consuming_request_ = false;
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                                                NativeFailureOperation::Settlement});
        render_exception(engine, e);
        throw;
    } catch (...) {
        consuming_request_ = false;
        fail(engine, NativeFailure{NativeFailureCode::Unexpected, NativeFailureOperation::Settlement});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native current activation exception");
        throw;
    }
}

// ---------------------------------------------------------------------------
// L5 calculation timing
//
// Applied notifications are always FIFO. A stretch consumes every
// receipt before publishing one decision. A host consuming individual
// executions instead calculates at the receipt's own cursor.
// ---------------------------------------------------------------------------

void NativeExecutionConsumer::open_point_epoch() noexcept { ++point_epoch_; }

bool NativeExecutionConsumer::claim_recalculation() noexcept {
    const auto* spec = spec_ptr();
    const uint32_t budget = spec ? spec->max_recalculations_per_point : 0;
    if (recalc_epoch_ != point_epoch_) {
        recalc_epoch_ = point_epoch_;
        recalc_epoch_count_ = 0;
    }
    if (recalc_epoch_count_ >= budget) {
        ++recalculations_skipped_;
        return false;
    }
    ++recalc_epoch_count_;
    return true;
}

void NativeExecutionConsumer::note_partial_point(
        int64_t script_open_ms, double price, double volume_delta) {
    if (!std::isfinite(price)) return;
    if (!partial_has_ || partial_script_open_ms_ != script_open_ms) {
        partial_ = Bar{price, price, price, price, 0.0, script_open_ms};
        partial_script_open_ms_ = script_open_ms;
        partial_has_ = true;
    } else {
        if (price > partial_.high) partial_.high = price;
        if (price < partial_.low) partial_.low = price;
        partial_.close = price;
    }
    if (volume_delta > 0.0 && std::isfinite(volume_delta)) partial_.volume += volume_delta;
}

void NativeExecutionConsumer::clear_partial() noexcept {
    partial_has_ = false;
    partial_ = Bar{};
    partial_script_open_ms_ = 0;
    partial_tick_volume_ = TickVolume{};
}

std::optional<Bar> NativeExecutionConsumer::partial_bar() const {
    if (!partial_has_) return std::nullopt;
    return partial_;
}

NativeCurrentPointView NativeExecutionConsumer::point_frame_view(
        const NativeDriverPoint& point) const {
    NativeCurrentPointView view;
    // The delivery loop already owns this bar's sub-bar labels and driver
    // statistics; only the cursor's own facts are replaced here.
    view.decision = callback_context_;
    view.decision.coordinate = point.coordinate;
    view.decision.decision_floor_ms = decision_floor();
    if (auto input = input_interval_at(point.coordinate.open_ms))
        view.decision.input_interval = *input;
    if (auto script = script_interval_at(point.coordinate.open_ms))
        view.decision.script_interval = *script;
    view.price = point.raw_price;
    view.quote_kind = NativeCurrentQuoteKind::MarketDecision;
    view.quote_origin_ordinal = point.coordinate.ordinal;
    return view;
}

void NativeExecutionConsumer::enter_point_frame(
        BacktestEngine& engine, const NativeCurrentPointView& point, CallbackPhase phase) {
    current_frame_ = CurrentExecutionFrame{point, next_timeline_ordinal_ - 1};
    callback_context_ = point.decision;
    callback_context_.decision_floor_ms = decision_floor();
    current_frame_->point.decision.decision_floor_ms = decision_floor();
    engine.current_bar_.timestamp = std::max(
        point.decision.coordinate.effective_time_ms, decision_floor());
    in_callback_ = true;
    callback_phase_ = phase;
}

void NativeExecutionConsumer::invoke_recalculation(
        BacktestEngine& engine, const Bar& bar, NativeCalculationReason reason,
        const native_order::ExecutionAppliedEvent* cause) {
    auto* host = native_host(engine);
    if (!host) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        return;
    }
    const uint64_t ordinal = callback_context_.coordinate.ordinal;
    ++recalculations_;
    MatchBookSpillScope candidate_free(*this, true);
    try {
        const NativeDecisionContext presented = callback_context_;
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_recalculate(bar, presented, reason, cause);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
        return;
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
        return;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native recalculation callback exception");
        return;
    }
    finish_callback(engine, ordinal);
}

const Bar& NativeExecutionConsumer::calculating_bar(const BacktestEngine& engine) const noexcept {
    return calculating_bar_has_ ? calculating_bar_ : engine.current_bar_;
}

void NativeExecutionConsumer::recalculate_at_modeled_point(
        BacktestEngine& engine, const Bar& bar, const NativeDriverPoint& point) {
    if (failed()) return;
    if (calculation_trigger() != NativeCalculationTrigger::EveryModeledPoint) return;
    if (in_callback_ || consuming_request_ || draining_notifications_) return;
    enter_point_frame(engine, point_frame_view(point), CallbackPhase::Tick);
    invoke_recalculation(engine, bar, NativeCalculationReason::Tick, nullptr);
    if (!applied_notifications_.empty()) finish_fill_print(engine);
}

void NativeExecutionConsumer::invoke_sub_bar_callback(
        BacktestEngine& engine, const Bar& sub, const NativeDriverPoint& point) {
    if (failed()) return;
    if (in_callback_ || consuming_request_ || draining_notifications_) return;
    auto* host = native_host(engine);
    if (!host) return;
    enter_point_frame(engine, point_frame_view(point), CallbackPhase::Tick);
    const uint64_t ordinal = callback_context_.coordinate.ordinal;
    try {
        const NativeDecisionContext presented = callback_context_;
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_sub_bar(sub, presented);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
        return;
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
        return;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native sub-bar callback exception");
        return;
    }
    finish_callback(engine, ordinal);
    if (!applied_notifications_.empty()) finish_fill_print(engine);
}

NativeAccountObservation NativeExecutionConsumer::record_execution_account(
        const BacktestEngine& engine, const native_order::ExecutionAppliedEvent& event,
        double execution_fx) {
    NativeAccountObservation observation;
    observation.ordinal = event.ordinal;
    observation.effective_time_ms = event.effective_time_ms();
    observation.marked_equity = engine.marked_equity_at(event.resolved_price, execution_fx);
    observation.realized_balance = engine.current_equity();
    for (const auto& lot : engine.pyramid_entries_) observation.signed_units += lot.qty;
    if (engine.position_side_ == PositionSide::SHORT) observation.signed_units = -observation.signed_units;
    // The account row is kept under Full and Commands. Its ordinal is the
    // stream's high water even when the window drops the row.
    last_account_ordinal_ = observation.ordinal;
    if (retention() != NativeEventRetention::Window) account_log_.push_back(observation);
    else ++dropped_accounts_;
    return observation;
}

void NativeExecutionConsumer::publish_settled_execution(
        BacktestEngine& engine, native_order::ExecutionAppliedEvent event, double execution_fx) {
    if (!current_point() || (callback_phase_ != CallbackPhase::Bar && callback_phase_ != CallbackPhase::Tick)
        || !event.definition || event.handle().run != requests_.identity() || event.handle().incarnation == 0)
        throw std::logic_error("settled execution requires a current bar or tick and order");

    // The host already changed the physical book and owns the lifetime of
    // the order that filled. Only the event belongs in the request journal.
    auto plan = requests_.begin_plan();
    event.ordinal = requests_.usable_ordinal(next_timeline_ordinal_);
    AppliedNotification notification;
    notification.history_index = plan.history_size;
    notification.ordinal = event.ordinal;
    if (event.cursor.point.provenance == NativePriceProvenance::CurrentExecution) {
        notification.point = current_frame_->point;
    } else {
        notification.point = execution_anchor(event.cursor, event.resolved_price);
        notification.point.quote_origin_ordinal = event.ordinal;
    }
    if (retention() != NativeEventRetention::Window) reserve_next(account_log_);
    reserve_next(applied_notifications_);
    plan.events.emplace_back(std::move(event));
    if (!install_mutation(engine, requests_.finish_mutation(std::move(plan)),
                          NativeFailureOperation::Settlement, notification.ordinal))
        throw std::logic_error("could not record settled execution");

    const auto& applied = std::get<native_order::ExecutionAppliedEvent>(
        requests_.history_at(notification.history_index));
    record_execution_account(engine, applied, execution_fx);
    risk_note_fill(engine, applied.cursor.point, applied.resolved_price, execution_fx);
    enqueue_applied_notification(std::move(notification));

    // The host may settle another execution before it returns. Notify now
    // while the observer can still see this execution's rows and lots, then
    // resume the bar or tick with its original quote and clock.
    const auto frame = *current_frame_;
    const auto phase = callback_phase_;
    const auto time = engine.current_bar_.timestamp;
    const auto index = engine.bar_index_;
    engine.bar_index_ = applied.interval_index();
    in_callback_ = false;
    drain_applied_notifications(engine);
    engine.bar_index_ = index;
    engine.current_bar_.timestamp = time;
    if (failed()) throw std::runtime_error("settled execution notification failed");
    current_frame_ = frame;
    callback_context_ = frame.point.decision;
    callback_phase_ = phase;
    in_callback_ = true;
}

void NativeExecutionConsumer::enqueue_applied_notification(AppliedNotification notification) {
    applied_notifications_.push_back(std::move(notification));
}

void NativeExecutionConsumer::finish_callback(BacktestEngine& engine, uint64_t ordinal) {
    in_callback_ = false;
    callback_phase_ = CallbackPhase::None;
    current_frame_.reset();
    if (check_abort_or_projection(engine, NativeFailureOperation::Callback, ordinal))
        drain_applied_notifications(engine);
}

void NativeExecutionConsumer::invoke_applied_callback(
        BacktestEngine& engine, const AppliedNotification& notification) {
    CohortLotsWrite lots_write(*this); try {
        auto* host = native_host(engine);
        if (!host) throw std::logic_error("native notification requires native host");
        // Owning event and frame values survive submit/replace and further
        // synchronous executions reallocating the append-only history/queue.
        const auto applied = std::get<native_order::ExecutionAppliedEvent>(
            requests_.history_at(notification.history_index));
        if (applied.ordinal != notification.ordinal)
            throw std::logic_error("native notification identity mismatch");
        if (auto* stretches = fill_stretches(host_state_)) {
            const auto phase = notification.point.decision.coordinate.path_phase;
            if (phase != NativePathPhase::Close && phase != NativePathPhase::None)
                stretches->last = applied;
        }
        // The kernel books rows at the end of the engine's rows, so a booking
        // below the final mark means the host removed rows since: the
        // closed-row digest forgets them, and the rows this execution booked
        // are not final until its notification returns (closed_rows_digest).
        if (applied.first_trade_index < closed_rows_final_) {
            closed_rows_final_ = applied.first_trade_index;
            rewind_closed_rows(applied.first_trade_index);
        }
        // `notification` is the drain's own copy, never the frame it replaces.
        current_frame_.emplace(notification.point, next_timeline_ordinal_ - 1);
        callback_context_ = notification.point.decision;
        callback_context_.decision_floor_ms = decision_floor();
        current_frame_->point.decision.decision_floor_ms = decision_floor();
        engine.current_bar_.timestamp = std::max(
            notification.point.decision.coordinate.effective_time_ms, decision_floor());
        in_callback_ = true;
        callback_phase_ = CallbackPhase::Applied;
        const auto presented = callback_context_;
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_applied(applied, presented);
        // L4: the margin receipt of this same fill, after the ordinary applied
        // notification and with the same cursor.
        if (notification.margin_call_index
            && *notification.margin_call_index < requests_.history_end()) {
            const auto* margin_call = std::get_if<native_order::MarginCallEvent>(
                &requests_.history_at(*notification.margin_call_index));
            if (margin_call) {
                const auto receipt = *margin_call;
                if (engine.metrics_streaming_.fold)
                    engine.metrics_streaming_.receipt.stop_boundary.kind =
                        metrics::MetricsStopBoundaryKindV1::MarginCallback;
                host->on_native_margin_call(receipt);
            }
        }
        // v19: the rows this execution booked are final now that its host has
        // been notified of it (closed_rows_digest). Debug builds fold them at
        // once, so a later amendment of one is caught at the run's end. There
        // is no digest reader here: leave the pending suffix to its callbacks.
        closed_rows_final_ = std::max<std::size_t>(
            closed_rows_final_, applied.first_trade_index + applied.closed_trade_count);
#ifndef NDEBUG
        advance_closed_rows_prefix(engine.trades_);
#endif
        finish_callback(engine, notification.ordinal);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Callback,
                                   notification.ordinal});
        render_exception(engine, e);
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, notification.ordinal});
        render_exception(engine, e);
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, notification.ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native applied callback exception");
    }
}

void NativeExecutionConsumer::drain_queued_notifications(
        BacktestEngine& engine, std::optional<double>* pending_look) {
    if (in_callback_ || consuming_request_ || draining_notifications_ || failed()) return;
    MatchBookSpillScope candidate_free(*this, true);
    const bool drained = notification_head_ < applied_notifications_.size();
    draining_notifications_ = true;
    while (notification_head_ < applied_notifications_.size() && !failed()) {
        const auto notification = applied_notifications_[notification_head_++];
        raise_floor(notification.point.decision.coordinate.effective_time_ms);
        invoke_applied_callback(engine, notification);
        if (failed() || !recalculates_on_fills()) continue;
        if (fill_stretches(host_state_)) continue;
        // The event is delivered whatever the budget says; only the
        // recalculation it would drive is dropped once this point has spent
        // max_recalculations_per_point. Executions the callback drives
        // through execute_current land at the same cursor, so they spend the
        // same point's budget and the cascade is bounded.
        if (!claim_recalculation()) continue;
        // A host that calculates on individual fills can trade again
        // inside the calculation. Take the look before those fills.
        if (pending_look && *pending_look) {
            apply_excursion(engine, **pending_look);
            pending_look->reset();
        }
        const auto applied = std::get<native_order::ExecutionAppliedEvent>(
            requests_.history_at(notification.history_index));
        enter_point_frame(engine, notification.point, CallbackPhase::Applied);
        invoke_recalculation(engine, calculating_bar(engine),
                             NativeCalculationReason::OrderFill, &applied);
    }
    draining_notifications_ = false;
    if (failed() || !drained) return;
    // Keep only the last delivered frame, behind the queue head. It
    // cannot be delivered again and pins its receipt until the print ends.
    if (notification_head_ > 1) {
        applied_notifications_.front() = std::move(applied_notifications_.back());
        applied_notifications_.resize(1);
        notification_head_ = 1;
    }
    const auto last = applied_notifications_.front().point;
    // L4: every applied fill re-arms the margin model against the book it
    // left behind. Inert for a run that declares no margin model. The
    // fill was reached on the segment into its driver point, so the path
    // still ahead of it starts at that point's waypoint: a limit filled on
    // the way down to the bar's low still faces the low (the
    // intrabar margin correction). Measured from the segment's origin, with the fill
    // price as the point's own mark.
    if (margin_model() != nullptr) {
        native_order::MatchCursor cursor;
        cursor.point = last.decision.coordinate;
        maintain_margin_liquidation(
            engine, cursor, margin_segment_origin(last.decision.coordinate.path_phase),
            last.price, NativeMarginCheckKind::AfterApplied);
    }
    // L9: the second evaluation point. Every fill of this drain has
    // already been counted; the account facts are measured once, at the
    // cursor the drain ended on.
    if (risk_limits() != nullptr && !failed())
        risk_evaluate(engine, last, CallbackPhase::Applied);
}

void NativeExecutionConsumer::finish_fill_print(BacktestEngine& engine) {
    if (failed() || applied_notifications_.empty()) return;
    MatchBookSpillScope candidate_free(*this, true);
    // Deliver once, outside the per-fill loop. A current execution here
    // drains its own fills and recalculations into this same print.
    const auto point = applied_notifications_.back().point;
    invoke_print_end(engine, point);
    if (failed()) return;
    applied_notifications_.clear();
    notification_head_ = 0;
}

void NativeExecutionConsumer::invoke_print_end(
        BacktestEngine& engine, const NativeCurrentPointView& point) {
    auto* host = native_host(engine);
    if (!host) return;
    const auto ordinal = point.decision.coordinate.ordinal;
    enter_point_frame(engine, point, CallbackPhase::Applied);
    try {
        const auto presented = callback_context_;
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_print_end(presented);
    } catch (const std::bad_alloc& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
    } catch (const std::exception& e) {
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                                 NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
    } catch (...) {
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                                 NativeFailureOperation::Callback, ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native print end callback exception");
    }
    finish_callback(engine, ordinal);
}

void NativeExecutionConsumer::invoke_bar_open_callback(
        BacktestEngine& engine, const Bar& bar, const NativeDriverPoint& point) {
    auto* host = native_host(engine);
    if (!host) return;
    callback_context_.coordinate = point.coordinate;
    callback_context_.decision_floor_ms = decision_floor();
    if (auto input = input_interval_at(point.coordinate.open_ms)) {
        callback_context_.input_interval = *input;
    }
    if (auto script = script_interval_at(point.coordinate.open_ms)) {
        callback_context_.script_interval = *script;
    }
    if (callback_context_.sub_count <= 0) callback_context_.sub_count = 1;
    if (callback_context_.sub_index < 0) callback_context_.sub_index = 0;
    if (callback_context_.sub_bar_open_ms == 0) {
        callback_context_.sub_bar_open_ms = point.coordinate.open_ms;
    }
    if (callback_context_.script_bar_open_ms == 0) {
        callback_context_.script_bar_open_ms = point.coordinate.open_ms;
    }
    // A host that declared no bar-open hook (declare_bar_open_hook, the
    // optional-hook and quiet-point changes) is not called. What the call leaves behind for the kernel is the
    // kernel's own and is made here as the call would make it: the context
    // above, the point's epoch, the complete bar at the point's instant (an
    // OpenOnly view is restored to it after the call), no frame, and the
    // boundary's abort check and drain -- exactly the state an empty hook
    // returns, so no later value can tell the two apart.
    if (!bar_open_hook_) {
        open_point_epoch();
        engine.current_bar_ = bar;
        engine.current_bar_.timestamp = point.coordinate.effective_time_ms;
        finish_callback(engine, point.coordinate.ordinal);
        return;
    }
    // The frame is constructed where it lives, from its parts: one copy of the
    // context rather than three (the reused per-pump storage), every field what the
    // aggregate it replaces held.
    current_frame_.emplace(callback_context_, point.raw_price,
                           NativeCurrentQuoteKind::MarketDecision, point.coordinate.ordinal,
                           next_timeline_ordinal_ - 1);
    open_point_epoch();
    // L5 open-bar view. OpenOnly masks this one callback's lookahead: the
    // host sees H = L = C = open and no volume, and so does current_bar_
    // while the callback runs. Nothing else moves — the complete bar is
    // restored before the open match, so matching, fills and every later
    // callback are exactly what Complete presents.
    const auto* view_spec = spec_ptr();
    const bool open_only = view_spec
        && view_spec->open_bar_view == NativeOpenBarView::OpenOnly;
    const Bar open_view = open_only
        ? Bar{bar.open, bar.open, bar.open, bar.open, 0.0, bar.timestamp} : bar;
    engine.current_bar_ = open_view;
    engine.current_bar_.timestamp = point.coordinate.effective_time_ms;
    in_callback_ = true;
    callback_phase_ = CallbackPhase::PreOpen;
    try {
        const NativeDecisionContext presented = callback_context_;
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_bar_open(open_view, presented);
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback,
                                       point.coordinate.ordinal});
            render_exception(engine, e);
        }
        return;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback,
                                       point.coordinate.ordinal});
            render_unclassified(engine, "native bar-open callback exception");
        }
        return;
    }
    if (open_only) {
        const int64_t stamp = engine.current_bar_.timestamp;
        engine.current_bar_ = bar;
        engine.current_bar_.timestamp = stamp;
    }
    finish_callback(engine, point.coordinate.ordinal);
}

bool NativeExecutionConsumer::invoke_input_callback(
        BacktestEngine& engine, const Bar& bar, const NativeInputContext& context) {
    auto* host = native_host(engine);
    if (!host) return true;
    input_callback_context_ = context;
    input_callback_bar_ = bar;
    in_callback_ = true;
    try {
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_input(bar, context);
    } catch (const std::exception& e) {
        in_callback_ = false;
        input_callback_context_.reset();
        input_callback_bar_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input});
            render_exception(engine, e);
        }
        return false;
    } catch (...) {
        in_callback_ = false;
        input_callback_context_.reset();
        input_callback_bar_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input});
            render_unclassified(engine, "native input callback exception");
        }
        return false;
    }
    in_callback_ = false;
    input_callback_context_.reset();
    input_callback_bar_.reset();
    return !failed();
}

bool NativeExecutionConsumer::invoke_tick_callback(
        BacktestEngine& engine, const Bar& bar, const NativeTickContext& context) {
    auto* host = native_host(engine);
    if (!host) return true;
    NativeTickContext presented = context;
    presented.decision.decision_floor_ms = decision_floor();
    tick_callback_context_ = presented;
    tick_callback_bar_ = bar;
    callback_context_ = presented.decision;
    current_frame_.emplace(callback_context_, bar.close, NativeCurrentQuoteKind::MarketDecision,
                           callback_context_.coordinate.ordinal, next_timeline_ordinal_ - 1);
    in_callback_ = true;
    callback_phase_ = CallbackPhase::Tick;
    try {
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_tick(bar, presented);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        tick_callback_context_.reset();
        tick_callback_bar_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Input,
                                   context.decision.coordinate.ordinal});
        render_exception(engine, e);
        return false;
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        tick_callback_context_.reset();
        tick_callback_bar_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input,
                                       context.decision.coordinate.ordinal});
            render_exception(engine, e);
        }
        return false;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        tick_callback_context_.reset();
        tick_callback_bar_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input,
                                       context.decision.coordinate.ordinal});
            render_unclassified(engine, "native tick callback exception");
        }
        return false;
    }
    finish_callback(engine, context.decision.coordinate.ordinal);
    tick_callback_context_.reset();
    tick_callback_bar_.reset();
    return !failed();
}

void NativeExecutionConsumer::invoke_callback(BacktestEngine& engine, const Bar& bar,
                                              const NativeCoordinate& coordinate) {
    auto* host = native_host(engine);
    if (!host) return;
    callback_context_.coordinate = coordinate;
    callback_context_.decision_floor_ms = decision_floor_ms_;
    auto input = input_interval_at(bar.timestamp);
    auto script = script_interval_at(bar.timestamp);
    if (input) callback_context_.input_interval = *input;
    if (script) callback_context_.script_interval = *script;
    if (callback_context_.sub_count <= 0) callback_context_.sub_count = 1;
    if (callback_context_.sub_index < 0) callback_context_.sub_index = 0;
    if (callback_context_.sub_bar_open_ms == 0) callback_context_.sub_bar_open_ms = coordinate.open_ms;
    if (callback_context_.script_bar_open_ms == 0) callback_context_.script_bar_open_ms = coordinate.open_ms;
    // The label this script bar is published under, read before the host runs:
    // the selected window's script counts split on it.
    const std::int64_t published_label = callback_context_.script_bar_open_ms;
    // The quote kind and origin are the view's defaults, as they were.
    current_frame_.emplace(callback_context_, bar.close, NativeCurrentQuoteKind::MarketDecision,
                           uint64_t{0}, next_timeline_ordinal_ - 1);
    in_callback_ = true;
    callback_phase_ = CallbackPhase::Bar;
    open_point_epoch();
    MatchBookSpillScope candidate_free(*this, true);
    try {
        const NativeDecisionContext presented = callback_context_;
        // Every calculation routes here; the default recalculation hook
        // forwards to on_native_bar for hosts using the ordinary cadence.
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_recalculate(bar, presented, NativeCalculationReason::BarClose,
                                    nullptr);
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback,
                                       coordinate.ordinal});
            render_exception(engine, e);
        }
        return;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback,
                                       coordinate.ordinal});
            render_unclassified(engine, "native callback exception");
        }
        return;
    }
    ++engine.diag_script_bars_processed_;
    count_selected_script(published_label);
    calculation_margin_check(engine, coordinate, bar.close);
    // L9: the third risk evaluation point is the script bar's own close
    // calculation, inside this still-open frame, so a breach that first
    // exists at the close blocks the openings of that same calculation
    // instead of the next bar's. Not entered at all without declared limits.
    if (risk_limits() != nullptr && !failed()) {
        NativeCurrentPointView close_point;
        close_point.decision = callback_context_;
        close_point.price = bar.close;
        risk_evaluate(engine, close_point, CallbackPhase::Bar, /*owns_frame=*/false);
    }
    finish_callback(engine, coordinate.ordinal);
    // The closing pass shares the calculation's print. Without a pass
    // there is no matcher to finish any synchronous fills.
    if (spec_ptr()->close_execution != NativeCloseExecution::AfterCalculation)
        finish_fill_print(engine);
    settle_point_margin(engine, margin_close(coordinate, bar.close));
}

// Session-day facts (the kernel session-day integration). A generic reading of the run's own
// calendar, with no platform rule in it: the in-session test and the session
// day are native_calendar's (in_session, session_day_ordinal), asked of the
// script bar's label and of its neighbours. A neighbour is the bar the run
// HOLDS on that side when it holds one -- the pumped batch input or stream
// warmup -- because the input, not the schedule, says where a trading day
// actually stopped (an early close the session string does not declare, a
// holiday). With nothing held, the neighbour is the calendar's previous or
// next eligible input slot, except at the run's own edges: its first bar opens
// its session day, and a batch's final bar closes it because batch input is
// complete. A stream reads on. Clipped chart cells can share a day edge.
void NativeExecutionConsumer::present_session_day(NativeDecisionContext& context,
                                                  int64_t label) const {
    context.in_session = false;
    context.opens_session_day = false;
    context.closes_session_day = false;
    context.closes_session_day_open_ended = false;
    if (script_tf_.is_calendar()) {
        // A D/W/M bar holds whole session days: it is each one's first and
        // last bar at once, whatever time of day its label reads.
        context.in_session = true;
        context.opens_session_day = true;
        context.closes_session_day = true;
        context.closes_session_day_open_ended = true;
        return;
    }
    // A bar reads at its label, or at its interval's first eligible instant
    // when that is later (an hourly interval can reopen at 13:30 while its grid
    // label is 13:00); a FeedTolerant label past that instant is the bar's own
    // open, so the instants before it are not the bar's (lane K-SESSION F1).
    //
    // The UTC calendar fast path and the certified zoned-calendar lookup: on a certified cycle
    // (native_calendar::cycle_certificate) every lookup of every instant is
    // the cycle's own day, no other day holds any of them, and the
    // calendar's answers there do not depend on the order they are asked in.
    // An instant in one of the day's spans then reads in session on the
    // day's ordinal: its interval, when the calendar has one, is the day's
    // bucket holding it, whose first eligible instant is on that day, in
    // session. An instant whose bucket meets no span reads out of session:
    // its interval's first eligible instant, or the instant itself, is in no
    // span. Neither resolves anything (certified_point). A UTC or fixed
    // offset certifies every cycle; a TZif zone, every cycle whose
    // neighbourhood has only small transitions, far apart, none a backward
    // move that keeps the daylight-saving flag. Every other instant (among
    // them a bucket that reaches a span from outside one: whether the
    // calendar has its interval at all turns on finding the next input
    // slot), the walk and the scheduled close below make the calls they
    // always made, in the same order, and a certificate refused asks the
    // calendar nothing. The memo may then hold other days than it did at the
    // base, because certified cycles skip lookups; that moves no answer. A
    // day resolves the same whenever it is resolved, except where a civil
    // time falls in a backward move that keeps the flag, and there glibc's
    // mktime starts from its last answer's offset: every certified cycle
    // keeps such a move 22 days away, and before one is reached the run has
    // made the base's own calls for weeks, so the offset it starts from is
    // the base's.
    std::optional<native_calendar::NativeInterval> slot;
    bool slot_resolved = false;
    const auto resolve_slot = [&] {
        if (slot_resolved) return;
        slot = native_calendar::interval_containing(
            calendar_, script_tf_, input_tf_, label, calendar_memo_);
        slot_resolved = true;
    };
    SessionPoint here;
    const CertifiedCycle* cycle = certified_cycle_of(label);
    if (!cycle || !certified_point(*cycle, label, here)) {
        resolve_slot();
        here = session_point(slot ? std::max(label, slot->eligible_open_ms) : label);
    }
    if (!here.in_session) return;
    context.in_session = true;
    const auto edges = native_calendar::clipped_day_edges(calendar_, script_tf_, label, calendar_memo_);
    const auto same_day = [&](int64_t other) {
        SessionPoint there;
        const CertifiedCycle* other_cycle = certified_cycle_of(other);
        if (!other_cycle || !certified_point(*other_cycle, other, there))
            there = eligible_session_point(other);
        return there.in_session && there.ordinal && here.ordinal
            && *there.ordinal == *here.ordinal;
    };
    // The bucket this bar's inputs went into, when any have: its first and
    // last input indices place it in the run. A stream whose warmup ended
    // inside a script bar seals that bar in realtime, and it is still the
    // run's first; a print's forming bar has one once a slot has closed.
    const bool has_bucket = script_.has_data && script_.key == label;
    const bool held = has_bucket && pump_bars_ != nullptr;

    std::optional<int64_t> before;
    const bool run_start = has_bucket && script_.first_index <= 0;
    if (held && !run_start) {
        before = pumped_last_index_ == script_.first_index - 1
            ? std::optional<int64_t>(pumped_last_label_)
            : pumped_script_label(script_.first_index - 1);
    }
    if (!run_start && !before) resolve_slot();
    if (!run_start && !before && slot) {
        // A previous eligible input slot ON THIS session day suffices to
        // establish that this bar does not open it. If none exists, the
        // predecessor is on another day (or absent). Walk this day's spans
        // backwards, skipping any declared closed window, then resolve the
        // slot at the last eligible instant before this script interval.
        const int64_t here_ms = slot->eligible_open_ms;
        if (!session_day_memo_ || !session_day_memo_->holds(here_ms)) {
            session_day_memo_ = native_calendar::session_day_at(
                calendar_, here_ms, calendar_memo_);
        }
        if (session_day_memo_) {
            for (auto it = session_day_memo_->spans.rbegin();
                 it != session_day_memo_->spans.rend(); ++it) {
                if (it->first >= here_ms) continue;
                const int64_t end = std::min(here_ms, it->second);
                if (end <= it->first) continue;
                const int64_t instant = end - 1;
                const auto previous = native_calendar::interval_containing(
                    calendar_, input_tf_, instant, calendar_memo_);
                if (previous && previous->eligible_open_ms < here_ms)
                    before = previous->eligible_open_ms;
                break;
            }
        }
    }
    context.opens_session_day = run_start || !before || !same_day(*before) || edges.opens;

    std::optional<int64_t> after;
    bool run_end = false;
    if (held) {
        if (script_.last_index + 1 < pump_n_) {
            after = pumped_script_label(script_.last_index + 1);
        } else {
            const auto* running = std::get_if<NativeRunning>(&state_);
            run_end = running && running->phase == NativeRunPhase::Batch;
        }
        pumped_last_index_ = script_.last_index;
        pumped_last_label_ = label;
    }
    if (after) {
        context.closes_session_day = !same_day(*after) || edges.closes;
        context.closes_session_day_open_ended = context.closes_session_day;
    } else {
        // Nothing held after the bar: the calendar's next eligible input
        // slot, which jumps across a declared break without ending the day.
        resolve_slot();
        const bool scheduled = (slot && !same_day(slot->next_input_open_ms)) || edges.closes;
        context.closes_session_day = run_end || scheduled;
        context.closes_session_day_open_ended = scheduled;
    }
}

// Out of line, so the neighbour reading present_session_day inlines stays the
// certified cycle's point alone.
[[gnu::noinline]] NativeExecutionConsumer::SessionPoint
NativeExecutionConsumer::eligible_session_point(int64_t ms) const {
    const auto slot = native_calendar::interval_containing(
        calendar_, script_tf_, input_tf_, ms, calendar_memo_);
    return session_point(slot ? std::max(ms, slot->eligible_open_ms) : ms);
}

// The entry holding `ms` among the last few, else a new one: its certified
// cycle, or, when the calendar certifies none there (nothing is resolved for
// it then), the day from `ms` on, read the exact way. present_session_day
// returns before asking for a calendar script timeframe, so the calendar
// either has no interval for an instant (a timeframe is not valid: the instant
// is read at itself) or keys it to its day's fixed bucket, which is what
// certified_point mirrors. A throw: nullptr, the exact path.
[[gnu::noinline]] const NativeExecutionConsumer::CertifiedCycle*
NativeExecutionConsumer::certify_cycle(int64_t ms) const {
    for (std::size_t i = 0; i < certified_cycles_.size(); ++i) {
        const CertifiedCycle& cycle = certified_cycles_[i];
        if (cycle.origin_ms <= ms && ms < cycle.next_origin_ms) {
            certified_cycle_last_ = i;
            return cycle.certified ? &cycle : nullptr;
        }
    }
    try {
        const std::size_t day_span_bound = native_calendar::session_day_span_bound(calendar_);
        for (CertifiedCycle& slot : certified_cycles_) slot.spans.reserve(day_span_bound);
        auto certificate = native_calendar::cycle_certificate(calendar_, ms, calendar_memo_);
        CertifiedCycle& kept = certified_cycles_[certified_cycle_next_];
        kept.certified = false;  // a half-written entry is read the exact way
        if (certificate) {
            kept.spans.assign(certificate->spans.begin(), certificate->spans.end());
            kept.ordinal = certificate->ordinal;
            kept.bucket_ms = native_calendar::fixed_bucket_ms(script_tf_);
            kept.stamp_lead_ms = certificate->stamp_lead_ms;
            kept.origin_ms = certificate->origin_ms;
            kept.next_origin_ms = certificate->next_origin_ms;
            kept.certified = true;
        } else {
            kept.origin_ms = ms;
            kept.next_origin_ms = ms <= std::numeric_limits<int64_t>::max() - kMsPerDay
                ? ms + kMsPerDay : std::numeric_limits<int64_t>::max();
        }
        certified_cycle_last_ = certified_cycle_next_;
        certified_cycle_next_ = (certified_cycle_next_ + 1) % certified_cycles_.size();
        return kept.certified ? &kept : nullptr;
    } catch (...) {
        return nullptr;
    }
}

// Whether the script interval holding the out-of-session instant `ms` meets
// a span of its certified trading cycle. The caller resolves the next stamp
// day exactly. Invalid and overflowing fixed buckets meet no span.
bool NativeExecutionConsumer::certified_interval_meets_span(const CertifiedCycle& cycle,
                                                            int64_t ms) const {
    const int64_t bucket = cycle.bucket_ms;
    if (bucket <= 0 || !input_tf_.valid()) return false;
    const int64_t stamp = cycle.origin_ms - cycle.stamp_lead_ms;
    const int64_t open = stamp + ((ms - stamp) / bucket) * bucket;
    if (open > std::numeric_limits<int64_t>::max() - bucket) return false;
    const int64_t end = cycle.stamp_lead_ms == 0 ? open + bucket
        : std::min(open + bucket, cycle.next_origin_ms - cycle.stamp_lead_ms);
    for (const auto& span : cycle.spans)
        if (std::max(open, span.first) < std::min(end, span.second)) return true;
    return false;
}

// (in session, session-day ordinal) of one instant, through the memo of the
// session day last read: consecutive bars share a day, so a day is resolved
// once. A day the calendar cannot key is no session at all, exactly as
// native_calendar::in_session answers it.
NativeExecutionConsumer::SessionPoint NativeExecutionConsumer::session_point_resolved(
        int64_t ms) const {
    SessionPoint point;
    try {
        if (!session_day_memo_ || !session_day_memo_->holds(ms)) {
            auto day = native_calendar::session_day_at(calendar_, ms, calendar_memo_);
            if (!day) {
                point = {};
            } else if (!day->holds(ms)) {
                point = {day->in_session_at(ms), day->ordinal};
            } else {
                session_day_memo_ = std::move(day);
                point = {session_day_memo_->in_session_at(ms), session_day_memo_->ordinal};
            }
        } else {
            point = {session_day_memo_->in_session_at(ms), session_day_memo_->ordinal};
        }
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::length_error& error) {
        throw coded<std::length_error>(RunFailureCode::out_of_memory, {}, error);
    } catch (const std::system_error& error) {
        if (error.code() == std::errc::not_enough_memory
            || error.code() == std::errc::resource_unavailable_try_again) {
            throw coded<std::system_error>(RunFailureCode::out_of_memory, {}, error);
        }
        return {};
    } catch (...) {
        // Not held: the next ask resolves it again, as every ask used to.
        return {};
    }
    auto& entry = session_points_[session_point_next_];
    entry.held = true;
    entry.ms = ms;
    entry.point = point;
    session_point_next_ ^= 1;
    return point;
}

// The script bar an input of the pumped array belongs to, labelled exactly as
// consume_confirmed_input keys it: the script interval of the input's own slot.
std::optional<int64_t> NativeExecutionConsumer::pumped_script_label(int index) const {
    if (pump_bars_ == nullptr || index < 0 || index >= pump_n_) return std::nullopt;
    const auto input = input_interval_at(pump_bars_[index].timestamp);
    if (!input) return std::nullopt;
    const auto script = script_interval_at(input->open_ms);
    if (!script) return std::nullopt;
    return script->open_ms;
}

void NativeExecutionConsumer::deliver_bar_open_checks(
        BacktestEngine& engine, const Bar& bar, const NativeDriverPoint& point,
        double price, bool clear_margin_path) {
    invoke_bar_open_callback(engine, bar, point);
    if (failed()) return;
    if (clear_margin_path) has_margin_path_ = false;
    maintain_margin_liquidation(engine, make_cursor(point, 0.0), point.coordinate.path_phase,
                                price, NativeMarginCheckKind::BarOpen);
    if (failed()) return;
    // L9: the script bar's own open is one of the two risk evaluation
    // points. Not entered at all for a run that declares no limits.
    if (risk_limits() != nullptr) {
        risk_evaluate(engine, point_frame_view(point), CallbackPhase::PreOpen);
        if (failed()) return;
    }
}

void NativeExecutionConsumer::deliver_confirmed_script(BacktestEngine& engine, const Bar& bar,
                                                       const NativeCoordinate& base) {
    const auto* spec = spec_ptr();
    calculating_bar_ = bar;
    calculating_bar_has_ = true;
    const bool high_first = path_uses_high_first(
        bar, spec ? spec->path_order : NativePathOrder::Auto);
    // L4 publishes this script bar's modeled waypoints so the margin model can
    // measure a breach against the adverse price the path still reaches.
    margin_path_bar_ = bar;
    margin_path_high_first_ = high_first;
    has_margin_path_ = margin_model() != nullptr;
    callback_context_ = NativeDecisionContext{};
    callback_context_.sub_index = 0;
    callback_context_.sub_count = 1;
    callback_context_.is_terminal_sub_bar = true;
    callback_context_.sub_bar_open_ms = base.open_ms;
    callback_context_.script_bar_open_ms = base.open_ms;
    driver_statistics_.sub_bars_per_script_bar = 1;
    driver_statistics_.samples_per_sub_bar = 0;
    callback_context_.driver_statistics = driver_statistics_;
    present_session_day(callback_context_, base.open_ms);
    auto* const stretches = fill_stretches(host_state_);
    const auto reached = [&](const NativeDriverPoint& point) {
        raise_floor(point.coordinate.effective_time_ms);
        if (failed()) return;
        // A margin call found here is older than what the decision sends.
        // The last stretch leaves it to the closing calculation.
        if (point.coordinate.path_phase != NativePathPhase::Close)
            queue_waiting_margin(engine, point.coordinate);
        if (failed()) return;
        if (stretches && stretches->last) {
            // The last receipt identifies the completed set, never the
            // decision price. Consume it before entering the host. The
            // last stretch has the closing calculation instead.
            const auto cause = std::move(*stretches->last);
            stretches->last.reset();
            if (point.coordinate.path_phase != NativePathPhase::Close && claim_recalculation()) {
                enter_point_frame(engine, point_frame_view(point), CallbackPhase::Applied);
                invoke_recalculation(engine, bar, NativeCalculationReason::OrderFill, &cause);
            }
        }
        recalculate_at_point(engine, bar, point);
        // What traded inside the decision was seen there.
        if (stretches) stretches->last.reset();
    };
    auto emit_discrete = [&](double price, int64_t time, NativePriceProvenance provenance,
                             NativePathPhase phase, bool matching) {
        NativeDriverPoint point;
        point.coordinate = base;
        point.coordinate.ordinal = take_ordinal(engine);
        point.coordinate.effective_time_ms = time;
        point.coordinate.source_price_time_ms = time;
        point.coordinate.provenance = provenance;
        point.coordinate.path_phase = phase;
        point.raw_price = price;
        point.matching = matching;
        record_driver(point);
        if (phase == NativePathPhase::Open) {
            // A discrete point IS its own cursor, so the bar so far is folded
            // before the callbacks that decide at it.
            note_partial_point(base.open_ms, price, 0.0);
            deliver_bar_open_checks(engine, bar, point, price, false);
            if (failed()) return;
        }
        match_point(engine, point);
        if (provenance != NativePriceProvenance::AfterCalculationClose) reached(point);
        else raise_floor(time);
    };
    auto emit_segment = [&](double from, double to, int64_t time, NativePathPhase phase) {
        NativeDriverPoint point;
        point.coordinate = base;
        point.coordinate.ordinal = take_ordinal(engine);
        point.coordinate.effective_time_ms = time;
        point.coordinate.source_price_time_ms = time;
        point.coordinate.provenance = NativePriceProvenance::Confirmed;
        point.coordinate.path_phase = phase;
        point.raw_price = to;
        point.matching = stretches || (spec && spec->exact_waypoint_execution);
        point.excursion = true;
        record_driver(point);
        match_segment(engine, point, from);
        // A segment's destination is only reached once the segment has been
        // consumed, so the bar so far never runs ahead of the cursor.
        note_partial_point(base.open_ms, to, 0.0);
        reached(point);
    };
    const int64_t open_time = script_.first_source_time_ms != 0
        ? script_.first_source_time_ms
        : (script_.first_open_ms != 0 ? script_.first_open_ms : bar.timestamp);
    const int64_t close_time = calculation_time(base);
    emit_discrete(bar.open, open_time, NativePriceProvenance::ModeledOHLCOpen,
                  NativePathPhase::Open, true);
    if (failed()) return;
    double prev = bar.open;
    if (high_first) {
        emit_segment(prev, bar.high, open_time, NativePathPhase::High);
        if (failed()) return;
        prev = bar.high;
        emit_segment(prev, bar.low, open_time, NativePathPhase::Low);
        prev = bar.low;
    } else {
        emit_segment(prev, bar.low, open_time, NativePathPhase::Low);
        if (failed()) return;
        prev = bar.low;
        emit_segment(prev, bar.high, open_time, NativePathPhase::High);
        prev = bar.high;
    }
    if (failed()) return;
    emit_segment(prev, bar.close, close_time, NativePathPhase::Close);
    if (failed()) return;
    // The modeled path is consumed: from the calculation on there is no
    // remaining waypoint for the margin model to measure a breach against.
    has_margin_path_ = false;
    NativeCoordinate calc = base;
    calc.ordinal = take_ordinal(engine);
    calc.effective_time_ms = close_time;
    calc.provenance = NativePriceProvenance::Calculation;
    calc.path_phase = NativePathPhase::None;
    raise_floor(close_time);
    engine.current_bar_ = bar;
    engine.bar_index_ = calc.interval_index;
    engine.current_bar_.timestamp = close_time;
    clear_partial();
    invoke_callback(engine, bar, calc);
    if (failed()) return;
    if (spec && spec->close_execution == NativeCloseExecution::AfterCalculation) {
        queue_waiting_margin(engine, calc);
        if (failed()) return;
        emit_discrete(bar.close, close_time, NativePriceProvenance::AfterCalculationClose,
                      NativePathPhase::Close, true);
        if (failed()) return;
    }
    record_script_report_point(engine, base.open_ms);
    retire_journal();
}

void NativeExecutionConsumer::deliver_intrabar_script(
        BacktestEngine& engine, const Bar& bar, const NativeCoordinate& base) {
    const auto* spec = spec_ptr();
    const auto* lower = spec ? spec->intrabar.lower() : nullptr;
    const auto* synthesized = spec ? spec->intrabar.synthesized_path() : nullptr;
    if (!lower && !synthesized) {
        deliver_confirmed_script(engine, bar, base);
        return;
    }

    // A sampled intrabar path re-evaluates the margin model at each delivered
    // sample of a continuous path (IntrabarSample, below) instead of at the
    // containing bar's remaining waypoints; a one-price distribution path, at
    // its first sample and after fills.
    has_margin_path_ = false;
    // The script bar's sub-bars and one sub-bar's samples, in consumer-owned
    // buffers whose capacity outlives the bar (the reused per-pump storage): a lower-path
    // or magnifier run no longer allocates both once per script bar. Nothing
    // re-enters this delivery -- no host callback can pump an input -- so the
    // buffers are this call's alone.
    auto& sub_bars = intrabar_sub_bars_;
    auto& samples = intrabar_samples_;
    sub_bars.clear();
    samples.clear();
    if (lower) {
        // A D bar's moved label walks the bar's own sub-bars (day_label_origin).
        const int64_t begin = day_label_origin(base.open_ms);
        // The next tradable input can skip closed periods that the feed still has bars for.
        const int64_t end = std::min(script_.interval.next_input_open_ms,
                                     script_.interval.next_period_open_ms);
        // preflight_intrabar_path refused this feed unless its stamps strictly
        // increase (NotStrictlyIncreasing, under either label policy), so the
        // bars of [begin, end) are one contiguous run of it, in feed order:
        // find the first by binary search and walk to the window's end. A
        // scan of the whole feed for every script bar made the run quadratic
        // in its length.
        if (active_bar_views_.lower_path != nullptr) {
            NativeBarView segment{nullptr, 0};
            try {
                segment = active_bar_views_.lower_path->segment(begin, end);
            } catch (const std::bad_alloc&) {
                throw;
            } catch (...) {
                throw coded<std::runtime_error>(RunFailureCode::run_options_rejected,
                                                {{"option", "intrabar_path"}},
                                                "native lower source segment failed");
            }
            if (segment.size > static_cast<std::size_t>(std::numeric_limits<int>::max())
                || (segment.size != 0 && segment.data == nullptr))
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                              "native lower source returned an invalid segment");
            active_bar_views_.lower_segment = segment;
            for (std::size_t i = 0; i < segment.size; ++i) sub_bars.push_back(segment.data + i);
        } else {
            auto candidate = std::lower_bound(
                lower->bars.begin(), lower->bars.end(), begin,
                [](const Bar& bar, int64_t time) { return bar.timestamp < time; });
            for (; candidate != lower->bars.end() && candidate->timestamp < end; ++candidate) {
                sub_bars.push_back(&*candidate);
            }
        }
        // The generic lower-feed path follows the legacy pump's fallback: a
        // script bar with no assigned lower bars walks its own OHLC path.
        if (sub_bars.empty()) {
            deliver_confirmed_script(engine, bar, base);
            return;
        }
    } else {
        // synthesized is intentionally independent of [begin, end): raw
        // caller labels have a zero-width partition but still carry their
        // own complete OHLC path.
        sub_bars.push_back(&bar);
    }

    Bar script_bar = bar;
    script_bar.timestamp = base.open_ms;
    calculating_bar_ = script_bar;
    calculating_bar_has_ = true;
    const int sample_count = lower ? lower->samples : synthesized->samples;
    const auto distribution = lower ? lower->distribution : synthesized->distribution;
    const bool volume_weighted = lower ? lower->volume_weighted : synthesized->volume_weighted;
    const int volume_weighted_min_samples = lower
        ? lower->volume_weighted_min_samples : synthesized->volume_weighted_min_samples;
    const int volume_weighted_max_samples = lower
        ? lower->volume_weighted_max_samples : synthesized->volume_weighted_max_samples;
    double mean_volume = 0.0;
    if (volume_weighted) {
        for (const Bar* sub : sub_bars) mean_volume += sub->volume;
        mean_volume /= static_cast<double>(sub_bars.size());
    }
    callback_context_ = NativeDecisionContext{};
    callback_context_.sub_count = static_cast<int>(sub_bars.size());
    callback_context_.script_bar_open_ms = base.open_ms;
    driver_statistics_.intrabar_path_enabled = true;
    driver_statistics_.sub_bars_per_script_bar = static_cast<int>(sub_bars.size());
    driver_statistics_.samples_per_sub_bar = 0;
    callback_context_.driver_statistics = driver_statistics_;
    present_session_day(callback_context_, base.open_ms);
    const bool direct_sub_bar_corners = lower && sub_bars.size() > 1;
    const bool distribution_samples = synthesized || lower->sample_eligibility
        == IntrabarPath::SampleEligibility::DistributionSamples;
    const bool exact_corners = !distribution_samples && spec->exact_waypoint_execution;

    // A distribution sample matches as an open, even on a later leg. Locate the
    // script turns in the ordered input so its coordinate can carry its real place.
    const bool high_first_script = path_uses_high_first(bar, spec->path_order);
    const std::array<double, 2> turns{high_first_script ? bar.high : bar.low,
                                      high_first_script ? bar.low : bar.high};
    std::array<std::size_t, 2> turn_bars{sub_bars.size(), sub_bars.size()};
    if (distribution_samples) {
        for (std::size_t i = 0; i < turns.size(); ++i) {
            const bool high = (i == 0) == high_first_script;
            const auto at = std::find_if(sub_bars.begin(), sub_bars.end(), [&](const Bar* sub) {
                return (high ? sub->high : sub->low) == turns[i];
            });
            turn_bars[i] = static_cast<std::size_t>(at - sub_bars.begin());
        }
    }

    NativeDriverPoint sub_last_point{};
    for (std::size_t sub_index = 0; sub_index < sub_bars.size(); ++sub_index) {
        const Bar& sub = *sub_bars[sub_index];
        callback_context_.sub_index = static_cast<int>(sub_index);
        callback_context_.is_terminal_sub_bar = sub_index + 1 == sub_bars.size();
        callback_context_.sub_bar_open_ms = sub.timestamp;
        // DistributionSamples and synthesized paths consume the generic
        // sampler from include/pineforge/magnifier.hpp as ordered point
        // decisions. This reproduces the read-only consumption ordering at
        // src/source/pine_scheduler.cpp:806-960 without source policy here.
        // The sampler walks the sub-bar in this run's declared leg order,
        // resolved as the confirmed walk resolves it and handed to it (R5
        // lane D2-A). A configured spec's order is Auto, HighFirst or
        // LowFirst, which path_uses_high_first answers exactly as the
        // thread-local override the sampler used to read did.
        const bool high_first = path_uses_high_first(sub, spec->path_order);
        margin_path_high_first_ = high_first;
        if (!distribution_samples || direct_sub_bar_corners) {
            // A retained lower bar already supplies its four exact turning
            // points. Continuous eligibility traverses those segments directly;
            // likewise, a path containing several retained lower bars has no
            // missing intrabar detail for a synthetic sampler to recover. A
            // bar the direct four-sample path declines -- a leg of zero
            // length, an open at its own low -- keeps its four turning points
            // too, the repeated one included, rather than the general
            // sampler's uniform fill: every sample is a check point of the
            // margin model (IntrabarSample below), so a sample off the bar's
            // own ticks would measure a price the bar never printed there,
            // and a call armed at an open that is also the low is reached by
            // the (zero-length) segment into that low (the TradingView intrabar import).
            // A bar that traded nothing at one price (volume 0, open = high =
            // low = close) is one print, walked once as a discrete point: it
            // has no path, and a request born at it waits for the next point
            // (the TradingView intrabar import: a host marks the script bar's own open
            // and close in its lower path this way).
            double corners[4];
            if (lower && sub.volume == 0.0 && sub.high == sub.open && sub.low == sub.open
                && sub.close == sub.open) {
                samples.assign(1, sub.open);
            } else if (!exact_corners && internal::sample_endpoints4(sub, high_first, corners)) {
                internal::sample_price_path_ordered(sub, high_first, 4,
                                                    MagnifierDistribution::ENDPOINTS, samples);
            } else {
                samples.assign({sub.open, high_first ? sub.high : sub.low,
                                high_first ? sub.low : sub.high, sub.close});
            }
        } else if (volume_weighted) {
            internal::sample_price_path_volume_weighted_ordered(
                sub, high_first, sample_count, mean_volume, volume_weighted_min_samples,
                volume_weighted_max_samples, distribution, samples);
        } else {
            internal::sample_price_path_ordered(sub, high_first, sample_count, distribution,
                                                samples);
        }
        if (samples.empty()) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Input});
            render(engine, "native intrabar path produced no samples");
            return;
        }
        ++driver_statistics_.sub_bars_processed;
        engine.diag_magnifier_sub_bars_processed_ =
            static_cast<std::int64_t>(driver_statistics_.sub_bars_processed);
        driver_statistics_.samples_per_sub_bar = static_cast<int>(samples.size());
        callback_context_.driver_statistics = driver_statistics_;
        // A past sub-bar's turn precedes every sample here; a future one
        // follows all of them. Within this sub-bar use the actual sample
        // indices, even when C repeats an extreme or there are extra quotes.
        std::array<std::size_t, 2> turn_samples{samples.size(), samples.size()};
        bool turns_known = turn_bars[0] <= turn_bars[1] && turn_bars[1] < sub_bars.size();
        auto from = samples.begin();
        for (std::size_t i = 0; turns_known && i < turns.size(); ++i) {
            if (turn_bars[i] < sub_index) {
                turn_samples[i] = 0;
            } else if (turn_bars[i] == sub_index) {
                const auto at = std::find(from, samples.end(), turns[i]);
                turns_known = at != samples.end();
                turn_samples[i] = static_cast<std::size_t>(at - samples.begin());
                if (turns_known) from = at + 1;
            }
        }
        double previous = samples.front();
        for (std::size_t sample_index = 0; sample_index < samples.size(); ++sample_index) {
            const double price = samples[sample_index];
            ++driver_statistics_.sample_ticks_processed;
            ++engine.diag_magnifier_sample_ticks_processed_;
            callback_context_.driver_statistics = driver_statistics_;
            NativeDriverPoint point;
            point.coordinate = base;
            point.coordinate.ordinal = take_ordinal(engine);
            point.coordinate.effective_time_ms = sub.timestamp;
            point.coordinate.source_price_time_ms = sub.timestamp;
            const bool at_open = sub_index == 0 && sample_index == 0;
            if (distribution_samples) {
                const bool at_close = sub_index + 1 == sub_bars.size()
                    && sample_index + 1 == samples.size() && price == bar.close;
                int slot = 5;
                if (at_open) slot = 1;
                else if (at_close) slot = 4;
                else if (turns_known)
                    slot = 1 + (sample_index >= turn_samples[0]) + (sample_index >= turn_samples[1]);
                point.coordinate.distribution_point =
                    static_cast<std::int8_t>(sample_index == 0 ? -slot : slot);
                // A sampled value is a one-price decision bar, not an
                // interpolated leg of its containing OHLC bar. Giving every
                // one its open coordinate makes O=H=L=C=price: a reached
                // resting level fills at the level, while a gap through the
                // level keeps this sample's quote. Its driver ordinal still
                // orders it strictly after the preceding sample.
                point.coordinate.path_phase = NativePathPhase::Open;
                point.coordinate.provenance = NativePriceProvenance::ModeledOHLCOpen;
            } else {
                // A continuous sub-bar has one opening print or four ordered
                // corners. The index still names the corner on a flat leg.
                const NativePathPhase phases[]{NativePathPhase::Open,
                    high_first ? NativePathPhase::High : NativePathPhase::Low,
                    high_first ? NativePathPhase::Low : NativePathPhase::High,
                    NativePathPhase::Close};
                point.coordinate.path_phase = phases[sample_index];
                point.coordinate.provenance = sample_index == 0
                    ? NativePriceProvenance::ModeledOHLCOpen
                    : (sample_index + 1 == samples.size()
                        ? NativePriceProvenance::ModeledOHLCClose
                        : NativePriceProvenance::Confirmed);
            }
            point.raw_price = price;
            point.matching = distribution_samples || sample_index == 0 || exact_corners;
            point.excursion = sample_index != 0;
            record_driver(point);
            // Same rule as the confirmed path: a discrete sample is its own
            // cursor and folds before its callbacks, a segment folds after it
            // has been consumed.
            if (distribution_samples || sample_index == 0) {
                note_partial_point(base.open_ms, price, 0.0);
            }
            if (at_open) {
                deliver_bar_open_checks(engine, script_bar, point, price, true);
                if (failed()) return;
            } else if (!distribution_samples) {
                // No whole-bar waypoint model here, so every later sample of a
                // continuous path is a check point of its own, measured at its
                // price before it is matched: a mark-check liquidation rests at
                // that sample, and the segment into it (or, at a sub-bar's
                // open, the segment out of it) reaches it there. A one-price
                // distribution sample is not offered one: a request armed at a
                // discrete point is matched only at a later point, so a
                // liquidation re-armed at every sample would never be.
                maintain_margin_liquidation(
                    engine, make_cursor(point, 0.0), point.coordinate.path_phase, price,
                    NativeMarginCheckKind::IntrabarSample);
                if (failed()) return;
            }
            bool margin_checked = true;
            if (distribution_samples || sample_index == 0) {
                margin_checked = match_discrete(engine, point, print_margin_check(at_open));
            } else {
                match_segment(engine, point, previous);
                if (!failed()) note_partial_point(base.open_ms, price, 0.0);
            }
            if (failed()) return;
            raise_floor(sub.timestamp);
            recalculate_at_point(engine, script_bar, point);
            if (margin_checked) trade_waiting_margin(engine, point);
            if (failed()) return;
            sub_last_point = point;
            previous = price;
        }
        // CT8/HT3: one hook per completed lower-timeframe sub-bar, after its
        // whole path. A synthesized path has no lower bars of its own — its
        // single "sub-bar" IS the script bar — so it never fires here.
        if (lower) {
            note_partial_point(base.open_ms, previous, sub.volume);
            invoke_sub_bar_callback(engine, sub, sub_last_point);
            if (failed()) return;
        }
    }

    NativeCoordinate calculation = base;
    calculation.ordinal = take_ordinal(engine);
    calculation.effective_time_ms = calculation_time(base);
    calculation.source_price_time_ms = sub_bars.back()->timestamp;
    calculation.provenance = NativePriceProvenance::Calculation;
    calculation.path_phase = NativePathPhase::None;
    callback_context_.sub_index = static_cast<int>(sub_bars.size() - 1);
    callback_context_.is_terminal_sub_bar = true;
    callback_context_.sub_bar_open_ms = sub_bars.back()->timestamp;
    callback_context_.script_bar_open_ms = base.open_ms;
    raise_floor(calculation.effective_time_ms);
    engine.current_bar_ = script_bar;
    engine.bar_index_ = calculation.interval_index;
    engine.current_bar_.timestamp = calculation.effective_time_ms;
    clear_partial();
    invoke_callback(engine, script_bar, calculation);
    if (failed()) return;
    if (spec->close_execution == NativeCloseExecution::AfterCalculation) {
        queue_waiting_margin(engine, calculation);
        if (failed()) return;
        NativeDriverPoint point;
        point.coordinate = calculation;
        point.coordinate.ordinal = take_ordinal(engine);
        point.coordinate.provenance = NativePriceProvenance::AfterCalculationClose;
        point.coordinate.path_phase = NativePathPhase::Close;
        point.raw_price = script_bar.close;
        point.matching = true;
        record_driver(point);
        match_point(engine, point);
        if (failed()) return;
    }
    record_script_report_point(engine, base.open_ms);
    retire_journal();
}

int64_t NativeExecutionConsumer::calculation_time(const NativeCoordinate& base) const noexcept {
    int64_t t = base.last_traded_close_ms;
    if (base.next_period_open_ms > t) t = base.next_period_open_ms;
    if (script_.latest_close_ms > t) t = script_.latest_close_ms;
    return t;
}

// One report point per script calculation, in the order the source scheduler
// uses (pine_strategy_host.cpp): fold the extremes at this calculation's
// close, then append the script bar's own point. The label is the script
// interval's open, not current_bar_.timestamp, which the intrabar walk
// overwrites — that keeps the curve identical with and without a path.
//
// The two halves are not scoped alike. The equity and position extremes are
// a property of the RUN — what it drew down, what it ran up, the most it
// ever held — and not of who records the curve, so the kernel folds them at
// every script calculation whatever the report policy says. Appending the
// point is the recording, and that stays the policy's: a HostRecorded host
// owns its series and gets no point from here. KernelRecordedAtHostMarks is
// the one policy that has handed the mark cadence away, and its fold travels
// with it (mark_script_report_point below) — folding here as well would
// count an instant the marking host never reports, which is a different run
// truth, not a truer one.
//
// The per-bar broker-state hash is a row of that same report, so the policy
// that hands the kernel the report hands it this array too: with the
// recording switch on (set_broker_state_hash_recording, off by default) one
// row follows each point, after the extremes the point just folded, which
// keeps broker_state_hash_len 1:1 with the curve and with
// script_bars_processed. Reporting only — the switch is not continuation
// state and the row is never read back. Under HostRecorded the report is the
// host's; under KernelRecordedAtHostMarks the marking host appends its own
// row, after the continuation snapshot only it can name.
//
// The host excursion and bracket-cause integration: the kernel takes that snapshot for the policy it records, at
// every point and whatever the switch says (NativeStrategyHost::
// broker_state_hash_projection folds it), so the run's final broker_state_hash()
// is the last point's fingerprint -- the last row, when there are rows -- and
// not the continuation of the torn-down run. The row folds this same value.
void NativeExecutionConsumer::record_script_report_point(
        BacktestEngine& engine, int64_t script_open_ms) const {
    const auto* spec = spec_ptr();
    if (!spec) return;
    if (spec->report_policy != NativeReportPolicy::KernelRecordedAtHostMarks)
        engine.update_equity_extremes();
    // Under a policy whose host owns the report cadence nothing is folded
    // here, but a read of the book that failed inside a noexcept fold the host
    // asked for since (a hash it caught the throw of, its own continuation
    // capture) ends the run at this point, as it does under KernelRecorded,
    // rather than completing over it. (The early return keeps its one-line
    // spelling: scripts/check_broker_state_hash_coverage.py pins it.)
    if (spec->report_policy != NativeReportPolicy::KernelRecorded) {
        requests_.rethrow_book_read_failure();
    }
    if (spec->report_policy != NativeReportPolicy::KernelRecorded) return;
    engine.retire_report_sink_hashes();
    engine.record_equity_point(script_open_ms);
    const std::uint64_t execution = continuation_hash();
    // A read of the book that failed inside the noexcept fold is thrown here,
    // before the hash it cut short is latched: the latch keeps the last point
    // it held as valid, never the cut hash.
    requests_.rethrow_book_read_failure();
    engine.last_script_continuation_hash_ = execution;
    engine.last_script_continuation_valid_ = true;
    if (engine.broker_state_hash_recording_) {
        engine.broker_state_hashes_.push_back(engine.broker_state_hash());
    }
}
// The same fold and the same append, at an instant only the host can name
// (NativeReportPolicy::KernelRecordedAtHostMarks). A host whose report
// cadence is its own — a source adapter that publishes a script bar to its
// generated code, re-enters that script on a fill, or advances its source
// history over a bar the script never calculates — marks the point inside
// its own callback, where its broker-state hash and its report rows already
// read the curve. Recording is still the kernel's: the host names when, not
// what. Inert under every other policy, so a host that records its own
// report, or one that asked for the per-calculation cadence, is unaffected.
bool NativeExecutionConsumer::mark_script_report_point(
        BacktestEngine& engine, int64_t script_bar_ts) const {
    const auto* spec = spec_ptr();
    if (!std::holds_alternative<NativeRunning>(state_) || !spec
        || spec->report_policy != NativeReportPolicy::KernelRecordedAtHostMarks) return false;
    record_report_point(engine, script_bar_ts);
    return true;
}

// The fold and the append together, at one instant: the shape a policy whose
// mark cadence is the host's needs, because there the two are never apart.
void NativeExecutionConsumer::record_report_point(
        BacktestEngine& engine, int64_t report_ts) const {
    engine.retire_report_sink_hashes();
    engine.update_equity_extremes();
    engine.record_equity_point(report_ts);
}
// The generic mark-to-market producer both report shapes share. One row per
// open physical lot at `mark_price`, built by the same non-mutating builder a
// full close uses and pinned to the engine's terminal mark descriptor; the
// summed NET row P&L comes back for a caller that re-derives a report figure
// from it. The rows themselves are rebuilt by each reader one at a time, so
// this producer retains no per-lot row or string. Host-owned excursion
// answers are resolved once into bounded numeric scratch for those readers.
//
// Nothing here is a policy: the caller decides when to mark, what to clear
// first and what (if anything) downstream of the rows it re-marks. The
// `preceding_exit_trail_peak` carry is the same one the kernel's own settling
// path folds (engine_execution.cpp), so a mark row and a close row fold the
// identical excursion facts; the member is a run-scoped NaN today, which makes
// the branch inert rather than absent.
double NativeExecutionConsumer::append_open_position_report_rows(
        BacktestEngine& engine, double mark_price, int64_t mark_time_ms,
        int interval_index, double account_fx) const {
    const bool was_long = engine.position_side_ == PositionSide::LONG;
    // O1 R12: begin builds and validates each row in lot order, retaining any
    // host-owned excursion answer before publishing the terminal generation.
    // Report construction rebuilds from those facts without replaying a host
    // callback. The terminal generation keeps its own net of the two sums.
    // A second mark (without an intervening clear) replaces the generation,
    // exactly as clear+append did at both call sites.
    engine.range_end_trades_.begin(mark_price, mark_time_ms, interval_index,
                                   account_fx, was_long, engine.pyramid_entries_.size());
    return engine.range_end_trades_.pnl();
}

bool NativeExecutionConsumer::script_bucket_completions(
        const Bar* bars, std::size_t n, std::vector<unsigned char>& completes,
        std::vector<unsigned char>& boundary_completes) const {
    const auto* spec = spec_ptr();
    if (!spec) return false;
    completes.assign(n, 0U);
    boundary_completes.assign(n, 0U);
    ScriptBucketCursor cursor(*spec, script_period_.source,
                              script_period_.first_ms, script_period_.last_ms);
    for (std::size_t i = 0; i < n; ++i) {
        const auto flags = cursor.next(bars[i]);
        completes[i] = flags.complete;
        boundary_completes[i] = flags.boundary;
    }
    return true;
}

// A position still open when the feed ends is reported as the rows a close at
// the last bar's close would record — the kernel's own use of the producer
// above, once, after the last point of the run. Reporting only: the live book,
// the realized sums, the equity curve and every hash are left exactly as the
// run left them, so enabling this cannot move a fill or a continuation.
// The mark is the raw close rounded to its price tick with no
// slippage: slippage models a market order's fill uncertainty, and this row is
// a mark, not an order. The exit is dated on the script bar's own label.
void NativeExecutionConsumer::record_open_position_report_rows(BacktestEngine& engine) const {
    const auto* spec = spec_ptr();
    if (!spec || spec->report_policy != NativeReportPolicy::KernelRecorded
        || !spec->report_open_position_at_end) return;
    engine.range_end_trades_.clear();
    if (engine.position_side_ == PositionSide::FLAT || engine.pyramid_entries_.empty()) return;
    if (!std::isfinite(engine.current_bar_.close)) return;
    (void)append_open_position_report_rows(
        engine, engine.round_to_mintick(engine.current_bar_.close),
        engine.last_equity_point() ? engine.last_equity_point()->time_ms
                                   : engine.current_bar_.timestamp,
        engine.bar_index_, engine.active_account_currency_fx());
}

void NativeExecutionConsumer::deliver_aggregate_calculation(
        BacktestEngine& engine, const Bar& bar, const NativeCoordinate& base) {
    calculating_bar_ = bar;
    calculating_bar_has_ = true;
    callback_context_ = NativeDecisionContext{};
    callback_context_.sub_index = 0;
    callback_context_.sub_count = 1;
    callback_context_.is_terminal_sub_bar = true;
    callback_context_.sub_bar_open_ms = base.open_ms;
    callback_context_.script_bar_open_ms = base.open_ms;
    present_session_day(callback_context_, base.open_ms);
    const int64_t close_time = calculation_time(base);
    NativeCoordinate calc = base;
    calc.ordinal = take_ordinal(engine);
    calc.effective_time_ms = close_time;
    calc.source_price_time_ms = script_.latest_close_ms;
    calc.provenance = NativePriceProvenance::Calculation;
    calc.path_phase = NativePathPhase::None;
    raise_floor(close_time);
    engine.current_bar_ = bar;
    engine.bar_index_ = calc.interval_index;
    engine.current_bar_.timestamp = close_time;
    clear_partial();
    invoke_callback(engine, bar, calc);
    if (failed()) return;
    const auto* spec = spec_ptr();
    if (spec && spec->close_execution == NativeCloseExecution::AfterCalculation) {
        queue_waiting_margin(engine, calc);
        if (failed()) return;
        NativeDriverPoint point;
        point.coordinate = calc;
        point.coordinate.ordinal = take_ordinal(engine);
        // The last print supplies the price, but the slot may have closed
        // later. Match no earlier than the orders born in the calculation.
        point.coordinate.effective_time_ms = std::max(close_time, decision_floor());
        point.coordinate.provenance = NativePriceProvenance::AfterCalculationClose;
        point.coordinate.path_phase = NativePathPhase::Close;
        point.raw_price = bar.close;
        point.matching = true;
        record_driver(point);
        match_point(engine, point);
        if (failed()) return;
    }
    record_script_report_point(engine, base.open_ms);
    retire_journal();
}

// The lazy seal. A script interval none of its own inputs sealed -- a session
// close clips it short of its nominal end (the last "60" of a 09:30-16:00
// session, every "D" over an intraday input), or the feed has a hole over its
// last slot -- is sealed by the first input of a LATER interval, as
// LazyComplete, before that input contributes anything: the calculation runs
// with the bucket exactly as its own contributing inputs left it. False only
// when that calculation failed.
bool NativeExecutionConsumer::seal_stale_script(BacktestEngine& engine,
                                                std::int64_t script_key) {
    if (!script_.has_data || script_.sealed || script_.key == script_key) return true;
    seal_script(engine, NativeCompletionKind::LazyComplete);
    if (failed()) return false;
    script_ = ScriptBucket{};
    return true;
}

void NativeExecutionConsumer::seal_script(BacktestEngine& engine, NativeCompletionKind kind) {
    if (!script_.has_data || script_.sealed) return;
    // An installed chart partition returns bars beginning inside its input
    // range. A leading bucket whose open precedes that range is not a chart
    // bar and consumes no script index.
    if (script_period_.source && script_.interval.open_ms < script_period_.first_ms) {
        script_.sealed = true;
        script_.has_data = false;
        return;
    }
    NativeCoordinate base;
    base.interval_index = script_.script_index;
    base.input_interval_index = script_.first_index;
    base.open_ms = script_.interval.open_ms;
    base.eligible_open_ms = script_.interval.eligible_open_ms;
    base.last_traded_close_ms = script_.interval.last_traded_close_ms;
    base.next_period_open_ms = script_.interval.next_period_open_ms;
    base.next_input_open_ms = script_.interval.next_input_open_ms;
    base.completion = kind;
    if (script_.modeled_ohlc) {
        if (const auto* spec = spec_ptr(); spec && !spec->intrabar.is_none()) {
            deliver_intrabar_script(engine, script_.agg, base);
        } else {
            deliver_confirmed_script(engine, script_.agg, base);
        }
    } else {
        deliver_aggregate_calculation(engine, script_.agg, base);
    }
    script_.sealed = true;
    script_.has_data = false;
    ++next_script_index_;
}

bool NativeExecutionConsumer::final_script_session_closed() const noexcept {
    // A nominally unfinished bucket can be complete at the calendar's final
    // traded input. Its last contributor reaches the script interval's
    // last-traded close; a feed that merely stops mid-interval does not.
    return script_.has_data && !script_.sealed && last_accepted_input_
        && ((!run_is_stream_ && script_period_.source
             && script_.interval.open_ms >= script_period_.first_ms)
            || (script_.interval.last_traded_close_ms > script_.interval.eligible_open_ms
                && last_accepted_input_->last_traded_close_ms
                    >= script_.interval.last_traded_close_ms));
}

// The selected window's consumption counts (declared with the seal helpers).
// The flag load is all an OFF handle pays. The admission reset in
// admit_selected_generation zeroes the counts per generation and the counts
// getter alone attaches the three identities, so nothing here is copied from a
// planner's expectation: each increment is one primary input or script callback
// that actually completed. The window starts at T, the row or label at or after
// it is window, any before it pre-roll.
void NativeExecutionConsumer::count_selected_input(const Bar& bar) noexcept {
    if (!selected_epoch_.admitted_selected) return;
    pf_selected_window_counts_v1& counts = selected_epoch_.counts;
    ++counts.fed_input_bars;
    if (bar.timestamp < selected_epoch_.admitted_window.start_ms) {
        ++counts.preroll_input_bars;
    } else {
        ++counts.window_input_bars;
        // The selected report's buy-and-hold basis: the first window input's
        // open and the latest window input's close, never a pre-roll price.
        if (!selected_has_window_input_) {
            selected_has_window_input_ = true;
            selected_first_open_ = bar.open;
        }
        selected_last_close_ = bar.close;
    }
}

void NativeExecutionConsumer::count_selected_script(std::int64_t label) noexcept {
    if (!selected_epoch_.admitted_selected) return;
    pf_selected_window_counts_v1& counts = selected_epoch_.counts;
    ++counts.fed_script_bars;
    if (label < selected_epoch_.admitted_window.start_ms) {
        ++counts.preroll_script_bars;
    } else {
        ++counts.window_script_bars;
    }
}

// The accepted pre-roll horizon. A pre-T script bucket is sealed by its own
// last input or by the first input of a later interval; a feed that stops
// short of the interval's end leaves the last one pending, so the source would
// never see its final pre-roll intent (no window row at all), or only after the
// first window input's own work. This seals it once at the accepted T from the
// real aggregate its own inputs left, LazyComplete as the native lazy seal
// does, and resets the bucket: the calculation reads no later input, price,
// fill or order, a natural seal that already ran left nothing to seal here, and
// a second call finds an empty bucket. Only a bucket whose label precedes T is
// completed; a WINDOW bucket that is still incomplete is never forced.
bool NativeExecutionConsumer::complete_selected_preroll_horizon(BacktestEngine& engine) {
    if (!selected_epoch_.admitted_selected || !script_.has_data || script_.sealed) return true;
    if (script_.interval.open_ms >= selected_epoch_.admitted_window.start_ms) return true;
    seal_script(engine, NativeCompletionKind::LazyComplete);
    if (failed()) return false;
    script_ = ScriptBucket{};
    return true;
}

bool NativeExecutionConsumer::contribute_input(
        BacktestEngine& engine, const Bar& bar,
        const native_calendar::NativeInterval& interval,
        int index, InputContribution kind) {
    auto script_interval = script_interval_at(interval.open_ms);
    if (!script_interval) {
        render(engine, "native script interval lookup failed");
        return false;
    }
    const int64_t script_key = script_interval->open_ms;
    if (!seal_stale_script(engine, script_key)) return false;
    // Confirmed bars entered the provider before their input callback.
    // Observed/quiet slots have no input callback; record their accepted
    // OHLCV here, after the preceding script bar has been sealed.
    if (kind != InputContribution::ConfirmedBar
        && engine.runtime_contexts().history_enabled())
        engine.runtime_contexts().append_live(bar);
    const int64_t source_close = (kind == InputContribution::ConfirmedBar)
        ? std::max(interval.last_traded_close_ms, interval.next_period_open_ms)
        : (last_print_time_ms_ != 0 ? last_print_time_ms_ : interval.last_traded_close_ms);
    const int64_t source_open = (kind == InputContribution::ConfirmedBar)
        ? bar.timestamp
        : (kind == InputContribution::ObservedTickSlot
            ? (last_print_time_ms_ != 0 ? last_print_time_ms_ : interval.eligible_open_ms)
            : interval.eligible_open_ms);
    if (!script_.has_data) {
        script_.key = script_key;
        script_.interval = *script_interval;
        script_.agg = bar;
        script_.has_data = true;
        script_.first_open_ms = interval.open_ms;
        script_.first_source_time_ms = source_open;
        script_.latest_close_ms = source_close;
        script_.script_index = next_script_index_;
        script_.first_index = index;
        script_.last_index = index;
        script_.sealed = false;
        script_.modeled_ohlc = (kind == InputContribution::ConfirmedBar);
    } else {
        script_.agg.high = std::max(script_.agg.high, bar.high);
        script_.agg.low = std::min(script_.agg.low, bar.low);
        script_.agg.close = bar.close;
        script_.agg.volume += bar.volume;
        script_.latest_close_ms = std::max(script_.latest_close_ms, source_close);
        script_.last_index = index;
        if (kind != InputContribution::ConfirmedBar) script_.modeled_ohlc = false;
    }
    current_input_open_ = interval.open_ms;
    observed_input_cursor_ = interval.open_ms;
    last_accepted_input_ = interval;
    const auto* spec = spec_ptr();
    // These paths advance the decision floor as they deliver each point.
    // Advancing to input completion first would put a waypoint's birth
    // after later destinations that share its time.
    const bool path_drives_floor = kind == InputContribution::ConfirmedBar
        && spec && (!spec->intrabar.is_none() || spec->exact_waypoint_execution
                    || fill_stretches(host_state_));
    if (!path_drives_floor) {
        raise_floor(native_canonical_input_completion(interval));
    }
    const bool exhausted =
        interval.next_period_open_ms >= script_.interval.next_period_open_ms;
    if (exhausted) {
        seal_script(engine, NativeCompletionKind::Confirmed);
        if (failed()) return false;
        script_ = ScriptBucket{};
    }
    engine.current_bar_ = bar;
    engine.bar_index_ = script_.has_data
        ? script_.script_index : std::max(0, next_script_index_ - 1);
    next_interval_index_ = index + 1;
    if (!failed() && kind != InputContribution::QuietCarried) {
        ++engine.diag_input_bars_processed_;
        count_selected_input(bar);
    }
    return !failed();
}

// ---- declared higher-timeframe series ---------------------------------------
//
// A native subscription reuses the kernel's own higher-timeframe machinery:
// one BacktestEngine::SecurityEvalState per declared series, its aggregator
// built by register_security_eval, its authoritative bars installed through
// the public set_native_security_feed store and routed by
// prepare_native_security_feeds, its buckets stepped by
// feed_security_eval_state. None of that is Pine-shaped: the kernel evaluator
// has no publication modes at all, so the projected and live passes below are
// the same step. The modes the spec declares (lookahead, gaps) are this
// consumer's own delivery rules; TradingView's request.security semantics --
// merge latching, publication gates, Heikin-Ashi, the range-start cut,
// lower-timeframe emulation, the auxiliary chart slice -- are the source
// host's, kept beside the same generic state, and no native run reaches them
// (the spec also refuses a series finer than the input).
//
// Entanglement the host inherits with authoritative bars: the feed store is
// TradingView-calibrated. A "W"/"M" series with no feed of its own is built
// from installed DAILY bars, and an installed feed's stamps become the
// period partition, so a session with no stamp of its own folds into the next
// trade date's bar (src/engine_aux_security.cpp, docs/pages/native-engine.md).

void NativeExecutionConsumer::clear_timeframe_subscriptions(BacktestEngine& engine) {
    subscription_warmup_inputs_ = -1;
    auxiliary_tf_.reset();
    auxiliary_appended_.clear();
    auxiliary_appended_digest_ = 0;
    // A feed THIS consumer installed at an earlier begin is the kernel's to
    // remove. One installed through the engine's own public setter -- the C
    // ABI's strategy_set_native_security_feed writes the same store -- is not:
    // it is pre-run host ingress that survives every later begin unless that
    // begin declares authoritative bars of its own for the same period, which
    // simply replaces it (R3 row 3).
    for (const std::string& tf : subscription_feed_tfs_) {
        for (auto it = engine.native_security_feeds_.begin();
             it != engine.native_security_feeds_.end(); ++it) {
            if (it->tf != tf) continue;
            engine.native_security_feeds_.erase(it); engine.native_security_feeds_changed_ = true;
            break;
        }
    }
    subscription_feed_tfs_.clear();
    if (subscriptions_.empty()) return;
    // Erase exactly the evaluator states this consumer registered, and only
    // while they are still the vector's tail exactly as it registered them.
    // This runs at the next begin BEFORE the host's on_native_run_begin, so a
    // state that callback registers -- even one identical to the kernel's
    // last registration, as a host moving a series from the kernel's drive
    // to its own does -- is never mistaken for the kernel's tail; a host that
    // touched the vector between runs owns every state in it, and the kernel
    // takes none of them away.
    const std::size_t base = subscription_states_base_;
    // An instrument series registered no evaluator state, so the tail holds
    // one state per other series, in declaration order.
    std::size_t registered = 0;
    for (const auto& subscription : subscriptions_) {
        if (!subscription.instrument) ++registered;
    }
    if (engine.security_eval_states_.size() == base + registered) {
        bool registered_by_this_consumer = true;
        std::size_t ordinal = 0;
        for (const auto& subscription : subscriptions_) {
            if (subscription.instrument) continue;
            const auto& state = engine.security_eval_states_[base + ordinal];
            if (state.sec_id != static_cast<int>(base + ordinal)
                || state.tf != subscription.tf_literal) {
                registered_by_this_consumer = false;
                break;
            }
            ++ordinal;
        }
        if (registered_by_this_consumer) {
            engine.security_eval_states_.erase(
                engine.security_eval_states_.begin()
                    + static_cast<std::ptrdiff_t>(base),
                engine.security_eval_states_.end());
        }
    }
    subscription_states_base_ = 0;
    subscriptions_.clear();
    subscription_input_bars_ = nullptr;
    subscription_input_n_ = 0;
    engine.security_input_tf_.clear();
    engine.security_next_input_ms_ = 0;
}

bool NativeExecutionConsumer::begin_timeframe_subscriptions(
        BacktestEngine& engine, const NativeRunSpec& spec,
        const Bar* input_bars, int n_input, bool is_stream) {
    // This wiring runs after the run is Running, so the engine's public feed
    // setter would refuse it as an in-run source mutation. It is the kernel's
    // own registration, not a host ingress, and no host callback runs inside
    // this scope.
    struct WiringScope {
        bool& flag;
        const Bar*& bars;
        int& n;
        ~WiringScope() { flag = false; bars = nullptr; n = 0; }
    } wiring{wiring_subscriptions_, subscription_input_bars_, subscription_input_n_};
    wiring_subscriptions_ = true;
    clear_timeframe_subscriptions(engine);
    if (spec.auxiliary_feed) {
        // The feed is the run's from here on, series or none: a stream may
        // append to it, and those bars are part of the continuation identity.
        try {
            auxiliary_tf_ = native_calendar::parse_timeframe(spec.auxiliary_feed->tf);
        } catch (...) {
            auxiliary_tf_.reset();
        }
        if (!auxiliary_tf_) {
            fail(engine, NativeFailure{NativeFailureCode::Calendar,
                                       NativeFailureOperation::Begin});
            render(engine, "native auxiliary feed parse failed at begin");
            return false;
        }
        auxiliary_appended_digest_ = 1469598103934665603ULL;
    }
    if (spec.subscriptions.empty()) return true;
    auto* host = native_host(engine);
    if (host == nullptr) {
        fail(engine, NativeFailure{NativeFailureCode::Contract,
                                   NativeFailureOperation::Begin});
        render(engine, "native timeframe subscriptions require a native strategy host");
        return false;
    }
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    subscription_input_bars_ = input_bars;
    subscription_input_n_ = n_input;
    // A stream resolves its series over the warmup input exactly as a batch of
    // those same bars does -- including the last one, whose successor a batch
    // does not know either -- and then continues the same aggregators live.
    // This is where that phase change happens: a live input has no successor
    // and no future, so it extends the current bucket and delivers it at
    // completion under both publication modes (Pine's lookahead is a
    // historical-resolution mode; the realtime bar has nothing to look into).
    subscription_warmup_inputs_ = is_stream ? n_input : -1;
    try {
        engine.security_input_tf_ = spec.input_tf;
        engine.security_next_input_ms_ = 0;
        // Evaluator states the host registered for itself keep their sec_ids:
        // this consumer's own states are appended after them, and the base is
        // zero for the whole population that registers none.
        subscription_states_base_ = engine.security_eval_states_.size();
        subscriptions_.reserve(spec.subscriptions.size());
        // Evaluator states registered so far: an instrument series takes none,
        // so the others keep sec_id = base + their own ordinal, which is their
        // index for every spec that declares no instrument series.
        std::size_t registered = 0;
        for (std::size_t i = 0; i < spec.subscriptions.size(); ++i) {
            const auto& declared = spec.subscriptions[i];
            const int sec_id = static_cast<int>(subscription_states_base_ + registered);
            auto parsed = native_calendar::parse_timeframe(declared.tf);
            if (!parsed) {
                fail(engine, NativeFailure{NativeFailureCode::Calendar,
                                           NativeFailureOperation::Begin});
                render(engine, "native timeframe subscription parse failed at begin");
                return false;
            }
            TimeframeSubscription subscription;
            subscription.index = i;
            subscription.sec_id = sec_id;
            subscription.tf = std::move(*parsed);
            subscription.tf_literal = declared.tf;
            subscription.lookahead = declared.lookahead;
            subscription.gaps = declared.gaps;
            if (declared.source == NativeSeriesSource::InstrumentFeed) {
                // Another instrument's own bars: no evaluator, no aggregator,
                // no authoritative feed -- the kernel hands the feed's bars
                // over as they are, by the delivery rule of
                // NativeInstrumentFeed, and guesses no calendar for them.
                std::optional<std::size_t> feed_index;
                for (std::size_t k = 0; k < spec.instrument_feeds.size(); ++k) {
                    const auto& feed = spec.instrument_feeds[k];
                    if (feed.instrument != declared.instrument) continue;
                    const auto feed_tf = native_calendar::parse_timeframe(feed.tf);
                    if (feed_tf && feed_tf->unit() == subscription.tf.unit()
                        && feed_tf->count() == subscription.tf.count()) {
                        feed_index = k;
                        break;
                    }
                }
                if (!feed_index) {
                    fail(engine, NativeFailure{NativeFailureCode::Contract,
                                               NativeFailureOperation::Begin});
                    render(engine,
                           "native timeframe subscription names an undeclared instrument feed");
                    return false;
                }
                subscription.sec_id = -1;
                subscription.instrument = true;
                subscription.instrument_feed = *feed_index;
                subscriptions_.push_back(std::move(subscription));
                continue;
            }
            ++registered;
            subscription.auxiliary = declared.source == NativeSeriesSource::AuxiliaryFeed;
            if (subscription.auxiliary && !spec.auxiliary_feed) {
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Begin});
                render(engine, "native timeframe subscription names an undeclared auxiliary feed");
                return false;
            }
            const bool from_feed = subscription.auxiliary;
            subscriptions_.push_back(std::move(subscription));
            // A series built from the auxiliary feed aggregates the FEED's
            // bars, so its evaluator is registered against the feed's
            // timeframe; every other series keeps the input's.
            if (from_feed) engine.security_input_tf_ = spec.auxiliary_feed->tf;
            engine.register_security_eval(sec_id, declared.tf, spec.input_tf);
            if (from_feed) engine.security_input_tf_ = spec.input_tf;
            if (declared.authoritative_bars.empty()) continue;
            if (!engine.set_native_security_feed(
                    declared.tf, declared.authoritative_bars.data(),
                    static_cast<int>(declared.authoritative_bars.size()))) {
                const std::string reason = engine.last_error().empty()
                    ? std::string("native timeframe subscription feed was refused")
                    : engine.last_error();
                // The setter's own refusal keeps the code it recorded beside
                // its text; the fallback text is an engine invariant.
                RunFailureValue refused = engine.last_error().empty()
                    ? RunFailureValue{RunFailureCode::engine_invariant, nullptr}
                    : run_failure_value_of(engine);
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Begin});
                store_rendered(engine, reason.c_str(), std::move(refused));
                return false;
            }
            // Remembered so the next begin removes this consumer's own feeds
            // and nothing else. Same-period instances install one feed; the
            // spec already refused two conflicting ones.
            if (std::find(subscription_feed_tfs_.begin(), subscription_feed_tfs_.end(),
                          declared.tf) == subscription_feed_tfs_.end()) {
                subscription_feed_tfs_.push_back(declared.tf);
            }
        }
        if (engine.security_eval_states_.size()
                != subscription_states_base_ + registered) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Begin});
            render(engine, "native timeframe subscription registration is inconsistent");
            return false;
        }
        engine.prepare_native_security_feeds(input_bars, n_input);
        for (auto& subscription : subscriptions_) {
            if (!subscription.lookahead || subscription.instrument) continue;
            if (!project_timeframe_subscription(engine, subscription, input_bars, n_input)) {
                return false;
            }
        }
    } catch (const std::bad_alloc&) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Begin});
        render(engine, "native timeframe subscription allocation failed",
               RunFailureCode::out_of_memory);
        return false;
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Unexpected,
                                   NativeFailureOperation::Begin});
        render_exception(engine, e);
        return false;
    } catch (...) {
        fail(engine, NativeFailure{NativeFailureCode::Unexpected,
                                   NativeFailureOperation::Begin});
        render_unclassified(engine, "native timeframe subscription preparation failed");
        return false;
    }
    return true;
}

// The begin-time declaration hook. A host whose series are known only to its
// own run-begin registration names them here, inside on_native_run_begin and
// nowhere else, and the list REPLACES the staged spec's own before the kernel
// registers -- so it is also what the run's continuation identity folds, and
// the staged spec keeps naming exactly what ran. A list this run's input
// timeframe would refuse is refused here, leaving the staged list untouched:
// the same validation configure_native applied, against the running spec's
// own input timeframe. The two refusals are separate answers -- a call made
// anywhere but inside on_native_run_begin judged no list at all and says so
// with WrongPhase, where a judged list carries the validation's own first
// error field.
NativeSetupResult NativeExecutionConsumer::declare_timeframe_subscriptions(
        std::vector<NativeTimeframeSubscription> declared) {
    NativeSetupResult result;
    auto* running = std::get_if<NativeRunning>(&state_);
    if (!in_run_begin_ || failed() || running == nullptr) {
        result.validation = {NativeRunSpecError::WrongPhase, NativeRunSpecField::None};
        return result;
    }
    result.validation = native_bar_views_v1::validate_native_timeframe_subscriptions(
        declared, running->spec.input_tf, running->spec.timeframe_undetected,
        running->spec.auxiliary_feed, running->spec.instrument_feeds, bar_views());
    if (!result.validation) return result;
    running->spec.subscriptions = std::move(declared);
    forget_spec_digests();
    result.status = NativeSetupStatus::Applied;
    return result;
}

// The same begin-time hook for the auxiliary feed. The feed REPLACES the
// staged spec's own (nullopt withdraws it) before the kernel registers, so it
// is what the run's continuation identity folds. It is judged with the series
// the staged spec names at that moment: a feed this run's input timeframe
// would refuse, or one that leaves a staged AuxiliaryFeed series without its
// bars or finer than them, is refused and changes nothing. A host that names
// both at begin therefore declares the feed first and the series second.
NativeSetupResult NativeExecutionConsumer::declare_auxiliary_feed(
        std::optional<NativeAuxiliaryFeed> declared) {
    NativeSetupResult result;
    auto* running = std::get_if<NativeRunning>(&state_);
    if (!in_run_begin_ || failed() || running == nullptr) {
        result.validation = {NativeRunSpecError::WrongPhase, NativeRunSpecField::None};
        return result;
    }
    result.validation = native_bar_views_v1::validate_native_timeframe_subscriptions(
        running->spec.subscriptions, running->spec.input_tf,
        running->spec.timeframe_undetected, declared, running->spec.instrument_feeds, bar_views());
    if (!result.validation) return result;
    running->spec.auxiliary_feed = std::move(declared);
    forget_spec_digests();
    result.status = NativeSetupStatus::Applied;
    return result;
}

// A realtime stream learns its finer bars as they complete. They join the
// declared feed behind every bar it already holds and are folded by the very
// routing rule a batch applies: on the next accepted input whose period they
// opened before. A bar that opened before the END of the last accepted
// input's period belonged to that input's slice, and folding it now would
// build a series no batch of the same bars could, so it is refused by name --
// as is every other malformed append -- without failing the host.
NativeAuxiliaryAppendResult NativeExecutionConsumer::append_auxiliary_bars(
        BacktestEngine& engine, const Bar* bars, std::size_t n) {
    // Each `refused` below carries the SAME name the presentation text has
    // always rendered; the text stays exactly where it was.
    const auto refused = [](NativeAuxiliaryAppendError error,
                            std::size_t index = 0) noexcept {
        NativeAuxiliaryAppendResult result;
        result.error = error;
        result.index = index;
        return result;
    };
    // The two legality refusals admit_public_stream_input folds into one bool:
    // a host that was ALREADY failed on entry, and a reentrant call, which is
    // the Contract failure this very call latches.
    const bool entered_failed = failed();
    if (!admit_public_stream_input(engine, NativeFailureOperation::Input)) {
        return refused(entered_failed ? NativeAuxiliaryAppendError::HostFailed
                                      : NativeAuxiliaryAppendError::Reentrant);
    }
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Realtime) {
        present_refusal(engine, "native append_auxiliary_bars requires realtime",
                        RunFailureCode::stream_input_rejected);
        return refused(NativeAuxiliaryAppendError::NotRealtime);
    }
    if (!auxiliary_tf_ || !running->spec.auxiliary_feed) {
        present_refusal(engine, "native append_auxiliary_bars requires a declared auxiliary feed",
                        RunFailureCode::stream_input_rejected);
        return refused(NativeAuxiliaryAppendError::NoAuxiliaryFeed);
    }
    NativeAuxiliaryAppendResult applied;
    applied.status = NativeSetupStatus::Applied;
    if (n == 0) return applied;
    if (bars == nullptr) {
        present_refusal(engine, "native auxiliary bar array is invalid",
                        RunFailureCode::stream_input_rejected);
        return refused(NativeAuxiliaryAppendError::InvalidBarArray);
    }
    const std::size_t held = auxiliary_bar_count();
    for (std::size_t i = 0; i < n; ++i) {
        if (!native_bar_structurally_valid(bars[i])) {
            present_refusal(engine, "native auxiliary bar has invalid OHLCV",
                            RunFailureCode::stream_input_rejected);
            return refused(NativeAuxiliaryAppendError::InvalidBar, i);
        }
        const bool ordered = i > 0 ? bars[i].timestamp > bars[i - 1].timestamp
                                   : held == 0
                                       || bars[i].timestamp > auxiliary_bar(held - 1).timestamp;
        if (!ordered) {
            present_refusal(engine, "native auxiliary bars must be strictly increasing",
                            RunFailureCode::stream_input_rejected);
            return refused(NativeAuxiliaryAppendError::UnorderedBars, i);
        }
    }
    if (last_accepted_input_
        && bars[0].timestamp < last_accepted_input_->next_period_open_ms) {
        present_refusal(engine,
            "native auxiliary bar opened inside an input period that was already accepted",
            RunFailureCode::stream_input_rejected);
        return refused(NativeAuxiliaryAppendError::InputPeriodAlreadyAccepted);
    }
    try {
        auxiliary_appended_.insert(auxiliary_appended_.end(), bars, bars + n);
    } catch (const std::bad_alloc&) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Input});
        render(engine, "native auxiliary feed allocation failed", RunFailureCode::out_of_memory);
        return refused(NativeAuxiliaryAppendError::AllocationFailure);
    }
    for (std::size_t i = 0; i < n; ++i) {
        const Bar& bar = bars[i];
        const auto fold = [this](const void* data, std::size_t count) noexcept {
            const auto* values = static_cast<const unsigned char*>(data);
            for (std::size_t at = 0; at < count; ++at) {
                auxiliary_appended_digest_ ^= values[at];
                auxiliary_appended_digest_ *= 1099511628211ULL;
            }
        };
        fold(&bar.open, sizeof bar.open); fold(&bar.high, sizeof bar.high);
        fold(&bar.low, sizeof bar.low); fold(&bar.close, sizeof bar.close);
        fold(&bar.volume, sizeof bar.volume); fold(&bar.timestamp, sizeof bar.timestamp);
    }
    return applied;
}

std::size_t NativeExecutionConsumer::auxiliary_bar_count() const noexcept {
    const auto* spec = spec_ptr();
    const std::size_t declared =
        spec && spec->auxiliary_feed ? spec->auxiliary_feed->bars.size() : 0;
    return declared + auxiliary_appended_.size();
}

const Bar& NativeExecutionConsumer::auxiliary_bar(std::size_t at) const noexcept {
    const auto& declared = spec_ptr()->auxiliary_feed->bars;
    return at < declared.size() ? declared[at] : auxiliary_appended_[at - declared.size()];
}

// Check only the primary input. Auxiliary bars have their own labels and indexes.
bool NativeExecutionConsumer::check_fixed_subscription_input(
        BacktestEngine& engine, int index) {
    const bool indexed = subscription_input_bars_ != nullptr;
    if (!indexed || (index >= 0 && index < subscription_input_n_)) {
        if (!accepted_input_) return true;  // begin-time projection
        const auto& accepted = *accepted_input_;
        const auto stamp = indexed ? subscription_input_bars_[index].timestamp
                                   : accepted.bar.timestamp;
        const auto& interval = accepted.interval;
        // Calendar aliases name the same slot. A provider stamp outside
        // those aliases must match the stamp actually accepted.
        if (accepted.context.input_index == index
            && (stamp == accepted.stamp
                || (native_confirmed_bar_label_admitted(interval, accepted.stamp)
                    && native_confirmed_bar_label_admitted(interval, stamp)))) return true;
    }
    fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Input});
    render(engine, "native timeframe subscription input identity mismatch");
    return false;
}

// The completion callback receives the bucket, the primary index and clock
// instant of its first feed contribution, and the kind of completion.
template <typename Completed>
bool NativeExecutionConsumer::feed_fixed_subscription(
        BacktestEngine& engine, TimeframeSubscription& subscription, int index,
        const Bar* feed_bar, std::int64_t eligible_open_ms,
        std::int64_t horizon_ms, std::int64_t next_feed_ms, Completed&& completed) {
    if (!check_fixed_subscription_input(engine, index)) return false;
    auto& state = engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    auto& clock = state.fixed_clock;
    // A label in a break can name an interval that still has traded time.
    // Use that time on the clock; delivery keeps the accepted primary label.
    const auto feed_stamp = feed_bar && accepted_input_ && feed_bar == &accepted_input_->bar
        ? accepted_input_->stamp : feed_bar ? feed_bar->timestamp : horizon_ms;
    auto observed_ms = feed_stamp;
    if (observed_ms < horizon_ms) {
        observed_ms = std::min(horizon_ms, std::max(observed_ms, eligible_open_ms));
        if (observed_ms < horizon_ms && !calendar_.all_day()
            && !native_calendar::in_session(calendar_, observed_ms, calendar_memo_)) {
            const auto day = native_calendar::session_day_at(calendar_, observed_ms, calendar_memo_);
            const auto stamp = observed_ms;
            observed_ms = horizon_ms;
            if (day) {
                for (const auto& span : day->spans) {
                    if (span.first <= stamp) continue;
                    observed_ms = std::min(horizon_ms, span.first);
                    break;
                }
            }
        }
    }
    if (!clock.cursor_ms) {
        if (!feed_bar || horizon_ms <= observed_ms) return true;
        clock.cursor_ms = observed_ms;
    }
    // Completion only needs to know whether an input is present.
    // The delivery callback supplies the actual primary bar's timestamp.
    const bool has_completion_input =
        feed_bar || accepted_input_ || subscription_input_bars_;

    const auto drain = [&](std::int64_t horizon, bool contributed = false,
                           std::int64_t input_ms = 0,
                           std::int64_t next_ms = 0) {
        while (true) {
            if (!check_fixed_subscription_input(engine, index)) return false;
            auto bucket = engine.next_native_fixed_security_bar(
                state, horizon, input_ms, next_ms);
            if (!bucket) return true;
            const int first_index = subscription.bucket_first_index;
            const auto first_ms = first_index >= 0
                ? subscription.bucket_first_ms : bucket->bar.timestamp;
            // The bar just added reaches this horizon. It closes the bucket it
            // joined and every later row of this drain that no feed bar can
            // join (a session-end sliver); a drain before it only reveals.
            const bool own_close = contributed;
            const auto kind = own_close || !has_completion_input
                ? NativeCompletionKind::Confirmed : NativeCompletionKind::LazyComplete;
            input_ms = next_ms = 0;
            subscription.bucket_first_index = -1;
            subscription.bucket_first_ms = 0;
            state.current_bar = bucket->bar;
            state.current_sub_bar_count = 1;
            ++state.eval_complete_count;
            engine.dispatch_security_eval(state, bucket->bar, true, state.eval_complete_count - 1);
            if (!check_fixed_subscription_input(engine, index)
                || !completed(bucket->bar, first_index, first_ms, kind)) {
                return false;
            }
        }
    };
    if (feed_bar) {
        if (!drain(std::min(observed_ms, horizon_ms))) return false;
        if (observed_ms < horizon_ms) {
            const int before = clock.observed_count;
            Bar observation = *feed_bar;
            observation.timestamp = observed_ms;
            state.aggregator.observe_fixed(clock, observation);
            ++state.feed_count;
            const bool contributed = clock.observed_count > before;
            if (before == 0 && contributed) {
                // FIRST CONTRIBUTING FEED bar: a primary slice can start
                // before this requested period and still contain that bar.
                subscription.bucket_first_index = index;
                subscription.bucket_first_ms = observed_ms;
            }
            // Only a feed bar just observed carries the early-close context:
            // with its accepted successor (0: not known) it says whether it
            // was its session-day's last, as the aggregating step is told
            // through security_next_input_ms_.
            return drain(horizon_ms, contributed, contributed ? observed_ms : 0,
                         contributed ? next_feed_ms : 0) && !failed();
        }
    }
    return drain(horizon_ms) && !failed();
}

// Feed this input's auxiliary slice in order through the same evaluator.
template <typename Completed>
bool NativeExecutionConsumer::feed_auxiliary_slice(
        BacktestEngine& engine, TimeframeSubscription& subscription, int index,
        const native_calendar::NativeInterval& input_interval, Completed&& completed) {
    auto& state =
        engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    const std::string& feed_tf = spec_ptr()->auxiliary_feed->tf;
    const auto input_period_end_ms = input_interval.next_period_open_ms;
    const bool fixed = engine.native_fixed_security_clock(state);
    const auto accepted = fixed ? completion_input_interval(input_interval) : std::nullopt;
    const auto horizon = accepted
        ? std::min(accepted->last_traded_close_ms, accepted->next_period_open_ms) : 0;
    const std::size_t total = auxiliary_bar_count();
    while (subscription.auxiliary_cursor < total) {
        const Bar feed_bar = auxiliary_bar(subscription.auxiliary_cursor);
        if (feed_bar.timestamp >= input_period_end_ms) break;
        const std::size_t at = subscription.auxiliary_cursor++;
        if (fixed) {
            if (!accepted) continue;
            const auto feed_interval = native_calendar::interval_containing(
                calendar_, *auxiliary_tf_, feed_bar.timestamp, calendar_memo_);
            if (!feed_interval) continue;
            auto close = std::min(horizon, std::min(feed_interval->last_traded_close_ms,
                                                  feed_interval->next_period_open_ms));
            if (at + 1 < total && auxiliary_bar(at + 1).timestamp > feed_bar.timestamp)
                close = std::min(close, auxiliary_bar(at + 1).timestamp);
            // The feed bar's own successor, the one the aggregating step
            // below is told: 0 when the feed does not hold it yet.
            if (!feed_fixed_subscription(
                    engine, subscription, index, &feed_bar, feed_interval->eligible_open_ms, close,
                    at + 1 < total ? auxiliary_bar(at + 1).timestamp : 0, completed))
                return false;
            continue;
        }
        if (subscription.bucket_first_index < 0) {
            subscription.bucket_first_index = index;
            subscription.bucket_first_ms = feed_bar.timestamp;
        }
        engine.security_next_input_ms_ =
            at + 1 < total ? auxiliary_bar(at + 1).timestamp : 0;
        const std::int64_t before = state.eval_complete_count;
        engine.feed_security_eval_state(state, feed_bar, feed_tf, !subscription.lookahead);
        engine.security_next_input_ms_ = 0;
        if (state.eval_complete_count <= before) continue;
        const bool boundary = state.aggregator.is_active()
            && state.aggregator.current().timestamp != state.current_bar.timestamp;
        const Bar bucket = state.current_bar;
        const int first_index = subscription.bucket_first_index;
        const std::int64_t first_ms = subscription.bucket_first_ms;
        if (boundary) {
            subscription.bucket_first_index = index;
            subscription.bucket_first_ms = feed_bar.timestamp;
        } else {
            subscription.bucket_first_index = -1;
            subscription.bucket_first_ms = 0;
        }
        if (!completed(bucket, first_index, first_ms,
                       boundary ? NativeCompletionKind::LazyComplete
                                : NativeCompletionKind::Confirmed)) {
            return false;
        }
    }
    if (fixed && accepted)
        return feed_fixed_subscription(engine, subscription, index, nullptr, 0, horizon, 0, completed);
    return !failed();
}

// barmerge.lookahead_on: resolve the whole series over the historical input
// now, so each completed bucket's FINAL values can be delivered at the input
// bar that opened it. This pass IS the subscription's only feed for those
// inputs; the pump is skipped over them, so the substitution/miss diagnostics
// count each bucket exactly once. A stream's historical input is its warmup,
// and the aggregator is left holding whatever bucket the warmup left open --
// the live phase continues that very bucket through the aggregating pump.
bool NativeExecutionConsumer::project_timeframe_subscription(
        BacktestEngine& engine, TimeframeSubscription& subscription,
        const Bar* input_bars, int n_input) {
    if (subscription.auxiliary) {
        // The same projection over the auxiliary feed: each historical input
        // folds its own slice, and a bucket is keyed to the input whose slice
        // held its first contributing feed bar.
        for (int i = 0; i < n_input; ++i) {
            const auto interval = input_interval_at(input_bars[i].timestamp);
            if (!interval) {
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Begin});
                render(engine, "native auxiliary feed projection found an unaligned input");
                return false;
            }
            const auto record = [&subscription](const Bar& bucket, int first_index,
                                                std::int64_t first_ms,
                                                NativeCompletionKind completion) {
                // Native-only empty buckets have no first contributor to
                // project onto. Do not assign them to the preceding input.
                if (first_index < 0) return true;
                subscription.projected_bars.push_back(bucket);
                subscription.projected_first_index.push_back(first_index);
                subscription.projected_first_ms.push_back(first_ms);
                subscription.projected_completion.push_back(completion);
                return true;
            };
            if (!feed_auxiliary_slice(engine, subscription, i,
                                      *interval, record)) {
                return false;
            }
        }
        return !failed();
    }
    auto& state = engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    if (engine.native_fixed_security_clock(state)) {
        const auto record = [&subscription](const Bar& bucket, int first_index,
                                           std::int64_t first_ms, NativeCompletionKind kind) {
            if (first_index < 0) return true;
            subscription.projected_bars.push_back(bucket);
            subscription.projected_first_index.push_back(first_index);
            subscription.projected_first_ms.push_back(first_ms);
            subscription.projected_completion.push_back(kind);
            return true;
        };
        for (int i = 0; i < n_input; ++i) {
            const auto partition = input_interval_at(input_bars[i].timestamp);
            const auto interval = partition ? completion_input_interval(*partition) : std::nullopt;
            if (!interval) continue;
            auto horizon = std::min(interval->last_traded_close_ms, interval->next_period_open_ms);
            const auto next = subscription_next_input_ms(i);
            if (next > input_bars[i].timestamp) horizon = std::min(horizon, next);
            if (!feed_fixed_subscription(engine, subscription, i, &input_bars[i],
                                         interval->eligible_open_ms, horizon, next, record))
                return false;
        }
        return !failed();
    }
    int first_index = -1;
    std::int64_t first_ms = 0;
    for (int i = 0; i < n_input; ++i) {
        if (first_index < 0) {
            first_index = i;
            first_ms = input_bars[i].timestamp;
        }
        engine.security_next_input_ms_ = subscription_next_input_ms(i);
        const std::int64_t before = state.eval_complete_count;
        const Bar pending = state.aggregator.has_pending_partial()
            ? state.aggregator.current() : Bar{};
        engine.feed_security_eval_state(state, input_bars[i], !subscription.lookahead);
        if (state.eval_complete_count <= before) continue;
        // A boundary emission hands back the PREVIOUS bucket and re-seats the
        // aggregator on the one this input opened; an eager completion (count,
        // real end, session close, the period's last input) leaves the
        // completed bucket current.
        const bool boundary = state.aggregator.is_active()
            && state.aggregator.current().timestamp != state.current_bar.timestamp;
        // At most two buckets can finish: the one we held and the one this input opened.
        const bool two_completions = state.eval_complete_count - before == 2;
        Bar earlier = pending;
        if (two_completions && state.native_feed_index >= 0) {
            // Use the same payload as the evaluator without changing its diagnostics.
            const auto label = state.aggregator.bar_label_ms(earlier.timestamp);
            const auto native = state.native_bars_by_label.find(label);
            if (native != state.native_bars_by_label.end()) {
                earlier = native->second;
                earlier.timestamp = pending.timestamp;
            }
        }
        for (int delivery = two_completions ? 0 : 1; delivery < 2; ++delivery) {
            const bool first_of_two = delivery == 0;
            const bool from_this_input = two_completions && !first_of_two;
            subscription.projected_bars.push_back(first_of_two ? earlier : state.current_bar);
            subscription.projected_first_index.push_back(from_this_input ? i : first_index);
            subscription.projected_first_ms.push_back(
                from_this_input ? input_bars[i].timestamp : first_ms);
            subscription.projected_completion.push_back(boundary || first_of_two
                ? NativeCompletionKind::LazyComplete : NativeCompletionKind::Confirmed);
        }
        if (boundary) {
            first_index = i;
            first_ms = input_bars[i].timestamp;
        } else {
            first_index = -1;
            first_ms = 0;
        }
    }
    engine.security_next_input_ms_ = 0;
    // The bucket the projected input left open, published as the aggregating
    // pump's own cursor. Inert for a batch run, where a lookahead_on series
    // never reaches that pump. For a stream it keeps the documented anchor:
    // the delivered context's interval is the span of the bucket's FIRST
    // contributing input bar (native_host.hpp), which for a bucket the warmup
    // opened is a warmup bar, not the first live one that continues it.
    subscription.bucket_first_index = first_index;
    subscription.bucket_first_ms = first_ms;
    return !failed();
}

bool NativeExecutionConsumer::pump_timeframe_subscriptions(
        BacktestEngine& engine, const Bar& bar, int index,
        const native_calendar::NativeInterval& input_interval) {
    // barmerge.gaps_on for one series: the input delivered nothing of its
    // own, so the series has no value on it -- on the pull side
    // (native_series_bar answers nullopt) and on the push side
    // (clear_security, the counterpart of the evaluate_security the step
    // dispatches: a bare host's is the base no-op, a source host's reaches
    // the generated clear_security() of the same sec_id, exactly where the
    // Pine source host's own step clears a gaps_on site). gaps_off leaves
    // the delivered bucket standing, which is every established run.
    const auto clear_if_gapped = [&engine](TimeframeSubscription& subscription) {
        if (subscription.gaps) subscription.latest.reset();
        if (subscription.gaps) engine.clear_security(subscription.sec_id);
    };
    for (auto& subscription : subscriptions_) {
        if (subscription.instrument) {
            if (!pump_instrument_subscription(engine, subscription, bar, input_interval))
                return false;
            continue;
        }
        auto& state =
            engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
        const bool fixed = engine.native_fixed_security_clock(state);
        if (fixed && !check_fixed_subscription_input(engine, index)) return false;
        const auto delivered_at = fixed && accepted_input_ ? accepted_input_->stamp : bar.timestamp;
        bool delivered = false;
        if (subscription.lookahead) {
            while (subscription.projected_cursor < subscription.projected_bars.size()
                   && subscription.projected_first_index[subscription.projected_cursor]
                          == index) {
                if (fixed && !check_fixed_subscription_input(engine, index)) return false;
                const std::size_t at = subscription.projected_cursor++;
                if (!deliver_timeframe_bar(engine, subscription,
                                           subscription.projected_bars[at],
                                           subscription.projected_first_ms[at],
                                           delivered_at,
                                           subscription.projected_completion[at])
                    || (fixed && !check_fixed_subscription_input(engine, index))) {
                    return false;
                }
                delivered = true;
            }
            // Historical inputs are served entirely by that projection. A
            // stream's live inputs are not in it and have no future to be
            // resolved over, so they fall through to the aggregating pump
            // below: the same buckets, delivered when they complete.
            if (subscription_warmup_inputs_ < 0 || index < subscription_warmup_inputs_) {
                if (!delivered) clear_if_gapped(subscription);
                continue;
            }
        }
        if (subscription.auxiliary) {
            // Built from the auxiliary feed: this input's slice of it, bar by
            // bar, each completed bucket delivered on this input. Several may
            // ride on one input (a series finer than the input always does).
            const auto deliver = [&](const Bar& bucket, int, std::int64_t first_ms,
                                     NativeCompletionKind completion) {
                delivered = true;
                return deliver_timeframe_bar(engine, subscription, bucket, first_ms,
                                             fixed ? delivered_at : bar.timestamp, completion);
            };
            if (!feed_auxiliary_slice(engine, subscription, index, input_interval,
                                      deliver)) {
                return false;
            }
            if (!delivered) clear_if_gapped(subscription);
            continue;
        }
        if (fixed) {
            const auto interval = completion_input_interval(input_interval);
            if (interval) {
                auto horizon = std::min(interval->last_traded_close_ms, interval->next_period_open_ms);
                const auto next = subscription_next_input_ms(index);
                if (next > delivered_at) horizon = std::min(horizon, next);
                const auto deliver = [&](const Bar& bucket, int, std::int64_t first_ms,
                                         NativeCompletionKind completion) {
                    delivered = true;
                    return deliver_timeframe_bar(engine, subscription, bucket, first_ms,
                                                 delivered_at, completion);
                };
                if (!feed_fixed_subscription(engine, subscription, index, &bar,
                                             interval->eligible_open_ms, horizon, next, deliver))
                    return false;
            }
            if (!delivered) clear_if_gapped(subscription);
            continue;
        }
        if (subscription.bucket_first_index < 0) {
            subscription.bucket_first_index = index;
            subscription.bucket_first_ms = bar.timestamp;
        }
        engine.security_next_input_ms_ = subscription_next_input_ms(index);
        const std::int64_t before = state.eval_complete_count;
        const Bar pending = state.aggregator.has_pending_partial()
            ? state.aggregator.current() : Bar{};
        engine.feed_security_eval_state(state, bar, !subscription.lookahead);
        engine.security_next_input_ms_ = 0;
        if (state.eval_complete_count <= before) {
            if (!delivered) clear_if_gapped(subscription);
            continue;
        }
        if (state.eval_complete_count - before == 2) {
            Bar earlier = pending;
            if (state.native_feed_index >= 0) {
                const auto label = state.aggregator.bar_label_ms(earlier.timestamp);
                const auto native = state.native_bars_by_label.find(label);
                if (native != state.native_bars_by_label.end()) {
                    earlier = native->second;
                    earlier.timestamp = pending.timestamp;
                }
            }
            if (!deliver_timeframe_bar(engine, subscription, earlier, subscription.bucket_first_ms,
                                       bar.timestamp, NativeCompletionKind::LazyComplete)) {
                return false;
            }
            // The second delivery belongs to the bucket first observed on this input.
            subscription.bucket_first_ms = bar.timestamp;
        }
        const bool boundary = state.aggregator.is_active()
            && state.aggregator.current().timestamp != state.current_bar.timestamp;
        const Bar completed = state.current_bar;
        const std::int64_t first_ms = subscription.bucket_first_ms;
        if (boundary) {
            subscription.bucket_first_index = index;
            subscription.bucket_first_ms = bar.timestamp;
        } else {
            subscription.bucket_first_index = -1;
            subscription.bucket_first_ms = 0;
        }
        if (!deliver_timeframe_bar(engine, subscription, completed, first_ms, bar.timestamp,
                                   boundary ? NativeCompletionKind::LazyComplete
                                            : NativeCompletionKind::Confirmed)) {
            return false;
        }
    }
    return true;
}

// A declared series is a function of the accepted CONFIRMED input, which is
// the whole input a batch of the same bars has. The tick driver's other two
// contributions have no batch counterpart to reproduce: an observed-tick slot
// is finalized after its own matching pass, and a quiet-carried slot is a
// synthesized flat bar a batch feed would simply not contain. Rather than fold
// either into a bucket and silently answer with a series no batch could
// produce, a stream that declares a series takes confirmed bars only.
bool NativeExecutionConsumer::refuse_subscription_tick_input(BacktestEngine& engine) {
    if (subscriptions_.empty()) return false;
    present_refusal(engine,
        "native timeframe subscriptions require confirmed-bar stream input",
        RunFailureCode::stream_input_rejected);
    return true;
}

// FP6. The account converts at the rate of the engine's presented clock.
// Confirmed input moves that clock point by point, exactly as a batch of the
// same bars does, so a confirmed-bar stream under a declared curve IS that
// batch. Tick-driven input does not: an observation hook runs before its
// print has moved the clock, and a partially finalized slot calculates at its
// own OPEN, behind prints it has already matched -- measured on this tree, a
// step at T+30s still converted at the pre-step rate at the T+40s and T+50s
// prints and at the slot's calculation. Rather than convert one run on two
// clocks, a stream that declares a curve takes confirmed bars only.
bool NativeExecutionConsumer::refuse_fx_curve_tick_input(BacktestEngine& engine) {
    if (!staged_fx_curve_) return false;
    present_refusal(engine,
        "a declared native FX curve requires confirmed-bar stream input",
        RunFailureCode::run_mode_unsupported, {{"feature", "stream_fx_curve_input"}});
    return true;
}

bool NativeExecutionConsumer::deliver_timeframe_bar(
        BacktestEngine& engine, TimeframeSubscription& subscription, const Bar& bucket,
        std::int64_t first_contributing_ms, std::int64_t delivered_at_ms,
        NativeCompletionKind completion) {
    // The pull accessor answers with this bucket for the whole callback.
    subscription.latest = bucket;
    if (!native_host(engine)) return true;
    NativeTimeframeBarContext context;
    context.subscription = subscription.index;
    const auto& built_from = subscription.auxiliary && auxiliary_tf_ ? *auxiliary_tf_ : input_tf_;
    const auto& state = engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    const auto period = state.aggregator.late_open_period(first_contributing_ms, engine.daily_stamp_calendar_);
    const auto interval = period
        ? native_calendar::interval_containing(calendar_, subscription.tf, built_from,
            first_contributing_ms, native_calendar::PeriodBounds{period->open, period->close})
        : native_calendar::interval_containing(calendar_, subscription.tf, built_from,
            first_contributing_ms, calendar_memo_);
    if (interval) context.interval = *interval;
    context.completion = completion;
    context.delivered_at_ms = delivered_at_ms;
    return invoke_timeframe_callback(engine, bucket, context);
}

bool NativeExecutionConsumer::invoke_timeframe_callback(
        BacktestEngine& engine, const Bar& bucket, const NativeTimeframeBarContext& context) {
    auto* host = native_host(engine);
    if (host == nullptr) return true;
    in_callback_ = true;
    try {
        detail::MapPairLimitScope map_policy(map_pair_limit_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_timeframe_bar(bucket, context);
    } catch (const std::exception& e) {
        in_callback_ = false;
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input});
            render_exception(engine, e);
        }
        return false;
    } catch (...) {
        in_callback_ = false;
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input});
            render_unclassified(engine, "native timeframe callback exception");
        }
        return false;
    }
    in_callback_ = false;
    return !failed();
}

// One input's deliveries to an InstrumentFeed series (the rule is
// NativeInstrumentFeed's, in native_run_spec.hpp): every bar of the feed not
// yet handed over that is visible at this input -- closed by the input's last
// traded close, or, under lookahead, open by the input's open -- in feed
// order. Both the opens and the closes of a feed strictly increase, so the
// first bar that is not yet visible ends the slice. The bar's interval is the
// feed's own: its open and its close_ms, never a calendar of the run's.
bool NativeExecutionConsumer::pump_instrument_subscription(
        BacktestEngine& engine, TimeframeSubscription& subscription, const Bar& bar,
        const native_calendar::NativeInterval& input_interval) {
    const auto* spec = spec_ptr();
    if (spec == nullptr || subscription.instrument_feed >= spec->instrument_feeds.size()) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Input});
        render(engine, "native instrument series lost its feed");
        return false;
    }
    const auto context = bar_views();
    const auto* slot = context.instrument_feed_count == 0
        ? nullptr : context.instrument_feeds[subscription.instrument_feed];
    const auto feed = native_instrument_feed_view(
        spec->instrument_feeds[subscription.instrument_feed], slot);
    // The input's own calendar interval. A raw label partition presents every
    // input as a zero-length interval (timestamp_partition), which states no
    // close to judge a feed bar against, so the rule reads the interval the
    // run's session, zone and input timeframe give the input's label. It is
    // resolved here without touching the interval cache: the run's other
    // lookups keep answering exactly what they did.
    native_calendar::NativeInterval horizon = input_interval;
    if (uses_raw_label_partition()) {
        if (const auto resolved = native_calendar::interval_containing(
                calendar_, input_tf_, bar.timestamp, calendar_memo_)) {
            horizon = *resolved;
        }
    }
    const std::size_t total = feed.bars.size;
    bool delivered = false;
    while (subscription.instrument_cursor < total) {
        const std::size_t at = subscription.instrument_cursor;
        const bool visible = subscription.lookahead
            ? feed.bars.data[at].timestamp <= horizon.open_ms
            : feed.close_ms[at] <= horizon.last_traded_close_ms;
        if (!visible) break;
        ++subscription.instrument_cursor;
        delivered = true;
        // The pull accessor answers with this bar for the whole callback.
        subscription.latest = feed.bars.data[at];
        NativeTimeframeBarContext context;
        context.subscription = subscription.index;
        context.interval.open_ms = feed.bars.data[at].timestamp;
        context.interval.eligible_open_ms = feed.bars.data[at].timestamp;
        context.interval.last_traded_close_ms = feed.close_ms[at];
        context.interval.next_period_open_ms = feed.close_ms[at];
        context.interval.next_input_open_ms =
            at + 1 < total ? feed.bars.data[at + 1].timestamp : feed.close_ms[at];
        context.completion = NativeCompletionKind::Confirmed;
        context.delivered_at_ms = bar.timestamp;
        if (!invoke_timeframe_callback(engine, feed.bars.data[at], context)) return false;
    }
    // gaps: the subscription contract's rule, on the pull side. An instrument
    // series has no evaluator of the kernel's to clear on the push side; its
    // host reads each bar in the callback above.
    if (!delivered && subscription.gaps) subscription.latest.reset();
    return true;
}

std::optional<Bar> NativeExecutionConsumer::series_bar(std::size_t subscription) const {
    if (subscription >= subscriptions_.size()) return std::nullopt;
    return subscriptions_[subscription].latest;
}

bool NativeExecutionConsumer::consume_confirmed_input(BacktestEngine& engine, const Bar& bar,
                                                      int index, bool last) {
    (void)last;
    processing_input_ = true;
    const auto* running = std::get_if<NativeRunning>(&state_);
    const bool tolerant_realtime = legacy_tolerant_slot_labels() && running
        && running->phase == NativeRunPhase::Realtime;
    std::optional<std::int64_t> calendar_successor;
    if (tolerant_realtime && last_accepted_input_
        && (input_tf_.unit() == native_calendar::TimeframeUnit::Day
            || input_tf_.unit() == native_calendar::TimeframeUnit::Week)) {
        // A calendar-labelled predecessor advances by its declared unit and
        // count, including closed days and UTC-offset changes. Raw partitions
        // do not retain that successor, so resolve it from the accepted label.
        const auto previous = native_calendar::interval_containing(
            calendar_, input_tf_, last_accepted_input_->open_ms, calendar_memo_);
        if (previous
            && native_confirmed_bar_label_admitted(*previous, last_accepted_input_->open_ms)
            && previous->last_traded_close_ms > previous->eligible_open_ms) {
            calendar_successor = previous->next_input_open_ms;
            std::optional<native_calendar::NativeInterval> candidate;
            if (*calendar_successor > last_accepted_input_->open_ms
                && bar.timestamp == *calendar_successor) {
                candidate = native_calendar::interval_containing(
                    calendar_, input_tf_, bar.timestamp, calendar_memo_);
            }
            if (!candidate
                || !native_confirmed_bar_label_admitted(*candidate, bar.timestamp)
                || candidate->open_ms <= previous->open_ms
                || candidate->last_traded_close_ms <= candidate->eligible_open_ms) {
                processing_input_ = false;
                present_refusal(engine,
                    "native confirmed bar timestamp is out of order or off the input grid",
                    RunFailureCode::stream_input_rejected);
                return false;
            }
        }
    }
    if (tolerant_realtime && last_accepted_input_ && !calendar_successor) {
        // Other FeedTolerant provider labels keep the caller's raw grid
        // (ab9714be pine_stream.cpp:167-205). Validate before any driver,
        // digest, aggregation, or callback mutation; a calendar successor
        // never falls back to this grid.
        std::int64_t unit_ms = 0;
        switch (input_tf_.unit()) {
        case native_calendar::TimeframeUnit::Second: unit_ms = 1000; break;
        case native_calendar::TimeframeUnit::Minute: unit_ms = 60'000; break;
        case native_calendar::TimeframeUnit::Day: unit_ms = 86'400'000; break;
        case native_calendar::TimeframeUnit::Week: unit_ms = 604'800'000; break;
        case native_calendar::TimeframeUnit::Month: break;
        }
        const auto count = static_cast<std::int64_t>(input_tf_.count());
        if (!(unit_ms > 0) || !(count > 0)
            || count > std::numeric_limits<std::int64_t>::max() / unit_ms) {
            processing_input_ = false;
            present_refusal(engine, "native confirmed bar timeframe is not a fixed grid",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        const std::int64_t step = count * unit_ms;
        const std::int64_t previous = last_accepted_input_->open_ms;
        if (previous > std::numeric_limits<std::int64_t>::max() - step
            || bar.timestamp > std::numeric_limits<std::int64_t>::max() - step) {
            processing_input_ = false;
            present_refusal(engine, "native confirmed bar timestamp overflows the input grid",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        const std::int64_t expected = previous + step;
        if (bar.timestamp < expected || (bar.timestamp - expected) % step != 0) {
            processing_input_ = false;
            present_refusal(engine,
                "native confirmed bar timestamp is out of order or off the input grid",
                RunFailureCode::stream_input_rejected);
            return false;
        }
        for (std::int64_t missing = expected; missing < bar.timestamp;) {
            if (native_calendar::in_session(calendar_, missing, calendar_memo_)) {
                processing_input_ = false;
                present_refusal(engine, "native stream has an in-session gap",
                                RunFailureCode::stream_input_rejected);
                return false;
            }
            if (missing > std::numeric_limits<std::int64_t>::max() - step) {
                processing_input_ = false;
                present_refusal(engine, "native confirmed bar timestamp overflows the input grid",
                                RunFailureCode::stream_input_rejected);
                return false;
            }
            missing += step;
        }
    }
    auto interval = input_interval_at(bar.timestamp);
    if (!interval) {
        processing_input_ = false;
        present_refusal(engine, "native input is not aligned",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    const bool realtime_labels = running
        && running->phase == NativeRunPhase::Realtime;
    const bool canonical_labels = !legacy_tolerant_slot_labels()
        || realtime_labels;
    if (canonical_labels
        && !native_confirmed_bar_label_admitted(*interval, bar.timestamp)) {
        processing_input_ = false;
        present_refusal(engine, "native confirmed bar timestamp is not a canonical slot label",
                        RunFailureCode::chart_bars_rejected,
                        {{"field", "timestamp"}, {"reason", "not_canonical_slot"}});
        return false;
    }
    if (last_accepted_input_) {
        if (canonical_labels
            && interval->open_ms <= last_accepted_input_->open_ms) {
            processing_input_ = false;
            present_refusal(engine, "native duplicate overlapping input slot",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (canonical_labels && realtime_labels) {
            int64_t expected_label = calendar_successor.value_or(
                last_accepted_input_->next_input_open_ms);
            if (expected_label <= last_accepted_input_->open_ms) {
                int64_t unit_ms = 0;
                switch (input_tf_.unit()) {
                case native_calendar::TimeframeUnit::Second: unit_ms = 1000; break;
                case native_calendar::TimeframeUnit::Minute: unit_ms = 60 * 1000; break;
                case native_calendar::TimeframeUnit::Day: unit_ms = 24 * 60 * 60 * 1000; break;
                case native_calendar::TimeframeUnit::Week:
                    unit_ms = 7 * 24 * 60 * 60 * 1000;
                    break;
                case native_calendar::TimeframeUnit::Month: break;
                }
                const int64_t count = input_tf_.count();
                if (unit_ms <= 0 || count <= 0
                    || unit_ms > std::numeric_limits<int64_t>::max() / count
                    || last_accepted_input_->open_ms
                        > std::numeric_limits<int64_t>::max() - unit_ms * count) {
                    processing_input_ = false;
                    present_refusal(engine, "native confirmed bar timestamp overflows",
                                    RunFailureCode::stream_input_rejected);
                    return false;
                }
                const int64_t step = unit_ms * count;
                expected_label = last_accepted_input_->open_ms + step;
                // A raw label partition has no calendar successor, so its
                // grid steps over the slots the calendar declares closed, as
                // next_input_open_ms skips declared closed time: the night
                // after an RTH 15:45 is skipped to Tue 09:30, while a missing
                // in-session slot is still the gap refused below.
                while (expected_label < bar.timestamp
                       && !native_calendar::in_session(calendar_, expected_label, calendar_memo_)) {
                    if (expected_label > std::numeric_limits<int64_t>::max() - step) {
                        processing_input_ = false;
                        present_refusal(engine, "native confirmed bar timestamp overflows",
                                        RunFailureCode::stream_input_rejected);
                        return false;
                    }
                    expected_label += step;
                }
            }
            // A calendar successor can be spelled at either of its admitted
            // opens. The raw fallback above still requires its exact label.
            const bool clipped_successor = !uses_raw_label_partition()
                && bar.timestamp == interval->open_ms
                && interval->open_ms < interval->eligible_open_ms
                && interval->eligible_open_ms == expected_label;
            if (bar.timestamp != expected_label && !clipped_successor) {
                processing_input_ = false;
                present_refusal(engine, "native stream has an in-session gap",
                                RunFailureCode::stream_input_rejected);
                return false;
            }
        }
    }
    const auto script_interval = script_interval_at(interval->open_ms);
    if (!script_interval) {
        processing_input_ = false;
        present_refusal(engine, "native script interval lookup failed");
        return false;
    }
    NativeInputContext input_context;
    input_context.input_interval = *interval;
    input_context.script_interval = *script_interval;
    input_context.input_index = index;
    input_context.completes_script_interval =
        interval->next_period_open_ms >= script_interval->next_period_open_ms;
    const AcceptedInput accepted{input_context, bar, bar.timestamp, *interval};
    struct AcceptedInputScope {
        NativeExecutionConsumer& consumer;
        const AcceptedInput* previous;
        AcceptedInputScope(NativeExecutionConsumer& value, const AcceptedInput& input)
            : consumer(value), previous(value.accepted_input_) {
            consumer.accepted_input_ = &input;
        }
        ~AcceptedInputScope() { consumer.accepted_input_ = previous; }
    } accepted_scope(*this, accepted);
    // The accepted pre-roll horizon of a selected batch: the first input at or
    // after T finds the last pre-T bucket still pending when its own inputs
    // stopped short of the script interval's end. It is completed here, ahead
    // of this input's callback, bar open and matching work, so the source has
    // produced its last pre-roll intent first. A bucket this very input would
    // continue (the same script key) is never split, and a stream is untouched.
    if (selected_epoch_.admitted_selected && running
        && running->phase == NativeRunPhase::Batch
        && bar.timestamp >= selected_epoch_.admitted_window.start_ms
        && script_.has_data && script_.key != script_interval->open_ms
        && !complete_selected_preroll_horizon(engine)) {
        processing_input_ = false;
        return false;
    }
    if (engine.runtime_contexts().history_enabled()) {
        if (run_is_stream_)
            engine.runtime_contexts().append_live(bar);
        else
            engine.runtime_contexts().accept_batch(static_cast<std::uint64_t>(index) + 1);
    }
    const bool native_fixed = std::any_of(
        engine.security_eval_states_.begin(), engine.security_eval_states_.end(),
        [&engine](const auto& state) { return engine.native_fixed_security_clock(state); });
    // A source callback can itself publish requested bars. A lazy chart seal
    // must therefore precede that callback, as well as the subscription pump,
    // when authoritative completion is active. The incoming close otherwise
    // leaks into the old chart (including when it falls inside this input).
    if (native_fixed && !seal_stale_script(engine, script_interval->open_ms)) {
        processing_input_ = false;
        return false;
    }
    if (!invoke_input_callback(engine, bar, input_context)) {
        processing_input_ = false;
        return false;
    }
    if (!subscriptions_.empty()) {
        // Declared higher-timeframe series are pumped from the accepted-input
        // path, and the pump is ordered against the SCRIPT interval, not the
        // raw input. A script bar this input does not belong to and that its
        // own last input never sealed -- the lazy seal contribute_input would
        // otherwise perform below, AFTER the pump -- is calculated FIRST,
        // reading the series exactly as its own contributing inputs left
        // them. Only then does this input reach the series: the bucket it
        // completes, the boundary it closes, the gapped series it clears, the
        // lookahead bucket it opens, each ahead of this input's own
        // aggregation, matching and calculation point. A bare host therefore
        // never calculates a bar against a bucket that already holds a later
        // input. With no such script bar pending -- always so when the input
        // and script timeframes are equal, where each input seals its own
        // interval -- the seal is a no-op and this is the statement order it
        // always was; a run without subscriptions never enters the branch and
        // keeps its lazy seal inside contribute_input.
        if (!seal_stale_script(engine, script_interval->open_ms)) {
            processing_input_ = false;
            return false;
        }
        if (!pump_timeframe_subscriptions(engine, bar, index, *interval)) {
            processing_input_ = false;
            return false;
        }
    }
    last_accepted_input_ = *interval;
    last_observed_slot_open_ = interval->open_ms;
    last_finalized_input_ = *interval;
    last_price_ = bar.close;
    has_last_price_ = true;
    if (!contribute_input(engine, bar, *interval, index, InputContribution::ConfirmedBar)) {
        processing_input_ = false;
        return false;
    }
    processing_input_ = false;
    return !failed();
}

void NativeExecutionConsumer::pump_batch(BacktestEngine& engine, const Bar* bars, int n) {
    // All synchronous batch entries keep this scope until every callback and
    // replay reader unwinds. Stream warmup uses the live store instead: its
    // caller's borrowed warmup array may disappear at stream_begin's exit.
    if (engine.runtime_contexts().history_enabled()) {
        if (run_is_stream_)
            engine.runtime_contexts().begin_live();
    }
    // Every script bar this pump seals reads the bars around it off this
    // array (present_session_day); the view ends with the call.
    struct PumpView {
        NativeExecutionConsumer& consumer;
        PumpView(NativeExecutionConsumer& owner, const Bar* input, int count) : consumer(owner) {
            consumer.pump_bars_ = input;
            consumer.pump_n_ = count;
            consumer.pumped_last_index_ = -1;
            consumer.subscription_input_bars_ = input;
            consumer.subscription_input_n_ = count;
        }
        ~PumpView() {
            consumer.pump_bars_ = nullptr;
            consumer.pump_n_ = 0;
            consumer.pumped_last_index_ = -1;
            consumer.subscription_input_bars_ = nullptr;
            consumer.subscription_input_n_ = 0;
        }
    } view(*this, bars, n);
    // A batch knows its length, so the two logs it appends to -- the driver
    // log and the command history -- are sized for it instead of regrown by
    // doubling, where every regrowth moves the whole log into a freshly
    // faulted block and unmaps the old one. Capacity is not observable: no
    // hash, readback or event reads it. A reservation the allocator refuses
    // leaves the log growing as it always did.
    //
    // The driver log is reserved exactly, up front, where its length is a
    // fact of the spec: one script bar per input (a Passthrough pairing) and
    // a fixed number of points per script bar -- the four modeled waypoints
    // or a synthesized path's samples, and the after-calculation close --
    // with a small allowance for current executions. Any other driver log (a
    // lower feed, volume-weighted samples, an aggregated script timeframe)
    // and every command history, whose length the host's commands decide, is
    // sized at doubling checkpoints from the rate this batch has shown so
    // far: to its projected end and an eighth, but never beyond
    // kPresizeFactor times what the log already holds, so a burst early in a
    // run cannot reserve address space in proportion to the rest of the
    // batch.
    constexpr std::size_t kPresizeFactor = 16;
    const std::size_t total = n > 0 ? static_cast<std::size_t>(n) : 0;
    const std::size_t driver_base = driver_log_.size();
    const std::size_t history_base = requests_.history().size();
    const auto hint = [](auto&& reserve) {
        try {
            reserve();
        } catch (const std::bad_alloc&) {
        }
    };
    if (const auto* spec = spec_ptr(); spec && total > 0
        && pairing_.pairing == native_calendar::TimeframePairing::Passthrough) {
        std::size_t per_bar = 0;
        if (spec->intrabar.is_none()) {
            per_bar = 4;
        } else if (const auto* synthesized = spec->intrabar.synthesized_path();
                   synthesized && !synthesized->volume_weighted) {
            per_bar = static_cast<std::size_t>(synthesized->samples);
        }
        if (per_bar != 0) {
            if (spec->close_execution == NativeCloseExecution::AfterCalculation) ++per_bar;
            const std::size_t points = per_bar * total;
            hint([&] {
                reserve_driver_log(std::min(driver_base + points + points / 64 + 16,
                                            driver_log_.max_size()));
            });
        }
    }
    // The capacity to give a log after `consumed` inputs, or 0 to leave it.
    const auto presize = [total](std::size_t base, std::size_t size, std::size_t capacity,
                                 std::size_t consumed, std::size_t max_size) -> std::size_t {
        if (size <= base || size > max_size / (2 * kPresizeFactor)) return 0;
        const std::size_t grown = size - base;
        if (grown > std::numeric_limits<std::size_t>::max() / total) return 0;
        const std::size_t projected = size + grown * (total - consumed) / consumed;
        if (projected <= capacity) return 0;
        const std::size_t wanted = std::min(projected + projected / 8, max_size);
        const std::size_t bound = size * kPresizeFactor;
        if (wanted <= bound) return wanted;
        // At the bound, grow only once the log could not absorb another
        // window like the one it has just recorded.
        return size + grown > capacity ? bound : 0;
    };
    std::size_t checkpoint = 64;
    // At each doubling checkpoint of the inputs consumed, size both logs for
    // the rest of the batch at the rate it has shown so far.
    const auto presize_logs = [&](std::size_t consumed_inputs) {
        if (consumed_inputs != checkpoint || checkpoint >= total) return;
        const std::size_t consumed = checkpoint;
        checkpoint *= 2;
        if (const std::size_t points = presize(driver_base, driver_log_.size(),
                                               driver_log_.capacity(), consumed,
                                               driver_log_.max_size())) {
            hint([&] { reserve_driver_log(points); });
        }
        // v19-B: under Window the journal is a window, whose length says
        // nothing about the batch's; only a retained journal is presized.
        if (retention() == NativeEventRetention::Window) return;
        const auto& history = requests_.history();
        if (const std::size_t events = presize(history_base, history.size(),
                                               history.capacity(), consumed,
                                               history.max_size())) {
            hint([&] { requests_.reserve(events); });
        }
    };
    // The pump compares the projected fields before its first input and after
    // its last (v19, lane V19-C). Every boundary in between -- each input's own
    // checks, and every callback and policy hook the inputs drive -- re-reads
    // only the abort flag, the one thing another thread may set; a host that
    // writes a projected field inside the pump fails at its end.
    if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return;
    {
        PumpScope pump(*this);
        for (int i = 0; i < n; ++i) {
            // Between inputs, even a pending aggregate is at a stable boundary:
            // its previous input has finished and no callback is in flight.
            if (!check_sigterm_abort(engine, true)) return;
            if (i != 0 && !check_abort(engine, NativeFailureOperation::Input)) return;
            if (engine.metrics_streaming_.fold) {
                auto& boundary = engine.metrics_streaming_.receipt.stop_boundary;
                boundary.completed_marks = engine.metrics_streaming_.points;
                boundary.input_index = i;
                boundary.kind = metrics::MetricsStopBoundaryKindV1::IntraBar;
            }
            if (!consume_confirmed_input(engine, bars[i], i, i + 1 == n)) {
                if (!failed()) {
                    fail(engine, NativeFailure{NativeFailureCode::Preflight,
                                               NativeFailureOperation::Input});
                }
                return;
            }
            // Q7 bar boundary: consume_confirmed_input has returned with
            // processing_input_ false, cursors/counts advanced, and the whole
            // work this input drove (path, callbacks, close match, report point
            // and journal retirement) finished. A pending aggregate is valid
            // continuation state, with none of its callbacks in flight.
            if (!check_sigterm_abort(engine, true)) return;
            if (!check_abort(engine, NativeFailureOperation::Input)) return;
            presize_logs(static_cast<std::size_t>(i) + 1);
        }
        // stream_begin uses this pump for Warmup too. Its pending bucket must
        // carry into Realtime; only a complete batch ends its input here.
        const auto* running = std::get_if<NativeRunning>(&state_);
        const bool session_closed = final_script_session_closed();
        if (running && running->phase == NativeRunPhase::Batch
            && (session_closed
                || (batch_script_tail_ && script_.has_data && !script_.sealed))) {
            // A host-requested input horizon does not confirm the period's
            // calendar close. Use the same available-input seal as a later
            // interval, without advancing any requested-series aggregator.
            seal_script(engine, session_closed ? NativeCompletionKind::Confirmed
                                               : NativeCompletionKind::LazyComplete);
            if (failed()) return;
            script_ = ScriptBucket{};
        }
        // The accepted pre-roll horizon of a selected batch: with no later
        // input to seal it, the last pending pre-T bucket is completed now,
        // before the terminal capture, once the natural final seal above has
        // had its say. An incomplete window bucket stays unsealed.
        if (running && running->phase == NativeRunPhase::Batch
            && selected_epoch_.admitted_selected
            && !complete_selected_preroll_horizon(engine)) {
            return;
        }
    }
    // The final natural/session seal has also returned. Any unfinished bucket
    // has consumed all supplied inputs and would not calculate in this batch.
    if (!check_sigterm_abort(engine, true)) return;
    (void)check_abort_or_projection(engine, NativeFailureOperation::Input);
}
void NativeExecutionConsumer::run_simple(BacktestEngine& engine, const Bar* bars, int n) {
    const BacktestEngine::ReportSinkCallScope sink_call(engine);
    const EntryExitGuard exit_scope(*this, engine, false);
    std::optional<RuntimeBatchLease> runtime_lease;
    if (refuse_dispatch_reentry()) return;
    const BacktestEngine::MetricsStreamingAttemptV1 metrics_attempt(engine);
    const AttemptScope attempt(*this);
    if (!mint_attempt(engine, exit_scope.nested())) return;
    NativeBeginArgs args{bars, n, {}, {}, false, 4,
        MagnifierDistribution::ENDPOINTS, engine.magnifier_volume_weighted_, 2};
    args.simple_run = true;
    if (!prepare_public_begin(engine, args)) return;
    if (!admit_public_begin(engine, "native run requires configure_native before each run")) return;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    engine.abort_requested_.store(false, std::memory_order_relaxed);
    try {
        if (!preflight_bars(engine, bars, n, false) || !preflight_intrabar_path(engine)) return;
        const int64_t initial = n > 0 ? bars[0].timestamp
                                      : std::numeric_limits<int64_t>::min();
        if (!begin_ready(engine, NativeRunPhase::Batch, initial)) return;
        if (engine.runtime_contexts().history_enabled()) {
            runtime_lease.emplace(bars, static_cast<std::size_t>(n));
            engine.runtime_contexts().bind_batch(*runtime_lease);
        }
        pump_batch(engine, bars, n);
        if (failed()) return;
        record_open_position_report_rows(engine);
        auto* running = std::get_if<NativeRunning>(&state_);
        if (!running) return;
        leave_running();
        state_ = NativeCompleted{std::move(running->spec),
                                 NativeCompletion::BatchComplete};
        verify_closed_rows(engine);
        terminal_success(engine, NativeFailureOperation::Input);
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Input, e);
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
    }
}
void NativeExecutionConsumer::run_tf(BacktestEngine& engine,
                                     const Bar* input_bars, int n_input,
                                     const std::string& input_tf,
                                     const std::string& script_tf,
                                     bool bar_magnifier, int magnifier_samples,
                                     MagnifierDistribution magnifier_dist) {
    const BacktestEngine::ReportSinkCallScope sink_call(engine);
    const EntryExitGuard exit_scope(*this, engine, false);
    std::optional<RuntimeBatchLease> runtime_lease;
    if (refuse_dispatch_reentry()) return;
    const BacktestEngine::MetricsStreamingAttemptV1 metrics_attempt(engine);
    const AttemptScope attempt(*this);
    if (!mint_attempt(engine, exit_scope.nested())) return;
    const NativeBeginArgs args{input_bars, n_input, input_tf, script_tf, bar_magnifier,
        magnifier_samples, magnifier_dist, engine.magnifier_volume_weighted_, 2};
    if (!prepare_public_begin(engine, args)) return;
    if (!admit_public_begin(engine, "native run requires configure_native before each run")) return;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    engine.abort_requested_.store(false, std::memory_order_relaxed);
    try {
        if (!timeframe_args_ok(input_tf, script_tf)) {
            present_refusal(engine, "native timeframe arguments must be empty or match the spec",
                            RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
            return;
        }
        const auto* configured = spec_ptr();
        if ((bar_magnifier || magnifier_samples != 4
             || magnifier_dist != MagnifierDistribution::ENDPOINTS)
            && (!configured || configured->intrabar.is_none())) {
            present_refusal(engine, "native magnifier arguments require an intrabar path",
                            RunFailureCode::run_options_rejected, {{"option", "magnifier"}});
            return;
        }
        if (!preflight_bars(engine, input_bars, n_input, false)
            || !preflight_intrabar_path(engine)) return;
        const int64_t initial = n_input > 0 ? input_bars[0].timestamp
                                            : std::numeric_limits<int64_t>::min();
        if (!begin_ready(engine, NativeRunPhase::Batch, initial)) return;
        if (engine.runtime_contexts().history_enabled()) {
            runtime_lease.emplace(input_bars, static_cast<std::size_t>(n_input));
            engine.runtime_contexts().bind_batch(*runtime_lease);
        }
        pump_batch(engine, input_bars, n_input);
        if (failed()) return;
        record_open_position_report_rows(engine);
        auto* running = std::get_if<NativeRunning>(&state_);
        if (!running) return;
        leave_running();
        state_ = NativeCompleted{std::move(running->spec),
                                 NativeCompletion::BatchComplete};
        verify_closed_rows(engine);
        terminal_success(engine, NativeFailureOperation::Input);
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Input, e);
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
    }
}
void NativeExecutionConsumer::run_rich(BacktestEngine& engine,
                                       const Bar* input_bars, int n_input,
                                       const std::string& input_tf, const std::string& script_tf,
                                       const std::unordered_map<std::string, std::string>& inputs,
                                       const SymInfo& syminfo,
                                       const void* overrides,
                                       bool bar_magnifier, int magnifier_samples,
                                       MagnifierDistribution magnifier_dist) {
    const BacktestEngine::ReportSinkCallScope sink_call(engine);
    const EntryExitGuard exit_scope(*this, engine, false);
    std::optional<RuntimeBatchLease> runtime_lease;
    if (refuse_dispatch_reentry()) return;
    const BacktestEngine::MetricsStreamingAttemptV1 metrics_attempt(engine);
    const AttemptScope attempt(*this);
    if (!mint_attempt(engine, exit_scope.nested())) return;
    NativeBeginArgs args{input_bars, n_input, input_tf, script_tf, bar_magnifier,
        magnifier_samples, magnifier_dist, engine.magnifier_volume_weighted_, 2};
    args.inputs = &inputs;
    args.syminfo = &syminfo;
    args.overrides_opaque = overrides;
    if (!prepare_public_begin(engine, args)) return;
    if (!admit_public_begin(engine, "native run requires configure_native before each run")) return;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    engine.abort_requested_.store(false, std::memory_order_relaxed);
    try {
        if (!timeframe_args_ok(input_tf, script_tf)) {
            present_refusal(engine, "native timeframe arguments must be empty or match the spec",
                            RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
            return;
        }
        if (!preflight_bars(engine, input_bars, n_input, false)
            || !preflight_intrabar_path(engine)) return;
        engine.syminfo_.tick_table = syminfo.tick_table;
        const int64_t initial = n_input > 0 ? input_bars[0].timestamp
                                            : std::numeric_limits<int64_t>::min();
        if (!begin_ready(engine, NativeRunPhase::Batch, initial)) return;
        if (engine.runtime_contexts().history_enabled()) {
            runtime_lease.emplace(input_bars, static_cast<std::size_t>(n_input));
            engine.runtime_contexts().bind_batch(*runtime_lease);
        }
        pump_batch(engine, input_bars, n_input);
        if (failed()) return;
        record_open_position_report_rows(engine);
        auto* running = std::get_if<NativeRunning>(&state_);
        if (!running) return;
        leave_running();
        state_ = NativeCompleted{std::move(running->spec),
                                 NativeCompletion::BatchComplete};
        verify_closed_rows(engine);
        terminal_success(engine, NativeFailureOperation::Input);
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Input, e);
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
    }
}
bool NativeExecutionConsumer::stream_begin(BacktestEngine& engine,
                                           const Bar* warmup_bars, int n_warmup,
                                           const std::string& input_tf,
                                           const std::string& script_tf) {
    const BacktestEngine::ReportSinkCallScope sink_call(engine, true);
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    const BacktestEngine::MetricsStreamingAttemptV1 metrics_attempt(engine);
    const AttemptScope attempt(*this);
    // Sink streams are outside v1; refuse before staging or touching the file.
    if (!mint_attempt(engine, exit_scope.nested())) return false;
    if (engine.report_sink_state_.enabled) {
        render(engine, "report sink does not support streaming", RunFailureCode::run_mode_unsupported,
               {{"feature", "stream_report_sink"}});
        return false;
    }
    if (engine.stream_phase_ == BacktestEngine::StreamPhase::REALTIME) {
        render(engine, "stream is already realtime");
        return false;
    }
    if (const auto* running = std::get_if<NativeRunning>(&state_);
        running && running->phase == NativeRunPhase::Realtime) {
        render(engine, "stream is already realtime");
        return false;
    }
    // Native hosts that already have a strict staged spec can be rejected
    // before the provider is entered.  Source providers deliberately use the
    // legacy-tolerant policy and perform their equivalent borrowed-array check
    // in prepare_native_begin, where the warmup flag is formed.
    if (!failed()) {
        const auto* staged = spec_ptr();
        if (staged && staged->slot_label_policy == NativeSlotLabelPolicy::Canonical
            && !preflight_bars(engine, warmup_bars, n_warmup, true, true)) {
            return false;
        }
    }
    NativeBeginArgs args{warmup_bars, n_warmup, input_tf, script_tf, false, 4,
        MagnifierDistribution::ENDPOINTS, engine.magnifier_volume_weighted_, 2};
    args.is_stream = true;
    args.warmup_n = n_warmup;
    if (!prepare_public_begin(engine, args)) return false;
    if (!admit_public_begin(engine, "native stream_begin requires Ready")) return false;
    if (active_bar_views_.lower_path) {
        present_refusal(engine, "native lower source cannot begin a stream",
                        RunFailureCode::engine_invariant);
        return false;
    }
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    engine.abort_requested_.store(false, std::memory_order_relaxed);
    try {
        if (!timeframe_args_ok(input_tf, script_tf)) {
            present_refusal(engine, "native timeframe arguments must be empty or match the spec",
                            RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
            return false;
        }
        // FP6: a curve the run itself declared (configure_fx_curve) is the
        // stream's FX epoch -- immutable from Ready to the end of the run and
        // named by the continuation identity, so every realtime conversion
        // reads a rate that was fixed before the first warmup bar. The series
        // of the mutable setter ingress stays refused: its owner revalues on a
        // broker clock of its own, which has no realtime route.
        if (staged_fx_curve_ && staged_ingress_fx_) {
            present_refusal(engine,
                "timestamped account-currency FX is not supported by streaming",
                RunFailureCode::run_mode_unsupported, {{"feature", "stream_account_currency_fx"}});
            return false;
        }
        const auto* spec = spec_ptr();
        // An instrument feed is installed whole at begin and has no realtime
        // ingress, so a live input would read a feed that stopped at the
        // warmup: historical runs only.
        if (spec != nullptr && !spec->instrument_feeds.empty()) {
            present_refusal(engine, "native instrument feeds are not supported by streaming",
                            RunFailureCode::run_mode_unsupported,
                            {{"feature", "stream_instrument_feeds"}});
            return false;
        }
        auto parsed = native_calendar::parse_timeframe(spec->input_tf);
        auto script = native_calendar::parse_timeframe(spec->script_tf);
        if (!parsed || !script) {
            present_refusal(engine, "native stream timeframe parse failed");
            return false;
        }
        const auto stream_pair = native_calendar::stream_compatibility(*parsed, *script);
        if (stream_pair.pairing == native_calendar::TimeframePairing::StreamMonthlyInputRefused) {
            present_refusal(engine, "native stream refuses monthly input",
                            RunFailureCode::run_mode_unsupported,
                            {{"feature", "stream_monthly_input"}});
            return false;
        }
        if (n_warmup <= 0 || warmup_bars == nullptr) {
            present_refusal(engine, "native stream warmup requires at least one bar",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!preflight_bars(engine, warmup_bars, n_warmup, true)
            || !preflight_intrabar_path(engine)) return false;
        const auto* preflight_spec = spec_ptr();
        if (preflight_spec && n_warmup > 0
            && (!std::isfinite(warmup_bars[n_warmup - 1].close)
                || warmup_bars[n_warmup - 1].close <= 0.0)
            && native_feed_tolerance_enabled(
                preflight_spec->legacy_tolerance,
                NativeFeedTolerance::WarmupNonNegativeOHLC)) {
            present_refusal(engine, "stream warmup final close must be finite and positive",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!begin_ready(engine, NativeRunPhase::Warmup, warmup_bars[0].timestamp)) return false;
        pump_batch(engine, warmup_bars, n_warmup);
        if (failed()) return false;
        if (auto* running = std::get_if<NativeRunning>(&state_)) {
            running->phase = NativeRunPhase::Realtime;
        }
        engine.stream_phase_ = BacktestEngine::StreamPhase::REALTIME;
        engine.stream_observe_actions_ = true;
        engine.stream_order_actions_.clear();
        engine.stream_action_sequence_ = 0;
        if (!has_last_price_ && n_warmup > 0) {
            last_price_ = warmup_bars[n_warmup - 1].close;
            has_last_price_ = true;
        }
        return true;
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Stream, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Stream);
        return false;
    }
}

bool NativeExecutionConsumer::stream_push_bar(BacktestEngine& engine, const Bar& bar) {
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Input)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        const auto* running = std::get_if<NativeRunning>(&state_);
        if (!running || running->phase != NativeRunPhase::Realtime) {
            present_refusal(engine, "native stream_push_bar requires realtime",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (refuse_mixed_input_mode(engine, InputMode::ConfirmedBars)) return false;
        if (!native_bar_structurally_valid(bar)) {
            present_refusal(engine, "native confirmed bar has invalid OHLCV",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        {
            // One public input is one pump (V19-C): compared at its two ends.
            PumpScope pump(*this);
            if (!consume_confirmed_input(engine, bar, next_interval_index_, false)) return false;
        }
        select_input_mode(InputMode::ConfirmedBars);
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        return !failed();
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Input, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
        return false;
    }
}

void NativeExecutionConsumer::TickVolume::reset(const std::optional<double>& step) noexcept {
    *this = TickVolume{};
    if (!step) return;
    double scale = 1.0;
    for (int places = 0; places <= 22; ++places, scale *= 10.0) {
        if (*step != 1.0 / scale) continue;
        divisor = scale;
        decimal_places = places;
        exact = true;
        return;
    }
}

double NativeExecutionConsumer::TickVolume::decimal_value(int64_t quantity_units) const noexcept {
    if (quantity_units <= (int64_t{1} << 53))
        return static_cast<double>(quantity_units) / divisor;
    uint64_t numerator = static_cast<uint64_t>(quantity_units);
    uint64_t denominator = 1;
    for (int places = 0; places < decimal_places; ++places) denominator *= 5;
    int exponent = -decimal_places;
    while (denominator <= numerator / 2) {
        denominator *= 2;
        ++exponent;
    }
    while (numerator < denominator) {
        numerator *= 2;
        --exponent;
    }
    uint64_t remainder = numerator - denominator;
    uint64_t significand = 1;
    for (int bit = 0; bit < 52; ++bit) {
        remainder *= 2;
        significand *= 2;
        if (remainder >= denominator) {
            remainder -= denominator;
            ++significand;
        }
    }
    const uint64_t complement = denominator - remainder;
    if (remainder > complement || (remainder == complement && (significand & 1)))
        ++significand;
    return std::ldexp(static_cast<double>(significand), exponent - 52);
}

void NativeExecutionConsumer::TickVolume::add(double quantity) noexcept {
    const double next_sum = sum + quantity;
    if (std::isfinite(next_sum)) {
        compensation += sum >= quantity
            ? (sum - next_sum) + quantity : (quantity - next_sum) + sum;
    } else {
        compensation = 0.0;
    }
    sum = next_sum;
    if (!exact) return;
    const double rounded = std::round(quantity * divisor);
    if (!std::isfinite(rounded) || rounded >= std::ldexp(1.0, 63)) {
        exact = false;
        return;
    }
    const int64_t quantity_units = static_cast<int64_t>(rounded);
    if (decimal_value(quantity_units) != quantity
        || quantity_units > std::numeric_limits<int64_t>::max() - units) {
        exact = false;
        return;
    }
    units += quantity_units;
}

double NativeExecutionConsumer::TickVolume::value() const noexcept {
    return exact ? decimal_value(units) : sum + compensation;
}

bool NativeExecutionConsumer::preflight_ticks(BacktestEngine& engine, const TradeTick* ticks, int n) {
    if (n < 0 || (n > 0 && ticks == nullptr)) {
        present_refusal(engine, "native tick array is invalid",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Realtime) {
        present_refusal(engine, "native stream_push_tick requires realtime",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    if (refuse_mixed_input_mode(engine, InputMode::ObservedTicks)) return false;
    if (refuse_subscription_tick_input(engine)) return false;
    if (refuse_fx_curve_tick_input(engine)) return false;
    if (n == 0) return true;
    uint64_t prev_sequence = last_tick_sequence_;
    bool prev_has_sequence = has_tick_sequence_;
    uint64_t ordinals = next_timeline_ordinal_;
    const auto* spec = spec_ptr();
    const auto step = spec ? spec->quantity_grid : std::optional<double>{};
    std::optional<int64_t> volume_slot;
    TickVolume volume = forming_tick_volume_;
    std::optional<int64_t> partial_slot;
    TickVolume partial_volume = partial_tick_volume_;
    if (partial_has_) partial_slot = partial_script_open_ms_;
    if (has_forming_) {
        volume_slot = forming_.timestamp;
    }
    int64_t prev_array_ts = 0;
    bool has_array_prev = false;
    for (int i = 0; i < n; ++i) {
        const TradeTick& tick = ticks[i];
        if (!std::isfinite(tick.price) || tick.price <= 0.0) {
            present_refusal(engine, "native tick price must be finite and positive",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!std::isfinite(tick.quantity) || tick.quantity < 0.0) {
            present_refusal(engine, "native tick quantity must be finite and non-negative",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (has_floor_ && tick.timestamp < decision_floor_ms_) {
            present_refusal(engine, "native tick timestamp is backwards or regresses the decision floor",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (has_array_prev && tick.timestamp < prev_array_ts) {
            present_refusal(engine, "native tick timestamp is backwards or out of order",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        prev_array_ts = tick.timestamp;
        has_array_prev = true;
        if (tick.sequence != 0) {
            if (prev_has_sequence && tick.sequence <= prev_sequence) {
                present_refusal(engine, "native tick sequence must increase",
                                RunFailureCode::stream_input_rejected);
                return false;
            }
            prev_sequence = tick.sequence;
            prev_has_sequence = true;
        }
        auto interval = native_calendar::interval_containing(calendar_, input_tf_, tick.timestamp, calendar_memo_);
        if (!interval) {
            present_refusal(engine, "native tick is not aligned",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        const bool in_forming = has_forming_ && forming_.timestamp == interval->open_ms;
        if (last_finalized_input_ && interval->open_ms <= last_finalized_input_->open_ms
            && !in_forming) {
            present_refusal(engine, "native tick would reopen a closed input slot",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!volume_slot || *volume_slot != interval->open_ms) {
            volume_slot = interval->open_ms;
            volume.reset(step);
        }
        volume.add(tick.quantity);
        const auto script_interval = script_interval_at(tick.timestamp);
        const int64_t script_open = script_interval ? script_interval->open_ms : interval->open_ms;
        if (!partial_slot || *partial_slot != script_open) {
            partial_slot = script_open;
            partial_volume.reset(step);
        }
        partial_volume.add(tick.quantity);
        if (!std::isfinite(volume.value()) || !std::isfinite(partial_volume.value())) {
            present_refusal(engine, "native tick volume overflow",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (ordinals == 0 || ordinals == std::numeric_limits<uint64_t>::max()) {
            present_refusal(engine, "native timeline ordinal exhausted");
            return false;
        }
        ++ordinals;
    }
    return true;
}

bool NativeExecutionConsumer::emit_quiet_carried_open(
        BacktestEngine& engine, const native_calendar::NativeInterval& interval) {
    if (!has_last_price_) return true;
    if (next_tradable_synthesis_cursor_ == interval.open_ms) return true;
    // As in deliver_tick: a script bar that its own last input never sealed is
    // calculated before this carried open is built and before the bar-open
    // checks below, never after them by this slot's contribution.
    const auto script_interval = script_interval_at(interval.open_ms);
    if (script_interval && !seal_stale_script(engine, script_interval->open_ms)) return false;
    NativeDriverPoint point;
    point.coordinate = coordinate_from(interval, script_index_for_input(interval),
                                       next_interval_index_,
                                       interval.eligible_open_ms,
                                       NativePriceProvenance::CarriedOpen,
                                       NativePathPhase::Open);
    point.coordinate.ordinal = take_ordinal(engine);
    point.raw_price = last_price_;
    point.matching = true;
    record_driver(point);
    const Bar quiet{last_price_, last_price_, last_price_, last_price_, 0.0, interval.open_ms};
    const int64_t script_open_ms = script_interval ? script_interval->open_ms : interval.open_ms;
    const bool opens_script_bar = !partial_has_ || partial_script_open_ms_ != script_open_ms;
    if (opens_script_bar) {
        calculating_bar_ = quiet;
        calculating_bar_has_ = true;
        callback_context_ = NativeDecisionContext{};
        callback_context_.sub_index = 0;
        callback_context_.sub_count = 1;
        callback_context_.is_terminal_sub_bar = true;
        callback_context_.sub_bar_open_ms = script_open_ms;
        callback_context_.script_bar_open_ms = script_open_ms;
        callback_context_.driver_statistics = driver_statistics_;
        present_session_day(callback_context_, script_open_ms);
        note_partial_point(script_open_ms, last_price_, 0.0);
        deliver_bar_open_checks(engine, quiet, point, last_price_, true);
        if (failed()) return false;
    }
    if (match_discrete(engine, point, print_margin_check(opens_script_bar)))
        trade_waiting_margin(engine, point);
    next_tradable_synthesis_cursor_ = interval.open_ms;
    if (failed()) return false;
    if (!contribute_input(engine, quiet, interval, next_interval_index_,
                          InputContribution::QuietCarried)) {
        return false;
    }
    return !failed();
}

bool NativeExecutionConsumer::finalize_observed_tick_slot(
        BacktestEngine& engine,
        const native_calendar::NativeInterval& interval,
        NativeCompletionKind kind) {
    if (!has_forming_ || forming_.timestamp != interval.open_ms) return true;
    if (kind == NativeCompletionKind::PartialFinalized) {
        const bool equal = pairing_.pairing == native_calendar::TimeframePairing::Passthrough;
        if (equal) {
            NativeCoordinate calc;
            calc.interval_index = script_index_for_input(interval);
            calc.input_interval_index = next_interval_index_;
            calc.open_ms = interval.open_ms;
            calc.eligible_open_ms = interval.eligible_open_ms;
            calc.last_traded_close_ms = interval.last_traded_close_ms;
            calc.next_period_open_ms = interval.next_period_open_ms;
            calc.next_input_open_ms = interval.next_input_open_ms;
            calc.source_price_time_ms = last_print_time_ms_;
            calc.completion = kind;
            calc.effective_time_ms = std::max(decision_floor_ms_, last_print_time_ms_);
            calc.provenance = NativePriceProvenance::PartialFinalized;
            calc.ordinal = take_ordinal(engine);
            raise_floor(calc.effective_time_ms);
            engine.current_bar_ = forming_;
            calculating_bar_ = forming_;
            calculating_bar_has_ = true;
            if (engine.runtime_contexts().history_enabled())
                engine.runtime_contexts().append_live(forming_);
            clear_partial();
            invoke_callback(engine, forming_, calc);
            if (failed()) return false;
            const auto* spec = spec_ptr();
            if (spec && spec->close_execution == NativeCloseExecution::AfterCalculation) {
                queue_waiting_margin(engine, calc);
                if (failed()) return false;
                NativeDriverPoint point;
                point.coordinate = calc;
                point.coordinate.ordinal = take_ordinal(engine);
                point.coordinate.effective_time_ms = calc.effective_time_ms;
                point.coordinate.source_price_time_ms = last_print_time_ms_;
                point.coordinate.provenance = NativePriceProvenance::AfterCalculationClose;
                point.raw_price = forming_.close;
                point.matching = true;
                record_driver(point);
                match_point(engine, point);
            }
        }
        has_forming_ = false;
        forming_tick_volume_ = TickVolume{};
        // A calculation like the others: the report policy decides what is recorded.
        if (equal && !failed()) {
            record_script_report_point(engine, interval.open_ms);
        }
        return !failed();
    }
    const Bar formed = forming_;
    has_forming_ = false;
    forming_tick_volume_ = TickVolume{};
    if (!contribute_input(engine, formed, interval, next_interval_index_,
                          InputContribution::ObservedTickSlot)) {
        return false;
    }
    return !failed();
}

bool NativeExecutionConsumer::finalize_elapsed_slots(BacktestEngine& engine,
                                                     int64_t exclusive_end_ms) {
    std::optional<int64_t> cursor;
    if (last_finalized_input_) cursor = last_finalized_input_->next_input_open_ms;
    else if (last_accepted_input_) cursor = last_accepted_input_->next_input_open_ms;
    else if (last_observed_slot_open_) cursor = last_observed_slot_open_;
    while (cursor) {
        auto interval = native_calendar::interval_containing(calendar_, input_tf_, *cursor, calendar_memo_);
        if (!interval) break;
        if (interval->next_period_open_ms > exclusive_end_ms) break;
        if (last_finalized_input_ && last_finalized_input_->open_ms == interval->open_ms) {
            if (interval->next_input_open_ms <= interval->open_ms) break;
            cursor = interval->next_input_open_ms;
            continue;
        }
        const bool forming_here = has_forming_ && forming_.timestamp == interval->open_ms;
        const bool observed = forming_here
            || (last_observed_slot_open_ && *last_observed_slot_open_ == interval->open_ms)
            || (last_accepted_input_ && last_accepted_input_->open_ms == interval->open_ms);
        const bool tradable = interval->last_traded_close_ms > interval->eligible_open_ms
            && native_calendar::in_session(calendar_, interval->eligible_open_ms, calendar_memo_);
        if (forming_here) {
            if (!finalize_observed_tick_slot(engine, *interval, NativeCompletionKind::Confirmed)) {
                return false;
            }
        } else if (!observed && tradable) {
            if (!emit_quiet_carried_open(engine, *interval)) return false;
        }
        last_finalized_input_ = *interval;
        if (interval->next_input_open_ms <= interval->open_ms) break;
        cursor = interval->next_input_open_ms;
        if (failed()) return false;
    }
    return !failed();
}

bool NativeExecutionConsumer::deliver_tick(BacktestEngine& engine, const TradeTick& tick) {
    processing_input_ = true;
    select_input_mode(InputMode::ObservedTicks);
    // A print at a D bar's moved label is its bar's, as the script interval
    // below reads it (day_label_origin).
    auto interval = native_calendar::interval_containing(
        calendar_, input_tf_, day_label_origin(tick.timestamp), calendar_memo_);
    if (!interval) {
        processing_input_ = false;
        present_refusal(engine, "native tick is not aligned",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    if (!finalize_elapsed_slots(engine, interval->open_ms)) {
        processing_input_ = false;
        return false;
    }
    // A script bar that its own last input never sealed is calculated before
    // this print opens the next one, in the confirmed path's order
    // (consume_confirmed_input): the point below is built after that
    // calculation, and the bar-open checks run once, after it. Left to this
    // slot's contribution, the seal's calculation would clear the partial bar
    // this print opened and the next slot would open the same bar again. The
    // key is the slot's own script interval, the one contribute_input reads;
    // only a pending bucket pays for the lookup.
    if (script_.has_data && !script_.sealed) {
        const auto slot_script_interval = script_interval_at(interval->open_ms);
        if (slot_script_interval
            && !seal_stale_script(engine, slot_script_interval->open_ms)) {
            processing_input_ = false;
            return false;
        }
    }
    NativeDriverPoint point;
    point.coordinate = coordinate_from(*interval, script_index_for_input(*interval),
                                       next_interval_index_, tick.timestamp,
                                       NativePriceProvenance::ObservedPrint,
                                       NativePathPhase::None);
    point.coordinate.ordinal = take_ordinal(engine);
    point.coordinate.source_price_time_ms = tick.timestamp;
    point.raw_price = tick.price;
    if (tick.sequence != 0) point.sequence = tick.sequence;
    point.matching = true;
    point.excursion = true;
    record_driver(point);
    NativeTickContext tick_context;
    tick_context.decision.coordinate = point.coordinate;
    tick_context.decision.input_interval = *interval;
    if (const auto script_interval = script_interval_at(tick.timestamp)) {
        tick_context.decision.script_interval = *script_interval;
        tick_context.decision.script_bar_open_ms = script_interval->open_ms;
    } else {
        tick_context.decision.script_bar_open_ms = point.coordinate.open_ms;
    }
    tick_context.decision.sub_index = 0;
    tick_context.decision.sub_count = 1;
    tick_context.decision.is_terminal_sub_bar = true;
    tick_context.decision.sub_bar_open_ms = tick.timestamp;
    tick_context.decision.driver_statistics = driver_statistics_;
    present_session_day(tick_context.decision, tick_context.decision.script_bar_open_ms);
    tick_context.sequence = tick.sequence;
    const Bar tick_bar{tick.price, tick.price, tick.price, tick.price,
                       tick.quantity, tick.timestamp};
    calculating_bar_ = tick_bar;
    calculating_bar_has_ = true;
    // The print is the cursor, and it is real traded activity: the bar so far
    // folds its price and its quantity before the observation hook runs.
    const auto* spec = spec_ptr();
    const auto step = spec ? spec->quantity_grid : std::optional<double>{};
    const int64_t script_open_ms = tick_context.decision.script_bar_open_ms;
    const bool opens_script_bar = !partial_has_ || partial_script_open_ms_ != script_open_ms;
    if (opens_script_bar) partial_tick_volume_.reset(step);
    note_partial_point(script_open_ms, tick.price, 0.0);
    partial_tick_volume_.add(tick.quantity);
    partial_.volume = partial_tick_volume_.value();
    if (opens_script_bar) {
        callback_context_ = tick_context.decision;
        callback_context_.sub_bar_open_ms = script_open_ms;
        const Bar open_bar{tick.price, tick.price, tick.price, tick.price, 0.0, script_open_ms};
        deliver_bar_open_checks(engine, open_bar, point, tick.price, true);
        if (failed()) {
            processing_input_ = false;
            return false;
        }
    } else {
        has_margin_path_ = false;
        maintain_margin_liquidation(engine, make_cursor(point, 0.0), point.coordinate.path_phase,
                                    tick.price, NativeMarginCheckKind::IntrabarSample);
        if (failed()) {
            processing_input_ = false;
            return false;
        }
    }
    if (!invoke_tick_callback(engine, tick_bar, tick_context)) {
        processing_input_ = false;
        return false;
    }
    const bool margin_checked = match_discrete(engine, point, print_margin_check(opens_script_bar));
    raise_floor(tick.timestamp);
    recalculate_at_point(engine, tick_bar, point);
    if (margin_checked) trade_waiting_margin(engine, point);
    if (failed()) {
        processing_input_ = false;
        return false;
    }
    last_price_ = tick.price;
    has_last_price_ = true;
    last_print_time_ms_ = tick.timestamp;
    if (!has_forming_) {
        forming_tick_volume_.reset(step);
        forming_ = Bar{tick.price, tick.price, tick.price, tick.price, 0.0,
                       interval->open_ms};
        has_forming_ = true;
    } else {
        forming_.high = std::max(forming_.high, tick.price);
        forming_.low = std::min(forming_.low, tick.price);
        forming_.close = tick.price;
    }
    forming_tick_volume_.add(tick.quantity);
    forming_.volume = forming_tick_volume_.value();
    last_observed_slot_open_ = interval->open_ms;
    if (tick.sequence != 0) {
        last_tick_sequence_ = tick.sequence;
        has_tick_sequence_ = true;
    }
    processing_input_ = false;
    return !failed();
}

bool NativeExecutionConsumer::stream_push_tick(BacktestEngine& engine, const TradeTick& tick) {
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Input)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        if (!preflight_ticks(engine, &tick, 1)) return false;
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        {
            PumpScope pump(*this);
            if (!deliver_tick(engine, tick)) return false;
        }
        return check_abort_or_projection(engine, NativeFailureOperation::Input);
    } catch (const std::exception& e) {
        processing_input_ = false;
        fail_from_exception(engine, NativeFailureOperation::Input, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
        return false;
    }
}

bool NativeExecutionConsumer::stream_push_ticks(BacktestEngine& engine, const TradeTick* ticks, int n) {
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Input)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        if (!preflight_ticks(engine, ticks, n)) return false;
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        {
            PumpScope pump(*this);
            for (int i = 0; i < n; ++i) {
                if (!deliver_tick(engine, ticks[i])) return false;
                if (!check_abort(engine, NativeFailureOperation::Input)) return false;
            }
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        return !failed();
    } catch (const std::exception& e) {
        processing_input_ = false;
        fail_from_exception(engine, NativeFailureOperation::Input, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
        return false;
    }
}

bool NativeExecutionConsumer::stream_advance_time(BacktestEngine& engine, int64_t timestamp_ms) {
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Stream)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        const auto* running = std::get_if<NativeRunning>(&state_);
        if (!running || running->phase != NativeRunPhase::Realtime) {
            present_refusal(engine, "native stream_advance_time requires realtime");
            return false;
        }
        if (refuse_mixed_input_mode(engine, InputMode::ObservedTicks)) return false;
        if (refuse_subscription_tick_input(engine)) return false;
        if (refuse_fx_curve_tick_input(engine)) return false;
        if (has_floor_ && timestamp_ms < decision_floor_ms_) {
            present_refusal(engine, "native time advance regresses the decision floor");
            return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        select_input_mode(InputMode::ObservedTicks);
        {
            PumpScope pump(*this);
            if (has_last_price_ || has_forming_) {
                processing_input_ = true;
                const bool ok = finalize_elapsed_slots(engine, timestamp_ms);
                processing_input_ = false;
                if (!ok) return false;
            }
            if (script_.has_data && !script_.sealed
                && timestamp_ms >= script_.interval.next_period_open_ms) {
                processing_input_ = true;
                seal_script(engine, NativeCompletionKind::Confirmed);
                script_ = ScriptBucket{};
                processing_input_ = false;
                if (failed()) return false;
            }
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        raise_floor(timestamp_ms);
        return !failed();
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Stream, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Stream);
        return false;
    }
}

bool NativeExecutionConsumer::stream_end(BacktestEngine& engine, bool finalize_partial_input_bar) {
    const EntryExitGuard exit_scope(*this, engine, false);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Stream)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        if (!std::holds_alternative<NativeRunning>(state_)) {
            present_refusal(engine, "native stream_end requires a running host");
            return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        const bool seal_session_tail =
            finalize_partial_input_bar || input_mode_ != InputMode::Unselected;
        if ((finalize_partial_input_bar && has_forming_)
            || (seal_session_tail && final_script_session_closed())) {
            PumpScope pump(*this);
            if (finalize_partial_input_bar && has_forming_) {
                auto forming_interval = native_calendar::interval_containing(
                    calendar_, input_tf_, forming_.timestamp, calendar_memo_);
                if (forming_interval) {
                    if (!finalize_observed_tick_slot(engine, *forming_interval,
                                                     NativeCompletionKind::PartialFinalized)) {
                        return false;
                    }
                }
            }
            if (seal_session_tail && final_script_session_closed()) {
                processing_input_ = true;
                seal_script(engine, NativeCompletionKind::Confirmed);
                processing_input_ = false;
                if (failed()) return false;
                script_ = ScriptBucket{};
            }
        }
        if (failed()) return false;
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        record_open_position_report_rows(engine);
        auto* running = std::get_if<NativeRunning>(&state_);
        if (!running) {
            render(engine, "native stream_end lost running state");
            return false;
        }
        leave_running();
        NativeRunSpec spec = std::move(running->spec);
        state_.emplace<NativeCompleted>(NativeCompleted{std::move(spec), NativeCompletion::StreamEnded});
        engine.stream_phase_ = BacktestEngine::StreamPhase::IDLE;
        verify_closed_rows(engine);
        terminal_success(engine, NativeFailureOperation::Stream);
        return !failed();
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Stream, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Stream);
        return false;
    }
}

native_order::SubmitResult NativeExecutionConsumer::submit_with_surface(
        BacktestEngine& engine, const native_order::Request& request,
        native_order::CommandSurface surface) {
    if (!commands_allowed()) {
        throw std::runtime_error("native submit refused outside allowed phase");
    }
    native_order::PreparedSubmit prepared;
    native_order::CommandInstalled<native_order::SubmitResult> ok;
    try {
        CommandOpeningObservations external(*this, engine, request);
        const auto ctx = make_command_context(engine, request, surface, external);
        if (direct_mutation_) {
            ok = requests_.apply_submit(
                request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_);
        } else {
            prepared = requests_.prepare_submit(
                request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_);
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    if (!direct_mutation_) {
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
            render(engine, "native submit produced no preparation");
            throw std::runtime_error("native submit produced no preparation");
        }
        auto installed = requests_.install_submit(std::move(prepared));
        if (const auto* err = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command,
                                       0, static_cast<uint32_t>(*err)});
            render(engine, "native submit install failed");
            throw std::runtime_error("native submit install failed");
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::SubmitResult>>(
                installed));
    }
    note_install(ok.events);
    if (ok.result.status == native_order::SubmitStatus::Accepted) {
        ++engine.next_order_incarnation_;
        if (ok.result.handle) {
            record_pre_open_birth(request, *ok.result.handle);
            // Under the open activation scope every accepted request is
            // granted, whatever its trigger kind.
            record_activation_birth(engine, *ok.result.handle);
        }
    }
    return std::move(ok.result);
}

native_order::ReplaceResult NativeExecutionConsumer::replace_with_surface(
        BacktestEngine& engine, const native_order::RequestHandle& target,
        const native_order::Request& request, native_order::CommandSurface surface,
        native_order::ReplaceOptions options) {
    if (!commands_allowed()) {
        throw std::runtime_error("native replace refused outside allowed phase");
    }
    native_order::PreparedReplace prepared;
    native_order::CommandInstalled<native_order::ReplaceResult> ok;
    try {
        CommandOpeningObservations external(*this, engine, request);
        const auto ctx = make_command_context(engine, request, surface, external);
        if (direct_mutation_) {
            ok = requests_.apply_replace(
                target, request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_,
                options);
        } else {
            prepared = requests_.prepare_replace(
                target, request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_,
                options);
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    native_order::EventId predicted;
    if (direct_mutation_) {
        predicted = native_order::EventId{requests_.identity(), ok.result.event_ordinal};
    } else {
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
            render(engine, "native replace produced no preparation");
            throw std::runtime_error("native replace produced no preparation");
        }
        predicted = prepared.predicted_event_id();
        auto installed = requests_.install_replace(std::move(prepared));
        if (const auto* err = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command,
                                       predicted.ordinal, static_cast<uint32_t>(*err)});
            render(engine, "native replace install failed");
            throw std::runtime_error("native replace install failed");
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::ReplaceResult>>(
                installed));
    }
    const auto predicted_status = ok.result.status;
    note_committed_events(ok.events);
    // A re-price that kept the handle (the handle-preserving reissue change) is, to everything the
    // consumer keys by handle, the successor a replace would have issued:
    // what the matcher remembered about the request at this point, and a
    // pre-open birth recorded under it, belong to the definition it
    // replaced.
    const bool kept_handle = predicted_status == native_order::ReplaceStatus::Replaced
        && options.keep_handle;
    if (kept_handle) {
        match_provenance_.erase(
            std::remove_if(match_provenance_.begin(), match_provenance_.end(),
                           [&](const MatchProvenance& row) { return row.handle == target; }),
            match_provenance_.end());
        pre_open_births_.erase(std::remove(pre_open_births_.begin(), pre_open_births_.end(), target),
                               pre_open_births_.end());
    }
    // A replace is a new definition and a renewed birth, so a replace that
    // lands outside the open activation scope ends the grant its old handle
    // held, a kept handle's included. Inside the scope the old handle keeps
    // its grant and the resulting handle is recorded below. A refused replace
    // changed nothing, so it leaves the grant as it was.
    if (predicted_status == native_order::ReplaceStatus::Replaced && !open_activation_scope_) {
        revoke_activation_birth(target);
    }
    if (predicted_status == native_order::ReplaceStatus::Replaced && ok.result.successor) {
        const auto* successor = requests_.find_live(*ok.result.successor);
        if (successor && std::holds_alternative<native_order::CohortClose>(successor->authority)) {
            // A resting cohort replacement changes trigger/definition facts,
            // not the physical opening roster captured by this derived view.
            // Preserve it across ordinary source bracket reissues; dependency
            // mutations below still clear it through install_mutation().
            retarget_cohort_target_cache(target, *ok.result.successor);
        } else {
            clear_cohort_target_cache();
        }
    } else if (predicted_status != native_order::ReplaceStatus::NotWorking) {
        clear_cohort_target_cache();
    }
    catch_up_timeline();
    if (predicted_status == native_order::ReplaceStatus::Replaced) {
        // A re-price takes the number a successor would have been issued, so
        // the counter moves either way.
        ++engine.next_order_incarnation_;
        if (ok.result.successor) {
            record_pre_open_birth(request, *ok.result.successor);
            record_activation_birth(engine, *ok.result.successor);
        }
        // The request a re-price kept is still the parent its waiting
        // children wait on.
        if (!kept_handle) {
            try {
                drain_parent_terminal(engine, predicted, target, NativeFailureOperation::Command);
            } catch (const std::exception& e) {
                fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                           NativeFailureOperation::Command, predicted.ordinal});
                render_exception(engine, e);
                throw;
            }
            if (failed()) {
                throw std::runtime_error("native replace dependency cleanup failed");
            }
        }
    }
    return std::move(ok.result);
}

native_order::SubmitResult NativeExecutionConsumer::submit(BacktestEngine& engine,
                                                           const native_order::Request& request) {
    return submit_with_surface(engine, request, native_order::CommandSurface::General);
}

native_order::ReplaceResult NativeExecutionConsumer::replace(
        BacktestEngine& engine,
        const native_order::RequestHandle& target,
        const native_order::Request& request,
        native_order::ReplaceOptions options) {
    return replace_with_surface(engine, target, request, native_order::CommandSurface::General,
                                options);
}

native_order::SubmitResult NativeExecutionConsumer::submit_market(
        BacktestEngine& engine, const native_order::Request& request) {
    return submit_with_surface(engine, request, native_order::CommandSurface::MarketOnly);
}

native_order::ReplaceResult NativeExecutionConsumer::replace_market(
        BacktestEngine& engine,
        const native_order::RequestHandle& target,
        const native_order::Request& request) {
    return replace_with_surface(engine, target, request, native_order::CommandSurface::MarketOnly);
}

native_order::CancelResult NativeExecutionConsumer::cancel(
        BacktestEngine& engine, const native_order::RequestHandle& target) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cancel refused outside allowed phase");
    }
    native_order::PreparedCancel prepared;
    native_order::CommandInstalled<native_order::CancelResult> ok;
    try {
        const int64_t decision_time = current_decision_time_ms();
        const int decision_bar = current_decision_bar_index();
        if (direct_mutation_) {
            ok = requests_.apply_cancel(target, next_timeline_ordinal_,
                                        native_order::CancelReason::User,
                                        decision_time, decision_bar);
        } else {
            prepared = requests_.prepare_cancel(target, next_timeline_ordinal_,
                                                native_order::CancelReason::User,
                                                decision_time, decision_bar);
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    native_order::EventId predicted;
    if (direct_mutation_) {
        predicted = native_order::EventId{requests_.identity(), ok.result.event_ordinal};
    } else {
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
            render(engine, "native cancel produced no preparation");
            throw std::runtime_error("native cancel produced no preparation");
        }
        predicted = prepared.predicted_event_id();
        auto installed = requests_.install_cancel(std::move(prepared));
        if (const auto* err = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command,
                                       predicted.ordinal, static_cast<uint32_t>(*err)});
            render(engine, "native cancel install failed");
            throw std::runtime_error("native cancel install failed");
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::CancelResult>>(
                installed));
    }
    const auto predicted_status = ok.result.status;
    note_install(ok.events);
    if (predicted_status == native_order::CancelStatus::Cancelled) {
        // A cancelled request is a dead handle: its open activation grant, if
        // it held one, goes with it.
        revoke_activation_birth(target);
        try {
            drain_parent_terminal(engine, predicted, target, NativeFailureOperation::Command);
        } catch (const std::exception& e) {
            fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                       NativeFailureOperation::Command, predicted.ordinal});
            render_exception(engine, e);
            throw;
        }
        if (failed()) {
            throw std::runtime_error("native cancel dependency cleanup failed");
        }
    }
    return std::move(ok.result);
}

// L7b visibility. A PendingUntilArmed child is not a working order before its
// arm: it is out of the working enumeration while its authority is still
// Wait, and listed from its ArmedEvent on. Every handle-addressed reader
// (replace, cancel, trail_state), the bulk cancels, matching (a waiting leg
// never matches under either value) and the continuation identity keep
// seeing it: visibility governs enumeration, not addressing.
bool hidden_until_armed(const native_order::LiveRequest& live) noexcept {
    const auto* wait = std::get_if<native_order::WaitForApplied>(&live.request().owner);
    return wait != nullptr
        && wait->visibility == native_order::NativeArmVisibility::PendingUntilArmed
        && std::holds_alternative<native_order::Wait>(live.authority);
}

std::vector<NativeWorkingRequest> NativeExecutionConsumer::working_requests() const {
    // Owning value rows in live order. The projection spelling is deliberate:
    // an observer reads what is left to execute, never the matcher's own
    // Remaining state.
    std::vector<NativeWorkingRequest> out;
    out.reserve(requests_.live().size());
    for (const auto& live : requests_.live()) {
        if (hidden_until_armed(live)) continue;
        NativeWorkingRequest row;
        row.definition = live.definition;
        row.remaining = project_live_remaining(live.remaining);
        row.trigger_state = live.trigger_state;
        out.push_back(std::move(row));
    }
    return out;
}

std::size_t NativeExecutionConsumer::cancel_all(BacktestEngine& engine) {
    // Cancelling an owner ends its waiting children in the same command, so
    // the answer is how many requests left the working book: exactly one
    // CancelledEvent each.
    const std::size_t before = requests_.live().size();
    // At the close the call still waits outside the working book. Between
    // stretches its handle is already counted in `before`.
    if (has_position_margin() && commands_allowed()) withdraw_waiting_margin(engine);
    if (before == 0) return 0;
    std::vector<native_order::RequestHandle> handles;
    handles.reserve(before);
    for (const auto& live : requests_.live()) handles.push_back(live.handle());
    // Bulk cancellation takes the live book, including peers awaiting
    // their turn. Release them before the per-handle working check.
    requests_.instance_->due.clear();
    for (const auto& handle : handles) {
        if (!requests_.find_live(handle)) continue;
        cancel(engine, handle);
    }
    const std::size_t after = requests_.live().size();
    return before > after ? before - after : 0;
}

std::size_t NativeExecutionConsumer::cancel_where(BacktestEngine& engine,
                                                  std::string_view text,
                                                  NativeRequestField field) {
    // Only the requests whose selected field matches are cancelled. A
    // dependent child still ends with a cancelled owner, but it is not
    // counted unless its own field matched and it was still live when the
    // loop reached it. The walk is the live book, the same one cancel_all
    // takes: no field is indexed, so a label may be reused or replaced
    // without any second copy of the book to keep in step.
    std::vector<native_order::RequestHandle> handles;
    for (const auto& live : requests_.live()) {
        const auto& request = live.request();
        const std::string& value =
            field == NativeRequestField::Label ? request.label : request.comment;
        if (std::string_view(value) == text) handles.push_back(live.handle());
    }
    std::size_t cancelled = 0;
    for (const auto& handle : handles) {
        if (!requests_.find_live(handle)) continue;
        // Unmatched peers keep their place in the fill batch.
        auto& due = requests_.instance_->due;
        due.erase(std::remove(due.begin(), due.end(), handle), due.end());
        if (cancel(engine, handle).status == native_order::CancelStatus::Cancelled) ++cancelled;
    }
    return cancelled;
}

native_order::CohortHandle NativeExecutionConsumer::cohort_open(BacktestEngine& engine) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cohort_open refused outside allowed phase");
    }
    try {
        const auto cohort = requests_.cohort_open();
        clear_cohort_target_cache();
        return cohort;
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

void NativeExecutionConsumer::cohort_add(
        BacktestEngine& engine, native_order::CohortHandle cohort,
        native_order::RequestHandle origin) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cohort_add refused outside allowed phase");
    }
    try {
        requests_.cohort_add(cohort, std::move(origin));
        note_cohort_receipts();
        clear_cohort_target_cache();
    } catch (const std::exception& e) {
        // The core may have appended the receipt before it refused.
        note_cohort_receipts();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

void NativeExecutionConsumer::cohort_remove(
        BacktestEngine& engine, native_order::CohortHandle cohort,
        native_order::RequestHandle origin) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cohort_remove refused outside allowed phase");
    }
    try {
        requests_.cohort_remove(cohort, std::move(origin));
        note_cohort_receipts();
        clear_cohort_target_cache();
    } catch (const std::exception& e) {
        // The core may have appended the receipt before it refused.
        note_cohort_receipts();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

double NativeExecutionConsumer::marked(const BacktestEngine& engine, double price) const {
    return engine.marked_equity(price);
}

std::size_t NativeExecutionConsumer::first_command_after(uint64_t after_ordinal) const {
    const auto& history = requests_.history();
    if (history.empty() || command_ordinal(history.back()) <= after_ordinal) return history.size();
    // A reader's cursor is usually a few events behind the tail: walk back from it, and bisect only
    // a long suffix. The bisection reads spill pages back; a failed read throws to the caller.
    auto it = history.end();
    while (it != history.begin()) {
        auto prev = std::prev(it);
        if (command_ordinal(*prev) <= after_ordinal) break;
        it = prev;
        if (std::distance(it, history.end()) > 32) {
            it = std::upper_bound(history.begin(), it, after_ordinal,
                [](uint64_t ordinal, const native_order::CommandEvent& event) {
                    return ordinal < command_ordinal(event);
                });
            break;
        }
    }
    return static_cast<std::size_t>(std::distance(history.begin(), it));
}

void NativeExecutionConsumer::release_run_results() noexcept {
    requests_.release_run_history();
    std::vector<NativeDriverPoint>().swap(driver_log_);
    std::vector<NativeAccountObservation>().swap(account_log_);
    drop_presentation();
    if (host_results_release_) host_results_release_(host_cleanup_owner_);
}

std::vector<NativeMarketEvent> NativeExecutionConsumer::events_after(uint64_t after_ordinal) const {
    requests_.check_history_available();
    const auto& history = requests_.history();
    const auto command_begin = history.begin()
        + static_cast<std::ptrdiff_t>(first_command_after(after_ordinal));

    auto driver_begin = driver_log_.end();
    if (!driver_log_.empty() && driver_log_.back().coordinate.ordinal > after_ordinal) {
        auto it = driver_log_.end();
        while (it != driver_log_.begin()) {
            auto prev = std::prev(it);
            if (prev->coordinate.ordinal <= after_ordinal) {
                driver_begin = it;
                break;
            }
            it = prev;
            if (std::distance(it, driver_log_.end()) > 32) {
                driver_begin = std::upper_bound(driver_log_.begin(), it, after_ordinal,
                    [](uint64_t ordinal, const NativeDriverPoint& point) {
                        return ordinal < point.coordinate.ordinal;
                    });
                break;
            }
        }
        if (it == driver_log_.begin()) driver_begin = driver_log_.begin();
    }

    auto account_begin = account_log_.end();
    if (!account_log_.empty() && account_log_.back().ordinal > after_ordinal) {
        auto it = account_log_.end();
        while (it != account_log_.begin()) {
            auto prev = std::prev(it);
            if (prev->ordinal <= after_ordinal) {
                account_begin = it;
                break;
            }
            it = prev;
            if (std::distance(it, account_log_.end()) > 32) {
                account_begin = std::upper_bound(account_log_.begin(), it, after_ordinal,
                    [](uint64_t ordinal, const NativeAccountObservation& account) {
                        return ordinal < account.ordinal;
                    });
                break;
            }
        }
        if (it == account_log_.begin()) account_begin = account_log_.begin();
    }

    const std::size_t command_count = static_cast<std::size_t>(std::distance(command_begin, history.end()));
    const std::size_t driver_count = static_cast<std::size_t>(std::distance(driver_begin, driver_log_.end()));
    const std::size_t account_count = static_cast<std::size_t>(std::distance(account_begin, account_log_.end()));

    std::vector<NativeMarketEvent> out;
    out.reserve(command_count + driver_count + account_count);

    for (auto it = command_begin; it != history.end(); ++it) {
        const auto& event = *it;
        const uint64_t ordinal = command_ordinal(event);
        out.emplace_back(NativeMarketEvent{NativeEventKind::Command, ordinal, event, std::nullopt, std::nullopt});
    }
    for (auto it = driver_begin; it != driver_log_.end(); ++it) {
        const auto& point = *it;
        out.emplace_back(NativeMarketEvent{NativeEventKind::Driver, point.coordinate.ordinal, std::nullopt, point, std::nullopt});
    }
    for (auto it = account_begin; it != account_log_.end(); ++it) {
        const auto& account = *it;
        out.emplace_back(NativeMarketEvent{NativeEventKind::Account, account.ordinal, std::nullopt, std::nullopt, account});
    }
    const auto cmp = [](const NativeMarketEvent& a, const NativeMarketEvent& b) {
        if (a.ordinal != b.ordinal) return a.ordinal < b.ordinal;
        return static_cast<std::uint8_t>(a.kind) < static_cast<std::uint8_t>(b.kind);
    };
    if (account_count > 0) {
        std::sort(out.begin(), out.end(), cmp);
    } else if (driver_count > 0 && command_count > 0) {
        std::inplace_merge(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(command_count), out.end(), cmp);
    }
    return out;
}

uint64_t NativeExecutionConsumer::event_high_water() const noexcept {
    // The newest event the run produced, retained or not: the core's last
    // committed ordinal, the last driver point and the last account row. A
    // retention changes what a read returns, never where the stream stands.
    return std::max({requests_.last_ordinal(), last_driver_ordinal_, last_account_ordinal_});
}

void NativeExecutionConsumer::acknowledge_events(uint64_t through_ordinal) noexcept {
    // Before its begin a run has no journal to acknowledge, and once it has
    // ended no boundary is left to retire at: both are no-ops.
    if (!std::holds_alternative<NativeRunning>(state_)) return;
    // A host can only have read what exists; an acknowledgement past the high
    // water must not reach the events that have not happened yet.
    const uint64_t bounded = std::min(through_ordinal, event_high_water());
    events_acknowledged_ = true;
    acknowledged_through_ = std::max(acknowledged_through_, bounded);
}

// At every install, fold the terminal watermark, compact event records and new
// group receipts once, before retirement. Event and receipt indices are absolute.
void NativeExecutionConsumer::note_committed_events(
        const native_order::EventRange& events) noexcept {
    const std::size_t end = std::min(requests_.history_end(), events.first_index + events.count);
    for (std::size_t index = std::max(events.first_index, requests_.history_base());
         index < end; ++index) {
        const auto& event = requests_.history()[index - requests_.history_base()];
        const bool terminal = std::visit([](const auto& payload) {
            using Event = std::decay_t<decltype(payload)>;
            if constexpr (std::is_same_v<Event, native_order::CancelledEvent>
                          || std::is_same_v<Event, native_order::MatchRejectedEvent>) {
                return true;
            } else if constexpr (std::is_same_v<Event, native_order::ExecutionAppliedEvent>) {
                return payload.terminal;
            }
            return false;
        }, event);
        if (terminal) {
            terminal_receipt_high_water_ = std::max(
                terminal_receipt_high_water_, command_ordinal(event));
        }
    }
    StateFold records;
    records.run_base = requests_.identity().run_number;
    records.h = event_records_.h;
    StateFold roots;
    roots.run_base = records.run_base;
    roots.h = chain_roots_.h;
    std::uint64_t root_count = chain_roots_.count;
    const std::size_t base = requests_.history_base();
    for (std::size_t index = std::max<std::size_t>(event_records_.count, base);
         index < requests_.history_end(); ++index) {
        const auto& event = requests_.history()[index - base];
        hash_event_record(records, event);
        if (std::holds_alternative<native_order::ExecutionAppliedEvent>(event)) ++applied_events_;
        // v19-B: the chain index is durable cohort state, folded once per
        // replace successor, at the replace that names its root. A re-price
        // that kept its handle (the handle-preserving reissue change) adds no successor to the index
        // and folds nothing: the pair it would name was folded when the
        // handle was issued, and the index holds it once.
        if (const auto* replaced = std::get_if<native_order::ReplacedEvent>(&event)) {
            const auto& successor = replaced->successor_definition;
            if (successor && successor->root && !replaced->kept_handle()) {
                roots.u(successor->handle.incarnation);
                roots.u(successor->root->incarnation);
                ++root_count;
            }
        }
    }
    event_records_.h = records.h;
    event_records_.count = requests_.history_end();
    chain_roots_.h = roots.h;
    chain_roots_.count = root_count;
#ifndef NDEBUG
    if (group_receipts_.count < requests_.group_effect_receipt_base()) std::abort();
#endif
    const std::size_t receipts = requests_.group_effect_receipt_count();
    if (group_receipts_.count < receipts) {
        StateFold f;
        f.run_base = requests_.identity().run_number;
        f.h = group_receipts_.h;
        for (std::size_t index = group_receipts_.count; index < receipts; ++index) {
            hash_group_effect_receipt(f, requests_.group_effect_receipt(index));
        }
        group_receipts_.h = f.h;
        group_receipts_.count = receipts;
    }
}

// The v19 broker-state hash's closed rows (pineforge-broker-state/v19): each
// row's (entry_time, exit_time, entry_price, exit_price, qty, pnl), in the
// canonical bytes of BrokerStateHashSink, chained over the rows in order.
// A row is final once the applied notification of the execution that booked
// it has returned (closed_rows_final_): its host may still amend it while that
// callback runs -- the source host dates an aggregated chart's exit at the
// chart bar there -- and afterwards only by naming the first row it changed
// (closed_rows_amended; the source host's same-bar exit order does). Rows
// removed from the end are found without that: the kernel only appends, so a
// read over fewer rows than the digest took, or a booking below the final mark
// (invoke_applied_callback), forgets the rows from there. A read folds the
// final rows it has not folded into the running digest, once each, and the
// rows past the mark, whose notification is still pending, into its answer
// only.
namespace {
#ifndef NDEBUG
thread_local std::uint64_t closed_row_fold_work = 0;
#endif
void fold_closed_row(BrokerStateHashSink& f, const Trade& row) noexcept {
#ifndef NDEBUG
    ++closed_row_fold_work;
#endif
    f.i(row.entry_time); f.i(row.exit_time);
    f.d(row.entry_price); f.d(row.exit_price);
    f.d(row.qty); f.d(row.pnl);
    // The row's sampled run-up and drawdown (Trade::sampled_max_runup), folded
    // only where they differ from the row's own: every other row folds exactly
    // as before.
    const bool sampled_runup_differs =
        !std::isnan(row.sampled_max_runup) && row.sampled_max_runup != row.max_runup;
    const bool sampled_drawdown_differs =
        !std::isnan(row.sampled_max_drawdown) && row.sampled_max_drawdown != row.max_drawdown;
    if (sampled_runup_differs || sampled_drawdown_differs) {
        f.d(sampled_runup_differs ? row.sampled_max_runup : row.max_runup);
        f.d(sampled_drawdown_differs ? row.sampled_max_drawdown : row.max_drawdown);
    }
}
}  // namespace

#ifndef NDEBUG
std::uint64_t NativeExecutionConsumer::debug_closed_row_fold_work() noexcept {
    return closed_row_fold_work;
}

void NativeExecutionConsumer::reset_debug_closed_row_fold_work() noexcept {
    closed_row_fold_work = 0;
}
#endif

void NativeExecutionConsumer::advance_closed_rows_prefix(
        const TradeLedger& rows) const {
    if (rows.base() != closed_trade_prefix_.base
        || closed_rows_digested_ < rows.base()
        || closed_rows_final_ < rows.base())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "closed-row digest precedes the sealed prefix");
    const std::size_t final_rows = std::min(closed_rows_final_, rows.size());
    if (closed_rows_digested_ > final_rows) rewind_closed_rows(final_rows);
    BrokerStateHashSink f;
    f.h = closed_rows_digest_;
    for (std::size_t index = closed_rows_digested_; index < final_rows; ++index) {
        fold_closed_row(f, rows[index]);
        if (closed_row_prefix_.size() == kClosedRowCheckpoints)
            closed_row_prefix_.erase(closed_row_prefix_.begin());
        closed_row_prefix_.push_back(f.h);
    }
    closed_rows_digest_ = f.h;
    closed_rows_digested_ = final_rows;
}

uint64_t NativeExecutionConsumer::closed_rows_digest(
        const TradeLedger& rows) const {
    advance_closed_rows_prefix(rows);
    BrokerStateHashSink f;
    f.h = closed_rows_digest_;
    for (std::size_t index = closed_rows_digested_; index < rows.size(); ++index) {
        fold_closed_row(f, rows[index]);
    }
    return f.h;
}

void NativeExecutionConsumer::rewind_closed_rows(std::size_t first) const {
    const std::size_t base = closed_trade_prefix_.base;
    if (first < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "closed-row rewind precedes the sealed prefix");
    if (first >= closed_rows_digested_) return;
    const std::size_t checkpoint_base = closed_rows_digested_ - closed_row_prefix_.size();
    if (first > checkpoint_base) {
        closed_row_prefix_.resize(first - checkpoint_base);
        closed_rows_digest_ = closed_row_prefix_.back();
        closed_rows_digested_ = first;
    } else {
        // No per-trade checkpoint is kept for this part of the mutable tail.
        // The next digest read replays [base, first), then the amended suffix,
        // in the original fold order over the ledger's exact external values.
        closed_row_prefix_.clear();
        closed_rows_digest_ = closed_trade_prefix_.rows_digest;
        closed_rows_digested_ = base;
    }
}

bool NativeExecutionConsumer::closed_rows_digest_holds(
        const TradeLedger& rows) const {
    const std::size_t base = closed_trade_prefix_.base;
    if (rows.base() != base || closed_rows_digested_ < base
        || closed_rows_digested_ > rows.size()
        || closed_row_prefix_.size() > kClosedRowCheckpoints
        || closed_row_prefix_.size() > closed_rows_digested_ - base) return false;
    BrokerStateHashSink f;
    f.h = closed_trade_prefix_.rows_digest;
    for (std::size_t index = base; index < closed_rows_digested_; ++index) {
        fold_closed_row(f, rows[index]);
    }
    return f.h == closed_rows_digest_;
}

void NativeExecutionConsumer::verify_closed_rows(const BacktestEngine& engine) const {
#ifndef NDEBUG
    // Debug builds re-fold the exact unsealed rows from base, seeded with the
    // immutable prefix digest: an amendment of a final row
    // without naming it aborts here instead of answering a digest no fresh
    // fold reproduces. Rows removed from the end are forgotten first, as a
    // read would.
    if (engine.trades_.size() < closed_rows_digested_)
        rewind_closed_rows(engine.trades_.size());
    if (!closed_rows_digest_holds(engine.trades_)) std::abort();
#else
    (void)engine;
#endif
}

// After every roster command: fold its receipt once, then retire its row
// under Window retention. Full/Commands keep their explicit history readback.
void NativeExecutionConsumer::note_cohort_receipts() noexcept {
    const auto& receipts = requests_.cohort_receipts();
    const std::size_t base = requests_.cohort_receipt_base();
    const std::size_t total = requests_.cohort_receipt_count();
#ifndef NDEBUG
    if (cohort_receipts_.count < base || cohort_receipts_.count > total) std::abort();
#endif
    StateFold f;
    f.run_base = requests_.identity().run_number;
    f.h = cohort_receipts_.h;
    for (std::size_t index = cohort_receipts_.count; index < total; ++index) {
        hash_cohort_receipt(f, receipts[index - base]);
    }
    cohort_receipts_.h = f.h;
    cohort_receipts_.count = total;
    if (retention() == NativeEventRetention::Window) requests_.retire_cohort_receipts(total);
}

void NativeExecutionConsumer::reject_inherited_on_bar(BacktestEngine& engine) {
    try {
        refuse_source_mutation("on_bar");
    } catch (const std::exception& e) {
        render_exception(engine, e);
    }
}

NativeStrategyHost::NativeStrategyHost()
    : BacktestEngine(NativeConsumerBindTag{}) {}

NativeStrategyHost::~NativeStrategyHost() = default;

void NativeStrategyHost::on_bar(const Bar&) {
    NativeExecutionConsumer::bound(*this).reject_inherited_on_bar(*this);
}

NativeSetupResult NativeStrategyHost::configure_native(const NativeRunSpec& spec) {
    return NativeExecutionConsumer::bound(*this).configure(*this, spec);
}

NativeFxCurveSetupResult NativeStrategyHost::configure_native_fx_curve(
        const NativeFxCurve& curve) {
    return NativeExecutionConsumer::bound(*this).configure_fx_curve(curve);
}

std::optional<Bar> NativeStrategyHost::native_series_bar(std::size_t subscription) const {
    return NativeExecutionConsumer::bound(*this)
        .series_bar(subscription);
}

NativeSetupResult NativeStrategyHost::declare_timeframe_subscriptions_result(
        std::vector<NativeTimeframeSubscription> subscriptions) {
    return NativeExecutionConsumer::bound(*this)
        .declare_timeframe_subscriptions(std::move(subscriptions));
}

// The established spelling, kept exactly: same signature, same staging, and
// the same answer this call has always given.
bool NativeStrategyHost::declare_timeframe_subscriptions(
        std::vector<NativeTimeframeSubscription> subscriptions) {
    return declare_timeframe_subscriptions_result(std::move(subscriptions)).status
        == NativeSetupStatus::Applied;
}

NativeSetupResult NativeStrategyHost::declare_auxiliary_feed_result(
        std::optional<NativeAuxiliaryFeed> feed) {
    return NativeExecutionConsumer::bound(*this).declare_auxiliary_feed(std::move(feed));
}

bool NativeStrategyHost::declare_auxiliary_feed(std::optional<NativeAuxiliaryFeed> feed) {
    return declare_auxiliary_feed_result(std::move(feed)).status == NativeSetupStatus::Applied;
}

NativeAuxiliaryAppendResult NativeStrategyHost::append_auxiliary_bars_result(const Bar* bars,
                                                                             std::size_t n) {
    return NativeExecutionConsumer::bound(*this).append_auxiliary_bars(*this, bars, n);
}

// The established spelling, kept exactly.
bool NativeStrategyHost::append_auxiliary_bars(const Bar* bars, std::size_t n) {
    return append_auxiliary_bars_result(bars, n).status == NativeSetupStatus::Applied;
}

void NativeStrategyHost::declare_native_bar_open_hook(bool implemented) {
    as_native_consumer(execution_consumer()).declare_bar_open_hook(implemented);
}

void NativeStrategyHost::declare_native_precommit_hook(bool implemented) {
    as_native_consumer(execution_consumer()).declare_precommit_hook(implemented);
}

std::optional<Bar> NativeStrategyHost::current_partial_bar() const {
    return NativeExecutionConsumer::bound(*this)
        .partial_bar();
}

std::uint64_t NativeStrategyHost::native_recalculation_count() const {
    return NativeExecutionConsumer::bound(*this)
        .recalculation_count();
}

std::uint64_t NativeStrategyHost::native_recalculations_skipped() const {
    return NativeExecutionConsumer::bound(*this)
        .recalculations_skipped();
}

NativeStateView NativeStrategyHost::native_state() const {
    return NativeExecutionConsumer::bound(*this).view();
}

native_order::SubmitResult NativeStrategyHost::submit(const native_order::Request& request) {
    return NativeExecutionConsumer::bound(*this).submit(*this, request);
}

native_order::ReplaceResult NativeStrategyHost::replace(
        const native_order::RequestHandle& target, const native_order::Request& request) {
    return NativeExecutionConsumer::bound(*this).replace(*this, target, request);
}

native_order::SubmitResult NativeStrategyHost::submit_market(const native_order::Request& request) {
    return NativeExecutionConsumer::bound(*this).submit_market(*this, request);
}

native_order::ReplaceResult NativeStrategyHost::replace_market(
        const native_order::RequestHandle& target, const native_order::Request& request) {
    return NativeExecutionConsumer::bound(*this).replace_market(*this, target, request);
}

native_order::ReplaceResult NativeStrategyHost::replace(
        const native_order::RequestHandle& target, const native_order::Request& request,
        native_order::ReplaceOptions options) {
    return NativeExecutionConsumer::bound(*this).replace(*this, target, request, options);
}

native_order::CancelResult NativeStrategyHost::cancel(const native_order::RequestHandle& target) {
    return NativeExecutionConsumer::bound(*this).cancel(*this, target);
}

std::vector<NativeWorkingRequest> NativeStrategyHost::native_working_requests() const {
    return NativeExecutionConsumer::bound(*this)
        .working_requests();
}

std::size_t NativeStrategyHost::cancel_all() {
    return NativeExecutionConsumer::bound(*this).cancel_all(*this);
}

std::size_t NativeStrategyHost::cancel_where(std::string_view comment) {
    return NativeExecutionConsumer::bound(*this).cancel_where(*this, comment);
}

std::size_t NativeStrategyHost::cancel_where(std::string_view text, NativeRequestField field) {
    return NativeExecutionConsumer::bound(*this).cancel_where(*this, text, field);
}

native_order::CohortHandle NativeStrategyHost::cohort_open() {
    return NativeExecutionConsumer::bound(*this).cohort_open(*this);
}

void NativeStrategyHost::cohort_add(
        native_order::CohortHandle cohort, native_order::RequestHandle origin) {
    NativeExecutionConsumer::bound(*this).cohort_add(*this, cohort, std::move(origin));
}

void NativeStrategyHost::cohort_remove(
        native_order::CohortHandle cohort, native_order::RequestHandle origin) {
    NativeExecutionConsumer::bound(*this).cohort_remove(*this, cohort, std::move(origin));
}

std::optional<NativeCurrentPointView> NativeStrategyHost::current_execution_point() const {
    return NativeExecutionConsumer::bound(*this)
        .current_execution_point();
}

std::optional<NativeTrailState> NativeStrategyHost::trail_state(
        const native_order::RequestHandle& target) const {
    return NativeExecutionConsumer::bound(*this)
        .trail_state(*this, target);
}

NativeCurrentExecutionPreview NativeStrategyHost::inspect_current_execution(
        const NativeCurrentExecution& command) const {
    return NativeExecutionConsumer::bound(*this)
        .inspect_current_execution(*this, command);
}

NativeCurrentExecutionResult NativeStrategyHost::execute_current(const NativeCurrentExecution& command) {
    return NativeExecutionConsumer::bound(*this).execute_current(*this, command);
}

std::optional<NativeCurrentRefusal> NativeStrategyHost::activate_current_stop_limit(
        const native_order::RequestHandle& target) {
    return NativeExecutionConsumer::bound(*this).activate_current_stop_limit(*this, target);
}

bool NativeStrategyHost::mark_native_report_point(int64_t report_ts) {
    return NativeExecutionConsumer::bound(*this).mark_script_report_point(*this, report_ts);
}

NativePhysicalPosition NativeStrategyHost::physical_position() const {
    return NativeExecutionConsumer::bound(*this).position(*this);
}

// R5 gap lane N18: the book lot by lot. A read of what the engine already
// holds — the pyramid entries, their unconsumed entry fee and the excursion
// apply_excursion has sampled — marked at the caller's price with exactly the
// arithmetic marked_equity() and build_close_trade_with_costs() use, so a row
// reconciles bit-for-bit with the marked equity now and with the closed row
// later. Nothing is cached and nothing is written: this cannot move a hash.
std::vector<NativeOpenLot> NativeExecutionConsumer::open_lots(
        const BacktestEngine& engine, double mark) const {
    std::vector<NativeOpenLot> out;
    const auto n = engine.pyramid_entries_.size();
    if (n == 0) return out;
    out.reserve(n);
    const bool is_long = engine.position_side_ != PositionSide::SHORT;
    const double point_value = engine.syminfo_.pointvalue;
    const double fx = engine.active_account_currency_fx();
    for (std::size_t i = 0; i < n; ++i) {
        const PyramidEntry& lot = engine.pyramid_entries_[i];
        NativeOpenLot row;
        row.ordinal = i;
        row.entry_incarnation = lot.entry_incarnation;
        row.cycle = engine.position_cycle_seq_;
        row.side = is_long ? native_order::Side::Long : native_order::Side::Short;
        row.entry_label = lot.entry_id;
        row.entry_comment = lot.entry_comment;
        row.entry_time_ms = lot.time;
        row.entry_bar_index = lot.entry_bar_index;
        row.entry_price = lot.price;
        row.signed_units = is_long ? lot.qty : -lot.qty;
        row.entry_commission = engine.open_entry_commission(lot);
        row.mark = mark;
        // Price-points × units, the unit the sampler keeps the lot's extremes
        // in; scaled to account currency once, below, the way the accessors
        // and the closing row scale them.
        double favorable = lot.max_runup;
        double adverse = lot.max_drawdown;
        if (std::isfinite(mark)) {
            const double move = (is_long ? (mark - lot.price) : (lot.price - mark)) * lot.qty;
            row.unrealized_pnl = engine.lot_profit(lot.price, mark, lot.qty, is_long, fx)
                - row.entry_commission;
            favorable = std::max(favorable, move);
            adverse = std::max(adverse, -move);
        }
        row.favorable_excursion = favorable * point_value * fx;
        row.adverse_excursion = adverse * point_value * fx;
        out.push_back(std::move(row));
    }
    return out;
}

std::vector<NativeOpenLot> NativeStrategyHost::native_open_lots(double mark) const {
    return NativeExecutionConsumer::bound(*this)
        .open_lots(*this, mark);
}

NativeRiskState NativeExecutionConsumer::risk_state() const {
    NativeRiskState state;
    if (risk_limits() == nullptr) return state;
    state.blocked = risk_blocked();
    state.reason = risk_.run_block ? risk_.run_block
        : (state.blocked ? risk_.day_block : std::optional<native_order::RiskLimitKind>{});
    state.has_day = risk_.has_day;
    state.day_ordinal = risk_.day_ordinal;
    state.fills_today = risk_.fills_today;
    state.consecutive_loss_days = risk_.consecutive_loss_days;
    state.peak_equity = risk_.peak_equity;
    state.day_open_equity = risk_.day_open_equity;
    return state;
}

std::optional<double> NativeExecutionConsumer::host_liquidation_price(
        const BacktestEngine& engine) const {
    // A host query, not a check point: it has no cursor of its own, so it is
    // answered at the instant the engine is presenting -- which is what a host
    // asking "where is my level now" means.
    return liquidation_level(engine, engine.active_account_currency_fx());
}

std::optional<double> NativeExecutionConsumer::sized_units_preview(
        const native_order::Sized& sized, double price, double equity, double fx) const {
    const auto* spec = spec_ptr();
    if (!spec) return std::nullopt;
    return sized_basis_units(sized, price, equity, fx, *spec);
}

double NativeStrategyHost::native_marked_equity(double mark) const {
    return NativeExecutionConsumer::bound(*this).marked(*this, mark);
}

std::optional<double> NativeStrategyHost::native_sized_units(
        const native_order::Sized& sized, double price, double equity, double fx) const {
    return NativeExecutionConsumer::bound(*this)
        .sized_units_preview(sized, price, equity, fx);
}

std::optional<double> NativeStrategyHost::native_liquidation_price() const {
    return NativeExecutionConsumer::bound(*this)
        .host_liquidation_price(*this);
}

bool NativeStrategyHost::native_aggregates_input_bars() const {
    return NativeExecutionConsumer::bound(*this).aggregates_input();
}

NativeRiskState NativeStrategyHost::native_risk_state() const {
    return NativeExecutionConsumer::bound(*this)
        .risk_state();
}

void NativeStrategyHost::native_acknowledge_events(uint64_t through_ordinal) {
    as_native_consumer(execution_consumer()).acknowledge_events(through_ordinal);
}

uint64_t NativeStrategyHost::native_event_window_start() const {
    return as_native_consumer(execution_consumer()).event_window_start();
}

uint64_t NativeStrategyHost::native_events_dropped(NativeEventKind kind) const {
    return as_native_consumer(execution_consumer()).events_dropped(kind);
}

std::vector<NativeMarketEvent> NativeStrategyHost::native_events(uint64_t after_ordinal) const {
    return NativeExecutionConsumer::bound(*this)
        .events_after(after_ordinal);
}

int64_t NativeStrategyHost::native_decision_floor() const {
    return NativeExecutionConsumer::bound(*this).decision_floor();
}

uint64_t NativeStrategyHost::native_consumed_high_water() const {
    return NativeExecutionConsumer::bound(*this).high_water();
}

uint64_t NativeStrategyHost::native_continuation_hash() const {
    const NativeExecutionConsumer& consumer = NativeExecutionConsumer::bound(*this);
    const uint64_t hash = consumer.calc_continuation_hash();
    // The fold cannot throw: a read of the book that failed inside it was
    // carried by the core, and this is the first reader that can throw it.
    consumer.request_core().rethrow_book_read_failure();
    return hash;
}

uint64_t NativeExecutionConsumer::order_fill_digest(const BacktestEngine& engine) const {
    OpeningMembershipFold<StateFold> f;
    f.run_base = requests_.identity().run_number;
    f.s("pineforge-order-fill-digest/v1");

    f.u(requests_.live().size());
    try {
        for (const auto& live : requests_.live()) {
            hash_definition(f, live.definition);
            if (f.read_failure) break;
            hash_remaining(f, live.remaining);
            hash_authority(f, live.authority);
            if (f.read_failure) break;
            hash_trigger_state(f, live.trigger_state);
            hash_allowance(f, live.allowance);
            hash_pending(f, live.pending);
            f.b(live.sizing_units.has_value());
            if (live.sizing_units) f.d(*live.sizing_units);
            f.b(live.sizing_scope.has_value());
            if (live.sizing_scope) f.d(*live.sizing_scope);
            f.b(live.sizing_price.has_value());
            if (live.sizing_price) f.d(*live.sizing_price);
        }
    } catch (...) {
        f.read_failure = std::current_exception();
    }
    if (f.read_failure) {
        requests_.carry_live_read_failure(std::move(f.read_failure));
        return 0;
    }

    hash_cohorts(f, requests_);
    f.u(cohort_receipts_.count);
    f.u(cohort_receipts_.h);
    f.u(requests_.last_incarnation());
    f.u(group_receipts_.count);
    f.u(group_receipts_.h);
    f.u(event_records_.count);
    f.u(event_records_.h);
    f.u(applied_events_);
    f.u(engine.broker_fill_event_seq_);

    f.i(static_cast<int64_t>(engine.position_side_));
    f.u(engine.pyramid_entries_.size());
    for (const auto& lot : engine.pyramid_entries_) {
        f.u(lot.entry_incarnation);
        f.i(static_cast<int64_t>(lot.entry_bar_index));
        f.i(lot.time);
        f.d(lot.price);
        f.d(lot.qty);
        f.s(lot.entry_id);
        f.s(lot.entry_comment);
        f.d(lot.entry_commission_account);
        f.d(lot.max_runup);
        f.d(lot.max_drawdown);
    }

    f.u(engine.trades_.size());
    f.u(closed_rows_digest(engine.trades_));
    if (engine.trades_.base() == 0) {
        for (std::size_t index = 0; index < engine.trades_.size(); ++index) {
            const Trade trade = engine.trades_.at(index);
            f.u(trade.entry_incarnation);
            f.b(trade.is_long);
            f.i(trade.entry_time);
            f.i(trade.exit_time);
            f.i(static_cast<int64_t>(trade.entry_bar_index));
            f.i(static_cast<int64_t>(trade.exit_bar_index));
            f.d(trade.entry_price);
            f.d(trade.exit_price);
            f.d(trade.qty);
            f.d(trade.pnl);
            f.d(trade.pnl_pct);
            f.d(trade.commission);
            f.d(trade.max_runup);
            f.d(trade.max_drawdown);
            f.s(trade.entry_id);
            f.s(trade.exit_id);
            f.s(trade.entry_comment);
            f.s(trade.exit_comment);
        }
    }
    return f.h;
}

uint64_t NativeStrategyHost::native_order_fill_digest() const {
    return order_fill_digest();
}

void NativeStrategyHost::native_closed_rows_amended(std::size_t first_row) {
    auto& consumer = as_native_consumer(execution_consumer());
    consumer.closed_rows_amended(first_row);
    // Recover the exact sums before the changed rows. Subtracting the old
    // suffix would not undo rounding. A retired prefix has its own seed.
    const auto& prefix = consumer.closed_trade_prefix();
    internal::ProfitSums sums{prefix.source_gains, prefix.source_losses};
    for (std::size_t i = prefix.base; i < trades_.size(); ++i) sums.add(trades_.pnl_at(i));
    set_closed_profit_sums(sums);
}

// The host excursion and bracket-cause integration: the latch record_script_report_point takes at every
// kernel-recorded report point. Batch teardown moves the consumer into
// Completed after the last point, which would otherwise make the final scalar
// a different fold than the last recorded row.
std::uint64_t NativeStrategyHost::broker_state_hash_projection() const {
    if (last_script_continuation_valid_) {
        return broker_state_hash_from_execution_hash(last_script_continuation_hash_);
    }
    const NativeExecutionConsumer& consumer = NativeExecutionConsumer::bound(*this);
    const std::uint64_t execution = consumer.continuation_hash();
    // The fold cannot throw: a read of the book that failed inside it was
    // carried by the core and is thrown here, never folded as a hash it cut
    // short.
    consumer.request_core().rethrow_book_read_failure();
    return broker_state_hash_from_execution_hash(execution);
}

// The report gate (BacktestEngine::fill_report) answers the latest public run /
// stream_begin CALL. Every such call opens an AttemptScope first. With nothing
// live, it disowns retained rows until begin_ready's reset hands them back; a
// refusal before reset (not Ready, bad bars/option, calendar) reports empty.
// A begun failed run publishes partial rows except for report_sink_failed: later
// reads give empty ReportC, also after finish-time sink failure following run success;
// status, code, arguments and message stay in the run-failure latch. A call entered over
// a live attempt (stream between pushes, callback, input in flight) is refused; it owns
// no rows and leaves rows_current_ alone. Its exit clears batch_current_, so its wrapper
// reads empty. A nested call closes before the outer call, whose exit sets batch_current_
// from its own outcome. Bools only: nothing counts, so nothing wraps; nothing here is
// hashed or read by a run.
bool NativeExecutionConsumer::rows_are_current(const BacktestEngine& engine) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    return consumer == nullptr || consumer->batch_current_;
}

// The explicit snapshot reader: the same fill_report, the same gate, asked for
// the rows' own owner (rows_current_) instead of the latest call's outcome, so
// a live stream's snapshot survives a batch call refused over it.
void NativeExecutionConsumer::fill_snapshot_report(const BacktestEngine& engine,
                                                   ReportC* out) {
    auto* consumer = static_cast<NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (consumer == nullptr) {
        engine.fill_report(out);
        return;
    }
    const bool outcome = consumer->batch_current_;
    consumer->batch_current_ = consumer->rows_current_;
    try {
        engine.fill_report(out);
    } catch (...) {
        consumer->batch_current_ = outcome;
        throw;
    }
    consumer->batch_current_ = outcome;
}

// The C stream seam's snapshot reader, declared in c_abi.cpp beside the native
// C host's hooks, in the engine epoch: strategy_stream_fill_report reads through it.
void native_stream_snapshot_report(BacktestEngine* engine, ReportC* out) {
    NativeExecutionConsumer::fill_snapshot_report(*engine, out);
}

// The selected-window query fence (include/pineforge/query_refusal.hpp). The
// slot's boolean keeps its inline bodies and canonical values: true is no
// selected-run provenance (the constructor's value, and every OFF path's), false
// is selected provenance, and a selected value is query-open only while its
// current consumer holds admitted-open evidence. The predicate reads the slot
// and that one flag in place, so it allocates nothing and no host can see or
// steer it; a null pointer (a copy, which discards the consumer) is closed.
bool NativeExecutionConsumer::selected_query_closed(const BacktestEngine& engine) noexcept {
    const auto& slot = engine.execution_consumer_slot_;
    if (slot.native) return false;
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(slot.ptr.get());
    return consumer == nullptr || !consumer->selected_open_;
}

// Called on the engine's own bound consumer, after admission has accepted the
// run and before its first execution hook: the slot's provenance and this
// consumer's evidence change together, here and nowhere else.
void NativeExecutionConsumer::selected_query_begin_admitted(BacktestEngine& engine,
                                                            bool selected) noexcept {
    engine.execution_consumer_slot_.native = !selected;
    selected_open_ = selected;
}

// The terminal seal (Completed, Failed or Aborted): the evidence closes and the
// provenance stays, so a selected engine keeps reading closed.
void NativeExecutionConsumer::selected_query_seal() noexcept {
    selected_open_ = false;
}

// The C exports' read of the fence, declared in c_abi.cpp beside
// native_stream_snapshot_report, in the engine epoch.
bool native_selected_query_closed(const BacktestEngine* engine) noexcept {
    return NativeExecutionConsumer::selected_query_closed(*engine);
}

// The destructor frees the presentation capture, the only state this consumer
// owns outside its members' own destructors.
NativeExecutionConsumer::~NativeExecutionConsumer() {
    drop_presentation();
}

int NativeExecutionConsumer::report_cache_stats(
        const BacktestEngine& engine, std::uint64_t* resident_bytes,
        std::uint64_t* allocation_bypass_count) noexcept {
    if (!resident_bytes || !allocation_bypass_count || resident_bytes == allocation_bypass_count)
        return -1;
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    const auto bytes = consumer ? consumer->run_cache_diagnostics_.resident_bytes() : 0;
    const auto bypasses = consumer
        ? consumer->run_cache_diagnostics_.allocation_bypass_count() : 0;
    *resident_bytes = bytes;
    *allocation_bypass_count = bypasses;
    return 0;
}

int BacktestEngine::report_cache_stats(
        std::uint64_t* resident_bytes, std::uint64_t* allocation_bypass_count) const noexcept {
    return NativeExecutionConsumer::report_cache_stats(
        *this, resident_bytes, allocation_bypass_count);
}

void NativeExecutionConsumer::retain_command_scratch_owner(
        CommandScratchBinding binding, std::shared_ptr<void> owner) noexcept {
    command_scratch_owners_[static_cast<std::size_t>(binding)] = std::move(owner);
}

// Frees through BacktestEngine::free_report, which deletes exactly what
// capture_presentation (and fill_trades_section before it) allocated, then
// zeroes what free_report leaves (the scalars, the metrics, the lengths of
// arrays that were never allocated) and the kept metric equity length, and
// closes both flags.
void NativeExecutionConsumer::drop_presentation() noexcept {
    BacktestEngine::free_report(&presentation_);
    presentation_ = ReportC{};
    presentation_open_trades_.reset();
    presentation_open_trades_len_ = 0;
    presentation_sink_trades_ = false;
    presentation_equity_tail_ = {};
    presentation_metric_equity_len_ = 0;
    presentation_metric_observations_ = 0;
    presentation_metric_curve_.reset();
    presentation_ready_ = presentation_sink_equity_written_ = false;
    selected_results_open_ = false;
}

// A selected capture the engine's own records contradict is a call the engine
// got wrong -- a coded engine_invariant, the way a broken recorder contract is
// coded -- and not a strategy refusal. The five sites in capture_presentation
// (a trade or an open lot entered before T, a pre-T observation that is not the
// untouched account, observations that are not one run, a count that differs
// from the native window script count) use it until the final catalog supplies
// specialized codes for them.
[[noreturn]] static void refuse_selected_capture(const char* text) {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {}, text);
}

// The input BacktestEngine::present_report takes, and nothing past it: the same
// trade view, nine diagnostic scalars and equity copy, in the order
// fill_report and fill_metrics_section write them, then the one virtual call. A
// local report holds the work, so a throw (an allocation, or the host's own
// override) frees it and rethrows with presentation_ as it was; only the final
// move, which cannot throw, replaces the capture. The equity length the metrics
// will read is the recorded point count, taken before the one virtual call and
// held in a local the callback cannot reach; it is published beside the capture
// after the last step that can throw, never read back from the report.
//
// A selected generation uses the window's anchor and recorded observations in
// [T, E). Sink OFF keeps its full owned array. With a sink, the immutable prefix
// streams to scratch before the one hook; only a bounded independent tail is
// borrowed by the hook, which sees that window's length. The logical M + 1 and
// the published count remain capture bookkeeping, outside ReportC's C layout.
// Scratch retains all metric points, including any suffix hidden by a shrink.
// Before either build the engine's records are held to the window; a record that
// contradicts it is refused (refuse_selected_capture), never filtered into an
// apparent success: a trade or open lot entered before T, a pre-T observation
// that is not the untouched account, an observation run that is not contiguous,
// or an observation count that is not the native window script count.
void NativeExecutionConsumer::capture_presentation(BacktestEngine& engine) {
    ReportC local{};
    int64_t metric_equity_len = 0;
    int64_t metric_observations = 0;
    const bool sink_window = selected_epoch_.admitted_selected
        && engine.report_sink_state_.enabled;
    const bool sink_trades = engine.report_sink_state_.enabled;
    TradeC* open_storage = nullptr;
    int open_count = 0;
    pf_equity_point_t ordinary_tail{};
    report::PresentationCaptureWindow tail;
    static_assert(report::PresentationCaptureWindow::kPoints == kSelectedPresentationWindowPoints,
                  "selected capture and presentation must hold the same window");
    std::unique_ptr<report_sink::ScratchCurveWriter> metric_curve;
    try {
        engine.fill_trades_section(&local);
        if (sink_trades) {
            open_storage = local.trades;
            open_count = local.trades_len;
        }

        local.input_bars_processed = engine.diag_input_bars_processed_;
        local.script_bars_processed = engine.diag_script_bars_processed_;
        local.magnifier_sub_bars_total = engine.diag_magnifier_sub_bars_processed_;
        local.magnifier_sample_ticks_total = engine.diag_magnifier_sample_ticks_processed_;
        local.input_tf_seconds = internal::tf_to_clock_seconds(engine.input_tf_);
        local.script_tf_seconds = engine.script_tf_seconds_;
        local.script_tf_ratio = engine.diag_script_tf_ratio_;
        local.needs_aggregation = engine.diag_needs_aggregation_ ? 1 : 0;
        local.bar_magnifier_enabled = engine.bar_magnifier_enabled_ ? 1 : 0;

        if (selected_epoch_.admitted_selected) {
            const int64_t window_start = selected_epoch_.admitted_window.start_ms;
            const int64_t window_end = selected_epoch_.admitted_window.end_ms;
            if (closed_trade_report_
                && closed_trade_report_->first_entry_time < window_start)
                refuse_selected_capture(
                    "native selected report: a trade was entered before the window start");
            // No position, fill or account change may precede T: a trade row
            // (closed, or the range-end row of an open lot) or an open lot
            // entered before the window is a carry-in.
            for (const auto& row : engine.trades_) {
                if (row.entry_time < window_start)
                    refuse_selected_capture(
                        "native selected report: a trade was entered before the window start");
            }
            for (const auto& row : engine.range_end_trades_) {
                if (row.entry_time < window_start)
                    refuse_selected_capture(
                        "native selected report: a trade was entered before the window start");
            }
            for (const auto& lot : engine.pyramid_entries_) {
                if (lot.time < window_start)
                    refuse_selected_capture(
                        "native selected report: a position was carried in before the window start");
            }
            // The observations labelled in [T, E), in recorded order, are one
            // contiguous run; every earlier one is the untouched account.
            std::size_t first = 0;
            int64_t observed = 0;
            auto& sink = engine.report_sink_state_;
            if (sink_window && sink.selected_equity_stream) {
                // All released points were judged only after their final
                // execution edit. Judge the still-editable tail on a copy so
                // failed capture never counts it twice or refuses mid-run.
                auto validation = *sink.selected_equity_stream;
                const auto* held = engine.last_equity_point();
                if (held) validation.write_point(*sink.writer, *held, false);
                validation.finish(*sink.writer, selected_epoch_.counts.window_script_bars, false);
                const uint64_t countable =
                    static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
                const uint64_t sizable = static_cast<uint64_t>(
                    std::numeric_limits<std::size_t>::max() / sizeof(pf_equity_point_t));
                if (validation.observations() >= std::min(countable, sizable))
                    refuse_selected_capture(
                        "selected report view: the observation count exceeds the largest curve");
                observed = static_cast<int64_t>(validation.observations());
            } else {
                // HostRecorded owns its array and may rewrite earlier points.
                // Sink OFF retains the same final-array validation as before.
                const auto& recorded = engine.equity_curve_;
                report::SelectedCaptureLatches validation(
                    window_start, window_end, engine.initial_capital_);
                for (const auto& point : recorded) validation.observe_final(point);
                validation.validate(selected_epoch_.counts.window_script_bars);
                first = static_cast<std::size_t>(validation.first_index());
                observed = static_cast<int64_t>(validation.observations());
            }
            metric_observations = observed;
            if (sink_window) {
                // Match the array builder's count/size refusal before M + 1.
                const uint64_t countable =
                    static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
                const uint64_t sizable = static_cast<uint64_t>(
                    std::numeric_limits<std::size_t>::max() / sizeof(pf_equity_point_t));
                if (static_cast<uint64_t>(observed) >= std::min(countable, sizable))
                    refuse_selected_capture(
                        "selected report view: the observation count exceeds the largest curve");
                metric_equity_len = observed + 1;
                const int64_t window_len =
                    std::min(metric_equity_len, kSelectedPresentationWindowPoints);
                const int64_t interior_len = metric_equity_len - window_len;
                if (sink.selected_equity_stream) {
                    tail.bind(metric_equity_len);
                    const auto prefix = engine.report_sink_equity_scratch_region();
                    const auto* held = engine.last_equity_point();
                    const bool held_in_window = held && held->time_ms >= window_start
                        && held->time_ms < window_end;
                    const int64_t prefix_tail = window_len - (held_in_window ? 1 : 0);
                    if (prefix.point_count + (held_in_window ? 1 : 0) != metric_equity_len)
                        refuse_selected_capture(
                            "native selected report: scratch metric point count differs from capture");
                    report_sink::read_scratch_points(
                        prefix, interior_len, tail.data(), prefix_tail);
                    if (held_in_window) tail[static_cast<std::size_t>(prefix_tail)] = *held;
                } else {
                    const auto& recorded = engine.equity_curve_;
                    metric_curve = std::make_unique<report_sink::ScratchCurveWriter>(sink.scratch_dir);
                    for (int64_t i = 0; i < metric_equity_len; ++i) {
                        const pf_equity_point_t point = i == 0
                            ? pf_equity_point_t{window_start, engine.initial_capital_, 0.0}
                            : recorded[first + static_cast<std::size_t>(i - 1)];
                        tail.append_final(point, [&](const pf_equity_point_t& released) {
                            metric_curve->append(released);
                        });
                    }
                }
                local.equity_curve = tail.data();
                local.equity_curve_len = window_len;
            } else {
                const auto& recorded = engine.equity_curve_;
                report::SelectedEquityCurve curve = report::build_selected_equity_curve(
                    window_start, engine.initial_capital_,
                    observed > 0 ? recorded.data() + first : nullptr, observed);
                metric_equity_len = curve.count;
                local.equity_curve_len = curve.count;
                // The local report owns this sink-off array from here.
                local.equity_curve = curve.points.release();
            }
        } else if (engine.report_sink_state_.equity_scratch) {
            const auto* held = engine.last_equity_point();
            metric_equity_len = engine.report_sink_equity_scratch_region().point_count
                + (held ? 1 : 0);
            metric_observations = metric_equity_len;
            local.equity_curve_len = held ? 1 : 0;
            local.equity_curve = held ? new pf_equity_point_t[1]{*held} : nullptr;
        } else {
            const int64_t n = (int64_t)engine.equity_curve_.size();
            metric_equity_len = n;
            metric_observations = n;
            local.equity_curve_len = n;
            if (n > 0) {
                local.equity_curve = new pf_equity_point_t[n];
                std::copy(engine.equity_curve_.begin(), engine.equity_curve_.end(),
                          local.equity_curve);
            } else {
                local.equity_curve = nullptr;
            }
        }
        if (sink_window) {
            const int64_t window_len = local.equity_curve_len;
            engine.present_report(&local);
#ifndef NDEBUG
            // The hook borrows this bounded window: it may edit or shrink it,
            // but may neither replace its storage nor expose additional points.
            if (local.equity_curve != tail.data() || local.equity_curve_len < 0
                || local.equity_curve_len > window_len)
                refuse_selected_capture(
                    "native selected report: presentation exceeded its tail window");
#endif
            const int64_t cut = window_len - local.equity_curve_len;
            local.equity_curve = nullptr; // borrowed stack storage is never freed
            local.equity_curve_len = metric_equity_len - cut;
            // Metrics keep the full pre-hook count and every edited slot, even
            // when the hook hides part or all of its window from publication.
            auto& sink = engine.report_sink_state_;
            if (sink.selected_equity_stream) {
                const auto* held = engine.last_equity_point();
                const auto& window = selected_epoch_.admitted_window;
                if (held && held->time_ms >= window.start_ms && held->time_ms < window.end_ms)
                    engine.stage_report_sink_equity_point(*held);
                sink.equity_scratch->replace_tail(
                    tail.data(), static_cast<std::size_t>(window_len));
                sink.equity_scratch->flush();
                // One file for recording and metrics. No replay/copy of the
                // immutable prefix, and no second writer batch at capture.
                metric_curve = std::move(sink.equity_scratch);
                sink.equity_tail_stored = false;
            } else {
                tail.emit_final_tail([&](const pf_equity_point_t& point) {
                    metric_curve->append(point);
                });
                metric_curve->flush();
            }
        } else if (selected_epoch_.admitted_selected) {
            engine.present_report(&local);
        } else {
            engine.present_report_equity_tail(&local);
            if (engine.report_sink_state_.equity_scratch)
                engine.stage_report_sink_equity_tail(&local);
        }
        if (sink_trades
            && (local.trades != open_storage || local.trades_len != open_count))
            refuse_selected_capture(
                "native sink report: presentation changed its open-lot view");
        // Freeze metrics with the final presentation. Reads copy this block;
        // they never walk the curve or consult mutable execution fields again.
        // Keep the pre-hook metric count, including a hidden presented suffix.
        if (selected_epoch_.admitted_selected) {
            if (metric_curve) {
                const metrics::SpillCurve curve(metric_curve->region());
                const auto& window = selected_epoch_.admitted_window;
                report::SelectedCaptureLatches final_values(
                    window.start_ms, window.end_ms, engine.initial_capital_);
                if (closed_trade_report_)
                    final_values.note_trade(closed_trade_report_->first_entry_time);
                for (const auto& row : engine.trades_)
                    final_values.note_trade(row.entry_time);
                for (int i = 0; i < local.trades_len; ++i)
                    final_values.note_trade(local.trades[i].entry_time);
                for (const auto& lot : engine.pyramid_entries_)
                    final_values.note_open_lot(lot.time);
                // The anchor is not an observation. Judge every final metric
                // observation, including the suffix hidden by a shrink, before
                // a fold can encounter an invalid presented coordinate.
                for (int64_t i = 1; i < metric_equity_len; ++i)
                    final_values.observe_final(curve[i]);
                final_values.validate(selected_epoch_.counts.window_script_bars);
                internal::compute_selected_report_metrics(
                    local.metrics, local.trades, local.trades_len, curve, metric_equity_len,
                    local.net_profit, engine.initial_capital_, engine.chart_timezone_,
                    selected_first_open_, selected_last_close_,
                    engine.bars_in_market_, metric_observations);
                engine.observe_metrics_curve_v1(curve, metric_equity_len, &local.metrics.equity);
            } else {
                internal::compute_report_metrics(
                    local.metrics, local.trades, local.trades_len,
                    local.equity_curve, metric_equity_len, local.net_profit,
                    engine.initial_capital_, engine.chart_timezone_,
                    selected_first_open_, selected_last_close_,
                    engine.bars_in_market_, metric_observations);
                engine.observe_metrics_curve_v1(
                    local.equity_curve, metric_equity_len, &local.metrics.equity);
            }
        } else if (engine.report_sink_state_.equity_scratch) {
            engine.compute_report_sink_metrics(&local, metric_equity_len,
                engine.cache_policy_for_run().equity_curve_pages);
        } else {
            internal::compute_report_metrics(
                local.metrics, local.trades, local.trades_len,
                local.equity_curve, metric_equity_len, local.net_profit,
                engine.initial_capital_, engine.chart_timezone_,
                engine.first_bar_open_, engine.current_bar_.close, engine.bars_in_market_);
            engine.observe_metrics_curve_v1(
                local.equity_curve, metric_equity_len, &local.metrics.equity);
        }
        if (sink_trades && (selected_epoch_.admitted_selected
            || !engine.report_sink_state_.equity_scratch)) {
            engine.compute_report_sink_trade_metrics(
                &local, open_storage, open_count);
        }
        // Omitted rows must never publish empty trade metrics. Judge after
        // the sink fold, which supplies trade metrics without resident rows.
        if (engine.report_mode_ != ReportMode::FULL
            && local.metrics.all.num_trades != local.total_trades)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "summary trade metrics differ from the logical trade count");
        if (sink_trades) {
            // The sink view is borrowed for in-place range-end edits only.
            // Its count is bounded by the open lots; no history may be exposed.
            if (!sink_window && engine.report_sink_state_.equity_scratch) {
                if (local.equity_curve_len > 0) ordinary_tail = local.equity_curve[0];
                delete[] local.equity_curve;
                local.equity_curve = nullptr;
            }
        }
    } catch (...) {
        if (sink_trades) local.trades = open_storage;
        if (sink_window) local.equity_curve = nullptr;
        BacktestEngine::free_report(&local);
        throw;
    }
    drop_presentation();
    if (sink_trades) {
        presentation_open_trades_.reset(local.trades);
        presentation_open_trades_len_ = local.trades_len;
        presentation_sink_trades_ = true;
        presentation_equity_tail_ = ordinary_tail;
        local.trades = nullptr;
        local.trades_len = 0;
    }
    presentation_ = local;
    presentation_metric_equity_len_ = metric_equity_len;
    presentation_metric_observations_ = metric_observations;
    presentation_metric_curve_ = std::move(metric_curve);
    presentation_ready_ = true;
}

// The report read's reentry barrier (declared beside rows_are_current): asked
// before the row gate. The slot is read in place and nothing is created; a read
// from inside a capture or an observer call is refused whole, latched for the
// terminal helper, and never reaches present_report again.
bool NativeExecutionConsumer::refuse_report_in_dispatch(const BacktestEngine& engine,
                                                        ReportC* out) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (consumer == nullptr || !consumer->selected_epoch_.dispatching) return false;
    consumer->selected_epoch_.dispatch_reentry_refused = true;
    *out = ReportC{};
    return true;
}

// A generation admitted with an observer that has closed: Sealed (it failed, or
// the observer or the receipt did) or Results. Its boundary is behind it, so a
// report read must never dispatch the host's present_report again, selected
// window or not.
bool NativeExecutionConsumer::observed_epoch_sealed() const noexcept {
    const std::uint32_t phase = selected_epoch_.observation.phase;
    return selected_epoch_.phase_observed && (phase == kEpochSealed || phase == kEpochResults);
}

// The capture may be published only for the generation that opened its results:
// phase Results with no fault, the capture ready and its results open. A
// failed, aborted or observer-faulted generation is Sealed and holds neither.
bool NativeExecutionConsumer::capture_readable() const noexcept {
    return presentation_ready_ && selected_results_open_
        && selected_epoch_.observation.phase == kEpochResults
        && selected_epoch_.observation.fault_stage == kEpochFaultNone;
}

bool NativeExecutionConsumer::report_sink_open_trades(
        const BacktestEngine& engine, const TradeC*& rows, int& count) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (!consumer || !consumer->capture_readable() || !consumer->presentation_sink_trades_)
        return false;
    rows = consumer->presentation_open_trades_.get();
    count = consumer->presentation_open_trades_len_;
    return true;
}

// The selected-window report (declared beside rows_are_current). The slot is
// read in place, as selected_query_closed reads it, and no consumer is ever
// created or asked for: a copied value has none and reads the empty report.
// Two engines are served from here: one with closed selected provenance, and one
// with no provenance (the OFF value of the slot) whose latest generation was
// admitted with an observer and has closed -- observer-only, whose state-hash
// queries stay open. Everything else, a handle that never opted in and a
// generation admitted with neither a window nor an observer included, returns
// false and reports exactly as it always did.
bool NativeExecutionConsumer::fill_selected_report(const BacktestEngine& engine,
                                                   ReportC* out) {
    const auto& slot = engine.execution_consumer_slot_;
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(slot.ptr.get());
    if (slot.native) {
        if (consumer == nullptr) return false;
        if (!consumer->observed_epoch_sealed()) {
            if (!consumer->streams_closed_rows(engine)) return false;
            consumer->fill_streamed_report(engine, out);
            return true;
        }
    } else if (!selected_query_closed(engine)) {
        return false;
    }
    if (consumer == nullptr || !consumer->capture_readable()) {
        *out = ReportC{};
        return true;
    }

    // The capture's scalars come across by value; array pointers start null,
    // so a throw frees only storage this call allocated. A sink's E records
    // already exist; metrics were frozen at capture.
    // Sink-off reads copy both arrays; sink reads return the frozen scalars.
    // present_report is never called at read.
    const ReportC& captured = consumer->presentation_;
    const bool scratch_equity = consumer->presentation_sink_equity_written_;
    const bool sink_equity = scratch_equity
        && (engine.report_sink_state_.enabled || engine.report_sink_state_.receipt.complete);
    const bool ordinary_sink = !consumer->selected_epoch_.admitted_selected
        && engine.report_sink_state_.equity_scratch != nullptr;
    const bool captured_sink_trades = consumer->presentation_sink_trades_;
    const bool sink_trades = captured_sink_trades
        && (engine.report_sink_state_.enabled || engine.report_sink_state_.receipt.complete);
    const bool borrow_captured_trades = !captured_sink_trades && engine.report_sink_state_.enabled;
    // The presentation may publish a different length than metrics use.
    // Sink-off storage covers their maximum; a sink reads the presented
    // metric scratch region. The captured lengths keep their preexisting
    // roles even when a custom presentation shrinks the published curve.
    const int64_t metric_equity_len = consumer->presentation_metric_equity_len_;
    const int64_t equity_storage_len = std::max(captured.equity_curve_len, metric_equity_len);
    ReportC local = captured;
    local.trades = nullptr;
    local.security_diag = nullptr;
    local.trace = nullptr;
    local.trace_names = nullptr;
    local.equity_curve = nullptr;
    local.broker_state_hash = nullptr;
    try {
        if (captured_sink_trades && !sink_trades) {
            // Removing the sink explicitly requests an array again. Rebuild
            // closed rows from the ledger and preserve the one presented open
            // view without calling the hook a second time.
            engine.fill_trades_section(&local);
            if (consumer->presentation_open_trades_len_ > 0) {
                std::copy_n(consumer->presentation_open_trades_.get(),
                    consumer->presentation_open_trades_len_,
                    local.trades + engine.trades_.size());
            }
            local.net_profit = captured.net_profit;
            local.total_trades = captured.total_trades;
        } else if (captured.trades != nullptr && captured.trades_len > 0) {
            // A sink installed AFTER a sink-off capture can use that immutable
            // array directly for metrics too. Only sink-off callers own a copy.
            if (borrow_captured_trades) local.trades = captured.trades;
            else {
                local.trades = new TradeC[captured.trades_len];
                std::copy(captured.trades, captured.trades + captured.trades_len, local.trades);
            }
        }
        if (captured.equity_curve != nullptr && equity_storage_len > 0
            && !sink_equity && !ordinary_sink) {
            local.equity_curve = new pf_equity_point_t[equity_storage_len];
            std::copy(captured.equity_curve, captured.equity_curve + equity_storage_len,
                      local.equity_curve);
        }
        if (scratch_equity && !sink_equity && equity_storage_len > 0) {
            // Removing the sink explicitly requests the compatibility array.
            // The frozen metrics need no point source at report read.
            const auto curve = consumer->make_selected_metric_curve();
            if (equity_storage_len > curve.size())
                refuse_selected_capture("native selected report: published curve exceeds scratch storage");
            local.equity_curve = new pf_equity_point_t[equity_storage_len];
            for (std::int64_t i = 0; i < equity_storage_len; ++i)
                local.equity_curve[i] = curve[i];
        }
        if (borrow_captured_trades) {
            local.trades = nullptr;
            local.trades_len = 0;
        }
        engine.fill_security_diag_section(&local);
        engine.fill_trace_section(&local);
        const int64_t hn = (int64_t)engine.broker_state_hashes_.size();
        local.broker_state_hash_len = hn;
        local.broker_state_hash = hn > 0 ? new uint64_t[hn] : nullptr;
        if (hn > 0) {
            std::copy(engine.broker_state_hashes_.begin(), engine.broker_state_hashes_.end(),
                      local.broker_state_hash);
        }
    } catch (...) {
        if (borrow_captured_trades) local.trades = nullptr;
        BacktestEngine::free_report(&local);
        throw;
    }
    if (sink_equity || ordinary_sink) local.equity_curve_len = 0;
    *out = local;
    return true;
}

// The observer and selected-window accessors (declared beside
// fill_selected_report; pineforge/execution_observer.h and selected_window.h
// are their C faces). This is the storage and the four bridges, not the
// lifecycle: nothing here mints a counter, moves a phase, admits a run,
// captures, seals or calls an observer, so a consumer answers as a fresh one
// does until the lifecycle writes selected_epoch_.
//
// Whether a setter must refuse as nonquiescent: the barriers the begin and
// attempt paths already keep, the epoch's own dispatch flag, and the persisted
// phases that say a run is Executing (1) or Capturing (2). A Sealed (3) or
// Results (4) phase alone is not busy: that generation is over, and a setter
// writes only the pending state. A refusal on this answer is an ordinary
// accessor refusal -- it latches no failure and rewrites no outcome.
bool NativeExecutionConsumer::selected_epoch_busy() const noexcept {
    return preparing_begin_ || in_callback_ || processing_input_ || in_attempt_call_
        || running_spec_ != nullptr || std::holds_alternative<NativeRunning>(state_)
        || selected_epoch_.dispatching
        || selected_epoch_.observation.phase == 1 || selected_epoch_.observation.phase == 2;
}

// The setters' gate (declared with selected_epoch_). The consumer is looked up
// in the slot first; only a descriptor to store may bind a missing one, through
// the engine's own lazy path, and a throw there leaves the slot as it was.
int NativeExecutionConsumer::gate_selected_setter(BacktestEngine* engine, bool bind_missing,
                                                  NativeExecutionConsumer** out) noexcept {
    *out = nullptr;
    if (engine->execution_contract() != PF_EXECUTION_CONTRACT_NATIVE_MARKET_V1) return -2;
    auto* consumer =
        static_cast<NativeExecutionConsumer*>(engine->execution_consumer_slot_.ptr.get());
    if (consumer == nullptr) {
        if (!bind_missing) return 0;
        try {
            consumer = static_cast<NativeExecutionConsumer*>(&engine->execution_consumer());
        } catch (...) {
            return -4;
        }
    }
    if (consumer->selected_epoch_busy()) return -3;
    *out = consumer;
    return 0;
}

// Only a descriptor of exactly this layout is copied (size and version are read
// first), the copy is judged whole, and the stored descriptor is replaced by one
// assignment of that same copy after every refusal has been passed, so a refusal
// leaves the registration as it was. A null descriptor stores a zero one and
// clears the flag; it never touches phase_observed.
int NativeExecutionConsumer::set_execution_observer_v1(
    BacktestEngine* engine, const pf_execution_observer_v1* observer) noexcept {
    if (engine == nullptr) return -1;
    pf_execution_observer_v1 next{};
    if (observer != nullptr) {
        if (observer->struct_size != sizeof(pf_execution_observer_v1) || observer->version != 1)
            return -1;
        next = *observer;
        if (next.before_results == nullptr) return -1;
        // Refuse either SUMMARY_ONLY mode before binding or replacing an observer.
        // Only the pending legacy mode configures the next run.
        if (engine->report_mode_ == ReportMode::SUMMARY_ONLY
            || engine->pending_equity_report_mode() == ReportMode::SUMMARY_ONLY)
            return -2;
    }
    NativeExecutionConsumer* consumer = nullptr;
    const int refusal = gate_selected_setter(engine, observer != nullptr, &consumer);
    if (refusal != 0) return refusal;
    // No consumer and nothing to store: a clear of nothing, accepted as it is.
    if (consumer == nullptr) return 0;
    consumer->selected_epoch_.observer = next;
    consumer->selected_epoch_.observer_registered = observer != nullptr;
    return 0;
}

// The slot is read in place: a missing consumer reads as a fresh one, and no
// consumer is created. The snapshot is built in a local and assigned once.
int NativeExecutionConsumer::execution_observation_v1(
    const BacktestEngine* engine, pf_execution_observation_v1* out) noexcept {
    if (engine == nullptr || out == nullptr) return -1;
    if (out->struct_size != sizeof(pf_execution_observation_v1) || out->version != 1) return -1;
    pf_execution_observation_v1 local{};
    local.struct_size = static_cast<std::uint32_t>(sizeof local);
    local.version = 1;
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine->execution_consumer_slot_.ptr.get());
    if (consumer != nullptr) local = consumer->selected_epoch_.observation;
    *out = local;
    return 0;
}

// Same discipline as the observer setter, with the window's structural bounds
// (calendar alignment and supplied feeds are the harness's preflight). Only T
// and E are taken from the caller; the stored descriptor's header is the native
// one. Clearing never touches admitted_selected.
int NativeExecutionConsumer::set_selected_window_v1(
    BacktestEngine* engine, const pf_selected_window_config_v1* config) noexcept {
    if (engine == nullptr) return -1;
    pf_selected_window_config_v1 next{};
    if (config != nullptr) {
        if (config->struct_size != sizeof(pf_selected_window_config_v1) || config->version != 1)
            return -1;
        // JSON-safe integer milliseconds, T < E: 2^53 - 1 is the largest integer
        // a double, and so a JSON number, holds exactly.
        constexpr std::int64_t kJsonSafeMs = 9007199254740991LL;
        const std::int64_t start_ms = config->start_ms;
        const std::int64_t end_ms = config->end_ms;
        if (start_ms < -kJsonSafeMs || start_ms >= end_ms || end_ms > kJsonSafeMs) return -1;
        next.struct_size = static_cast<std::uint32_t>(sizeof next);
        next.version = 1;
        next.start_ms = start_ms;
        next.end_ms = end_ms;
    }
    NativeExecutionConsumer* consumer = nullptr;
    const int refusal = gate_selected_setter(engine, config != nullptr, &consumer);
    if (refusal != 0) return refusal;
    if (consumer == nullptr) return 0;
    consumer->selected_epoch_.pending_window = next;
    consumer->selected_epoch_.window_configured = config != nullptr;
    return 0;
}

// Latest-attempt access, not the explicit stream snapshot. The counts are
// readable only while the latest attempt owns successful selected results: the
// configuration was admitted, the capture is ready and open, the latest call
// began, and the observation reads phase Results with outcome ResultsOpen for a
// generation that is both the latest and this attempt's, under the serial that
// owns the epoch. Anything else is -2 with the caller's output untouched. The
// three identities are overwritten from the same observation that was judged,
// so the snapshot is one.
int NativeExecutionConsumer::selected_window_counts_v1(
    const BacktestEngine* engine, pf_selected_window_counts_v1* out) noexcept {
    if (engine == nullptr || out == nullptr) return -1;
    if (out->struct_size != sizeof(pf_selected_window_counts_v1) || out->version != 1) return -1;
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine->execution_consumer_slot_.ptr.get());
    if (consumer == nullptr) return -2;
    const NativeSelectedEpoch& epoch = consumer->selected_epoch_;
    const pf_execution_observation_v1& seen = epoch.observation;
    if (!epoch.admitted_selected || !consumer->selected_results_open_
        || !consumer->presentation_ready_ || !consumer->batch_current_
        || seen.phase != 4 || seen.attempt_outcome != 4
        || seen.run_generation == 0 || seen.attempt_generation != seen.run_generation
        || seen.attempt_serial != epoch.owner_serial) {
        return -2;
    }
    pf_selected_window_counts_v1 local = epoch.counts;
    local.run_generation = seen.run_generation;
    local.attempt_serial = seen.attempt_serial;
    local.attempt_generation = seen.attempt_generation;
    *out = local;
    return 0;
}

// The source adapter's reads (declared with the accessors above). The slot is
// read in place; the configuration is copied only when its flag says it exists.
bool NativeExecutionConsumer::selected_window_pending(
    const BacktestEngine& engine, pf_selected_window_config_v1* out) noexcept {
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get());
    if (out == nullptr || consumer == nullptr || !consumer->selected_epoch_.window_configured)
        return false;
    *out = consumer->selected_epoch_.pending_window;
    return true;
}

bool NativeExecutionConsumer::selected_window_admitted(
    const BacktestEngine& engine, pf_selected_window_config_v1* out) noexcept {
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get());
    if (out == nullptr || consumer == nullptr || !consumer->selected_epoch_.admitted_selected)
        return false;
    *out = consumer->selected_epoch_.admitted_window;
    return true;
}

// The C exports' bridges, in the engine epoch for c_abi.cpp to declare as it
// does native_selected_query_closed. The shims validate, allocate and catch
// nothing: all of it is above, so no exception crosses C.
int native_set_execution_observer_v1(BacktestEngine* engine,
                                     const pf_execution_observer_v1* observer) noexcept {
    return NativeExecutionConsumer::set_execution_observer_v1(engine, observer);
}

int native_execution_observation_v1(const BacktestEngine* engine,
                                    pf_execution_observation_v1* out) noexcept {
    return NativeExecutionConsumer::execution_observation_v1(engine, out);
}

int native_set_selected_window_v1(BacktestEngine* engine,
                                  const pf_selected_window_config_v1* config) noexcept {
    return NativeExecutionConsumer::set_selected_window_v1(engine, config);
}

int native_selected_window_counts_v1(const BacktestEngine* engine,
                                     pf_selected_window_counts_v1* out) noexcept {
    return NativeExecutionConsumer::selected_window_counts_v1(engine, out);
}

metrics::MetricsStreamingStatusV1 BacktestEngine::admit_metrics_plain_v1(
        const MetricsPlainInputsV1& inputs, const metrics::MetricsExtentPlanV1& plan,
        metrics::MetricsExtentReceiptV1* out) {
    using namespace metrics;
    if (report_sink_setter_status() != 0) return MetricsStreamingStatusV1::Busy;
    std::uint64_t failed = 0;
    const auto require = [&](bool yes, unsigned bit) {
        if (!yes) failed |= 1ULL << bit;
    };
    // Stable input bits in declaration order, followed by invocation order.
    // Missing metadata is NO, never evidence of an ordinary presenter.
    const auto* d = inputs.declaration;
    require(d != nullptr, 0);
    const bool versioned = d && d->struct_size == sizeof(*d) && d->version == 1;
    require(versioned, 1);
    require(inputs.module_contract_bound == 1, 2);
    require(versioned && d->builtin_presenter == 1, 3);
    require(versioned && d->builtin_marks == 1, 4);
    require(versioned && d->builtin_scheduler == 1, 5);
    require(versioned && d->security_sites == 0, 6);
    require(versioned && d->lower_tf_sites == 0, 7);
    require(versioned && d->magnifier_declared == 0, 8);
    require(versioned && d->calculation_trigger <= 1, 9);
    require(versioned && d->calc_on_every_history_tick == 0, 10);
    require(inputs.historical_batch == 1, 11);
    require(inputs.equal_resolved_timeframes == 1, 12);
    require(inputs.timeframe_undetected == 0, 13);
    require(inputs.begin_bar_magnifier == 0, 14);
    require(inputs.intrabar_none == 1, 15);
    require(inputs.pending_selected_window == 0, 16);
    require(inputs.admitted_selected_window == 0, 17);
    require(inputs.realtime_tail == 0, 18);
    require(inputs.probe_suppress_tail_logic == 0, 19);
    require(inputs.builtin_host_marks == 1, 20);
    require(inputs.feed_tolerant_passthrough == 1, 21);
    require(inputs.calculation_trigger <= 1, 22);
    require(inputs.final_admitted_view_bound == 1, 23);
    auto& s = metrics_streaming_;
    s.pending_plan = plan;
    s.pending_plain = failed == 0;
    s.pending_failed_plain_inputs = failed;
    s.prepared = false;
    MetricsExtentReceiptV1 receipt;
    receipt.extent_plan = plan;
    receipt.plain_subset = s.pending_plain ? 1u : 0u;
    receipt.failed_plain_inputs = failed;
    receipt.streaming_sharpe = s.configuration.streaming_sharpe;
    receipt.metrics_needed = s.configuration.metrics_needed;
    receipt.route = MetricsRatioRouteV1::LegacyActualCurve;
    receipt.route_reason = s.pending_plain ? MetricsRouteReasonV1::NoRecoveryProof
                                          : MetricsRouteReasonV1::PlainNo;
    if (!s.active) s.receipt = receipt;
    if (out) *out = receipt;
    return MetricsStreamingStatusV1::Ok;
}

// Report-tail helpers share the consumer's engine epoch.
// Keep them in this scope so their definitions have the header's ABI owner.

pf_equity_point_t* BacktestEngine::last_equity_point() noexcept {
    return equity_curve_.empty() ? nullptr : &equity_curve_.back();
}

const pf_equity_point_t* BacktestEngine::last_equity_point() const noexcept {
    return equity_curve_.empty() ? nullptr : &equity_curve_.back();
}

metrics::ScratchCurveRegion BacktestEngine::report_sink_equity_scratch_region() const {
    const auto& sink = report_sink_state_;
    if (!sink.equity_scratch) return {-1, 0, 0};
    auto prefix = sink.equity_scratch->region();
    if (sink.equity_tail_stored) --prefix.point_count;
    return prefix;
}

void NativeExecutionConsumer::restore_report_sink_equity_curve(BacktestEngine& engine) {
    if (!engine.report_sink_state_.equity_scratch) return;
    // A selected generation owns only its window in scratch, never the full
    // execution history. Its completed capture owns the metric snapshot.
    if (engine.report_sink_state_.selected_equity_stream) return;
    const auto prefix = engine.report_sink_equity_scratch_region();
    const auto* held = engine.last_equity_point();
    const std::int64_t count = prefix.point_count + (held ? 1 : 0);
    std::vector<pf_equity_point_t> restored(static_cast<std::size_t>(count));
    report_sink::read_scratch_points(prefix, 0, restored.data(), prefix.point_count);
    if (held) restored.back() = *held;

    auto* consumer = static_cast<NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get());
    const bool captured = consumer && consumer->presentation_ready_
        && !consumer->selected_epoch_.admitted_selected;
    std::unique_ptr<pf_equity_point_t[]> captured_curve;
    if (captured) {
        if (consumer->presentation_metric_equity_len_ != count)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "ordinary sink capture differs from its restored equity curve");
        if (count > 0) {
            captured_curve = std::make_unique<pf_equity_point_t[]>(static_cast<std::size_t>(count));
            std::copy(restored.begin(), restored.end(), captured_curve.get());
            // The bounded observer capture owns its presented tail inline.
            captured_curve[count - 1] = consumer->presentation_equity_tail_;
        }
    }
    // All allocations and reads succeeded. Publish both arrays atomically
    // with respect to exceptions. Sink removal does not invoke this bridge.
    engine.equity_curve_.swap(restored);
    if (captured) {
        delete[] consumer->presentation_.equity_curve;
        consumer->presentation_.equity_curve = captured_curve.release();
        consumer->presentation_.equity_curve_len = count;
    }
}

void BacktestEngine::store_equity_point(const pf_equity_point_t& point) {
    if (report_replay_state()) record_report_replay_point(point);
    if (report_sink_state_.equity_scratch && !equity_curve_.empty())
        equity_curve_.back() = point;
    else
        equity_curve_.push_back(point);
    if (report_sink_state_.equity_scratch) report_sink_state_.equity_tail_stored = false;
}
bool BacktestEngine::prepare_equity_point() {
    const auto* held = last_equity_point();
    auto& sink = report_sink_state_;
    if (!held || !sink.enabled || !sink.writer) return held == nullptr;
    pf_selected_window_config_v1 window{};
    const bool selected = NativeExecutionConsumer::selected_window_admitted(*this, &window);
    // HostRecorded still owns its series; it never calls the kernel recorder.
    if (selected && !sink.selected_equity_stream) return false;
    try {
        if (selected) {
            sink.selected_equity_stream->write_point(*sink.writer, *held, false);
#ifndef NDEBUG
            auto& reference = sink.selected_released_extremes;
            const double equity = held->equity;
            if (equity > reference[0]) reference[0] = reference[1] = equity;
            if (equity < reference[1]) reference[1] = equity;
            const double drawdown = reference[0] - equity;
            if (drawdown > reference[2]) reference[2] = drawdown;
            const double runup = equity - reference[1];
            if (runup > reference[3]) reference[3] = runup;
#endif
        }
        if (sink.equity_scratch && (!selected
            || (held->time_ms >= window.start_ms && held->time_ms < window.end_ms)))
            stage_report_sink_equity_point(*held);
        // Selected E bytes are published only after the W-point presentation.
        if (!selected) {
            sink.writer->write_e(*held);
            ++sink.receipt.count_e;
            if (report_replay_state()) write_report_replay_equity(*held);
        }
    } catch (const report_sink::WriterError& error) {
        sink.writer.reset();
        throw coded<std::runtime_error>(error.run_failure(), error.what());
    } catch (...) {
        sink.writer.reset();
        throw;
    }
    return false;
}
void BacktestEngine::fold_report_equity_extreme(double equity) {
    if (report_sink_state_.enabled) {
        auto& prefix = report_sink_state_.equity_prefix;
        prefix[0] = max_equity_;
        prefix[1] = min_equity_;
        prefix[2] = max_drawdown_;
        prefix[3] = max_runup_;
    }
    fold_equity_extreme(equity);
}

void BacktestEngine::refold_equity_tail() {
    metrics_streaming_.receipt_final = false;
    sync_metrics_streaming_held_v1();
    if (refold_summary_equity_tail()) return;
    if (report_sink_state_.enabled
        && (last_equity_point() || report_sink_state_.equity_scratch)) {
        if (const auto* held = last_equity_point()) {
            const auto& prefix = report_sink_state_.equity_prefix;
            max_equity_ = prefix[0];
            min_equity_ = prefix[1];
            max_drawdown_ = prefix[2];
            max_runup_ = prefix[3];
            fold_equity_extreme(held->equity);
        } else {
            max_equity_ = min_equity_ = initial_capital_;
            max_drawdown_ = max_runup_ = 0.0;
        }
#ifndef NDEBUG
        const double incremental[] = {max_equity_, min_equity_, max_drawdown_, max_runup_};
        if (report_sink_state_.selected_equity_stream) {
            double reference[4];
            std::copy_n(report_sink_state_.selected_released_extremes, 4, reference);
            if (const auto* held = last_equity_point()) {
                const double equity = held->equity;
                if (equity > reference[0]) reference[0] = reference[1] = equity;
                if (equity < reference[1]) reference[1] = equity;
                const double drawdown = reference[0] - equity;
                if (drawdown > reference[2]) reference[2] = drawdown;
                const double runup = equity - reference[1];
                if (runup > reference[3]) reference[3] = runup;
            }
            if (std::memcmp(incremental, reference, sizeof incremental) != 0)
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                    "report sink tail fold differs from full equity walk");
        } else if (report_sink_state_.equity_scratch) {
            report_sink::check_scratch_equity_extremes(
                report_sink_equity_scratch_region(), last_equity_point(),
                initial_capital_, incremental);
        } else {
            // HostRecorded retains its host-owned full-array contract.
            max_equity_ = initial_capital_;
            min_equity_ = initial_capital_;
            max_drawdown_ = 0.0;
            max_runup_ = 0.0;
            for (const auto& point : equity_curve_) fold_equity_extreme(point.equity);
            const double reference[] = {max_equity_, min_equity_, max_drawdown_, max_runup_};
            if (std::memcmp(incremental, reference, sizeof incremental) != 0)
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                    "report sink tail fold differs from full equity walk");
        }
#endif
        return;
    }
    max_equity_ = initial_capital_;
    min_equity_ = initial_capital_;
    max_drawdown_ = 0.0;
    max_runup_ = 0.0;
    for (const auto& point : equity_curve_) fold_equity_extreme(point.equity);
}

void BacktestEngine::present_report_equity_tail(ReportC* out) const {
    if (!report_sink_state_.enabled || out->equity_curve_len == 0) {
        present_report(out);
        return;
    }
    auto* const curve = out->equity_curve;
    const auto count = out->equity_curve_len;
    pf_equity_point_t presented = curve[count - 1];
    out->equity_curve = &presented;
    out->equity_curve_len = 1;
    try {
        present_report(out);
    } catch (...) {
        out->equity_curve = curve;
        out->equity_curve_len = count;
        throw;
    }
    // Only the report's owned copy receives presentation edits. The engine
    // point, its prefix and its four extrema retain their execution values.
    curve[count - 1] = presented;
    out->equity_curve = curve;
    out->equity_curve_len = count;
}

// Walk the FINAL recorded values through the selected latches.
// Presentation edits only the capture's bounded independent tail; the full
// metric curve is already in private scratch. E emission reads it in bounded
// chunks; the engine's held point is never edited by presentation.

bool NativeExecutionConsumer::selected_sink_equity_written(
        const BacktestEngine& engine) const noexcept {
    return presentation_sink_equity_written_ && engine.report_sink_state_.enabled
        && engine.report_sink_state_.writer != nullptr;
}

bool NativeExecutionConsumer::capture_selected_sink(BacktestEngine& engine) {
    auto& sink = engine.report_sink_state_;
    if (!selected_epoch_.admitted_selected || !sink.enabled) return false;
    if (!sink.writer || sink.receipt.complete)
        refuse_selected_capture("native selected report: no active report sink at capture");
    try {
        // Preserve the pre-hook refusal order and the single presentation.
        // The kernel recorder already owns the scratch prefix; capture stages
        // its edited suffix and transfers that writer to the metric snapshot.
        capture_presentation(engine);
        if (!presentation_metric_curve_)
            refuse_selected_capture("native selected report: scratch metric curve is missing");
        const auto region = presentation_metric_curve_->region();
        if (region.point_count != presentation_metric_equity_len_)
            refuse_selected_capture(
                "native selected report: scratch metric point count differs from capture");
        // One stack batch, independent of M. Avoid retaining a second heap
        // cache alongside the scratch writer during the measured capture.
        std::array<pf_equity_point_t, report_sink::kScratchWindowPoints> batch;
        int64_t batch_first = 0;
        int64_t batch_count = 0;
        const auto point_at = [&](int64_t index) {
            if (index < batch_first || index - batch_first >= batch_count) {
                batch_first = index;
                batch_count = std::min<int64_t>(
                    region.point_count - index, report_sink::kScratchWindowPoints);
                report_sink::read_scratch_points(region, batch_first, batch.data(), batch_count);
            }
            return batch[static_cast<std::size_t>(index - batch_first)];
        };
        const auto& window = selected_epoch_.admitted_window;
        report::SelectedReportStream stream(window.start_ms, window.end_ms,
                                            engine.initial_capital_);
        if (closed_trade_report_)
            stream.note_trade(closed_trade_report_->first_entry_time);
        for (const auto& row : engine.trades_)
            stream.note_trade(row.entry_time);
        for (int i = 0; i < presentation_open_trades_len_; ++i)
            stream.note_trade(presentation_open_trades_[i].entry_time);
        for (const auto& lot : engine.pyramid_entries_)
            stream.note_open_lot(lot.time);

        // Pre-T/gap/count validation already finished before presentation.
        // Recheck the final presented observations as L17b did; only the
        // scratch metric points are needed, never the execution vector.
        for (int64_t i = 1; i < presentation_metric_equity_len_; ++i)
            stream.write_point(*sink.writer, point_at(i), false);
        stream.finish(*sink.writer, selected_epoch_.counts.window_script_bars, false);
        // Validation uses the final observations; publication uses the exact
        // presented prefix, including the anchor even for M = 0 or M = 1.
        for (int64_t i = 0; i < presentation_.equity_curve_len; ++i) {
            sink.writer->write_e(point_at(i));
            if (engine.report_replay_state()) engine.write_report_replay_equity(point_at(i));
            ++sink.receipt.count_e;
        }
        presentation_sink_equity_written_ = true;
        // L6b-1 finishes T and the trailer at the successful report fill. An
        // observer fault after this capture therefore cannot publish a trailer.
    } catch (const report_sink::WriterError& error) {
        sink.writer.reset();
        throw coded<std::runtime_error>(error.run_failure(), error.what());
    } catch (...) {
        sink.writer.reset();
        throw;
    }
    return true;
}

// The only source factory over the scratch owner.
// The region is the FINAL selected metric curve, independent of the sink's
// published E count. Its descriptor remains live across repeated report reads.
metrics::SpillCurve NativeExecutionConsumer::make_selected_metric_curve() const {
    if (!presentation_metric_curve_)
        refuse_selected_capture("native selected report: scratch metric curve is missing");
    const auto region = presentation_metric_curve_->region();
    if (region.point_count != presentation_metric_equity_len_)
        refuse_selected_capture("native selected report: scratch metric point count differs from capture");
    return metrics::SpillCurve(region);
}

namespace {
// Seal-time wire projection consumes the same TradeC view as the finalizer.
// Identity strings stay on Trade and are consumed by write_t.
template<class Result, class Row>
Result closed_trade_record(const Row& row) {
    Result result{};
    result.entry_time = row.entry_time;
    result.exit_time = row.exit_time;
    result.entry_price = row.entry_price;
    result.exit_price = row.exit_price;
    result.pnl = row.pnl;
    result.pnl_pct = row.pnl_pct;
    result.is_long = row.is_long ? 1 : 0;
    result.max_runup = row.max_runup;
    result.max_drawdown = row.max_drawdown;
    result.qty = row.qty;
    result.commission = row.commission;
    result.entry_bar_index = row.entry_bar_index;
    result.exit_bar_index = row.exit_bar_index;
    result.open_at_end = row.open_at_end ? 1 : 0;
    return result;
}
} // namespace

bool NativeExecutionConsumer::streams_closed_rows(const BacktestEngine& engine) const noexcept {
    return engine.report_sink_state_.enabled
        && engine.report_sink_state_.trade_history_streamable;
}

// The scratch directory the sink bound at setup (set_report_sink_v1
// resolves a null directory to the sink path's parent); the consumer is the
// friend that may read the private sink state.
const std::string& NativeExecutionConsumer::report_scratch_directory(
        const BacktestEngine& engine) const noexcept {
    return engine.report_sink_state_.scratch_dir;
}

std::size_t NativeExecutionConsumer::closed_rows_sealable(
        const TradeLedger& rows, std::size_t phase_final, std::uint64_t money_folded,
        std::int64_t script_bar_open, std::optional<std::uint64_t> mutable_entry) const {
    const std::size_t base = rows.base();
    if (closed_rows_final_ < base || phase_final < base || money_folded < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade seal fold mark precedes the resident base");
    std::size_t tail = rows.size();
    if (tail > base) {
        --tail;
        while (tail > base && rows[tail - 1].exit_time == rows.back().exit_time) --tail;
    }
    const std::size_t keep_from = tail > base ? tail - 1 : base;
    const auto limit = std::min<std::uint64_t>(
        std::min({keep_from, closed_rows_final_, phase_final}), money_folded);
    std::size_t next = base;
    for (; next < limit; ++next) {
        const Trade& row = rows[next];
        if (row.exit_time >= script_bar_open
            || (mutable_entry && row.entry_incarnation == *mutable_entry)) break;
    }
    return next;
}

void NativeExecutionConsumer::fold_sealed_exit_phase(std::uint8_t phase) {
    if (phase > static_cast<std::uint8_t>(NativePathPhase::Close))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "sealed exit phase is outside NativePathPhase");
    for (auto& seed : sealed_exit_phase_basis_) {
        BrokerStateHashSink f;
        f.h = seed;
        f.u(phase);
        seed = f.h;
    }
}

std::uint64_t NativeExecutionConsumer::replay_sealed_exit_phases(
        std::uint64_t seed) const noexcept {
    const auto residue = static_cast<std::size_t>(seed % 8);
    // For F = the prefix's exact byte fold, F(r + 8*q) = F(r) +
    // q*(F(8)-F(0)) modulo 2^64. Every XOR operand is <8; multiplying
    // and XORing therefore preserve this relation, on either byte order.
    return sealed_exit_phase_basis_[residue]
        + (seed / 8) * (sealed_exit_phase_basis_[8] - sealed_exit_phase_basis_[0]);
}

void NativeExecutionConsumer::write_streamed_trade(
        const BacktestEngine& engine, std::size_t global, const TradeC& row) const {
    auto& sink = engine.report_sink_state_;
    if (!sink.writer || sink.receipt.complete
        || global > static_cast<std::size_t>(std::numeric_limits<int>::max())
        || sink.receipt.count_t != static_cast<std::int64_t>(global))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade sink cursor does not match the global row");
    const auto wire = closed_trade_record<pf_trade_t>(row);
    const Trade& identity = engine.get_report_trade(static_cast<int>(global));
    try {
        sink.writer->write_t(static_cast<std::int64_t>(global) + 1, wire,
            identity.entry_incarnation, engine.closed_trade_close_cause(static_cast<int>(global)),
            identity.entry_id, identity.exit_id, identity.exit_comment);
        if (engine.report_replay_state()) engine.write_report_replay_trade(global, false);
        ++sink.receipt.count_t;
    } catch (const report_sink::WriterError& error) {
        sink.writer.reset();
        const auto failure = coded<std::runtime_error>(error.run_failure(), error.what());
        auto& mutable_engine = const_cast<BacktestEngine&>(engine);
        mutable_engine.last_run_status_ = 1;
        note_run_failure(mutable_engine, failure.what(), classify_run_failure(failure));
        throw failure;
    }
}

void NativeExecutionConsumer::seal_closed_rows(
        BacktestEngine& engine, std::size_t global_end, std::uint64_t exit_phase_digest) {
    const std::size_t base = closed_trade_prefix_.base;
    if (!streams_closed_rows(engine) || !closed_trade_report_
        || engine.trades_.base() != base || global_end < base
        || global_end > engine.trades_.size() || global_end > closed_rows_final_)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade seal is outside the final resident prefix");
    if (global_end == base) return;
    // Materialize the digest before any row disappears, including in Release.
    // Debug's notification folds and final re-walk use this same prefix seed.
    (void)closed_rows_digest(engine.trades_);
    // A seal need not fall in the bounded checkpoint window. Replay from the
    // previous sealed seed rather than retaining one checkpoint per row.
    BrokerStateHashSink prefix_fold;
    prefix_fold.h = closed_trade_prefix_.rows_digest;
    engine.trades_.visit(base, global_end, [&](std::size_t, const Trade& row) {
        fold_closed_row(prefix_fold, row);
        return true;
    });
    const std::uint64_t rows_digest = prefix_fold.h;
    // A failed write leaves the logical prefix and all report folds at the
    // old base. Exact rows remain readable; the sink gets no valid trailer.
    for (std::size_t index = base; index < global_end; ++index)
        write_streamed_trade(engine, index, internal::report_trade_row(engine.trades_[index]));
    internal::ProfitSums sums{closed_trade_prefix_.source_gains, closed_trade_prefix_.source_losses};
    for (std::size_t index = base; index < global_end; ++index) {
        const Trade& row = engine.trades_[index];
        const auto record = internal::report_trade_row(row);
        closed_trade_report_->all.fold(record);
        closed_trade_report_->longs.fold(record);
        closed_trade_report_->shorts.fold(record);
        closed_trade_report_->summary.fold(record);
        closed_trade_report_->first_entry_time =
            std::min(closed_trade_report_->first_entry_time, row.entry_time);
        sums.add(row.pnl);
        engine.fold_trade_percent_prefix(row);
    }
    engine.trades_.seal(global_end);
    if (engine.report_replay_state()) engine.retire_report_replay_trades(global_end);
    const std::size_t checkpoint_base = closed_rows_digested_ - closed_row_prefix_.size();
    if (global_end > checkpoint_base) {
        const auto retired = std::min(global_end - checkpoint_base, closed_row_prefix_.size());
        closed_row_prefix_.erase(closed_row_prefix_.begin(),
                                  closed_row_prefix_.begin() + retired);
    }
    closed_trade_prefix_.base = global_end;
    closed_trade_prefix_.rows_digest = rows_digest;
    closed_trade_prefix_.exit_phase_digest = exit_phase_digest;
    closed_trade_prefix_.source_gains = sums.gains;
    closed_trade_prefix_.source_losses = sums.losses;
    closed_trade_prefix_.pnl = sums.net();
}

void NativeExecutionConsumer::finish_streamed_trade_metrics(
        const BacktestEngine& engine, ReportC* out,
        const TradeC* open_rows, int count) const {
    if (!closed_trade_report_ || engine.trades_.base() != closed_trade_prefix_.base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "streamed trade metrics have no matching sealed prefix");
    // Finish copies after present_report has re-marked the open rows.
    // Iteration visits [base, size()), in global order, without a TradeC array.
    // The sealed prefix, external/resident suffix and open rows enter once.
    auto all = closed_trade_report_->all;
    auto longs = closed_trade_report_->longs;
    auto shorts = closed_trade_report_->shorts;
    const auto fold = [&](const TradeC& row) {
        all.fold(row);
        longs.fold(row);
        shorts.fold(row);
    };
    for (const auto& row : engine.trades_) fold(internal::report_trade_row(row));
    if (open_rows != nullptr || engine.report_mode_ == ReportMode::FULL) {
        // FULL folds exactly the presented rows; a selected capture may
        // deliberately publish none of them even when lots are open.
        for (int index = 0; index < count; ++index) fold(open_rows[index]);
    } else {
        // O1 R12/R13: summary/streamed capture keeps no open-row array. The
        // terminal rows are rebuilt one at a time from their lots, in the same
        // report order, and folded once each.
        if (count != 0)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "streamed trade metrics lost their open rows");
        for (const auto& row : engine.range_end_trades_) fold(internal::report_trade_row(row));
    }
    out->metrics.all = all.finish();
    out->metrics.longs = longs.finish();
    out->metrics.shorts = shorts.finish();
}

void NativeExecutionConsumer::ReportTradeSummary::fold(const TradeC& row) noexcept {
    if (value.nonfinite_t_field == 0) {
        // T wire indices 5..12, also the Python validation order. Preserve
        // the FIRST row/field even when a later row has a lower field index.
        const double fields[] = {row.entry_price, row.exit_price, row.qty, row.pnl,
            row.pnl_pct, row.max_runup, row.max_drawdown, row.commission};
        for (std::size_t field = 0; field < sizeof fields / sizeof fields[0]; ++field) {
            if (!std::isfinite(fields[field])) {
                value.nonfinite_t_field = static_cast<std::int32_t>(field) + 5;
                break;
            }
        }
    }
    // Python max(previous, pnl)/min(previous, pnl) keep the first operand
    // on equality (and unordered comparisons), including either zero sign.
    if (!has_trade) {
        value.best_trade = value.worst_trade = row.pnl;
        has_trade = true;
    } else {
        if (row.pnl > value.best_trade) value.best_trade = row.pnl;
        if (row.pnl < value.worst_trade) value.worst_trade = row.pnl;
    }
    ++value.count_t;
    if (row.pnl > 0.0) ++value.wins;
    if (row.pnl < 0.0) ++value.losses;
    // Keep the exact Python left-fold order over ORIGINAL report P&Ls.
    cumulative += row.pnl;
    if (cumulative > peak) peak = cumulative;
    const double drawdown = cumulative - peak;
    if (drawdown < value.max_drawdown) value.max_drawdown = drawdown;
}

pf_report_sink_summary_v1 NativeExecutionConsumer::finish_report_sink_summary(
        const BacktestEngine& engine, const TradeC* open_rows, int count) const {
    if (engine.trades_.base() != closed_trade_prefix_.base
        || (engine.trades_.base() != 0 && !closed_trade_report_)
        || count < 0 || (count > 0 && !open_rows))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report summary has no matching sealed prefix or open-lot view");
    // Retaining/non-streamable modules have no sealed report accumulator.
    // Both routes resume the same global sequence after presentation.
    auto summary = closed_trade_report_ ? closed_trade_report_->summary : ReportTradeSummary{};
    if (summary.value.count_t != static_cast<std::int64_t>(engine.trades_.base()))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report summary count differs from the sealed trade base");
    for (const auto& row : engine.trades_) summary.fold(internal::report_trade_row(row));
    for (int index = 0; index < count; ++index) summary.fold(open_rows[index]);
    return summary.value;
}

void NativeExecutionConsumer::fill_streamed_report(
        const BacktestEngine& engine, ReportC* out) const {
    ReportC local{};
    try {
        engine.fill_trades_section(&local);
        local.input_bars_processed = engine.diag_input_bars_processed_;
        local.script_bars_processed = engine.diag_script_bars_processed_;
        local.magnifier_sub_bars_total = engine.diag_magnifier_sub_bars_processed_;
        local.magnifier_sample_ticks_total = engine.diag_magnifier_sample_ticks_processed_;
        local.input_tf_seconds = internal::tf_to_clock_seconds(engine.input_tf_);
        local.script_tf_seconds = engine.script_tf_seconds_;
        local.script_tf_ratio = engine.diag_script_tf_ratio_;
        local.needs_aggregation = engine.diag_needs_aggregation_ ? 1 : 0;
        local.bar_magnifier_enabled = engine.bar_magnifier_enabled_ ? 1 : 0;
        engine.fill_metrics_section(&local);
        engine.fill_security_diag_section(&local);
        engine.fill_trace_section(&local);
        // finish_report_sink resumes T at its global cursor, then writes the
        // remaining hashes and trailer. Neither history needs an array copy.
    } catch (...) {
        BacktestEngine::free_report(&local);
        throw;
    }
    *out = local;
}

bool NativeExecutionConsumer::include_batch_script_tail(std::int64_t final_input_ms) {
    batch_script_tail_ = false;
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Batch || run_is_stream_
        || (selected_epoch_.admitted_selected && !script_tf_.is_calendar())) return false;
    const auto input = input_interval_at(final_input_ms);
    if (!input) return false;
    const auto script = script_interval_at(input->open_ms);
    if (!script) return false;
    const bool reaches_end = input->next_period_open_ms >= script->next_period_open_ms
        || (script->last_traded_close_ms > script->eligible_open_ms
            && input->last_traded_close_ms >= script->last_traded_close_ms);
    batch_script_tail_ = !reaches_end;
    return batch_script_tail_;
}

std::optional<std::size_t> NativeExecutionConsumer::batch_script_population(
        const Bar* bars, std::size_t n) const {
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Batch || run_is_stream_
        || script_period_.source
        || !script_tf_.is_calendar() || (n != 0 && !bars)) return std::nullopt;
    std::size_t count = 0;
    std::optional<native_calendar::NativeInterval> input;
    std::optional<native_calendar::NativeInterval> script;
    for (std::size_t i = 0; i < n; ++i) {
        input = input_interval_at(bars[i].timestamp);
        if (!input) return std::nullopt;
        const auto next = script_interval_at(input->open_ms);
        if (!next) return std::nullopt;
        // A later interval seals the preceding aggregate even across a
        // missing input slot. Semantic aliases share the same native bounds.
        if (!script || script->open_ms != next->open_ms) ++count;
        script = next;
    }
    // A pending pre-roll group is sealed at the selected start even if
    // there is no later input (complete_selected_preroll_horizon).
    const bool preroll = script && selected_epoch_.admitted_selected
        && script->open_ms < selected_epoch_.admitted_window.start_ms;
    if (script && !batch_script_tail_ && !preroll) {
        // A confirmed calendar input has its actual month/session close;
        // no fixed-seconds projection or request cursor can supply it.
        const bool reaches_end = input->next_period_open_ms >= script->next_period_open_ms
            || (script->last_traded_close_ms > script->eligible_open_ms
                && input->last_traded_close_ms >= script->last_traded_close_ms);
        if (!reaches_end) --count;
    }
    return count;
}

void NativeExecutionConsumer::set_script_period_source(
        std::shared_ptr<TimeframeAggregator::PeriodSource> source,
        const Bar* bars, std::size_t n) {
    script_period_ = {};
    interval_cache_.clear();
    if (!source || !bars || n == 0) return;
    // Hash the partition's decisions once, without storing them or folding
    // mutable generator/cache positions. Its borrowed OHLCV stays with the
    // run. No bytes are added to the continuation of an ordinary calendar.
    StateFold fold;
    for (std::size_t i = 0; i < n; ++i) {
        std::int64_t open = 0;
        std::int64_t next = 0;
        if (!source->period_bounds(bars[i].timestamp, open, next))
            throw std::logic_error("chart period partition does not cover its input");
        fold.i(open);
        fold.i(next);
    }
    script_period_.source = std::move(source);
    script_period_.first_ms = bars[0].timestamp;
    script_period_.last_ms = run_is_stream_ ? 0 : bars[n - 1].timestamp;
    script_period_.digest = fold.h;
}

ScriptBucketCursor::ScriptBucketCursor(const NativeRunSpec& spec,
        std::shared_ptr<TimeframeAggregator::PeriodSource> source,
        std::int64_t first_ms, std::int64_t last_ms, After after)
    : script_tf_(spec.script_tf), input_tf_(spec.input_tf), timezone_(spec.timezone),
      session_(spec.session), aggregator_(script_tf_, input_tf_, timezone_, session_),
      source_(std::move(source)), first_ms_(first_ms), last_ms_(last_ms), after_(after) {
    if (source_) aggregator_.set_native_period_source(source_);
}

ScriptBucketCursor::Flags ScriptBucketCursor::next(const Bar& bar) {
    // A generated partition compares its next period; a cursor told what follows passes that open.
    const bool told = !source_ && after_.open && aggregator_.supports_fixed_completion();
    if (told) aggregator_.set_early_close_completes(false);  // its other next-input rules stay off
    const auto next_ms = told ? after_.open(after_.holder, position_) : !source_ ? 0
        : bar.timestamp + static_cast<std::int64_t>(internal::tf_to_clock_seconds(input_tf_)) * 1000;
    const AggregatedBar aggregate = aggregator_.feed(bar, next_ms);
    last_.complete = aggregate.is_complete ? 1U : 0U;
    last_.boundary = aggregate.is_complete
        && (source_ ? aggregator_.period_changes(aggregate.bar.timestamp, bar.timestamp)
                    : tf_change(aggregate.bar.timestamp, bar.timestamp,
                                script_tf_, timezone_, session_))
            ? 1U : 0U;
    if (source_) {
        if (aggregate.bar.timestamp < first_ms_) last_ = {0U, 0U};
        if (bar.timestamp == last_ms_
            && aggregator_.bucket_open_ms(bar.timestamp) >= first_ms_)
            last_.complete = 1U;
    }
    ++position_;
    return last_;
}

void ScriptBucketCursor::reset() {
    aggregator_ = TimeframeAggregator(script_tf_, input_tf_, timezone_, session_);
    if (source_) aggregator_.set_native_period_source(source_);
    position_ = 0;
    last_ = Flags{};
}

std::int64_t NativeExecutionConsumer::subscription_next_input_ms(int index) const noexcept {
    return subscription_input_bars_ && index >= 0 && index < subscription_input_n_ - 1
        ? subscription_input_bars_[index + 1].timestamp : 0;
}

// Called only after the consumer's read-only lifecycle/reentry guards and
// before its first cache or provider mutation. The caller snapshots policy
// once; this helper never reads configuration or an environment variable.
// Old backend bindings retain their owner until reset/readers retire.
void BacktestEngine::prepare_scratch_table_run(const detail::ScratchTableConfig& config, std::uint64_t live_order_ids_limit) {
    std::shared_ptr<detail::ScratchSlab> next;
    switch (config.backend) {
    case detail::ScratchTableBackend::disk_scratch:
        break;
    case detail::ScratchTableBackend::bounded_memory:
        // Check arithmetic before even the shared-owner metadata allocation.
        // The constructor rechecks standalone callers and zeroes the backing
        // allocation before publication. bad_alloc remains out_of_memory.
        (void)detail::compute_layout(config.manifest);
        next = std::make_shared<detail::ScratchSlab>(config.manifest, live_order_ids_limit);
        break;
    default:
        throw detail::ScratchCapacityError(detail::ScratchResource::layout);
    }
    scratch_table_run_.slab = std::move(next);
}

int BacktestEngine::set_scratch_live_order_ids_limit(std::uint64_t limit) {
    const int status = report_sink_setter_status();
    if (status != 0) return status;
    auto& consumer = as_native_consumer(execution_consumer());
    if (consumer.scratch_policy_setter_busy()) return -3;
    consumer.set_scratch_live_order_ids_limit(limit);
    return 0;
}

}  // inline namespace engine_script_run_v20

// The portable run-spec digest lives here, in the one translation unit that
// owns `hash_spec` (see its definition above, beside the continuation fold),
// so the digest cannot drift from the fields the continuation identity folds
// for a spec. It is declared in native_run_spec_v3 and so must be defined
// there: a sibling inline namespace of pineforge, not a nested scope of the
// engine epoch. Nothing else belongs in this block.
inline namespace native_run_spec_v3 {

uint64_t native_run_spec_digest(const NativeRunSpec& spec) noexcept {
    Fnv f;
    f.run_base = spec.identity.run_number;
    hash_spec(f, spec);
    return f.h;
}

}  // inline namespace native_run_spec_v3

inline namespace native_bar_views_v1 {

std::uint64_t native_run_spec_digest(const NativeRunSpec& spec, const NativeBarViews& views) {
    NativeExecutionConsumer::SpecBarDigests digests;
    digests.intrabar = native_bar_views_v1::native_intrabar_path_digest(spec.intrabar, views.lower_path);
    if (!spec.subscriptions.empty())
        digests.subscriptions = native_timeframe_subscriptions_digest(spec.subscriptions);
    if (spec.auxiliary_feed)
        digests.auxiliary = native_auxiliary_feed_digest(*spec.auxiliary_feed);
    if (!spec.instrument_feeds.empty())
        digests.instruments = native_bar_views_v1::native_instrument_feeds_digest(spec.instrument_feeds, views);
    Fnv f;
    f.run_base = spec.identity.run_number;
    hash_spec(f, spec, &digests);
    return f.h;
}

} // inline namespace native_bar_views_v1
}  // namespace pineforge

// Dormant matcher helpers preserve eager behavior through a derived price index.
namespace pineforge::engine_script_run_v20 {

bool NativeExecutionConsumer::dormant_reachable(
        bool ge, double level, double lo, double hi, double delta) noexcept {
    // Unknown geometry must wake rather than suppress an eager candidate.
    if (!std::isfinite(level) || !std::isfinite(lo) || !std::isfinite(hi)
        || lo > hi || !std::isfinite(delta) || delta < 0.0) return true;
    return ge ? level >= lo - delta : level <= hi + delta;
}

bool NativeExecutionConsumer::dormant_segment_finite(double from, double to) noexcept {
    if (!std::isfinite(from) || !std::isfinite(to)) return false;
    return true;
}

double NativeExecutionConsumer::dormant_margin(
        double lo, double hi, double grid_tick) noexcept {
    if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi
        || !std::isfinite(grid_tick) || grid_tick < 0.0) {
        return std::numeric_limits<double>::infinity();
    }
    // Chosen safety margins, not a derived ULP/error bound: tightening the
    // 2^-20 relative or two-tick allowance requires checking eager geometry.
    const double scale = std::max({1.0, std::abs(lo), std::abs(hi)});
    const double relative = std::ldexp(scale, -20);
    return relative + 2.0 * grid_tick;
}

NativeExecutionConsumer::DormantReach NativeExecutionConsumer::dormant_join_reach() noexcept {
    return &dormant_reachable;
}

NativeExecutionConsumer::DormantReach NativeExecutionConsumer::dormant_wake_reach() noexcept {
    return &dormant_reachable;
}

bool NativeExecutionConsumer::dormant_join_reachable(
        bool ge, double level, double from, double to, double grid_tick) noexcept {
    if (!std::isfinite(from) || !std::isfinite(to)) return true;
    const double lo = std::min(from, to), hi = std::max(from, to);
    return dormant_join_reach()(ge, level, lo, hi, dormant_margin(lo, hi, grid_tick));
}

bool NativeExecutionConsumer::dormant_wake_reachable(
        bool ge, double level, double from, double to, double grid_tick) noexcept {
    if (!std::isfinite(from) || !std::isfinite(to)) return true;
    const double lo = std::min(from, to), hi = std::max(from, to);
    return dormant_wake_reach()(ge, level, lo, hi, dormant_margin(lo, hi, grid_tick));
}

void NativeExecutionConsumer::reset_match_counters() noexcept {
    quiet_points_ = 0;
    match_dormant_counts_ = MatchDormantCounts{};
    match_dormant_was_fast_ = false;
    match_book_setup_failed_ = false;
    match_book_middle_spill_ = false;
}

void NativeExecutionConsumer::note_match_grid() noexcept {
    const auto* spec = spec_ptr();
    if (spec && price_grid_on(*spec)) ++match_dormant_counts_.grid;
}

void NativeExecutionConsumer::note_quiet_match_point() noexcept {
    ++quiet_points_;
    note_match_grid();
}

void NativeExecutionConsumer::open_match_point_epoch() {
    open_point_epoch();
    note_match_grid();
}

NativeExecutionConsumer::MatchDormantPoint::MatchDormantPoint(
        NativeExecutionConsumer& consumer, BacktestEngine& engine,
        const NativeDriverPoint& point, native_order::DriverEligibilityClass driver_class,
        double from_price, double to_price) noexcept
    : consumer_(consumer), engine_(engine), from_(from_price), to_(to_price),
      lo_(std::min(from_price, to_price)), hi_(std::max(from_price, to_price)),
      exceptions_(std::uncaught_exceptions()) {
    evaluation_.cursor = consumer_.make_cursor(point, 0.0);
    evaluation_.driver_class = driver_class;
    evaluation_.existing_matching_bit = point.matching;
    const auto* spec = consumer_.spec_ptr();
    grid_ = spec && price_grid_on(*spec);
    delta_ = dormant_margin(lo_, hi_, grid_ ? spec->price_tick : 0.0);
}

NativeExecutionConsumer::MatchDormantPoint::~MatchDormantPoint() noexcept {
    // Every return, break, failed dispatch and callback unwind passes here.
    // A failed/unwinding point keeps the eager partial watermark; completing
    // its unswept suffix would itself change the failure's continuation.
    try {
        complete();
    } catch (...) {
        // Rendering an already-coded failure may itself allocate. Never
        // replace an active callback exception or throw from this guard.
        consumer_.fail(engine_, NativeFailure{NativeFailureCode::Allocation,
            NativeFailureOperation::Settlement, evaluation_.cursor.point.ordinal});
    }
}

bool NativeExecutionConsumer::MatchDormantPoint::eligible() const noexcept {
    if (!consumer_.match_dormant_ || grid_) return false;
    if (!dormant_segment_finite(from_, to_)) return false;
    return consumer_.match_book_fast_path_ok(evaluation_);
}

void NativeExecutionConsumer::MatchDormantPoint::fall_back() noexcept {
    // No rejoin or recovery pass: eager scans may leave active rows spilled,
    // keeping later points eager until commands remove those rows.
    // Point guards are transient; index poison disables acceleration for the run.
    // Count runs that ever leave fast matching, even if the book later drains.
    if (consumer_.match_dormant_was_fast_ && consumer_.match_dormant_counts_.exits == 0)
        ++consumer_.match_dormant_counts_.exits;
    fast_ = false;
}

void NativeExecutionConsumer::MatchDormantPoint::failure(const std::exception& error) {
    consumer_.fail(engine_, NativeFailure{NativeFailureCode::Allocation,
        NativeFailureOperation::Settlement, evaluation_.cursor.point.ordinal});
    consumer_.render_exception(engine_, error);
}

void NativeExecutionConsumer::MatchDormantPoint::unclassified_failure() {
    consumer_.fail(engine_, NativeFailure{NativeFailureCode::Allocation,
        NativeFailureOperation::Settlement, evaluation_.cursor.point.ordinal});
    consumer_.render_unclassified(engine_, "native dormant matching failed");
}

void NativeExecutionConsumer::MatchDormantPoint::start() {
    if (!eligible()) {
        fall_back();
        return;
    }
    try {
        consumer_.match_dormant_counts_.woken += consumer_.match_book_wake_by_price(
            evaluation_, lo_, hi_, delta_, dormant_wake_reach());
        // A promotion can spill an active row. No sweep has begun yet.
        if (!eligible()) {
            fall_back();
            return;
        }
        // WorkingRequestCore is move-only: stamps/registers move with its
        // pimpl; there is no core snapshot or rollback to restore here.
        begun_ = true;
        consumer_.match_book_begin(evaluation_);
        if (eligible()) fast_ = true;
        else fall_back();
    } catch (const std::exception& error) {
        failure(error);
    } catch (...) {
        unclassified_failure();
    }
}

bool NativeExecutionConsumer::MatchDormantPoint::scan() {
    const bool previous = fast_;
    if (fast_ && !eligible()) fall_back();
    if (fast_) {
        // No request-core mutation occurs inside candidate selection. A
        // callback/trigger/observe_trails may shift live_ only afterwards;
        // the next scan borrows metadata anew. Winner-only reuse re-resolves
        // its handle, and the base winner's epoch check re-holds after trails.
        resident_ = consumer_.match_book_resident();
        if (!counted_fast_) {
            ++consumer_.match_dormant_counts_.fast;
            consumer_.match_dormant_was_fast_ = true;
            counted_fast_ = true;
        }
    } else if (!counted_eager_) {
        consumer_.match_book_note_class_guard_failure(evaluation_);
        ++consumer_.match_dormant_counts_.eager;
        counted_eager_ = true;
    }
    return previous == fast_;
}

const native_order::LiveRequest* NativeExecutionConsumer::MatchDormantPoint::row(
        std::size_t index,
        const native_order::WorkingRequestCore::LiveView::const_iterator& eager) const {
    return fast_ ? &consumer_.requests_.live_[index] : &*eager;
}

std::shared_ptr<const native_order::LiveRequest>
NativeExecutionConsumer::MatchDormantPoint::rescan(
        std::size_t& index, const native_order::RequestHandle& handle) const {
    auto& requests = consumer_.requests_;
    if (!fast_) {
        return requests.book_spilled() ? requests.hold_live(handle)
                                      : unowned_live(requests.live()[index]);
    }
    // A middle spill may shift later resident indices. Never use a kept
    // index to read its dormant flag until the handle has named today's row.
    // All active rows are resident here; this lookup cannot read spill data.
    const auto* live = requests.find_resident(handle);
    if (!live) return nullptr;
    index = static_cast<std::size_t>(live - requests.live_.data());
    return skip(index) ? nullptr : unowned_live(*live);
}

bool NativeExecutionConsumer::MatchDormantPoint::before_winner(
        std::uint64_t priority, double t) {
    if (!begun_ || closed_) return !consumer_.failed();
    try {
        if (native_matching::double_bits(t) == native_matching::double_bits(0.0)) {
            consumer_.match_book_advance(priority);
        } else {
            complete();
        }
    } catch (const std::exception& error) {
        failure(error);
    } catch (...) {
        unclassified_failure();
    }
    return !consumer_.failed();
}

void NativeExecutionConsumer::MatchDormantPoint::join(
        const native_order::RequestHandle& handle) {
    if (!fast_ || !eligible() || consumer_.failed()) return;
    if (consumer_.match_book_join(
            handle, evaluation_, lo_, hi_, delta_, dormant_join_reach())) {
        ++consumer_.match_dormant_counts_.joined;
    }
}

void NativeExecutionConsumer::MatchDormantPoint::complete() {
    if (closed_) return;
    closed_ = true;
    if (!begun_) return;
    const bool finish = !consumer_.failed() && std::uncaught_exceptions() == exceptions_;
    try {
        consumer_.match_book_complete(finish);
    } catch (const std::exception& error) {
        failure(error);
    } catch (...) {
        unclassified_failure();
    }
}

bool NativeExecutionConsumer::collect_match_trails(
        const NativeDriverPoint& point, const native_order::MatchCursor& cursor,
        bool continuous) {
    native_order::EvaluationContext evaluation;
    evaluation.cursor = cursor;
    evaluation.driver_class = classify_driver(point, continuous);
    evaluation.existing_matching_bit = point.matching;
    auto& handles = match_trail_handles_;
    const auto* spec = spec_ptr();
    const bool resident_only = match_dormant_ && spec
        && !price_grid_on(*spec) && match_book_fast_path_ok(evaluation);
    if (resident_only) {
        const auto resident = match_book_resident();
        bool tracking = false;
        for (std::size_t i = 0; i != requests_.live_.size(); ++i) {
            if (!resident.dormant(i)
                && std::holds_alternative<native_order::TrailTrack>(
                       requests_.live_[i].trigger_state)) {
                tracking = true;
                break;
            }
        }
        if (!tracking) return false;
        handles.clear();
        handles.reserve(resident.active);
        for (std::size_t i = 0; i != requests_.live_.size(); ++i) {
            if (!resident.dormant(i)) handles.push_back(requests_.live_[i].handle());
        }
    } else {
        const auto live = requests_.live();
        if (std::none_of(live.begin(), live.end(), [](const auto& row) {
                return std::holds_alternative<native_order::TrailTrack>(row.trigger_state);
            })) return false;
        handles.clear();
        handles.reserve(live.size());
        for (const auto& row : live) handles.push_back(row.handle());
    }
    return true;
}

void NativeExecutionConsumer::provision_run_command_scratch_for_run() {
    try {
        provision_run_command_scratch(CommandScratchBinding::Book,
                                      match_book_scratch_order(), match_book_scratch_);
    } catch (...) {
        // Book is derived acceleration; setup cannot add a run refusal.
        match_book_allocation_failure();
    }
    match_book_rebind_scratch();
    provision_run_command_scratch(CommandScratchBinding::Dependency,
                                  dependency_scratch_order(), dependency_scratch_);
}

// The empty CommandScratchStore can answer lower_bound/state_digest
// without touching backing pages. Keep that store and its release snapshot,
// but open the production backing/cache only when a dormant row will use it.
// All subsequent page traffic goes to the same production implementation.
DormantBookScratchBacking::DormantBookScratchBacking(std::size_t page_size) noexcept
    : DormantBookScratchBacking(page_size,
        CacheDefaults::lines(page_size, page_size == 0 ? 0 : 64 * 1024 / page_size)) {}

DormantBookScratchBacking::DormantBookScratchBacking(
        std::size_t page_size, CacheCapacity capacity) noexcept
    : ScratchBacking(detail::ScratchBackingKind::disk, page_size),
      cache_capacity_(capacity) {}

void DormantBookScratchBacking::prepare() {
    if (!inner_) inner_ = detail::make_command_scratch_backing(page_size(), cache_capacity_);
}

std::uint64_t DormantBookScratchBacking::page_count() const noexcept {
    return inner_ ? inner_->page_count() : 0;
}

std::optional<std::uint64_t> DormantBookScratchBacking::arena_capacity_bytes() const noexcept {
    return inner_ ? inner_->arena_capacity_bytes() : std::nullopt;
}

const detail::ReportScratchIoError* DormantBookScratchBacking::carried_failure() const noexcept {
    return inner_ ? inner_->carried_failure() : nullptr;
}

detail::ScratchStatus DormantBookScratchBacking::do_read_page(
        detail::ScratchPageId id, detail::ScratchBuffer destination) const noexcept {
    return inner_ ? inner_->read_page(id, destination) : detail::ScratchStatus::not_found;
}

detail::ScratchStatus DormantBookScratchBacking::do_write_page(
        detail::ScratchPageId id, detail::ScratchBytes source) noexcept {
    // Admission prepares before index_put. Reject an unprepared writer
    // as a programming error without publishing any index entry.
    return inner_ ? inner_->write_page(id, source) : detail::ScratchStatus::programming_error;
}

detail::ScratchStatus DormantBookScratchBacking::do_sync(
        detail::ScratchDurability durability) noexcept {
    if (inner_) return inner_->sync(durability);
    return durability == detail::ScratchDurability::buffered
        ? detail::ScratchStatus::ok : detail::ScratchStatus::programming_error;
}

namespace {

std::unique_ptr<detail::ScratchBacking> make_book_scratch_backing(
        std::size_t page_size, CacheCapacity capacity) {
    return std::make_unique<DormantBookScratchBacking>(page_size, capacity);
}

} // namespace

void NativeExecutionConsumer::prepare_match_book_scratch() {
    const auto& run = run_command_scratch_[static_cast<std::size_t>(CommandScratchBinding::Book)];
    if (!run || !run->store || run->store.get() != match_book_scratch_)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "native dormant scratch binding is not live");
    static_cast<DormantBookScratchBacking&>(*run->backing).prepare();
}

}  // namespace pineforge::engine_script_run_v20

namespace pineforge::engine_script_run_v20 {

bool NativeExecutionConsumer::cohort_opening_index_current() const noexcept {
    // settlement_generation_ advances before EVERY settlement attempt,
    // including a carried stage, before its status check and either install.
    // Throws and failed settlements/installs cannot reuse the previous view.
    return cohort_opening_index_valid_
        && cohort_opening_index_settlement_ == settlement_generation_
        && cohort_opening_index_lots_ == cohort_lots_generation_;
}

bool NativeExecutionConsumer::read_indexed_cohort_target(
        const BacktestEngine& engine, native_order::CohortHandle cohort,
        const native_order::PositionNonflat& position,
        std::vector<native_order::OpeningObservation>& out) const {
    const auto* spec = spec_ptr();
    if (!spec || !spec->intrabar.is_none() || input_mode_ == InputMode::ObservedTicks
        || callback_phase_ == CallbackPhase::Tick || callback_phase_ == CallbackPhase::Applied
        || !std::holds_alternative<NativeRunning>(state_)) return false;
    constexpr std::size_t max_rows = kCohortOpeningIndexBytes / sizeof(CohortOpeningIndexRow);
    const auto row_budget = std::min(cohort_opening_index_bytes_, kCohortOpeningIndexBytes)
        / sizeof(CohortOpeningIndexRow);
    if (position.cycle <= 0 || engine.pyramid_entries_.size() > row_budget
        || !requests_.cohort_exists(cohort)) return false;

    if (!cohort_opening_index_current()) {
        if (cohort_opening_index_settlement_ != settlement_generation_
            || cohort_opening_index_lots_ != cohort_lots_generation_)
            cohort_opening_index_attempted_ = false;
        cohort_opening_index_valid_ = false;
        cohort_opening_index_.clear();
        if (cohort_opening_index_attempted_) return false;
        cohort_opening_index_attempted_ = true;
        cohort_opening_index_settlement_ = settlement_generation_;
        cohort_opening_index_lots_ = cohort_lots_generation_;
        // Reserve one fixed payload, once. Only this optional allocation may
        // fall back on bad_alloc; root/backing errors remain authoritative.
        try {
            cohort_opening_index_.reserve(max_rows);
        } catch (const std::bad_alloc&) {
            return false;
        }
        cohort_opening_index_.clear();
        native_order::RequestHandle opening{requests_.identity(), 0};
        for (const auto& lot : engine.pyramid_entries_) {
            opening.incarnation = lot.entry_incarnation;
            const auto root = requests_.canonical_cohort_origin(opening);
            if (!root) return false; // Unknown physical origin: complete reader.
            cohort_opening_index_.emplace_back(root->incarnation, opening.incarnation);
        }
        std::sort(cohort_opening_index_.begin(), cohort_opening_index_.end());
        cohort_opening_index_.erase(
            std::unique(cohort_opening_index_.begin(), cohort_opening_index_.end()),
            cohort_opening_index_.end());
        cohort_opening_index_valid_ = true; // Publish only a complete generation.
    }

    // Roster membership is read anew for this cohort, never cached by request.
    // The by-value cohort argument survives any spilled-row backing reads above.
    const auto roster = requests_.cohorts_.find(cohort.value);
    if (roster == requests_.cohorts_.end()) return true;
    for (const auto& origin : roster->second.origins) {
        auto it = std::lower_bound(cohort_opening_index_.begin(), cohort_opening_index_.end(),
            origin.incarnation, [](const CohortOpeningIndexRow& row, std::uint64_t root) {
                return row.first < root;
            });
        for (; it != cohort_opening_index_.end() && it->first == origin.incarnation; ++it) {
            native_order::OpeningObservation observation;
            observation.queried_opening = {requests_.identity(), it->second};
            observation.queried_cycle = position.cycle;
            observation.current_position = position;
            observation.has_live_matching_lot = true;
            out.push_back(std::move(observation));
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.queried_opening.incarnation < b.queried_opening.incarnation;
    });
    out.erase(std::unique(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.queried_opening == b.queried_opening;
    }), out.end());
    return true;
}

// A warning first raised while the run is executing. finish_run_warnings() has
// rendered the pre-run array into run_warnings_json_ by then and a caller may
// hold that text, so it is put back exactly as it was: the new array is
// rendered into its own element of run_warnings_live_, which never moves one.
void NativeExecutionConsumer::record_live_run_warning(
        int site_id, std::string code, std::string args_json) {
    const bool added = run_warning_records_.try_emplace(
        std::make_pair(site_id, std::move(code)), std::move(args_json)).second;
    if (!added) return;
    std::string& rendered = run_warnings_live_.emplace_back();
    // Lend finish_run_warnings() the new element as the text it renders into.
    rendered.swap(run_warnings_json_);
    try {
        finish_run_warnings();
    } catch (...) {
        rendered.swap(run_warnings_json_);
        run_warnings_live_.pop_back();
        throw;
    }
    rendered.swap(run_warnings_json_);
}

namespace {

// A confirmed script bucket aggregated from finer inputs has its decision
// floor raised to the inputs' completion before the seal walks its modeled
// path, whose open point is dated at the bucket's first input. On the chart
// timeframe that open point sits at the floor. The open point of the bucket
// being walked is therefore current there, as on the chart.
bool modeled_open_of_floored_bucket(const NativeCoordinate& coordinate,
                                    int64_t floor) noexcept {
    return coordinate.provenance == NativePriceProvenance::ModeledOHLCOpen
        && coordinate.path_phase == NativePathPhase::Open
        && coordinate.completion == NativeCompletionKind::Confirmed
        && coordinate.effective_time_ms < floor
        && floor <= coordinate.next_period_open_ms;
}

} // namespace

// The applied point's own time reaches the decision floor, or it is the open of
// a bucket whose floor was raised past it (modeled_open_of_floored_bucket) on an
// aggregated chart: one whose script bars are buckets gathered from finer inputs
// (aggregates_input(), false for Passthrough, the byte-identical timeframes of a
// plain chart). A plain chart keeps the floor. Both definitions sit at the end
// of the file so that no line cited by the documentation moves.
bool NativeExecutionConsumer::applied_open_is_current(const NativeCoordinate& coordinate) const noexcept {
    return coordinate.effective_time_ms >= decision_floor()
        || (aggregates_input()
            && modeled_open_of_floored_bucket(coordinate, decision_floor()));
}

// The placement feed_fixed_subscription makes for its own observations, statement for
// statement, for a host whose own series keep a fixed clock: a label in a break can name an
// interval that still has traded time. A label before its slot's first traded instant moves
// onto that instant, an instant inside a break onto the next span start of its session day,
// and neither passes the horizon. A change to either copy must be made to both. At the end
// of the file, like the definition above, so that no cited line moves.
std::int64_t NativeExecutionConsumer::fixed_clock_seat(
        std::int64_t stamp_ms, std::int64_t eligible_open_ms, std::int64_t horizon_ms) const {
    auto observed_ms = stamp_ms;
    if (observed_ms < horizon_ms) {
        observed_ms = std::min(horizon_ms, std::max(observed_ms, eligible_open_ms));
        if (observed_ms < horizon_ms && !calendar_.all_day()
            && !native_calendar::in_session(calendar_, observed_ms, calendar_memo_)) {
            const auto day = native_calendar::session_day_at(calendar_, observed_ms, calendar_memo_);
            const auto stamp = observed_ms;
            observed_ms = horizon_ms;
            if (day) {
                for (const auto& span : day->spans) {
                    if (span.first <= stamp) continue;
                    observed_ms = std::min(horizon_ms, span.first);
                    break;
                }
            }
        }
    }
    return observed_ms;
}

}  // namespace pineforge::engine_script_run_v20
