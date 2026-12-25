#include <pineforge/native_run_spec.hpp>
#include <pineforge/native_bar_views.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/order_rules.hpp>
#include "native_calendar_memo.hpp"
#include "native_feed_period.hpp"
#include "native_price_grid.hpp"
#include "native_run_spec_views.hpp"

#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <string_view>
#include <type_traits>

namespace pineforge {
inline namespace native_run_spec_v4 {
namespace {

using Error = NativeRunSpecError;
using Field = NativeRunSpecField;
using Result = NativeRunSpecValidation;

// Unicode scalar-value UTF-8: reject overlong sequences, surrogates,
// >U+10FFFF, isolated continuation bytes and truncated sequences. Do not
// reject valid non-ASCII identities or rewrite their normalization form.
bool valid_utf8(std::string_view text) noexcept {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        if (lead < 0x80) continue;
        unsigned remaining = 0;
        unsigned low = 0x80;
        unsigned high = 0xBF;
        if (lead >= 0xC2 && lead <= 0xDF) {
            remaining = 1;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            remaining = 2;
            if (lead == 0xE0) low = 0xA0;
            if (lead == 0xED) high = 0x9F;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            remaining = 3;
            if (lead == 0xF0) low = 0x90;
            if (lead == 0xF4) high = 0x8F;
        } else {
            return false;
        }
        if (text.size() - i < remaining) return false;
        const auto first = static_cast<unsigned char>(text[i++]);
        if (first < low || first > high) return false;
        while (--remaining != 0) {
            const auto next = static_cast<unsigned char>(text[i++]);
            if (next < 0x80 || next > 0xBF) return false;
        }
    }
    return true;
}

Result validate_string(std::string_view value, Field field, bool required) noexcept {
    if (required && value.empty()) return {Error::EmptyRequiredString, field};
    if (value.find('\0') != std::string_view::npos) return {Error::EmbeddedNul, field};
    if (!valid_utf8(value)) return {Error::InvalidUtf8, field};
    return {};
}

bool positive(double value) noexcept { return std::isfinite(value) && value > 0.0; }
bool nonnegative(double value) noexcept { return std::isfinite(value) && value >= 0.0; }

bool valid_distribution(MagnifierDistribution distribution) noexcept {
    switch (distribution) {
    case MagnifierDistribution::UNIFORM:
    case MagnifierDistribution::COSINE:
    case MagnifierDistribution::TRIANGLE:
    case MagnifierDistribution::ENDPOINTS:
    case MagnifierDistribution::FRONT_LOADED:
    case MagnifierDistribution::BACK_LOADED:
        return true;
    }
    return false;
}

bool valid_sample_eligibility(IntrabarPath::SampleEligibility eligibility) noexcept {
    switch (eligibility) {
    case IntrabarPath::SampleEligibility::ContinuousSegments:
    case IntrabarPath::SampleEligibility::DistributionSamples:
        return true;
    }
    return false;
}

bool valid_slot_label_policy(NativeSlotLabelPolicy policy) noexcept {
    switch (policy) {
    case NativeSlotLabelPolicy::Canonical:
    case NativeSlotLabelPolicy::FeedTolerant:
        return true;
    }
    return false;
}

bool valid_report_policy(NativeReportPolicy policy) noexcept {
    switch (policy) {
    case NativeReportPolicy::HostRecorded:
    case NativeReportPolicy::KernelRecorded:
    case NativeReportPolicy::KernelRecordedAtHostMarks:
        return true;
    }
    return false;
}

bool valid_calculation_trigger(NativeCalculationTrigger trigger) noexcept {
    constexpr std::uint32_t kKnown = native_calculation_events(NativeCalculationTrigger::EachFill
        | NativeCalculationTrigger::EachStopWithFills | NativeCalculationTrigger::EachPoint
        | NativeCalculationTrigger::EachPointBeforeClose);
    return (native_calculation_events(trigger) & ~kKnown) == 0u;
}

bool valid_open_bar_view(NativeOpenBarView view) noexcept {
    switch (view) {
    case NativeOpenBarView::Complete:
    case NativeOpenBarView::OpenOnly:
        return true;
    }
    return false;
}

bool valid_event_retention(NativeEventRetention retention) noexcept {
    switch (retention) {
    case NativeEventRetention::Window:
    case NativeEventRetention::Full:
    case NativeEventRetention::Commands:
        return true;
    }
    return false;
}

bool valid_path_order(NativePathOrder order) noexcept {
    switch (order) {
    case NativePathOrder::Auto:
    case NativePathOrder::HighFirst:
    case NativePathOrder::LowFirst:
        return true;
    }
    return false;
}

bool valid_grid_rounding(NativeGridRounding rounding) noexcept {
    switch (rounding) {
    case NativeGridRounding::HalfUp:
    case NativeGridRounding::Directional:
        return true;
    }
    return false;
}

// Bitwise bar equality: two same-period series may share one feed, so the
// question is only whether the bars they declare are the same value. Compared
// by representation so a feed carrying a NaN still equals its own copy.
bool same_bar_bits(const Bar& left, const Bar& right) noexcept {
    const auto bits = [](double value) noexcept {
        std::uint64_t raw = 0;
        std::memcpy(&raw, &value, sizeof raw);
        return raw;
    };
    return left.timestamp == right.timestamp
        && bits(left.open) == bits(right.open) && bits(left.high) == bits(right.high)
        && bits(left.low) == bits(right.low) && bits(left.close) == bits(right.close)
        && bits(left.volume) == bits(right.volume);
}

// Two declared feeds of one period conflict when both are stated and they are
// not the same bars. An empty feed states nothing and never conflicts.
bool conflicting_bars(const std::vector<Bar>& left, const std::vector<Bar>& right) noexcept {
    if (left.empty() || right.empty()) return false;
    if (left.size() != right.size()) return true;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (!same_bar_bits(left[i], right[i])) return true;
    }
    return false;
}

// An instrument feed's key: the instrument string byte for byte and the
// timeframe as parsed, so "D" and "1D" name one feed.
bool same_instrument_key(const std::string& instrument, const native_calendar::Timeframe& tf,
                         const std::string& other_instrument,
                         const native_calendar::Timeframe& other_tf) noexcept {
    return instrument == other_instrument && tf.unit() == other_tf.unit()
        && tf.count() == other_tf.count();
}

bool finite_prices(const Bar& bar) noexcept {
    return std::isfinite(bar.open) && std::isfinite(bar.high) && std::isfinite(bar.low)
        && std::isfinite(bar.close);
}

// An instrument bar carries finite prices and a volume that is finite and
// nonnegative, or NaN: an instrument that publishes no volume (an index, a
// yield) is data, not an invalid bar. Nothing requires a positive price or
// the high/low to bracket the body: the kernel trades nothing on the feed.
bool valid_instrument_bar(const Bar& bar) noexcept {
    return finite_prices(bar) && (std::isnan(bar.volume) || nonnegative(bar.volume));
}

// The installed instrument feeds, judged without a calendar: each key's
// strings and literal, one feed per key, and each feed's bars, closes and
// columns. Parsing a literal may allocate; the callers convert that.
Result instrument_feed_shapes(const std::vector<NativeInstrumentFeed>& feeds,
                              const NativeBarViews& views) {
    if (views.instrument_feed_count != 0
        && (views.instrument_feeds == nullptr || views.instrument_feed_count != feeds.size()))
        return {Error::InvalidInstrumentFeedBar, Field::InstrumentFeedBars};
    for (std::size_t f = 0; f < feeds.size(); ++f) {
        const auto& feed = feeds[f];
        if (const auto instrument =
                validate_string(feed.instrument, Field::InstrumentFeedInstrument, true);
            !instrument) {
            return instrument;
        }
        if (const auto tf = validate_string(feed.tf, Field::InstrumentFeedTimeframe, true); !tf)
            return tf;
        const auto parsed = native_calendar::parse_timeframe(feed.tf);
        if (!parsed) return {Error::InvalidInstrumentFeedTimeframe, Field::InstrumentFeedTimeframe};
        // The prefix is already validated. Only an equal instrument
        // needs its period decoded again; keep no per-feed key directory.
        for (std::size_t seen = 0; seen < f; ++seen) {
            if (feeds[seen].instrument != feed.instrument) continue;
            const auto prior = native_calendar::parse_timeframe(feeds[seen].tf);
            if (prior && same_instrument_key(feeds[seen].instrument, *prior, feed.instrument, *parsed))
                return {Error::DuplicateInstrumentFeed, Field::InstrumentFeedTimeframe};
        }
        const auto* borrowed = views.instrument_feed_count == 0
            ? nullptr : views.instrument_feeds[f];
        const auto data = native_instrument_feed_view(feed, borrowed);
        const auto bars = data.bars;
        if ((borrowed != nullptr && !feed.bars.empty())
            || (bars.size != 0 && bars.data == nullptr))
            return {Error::InvalidInstrumentFeedBar, Field::InstrumentFeedBars};
        for (std::size_t i = 0; i < bars.size; ++i) {
            if (!valid_instrument_bar(bars.data[i]))
                return {Error::InvalidInstrumentFeedBar, Field::InstrumentFeedBars};
            if (i > 0 && bars.data[i].timestamp <= bars.data[i - 1].timestamp)
                return {Error::UnorderedInstrumentFeedBars, Field::InstrumentFeedBars};
        }
        if ((borrowed != nullptr && !feed.close_ms.empty())
            || data.close_count != bars.size
            || (data.close_count != 0 && data.close_ms == nullptr))
            return {Error::InvalidInstrumentFeedClose, Field::InstrumentFeedClose};
        for (std::size_t i = 0; i < bars.size; ++i) {
            if (data.close_ms[i] <= bars.data[i].timestamp
                || (i + 1 < bars.size && data.close_ms[i] > bars.data[i + 1].timestamp)) {
                return {Error::InvalidInstrumentFeedClose, Field::InstrumentFeedClose};
            }
        }
        for (std::size_t c = 0; c < feed.columns.size(); ++c) {
            const auto& column = feed.columns[c];
            if (const auto name =
                    validate_string(column.name, Field::InstrumentFeedColumns, true);
                !name) {
                return {Error::InvalidInstrumentFeedColumn, Field::InstrumentFeedColumns};
            }
            if (column.values.size() != bars.size)
                return {Error::InvalidInstrumentFeedColumn, Field::InstrumentFeedColumns};
            for (std::size_t other = 0; other < c; ++other) {
                if (feed.columns[other].name == column.name)
                    return {Error::InvalidInstrumentFeedColumn, Field::InstrumentFeedColumns};
            }
        }
    }
    return {};
}

// Everything a declared series can be judged on without a calendar: the
// pairing with a detected input timeframe, the literal itself, that its own
// bars are finite and in order, and that the bars it is built from were declared.
// `instrument_feeds` is null for a judgement that knows of none, which
// refuses every InstrumentFeed series as SubscriptionWithoutInstrumentFeed.
Result subscription_shapes(const std::vector<NativeTimeframeSubscription>& subscriptions,
                           bool timeframe_undetected, bool has_auxiliary_feed,
                           const std::vector<NativeInstrumentFeed>* instrument_feeds) {
    if (!subscriptions.empty() && timeframe_undetected) {
        return {Error::SubscriptionWithoutTimeframe, Field::SubscriptionTimeframe};
    }
    for (const auto& subscription : subscriptions) {
        const auto tf =
            validate_string(subscription.tf, Field::SubscriptionTimeframe, true);
        if (!tf) return tf;
        const auto& bars = subscription.authoritative_bars;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            if (!finite_prices(bars[i]))
                return {Error::NotFinitePositive, Field::SubscriptionBars};
            if (i > 0 && bars[i].timestamp <= bars[i - 1].timestamp) {
                return {Error::UnorderedSubscriptionBars, Field::SubscriptionBars};
            }
        }
        switch (subscription.source) {
        case NativeSeriesSource::Input:
            break;
        case NativeSeriesSource::AuxiliaryFeed:
            if (!has_auxiliary_feed) {
                return {Error::SubscriptionWithoutAuxiliaryFeed, Field::SubscriptionSource};
            }
            break;
        case NativeSeriesSource::InstrumentFeed: {
            if (const auto instrument = validate_string(
                    subscription.instrument, Field::SubscriptionInstrument, true);
                !instrument) {
                return instrument;
            }
            if (!bars.empty())
                return {Error::InstrumentSubscriptionBars, Field::SubscriptionBars};
            const auto parsed = native_calendar::parse_timeframe(subscription.tf);
            if (!parsed)
                return {Error::InvalidSubscriptionTimeframe, Field::SubscriptionTimeframe};
            bool installed = false;
            if (instrument_feeds != nullptr) {
                for (const auto& feed : *instrument_feeds) {
                    const auto feed_tf = native_calendar::parse_timeframe(feed.tf);
                    if (feed_tf && same_instrument_key(feed.instrument, *feed_tf,
                                                       subscription.instrument, *parsed)) {
                        installed = true;
                        break;
                    }
                }
            }
            if (!installed)
                return {Error::SubscriptionWithoutInstrumentFeed, Field::SubscriptionInstrument};
            continue;
        }
        default:
            return {Error::UnknownSeriesSource, Field::SubscriptionSource};
        }
        if (!subscription.instrument.empty())
            return {Error::InstrumentOnNonInstrumentSeries, Field::SubscriptionInstrument};
    }
    return {};
}

// The declared auxiliary feed, judged without a calendar: the detected
// timeframe it must be finer than, its literal, and the bars themselves. The
// run's tolerance can free the sign of their prices and let a volume be missing.
Result auxiliary_feed_shapes(const std::optional<NativeAuxiliaryFeed>& feed,
                             bool timeframe_undetected, NativeFeedTolerance tolerance) noexcept {
    if (!feed) return {};
    if (timeframe_undetected) {
        return {Error::AuxiliaryFeedWithoutTimeframe, Field::AuxiliaryFeedTimeframe};
    }
    const auto tf = validate_string(feed->tf, Field::AuxiliaryFeedTimeframe, true);
    if (!tf) return tf;
    const auto valid = native_feed_accepts_signed_prices(tolerance)
        ? native_signed_bar_structurally_valid : native_bar_structurally_valid;
    for (std::size_t i = 0; i < feed->bars.size(); ++i) {
        if (!valid(feed->bars[i])) {
            return {Error::InvalidAuxiliaryFeedBar, Field::AuxiliaryFeedBars};
        }
        if (i > 0 && feed->bars[i].timestamp <= feed->bars[i - 1].timestamp) {
            return {Error::UnorderedAuxiliaryFeedBars, Field::AuxiliaryFeedBars};
        }
    }
    return {};
}

// The input pairs over the auxiliary feed exactly as a script timeframe pairs
// over an input, and strictly: a feed of the input's own period or coarser
// states nothing the input does not already carry.
Result auxiliary_feed_pairing(const NativeAuxiliaryFeed& feed,
                              const native_calendar::Timeframe& input,
                              std::optional<native_calendar::Timeframe>& parsed) {
    const Field active_field = Field::AuxiliaryFeedTimeframe;
    parsed = native_calendar::parse_timeframe(feed.tf);
    if (!parsed) return {Error::InvalidAuxiliaryFeedTimeframe, active_field};
    const auto pairing = native_calendar::compatibility(*parsed, input);
    switch (pairing.pairing) {
    case native_calendar::TimeframePairing::SameUnitMultiple:
    case native_calendar::TimeframePairing::FixedDivisible:
        if (pairing.group_factor > 1) return {};
        return {Error::AuxiliaryFeedNotFinerThanInput, active_field};
    case native_calendar::TimeframePairing::FixedToCalendar:
    case native_calendar::TimeframePairing::CalendarToCalendar:
        return {};
    case native_calendar::TimeframePairing::Passthrough:
    case native_calendar::TimeframePairing::ScriptFiner:
        return {Error::AuxiliaryFeedNotFinerThanInput, active_field};
    default:
        return {Error::InvalidAuxiliaryFeedTimeframe, active_field};
    }
}

// Declared higher-timeframe series pair with the INPUT timeframe exactly as
// script_tf does. A strictly finer request is named separately: it is a
// lower-timeframe array contract, never a silently promoted aggregate. A
// subscription is a series instance, not a period: several may share one
// timeframe, each with its own evaluator, bucket state and delivery index.
// Only their feeds are shared, so the one refusal left is two same-period
// series declaring DIFFERENT authoritative bars.
//
// A series built from the auxiliary feed pairs with the FEED's timeframe by
// the same rule, so it may be finer than the input; `auxiliary` is that
// parsed timeframe, null for a spec that declares no feed (the shapes pass
// has then already refused every such series).
Result subscription_pairings(const std::vector<NativeTimeframeSubscription>& subscriptions,
                             const native_calendar::Timeframe& input,
                             const native_calendar::Timeframe* auxiliary) {
    const Field active_field = Field::SubscriptionTimeframe;
    for (std::size_t index = 0; index < subscriptions.size(); ++index) {
        const auto& subscription = subscriptions[index];
        const auto requested = native_calendar::parse_timeframe(subscription.tf);
        if (!requested) {
            return {Error::InvalidSubscriptionTimeframe, active_field};
        }
        if (subscription.source == NativeSeriesSource::InstrumentFeed) continue;
        const bool from_feed = subscription.source == NativeSeriesSource::AuxiliaryFeed;
        if (from_feed && auxiliary == nullptr) {
            return {Error::SubscriptionWithoutAuxiliaryFeed, Field::SubscriptionSource};
        }
        const auto key = internal::native_feed_period(*requested);
        switch (native_calendar::compatibility(from_feed ? *auxiliary : input, *requested)
                    .pairing) {
        case native_calendar::TimeframePairing::Passthrough:
        case native_calendar::TimeframePairing::SameUnitMultiple:
        case native_calendar::TimeframePairing::FixedDivisible:
        case native_calendar::TimeframePairing::FixedToCalendar:
        case native_calendar::TimeframePairing::CalendarToCalendar:
            break;
        case native_calendar::TimeframePairing::ScriptFiner:
            return {from_feed ? Error::SubscriptionFinerThanAuxiliaryFeed
                              : Error::SubscriptionFinerThanInput,
                    active_field};
        case native_calendar::TimeframePairing::IndivisibleFixed: {
            const auto& built_from = from_feed ? *auxiliary : input;
            // Validate the legacy fixed-seconds representation without
            // constructing an aggregator (or overflowing its int parser).
            const auto seconds = [](const native_calendar::Timeframe& tf) -> std::int64_t {
                const std::int64_t unit = tf.unit() == native_calendar::TimeframeUnit::Minute
                    ? 60 : tf.unit() == native_calendar::TimeframeUnit::Second ? 1 : 0;
                return unit != 0 && tf.count() > 0
                    && static_cast<std::int64_t>(tf.count()) <=
                        std::numeric_limits<int>::max() / unit
                    ? static_cast<std::int64_t>(tf.count()) * unit : 0;
            };
            const auto input_seconds = seconds(built_from);
            const auto requested_seconds = seconds(*requested);
            if (input_seconds <= 0 || requested_seconds <= input_seconds)
                return {Error::InvalidSubscriptionTimeframe, active_field};
            // Several instances can share one declared authoritative feed.
            // A non-multiple with no such payload retains its refusal.
            bool supplied = false;
            for (const auto& other : subscriptions) {
                if (other.source == NativeSeriesSource::InstrumentFeed
                    || other.authoritative_bars.empty()) continue;
                const auto period = native_calendar::parse_timeframe(other.tf);
                if (!period || internal::native_feed_period(*period) != key) continue;
                for (const auto& bar : other.authoritative_bars) {
                    // Nothing trades on these bars: the sign is free, and a volume can be missing.
                    if (!native_signed_bar_structurally_valid(bar))
                        return {Error::NotFinitePositive, Field::SubscriptionBars};
                }
                supplied = true;
            }
            if (!supplied) return {Error::InvalidSubscriptionTimeframe, active_field};
            break;
        }
        default:
            return {Error::InvalidSubscriptionTimeframe, active_field};
        }
        // An empty feed cannot conflict. For stated feeds the input
        // ordinal is the index; visit earlier statements in the same order.
        if (subscription.authoritative_bars.empty()) continue;
        for (std::size_t seen = 0; seen < index; ++seen) {
            const auto& other = subscriptions[seen];
            if (other.source == NativeSeriesSource::InstrumentFeed || other.authoritative_bars.empty())
                continue;
            const auto prior = native_calendar::parse_timeframe(other.tf);
            if (!prior || internal::native_feed_period(*prior) != key) continue;
            if (conflicting_bars(other.authoritative_bars, subscription.authoritative_bars)) {
                return {Error::DuplicateSubscriptionTimeframe, Field::SubscriptionBars};
            }
        }
    }
    return {};
}

// The generic margin model is the whole admission authority of the run that
// declares it. Both spellings at once is a configuration conflict, never a
// silent precedence rule.
Result validate_margin(const NativeRunSpec& spec) noexcept {
    if (!spec.margin) return {};
    if (spec.initial_margin_fraction) {
        return {Error::MarginModelConflict, Field::MarginModel};
    }
    const auto& margin = *spec.margin;
    // Opening admission and liquidation are two different broker functions,
    // and a side may declare either, or both. A stated initial fraction is
    // still finite and never negative; ZERO is the maintenance-only spelling
    // (the kernel enforces no opening requirement on that side -- the host
    // owns the pre-trade check -- while the kernel keeps the side's
    // liquidation), so it is not an invalid number here.
    if (!nonnegative(margin.initial_long) || !nonnegative(margin.initial_short)) {
        return {Error::NotFinitePositive, Field::MarginInitial};
    }
    // Zero is the maintenance of a side without any margin. Beside an opening requirement
    // a side that is never liquidated leaves it unset.
    const auto usable = [](double initial, const std::optional<double>& maintenance) {
        return !maintenance || positive(*maintenance) || (initial == 0.0 && *maintenance == 0.0);
    };
    if (!usable(margin.initial_long, margin.maintenance_long)
        || !usable(margin.initial_short, margin.maintenance_short)) {
        return {Error::NotFinitePositive, Field::MarginMaintenance};
    }
    // A side that waives the opening requirement must state what it does
    // enforce. Zero initial AND no maintenance is a side that declares
    // nothing at all, which is a configuration mistake, never a silent
    // "unlimited leverage, never liquidated".
    if ((margin.initial_long == 0.0 && !margin.maintenance_long)
        || (margin.initial_short == 0.0 && !margin.maintenance_short)) {
        return {Error::MarginSideUndeclared, Field::MarginInitial};
    }
    if (!positive(margin.margin_call_multiple)) {
        return {Error::NotFinitePositive, Field::MarginCallMultiple};
    }
    return {};
}

bool valid_risk_day(NativeRiskDay day) noexcept {
    switch (day) {
    case NativeRiskDay::SessionDay:
    case NativeRiskDay::CalendarDayInTimezone:
        return true;
    }
    return false;
}

bool valid_risk_action(NativeRiskAction action) noexcept {
    switch (action) {
    case NativeRiskAction::BlockOpenings:
    case NativeRiskAction::FlattenAndBlock:
        return true;
    }
    return false;
}

// A declared block with no limit at all is legal and inert: presence is the
// opt-in, and the run keeps its own risk identity. Every declared limit must
// be a usable threshold, so a nonpositive loss value and a zero count are
// both named failures rather than a permanently blocked run.
Result validate_risk(const NativeRunSpec& spec) noexcept {
    if (!spec.risk) return {};
    const auto& risk = *spec.risk;
    if (risk.max_drawdown && !positive(risk.max_drawdown->value)) {
        return {Error::NotFinitePositive, Field::RiskDrawdown};
    }
    if (risk.max_intraday_loss && !positive(risk.max_intraday_loss->value)) {
        return {Error::NotFinitePositive, Field::RiskIntradayLoss};
    }
    if (risk.max_consecutive_loss_days && *risk.max_consecutive_loss_days == 0) {
        return {Error::ZeroRiskLimit, Field::RiskLossDays};
    }
    if (risk.max_fills_per_day && *risk.max_fills_per_day == 0) {
        return {Error::ZeroRiskLimit, Field::RiskFillsPerDay};
    }
    if (!valid_risk_day(risk.day_basis)) {
        return {Error::UnknownRiskDay, Field::RiskDayBasis};
    }
    if (!valid_risk_action(risk.action)) {
        return {Error::UnknownRiskAction, Field::RiskAction};
    }
    return {};
}

bool valid_legacy_tolerance(NativeFeedTolerance tolerance) noexcept {
    constexpr std::uint32_t kKnown =
        static_cast<std::uint32_t>(NativeFeedTolerance::BatchStructuralBars)
        | static_cast<std::uint32_t>(NativeFeedTolerance::WarmupNonNegativeOHLC);
    const auto bits = static_cast<std::uint32_t>(tolerance);
    return (bits & ~kKnown) == 0u;
}

Result validate_values(const NativeRunSpec& spec, const NativeBarViews& views) noexcept {
    const bool require_timeframes = !spec.timeframe_undetected;
    const struct {
        const std::string& value;
        Field field;
        bool required;
    } strings[] = {
        {spec.identity.session_key, Field::SessionKey, true},
        {spec.input_tf, Field::InputTimeframe, require_timeframes},
        {spec.script_tf, Field::ScriptTimeframe, require_timeframes},
        {spec.ticker, Field::Ticker, false},
        {spec.tickerid, Field::TickerId, true},
        {spec.type, Field::Type, false},
        {spec.currency, Field::Currency, false},
        {spec.basecurrency, Field::BaseCurrency, false},
        {spec.description, Field::Description, false},
        {spec.country, Field::Country, false},
        {spec.volumetype, Field::VolumeType, false},
        {spec.timezone, Field::Timezone, true},
        {spec.session, Field::Session, false},
        {spec.session_kind, Field::Session, false},
        {spec.regular_hours, Field::Session, false},
        {spec.extended_hours, Field::Session, false},
        {spec.chart_timezone, Field::ChartTimezone, false},
    };
    for (const auto& value : strings) {
        const auto result = validate_string(value.value, value.field, value.required);
        if (!result) return result;
    }
    for (const auto& row : spec.session_corrections) {
        if (!valid_session_date(row.first)) return {Error::InvalidSession, Field::SessionCorrections};
        const auto result = validate_string(row.second, Field::SessionCorrections, false);
        if (!result) return result;
    }
    for (const auto date : spec.session_holidays)
        if (!valid_session_date(date)) return {Error::InvalidSession, Field::SessionHolidays};
    if (spec.timeframe_undetected
        && (!spec.input_tf.empty() || !spec.script_tf.empty() || spec.intrabar.lower())) {
        return {Error::InvalidUndetectedTimeframe, Field::TimeframeUndetected};
    }
    if (!valid_slot_label_policy(spec.slot_label_policy)) {
        return {Error::UnknownSlotLabelPolicy, Field::SlotLabelPolicy};
    }
    if (!valid_legacy_tolerance(spec.legacy_tolerance)) {
        return {Error::UnknownLegacyTolerance, Field::LegacyTolerance};
    }
    if (!valid_path_order(spec.path_order)) {
        return {Error::UnknownPathOrder, Field::PathOrder};
    }
    if (spec.identity.run_number == 0) return {Error::ZeroRunNumber, Field::RunNumber};
    if (!(spec.allow_zero_capital ? nonnegative(spec.initial_capital) : positive(spec.initial_capital)))
        return {Error::NotFinitePositive, Field::InitialCapital};
    const struct { double value; Field field; } financial[] = {
        {spec.point_value, Field::PointValue},
        {spec.account_fx, Field::AccountFx},
    };
    for (const auto& value : financial) {
        if (!positive(value.value)) return {Error::NotFinitePositive, value.field};
    }
    // Either sign of zero is valid only without a price grid.
    if (!std::isfinite(spec.price_tick) || spec.price_tick < 0.0)
        return {Error::NotFinitePositive, Field::PriceTick};
    if (!internal::valid_price_grid(spec.price_grid))
        return {Error::UnknownPriceGrid, Field::PriceGrid};
    if (!valid_grid_rounding(spec.grid_rounding))
        return {Error::UnknownGridRounding, Field::GridRounding};
    if (spec.price_grid != NativePriceGrid::None && !(spec.price_tick > 0.0))
        return {Error::GridRequiresPriceTick, Field::PriceGrid};
    if (spec.slippage_ticks > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
        return {Error::SlippageOutOfRange, Field::SlippageTicks};
    switch (spec.fee_kind) {
    case NativeFeeKind::Percent:
    case NativeFeeKind::CashPerUnit:
    case NativeFeeKind::CashPerExecution:
        break;
    default:
        return {Error::UnknownFeeKind, Field::FeeKind};
    }
    if (!std::isfinite(spec.fee_value) || spec.fee_value < 0.0)
        return {Error::NotFiniteNonnegative, Field::FeeValue};
    if (spec.quantity_grid && !positive(*spec.quantity_grid))
        return {Error::NotFinitePositive, Field::QuantityGrid};
    if (spec.quantity_tolerance && !positive(*spec.quantity_tolerance))
        return {Error::NotFinitePositive, Field::QuantityTolerance};
    switch (spec.close_execution) {
    case NativeCloseExecution::NextEligiblePoint:
    case NativeCloseExecution::AfterCalculation:
        break;
    default:
        return {Error::UnknownCloseExecution, Field::CloseExecution};
    }
    switch (spec.abort_reporting) {
    case NativeAbortReporting::Error:
    case NativeAbortReporting::Quiet:
        break;
    default:
        return {Error::UnknownAbortReporting, Field::AbortReporting};
    }
    if (spec.max_abs_units && !positive(*spec.max_abs_units))
        return {Error::NotFinitePositive, Field::MaxAbsUnits};
    if (spec.max_open_lots && *spec.max_open_lots == 0)
        return {Error::ZeroLotLimit, Field::MaxOpenLots};
    switch (spec.allowed_open_directions) {
    case NativeOpenDirections::None:
    case NativeOpenDirections::Long:
    case NativeOpenDirections::Short:
    case NativeOpenDirections::Both:
        break;
    default:
        return {Error::UnknownOpenDirections, Field::AllowedOpenDirections};
    }
    if (spec.initial_margin_fraction && !positive(*spec.initial_margin_fraction))
        return {Error::NotFinitePositive, Field::InitialMarginFraction};
    if (const auto margin = validate_margin(spec); !margin) return margin;
    if (const auto risk = validate_risk(spec); !risk) return risk;
    if (!valid_report_policy(spec.report_policy))
        return {Error::UnknownReportPolicy, Field::ReportPolicy};
    // Both values of exact_waypoint_execution are valid for every cadence.
    // Every bound is legal, including zero: a host may ask for fills to be
    // delivered without ever driving a recalculation.
    static_assert(std::is_same_v<decltype(spec.exact_waypoint_execution), bool>,
                  "validate waypoint execution modes here if the field is widened");
    if (!valid_calculation_trigger(spec.calculation))
        return {Error::UnknownCalculationTrigger, Field::Calculation};
    if (!valid_open_bar_view(spec.open_bar_view))
        return {Error::UnknownOpenBarView, Field::OpenBarView};
    if (!valid_event_retention(spec.event_retention))
        return {Error::UnknownEventRetention, Field::EventRetention};
    if (const auto feed = auxiliary_feed_shapes(spec.auxiliary_feed, spec.timeframe_undetected,
                                                spec.legacy_tolerance);
        !feed) {
        return feed;
    }
    Field shapes_field = Field::InstrumentFeedTimeframe;
    try {
        if (const auto feeds = instrument_feed_shapes(spec.instrument_feeds, views); !feeds)
            return feeds;
        shapes_field = Field::SubscriptionTimeframe;
        if (const auto series =
                subscription_shapes(spec.subscriptions, spec.timeframe_undetected,
                                    spec.auxiliary_feed.has_value(), &spec.instrument_feeds);
            !series) {
            return series;
        }
    } catch (const std::bad_alloc&) {
        return {Error::AllocationFailure, shapes_field};
    } catch (...) {
        return {Error::CalendarFailure, shapes_field};
    }
    if (views.lower_path != nullptr
        && (spec.intrabar.lower() == nullptr || !spec.intrabar.lower()->bars.empty()))
        return {Error::InvalidIntrabarPath, Field::IntrabarTimeframe};
    if (spec.intrabar.value.index() > 2) {
        return {Error::InvalidIntrabarPath, Field::IntrabarTimeframe};
    }
    if (const auto* lower = spec.intrabar.lower()) {
        const auto tf = validate_string(lower->tf, Field::IntrabarTimeframe, true);
        if (!tf) return tf;
        if (lower->samples < 2 || lower->samples > (1 << 20)) {
            return {Error::InvalidIntrabarPath, Field::IntrabarSamples};
        }
        if (!valid_distribution(lower->distribution)) {
            return {Error::InvalidIntrabarPath, Field::IntrabarDistribution};
        }
        if (!valid_sample_eligibility(lower->sample_eligibility)) {
            return {Error::UnknownIntrabarSampleEligibility,
                    Field::IntrabarSampleEligibility};
        }
        if (lower->volume_weighted_min_samples < 2
            || lower->volume_weighted_max_samples < lower->volume_weighted_min_samples
            || lower->volume_weighted_max_samples > (1 << 20)) {
            return {Error::InvalidIntrabarPath, Field::IntrabarVolumeSamples};
        }
    }
    if (const auto* synthesized = spec.intrabar.synthesized_path()) {
        if (synthesized->samples < 2 || synthesized->samples > (1 << 20)) {
            return {Error::InvalidIntrabarPath, Field::IntrabarSamples};
        }
        if (!valid_distribution(synthesized->distribution)) {
            return {Error::InvalidIntrabarPath, Field::IntrabarDistribution};
        }
        if (synthesized->volume_weighted_min_samples < 2
            || synthesized->volume_weighted_max_samples
                < synthesized->volume_weighted_min_samples
            || synthesized->volume_weighted_max_samples > (1 << 20)) {
            return {Error::InvalidIntrabarPath, Field::IntrabarVolumeSamples};
        }
    }
    return {};
}

} // namespace

namespace {
NativeRunSpecValidation validate_run_spec_views(const NativeRunSpec& spec,
                                               const NativeBarViews& views) noexcept {
    const auto values = validate_values(spec, views);
    if (!values) return values;

    Field active_field = Field::InputTimeframe;
    try {
        if (!spec.timeframe_undetected) {
            const auto input = native_calendar::parse_timeframe(spec.input_tf);
            if (!input) return {Error::InvalidTimeframe, active_field};
            active_field = Field::ScriptTimeframe;
            const auto script = native_calendar::parse_timeframe(spec.script_tf);
            if (!script) return {Error::InvalidTimeframe, active_field};
            const auto* lower = spec.intrabar.lower();
            const auto fits_chart = [&](const native_calendar::Timeframe& tf) {
                const auto pair = native_calendar::compatibility(tf, *script);
                // A retained lower feed can also be the batch input. Its
                // bars need not divide a fixed chart interval evenly.
                return pair.pairing == native_calendar::TimeframePairing::Passthrough
                    || native_calendar::pairing_aggregates(pair)
                    || (lower && (views.lower_path || !lower->bars.empty())
                        && tf.literal() == lower->tf && tf.is_fixed() && script->is_fixed()
                        && pair.pairing == native_calendar::TimeframePairing::IndivisibleFixed);
            };
            if (lower) {
                active_field = Field::IntrabarTimeframe;
                const auto path_tf = native_calendar::parse_timeframe(lower->tf);
                if (!path_tf || !fits_chart(*path_tf))
                    return {Error::InvalidIntrabarPath, active_field};
            }
            // Configure admits the complete batch contract, including monthly.
            // A stream takes the same pairings.
            if (!fits_chart(*input))
                return {Error::IncompatibleTimeframes, active_field};
            std::optional<native_calendar::Timeframe> auxiliary;
            if (spec.auxiliary_feed) {
                active_field = Field::AuxiliaryFeedTimeframe;
                if (const auto feed =
                        auxiliary_feed_pairing(*spec.auxiliary_feed, *input, auxiliary);
                    !feed) {
                    return feed;
                }
            }
            active_field = Field::SubscriptionTimeframe;
            if (const auto series = subscription_pairings(
                    spec.subscriptions, *input, auxiliary ? &*auxiliary : nullptr);
                !series) {
                return series;
            }
        }
        // Use calendar's timezone acceptance with an all-day literal first,
        // so malformed session syntax has its own stable failure field.
        active_field = Field::Timezone;
        if (!native_calendar::parse_session("", spec.timezone))
            return {Error::UnresolvedTimezone, active_field};
        active_field = Field::Session;
        for (const auto* hours : {&spec.session, &spec.regular_hours, &spec.extended_hours}) {
            if (!native_calendar::parse_session(*hours, spec.timezone) || native_calendar::unreadable_entry(*hours))
                return {Error::InvalidSession, active_field};
        }
        active_field = Field::SessionCorrections;
        for (const auto& row : spec.session_corrections)
            if (!names_day_off(row.second) && native_calendar::unreadable_entry(row.second))
                return {Error::InvalidSession, active_field};
        active_field = Field::ChartTimezone;
        if (!spec.chart_timezone.empty()
            && !native_calendar::parse_session("", spec.chart_timezone))
            return {Error::UnresolvedTimezone, active_field};
        return {};
    } catch (const std::bad_alloc&) {
        return {Error::AllocationFailure, active_field};
    } catch (...) {
        return {Error::CalendarFailure, active_field};
    }
}

} // namespace

NativeRunSpecValidation validate_native_run_spec(const NativeRunSpec& spec) noexcept {
    return validate_run_spec_views(spec, {});
}

NativeRunSpecValidation normalize_native_run_spec(NativeRunSpec& spec) noexcept {
    return native_bar_views_v1::normalize_native_run_spec(spec, {});
}

std::uint64_t native_intrabar_path_digest(const IntrabarPath& path) noexcept {
    std::uint64_t state = 1469598103934665603ULL;
    const auto bytes = [&state](const void* data, std::size_t count) noexcept {
        const auto* values = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < count; ++i) {
            state ^= values[i];
            state *= 1099511628211ULL;
        }
    };
    const auto u = [&bytes](std::uint64_t value) noexcept { bytes(&value, sizeof value); };
    const auto i = [&bytes](std::int64_t value) noexcept { bytes(&value, sizeof value); };
    const auto d = [&bytes](double value) noexcept { bytes(&value, sizeof value); };
    const auto s = [&u, &bytes](const std::string& value) noexcept {
        u(value.size());
        bytes(value.data(), value.size());
    };
    u(path.value.index());
    if (const auto* lower = path.lower()) {
        s(lower->tf);
        i(lower->samples);
        u(static_cast<std::uint64_t>(lower->distribution));
        u(lower->volume_weighted ? 1u : 0u);
        i(lower->volume_weighted_min_samples);
        i(lower->volume_weighted_max_samples);
        u(static_cast<std::uint64_t>(lower->sample_eligibility));
        u(lower->bars.size());
        for (const auto& bar : lower->bars) {
            d(bar.open); d(bar.high); d(bar.low); d(bar.close); d(bar.volume); i(bar.timestamp);
        }
    } else if (const auto* synthesized = path.synthesized_path()) {
        i(synthesized->samples);
        u(static_cast<std::uint64_t>(synthesized->distribution));
        u(synthesized->volume_weighted ? 1u : 0u);
        i(synthesized->volume_weighted_min_samples);
        i(synthesized->volume_weighted_max_samples);
    }
    return state;
}

order_machine::Terms margin_terms(const NativeMarginModel& margin, order_machine::Terms base) {
    base.long_margin = margin.initial_long;
    base.short_margin = margin.initial_short;
    // Absence here waives maintenance; an empty account term would inherit admission.
    base.maintenance_long = margin.maintenance_long.value_or(0.0);
    base.maintenance_short = margin.maintenance_short.value_or(0.0);
    base.call_multiple = margin.margin_call_multiple;
    base.call_covers_cost = margin.margin_call_covers_cost;
    return base;
}

order_machine::Market market_rules(const NativeOrderRules& rules, order_machine::Market market,
                                   bool smaller_bars) {
    if (rules.zero_level_unseen) market.unseen = 0;
    else market.unseen.reset();
    market.limits_slip = !rules.limit_without_slippage;
    market.limit_distance_at_opening = rules.limit_distance_at_opening;
    market.limit_distance_behind_stop = rules.limit_distance_behind_stop;
    if (smaller_bars && !rules.limit_distance_with_smaller_bars) market.through = 0;
    market.limit_level_at_start = rules.limit_level_at_start;
    market.trail_counts_call = rules.trail_counts_call;
    market.zero_start_is_none = rules.zero_start_is_none;
    market.trail_meets_at_best = rules.trail_meets_at_best;
    return market;
}

order_machine::PriceSteps price_rules(const NativeOrderRules& rules, order_machine::PriceSteps prices) {
    prices.wraps = rules.levels_wrap;
    return prices;
}

order_machine::Terms money_rules(const NativeOrderRules& rules, order_machine::Terms terms) {
    terms.free_side_opens = !rules.free_side_shut;
    terms.looks_after_each_lot = rules.looks_after_each_lot;
    terms.call_waits = rules.account_closes_wait;
    terms.call_without_level = rules.margin_call_without_level;
    terms.call_whole_unit = rules.margin_call_whole_unit;
    return terms;
}

order_machine::Limits::Terms limit_rules(const NativeOrderRules& rules, order_machine::Limits::Terms terms) {
    using Moment = order_machine::Limits::Moment;
    if (terms.day_loss)
        terms.day_loss->sum_above = rules.day_loss_needs_equity ? 0 : -std::numeric_limits<double>::infinity();
    if (rules.risk_limits_stop_calls) terms.left_to_calls = 0;
    else terms.left_to_calls.reset();
    terms.day_loss_at = rules.day_loss_at_each_price ? Moment::Price : Moment::Point;
    terms.drawdown_at = rules.drawdown_behind_closes ? Moment::Close : Moment::Point;
    terms.days_end_with_open_lots = rules.loss_days_count_open;
    return terms;
}

std::uint64_t native_margin_model_digest(const NativeMarginModel& margin) noexcept {
    std::uint64_t state = 1469598103934665603ULL;
    const auto bytes = [&state](const void* data, std::size_t count) noexcept {
        const auto* values = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < count; ++i) {
            state ^= values[i];
            state *= 1099511628211ULL;
        }
    };
    const auto u = [&bytes](std::uint64_t value) noexcept { bytes(&value, sizeof value); };
    const auto d = [&bytes](double value) noexcept { bytes(&value, sizeof value); };
    const auto o = [&u, &d](const std::optional<double>& value) noexcept {
        u(value.has_value() ? 1u : 0u);
        if (value) d(*value);
    };
    d(margin.initial_long);
    d(margin.initial_short);
    o(margin.maintenance_long);
    o(margin.maintenance_short);
    d(margin.margin_call_multiple);
    // Folded only where a host turned it off, so every other model keeps its digest.
    if (!margin.margin_call_covers_cost) u(0);
    // The same for the names of a call.
    if (!margin.liquidation_label.empty() || !margin.liquidation_comment.empty()) {
        u(margin.liquidation_label.size());
        bytes(margin.liquidation_label.data(), margin.liquidation_label.size());
        u(margin.liquidation_comment.size());
        bytes(margin.liquidation_comment.data(), margin.liquidation_comment.size());
    }
    return state;
}

std::uint64_t native_risk_limits_digest(const NativeRiskLimits& risk) noexcept {
    std::uint64_t state = 1469598103934665603ULL;
    const auto bytes = [&state](const void* data, std::size_t count) noexcept {
        const auto* values = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < count; ++i) {
            state ^= values[i];
            state *= 1099511628211ULL;
        }
    };
    const auto u = [&bytes](std::uint64_t value) noexcept { bytes(&value, sizeof value); };
    const auto d = [&bytes](double value) noexcept { bytes(&value, sizeof value); };
    const auto loss = [&u, &d](const std::optional<NativeLossLimit>& value) noexcept {
        u(value.has_value() ? 1u : 0u);
        if (!value) return;
        d(value->value);
        u(value->percent ? 1u : 0u);
    };
    const auto count = [&u](const std::optional<std::uint32_t>& value) noexcept {
        u(value.has_value() ? 1u : 0u);
        if (value) u(*value);
    };
    loss(risk.max_drawdown);
    loss(risk.max_intraday_loss);
    count(risk.max_consecutive_loss_days);
    count(risk.max_fills_per_day);
    u(static_cast<std::uint64_t>(risk.day_basis));
    u(static_cast<std::uint64_t>(risk.action));
    return state;
}

NativeRunSpecValidation validate_native_timeframe_subscriptions(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected) noexcept {
    return validate_native_timeframe_subscriptions(subscriptions, input_tf,
                                                   timeframe_undetected, std::nullopt);
}

NativeRunSpecValidation validate_native_timeframe_subscriptions(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected,
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed) noexcept {
    static const std::vector<NativeInstrumentFeed> none;
    return validate_native_timeframe_subscriptions(subscriptions, input_tf,
                                                   timeframe_undetected, auxiliary_feed, none);
}

NativeRunSpecValidation validate_native_instrument_feeds(
        const std::vector<NativeInstrumentFeed>& instrument_feeds) noexcept {
    try {
        return instrument_feed_shapes(instrument_feeds, {});
    } catch (const std::bad_alloc&) {
        return {Error::AllocationFailure, Field::InstrumentFeedTimeframe};
    } catch (...) {
        return {Error::CalendarFailure, Field::InstrumentFeedTimeframe};
    }
}

namespace {
NativeRunSpecValidation judge_auxiliary_feed(
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed,
        const std::string& input_tf, bool timeframe_undetected,
        NativeFeedTolerance tolerance) noexcept {
    const auto shapes = auxiliary_feed_shapes(auxiliary_feed, timeframe_undetected, tolerance);
    if (!shapes) return shapes;
    if (!auxiliary_feed) return {};
    try {
        const auto input = native_calendar::parse_timeframe(input_tf);
        if (!input) return {Error::InvalidTimeframe, Field::InputTimeframe};
        std::optional<native_calendar::Timeframe> parsed;
        return auxiliary_feed_pairing(*auxiliary_feed, *input, parsed);
    } catch (const std::bad_alloc&) {
        return {Error::AllocationFailure, Field::AuxiliaryFeedTimeframe};
    } catch (...) {
        return {Error::CalendarFailure, Field::AuxiliaryFeedTimeframe};
    }
}
} // namespace

NativeRunSpecValidation validate_subscription_views(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected,
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed,
        const std::vector<NativeInstrumentFeed>& instrument_feeds,
        const NativeBarViews& views, NativeFeedTolerance tolerance) noexcept {
    const auto instruments = native_bar_views_v1::validate_native_instrument_feeds(instrument_feeds, views);
    if (!instruments) return instruments;
    const auto feed = judge_auxiliary_feed(auxiliary_feed, input_tf,
                                           timeframe_undetected, tolerance);
    if (!feed) return feed;
    try {
        const auto shapes = subscription_shapes(subscriptions, timeframe_undetected,
                                                auxiliary_feed.has_value(), &instrument_feeds);
        if (!shapes) return shapes;
    } catch (const std::bad_alloc&) {
        return {Error::AllocationFailure, Field::SubscriptionTimeframe};
    } catch (...) {
        return {Error::CalendarFailure, Field::SubscriptionTimeframe};
    }
    if (subscriptions.empty() || timeframe_undetected) return {};
    try {
        const auto input = native_calendar::parse_timeframe(input_tf);
        if (!input) return {Error::InvalidTimeframe, Field::InputTimeframe};
        std::optional<native_calendar::Timeframe> auxiliary;
        if (auxiliary_feed) auxiliary = native_calendar::parse_timeframe(auxiliary_feed->tf);
        return subscription_pairings(subscriptions, *input,
                                     auxiliary ? &*auxiliary : nullptr);
    } catch (const std::bad_alloc&) {
        return {Error::AllocationFailure, Field::SubscriptionTimeframe};
    } catch (...) {
        return {Error::CalendarFailure, Field::SubscriptionTimeframe};
    }
}

NativeRunSpecValidation validate_native_timeframe_subscriptions(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected,
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed,
        const std::vector<NativeInstrumentFeed>& instrument_feeds) noexcept {
    return validate_subscription_views(subscriptions, input_tf, timeframe_undetected,
                                       auxiliary_feed, instrument_feeds, {});
}

NativeRunSpecValidation validate_native_auxiliary_feed(
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed,
        const std::string& input_tf, bool timeframe_undetected) noexcept {
    return judge_auxiliary_feed(auxiliary_feed, input_tf, timeframe_undetected,
                                NativeFeedTolerance::None);
}

std::uint64_t native_timeframe_subscriptions_digest(
        const std::vector<NativeTimeframeSubscription>& subscriptions) noexcept {
    std::uint64_t state = 1469598103934665603ULL;
    const auto bytes = [&state](const void* data, std::size_t count) noexcept {
        const auto* values = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < count; ++i) {
            state ^= values[i];
            state *= 1099511628211ULL;
        }
    };
    const auto u = [&bytes](std::uint64_t value) noexcept { bytes(&value, sizeof value); };
    const auto i = [&bytes](std::int64_t value) noexcept { bytes(&value, sizeof value); };
    const auto d = [&bytes](double value) noexcept { bytes(&value, sizeof value); };
    const auto s = [&u, &bytes](const std::string& value) noexcept {
        u(value.size());
        bytes(value.data(), value.size());
    };
    u(subscriptions.size());
    for (const auto& subscription : subscriptions) {
        s(subscription.tf);
        u(subscription.lookahead ? 1u : 0u);
        // Gaps folds only where a series set it — the same conditional shape
        // the spec fold uses for its own opt-in blocks — so a series declared
        // before this field existed keeps the digest it already had.
        if (subscription.gaps) u(2u);
        // The series source folds the same way: only where a series left the
        // input, so every series declared before the field existed — and
        // every one still built from the input — keeps its digest.
        if (subscription.source != NativeSeriesSource::Input) {
            u(3u);
            u(static_cast<std::uint64_t>(subscription.source));
            // The instrument key exists only for a series reading one.
            if (subscription.source == NativeSeriesSource::InstrumentFeed)
                s(subscription.instrument);
        }
        u(subscription.authoritative_bars.size());
        for (const auto& bar : subscription.authoritative_bars) {
            d(bar.open); d(bar.high); d(bar.low); d(bar.close); d(bar.volume);
            i(bar.timestamp);
        }
    }
    return state;
}

std::uint64_t native_auxiliary_feed_digest(const NativeAuxiliaryFeed& feed) noexcept {
    std::uint64_t state = 1469598103934665603ULL;
    const auto bytes = [&state](const void* data, std::size_t count) noexcept {
        const auto* values = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < count; ++i) {
            state ^= values[i];
            state *= 1099511628211ULL;
        }
    };
    const auto u = [&bytes](std::uint64_t value) noexcept { bytes(&value, sizeof value); };
    const auto i = [&bytes](std::int64_t value) noexcept { bytes(&value, sizeof value); };
    const auto d = [&bytes](double value) noexcept { bytes(&value, sizeof value); };
    u(feed.tf.size());
    bytes(feed.tf.data(), feed.tf.size());
    u(feed.bars.size());
    for (const auto& bar : feed.bars) {
        d(bar.open); d(bar.high); d(bar.low); d(bar.close); d(bar.volume);
        i(bar.timestamp);
    }
    return state;
}

namespace {
std::uint64_t digest_instrument_feed_views(
        const std::vector<NativeInstrumentFeed>& instrument_feeds,
        const NativeBarViews& views) noexcept {
    std::uint64_t state = 1469598103934665603ULL;
    const auto bytes = [&state](const void* data, std::size_t count) noexcept {
        const auto* values = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < count; ++i) {
            state ^= values[i];
            state *= 1099511628211ULL;
        }
    };
    const auto u = [&bytes](std::uint64_t value) noexcept { bytes(&value, sizeof value); };
    const auto i = [&bytes](std::int64_t value) noexcept { bytes(&value, sizeof value); };
    // A NaN (an absent volume or column value) folds as one quiet NaN, so a
    // feed digests the same whichever NaN payload its producer wrote.
    const auto d = [&bytes](double value) noexcept {
        if (std::isnan(value)) value = std::numeric_limits<double>::quiet_NaN();
        bytes(&value, sizeof value);
    };
    const auto s = [&u, &bytes](const std::string& value) noexcept {
        u(value.size());
        bytes(value.data(), value.size());
    };
    u(instrument_feeds.size());
    for (std::size_t at = 0; at < instrument_feeds.size(); ++at) {
        const auto& feed = instrument_feeds[at];
        const auto* borrowed = views.instrument_feed_count == 0
            ? nullptr : views.instrument_feeds[at];
        const auto data = native_instrument_feed_view(feed, borrowed);
        s(feed.instrument);
        s(feed.tf);
        u(data.bars.size);
        for (std::size_t k = 0; k < data.bars.size; ++k) {
            const Bar& bar = data.bars.data[k];
            d(bar.open); d(bar.high); d(bar.low); d(bar.close); d(bar.volume);
            i(bar.timestamp);
            i(k < data.close_count ? data.close_ms[k] : 0);
        }
        u(feed.columns.size());
        for (const auto& column : feed.columns) {
            s(column.name);
            u(column.values.size());
            for (const double value : column.values) d(value);
        }
    }
    return state;
}

} // namespace

std::uint64_t native_instrument_feeds_digest(
        const std::vector<NativeInstrumentFeed>& instrument_feeds) noexcept {
    return digest_instrument_feed_views(instrument_feeds, {});
}

}  // inline namespace native_run_spec_v4

inline namespace native_bar_views_v1 {

NativeRunSpecValidation normalize_native_run_spec(
        NativeRunSpec& spec, const NativeBarViews& views) noexcept {
    const auto judged = native_run_spec_v4::validate_run_spec_views(spec, views);
    if (!judged) return judged;
    if (spec.fee_value == 0.0) spec.fee_value = 0.0;
    if (spec.initial_capital == 0.0) spec.initial_capital = 0.0;
    // The same events have the same number, also when their bits were joined by hand.
    spec.calculation = spec.calculation | NativeCalculationTrigger::BarClose;
    return {};
}

NativeRunSpecValidation validate_native_instrument_feeds(
        const std::vector<NativeInstrumentFeed>& feeds, const NativeBarViews& views) noexcept {
    try {
        return native_run_spec_v4::instrument_feed_shapes(feeds, views);
    } catch (const std::bad_alloc&) {
        return {NativeRunSpecError::AllocationFailure, NativeRunSpecField::InstrumentFeedTimeframe};
    } catch (...) {
        return {NativeRunSpecError::CalendarFailure, NativeRunSpecField::InstrumentFeedTimeframe};
    }
}

NativeRunSpecValidation validate_native_timeframe_subscriptions(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected,
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed,
        const std::vector<NativeInstrumentFeed>& feeds, const NativeBarViews& views) noexcept {
    return native_run_spec_v4::validate_subscription_views(
        subscriptions, input_tf, timeframe_undetected, auxiliary_feed, feeds, views);
}

std::uint64_t native_instrument_feeds_digest(
        const std::vector<NativeInstrumentFeed>& feeds, const NativeBarViews& views) noexcept {
    return native_run_spec_v4::digest_instrument_feed_views(feeds, views);
}

} // inline namespace native_bar_views_v1
} // namespace pineforge
