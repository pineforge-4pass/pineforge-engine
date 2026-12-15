#include "order_link_run.hpp"
#include "pine_host_reads.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace pineforge::source {
namespace {

// TradingView trades whole steps of every symbol. A feed that declares
// none gets this one, the step in our recorded lists from such feeds.
constexpr double undeclared_step = 0.0001;

// Rule 12a: tick = minmove / pricescale. A declared move determines
// the denominator too, provided it reproduces the instrument's tick.
double declared_scale(double tick, double declared, double move) {
    if (std::isfinite(declared) && declared >= 1 && declared == std::round(declared)
        && std::round(tick * declared) / declared == tick)
        return declared;
    if (std::isfinite(move) && move >= 1 && move == std::round(move) && tick > 0) {
        const double scale = std::round(move / tick);
        if (std::isfinite(scale) && scale >= 1 && move / scale == tick) return scale;
    }
    return 0;
}

// Without either field the tick alone does not identify the scale.
double inferred_scale(double tick, int decimals) {
    const double inverse = std::round(1.0 / tick);
    if (inverse > 0 && 1.0 / inverse == tick && (decimals < 0 || decimals > 2))
        return inverse;
    return decimals < 0 ? 0 : std::pow(10.0, decimals);
}

std::size_t rank_id(const std::string& id, std::size_t count, std::size_t younger) {
    std::uint32_t hash = 0;
    for (unsigned char c : id) hash = 31U * hash + c;
    const auto slot = (hash ^ (hash >> 16)) & (count <= 12 ? 15U : 31U);
    return slot * count + younger;
}

template<class Kind>
Kind fee_kind(int type) {
    switch (static_cast<CommissionType>(type)) {
    case CommissionType::CASH_PER_ORDER: return Kind::PerOrder;
    case CommissionType::CASH_PER_CONTRACT: return Kind::PerUnit;
    default: return Kind::Percent;
    }
}

pine::orders::Settings order_settings(const PineStrategyConfig& config,
                                      const order_machine::Market& market, double point_value) {
    using namespace pine::orders;
    Settings settings{market.step, market.tick, point_value};
    settings.entries = std::max(1, config.pyramiding);
    settings.size_kind = size_kind(config.default_qty_type);
    settings.size = config.default_qty_value;
    settings.fee_kind = fee_kind<FeeKind>(config.commission_type);
    settings.fee = config.commission_value;
    settings.slippage = config.slippage;
    settings.margins_off = config.margin_long == 0 && config.margin_short == 0;
    settings.close_by_id = config.close_entries_rule_any;
    settings.slack = market.slack;
    settings.unit = market.unit;
    return settings;
}

[[noreturn]] void broken(const std::string& what) {
    throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {}, what);
}

const char* limit_comment(pine::orders::Risk::Reason reason) {
    using Reason = pine::orders::Risk::Reason;
    switch (reason) {
    case Reason::FillsPerDay: return "Close Position (Max number of filled orders in one day)";
    case Reason::LossPerDay: return kIntradayLossComment;
    case Reason::Drawdown: return kMaxDrawdownComment;
    case Reason::LosingDays: return "Close Position (Max consecutive loss days)";
    case Reason::None: break;
    }
    broken("Risk closed the position without a reason");
}

} // namespace

// The host builds its link before its declaration.
// Its base already owns the symbol. Use the declaration defaults until begin().
OrderLink::OrderLink(PineStrategyHost& host)
    : host_(host), run_(std::make_unique<Run>(host, PineStrategyConfig{})) {}
OrderLink::~OrderLink() = default;

void OrderLink::begin() {
    run_ = std::make_unique<Run>(host_, host_.config_);
}

OrderLink::Run::Run(PineStrategyHost& owner, const PineStrategyConfig& config)
    : host(owner),
      market([this, &config] {
          const double tick = host.syminfo_.mintick;
          const double declared = declared_scale(tick, host.get_syminfo_metadata("pricescale"),
                                                  host.get_syminfo_metadata("minmove"));
          const double scale = declared > 0 ? declared : inferred_scale(tick, host.price_grid_decimals());
          order_machine::Market result{
              host.qty_step_ > 0 ? host.qty_step_ : undeclared_step, tick,
              config.slippage * tick,
              config.backtest_fill_limits_assumption * tick};
          if (scale > 0) {
              result.slack = host.kLevelGridBandPoints / (scale * scale);
              result.unit = 1.0 / scale;
          }
          return result;
      }()),
      settings(order_settings(config, market, host.syminfo_.pointvalue)),
      terms{config.initial_capital, settings.point_value,
            config.margin_long / 100, config.margin_short / 100,
            fee_kind<order_machine::Terms::Fee>(config.commission_type), settings.fee,
            !settings.close_by_id},
      account(market, terms),
      // Version 5 rule 22: a stopped call keeps its claim.
      // Ask again when a new lot or a moving trail makes an order.
      machine(market, rank_id, this, [this] { return !risk.refuses(); }),
      walk(machine, {config.calc_on_order_fills, config.calc_on_every_history_tick,
                     config.process_orders_on_close}, *this),
      risk(terms.capital) {
    // Leave the first note reserved so ordinary calls keep their numbers.
    note(Note::Limit, {}, {});
}

[[noreturn]] void OrderLink::Run::missing(const std::string& name) {
    throw coded<std::runtime_error>(RunFailureCode::setting_unsupported, {},
                                    "The order machine can't decide this yet: " + name);
}

bool OrderLink::started() const {
    return run_->bar.index >= 0;
}

void OrderLink::start(double open, Stamp stamp) {
    auto& run = *run_;
    if (!run.risk.day_equity() || run.bar.day != stamp.day) {
        // All the last closing fills have posted. Queue a plain market
        // behind the script's orders for exactly the units held now.
        const auto held = run.machine.held();
        if (run.risk.day_equity() && run.risk.end_day(run.account.equity(run.so_far.close)) && held) {
            auto call = run.close_for(pine::orders::Risk::Reason::LosingDays);
            run.machine.order(std::move(*call),
                              held > 0 ? order_machine::Side::Sell : order_machine::Side::Buy,
                              std::abs(held) * run.settings.step);
        }
        run.send_account_close(run.risk.day());
    }
    run.bar = stamp;
    run.source_time_ms = stamp.time_ms;
    run.source_index = 0;
    run.so_far = {open, open, open, open};
    run.rate = host_.account_currency_fx_at(stamp.time_ms);
    run.account.rate(run.rate);
}

void OrderLink::open(double price, const Calculate& calculate) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.at_point = true;
    run.phase = NativePathPhase::Open;
    run.walk.open(price);
}

void OrderLink::move(double price, const Calculate& calculate, NativePathPhase destination) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.destination = price;
    run.walk.move(price, destination);
}

void OrderLink::close_bar(double price, const Calculate& calculate) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.to_close = true;
    run.destination = price;
    run.walk.close(price);
    finish_bar();
}

void OrderLink::jump_to_close(double price, const Calculate& calculate) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.at_point = true;
    run.to_close = true;
    run.phase = NativePathPhase::Close;
    run.walk.jump_to_close(price);
    finish_bar();
}

const Bar* OrderLink::first_source_bar(const NativeDecisionContext& context, const Bar* fallback) const {
    // At the chart callback the driver names the last source row.
    // Its span includes the boundary prints omitted from chart pieces.
    const Bar* last = host_.scheduler_.lower_path_bar_at(host_, context);
    return last ? last - context.sub_index : fallback;
}

void OrderLink::walk_piece(const Bar& piece, std::size_t index, double chart_close,
                           const Calculate& calculate, const Calculate& at_close) {
    open(piece.open, calculate);
    const bool high_first = detail::run_consumer(host_).path_high_first(piece);
    // Equal prices still have distinct destinations on the walk.
    move(high_first ? piece.high : piece.low, calculate,
         high_first ? NativePathPhase::High : NativePathPhase::Low);
    move(high_first ? piece.low : piece.high, calculate,
         high_first ? NativePathPhase::Low : NativePathPhase::High);
    // Equal closes share a calculation. Otherwise the jump takes any
    // orders from the smaller close to the chart print.
    if (index + 1 == run_->bar.piece_count && piece.close == chart_close)
        return close_bar(chart_close, at_close);
    move(piece.close, calculate, NativePathPhase::Close);
}

void OrderLink::bar(const ChartBar& bar, const Calculate& calculate) {
    const auto& driver = detail::run_consumer(host_);
    const auto* point = driver.current_point();
    const Bar* first = point ? first_source_bar(point->decision, nullptr) : nullptr;
    // The scheduler has already separated the chart prints from the
    // smaller bars. Each print still has a source row for its fills.
    const auto count = bar.pieces.size();
    std::size_t offset = 0, last = 0;
    if (first) {
        offset = first->open != bar.pieces.front().open;
        last = static_cast<std::size_t>(point->decision.sub_index);
    }
    const auto use_source = [&](std::size_t i) {
        if (first) {
            run_->source_time_ms = first[i].timestamp;
            run_->source_index = static_cast<int>(i);
        }
    };
    // A smaller bar can straddle two charts. The running range ends
    // with the chart's own prices, not the union of the smaller bars.
    const Calculate at_close = [&](const Piece&, bool closing) {
        calculate({bar.open, bar.high, bar.low, bar.close}, closing);
    };

    start(bar.open, {bar.time_ms, bar.index, bar.day, count});
    // Compare the prints before rounding. A separate chart open takes
    // waiting orders, then the first piece opens with what the look
    // and the calculation at the chart open sent.
    if (bar.open != bar.pieces.front().open) {
        use_source(0);
        open(bar.open, calculate);
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto& piece = bar.pieces[i];
        use_source(offset + i);
        walk_piece({piece.open, piece.high, piece.low, piece.close, 0.0, run_->source_time_ms},
                   i, bar.close, calculate, at_close);
    }
    if (started()) {
        use_source(last);
        jump_to_close(bar.close, at_close);
    }
}

void OrderLink::finish_bar() {
    auto& run = *run_;
    const double actual = host_.signed_position_size();
    const double expected = order_action::step_units(run.machine.held(), run.market.step);
    if (actual != expected) {
        std::ostringstream message;
        message << std::setprecision(std::numeric_limits<double>::max_digits10)
                << "position mismatch: host " << actual << ", order machine " << expected;
        broken(message.str());
    }
    run.bar.index = -1;
}

pine::orders::Moment OrderLink::Run::moment() const {
    const double price = order_action::nearest_tick(here, market.tick, 0).mark;
    return {price, account.equity(price), rate, closing};
}

void OrderLink::Run::update_open_excursions() {
    // The account has booked the whole round. Its surviving lots are in
    // opening order, but the host can still hold a lot a later fill closes.
    const auto& lots = account.state().lots;
    auto lot = lots.begin();
    for (auto& entry : host.pyramid_entries_) {
        if (lot == lots.end()) break;
        const auto known = openings.find(lot->number);
        if (known == openings.end()) break;
        if (known->second != entry.entry_incarnation) continue;
        // The host stores points times units, without any fee.
        const double units = entry.qty / (settings.point_value * rate);
        entry.max_runup = lot->best * units;
        entry.max_drawdown = std::max(0.0, -lot->worst * units);
        // With a variable rate, the money extrema need not be the price
        // extrema that the open percentages divide by the entry cost.
        if (!host.account_fx_identity_ && !host.account_currency_fx_timestamps_.empty()) {
            entry.sampled_max_runup = lot->best_move * entry.qty;
            entry.sampled_max_drawdown = std::max(0.0, -lot->worst_move * entry.qty);
        }
        ++lot;
    }
}

int OrderLink::source_index() const {
    return run_->source_index;
}

std::int64_t OrderLink::fill_bar_open(int index) const {
    const auto& opens = run_->fill_bar_opens;
    const auto found = opens.find(index);
    return found == opens.end() ? 0 : found->second;
}

NativePathPhase OrderLink::calculation_phase() const {
    return run_->phase;
}

void OrderLink::Run::calculate(double price, bool at_close) {
    here = price;
    closing = at_close;
    update_open_excursions();
    (*script)(so_far, closing);
    at_point = at_close;
}

std::optional<order_machine::Call> OrderLink::Run::close_for(pine::orders::Risk::Reason reason) {
    using Risk = pine::orders::Risk;
    if (reason == Risk::Reason::None) return {};
    return Risk::close(reason, note(Note::Limit, {}, limit_comment(reason)));
}

void OrderLink::Run::arrive(double price) {
    risk.arrive(machine.state().tick, price);
    if (risk.watching_loss() && !account.state().lots.empty())
        risk.look_loss(account.equity(price));
}

order_machine::Due OrderLink::Run::booked(const order_machine::Booked& lot,
                                         order_machine::Steps waiting) {
    // Rule 21: the lot sees earlier results and fees, never its own.
    return risk.watching_loss()
        ? account.booked(lot, waiting, [this](double equity) { risk.look_loss(equity); })
        : account.booked(lot, waiting);
}

void OrderLink::Run::traded(const order_machine::Fill& fill) {
    const auto tick = machine.state().tick;
    risk.count_fill(fill.taken.size(), tick);
    if (risk.watching_loss() && !account.state().lots.empty())
        risk.post_loss(account.equity(fill.price), fill.price, tick);
}

order_machine::Due OrderLink::Run::look(double price, order_machine::Steps waiting) {
    auto due = account.look(price, waiting);
    const bool has_position = !account.state().lots.empty();
    const double equity = account.equity(price);
    risk.mark_day(equity);
    here = machine.state().here;
    // The host receives the round later. Its trade count would miss cuts
    // just booked here. The account takes the balance at its turn.
    risk.drawdown(equity);
    due.close = close_for(risk.passed(equity, closing, has_position, due));
    return due;
}

void OrderLink::Run::send_account_close(pine::orders::Risk::Reason reason) {
    if (auto call = close_for(reason)) machine.account_close(std::move(*call));
}

bool OrderLink::Run::passed(double price) {
    finish_children();
    here = price;
    so_far.high = std::max(so_far.high, price);
    so_far.low = std::min(so_far.low, price);
    so_far.close = price;
    at_point = false;
    closing = to_close = false;
    return false;
}

void OrderLink::Run::filled(const order_machine::Fill& fill) {
    // The account has already booked this visit. Even if the next visit
    // trades at the same price, it will bring its own batch of rows.
    for (const auto& row : account.closed()) rows.push_back(row);
    const bool child = !fill.refused && !fill.opened && fill.taken.size() == 1
        && fill.general_cover && fill.call.function == pine::orders::Function::Exit;
    if (!children.empty()) {
        const auto& head = children.front();
        if (!child || fill.general_cover != head.general_cover || fill.leg != head.leg
            || fill.price != head.price || fill.side != head.side)
            finish_children();
    }
    if (fill.refused) return;
    if (!child || held.size() < 2) return book_fill(fill);

    auto left = fill.steps;
    while (left > 0 && child_rows < rows.size())
        left -= std::abs(rows[child_rows++].steps);
    if (left != 0) broken("Exit quantity disagrees with the account's closed rows");
    children.push_back(fill);
    if (child_rows == rows.size() || children.size() == held.size()) finish_children();
}

void OrderLink::Run::finish_children() {
    if (children.empty()) return;
    if (!book_children()) {
        for (const auto& child : children) book_fill(child);
    }
    children.clear();
    child_rows = 0;
}

void OrderLink::Run::book_fill(const order_machine::Fill& fill) {
    const auto before = closed;
    auto event = settle(fill);
    if (fill.opened) openings[fill.lot] = last_opening;

    const auto end = host.closed_trade_count();
    event.closed_trade_count = closed - before;
    event.first_trade_index = end - event.closed_trade_count;
    for (auto i = event.first_trade_index; i < end; ++i) {
        if (rows.empty()) broken("The trade list closed a trade the account still holds");
        host.trades_.modify(i, [this, row = rows.front()](Trade& trade) {
            trade.max_runup = row.run_up;
            trade.max_drawdown = std::abs(row.drawdown);
            // The closed percentages price this slice's moves once, at
            // the exit rate. Its share of the opening fee is already paid.
            if (!host.account_fx_identity_ && !host.account_currency_fx_timestamps_.empty()) {
                trade.sampled_max_runup = std::max(0.0,
                    row.best_move * trade.qty * settings.point_value * rate - row.entry_fee);
                trade.sampled_max_drawdown = std::max(0.0,
                    row.entry_fee - row.worst_move * trade.qty * settings.point_value * rate);
            }
        });
        rows.pop_front();
    }
    publish(std::move(event));
}

void OrderLink::Run::publish(native_order::ExecutionAppliedEvent event) {
    if (event.definition) {
        update_open_excursions();
        detail::run_consumer(host).publish_settled_execution(host, std::move(event), rate);
    }
}

std::optional<double> OrderLink::liquidation_price() const {
    return run_->account.liquidation_price();
}

ClosedLotExcursion OrderLink::excursion(std::uint64_t opening, double units, double fee) const {
    for (const auto& lot : run_->account.state().lots) {
        // The account books a whole round before the host's first fill of it.
        const auto known = run_->openings.find(lot.number);
        if (known == run_->openings.end() || known->second != opening) continue;
        return {std::max(0.0, lot.best * units - fee), std::max(0.0, fee - lot.worst * units)};
    }
    return {};
}

void OrderLink::hash_state(BrokerStateHashSink& f) const {
    hash_state_and_count_text_writes(f);
}

std::size_t OrderLink::hash_state_and_count_text_writes(BrokerStateHashSink& f) const {
    const auto& run = *run_;
    const auto& state = run.machine.state();
    f.s("pine-order-link/v1");
    f.u(run.fill_bar_opens.size());
    f.u(run.fill_bar_digest.h);

    // A call's ref and text, and each leg's text, index these vectors.
    // Keep their sizes and contents in number order, never the reverse lookups.
    const auto notes = run.note_hash.apply(f, run.notes,
        [](BrokerStateHashSink& hash, const Run::Note& note) {
            hash.i(note.kind); hash.s(note.id); hash.s(note.comment); hash.i(note.partition);
        });
    const auto texts = run.text_hash.apply(f, run.texts,
        [](BrokerStateHashSink& hash, const std::string& text) { hash.s(text); });
    f.u(run.close_numbers.size());
    for (const auto& [site, number] : run.close_numbers) {
        f.u(site.first); f.s(site.second); f.u(number);
    }

    const auto optional_price = [&](const std::optional<double>& price) {
        f.b(price.has_value());
        if (price) f.d(*price);
    };
    const auto hash_call = [&](const order_machine::Call& call) {
        f.s(call.key); f.s(call.lot_id); f.u(call.function); f.u(call.ref);
        f.i(static_cast<int>(call.from)); f.i(call.group.kind); f.s(call.group.name);
        f.u(call.text); optional_price(call.highest);
    };
    const auto hash_legs = [&](const std::vector<order_machine::Leg>& legs) {
        f.u(legs.size());
        for (const auto& leg : legs) {
            f.i(leg.kind); f.d(leg.level); f.b(leg.from_opening); f.d(leg.offset); f.u(leg.text);
        }
    };

    f.u(state.orders.size());
    for (const auto& order : state.orders) {
        hash_call(order.call);
        f.i(static_cast<int>(order.side)); f.i(order.steps);
        f.i(order.price.kind); f.d(order.price.level); f.d(order.price.limit);
        f.b(order.close.has_value());
        if (order.close) f.s(order.close->id);
        f.u(order.place); f.b(order.armed); f.b(order.margin);
        // Merely asking for a receipt, including an invalid edit, adds no bytes.
        const auto* receipt = order.receipt<PineCancellationReceipt>();
        if (receipt && !receipt->empty()) {
            f.s("order-cancellation/v1");
            detail::hash_cancellation(f, *receipt);
        }
    }

    // A call can wait for a future lot. On an existing lot each price
    // has its own place and remaining quantity.
    f.u(state.cover.size());
    for (const auto& cover : state.cover) {
        hash_call(cover.call);
        f.s(cover.scope.id);
        const auto& wish = cover.wish;
        f.i(static_cast<int>(wish.kind()));
        if (wish.kind() == QuantityIntent::Kind::Units) f.d(wish.units());
        if (wish.kind() == QuantityIntent::Kind::Fraction) {
            f.d(wish.numerator()); f.d(wish.denominator());
        }
        hash_legs(cover.legs);
        f.b(cover.waiting);
    }
    f.u(state.lots.size());
    for (const auto& lot : state.lots) {
        f.u(lot.number); f.s(lot.id); f.u(lot.ref);
        f.i(lot.steps); f.i(lot.size); f.d(lot.opened_at);
        f.u(lot.done.size());
        for (const auto& id : lot.done) f.s(id);
        f.u(lot.exits.size());
        for (const auto& exit : lot.exits) {
            f.u(exit.number); hash_call(exit.call); f.i(exit.plan); f.i(exit.made);
            f.s(exit.scope.id);
            hash_legs(exit.legs);
            f.u(exit.work.size());
            for (const auto& work : exit.work) {
                f.i(work.kind); optional_price(work.level);
                f.u(work.leg); f.u(work.place); f.i(work.steps);
            }
            const auto& trail = exit.trail;
            optional_price(trail.price); optional_price(trail.distance);
            f.d(trail.start); f.d(trail.offset); optional_price(trail.best); f.u(trail.place);
            f.b(exit.asleep);
        }
    }
    f.u(state.book.size());
    for (const auto& lot : state.book) {
        f.s(lot.id); f.i(lot.steps); f.u(lot.lot);
    }
    f.u(state.seen.size());
    for (const auto& id : state.seen) f.s(id);
    f.u(state.tail); f.d(state.here);
    if (run.risk.limits.loss_per_day.active()) {
        f.s("daily-loss");
        optional_price(run.risk.day_equity());
        const auto& breach = run.risk.breach();
        f.b(breach.has_value());
        if (breach) {
            f.d(breach->price); f.u(breach->tick); f.u(breach->booking);
            f.u(state.tick); f.u(run.risk.fills());
        }
        f.b(run.risk.watching_loss());
        f.i(static_cast<int>(run.risk.pending_balance()));
    }
    if (run.risk.limits.fills_per_day > 0) {
        f.s("daily-fills");
        f.u(run.risk.fills());
        f.b(run.risk.fills_reached());
    }
    if (run.risk.limits.losing_days != pine::orders::infinity) {
        f.s("losing-days");
        f.d(run.risk.previous_close());
        f.u(run.risk.losing_days());
        f.d(run.risk.limits.losing_days);
    }
    return notes + texts;
}

void OrderLink::end() {
    const auto& run = *run_;
    const auto closed = host_.closed_trade_count();
    const auto& open = host_.pyramid_entries_;
    const auto& lots = run.account.state().lots;
    std::size_t unknown = closed > run.closed ? closed - run.closed : 0;
    for (std::size_t i = 0; i < open.size(); ++i) {
        const bool ours = i < lots.size() &&
            run.openings.at(lots[i].number) == open[i].entry_incarnation &&
            open[i].qty == order_action::step_units(std::abs(lots[i].steps), run.market.step);
        unknown += !ours;
    }
    if (unknown || closed != run.closed || open.size() != lots.size())
        broken("fills not from the machine: " + std::to_string(unknown) + " of " +
               std::to_string(closed + open.size()));
}

} // namespace pineforge::source
