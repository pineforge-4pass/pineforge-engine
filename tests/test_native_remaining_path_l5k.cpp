// A35 pure-native witnesses for births on the unconsumed suffix of an OHLC path.
// No generated source host or adapter participates.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <array>

using namespace r4_test;

namespace {

std::vector<no::ExecutionAppliedEvent> fills_for(
        const Host& host, const no::RequestHandle& handle) {
    auto applied = events<no::ExecutionAppliedEvent>(host);
    applied.erase(std::remove_if(applied.begin(), applied.end(),
        [&](const no::ExecutionAppliedEvent& event) {
            return event.handle() != handle;
        }), applied.end());
    return applied;
}

void callback_born_stop_continues_inflight_segment() {
    Host host;
    no::RequestHandle parent;
    no::RequestHandle child;

    host.calculation = [&](Host& current) {
        if (current.calculations != 1) return;
        auto request = tx(-1.0, "mid-segment-parent");
        request.trigger = no::Limit{105.0};
        parent = put(current, request);
    };
    host.notification = [&](Host& current, const no::ExecutionAppliedEvent& event) {
        if (event.handle() != parent || child.incarnation != 0) return;
        auto request = reduce(1.0, "callback-born-stop");
        request.owner = no::BindOpening{parent, event.cycle_after};
        request.trigger = no::Stop{108.0};
        child = put(current, request);
    };

    REQUIRE(host.configure_native(spec("l5k-inflight-suffix")).status
            == NativeSetupStatus::Applied);
    const std::array<Bar, 2> bars{{
        {100.0, 100.0, 100.0, 100.0, 1.0, T},
        // Low-first path: O100 -> L99 -> H110 -> C105. The short parent
        // fills at 105 on the rising segment; its callback-born buy stop must
        // continue that segment from 105 and reach 108 before H110.
        {100.0, 110.0, 99.0, 105.0, 1.0, T + 60000},
    }};
    host.run(bars.data(), static_cast<int>(bars.size()));

    const auto parent_fills = fills_for(host, parent);
    const auto child_fills = fills_for(host, child);
    REQUIRE(parent_fills.size() == 1);
    REQUIRE(child_fills.size() == 1);
    CHECK(parent_fills[0].cursor.point.path_phase == NativePathPhase::High);
    CHECK(child_fills[0].cursor.point.path_phase == NativePathPhase::High);
    CHECK(child_fills[0].cursor.point.ordinal == parent_fills[0].cursor.point.ordinal);
    CHECK(child_fills[0].cursor.t > parent_fills[0].cursor.t);
    near(parent_fills[0].raw_price, 105.0);
    near(child_fills[0].raw_price, 108.0);
    CHECK(parent_fills[0].ordinal < child_fills[0].ordinal);
    CHECK(host.physical_position().signed_units == 0.0);
    completed(host);
}

void print_end_born_stop_continues_inflight_segment() {
    struct Book final : Host {
        no::RequestHandle parent, child;
        void on_native_print_end(const NativeDecisionContext&) override {
            if (child.incarnation) return;
            const auto point = current_execution_point();
            REQUIRE(point && point->price == 105);
            auto request = reduce(1.0, "callback-born-stop");
            request.owner = no::BindOpening{parent, cycle()};
            request.trigger = no::Stop{108.0};
            child = put(*this, request);
        }
    } host;

    host.calculation = [&](Host& current) {
        if (current.calculations != 1) return;
        auto request = tx(-1.0, "mid-segment-parent");
        request.trigger = no::Limit{105.0};
        host.parent = put(current, request);
    };

    REQUIRE(host.configure_native(spec("l5k-inflight-suffix")).status
            == NativeSetupStatus::Applied);
    const std::array<Bar, 2> bars{{
        {100.0, 100.0, 100.0, 100.0, 1.0, T},
        // Low-first path: O100 -> L99 -> H110 -> C105. The short parent
        // fills at 105 on the rising segment; its callback-born buy stop must
        // continue that segment from 105 and reach 108 before H110.
        {100.0, 110.0, 99.0, 105.0, 1.0, T + 60000},
    }};
    host.run(bars.data(), static_cast<int>(bars.size()));

    const auto parent_fills = fills_for(host, host.parent);
    const auto child_fills = fills_for(host, host.child);
    REQUIRE(parent_fills.size() == 1);
    REQUIRE(child_fills.size() == 1);
    CHECK(parent_fills[0].cursor.point.path_phase == NativePathPhase::High);
    CHECK(child_fills[0].cursor.point.path_phase == NativePathPhase::High);
    CHECK(child_fills[0].cursor.point.ordinal == parent_fills[0].cursor.point.ordinal);
    CHECK(child_fills[0].cursor.t > parent_fills[0].cursor.t);
    CHECK(parent_fills[0].raw_price == 105.0);
    CHECK(child_fills[0].raw_price == 108.0);
    CHECK(parent_fills[0].ordinal < child_fills[0].ordinal);
    CHECK(host.physical_position().signed_units == 0.0);
    completed(host);
}

// The native engine page: a fill's event names the leg on which it was booked.
// A reply to the open, the high or the low trades first at the start of the
// next leg and names that leg, at position 0. A reply to the close has no leg
// left: "Behind a bar's closing calculation only market orders trade: an order
// at a price has its first turn at the next opening." The replies are limits
// that are good at once: a market order sent from a notice waits for the next
// opening or the round behind the closing calculation.
void a_reply_names_the_leg_it_trades_on() {
    Host host;
    host.beginning = [](Host& h) {
        put(h, tx(1, "open"));
        auto low = tx(1, "low");
        low.trigger = no::Limit{95};
        put(h, low);
        auto high = tx(1, "high");
        high.trigger = no::Stop{110};
        put(h, high);
    };
    host.notification = [](Host& h, const no::ExecutionAppliedEvent& event) {
        const std::string label = event.request().label;
        if (label.rfind("after ", 0) == 0) return;
        auto reply = tx(1, ("after " + label).c_str());
        reply.trigger = no::Limit{200};
        put(h, reply);
        if (label != "high") return;
        // Sent at the high, this one is first reached at the close.
        auto close = tx(1, "close");
        close.trigger = no::Limit{105};
        put(h, close);
    };
    REQUIRE(host.configure_native(spec("reply-names-its-leg")).status == NativeSetupStatus::Applied);
    // The path is 100, 95, 110, 105. The next bar stands still.
    const Bar bars[] = {{100, 110, 95, 105, 1, T}, {105, 105, 105, 105, 1, T + 60000}};
    host.run(bars, 2);
    completed(host);

    using Phase = NativePathPhase;
    using Source = NativePriceProvenance;
    const struct {
        const char* answered;
        Phase point, leg;
        Source source;
        std::int64_t time;
        double price;
    } replies[] = {
        {"open", Phase::Open, Phase::Low, Source::Confirmed, T, 100},
        {"low", Phase::Low, Phase::High, Source::Confirmed, T, 95},
        {"high", Phase::High, Phase::Close, Source::Confirmed, T + 60000, 110},
        // expectation corrected: Close, AfterCalculationClose -> Open, ModeledOHLCOpen, because
        // behind the calculation "only market orders trade" (page), as in version 1.16.0.
        {"close", Phase::Close, Phase::Open, Source::ModeledOHLCOpen, T + 60000, 105},
    };
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2 * std::size(replies));
    for (std::size_t i = 0; i < std::size(replies); ++i) {
        const auto& want = replies[i];
        const auto& answered = fills[2 * i];
        const auto& reply = fills[2 * i + 1];
        CHECK(answered.request().label == want.answered);
        CHECK(answered.cursor.point.path_phase == want.point && answered.raw_price == want.price);
        CHECK(reply.request().label == "after " + answered.request().label);
        CHECK(reply.cursor.point.path_phase == want.leg && reply.raw_price == want.price);
        CHECK(reply.cursor.point.provenance == want.source);
        CHECK(reply.effective_time_ms() == want.time);
        CHECK(reply.cursor.t == 0);
    }
}

void waiting_bracket_child_reaches_next_segment() {
    Host host;
    no::RequestHandle parent;
    no::RequestHandle child;

    host.calculation = [&](Host& current) {
        if (current.calculations != 1) return;
        auto opening = tx(1.0, "priced-parent");
        opening.trigger = no::Limit{95.0};
        parent = put(current, opening);

        no::Request bracket{no::Reduce{no::OwnerOpenedUnits{}},
                            "waiting-bracket-child", ""};
        bracket.owner = no::WaitForApplied{parent};
        bracket.trigger = no::Limit{96.0};
        child = put(current, bracket);
    };

    REQUIRE(host.configure_native(spec("l5k-next-segment-child")).status
            == NativeSetupStatus::Applied);
    const std::array<Bar, 2> bars{{
        {100.0, 100.0, 100.0, 100.0, 1.0, T},
        // High-first path: O100 -> H101 -> L90 -> C96. The parent fills at
        // 95 on segment Low; its materialized child reaches 96 on segment Close.
        {100.0, 101.0, 90.0, 96.0, 1.0, T + 60000},
    }};
    host.run(bars.data(), static_cast<int>(bars.size()));

    const auto parent_fills = fills_for(host, parent);
    const auto child_fills = fills_for(host, child);
    REQUIRE(parent_fills.size() == 1);
    REQUIRE(child_fills.size() == 1);
    CHECK(parent_fills[0].cursor.point.path_phase == NativePathPhase::Low);
    CHECK(child_fills[0].cursor.point.path_phase == NativePathPhase::Close);
    CHECK(child_fills[0].cursor.point.ordinal > parent_fills[0].cursor.point.ordinal);
    near(parent_fills[0].raw_price, 95.0);
    near(child_fills[0].raw_price, 96.0);
    CHECK(parent_fills[0].ordinal < child_fills[0].ordinal);
    CHECK(host.physical_position().signed_units == 0.0);
    completed(host);
}

// "An order at a price that is sent inside a stretch of the way, at a price
// already beyond its level, is not traded there; it is met on the rest of that
// stretch at exactly its level, or from the next corner on." (native-engine.md,
// as in version 1.16.0.) A market order waits for the next opening. Offsets
// count from 100, a plus in the position's favour, so a long program and its
// mirror image share every expected line.
struct Sender final : Host {
    int way = 1;              // -1 for the mirror image
    bool calculates = false;  // sends from the calculation after the fill instead of the notice
    bool takes_back = false;  // cancels its reply from the next calculation at a point of the way
    int sent = 0, replies = 1;
    no::Request (*reply)(const Sender&) = nullptr;
    std::function<void(const no::ExecutionAppliedEvent&)> calculated; // in that calculation
    no::RequestHandle newest;
    std::vector<double> held, prices;

    double at(double offset) const { return 100 + way * offset; }
    void answer() {
        held.push_back(physical_position().signed_units * way);
        const auto point = current_execution_point();
        REQUIRE(point);
        prices.push_back((point->price - 100) * way);
        if (sent == replies) return;
        const auto request = reply(*this);
        ++sent;
        newest = put(*this, request);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(fill, context);
        if (!calculates) answer();
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        if (reason == NativeCalculationReason::BarClose) on_native_bar(bar, context);
        else if (calculates && calculated) calculated(*cause);
        else if (calculates) answer();
        else if (takes_back && reason == NativeCalculationReason::Tick && sent) cancel(newest);
    }
    // Every fill in order: its label, its bar and its price as an offset.
    std::string trace() const {
        std::string out;
        for (const auto& fill : events<no::ExecutionAppliedEvent>(*this)) {
            char line[80];
            const double offset = (fill.resolved_price - 100) * way;
            std::snprintf(line, sizeof line, "%s %d %g; ", fill.request().label.c_str(),
                          fill.interval_index(), offset == 0 ? 0 : offset);
            out += line;
        }
        return out;
    }
};

struct Way { double open, best, worst, close; };

Bar bar_of(const Sender& host, const Way& way, int64_t time) {
    const double best = host.at(way.best), worst = host.at(way.worst);
    return {host.at(way.open), std::max(best, worst), std::min(best, worst),
            host.at(way.close), 1, time};
}

NativeRunSpec way_spec(const Sender& host) {
    auto setup = spec("rest-of-the-way");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    if (host.calculates) setup.calculation = NativeCalculationTrigger::BarCloseAndFills;
    return setup;
}

no::Request priced(no::Request request, no::Trigger trigger) {
    request.trigger = std::move(trigger);
    return request;
}
no::Trigger at_the_open(const Sender&) { return no::Market{}; }
no::Trigger by_a_limit(const Sender& host) { return no::Limit{host.at(-2)}; }
no::Trigger by_a_stop(const Sender& host) { return no::Stop{host.at(2)}; }

struct Row {
    const char* name;
    no::Trigger (*entry)(const Sender&);
    Way path;
    int replies;
    no::Request (*reply)(const Sender&);
    const char* want;
};

// The path goes to the nearer of its two far prices first.
constexpr Way falls{0, 0, -8, -8}, rises{0, 8, 0, 8};
constexpr Way rises_then_falls{0, 8, -9, -9}, falls_then_rises{0, 9, -8, 9};

// "expectation corrected" below names the old value. The new one follows from the
// page's sentence above and is what version 1.16.0 trades.
const Row way_rows[] = {
    // The entry trades at -2, on the way from 0 to -8.
    {"stop 3 behind", by_a_limit, falls, 1,  // -2 - 3 = -5
     [](const Sender& h) { return priced(reduce(1, "reply"), no::Stop{h.at(-5)}); },
     "entry 1 -2; reply 1 -5; "},
    // The limit at -6 is good already where the stop at -5 is met, and the way comes to it.
    // expectation corrected: reply -5 -> -6.
    {"stop-limit 3 and 4 behind", by_a_limit, falls, 1,
     [](const Sender& h) { return priced(reduce(1, "reply"), no::StopLimit{h.at(-5), h.at(-6)}); },
     "entry 1 -2; reply 1 -6; "},
    {"trail 2 behind", by_a_limit, falls, 1,  // it starts at -2, and -2 - 2 = -4
     [](const Sender&) { return priced(reduce(1, "reply"), no::Trail{2}); },
     "entry 1 -2; reply 1 -4; "},
    // -2 is better than its start of -3: it starts where the way comes to -3, and -3 - 2 = -5.
    {"trail with a start that is reached already", by_a_limit, falls, 1,
     [](const Sender& h) { return priced(reduce(1, "reply"), no::Trail{2, h.at(-3)}); },
     "entry 1 -2; reply 1 -5; "},
    // -2 is better than -3, and the way comes to -3.
    // expectation corrected: reply -2 -> -3.
    {"limit that is good already", by_a_limit, falls, 1,
     [](const Sender& h) { return priced(reduce(1, "reply"), no::Limit{h.at(-3)}); },
     "entry 1 -2; reply 1 -3; "},
    // -2 is past -1, and the way doesn't come back to it: the corner, -8.
    // expectation corrected: reply -2 -> -8.
    {"stop that is reached already", by_a_limit, falls, 1,
     [](const Sender& h) { return priced(reduce(1, "reply"), no::Stop{h.at(-1)}); },
     "entry 1 -2; reply 1 -8; "},
    {"close of everything at market", by_a_limit, falls, 1,  // bar 2 opens at -8
     [](const Sender&) { return flat("reply"); },
     "entry 1 -2; reply 2 -8; "},
    {"one more at market", by_a_limit, falls, 1,
     [](const Sender& h) { return tx(h.way, "reply"); },
     "entry 1 -2; reply 2 -8; "},
    {"turn at market", by_a_limit, falls, 1,
     [](const Sender& h) { return no::Request{no::ReverseTo{-1.0 * h.way}, "reply", ""}; },
     "entry 1 -2; reply 2 -8; "},
    {"one more at market from each fill", by_a_limit, falls, 2,  // one for each opening
     [](const Sender& h) { return tx(h.way, "reply"); },
     "entry 1 -2; reply 2 -8; reply 3 -8; "},
    // The first at the corner, -8. There the last stretch has begun, so the second has bar 2's opening.
    // expectation corrected: replies at 1 -2 and 1 -8 -> 1 -8 and 2 -8.
    {"one more by a good limit from each fill", by_a_limit, falls, 2,
     [](const Sender& h) { return priced(tx(h.way, "reply"), no::Limit{h.at(20)}); },
     "entry 1 -2; reply 1 -8; reply 2 -8; "},
    // The entry trades at 2, on the way from 0 to 8.
    {"limit 3 before", by_a_stop, rises, 1,  // 2 + 3 = 5
     [](const Sender& h) { return priced(reduce(1, "reply"), no::Limit{h.at(5)}); },
     "entry 1 2; reply 1 5; "},
    // 2 is better than 1, and the way doesn't come back to it: the corner, 8.
    // expectation corrected: reply 2 -> 8.
    {"limit that is good already, rising", by_a_stop, rises, 1,
     [](const Sender& h) { return priced(reduce(1, "reply"), no::Limit{h.at(1)}); },
     "entry 1 2; reply 1 8; "},
    // 2 is short of 3, and the way comes to 3.
    // expectation corrected: reply 2 -> 3.
    {"stop that is reached already, rising", by_a_stop, rises, 1,
     [](const Sender& h) { return priced(reduce(1, "reply"), no::Stop{h.at(3)}); },
     "entry 1 2; reply 1 3; "},
    // An order that opens is no other: at exactly 5, and at the corner.
    {"one more by a limit that is good already, rising", by_a_stop, rises, 1,
     [](const Sender& h) { return priced(tx(h.way, "reply"), no::Limit{h.at(5)}); },
     "entry 1 2; reply 1 5; "},
    {"one more by a stop that is reached already, rising", by_a_stop, rises, 1,
     [](const Sender& h) { return priced(tx(h.way, "reply"), no::Stop{h.at(1)}); },
     "entry 1 2; reply 1 8; "},
    {"trail 2 behind, rising", by_a_stop, rises_then_falls, 1,  // its best is 8, and 8 - 2 = 6
     [](const Sender&) { return priced(reduce(1, "reply"), no::Trail{2}); },
     "entry 1 2; reply 1 6; "},
    // The entry trades at the open. The trail starts there: 0 - 2 = -2.
    {"trail 2 behind from the open", at_the_open, falls_then_rises, 1,
     [](const Sender&) { return priced(reduce(1, "reply"), no::Trail{2}); },
     "entry 1 0; reply 1 -2; "},
    // Up to 1, down to -8, back to -1. The entry trades at -6 going down, its
    // exit at -4 going back, and what the exit sends at -2 on the same way.
    {"fill on the way to the close",
     [](const Sender& h) -> no::Trigger { return no::Limit{h.at(-6)}; }, {0, 1, -8, -1}, 2,
     [](const Sender& h) {
         return h.sent ? priced(tx(h.way, "again"), no::Stop{h.at(-2)})
                       : priced(reduce(1, "exit"), no::Limit{h.at(-4)});
     },
     "entry 1 -6; exit 1 -4; again 1 -2; "},
};

void compare(const Sender& host, const char* name, const std::string& want) {
    const auto got = host.trace();
    if (got != want)
        std::printf("%s, %s, from the %s: got \"%s\", want \"%s\"\n", name,
                    host.way > 0 ? "long" : "short", host.calculates ? "calculation" : "notice",
                    got.c_str(), want.c_str());
    CHECK(got == want);
    completed(host);
}

void order_from_a_fill_has_the_rest_of_the_way() {
    for (const auto& row : way_rows) for (const int way : {1, -1}) for (const bool calculates : {false, true}) {
        Sender host;
        host.way = way;
        host.calculates = calculates;
        host.reply = row.reply;
        host.replies = row.replies;
        host.calculation = [&](Host& current) {
            if (current.calculations == 1) put(current, priced(tx(way, "entry"), row.entry(host)));
        };
        REQUIRE(host.configure_native(way_spec(host)).status == NativeSetupStatus::Applied);
        const double close = row.path.close;
        const Way still{0, 0, 0, 0}, after{close, close, close, close};
        const Bar bars[] = {bar_of(host, still, T), bar_of(host, row.path, T + 60000),
                            bar_of(host, after, T + 120000), bar_of(host, after, T + 180000)};
        host.run(bars, 4);
        compare(host, row.name, row.want);
    }
}

// "Each stretch begins with a look at its first price" (native-engine.md), and
// the calculation at the corner comes before that look, as in version 1.16.0.
// The stop at -1 is sent at -2 on the way to -8. The calculation at -8 takes it
// back, so it never trades.
void a_corner_calculates_before_the_next_stretch() {
    for (const int way : {1, -1}) {
        Sender host;
        host.way = way;
        host.takes_back = true;
        host.reply = [](const Sender& h) { return priced(reduce(1, "reply"), no::Stop{h.at(-1)}); };
        host.calculation = [&](Host& current) {
            if (current.calculations == 1) put(current, priced(tx(way, "entry"), by_a_limit(host)));
        };
        auto setup = way_spec(host);
        setup.calculation = NativeCalculationTrigger::EveryModeledPoint;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar bars[] = {bar_of(host, {0, 0, 0, 0}, T), bar_of(host, falls, T + 60000)};
        host.run(bars, 2);
        compare(host, "the corner's calculation", "entry 1 -2; ");
        CHECK(host.physical_position().signed_units == way);
    }
}

// Two orders trade at -2. "The program hears of each fill in on_native_applied
// before the next order is taken, also between two halts", and calculates on it
// there (docs/pages/native-engine.md). A stop from the first hook covers all
// three units at -5.
void fills_at_one_price_are_heard_one_by_one() {
    for (const int way : {1, -1}) for (const bool calculates : {false, true}) {
        Sender host;
        host.way = way;
        host.calculates = calculates;
        host.reply = [](const Sender& h) { return priced(flat("reply"), no::Stop{h.at(-5)}); };
        host.calculation = [&](Host& current) {
            if (current.calculations != 1) return;
            put(current, priced(tx(way, "one"), no::Limit{host.at(-2)}));
            put(current, priced(tx(2 * way, "two"), no::Limit{host.at(-2)}));
        };
        REQUIRE(host.configure_native(way_spec(host)).status == NativeSetupStatus::Applied);
        const Bar bars[] = {bar_of(host, {0, 0, 0, 0}, T), bar_of(host, falls, T + 60000)};
        host.run(bars, 2);
        compare(host, "two fills at one price", "one 1 -2; two 1 -2; reply 1 -5; ");
        CHECK((host.held == std::vector<double>{1, 1 + 2, 0}));
        CHECK((host.prices == std::vector<double>{-2, -2, -5}));
    }
}

// The last smaller bar goes from 0 to -6 and back to -4, the chart's own bar
// closes at -5. The exit trades at -4 and is heard there. A limit at -4.5 from
// its fill waits for bar 2, which opens at -5: the chart's own close "is then no
// price for a program's orders" (native-engine.md, "Sub-bars").
void fill_at_the_last_smaller_close_is_heard_before_the_chart_close() {
    for (const int way : {1, -1}) for (const bool calculates : {false, true}) {
        Sender host;
        host.way = way;
        host.calculates = calculates;
        host.replies = 2;
        host.reply = [](const Sender& h) {
            return h.sent ? priced(tx(h.way, "again"), no::Limit{h.at(-4.5)})
                          : priced(reduce(1, "exit"), no::Limit{h.at(-4)});
        };
        host.calculation = [&](Host& current) {
            if (current.calculations == 1) put(current, priced(tx(way, "entry"), no::Limit{host.at(-6)}));
        };
        auto setup = way_spec(host);
        setup.input_tf = setup.script_tf = "3";
        IntrabarPath::lower_tf path;
        path.tf = "1";
        const Way still{0, 0, 0, 0}, after{-5, -5, -5, -5};
        for (int i = 0; i < 9; ++i)
            path.bars.push_back(bar_of(host, i < 5 ? still : i == 5 ? Way{0, 0, -6, -4} : after, T + i * 60000));
        setup.intrabar.value = path;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar bars[] = {bar_of(host, still, T), bar_of(host, {0, 0, -6, -5}, T + 180000),
                            bar_of(host, after, T + 360000)};
        host.run(bars, 3);
        // expectation corrected: again 1 -5 -> again 2 -5, because "what stands or
        // is sent there has its next look at the next opening".
        compare(host, "last smaller close", "entry 1 -6; exit 1 -4; again 2 -5; ");
        REQUIRE(host.prices.size() > 1);
        CHECK(host.prices[1] == -4);
    }
}

// "What a notice sends at the end of a stretch, at a corner or at the bar's close,
// has one look there, as at every halt on the way: a close takes the lots that are
// held or ends, and a trail without a start begins with that price. The same holds for
// the notice of an order that trades where a stretch begins." (native-engine.md, as in
// version 1.16.0.)
struct EndRow {
    const char* name;
    Way path[3];
    void (*open)(Sender&);                             // from the first calculation
    void (*answer)(Sender&, const std::string& label); // from the notice of each fill
    const char* want;
    double held;
    std::size_t ended; // the closes that found nothing to close
};

const EndRow end_rows[] = {
    // The exit trades at the corner: its best is 5, and 5 - 3 = 2. Nothing is held then, so
    // the close ends there, ahead of the lot that is bought where the next stretch begins.
    {"a close with nothing held", {{4, 4, 4, 4}, {4, 5, 2, 3}, {3, 6, -1, 0}},
     [](Sender& h) {
         put(h, tx(h.way, "entry"));
         put(h, priced(reduce(1, "exit"), no::Trail{3}));
     },
     [](Sender& h, const std::string& label) {
         if (label != "exit") return;
         put(h, priced(tx(h.way, "again"), no::Stop{h.at(-1)}));
         put(h, priced(reduce(1, "close"), no::Trail{2}));
     },
     "entry 1 4; exit 1 2; again 1 2; ", 1, 1},
    // The close takes the entry's lot at the corner, 1. The limit is good already and turns
    // the position where the next stretch begins, so the close is gone with its lot.
    {"a close ahead of a turn", {{-4, -4, -4, -4}, {-4, 1, -4, -1}, {-1, 6, -2, 5}},
     [](Sender& h) { put(h, priced(tx(h.way, "entry"), no::Stop{h.at(1)})); },
     [](Sender& h, const std::string& label) {
         if (label != "entry") return;
         put(h, priced(tx(-2 * h.way, "turn"), no::Limit{h.at(-3)}));
         put(h, priced(reduce(1, "close"), no::Trail{1, h.at(5)}));
     },
     "entry 1 1; turn 1 1; ", -1, 0},
    // The limit behind the stop trades where the bar closes, at -0.25. The trail begins there,
    // the next opening of -0.5 is no better, and -0.25 - 0.75 = -1.
    {"a trail at the bar's close",
     {{-1.25, -1.25, -1.25, -1.25}, {-1.25, 0, -2, -0.25}, {-0.5, 1.5, -1, 1}},
     [](Sender& h) { put(h, priced(tx(h.way, "entry"), no::StopLimit{h.at(0), h.at(-0.25)})); },
     [](Sender& h, const std::string& label) {
         if (label == "entry") put(h, priced(reduce(1, "close"), no::Trail{0.75}));
     },
     "entry 1 -0.25; close 2 -1; ", 0, 0},
    // The same entry with two units. The exit knows 1 from before, so its stop, 1 - 0.5 = 0.5,
    // is met at that close already. The trail that is sent behind it begins there, too.
    {"a second look at the bar's close",
     {{-1.25, -1.25, -1.25, -1.25}, {-1.25, 0, -2, -0.25}, {-0.5, 1.5, -1, 1}},
     [](Sender& h) { put(h, priced(tx(2 * h.way, "entry"), no::StopLimit{h.at(0), h.at(-0.25)})); },
     [](Sender& h, const std::string& label) {
         if (label == "entry") put(h, priced(reduce(1, "exit"), no::Trail{0.5, {}, {}, h.at(1)}));
         if (label == "exit") put(h, priced(reduce(1, "close"), no::Trail{0.75}));
     },
     "entry 1 -0.25; exit 1 -0.25; close 2 -1; ", 0, 0},
    // The limit sent at the opening trades where the first stretch begins, at 0. The trail
    // begins there, and 0 - 2 = -2.
    {"a trail where a stretch begins", {{0, 0, 0, 0}, falls_then_rises, {9, 9, 9, 9}},
     [](Sender& h) { put(h, tx(h.way, "entry")); },
     [](Sender& h, const std::string& label) {
         if (label == "entry") put(h, priced(tx(h.way, "more"), no::Limit{h.at(20)}));
         if (label == "more") put(h, priced(reduce(1, "close"), no::Trail{2}));
     },
     "entry 1 0; more 1 0; close 1 -2; ", 1, 0},
};

void a_notice_where_a_stretch_ends_has_a_look() {
    for (const auto& row : end_rows) for (const int way : {1, -1}) for (const int minutes : {1, 3})
    for (const bool calculates : {false, true}) {
        Sender host;
        host.way = way;
        host.calculates = calculates;
        host.replies = 0;
        host.calculation = [&](Host& current) {
            if (current.calculations == 1) row.open(host);
        };
        // The calculation comes right behind the notice of the same fill.
        const auto answer = [&](const no::ExecutionAppliedEvent& fill) { row.answer(host, fill.request().label); };
        if (calculates) host.calculated = answer;
        else host.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) { answer(fill); };
        // Of three smaller bars two stand still at the opening, and the last goes the whole way.
        IntrabarPath::lower_tf path;
        path.tf = "1";
        std::vector<Bar> bars;
        for (const auto& bar : row.path) {
            const int64_t time = T + int64_t(bars.size()) * minutes * 60000;
            const Way still{bar.open, bar.open, bar.open, bar.open};
            for (int i = 1; i <= minutes; ++i)
                path.bars.push_back(bar_of(host, i < minutes ? still : bar, time + (i - 1) * 60000));
            bars.push_back(bar_of(host, bar, time));
        }
        auto setup = way_spec(host);
        if (minutes > 1) {
            setup.input_tf = setup.script_tf = "3";
            setup.intrabar.value = path;
        }
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        compare(host, row.name, row.want);
        CHECK(host.physical_position().signed_units == way * row.held);
        CHECK(events<no::NoEffectEvent>(host).size() == row.ended);
    }
}

}  // namespace

int main() {
    test("a reply names the leg it trades on", a_reply_names_the_leg_it_trades_on);
    test("callback-born stop continues in-flight segment",
         callback_born_stop_continues_inflight_segment);
    test("print-end-born stop continues in-flight segment",
         print_end_born_stop_continues_inflight_segment);
    test("waiting bracket child reaches next segment",
         waiting_bracket_child_reaches_next_segment);
    test("order from a fill has the rest of the way", order_from_a_fill_has_the_rest_of_the_way);
    test("a corner calculates before the next stretch", a_corner_calculates_before_the_next_stretch);
    test("fills at one price are heard one by one", fills_at_one_price_are_heard_one_by_one);
    test("fill at the last smaller close is heard before the chart close",
         fill_at_the_last_smaller_close_is_heard_before_the_chart_close);
    test("a notice where a stretch ends has a look", a_notice_where_a_stretch_ends_has_a_look);
    std::printf("L5k native remaining path: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
