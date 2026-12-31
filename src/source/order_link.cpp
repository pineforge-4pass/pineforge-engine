#include "order_link_run.hpp"
#include "pine_host_reads.hpp"
#include "../engine_internal.hpp"
#include "../order_account_turn.hpp"
#include "../virtual_functions.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/order_rules.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace pineforge::source {
namespace {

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
// (open_quoted_position). While a held lot is still in the book, no play
// has left the held position. Otherwise the book has opened at least one
// position, counted along the calculation's market orders from the held lots.
std::pair<std::int32_t, std::int64_t> book_position(const order_machine::Machine& machine,
                                                    std::int64_t held_cycle,
                                                    std::int64_t next_cycle) {
    const order_machine::Steps shown = machine.projected();
    if (!shown) return {static_cast<std::int32_t>(PositionSide::FLAT), 0};
    const auto side =
        static_cast<std::int32_t>(shown > 0 ? PositionSide::LONG : PositionSide::SHORT);
    if (machine.book().balance().holds()) return {side, held_cycle};
    order_machine::Steps position = machine.held();
    std::int64_t openings = 0;
    for (const auto& order : machine.orders()) {
        // No call counts on a request of the host before it has traded.
        if (order.margin || order.terms.key.number() || order.price.kind != order_machine::Price::Market) continue;
        const order_machine::Steps before = position;
        position += order.change();
        if (position && (!before || (before > 0) != (position > 0))) ++openings;
    }
    return {side, next_cycle + std::max<std::int64_t>(openings, 1) - 1};
}

// The lowest and the highest of a bar's four prices.
std::pair<double, double> price_range(const Bar& bar) {
    return {std::min(std::min(bar.open, bar.close), std::min(bar.low, bar.high)),
            std::max(std::max(bar.open, bar.close), std::max(bar.low, bar.high))};
}

// The functions of a PineStrategyHost that no program has replaced, one table for all. The first to ask is a
// host that builds its own link, when nothing of the program's class is there yet.
internal::FunctionTable plain_functions(const PineStrategyHost& host) {
    static const auto table = internal::functions_of(&host);
    return table;
}

} // namespace

// The host builds its link before its declaration.
// Its base already owns the symbol. Use the declaration defaults until begin().
OrderLink::OrderLink(PineStrategyHost& host)
    : host_(host), run_(std::make_unique<Run>(host, PineStrategyConfig{})) {
    plain_functions(host); // while it has no others
}
OrderLink::~OrderLink() { host_.unbind_trade_account(run_->account); }

void OrderLink::begin() {
    run_ = std::make_unique<Run>(host_, host_.config_);
    bind();
}

// What the host books itself and what it sends itself goes where the script's calls go.
void OrderLink::bind() {
    auto& consumer = detail::run_consumer(host_);
    host_.bind_trade_account(run_->account, run_->machine, true, run_->even_at_zero());
    // A program that hears of a fill can trade there at once. So it hears of each one before the script's
    // next order trades, from the first one on. Where nobody listens a round trades as a whole.
    if (consumer.listens(host_, NativeExecutionConsumer::HostHook::MarginCall)
        || !internal::same_version(internal::functions_of(&host_), plain_functions(host_),
                                   &PineStrategyHost::on_native_applied_event)) run_->walk.ask();
    if (auto* const link = consumer.order_link()) run_->requests.join(*link);
    run_->calls.kept = internal::functions_of(&host_) != generated_;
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
    next.lowers = settings.lowers;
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
        // Before its first run a host has no settings yet.
        const NativeRunSpec* const spec = owner.native_state().spec;
        const auto rules = spec ? spec->order_rules : PineExecutionAdapter::order_rules(owner.syminfo_, grid);
        // An explicit empty grid requests raw native prices. A chart without
        // a resolved tick has no declaration; let the machine validate it.
        auto market = market_rules(rules, {grid.step, grid.tick, config.slippage * grid.tick,
                                           config.backtest_fill_limits_assumption * grid.tick,
                                           grid.prices.unit}, spec && !spec->intrabar.is_none());
        // Without a declared step the book has only a unit to count in, and that one can grow.
        market.grows = owner.qty_step_ == 0;
        return Pricing{market,
                       grid.prices.grid(grid.tick).active()
                           ? std::optional{price_rules(rules, grid.prices)} : std::nullopt,
                       rules};
    }()) {}

OrderLink::Run::Run(PineStrategyHost& owner, const PineStrategyConfig& config, Pricing pricing)
    : host(owner),
      windows(detail::run_consumer(owner).link_windows()),
      market(pricing.market),
      settings(order_settings(host, config, market, host.syminfo_.pointvalue,
                              host.qty_step_ == 0 ? order_action::SizeStep{} : market.step)),
      terms(money_rules(pricing.rules, {config.initial_capital, settings.point_value, 1, 1,
                                        fee_kind(config.commission_type), config.commission_value,
                                        !settings.close_by_id})
                .declare_margins(settings.margin_long, settings.margin_short, 100)
                // The smallest quantity of the symbol, or one unit where none is declared.
                .count_extremes_for(host.qty_step_ == 0 ? 1.0 : host.qty_step_)),
      account(market, terms),
      risk(terms.capital, pricing.rules),
      machine(*this, order_pool, market, this, &risk, pricing.declared),
      walk(machine, {config.calc_on_order_fills, config.calc_on_every_history_tick,
                     config.process_orders_on_close, /*host_looks=*/!pricing.rules.fills_told_at_next_price,
                     pricing.rules.priced_orders_on_close}, *this),
      fill_bar_opens(host.trade_cache_policy_for_run().fill_bar_pages, host.report_scratch_directory(),
                     host.scratch_io_policy_for_run()),
      openings(window(host.trade_cache_policy_for_run().opening_pages.capacity_bytes,
                      ::pineforge::detail::Store::opening)) {
    if (!pricing.rules.group_ends_other_side) settings.lowers = order_machine::Group::ReduceAll;
    if (!pricing.rules.money_at_call) machine.funding.at = order_machine::Funding::At::Fill;
    machine.set_order_cache_policy(host.cache_policy_for_run(), host.report_scratch_directory(),
                                   host.scratch_io_policy_for_run());
    // The call names the position the book shows at it: the held lots after
    // the plays of the calculation's earlier calls. A
    // callback names its own input bar.
    machine.call_origin = [this](pine::orders::Sender sender, double own, double sizing_price) {
        const auto* point = detail::callback_point(host);
        const auto basis = call_point ? *call_point : moment();
        const auto shown = book_position(machine, host.position_cycle_seq_,
                                         host.next_position_cycle_seq_);
        pine::orders::CallOrigin origin{
            calls.again ? calls.again->bar : point ? point->decision.coordinate.input_interval_index : bar.index,
            shown.first, shown.second, basis.equity, basis.price};
        origin.sizing_price = std::isnan(sizing_price) ? basis.price : sizing_price;
        origin.rate = basis.rate;
        // The sender already tells us whether this call can open a lot.
        // An exit without legs uses the reserved limit note. Neither opens.
        const bool opening = sender.function == pine::orders::Function::Entry
                          || sender.function == pine::orders::Function::Order;
#ifndef NDEBUG
        // A program that sends to this book itself names no note, and the first one stands for none.
        const auto kind = notes.records[sender.ref].kind;
        assert(!sender.ref || opening == (kind == Note::Entry || kind == Note::Order));
#endif
        if (opening) {
            origin.requested_units = own;
            if (settings.size_kind != pine::orders::SizeKind::Units
                && notes.records[sender.ref].partition != PF_FILL_QTY_PARTITION_EXPLICIT)
                origin.frozen_units = own;
            // Earlier closes have spent part of the book. Projected openings
            // carry nothing into this call.
            const auto carried = machine.book().balance().held();
            origin.carry = order_action::step_units(std::abs(carried), market.step);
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

bool OrderLink::started() const {
    return run_->bar.index >= 0;
}

void OrderLink::start(double open, Stamp stamp) {
    auto& run = *run_;
    const bool new_day = !run.risk.day_equity() || run.bar.day != stamp.day;
    // The limit on losing days closes like the others. The new day's opening takes its order.
    if (new_day && run.risk.next_day(run.risk.day_end(run.account, run.so_far.close)) && run.machine.held()) {
        const auto call = run.close_for(pine::orders::Risk::Reason::LosingDays);
        run.machine.account_close(*run.machine.balance_close(*call));
    }
    run.bar = stamp;
    run.source_time_ms = stamp.time_ms;
    run.source_index = 0;
    run.so_far = {open, open, open, open};
    run.quarter = 0; // an opening of the chart's own comes before every smaller bar
    const auto at = detail::quiet_reads(host_).active_fx_time(stamp.time_ms);
    run.rate = host_.account_currency_fx_at(at);
    run.account.rate(run.rate);
    run.looked.print = pine::orders::none;
    run.walk.ask_first(detail::quiet_reads(host_).quiet_point_match());
    run.requests.counts_lots(); // bars of single trades can follow others
}

void OrderLink::open(double price, const Calculate& calculate) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.source_time_ms = run.bar.time_ms;
    run.at_point = true;
    run.requests.opens();
    run.phase = NativePathPhase::Open;
    run.walk.open(price);
}

void OrderLink::move(double price, const Calculate& calculate, NativePathPhase destination) {
    auto& run = *run_;
    Run::ScriptScope script(run, calculate);
    run.destination = price;
    run.walk.move(price, destination);
}

void OrderLink::live_prices(const Bar& bar, LivePoint point) {
    auto& run = *run_;
    const auto& previous = run.so_far;
    // The trade that opens the bar and the first marked state are one. Until then no price is
    // the bar's highest or lowest. The bar's end is a state of its own, also behind one trade.
    const bool first = previous.high < previous.low;
    // Neither that first state nor the end of a bar or of the run brings a trade of its own. What the
    // host has sent at the last one waits for the next.
    const bool traded = first ? bar.high != bar.low
        : point == LivePoint::State || bar.close != previous.close || bar.high != previous.high
            || bar.low != previous.low;
    const auto before = run.requests.before_round;
    if (traded) run.requests.before_round = run.machine.state().tail;
    run.walk.prices({previous.close, previous.high, previous.low}, {bar.close, bar.high, bar.low},
                    point == LivePoint::BarEnd || (point == LivePoint::State && !first), before);
    run.end_calls();
    run.so_far = {bar.open, bar.high, bar.low, bar.close};
}

void PineStrategyHost::finish_stream_prices(const Bar& bar) {
    if (link_.started()) link_.live_prices(bar, OrderLink::LivePoint::RunEnd);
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
    run.requests.before_round = run.machine.state().tail;
    run.phase = NativePathPhase::Close;
    run.walk.jump_to_close(price);
    finish_bar();
}

const Bar* OrderLink::first_source_bar(const NativeDecisionContext& context, const Bar* fallback) const {
    const auto* spec = detail::run_spec(host_);
    if (!spec || !spec->intrabar.lower()) return fallback; // most runs have no smaller bars
    // At the chart callback the driver names the last source row.
    const Bar* last = host_.scheduler_.lower_path_bar_at(host_, context);
    return last ? last - context.sub_index : fallback;
}

void OrderLink::walk_piece(const Bar& piece, std::size_t index, const Calculate& calculate) {
    const bool high_first = detail::quiet_reads(host_).path_high_first(piece);
    {
        auto& run = *run_;
        Run::ScriptScope script(run, calculate);
        run.quarter = piece.volume / 4;
        run.at_point = true;
        run.requests.opens();
        run.phase = NativePathPhase::Open;
        run.walk.jump(piece.open, high_first ? NativePathPhase::High : NativePathPhase::Low,
                      high_first ? piece.high : piece.low);
        run.destination = high_first ? piece.high : piece.low;
        run.walk.move_after_reply(run.destination);
    }
    // Equal prices still have distinct destinations on the walk.
    move(high_first ? piece.low : piece.high, calculate,
         high_first ? NativePathPhase::Low : NativePathPhase::High);
    if (index + 1 < run_->bar.piece_count)
        move(piece.close, calculate, NativePathPhase::Close);
}

template<class PieceAt>
std::size_t OrderLink::Run::quiet_pieces(const PieceAt& piece_at, std::size_t from, std::size_t count) {
    if (closing) return 0;
    auto [low, high] = price_range(piece_at(from));
    const auto* band = walk.quiet_band(low, high);
    if (!band) return 0;
    auto end = from + 1;
    for (; end < count; ++end) {
        const auto [least, most] = price_range(piece_at(end));
        if (!band->holds(least, most)) break;
        low = std::min(low, least);
        high = std::max(high, most);
    }
    if (keep_pieces(piece_at, from, end, low, high)) return end - from;
    if (end == from + 1) return 0;
    // The account can't answer for the whole way. It answers for one bar after the other.
    for (auto i = from; i < end; ++i) {
        const auto [least, most] = price_range(piece_at(i));
        if (!keep_pieces(piece_at, i, i + 1, least, most)) return i - from;
    }
    return end - from;
}

// Between two prices the equity, the need of the margin and what a lot has gained are straight
// lines, so the lowest and the highest price answer for all that lie between them.
// False: the account may have something to do on the way.
template<class PieceAt>
bool OrderLink::Run::keep_pieces(const PieceAt& piece_at, std::size_t first, std::size_t end,
                                 double low, double high) {
    assert(walk.quiet_band(low, high));
    const bool position = !account.state().lots.empty();
    const double last = piece_at(end - 1).close, mark = machine.mark(last);
    // While nothing is held, the balance is the same at every price.
    const auto at = [&](double price) { return position ? machine.mark(price) : mark; };
    order_machine::Account::Values values;
    if (!account.values({at(piece_at(first).open), at(low), at(high), mark}, values)) return false;
    const auto& lowest = values[1];
    const auto& highest = values[2];
    // A bar alone has been asked at each of its prices. The limits are asked at each of these.
    if (end - first > 1 && !account.spares(lowest, highest)) return false;
    if (!risk.quiet(values, account.held() != 0, pine::orders::none)) return false;

    if (position) {
        account.keep(lowest);
        account.keep(highest);
        const auto [settled, outstanding, open] = lowest.balance;
        const auto [least, most] = std::minmax(open, highest.balance.open);
        // A peak must precede the low it measures, so then every price has its turn.
        if (host.equity_moves(settled, outstanding, least, most))
            for (auto i = first; i < end; ++i) {
                const Bar piece = piece_at(i);
                double path[4];
                internal::fill_bar_path_points_ordered(
                    piece, detail::quiet_reads(host).path_high_first(piece), path);
                for (const double price : path)
                    // As in look(). Farther than a tick from zero no price can stand on it.
                    if (std::abs(price) > market.tick || machine.mark(price) != 0)
                        host.observe_equity(settled, outstanding, account.balance(price).open);
            }
    }
    requests.before_round = machine.state().tail; // the bars have opened, too
    end_calls();
    account.keep_margin(values.back());
    so_far.high = std::max(so_far.high, high);
    so_far.low = std::min(so_far.low, low);
    walk.pass_prices(last, (end - first) * values.size());
    keep_look(mark, values.back().equity);
    here = so_far.close = destination = last;
    at_point = false;
    phase = NativePathPhase::Close;
    return true;
}

void OrderLink::bar(const ChartBar& bar, const Calculate& calculate) {
    const auto driver = detail::quiet_reads(host_);
    const auto* point = driver.current_point();
    const Bar* first = point ? first_source_bar(point->decision, nullptr) : nullptr;
    // The feed contains only owned pieces. The chart supplies its own
    // boundary prices, independent of when the script calculates.
    const auto count = first ? static_cast<std::size_t>(point->decision.sub_index) + 1
                             : std::max<std::size_t>(1, bar.pieces.size());
    const auto piece_at = [&](std::size_t i) -> Bar {
        if (first) return first[i];
        if (bar.pieces.empty()) return {bar.open, bar.high, bar.low, bar.close, bar.volume, bar.time_ms};
        const auto& part = bar.pieces[i];
        return {part.open, part.high, part.low, part.close, part.volume, bar.time_ms};
    };
    // A smaller bar can straddle two charts. The running range ends
    // with the chart's own prices and volume, not the union of the smaller bars.
    const auto whole_bar = [&](const Piece& so_far, bool closing) {
        calculate(closing ? Piece{bar.open, bar.high, bar.low, bar.close, bar.volume} : so_far, closing);
    };
    const Calculate at_close = whole_bar;

    start(bar.open, {bar.time_ms, bar.index, bar.day, count});
    // A bar without volume has none at any price.
    run_->so_far.volume = std::isnan(bar.volume) ? bar.volume : 0;
    const bool band = driver.quiet_point_match() && std::isfinite(run_->rate);
    // Compare the prints before rounding. A separate chart open takes
    // waiting orders, then the first piece opens with what the look
    // and the calculation at the chart open sent.
    if (bar.open != piece_at(0).open) open(bar.open, calculate);
    bool quiet = false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto kept = band ? run_->quiet_pieces(piece_at, i, count) : 0;
        quiet = kept != 0;
        if (quiet) i += kept - 1;
        const Bar piece = piece_at(i);
        run_->source_time_ms = piece.timestamp;
        run_->source_index = first ? static_cast<int>(i) : 0;
        if (!quiet) walk_piece(piece, i, calculate);
    }
    const double last = piece_at(count - 1).close;
    if (quiet) {
        if (last != bar.close) return jump_to_close(bar.close, at_close);
        Run::ScriptScope script(*run_, at_close);
        // The account has looked at the mark of this close.
        run_->walk.closing_print(last, run_->account.state().last);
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
        const double expected = run.terms.units(run.machine.held(), run.market.step);
        // Rule 18: summing the lots and converting their total can differ by ulps.
        if (order_action::compare_quantity(actual, expected)) {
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
    if (calls.again) return *calls.again->moment;
    const double price = order_action::nearest_tick(here, market.tick, 0, market.unit).mark;
    return {price, account.equity(price), rate};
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
        // Units below zero gain where a unit loses. The percentages take their sign, as a script reads them.
        const double units = entry.qty / (settings.point_value * rate);
        entry.max_runup = std::max(0.0, (units < 0 ? lot.worst : lot.best) * units);
        entry.max_drawdown = std::max(0.0, -(units < 0 ? lot.best : lot.worst) * units);
        entry.sampled_max_runup_pct = units < 0 ? 0.0 - lot.run_up_percent : lot.run_up_percent;
        entry.sampled_max_drawdown_pct = units < 0 ? 0.0 - lot.drawdown_percent : lot.drawdown_percent;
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

NativePathPhase OrderLink::calculation_phase() const {
    return run_->phase;
}

void OrderLink::Run::calculate(double price, bool at_close) {
    end_calls();
    machine.retire([this](order_machine::Ticket ticket) {
        const auto opening = openings.find(ticket);
        return opening && opening->place;
    });
    renew_pools();
    if (requests.in_turn) requests.tell_starts();
    here = price;
    closing = at_close;
    update_open_excursions();
    const auto previous = machine.state().tail;
    if (requests.in_turn) requests.calculation_begins();
    calls.open = true;
    (*script)(so_far, closing);
    // What the host sends when it hears of its trades has the rest of the way, too, or the round on the close.
    if (requests.in_turn) requests.tell_trades();
    calls.open = false;
    calls.looked = at_close; // which comes next (order_machine::Run::closing_print)
    // Cancellation can remove a waiting pair without issuing a ticket.
    if (machine.state().tail != previous || !pending_children.empty()) publish_orders(previous);
    if (requests.in_turn) requests.let_go(); // no row says that a call has ended an exit
    at_point = at_close;
    if (at_close) requests.before_round = machine.state().tail;
    else requests.arrived(); // what it has sent has its turn where the next way begins
}

void OrderLink::Run::leaving(NativePathPhase next) {
    // Where the script calculates on the way of a bar, the word to stop is heard behind each calculation. One
    // can also have ended the run although its program has caught the error. What the script has closed at
    // once has traded by now. The rest of the bar then has no other calculation and no trade.
    if (host.config_.calc_on_order_fills || host.config_.calc_on_every_history_tick)
        detail::run_consumer(host).check_calculation(host);
    if (requests.in_turn) requests.tell_starts();
    // The round that has just ended was the first for what the script has called here. Behind a calculation at a live
    // print none has come yet, and no way of a bar either.
    if (next != NativePathPhase::None) end_calls();
    phase = next;
    if (requests.in_turn) requests.meet_lots(); // what came where this way begins, also if it goes nowhere
}

std::optional<pine::orders::Call> OrderLink::Run::close_for(pine::orders::Risk::Reason reason) {
    if (reason == RiskReason::None) return {};
    auto call = pine::orders::Risk::close(reason, 0);
    call.lot_id = limit_comment(reason); // A lot this close opens answers to the name it shows.
    call.ref = note(Note::Limit, {}, call.lot_id, PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT, reason);
    return call;
}

const char* OrderLink::Run::close_to_come() const {
    const auto reason = machine.in_round() && machine.held() ? risk.pending_balance() : RiskReason::None;
    return reason == RiskReason::None ? nullptr : limit_comment(reason);
}

order_machine::Due OrderLink::Run::booked(const order_machine::Booked& lot,
                                         order_machine::Steps waiting) {
    checked_position = pine::orders::none;
    const auto before_lot = [this](double equity) { risk.between_lots(equity); };
    const auto after_lot = [this, at_zero = lot.price == 0](const order_machine::Account::AfterLot& balance) {
        host.observe_lot(balance.settled, balance.outstanding, balance.open, at_zero, balance.no_fee);
    };
    // The host receives the whole round later, in settlement order.
    const auto settle = [this](const order_machine::Account::Closed& cut) { rows.push_back(cut); };
    order_machine::Due due;
    if (const auto* scope = requests.naming()) {
        // Oldest first, a request that names its lots closes others than the machine has spent. The first
        // posting of its fill brings the whole order, as in the account.
        order_machine::Deal whole;
        whole.side = lot.opened ? lot.side() : order_machine::other_side(lot.side());
        whole.steps = order_machine::wrapped_sum(lot.units(), lot.rest);
        requests.name_lots(whole, *scope);
        due = account.booked(lot, waiting, before_lot, after_lot, settle, &whole.taken);
    } else {
        due = account.booked(lot, waiting, before_lot, after_lot, settle);
    }
    // A new lot is the last one its fill books, and its exits are made next. If
    // the fill has ended units, a drawdown it has reached gives them no order.
    if (lot.opened && lot.units() != lot.whole) risk.closed(account.equity(account.state().last));
    return due;
}

void OrderLink::Run::traded(const order_machine::Fill& fill) {
    // The round can trade on before the host takes this fill.
    positions.push_back({account.held(), account.signed_units(), account.average_price(),
                         account.open_fees(),
                         fill.margin ? account.liquidation_price().value_or(0.0) : 0.0});
    // A later fill in this round can give a new leg another turn before delivery.
    const auto* journal = detail::run_consumer(host).settlement_journal();
    if (!fill.arms.empty() && journal) {
        const native_order::RequestHandle parent{journal->identity(), number_of(fill)};
        for (const auto& arm : fill.arms) {
            machine.accepted_orders.set(child_order(parent, fill.side == order_machine::Side::Buy,
                arm.cover, arm.index, arm.leg, arm.level, arm.place));
        }
    }
    // The equity is that of the whole book at this fill's price, with every result and fee booked up
    // to it and none of a later fill. The new lot of a turn has asked for the drawdown already. The
    // count comes behind its exits. The filled orders of a day are those of the script's calls.
    const double equity = account.equity(account.state().last);
    if (!fill.opened && !fill.taken.empty()) risk.closed(equity);
    if (!requested(fill.terms)) risk.filled(equity);
}

void OrderLink::Run::keep_look(double price, double equity, std::optional<double> highest) {
    const auto& sums = account.state();
    looked = {price, machine.book_revision(), sums.gain, sums.loss, equity, highest};
}

order_machine::Due OrderLink::Run::look(double price, order_machine::Steps waiting) {
    const auto& state = account.state();
    const bool has_position = !state.lots.empty();
    bool moved = false;
    order_machine::Due due;
    // A trade booked directly moves the sums without the book.
    if (price == looked.print && machine.book_revision() == looked.book
        && state.gain == looked.gain && state.loss == looked.loss) {
        due.highest = looked.highest;
    } else {
        const double last = state.last; // Then the account takes the print, on its tick.
        auto [asked, balance, equity] = order_machine::AccountTurn::balance(account, price, waiting);
        // TradingView's extremes count nothing of what is open at a price of exactly zero.
        if (has_position && state.last != 0)
            host.observe_equity(balance.settled, balance.outstanding, balance.open);
        // The account has one price: that of its last look, or the booked price of
        // a fill since then. The daily loss is asked each time this price changes
        // while the position isn't zero, at the day's first look, and after every
        // single lot of a fill. The look after a fill doesn't see the result and fee
        // of its last lot yet. The margin call looks at every halt and after every lot.
        moved = state.last != last && account.held();
        // A margin call that is due is asked for again.
        keep_look(asked.steps || asked.sent ? pine::orders::none : price, equity, asked.highest);
        due = std::move(asked);
    }
    // The first look of a day comes behind its opening round and lifts yesterday's block of the
    // day's loss, also with an equity that is no finite number.
    risk.at_price(looked.equity, moved);
    here = machine.state().here;
    // A fill that took units has tested the drawdown itself, without the fees of
    // later fills. A limit reached since the last look sends its one order here,
    // for all that is held now. A later fill doesn't change its size.
    if (auto call = close_for(risk.passed(looked.equity, has_position)))
        if (const auto close = machine.balance_close(*call))
            due.close = std::make_shared<order_machine::Instruction>(*close);
    return due;
}

bool OrderLink::Run::can_count_in(const order_action::SizeStep& unit) const {
    // The journal keeps the sizes of the requests, too.
    return (!requests.in_turn || requests.link->counts_in(unit))
        && order_machine::AccountTurn::can_count_in(account, unit);
}

// Every fill is booked before a calculation starts. Beside the two books only the list of
// open lots counts then.
void OrderLink::Run::count_in(const order_action::SizeStep& unit) {
    order_machine::AccountTurn::count_in(machine, account, unit);
    for (auto& lot : entry_lots) lot.steps = order_machine::recount(lot.steps, market.step, unit);
    market.step = unit;
    if (requests.link) requests.link->recounted();
}

bool OrderLink::Run::passed(double price) {
    // All that waited has had its turn at this price, but for what a closing calculation has sent. That waits for the
    // next opening, unless its orders trade on the close.
    if (!closing || host.config_.process_orders_on_close) end_calls();
    if (requests.in_turn) {
        requests.meet_lots();
        requests.tell_starts();
        requests.arrived();
    }
    here = price;
    so_far.high = std::max(so_far.high, price);
    so_far.low = std::min(so_far.low, price);
    so_far.close = price;
    so_far.volume += quarter;
    at_point = false;
    closing = false;
    return false;
}

void OrderLink::Run::take_in(const order_machine::Fill& fill) {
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
    // settling the fill against the trade list.
    for (const auto& cut : account.closed()) rows.push_back(cut);
    const auto before = closed;
    auto event = settle(fill, sender);
    if (fill.refused) {
        if (fill.refused == order_machine::Deal::Count)
            warn_uncounted(sender.function == pine::orders::Function::Entry ? "strategy.entry"
                                                                            : "strategy.order",
                           fill.terms.key);
        auto& consumer = detail::run_consumer(host);
        if (consumer.running() && event.definition) consumer.publish_refused_match(host, event);
        return;
    }

    event.closed_trade_count = closed - before;
    event.first_trade_index = host.closed_trade_count() - event.closed_trade_count;
    const auto left = leave_booked(event.closed_trade_count);
    publish(std::move(event), fill, left);
}

OrderLink::Run::Position OrderLink::Run::leave_booked(std::size_t trades) {
    // Each cut that the account has booked is a row of its own.
    for (; trades; --trades) {
        if (rows.empty()) broken("The trade list closed a trade the account still holds");
        rows.pop_front();
    }
    const auto position = positions.front();
    positions.pop_front();
    return position;
}

std::shared_ptr<native_order::RequestDefinition> OrderLink::Run::opening_leg(
        const order_machine::Fill::Arm& arm, order_machine::Ticket ticket) const {
    auto leg = machine.accepted_orders.child(ticket,
        [&](const auto& row) { return row.definition(arm.id, texts.at(row.text)); });
    if (!leg) broken("Missing opening leg");
    return leg;
}

void OrderLink::Run::publish(native_order::ExecutionAppliedEvent event, const order_machine::Fill& fill,
                             const Position& left) {
    // Once the input has ended the report lists the open lots. A fill
    // changes those lots, so take the list again before anyone reads it.
    if (host.scheduler_.at_or_after_source_end()) host.record_applied_range_end();
    if (event.definition) {
        update_open_excursions();
        auto& consumer = detail::run_consumer(host);
        std::optional<native_order::MarginCallEvent> call;
        if (fill.margin) {
            // The host has booked this sale and none behind it. The account can be a round ahead.
            const auto sold = fill.side == order_machine::Side::Sell ? fill.steps : -fill.steps;
            call.emplace();
            call->id = fill.terms.lot_id;
            call->equity = host.marked_equity_at(fill.price, rate);
            call->required = terms.required(left.steps, market.step, fill.price, rate);
            call->liquidation_price = left.level;
            call->position_before = terms.units(left.steps + sold, market.step);
            call->position_after = host.signed_position_size();
            call->ticket = fill.place;
        }
        const auto parent = event.handle().incarnation;
        struct Telling {
            const order_machine::Fill*& told;
            const order_machine::Fill* const before; // a host can settle one from the notice of another
            ~Telling() { told = before; }
        } const telling{requests.told, std::exchange(requests.told, &fill)};
        consumer.publish_settled_execution(host, std::move(event), rate, fill.arms.size(),
            [&](std::size_t i) {
                const auto& arm = fill.arms[i];
                const auto waiting = pending_children.find({parent, arm.cover, arm.index});
                return opening_leg(arm, waiting ? waiting->ticket : arm.place);
            }, call, [&](std::size_t i) {
                const auto& arm = fill.arms[i];
                const auto waiting = pending_children.find({parent, arm.cover, arm.index});
                return waiting ? waiting->birth : native_order::Birth{};
            }, !requests.whole_batch);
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
        return {excursion_at(index, units, true).value_or(0.0), excursion_at(index, units, false).value_or(0.0)};
    }
    return {};
}

std::optional<double> OrderLink::excursion_at(std::size_t index, double units, bool gain) const {
    if (index >= run_->entry_lots.size()) return {};
    // The account books a whole round before the host's first fill of it.
    const auto* lot = run_->account_lot(index);
    if (!lot || std::isinf(lot->worst)) return {};
    const double each = run_->terms.extreme_units, times = run_->terms.extreme_times(units);
    const double fee = lot->entry_fee(each);
    return gain ? lot->run_up(times, each, fee) : -lot->drawdown(times, each, fee);
}

void OrderLink::hash_state(BrokerStateHashSink& f) const {
    hash_state_and_count_text_writes(f);
}

std::size_t OrderLink::hash_state_and_count_text_writes(BrokerStateHashSink& f) const {
    const auto& run = *run_;
    const auto& state = run.machine.state();
    f.s("pine-order-link/v5");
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
    if (run.machine.grown()) {
        f.s("book-unit/v1");
        f.d(run.market.step);
    }
    if (!run.pending_children.empty()) {
        f.s("pending-children/v1");
        f.u(run.pending_children.items.size());
        for (const auto& [key, child] : run.pending_children.items) {
            f.u(key.parent); f.u(key.cover); f.u(key.leg);
            f.u(child.ticket); f.u(child.birth.acceptance_ordinal);
            f.i(child.birth.decision_time_lower_bound);
        }
    }

    // A call's ref and text, and each leg's text, are numbers that go to
    // other words once nothing names them. Fold the words, never the number:
    // the same state has the same digest in every run.
    const auto note = [&](std::size_t ref) { return run.notes.records[ref].digest; };
    const auto text = [&](std::uint64_t number) {
        // The upper half is the check number of an alert text.
        return run.text_numbers.digest(static_cast<std::uint32_t>(number)) ^ (number >> 32 << 32);
    };

    const auto optional_price = [&](const std::optional<double>& price) {
        f.b(price.has_value());
        if (price) f.d(*price);
    };
    // Only a request of the host goes by a number.
    const auto name = [&](const order_machine::Name& own) {
        f.s(own.letters());
        if (const auto number = own.number()) f.u(number);
    };
    const auto hash_call = [&](const auto& item) {
        const auto& terms = item.terms;
        const auto& call = run.machine.placement(item);
        const auto& sender = call.sender;
        name(terms.key); name(terms.lot_id); f.u(sender.function); f.u(note(sender.ref));
        f.i(call.origin.bar); f.i(call.origin.position_side); f.i(call.origin.position_cycle_seq);
        f.d(call.origin.equity); f.d(call.origin.mark);
        f.d(call.origin.rate); f.d(call.origin.requested_percent);
        f.d(call.origin.requested_units); f.d(call.origin.frozen_units);
        f.d(call.origin.carry); f.b(call.origin.close_only);
        f.i(static_cast<int>(terms.from)); f.i(terms.group.kind); name(terms.group.name);
        f.u(text(sender.text)); optional_price(terms.highest);
        if (terms.batch) {
            f.s("batch/v1");
            f.u(terms.batch);
        }
        if (terms.as_sent) f.s("as-sent/v1");
        // Nobody asks for them before a host has sent an order.
        if (run.machine.sends_in() && !std::isnan(call.origin.granted_units)) {
            f.s("granted/v1");
            f.d(call.origin.granted_units);
        }
    };
    const auto hash_legs = [&](const auto& item) {
        f.u(item.legs.size());
        for (std::size_t i = 0; i < item.legs.size(); ++i) {
            const auto& leg = item.legs[i];
            f.i(leg.kind); f.d(leg.level); f.b(leg.from_opening); f.d(leg.offset);
            f.u(text(run.machine.leg_text(item, i)));
        }
    };

    f.u(state.orders.size());
    for (const auto& order : state.orders) {
        hash_call(order);
        f.i(static_cast<int>(order.side)); f.i(order.steps);
        f.i(order.price.kind); f.d(order.price.level); f.d(order.price.limit);
        f.b(order.close.has_value());
        if (order.close) name(order.close->id);
        f.u(order.place); f.b(order.armed); f.b(order.margin);
        if (order.no_side) f.s("no-lots-met/v1");
        if (order.start_ahead) f.s("start-ahead/v1");
        if (order.first_leg == order_machine::Passage::Continuous) f.s("resting-limit/v1");
        if (state.run_past.count(order.place)) f.s("run-past/v1");
        if (order.lowered) {
            f.s("order-called/v1");
            f.i(order.called());
        }
        // Nobody asks for it before a host has sent an order.
        if (run.machine.sends_in() && order.spare != order_machine::all_there_is) {
            f.s("order-spare/v1");
            f.i(order.spare);
        }
    }

    // A call can wait for a future lot. On an existing lot each price
    // has its own place and remaining quantity.
    f.u(state.cover.size());
    for (const auto& cover : state.cover) {
        hash_call(cover);
        f.s(cover.scope.id.letters());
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
        f.u(lot.number); name(lot.id); f.u(note(run.machine.sender(lot).ref));
        f.i(lot.steps); f.i(lot.size); f.d(lot.opened_at);
        if (lot.below) f.s("lot-below-zero/v1");
        const auto& done = run.machine.done(lot);
        f.u(done.size());
        for (const auto& id : done) f.s(id);
        f.u(lot.exits.size());
        for (const auto& exit : lot.exits) {
            f.u(exit.number); hash_call(exit); f.i(exit.plan); f.i(exit.made);
            f.s(exit.scope.id.letters());
            hash_legs(exit);
            f.u(exit.work.size());
            for (const auto& work : exit.work) {
                f.i(work.kind); optional_price(work.level);
                f.u(work.leg); f.u(work.place); f.i(work.steps);
                if (work.first_leg == order_machine::Passage::Continuous) f.s("resting-limit/v1");
                if (state.run_past.count(work.place)) f.s("run-past/v1");
                order_machine::hash_price_history(f, lot, exit, work, text);
            }
            const auto& trail = exit.trail;
            optional_price(trail.price); optional_price(trail.distance);
            f.d(trail.start); f.d(trail.offset); optional_price(trail.best); f.u(trail.place);
            // At the next pass the way makes no pause at this start any more.
            if (trail.place && !trail.pending()) f.s("start-visited/v1");
            if (trail.zero) f.s("zero-to-show/v1"); // its lot has yet to see a price of zero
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
    if (!account_lots.empty()) f.d(run.account.state().best_price);
    f.u(state.book.size());
    for (const auto& lot : state.book) {
        name(lot.id); f.i(lot.steps); f.u(lot.lot);
        if (lot.below) f.s("lot-below-zero/v1");
    }
    if (run.requests.in_turn) {
        f.s("requests/v1");
        f.u(run.machine.batch);
        f.u(run.requests.before_round);
    }
    if (run.machine.sends_in())
        run.machine.each_earlier([&](const order_machine::Order& order, order_machine::Ticket until, bool corrected) {
            f.s("earlier-order/v1");
            name(order.terms.key); f.u(order.place); f.i(static_cast<int>(order.side)); f.i(order.steps);
            f.i(order.spare); f.u(until); f.b(corrected);
        });
    run.name_hash.apply(f, state.seen,
        [](BrokerStateHashSink& hash, const std::string& id) { hash.s(id); });
    f.u(state.name_places);
    f.u(state.tail); f.d(state.here);
    if (state.margin_calls) {
        f.s("margin-orders");
        f.u(state.margin_calls);
    }
    if (run.risk.limits().loss_per_day.active()) {
        f.s("daily-loss");
        optional_price(run.risk.day_equity());
        optional_price(run.account.state().last);
        f.b(run.risk.watching_loss());
        f.i(static_cast<int>(run.risk.pending_balance()));
    }
    if (run.risk.limits().fills_per_day > 0) {
        f.s("daily-fills");
        f.u(run.risk.fills());
        f.b(run.risk.fills_reached());
    }
    if (run.risk.limits().losing_days != pine::orders::infinity) {
        f.s("losing-days");
        f.d(run.risk.previous_close());
        f.u(run.risk.losing_days());
        f.d(run.risk.limits().losing_days);
        // A call can lower the limit to the count. It is reached at the next end of a day.
        if (run.risk.losing_days_reached()) f.s("losing-days-reached/v1");
    }
    return run.words_made() - std::exchange(run.words_hashed, run.words_made());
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
            !order_action::compare_quantity(open[i].qty,
                                            order_machine::book_units(lots[i].units(), run.market.step));
        unknown += !ours;
    }
    if (unknown || closed != run.closed || open.size() != lots.size())
        broken("fills not from the machine: " + std::to_string(unknown) + " of " +
               std::to_string(closed + open.size()));
}

// The machine does the same for its own pool when it starts a calculation.
void OrderLink::Run::renew_pools() {
    using namespace order_machine::storage;
    if (order_pool->due())
        renew(order_pool, machine.match_pool(), [this](const Shared& pool) {
            move_to(machine.accepted_orders, pool);
            move_to(pending_children, pool);
            move_to(opening_starts, pool);
            order_pool = pool;
        });
    renew_notes();
}

// What is still named keeps its number, so no record has to change. The words go by way of the
// workspace, as the rows of a pool do.
void OrderLink::Run::renew_notes() {
    const auto made = words_made();
    if (made < next_look && !borrowed.due()) return;
    // A look goes through all of these, so it waits for as many new words. Two for each that has
    // come since the last look don't count, a note and a comment: it can still use them. So a queue
    // that only grows needs no look.
    const auto standing = machine.orders().size() + machine.cover().size() + machine.lots().size()
                          + machine.exit_count();
    const auto loose = made - std::min(made, 2 * (std::max(standing, stood) - stood));
    if (loose < next_look && (loose <= last_look || !borrowed.due())) return;
    using namespace order_machine::storage;
    const auto& room = machine.match_pool();
    {
        Rows<bool> noted(room), told(room);
        noted.resize(notes.size());
        told.resize(text_numbers.size());
        noted.set(0, true); // reserved at the start of the run
        count_work(&order_action::TradeWork::word_looks, notes.size() + text_numbers.size());
        // The upper half of a number names no text.
        const auto tell = [&](std::size_t number) {
            count_work(&order_action::TradeWork::word_looks);
            told.set(static_cast<std::uint32_t>(number), true);
        };
        const auto mark = [&](std::size_t ref, std::size_t number) {
            noted.set(ref, true);
            tell(number);
        };
        machine.visit_senders([&](const pine::orders::Sender& sender) { mark(sender.ref, sender.text); });
        machine.accepted_orders.each([&](const auto& row) { mark(row.note, row.text); });
        for (const auto& cover : machine.cover())
            for (const auto& leg : cover.legs) tell(leg.client_terms);
        for (const auto& lot : machine.lots()) {
            for (const auto& exit : lot.exits) {
                for (const auto& leg : exit.legs) tell(leg.client_terms);
                for (const auto& work : exit.work) {
                    tell(work.client_terms);
                    if (work.reservation) tell(work.reservation->client_terms);
                    if (work.last_call) tell(work.last_call->client_terms);
                }
            }
        }

        free_note = 0;
        note_behind = {}; // a free number answers nobody
        default_leg = {};
        for (auto i = notes.size(); i-- > 0;) {
            auto row = notes.records[i];
            if (noted[i]) {
                std::string local;
                row.id = room->save(borrowed.get(row.id, &local));
                row.comment = room->save(borrowed.get(row.comment, &local));
            } else {
                row = {};
                row.previous = std::exchange(free_note, i + 1);
            }
            notes.records.set(i, row);
        }
        text_numbers.sweep(borrowed, *room, [&](std::size_t number) { return told[number]; });
        borrowed.clear();
        note_numbers.clear();
        for (std::size_t i = 0; i < notes.size(); ++i) {
            if (!noted[i]) continue;
            const auto row = notes.records[i];
            const auto id = room->load(row.id), comment = room->load(row.comment);
            put_note(i, {row.kind, id, comment, row.partition, row.reason}, row.requested);
        }
        text_numbers.fill(borrowed, *room);
        borrowed.settle();
    }
    if (room.use_count() == 1) room->rewind();
    // Of the numbers half are enough: by then the free ones have mostly served, and the tables
    // don't grow for it.
    const auto numbers = notes.size() + text_numbers.size();
    stood = standing;
    last_look = made;
    next_look = made + std::max({least_words, standing, numbers / 2});
}

} // namespace pineforge::source
