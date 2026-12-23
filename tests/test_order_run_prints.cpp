// The prints of live bars, one by one, through the driver of a native program. At
// every print it has to trade, look and calculate in this order. It looks at "each
// price that is walked and each closing calculation" (observe_native_halt, engine.hpp):
// where a minute ends once more, behind the calculation at its price.
//
// Derived, not measured: made-up prices, a tick of 1 and orders of whole units. A
// row is written for a buyer, in ticks from 100, and played a second time for a
// seller with the prices mirrored there.
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>

#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace r4_test;
using pineforge::order_machine::Price;

struct Event {
    std::string what; // the order that trades, or one of the three words below
    double price;
    double units = 0;

    bool operator==(const Event& other) const {
        return what == other.what && price == other.price && units == other.units;
    }
};

Event looks(double price) { return {"looks", price}; }
Event calculates(double price) { return {"calculates", price}; }
Event closes(double price) { return {"closes", price}; }

// Whoever trades for the program.
struct Orders {
    virtual ~Orders() = default;
    virtual void send(const std::string& name, double units, Price price = {}) = 0;
    virtual void cancel(const std::string& name) = 0;
};

// Prints and minutes count from 0.
struct Program {
    std::function<void(Orders&, int print)> calculates;
    std::function<void(Orders&, int minute)> closes; // where a minute ends
    std::function<void(Orders&, const std::string& order)> hears; // of a fill
    std::function<void(Orders&, int print)> before; // ahead of a minute's later prints
};

// When it calculates beside the end of a minute, and if its orders trade there.
struct When {
    bool after_fills = false;
    bool every_print = true;
    bool on_close = false;
};

// The prints of each minute. One without any is quiet.
using Minutes = std::vector<std::vector<double>>;

class Walk final : public Orders {
    struct Strategy final : r4_test::Host {
        explicit Strategy(Walk& walk) : walk_(walk) {}
        Walk& walk_;
        bool live_ = false;

        void on_native_recalculate(const Bar& bar, const NativeDecisionContext&, NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent*) override {
            if (live_) walk_.run_program(bar.close, reason == NativeCalculationReason::BarClose);
        }
        void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
            const auto& request = fill.request();
            const bool bought = std::get<no::Transact>(request.intent).signed_units > 0;
            walk_.log_fill(request.label, fill.resolved_price, bought,
                           std::abs(fill.opened_units) + fill.closed_units);
            if (walk_.program_.hears) walk_.program_.hears(walk_, request.label);
        }
        void observe_native_halt(double price, double) override {
            if (live_) walk_.log_.push_back(looks(walk_.ticks(price)));
        }
    } strategy_{*this};
    const Program& program_;
    NativeRunSpec setup_ = spec("prints");
    std::map<std::string, no::RequestHandle> sent_;
    int print_ = 0, minute_ = 0;

    double at(double ticks) const { return 100 + side_ * ticks; }
    double ticks(double price) const { return side_ * (price - 100); }
    void log_fill(const std::string& order, double price, bool bought, double units) {
        log_.push_back({order, ticks(price), bought == (side_ > 0) ? units : -units});
    }
    void run_program(double price, bool closing) {
        log_.push_back(closing ? closes(ticks(price)) : calculates(ticks(price)));
        if (!closing && program_.calculates) program_.calculates(*this, print_);
        if (closing && program_.closes) program_.closes(*this, minute_++);
    }

public:
    const int side_; // 1 for the buyer, -1 for the seller
    std::vector<Event> log_;

    Walk(int side, const Program& program, When when) : program_(program), side_(side) {
        using Trigger = NativeCalculationTrigger;
        setup_.price_tick = 1;
        setup_.quantity_grid = 1;
        if (when.after_fills) setup_.calculation = setup_.calculation | Trigger::EachStopWithFills;
        if (when.every_print) setup_.calculation = setup_.calculation | Trigger::EachPoint;
        setup_.close_execution = when.on_close ? NativeCloseExecution::AfterCalculation
                                               : NativeCloseExecution::NextEligiblePoint;
    }

    void send(const std::string& name, double units, Price price) override {
        auto request = tx(side_ * units, name.c_str());
        if (price.kind == Price::Stop) request.trigger = no::Stop{at(price.level)};
        if (price.kind == Price::Limit) request.trigger = no::Limit{at(price.level)};
        sent_[name] = put(strategy_, request);
    }
    void cancel(const std::string& name) override {
        REQUIRE(strategy_.cancel(sent_.at(name)).status == no::CancelStatus::Cancelled);
    }

    // A minute ends when the clock or a later print has passed it.
    void play(const Minutes& minutes) {
        const Bar before{100, 100, 100, 100, 1, T};
        REQUIRE(strategy_.configure_native(setup_).status == NativeSetupStatus::Applied);
        REQUIRE(strategy_.stream_begin(&before, 1, "1", "1"));
        strategy_.live_ = true;
        std::int64_t opens = T;
        for (const auto& prints : minutes) {
            opens += 60000;
            for (std::size_t i = 0; i < prints.size(); ++i, ++print_) {
                if (i && program_.before) program_.before(*this, print_);
                REQUIRE(strategy_.stream_push_tick(
                    {opens + std::int64_t(i) * 1000, std::uint64_t(print_) + 1, at(prints[i]), 1}));
            }
        }
        REQUIRE(strategy_.stream_advance_time(opens + 60000));
        REQUIRE(strategy_.stream_end(false));
        CHECK(strategy_.last_error().empty());
        CHECK(strategy_.native_state().kind == NativeLifecycleKind::Completed);
    }
};

void play(int line, const Minutes& minutes, When when, const Program& program,
          const std::vector<Event>& expected) {
    for (const int side : {1, -1}) {
        Walk walk(side, program, when);
        walk.play(minutes);
        ++checks;
        if (walk.log_ == expected) continue;
        ++failures;
        std::cerr << "FAIL " << scenario << " line " << line << (side > 0 ? " buyer" : " seller") << '\n';
        for (const auto& event : expected)
            std::cerr << "  expected " << event.what << ' ' << event.price << ' ' << event.units << '\n';
        for (const auto& event : walk.log_)
            std::cerr << "  observed " << event.what << ' ' << event.price << ' ' << event.units << '\n';
    }
}

void gaps() {
    Program program;
    program.calculates = [](Orders& orders, int print) {
        if (print == 0) {
            orders.send("market", 1);
            orders.send("stop", 1, {Price::Stop, 3});
            orders.send("limit", 1, {Price::Limit, -2});
        }
        if (print == 2) orders.send("take", -3, {Price::Limit, -1});
    };
    play(__LINE__, {{0, 5, -4, 2}}, {}, program,
         {looks(0), calculates(0),
          // The next print. It has jumped over the stop at 3.
          {"market", 5, 1}, {"stop", 5, 1}, looks(5), calculates(5),
          // The limit has seen the print at 5: from there to -4 it trades at its level.
          {"limit", -2, 1}, looks(-4), calculates(-4),
          // Sent at -4. The first print it sees has jumped over -1 and is its price.
          {"take", 2, -3}, looks(2), calculates(2),
          closes(2), looks(2)});
}

// What a fill makes the program send waits for the next print, also where its price
// is there already. The first print after it has jumped over the limit at 2.
void orders_from_a_notice() {
    Program program;
    program.calculates = [](Orders& orders, int print) {
        if (print == 0) orders.send("first", 1);
    };
    program.hears = [](Orders& orders, const std::string& order) {
        if (order != "first") return;
        orders.send("next", 1);
        orders.send("near", 1, {Price::Limit, 2});
        orders.send("here", 1, {Price::Limit, 4});
    };
    play(__LINE__, {{0, 3, 1, 4}}, {}, program,
         {looks(0), calculates(0),
          {"first", 3, 1}, looks(3), calculates(3),
          {"next", 1, 1}, {"near", 1, 1}, {"here", 1, 1}, looks(1), calculates(1),
          looks(4), calculates(4),
          closes(4), looks(4)});
}

void cancel_between_two_prints() {
    Program program;
    program.calculates = [](Orders& orders, int print) {
        if (print) return;
        orders.send("stop", 1, {Price::Stop, 3});
        orders.send("limit", 1, {Price::Limit, -2});
    };
    program.before = [](Orders& orders, int print) {
        if (print == 2) orders.cancel("stop");
    };
    play(__LINE__, {{0, 1, 5, -3}}, {}, program,
         {looks(0), calculates(0), looks(1), calculates(1),
          looks(5), calculates(5), // past the stop that is gone
          {"limit", -2, 1}, looks(-3), calculates(-3),
          closes(-3), looks(-3)});
}

// Which price a limit gets: "A print beyond a waiting limit fills it at that better
// price if it opens a bar or is the first price the limit meets; a later print that
// jumps over the limit fills it at the limit's own price" (docs/pages/native-engine.md,
// "Batch OHLCV vs ticks vs quiet").

// Sent where minute 0 closes. The print that opens the next minute, at 3, falls short of
// the limit at -2, and the one at -4 jumps over it. Before a bar's first print counted
// like every other, it traded at -4.
void first_print_falls_short() {
    Program program;
    program.closes = [](Orders& orders, int minute) {
        if (minute == 0) orders.send("limit", 1, {Price::Limit, -2});
    };
    play(__LINE__, {{0, 2}, {3, -4}}, {}, program,
         {looks(0), calculates(0), looks(2), calculates(2), closes(2), looks(2),
          looks(3), calculates(3),
          {"limit", -2, 1}, looks(-4), calculates(-4),
          closes(-4), looks(-4)});
}

// The limit has met the print at 2. The next one opens a bar beyond it.
void next_minute_opens_beyond_the_limit() {
    Program program;
    program.calculates = [](Orders& orders, int print) {
        if (print == 0) orders.send("limit", 1, {Price::Limit, -2});
    };
    play(__LINE__, {{0, 2}, {-4}}, {}, program,
         {looks(0), calculates(0), looks(2), calculates(2), closes(2), looks(2),
          {"limit", -4, 1}, looks(-4), calculates(-4),
          closes(-4), looks(-4)});
}

// The fill at a minute's first print sends the limit at 2. That print is not after its
// call. The one at 1 is the first it meets.
void sent_at_a_first_print() {
    Program program;
    program.closes = [](Orders& orders, int minute) {
        if (minute == 0) orders.send("market", 1);
    };
    program.hears = [](Orders& orders, const std::string& order) {
        if (order == "market") orders.send("limit", 1, {Price::Limit, 2});
    };
    play(__LINE__, {{0}, {3, 1}}, {}, program,
         {looks(0), calculates(0), closes(0), looks(0),
          {"market", 3, 1}, looks(3), calculates(3),
          {"limit", 1, 1}, looks(1), calculates(1),
          closes(1), looks(1)});
}

// The next minute opens at 6, past the stop at 4.
void next_minute(bool on_close) {
    Program program;
    program.closes = [](Orders& orders, int minute) {
        if (minute) return;
        orders.send("market", 1);
        orders.send("stop", 1, {Price::Stop, 4});
    };
    When when;
    when.on_close = on_close;
    std::vector<Event> expected{looks(0), calculates(0), looks(2), calculates(2), closes(2), looks(2)};
    const auto add = [&](std::vector<Event> events) {
        expected.insert(expected.end(), events.begin(), events.end());
    };
    if (on_close) add({{"market", 2, 1}, looks(2)});
    else add({{"market", 6, 1}});
    add({{"stop", 6, 1}, looks(6), calculates(6), looks(1), calculates(1), closes(1), looks(1)});
    if (on_close) add({looks(1)});
    play(__LINE__, {{0, 2}, {6, 1}}, when, program, expected);
}

// Nobody trades in the second minute. It opens at the last price for the market
// order and the limit. The stop at 1 waits for a print, and so does a calculation
// at every print. One after fills comes.
void quiet_minute(bool after_fills) {
    Program program;
    program.closes = [](Orders& orders, int minute) {
        if (minute) return;
        orders.send("market", 1);
        orders.send("limit", 1, {Price::Limit, 3});
        orders.send("stop", 1, {Price::Stop, 1});
    };
    When when;
    when.after_fills = after_fills;
    when.every_print = !after_fills;
    std::vector<Event> expected;
    const auto stand = [&](double price, bool calculation) {
        expected.push_back(looks(price));
        if (calculation) expected.push_back(calculates(price));
    };
    const auto end = [&](double price) {
        expected.push_back(closes(price));
        expected.push_back(looks(price));
    };
    stand(0, !after_fills);
    stand(2, !after_fills);
    end(2);
    expected.push_back({"market", 2, 1});
    expected.push_back({"limit", 2, 1});
    stand(2, after_fills);
    end(2);
    expected.push_back({"stop", 5, 1});
    stand(5, true);
    end(5);
    play(__LINE__, {{0, 2}, {}, {5}}, when, program, expected);
}
} // namespace

int main() {
    test("gaps", gaps);
    test("orders from a notice", orders_from_a_notice);
    test("cancel between two prints", cancel_between_two_prints);
    test("a bar's first print falls short of a limit", first_print_falls_short);
    test("the next minute opens beyond a limit", next_minute_opens_beyond_the_limit);
    test("a limit sent at a bar's first print", sent_at_a_first_print);
    test("next minute", [] { next_minute(false); });
    test("next minute, orders at the close", [] { next_minute(true); });
    test("quiet minute", [] { quiet_minute(false); });
    test("quiet minute, calculation after fills", [] { quiet_minute(true); });
    return failures ? 1 : 0;
}
