// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_order_link.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/order_rules.hpp>
#include "native_execution_consumer.hpp"
#include "native_opening_membership.hpp"
#include "order_account_turn.hpp"
#include "native_matching.hpp"

#include <algorithm>
#include <cassert>
#include <charconv>
#include <limits>
#include <system_error>

namespace pineforge {
namespace om = order_machine;
namespace no = native_order;

namespace {

// Size orders on the run grid. The book and account must also hold
// literal reductions between those steps.
om::Market book_market(om::Market market) {
    market.step = {order_action::quantity_unit, market.step.arithmetic()};
    market.grows = true;
    return market;
}

// The account sees every print as it is, whatever grid the orders use.
// Without a tick no price is moved before the lots are valued.
// One that counts money in ten digits sees each print on the declared tick.
om::Market account_market(om::Market market, const NativeRunSpec& spec) {
    market = book_market(market);
    market.tick = spec.ten_digit_money ? spec.price_tick : 0;
    return market;
}

// The grid on which the run counts its levels. The journal checks them on the same one.
om::TickGrid level_grid(const NativeRunSpec& spec) {
    const auto counted = native_matching::trigger_grid(spec);
    return {counted.tick, counted.half_up};
}

om::Terms account_terms(const NativeRunSpec& spec) {
    om::Terms terms;
    terms.capital = spec.initial_capital;
    terms.point_value = spec.point_value;
    terms.fee = spec.fee_value;
    switch (spec.fee_kind) {
    case NativeFeeKind::Percent: terms.fee_kind = om::Terms::Percent; break;
    case NativeFeeKind::CashPerUnit: terms.fee_kind = om::Terms::PerUnit; break;
    case NativeFeeKind::CashPerExecution: terms.fee_kind = om::Terms::PerOrder; break;
    }
    terms.arithmetic = NativeOrderLink::arithmetic(spec);
    terms = money_rules(spec.order_rules, terms);
    if (spec.margin) {
        terms = margin_terms(*spec.margin, terms);
    } else {
        terms.long_margin = terms.short_margin = spec.initial_margin_fraction.value_or(0);
        terms.maintenance_long = terms.maintenance_short = 0;
    }
    // The specification names shares, so the unit of a declared margin is 1.
    terms.declared_long = om::Terms::Declared{terms.maintenance(1), 1};
    terms.declared_short = om::Terms::Declared{terms.maintenance(-1), 1};
    return terms;
}

om::Limits::Terms limit_terms(const NativeRunSpec& spec) {
    om::Limits::Terms terms;
    const auto loss = [](const std::optional<NativeLossLimit>& most) -> std::optional<om::Limits::Loss> {
        if (!most) return {};
        return most->percent ? om::Limits::Loss{{}, most->value} : om::Limits::Loss{most->value};
    };
    if (const auto& risk = spec.risk) {
        terms.drawdown = loss(risk->max_drawdown);
        terms.day_loss = loss(risk->max_intraday_loss);
        terms.loss_days = risk->max_consecutive_loss_days;
        terms.day_fills = risk->max_fills_per_day;
        terms.close = risk->action != NativeRiskAction::BlockOpenings;
    }
    const auto sides = static_cast<std::uint32_t>(spec.allowed_open_directions);
    terms.buys = (sides & 1u) != 0;
    terms.sells = (sides & 2u) != 0;
    terms.units = spec.max_abs_units;
    terms.lots = spec.max_open_lots;
    return limit_rules(spec.order_rules, terms);
}

// The close that a limit asks for has a name of its own, unlike a program's.
constexpr char kNativeRiskLabel[] = "__kernel_risk__";
constexpr char kNativeRiskComment[] = "Risk limit";

om::Group group_of(const no::Request& request, om::Group::Kind lowers) {
    om::Group group;
    // The name distinguishes repeat calls even when a market order has no peers.
    if (const auto* declared = std::get_if<no::Member>(&request.group))
        group.name = om::Name(declared->group);
    if (const auto* member = request.group_member()) {
        group.kind = member->effect == no::GroupEffect::Cancel ? om::Group::Cancel : lowers;
        group.subgroup = member->cohort;
    }
    return group;
}

// What a plan does to the lots held. A reversal to a target closes them all, and its
// opening comes on top.
om::Machine::Action change_of(const no::ExecutionPlan& plan) {
    if (const auto* cut = std::get_if<order_action::Reduce>(&plan)) return *cut;
    if (const auto* flow = std::get_if<order_action::Transact>(&plan)) return *flow;
    return execution::Flatten{};
}

// The lots of its scope are the first that an order spends.
auto first_of(const om::Scope& scope) {
    return [&scope](const om::Lot& lot) { return scope.takes(lot); };
}

// The request a machine order's key names: its incarnation, in decimal.
// Any other key names no request.
// Parsing it never throws.
std::optional<om::Ticket> key_incarnation(const std::string& key) noexcept {
    const char* const end = key.data() + key.size();
    om::Ticket incarnation = 0;
    const auto read = std::from_chars(key.data(), end, incarnation);
    if (read.ec != std::errc{} || read.ptr != end) return std::nullopt;
    return incarnation;
}

// A number is read where it stands. Only a text is worth a call.
[[gnu::noinline]] std::optional<om::Ticket> text_incarnation(const om::Name& key) noexcept {
    return key_incarnation(key.text());
}

inline std::optional<om::Ticket> key_incarnation(const om::Name& key) noexcept {
    const auto number = key.number();
    return number ? std::optional(number) : text_incarnation(key);
}

// The machine has said that the stop of this order was met, or that this trail has
// started. Does the journal still wait for that?
bool awaiting_start(const no::LiveRequest& live) {
    return std::holds_alternative<no::TrailWaitArm>(live.trigger_state)
        || std::holds_alternative<no::StopLimitPending>(live.trigger_state);
}

// A stop that was met stays met: an order placed again waits for its limit alone, a stop
// without one and a trail for nothing. A trail that has started goes on.
bool stop_met(const no::LiveRequest& live) {
    return std::holds_alternative<no::StopActive>(live.trigger_state)
        || std::holds_alternative<no::StopLimitLive>(live.trigger_state)
        || std::holds_alternative<no::TrailTrack>(live.trigger_state)
        || std::holds_alternative<no::TrailActive>(live.trigger_state);
}

// A touch is enough for a limit that says so.
bool touches(const no::Trigger& trigger) {
    const auto* limit = std::get_if<no::Limit>(&trigger);
    return limit && (limit->fill_through || limit->ignore_penetration);
}

} // namespace

NativeOrderLink::NativeOrderLink(const no::WorkingRequestCore& journal, const NativeRunSpec& spec, om::RunGrid grid,
                                 bool smaller_bars)
    : journal_(journal),
      // The distances count in the declared tick, also where prices have no grid.
      market_(market_rules(spec.order_rules, {{grid.step, arithmetic(spec)}, grid.tick,
                                              spec.slippage_ticks * spec.price_tick,
                                              spec.limit_fill_penetration_ticks * spec.price_tick,
                                              grid.prices.unit, {}, {}, fill_grid(spec),
                                              level_grid(spec)}, smaller_bars)),
      account_(account_market(market_, spec), account_terms(spec)),
      limits_(limit_terms(spec)),
      lowers_(spec.order_rules.group_ends_other_side ? om::Group::Reduce : om::Group::ReduceAll),
      smaller_bars_(smaller_bars),
      money_at_call_(spec.order_rules.money_at_call),
      market_on_the_way_(spec.order_rules.market_trades_on_the_way),
      way_on_from_distance_(spec.order_rules.way_on_from_distance),
      machine_(book_market(market_), this, &limits_, price_rules(spec.order_rules, grid.prices)),
      fx_(spec.account_fx) {
    account_.rate(fx_);
    machine_.link = this;
    tolerance_ = spec.quantity_tolerance.value_or(0);
    machine_.set_max_unfilled_orders(spec.max_unfilled_orders);
    machine_.halts_at_starts = looks_at_halts();
    // A program's call takes a place, and the book changes when its order trades.
    machine_.project_sum_alone();
    machine_.start();
}

const om::OrderSize& NativeOrderLink::count_size(double magnitude) const noexcept {
    return sized_.emplace(magnitude, om::counted_size(magnitude, book_unit(), tolerance_)).second;
}

const order_action::SizeStep& NativeOrderLink::cut_step() const noexcept {
    const auto& unit = book_unit();
    return unit != order_action::quantity_unit && unit > market_.step ? unit : market_.step;
}

double NativeOrderLink::uncounted(double units, Steps count) const noexcept {
    return om::beyond_steps(units, count, book_unit()) * (book_unit() / order_action::quantity_unit);
}

bool NativeOrderLink::bookable(const Live& live) const noexcept {
    const auto* known = std::get_if<no::RemainingUnits>(&live.remaining);
    return !known || book_size(known->q).steps.value_or(native_matching::closes_only(live) ? om::all_there_is : 0) > 0;
}

// A close can name more than the book can count.
NativeOrderLink::Steps NativeOrderLink::steps(double magnitude) const {
    return book_size(magnitude).steps.value_or(om::all_there_is);
}

order_action::Arithmetic NativeOrderLink::arithmetic(const NativeRunSpec& spec) {
    using order_action::Arithmetic;
    return spec.ten_digit_money ? Arithmetic::TenDigits : Arithmetic::Plain;
}

om::TickGrid NativeOrderLink::fill_grid(const NativeRunSpec& spec) {
    if (spec.price_grid == NativePriceGrid::None) return {};
    return {spec.price_tick, spec.grid_rounding == NativeGridRounding::HalfUp};
}

om::Budget NativeOrderLink::budget(const no::Sized& size, const NativeRunSpec& spec) {
    const auto* share = std::get_if<no::EquityFraction>(&size.basis);
    const bool reserves = size.reserve_percent_fee && spec.fee_kind == NativeFeeKind::Percent;
    const bool uncut = spec.quantity_grid && size.grid_policy == no::ExecutionGridPolicy::ExplicitUnits;
    return {share ? share->fraction : std::get<no::CashValue>(size.basis).cash, share != nullptr,
            reserves ? spec.fee_value : 0.0,
            {uncut ? 0.0 : spec.quantity_grid.value_or(order_action::quantity_unit), arithmetic(spec)}};
}

std::optional<double> NativeOrderLink::liquidation_price() const {
    return account().liquidation_price();
}

[[gnu::always_inline]] inline NativeOrderLink::Price NativeOrderLink::trigger(const no::Trigger& value) {
    if (auto* stop = std::get_if<no::Stop>(&value)) return {Price::Stop, stop->price};
    if (auto* limit = std::get_if<no::Limit>(&value)) return {Price::Limit, limit->price};
    if (auto* pair = std::get_if<no::StopLimit>(&value))
        return {Price::StopLimit, pair->stop, pair->limit};
    if (auto* trail = std::get_if<no::Trail>(&value))
        return {Price::Trail, trail->arm_price.value_or(std::numeric_limits<double>::quiet_NaN()), trail->offset};
    return {};
}

bool NativeOrderLink::can_quote(const no::Trigger& value) {
    // Invalid levels belong to request validation, before a price can be offered.
    const auto price = trigger(value);
    return !std::holds_alternative<no::Trail>(value)
        && std::isfinite(price.level)
        && std::isfinite(price.limit);
}

// The money of a program's order is asked at its fill, and at its call as well for a size
// that is fixed there.
om::Funding NativeOrderLink::funding(const Request& request) {
    using Funding = om::Funding;
    if (const auto* sized = std::get_if<no::Sized>(&request.intent))
        return {sized->time == no::SizeTime::AtAcceptance ? Funding::At::Both : Funding::At::Fill,
                Funding::Size::Money};
    return {Funding::At::Fill,
            no::has_explicit_units(request.intent) ? Funding::Size::Units : Funding::Size::Turn};
}

// The call that sent an order is a child's own, or the last replace. An armed limit
// and a trail that moves keep it. An order that names no batch is one of its own,
// with the number of its call.
[[gnu::always_inline]] inline NativeOrderLink::Desk::Sent NativeOrderLink::sent(
        const Live& live, om::From from, std::uint64_t opened, std::optional<double> highest) const {
    const auto& request = live.request();
    const auto call = live.birth().acceptance_ordinal;
    const bool touch = touches(request.trigger)
        || (touch_ && std::holds_alternative<no::Limit>(request.trigger))
        || (!market_.limit_distance_behind_stop && std::holds_alternative<no::StopLimit>(request.trigger));
    return {live.handle().incarnation, call, request.batch ? request.batch : call,
            {request.fill_priority.open, request.fill_priority.path}, group_of(request, lowers_), from,
            touch, funding(request), opened, highest};
}

om::Scope NativeOrderLink::scope(const Live& live) {
    om::Scope scope;
    read_scope(live, scope);
    return scope;
}

// One that names its openings has had their lots since it was sent, and a child those that were
// held as its parent opened, also a child of the whole position.
static bool is_bound(const no::LiveRequest& live) {
    return std::holds_alternative<no::OpeningClose>(live.authority)
        || std::holds_alternative<no::OpeningsClose>(live.authority)
        || std::holds_alternative<no::BookClose>(live.authority);
}

void NativeOrderLink::read_scope(const Live& live, om::Scope& scope) {
    if (auto* work = order_action::TradeWork::active) ++work->scopes;
    if (const auto* one = std::get_if<no::OpeningClose>(&live.authority))
        scope.id = om::Name(one->opening.incarnation);
    if (const auto* list = std::get_if<no::OpeningsClose>(&live.authority)) {
        // A close that waits holds the set it was placed with. Its fill, and another close at
        // the same openings, share it. A set that nobody holds is filled again. The journal
        // keeps an accepted list in the order of its openings.
        const no::OpeningMembership members(*list);
        const auto count = static_cast<std::size_t>(members.size());
        bool same = listed_ && listed_->numbers.size() == count;
        for (std::size_t i = 0; same && i < count; ++i) same = listed_->numbers[i] == members[i].incarnation;
        if (!same) {
            if (listed_.use_count() != 1) listed_ = std::make_shared<om::Openings>();
            auto& numbers = listed_->numbers;
            numbers.clear();
            numbers.reserve(count);
            for (std::size_t i = 0; i < count; ++i) numbers.push_back(members[i].incarnation);
        }
        scope.set = listed_;
    }
    const auto* cohort = std::get_if<no::CohortClose>(&live.authority);
    if (cohort) scope.set = roster(cohort->cohort);
    // A trail that names units closes only what they are against.
    const auto* units = std::get_if<no::Transact>(&live.request().intent);
    if (units) scope.closed_by = units->signed_units < 0 ? om::Side::Sell : om::Side::Buy;
    // The program can put another opening on a roster at any time. Any other close has
    // the lots that it finds at its first turn, and ends there if it finds none.
    scope.complete = !cohort;
    scope.bound = is_bound(live);
}

std::optional<om::Scope> NativeOrderLink::scope(const Request& request) {
    om::Scope scope;
    if (const auto* one = std::get_if<no::BindOpening>(&request.owner))
        scope.id = om::Name(one->opening.incarnation);
    const auto* list = std::get_if<no::BindOpenings>(&request.owner);
    if (!list) return scope;
    const auto* kept = list->external_openings.get();
    auto set = std::make_shared<om::Openings>();
    for (std::uint64_t i = 0, count = no::opening_count(list->openings, kept); i < count; ++i) {
        no::RequestHandle opening;
        if (no::opening_at(list->openings, kept, i, opening) != detail::ScratchStatus::ok) return {};
        set->numbers.push_back(opening.incarnation);
    }
    std::sort(set->numbers.begin(), set->numbers.end());
    scope.set = std::move(set);
    return scope;
}

NativeOrderLink::Ticket NativeOrderLink::held_opening(const Live& live) const {
    if (const auto* one = std::get_if<no::OpeningClose>(&live.authority)) {
        const auto opening = one->opening.incarnation;
        return holds_lot(opening) ? opening : 0;
    }
    if (const auto* list = std::get_if<no::OpeningsClose>(&live.authority)) {
        // The oldest lots are taken first. So the newest opening is held the longest.
        const no::OpeningMembership members(*list);
        for (auto i = members.size(); i--;) {
            const auto opening = members[i].incarnation;
            if (holds_lot(opening)) return opening;
        }
    }
    // The set of a roster has only lots that are held.
    const auto* cohort = std::get_if<no::CohortClose>(&live.authority);
    const auto known = cohort ? rosters_.find(cohort->cohort.value) : rosters_.end();
    return known == rosters_.end() || known->second->numbers.empty() ? 0 : known->second->numbers.back();
}

bool NativeOrderLink::held_then(const Live& live) const {
    // Every other close starts its trail with its lots.
    const auto* cohort = std::get_if<no::CohortClose>(&live.authority);
    const auto known = cohort ? rosters_.find(cohort->cohort.value) : rosters_.end();
    return known == rosters_.end() || known->second->since <= queue_->machine.shown();
}

static no::Side side_named(om::Side side) { return side == om::Side::Buy ? no::Side::Long : no::Side::Short; }

std::optional<no::Side> NativeOrderLink::side_of(const Live& live) const {
    const auto known = no::WorkingRequestCore::known_side(live);
    // A trade names its side. A child that waits closes what its parent opens. It has no side before that.
    if (!native_matching::closes_only(live.request().intent) || std::holds_alternative<no::Wait>(live.authority))
        return known;
    const auto side = queue_->machine.closing_side();
    return side ? side_named(*side) : known;
}

std::optional<no::Side> NativeOrderLink::side_in_queue(const Live& live) const {
    // One on a roster that is empty waits for other lots, on either side.
    const auto* order = is_bound(live) || held_opening(live) ? order_of(live.handle().incarnation) : nullptr;
    return order && order->has_side() ? side_named(order->side) : side_of(live);
}

bool NativeOrderLink::holds_lot(Ticket opening) const {
    om::Scope one;
    one.id = om::Name(opening);
    bool held = false;
    queue_->each_held(one, std::string::npos, [&](std::size_t) {
        held = true;
        return false;
    });
    return held;
}

const std::shared_ptr<om::Openings>& NativeOrderLink::roster(no::CohortHandle cohort) {
    const auto known = rosters_.find(cohort.value);
    if (known != rosters_.end()) return known->second;
    // Those without a lot that no close names leave, but only once there may be as many
    // of them as of the others. So a new roster does not go over all of them.
    if (rosters_.size() >= rosters_due_) {
        for (auto row = rosters_.begin(); row != rosters_.end();) {
            const bool idle = row->second.use_count() == 1 && row->second->numbers.empty();
            row = idle ? rosters_.erase(row) : std::next(row);
        }
        rosters_due_ = 2 * rosters_.size() + 64;
    }
    return rosters_.emplace(cohort.value, queue_->open_roster()).first->second;
}

void NativeOrderLink::joined_roster(no::CohortHandle cohort, const no::RequestHandle& opening) {
    if (!journal_.cohort_contains(cohort, opening)) return;
    // Only an order that still works can join, so it has no lot yet.
    const auto* live = journal_.look_up(opening);
    if (!live) return;
    const auto number = opening.incarnation;
    if (const auto& first = live->definition->root) rosters_of_.set({first->incarnation, 0}, number);
    Ticket last = 0;
    while (const auto known = rosters_of_.find({number, last + 1})) {
        if (*known == cohort.value) return;
        ++last;
    }
    rosters_of_.set({number, last + 1}, cohort.value);
    // Openings that ended without a lot leave as rarely as the rosters do.
    if (rosters_of_.size() < rosters_of_due_) return;
    rosters_of_.erase_if([&](Ticket row) {
        const auto last_of_chain = rosters_of_.find({row, 0}).value_or(row);
        return !holds_lot(last_of_chain) && !stands(last_of_chain);
    });
    rosters_of_due_ = 2 * rosters_of_.size() + 64;
}

// A replacement has a number of its own and is on the rosters of the order it replaces.
void NativeOrderLink::pass_rosters(Ticket previous, const Live& next) {
    if (rosters_of_.empty()) return;
    const auto number = next.handle().incarnation;
    if (!previous || previous == number || !rosters_of_.count({previous, 1})) return;
    for (Ticket i = 1; const auto known = rosters_of_.find({previous, i}); ++i) {
        rosters_of_.erase({previous, i});
        rosters_of_.set({number, i}, *known);
    }
    if (const auto& first = next.definition->root) rosters_of_.set({first->incarnation, 0}, number);
}

void NativeOrderLink::join_rosters(Ticket opening) {
    for (Ticket i = 1; const auto known = rosters_of_.find({opening, i}); ++i) {
        auto& set = *roster({*known});
        auto& numbers = set.numbers;
        if (numbers.empty()) {
            set.since = queue_->machine.lots().back().arrival;
            begun_ = true;
        }
        numbers.insert(std::upper_bound(numbers.begin(), numbers.end(), opening), opening);
    }
}

// False if the opening has no lot on this roster.
static bool take_off(om::Openings& roster, om::Ticket opening) {
    auto& numbers = roster.numbers;
    const auto at = std::lower_bound(numbers.begin(), numbers.end(), opening);
    if (at == numbers.end() || *at != opening) return false;
    numbers.erase(at);
    return true;
}

void NativeOrderLink::leave_rosters(Ticket opening) {
    for (Ticket i = 1; const auto known = rosters_of_.find({opening, i}); ++i) {
        rosters_of_.erase({opening, i});
        take_off(*roster({*known}), opening);
    }
}

void NativeOrderLink::left_roster(no::CohortHandle cohort, const no::RequestHandle& first) {
    // Of the requests that replaced one another only the last can have a lot, and
    // the program may name any of them.
    const auto opening = rosters_of_.find({first.incarnation, 0}).value_or(first.incarnation);
    Ticket at = 0, last = 0;
    while (const auto known = rosters_of_.find({opening, last + 1})) {
        ++last;
        if (*known == cohort.value) at = last;
    }
    if (!at) return;
    rosters_of_.set({opening, at}, rosters_of_.at({opening, last}));
    rosters_of_.erase({opening, last});
    const auto known = rosters_.find(cohort.value);
    if (known != rosters_.end() && take_off(*known->second, opening) && known->second->numbers.empty())
        queue_->machine.rest_closes();
}

void NativeOrderLink::lost_openings(const std::vector<Ticket>& openings, Ticket filler) {
    if (!rosters_of_.empty()) {
        for (const auto opening : openings) leave_rosters(opening);
        queue_->machine.rest_closes();
    }
    const auto gone = [&](const no::RequestHandle& opening) {
        return std::find(openings.begin(), openings.end(), opening.incarnation) != openings.end();
    };
    const auto names_one = [&](const Live& live) {
        if (const auto* one = std::get_if<no::OpeningClose>(&live.authority)) return gone(one->opening);
        const auto* list = std::get_if<no::OpeningsClose>(&live.authority);
        if (!list) return false;
        const no::OpeningMembership members(*list);
        for (std::uint64_t i = 0; i < members.size(); ++i)
            if (gone(members[i])) return true;
        return false;
    };
    for (const auto& live : journal_.live()) {
        const auto number = live.handle().incarnation;
        if (number == filler || !names_one(live) || held_opening(live)) continue;
        // The queue has ended it as well where nothing at all is held any more.
        if (std::none_of(lost_.begin(), lost_.end(), [&](const Close& row) { return row.incarnation == number; }))
            lost_.push_back({0, number});
    }
}

no::MatchRejectReason NativeOrderLink::reason(Fill::Refusal found) {
    switch (found) {
    case Fill::NoPrice: return no::MatchRejectReason::NonpositivePrice;
    case Fill::Stopped: return no::MatchRejectReason::RiskLimit;
    case Fill::Direction: return no::MatchRejectReason::OpeningDirection;
    case Fill::Units: return no::MatchRejectReason::MaxAbsUnits;
    case Fill::Lots: return no::MatchRejectReason::MaxOpenLots;
    default: return no::MatchRejectReason::InitialMargin;
    }
}

NativeOrderLink::Quote NativeOrderLink::quote(const Request& request, double quantity) const {
    using Why = om::Outcome::Why;
    Quote next{trigger(request.trigger), 0, quantity > 0 ? om::Side::Buy : om::Side::Sell,
               std::holds_alternative<no::ReverseTo>(request.intent), Why::None};
    // A transaction includes the cut in its quantity. Only ReverseTo adds the units
    // that are held against it at its call, also in the notice of the fill that has
    // opened them. A replacement can trade the other side, so no older order counts here.
    const auto& machine = queue_->machine;
    const Steps closing = next.target
        ? std::max<Steps>(0, -om::along(next.side, machine.held())) : 0;
    const auto total = om::trade_steps(book_size(quantity).steps, closing);
    next.steps = total.value_or(0);
    if (!next.steps) next.why = total ? Why::NoUnits : Why::UnrepresentableQuantity;
    if (!next.steps || !money_at_call_) return next;
    // An order is taken whole or not at all. Money that is no number carries none.
    const auto answer = account().asked({false, next.side, next.steps, next.steps, next.price, machine.held(),
                                         machine.state().here, std::holds_alternative<no::Sized>(request.intent)});
    if (!answer.refused && !std::isnan(answer.highest)) {
        next.highest = answer.highest;
        return next;
    }
    next.steps = 0;
    next.why = Why::Money;
    next.unpaid = answer.unpaid;
    return next;
}

bool NativeOrderLink::fits_at_call(const Request& request, double quantity, double price,
                                   std::optional<double> highest) const {
    const auto side = quantity > 0 ? om::Side::Buy : om::Side::Sell;
    om::Order order{{}, side, book_size(quantity).steps.value_or(0), {}, {}};
    order.terms.funding = funding(request);
    order.terms.highest = highest;
    return queue_->machine.in_the_way_at_call(order, price) == om::Outcome::Why::None;
}

std::optional<om::Unpaid> NativeOrderLink::unpaid_at_call(const Request& request, double quantity, double price) const {
    const auto side = quantity > 0 ? om::Side::Buy : om::Side::Sell;
    om::Order order{{}, side, book_size(quantity).steps.value_or(0), {}, {}};
    order.terms.funding = funding(request);
    if (queue_->machine.in_the_way_at_call(order, price) != om::Outcome::Why::Money) return {};
    return account().unpaid(Fill::Money, side, price, order.steps);
}

std::optional<std::size_t> NativeOrderLink::slot_of(Ticket incarnation) const {
    return incarnation ? queue_->machine.slot_of(incarnation) : std::nullopt;
}

const om::Order* NativeOrderLink::order_of(Ticket incarnation) const {
    const auto slot = slot_of(incarnation);
    return slot ? &queue_->machine.orders()[*slot] : nullptr;
}

std::optional<double> NativeOrderLink::best_of(Ticket incarnation, std::size_t likely) const {
    const auto& machine = queue_->machine;
    const auto slot = machine.slot_of(incarnation, likely);
    if (!slot || !machine.orders()[*slot].trailing()) return std::nullopt;
    return machine.orders()[*slot].price.level;
}

bool NativeOrderLink::sleeps(Ticket incarnation, std::size_t likely) const {
    if (!limits_.terms().left_to_calls) return false;
    const auto& machine = queue_->machine;
    const auto slot = machine.slot_of(incarnation, likely);
    return slot && machine.orders()[*slot].terms.from == om::From::Asleep;
}

bool NativeOrderLink::has_units(Ticket incarnation) const {
    const auto* order = order_of(incarnation);
    if (!order) return queue_->machine.market_row(incarnation) != nullptr;
    return order->has_side() && order->terms.from != om::From::Asleep;
}

NativeOrderLink::Ticket NativeOrderLink::place_of(Ticket incarnation) const {
    if (const auto* row = queue_->machine.market_row(incarnation)) return row->place;
    const auto* order = order_of(incarnation);
    return order ? order->place : 0;
}

void NativeOrderLink::cancel(Ticket incarnation) {
    auto& machine = queue_->machine;
    if (machine.market_row(incarnation)) machine.write_out();
    const auto slot = slot_of(incarnation);
    if (!slot) {
        machine_.leave_parent(incarnation);
        return;
    }
    // An order in the queue is no child that waits.
    assert(!children().parent(incarnation));
    machine.withdraw(*slot);
}

void NativeOrderLink::cancel_requests(std::size_t count, const std::function<Ticket(std::size_t)>& at) {
    auto& machine = queue_->machine;
    om::storage::Index<> targets(machine.call_pool());
    for (std::size_t i = 0; i < count; ++i)
        if (const auto place = place_of(at(i))) targets.insert(place);
    // A cancellation reviews all lots once, even if the last price has traded. Beside a script's calls one that finds
    // no order leaves the lots alone, for their exits are the script's.
    if (!targets.empty() || queue_ == &own_) machine.remove_selected(targets);
}

// A count leaves out the last bits of a size. The journal's total has them, as long as
// it is the same count.
double NativeOrderLink::lowered(const Live& live, const Delivery* turn) const {
    const Steps count = lowered_steps(live, turn);
    const auto* noted = std::get_if<no::PendingDeferred>(&live.pending);
    return noted && steps(noted->total) == count ? noted->total : units(count);
}

om::Steps NativeOrderLink::lowered_steps(const Live& live, const Delivery* turn) const {
    if (turn) return turn->lowered; // at its turn an order has left the queue
    const auto* order = order_of(live.handle().incarnation);
    return order ? order->lowered : noted_cut(live);
}

// A close can lose its place with its lots, and stand again for others. The journal
// has noted meanwhile what its group took of a size that is still open.
om::Steps NativeOrderLink::noted_cut(const Live& live) const {
    const auto* pending = std::get_if<no::PendingDeferred>(&live.pending);
    return pending ? steps(pending->total) : 0;
}

bool NativeOrderLink::after_arm_print(const Request& request) {
    const auto* wait = std::get_if<no::WaitForApplied>(&request.owner);
    // The print is spent for a level it has reached. A trail with no start has none.
    const auto* trail = std::get_if<no::Trail>(&request.trigger);
    if (trail && !trail->arm_price) return false;
    return wait && wait->first_match == no::NativeArmFirstMatch::AfterArmPrint
        && !std::holds_alternative<no::Market>(request.trigger);
}

bool NativeOrderLink::needs_terms(const Live& live) {
    return native_matching::has_trait(live, no::order_trait::cut_at_turn)
        || std::holds_alternative<no::RemainingDeferred>(live.remaining);
}

bool NativeOrderLink::holds(Ticket incarnation) const {
    return queue_->machine.market_row(incarnation) || order_of(incarnation);
}

std::optional<NativeOrderLink::Arm> NativeOrderLink::arm(const Request& child,
                                                         const no::ExecutionAppliedEvent& fill,
                                                         double price_tick) {
    const bool bought = fill.opened_units > 0;
    if (fill.opened_units == 0 || !native_matching::closes_side(child.intent, bought)) return {};
    Arm arm;
    const auto* reduce = std::get_if<no::Reduce>(&child.intent);
    if (reduce && std::holds_alternative<no::OwnerOpenedUnits>(reduce->size))
        arm.units = std::abs(fill.opened_units);
    if (const auto* distance = std::get_if<no::FromOwnerFill>(&child.anchor)) {
        arm.level = fill.resolved_price + distance->offset;
        if (distance->rounding != no::NativeAnchorRounding::Raw) {
            const bool nearest = distance->rounding == no::NativeAnchorRounding::HalfUp;
            const bool stop = std::holds_alternative<no::Stop>(child.trigger);
            const double tick = nearest ? native_matching::grid_round_half_up(*arm.level, price_tick)
                : native_matching::grid_round_directional(*arm.level, price_tick, stop != bought);
            if (std::isfinite(tick)) arm.level = tick; // one beyond every count of ticks stays as it is
        }
    }
    return arm;
}

// The journal answers for all requests but the children that wait: one that has its turn right
// now has left the queue.
bool NativeOrderLink::stands(Ticket incarnation) const {
    return children().parent(incarnation) || journal_.look_up({journal_.identity(), incarnation})
        || queue_->stands(incarnation);
}

NativeOrderLink::Closes& NativeOrderLink::closes_of_lost_lots() {
    if (lost_.size() < 2) return lost_; // one alone needs no place
    for (auto& close : lost_) close.place = journal_.place_in_book({journal_.identity(), close.incarnation});
    std::sort(lost_.begin(), lost_.end(), [](const auto& a, const auto& b) { return a.place < b.place; });
    return lost_;
}

// The number of the point whose fill has armed this child. An entry that the program trades
// at once has a point of its own.
static std::uint64_t armed_at(const no::LiveRequest& live) {
    if (const auto* lot = std::get_if<no::OpeningClose>(&live.authority)) {
        const auto* fill = std::get_if<no::EnrollmentFromApplied>(&lot->enrollment);
        return fill ? fill->cursor.point.ordinal : 0;
    }
    const auto* book = std::get_if<no::BookClose>(&live.authority);
    return book ? book->binding_cursor.point.ordinal : 0;
}

void NativeOrderLink::discard_activation(Ticket previous) {
    // A replacement can keep its handle, but not a pending activation
    // of the definition it just displaced.
    if (!previous || activations_.empty()) return;
    std::size_t kept = 0;
    for (const auto activation : activations_)
        if (activation.incarnation != previous) activations_.set(kept++, activation);
    activations_.resize(kept);
}

// One price can bring a step of several orders, and the machine hands the steps on as it comes
// by them. They are recorded as the orders trade: the batch that was sent first goes first.
void NativeOrderLink::sort_by_batch(Activations& due) const {
    const auto before = [](const Activation& a, const Activation& b) { return a.batch < b.batch; };
    std::size_t ordered = 1;
    while (ordered < due.size() && !before(due[ordered], due[ordered - 1])) ++ordered;
    if (ordered >= due.size()) return;
    Activations sorted(machine_.match_pool());
    sorted.reserve(due.size());
    for (const auto row : due) sorted.push_back(row);
    sorted.stable_sort(before);
    for (std::size_t i = 0; i < sorted.size(); ++i) due.set(i, sorted[i]);
}

// The older order of a replace can have no row in the queue: a child that still waits goes
// first, and a close that has its turn right now has left it.
std::optional<std::size_t> NativeOrderLink::older_slot(Ticket previous) {
    auto& machine = queue_->machine;
    if (machine.market_row(previous)) machine.write_out();
    if (const auto slot = slot_of(previous)) return slot;
    cancel(previous);
    return {};
}

// Orders of other kinds wait too, or the queue gives one that place_alone() has a later turn. Then
// it gets a whole row.
void NativeOrderLink::place_beside(const Live& live, om::Side side, Steps units) {
    std::optional<Quote> quoted;
    if (!native_matching::closes_only(live)) quoted.emplace(Quote{{}, units, side});
    place(live, 0, quoted);
}

void NativeOrderLink::place(const Live& live, Ticket previous, const std::optional<Quote>& quoted, bool goes_on) {
    const auto& r = live.request();
    const auto number = live.handle().incarnation;
    latest_decision_ = std::max(latest_decision_, live.birth().decision_time_lower_bound);
    if (previous) {
        discard_activation(previous);
        pass_rosters(previous, live);
    }
    // No order yet. The driver sends it at the opening of its parent.
    if (const auto* wait = std::get_if<no::Wait>(&live.authority); wait && wait->parent.incarnation) {
        if (previous) cancel(previous);
        machine_.wait_for_parent(number, wait->parent.incarnation);
        return queue_->placed(live);
    }
    auto& machine = queue_->machine;
    const bool market = std::holds_alternative<no::Market>(r.trigger);
    const bool opens = !native_matching::closes_only(live);
    const bool child = std::holds_alternative<no::WaitForApplied>(r.owner);
    const auto call = live.birth().acceptance_ordinal;
    Queue::Turn turn{call, r.batch ? r.batch : call,
                     market || (child && !after_arm_print(r)) ? om::From::ThisPoint : om::From::NextPoint};
    queue_->takes_place(turn, live);
    const auto side = buys(live) ? om::Side::Buy : om::Side::Sell;
    // A child knows the price at which it has just been armed, by a fill of the walk or at
    // once, and whether it sees that price. One at market that was armed at once waits for the
    // next price.
    auto opened = child ? armed_at(live) : 0;
    if (market ? opened != machine_.way.to : opened < machine_.way.to) opened = 0;
    if (opened) {
        last_opening_ = std::max(last_opening_, opened);
        if (after_arm_print(r) || left_behind(r.trigger, side)) turn.from = om::From::Unseen;
    }
    const auto highest = quoted ? quoted->highest : std::nullopt;
    om::Ticket began = 0; // of the older one
    const auto words = [&](const std::optional<double>& most) {
        auto order = sent(live, turn.from, opened, most);
        order.call = turn.call;
        order.batch = turn.batch;
        order.as_sent = turn.as_sent;
        order.began = began;
        return order;
    };
    // Such an order waits in a short row, as long as no other kind does. That has no word for
    // a close whose lots are known before its turn, none for a highest price, and none for
    // another turn than that of its call.
    using Row = om::State::AtMarket;
    const bool plain = market && !previous && native_matching::alone_in_queue(r) && !highest
        && turn.call == call && turn.from == om::From::ThisPoint
        && std::holds_alternative<no::PendingNone>(live.pending)
        && !std::holds_alternative<no::BookClose>(live.authority);
    // A close is one order with a scope: everything, one opening or a list of them. The
    // machine gives it the side of the lots it meets, and at most their units. A trail
    // that names units has a side and units of its own.
    if (!opens || needs_terms(live) || (!quoted && !bookable(live))) {
        const auto old = previous ? older_slot(previous) : std::nullopt;
        if (old && goes_on) began = machine.orders()[*old].began;
        const auto* known = std::get_if<no::RemainingUnits>(&live.remaining);
        const auto units = !known ? 0 : opens ? book_size(known->q).steps.value_or(0) : steps(known->q);
        if (plain && machine.wait_at_market(number, call, side, units, opens ? Row::Plain : Row::All,
                                            funding(r))) return queue_->placed(live);
        // A close waiting for its turn leaves other senders' prices working.
        om::Scope takes;
        if (!opens) {
            read_scope(live, takes);
            queue_->waits_for(takes);
        }
        auto target = opens ? om::Order::Target{} : om::Order::Target{std::move(takes)};
        // A close of everything has no side until its turn, one on a roster until its first lot,
        // and a trail counts from the first price after its call. A child armed here, a close
        // that names lots held here and a trail that has started have met them already. One that
        // names units waits for no lot.
        const bool no_side = std::holds_alternative<no::UnboundBookClose>(live.authority)
            || (target && target->empty())
            || (std::holds_alternative<no::TrailWaitArm>(live.trigger_state)
                && !std::holds_alternative<no::BookTransaction>(live.authority));
        // The trail of a close that has started goes on from its best price. One whose stop was
        // met waits for none.
        auto level = trigger(r.trigger);
        const auto* started = std::get_if<no::TrailTrack>(&live.trigger_state);
        if (started) level.level = started->best;
        if (const auto* met = std::get_if<no::TrailActive>(&live.trigger_state))
            level = {Price::Stop, met->best_at_trigger};
        const auto* trail = std::get_if<no::Trail>(&r.trigger);
        // The way can have yet to come to its start.
        const bool ahead = started && trail->arm_price && old && machine.orders()[*old].start_ahead;
        machine.place_sent(words(highest), side, level, units, std::move(target), no_side,
                           stop_met(live), noted_cut(live), old, true,
                           trail ? trail->best_seed : std::nullopt);
        if (ahead) machine.keep_start_ahead(*trail->arm_price);
        queue_->placed(live);
        return;
    }
    // What the call was quoted. An order that comes back without its call is quoted here.
    std::optional<Quote> own;
    if (!quoted) {
        const auto count = std::get<no::RemainingUnits>(live.remaining).q;
        own = quote(r, side == om::Side::Buy ? count : -count);
    }
    const auto& next = quoted ? *quoted : *own;
    assert(next.steps); // a call that asks for less than one step is refused
    const auto target = [&] {
        return next.target ? om::Order::Target{om::Order::Entry{}} : om::Order::Target{};
    };
    if (market && previous) cancel(previous);
    // A replace names one order. The others of its group work on.
    const auto old = previous && !market ? older_slot(previous) : std::nullopt;
    if (old && goes_on) began = machine.orders()[*old].began;
    // The call only takes a place. The book changes when the order trades. An order
    // that can open a lot leaves the lots alone, also when it is sent anew.
    if (!(plain && !next.highest
          && machine.wait_at_market(number, call, next.side, next.steps, next.target ? Row::Entry : Row::Plain,
                                    funding(r))))
        machine.place_sent(words(next.highest), next.side, next.price, next.steps, target(),
                           false, stop_met(live), 0, old, false);
    queue_->placed(live);
}

void NativeOrderLink::move_order(const Live& live, Ticket previous, std::size_t row) {
    const auto& r = live.request();
    // The queue mostly has them in the same order, without the trails and the children that wait.
    auto& machine = queue_->machine;
    const auto slot = machine.slot_of(previous, row);
    const auto* trade = std::get_if<no::Transact>(&r.intent);
    const auto* known = std::get_if<no::RemainingUnits>(&live.remaining);
    const auto units = !known ? 0 : trade ? book_size(known->q).steps.value_or(0) : steps(known->q);
    const bool bought = trade ? trade->signed_units >= 0 : buys(live); // a trade names its side
    assert(bought == buys(live));
    const auto side = bought ? om::Side::Buy : om::Side::Sell;
    const auto call = live.birth().acceptance_ordinal;
    Queue::Turn turn{call, r.batch ? r.batch : call, om::From::NextPoint};
    queue_->takes_place(turn, live);
    if (!slot || (trade && !units) || !machine.lots_settled()
        || !machine.move_order(*slot, live.handle().incarnation, turn.call, turn.batch,
                               side, trigger(r.trigger), units))
        return place(live, previous, {}, live.handle().incarnation == previous);
    latest_decision_ = std::max(latest_decision_, live.birth().decision_time_lower_bound);
    if (!activations_.empty()) discard_activation(previous);
    if (!rosters_of_.empty()) pass_rosters(previous, live);
    queue_->placed(live);
}

void NativeOrderLink::reprice(const Live& live, std::size_t row) {
    auto& machine = queue_->machine;
    const auto number = live.handle().incarnation;
    const auto slot = machine.slot_of(number, row);
    // It waits for its parent, behind the children that were called before.
    if (!slot) return place(live, number);
    latest_decision_ = std::max(latest_decision_, live.birth().decision_time_lower_bound);
    if (!activations_.empty()) discard_activation(number);
    const auto call = live.birth().acceptance_ordinal, batch = live.request().batch;
    Queue::Turn turn{call, batch ? batch : call, om::From::NextPoint};
    queue_->takes_place(turn, live);
    machine.reprice(*slot, turn.call, turn.batch, trigger(live.request().trigger));
    queue_->placed(live);
}

NativeOrderLink::Due NativeOrderLink::booked(const om::Booked& lot, Steps waiting) {
    if (!rosters_of_.empty())
        for (const auto& cut : lot.taken)
            if (!cut.remaining) leave_rosters(cut.opening);
    om::Account::ObserveEquity between;
    if (limits_.asks_prices()) between = [this](double equity) { limits_.between_lots(equity); };
    // The account writes what it books where the fill's delivery has it.
    return om::AccountTurn::post(account_, lot, waiting, cut_step(), closed_, machine_.match_pool(), between);
}

struct NativeOrderLink::Posting {
    NativeOrderLink& link;
    Posting(NativeOrderLink& of, Delivery& booked) : link(of) {
        booked.closed.clear();
        link.closed_ = &booked.closed;
    }
    ~Posting() { link.closed_ = nullptr; }
};

NativeOrderLink::Due NativeOrderLink::look(double price, Steps waiting) {
    // The run's limits come first. One that is reached by now closes everything, and nothing else is
    // sold. It stays in the list of what is due until the program has heard of it.
    if (limits_.asks_prices()) ask_day_loss(price);
    Due due;
    const bool closes = limits_.closes() && machine_.held() && !limits_.due().empty();
    if (closes && !account_.terms().call_waits) {
        account_.pass(price);
    } else {
        // The price that a sale of this position gets here. Where calls wait, one that is due beside
        // that close has a number, too (Machine::look_with_position).
        const double fill = market_.fill_price(price, machine_.held() < 0 ? om::Side::Buy : om::Side::Sell);
        due = om::AccountTurn::margin(account_, price, fill, waiting, cut_step()).due;
    }
    if (closes) due.close = std::make_shared<om::Instruction>(limit_close());
    return due;
}

bool NativeOrderLink::counts_in(const order_action::SizeStep& unit) const {
    // A declared step stays a whole number of units.
    if (market_.step != order_action::quantity_unit && !order_action::whole_in(market_.step, unit)) return false;
    // A market close, a child of a waiting parent and a size frozen at the call have no units in
    // the queue. The journal has them.
    for (const auto& live : journal_.live()) {
        const auto* left = std::get_if<no::RemainingUnits>(&live.remaining);
        const double units = left ? left->q : live.sizing_units.value_or(0.0);
        if (units && !order_action::whole_in(units, unit)) return false;
    }
    return true;
}

bool NativeOrderLink::can_count_in(const order_action::SizeStep& unit) const {
    return counts_in(unit) && om::AccountTurn::can_count_in(account_, unit);
}

void NativeOrderLink::count_in(const order_action::SizeStep& unit) {
    om::AccountTurn::count_in(machine_, account_, unit);
    recounted();
}

void NativeOrderLink::count_again(const order_action::SizeStep& unit) {
    queue_->machine.money_->count_in(unit);
}

std::size_t NativeOrderLink::withdraw() {
    activations_.clear();
    return queue_->withdraw({});
}

void NativeOrderLink::activated(const om::Instruction& terms, Ticket, om::Trigger trigger,
                                double at, om::Side side, Steps, Ticket) {
    const auto incarnation = key_incarnation(terms.key);
    if (!incarnation) return;
    const auto* live = journal_.look_up({journal_.identity(), *incarnation});
    // A close that has met its lots starts nothing, but the journal binds a
    // close of everything to its position. A roster has nothing to bind.
    if (live && (trigger.kind == Price::Market ? !live->priced_book_close() : !awaiting_start(*live)))
        return;
    activations_.push_back({*incarnation, terms.batch, at, trigger.kind, side, false, late(terms), trigger.best,
                            trigger.kind == Price::Trail && std::isinf(trigger.level)});
}

void NativeOrderLink::closed_nothing(const om::Instruction& terms, Ticket, double at, bool turn) {
    const auto incarnation = key_incarnation(terms.key);
    if (!incarnation) return;
    activations_.push_back({*incarnation, terms.batch, at, Price::Market, om::Side::Sell, true});
    // At a turn the journal has the end where it happens: ahead of whatever has a turn
    // behind it, and before the program hears of the batch.
    if (!turn || !machine_.receiver) return;
    Delivery over;
    over.incarnation = *incarnation;
    over.at = at;
    machine_.receiver->receive(activations_, &over, {});
}

void NativeOrderLink::lost_lots(const om::Instruction& terms) {
    if (const auto incarnation = key_incarnation(terms.key)) lost_.push_back({0, *incarnation});
}

// What a trade leaves beside what has moved: a new lot on its rosters. The lots that it has taken have
// left theirs before, so a roster that it has emptied begins anew. A close that waits can be asked about it
// at the very next turn.
void NativeOrderLink::complete(const Delivery& booked) {
    if (booked.fill.opened && booked.incarnation && !rosters_of_.empty()) join_rosters(booked.incarnation);
}

void NativeOrderLink::Take::go_on_from(double price) const {
    auto& link = offer_->link;
    auto& machine = link.machine_;
    auto& back = link.back_;
    const auto& order = offer_->order;
    const double here = machine.state().here;
    if (!link.beyond(here, price)) return;
    // Behind a limit that has come here for its extra ticks the run can go on from here, and so it
    // does behind one that the way has run past unseen.
    if (offer_->take.run_past() || (link.way_on_from_distance_ && order.working_price().kind == Price::Limit
        && machine.limit_distance(order.terms) != 0)) return;
    // The first fill of this round. Up to the place from which the way has gone back before, it
    // doesn't go back once more. From that very place it does, for the orders that were sent
    // before the first time and end with their fill. So this comes to an end, whatever the
    // program sends at each fill.
    if (!back || !back->on) {
        const bool again = back && !link.beyond(here, back->place);
        if (again && (here != back->place || order.terms.call > back->known
                      || (order.close && order.close->waits_on(false)))) return;
        const auto& lots = machine.lots();
        back = Back{here, machine.state().tail, lots.empty() ? 0 : lots.back().arrival,
                    again ? back->known : link.journal_.last_ordinal(), true};
    }
    machine.way.halted = true;
    machine.set_calculation_price(price);
}

bool NativeOrderLink::Take::too_high(double price) const {
    return offer_->take.too_high(price);
}

NativeOrderLink::Ticket NativeOrderLink::request_in(const om::Name& text) noexcept {
    return text_incarnation(text).value_or(0);
}

void NativeOrderLink::Visit::at_turn(const om::Order& order, double raw, double price,
                                     const om::Machine::Take& take) {
    offer(order, raw, price, take, [&](Activations& due, Delivery& quote, const Take& turn) {
        receiver_.receive(due, &quote, turn);
    });
}

void NativeOrderLink::finish_visit(Activations& due, Receiver& receiver) {
    if (!due.empty()) receiver.receive(due, nullptr, {});
}

namespace {
// Another one hears while this lives. Who heard before goes on behind it.
struct Hears {
    NativeOrderLink::Receiver*& who;
    NativeOrderLink::Receiver* const before;
    ~Hears() { who = before; }
};
} // namespace

void NativeOrderLink::take_turn(Receiver& receiver, const om::Order* order, double raw, double price,
                                const om::Machine::Take* take) {
    const Hears hears{machine_.receiver, std::exchange(machine_.receiver, &receiver)};
    if (order)
        deliver(*order, raw, raw, price, *take, receiver,
                [&](Activations& due, Delivery& quote, const Take& turn) { receiver.receive(due, &quote, turn); });
    finish_visit(activations_, receiver);
}

void NativeOrderLink::start(double price) {
    // The calculation price is also the start of the next continuous leg,
    // even when the previous point had no working orders to collect.
    machine_.start_calculation(price);
}

std::optional<NativeOrderLink::Activation> NativeOrderLink::start_trail(Ticket incarnation, double price) {
    const auto* order = order_of(incarnation);
    if (!order) return {};
    // Others can still wait in this list for their first turn.
    const auto known = activations_.size();
    if (!queue_->machine.start_trail(order->place, price) || activations_.size() == known) return {};
    const auto started = activations_[known];
    activations_.resize(known);
    return started;
}

void NativeOrderLink::show_opening(Ticket incarnation, double price, double booked) {
    if (market_.trail_counts_call) price = booked;
    else if (!way_on_from_distance_) return;
    else price = queue_->traded_at(price);
    auto& machine = queue_->machine;
    if (price == machine.state().here) return;
    const auto* order = order_of(incarnation);
    if (order && machine.sees_opening(order->terms).value_or(false)) machine.start_trail(order->place, price);
}

// A trail can meet its lots, and start, only behind a fill of its own batch. The program
// hears of that start together with the fill. The trail of another batch has its own turn.
void NativeOrderLink::Desk::batch_ended(std::uint64_t batch) {
    if (!receiver) return;
    auto& pending = link->activations_;
    if (!pending.empty()) {
        Activations own(match_pool());
        std::size_t kept = 0;
        for (const auto row : pending) {
            if (row.batch == batch) own.push_back(row);
            else pending.set(kept++, row);
        }
        pending.resize(kept);
        link->finish_visit(own, *receiver);
    }
    receiver->tell();
}

// The journal has them all, also a child that stands in no queue yet.
std::uint64_t NativeOrderLink::Desk::newest_alone(std::uint64_t trades) const {
    std::uint64_t newest = 0;
    for (const auto& live : link->journal_.live())
        if (!live.request().batch && live.handle().incarnation != trades)
            newest = std::max(newest, live.birth().acceptance_ordinal);
    return newest;
}

// An entry trades at its level. On the trigger grid the path can stop ahead of that, at a raw
// price that still counts as the next tick for an order of the other direction. Has it reached
// this level there, and not where the entry trades?
bool NativeOrderLink::left_behind(const no::Trigger& sent, om::Side side) const {
    const auto& way = machine_.way;
    if (!way.falls || way.crossed != machine_.state().here) return false;
    const auto level = machine_.closing_price(trigger(sent), side);
    const auto reached = [&](double price) { return level.reached(side, price, market_.tick); };
    return level.reached_above(side) == *way.falls && reached(*way.crossed) && !reached(way.level);
}

// The last ticket given before the path came to this price. What comes into being where the
// path stands has the level crossed there for its price, so up to that level the way is for
// the others alone.
NativeOrderLink::Ticket NativeOrderLink::given_before(double next) {
    const auto& way = machine_.way;
    const bool short_of = way.crossed == machine_.state().here
        && (way.falls == true ? next >= way.level : next <= way.level);
    if (!short_of) before_crossed_ = machine_.state().tail;
    return before_crossed_;
}

// The price of an order that does not see the price where it began, while the path stands
// beyond it: one that was sent on this stretch of the way, or a child that does not see the
// print that armed it. The order has it where the path comes back to it, on the trigger grid
// where it comes to the tick of the level.
std::optional<double> NativeOrderLink::reached_unseen(const om::Instruction& terms, Price due, om::Side side,
                                                      const NativeDriverPoint& point) const {
    const auto& at = point.coordinate;
    const bool on_the_way = at.path_phase > NativePathPhase::Open
        && at.provenance != NativePriceProvenance::AfterCalculationClose;
    const bool sent = on_the_way && terms.call > at.ordinal;
    // A child is an order from its opening on, wherever the program sent it.
    if (due.kind == Price::Market || machine_.sees_opening(terms).value_or(!sent)) return {};
    const bool above = due.reached_above(side);
    const double distance = due.kind == Price::Limit ? machine_.limit_distance(terms) : 0;
    if (due.kind == Price::Limit) due.level = machine_.past_limit(due.level, distance, above);
    // A trail with no start of its own has none to come back to.
    if (!std::isfinite(due.level) || !due.reached(side, round_at(), market_.tick)) return {};
    // On a way back a limit that needs a distance is met only where that way ends, not where the
    // way halts for another order.
    if (distance != 0 && above == machine_.way.falls && round_at() != point.raw_price)
        return std::numeric_limits<double>::quiet_NaN();
    if (market_.levels.tick == 0 || distance != 0 || above != machine_.way.falls) return due.level;
    // On its way back the path comes to that tick with the first price behind the next one.
    const double next = machine_.past_limit(due.level, market_.levels.tick, above);
    return std::nextafter(next, above ? -std::numeric_limits<double>::infinity()
                                      : std::numeric_limits<double>::infinity());
}

// Does the order wait for this very price, as its level was written? The stop of a trail that has
// started was never written.
bool NativeOrderLink::written_at(const om::Order& order, double price) const {
    if (order.working_price().kind == Price::Market || order.trailing()) return false;
    const auto id = key_incarnation(order.terms.key);
    const auto* live = id ? journal_.look_up({journal_.identity(), *id}) : nullptr;
    if (!live) return false;
    const auto sent = trigger(live->request().trigger);
    const auto due = order.armed ? sent.behind_stop() : sent;
    return machine_.level_counts().wrapped(due.level, due.reached_above(order.side)) == price;
}

// The way can have to come farther than the price at which an order trades: for a limit that
// needs a distance, and with the nearest tick for a level that lies short of the middle between
// two ticks, from which it counts. Behind such a fill the way goes on from its price, for what
// has come there: its children, what the program sends when it hears of the fill, and a close
// that has got its first lot. Every other order has had its turn up to the place that the way
// had come to.
bool NativeOrderLink::had_its_turn(const om::Order& order) const {
    if (!back_) return false;
    const double here = machine_.state().here;
    const auto& lots = machine_.lots();
    const bool stood = order.place <= back_->last
        && (!order.close || std::any_of(lots.begin(), lots.end(), [&](const om::Lot& lot) {
               return lot.arrival <= back_->arrived && order.close->takes(lot);
           }));
    // That round is still on, for the others that trade at the same price.
    if (back_->on) return !stood || !written_at(order, here);
    if (stood) return beyond(back_->place, here);
    // A new limit that needs a distance itself, and doesn't see the price at which it came into
    // being, waits for a price farther on than that place.
    if (order.working_price().kind == Price::Limit && machine_.limit_distance(order.terms) != 0
        && machine_.came_late(order.terms)) return !beyond(here, back_->place);
    // A trail that goes on for another one can have its stop between that place and here. No
    // price has come back to it yet. It has no stop to ask before it has the side of its lots.
    return order.trailing() && order.has_side() && !order.seed && beyond(back_->place, here)
        && !order.working_price().reached(order.side, back_->place, market_.tick);
}

// Can an order that is sent once this price was announced still trade at it? At an opening, at a
// print and on the way of a bar.
static bool takes_later_calls(const NativeCoordinate& at) {
    if (at.path_phase == NativePathPhase::Open) return true;
    if (at.path_phase == NativePathPhase::None) return at.provenance == NativePriceProvenance::ObservedPrint;
    return at.provenance == NativePriceProvenance::Confirmed
        || at.provenance == NativePriceProvenance::ModeledOHLCClose;
}

NativeOrderLink::Visit::Visit(NativeOrderLink& link, const NativeDriverPoint& point, Receiver& receiver,
                              std::uint64_t newest_call)
    : link_(link), point_(point), receiver_(receiver),
      newest_call_(takes_later_calls(point.coordinate) ? newest_call : 0) {
    const auto& here = point.coordinate;
    link.machine_.receiver = &receiver;
    // The driver can come to one point several times, and a hook can trade there before it
    // comes. A trade at once has a later number than the price it trades at. The way to the
    // point begins with the first visit.
    if (std::exchange(link.machine_.way.to, here.ordinal) != here.ordinal) link.arrived_ = false;
    reach_price();
}

NativeOrderLink::Visit::~Visit() {
    link_.machine_.receiver = nullptr;
    link_.machine_.newest_call = std::numeric_limits<std::uint64_t>::max();
}

// What a turn makes the program send is no part of this price's round.
void NativeOrderLink::Visit::reach_price() {
    link_.machine_.newest_call = link_.journal_.last_ordinal();
    known_ = link_.activations_.size();
}

// An order is as old as its last call, also where that has only given it another price. The
// number of the call says whether it came ahead of this price.
bool NativeOrderLink::Visit::born(const om::Order& order) {
    const auto& here = point_.coordinate;
    if (!link_.time_has_come(order, here.effective_time_ms)) return false;
    if (order.terms.call < here.ordinal) return true;
    // Where the way of a bar begins at this price, an order at a price that was sent since the
    // price was announced has its first turn there, behind this round.
    if (here.provenance == NativePriceProvenance::ModeledOHLCOpen && !here.distribution_point
        && order.price.kind != Price::Market) return false;
    // A child that this price has armed is no later than the price, whenever it was sent.
    return order.terms.call <= newest_call_ || link_.machine_.sees_opening(order.terms).has_value();
}

bool NativeOrderLink::time_has_come(const om::Order& order, std::int64_t time) {
    if (time >= latest_decision_) return true;
    ++looks_;
    const auto id = key_incarnation(order.terms.key);
    const auto live = id ? journal_.look_up_held(*id) : nullptr;
    return !live || time >= live->birth().decision_time_lower_bound;
}

// An order at a price that is sent on a stretch of the way, and a child that does not
// see the print that armed it, has its turn on the rest of that stretch only where the
// path comes to its price, from either side. The path has not come to a price that the
// order has only got at this halt. Where the next stretch begins it is an order like
// any other. A close that has met no lots yet has no price to miss: it meets them at its
// first turn, also a trail whose start the path has passed, and that start counts from
// there on. A trail that has started goes with the path.
std::optional<double> NativeOrderLink::Visit::missed(const om::Order& order) const {
    // An order at market has no level that the path could have reached unseen.
    if (order.price.kind == Price::Market || order.trailing() || !order.has_side() || order.asleep()) return {};
    return link_.reached_unseen(order.terms, order.working_price(), order.side, point_);
}

bool NativeOrderLink::Visit::has_turn(const om::Order& order) const {
    if (link_.had_its_turn(order)) return false;
    // An order at market has no level that the path could have missed.
    if (order.price.kind == Price::Market) return true;
    // The stop of a trail that has started was never sent. It goes with the path. Where a way
    // has led, the stop is asked with the tick that the best price sees, so a way in the
    // trail's favour doesn't meet it. Where the next one begins the price itself is asked.
    if (order.trailing() && order.has_side()) {
        if (!link_.arrived_) return true;
        const auto& machine = link_.machine_;
        const double here = machine.state().here;
        // Between two ticks the end of such a way can move the stop to its own tick. That stop, too, has
        // its turn where the next one begins, or at once if a trail starts here. The trail of a lot that
        // has opened here has moved nowhere.
        if (link_.market_.trail_meets_at_best && here == point_.raw_price && order.price.level == here
            && !machine.way.start && !machine.sees_opening(order.terms)) return false;
        return order.working_price().reached(order.side, machine.trail_print(here, order.side), link_.market_.tick);
    }
    const auto level = missed(order);
    const auto index = [&](double price) { return order_action::tick_index(price, link_.market_.tick); };
    return !level || (order.place <= before_halt_ && index(*level) == index(link_.round_at()));
}

// Was this print a price for the order? A child that does not see the print
// that armed it meets the next one first.
bool NativeOrderLink::Visit::met_print(const om::Order& order) {
    return born(order) && link_.machine_.sees_opening(order.terms).value_or(true);
}

// The path also halts where it comes back to a price that an order sent or armed on it has
// already reached, and did not see, and at the place from which it has gone back to the price
// of a fill: the others that are due there still have their turn. Where the account looks at the
// start of a trail, it halts there for one that runs already.
std::optional<double> NativeOrderLink::Visit::halts_at(double to) {
    if (link_.activations_.size() != known_) finish(); // some closes have just met their lots
    std::optional<double> nearest;
    auto& machine = link_.machine_;
    const bool later_calls = link_.journal_.last_ordinal() > point_.coordinate.ordinal;
    if (!later_calls && !machine.halts_at_starts) return nearest;
    const auto index = [&](double level) { return order_action::tick_index(level, link_.market_.tick); };
    const double from = index(machine.state().here), last = index(to);
    const auto comes_to = [&](double level) {
        const double place = index(level), end = nearest ? index(*nearest) : last;
        if (last > from ? from < place && place < end : end < place && place < from) nearest = level;
    };
    if (machine.halts_at_starts)
        machine.each_trail([&](const om::Order& order) {
            if (order.start_ahead && order.has_side()) comes_to(machine.start_of(order, last < from));
        });
    if (!later_calls) return nearest;
    if (link_.back_) comes_to(link_.back_->place);
    // Only an order sent on this stretch or a child armed on it can have missed one.
    const auto& orders = machine.orders();
    const auto number = point_.coordinate.ordinal;
    const bool later = link_.last_opening_ >= machine.way.to || machine.may_be_later(number);
    assert(later || std::none_of(orders.begin(), orders.end(), [&](const om::Order& order) {
        return order.terms.call > number || machine.sees_opening(order.terms);
    }));
    if (!later) return nearest;
    for (const auto& order : orders) {
        order_action::count_work(&order_action::TradeWork::queue_rows);
        if (const auto level = missed(order)) comes_to(*level);
    }
    return nearest;
}

// False up to the place from which the way has gone back, that one included: it has been there.
bool NativeOrderLink::Visit::arrives(double price, bool walks, bool ends) {
    at = price;
    // A look at the last halt again leaves the path there.
    if (!ends || walks) before_halt_ = link_.given_before(price);
    link_.arrived_ |= walks;
    return !link_.back_ || link_.beyond(price, link_.back_->place);
}

bool NativeOrderLink::Visit::goes_back() {
    auto& back = link_.back_;
    if (!back || !std::exchange(back->on, false)) return false;
    auto& machine = link_.machine_;
    at = machine.state().here;
    // The order that has sent it back has traded at its own level, and that is the price of this place.
    machine.way.crossed = at;
    machine.way.level = *at;
    return true;
}

// A reply may change what is next on the rest of the way.
bool NativeOrderLink::Visit::halted(const detail::Borrowed<bool()>& goes_on) {
    finish();
    if (!goes_on()) return true;
    reach_price();
    return false;
}

void NativeOrderLink::Visit::finish() {
    before_halt_ = 0;
    link_.finish_visit(link_.activations_, receiver_);
}

void NativeOrderLink::trade_at_once(const Live& live, double price, Receiver& receiver,
                                    std::optional<double> highest) {
    // It can come while a price is visited. Who hears of that visit goes on behind it.
    const Hears hears{machine_.receiver, std::exchange(machine_.receiver, &receiver)};
    const auto turn = [&](const om::Order& order, double raw, double quoted, const om::Machine::Preferred&,
                          const om::Machine::Take& take, std::size_t) {
        deliver(order, raw, raw, quoted, take, receiver, [&](Activations& due, Delivery& quote, const Take& mine) {
            receiver.receive(due, &quote, mine);
        });
    };
    auto& machine = queue_->machine;
    const auto number = live.handle().incarnation;
    if (machine.market_row(number)) machine.write_out();
    const auto slot = slot_of(number);
    const bool closes = native_matching::closes_only(live);
    // The account's own order has never stood in the queue. Its turn gives a close its side and its
    // units. One that has more of them than are held brings both, and neither a limit nor the money
    // is asked about it.
    assert(slot || closes || live.definition->origin != no::RequestOrigin::Host);
    auto order = slot ? machine.leave_for_turn(*slot)
                      : om::Order{sent(live, om::From::ThisPoint, 0).terms(),
                                  closes || buys(live) ? om::Side::Buy : om::Side::Sell,
                                  closes ? 0 : steps(std::get<no::RemainingUnits>(live.remaining).q), {},
                                  closes ? om::Order::Target{scope(live)} : om::Order::Target{}, 0, false,
                                  !closes || native_matching::has_trait(live, no::order_trait::margin_sale)};
    if (highest) order.terms.highest = highest;
    machine.trade_at_once(std::move(order), price, std::cref(turn));
    queue_->traded_at_once();
}

NativeOrderLink::Request NativeOrderLink::closing(const om::Order& order, std::string name) const {
    Request close{no::Flatten{}, std::move(name), order.close ? kNativeRiskComment : om::margin_call_comment};
    const Steps found = std::max<Steps>(0, -om::along(order.side, machine_.held())); // to close
    if (order.steps < found) close.intent = no::Reduce{no::ExplicitUnits{units(order.steps)}};
    if (order.steps > found) close.intent = no::Transact{om::along(order.side, units(order.steps))};
    return close;
}

std::optional<NativeOrderLink::AccountOrder> NativeOrderLink::look_at(double price, bool at_halt,
                                                                      const AskTerms& ask) {
    if (account_.terms().call_waits) {
        // An account that looks after each lot has looked within the fill.
        if (at_halt || !account_.terms().looks_after_each_lot) machine_.look(price);
        return {};
    }
    if (auto* work = order_action::TradeWork::active) ++work->sale_prices;
    std::optional<no::ExecutionTerms> terms;
    const auto size = [&](const om::Order& call, Steps waiting) -> Steps {
        terms = ask(closing(call, om::margin_call_name(state().margin_calls)));
        if (!terms) return 0;
        return om::AccountTurn::margin(account_, price, terms->resolved_price, waiting, cut_step()).due.steps;
    };
    const auto call = ask ? machine_.call_here(price, size) : machine_.call_here(price);
    if (!call) return {};
    return AccountOrder{closing(*call, std::string(call->terms.key.letters())), terms};
}

NativeOrderLink::AccountOrder NativeOrderLink::account_order(const om::Order& order) const {
    return {closing(order, std::string(order.terms.key.letters())), {},
            order.close ? no::RequestOrigin::KernelRisk : no::RequestOrigin::KernelLiquidation,
            order.terms.highest};
}

std::optional<NativeOrderLink::AccountOrder> NativeOrderLink::waiting_order() {
    if (!account_.terms().call_waits) return {};
    const auto order = machine_.take_waiting();
    // As in a round, the close of a limit ends where it finds no lot (Machine::collect_call).
    if (!order || (order->close && machine_.lots().empty())) return {};
    return account_order(*order);
}

om::Instruction NativeOrderLink::limit_close() {
    om::Instruction close;
    close.key = close.lot_id = kNativeRiskLabel;
    return close;
}

std::optional<NativeOrderLink::Breach> NativeOrderLink::breach(
        const std::optional<om::Limits::Reached>& found) const {
    using Kind = om::Limits::Kind;
    static_assert(static_cast<no::RiskLimitKind>(Kind::Drawdown) == no::RiskLimitKind::MaxDrawdown
               && static_cast<no::RiskLimitKind>(Kind::DayLoss) == no::RiskLimitKind::MaxIntradayLoss
               && static_cast<no::RiskLimitKind>(Kind::LossDays) == no::RiskLimitKind::MaxConsecutiveLossDays
               && static_cast<no::RiskLimitKind>(Kind::DayFills) == no::RiskLimitKind::MaxFillsPerDay);
    if (!found) return {};
    Breach told;
    told.event.kind = static_cast<no::RiskLimitKind>(found->kind);
    told.event.limit = found->limit;
    told.event.observed = found->observed;
    told.event.day_ordinal = found->day;
    if (limits_.closes() && machine_.held())
        told.close = Request{no::Flatten{}, kNativeRiskLabel, kNativeRiskComment};
    return told;
}

void NativeOrderLink::ask_day_loss(double price) {
    // The account has one price: that of its last look, or of a fill since then.
    const double last = account_.state().last;
    account_.pass(price);
    const bool moved = account_.state().last != last && machine_.held();
    // The same price once more has nothing to say but on the first look of a day.
    if (!moved && limits_.state().day_open) return;
    count_limits().at_price(equity(price), moved);
}

std::optional<NativeOrderLink::Breach> NativeOrderLink::look_at_limits(double price, bool tells) {
    const bool spared = spared_ && spared_->holds(price);
    if (!spared) spared_.reset();
    else if (spared_->low <= price && price <= spared_->high) return {};
    // A bound answers first. Where it can't, every lot is added.
    const auto [least, most] = account_.equity_range(price);
    if (spared) { // no limit is reached here
        if (limits_.raises(most)) limits_.passed(equity(price));
        spared_->low = std::min(spared_->low, price);
        spared_->high = std::max(spared_->high, price);
        return {};
    }
    if (limits_.idle(least, most)) return {};
    return breach(limits_.look(equity(price), tells));
}

bool NativeOrderLink::spares(double low, double high) {
    const auto holds = [&] { return spared_ && spared_->holds(low) && spared_->holds(high); };
    if (!holds()) spared_ = limits_.band(account_, account_.state().last);
    return holds();
}

bool NativeOrderLink::quiet(double low, double high) {
    return activations_.empty() && machine_.quiet(low, high, true);
}

NativeOrderLink::Activations& NativeOrderLink::meet(bool named) {
    machine_.meet_lots(named);
    return activations_;
}

bool NativeOrderLink::quiet_print(double price, bool opens) {
    const double from = opens ? price : machine_.state().here;
    return activations_.empty() && machine_.quiet(std::min(from, price), std::max(from, price));
}

// Farther out the sums of a position may no longer be finite.
static constexpr double widest = 1e100;

bool NativeOrderLink::quiet_prices(double low, double high, const om::Machine::Prints& prices) {
    if (!quiet(low, high)) return false;
    const auto money = account_.call_band(prices.front());
    // The band ends a little before a shortage. There each price is asked about by itself.
    if (!(std::max(money.below, -widest) < low && high < std::min(money.above, widest))) {
        om::Machine::Prints marks = prices;
        for (double& price : marks) price = account_.sees(price);
        om::Account::Values values;
        if (!account_.values(marks, values)) return false;
    }
    if (!spared_) spared_ = limits_.band(account_, prices.front());
    // Where every price of the account asks for the loss of a day, none of these reaches it.
    return !limits_.asks_prices() || (spared_->holds(low) && spared_->holds(high));
}

om::Band NativeOrderLink::quiet_band(bool limited) {
    const double here = account_.state().last;
    auto money = account_.call_band(here);
    // The looks at the limits are spared between the same two prices.
    if (limited) money.cut(spared_.emplace(limits_.band(account_, here)));
    const auto* book = machine_.kept_band();
    if (!book || !activations_.empty() || !(money.below < money.above)) return {widest, -widest};
    om::Band band = *book;
    band.edge(false, std::max(money.below, -widest));
    band.edge(true, std::min(money.above, widest));
    return band;
}

om::Band NativeOrderLink::open_band(bool limited) const noexcept {
    om::Band band{-widest, widest};
    if (limited) band.edge({spared_->below, spared_->above});
    return band;
}

execution::Status NativeOrderLink::pick(Delivery& row, const om::Machine& book,
        const om::Machine::Preferred& of, const no::ExecutionPlan& plan,
        const detail::OpenLots& lots, const order_action::SizeStep& step, double tolerance,
        double asked, std::optional<Steps> count) {
    using execution::Status;
    // Both books compact survivors in place and append the opening last.
    if (lots.size() != book.lots().size()) return Status::InvalidBook;
    if (count) asked = om::book_units(*count, book.quantity_step()); // nothing beyond it
    // The sizes as asked for say, beside their counts, at which lot an order ends. A lot has
    // its part in 0.00000001, whatever the book counts in.
    const double parts = book.quantity_step() / order_action::quantity_unit;
    om::Machine::AskedSizes sizes{asked, [&](std::size_t i) { return lots[i].uncounted / parts; }, count};
    Status status;
    try {
        status = book.allocation(row.fill, change_of(plan), of,
            [&](std::size_t i) { return lots[i].qty; }, step, tolerance, sizes);
    } catch (const om::StepCountOverflow&) {
        return Status::UnrepresentableQuantity;
    }
    // A reversal to a target closes all that is held and opens its own size, in one fill.
    // With nothing held there is no target to turn to.
    const auto* target = std::get_if<execution::ReverseTo>(&plan);
    if (target && status == Status::NoEffect) return Status::InvalidCloseTarget;
    if (target && status == Status::Applied) {
        const double size = std::abs(target->signed_units);
        const auto own = count ? count : book.named_steps(size);
        if (!om::trade_steps(own, row.fill.steps)) return Status::UnrepresentableQuantity;
        if ((row.fill.side == om::Side::Buy) != (target->signed_units > 0))
            return Status::InvalidCloseTarget;
        row.fill.opened = *own;
        row.fill.steps += *own;
        if (!step) sizes.left = om::beyond_steps(asked ? asked : size, *own, book.quantity_step());
    }
    row.uncounted = sizes.left * parts;
    // A plan to close everything has used its whole request, whatever number that named.
    row.spent = sizes.spent || std::holds_alternative<execution::Flatten>(plan);
    return status;
}

execution::Status NativeOrderLink::allocation(Delivery& row, const om::Scope& scope,
        const no::ExecutionPlan& plan, const detail::OpenLots& lots,
        const order_action::SizeStep& step, double tolerance, double asked, std::optional<Steps> count) const {
    if (auto* work = order_action::TradeWork::active) {
        ++work->measures;
        work->loose_rows += !row.incarnation;
    }
    return queue_->allocation(row, scope, plan, lots, step, tolerance, asked, count);
}

void NativeOrderLink::size_up(Delivery& row) const {
    queue_->machine.size_up(row.fill, om::along(row.fill.side, row.fill.steps));
}

void NativeOrderLink::name_lots(Delivery& row, const om::Scope& scope) const {
    const auto& pool = *queue_->machine.match_pool();
    // Two lists of one turn, one right behind the other, go back together.
    if (row.listed_to != pool.end()) row.listed_from = pool.end();
    queue_->name_lots(row.fill, scope);
    row.listed_to = pool.end();
}

void NativeOrderLink::drop_lots(Delivery& row) const {
    row.fill.taken.clear();
    queue_->machine.match_pool()->give_back(row.listed_from, row.listed_to);
}

// A program's queue. The list of its host's lots has one row for each lot of the book, in the
// same order.
std::shared_ptr<om::Openings> NativeOrderLink::Queue::open_roster() const {
    return std::make_shared<om::Openings>();
}

void NativeOrderLink::Queue::each_held(const om::Scope& scope, std::size_t rows, const Use& use) const {
    if (rows < machine.lots().size()) return;
    machine.each_lot(scope, [&use](std::size_t place, const om::Lot&) { return use(place); });
}

execution::Status NativeOrderLink::Queue::allocation(Delivery& row, const om::Scope& scope,
        const no::ExecutionPlan& plan, const detail::OpenLots& lots,
        const order_action::SizeStep& step, double tolerance, double asked, std::optional<Steps> count) const {
    // A close that names openings is measured against their lots alone.
    const auto named = first_of(scope);
    om::Machine::Preferred includes;
    if (scope.names_openings()) includes = named;
    return pick(row, machine, includes, plan, lots, step, tolerance, asked, count);
}

void NativeOrderLink::Queue::name_lots(Fill& quote, const om::Scope& scope) const {
    machine.allocation(quote, om::along(quote.side, quote.steps), first_of(scope), &scope);
}

void NativeOrderLink::Queue::trade(const om::Machine::Take& take, const om::Scope& scope, Fill& moved,
                                   om::Machine::Amount amount, double price, std::optional<double> highest,
                                   const om::Machine::Affected& affected) {
    take.book(moved, amount, price, first_of(scope), highest, affected, &scope);
}

std::size_t NativeOrderLink::Queue::withdraw(const Wanted& wanted) {
    if (!wanted) machine.cancel_all();
    return 0; // all are requests
}

om::Steps NativeOrderLink::rest_of(const Live& live, const om::Scope& scope, const Delivery& quote,
                                   double closed) const {
    const auto* named = std::get_if<no::RemainingUnits>(&live.remaining);
    if (!named || quote.spent || !scope.waits_on(false)
        || order_action::compare_quantity(closed, named->q) >= 0) return 0;
    const Steps wanted = om::counted_size(named->q, book_unit()).steps.value_or(om::all_there_is);
    return wanted == om::all_there_is ? wanted : std::max<Steps>(0, wanted - quote.fill.steps);
}

// A tolerance can end an order at a lot beside its size. The others of its group lose
// the size, so these are the steps that it names beside those it trades.
om::Steps NativeOrderLink::beside(const Fill& quote, double closed) const {
    return tolerance_ > 0 && !quote.opened ? steps(closed) - quote.steps : 0;
}

void NativeOrderLink::settle(Delivery& booked, const Take& take, const om::Scope& scope,
        const Fill& quote, double closed, double price, const std::optional<double>& highest) {
    const auto& offer = *take.offer_;
    const auto affected = [&offer](const om::Name& key, om::Group::Cut cut) {
        if (const auto id = key_incarnation(key)) offer.receiver.reaches(offer.incarnation, *id, cut);
    };
    const Posting posting{*this, booked};
    booked.incarnation = offer.incarnation;
    queue_->trade(offer.take, scope, booked.fill, {quote.steps, quote.left, beside(quote, closed)}, price,
                  highest, std::cref(affected));
}

} // namespace pineforge
