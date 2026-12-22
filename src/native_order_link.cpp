// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_order_link.hpp>
#include <pineforge/native_host.hpp>
#include "engine_settlement_stage.hpp"
#include "engine_value_invalid.hpp"
#include "native_execution_consumer.hpp"
#include "native_opening_membership.hpp"
#include "native_order_links.hpp"
#include "order_account_turn.hpp"
#include "native_matching.hpp"

#include <charconv>
#include <limits>
#include <system_error>

namespace pineforge {
namespace om = order_machine;
namespace no = native_order;

void NativeRunDispatch::run_simple(BacktestEngine& owner, const Bar* bars, int count) {
    run_simple(dynamic_cast<NativeStrategyHost&>(owner), bars, count);
}
void NativeRunDispatch::run_tf(BacktestEngine& owner, const Bar* bars, int count,
        const std::string& input, const std::string& script, int enabled, int samples,
        MagnifierDistribution distribution) {
    run_tf(dynamic_cast<NativeStrategyHost&>(owner), bars, count, input, script, enabled, samples, distribution);
}
void NativeRunDispatch::run_rich(BacktestEngine& owner, const Bar* bars, int count,
        const std::string& input, const std::string& script,
        const std::unordered_map<std::string, std::string>& inputs, const SymInfo& symbol,
        const void* overrides, int enabled, int samples, MagnifierDistribution distribution) {
    run_rich(dynamic_cast<NativeStrategyHost&>(owner), bars, count, input, script, inputs, symbol,
             overrides, enabled, samples, distribution);
}
bool NativeRunDispatch::stream_begin(BacktestEngine& owner, const Bar* bars, int count,
        const std::string& input, const std::string& script) {
    return stream_begin(dynamic_cast<NativeStrategyHost&>(owner), bars, count, input, script);
}
bool NativeRunDispatch::stream_push_bar(BacktestEngine& owner, const Bar& bar) {
    return stream_push_bar(dynamic_cast<NativeStrategyHost&>(owner), bar);
}
bool NativeRunDispatch::stream_push_tick(BacktestEngine& owner, const TradeTick& tick) {
    return stream_push_tick(dynamic_cast<NativeStrategyHost&>(owner), tick);
}
bool NativeRunDispatch::stream_push_ticks(BacktestEngine& owner, const TradeTick* ticks, int count) {
    return stream_push_ticks(dynamic_cast<NativeStrategyHost&>(owner), ticks, count);
}
bool NativeRunDispatch::stream_push_calculation(BacktestEngine& owner, double price, std::int64_t time) {
    return stream_push_calculation(dynamic_cast<NativeStrategyHost&>(owner), price, time);
}
bool NativeRunDispatch::stream_advance_time(BacktestEngine& owner, std::int64_t time) {
    return stream_advance_time(dynamic_cast<NativeStrategyHost&>(owner), time);
}
bool NativeRunDispatch::stream_end(BacktestEngine& owner, bool finalize) {
    return stream_end(dynamic_cast<NativeStrategyHost&>(owner), finalize);
}

namespace {

// Size orders on the run grid. The book and account must also hold
// literal reductions between those steps.
om::Market book_market(om::Market market) {
    market.step = order_action::quantity_unit;
    // When the distance overflows, leave the quote on its original tick.
    // The receiver can still apply the signed tick count to that price.
    if (!std::isfinite(market.slippage)) market.slippage = 0;
    return market;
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
    if (spec.margin) return margin_terms(*spec.margin, terms);
    terms.long_margin = terms.short_margin = spec.initial_margin_fraction.value_or(0);
    terms.maintenance_long = terms.maintenance_short = 0;
    return terms;
}

std::size_t oldest(const std::string&, std::size_t count, std::size_t younger) {
    return count - younger;
}

bool opening(const no::Request& request) {
    const auto* host = std::get_if<no::HostSized>(&request.intent);
    return std::holds_alternative<no::Transact>(request.intent)
        || std::holds_alternative<no::Sized>(request.intent)
        || std::holds_alternative<no::ReverseTo>(request.intent)
        || (host && host->kind == no::HostSizedKind::Open);
}

// Compatible prices for one opening share a claim. A deferred fraction
// still needs its own terms.
bool covers_opening(const no::Request& request) {
    const auto* owner = std::get_if<no::WaitForApplied>(&request.owner);
    const auto* reduce = std::get_if<no::Reduce>(&request.intent);
    return owner && owner->scope == no::NativeArmScope::OwnerLot && request.group_member()
        && !std::holds_alternative<no::Market>(request.trigger)
        && (!reduce || !std::holds_alternative<no::ScopeFraction>(reduce->size))
        && !std::holds_alternative<no::StopLimit>(request.trigger);
}

auto trail_leg(const om::Cover& cover) {
    return std::find_if(cover.legs.begin(), cover.legs.end(),
        [](const om::Leg& leg) { return leg.kind == om::Price::Trail; });
}

om::Group group_of(const no::Request& request) {
    om::Group group;
    // The name distinguishes repeat calls even when a market order has no peers.
    if (const auto* declared = std::get_if<no::Member>(&request.group))
        group.name = std::to_string(declared->group);
    if (const auto* member = request.group_member())
        group.kind = member->effect == no::GroupEffect::Cancel ? om::Group::Cancel : om::Group::Reduce;
    return group;
}

// Zero is not a group name. A market order can name a group without joining it.
std::uint64_t cancel_group(const no::Request& request) {
    const auto* member = request.group_member();
    return member && member->effect == no::GroupEffect::Cancel ? member->group : 0;
}

// A close of everything has units, and a size that binds at the arm or
// match still asks for some. Only a size that grants no steps has none.
bool continues_member(const no::Request& before, const no::LiveRequest& live,
                      const NativeOrderLink& link, const std::optional<NativeOrderLink::Quote>& quoted) {
    const auto& next = live.request();
    return before.intent.index() == next.intent.index() && opening(before) == opening(next)
        && before.trigger.index() == next.trigger.index() && cancel_group(before) == cancel_group(next)
        && (quoted ? quoted->order.steps > 0
                   : link.bookable(live));
}

// An armed request may cover the whole book even though it names a parent.
om::Scope scope_of(const no::LiveRequest& live) {
    if (const auto* bound = std::get_if<no::OpeningClose>(&live.authority))
        return {std::to_string(bound->opening.incarnation)};
    return {};
}

bool covers_lot(const no::LiveRequest& live, om::Ticket owner, const no::WorkingRequestCore* requests) {
    if (const auto* one = std::get_if<no::OpeningClose>(&live.authority))
        return owner == one->opening.incarnation;
    if (const auto* many = std::get_if<no::OpeningsClose>(&live.authority)) {
        const no::OpeningMembership members(*many);
        for (std::uint64_t i = 0; i < members.size(); ++i)
            if (owner == members[i].incarnation) return true;
        return false;
    }
    if (const auto* cohort = std::get_if<no::CohortClose>(&live.authority))
        return requests && requests->cohort_contains(cohort->cohort, {requests->identity(), owner});
    return true;
}

QuantityIntent wish(const no::LiveRequest& live) {
    if (const auto* amount = std::get_if<no::RemainingUnits>(&live.remaining))
        return QuantityIntent::units(amount->q);
    return QuantityIntent::all();
}

// The request a machine order's key names: its incarnation, in decimal. Any
// other key (the account's own call has none) names no request, and parsing
// it never throws.
std::optional<om::Ticket> key_incarnation(const std::string& key) noexcept {
    const char* const end = key.data() + key.size();
    om::Ticket incarnation = 0;
    const auto read = std::from_chars(key.data(), end, incarnation);
    if (read.ec != std::errc{} || read.ptr != end) return std::nullopt;
    return incarnation;
}

// A cover and its lot exits name one sender. The other legs keep their
// own request numbers even when the claim has no working prices.
template<class Claim>
bool has_leg(const Claim& claim, om::Ticket incarnation) {
    return incarnation && (key_incarnation(claim.terms.key) == incarnation
        || std::any_of(claim.legs.begin(), claim.legs.end(),
                       [incarnation](const om::Leg& leg) { return leg.client_terms == incarnation; }));
}

bool asleep(const om::Lot& lot, om::Ticket id) {
    return std::any_of(lot.exits.begin(), lot.exits.end(),
        [&](const om::Exit& x) { return x.asleep && has_leg(x, id); });
}

// A start belongs to the request, even when its lots wake on different turns.
bool awaiting_start(const no::LiveRequest& live) {
    return std::holds_alternative<no::TrailWaitArm>(live.trigger_state)
        || std::holds_alternative<no::StopLimitPending>(live.trigger_state);
}

} // namespace

std::optional<om::Terms> independent_exit_terms(const no::WorkingRequestCore& core,
                                                const NativeRunSpec& spec, om::Ticket id) {
    const auto request = core.hold_live({core.identity(), id});
    if (request && core.closes_by_lot(*request)) return account_terms(spec);
    return {};
}

// A book close placed as one price has one balance. Projecting a market
// order on a lot neither suspends that price nor gives it another turn.
bool NativeOrderLink::shared_book_price(const Live& live) const {
    const auto* core = live.priced_book_close() ? access_().journal : nullptr;
    return core && !core->closes_by_lot(live);
}

// Only a price still awaiting collection can sleep on its openings.
bool NativeOrderLink::sleeping_price(const Live& live) const {
    if (!machine_.exit_count() || opening(live.request())
        || std::holds_alternative<no::Market>(live.request().trigger) || shared_book_price(live)) return false;
    const auto* requests = access_().journal;
    bool covered = false;
    for (const auto& lot : machine_.lots()) {
        if (!covers_lot(live, openings_.at(lot.number), requests)) continue;
        if (!asleep(lot, live.handle().incarnation)) return false;
        covered = true;
    }
    return covered;
}

// A close of the whole book has no side until a position gives it one. Met
// before that, its order goes back to wait. Collected with the entry that
// opens the position, it goes back with the side of the new lots. Lots that
// were there when this visit began and have gone since end it instead.
std::optional<om::Order> NativeOrderLink::without_side(const om::Order& order, Steps before) const {
    const auto closes = [&](Steps held) { return order.side == om::Side::Sell ? held > 0 : held < 0; };
    const auto held = machine_.held();
    if (order.close || order.price.kind == Price::Market || closes(before) || closes(held)) return std::nullopt;
    const auto id = key_incarnation(order.terms.key);
    const auto* requests = access_().journal;
    if (!id || !requests) return std::nullopt;
    const auto live = requests->hold_live({requests->identity(), *id});
    if (!live || !(std::holds_alternative<no::UnboundBookClose>(live->authority)
                   || std::holds_alternative<no::BookClose>(live->authority))) return std::nullopt;
    auto next = order;
    if (held) {
        next.side = held < 0 ? om::Side::Buy : om::Side::Sell;
        next.price = working_price(live->request(), next.side);
        next.armed = false;
    }
    return next;
}

std::vector<no::RequestHandle> NativeOrderLink::sleeping_openings(const Live& live) const {
    std::vector<no::RequestHandle> result;
    if (std::holds_alternative<no::Market>(live.request().trigger) || shared_book_price(live)) return result;
    const auto& handle = live.handle();
    for (const auto& lot : machine_.lots()) {
        if (asleep(lot, handle.incarnation))
            result.push_back({handle.run, openings_.at(lot.number)});
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.incarnation < b.incarnation;
    });
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

NativeOrderLink::NativeOrderLink(const NativeRunSpec& spec, om::RunGrid grid, Admission admission)
    : NativeOrderLink([admit = std::move(admission)] {
        return RequestAccess{std::cref(admit)};
    }, spec, grid) {}

NativeOrderLink::NativeOrderLink(Access access, const NativeRunSpec& spec, om::RunGrid grid)
    : access_(std::move(access)),
      market_{grid.step, grid.tick, spec.slippage_ticks * grid.tick,
              spec.limit_fill_penetration_ticks * grid.tick, grid.prices.unit},
      terms_(account_terms(spec)), account_(book_market(market_), terms_),
      machine_(book_market(market_), oldest, this,
               [] { return std::numeric_limits<Steps>::max(); }, grid.prices),
      fx_(spec.account_fx) {
    account_.rate(fx_);
    max_lots_ = spec.max_open_lots;
    max_abs_units_ = spec.max_abs_units;
    machine_.set_max_unfilled_orders(spec.max_unfilled_orders);
    machine_.start();
}

void NativeOrderLink::rate(double fx) {
    fx_ = fx;
    account_.rate(fx);
}

// A direct settlement leaves its survivors in order and appends any
// opening last. Keep the survivors' tickets and reservations. Import the
// balance and paid fees without issuing a call, trading or notifying.
void NativeOrderLink::seed(const std::vector<PyramidEntry>& lots, PositionSide side,
                           double gains, double losses) {
    auto book = machine_.state();
    auto money = account_.state();
    money.gain = gains;
    money.loss = -losses;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < book.lots.size(); ++i) {
        const auto ticket = book.lots[i].number;
        if (kept == lots.size() || openings_.at(ticket) != lots[kept].entry_incarnation) {
            openings_.erase(ticket);
            continue;
        }
        if (i != kept) {
            book.lots[kept] = std::move(book.lots[i]);
            money.lots[kept] = money.lots[i];
        }
        ++kept;
    }
    book.lots.resize(kept);
    money.lots.resize(kept);
    for (std::size_t i = kept; i < lots.size(); ++i) {
        const auto& source = lots[i];
        const Ticket ticket = ++book.tail;
        book.lots.push_back({ticket, std::to_string(source.entry_incarnation), 0, 0, source.price, {}});
        money.lots.push_back({ticket, 0, source.price,
                              {source.entry_commission_account, source.entry_commission_count}});
        openings_.set(ticket, source.entry_incarnation);
    }
    using Balance = detail::LotTotals::Balance;
    const auto count = [&](const order_action::SizeStep& unit) {
        Balance balance;
        book.book.clear();
        for (std::size_t i = 0; i < lots.size(); ++i) {
            auto& lot = book.lots[i];
            const auto steps = balance.seed_lot(lots[i].qty, unit);
            if (!steps) return false;
            if (i >= kept) lot.size = *steps;
            lot.steps = money.lots[i].steps = side == PositionSide::SHORT ? -*steps : *steps;
            book.book.push_back({lot.id, lot.steps, lot.number});
        }
        return true;
    };
    const auto unit = Balance::seed_unit(book_unit(), market_.step, book, kept, count);
    if (!unit) throw om::StepCountOverflow(lots.back().qty);
    if (*unit != book_unit()) {
        om::AccountTurn::set_book_unit(machine_, account_, *unit);
    }
    machine_.restore(std::move(book));
    account_.restore(std::move(money));
}

double NativeOrderLink::units(Steps count) const {
    return om::book_units(count, book_unit());
}

om::OrderSize NativeOrderLink::book_size(double units) const noexcept {
    return om::whole_step_size(std::abs(units), book_unit());
}

bool NativeOrderLink::bookable(const Live& live) const noexcept {
    const auto* known = std::get_if<no::RemainingUnits>(&live.remaining);
    return !known || book_size(known->q).steps.value_or(0) > 0;
}

NativeOrderLink::Steps NativeOrderLink::steps(double magnitude) const {
    return book_size(magnitude).clipped();
}

std::optional<double> NativeOrderLink::size(const no::Sized& size, double unit_price,
                                           double equity, const NativeRunSpec& spec) {
    return sized_quantities(size, unit_price, equity, spec).first;
}

std::pair<std::optional<double>, std::optional<double>> NativeOrderLink::sized_quantities(
        const no::Sized& size, double unit_price, double equity, const NativeRunSpec& spec) {
    const auto* share = std::get_if<no::EquityFraction>(&size.basis);
    if (share && !std::isfinite(equity))
        engine_command_value_invalid_or_count("sizing.basis", EngineValueStage::sizing,
                                              EngineValueReason::nonfinite);
    const double budget = share ? equity * share->fraction : std::get<no::CashValue>(size.basis).cash;
    double fee_per_order = 0;
    order_action::UnitCost cost{unit_price, unit_price};
    if (size.reserve_percent_fee && share) {
        switch (spec.fee_kind) {
        case NativeFeeKind::Percent:
            cost.total = order_action::rounded_money(unit_price * (1 + spec.fee_value / 100), 10);
            break;
        case NativeFeeKind::CashPerUnit: cost.total += spec.fee_value; break;
        case NativeFeeKind::CashPerExecution: fee_per_order = spec.fee_value; break;
        }
    }
    const double cash = order_action::budget_after_fee(budget, fee_per_order);
    if (!std::isfinite(cash) || !std::isfinite(cost.total)) {
        engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                              EngineValueReason::nonfinite);
        return {};
    }
    if (!(cash > 0) || !(cost.total > 0)) return {};
    const double quantity = cost.units(cash);
    if (!std::isfinite(quantity)) {
        engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                              EngineValueReason::numeric_overflow);
        return {};
    }
    const auto positive = [](double units) -> std::optional<double> {
        if (!(units > 0) || !std::isfinite(units)) return std::nullopt;
        return units;
    };
    const auto lots = positive(om::whole_step_size(quantity,
        spec.quantity_grid.value_or(order_action::quantity_unit)).units);
    if (!spec.quantity_grid || size.grid_policy == no::ExecutionGridPolicy::SnapToGrid)
        return {lots, lots};
    return {positive(quantity), lots};
}

std::optional<double> NativeOrderLink::liquidation_price() const {
    return account_.liquidation_price();
}

NativeOrderLink::Price NativeOrderLink::trigger(const no::Trigger& value) {
    if (auto* stop = std::get_if<no::Stop>(&value)) return {Price::Stop, stop->price};
    if (auto* limit = std::get_if<no::Limit>(&value)) return {Price::Limit, limit->price};
    if (auto* pair = std::get_if<no::StopLimit>(&value))
        return {Price::StopLimit, pair->stop, pair->limit};
    return {};
}

bool NativeOrderLink::can_quote(const no::Trigger& value) {
    // Invalid levels belong to request validation, before a price can be offered.
    const auto price = trigger(value);
    return !std::holds_alternative<no::Trail>(value)
        && std::isfinite(price.level) && price.level >= 0
        && std::isfinite(price.limit) && price.limit >= 0;
}

om::Instruction NativeOrderLink::instruction(const Live& live) {
    const auto key = std::to_string(live.handle().incarnation);
    return {key, key, om::From::NextPoint, group_of(live.request()), live.opening_price_limit()};
}

om::Instruction NativeOrderLink::Desk::working_terms(const om::Exit& exit, const om::Working& price) const {
    auto terms = exit.terms;
    if (price.client_terms) {
        terms.key = std::to_string(price.client_terms);
        terms.lot_id = terms.key;
    }
    return terms;
}

void NativeOrderLink::measure_opening(no::Side side, double mark, no::CommandContext& context) const {
    const auto direction = side == no::Side::Long ? om::Side::Buy : om::Side::Sell;
    const double here = machine_.mark(mark);
    context.opening_fx = fx_;
    context.sizing_scope = account_.available_at_call(direction, machine_.held(), here, equity(here));
}

std::optional<double> NativeOrderLink::ceiling(const Live& live, Steps opening, Steps closing) const {
    const auto side = Live::deferred_opening_side(live.request());
    if (!side) return instruction(live).highest;
    const auto direction = *side == no::Side::Long ? om::Side::Buy : om::Side::Sell;
    const auto net = opening ? opening : closing - std::abs(machine_.held());
    return account_.price_ceiling(live.sizing_scope.value(), live.opening_fx.value(), direction, net);
}

NativeOrderLink::Allowed NativeOrderLink::asked(const om::Asked& call) {
    auto request = call;
    request.here = call_mark_.value_or(call.here);
    return account_.asked(request, machine_.call_steps());
}

// Every fill of a script order carries its request's incarnation as its key.
// A key that names no request is not the kernel's to admit.
bool NativeOrderLink::admitted(const Admission& admission, const om::Order& order, double price,
                               Steps opening, Steps closing) {
    const auto incarnation = key_incarnation(order.terms.key);
    return !incarnation
        || admission(*incarnation, price, order.side == om::Side::Sell, opening > 0, closing > 0);
}

bool NativeOrderLink::admits(const om::Order& order, double price, Steps opening, Steps closing) {
    return admitted(access_().admit, order, price, opening, closing);
}

std::optional<double> NativeOrderLink::trail_seed(const om::Instruction& terms) const {
    const auto id = key_incarnation(terms.key);
    if (!id) return {};
    const auto* requests = access_().journal;
    if (!requests) return {};
    const auto* live = requests->find_live({requests->identity(), *id});
    if (!live) return {};
    const auto* trail = std::get_if<no::Trail>(&live->request().trigger);
    return trail ? trail->best_seed : std::nullopt;
}

double NativeOrderLink::limit_distance(const om::Instruction& terms, double distance) const {
    const auto id = key_incarnation(terms.key);
    if (!id) return distance;
    const auto* core = access_().journal;
    if (!core) return distance;
    const auto* live = core->find_live({core->identity(), *id});
    if (!live) return distance;
    const auto* limit = std::get_if<no::Limit>(&live->request().trigger);
    return limit && limit->ignore_penetration ? 0.0 : distance;
}

NativeOrderLink::Quote NativeOrderLink::quote(const Request& request, double quantity,
                                             double mark, Ticket previous) {
    Steps before_funds{};
    return quote(request, quantity, mark, previous, before_funds);
}

NativeOrderLink::Quote NativeOrderLink::quote(const Request& request, double quantity,
                                             double mark, Ticket previous, Steps& before_funds) {
    const auto side = quantity > 0 ? om::Side::Buy : om::Side::Sell;
    const bool target = std::holds_alternative<no::ReverseTo>(request.intent);
    const auto size = book_size(quantity);
    const auto level = trigger(request.trigger);
    const auto place = place_of(previous);
    // A transaction includes the cut in its quantity. Only ReverseTo needs
    // entry sizing, without a cap on the machine's projected book.
    std::optional<std::size_t> cap;
    if (target) cap = std::numeric_limits<std::size_t>::max();
    call_mark_ = mark;
    auto next = machine_.quote({"call", "call", om::From::NextPoint, group_of(request)},
                               side, size, level, cap, place, std::nullopt, before_funds);
    call_mark_.reset();
    // A size frozen at acceptance must fit the filled book at that point.
    // It is refused whole, never cut down to a cap.
    const auto* sized = std::get_if<no::Sized>(&request.intent);
    if (sized && sized->time == no::SizeTime::AtAcceptance && next.order.steps) {
        const Steps along = quantity > 0 ? machine_.held() : -machine_.held();
        const Steps steps = next.order.steps;
        const auto most = max_units();
        const bool units = most && (along < 0 ? along + steps > *most : steps > *most - along);
        const bool lots = max_lots_ && along > 0 && machine_.lots().size() >= *max_lots_;
        if (units || lots) {
            next.order.steps = 0;
            next.why = om::Outcome::Why::EntryLimit;
        }
    }
    return next;
}

NativeOrderLink::Ticket NativeOrderLink::place_of(Ticket incarnation) const {
    if (!incarnation) return 0;
    const auto key = std::to_string(incarnation);
    for (const auto& order : machine_.orders())
        if (order.terms.key == key) return order.place;
    return 0;
}

// The command already records its own target. Each other order the machine
// withdrew must leave the working book with a receipt of its own.
static void report_withdrawals(om::Ticket target, const om::Outcomes& outcomes,
                               const NativeOrderLink::Withdrawn& withdrawn) {
    if (!withdrawn) return;
    for (const auto& outcome : outcomes) {
        if (outcome.why != om::Outcome::Why::Withdrawn) continue;
        const auto id = key_incarnation(outcome.key);
        if (id && *id != target) withdrawn(*id);
    }
}

void NativeOrderLink::cancel(Ticket incarnation, const om::Group& continuing,
                             const Withdrawn& withdrawn) {
    displace(incarnation, nullptr, continuing, withdrawn);
}

void NativeOrderLink::displace(Ticket incarnation, const om::Cover* successor,
                               const om::Group& continuing, const Withdrawn& withdrawn) {
    om::storage::Index<> targets(machine_.match_pool());
    cancellation_targets(incarnation, targets);
    if (targets.empty()) return;
    // A fill already chose its recipients. Retiring any remaining claims
    // must not run the group's cancellation a second time.
    if (!withdrawn) {
        machine_.remove_selected(targets);
        return;
    }
    report_withdrawals(incarnation, machine_.cancel_index(targets, successor, continuing), withdrawn);
}

void NativeOrderLink::cancel_requests(std::size_t count, const std::function<Ticket(std::size_t)>& at,
                                      const std::function<void(std::size_t, Ticket)>& withdrawn) {
    om::storage::Index<> targets(machine_.match_pool());
    om::storage::Index<std::size_t> selected(machine_.match_pool());
    for (std::size_t i = 0; i < count; ++i) {
        const auto id = at(i);
        cancellation_targets(id, targets);
        if (withdrawn) selected.insert(id, i);
    }
    // A cancellation reviews all lots once, even if the last price has traded.
    if (!withdrawn) {
        machine_.remove_selected(targets);
        return;
    }
    // A declared group alone is not enough: only a standing order or
    // reservation can end it. Machine order need not be live book order.
    om::storage::Index<std::size_t> first(machine_.match_pool());
    om::storage::Index<Ticket> groups(machine_.match_pool());
    const auto remember = [&](const auto& member) {
        const auto& group = member.terms.group;
        if (!member.team || group.kind != om::Group::Cancel) return;
        const auto id = key_incarnation(member.terms.key);
        const auto name = key_incarnation(group.name);
        if (!id || !name) return;
        if (const auto i = selected.find(*id)) {
            if (*i < first.find(*name).value_or(count)) first.set(*name, *i);
        } else {
            groups.insert(*id, *name);
        }
    };
    for (const auto& order : machine_.orders()) remember(order);
    for (const auto& lot : machine_.lots())
        for (const auto& exit : lot.exits) remember(exit);
    report_withdrawals(0, machine_.cancel_index(targets), [&](Ticket peer) {
        const auto name = groups.find(peer);
        if (!name) return;
        const auto source = first.at(*name);
        groups.erase(peer); // Several lots can report the same request.
        withdrawn(source, peer);
        for (const auto& cover : machine_.cover()) {
            if (!has_leg(cover, peer)) continue;
            for (const auto& leg : cover.legs)
                if (leg.client_terms && leg.client_terms != peer && !selected.count(leg.client_terms))
                    withdrawn(source, leg.client_terms);
        }
    });
}

void NativeOrderLink::cancellation_targets(Ticket incarnation, om::storage::Index<>& targets) {
    for (const auto& cover : machine_.cover()) {
        if (cover.legs.size() <= 1 || !has_leg(cover, incarnation)) continue;
        auto next = cover;
        next.legs = om::storage::Slice<om::Leg>(machine_.order_pool());
        for (const auto& leg : cover.legs)
            if (leg.client_terms != incarnation) next.legs.push_back(leg);
        reserve(std::move(next));
        return;
    }
    if (auto place = place_of(incarnation)) targets.insert(place);
    for (const auto& cover : machine_.cover())
        if (has_leg(cover, incarnation)) targets.insert(cover.number);
    for (const auto& lot : machine_.lots()) {
        for (const auto& exit : lot.exits) {
            if (!has_leg(exit, incarnation)) continue;
            targets.insert(exit.number);
            break;
        }
    }
}

double NativeOrderLink::working_units(Ticket incarnation) const {
    const auto key = std::to_string(incarnation);
    for (const auto& order : machine_.orders())
        if (order.terms.key == key) return units(order.steps);
    const auto* core = access_().journal;
    const auto live = core ? core->hold_live({core->identity(), incarnation}) : nullptr;
    const bool by_lot = live && core->closes_by_lot(*live);
    Steps total = 0;
    for (const auto& lot : machine_.lots()) {
        for (const auto& exit : lot.exits) {
            if (exit.asleep) continue;
            Steps available = 0;
            for (const auto& price : exit.work)
                if (price.client_terms ? price.client_terms == incarnation : has_leg(exit, incarnation))
                    available = std::max(available, price.steps);
            total = by_lot ? std::max(total, available) : total + available;
        }
    }
    return units(total);
}

void NativeOrderLink::keep_cut(const Live& live) {
    // A size that is still open takes its cut from the pending total later.
    const auto* left = std::get_if<no::RemainingUnits>(&live.remaining);
    if (!left) return;
    const auto incarnation = live.handle().incarnation;
    for (const auto& cover : machine_.cover()) {
        if (!has_leg(cover, incarnation)) continue;
        machine_.keep_cut(cover.number, wish(live), steps(left->q));
        return;
    }
}

bool NativeOrderLink::after_arm_print(const Request& request) {
    const auto* wait = std::get_if<no::WaitForApplied>(&request.owner);
    return wait && wait->first_match == no::NativeArmFirstMatch::AfterArmPrint
        && !std::holds_alternative<no::Market>(request.trigger);
}

bool NativeOrderLink::needs_terms(const Live& live) {
    const auto& r = live.request();
    if (std::holds_alternative<no::HostSized>(r.intent)
        || std::holds_alternative<no::RemainingDeferred>(live.remaining)
        || std::holds_alternative<no::BindOpenings>(r.owner)) return true;
    // A market close uses the lots left by earlier fills at its turn.
    // Compatible brackets have one reservation with a price per child.
    return (std::holds_alternative<no::WaitForApplied>(r.owner) && !covers_opening(r))
        || (!opening(r) && (std::holds_alternative<no::Market>(r.trigger)
                            || std::holds_alternative<no::StopLimit>(r.trigger)));
}

bool NativeOrderLink::place_at_arm(const Live& live) {
    return covers_opening(live.request()) || needs_terms(live);
}

NativeOrderLink::MarketTickets NativeOrderLink::market_tickets() const {
    MarketTickets tickets(machine_.match_pool());
    for (const auto& order : machine_.orders()) {
        if (order.margin || order.price.kind != Price::Market) continue;
        if (const auto key = key_incarnation(order.terms.key)) tickets.insert(*key);
    }
    return tickets;
}

void NativeOrderLink::sync_cohort(const Live& live, std::optional<no::Side> side) {
    const auto incarnation = live.handle().incarnation;
    const auto key = std::to_string(incarnation);
    const auto current = std::find_if(machine_.orders().begin(), machine_.orders().end(),
        [&](const om::Order& order) { return order.terms.key == key; });
    const auto direction = side == no::Side::Short ? om::Side::Buy : om::Side::Sell;
    // The request still stands, so its group keeps the other orders.
    const auto group = group_of(live.request());
    if (current != machine_.orders().end()) {
        if (side && current->side == direction) return;
        // The other side meets its price anew.
        discard_activation(incarnation);
        cancel(incarnation, group);
    } else if (std::any_of(machine_.cover().begin(), machine_.cover().end(),
                           [&](const om::Cover& cover) { return has_leg(cover, incarnation); })) {
        if (side) return;
        cancel(incarnation, group);
    }
    if (side) place(live);
}

void NativeOrderLink::take_side(const Live& live) {
    const auto incarnation = live.handle().incarnation;
    const auto side = machine_.held() < 0 ? om::Side::Buy : om::Side::Sell;
    // The order keeps its ticket and its group. One already collected at
    // this price takes the side at its own turn, and a trail on its lot.
    if (const auto ticket = place_of(incarnation)) {
        machine_.turn_price(ticket, side, working_price(live.request(), side));
        return;
    }
    if (!std::holds_alternative<no::StopLimit>(live.request().trigger)) return;
    // It stood outside the queue. Like an armed child it starts at this print.
    auto terms = instruction(live);
    terms.from = om::From::ThisPoint;
    const auto* known = std::get_if<no::RemainingUnits>(&live.remaining);
    const auto units = known ? book_size(known->q).steps.value_or(0) : 0;
    machine_.place_price(std::move(terms), side, working_price(live.request(), side), units);
}

void NativeOrderLink::protect(const Live& live, om::Instruction terms, Ticket previous,
                              const Withdrawn& withdrawn) {
    const auto& r = live.request();
    auto scope = scope_of(live);
    auto price = trigger(r.trigger);
    om::Leg leg{price.kind, price.level};
    Ticket amendment = 0;
    if (const auto* trail = std::get_if<no::Trail>(&r.trigger)) {
        leg.kind = Price::Trail;
        // With no threshold, a waiting leg starts at its owner's fill.
        // The quote at submission may precede the first print entirely.
        leg.from_opening = !trail->arm_price && std::holds_alternative<no::WaitForApplied>(r.owner);
        leg.level = leg.from_opening ? 0.0
                                     : trail->arm_price.value_or(std::numeric_limits<double>::quiet_NaN());
        leg.offset = trail->offset;
        // The core gives a fresh trail TrailWaitArm. A tracking successor
        // inherits the ride: amend its reservations so each lot keeps its
        // best. Keep the original threshold when retaining a started trail.
        if (previous && std::holds_alternative<no::TrailTrack>(live.trigger_state)) {
            for (const auto& cover : machine_.cover()) {
                if (cover.scope.id != scope.id || !has_leg(cover, previous)) continue;
                amendment = cover.number;
                if (!trail->arm_price && !leg.from_opening) {
                    for (const auto& old : cover.legs)
                        if (!old.client_terms || old.client_terms == previous) leg.level = old.level;
                }
                break;
            }
        }
    }
    // The machine copies the normalized leg into the order pool at admission.
    om::Cover next{std::move(terms), scope, wish(live),
                   om::storage::Slice<om::Leg>(machine_.match_pool())};
    if (covers_opening(r)) {
        if (previous) cancel(previous, next.terms.group, withdrawn);
        leg.client_terms = live.handle().incarnation;
        for (const auto& cover : machine_.cover()) {
            if (cover.scope.id != scope.id || !(cover.terms.group == next.terms.group)
                || cover.wish.kind() != next.wish.kind()
                || (next.wish.kind() == QuantityIntent::Kind::Units && cover.wish.units() != next.wish.units())
                || cover.legs.empty() || !cover.legs.front().client_terms) continue;
            // One exit tracks one start and best price. Independent trails
            // share the group, but each needs its own exit on the lot.
            if (leg.kind == Price::Trail && trail_leg(cover) != cover.legs.end()) continue;
            next = cover;
            break;
        }
        next.legs.push_back(leg);
        reserve(std::move(next));
        return;
    }
    next.sender = live.handle().incarnation;
    next.legs.push_back(leg);
    om::Machine::Targets targets(machine_.match_pool());
    for (const auto& lot : machine_.lots()) {
        if (!scope.includes(lot.id)) continue;
        Ticket reservation = 0;
        if (amendment) {
            for (const auto& exit : lot.exits)
                if (exit.cover == amendment) reservation = exit.number;
        }
        targets.insert(lot.number, reservation);
    }
    if (amendment) {
        machine_.amend(amendment, std::move(next), targets);
        return;
    }
    if (previous) displace(previous, &next, next.terms.group, withdrawn);
    machine_.protect(std::move(next), targets);
}

void NativeOrderLink::reserve(om::Cover next) {
    const auto previous = next.number;
    // A trail can start before it has a working price. The claim names
    // that leg until a fill selects the leg that actually traded.
    const auto trail = trail_leg(next);
    const auto sender = trail == next.legs.end() ? next.legs.front() : *trail;
    // The leg naming the bracket can change without creating another claim.
    if (!previous) next.sender = sender.client_terms;
    next.terms.key = std::to_string(sender.client_terms);
    next.terms.lot_id = next.terms.key;
    om::Machine::Targets targets(machine_.match_pool());
    for (const auto& lot : machine_.lots()) {
        if (!next.scope.includes(lot.id)) continue;
        const auto old = std::find_if(lot.exits.begin(), lot.exits.end(),
            [&](const om::Exit& x) { return x.cover == previous; });
        if (!previous) targets.insert(lot.number, 0);
        else if (old != lot.exits.end()) targets.insert(lot.number, old->number);
    }
    machine_.amend(previous, std::move(next), targets);
}

void NativeOrderLink::discard_activation(Ticket previous) {
    // A replacement can keep its handle, but not a pending activation
    // of the definition it just displaced.
    if (previous) {
        std::size_t kept = 0;
        for (const auto activation : activations_)
            if (activation.incarnation != previous) activations_.set(kept++, activation);
        activations_.resize(kept);
    }
}

void NativeOrderLink::at_print(double price, Ticket previous, const std::function<void()>& issue,
                               const std::function<void(Activations&, std::size_t)>& notify) {
    // A call sees the print before the matching walk may have reached it.
    // Borrow the price only for this call and leave earlier notices queued.
    discard_activation(previous);
    const auto first = activations_.size();
    {
        struct Restore {
            Desk& desk;
            double here;
            ~Restore() { desk.set_calculation_price(here); }
        } restore{machine_, machine_.state().here};
        machine_.set_calculation_price(price);
        issue();
    }
    if (activations_.size() > first) notify(activations_, first);
}

// A level between two prices of the grid moves towards the side it waits for.
NativeOrderLink::Price NativeOrderLink::working_price(const Request& r, om::Side side) const {
    auto price = trigger(r.trigger);
    const auto grid = machine_.price_steps().grid(market_.tick);
    const bool above = price.reached_above(side);
    price.level = native_matching::order_level(grid, r, price.level, above);
    price.limit = native_matching::order_level(grid, r, price.limit, !above);
    return price;
}

void NativeOrderLink::place(const Live& live, Ticket previous, std::optional<Quote> quoted,
                            const Withdrawn& withdrawn) {
    const auto& r = live.request();
    discard_activation(previous);
    auto terms = instruction(live);
    // The replace event still names the old definition, even on a retained
    // handle. Its group belongs to the call, with or without a ticket.
    const auto* journal = previous ? access_().journal : nullptr;
    const auto* change = journal ? std::get_if<no::ReplacedEvent>(
        journal->event_at({journal->identity(), live.birth().acceptance_ordinal})) : nullptr;
    const auto* before = change ? &change->predecessor_request() : nullptr;
    const auto group = before ? cancel_group(*before) : 0;
    if (withdrawn && group && !continues_member(*before, live, *this, quoted)) {
        // Withdraw the old group before the successor can reuse its name.
        const auto ending = group_of(*before);
        const auto stands = [&](const Live& peer) {
            const auto id = peer.handle().incarnation;
            if (const auto place = place_of(id)) return machine_.in_group(place, ending);
            for (const auto& cover : machine_.cover())
                if (has_leg(cover, id)) return machine_.in_group(cover.number, ending);
            // Reservations can outlive their cover and wake on different lots.
            Ticket reservation = 0;
            for (const auto& lot : machine_.lots()) {
                for (const auto& exit : lot.exits) {
                    if (!has_leg(exit, id)) continue;
                    reservation = exit.number;
                    if (machine_.in_group(reservation, ending)) return true;
                }
            }
            if (reservation) return false;
            // Outside the book, check the price and any units already known.
            return can_quote(peer.request().trigger) && bookable(peer);
        };
        om::storage::Index<> targets(machine_.match_pool());
        cancellation_targets(previous, targets);
        for (const auto& peer : journal->live()) {
            if (peer.handle() == live.handle() || cancel_group(peer.request()) != group) continue;
            if (!stands(peer)) continue;
            const auto id = peer.handle().incarnation;
            cancellation_targets(id, targets);
            withdrawn(id);
        }
        if (!targets.empty()) machine_.cancel_index(targets);
        previous = 0;
    }
    const bool market = std::holds_alternative<no::Market>(r.trigger);
    if (market || (std::holds_alternative<no::WaitForApplied>(r.owner) && !after_arm_print(r)))
        terms.from = om::From::ThisPoint;
    const auto buying = [&] {
        if (const auto* tx = std::get_if<no::Transact>(&r.intent)) return tx->signed_units > 0;
        if (const auto* to = std::get_if<no::ReverseTo>(&r.intent)) return to->signed_units > 0;
        if (const auto* size = std::get_if<no::Sized>(&r.intent)) return size->side == no::Side::Long;
        if (const auto* host = std::get_if<no::HostSized>(&r.intent); host && host->side)
            return *host->side == no::Side::Long;
        return !machine_.lots().empty() && machine_.lots().back().steps < 0;
    };
    if (place_at_arm(live) || (!quoted && !bookable(live)) || shared_book_price(live)) {
        if (!std::holds_alternative<no::Wait>(live.authority)
            && (std::holds_alternative<no::Trail>(r.trigger) || (covers_opening(r) && bookable(live)))) {
            protect(live, std::move(terms), previous, withdrawn);
            return;
        }
        if (previous) cancel(previous, terms.group, withdrawn);
        if (std::holds_alternative<no::Wait>(live.authority)) return;
        const auto side = buying() ? om::Side::Buy : om::Side::Sell;
        const auto* known = std::get_if<no::RemainingUnits>(&live.remaining);
        om::Order::Target target;
        // A close waiting for its turn leaves other senders' prices working.
        if (market && !opening(r)) target = scope_of(live);
        // The first selected lot brings a deferred price into its own
        // round, even though the new ticket is later than the print.
        if (std::holds_alternative<no::NoTarget>(live.remaining)) terms.from = om::From::ThisPoint;
        const auto units = known && !target ? book_size(known->q).steps.value_or(0) : 0;
        machine_.place_price(std::move(terms), side, working_price(r, side), units, std::move(target));
        return;
    }
    if (!opening(r)) {
        protect(live, std::move(terms), previous, withdrawn);
        return;
    }
    const auto old = place_of(previous);
    if (!quoted) {
        const auto count = std::get<no::RemainingUnits>(live.remaining).q;
        quoted = quote(r, buying() ? count : -count, machine_.state().here, previous);
    }
    auto next = std::move(*quoted);
    if (!terms.highest) terms.highest = next.order.terms.highest;
    next.order.terms = std::move(terms);
    if (market && !next.order.steps) {
        if (previous) cancel(previous, {}, withdrawn);
        return;
    }
    if (!old && previous) cancel(previous, next.order.terms.group, withdrawn);
    // A standalone link has only machine terms, without a command journal.
    Ticket continuing = old;
    if (withdrawn && old && !change) {
        const auto& orders = machine_.orders();
        const auto member = std::find_if(orders.begin(), orders.end(),
            [&](const om::Order& order) { return order.place == old; });
        continuing = member->terms.group == next.order.terms.group ? old : 0;
    }
    om::storage::Index<> spent(machine_.match_pool());
    report_withdrawals(previous, machine_.submit(std::move(next), {old, 0}, continuing, &spent),
                       withdrawn);
    if (!spent.empty()) sleep_prices(spent);
}

void NativeOrderLink::sleep_prices(const om::storage::Index<>& spent) {
    // A price awaiting terms has no reservation for play() to put to sleep.
    // Use the live authority to find its lots without freezing its quantity.
    const auto* requests = access_().journal;
    if (!requests) return;
    // The book lists the closes that can stand on these lots. Nobody else is asked.
    using Links = detail::BookLinks;
    auto& links = requests->book_links();
    om::storage::Index<> closes(machine_.match_pool());
    links.all(Links::Kind::Position, Links::Kind::Roster, [&](Ticket close) { closes.insert(close); });
    auto left = spent.size();
    for (auto lot = machine_.lots().begin(); left && lot != machine_.lots().end(); ++lot) {
        if (!spent.count(lot->number)) continue;
        --left;
        links.each(Links::Kind::Opening, openings_.at(lot->number), [&](const Links::Link& close) {
            closes.insert(close.order);
            return true;
        });
    }
    if (closes.empty()) return;
    machine_.sleep_prices(spent, [&](const std::string& key, const om::Lot& lot) {
        const auto incarnation = key_incarnation(key);
        if (!incarnation || !closes.count(*incarnation)) return false;
        const auto row = requests->hold_live({requests->identity(), *incarnation});
        return row && !opening(row->request()) && covers_lot(*row, openings_.at(lot.number), requests);
    });
}

bool NativeOrderLink::has_exit_target() const {
    if (!machine_.lots().empty()) return true;
    const auto* requests = access_().journal;
    const auto& orders = machine_.orders();
    return std::any_of(orders.begin(), orders.end(), [&](const om::Order& order) {
        if (order.margin || order.close) return false;
        const auto incarnation = requests ? key_incarnation(order.terms.key) : std::nullopt;
        if (!incarnation) return true;
        const auto row = requests->hold_live({requests->identity(), *incarnation});
        return !row || opening(row->request());
    });
}

void NativeOrderLink::remember(double price, double equity) {
    const Steps held = om::AccountTurn::position(account_);
    if (!held || !terms_.maintenance(held)) return;
    const double required = terms_.required(held, book_unit(), price, fx_);
    // A later cut can restore coverage without replacing the waiting call.
    // Keep the money from the last look that actually found a shortage.
    if (!(order_action::positive_margin_shortfall(required, equity) > 0.0)) return;
    decision_.equity = equity;
    decision_.required = required;
}

NativeOrderLink::RiskRound::RiskRound(NativeExecutionConsumer& consumer) noexcept
    : owner(consumer) {
    if (owner.risk_limits() && owner.orders_ && !owner.orders_->risk_) owner.orders_->risk_ = this;
}

NativeOrderLink::RiskRound::~RiskRound() {
    if (owner.orders_ && owner.orders_->risk_ == this) owner.orders_->risk_ = nullptr;
}

void NativeOrderLink::start_day(std::int64_t day, const NativeCoordinate& at) {
    if (!risk_) return;
    auto& owner = risk_->owner;
    auto& ledger = owner.risk_;
    if (ledger.has_day && ledger.day_ordinal == day) return;

    // Finish the old day before the opening gap or its new rate can count.
    const auto days = owner.risk_limits()->max_consecutive_loss_days;
    if (!ledger.has_day) {
        ledger.streak = om::LossStreak(terms_.capital);
        ledger.peak_equity = terms_.capital;
        ledger.has_peak = true;
    } else if (ledger.streak.end_day(ledger.day_close_equity,
                                     days.value_or(std::numeric_limits<std::uint32_t>::max()))
               && days && !ledger.run_block) {
        const no::NativeRiskEvent event{0, no::RiskLimitKind::MaxConsecutiveLossDays,
            static_cast<double>(*days), static_cast<double>(ledger.streak.count()), day, {at}};
        if (!owner.record_breach(*owner.downcast_host_, event)) return;
        const Steps held = machine_.held();
        if (held && owner.risk_limits()->action == NativeRiskAction::FlattenAndBlock) {
            // This order joins the opening round with the old day's units.
            const auto handle = owner.risk_close(event);
            const auto key = std::to_string(handle.incarnation);
            owner.grant_opening(at, handle);
            machine_.place_price({key, key}, held > 0 ? om::Side::Sell : om::Side::Buy,
                                 {}, std::abs(held), om::Scope{});
        }
    }
    ledger.day_open_equity.reset();
    ledger.day_ordinal = day;
    ledger.has_day = true;
    ledger.fills_today = 0;
}

void NativeOrderLink::RiskRound::point(const NativeCoordinate& at) {
    if (auto* cursor = std::get_if<no::MatchCursor>(&note)) *cursor = {at};
}

void NativeOrderLink::RiskRound::settled(const no::ExecutionAppliedEvent& fill) {
    auto& ledger = owner.risk_;
    if (ledger.fills_today < std::numeric_limits<std::uint64_t>::max()) ++ledger.fills_today;
    if (auto* first = std::get_if<no::NativeRiskEvent>(&note)) {
        if (!first->cursor.point.ordinal) first->cursor = fill.cursor;
    } else {
        note = fill.cursor;
    }
}

NativeOrderLink::Due NativeOrderLink::booked(const om::Booked& lot, Steps waiting) {
    // This lot's result and fee post after its look. One fill may cut
    // several lots, or cut and open. Settlement counts it once.
    return om::AccountTurn::book_cuts(account_, lot, waiting, market_.step, [&](double equity) {
        if (risk_) {
            // The next look publishes the breach of this price, a drawdown before a daily loss.
            auto& ledger = risk_->owner.risk_;
            const auto& limits = *risk_->owner.risk_limits();
            const auto* noted = std::get_if<no::NativeRiskEvent>(&risk_->note);
            const auto fall = ledger.drawdown(limits, equity);
            if (fall && (!noted || noted->kind != no::RiskLimitKind::MaxDrawdown)) risk_->note = *fall;
            else if (!noted) {
                if (const auto loss = ledger.loss(limits, equity)) risk_->note = *loss;
            }
        }
        remember(lot.price, equity);
    }, {}, [](const om::Account::Closed&) {});
}

NativeOrderLink::Due NativeOrderLink::look(double price, Steps waiting) {
    auto next = om::AccountTurn::margin(account_, price, waiting, market_.step);
    if (next.due.sent || (!waiting && next.due.steps)) remember(price, next.equity);
    if (!risk_) return std::move(next.due);

    auto& owner = risk_->owner;
    auto& note = risk_->note;
    const auto* cursor = std::get_if<no::MatchCursor>(&note);
    if (cursor && !cursor->point.ordinal) return std::move(next.due);
    // Margin can skip the balance when there is no maintenance requirement.
    const double equity = account_.equity(price);
    // Every look marks the open profit and loss, with or without a close.
    auto reached = owner.risk_.reached(*owner.risk_limits(), equity);
    if (cursor) {
        if (!reached) return std::move(next.due);
        reached->cursor = *cursor;
    } else {
        // One look reports one breach: a drawdown comes before the daily loss a fill has noted.
        const auto& noted = std::get<no::NativeRiskEvent>(note);
        if (reached && reached->kind == no::RiskLimitKind::MaxDrawdown
            && noted.kind != no::RiskLimitKind::MaxDrawdown) reached->cursor = noted.cursor;
        else reached = noted;
    }
    const auto event = *reached;
    note = event.cursor;
    if (!owner.record_breach(*owner.downcast_host_, event)
        || owner.risk_limits()->action == NativeRiskAction::BlockOpenings)
        return std::move(next.due);
    // The account takes the balance at its turn in place of a call. One such close waits at a time.
    const bool waits = std::any_of(machine_.orders().begin(), machine_.orders().end(),
        [](const om::Order& order) { return order.margin && order.close; });
    if (waits || !om::AccountTurn::position(account_)) {
        withdraw_call();
        return {};
    }
    const auto handle = owner.risk_close(event);
    issued_ = decision_ = {};
    const auto key = std::to_string(handle.incarnation);
    next.due.close = machine_.balance_close({key, key});
    return std::move(next.due);
}

std::string NativeOrderLink::margin_call_id(Ticket number) const {
    issued_ = decision_;
    issued_.id = "Margin call " + std::to_string(number);
    return issued_.id;
}

bool NativeOrderLink::waiting() const {
    return machine_.has_waiting_call();
}

void NativeOrderLink::withdraw_call() {
    machine_.withdraw_call();
    issued_ = decision_ = {};
}

void NativeOrderLink::withdraw() {
    // Cancel every order together. Each is a direct target, never a peer.
    machine_.cancel_all();
    issued_ = decision_ = {};
    activations_.clear();
}

void NativeOrderLink::activated(const om::Instruction& terms, Ticket, om::Trigger trigger,
                                double at, om::Side side, Steps, Ticket) {
    const auto incarnation = key_incarnation(terms.key);
    if (!incarnation) return;
    const auto* core = access_().journal;
    const auto* live = core ? core->find_live({core->identity(), *incarnation}) : nullptr;
    if (live && !awaiting_start(*live)) return;
    activations_.push_back({*incarnation, at, trigger.kind, side});
}

void NativeOrderLink::Delivery::restore_notice(std::int64_t time, double units,
                                               double equity, double required) {
    if (fill.margin)
        call = Notice{fill.terms.lot_id, time, units, fill.price, equity, required, fill.place};
}

void NativeOrderLink::map_cuts(Delivery& row) const {
    row.taken = om::storage::Slice<Slice>(machine_.match_pool());
    for (const auto& cut : row.fill.taken)
        row.taken.push_back({openings_.at(cut.lot), cut.steps});
}

NativeOrderLink::Delivery NativeOrderLink::delivery(Fill fill, double at) {
    Delivery row;
    // A key that names no request delivers to none (incarnation 0).
    row.incarnation = key_incarnation(fill.terms.key).value_or(0);
    row.at = at;
    row.fill = std::move(fill);
    row.restore_notice(issued_.bar_time_ms, units(row.fill.steps),
                       issued_.equity, issued_.required);
    map_cuts(row);
    if (row.fill.opened) bind_opening(row.fill.lot, row.incarnation);
    for (const auto& cut : row.fill.taken)
        if (!cut.remaining) openings_.erase(cut.lot);
    return row;
}

auto NativeOrderLink::receiver(Activations& due, const Receive& receive, std::optional<double> at,
                               const GroupRecipient& recipient) {
    const auto* journal = access_().journal;
    const auto accepted = journal ? journal->last_ordinal() : 0;
    const auto through = machine_.state().tail;
    const auto before = machine_.held();
    return [this, &due, &receive, &recipient, at, accepted, through, before](
            const om::Order& order, double raw, double price, const om::Machine::Preferred& first,
            const om::Machine::Take& take, std::size_t pending) {
        Delivery quote;
        quote.incarnation = key_incarnation(order.terms.key).value_or(0);
        // An earlier fill's callback can replace a stop already collected
        // at this price. Its old turn cannot name a later birth, even if
        // the handle survived. Newly placed prices have their own turns.
        if (quote.incarnation && order.place <= through) {
            const auto* core = access_().journal;
            if (core && core->last_ordinal() > accepted) {
                const auto* live = core->find_live({core->identity(), quote.incarnation});
                if (live && live->birth().acceptance_ordinal > accepted) quote.incarnation = 0;
            }
        }
        if (const auto waiting = quote.incarnation ? without_side(order, before) : std::nullopt) {
            machine_.return_price(*waiting);
            return;
        }
        quote.at = at.value_or(raw);
        quote.fill.raw_price = raw;
        quote.fill.price = price;
        quote.fill.terms.highest = order.terms.highest;
        quote.fill.price_order = order.working_price();
        quote.fill.side = order.side;
        quote.fill.steps = order.steps;
        quote.fill.margin = order.margin;
        // Keep sibling handles before the fill can retire the whole opening.
        om::storage::Slice<om::Leg> legs;
        if (recipient && order.close && order.team) {
            for (const auto& lot : machine_.lots()) {
                for (const auto& exit : lot.exits) {
                    if (exit.team != order.team || !has_leg(exit, quote.incarnation)) continue;
                    for (const auto& work : exit.work)
                        if (work.place == order.place && work.client_terms) legs = exit.legs;
                }
            }
        }
        const auto notify = [&](Ticket id) {
            return id != quote.incarnation && recipient(quote.incarnation, id);
        };
        const auto affected = [&](const std::string& key) {
            const auto id = key_incarnation(key);
            if (!recipient || !id) return true;
            // A peer claim has one receipt per affected leg.
            bool changed = notify(*id);
            for (const auto& cover : machine_.cover()) {
                if (!has_leg(cover, *id)) continue;
                for (const auto& leg : cover.legs)
                    if (leg.client_terms && leg.client_terms != *id)
                        changed |= notify(leg.client_terms);
            }
            return changed;
        };
        const auto settle = [&](Steps amount, double resolved,
                const om::Machine::Preferred& preferred, std::optional<double> highest, const Cuts& exits) {
            auto fill = take(amount, resolved, preferred, highest, std::cref(affected), exits);
            if (!fill.refused) {
                if (!order.close && order.price.kind != Price::Market && machine_.exit_count()) {
                    // The shared price has traded. Give each sleeping claim
                    // its own leg; review assigns its place only when it wakes.
                    const auto price = order.working_price();
                    // These lots share one balance, less what just traded.
                    const auto* core = access_().journal;
                    const auto live = core ? core->hold_live({core->identity(), quote.incarnation}) : nullptr;
                    const auto* size = live ? std::get_if<no::RemainingUnits>(&live->remaining) : nullptr;
                    const auto left = size ? std::max<Steps>(0, steps(size->q) - fill.steps)
                                           : std::numeric_limits<Steps>::max();
                    const auto retain = [&](const om::Lot& lot, om::Exit& exit) {
                        exit.number = machine_.reserve_ticket();
                        exit.sender = quote.incarnation;
                        exit.plan = std::min(left, std::abs(lot.steps));
                        exit.legs = om::storage::Slice<om::Leg>(machine_.order_pool());
                        exit.legs.push_back({price.kind, price.level});
                    };
                    machine_.retire_price(order.terms.key, std::cref(retain));
                }
                for (const auto& leg : legs) notify(leg.client_terms);
            }
            return fill;
        };
        receive(due, &quote, {std::cref(settle), take.can_fill}, first, pending);
    };
}

// A refusal at the turn leaves the projected exits asleep until a look.
void NativeOrderLink::refused_market(const Fill& offered) {
    om::storage::Index<> spent(machine_.match_pool());
    for (const auto& cut : offered.taken) spent.insert(cut.lot);
    if (!spent.empty()) sleep_prices(spent);
}

void NativeOrderLink::finish_visit(Activations& due, const Receive& receive) {
    if (!due.empty()) receive(due, nullptr, {}, {}, 0);
    if (!waiting()) issued_ = {};
}

void NativeOrderLink::start(double price) {
    // The calculation price is also the start of the next continuous leg,
    // even when the previous point had no working orders to collect.
    machine_.start_calculation(price);
}

om::Machine::TieRank NativeOrderLink::market_rank(const std::optional<MarketTickets>& tickets) const {
    if (!tickets || tickets->empty()) return {};
    return [this, &tickets](const std::string& key, om::Side) -> std::optional<std::uint64_t> {
        if (!key.empty()) {
            const auto id = key_incarnation(key).value_or(0);
            if (auto rank = tickets->find(id); rank || !risk_) return rank;
            const auto& journal = risk_->owner.requests_;
            const auto* live = journal.find_live({journal.identity(), id});
            if (!live || live->definition->origin != no::RequestOrigin::KernelRisk) return {};
        }
        // An unranked host shares a single queue with the account.
        // Otherwise the machine supplies the account's ordinary side rank.
        if (!tickets->any_value([](auto rank) { return rank != 0; })) return 0;
        return std::nullopt;
    };
}

static bool available_at(const om::Order& order, const NativeOrderLink::Eligible& eligible) {
    const auto id = key_incarnation(order.terms.key);
    return !eligible || !id || eligible(*id);
}

void NativeOrderLink::reply(double price, const Receive& receive, const GroupRecipient& recipient,
                            const std::optional<MarketTickets>& tickets, const Eligible& eligible) {
    start(price);
    const auto turn = receiver(activations_, receive, price, recipient);
    // A reply is collected on the outgoing leg, never on an opening jump.
    machine_.reply(std::cref(turn), market_rank(tickets),
                   [&](const om::Order& order) { return available_at(order, eligible); });
    finish_visit(activations_, receive);
}

void NativeOrderLink::visit(const NativeDriverPoint& point, bool at_print, const Receive& receive,
        const GroupRecipient& recipient, const std::function<bool()>& between, const Eligible& eligible,
        const std::optional<MarketTickets>& tickets) {
    const auto& at = point.coordinate;
    const double price = point.raw_price;
    if (risk_) risk_->point(at);
    const auto rank = market_rank(tickets);
    const auto* journal = access_().journal;
    const auto born = [&](Ticket id) {
        // A standalone visit has no journal clock, just the caller's tickets.
        if (!journal || !at.ordinal) return !eligible || eligible(id);
        const auto live = journal->hold_live({journal->identity(), id});
        if (!live) return true;
        no::EvaluationContext eval;
        eval.cursor.point = at;
        // The rest of a walked leg is available to replies made on the
        // way. Its time still has to reach the request's decision floor.
        eval.pre_open_birth_eligible = point.excursion
            && (at.provenance == NativePriceProvenance::Confirmed
                || at.provenance == NativePriceProvenance::ModeledOHLCClose);
        return journal->eligibility_facts(*live, eval, eligible && eligible(id)).birth_ok
            && !sleeping_price(*live);
    };
    if (at.provenance == NativePriceProvenance::Calculation) {
        if (point.matching) {
            reply(price, receive, recipient, tickets, std::cref(born));
            return;
        }
        start(price);
    }
    const auto available = [&](const om::Order& order) {
        if (!point.matching && order.price.kind == Price::Market) return false;
        return available_at(order, std::cref(born));
    };
    const auto crossing = [&](const om::Order& order) {
        return order.price.kind != Price::Market && available(order);
    };
    // A smaller bar returns to its close along a leg. The separate
    // arrival at the chart close jumps straight to the quote.
    if (at_print || at.provenance == NativePriceProvenance::AfterCalculationClose
        || (at.provenance == NativePriceProvenance::ModeledOHLCClose && !point.excursion)) {
        const auto here = receiver(activations_, receive, price, recipient);
        const om::Machine::AtTurn turn = std::cref(here);
        if (at.provenance == NativePriceProvenance::AfterCalculationClose)
            machine_.after_close(turn, rank);
        else if (at.path_phase == NativePathPhase::Close) machine_.jump_to_close(price, turn, rank);
        else machine_.jump(price, turn, std::cref(available), rank);
    } else if (at.provenance == NativePriceProvenance::ObservedPrint) {
        const auto observed = receiver(activations_, receive, {}, recipient);
        machine_.observed(price, std::cref(observed), rank, std::cref(available));
    } else {
        const double endpoint = machine_.mark(price);
        while (const auto hit = machine_.next(machine_.state().here, price)) {
            if (*hit == endpoint) break;
            const auto at_hit = receiver(activations_, receive, *hit, recipient);
            machine_.point(*hit, true, std::cref(at_hit), std::cref(crossing), rank);
            finish_visit(activations_, receive);
            // A reply may change what is next on the unconsumed leg.
            if (!between()) return;
        }
        // Keep the chart quote for the cursor. As at an intervening
        // crossing, the receiver carries the pre-slippage tick in raw_price.
        // Take the endpoint's snapshot after all intervening callbacks.
        const auto here = receiver(activations_, receive, price, recipient);
        machine_.point(price, false, std::cref(here), std::cref(available), rank);
    }
    finish_visit(activations_, receive);
}

void NativeOrderLink::look_at(double price) {
    om::AccountTurn::look(machine_, account_, price);
}

void NativeOrderLink::look_at(double price, const NativeCoordinate& at) {
    if (risk_) risk_->point(at);
    look_at(price);
}

bool NativeOrderLink::inside_band(double price) {
    return activations_.empty() && machine_.inside_band(price, machine_.mark(price));
}

bool NativeOrderLink::quiet_values(const om::Machine::Prints& prices, double fx,
                                  om::Account::Values& values) {
    om::Machine::Prints marks;
    return fx == fx_ && activations_.empty() && machine_.inside_band(prices, marks)
        && account_.values(marks, values);
}

void NativeOrderLink::pass_print(double price) {
    machine_.pass_print(price);
    if (!issued_.id.empty()) issued_ = {};
}

void NativeOrderLink::margin_call(double price, const Receive& receive) {
    const GroupRecipient recipient;
    const auto turn = receiver(activations_, receive, price, recipient);
    machine_.margin_call(price, std::cref(turn));
    finish_visit(activations_, receive);
}

auto NativeOrderLink::preference(const Live& live, const std::vector<Ticket>& selected) const {
    // A waiting leg can arm on the whole book or just the parent's lot.
    // Its live authority tells us which lots it can spend.
    const auto* opening = std::get_if<no::OpeningClose>(&live.authority);
    return [this, opening, &selected](const om::Lot& lot) {
        if (opening) return openings_.at(lot.number) == opening->opening.incarnation;
        return selected.empty()
            || std::binary_search(selected.begin(), selected.end(), openings_.at(lot.number));
    };
}

execution::Status NativeOrderLink::allocation(Delivery& row, const Live& live,
        const no::ExecutionPlan& plan, const std::vector<Ticket>& selected,
        const std::vector<PyramidEntry>& lots, double step, double tolerance) const {
    // Both books compact survivors in place and append the opening last.
    if (lots.size() != machine_.lots().size()) return execution::Status::InvalidBook;
    if (selected.empty() && std::holds_alternative<no::OpeningsClose>(live.authority))
        return execution::Status::InvalidCloseTarget;
    // Terms supplied at the turn must not be floored to a different amount.
    if (book_unit() != order_action::quantity_unit) {
        double requested = 0;
        if (const auto* cut = std::get_if<order_action::Reduce>(&plan)) requested = cut->units;
        if (const auto* flow = std::get_if<order_action::Transact>(&plan)) requested = std::abs(flow->signed_units);
        if (const auto* target = std::get_if<execution::ReverseTo>(&plan)) requested = std::abs(target->signed_units);
        const auto size = om::whole_step_size(requested, book_unit());
        if (!size.steps || (size.units != requested && !order_action::on_quantity_grid(requested, book_unit())))
            return execution::Status::UnrepresentableQuantity;
    }
    const auto prefer = preference(live, selected);
    const auto includes = std::holds_alternative<no::OpeningClose>(live.authority) || !selected.empty()
        ? om::Machine::Preferred{std::cref(prefer)} : om::Machine::Preferred{};
    execution::Status status;
    try {
        status = machine_.allocation(row.fill, plan, includes,
            [&](std::size_t i) { return lots[i].qty; }, step, tolerance);
    } catch (const om::StepCountOverflow&) {
        // An opening and its opposite balance must fit in one fill.
        return execution::Status::UnrepresentableQuantity;
    }
    // The machine picked the lots at this turn. A pending market order
    // changes the projected book but has spent no units in the account.
    if (status == execution::Status::Applied) map_cuts(row);
    return status;
}

NativeOrderLink::Delivery NativeOrderLink::allocation(const Delivery& quote,
        const om::Machine::Preferred& first) const {
    Delivery row;
    row.incarnation = quote.incarnation;
    row.at = quote.at;
    const auto& fill = quote.fill;
    row.fill = machine_.allocation(fill.side == om::Side::Buy ? fill.steps : -fill.steps, first);
    row.fill.raw_price = fill.raw_price;
    row.fill.price = fill.price;
    row.fill.price_order = fill.price_order;
    row.fill.terms.highest = fill.terms.highest;
    map_cuts(row);
    return row;
}

NativeOrderLink::Delivery NativeOrderLink::cover_allocation(const Live& live) const {
    Delivery row;
    row.incarnation = live.handle().incarnation;
    const auto* reduce = std::get_if<no::Reduce>(&live.request().intent);
    const auto* share = reduce ? std::get_if<no::ScopeFraction>(&reduce->size) : nullptr;
    const auto size = wish(live);
    // A net share has one balance after earlier claims. Each lot can
    // supply its own grant only up to what remains of that balance.
    const auto* left = std::get_if<no::RemainingUnits>(&live.remaining);
    const Steps budget = left && share && share->claim == no::ScopeClaim::NetOfSiblings
        ? steps(left->q) : std::numeric_limits<Steps>::max();
    auto& fill = row.fill;
    fill.side = machine_.held() > 0 ? om::Side::Sell : om::Side::Buy;
    fill.taken = Cuts(machine_.match_pool());
    const auto& lots = machine_.lots();
    for (std::size_t i = 0; i < lots.size(); ++i) {
        const auto& lot = lots[i];
        Steps available = std::abs(lot.steps);
        for (const auto& exit : lot.exits) {
            if (!has_leg(exit, row.incarnation)) continue;
            // A deferred claim has no legs of its own. After a look it
            // draws its units from the sender again.
            if (exit.legs.empty() && !exit.asleep) break;
            Steps grant = 0;
            if (!exit.asleep)
                for (const auto& work : exit.work) grant = std::max(grant, work.steps);
            available = std::min(available, grant);
            break;
        }
        // A share is a wish on the original opening, in the run's lots.
        // Convert to the finer book only after cutting to whole lots.
        // A share of everything is the opening itself, on the grid or not.
        const double opening = units(lot.size);
        const double part = share ? opening * share->fraction : 0.0;
        const Steps requested = !share ? machine_.amount(size, lot.size).value_or(0)
            : part >= opening ? lot.size
            : steps(om::whole_step_size(std::max<double>(market_.step, part), market_.step).units);
        const Steps cut = std::min({available, requested, budget - fill.steps});
        if (!cut) continue;
        fill.taken.push_back({lot.number, cut, i, lot.steps < 0 ? lot.steps + cut : lot.steps - cut,
                              lot.opened_at});
        fill.steps += cut;
    }
    map_cuts(row);
    return row;
}

NativeOrderLink::Delivery NativeOrderLink::settle(const Take& take, const Live& live,
        const Fill& quote, double price, const std::vector<Ticket>& selected) {
    const auto prefer = preference(live, selected);
    return delivery(take(quote.steps, price, std::cref(prefer),
                         ceiling(live, quote.opened, quote.steps - quote.opened), {}), price);
}

om::Order NativeOrderLink::current_order(const Live& live, const Fill& quote) const {
    auto terms = instruction(live);
    terms.from = om::From::ThisPoint;
    terms.highest = ceiling(live, quote.opened, quote.steps - quote.opened);
    return {std::move(terms), quote.side, quote.steps, {}, {}, place_of(live.handle().incarnation)};
}

NativeOrderLink::Delivery NativeOrderLink::execute(const Live& live, const Fill& quote,
        double price, const std::vector<Ticket>& selected) {
    const auto prefer = preference(live, selected);
    return delivery(machine_.take_current(current_order(live, quote), price, std::cref(prefer)), price);
}

bool NativeOrderLink::can_fill(const Take& take, const Live& live, const Fill& quote, double price) {
    return take ? take.can_fill(quote.steps, price, ceiling(live, quote.opened, quote.steps - quote.opened))
                : machine_.can_take_current(current_order(live, quote), price);
}

} // namespace pineforge
