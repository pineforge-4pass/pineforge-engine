#include "order_link_run.hpp"
#include "pine_host_reads.hpp"
#include "../engine_internal.hpp"
#include "../order_account_turn.hpp"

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

std::size_t rank_id(const std::string& id, std::size_t count, std::size_t younger) {
    std::uint32_t hash = 0;
    for (unsigned char c : id) hash = 31U * hash + c;
    const auto slot = (hash ^ (hash >> 16)) & (order_machine::State::places_for(count) - 1);
    return slot * count + younger;
}

order_machine::Terms::Fee fee_kind(int type) {
    using Kind = order_machine::Terms::Fee;
    switch (static_cast<CommissionType>(type)) {
    case CommissionType::CASH_PER_ORDER: return Kind::PerOrder;
    case CommissionType::CASH_PER_CONTRACT: return Kind::PerUnit;
    default: return Kind::Percent;
    }
}

pine::orders::Settings order_settings(const PineStrategyHost& host, const PineStrategyConfig& declaration,
                                      const order_machine::Market& market, double point_value,
                                      pine::orders::QuantityStep step) {
    using namespace pine::orders;
    const auto config = host.order_configuration(declaration);
    Settings settings{step, market.tick, point_value};
    settings.entries = std::max(1, config.pyramiding);
    settings.margin_long = config.margin_long;
    settings.margin_short = config.margin_short;
    settings.declare_size(size_kind(config.default_qty_type), config.default_qty_value,
                          fee_kind(config.commission_type), config.commission_value);
    settings.slippage = config.slippage;
    settings.close_by_id = config.close_entries_rule_any;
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

// The position the book shows at a call, as a side and a cycle. The book
// starts each calculation at the held lots, and every market call plays into
// it in call order. A position is numbered as the engine
// numbers it, a new one at every open from flat and at every turn
// (src/engine_orders.cpp:304). While a held lot is still in the book, no play
// has left the held position. Otherwise the book has opened at least one
// position, counted along the calculation's market orders from the held lots.
std::pair<std::int32_t, std::int64_t> book_position(const order_machine::Machine& machine,
                                                    std::int64_t held_cycle,
                                                    std::int64_t next_cycle) {
    const order_machine::Steps shown = machine.projected();
    if (!shown) return {static_cast<std::int32_t>(PositionSide::FLAT), 0};
    const auto side =
        static_cast<std::int32_t>(shown > 0 ? PositionSide::LONG : PositionSide::SHORT);
    for (const auto& lot : machine.book())
        if (lot.lot) return {side, held_cycle};
    order_machine::Steps position = machine.held();
    std::int64_t openings = 0;
    for (const auto& order : machine.orders()) {
        if (order.margin || order.price.kind != order_machine::Price::Market) continue;
        const order_machine::Steps before = position;
        position += order.change();
        if (position && (!before || (before > 0) != (position > 0))) ++openings;
    }
    return {side, next_cycle + std::max<std::int64_t>(openings, 1) - 1};
}

} // namespace

// The host builds its link before its declaration.
// Its base already owns the symbol. Use the declaration defaults until begin().
OrderLink::OrderLink(PineStrategyHost& host)
    : host_(host), run_(std::make_unique<Run>(host, PineStrategyConfig{})) {}
OrderLink::~OrderLink() { host_.unbind_trade_account(run_->account); }

void OrderLink::begin() {
    run_ = std::make_unique<Run>(host_, host_.config_);
    host_.bind_trade_account(run_->account);
}

OrderLink::Snapshot OrderLink::snapshot() const {
    const auto& run = *run_;
    if (started() || run.script) broken("Order link snapshot requires a completed bar");
    return {
        run.machine.snapshot(), run.account.state(), run.walk.kept(), run.settings, run.risk,
        run.margin_decision, run.issued_margin,
        run.machine.accepted_orders, run.pending_children,
        run.borrowed.snapshot(*run.notes.records.pool()), run.notes.records, run.note_numbers,
        run.text_numbers,
        run.fill_bar_opens.snapshot(host_.report_scratch_directory(), host_.scratch_io_policy_for_run()),
        run.fill_bar_digest, run.exit_intent_digest,
        run.bar, run.so_far, run.rate,
        run.entry_lots,
        run.openings,
        run.last_opening, run.closed,
        host_.pyramid_entries_, host_.position_side_, host_.position_entry_price_, host_.position_qty_,
        host_.position_entry_time_, host_.position_cycle_seq_,
        host_.next_position_cycle_seq_, host_.position_entry_count_, host_.position_open_bar_,
        host_.trades_, host_.closed_profit_sums(),
        host_.win_trades_count_, host_.loss_trades_count_, host_.eventrades_count_,
        host_.equity_extremes(), host_.curve_marks(), host_.min_equity_, host_.max_equity_,
        host_.max_contracts_held_all_, host_.max_contracts_held_long_, host_.max_contracts_held_short_,
        host_.broker_fill_event_seq_, host_.source_callback_count_,
        host_.current_bar_, host_.bar_index_, host_.source_bar_index_
    };
}

void OrderLink::Run::restore(Snapshot& saved) {
    checked_position = pine::orders::none;
    machine.restore(std::move(saved.desk));
    account.restore(std::move(saved.account));
    account.rate(saved.rate);
    walk.restore(saved.walk);
    settings = saved.settings;
    risk = saved.risk;
    margin_decision = saved.margin_decision;
    issued_margin = saved.issued_margin;
    // Retained definitions name offsets in the saved order pool. The next
    // publication and its short-lived tables must use that same backing.
    order_pool = saved.pending_children.items.pool();
    note_pool = saved.notes.pool();
    opening_starts = memlink_a::Activations(order_pool);
    machine.accepted_orders = std::move(saved.accepted_orders);
    pending_children = std::move(saved.pending_children);
    borrowed.restore(*note_pool, saved.borrowed);
    notes.records = std::move(saved.notes);
    note_numbers = std::move(saved.note_numbers);
    text_numbers = std::move(saved.text_numbers);
    fill_bar_opens = std::move(saved.fill_bar_opens);
    fill_bar_digest = saved.fill_bar_digest;
    exit_intent_digest = saved.exit_intent_digest;
    bar = saved.bar;
    so_far = saved.so_far;
    rate = saved.rate;
    entry_lots = std::move(saved.entry_lots);
    openings = std::move(saved.openings);
    last_opening = saved.last_opening;
    closed = saved.closed;
}

void OrderLink::restore(Snapshot saved) {
    if (started() || run_->script) broken("Order link restore requires a bar boundary");
    // Build it on the receiving host: the desk's money and the walk's host must point at this Run.
    auto next = std::make_unique<Run>(host_, host_.config_);
    next->restore(saved);
    host_.trades_ = std::move(saved.trades);
    host_.pyramid_entries_ = std::move(saved.entries);
    host_.open_entry_fee_total_ = host_.open_entry_fees(host_.pyramid_entries_);
    host_.position_side_ = saved.side;
    host_.position_entry_price_ = saved.entry_price;
    host_.position_qty_ = saved.qty;
    host_.position_entry_time_ = saved.entry_time;
    host_.position_cycle_seq_ = saved.cycle;
    host_.next_position_cycle_seq_ = saved.next_cycle;
    host_.position_entry_count_ = saved.entry_count;
    host_.position_open_bar_ = saved.open_bar;
    host_.set_closed_profit_sums(saved.profit);
    host_.win_trades_count_ = saved.wins;
    host_.loss_trades_count_ = saved.losses;
    host_.eventrades_count_ = saved.even;
    host_.keep_extremes(saved.extremes);
    host_.set_curve_marks(saved.curve_marks);
    host_.min_equity_ = saved.min_equity;
    host_.max_equity_ = saved.max_equity;
    host_.max_contracts_held_all_ = saved.max_contracts;
    host_.max_contracts_held_long_ = saved.max_long;
    host_.max_contracts_held_short_ = saved.max_short;
    host_.broker_fill_event_seq_ = saved.fills;
    host_.source_callback_count_ = saved.callbacks;
    host_.current_bar_ = saved.current_bar;
    host_.bar_index_ = saved.bar_index;
    host_.source_bar_index_ = saved.source_bar_index;
    run_ = std::move(next);
    host_.bind_trade_account(run_->account);
}

const pine::orders::Settings& OrderLink::sizing_settings() const {
    return run_->settings;
}

pine::orders::Settings OrderLink::Run::call_settings(const PineStrategyConfig& config) const noexcept {
    // A live percentage requests a reserve at the run's percentage rate.
    // Cash charges instead enter the sizing calculation at their live value.
    auto live = config;
    if (fee_kind(live.commission_type) == order_machine::Terms::Percent && live.commission_value > 0)
        live.commission_value = terms.fee_kind == order_machine::Terms::Percent ? terms.fee : 0;
    auto next = order_settings(host, live, market, settings.point_value, settings.step);
    next.longs = settings.longs;
    next.shorts = settings.shorts;
    next.most_units = settings.most_units;
    next.close_by_id = settings.close_by_id;
    return next;
}

void OrderLink::Run::configure_calls(const PineStrategyConfig& config) noexcept {
    configured = true;
    settings = call_settings(config);
    // A margin call divides by the percent itself, everything else uses its share.
    terms.declare_margins(settings.margin_long, settings.margin_short, 100);
    market.slippage = settings.slippage * market.tick;
    machine.set_slippage(market.slippage);
    account.set_slippage(market.slippage);
    walk.set_after_fills(config.calc_on_order_fills);
    if (!config.calc_on_every_history_tick) walk.end_every_point();
}

OrderLink::Run::Run(PineStrategyHost& owner, const PineStrategyConfig& config)
    : Run(owner, config, [&] {
        const auto grid = owner.symbol_grid(owner.syminfo_.mintick, owner.qty_step_);
        // An explicit empty grid requests raw native prices. A chart without
        // a resolved tick has no declaration; let the machine validate it.
        return Pricing{{grid.step, grid.tick, config.slippage * grid.tick,
                        config.backtest_fill_limits_assumption * grid.tick, grid.prices.unit},
                       grid.prices.grid(grid.tick).active() ? std::optional{grid.prices} : std::nullopt};
    }()) {}

OrderLink::Run::Run(PineStrategyHost& owner, const PineStrategyConfig& config, Pricing pricing)
    : host(owner),
      windows(detail::run_consumer(owner).link_windows()),
      market(pricing.market),
      settings(order_settings(host, config, market, host.syminfo_.pointvalue,
                              host.qty_step_ == 0 ? order_action::SizeStep{} : market.step)),
      terms(order_machine::Terms{config.initial_capital, settings.point_value, 1, 1,
                                 fee_kind(config.commission_type), config.commission_value,
                                 !settings.close_by_id}.open_free_side(free_side_opens(host.syminfo_, market))
                .declare_margins(settings.margin_long, settings.margin_short, 100)),
      account(market, terms),
      // A stopped call keeps its claim without an order.
      // Every look at its lot asks again.
      machine(order_pool, market, rank_id, this, [this] { return risk.call_steps(); }, pricing.declared),
      walk(machine, {config.calc_on_order_fills, config.calc_on_every_history_tick,
                     config.process_orders_on_close}, *this),
      risk(terms.capital),
      fill_bar_opens(host.trade_cache_policy_for_run().fill_bar_pages, host.report_scratch_directory(),
                     host.scratch_io_policy_for_run()),
      openings(window(host.trade_cache_policy_for_run().opening_pages.capacity_bytes,
                      ::pineforge::detail::Store::opening)) {
    if (const auto& memory = ::pineforge::detail::StoreMemory::current(); memory && memory->limited())
        machine.set_desk_cache_policy({memory->limit(::pineforge::detail::Store::desk)});
    machine.set_order_cache_policy(host.cache_policy_for_run(), host.report_scratch_directory(),
                                   host.scratch_io_policy_for_run());
    // The call names the position the book shows at it: the held lots after
    // the plays of the calculation's earlier calls. A
    // callback names its own input bar.
    machine.call_origin = [this](pine::orders::Sender sender, double own, double sizing_price) {
        const auto* point = detail::callback_point(host);
        const auto basis = moment();
        const auto shown = book_position(machine, host.position_cycle_seq_,
                                         host.next_position_cycle_seq_);
        pine::orders::CallOrigin origin{
            point ? point->decision.coordinate.input_interval_index : bar.index,
            shown.first, shown.second, basis.equity, basis.price};
        origin.sizing_price = std::isnan(sizing_price) ? basis.price : sizing_price;
        origin.rate = basis.rate;
        const auto note = notes.records[sender.ref];
        if (note.kind == Note::Entry || note.kind == Note::Order) {
            origin.requested_units = own;
            if (note.partition != PF_FILL_QTY_PARTITION_EXPLICIT
                && settings.size_kind != pine::orders::SizeKind::Units)
                origin.frozen_units = own;
            // Earlier closes have spent part of the book. Projected openings
            // stand behind the held lots and carry nothing into this call.
            const auto& book = machine.book();
            auto carried = book.total_steps();
            for (auto i = book.size(); i-- > 0;) {
                const auto last = book[i];
                if (last.lot) break;
                carried -= last.steps;
            }
            origin.carry = order_action::step_units(std::abs(carried), market.step);
            origin.calculation = machine.calculation;
        } else {
            origin.carry = order_action::step_units(std::abs(machine.held()), market.step);
        }
        return origin;
    };
    // The cap on unfilled orders is the host's run spec value; a host
    // without a spec keeps the machine's default.
    if (const NativeRunSpec* spec = host.native_state().spec) {
        machine.set_max_unfilled_orders(spec->max_unfilled_orders);
    }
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
    const bool new_day = !run.risk.day_equity() || run.bar.day != stamp.day;
    if (new_day) {
        // Preserve the booked step count when queuing the overnight close.
        if (run.risk.day_equity() && run.risk.end_day(run.account.equity(run.so_far.close))
            && run.machine.held()) {
            auto call = run.close_for(pine::orders::Risk::Reason::LosingDays);
            run.machine.offset_holding(*call);
        }
        run.risk.new_day();
    }
    run.bar = stamp;
    run.source_time_ms = stamp.time_ms;
    run.source_index = 0;
    run.so_far = {open, open, open, open};
    const auto at = detail::run_consumer(host_).active_fx_time(stamp.time_ms);
    run.rate = host_.account_currency_fx_at(at);
    run.account.rate(run.rate);
}

void OrderLink::open(double price, const Calculate& calculate) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.source_time_ms = run.bar.time_ms;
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

void PineStrategyHost::finish_stream_prices(const Bar& bar) {
    if (!link_.started()) return;
    auto& run = *link_.run_;
    const auto& previous = run.so_far;
    run.walk.prices({previous.close, previous.high, previous.low},
                    {bar.close, bar.high, bar.low});
    run.so_far = {bar.open, bar.high, bar.low, bar.close};
}

void OrderLink::close_bar(double price, const Calculate& calculate) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.destination = price;
    run.walk.close(price);
    finish_bar();
}

void OrderLink::jump_to_close(double price, const Calculate& calculate) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.at_point = true;
    run.phase = NativePathPhase::Close;
    run.walk.jump_to_close(price);
    finish_bar();
}

const Bar* OrderLink::first_source_bar(const NativeDecisionContext& context, const Bar* fallback) const {
    // At the chart callback the driver names the last source row.
    const Bar* last = host_.scheduler_.lower_path_bar_at(host_, context);
    return last ? last - context.sub_index : fallback;
}

void OrderLink::walk_piece(const Bar& piece, std::size_t index, const Calculate& calculate) {
    const bool high_first = detail::run_consumer(host_).path_high_first(piece);
    {
        auto& run = *run_;
        Run::ScriptScope script(run, calculate);
        run.at_point = true;
        run.phase = NativePathPhase::Open;
        run.walk.jump(piece.open, high_first ? NativePathPhase::High : NativePathPhase::Low);
        run.destination = high_first ? piece.high : piece.low;
        run.walk.move_after_reply(run.destination);
    }
    // Equal prices still have distinct destinations on the walk.
    move(high_first ? piece.low : piece.high, calculate,
         high_first ? NativePathPhase::Low : NativePathPhase::High);
    if (index + 1 < run_->bar.piece_count)
        move(piece.close, calculate, NativePathPhase::Close);
}

std::optional<double> OrderLink::Run::quiet_piece(const Bar& piece, bool high_first) {
    if (closing || !children.empty() || !pending_children.empty()) return {};
    const order_machine::Machine::Prints prices{piece.open, high_first ? piece.high : piece.low,
                                              high_first ? piece.low : piece.high, piece.close};
    order_machine::Machine::Prints marks;
    order_machine::Account::Values values;
    const bool position = !account.state().lots.empty();
    const double last = account.state().last;
    if (!walk.quiet_prices(prices, marks) || !account.values(marks, values)
        || !risk.quiet(values, position, last)) return {};

    // Keep the operands in path order. A peak must precede the low it
    // measures, and equal prices still give four distinct visits.
    for (std::size_t i = 0; i < prices.size(); ++i) {
        const auto& value = values[i];
        account.keep(value);
        if (position) {
            const auto& b = value.balance;
            host.observe_equity(b.settled, b.outstanding, b.open);
        }
        so_far.high = std::max(so_far.high, prices[i]);
        so_far.low = std::min(so_far.low, prices[i]);
    }
    walk.pass_prices(piece.close);
    here = so_far.close = destination = piece.close;
    at_point = false;
    phase = NativePathPhase::Close;
    return marks.back();
}

void OrderLink::bar(const ChartBar& bar, const Calculate& calculate) {
    const auto& driver = detail::run_consumer(host_);
    const auto* point = driver.current_point();
    const Bar* first = point ? first_source_bar(point->decision, nullptr) : nullptr;
    // The feed contains only owned pieces. The chart supplies its own
    // boundary prices, independent of when the script calculates.
    const auto count = first ? static_cast<std::size_t>(point->decision.sub_index) + 1
                             : bar.pieces.size();
    const auto piece_at = [&](std::size_t i) -> Bar {
        if (first) return first[i];
        const auto& part = bar.pieces[i];
        return {part.open, part.high, part.low, part.close, 0.0, bar.time_ms};
    };
    // A smaller bar can straddle two charts. The running range ends
    // with the chart's own prices, not the union of the smaller bars.
    const auto whole_bar = [&](const Piece& so_far, bool closing) {
        calculate(closing ? Piece{bar.open, bar.high, bar.low, bar.close} : so_far, closing);
    };
    const Calculate at_close = whole_bar;

    const double last_rate = run_->rate;
    const bool same_day = run_->risk.day_equity() && run_->bar.day == bar.day;
    start(bar.open, {bar.time_ms, bar.index, bar.day, count});
    const bool band = driver.quiet_point_match() && std::isfinite(run_->rate);
    // The first look settles the day's equity, and the rate stays for
    // the whole chart bar: only the first piece has to ask for both.
    const bool steady = same_day && run_->rate == last_rate;
    // Compare the prints before rounding. A separate chart open takes
    // waiting orders, then the first piece opens with what the look
    // and the calculation at the chart open sent.
    if (bar.open != piece_at(0).open) open(bar.open, calculate);
    std::optional<double> quiet;
    for (std::size_t i = 0; i < count; ++i) {
        const Bar piece = piece_at(i);
        run_->source_time_ms = piece.timestamp;
        run_->source_index = first ? static_cast<int>(i) : 0;
        quiet = {};
        if (band && (i || steady)) quiet = run_->quiet_piece(piece, driver.path_high_first(piece));
        if (!quiet) walk_piece(piece, i, calculate);
    }
    const double last = piece_at(count - 1).close;
    if (quiet) {
        if (last != bar.close) return jump_to_close(bar.close, at_close);
        Run::ScriptScope script(*run_, at_close);
        run_->walk.closing_print(last, quiet);
        return finish_bar();
    }
    if (last == bar.close) return close_bar(last, at_close);
    // Only the every-tick schedule calculates at a distinct smaller close
    // before the chart close. The jump gets no second round here.
    if (host_.config_.calc_on_every_history_tick) {
        move(last, calculate, NativePathPhase::Close);
    } else {
        run_->destination = last;
        run_->walk.pause_before_jump(last);
    }
    jump_to_close(bar.close, at_close);
}

void OrderLink::finish_bar() {
    auto& run = *run_;
    const double actual = host_.signed_position_size();
    // A booking clears the last match. Between bookings only the host
    // can change its side of the comparison.
    if (actual != run.checked_position) {
        const double expected = order_machine::book_units(run.machine.held(), run.market.step);
        // Rule 18: summing the lots and converting their total can differ by ulps.
        if (order_action::quantity_count(actual) != order_action::quantity_count(expected)) {
            std::ostringstream message;
            message << std::setprecision(std::numeric_limits<double>::max_digits10)
                    << "position mismatch: host " << actual << ", order machine " << expected;
            broken(message.str());
        }
        run.checked_position = actual;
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
    // So a lot stands no nearer to the front of the list than in the account.
    const auto& lots = account.state().lots;
    const auto listed = std::min(entry_lots.size(), host.pyramid_entries_.size());
    // The entries hold money at the rate of the reading.
    auto next = std::exchange(read_rate, rate) == rate ? account.unread() : 0;
    for (auto i = next; i < listed && next < lots.size(); ++i) {
        count_work(&order_action::TradeWork::listed);
        const auto& lot = lots[next];
        if (lot.number != entry_lots[i].ticket) continue;
        auto& entry = host.pyramid_entries_[i];
        // The host stores points times units, without any fee.
        // Units below zero gain where a unit loses.
        const double units = entry.qty / (settings.point_value * rate);
        entry.max_runup = units < 0 ? std::max(0.0, lot.worst * units) : lot.best * units;
        entry.max_drawdown = std::max(0.0, -(units < 0 ? lot.best : lot.worst) * units);
        entry.sampled_max_runup = lot.run_up_percent;
        entry.sampled_max_drawdown = lot.drawdown_percent;
        ++next;
    }
    account.read_to(next);
}

const order_machine::Account::Lot* OrderLink::Run::account_lot(std::size_t index) const {
    const auto& lots = account.state().lots;
    for (auto i = std::min(index + 1, lots.size()); i-- > 0;)
        if (lots[i].number == entry_lots[index].ticket) return &lots[i];
    return nullptr;
}

int OrderLink::source_index() const {
    return run_->source_index;
}

std::int64_t OrderLink::fill_bar_open(int index) const {
    return run_->fill_bar_opens.find(index).value_or(0);
}

NativePathPhase OrderLink::calculation_phase() const {
    return run_->phase;
}

void OrderLink::Run::calculate(double price, bool at_close) {
    machine.retire([this](order_machine::Ticket ticket) {
        const auto opening = openings.find(ticket);
        return opening && opening->place;
    });
    here = price;
    closing = at_close;
    update_open_excursions();
    const auto previous = machine.state().tail;
    {
        struct Calculation {
            std::uint64_t& current;
            ~Calculation() { current = 0; }
        } scope{machine.calculation};
        machine.calculation = host.source_callback_count_ + 1;
        (*script)(so_far, closing);
    }
    // Cancellation can remove a waiting pair without issuing a ticket.
    if (machine.state().tail != previous || !pending_children.empty()) publish_orders(previous);
    at_point = at_close;
}

std::optional<pine::orders::Call> OrderLink::Run::close_for(pine::orders::Risk::Reason reason) {
    if (reason == RiskReason::None) return {};
    auto call = pine::orders::Risk::close(reason, 0);
    call.lot_id = limit_comment(reason); // A lot this close opens answers to the name it shows.
    call.ref = note(Note::Limit, {}, call.lot_id, PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT, reason);
    return call;
}

order_machine::Due OrderLink::Run::booked(const order_machine::Booked& lot,
                                         order_machine::Steps waiting) {
    checked_position = pine::orders::none;
    const auto before_lot = [this](double equity) {
        if (risk.watching_loss()) risk.look_loss(equity);
        const auto held = order_machine::AccountTurn::position(account);
        if (!held || !terms.maintenance(held)) return;
        const double required = terms.required(held, market.step, account.state().last, rate);
        if (order_action::margin_shortfall(required, equity) > 0)
            margin_decision = {equity, required};
    };
    // The host receives the whole round later, in settlement order.
    auto due = account.booked(lot, waiting, before_lot,
        [this](order_machine::Account::Balance balance) {
            host.observe_lot(balance.settled, balance.outstanding, balance.open);
        },
        [this](const order_machine::Account::Closed& cut) { rows.push_back(cut); });
    // A new lot is the last one its fill books, and its exits are made next. If
    // the fill has ended units, a drawdown it has reached gives them no order.
    if (lot.opened)
        risk.look_drawdown(lot.units() != lot.whole, account.equity(account.state().last));
    return due;
}

void OrderLink::Run::traded(const order_machine::Fill& fill) {
    // A later fill in this round can give a new leg another turn before delivery.
    const auto* journal = detail::run_consumer(host).settlement_journal();
    if (!fill.arms.empty() && journal) {
        const native_order::RequestHandle parent{journal->identity(), machine.incarnation(fill.place)};
        for (const auto& arm : fill.arms) {
            machine.accepted_orders.set(child_order(parent, fill.side == order_machine::Side::Buy,
                arm.cover, arm.index, arm.leg, arm.level, arm.place));
        }
    }
    // The new lot of a turn has asked for the drawdown already. The count comes behind its exits.
    risk.count_fill(fill.opened ? 0 : fill.taken.size(), account.equity(account.state().last));
}

order_machine::Due OrderLink::Run::look(double price, order_machine::Steps waiting) {
    const bool new_price = price != account.state().last; // Ask before the account takes it.
    auto [due, balance, equity] = order_machine::AccountTurn::balance(account, price, waiting);
    if (due.sent)
        margin_decision = {equity, terms.required(order_machine::AccountTurn::position(account),
                                                 market.step, account.state().last, rate)};
    const bool has_position = !account.state().lots.empty();
    if (has_position)
        host.observe_equity(balance.settled, balance.outstanding, balance.open);
    // The account has one price: that of its last look, or the booked price of
    // a fill since then. The daily loss is asked each time this price changes
    // while units are held, at the day's first look, and after every single lot
    // of a fill. The look after a fill doesn't see the result and fee of its
    // last lot yet. The margin call looks at every halt and after every lot.
    if (new_price && has_position)
        risk.look_loss(equity);
    risk.mark_day(equity);
    here = machine.state().here;
    // A fill that took units has tested the drawdown itself, without the fees of
    // later fills. A limit reached since the last look sends its one order here,
    // for all that is held now. A later fill doesn't change its size.
    if (auto call = close_for(risk.passed(equity, has_position, due, machine)))
        due.close = machine.balance_close(*call);
    return std::move(due);
}

bool OrderLink::Run::passed(double price) {
    finish_children();
    here = price;
    so_far.high = std::max(so_far.high, price);
    so_far.low = std::min(so_far.low, price);
    so_far.close = price;
    at_point = false;
    closing = false;
    return false;
}

void OrderLink::Run::filled(const order_machine::Fill& fill) {
    // Delivery retires the map from a requeued turn to its original parent.
    const auto parent = machine.incarnation(fill.place);
    deliver(fill, machine.sender(fill));
    // A terminal match also ends any pending legs that did not win a price.
    pending_children.erase_parent(parent);
}

void OrderLink::Run::deliver(const order_machine::Fill& fill, pine::orders::Sender sender) {
    // "FIFO reports the oldest lots closed first. ANY lists the lots
    // actually closed, in fill order."
    // Run::booked streams cuts straight into rows. A booking made on the
    // account itself uses its spool instead. Drain those cuts once, before
    // grouping children or settling the fill against the trade list.
    for (const auto& cut : account.closed()) rows.push_back(cut);
    const bool child = !fill.refused && !fill.opened && fill.taken.size() == 1
        && fill.general_cover && sender.function == pine::orders::Function::Exit;
    if (!children.empty()) {
        const auto& head = children.front();
        if (!child || fill.general_cover != head.general_cover || fill.leg != head.leg
            || fill.price != head.price || fill.side != head.side)
            finish_children();
    }
    if (fill.refused) {
        const auto match = settle(fill, sender);
        auto& consumer = detail::run_consumer(host);
        if (consumer.running() && match.definition) consumer.publish_refused_match(host, match);
        return;
    }
    if (!child || entry_lots.size() < 2) return book_fill(fill, sender);

    const auto known = child_rows;
    auto left = fill.steps;
    while (left > 0 && child_rows < rows.size())
        left -= rows[child_rows++].units();
    if (left != 0) {
        // Beside a lot below zero the list can have less to end than this
        // exit's own lot. Then the exit is no part of a group.
        child_rows = known;
        finish_children();
        return book_fill(fill, sender);
    }
    children.push_back({fill, sender});
    if (child_rows == rows.size() || children.size() == entry_lots.size()) finish_children();
}

void OrderLink::Run::finish_children() {
    if (children.empty()) return;
    if (!book_children()) {
        for (const auto& child : children) book_fill(child, child.label);
    }
    children.clear();
    child_rows = 0;
}

void OrderLink::Run::book_fill(const order_machine::Fill& fill, pine::orders::Sender sender) {
    const auto before = closed;
    auto event = settle(fill, sender);

    const auto end = host.closed_trade_count();
    event.closed_trade_count = closed - before;
    event.first_trade_index = end - event.closed_trade_count;
    for (auto i = event.first_trade_index; i < end; ++i) {
        if (rows.empty()) broken("The trade list closed a trade the account still holds");
        rows.pop_front();
    }
    publish(std::move(event), fill);
}

void OrderLink::Run::publish(native_order::ExecutionAppliedEvent event, const order_machine::Fill& fill) {
    // Once the input has ended the report lists the open lots. A fill
    // changes those lots, so take the list again before anyone reads it.
    if (host.scheduler_.at_or_after_source_end()) host.record_applied_range_end();
    if (event.definition) {
        update_open_excursions();
        auto& consumer = detail::run_consumer(host);
        std::optional<native_order::MarginCallEvent> call;
        if (fill.margin)
            call = native_order::MarginCallEvent{fill.terms.lot_id, event.cursor.point.open_ms,
                event.filled_working, fill.price, issued_margin.equity, issued_margin.required, fill.place};
        const auto parent = event.handle().incarnation;
        consumer.publish_settled_execution(host, std::move(event), rate, fill.arms.size(),
            [&](std::size_t i) {
                const auto& arm = fill.arms[i];
                const auto waiting = pending_children.find({parent, arm.cover, arm.index});
                auto child = machine.accepted_orders.child(waiting ? waiting->ticket : arm.place,
                    [&](const auto& row) { return row.definition(arm.id, texts.at(row.text)); });
                if (!child) broken("Missing opening leg");
                return child;
            }, call, [this](const auto& applied, const auto& context) {
                host.record_settlement(applied, context);
            }, [&](std::size_t i) {
                const auto& arm = fill.arms[i];
                const auto waiting = pending_children.find({parent, arm.cover, arm.index});
                return waiting ? waiting->birth : native_order::Birth{};
            });
        opening_starts.deliver(fill.lot, [&](auto start) {
            consumer.publish_activation(host, std::move(start));
        });
    }
}

std::optional<double> OrderLink::liquidation_price() const {
    return run_->account.liquidation_price();
}

std::optional<double> OrderLink::liquidation_tick() const {
    return run_->account.liquidation_tick();
}

ClosedLotExcursion OrderLink::excursion(std::uint64_t opening, double units, double) const {
    // A report asks for the open lots in their order. Look on from the last one.
    const auto& rows = run_->entry_lots;
    auto& next = run_->next_excursion;
    for (std::size_t tried = 0; tried < rows.size(); ++tried) {
        count_work(&order_action::TradeWork::listed);
        if (next >= rows.size()) next = 0;
        const auto index = next++;
        if (rows[index].opening != opening) continue;
        // The account books a whole round before the host's first fill of it.
        const auto* lot = run_->account_lot(index);
        if (!lot) break;
        const double per_unit = lot->entry_fee(1);
        return {lot->run_up(units, per_unit), std::abs(lot->drawdown(units, per_unit))};
    }
    return {};
}

void OrderLink::hash_state(BrokerStateHashSink& f) const {
    hash_state_and_count_text_writes(f);
}

std::size_t OrderLink::hash_state_and_count_text_writes(BrokerStateHashSink& f) const {
    const auto& run = *run_;
    const auto& state = run.machine.state();
    f.s("pine-order-link/v3");
    if (const auto direct = host_.direct_trade_count()) {
        f.s("direct-trades");
        f.u(direct);
    }
    f.u(run.fill_bar_opens.size());
    f.u(run.fill_bar_digest.h);
    if (run.exit_intent_digest.h != BrokerStateHashSink{}.h) f.u(run.exit_intent_digest.h);
    // The unfilled order cap folds only off its default.
    if (run.machine.max_unfilled_orders() != order_machine::kDefaultMaxUnfilledOrders) {
        f.s("max-unfilled-orders/v1");
        f.u(run.machine.max_unfilled_orders());
    }
    if (!run.pending_children.empty()) {
        f.s("pending-children/v1");
        f.u(run.pending_children.items.size());
        for (const auto& [key, child] : run.pending_children.items) {
            f.u(key.parent); f.u(key.cover); f.u(key.leg);
            f.u(child.ticket); f.u(child.birth.acceptance_ordinal);
            f.i(child.birth.decision_time_lower_bound);
            f.u(child.place);
        }
    }

    // A call's ref and text, and each leg's text, index these sequences.
    // Keep their sizes and contents in number order, never the reverse lookups.
    const auto notes = run.note_hash.apply(f, run.notes,
        [](BrokerStateHashSink& hash, const Run::Note& note) {
            hash.i(note.kind); hash.s(note.id); hash.s(note.comment); hash.i(note.partition);
            if (note.request.kind() == QuantityIntent::Kind::Units) hash.d(note.request.units());
        });
    const auto texts = run.text_hash.apply(f, run.texts,
        [](BrokerStateHashSink& hash, std::string_view text) { hash.s(text); });
    run.borrowed.release_pages();

    const auto optional_price = [&](const std::optional<double>& price) {
        f.b(price.has_value());
        if (price) f.d(*price);
    };
    const auto hash_call = [&](const auto& item) {
        const auto& terms = item.terms;
        const auto& call = run.machine.placement(item);
        const auto& sender = call.sender;
        f.s(terms.key); f.s(terms.lot_id); f.u(sender.function); f.u(sender.ref);
        f.i(call.origin.bar); f.i(call.origin.position_side); f.i(call.origin.position_cycle_seq);
        f.d(call.origin.equity); f.d(call.origin.mark);
        f.d(call.origin.rate); f.d(call.origin.requested_percent);
        f.d(call.origin.requested_units); f.d(call.origin.frozen_units);
        f.d(call.origin.carry); f.u(call.origin.calculation); f.b(call.origin.close_only);
        f.i(static_cast<int>(terms.from)); f.i(terms.group.kind); f.s(terms.group.name);
        f.u(sender.text); optional_price(terms.highest);
    };
    const auto hash_legs = [&](const auto& item) {
        order_machine::hash_claim_sender(f, item);
        f.u(item.legs.size());
        for (std::size_t i = 0; i < item.legs.size(); ++i) {
            const auto& leg = item.legs[i];
            f.i(leg.kind); f.d(leg.level); f.b(leg.from_opening); f.d(leg.offset);
            f.u(run.machine.leg_text(item, i));
        }
    };

    f.u(state.orders.size());
    for (const auto& order : state.orders) {
        hash_call(order);
        f.i(static_cast<int>(order.side)); f.i(order.steps);
        f.i(order.price.kind); f.d(order.price.level); f.d(order.price.limit);
        f.b(order.close.has_value());
        if (order.close) f.s(order.close->id);
        f.u(order.place); f.b(order.armed); f.b(order.margin);
        if (order.margin && !order.close) {
            const auto& figures = order.terms.lot_id.empty() ? run.margin_decision : run.issued_margin;
            f.d(figures.equity); f.d(figures.required);
        }
        if (order.first_leg == order_machine::Passage::Continuous) f.s("resting-limit/v1");
        if (order.lowered) {
            f.s("order-called/v1");
            f.i(order.called());
        }
        // Merely asking for a receipt, including an invalid edit, adds no bytes.
        const auto* receipt = run.machine.receipt<PineCancellationReceipt>(order);
        if (receipt && !receipt->empty()) {
            f.s("order-cancellation/v1");
            detail::hash_cancellation(f, *receipt);
        }
    }

    // A call can wait for a future lot. On an existing lot each price
    // has its own place and remaining quantity.
    f.u(state.cover.size());
    for (const auto& cover : state.cover) {
        hash_call(cover);
        f.s(cover.scope.id);
        const auto& wish = cover.wish;
        f.i(static_cast<int>(wish.kind()));
        if (wish.kind() == QuantityIntent::Kind::Units) f.d(wish.units());
        if (wish.kind() == QuantityIntent::Kind::Fraction) {
            f.d(wish.numerator()); f.d(wish.denominator());
        }
        hash_legs(cover);
        f.b(cover.waiting);
    }
    f.u(state.lots.size());
    for (const auto& lot : state.lots) {
        f.u(lot.number); f.s(lot.id); f.u(run.machine.sender(lot).ref);
        f.i(lot.steps); f.i(lot.size); f.d(lot.opened_at);
        if (lot.below) f.s("lot-below-zero/v1");
        const auto& done = run.machine.done(lot);
        f.u(done.size());
        for (const auto& id : done) f.s(id);
        f.u(lot.exits.size());
        for (const auto& exit : lot.exits) {
            f.u(exit.number); hash_call(exit); f.i(exit.plan); f.i(exit.made);
            f.s(exit.scope.id);
            hash_legs(exit);
            f.u(exit.work.size());
            for (const auto& work : exit.work) {
                f.i(work.kind); optional_price(work.level);
                f.u(work.leg); f.u(work.place); f.i(work.steps);
                if (work.first_leg == order_machine::Passage::Continuous) f.s("resting-limit/v1");
                order_machine::hash_price_history(f, lot, exit, work);
            }
            const auto& trail = exit.trail;
            optional_price(trail.price); optional_price(trail.distance);
            f.d(trail.start); f.d(trail.offset); optional_price(trail.best); f.u(trail.place);
            f.b(exit.asleep);
        }
    }
    const auto& account_lots = run.account.state().lots;
    f.u(account_lots.size());
    for (const auto& lot : account_lots) {
        f.u(lot.number);
        f.commission(lot.fee, order_machine::book_units(lot.units(), run.market.step));
        if (lot.below) f.s("lot-below-zero/v1");
    }
    f.u(state.book.size());
    for (const auto& lot : state.book) {
        f.s(lot.id); f.i(lot.steps); f.u(lot.lot);
        if (lot.below) f.s("lot-below-zero/v1");
    }
    run.name_hash.apply(f, state.seen,
        [](BrokerStateHashSink& hash, const std::string& id) { hash.s(id); });
    f.u(state.name_places);
    f.u(state.tail); f.d(state.here);
    if (state.margin_calls) {
        f.s("margin-orders");
        f.u(state.margin_calls);
    }
    if (run.risk.limits.loss_per_day.active()) {
        f.s("daily-loss");
        optional_price(run.risk.day_equity());
        optional_price(run.account.state().last);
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
    const auto closed = host_.closed_trade_count() - host_.direct_trade_count();
    const auto& open = host_.pyramid_entries_;
    const auto& lots = run.account.state().lots;
    const auto& rows = run.entry_lots;
    std::size_t unknown = closed > run.closed ? closed - run.closed : 0;
    for (std::size_t i = 0; i < open.size(); ++i) {
        // The same lot size can round differently at the fill and at run end.
        const bool ours = i < std::min(lots.size(), rows.size()) &&
            rows[i].ticket == lots[i].number && rows[i].opening == open[i].entry_incarnation &&
            order_action::quantity_count(open[i].qty) == order_action::quantity_count(
                order_machine::book_units(lots[i].units(), run.market.step));
        unknown += !ours;
    }
    if (unknown || closed != run.closed || open.size() != lots.size())
        broken("fills not from the machine: " + std::to_string(unknown) + " of " +
               std::to_string(closed + open.size()));
}

} // namespace pineforge::source
