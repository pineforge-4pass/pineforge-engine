// SPDX-License-Identifier: Apache-2.0
#include "order_link_run.hpp"
#include "order_link_exit.hpp"
#include "pine_value_admission.hpp"
#include "pine_value_admit_doors.hpp"
#include "pine_value_admit_risk.hpp"
#include "../canonical_json.hpp"
#include "../native_execution_consumer.hpp"

#include <orders/closes.hpp>
#include <orders/entries.hpp>
#include <orders/plain.hpp>
#include <pineforge/detail/scratch_errors.hpp>
#include <pineforge/detail/scratch_slab.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_ta_length.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace pineforge::source {
namespace {

order_machine::Side order_side(bool is_long) {
    return is_long ? order_machine::Side::Buy : order_machine::Side::Sell;
}

pf_fill_qty_partition_t sizing_source(double qty, pine::orders::SizeKind kind,
                                      order_machine::Steps on_side = 0) {
    if (std::isfinite(qty)) return PF_FILL_QTY_PARTITION_EXPLICIT;
    // AT_FILL names the fixed default alone. Money conversion and an
    // opposite balance both contribute units specific to this call.
    return kind != pine::orders::SizeKind::Units || on_side < 0
        ? PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT : PF_FILL_QTY_PARTITION_AT_FILL;
}

template<class Label>
order_machine::Outcome::Why submit_entry(pine::orders::Desk& machine,
                                        const pine::orders::Settings& settings,
                                        const pine::orders::Moment& moment,
                                        const pine::orders::OrderCall& call, Label label) {
    const auto size = pine::orders::entry_size(machine, settings, moment, call);
    // The position has all its openings, and no order of this ID is there to
    // correct or take away. Whatever its size and price, the call makes no order.
    if (size.steps && std::isfinite(moment.equity) && machine.full(call.side, settings.entries)
        && !machine.waiting_place(call.id)) {
        constexpr auto why = order_machine::Outcome::Why::EntryLimit;
        pine::orders::Sender words;
        label(words, why, size.units);
        return why;
    }
    // Keep the sizing price. A barred entry has no units of its own and asks
    // no limit, but can still close the opposite position or withdraw an
    // older order.
    const bool allowed = call.side == order_machine::Side::Buy ? settings.longs : settings.shorts;
    if (!allowed)
        return pine::orders::place_entry(machine, settings, call, {{0, 0}, size.price}, std::nullopt, label);
    return pine::orders::place_entry(machine, settings, call, size,
                                     pine::orders::position_limit(settings), label);
}

template<class Run, class Label>
auto label_order(Run& run, const pine::orders::OrderCall& call, Label label) {
    return [&, label](pine::orders::Sender& event, order_machine::Outcome::Why why, double) {
        if (why == order_machine::Outcome::Why::UnrepresentableQuantity) return;
        run.require_live_id(call.id);
        label(event);
    };
}

void check_direction(order_machine::Outcome::Why why, const pine::orders::OrderCall& call,
                     const char* function) {
    if (why != order_machine::Outcome::Why::DirectionChange) return;
    const bool buy = call.side == order_machine::Side::Buy;
    // Only two directions exist. The refusal means the standing side was
    // the opposite of the one requested, even for an already armed limit.
    const auto old_side = buy ? "short" : "long";
    const auto new_side = buy ? "long" : "short";
    throw coded<std::runtime_error>(
        RunFailureCode::pine_invalid_argument,
        {{"function", function}, {"argument", "RE10028"}, {"rule", "unsupported_combination"}},
        run_error_bar_prefix() + "The '" + function + "' call already generated an order with the '"
            + call.id + "' ID in the '" + old_side + "' direction, which cannot be changed to '"
            + new_side + "'. Cancel the existing '" + call.id + "' order and create a new order in "
              "the desired direction, or specify a different 'id' for the '" + new_side + "' order.");
}

double finite_amount(double value, double absent = pine::orders::none) {
    return std::isfinite(value) ? value : absent;
}

// Read the original terms: a declared distance can have no usable price.
// A trailing offset alone does not declare a start.
template<class Exit>
bool declares_leg(const Exit& call) {
    return !std::isnan(call.limit) || !std::isnan(call.stop)
        || !std::isnan(call.profit) || !std::isnan(call.loss)
        || !std::isnan(call.trail_price) || !std::isnan(call.trail_points);
}

// Where this one is cancelled the others of its group are cancelled too.
bool ends_its_group(const order_machine::Order* order) {
    return order && order->team && order->terms.group.kind == order_machine::Group::Cancel;
}

} // namespace

void OrderLink::Run::withdrawn(order_machine::Ticket place, native_order::CancelReason reason) {
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (!consumer.running()) return;
    auto older = machine.accepted_orders.take(place, [this](const auto& row) {
        Notes::Local text;
        const auto note = notes.read(row.note, &text);
        return row.definition(note.id, note.comment);
    });
    if (!older) older = consumer.take_order_acceptance(host, place);
    if (older) consumer.publish_cancelled_order(host, std::move(older), reason);
}

void OrderLink::Run::warn_uncounted(const char* function, const std::string& id) const noexcept {
    try {
        auto& consumer = NativeExecutionConsumer::bound(host);
        if (!consumer.running()) return;
        std::string args = std::string("{\"function\":\"") + function + "\",\"id\":";
        internal::canonical_json::append_json_string(args, id);
        args += ",\"time_ms\":" + std::to_string(bar.time_ms) + '}';
        consumer.record_live_run_warning(-1, "order_size_not_counted", std::move(args));
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(host);
    }
}

namespace {

// The steps that markets count in, the coarsest first: 1, 2, 2.5 and 5 of a decimal, and the parts of a bond.
constexpr double market_steps[] = {
    50000, 25000, 20000, 10000, 5000, 2500, 2000, 1000, 500, 250, 200, 100, 50, 25, 20, 10, 5, 2.5, 2, 1,
    0.5, 0.25, 0.2, 0.125, 0.1, 0.05, 0.03125, 0.025, 0.02, 0.015625, 0.01, 0.0078125, 0.005, 0.0025, 0.002, 0.001,
    5e-4, 2.5e-4, 2e-4, 1e-4, 5e-5, 2.5e-5, 2e-5, 1e-5, 5e-6, 2.5e-6, 2e-6, 1e-6, 5e-7, 2.5e-7, 2e-7, 1e-7,
    5e-8, 2.5e-8, 2e-8, 1e-8, 5e-9, 2.5e-9, 2e-9, 1e-9, 5e-10, 2.5e-10, 2e-10, 1e-10};

// The coarsest of them on which all prices lie, or 0. A four-byte number is a little beside its price, and a step that
// is not ten times as wide as that can't be told.
double coarsest_step(const double* first, const double* last) {
    constexpr double beside = 1.2e-7;
    double largest = 0;
    for (const double* price = first; price != last; ++price) largest = std::max(largest, std::abs(*price));
    if (largest == 0) return 0;
    for (const double step : market_steps) {
        if (step < largest * beside * 10) break;
        if (std::all_of(first, last, [&](double price) {
                return std::abs(std::remainder(price, step)) <= std::abs(price) * beside;
            })) return step;
    }
    return 0;
}

// Without an exponent, and with ten digits at most: seven steps of 0.01 are 0.07, not 0.07000000000000001.
std::string plain_number(double number) {
    if (const double size = std::abs(number); size > 0 && size < 1e10) {
        const double scale = std::pow(10.0, 9 - std::floor(std::log10(size)));
        if (std::isfinite(scale)) number = std::round(number * scale) / scale;
    }
    char digits[400];
    return {digits, std::to_chars(digits, std::end(digits), number, std::chars_format::fixed).ptr};
}

} // namespace

// A wrong step ends in wrong fills, stops and slippage without a word. TradingView knows the step of the market. Here
// the symbol's record names it, or nobody does.
void OrderLink::Run::look_at_price_step(const Bar* bars, std::size_t count) {
    // Older bars can be adjusted for a split, or come from a time with another step.
    constexpr std::size_t newest = 250;
    price_step.named = host.supplied_symbol_facts().mintick;
    const double slippage = price_step.named ? 0 : host.config_.slippage;
    price_step.counted = price_step.named || slippage > 0;
    std::array<double, 4 * newest> prices;
    std::size_t known = 0, between = 0;
    if (market.tick > 0)
        for (const Bar* bar = bars + (count - std::min(count, newest)); bar != bars + count; ++bar)
            for (const double price : {bar->open, bar->high, bar->low, bar->close}) {
                if (!std::isfinite(price)) continue;
                prices[known++] = price;
                // In a file of four-byte numbers 5.31 is 5.309999942779541, and that is on a step of 0.01.
                if (std::abs(std::remainder(price, market.tick)) <= std::abs(price) * 1e-6 || between++) continue;
                price_step.between = price;
                price_step.time_ms = bar->timestamp;
            }
    // Some shares trade at half a cent in more than half of their prices, and their step is 0.01 all the same. So one
    // that somebody has named is only in question where still more lie beside it.
    const bool finer = between * 3 > known * (price_step.named ? 2 : 1);
    if (!finer) price_step.between = 0;
    // On a few bars all prices can be whole numbers by chance.
    if (finer || (!price_step.named && known >= 100))
        price_step.multiple_of = coarsest_step(prices.data(), prices.data() + known);
    if (!finer && price_step.multiple_of < 5 * market.tick) price_step.multiple_of = 0;
    if (slippage > 0) say_price_step("slippage", slippage);
    else if (finer || price_step.multiple_of > 0) say_price_step();
}

void OrderLink::Run::count_in_steps(const ExitWords& call) {
    using Distance = std::pair<const char*, double>;
    for (const auto& [name, steps] : {Distance{"loss", call.loss}, Distance{"profit", call.profit},
                                      Distance{"trail_points", call.trail_points},
                                      Distance{"trail_offset", call.trail_offset}}) {
        if (!std::isfinite(steps) || steps == 0) continue;
        price_step.counted = true;
        return say_price_step(name, steps);
    }
}

void OrderLink::Run::say_price_step(const char* name, double steps) const noexcept {
    try {
        const auto& [named, counted, multiple_of, between, time_ms] = price_step;
        const bool table = !named && !host.syminfo_.tick_table.empty();
        const auto tick = plain_number(market.tick);
        std::string words = named ? "The price step was given as "
            : table ? "variable_tick_size gives a script no step, since it has one for all prices, today's: this run"
                      " counts in steps of "
            : "No price step was given, so this run counts in steps of ";
        words += tick;
        if (name)
            words += std::string(": `") + name + '=' + plain_number(steps) + "` is " + plain_number(steps * market.tick)
                + " here";
        else if (!named) words += ", and so do loss=, profit=, slippage and syminfo.mintick";
        words += '.';
        if (between != 0)
            words += std::string(" More than ") + (named ? "two thirds" : "a third")
                + " of the newest prices lie between two steps, such as "
                + plain_number(multiple_of > 0 ? std::round(between / multiple_of) * multiple_of : between)
                + ", and fills are rounded.";
        // These two count ahead of a mintick beside them.
        const bool scaled = order_machine::whole_price_count(host.get_syminfo_metadata("pricescale"))
            && order_machine::whole_price_count(host.get_syminfo_metadata("minmove"));
        const std::string place = table ? " beside the table"
            : std::string(" in the symbol's file (--syminfo, or PINEFORGE_SYMINFO)")
                + (scaled ? ", in the place of pricescale and minmove" : "");
        if (multiple_of > 0) {
            const auto step = plain_number(multiple_of);
            words += " Every newer price is a multiple of " + step
                + ": if that is your market's own step, name it" + place + ": {\"mintick\": " + step + "}.";
        } else if (named) {
            words += " If it is not your market's own step, name that one" + place + '.';
        } else {
            words += " Name your market's own step" + place + ", as its exchange gives it"
                + (between != 0 ? "." : ", for example {\"mintick\": 0.25}.");
        }
        if (!named && (between != 0 || multiple_of == 0))
            words += " If it is " + tick + ", name that, and this line goes away.";
        if (between != 0 && (named || multiple_of == 0))
            words += " Prices adjusted for splits or dividends lie between steps as well: then the market's own step is"
                     " right, for shares mostly 0.01.";
        std::string args = "{\"found\":{";
        const auto add = [&](const char* key, double value) {
            args += std::string(args.back() == '{' ? "\"" : ",\"") + key + "\":";
            internal::canonical_json::append_json_number(args, value);
        };
        if (multiple_of > 0) add("multiple_of", multiple_of);
        if (between != 0) add("price", between);
        add("price_step", market.tick);
        if (between != 0) args += ",\"time_ms\":" + std::to_string(time_ms);
        args += "},\"hint\":";
        internal::canonical_json::append_json_string(args, words);
        const char* const code = named ? "price_step_too_coarse" : "price_step_not_given";
        auto& consumer = NativeExecutionConsumer::bound(host);
        // Said at the start for its prices, it is said anew with the script's first distance.
        if (name) consumer.withdraw_run_warning(-1, code);
        consumer.record_live_run_warning(-1, code, args + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(host);
    }
}

void OrderLink::look_at_price_step(const Bar* bars, std::size_t count) { run_->look_at_price_step(bars, count); }

// A count goes through Unmoved. bound() is a question, and a question ends the quiet bars under way: one on every bar
// takes a third of the time of a small script.
void OrderLink::Run::count_asked(const std::optional<order_machine::Unpaid>& unpaid) {
    const NativeExecutionConsumer::Unmoved consumer(host);
    if (money_asked.calls.grows() && consumer.running()) consumer.count_asked();
    if (unpaid) count_unpaid(*unpaid);
}

void OrderLink::Run::count_unpaid(const order_machine::Unpaid& order) {
    const NativeExecutionConsumer::Unmoved consumer(host);
    if (money_asked.refused.grows() && consumer.running()) consumer.count_unpaid(bar.time_ms, order);
}

void OrderLink::Run::count_small(double units) {
    if (risk.refuses()) return; // a limit of the run stops a larger one, too
    const NativeExecutionConsumer::Unmoved consumer(host);
    if (money_asked.small.grows() && consumer.running())
        consumer.count_small(bar.time_ms, units, settings.step);
}

void OrderLink::Run::look_at_refusal(const order_machine::Fill& fill) {
    // A close and the account's own orders are no entries, and the driver counts the orders of the host.
    const auto function = machine.sender(fill).function;
    if (function != pine::orders::Function::Entry && function != pine::orders::Function::Order) return;
    if (const auto order = account.unpaid(fill.refused, fill.side, fill.price, fill.left, fill.terms.highest))
        count_unpaid(*order);
}

void OrderLink::Run::take_away(const ::pineforge::detail::Borrowed<void()>& ends) {
    if (!machine.in_round()) return ends();
    machine.trade_first([&] {
        ends();
        return true;
    }, [](const order_machine::Order&) { return false; }); // nothing has traded, so no close has more to take
}

order_machine::Steps OrderLink::Run::own_units(const order_machine::Order& entry) const {
    // Its call has written them down. By now the script can have set another limit, and what was held can be gone.
    return order_machine::whole_step_size(machine.placement(entry).origin.granted_units, market.step).steps.value_or(0);
}

void OrderLink::Run::end_older(const std::string& id) {
    // A close takes no other one away. Both stand, and together they close no more than is held.
    const auto older = [&](const order_machine::Order& order) {
        return !order.close && !requested(order.terms) && order.terms.key == id;
    };
    order_machine::storage::Rows<order_machine::Ticket> collected(order_pool);
    machine.each_collected([&](const order_machine::Order& order) {
        if (older(order)) collected.push_back(order.place);
    });
    if (collected.empty()) return;
    take_away([&] {
        order_machine::Outcomes ended;
        machine.end_collected([&](const order_machine::Order& order, order_machine::Ticket exit) {
            return !exit && older(order);
        }, ended);
    });
    for (const auto ticket : collected) withdrawn(ticket, native_order::CancelReason::User);
}

void OrderLink::Run::calls_come() {
    order_machine::storage::Rows<order_machine::Ticket> full(order_pool);
    machine.play_calls([&](const order_machine::Order& order) {
        // The older orders can have opened all that the limit on entries allows.
        if (!order.close.enters() || !machine.full(order.side, settings.entries)) return true;
        full.push_back(order.place);
        return false;
    });
    for (const auto ticket : full) {
        order_machine::storage::Index<> one(order_pool);
        one.insert(ticket);
        take_away([&] { machine.remove(one); });
        withdrawn(ticket, native_order::CancelReason::User);
    }
}

template<class Command>
void OrderLink::Run::call_order(const std::string& id, Command send) {
    const auto before = machine.waiting_place(id);
    const bool grouped = before && ends_its_group(machine.order_at(before));
    const auto left = machine.departed();
    const bool refused = send();
    const auto after = machine.waiting_place(id);
    if (after == before) {
        // Each call is an order of its own for what waits behind it, also with the same words. A call that is refused
        // is none, and the older order keeps those that wait for it.
        if (before && !refused) requests.let_go(machine.incarnation(before));
        return;
    }
    if (before) withdrawn(before, native_order::CancelReason::User);
    if (after && machine.in_round()) end_older(id);
    // A call can also withdraw cancel peers, including placements still
    // awaiting publication in this calculation. The machine has told who left.
    for (auto i = left; grouped && i < machine.departed(); ++i) {
        order_action::count_work(&order_action::TradeWork::asked);
        if (const auto place = machine.departed_order(i); place && place != before)
            withdrawn(place, native_order::CancelReason::Group);
    }

    // A fresh placement goes to the back. FIFO closes share the id
    // namespace but have no staged acceptance of their own.
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (after && !machine.orders().back().close && consumer.running()) {
        const auto& order = machine.orders().back();
        const auto ref = machine.sender(order).ref;
        consumer.stage_order_acceptance(placement(order, ref), {ref, order.steps});
    }
}

std::uint64_t OrderLink::Run::live_id_limit() const {
    const auto& slab = host.scratch_tables_for_run();
    return slab ? slab->live_order_ids_limit() : 0;
}

void OrderLink::Run::require_live_id(const std::string& id) const {
    if (const auto limit = live_id_limit()) check_live_id(id, limit);
}

std::size_t OrderLink::Run::check_live_id(const std::string& id, std::uint64_t limit) const {
    // A key can be queued, held on several lots or working on several legs.
    // Skip the set only when even the upper bound fits another ID.
    const auto possible = machine.orders().size() + machine.cover().size() + machine.lots().size()
                        + machine.exit_count();
    if (possible < limit) return 0;

    std::unordered_set<std::string_view> live;
    bool present = false;
    const auto observe = [&](std::string_view name) {
        present |= name == id;
        if (live.size() < limit) live.insert(name);
    };
    const auto collect = [&](const auto& items, auto active) {
        for (const auto& item : items)
            if (active(item)) observe(item.terms.key.letters());
    };
    // Use the standing orders, including covers still waiting for a lot.
    // A waiting margin call has no order ID, and a request of the host has a number.
    collect(machine.orders(), [](const auto& order) { return !order.margin && !requested(order.terms); });
    collect(machine.cover(), [](const auto& cover) { return cover.waiting; });
    for (const auto& lot : machine.lots()) {
        if (!lot.id.number()) observe(lot.id.letters());
        collect(lot.exits, [](const auto& exit) {
            return !order_machine::is_account_call(exit.terms) && !exit.asleep && std::any_of(exit.work.begin(), exit.work.end(),
                [](const auto& leg) { return leg.steps != 0; });
        });
    }
    if (live.size() >= limit && !present)
        throw ::pineforge::coded<std::runtime_error>(
            RunFailureCode::scratch_capacity_exceeded,
            {{"resource", ::pineforge::detail::scratch_resource_name(
                              ::pineforge::detail::ScratchResource::cohort_orders_live)}},
            ::pineforge::detail::scratch_resident_cohort_limit_message(limit));
    return live.size();
}

std::size_t OrderLink::Run::note(Note::Kind kind, const std::string& id,
                                 const std::string& comment, pf_fill_qty_partition_t partition,
                                 RiskReason reason, double requested) {
    const auto same = [&](const Notes::Record& r) {
        return r.kind == kind && r.partition == partition && r.reason == reason
            && r.requested == requested && borrowed.get(r.id) == id
            && borrowed.get(r.comment) == comment;
    };
    auto& behind = note_behind[last_note % note_behind.size()];
    borrowed.release_pages();
    if (behind && same(notes.records[behind - 1])) return (last_note = behind) - 1;
    // Hashes select a chain, never decide equality. In particular, zero
    // and negative zero must still share one number.
    const auto key = note_key(id, comment, requested);
    for (auto at = note_numbers.find(key).value_or(0); at;) {
        borrowed.release_pages();
        const auto r = notes.records[at - 1];
        if (same(r)) return (last_note = behind = at) - 1;
        at = r.previous;
    }
    // A number that nothing names any more goes first, the lowest before
    // the others.
    const auto ref = free_note ? free_note - 1 : notes.size();
    if (free_note) {
        free_note = notes.records[ref].previous;
    } else {
        notes.records.push_back({});
    }
    put_note(ref, {kind, id, comment, partition, reason}, requested);
    ++notes_made;
    last_note = behind = ref + 1;
    return ref;
}

std::size_t OrderLink::Run::text(const std::string& comment) {
    return text_numbers.intern(borrowed, comment);
}

std::size_t OrderLink::Run::alert_number(const std::string& alert) {
    if (alert.empty()) return 0;
    // Many alert texts change on every bar, so none is kept. The next call
    // only has to see that its own is another one.
    BrokerStateHashSink hash;
    hash.bytes(alert.data(), alert.size());
    const auto check = std::max<std::uint32_t>(static_cast<std::uint32_t>(hash.h), 1);
    return std::uint64_t{check} << 32;
}

void OrderLink::entry(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind,
                      int qty_kind) {
    require_order_id(id, "strategy.entry", "RE10131");
    auto& run = run_->taking(id, comment, group);
    if (run.machine.in_round()) run.machine.count_here();
    auto settings = run.settings;
    // Use the same signed book as Machine::quote, before this entry plays.
    const auto source = sizing_source(qty, settings.size_kind,
                                      (is_long ? 1 : -1) * run.machine.projected());
    if (std::isfinite(qty) && size_kind(qty_kind) != pine::orders::SizeKind::Units) {
        // The account retains the schedule even when the default is cash.
        settings.declare_size(size_kind(qty_kind), qty, run.terms.fee_kind,
                              run.terms.fee);
        qty = std::numeric_limits<double>::quiet_NaN();
    }
    const auto side = order_side(is_long);
    const pine::orders::OrderCall call{id, side, qty, limit, stop,
                                       pine::orders::oca_group(group, group_kind, settings.lowers)};
    const Run::CallPoint point(run);
    const auto label = label_order(run, call, [&](pine::orders::Sender& event) {
        event.text = run.text(comment);
        event.ref = run.note(Run::Note::Entry, id, comment, source);
    });
    run.call_order(id, [&] {
        const auto why = submit_entry(run.machine, settings, point.moment, call, label);
        check_direction(why, call, "strategy.entry");
        if (why == order_machine::Outcome::Why::UnrepresentableQuantity) run.warn_uncounted("strategy.entry", id);
        return why != order_machine::Outcome::Why::None;
    });
}

void OrderLink::order(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind) {
    require_order_id(id, "strategy.order", "RE10129");
    auto& run = run_->taking(id, comment, group);
    if (run.machine.in_round()) run.machine.count_here();
    const auto side = order_side(is_long);
    const pine::orders::OrderCall call{id, side, qty, limit, stop,
                                       pine::orders::oca_group(group, group_kind, run.settings.lowers)};
    const Run::CallPoint point(run);
    const auto label = label_order(run, call, [&](pine::orders::Sender& event) {
        event.text = run.text(comment);
        event.ref = run.note(Run::Note::Order, id, comment, sizing_source(qty, run.settings.size_kind),
                             Run::RiskReason::None, finite_amount(qty, 0.0));
    });
    run.call_order(id, [&] {
        const auto why = pine::orders::order(run.machine, run.settings, point.moment, call, label);
        check_direction(why, call, "strategy.order");
        if (why == order_machine::Outcome::Why::UnrepresentableQuantity) run.warn_uncounted("strategy.order", id);
        return why != order_machine::Outcome::Why::None;
    });
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately) {
    close(entry_id, comment, qty, percent, immediately, 0);
}

pine::orders::Call OrderLink::Run::admit_close(const pine::orders::CloseCall& call) const {
    auto event = pine::orders::close_event(call);
    // The internal check on the close key produces no visible output.
    require_live_id(event.key);
    return event;
}

bool OrderLink::Run::nothing_to_close(const std::string& entry_id) const {
    // Even a close that makes no order needs a free ID under a limit.
    return !machine.has_named(entry_id) && !live_id_limit();
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately, std::uint64_t place) {
    auto& run = *run_;
    if (run.nothing_to_close(entry_id)) return;
    const std::size_t number = place ? place - 1 : run.own_number(entry_id);
    const pine::orders::CloseCall call{
        entry_id, number, finite_amount(qty), finite_amount(percent), immediately};
    auto event = run.admit_close(call);
    // Where every lot is closed by itself, this long id stands on each of them.
    if (run.settings.close_by_id) run.taking(event.key);
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::Close, entry_id, comment);
    if (run.machine.in_round()) run.machine.count_here(event.key);
    run.call_order(event.key, [&] {
        run.send_close(call, event, place != 0);
        return false;
    });
}

void OrderLink::close_all(const std::string& comment, bool immediately) {
    auto& run = *run_;
    if (run.nothing_to_close({})) return;
    pine::orders::CloseCall call{};
    call.immediately = immediately;
    auto event = pine::orders::close_all_event(call);
    run.require_live_id(event.key);
    if (run.settings.close_by_id) run.taking(event.key); // as in close
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::CloseAll, "", comment);
    if (run.machine.in_round()) run.machine.count_here(event.key);
    run.call_order(event.key, [&] {
        pine::orders::send_close(run.machine, run.settings, call, event);
        return false;
    });
}

void admit_exit_leg_comments(const std::optional<std::string>& profit,
                             const std::optional<std::string>& loss,
                             const std::optional<std::string>& trailing) {
    // The host checks every supplied string, even on a leg that never fills.
    for (const auto* leg : {&profit, &loss, &trailing})
        if (leg->has_value()) admit_comment(leg->value(), value_field::exit_comment);
}

void admit_exit_alert_texts(const ExitAlertTexts& alerts) {
    for (const auto* text : {&alerts.message, &alerts.profit, &alerts.loss, &alerts.trailing})
        admit_comment(*text, value_field::exit_comment);
}

bool OrderLink::has_exit_target(const std::string& from_entry) const {
    return run_ && run_->machine.has_exit_target({from_entry});
}

void OrderLink::exit(const Exit& call) {
    if (!has_exit_target(call.from_entry)) return;
    exit_on_target({call.id, call.from_entry, call.qty, call.percent, call.limit, call.stop, call.trail_price,
                    call.profit, call.loss, call.trail_points, call.trail_offset, call.group, call.comment,
                    call.comment_profit, call.comment_loss, call.comment_trailing});
}

void OrderLink::exit_on_target(const ExitWords& call, const ExitAlertTexts* alerts) {
    auto& run = run_->taking(call.id, call.from_entry, call.group);
    // TradingView looks at the id first, then at the share.
    require_order_id(call.id, "strategy.exit", "RE10130");
    pine::orders::check_share(call.percent, call.qty, run.settings.step, "strategy.exit");
    run.require_live_id(call.id);
    if (!run.price_step.counted) run.count_in_steps(call);
    // A reservation alone has no order note. Zero is reserved at run start.
    const auto ref = declares_leg(call) ? run.note(Run::Note::Exit, call.id, call.comment) : 0;
    // Choose a label separately for each exit leg. The exit's own texts are
    // read once for all legs, its comment when the first leg needs it: texts
    // are numbered in the order of their first use.
    const auto exit_alert = alerts ? Run::alert_number(alerts->message) : 0;
    std::optional<std::size_t> exit_comment;
    const auto leg_text = [&](const std::optional<std::string>& leg, std::string ExitAlertTexts::*own) {
        std::size_t comment;
        if (leg && !leg->empty()) {
            // A nonempty leg comment takes priority.
            comment = run.text(*leg);
        } else {
            // Use the exit comment if nonempty, otherwise the exit ID.
            if (!exit_comment) exit_comment = run.text(!call.comment.empty() ? call.comment : call.id);
            comment = *exit_comment;
        }
        // The leg's own alert text, otherwise that of the exit.
        return comment | (alerts && !(alerts->*own).empty() ? Run::alert_number(alerts->*own) : exit_alert);
    };
    const pine::orders::ExitCall exit_call{
        call.id, call.from_entry, finite_amount(call.qty), finite_amount(call.percent),
        call.limit, call.stop, call.trail_price,
        call.profit, call.loss, call.trail_points, call.trail_offset, call.group,
        leg_text(call.comment_profit, &ExitAlertTexts::profit),
        leg_text(call.comment_loss, &ExitAlertTexts::loss),
        leg_text(call.comment_trailing, &ExitAlertTexts::trailing), ref};
    submit_exit(run.machine, run.settings, exit_call);
    if (run.machine.in_round()) run.machine.end_moved_exits();
}

void OrderLink::cancel(const std::string& id) {
    auto& run = *run_;
    const auto place = run.machine.waiting_place(id);
    // The others of its cancel group go with it, in their queue order.
    order_machine::storage::Rows<order_machine::Ticket> peers(run.order_pool);
    if (const auto* target = place ? run.machine.order_at(place) : nullptr; ends_its_group(target))
        for (const auto& order : run.machine.orders())
            if (order.place != place && order.team && order.terms.group == target->terms.group)
                peers.push_back(order.place);
    // One that a round has collected has left the queue, and goes alone.
    order_machine::storage::Rows<order_machine::Ticket> collected(run.order_pool);
    run.machine.each_collected([&](const order_machine::Order& order) {
        if (!Run::requested(order.terms) && order.terms.key == id) collected.push_back(order.place);
    });
    run.take_away([&] { pine::orders::cancel(run.machine, id); });
    run.machine.accepted_orders.cancelled();
    if (place) run.withdrawn(place, native_order::CancelReason::User);
    for (const auto peer : peers) run.withdrawn(peer, native_order::CancelReason::Group);
    for (const auto ticket : collected) run.withdrawn(ticket, native_order::CancelReason::User);
}

void OrderLink::cancel_all() {
    auto& run = *run_;
    // The accepted orders waiting before the cancel, in their queue order, and behind them those that a
    // round has collected.
    order_machine::storage::Rows<order_machine::Ticket> waited(run.order_pool);
    const auto waits = [&](const order_machine::Order& order) {
        if (!order.margin && !order.close && !Run::requested(order.terms)) waited.push_back(order.place);
    };
    for (const auto& order : run.machine.orders()) waits(order);
    run.machine.each_collected(waits);
    pine::orders::cancel_all(run.machine);
    run.machine.accepted_orders.cancelled();
    for (const auto place : waited) run.withdrawn(place, native_order::CancelReason::User);
}

void OrderLink::allow(bool longs, bool shorts) {
    auto& settings = run_->settings;
    settings.longs = settings.longs && longs;
    settings.shorts = settings.shorts && shorts;
}

void OrderLink::most_units(double units) {
    pine::orders::tighten(run_->settings.most_units, pine::orders::positive_limit(units));
}

void OrderLink::most_loss_per_day(double loss, bool percent) {
    admit_pine_risk_max_intraday_loss(loss, percent);
    auto limits = run_->risk.limits();
    pine::orders::tighten(limits.loss_per_day.amounts[percent], loss);
    run_->risk.declare(limits);
}

void OrderLink::most_drawdown(double loss, bool percent) {
    auto limits = run_->risk.limits();
    pine::orders::tighten(limits.drawdown.amounts[percent], loss);
    run_->risk.declare(limits);
}

void OrderLink::most_fills_per_day(int fills) {
    auto limits = run_->risk.limits();
    pine::orders::tighten(limits.fills_per_day, fills);
    run_->risk.declare(limits);
}

int OrderLink::losing_day_count(double days) {
    // Keep the integer missing value distinct from every out-of-range count.
    const double count = std::clamp(days, double(std::numeric_limits<int>::min()) + 1,
                                    double(std::numeric_limits<int>::max()));
    return static_cast<int>(finite_amount(count, na<int>()));
}

void OrderLink::most_losing_days(int days) {
    // Even zero losses cannot be below an undefined count. Its allowance
    // is zero, while an undeclared count allows any streak.
    const double limit = days == 0 ? pine::orders::infinity : ta_number(days);
    auto limits = run_->risk.limits();
    pine::orders::tighten(limits.losing_days, limit, [](double n) { return std::fmax(0.0, n); });
    run_->risk.declare(limits);
}

void OrderLink::Run::put_note(std::size_t ref, const Note& words, double requested) {
    const bool units = words.kind == Note::Order && words.partition == PF_FILL_QTY_PARTITION_EXPLICIT;
    BrokerStateHashSink digest;
    digest.i(words.kind); digest.s(words.id); digest.s(words.comment); digest.i(words.partition);
    if (units) digest.d(requested);
    const auto key = note_key(words.id, words.comment, requested);
    const auto wish = units ? QuantityIntent::units(requested) : QuantityIntent::all();
    notes.records.set(ref, {words.kind, borrowed.save(words.id), borrowed.save(words.comment),
        words.kind == Note::Order ? borrowed.save(wish) : order_machine::storage::Text{},
        words.partition, words.reason, requested, note_numbers.find(key).value_or(0), digest.h});
    note_numbers.set(key, ref + 1);
}

std::size_t OrderLink::Run::own_number(const std::string& entry) const {
    if (settings.close_by_id) return 0; // with "ANY" each lot has an order of its own, whatever the number
    constexpr std::string_view front = pine::orders::close_id_front;
    std::optional<std::size_t> own;
    std::size_t next = 0; // behind the highest number in use
    bool first = false;   // is 0 in use?
    const auto look = [&](const order_machine::Order& order) {
        const auto id = order.terms.key.letters();
        if (!order.close || id.substr(0, front.size()) != front) return;
        std::size_t number = 0;
        for (const char digit : id.substr(front.size())) number = 10 * number + static_cast<std::size_t>(digit - '0');
        if (!own && order.close->id == entry) own = number;
        first = first || !number;
        next = std::max(next, number + 1);
    };
    const auto& orders = machine.orders();
    for (auto slot = machine.priced_orders(); slot < orders.size(); ++slot) look(orders[slot]);
    machine.each_collected(look); // in the notice of a fill, those that still have their turn
    return own.value_or(first ? next : 0);
}

order_machine::Steps OrderLink::Run::closing_now(const std::string& key, const std::string& entry) {
    if (!settings.close_by_id) {
        const auto place = machine.waiting_place(key);
        const auto* const order = place ? machine.order_at(place) : nullptr;
        return order && order->close ? order->steps : 0;
    }
    order_machine::Steps units = 0;
    machine.each_named(entry, [&](std::size_t, const order_machine::Lot& lot) {
        for (const auto& exit : lot.exits)
            if (!exit.asleep && exit.terms.key == key && exit.scope.id == entry && machine.sent_now(exit.cover))
                for (const auto& price : exit.work) units = order_machine::wrapped_sum(units, price.steps);
    });
    return units;
}

bool OrderLink::Run::all_served(const std::string& key, const std::string& entry) const {
    bool held = false, served = true;
    machine.each_named(entry, [&](std::size_t, const order_machine::Lot& lot) {
        held = true;
        served = lot.takers && machine.state().spent_keys.count({lot.number, key});
        return served;
    });
    return held && served;
}

void OrderLink::Run::send_close(const pine::orders::CloseCall& call, const pine::orders::Call& event, bool numbered) {
    const auto send = [&] { return pine::orders::send_close(machine, settings, call, event); };
    const auto& entry = call.entry_id;
    const bool any = settings.close_by_id;
    if (!numbered && any && all_served(event.key, entry)) {
        send();
        return warn_closes("entry_served_by_earlier_close",
            "With close_entries_rule_any, a close takes units from an entry only once, and all calls of strategy_close"
            " without a number of their own are one close. An earlier one has closed a part of this entry, so this one"
            " closes nothing of it. Give each step a number of its own as the last argument, callsite_token: 1, 2, 3,"
            " and from 1 again for the next entry.", entry);
    }
    // In the notice of a fill a close gets its units at its turn, so nobody can tell yet what is left.
    if (numbered || machine.in_round() || !closing_now(event.key, entry)) {
        send();
        return;
    }
    const auto what = send();
    using What = order_machine::Outcome::What;
    if (!any && (what == What::Nothing || what == What::Refused)) return; // the older one stands
    order_machine::Steps held = 0;
    machine.each_named(entry, [&](std::size_t, const order_machine::Lot& lot) {
        held = order_machine::wrapped_sum(held, lot.units());
    });
    if (closing_now(event.key, entry) == held) return; // the last one ends all that is held of the entry
    warn_closes("closes_count_as_one", any
        ? "With close_entries_rule_any, a second strategy_close of one entry in one calculation takes the place of the"
          " first, so less is closed than the two ask for, or nothing. Send one close for all that is wanted; numbers"
          " don't help here."
        : "A strategy_close without a number of its own takes the place of an earlier one of the same entry that still"
          " waits, so less is closed than the two ask for. Send one close for all that is wanted.", entry);
}

void OrderLink::Run::warn_closes(const char* code, const char* hint, const std::string& entry) const noexcept {
    try {
        auto& consumer = NativeExecutionConsumer::bound(host);
        if (!consumer.running()) return;
        std::string args = "{\"entry\":";
        internal::canonical_json::append_json_string(args, entry);
        args += ",\"hint\":";
        internal::canonical_json::append_json_string(args, hint);
        args += ",\"time_ms\":" + std::to_string(bar.time_ms) + '}';
        consumer.record_live_run_warning(-1, code, std::move(args));
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(host);
    }
}

} // namespace pineforge::source
