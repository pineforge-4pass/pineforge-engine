// What a program's calls and the turns of its orders cost, counted in steps instead of
// seconds.
//
// An order is written once, where it stays: its event in the journal, its row in the
// book, and the machine's order in the queue. A longer run doesn't raise a count for one
// call. Five programs show it. The first turns its position on every bar, the second
// holds a lot and sends its stop and its target anew at every calculation, the third takes
// its entry back at every calculation and sends it again. The fourth is the second one with
// reprice(), which names an order and its new price alone. The fifth closes and enters on
// every bar, each time with a stop and a target that get their prices from the entry's fill,
// and takes these two back on the next one.
//
// Carried: rows of the book and events of a call that were made elsewhere and then moved
// to their place. No call makes one.
//
// Searched: looks for an order by a number that is not one of the last sixteen. These
// programs never need one.
//
// Handed: orders written before they had a place in the queue. No call makes one either.
//
// Texts: labels and comments written into a definition. One that has gone leaves its words to
// a later one, and an order that is sent anew finds its own. A close and an opening that come
// again on every bar, each with a label of its own, find those of an earlier bar. So once a run
// has the few definitions that it needs, no call writes a text, and a longer run has no more of
// them.
//
// Whole: definitions that got all words of a call. An order that is sent for the first time
// has them all to write. One that is sent anew with nothing new but its price finds what it
// said two calls ago and writes only what can differ. So beside the first calls of its orders
// a longer run has no more of them.
//
// Places: definitions that got a place of their own. An order gets one when it is sent for the
// first time. Sent anew with nothing new but its price it keeps the one it has, as long as
// nobody outside the run has seen that. So here, too, a longer run has no more beside the first
// calls. The first reprice() of an order takes one more, and all words with it. The price that
// a fill gives a stop or a target takes none.
//
// Checked: calls whose words were checked one by one. An order at market that stands alone, a
// trade in units or a close of everything, is told by one look and has nothing more to check. A
// new price of an order needs no check either. So only the calls that place an order at a price
// for the first time are checked.
//
// Asked: the journal for the time of a call. How old an order is says the number of its call,
// and the order machine has that. The time counts only where some call has a later one than
// the price, and none of these programs sends such a call.
// expectation corrected: B - 1 -> 0 questions in the third program, because a price no longer
// goes to a waiting order to give it an allowance. Source: native_order.hpp on the allowance,
// "no order keeps it".
// expectation corrected: 1 + 2 * (B - 2) -> 0 questions in the first program and 1 -> 0 in the
// second, because a turn no longer asks what the machine has asked before it. Source:
// docs/pages/native-engine.md on an order's birth, "the turn doesn't ask again".
//
// Counted: the sizes that the calls turned into steps, which only a library built with
// assertions tells. Each program always names one unit, so it is counted in the first call
// and in no other. A close of everything names no size.
//
// Turns sought: orders of a call sought among those about to have their turn, told by the same
// library. Mostly none is about to, so a call that gives an order another price looks for it
// only where some are. A cancel looks once.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

// Counts the work on this thread while it stands.
struct Watch {
    order_action::TradeWork& work;
    order_action::TradeWork* before = std::exchange(order_action::TradeWork::active, &work);
    ~Watch() { order_action::TradeWork::active = before; }
};

class Program : public NativeStrategyHost {
public:
    native_order::WorkingRequestCore::CallWork work;
    order_action::TradeWork sizes;
    std::uint64_t handed = 0, asked = 0, calculations = 0, refused = 0, first = 0, priced = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) final {
        ++calculations;
        {
            const Watch watch{sizes};
            calculate();
        }
        work = NativeExecutionConsumer::bound(*this).request_core().call_work();
        asked = NativeExecutionConsumer::bound(*this).fill_work().looks;
        handed = NativeExecutionConsumer::settlement_book(*this)->handed_orders();
    }

protected:
    using Sent = std::optional<native_order::RequestHandle>;

    virtual void calculate() = 0;
    void market(native_order::OrderIntent intent, const char* label = "market") {
        ++first;
        refused += !submit_market({std::move(intent), label, ""}).handle;
    }
    void send(Sent& sent, const char* label, native_order::OrderIntent intent,
              native_order::Trigger trigger) {
        native_order::Request request{std::move(intent), label, ""};
        request.trigger = std::move(trigger);
        first += !sent;
        priced += !sent;
        sent = sent ? replace(*sent, request).successor : submit(request).handle;
        refused += !sent;
    }
    void price(const Sent& sent, double level) {
        refused += reprice(*sent, level).status != native_order::ReplaceStatus::Replaced;
    }
};

class Turns final : public Program {
    void calculate() override {
        if (side_ != 0) market(execution::Flatten{}, "close");
        side_ = side_ > 0 ? -1 : 1;
        market(order_action::Transact{static_cast<double>(side_)}, "open");
    }

    int side_ = 0;
};

// No price reaches the stop or the target.
class Exits final : public Program {
    void calculate() override {
        if (calculations == 1) return market(order_action::Transact{1.0});
        const native_order::Reduce lot{native_order::ExplicitUnits{1.0}};
        send(stop_, "stop", lot, native_order::Stop{50.0});
        send(target_, "target", lot, native_order::Limit{200.0});
    }

    Sent stop_, target_;
};

// The same, with a price of its own on every bar.
class Prices final : public Program {
    void calculate() override {
        if (calculations == 1) return market(order_action::Transact{1.0});
        if (calculations == 2) {
            const native_order::Reduce lot{native_order::ExplicitUnits{1.0}};
            send(stop_, "stop", lot, native_order::Stop{50.0});
            return send(target_, "target", lot, native_order::Limit{200.0});
        }
        const double step = 0.01 * static_cast<double>(calculations % 5);
        price(stop_, 50.0 + step);
        price(target_, 200.0 - step);
    }

    Sent stop_, target_;
};

// No price reaches the limit.
class Entry final : public Program {
    void calculate() override {
        if (sent_) refused += cancel(*sent_).status != native_order::CancelStatus::Cancelled;
        sent_.reset();
        send(sent_, "entry", order_action::Transact{1.0}, native_order::Limit{50.0});
    }

    Sent sent_;
};

// No price comes so far from the entry's fill. All orders have the same text, so none of them
// finds another one in its place.
class Pairs final : public Program {
    void calculate() override {
        if (calculations > 1) {
            for (const Sent& sent : {stop_, target_})
                refused += !sent || cancel(*sent).status != native_order::CancelStatus::Cancelled;
            market(execution::Flatten{});
        }
        ++first;
        const Sent entry = submit_market({order_action::Transact{1.0}, "market", ""}).handle;
        stop_ = leg(entry, native_order::Stop{}, -50.0);
        target_ = leg(entry, native_order::Limit{}, 50.0);
    }
    Sent leg(const Sent& entry, native_order::Trigger trigger, double distance) {
        ++first;
        ++priced;
        ++refused;
        if (!entry) return {};
        native_order::Request request{native_order::Reduce{native_order::OwnerOpenedUnits{}}, "market", ""};
        request.owner = native_order::WaitForApplied{*entry};
        request.trigger = std::move(trigger);
        request.anchor = native_order::FromOwnerFill{distance};
        const Sent sent = submit(request).handle;
        if (sent) --refused;
        return sent;
    }

    Sent stop_, target_;
};

NativeRunSpec make_spec() {
    NativeRunSpec spec;
    spec.identity.session_key = "call-work";
    spec.identity.run_number = 1;
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.ticker = "CALLS";
    spec.tickerid = "TEST:CALLS";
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

std::vector<Bar> make_bars(std::uint64_t count) {
    std::vector<Bar> bars;
    for (std::uint64_t i = 0; i != count; ++i) {
        const double open = 100.0 + static_cast<double>(i % 7);
        bars.push_back({open, open + 2.0, open - 2.0, open + 1.0, 10.0,
                        1700000040000 + static_cast<std::int64_t>(i) * 60000});
    }
    return bars;
}

int failures = 0;

// The first run of a program leaves these numbers to the next one.
struct Written {
    std::uint64_t texts = 0, whole = 0, places = 0;
};

template <class Case>
void run(const char* name, std::uint64_t count, Written& before) {
    Case program;
    const auto bars = make_bars(count);
    const auto expect = [&](const char* what, std::uint64_t got, std::uint64_t want) {
        if (got == want) return;
        ++failures;
        std::fprintf(stderr, "%s, %llu bars: %s %llu, want %llu %s\n", name,
                     static_cast<unsigned long long>(count), what,
                     static_cast<unsigned long long>(got), static_cast<unsigned long long>(want),
                     program.last_error().c_str());
    };
    const bool ready = program.configure_native(make_spec()).status == NativeSetupStatus::Applied;
    if (ready) program.run(bars.data(), static_cast<int>(count));
    expect("calculations", program.calculations, count);
    expect("refused", program.refused, 0);
    expect("carried", program.work.carried, 0);
    expect("searched", program.work.searched, 0);
    expect("handed", program.handed, 0);
    expect("checked", program.work.checked, program.priced);
    expect("asked", program.asked, 0);
    const std::uint64_t whole = program.work.whole - program.first;
    const std::uint64_t places = program.work.places - program.first;
    if (!before.texts) before = {std::max<std::uint64_t>(program.work.texts, 1), whole, places};
    expect("texts", program.work.texts, before.texts);
    expect("whole beside the first calls", whole, before.whole);
    expect("places beside the first calls", places, before.places);
    // Every call takes a step in the journal, so a library that counts has counted some.
    if (program.sizes.journal_steps) expect("counted", program.sizes.counts, 1);
    // The third program takes one order back and the fifth takes two, but not in the first calculation.
    const std::uint64_t cancels = (std::is_same_v<Case, Entry> ? 1 : std::is_same_v<Case, Pairs> ? 2 : 0)
        * (count - 1);
    if (program.sizes.journal_steps) expect("turns sought", program.sizes.turns_sought, cancels);
}

}  // namespace

int main() {
    Written turns, exits, prices, entries, pairs;
    for (const std::uint64_t count : {100u, 400u}) {
        run<Turns>("a turn on every bar", count, turns);
        run<Exits>("a stop and a target sent anew", count, exits);
        run<Prices>("a stop and a target at another price", count, prices);
        run<Entry>("an entry taken back and sent again", count, entries);
        run<Pairs>("a stop and a target behind each entry", count, pairs);
    }
    return failures ? 1 : 0;
}
