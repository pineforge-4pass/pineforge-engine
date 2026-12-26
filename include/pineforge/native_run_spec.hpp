#pragma once

#include <pineforge/bar.hpp>
#include <pineforge/magnifier.hpp>
#include <pineforge/native_order_identity.hpp>
#include <pineforge/order_values.hpp>
#include <pineforge/session_time.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#define PINEFORGE_HAS_LIMIT_FILL_PENETRATION_V1 1
#define PINEFORGE_HAS_EXACT_WAYPOINT_EXECUTION_V1 1
#define PINEFORGE_HAS_MAX_UNFILLED_ORDERS_V1 1

namespace pineforge {
inline namespace native_run_spec_v4 {

/// Encodings coincide with the versioned native-v1 C transport. These values
/// describe native execution; they do not configure source strategy policies.
enum class NativeFeeKind : std::uint32_t {
    Percent = 0,
    CashPerUnit = 1,
    CashPerExecution = 2,
};

/// When a request born at a script calculation may first match.
/// NextEligiblePoint (the default) waits for a later eligible matching point — the
/// next modeled opening, an observed print, or a carried open — and never fills on
/// the bar's already presented open/high/low/close. AfterCalculation additionally
/// offers market orders a modeled close point after that calculation, still obeying the
/// birth ordinal and floor; it is not a replay of observed prints. With
/// NativeOrderRules::priced_orders_on_close it offers it to every order. The Pine adapter
/// projects process_orders_on_close onto AfterCalculation, and its order link plays that
/// round itself. Pinned by tests/test_native_resting_driver_contract.cpp.
enum class NativeCloseExecution : std::uint32_t {
    NextEligiblePoint = 0,
    AfterCalculation = 1,
};

/// Abort presentation is a run-level policy rather than an exception-path
/// convention. Generic hosts retain an error diagnostic by default; a host
/// that models cooperative cancellation can opt into a quiet status result.
enum class NativeAbortReporting : std::uint32_t {
    Error = 0,
    Quiet = 1,
};

/// HostRecorded leaves the per-script-bar equity series and any range-end
/// row to the host. Run-up and drawdown are still folded, once per script
/// calculation at the bar's close, even when the host keeps no curve.
/// KernelRecorded asks the consumer to mark one equity point per script
/// calculation as well, at the instant of that fold: a walk over the curve
/// gives both extremes again, and prices inside a bar change neither unless
/// NativeRunSpec::report_every_look is set. A report mark books no cash and
/// places no order.
/// KernelRecordedAtHostMarks records the very same series, at the points the
/// host marks: a host whose report cadence is not one point per calculation —
/// a source adapter that re-enters its script on a fill, or publishes a bar
/// its script never calculates — keeps that cadence and still stops owning
/// what a report point is. The consumer never records on its own initiative
/// under it, so it leaves the continuation identity exactly where
/// HostRecorded leaves it (see hash_spec in native_execution_consumer.cpp).
/// NativeStrategyHost::mark_native_report_point marks, and folds the extremes there.
/// The largest position (max_contracts_held_all() and its long and short
/// siblings) is then the largest one at the marks, unless
/// NativeRunSpec::report_every_look is set. Under the other two policies every
/// fill counts.
enum class NativeReportPolicy : std::uint32_t {
    HostRecorded = 0,
    KernelRecorded = 1,
    KernelRecordedAtHostMarks = 2,
};

/// Which opening directions the run admits at all. Both is the default and the
/// whole established surface; a refused opening is
/// MatchRejectReason::OpeningDirection, and it rejects the ENTIRE transaction,
/// including a proposed close remainder. Closing-only reductions stay legal under
/// None. Pinned by tests/test_native_resting_matching_contract.cpp.
enum class NativeOpenDirections : std::uint32_t {
    None = 0,
    Long = 1,
    Short = 2,
    Both = 3,
};

/// What a run calculates on: a set of events, joined with |. The closing
/// calculation of a bar belongs to every set. BarClose is that one alone.
///
/// EachFill: once behind each fill, right after its on_native_applied, at that
/// fill's price and before the next order is taken: on the way, where the bar
/// closes and behind the closing calculation.
/// EachStopWithFills: once at each stop of the way that had fills, for all of
/// them together, those on the way to it included. A stop is an opening, a turn,
/// a sample, the end of a smaller bar or an observed print. The calculation
/// comes at the stop's price, behind the account's look there; its cause is the
/// last of the fills. Where the bar closes, the closing calculation is the one
/// for that stop, and none follows it. What a calculation at a stop trades
/// itself asks for no other one there.
/// EachPoint: once at each point of the way, the one where the bar ends
/// included, and at each observed print, behind the calculations of its fills.
/// EachPointBeforeClose: the same, but at the price where the bar closes the
/// closing calculation is the only one.
///
/// BarCloseAndFills is EachFill. EveryModeledPoint is EachFill | EachPoint.
/// max_recalculations_per_point bounds the calculations of the fills.
enum class NativeCalculationTrigger : std::uint32_t {
    BarClose = 0,
    BarCloseAndFills = 1,
    EveryModeledPoint = 2,
    EachFill = BarCloseAndFills,
    EachStopWithFills = 4,
    EachPoint = 8,
    EachPointBeforeClose = 16,
};

/// The events of a value, one bit each. EveryModeledPoint is one number for two.
constexpr std::uint32_t native_calculation_events(NativeCalculationTrigger value) noexcept {
    if (value != NativeCalculationTrigger::EveryModeledPoint) return static_cast<std::uint32_t>(value);
    return static_cast<std::uint32_t>(NativeCalculationTrigger::EachFill)
        | static_cast<std::uint32_t>(NativeCalculationTrigger::EachPoint);
}

/// Whether a run that asks for `asked` calculates on `event`.
constexpr bool native_calculates_on(
        NativeCalculationTrigger asked, NativeCalculationTrigger event) noexcept {
    const auto events = native_calculation_events(event);
    return (native_calculation_events(asked) & events) == events;
}

/// Whether it calculates at the points of the way, with the one where the bar closes or without.
constexpr bool native_calculates_on_points(NativeCalculationTrigger asked) noexcept {
    return native_calculates_on(asked, NativeCalculationTrigger::EachPoint)
        || native_calculates_on(asked, NativeCalculationTrigger::EachPointBeforeClose);
}

/// The events of both. A set has one number, whatever it was joined from.
constexpr NativeCalculationTrigger operator|(
        NativeCalculationTrigger a, NativeCalculationTrigger b) noexcept {
    const auto events = native_calculation_events(a) | native_calculation_events(b);
    return events == native_calculation_events(NativeCalculationTrigger::EveryModeledPoint)
        ? NativeCalculationTrigger::EveryModeledPoint
        : static_cast<NativeCalculationTrigger>(events);
}

/// What a bar-open callback is handed. Complete keeps the established view:
/// on_native_bar_open receives the whole script bar, which is what a host that
/// schedules against the bar's own high/low needs. OpenOnly masks that
/// lookahead for hosts that must decide at the open with open-only
/// information: H = L = C = open and volume 0. It changes no matching, no
/// fill and no other callback; mid-bar callbacks answer current_partial_bar()
/// for the lookahead-free bar so far.
enum class NativeOpenBarView : std::uint32_t {
    Complete = 0,
    OpenOnly = 1,
};

/// None rounds nothing: price_tick only counts slippage and distances. QuantizeFills puts
/// a fill on the tick, before its slippage. QuantizeFillsAndTriggers also counts resting
/// levels, and the prints that reach them, in ticks. Both grids require a positive price tick.
enum class NativePriceGrid : std::uint32_t {
    None = 0,
    QuantizeFills = 1,
    QuantizeFillsAndTriggers = 2,
};

/// The tick a price takes. HalfUp is the nearest one, ties away from zero. Directional rounds
/// toward the region the resting order needs: a buy limit down, a sell limit up, a stop the
/// other way, which is also the adverse side of a market fill. A resting level between two
/// ticks takes that tick under either word. Below zero a level's ways are reversed.
enum class NativeGridRounding : std::uint32_t {
    HalfUp = 0,
    Directional = 1,
};

/// A generic per-side broker margin model. It is entirely opt-in: a spec
/// that leaves `NativeRunSpec::margin` unset keeps the one-scalar
/// `initial_margin_fraction` gate and has no liquidation path at all.
///
/// `initial_long` / `initial_short` are the opening-admission fractions (not
/// percents) of the notional that an opening leaves, per side. At a price of zero
/// or below nothing is asked. Both must be finite and never negative.
///
/// ZERO is the MAINTENANCE-ONLY spelling for that side: the kernel enforces no
/// opening requirement on it, at the candidate gate and at placement alike, and
/// the HOST owns opening admission there. Opening admission and liquidation are
/// two different broker functions: a host that runs its own pre-trade check
/// (and says so at the candidate gate by answering
/// NativePrecommitVerdict::AdmitWithHostMargin) still wants the kernel's
/// liquidation mechanism, and this is how it asks for one without the other.
/// `initial_* == 0.0` is legal only where that side's `maintenance_*` is set: a
/// positive one, or 0 for a side without any margin, where no money is asked for an
/// opening and no margin call comes. A side with neither is refused as
/// MarginSideUndeclared, so that none is forgotten. A model whose `initial_*`
/// are positive behaves exactly as it always has.
///
/// `maintenance_long` / `maintenance_short` are the liquidation fractions. If absent, that side
/// is never liquidated, nor is a long with a maintenance of 1: no sale restores its money. The
/// account looks at an opening, at every corner or print, behind every fill and at the close.
/// A margin call trades there at once, or at its turn with NativeOrderRules::account_closes_wait: the
/// shortage times `margin_call_multiple`, cut to whole steps and at most what is held. If that
/// leaves none, or at a price of 0, there is no call.
/// With `margin_call_covers_cost` a call also sells for its own fee and for what its price loses
/// by the slippage and the price grid of the run, or by the price that the host names in
/// resolve_execution_terms. That makes a call larger, but it makes none.
///
/// `liquidation_label` and `liquidation_comment` name the order of every margin call. They are
/// the exit id and the exit comment of the trades that it closes. An empty one leaves the
/// name of the run, "Margin call <n>" or "Margin call". The notice's `id` keeps the number.
struct NativeMarginModel {
    double initial_long = 0.0;
    double initial_short = 0.0;
    std::optional<double> maintenance_long;
    std::optional<double> maintenance_short;
    double margin_call_multiple = 1.0;
    bool margin_call_covers_cost = true;
    std::string liquidation_label;
    std::string liquidation_comment;
};

/// How a run treats its orders, its margin calls and its risk limits where brokers do it
/// differently. Every word is off by default and holds for the whole run. Run identity takes in each
/// word that is on.
struct NativeOrderRules {
    /// On: the way of a bar doesn't see a stop or a limit at exactly 0 that is the nearest one of
    /// its kind. A stop-limit that waits for its stop is one of the stops. The orders of that kind
    /// which it runs past have their turn behind those of the next level where the way halts ahead of
    /// its end, or where its next stretch begins: a stop at the price there, a limit at its own, and
    /// the way goes on from where it stands. Those left at the close of a bar are orders like any other
    /// at the next opening. Off: a level of 0 is a level like any other.
    bool zero_level_unseen = false;
    /// Where levels count in ticks, and one lies farther out than a signed 64-bit count can reach. On:
    /// it wraps round and can change its sign. Off: it has no count and stays the number it is.
    bool levels_wrap = false;
    /// On: a limit has no slippage. Off: it slips like a stop, as far as its own level.
    bool limit_without_slippage = false;
    /// On: a limit needs its extra ticks at the opening of a bar, too. Off: an opening that has
    /// reached a limit trades it. One that is sent at the opening itself needs them there, too.
    bool limit_distance_at_opening = false;
    /// On: a limit needs its extra ticks also in a run with smaller bars or a made path. Off: a
    /// touch is enough there.
    bool limit_distance_with_smaller_bars = false;
    /// Where a stretch of the way begins at exactly the price that a limit with extra ticks waits
    /// for, or on its tick if levels count in ticks, or where its stop is met at such a price. On: the
    /// limit trades at its own price. Off: it trades at the price there.
    bool limit_level_at_start = false;
    /// On: a trail counts the price at which it is sent, for its start and for its best price. One that
    /// is sent with its entry counts the price at which its lot is booked, slippage included. Off: it
    /// counts from the first price after its call.
    bool trail_counts_call = false;
    /// On: a trail whose start is 0, or counts as 0 where levels count in ticks, runs from its call
    /// on, and its best price so far is 0. Off: 0 is a start like any other.
    bool zero_start_is_none = false;
    /// On: the stop of a trail is an order of its own, which comes into being where the trail starts, and
    /// anew at each tick that it moves to. So a price at the stop trades it, also where that is the best
    /// price, and among the stops of its batch (Request::batch) on one tick it goes behind those that
    /// stood there before. Where one price moves several, the trail that began first goes first. It begins
    /// when it has both its call and a lot. A replace with ReplaceOptions::keep_handle leaves it that
    /// turn, unless it names another start. A stop that stays on its tick keeps its place. If a price has
    /// just started the trail, the limits that are due there go first. If a bar's opening, a corner or a
    /// chart's own close has just moved the stop to itself, it has its turn behind all orders of that
    /// price and the calculation there: where the way goes on, or at the next opening. In a run fed by
    /// prints it has its turn at the print that has moved it, behind the account's look, and a trail
    /// starts on the way from one print to the next: a stop that lies at the start as well is met there
    /// and trades with the other stops of the second print. The best price is the price itself, also
    /// between two ticks, and only the stop goes to a tick. Off: the stop has the place of the trail's
    /// call. Where it lies at the best price, a price there leaves it alone, and the first one beyond
    /// trades it. Where levels count in ticks, the best price does, too.
    bool trail_meets_at_best = false;
    /// What a fill does in a group whose members lose units (GroupEffect::Reduce). On: it lowers the
    /// members on its own side and ends those on the other. A lowered one goes to the back of the
    /// queue, and a stop-limit waits for its stop once more. One of its own side that the same price
    /// has reached keeps its units. Members with GroupEffect::Cancel are a group of their own then,
    /// also under the same name. Off: it lowers them all where they stand, and one name is one group.
    bool group_ends_other_side = false;
    /// Where one side alone has a margin. On: while the equity is above 0, an order that would leave
    /// units open on the other side is refused, unless it is a close or its units are below zero.
    /// Off: it trades. With both margins or none the word does nothing, and run identity leaves it
    /// out.
    bool free_side_shut = false;
    /// On: the account looks for a margin call after each lot that a fill closes or opens. Where its own
    /// orders don't wait (`account_closes_wait`), a call that is found there trades behind the fill, even
    /// if nothing is missing any more. Where they wait, the account doesn't look behind the fill once
    /// more: its next look is at the next opening, corner, print or close, or where the way comes to the
    /// start of a trail for the first time, whether that trail runs already or not. That way is a bar's, or
    /// the one from a single trade to the next. A risk limit that the fill has reached is told there. What
    /// the account sends at such a start has its turn there at once, ahead of the stop of that trail, and
    /// between two single trades at the second one. Off: it looks once, behind the whole fill.
    bool looks_after_each_lot = false;
    /// What the account sends of its own: a margin call, or the close of a risk limit
    /// (NativeRiskAction::FlattenAndBlock). On: it waits for its turn, at the first of these places: where
    /// the way goes on from the price of the look; the next opening or print; behind a calculation at a
    /// print; the end of a bar fed by trades, ahead of its closing calculation; behind a closing calculation.
    /// It has its turn behind all orders that wait when the account sends it, and ahead of those that are sent
    /// later. If the newest of them names its batch (Request::batch), it is one of that batch, and goes among
    /// its orders as one more of them, a buy before a sell. A margin call has a highest price then: above it
    /// the call is refused (MatchRejectReason::InitialMargin), and the next look counts anew. The close of a
    /// limit has the units that are held when it is sent. Both keep their units: what isn't held any
    /// more at the turn, because an order ahead of it has closed it, opens the other side. A program that
    /// wants its account's closes never to open leaves the word off.
    /// The close of a limit takes the place of a margin call that waits, and while it waits itself the account
    /// sends nothing else. In a run fed by single trades a call from the start of a trail that the trade comes
    /// past goes first all the same, if the limit is only reached at a later start. The close of the lost days
    /// stands beside either of them. Off: each trades at the price of the look that finds it.
    bool account_closes_wait = false;
    /// On: a margin call comes also where no price ends the money, as for a long that covers its
    /// whole worth and owes a fee. Off: there is none in such a position.
    bool margin_call_without_level = false;
    /// On: a margin call sells at least one whole unit, or everything where a step is larger. What is
    /// missing counts from the rounded need, to the last bit. Off: it is cut to whole steps, and if
    /// that leaves none, there is no call. The need isn't rounded then, or the part of a step that a
    /// call leaves would bring the next one. What is missing by no more than the last bits of the two
    /// sums, the need and the equity, is no shortage, and a call that ends that close below its next
    /// step sells that step too, so the next look finds nothing in what this one leaves.
    bool margin_call_whole_unit = false;
    /// On: the loss of a day in money counts only on a day that began with an equity above 0. Off:
    /// it counts on every day.
    bool day_loss_needs_equity = false;
    /// What a risk limit does to later calls while it stops the run. On: none of them gets units, a
    /// margin call included. An exit at a price stands all the same, also one whose entry fills there
    /// or that was there when the limit's close is made: it gets its units and a new place at the first
    /// look at its lot behind the limit, and until then its group leaves it alone. A call for an exit of
    /// that lot brings one, a cancel, also one that finds nothing, a better price of a trail on it, and a
    /// fill that takes units from it. One that has its units keeps them: its price can be moved, and a
    /// replace of it is refused. Off: every call goes on, and its fill is asked for what it opens.
    bool risk_limits_stop_calls = false;
    /// When the money is asked of an order that is no close and whose size its call knows: units, a
    /// target (ReverseTo), or a size frozen there. On: at the call, without its fee, for the position
    /// that it leaves, at the price there and at its own level. What the money doesn't carry is refused
    /// (PlacementAdmission) and doesn't stand. Any other order keeps the highest price up to which the
    /// equity carries it at the rate of its call. Above that one its fill is refused (InitialMargin),
    /// the host isn't asked, and a cancel group ends with the order. Off: at the fill, with its fee, at
    /// the price and the rate there. A size frozen at the call has to fit at its call as well. A size
    /// that is known only at the fill is asked there either way.
    bool money_at_call = false;
    /// On: the limit of a stop-limit needs its extra ticks too, once its stop is met. Off: a touch is
    /// enough for it.
    bool limit_distance_behind_stop = false;
    /// When the loss of a day is asked. On: at every price at which the account looks, and between two
    /// lots of an order where `looks_after_each_lot` is on. The day's first equity is the one behind the
    /// orders of its opening. Off: at the opening of a bar, before its orders trade, behind each fill and
    /// at the closing calculation.
    bool day_loss_at_each_price = false;
    /// When the drawdown is asked. On: behind each order that has closed units, and nowhere else. The
    /// highest equity is the highest of these moments alone, beside the first one of the run: a profit
    /// that comes and goes between two closes doesn't raise it. Off: at the opening of a bar, behind each
    /// fill and at the closing calculation, and the highest equity is that of all these looks.
    bool drawdown_behind_closes = false;
    /// What makes a day a lost one. On: the account is worth less at its last price than at that of the day
    /// before, open lots included. Off: its closed trades have lost.
    bool loss_days_count_open = false;
    /// On: a market order has its turn on the way of a bar, too: where the way stands when the order is
    /// sent, or when a fill gives it its entry or its lots. Off: it waits for the next opening, or for
    /// the round behind the closing calculation.
    bool market_trades_on_the_way = false;
    /// What a chart bar's own open and close are for orders where its smaller bars or samples begin or
    /// end at another price. On: each is a price that the bar jumps to. The bar begins at its own open,
    /// and at its own close the orders have a turn ahead of the closing calculation. Off: no order
    /// trades at either. The bar begins with the first smaller price, and at its own close only the
    /// account looks.
    bool chart_open_and_close_trade = false;
    /// Who has a turn behind the closing calculation in a run with NativeCloseExecution::
    /// AfterCalculation. On: every order. Off: only a market order, unless the run is fed by prints.
    bool priced_orders_on_close = false;
    /// Where the way of a bar goes on, for what the fill of a limit with extra ticks brings. On: from
    /// the price at which the limit has got them. The trail of a child still counts the limit's own
    /// price first. Off: from the limit's own level, at which it trades.
    bool way_on_from_distance = false;
    /// When a program hears of the fills on the way of a bar. On: the way from one price of the bar, or of
    /// its smaller bars, to the next is one step. Its orders trade on the way, each at its own price. The
    /// program hears of all of them where the step ends, calculates there, and the account looks there.
    /// What the program sends then starts from that price and has its first turn where the next step
    /// begins. The limits of the risk are measured behind each fill all the same. Off: the program hears of
    /// the fills of a halt at once, the account looks behind them, and what the program sends has its turn
    /// on the rest of the way.
    bool fills_told_at_next_price = false;
};

/// One risk threshold. `value` is account currency when `percent` is
/// false, and a percentage of the limit's own basis equity — the running peak
/// for a drawdown, the day's opening equity for an intraday loss — when it is
/// true. Percent is out of 100: 2.5 means two and a half percent.
struct NativeLossLimit {
    double value = 0.0;
    bool percent = false;
};

/// Which day a risk limit's "day" is. SessionDay is the run's own session
/// calendar: the trading date of the session that contains the instant
/// (native_calendar::session_day_ordinal), so an overnight session is one day.
/// CalendarDayInTimezone is the plain civil date in the spec's scheduling
/// timezone, which is what a host that reports by wall-clock date wants. The
/// two differ exactly where a session crosses midnight.
enum class NativeRiskDay : std::uint32_t {
    SessionDay = 0,
    CalendarDayInTimezone = 1,
};

/// What a breach does. BlockOpenings refuses every opening while the block lasts and leaves the live
/// book alone. FlattenAndBlock also closes the whole position, at once and at the price of the breach,
/// or at its turn with NativeOrderRules::account_closes_wait.
enum class NativeRiskAction : std::uint32_t {
    BlockOpenings = 0,
    FlattenAndBlock = 1,
};

/// Generic account risk limits, entirely opt-in: a spec that leaves
/// `NativeRunSpec::risk` unset evaluates nothing, appends no event and folds
/// nothing into the continuation digest. The existing per-opening caps
/// (max_abs_units, max_open_lots, allowed_open_directions) are unchanged and
/// independent of this block.
///
/// Every limit is measured at three points of each script bar — its open, its
/// own close calculation, and behind each fill — against the marked equity
/// there, which holds the open profit and loss:
///   max_drawdown              equity has fallen from its running peak by at
///                             least the limit (percent: of that peak)
///   max_intraday_loss         equity is below the day's opening equity by at
///                             least the limit (percent: of that opening
///                             equity). The day's first test or fill sets it:
///                             the open is tested before its orders trade.
///   max_consecutive_loss_days N consecutive days each closing with a realized
///                             loss. A day that closes with a realized profit
///                             or with no realized result restarts the count.
///                             What open lots gain or lose is no result.
///   max_fills_per_day         N applied fills within the day, counted as they
///                             settle; reaching it blocks the next opening,
///                             not the fill that reached it
///
/// A drawdown or consecutive-loss-days breach blocks openings to the end of
/// the run; the two intraday limits block to the end of their own day. An
/// opening that was sent before the breach is asked at its fill.
/// NativeRunSpec::order_rules has a word for each of these that brokers do
/// otherwise: when the two losses are measured, whether open lots count in a
/// lost day, what a breach does to later calls, and when its close trades.
/// TradingView's own strategy.risk.* rules are not this model: they stay in
/// the source layer, which never sets this block.
struct NativeRiskLimits {
    std::optional<NativeLossLimit> max_drawdown;
    std::optional<NativeLossLimit> max_intraday_loss;
    std::optional<std::uint32_t> max_consecutive_loss_days;
    std::optional<std::uint32_t> max_fills_per_day;
    NativeRiskDay day_basis = NativeRiskDay::SessionDay;
    NativeRiskAction action = NativeRiskAction::BlockOpenings;
};

/// Native hosts normally require every confirmed bar to name a canonical input
/// slot.  A host whose feed carries provider labels can retain the caller's
/// strictly-increasing timestamps as its decision labels instead.  This is a
/// feed-shape policy, not a source-language one, and it remains a run-spec
/// value so the two modes never share a continuation.
enum class NativeSlotLabelPolicy : std::uint32_t {
    Canonical = 0,
    FeedTolerant = 1,
    /// Deprecated spelling of FeedTolerant; identical value, kept so existing
    /// hosts and the source adapter compile unchanged.
    LegacyTolerant = FeedTolerant,
};

/// Generic ordering for a modeled OHLC path. Auto retains the open-proximity
/// rule; the forced modes make the first excursion explicit for replay/live
/// hosts without relying on process-global or source-language state.
enum class NativePathOrder : std::uint32_t {
    Auto = 0,
    HighFirst = 1,
    LowFirst = 2,
};

/// Explicit, opt-in admission exceptions for a tolerated input-feed shape.
/// They are separate from slot labels because a host may need the tolerant
/// price / unavailable-volume admission while retaining canonical calendar
/// labels.  This is a feed-shape policy, not a source-language one.
enum class NativeFeedTolerance : std::uint32_t {
    None = 0,
    /// Any finite price is valid in batch, warmup and live bars, in the smaller
    /// bars, the finer feed and ticks. So is NaN as the volume of a bar or tick:
    /// the feed has none for it.
    BatchStructuralBars = 1u << 0,
    /// On its own, admits non-negative warmup prices but still requires
    /// a positive final close.
    WarmupNonNegativeOHLC = 1u << 1,
};

/// Deprecated spelling of the tolerance type. Same type, same values, same
/// hash; kept so existing hosts and the source adapter compile unchanged.
using NativeLegacyTolerance = NativeFeedTolerance;

/// Whether one NativeFeedTolerance bit is set in a run's mask. Prefer it to
/// testing the bits by hand; `enabled` is the run's own value and `requested` the
/// single bit being asked about.
constexpr bool native_feed_tolerance_enabled(
        NativeFeedTolerance enabled, NativeFeedTolerance requested) noexcept {
    return (static_cast<std::uint32_t>(enabled)
            & static_cast<std::uint32_t>(requested)) != 0u;
}

/// A feed that accepts any finite price in a backtest does so live too.
constexpr bool native_feed_accepts_signed_prices(NativeFeedTolerance enabled) noexcept {
    return native_feed_tolerance_enabled(enabled, NativeFeedTolerance::BatchStructuralBars);
}

/// Deprecated spelling of native_feed_tolerance_enabled.
constexpr bool native_legacy_tolerance_enabled(
        NativeFeedTolerance enabled, NativeFeedTolerance requested) noexcept {
    return native_feed_tolerance_enabled(enabled, requested);
}

/// An owned lower-timeframe execution path.  It is deliberately a run-spec
/// value rather than a caller borrow: public begin arguments expire when the
/// begin call returns, whereas native matching may need the lower bars later
/// while sealing an aggregated script bar.
struct IntrabarPath {
    /// No intrabar path: the confirmed OHLC waypoints are the whole modeled walk, and
    /// on_native_sub_bar never fires. The default.
    struct none {};
    enum class SampleEligibility : std::uint32_t {
        /// Native hosts retain continuous matching between generated samples
        /// unless they explicitly request point-only sample eligibility.
        ContinuousSegments = 0,
        DistributionSamples = 1,
    };
    /// A RETAINED finer feed: the host's own lower-timeframe bars, the literal they
    /// are at, and the sampling policy over them. It is the only alternative that has
    /// sub-bars of its own, so it is what makes on_native_sub_bar reachable, and
    /// it is what gives the margin model a delivered
    /// sample to re-evaluate at instead of a whole-bar waypoint.
    /// Each bar is walked by its own four turning points. One that traded nothing
    /// at one price (volume 0) is one point, walked once, unless the run sets
    /// walk_still_sub_bars.
    /// C spelling: PF_NATIVE_INTRABAR_LOWER_TF.
    struct lower_tf {
        std::vector<Bar> bars;
        std::string tf;
        int samples = 4;  // This and the four below change no fill: every bar gives its own points.
        MagnifierDistribution distribution = MagnifierDistribution::ENDPOINTS;
        bool volume_weighted = false;
        int volume_weighted_min_samples = 2;
        int volume_weighted_max_samples = 64;
        SampleEligibility sample_eligibility = SampleEligibility::ContinuousSegments;
    };
    /// A synthesized path has no retained lower feed. The driver samples each
    /// script bar's own OHLC path through the generic sampler declared in
    /// include/pineforge/magnifier.hpp. Its point-only eligibility is inherent
    /// to this mode, so there is no separate SampleEligibility member.
    struct synthesized {
        int samples = 4;
        MagnifierDistribution distribution = MagnifierDistribution::ENDPOINTS;
        bool volume_weighted = false;
        int volume_weighted_min_samples = 2;
        int volume_weighted_max_samples = 64;
    };
    /// The three alternatives as one value. Exhaustive; use the accessors below rather
    /// than std::get_if at call sites.
    using value_type = std::variant<none, lower_tf, synthesized>;

    value_type value = none{};

    /// Whether this run declares no intrabar path at all.
    bool is_none() const noexcept { return std::holds_alternative<none>(value); }
    /// The retained finer feed, or nullptr when this is not the lower_tf alternative.
    const lower_tf* lower() const noexcept { return std::get_if<lower_tf>(&value); }
    /// The mutable retained finer feed, or nullptr; a staged spec's feed is copied by
    /// configure_native, so mutating it afterwards changes nothing about the run.
    lower_tf* lower() noexcept { return std::get_if<lower_tf>(&value); }
    /// The synthesized sampling policy, or nullptr when this is not that alternative.
    const synthesized* synthesized_path() const noexcept {
        return std::get_if<synthesized>(&value);
    }
    /// The mutable synthesized sampling policy, or nullptr.
    synthesized* synthesized_path() noexcept { return std::get_if<synthesized>(&value); }
};

/// One declared higher-timeframe series of the run's own symbol, the native
/// equivalent of request.security(syminfo.tickerid, tf, ...). The kernel
/// aggregates the accepted input into `tf` buckets and delivers each completed
/// bucket to the host; nothing here configures a source language.
///
/// A subscription is a series INSTANCE, not a period: several may declare the
/// same `tf`, each gets its own evaluator and bucket state, and each is
/// identified — in NativeTimeframeBarContext::subscription and in
/// native_series_bar() — by its own index in NativeRunSpec::subscriptions.
/// The one thing same-period instances cannot each own is a different
/// `authoritative_bars` feed; see DuplicateSubscriptionTimeframe.
///
/// `tf` must pair with NativeRunSpec::input_tf exactly as script_tf does
/// (native_calendar::compatibility) and may not be strictly finer than the
/// input: a lower-timeframe array is a different contract.
///
/// `authoritative_bars` are the exchange's own bars of that timeframe, at most
/// one per completed bucket. When present, a completed bucket takes its
/// OHLCV from the bar keyed to the same period, and those stamps become the
/// period partition: the feed store is TradingView-calibrated, so "W"/"M"
/// buckets are built from installed DAILY bars and a session with no stamp of
/// its own folds into the next trade date's bar. A host that supplies them
/// inherits those rules (docs/pages/native-engine.md).
///
/// `lookahead` is Pine's barmerge.lookahead_off (false, the default: the
/// bucket is delivered on the primary input that reveals its close, including
/// an input whose slice has no closing feed bar (NativeCompletionKind::LazyComplete))
/// or lookahead_on (true: the completed bucket's final values are delivered on
/// the historical primary input whose slice held its first contributing feed
/// bar). Realtime input has no historical projection, so both modes deliver
/// when the bucket completes.
///
/// `gaps` is Pine's barmerge.gaps_off (false, the default: a delivered bucket
/// stands until the next delivery replaces it) or gaps_on (true: the series is
/// CLEARED on every accepted input that delivers no bucket of its own, so
/// native_series_bar() answers nullopt — the empty that stands for na — on
/// exactly the bars the series does not publish on). It changes nothing about
/// which buckets complete, when they are delivered, or what they contain.
///
/// `source` names the bars the series is built from. Input (the default, and
/// the whole surface described above) aggregates the accepted input.
/// AuxiliaryFeed aggregates NativeRunSpec::auxiliary_feed instead — the finer
/// bars the input does not have — so `tf` then pairs with the FEED's timeframe
/// exactly as script_tf pairs with input_tf, and may be finer than the input,
/// equal to it or coarser. See NativeAuxiliaryFeed for the routing rule.
/// InstrumentFeed reads ANOTHER instrument's own bars: the
/// NativeRunSpec::instrument_feeds entry keyed by (`instrument`, `tf`),
/// delivered bar for bar and aggregated by nothing. See NativeInstrumentFeed
/// for its delivery rule; `lookahead` and `gaps` keep their meaning there.
enum class NativeSeriesSource : std::uint8_t {
    Input = 0,
    AuxiliaryFeed = 1,
    InstrumentFeed = 2,
};

struct NativeTimeframeSubscription {
    std::string tf;
    std::vector<Bar> authoritative_bars;
    bool lookahead = false;
    bool gaps = false;
    NativeSeriesSource source = NativeSeriesSource::Input;
    /// InstrumentFeed only: the instrument key of the feed the series reads,
    /// compared byte for byte with NativeInstrumentFeed::instrument. Empty for
    /// every other source, which is the whole established surface.
    std::string instrument;
};

/// An auxiliary feed of the run's OWN symbol at a timeframe strictly finer
/// than the input: the bars the input feed does not have. It drives nothing by
/// itself — no matching point, no calculation, no script bar — and is read
/// only by the declared series whose `source` is AuxiliaryFeed.
///
/// `tf` must parse, and input_tf must pair over it exactly as a script_tf pairs
/// over an input_tf, strictly coarser: "1" under a "15" input, "15" under "D".
/// `bars` are strictly increasing in time and may be empty (a stream that
/// learns every bar live, NativeStrategyHost::append_auxiliary_bars).
///
/// Routing is by time and by nothing else. When an input bar is accepted, every
/// feed bar not yet consumed that opened BEFORE that input's period ended
/// (NativeInterval::next_period_open_ms of the input's own interval) is folded,
/// in feed order, into each AuxiliaryFeed series, ahead of that input's
/// aggregation, matching and calculation — the delivery point a series built
/// from the input has. So bars inside the input ride on it; bars in a hole of
/// the input ride on the next accepted input; bars earlier than the first
/// input are folded on that first input, which is how a host supplies history
/// the input does not reach; and bars later than the last input's period are
/// never folded. There is no chart-slice mapping, no label re-keying and no
/// deferred publication: those are a source layer's.
struct NativeAuxiliaryFeed {
    std::string tf;
    std::vector<Bar> bars;
};

/// One named column an instrument feed carries beside its OHLCV: one value
/// per bar, in bar order. The kernel stores, validates and digests it and
/// reads nothing in it; a NaN value is an absent one.
struct NativeInstrumentColumn {
    std::string name;
    std::vector<double> values;
};

/// Another instrument's own bars of one timeframe, installed as data. A run
/// may hold any number of them, keyed by (`instrument`, `tf`); a declared
/// series reads one through NativeSeriesSource::InstrumentFeed. The feed
/// drives nothing by itself -- no matching point, no calculation, no script
/// bar -- and the kernel guesses no calendar for the instrument: every bar
/// carries its own close, `close_ms[i]`, beside its open, `bars[i].timestamp`.
///
/// `instrument` is an opaque key (no venue or symbol grammar is read). `tf`
/// must parse; it is part of the key and pairs with nothing, so a feed may be
/// finer or coarser than the input. `bars` are strictly increasing, their
/// prices finite, their volume finite and nonnegative or NaN (the instrument
/// publishes none). `close_ms` has one entry per bar, each after its own open
/// and at or before the next bar's open. `columns` each hold one value per bar.
///
/// Delivery is by interval and by nothing else. On each accepted input, a
/// series reading the feed is handed, in feed order, every bar it has not yet
/// been handed that is visible at that input:
///   lookahead = false: bars whose close_ms <= the input's
///     NativeInterval::last_traded_close_ms -- the bars that have closed by
///     the time the input has;
///   lookahead = true: bars whose open <= the input's NativeInterval::open_ms
///     -- the bar in progress at the input's open included, with the final
///     values the feed gives it.
/// The input's interval is its calendar interval: under a raw label
/// partition, whose inputs carry no duration, the interval the run's session,
/// zone and input timeframe give the input's label. The last bar handed over
/// is the series' visible value
/// (native_series_bar()), each delivery reaches on_native_timeframe_bar, and
/// the delivery point is the one every series has: after on_native_input,
/// before the input is aggregated, matched or calculated. So bars earlier
/// than the first input are handed over on that first input (history), a
/// bar the feed carries past the last input's horizon never is, and every
/// bar is handed over exactly once, in order: a host that counts deliveries
/// knows the feed index of each. `gaps` is the subscription contract's: true
/// clears the series on every accepted input that hands it nothing.
/// NativeTimeframeBarContext::interval is the bar's own: open_ms and
/// eligible_open_ms its open, last_traded_close_ms and next_period_open_ms
/// its close_ms, next_input_open_ms the next feed bar's open (its close_ms
/// for the last bar); completion is Confirmed.
///
/// Opt-in: absent (empty) is the whole default surface, and the continuation
/// digest folds the feeds only when there are any. Historical runs only:
/// stream_begin refuses a spec that installs one.
struct NativeInstrumentFeed {
    std::string instrument;
    std::string tf;
    std::vector<Bar> bars;
    std::vector<std::int64_t> close_ms;
    std::vector<NativeInstrumentColumn> columns;
};

/// What the kernel keeps of a run's event record, the rows native_events()
/// returns (the bounded event journal). It is reporting: no fill, no decision and no
/// state the continuation folds depends on it; it bounds what a run holds.
///
/// Window, the default, keeps the command journal only until every reader has
/// consumed it. A host that polls native_events() acknowledges what it has
/// read (NativeStrategyHost::native_acknowledge_events) and the kernel drops
/// the acknowledged events at the next script-bar boundary; a host that never
/// acknowledges is served by its callbacks alone, and its window closes at
/// every script-bar end. The kernel never drops an event its own live state
/// still reads -- a deferred group-adjustment chain, an applied notification
/// not yet delivered -- and keeps no driver point and no account observation.
/// Memory is O(live + replaces): plain replaces retain a small chain index.
///
/// Commands keeps the whole command journal and every account observation,
/// and no driver point. Full keeps everything: the command journal, every
/// driver point and every account observation, which is the record every run
/// kept before this field existed and is O(run) in memory. A host that reads
/// the whole run's events once it has ended asks for Full (or Commands).
///
/// Folded into the spec digest only when it is not Window, so a spec that
/// leaves the default keeps the digest it had before the field existed.
enum class NativeEventRetention : std::uint32_t {
    Window = 0,
    Full = 1,
    Commands = 2,
};

/// Native callback budget: docs/pages/native-engine.md, Chronology contract.
inline constexpr std::uint32_t kNativeDefaultRecalculationsPerPoint = 8;

/// One complete setup value, staged/copied by NativeStrategyHost before it is
/// applied at begin. This aggregate owns no host phase, consumed-run counter,
/// parsed-calendar authority, physical account, or C transport presence mask.
/// Empty required strings and zero capital/value/FX defaults make an incomplete
/// value invalid; a missing quantity step uses the machine unit. No
/// timezone/timeframe/instrument facts are inferred.
struct NativeRunSpec {
    native_order::RunIdentity identity;
    std::string input_tf;
    std::string script_tf;
    /// A public begin with fewer than two bars may not establish a timeframe.
    /// This preserves that explicit state without inventing a clock literal.
    bool timeframe_undetected = false;
    /// Strict native hosts retain the canonical slot-label rule. A provider
    /// feed may opt into raw, strictly-increasing caller labels.  The declared
    /// type spellings below are the ones the native C++ ABI guard pins.
    NativeSlotLabelPolicy slot_label_policy = NativeSlotLabelPolicy::Canonical;
    NativeFeedTolerance legacy_tolerance = NativeFeedTolerance::None;
    NativePathOrder path_order = NativePathOrder::Auto;

    std::string ticker;
    std::string tickerid;
    std::string type;
    std::string currency;
    std::string basecurrency;
    std::string description;
    std::string volumetype;

    std::string timezone;
    std::string session;        // Empty and "24x7" are distinct all-day literals.
    std::string chart_timezone; // Optional observation metadata; empty stays empty.

    double initial_capital = 0.0;
    double point_value = 0.0;
    double account_fx = 0.0;    // One positive scalar, not a timestamped FX series.
    double price_tick = 0.0;       // Finite, nonnegative; zero is valid only with price_grid None.
    std::uint32_t slippage_ticks = 0; // <= INT_MAX; applied after rounding.
    NativePriceGrid price_grid = NativePriceGrid::None;
    NativeGridRounding grid_rounding = NativeGridRounding::HalfUp;
    NativeFeeKind fee_kind = NativeFeeKind::Percent;
    double fee_value = 0.0;     // A percent for Percent (0.1 charges 0.1 % of the fill's
                               // value, a credit below zero), else cash per unit/execution.
    std::optional<double> quantity_grid; // Positive admission grid; absent counts explicit sizes in units of the book, 1e-8 or larger.
    NativeCloseExecution close_execution = NativeCloseExecution::NextEligiblePoint;
    NativeAbortReporting abort_reporting = NativeAbortReporting::Error;
    std::optional<double> max_abs_units; // Positive resulting-book opening cap.
    // Each match counts the lots that survive the fill plus any new lot.
    // Pending orders neither reserve nor release a place.
    std::optional<std::uint64_t> max_open_lots;
    NativeOpenDirections allowed_open_directions = NativeOpenDirections::Both;
    std::optional<double> initial_margin_fraction; // Positive fraction, not percent;
                                                 // no maintenance liquidation.
    /// Opt-in generic margin model. Mutually exclusive with
    /// initial_margin_fraction, which remains the one-scalar spelling. Folded
    /// into the continuation digest only when it is present, so a spec that
    /// declares none keeps its pre-margin-model identity byte for byte.
    std::optional<NativeMarginModel> margin;
    /// Opt-in generic account risk limits. Absent is the whole default
    /// surface: nothing is measured, no risk event is appended, and the
    /// continuation digest is the pre-risk one. Folded into it only when the
    /// block is present, exactly as `margin` is.
    std::optional<NativeRiskLimits> risk;
    NativeReportPolicy report_policy = NativeReportPolicy::HostRecorded;
    /// Report a position still open at run end as a mark-to-market closed row
    /// at the last close. KernelRecorded only, and reporting only: the live
    /// book, the realized sums and every hash are left exactly as the run left
    /// them. Inert under HostRecorded, whose host owns the whole report series.
    bool report_open_position_at_end = false;
    /// When the report measures the equity: once per closing calculation, at the
    /// bar's close, or, if true, at every price the run looks at and behind
    /// every fill as well. It decides the largest drawdown and run-up, the open
    /// profit, and whether a live report shows the account at its last point or
    /// as it stands now. The curve has the same points either way. Ten units
    /// bought at 100 on a capital of 10,000, and a bar that falls to 90 and
    /// closes at 100: the largest drawdown is 0, or 100. If true, the largest
    /// position counts every fill also under KernelRecordedAtHostMarks. There
    /// each point that the host marks is measured too, whether true or not.
    bool report_every_look = false;
    /// When the fee of an entry counts in the report: with the close it belongs
    /// to, or, if true, from the moment it is paid. It decides the points of the
    /// curve, the largest drawdown and run-up, the net profit, the gross loss
    /// and the commission. A fee of 10 on a capital of 10,000, and a bar that
    /// closes at the entry's price: the point is 10,000, or 9,990.
    /// Each of these two is part of the run identity only when it is true, and
    /// under KernelRecordedAtHostMarks never.
    bool report_entry_fee_when_paid = false;
    /// Whether a batch whose bars end inside a chart period calculates that
    /// period once, at the end, with the bars there are, as a chart shows its
    /// open bar. The calculation says NativeCompletionKind::LazyComplete; with
    /// more bars it can come out otherwise. False: a period that the input leaves
    /// open is not calculated. A stream keeps it open for its next input either
    /// way. Part of run identity only in a batch that ends so.
    bool calculate_unfinished_period = false;
    /// Calculation timing. Every set of events includes the closing calculation.
    /// max_recalculations_per_point bounds fill calculations at
    /// one matching point: further executions at that point are still applied
    /// and still delivered to on_native_applied, they just stop driving a new
    /// calculation. Zero is a legal bound and means "deliver, never
    /// recalculate". All three fold into the continuation hash only once the
    /// events or the open-bar view are non-default.
    NativeCalculationTrigger calculation = NativeCalculationTrigger::BarClose;
    std::uint32_t max_recalculations_per_point = kNativeDefaultRecalculationsPerPoint;
    NativeOpenBarView open_bar_view = NativeOpenBarView::Complete;
    IntrabarPath intrabar{};
    /// Declared higher-timeframe series. Empty is the whole default surface:
    /// no evaluator is registered, no feed is prepared, and the run spec's
    /// continuation digest is the pre-subscription one.
    std::vector<NativeTimeframeSubscription> subscriptions;
    /// Opt-in auxiliary finer feed. Absent is the whole default surface:
    /// nothing is stored, nothing is routed, and the continuation digest is the
    /// pre-feed one. Folded into it only when the block is present, exactly as
    /// `margin` and `risk` are.
    std::optional<NativeAuxiliaryFeed> auxiliary_feed;
    /// Opt-in feeds of other instruments. Empty is the whole default surface:
    /// nothing is stored, nothing is delivered, and the continuation digest is
    /// the pre-feed one. Folded into it only when there are any, exactly as
    /// `auxiliary_feed` is. See NativeInstrumentFeed.
    std::vector<NativeInstrumentFeed> instrument_feeds;
    /// What native_events() can still return; see NativeEventRetention.
    /// Folded into the spec digest only when it is not Window.
    NativeEventRetention event_retention = NativeEventRetention::Window;
    /// How many ticks past its level the price has to be before a plain limit trades:
    /// below for a buy limit, above for a sell limit. A crossing books the limit price.
    /// A run that has neither smaller bars nor a made path asks the distance at every
    /// price but a bar's opening: on its way, and at every print, the first of a bar too.
    /// An opening that has reached the limit trades it at that price, also in a bar
    /// without a print. What is sent at an opening, in its hook say, meets that price as
    /// the first of the way. Zero (the default) lets a touch qualify. Not asked with
    /// `Limit::fill_through` or `Limit::ignore_penetration`, or of a stop-limit unless
    /// `NativeOrderRules::limit_distance_behind_stop` is on. Needs a positive price
    /// tick. Folded into the continuation digest only when nonzero.
    std::uint32_t limit_fill_penetration_ticks = 0;
    /// Opt-in quantity tolerance, in units (finite, positive): two quantities
    /// within it of each other are one quantity to the settlement. A close
    /// that comes within it of the end of a lot ends there, and a lot of at
    /// most this size right behind goes along. The fill reports the size of
    /// the request and pays for the units that it trades: with a tolerance of
    /// 0.01 a Reduce of 0.995 closes a lot of 1 whole, reports 0.995 and pays
    /// for 1 (docs/native-settlement.md, "Quantity tolerance"). Absent, a close
    /// ends by its own size, to the unit that the book counts. A quantity that
    /// can't be booked is that request's
    /// MatchRejectReason::UnrepresentableQuantity. The continuation digest
    /// folds the value only when present.
    std::optional<double> quantity_tolerance;
    /// On a confirmed or continuous lower path, offer each literal OHLC
    /// destination as a matching point. Eligible markets execute there after
    /// earlier crossings on that leg. Independent of calculation cadence.
    /// False keeps the ordinary path and contributes nothing to run identity.
    bool exact_waypoint_execution = false;
    /// In a run fed by prints, an interval in trading hours that passes
    /// without one is a bar at the last price, with volume zero. False: it is
    /// no bar, and the next print opens the next one. Closed hours make no bar
    /// either way. Only false, in a run fed by prints, affects run identity.
    bool quiet_interval_bars = true;
    /// Which moment's rate counts where the account's rate changes in time
    /// (NativeFxCurve). False: the one in force at each price's own moment. A
    /// step counts from its own time on, and a bar's close has the moment of
    /// the next opening. True: a chart bar keeps the rate of its opening to
    /// its end, its close and its closing calculation included.
    /// Only false, in a run with a curve, affects run identity.
    bool account_fx_at_bar_open = false;
    /// Whether the run may start with no money, an initial_capital of 0. The
    /// report then leaves the percentages of the starting capital empty. False:
    /// 0 is refused, so a capital that nobody gave is found at setup. Not part
    /// of run identity, which has the capital itself.
    bool allow_zero_capital = false;
    /// Whether the account rounds money to ten significant digits, never
    /// coarser than one unit of the currency: what an opening or a margin
    /// call needs and restores, a fee and each lot's share of it, what a lot
    /// could have made or lost, and a share of the equity that buys. A size is
    /// then its count of 1e-8 units times 1e-8 (0.7 reads 0.70000000000000007),
    /// gains and losses are added up apart, the losses with what the open lots
    /// have paid at their entries, and a single lot's average is its price times
    /// its size, divided by the size. What is held counts at the nearest tick of
    /// each print, whatever price_grid says, and a fill with slippage on a price
    /// grid is a whole count of ticks times the tick. False: no money is rounded, a
    /// size is the double next to its decimal, the net profit is one sum, each open
    /// lot bears its own fee, a single lot has its own price, each print counts as
    /// it is, and slippage is added to the price of the tick. Only true affects run
    /// identity, which is the spec digest and the continuation hash.
    bool ten_digit_money = false;
    /// Whether a smaller bar that traded nothing at one price (volume 0) is walked
    /// like any other: open, both extremes, close. False: it is one point. Only
    /// true affects run identity.
    bool walk_still_sub_bars = false;
    /// How the run treats its orders, its margin calls and its risk limits.
    NativeOrderRules order_rules;
    /// Whether the bars of a declared series lie on the grid of a chart. False:
    /// they go by the trading hours and by the bars that came. One within the day
    /// ends with the hours, at their close as at a break, and what prints behind
    /// is a bar of its own; a week or a month has the time at which its first day
    /// with a bar opens. True: one within the day holds every input of its cell,
    /// also from behind the close, and one that a break cuts comes with the first
    /// input after it; the first week or month of a run can have the time at which
    /// it opens itself, though nothing traded then, and so can any of the chart's own;
    /// round the clock a day, a week or a month that has bars of its own waits for its
    /// close, whatever the type, and so does every bar where the hours leave no close
    /// between two days, as 1700-1700 does (see "Bars on the grid of a chart" in
    /// docs/pages/native-engine.md). Only true affects run identity.
    bool series_on_chart_grid = false;
    /// Whether a bar of a declared series waits for its close on a day whose data stop
    /// earlier: it then comes with the first input of the next session. False: the
    /// instrument's type decides. The bar waits for forex, cfd and crypto, and comes
    /// with the day's last input for every other type and for none, unless
    /// series_on_chart_grid or the hours let it wait. A day listed with an earlier close ends the
    /// bar there either way, and where the close of a bar lies is for
    /// series_on_chart_grid alone to say. On that grid a run over history ends a bar
    /// that waits with the chart's bar that reaches the close, also when the last
    /// inputs of that one are missing. Only true affects run identity, and under
    /// KernelRecordedAtHostMarks neither does.
    bool series_wait_for_close = false;
    /// Where bars of several weeks or months are counted from. False counts
    /// them once: weeks from Monday, 29 December 1969, months from January of
    /// the year 0. True counts them in each year: weeks from its first Monday,
    /// where the days before it belong to the last bar of the year before, and
    /// months from its January. The last bar of a year can then be shorter.
    /// Only true affects run identity.
    bool restart_periods_each_year = false;
    /// Whether the feed of a live run sends closing prints: one more bar, or trades, stamped
    /// at the close itself. A batch lays such a bar into the chart's last bar of the day where
    /// that one holds the close. True: a live run takes it, and the chart's bar waits for it
    /// until a later bar or a time behind the close is told. False: the chart's bar ends as
    /// soon as the time told reaches the close, and a bar stamped at the usual close that it
    /// would hold is refused. Only true affects run identity.
    bool closing_prints = false;
    /// Whether that feed sends such a print in front of each break inside the trading day as
    /// well, such as noon or the end of a night. True, with closing_prints: the chart's bar waits
    /// for these, too. Only true affects run identity.
    bool prints_at_breaks = false;
    /// The most unfilled orders the book may hold at once. An order counts
    /// as soon as it enters the book, even if its size is set at the fill.
    /// A child that waits for its parent does not count; a standing exit does.
    /// One more order stops the run with max_unfilled_orders_exceeded.
    /// Only a value other than the default of 100000 affects run identity.
    std::uint64_t max_unfilled_orders = order_machine::kDefaultMaxUnfilledOrders;
    std::string country;
    SessionCorrections session_corrections;
    SessionHolidays session_holidays;
    /// Which bars a declared series of days, weeks or months holds. Empty and "extended":
    /// every bar handed over. "regular": only a bar that opens in the hours or is the print
    /// at their close, whatever its date. Hours that name their days and have a night apart
    /// from the day leave the other dates out, but a week or a month with authoritative bars
    /// holds these all the same. A series within the day holds every bar under each word. Run
    /// identity takes in a word that is given.
    std::string session_kind;
    std::string regular_hours;   // The hours of the "regular" kind; empty when not given.
    std::string extended_hours;  // The hours of the "extended" kind; empty when not given.
};

/// Validation reports the first field it refused, in deterministic order.
/// Each name refers to a NativeRunSpec member or one of its nested blocks.
enum class NativeRunSpecField : std::uint8_t {
    None,
    SessionKey, RunNumber, InputTimeframe, ScriptTimeframe,
    Ticker, TickerId, Type, Currency, BaseCurrency, Description, VolumeType,
    Timezone, Session, ChartTimezone,
    InitialCapital, PointValue, AccountFx, PriceTick, SlippageTicks,
    FeeKind, FeeValue, QuantityGrid, CloseExecution, AbortReporting, MaxAbsUnits, MaxOpenLots,
    AllowedOpenDirections, InitialMarginFraction,
    IntrabarTimeframe, IntrabarSamples, IntrabarDistribution, IntrabarVolumeSamples,
    IntrabarSampleEligibility,
    TimeframeUndetected,
    SlotLabelPolicy, LegacyTolerance,
    PathOrder,
    ReportPolicy,
    PriceGrid, GridRounding,
    SubscriptionTimeframe, SubscriptionBars,
    MarginModel, MarginInitial, MarginMaintenance, MarginSizing,
    MarginCallMultiple, MarginMinUnits, MarginCheck,
    MarginEquityBasis, MarginLevelBase,
    Calculation, OpenBarView,
    RiskLimits, RiskDrawdown, RiskIntradayLoss, RiskLossDays, RiskFillsPerDay,
    RiskDayBasis, RiskAction,
    AuxiliaryFeedTimeframe, AuxiliaryFeedBars, SubscriptionSource,
    EventRetention,
    QuantityTolerance,
    InstrumentFeedInstrument, InstrumentFeedTimeframe, InstrumentFeedBars,
    InstrumentFeedClose, InstrumentFeedColumns, SubscriptionInstrument,
    Country, SessionCorrections, SessionHolidays,
};

/// Why a field was refused. Read it beside NativeRunSpecValidation::field: the
/// error says what is wrong and the field says where. Each feature's own suite
/// pins the refusals of the fields it owns — the subscription and auxiliary-feed
/// rows in tests/test_native_auxiliary_feed.cpp, the margin rows in
/// tests/test_native_margin_model.cpp, the risk rows in
/// tests/test_native_risk_limits.cpp.
enum class NativeRunSpecError : std::uint8_t {
    None,
    EmptyRequiredString,
    EmbeddedNul,
    InvalidUtf8,
    ZeroRunNumber,
    InvalidTimeframe,
    IncompatibleTimeframes,
    UnresolvedTimezone,
    InvalidSession,
    NotFinitePositive,
    SlippageOutOfRange,
    UnknownFeeKind,
    NotFiniteNonnegative,
    UnknownCloseExecution,
    UnknownAbortReporting,
    UnknownOpenDirections,
    ZeroLotLimit,
    AllocationFailure,
    CalendarFailure,
    InvalidIntrabarPath,
    UnknownIntrabarSampleEligibility,
    InvalidUndetectedTimeframe,
    UnknownSlotLabelPolicy,
    UnknownLegacyTolerance,
    UnknownPathOrder,
    UnknownReportPolicy,
    UnknownPriceGrid,
    UnknownGridRounding,
    GridRequiresPriceTick,
    // A declared higher-timeframe series whose literal does not parse, or
    // whose pairing with input_tf is not one script_tf would accept.
    InvalidSubscriptionTimeframe,
    // A declared series strictly finer than input_tf. Lower-timeframe arrays
    // are a separate contract; this is never silently promoted.
    SubscriptionFinerThanInput,
    // Two declared series of the same period whose `authoritative_bars`
    // differ. Independent series share one feed for the same calendar unit
    // and count (M = 1M), or for fixed periods of equal duration (1 = 60S).
    // Declaring the same bars twice, or leaving
    // one (or both) empty, is accepted.
    DuplicateSubscriptionTimeframe,
    // Authoritative bars that are not strictly increasing in time.
    UnorderedSubscriptionBars,
    // Subscriptions declared with no detected input timeframe to pair with.
    SubscriptionWithoutTimeframe,
    // Both the generic margin model and the one-scalar initial-margin gate
    // were set. They are two spellings of the same admission authority.
    MarginModelConflict,
    UnknownLiquidationSizing,
    UnknownLiquidationCheck,
    // A margin equity basis / liquidation level base outside its enumeration.
    UnknownMarginEquityBasis,
    UnknownLiquidationLevelBase,
    // A calculation that is no set of events / open-bar view outside its enumeration.
    UnknownCalculationTrigger,
    UnknownOpenBarView,
    // A risk day basis / breach action outside its enumeration.
    UnknownRiskDay,
    UnknownRiskAction,
    // A declared risk count of zero. A limit of "no losing day at all" or
    // "no fill at all" is a blocked run, never a threshold, so it is named
    // rather than silently enforced.
    ZeroRiskLimit,
    // A margin-model side that declares neither an opening requirement
    // (`initial_*` is zero) nor a liquidation one (`maintenance_*` is unset).
    // The two are separate broker functions and a side may waive either, but
    // waiving both states nothing at all, so it is named rather than read as
    // "unlimited leverage, never liquidated". A side that wants just that has
    // a `maintenance_*` of zero.
    MarginSideUndeclared,
    // An auxiliary feed whose literal does not parse, or whose pairing under
    // input_tf is not one an input would accept under a script_tf.
    InvalidAuxiliaryFeedTimeframe,
    // An auxiliary feed that is not strictly finer than input_tf. The input
    // already carries its own timeframe and everything coarser.
    AuxiliaryFeedNotFinerThanInput,
    // Auxiliary bars that are not strictly increasing in time, or that carry
    // a non-finite price or volume.
    UnorderedAuxiliaryFeedBars,
    InvalidAuxiliaryFeedBar,
    // An auxiliary feed declared with no detected input timeframe to be
    // finer than.
    AuxiliaryFeedWithoutTimeframe,
    // A series source outside its enumeration.
    UnknownSeriesSource,
    // A series built from the auxiliary feed in a spec that declares none.
    SubscriptionWithoutAuxiliaryFeed,
    // A series built from the auxiliary feed and strictly finer than it.
    SubscriptionFinerThanAuxiliaryFeed,
    // Not a field at all: the CALL was refused before any field was judged,
    // because the host was not in the phase that call is legal in. Only a
    // setup call answers it -- validate_native_run_spec and the two
    // validate_native_* functions below judge a value, never a phase, and
    // never report it. NativeFxCurveError::WrongPhase is the same word for
    // the same reason on the curve. Read with NativeRunSpecField::None: there
    // is no "where", only a "when".
    WrongPhase,
    // An event retention outside its enumeration.
    UnknownEventRetention,
    // A cooperative abort left no run specification to reuse. This is a
    // lifecycle refusal, not a calendar validation failure, so it names no
    // field.
    AbortedHostNoReusableRunSpec,
    // A reused host may not change its bound session identity.
    SessionKeyChangedOnReuse,
    // A reused host may only consume a run number above its high-water mark.
    RunNumberNotAboveConsumedHighWater,
    // An instrument feed whose timeframe literal does not parse.
    InvalidInstrumentFeedTimeframe,
    // Two instrument feeds with one (instrument, timeframe) key.
    DuplicateInstrumentFeed,
    // Instrument bars that are not strictly increasing in time.
    UnorderedInstrumentFeedBars,
    // An instrument bar with a non-finite price, or a volume that is neither
    // NaN nor finite and nonnegative.
    InvalidInstrumentFeedBar,
    // close_ms of another length than the bars, or a close at or before its
    // own bar's open, or after the next bar's open.
    InvalidInstrumentFeedClose,
    // A column with an empty or repeated name, or another length than the bars.
    InvalidInstrumentFeedColumn,
    // An InstrumentFeed series naming an (instrument, tf) no feed installs.
    SubscriptionWithoutInstrumentFeed,
    // An InstrumentFeed series declaring authoritative bars: its bars are the
    // feed's own, so a second copy states nothing.
    InstrumentSubscriptionBars,
    // An instrument key on a series whose source is not InstrumentFeed.
    InstrumentOnNonInstrumentSeries,
};

/// Allocation-free facts suitable for the host's durable failure variant.
/// Render text at the presentation boundary, never store exception.what().
struct NativeRunSpecValidation {
    NativeRunSpecError error = NativeRunSpecError::None;
    NativeRunSpecField field = NativeRunSpecField::None;

    constexpr bool ok() const noexcept { return error == NativeRunSpecError::None; }
    constexpr explicit operator bool() const noexcept { return ok(); }
};

/// Complete validation, with deterministic first-error field order. Every
/// string is semantic UTF-8 without embedded NUL (all cross C-string v1).
/// Required: identity key, tickerid, scheduling timezone, and both timeframe
/// literals unless timeframe_undetected is explicitly set.
/// Empty chart timezone is preserved as optional observation metadata.
/// Calendar parsing/compatibility remain in native_calendar. Batch monthly
/// pairings are accepted here; stream-only restrictions belong to begin.
/// Calendar parsing may allocate. Allocation/other dependency exceptions are
/// converted into typed failure facts; the supplied spec is never changed.
NativeRunSpecValidation validate_native_run_spec(const NativeRunSpec& spec) noexcept;

/// Validate the whole value, then turn negative zero of the fee and initial capital into zero and joined
/// calculation events into the one value of their set. Failure preserves every input bit/string/optional.
/// Host usage: copy input into a candidate, normalize candidate, then stage
/// that same spec atomically; own copy-allocation/lifecycle failure handling.
NativeRunSpecValidation normalize_native_run_spec(NativeRunSpec& spec) noexcept;

/// Exactly the part of validate_native_run_spec that judges declared
/// higher-timeframe series, against a stated input timeframe: the pairing rule
/// (as script_tf pairs, never strictly finer), the literals, the order of any
/// authoritative bars, the one conflicting-feed refusal, and the
/// undetected-timeframe rule. A host that declares its series at begin
/// (NativeStrategyHost::declare_timeframe_subscriptions) is judged by this same
/// function, so a list accepted there is one configure_native would also have
/// accepted. Calendar parsing may allocate; failures are converted into typed
/// facts and nothing is changed.
NativeRunSpecValidation validate_native_timeframe_subscriptions(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected) noexcept;

/// The same judgement for a run that declares an auxiliary feed: the feed is
/// judged first (validate_native_auxiliary_feed), then every series, a series
/// built from the feed pairing with the FEED's timeframe. The three-argument
/// form above is this one with no feed, where such a series is refused as
/// SubscriptionWithoutAuxiliaryFeed.
NativeRunSpecValidation validate_native_timeframe_subscriptions(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected,
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed) noexcept;

/// The same judgement for a run that also installs instrument feeds: the
/// feeds are judged first (validate_native_instrument_feeds), then the
/// auxiliary feed and every series, an InstrumentFeed series naming one of
/// these feeds. The four-argument form above is this one with no instrument
/// feed, where such a series is refused as SubscriptionWithoutInstrumentFeed.
NativeRunSpecValidation validate_native_timeframe_subscriptions(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected,
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed,
        const std::vector<NativeInstrumentFeed>& instrument_feeds) noexcept;

/// Exactly the part of validate_native_run_spec that judges the instrument
/// feeds: each key's strings and timeframe literal, the one-feed-per-key
/// rule, and each feed's bars, closes and columns. Empty is always valid.
NativeRunSpecValidation validate_native_instrument_feeds(
        const std::vector<NativeInstrumentFeed>& instrument_feeds) noexcept;

/// Exactly the part of validate_native_run_spec that judges the auxiliary
/// feed, against a stated input timeframe: the literal, the strictly-finer
/// pairing under the input, the order and structure of its bars (prices above
/// zero, as in a run without BatchStructuralBars), and the undetected-timeframe
/// rule. An absent feed is always valid. A feed declared at begin
/// (NativeStrategyHost::declare_auxiliary_feed) is judged by the same rules.
NativeRunSpecValidation validate_native_auxiliary_feed(
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed,
        const std::string& input_tf, bool timeframe_undetected) noexcept;

/// Exact FNV-1a content digest for a retained intrabar path. It includes the
/// mode, lower bars in caller order when present, and every sampling parameter,
/// so continuation identity cannot silently reuse a path from another begin.
std::uint64_t native_intrabar_path_digest(const IntrabarPath& path) noexcept;

/// Exact FNV-1a content digest for the declared higher-timeframe series. It
/// includes each subscription's timeframe literal, publication modes and
/// authoritative bars in caller order, so a continuation cannot silently reuse
/// another begin's series. Callers fold it only when `subscriptions` is
/// non-empty, keeping the default spec's continuation identity unchanged, and
/// `gaps` folds only where a series set it, keeping every series declared
/// before that field existed at the digest it already had. `source` folds the
/// same way: only where a series left the input.
std::uint64_t native_timeframe_subscriptions_digest(
        const std::vector<NativeTimeframeSubscription>& subscriptions) noexcept;

/// Exact FNV-1a content digest for the declared auxiliary feed: its timeframe
/// literal and every bar in caller order, so a continuation cannot silently
/// reuse another begin's feed. Callers fold it only when `auxiliary_feed` is
/// present, keeping the default spec's continuation identity unchanged.
std::uint64_t native_auxiliary_feed_digest(const NativeAuxiliaryFeed& feed) noexcept;

/// Exact FNV-1a content digest for the installed instrument feeds: each key,
/// every bar, close and column value in caller order, so a continuation
/// cannot silently reuse another begin's feeds. Callers fold it only when
/// `instrument_feeds` is non-empty, keeping the default spec's continuation
/// identity unchanged.
std::uint64_t native_instrument_feeds_digest(
        const std::vector<NativeInstrumentFeed>& instrument_feeds) noexcept;

/// Machine-independent digest of a run spec: exactly the fields the consumer
/// folds into the continuation identity for the spec, and nothing else — no
/// timezone resources, no session identity beyond the spec's own. Two specs
/// with equal digests drive identical continuation identities on every machine
/// with the same tz resources. It holds every listed day at once; a run folds
/// such a day only when a bar of a later trading day has come.
///
/// It is the consumer's own spec fold (`hash_spec`) over a freshly seeded
/// accumulator: the same FNV-1a offset basis `continuation_hash()` starts from,
/// with nothing folded before the spec (no semantic-version markers, no state)
/// and the relative-generation base set to `spec.identity.run_number`, exactly
/// as the consumer seeds it for the run this spec describes. The folded
/// generation distance is therefore zero and the digest is a property of the
/// spec value alone. It is NOT a continuation hash and never comparable with
/// one: a raw continuation hash also folds the resolved timezone identity,
/// which since the timezone-content identity change is the zone's content rather than its paths — the
/// same value on every machine carrying the same tzdata release, a different
/// one after a tzdata update that rewrites the zone's rules. Only this digest
/// is independent of the installed zone data, so only this one is pinnable as
/// a source constant.
std::uint64_t native_run_spec_digest(const NativeRunSpec& spec) noexcept;

/// Exact FNV-1a content digest for the generic margin model. It includes every
/// per-side fraction and the multiple of the shortage, so two runs that differ
/// only in their margin model cannot share a continuation identity.
/// Callers fold it only when `margin` is present, keeping the default spec's
/// continuation identity unchanged.
std::uint64_t native_margin_model_digest(const NativeMarginModel& margin) noexcept;

/// Exact FNV-1a content digest for the generic risk limits. It includes every
/// threshold, its percent flag, the day basis and the breach action, so two
/// runs that differ only in their risk limits cannot share a continuation
/// identity. Callers fold it only when `risk` is present, keeping the default
/// spec's continuation identity unchanged.
std::uint64_t native_risk_limits_digest(const NativeRiskLimits& risk) noexcept;

static_assert(std::is_trivially_copyable_v<NativeRunSpecValidation>);
static_assert(std::is_nothrow_move_constructible_v<NativeRunSpec>);
static_assert(std::is_nothrow_move_assignable_v<NativeRunSpec>);

}  // inline namespace native_run_spec_v4
} // namespace pineforge
