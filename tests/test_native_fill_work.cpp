// What one fill costs, counted in steps instead of seconds.
//
// The program turns its position on every bar: one order closes it, the next
// one opens the other way. The orders of a bar trade at the next open, so B
// bars have one opening order that trades alone and B - 2 turns of two fills,
// 2 * B - 3 fills. The first bar's order has nothing to close and the last
// bar's orders find no open. A longer run doesn't raise a count for one fill.
//
// Copies: the journal keeps every fill. The engine reads it there and takes it
// out by value once, for the program's notice, because an answer to that
// notice can write more rows.
//
// Looks: an order that was sent before the price is reached may trade there, and
// the number of its call says so. If the program sends the same orders from the
// hook of the opening at which they trade, they are younger than its price, and
// their numbers say that they may trade there as well. The journal is asked for
// neither.
//
// Steps: at its turn a close at market is bound to the position, which is an
// event of the journal, one for each of the B - 2 closes. The order that opens
// has nothing to be bound to.
//
// Moves: a fill is written into the journal at once. None is made elsewhere
// first and then moved there.
// Finds: the round names the order that has the turn by its number. The run looks
// it up when the turn comes. Its evaluation changes that same row and says if it
// has ended the order. The fill reads it there, and so does the booking that then
// takes it out of the book: one look-up for each fill. An order that the program
// executes in its own call has no turn. That call has it, and hands it to the fill.
// Fees: the fee of a fill is worked out where its price is known. The account
// that books the fill takes that answer, and so does the next fill of the same
// size at the same price: one fee for each of the B - 1 bars with a fill.
// Sizes for a fee: every fill of this run is as large as the one before it. So the units of
// the first are turned into its size, and that is counted, once for the whole run.
// Shares: every order here is one lot, and every lot closes whole. So the lot has all of
// its order's fee, in both books, and nobody divides it.
// Balances: what the account is worth behind a fill stands in the row that a run keeps
// of it, and the limits of a run count it. This run has neither, so nobody works it out.
// Quotes: the lots that an order takes are named by its trade. Only a program that
// is asked before each fill sees them first, so they are named once more for it.
// Files: the rows of a fill with one lot have their places in the settlement
// itself. None of these fills asks the run where its files go.
// Rows: a program's order changes the lots when it trades, not when it is sent. So the
// book as the orders sent will leave it is the one held. The run keeps the sum of it
// for an order that turns the position, and writes no row of it.
// Stages: a fill that leaves no older lot behind it settles by what has traded. Lots
// are read into rows only for the program that is asked, once for each fill.
// Scopes: only a close has to know which lots it can take. It reads that at its turn, for
// each of the B - 2 closes. While it waits at market nobody asks it.
// Measures: a close of everything takes what is held, and the walk that finds its lots to
// be the engine's own counts them. Only for the program that is asked, which sees the
// lots by name, is each of the B - 2 closes measured like an order of any other size.
// Limits: this run has none, so no opening is held against them one by one.
// Loose rows: the row that a turn comes with takes the size of the close, and then what
// has traded. No other row is made for it.
// Counted lots: the walk that finds the lots of such a close to be the engine's own has
// their counts from it, so nobody cuts a held size to its count. Behind a fill that leaves
// no older lot stands what it has opened, so no sum is made of that.
// Step counts: a lot is counted in the step that a run declares, for the receipt of an
// order that can open. This run declares none, so no lot is.
// Rows of lots: a close of everything goes over the book. The table that finds a lot by
// the number of its opening is filled for a close that names one, so here for nobody.
// Texts: the lot and the closed row take the label and the comment from the order itself.
// Only a fill that leaves an older lot behind it copies them for its settlement.
// Contexts: the journal is told the price that has come and what brought it. Both are the
// same for all orders of an opening, so they are put together once for each of those
// openings. A turn adds only its place on the way.
// Pictures: the notice of a fill has its place and its price. The whole point around it is
// drawn for the program that hears of the fill, once. For the same program without that
// hook nobody asks, and none is drawn. The bar's context then stands at the opening, which
// is the point of these fills. So it is moved for none of them.
// Notices kept: the two fills of an opening wait in a list for the program that hears of
// them. Without that hook they wait for nothing, and only the last one is kept, for the
// look at the end of the price.
// Sale prices: behind a price the account looks at its margin. This run has none to keep, so
// nobody works out what a sale would get there.
//
// A second program holds a lot between a stop and a target and sends both anew
// at every calculation. Each time they wait for their lot until the next price.
// On a bar on which nothing trades they are bound to it without such a step.
//
// A third one collects three lots and closes them together. That settlement has
// more rows than places of its own, so it asks for the files, once for each close.
// If it declares a step, each opening counts in it the lots that are there before,
// once: none, one and two for the three of a round.
//
// A fourth one opens with a stop and a target that wait for that fill and get their
// prices from it. They read it where the journal has it, so nobody copies it for them.
// Whoever wakes them has them at hand, so the journal searches for each of them once: when
// the program cancels it.
//
// A fifth one sends orders of each kind and says whether a fill is to be. That is the one
// question of a fill. Nobody asks for the order's age, its size or its price. An order that
// its price has carried above the highest one that its money allowed at the call ends without
// a question.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

using namespace pineforge;

namespace {

// Has no hook for its fills.
class UnheardHost : public NativeStrategyHost {
public:
    explicit UnheardHost(bool at_open) : at_open_(at_open) {}

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (!at_open_) turn();
    }
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        if (at_open_) turn();
    }

private:
    void turn() {
        if (side_ != 0) submit_market({execution::Flatten{}, "turn", ""});
        side_ = side_ > 0 ? -1 : 1;
        submit_market({order_action::Transact{static_cast<double>(side_)}, "open", ""});
    }

    bool at_open_;
    int side_ = 0;
};

class TurnHost : public UnheardHost {
public:
    using UnheardHost::UnheardHost;
    std::uint64_t notices = 0;

    void on_native_applied(const native_order::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override {
        ++notices;
    }
};

class AskedHost final : public TurnHost {
public:
    using TurnHost::TurnHost;
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView&) const override {
        return NativePrecommitVerdict::Admit;
    }
};

// Opens and closes in turn, each time at the price of its calculation.
class OwnHost final : public NativeStrategyHost {
public:
    std::uint64_t traded = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        side_ = -side_;
        const auto order = submit_market({order_action::Transact{side_}, "own", ""});
        if (order.handle && std::holds_alternative<native_order::ExecutionAppliedEvent>(
                execute_current({*order.handle, NativeCurrentPriceRule::AsPresented}))) ++traded;
    }

private:
    double side_ = -1.0;
};

// No price reaches the stop or the target.
class ExitsHost final : public NativeStrategyHost {
public:
    int calls = 0, refused = 0;
    std::uint64_t early = 0; // steps up to the fourth calculation

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (++calls == 1) {
            submit_market({order_action::Transact{1.0}, "open", ""});
            return;
        }
        send(stop_, "stop", native_order::Stop{50.0});
        send(target_, "target", native_order::Limit{200.0});
        if (calls == 4) early = NativeExecutionConsumer::bound(*this).fill_work().steps;
    }

private:
    void send(std::optional<native_order::RequestHandle>& sent, const char* label,
              native_order::Trigger trigger) {
        native_order::Request request{native_order::Reduce{native_order::ExplicitUnits{1.0}}, label, ""};
        request.trigger = std::move(trigger);
        sent = sent ? replace(*sent, request).successor : submit(request).handle;
        if (!sent) ++refused;
    }

    std::optional<native_order::RequestHandle> stop_, target_;
};

// A lot on each of three bars, and on the fourth one order that closes them.
class LotsHost final : public NativeStrategyHost {
public:
    std::uint64_t closed = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (++calls_ % 4) submit_market({order_action::Transact{1.0}, "open", ""});
        else submit_market({execution::Flatten{}, "close", ""});
    }
    void on_native_applied(const native_order::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        closed += event.closed_trade_count == 3;
    }

private:
    int calls_ = 0;
};

// Closes at every bar and opens again. No price reaches the stop or the target, and the next
// bar cancels both.
class ChildrenHost final : public NativeStrategyHost {
public:
    int refused = 0;
    std::uint64_t armed = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        for (const auto& leg : legs_) {
            if (!leg) continue;
            const auto* live = NativeExecutionConsumer::bound(*this).request_core().find_live(*leg);
            armed += live && std::holds_alternative<native_order::OpeningClose>(live->authority);
            refused += cancel(*leg).status != native_order::CancelStatus::Cancelled;
        }
        if (legs_[0]) submit_market({execution::Flatten{}, "close", ""});
        const auto parent = submit_market({order_action::Transact{1.0}, "open", ""}).handle;
        if (parent) {
            legs_[0] = send(*parent, native_order::Stop{}, -50.0);
            legs_[1] = send(*parent, native_order::Limit{}, 50.0);
        }
        if (!parent || !legs_[0] || !legs_[1]) ++refused;
    }

private:
    std::optional<native_order::RequestHandle> send(const native_order::RequestHandle& parent,
                                                    native_order::Trigger trigger, double distance) {
        native_order::Request request{native_order::Reduce{native_order::OwnerOpenedUnits{}}, "leg", ""};
        request.owner = native_order::WaitForApplied{parent};
        request.trigger = std::move(trigger);
        request.anchor = native_order::FromOwnerFill{distance};
        return submit(request).handle;
    }

    std::optional<native_order::RequestHandle> legs_[2];
};

// Four bars are a round: an entry at a limit, a target and a stop in one group, an entry for all
// the money, and a small one at market that the next round closes. Each trades at the opening
// behind its call, at 100, but for two: the target's fill ends the stop, and the entry for all
// the money finds an opening at 110.
class VerdictHost final : public NativeStrategyHost {
public:
    int refused = 0;
    mutable std::uint64_t verdicts = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        namespace no = native_order;
        const no::Reduce close{no::ExplicitUnits{50.0}};
        switch (calls_++ % 4) {
        case 0:
            if (calls_ > 1) send(no::Flatten{}, no::Market{});
            send(no::Transact{50.0}, no::Limit{120.0});
            break;
        case 1:
            send(close, no::Limit{90.0}, no::Member{7, 1});
            send(close, no::Stop{10.0}, no::Member{7, 2});
            break;
        case 2:
            send(no::Transact{100.0}, no::Market{});
            break;
        default:
            send(no::Transact{10.0}, no::Market{});
        }
    }
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView&) const override {
        ++verdicts;
        return NativePrecommitVerdict::Admit;
    }

private:
    void send(native_order::OrderIntent intent, native_order::Trigger trigger,
              native_order::Group group = native_order::NoGroup{}) {
        native_order::Request request{std::move(intent), "order", ""};
        request.trigger = std::move(trigger);
        request.group = std::move(group);
        refused += !submit(request).handle;
    }

    int calls_ = 0;
};

NativeRunSpec make_spec() {
    NativeRunSpec spec;
    spec.identity.session_key = "fill-work";
    spec.identity.run_number = 1;
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.ticker = "FILLS";
    spec.tickerid = "TEST:FILLS";
    spec.type = "crypto";
    spec.currency = "USDT";
    spec.basecurrency = "ETH";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 0.05;
    return spec;
}

std::vector<Bar> make_bars(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double open = 100.0 + i % 7;
        bars.push_back({open, open + 2.0, open - 2.0, open + 1.0, 10.0, 1700000040000 + i * 60000LL});
    }
    return bars;
}

bool run(NativeStrategyHost& host, int count, std::optional<double> step = std::nullopt) {
    const auto bars = make_bars(count);
    auto spec = make_spec();
    spec.quantity_grid = step;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "%d bars: %s\n", count, host.last_error().c_str());
        return false;
    }
    host.run(bars.data(), count);
    return true;
}

template <class Host>
bool once_a_fill(int count, std::uint64_t quoted) {
    Host host(false);
    order_machine::storage::SettlementUsage places;
    order_action::TradeWork sums;
    order_action::TradeWork::active = &sums;
    const bool ran = run(host, count);
    order_action::TradeWork::active = nullptr;
    if (!ran) return false;
    const auto fills = static_cast<std::uint64_t>(2 * count - 3);
    const auto work = NativeExecutionConsumer::bound(host).fill_work();
    bool good = true;
    const auto expect = [&](const char* what, std::uint64_t got, std::uint64_t want) {
        if (got == want) return;
        good = false;
        std::fprintf(stderr, "%d bars: %s %llu, want %llu %s\n", count, what,
                     static_cast<unsigned long long>(got), static_cast<unsigned long long>(want),
                     host.last_error().c_str());
    };
    expect("notices", host.notices, fills);
    expect("copies", work.copies, fills);
    expect("looks", work.looks, 0);
    expect("steps", work.steps, static_cast<std::uint64_t>(count - 2));
    expect("moves", work.moves, 0);
    expect("finds", work.finds, fills);
    expect("contexts", work.contexts, static_cast<std::uint64_t>(count - 1));
    expect("pictures", work.pictures, fills);
    expect("fees", sums.fees, static_cast<std::uint64_t>(count - 1));
    expect("sizes for a fee", sums.fee_sizes, 1);
    expect("shares", sums.shares, 0);
    expect("balances", sums.balances, 0);
    // Only a library that is built with assertions counts these two. The program that is
    // asked first is shown the sums of the book as well.
    if (!quoted) expect("counted lots", sums.lot_counts, 0);
    expect("step counts", sums.step_counts, 0);
    expect("rows of lots", sums.lot_rows, 0);
    expect("quotes", sums.quotes, quoted * fills);
    expect("questions for files", places.file_questions, 0);
    expect("projected rows", sums.played_rows, 0);
    expect("stages", sums.stages, quoted * fills);
    // expectation corrected: (B - 1) + (B - 2) -> B - 2, because a close at market waits in
    // a short row (State::AtMarket), which doesn't ask for its lots when it is sent.
    expect("scopes", sums.scopes, static_cast<std::uint64_t>(count - 2));
    expect("measures", sums.measures, quoted * static_cast<std::uint64_t>(count - 2));
    expect("limits", sums.limits, 0);
    expect("loose rows", sums.loose_rows, 0);
    expect("texts", sums.fill_texts, 0);
    expect("sale prices", sums.sale_prices, 0);
    return good;
}

bool unheard_without_a_picture(int count) {
    UnheardHost host(false);
    if (!run(host, count)) return false;
    const auto& consumer = NativeExecutionConsumer::bound(host);
    const auto fills = static_cast<std::uint64_t>(2 * count - 3);
    const auto work = consumer.fill_work();
    const auto kept = consumer.request_core().native_window_stats().notifications.rows;
    if (consumer.applied_event_count() == fills && !work.pictures && !work.moved && kept == 1) return true;
    std::fprintf(stderr, "%d bars: %llu fills that nobody hears of, want %llu, and %llu pictures and %llu moves"
                 " of the context, want 0, and at most %llu notices kept at once, want 1 %s\n",
                 count, static_cast<unsigned long long>(consumer.applied_event_count()),
                 static_cast<unsigned long long>(fills), static_cast<unsigned long long>(work.pictures),
                 static_cast<unsigned long long>(work.moved), static_cast<unsigned long long>(kept),
                 host.last_error().c_str());
    return false;
}

// The first bar has the order that opens, each of the others a turn.
bool not_asked_at_the_open(int count) {
    TurnHost host(true);
    if (!run(host, count)) return false;
    const auto fills = static_cast<std::uint64_t>(2 * count - 1);
    const auto looks = NativeExecutionConsumer::bound(host).fill_work().looks;
    // expectation corrected: a look for each fill -> none, because "An order sent after the point
    // was announced trades here only if its call is no later than newest_call"
    // (include/pineforge/native_order_link.hpp), and the machine has the number of the call.
    if (host.notices == fills && !looks) return true;
    std::fprintf(stderr, "%d bars: %llu fills of orders sent at the open, want %llu, and %llu looks, want 0 %s\n",
                 count, static_cast<unsigned long long>(host.notices), static_cast<unsigned long long>(fills),
                 static_cast<unsigned long long>(looks), host.last_error().c_str());
    return false;
}

// One trade for each bar.
bool own_order_handed_on(int count) {
    OwnHost host;
    if (!run(host, count)) return false;
    const auto finds = NativeExecutionConsumer::bound(host).fill_work().finds;
    if (host.traded == static_cast<std::uint64_t>(count) && !finds) return true;
    std::fprintf(stderr, "%d bars: %llu trades of the program's own call, %llu look-ups, want 0 %s\n", count,
                 static_cast<unsigned long long>(host.traded), static_cast<unsigned long long>(finds),
                 host.last_error().c_str());
    return false;
}

bool bound_without_a_step(int count) {
    ExitsHost host;
    if (!run(host, count)) return false;
    const auto steps = NativeExecutionConsumer::bound(host).fill_work().steps - host.early;
    if (host.calls == count && !host.refused && !steps) return true;
    std::fprintf(stderr, "%d bars: %d calculations, %d exits refused, %llu steps from the fifth bar on, want 0 %s\n",
                 count, host.calls, host.refused, static_cast<unsigned long long>(steps),
                 host.last_error().c_str());
    return false;
}

// The last close waits for a bar that never comes.
bool long_rows_ask_for_files(int count) {
    LotsHost host;
    order_machine::storage::SettlementUsage places;
    if (!run(host, count)) return false;
    const auto closes = static_cast<std::uint64_t>(count / 4 - 1);
    if (host.closed == closes && places.file_questions == closes) return true;
    std::fprintf(stderr, "%d bars: %llu closes of three lots and %llu questions for files, want %llu %s\n",
                 count, static_cast<unsigned long long>(host.closed),
                 static_cast<unsigned long long>(places.file_questions),
                 static_cast<unsigned long long>(closes), host.last_error().c_str());
    return false;
}

bool counted_once_in_steps(int count) {
    LotsHost host;
    order_action::TradeWork sums;
    order_action::TradeWork::active = &sums;
    const bool ran = run(host, count, 1.0);
    order_action::TradeWork::active = nullptr;
    if (!ran) return false;
    const auto lots = static_cast<std::uint64_t>(3 * (count / 4));
    // Only a library that is built with assertions counts them.
    if (host.closed == static_cast<std::uint64_t>(count / 4 - 1)
        && (sums.step_counts == lots || !sums.step_counts)) return true;
    std::fprintf(stderr, "%d bars: %llu closes, %llu lots counted in steps, want %llu %s\n", count,
                 static_cast<unsigned long long>(host.closed),
                 static_cast<unsigned long long>(sums.step_counts),
                 static_cast<unsigned long long>(lots), host.last_error().c_str());
    return false;
}

// Each of the B - 1 fills that open arms two children, and nobody hears of a fill.
bool children_read_it_in_place(int count) {
    ChildrenHost host;
    order_action::TradeWork sums;
    order_action::TradeWork::active = &sums;
    const bool ran = run(host, count);
    order_action::TradeWork::active = nullptr;
    if (!ran) return false;
    const auto& consumer = NativeExecutionConsumer::bound(host);
    const auto fills = static_cast<std::uint64_t>(2 * count - 3);
    const auto children = static_cast<std::uint64_t>(2 * (count - 1));
    const auto copies = consumer.fill_work().copies;
    // Only a library that is built with assertions counts the searches.
    if (!host.refused && host.armed == children && consumer.applied_event_count() == fills && !copies
        && (sums.order_searches == children || !sums.journal_steps)) return true;
    std::fprintf(stderr, "%d bars: %d calls refused, %llu fills, want %llu, %llu children armed and %llu orders "
                 "searched for, want %llu, %llu copies, want 0 %s\n", count, host.refused,
                 static_cast<unsigned long long>(consumer.applied_event_count()),
                 static_cast<unsigned long long>(fills), static_cast<unsigned long long>(host.armed),
                 static_cast<unsigned long long>(sums.order_searches),
                 static_cast<unsigned long long>(children), static_cast<unsigned long long>(copies),
                 host.last_error().c_str());
    return false;
}

// Each round has four fills, but the first has nothing to close and the last bar's order finds
// no opening. In each one order is too dear.
bool only_the_verdict_is_asked(int count) {
    VerdictHost host;
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double price = i % 4 == 3 ? 110.0 : 100.0;
        bars.push_back({price, price, price, price, 10.0, 1700000040000 + i * 60000LL});
    }
    auto spec = make_spec();
    spec.initial_capital = 10000.0;
    spec.initial_margin_fraction = 1.0;
    spec.fee_value = 0.0;
    spec.order_rules.money_at_call = true;
    spec.event_retention = NativeEventRetention::Full;
    if (host.configure_native(spec).status == NativeSetupStatus::Applied) host.run(bars.data(), count);
    std::uint64_t dear = 0;
    for (const auto& row : host.native_events(0)) {
        const auto* end = row.command ? std::get_if<native_order::MatchRejectedEvent>(&*row.command) : nullptr;
        dear += end && end->reason == native_order::MatchRejectReason::InitialMargin;
    }
    const auto& consumer = NativeExecutionConsumer::bound(host);
    const auto fills = static_cast<std::uint64_t>(count - 2);
    const auto work = consumer.fill_work();
    if (!host.refused && dear == static_cast<std::uint64_t>(count / 4) && consumer.applied_event_count() == fills
        && host.verdicts == fills && !work.looks && !work.terms) return true;
    std::fprintf(stderr, "%d bars: %d calls refused, %llu orders too dear, want %d, %llu fills and %llu verdicts, "
                 "want %llu, %llu questions for an age and %llu for terms, want 0 %s\n", count, host.refused,
                 static_cast<unsigned long long>(dear), count / 4,
                 static_cast<unsigned long long>(consumer.applied_event_count()),
                 static_cast<unsigned long long>(host.verdicts), static_cast<unsigned long long>(fills),
                 static_cast<unsigned long long>(work.looks), static_cast<unsigned long long>(work.terms),
                 host.last_error().c_str());
    return false;
}

}  // namespace

int main() {
    bool good = true;
    for (const int count : {100, 400}) {
        good &= once_a_fill<TurnHost>(count, 0);
        good &= once_a_fill<AskedHost>(count, 1);
        good &= unheard_without_a_picture(count);
        good &= not_asked_at_the_open(count);
        good &= own_order_handed_on(count);
        good &= bound_without_a_step(count);
        good &= long_rows_ask_for_files(count);
        good &= counted_once_in_steps(count);
        good &= children_read_it_in_place(count);
        good &= only_the_verdict_is_asked(count);
    }
    return good ? 0 : 1;
}
