// R5 gap lane N13: the two arm options of native_order::WaitForApplied.
//
// A request that waits for its owner is armed inside the owner's fill
// settlement. Two generic, opt-in facts about that arm were missing, and both
// are what separates "a bracket child placed WITH its entry" from "the same
// close submitted from the entry's fill callback":
//
//   NativeArmFirstMatch  AtArmPrint (default): the armed child is a candidate
//                        at the owner's fill print. AfterArmPrint: the print
//                        that armed it is consumed, a later crossing on that
//                        driver point still matches, from either side, the
//                        next point is ordinary.
//   NativeArmScope       OwnerLot (default): an armed closing child closes the
//                        lot its owner opened. Book: it is bound, at the arm,
//                        to the whole position that fill left -- the authority
//                        an Independent close acquires -- and only then may
//                        it be a HostSized close.
//
// Each option is pinned two ways: against the default (the observable
// difference) and against its TWIN, a host that submits the equivalent
// request from on_native_applied (the semantic definition). The defaults are
// pinned by the unchanged suites; here a default-spelled child is also
// required to keep its continuation identity, and a non-default one to move
// it (the conditional hash folds).
//
// Fail-before: compiled against the previous header closure (engine main
// 683a82f) this unit stops at `error: no member named 'NativeArmFirstMatch' in
// namespace 'pineforge::native_order'`.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>

using namespace r4_test;

namespace {

constexpr std::int64_t kT = 1700000040000LL;

Bar ohlc(int index, double o, double h, double l, double c) {
    return {o, h, l, c, 1.0, kT + static_cast<std::int64_t>(index) * 60000};
}

NativeRunSpec arm_spec(const char* key) {
    NativeRunSpec s = spec(key);
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    return s;
}

struct Row {
    std::int64_t entry_time, exit_time;
    double entry_price, exit_price, qty;
    int open_at_end;
};

bool same_rows(const std::vector<Row>& a, const std::vector<Row>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].entry_time != b[i].entry_time || a[i].exit_time != b[i].exit_time
            || a[i].entry_price != b[i].entry_price || a[i].exit_price != b[i].exit_price
            || a[i].qty != b[i].qty || a[i].open_at_end != b[i].open_at_end) {
            return false;
        }
    }
    return true;
}

struct Outcome {
    std::vector<Row> rows;
    double position = 0.0;
    std::uint64_t continuation = 0;
    bool ok = false;
};

Outcome finish(Host& host) {
    Outcome out;
    out.ok = host.last_error().empty()
        && host.native_state().kind == NativeLifecycleKind::Completed;
    if (!host.last_error().empty()) std::printf("  run error: %s\n", host.last_error().c_str());
    ReportC report{};
    host.fill_report(&report);
    for (int i = 0; i < report.trades_len; ++i) {
        const TradeC& t = report.trades[i];
        out.rows.push_back({t.entry_time, t.exit_time, t.entry_price, t.exit_price, t.qty,
                            t.open_at_end});
    }
    BacktestEngine::free_report(&report);
    out.position = host.physical_position().signed_units;
    out.continuation = host.native_continuation_hash();
    return out;
}

void print_rows(const char* label, const Outcome& out) {
    std::printf("  %-22s position=%g rows=%zu\n", label, out.position, out.rows.size());
    for (const auto& r : out.rows) {
        std::printf("    entry %.17g @%lld  exit %.17g @%lld  qty %.17g open=%d\n", r.entry_price,
                    static_cast<long long>((r.entry_time - kT) / 60000), r.exit_price,
                    static_cast<long long>((r.exit_time - kT) / 60000), r.qty, r.open_at_end);
    }
}

// ── NativeArmFirstMatch ─────────────────────────────────────────────────
// A buy-stop parent crossed INSIDE a rising segment, and a take-profit sell
// limit anchored half a point BELOW the fill: the fill print already
// satisfies it. At the arm print it books that print; after it, the rising
// segment never re-crosses the level, so the first match is the next driver
// point.
std::vector<Bar> first_match_feed() {
    return {
        ohlc(0, 100.0, 100.0, 100.0, 100.0),   // parent + child placed
        ohlc(1, 100.0, 103.0, 100.0, 103.0),   // 101 crossed mid-segment
        ohlc(2, 103.0, 104.0, 102.0, 104.0),
        ohlc(3, 104.0, 104.0, 104.0, 104.0),
    };
}

enum class FirstMatchHost { AtArmPrint, AfterArmPrint, CallbackTwin };

Outcome run_first_match(FirstMatchHost kind, const char* key) {
    Host host;
    no::RequestHandle parent;
    bool placed = false;
    const auto child = [&](no::Owner owner, double level, no::TriggerAnchor anchor) {
        no::Request leg{no::Reduce{no::ExplicitUnits{1.0}}, "tp", ""};
        leg.trigger = no::Limit{level};
        leg.owner = std::move(owner);
        leg.anchor = anchor;
        return leg;
    };
    host.calculation = [&](Host& base) {
        if (placed) return;
        placed = true;
        no::Request entry = tx(1.0, "entry");
        entry.trigger = no::Stop{101.0};
        parent = put(base, entry);
        if (kind == FirstMatchHost::CallbackTwin) return;
        put(base, child(no::WaitForApplied{
                            parent, no::NativeArmVisibility::Working,
                            kind == FirstMatchHost::AfterArmPrint
                                ? no::NativeArmFirstMatch::AfterArmPrint
                                : no::NativeArmFirstMatch::AtArmPrint},
                        0.0, no::FromOwnerFill{-0.5}));
    };
    host.notification = [&](Host& base, const no::ExecutionAppliedEvent& event) {
        if (kind != FirstMatchHost::CallbackTwin || event.handle() != parent) return;
        // The twin: the same limit, born in the owner's fill callback.
        put(base, child(no::Independent{}, event.resolved_price - 0.5, no::Absolute{}));
    };
    REQUIRE(host.configure_native(arm_spec(key)).status == NativeSetupStatus::Applied);
    const auto bars = first_match_feed();
    host.run(bars.data(), static_cast<int>(bars.size()));
    return finish(host);
}

void first_match_after_the_arm_print() {
    const Outcome at = run_first_match(FirstMatchHost::AtArmPrint, "n13-first-at");
    const Outcome after = run_first_match(FirstMatchHost::AfterArmPrint, "n13-first-after");
    const Outcome twin = run_first_match(FirstMatchHost::CallbackTwin, "n13-first-twin");
    print_rows("AtArmPrint", at);
    print_rows("AfterArmPrint", after);
    print_rows("callback twin", twin);
    CHECK(at.ok); CHECK(after.ok); CHECK(twin.ok);
    REQUIRE(at.rows.size() == 1 && after.rows.size() == 1 && twin.rows.size() == 1);
    // The established default: the armed child books the very print that
    // filled its owner, inside bar 1.
    CHECK(at.rows[0].entry_price == 101.0);
    CHECK(at.rows[0].exit_price == 101.0);
    CHECK(at.rows[0].exit_time == at.rows[0].entry_time);
    // AfterArmPrint: that print is consumed and the rising segment never
    // crosses 100.5 again, so the child first matches at the next driver
    // point, above the arm print.
    CHECK(after.rows[0].entry_price == 101.0);
    CHECK(after.rows[0].exit_price > 101.0);
    CHECK(!same_rows(at.rows, after.rows));
    // A limit that the owner's notice sends does not trade at the arm print either:
    // "An order at a price that is sent inside a stretch of the way, at a price
    // already beyond its level, is not traded there; it is met on the rest of that
    // stretch at exactly its level, or from the next corner on"
    // (docs/pages/native-engine.md). It leaves where AfterArmPrint does.
    // expectation corrected: the exit of AtArmPrint -> the exit of AfterArmPrint,
    // because it traded where it was sent before. Version 1.16.0 has the same row.
    CHECK(same_rows(after.rows, twin.rows));
    CHECK(after.position == 0.0 && twin.position == 0.0 && at.position == 0.0);
}

// A sell stop anchored ABOVE the fill is inside its region at the arm print
// too; a discrete (bar-open) owner fill leaves no later crossing on the arming
// point at all, and the next point is ordinary.
void first_match_at_a_discrete_print() {
    const auto run = [&](no::NativeArmFirstMatch rule, const char* key) {
        Host host;
        bool placed = false;
        host.calculation = [&](Host& base) {
            if (placed) return;
            placed = true;
            const auto parent = put(base, tx(1.0, "entry"));   // fills at bar 1's open
            no::Request leg{no::Reduce{no::OwnerOpenedUnits{}}, "sl", ""};
            leg.trigger = no::Stop{0.0};
            leg.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working, rule};
            leg.anchor = no::FromOwnerFill{0.25};
            put(base, leg);
        };
        REQUIRE(host.configure_native(arm_spec(key)).status == NativeSetupStatus::Applied);
        const std::vector<Bar> bars = {
            ohlc(0, 100.0, 100.0, 100.0, 100.0),
            ohlc(1, 100.0, 102.0, 100.0, 102.0),
            ohlc(2, 102.0, 102.0, 102.0, 102.0),
        };
        host.run(bars.data(), static_cast<int>(bars.size()));
        return finish(host);
    };
    const Outcome at = run(no::NativeArmFirstMatch::AtArmPrint, "n13-discrete-at");
    const Outcome after = run(no::NativeArmFirstMatch::AfterArmPrint, "n13-discrete-after");
    print_rows("discrete AtArmPrint", at);
    print_rows("discrete AfterArmPrint", after);
    CHECK(at.ok); CHECK(after.ok);
    REQUIRE(at.rows.size() == 1 && after.rows.size() == 1);
    // Both stop out at the 100 open print (the stop at 100.25 is already
    // reached); the rule moves WHEN, never whether, and never past the point
    // that follows the arm.
    CHECK(at.rows[0].exit_price == 100.0);
    CHECK(after.rows[0].exit_price == 100.0);
    CHECK(at.rows[0].exit_time == after.rows[0].exit_time);
    CHECK(at.position == 0.0 && after.position == 0.0);
}

// In a run on ticks the entry trades at the print at 100. The child's limit waits at 102
// (98 for a short), and the next print, 104 (96), jumps over it. The default child has
// met the print at 100: "a later print that jumps over the limit fills it at the limit's
// own price" (docs/pages/native-engine.md). For the other one that print "is consumed"
// (the same page), so 104 is the first price it meets and its own, as for a limit that
// the entry's notice sends. All this holds at a bar's first print and at a later one.
void first_match_between_two_prints(double side, bool first_of_bar, FirstMatchHost kind) {
    Host host;
    no::RequestHandle parent;
    no::Request offer{no::Reduce{no::ExplicitUnits{1}}, "offer", ""};
    offer.trigger = no::Limit{100 + side * 2};
    host.notification = [&](Host& base, const no::ExecutionAppliedEvent& event) {
        if (kind == FirstMatchHost::CallbackTwin && event.handle() == parent) put(base, offer);
    };
    REQUIRE(host.configure_native(arm_spec("between-prints")).status == NativeSetupStatus::Applied);
    const Bar warmup = ohlc(0, 100, 100, 100, 100);
    REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));
    int prints = 0;
    const auto print = [&](double price) {
        const TradeTick tick{kT + 60000 + prints, static_cast<std::uint64_t>(prints + 1), price, 1};
        REQUIRE(host.stream_push_tick(tick));
        ++prints;
    };
    if (!first_of_bar) print(100);
    parent = put(host, tx(side, "entry"));
    if (kind != FirstMatchHost::CallbackTwin) {
        auto child = offer;
        child.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working,
                                         kind == FirstMatchHost::AfterArmPrint
                                             ? no::NativeArmFirstMatch::AfterArmPrint
                                             : no::NativeArmFirstMatch::AtArmPrint};
        put(host, child);
    }
    print(100);
    print(100 + side * 4);
    REQUIRE(host.stream_end(false));
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == parent);
    near(fills[0].resolved_price, 100);
    CHECK(fills[1].request().label == "offer");
    near(fills[1].resolved_price, 100 + side * (kind == FirstMatchHost::AtArmPrint ? 2 : 4));
}

void first_match_in_a_run_of_prints() {
    for (const double side : {1., -1.})
        for (const bool first_of_bar : {true, false})
            for (const auto kind : {FirstMatchHost::AtArmPrint, FirstMatchHost::AfterArmPrint,
                                    FirstMatchHost::CallbackTwin})
                first_match_between_two_prints(side, first_of_bar, kind);
}

// The prints are 110, 112, 104, 108, 120 and 109 (mirrored at 110 for a short). The one at 104 jumps over
// the entry's limit at 106, which fills at its own price. Nobody has traded there, so the child's trail
// begins with 104, "the first print the trail sees" (Trail::best_seed in native_order.hpp), as in version
// 1.16.0. One behind the best price it sells at 109. From 106 on it would have sold at 104 itself, also with
// a start at 105. `way_on_from_distance` says from where the way of a bar goes on, and a print is no way.
void a_trail_behind_a_limit_that_a_print_jumps_over(double side, bool has_start, bool way_on) {
    const auto at = [side](double price) { return 110 + side * (price - 110); };
    Host host;
    auto settings = arm_spec("trail-at-a-print");
    settings.order_rules.way_on_from_distance = way_on;
    REQUIRE(host.configure_native(settings).status == NativeSetupStatus::Applied);
    const Bar warmup = ohlc(0, 110, 110, 110, 110);
    REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));
    auto entry = tx(side, "entry");
    entry.trigger = no::Limit{at(106)};
    no::Trail trail{1};
    if (has_start) trail.arm_price = at(105);
    no::Request child{no::Reduce{no::ExplicitUnits{1}}, "trail", ""};
    child.trigger = trail;
    child.owner = no::WaitForApplied{put(host, entry)};
    put(host, child);
    int prints = 0;
    for (const double price : {110, 112, 104, 108, 120, 109}) {
        const TradeTick tick{kT + 60000 + prints, static_cast<std::uint64_t>(prints + 1), at(price), 1};
        REQUIRE(host.stream_push_tick(tick));
        ++prints;
    }
    REQUIRE(host.stream_end(false));
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    near(fills[0].resolved_price, at(106));
    CHECK(fills[1].request().label == "trail");
    near(fills[1].resolved_price, at(109));
}

void a_trail_in_a_run_of_prints() {
    for (const double side : {1., -1.})
        for (const bool has_start : {false, true})
            for (const bool way_on : {false, true})
                a_trail_behind_a_limit_that_a_print_jumps_over(side, has_start, way_on);
}

// The price that fills the entry has already reached the child's price. That
// print does not count for the child, "a later crossing on that point still does"
// (NativeArmFirstMatch in native_order.hpp), from either side. Version 1.16.0
// trades at the same prices.
struct ReachedCase {
    const char* name;
    no::Trigger entry, child;
    double high, low, close;    // of the bar behind the call; it opens at 100
    double price;               // where the child trades
    int interval = 1;           // and in which bar; in none it is still there at the end
    std::optional<no::Trigger> other = std::nullopt;    // one more entry
    bool notice = false;        // the notice of the fill sends an order, too
    double last = 100.0;        // where the last bar ends
    no::NativeArmFirstMatch first = no::NativeArmFirstMatch::AfterArmPrint;
};

// With units below zero it is the same case for a short position, turned over at 100.
void play_reached(const ReachedCase& c, double units, no::NativeArmScope scope) {
    const auto at = [&](double price) { return units > 0 ? price : 200.0 - price; };
    const auto turned = [&](no::Trigger trigger) {
        if (auto* stop = std::get_if<no::Stop>(&trigger)) stop->price = at(stop->price);
        if (auto* limit = std::get_if<no::Limit>(&trigger)) limit->price = at(limit->price);
        if (auto* both = std::get_if<no::StopLimit>(&trigger)) *both = {at(both->stop), at(both->limit)};
        if (auto* trail = std::get_if<no::Trail>(&trigger)) trail->arm_price = at(*trail->arm_price);
        return trigger;
    };
    const auto bar = [&](int index, double open, double high, double low, double close) {
        return units > 0 ? ohlc(index, open, high, low, close)
                         : ohlc(index, at(open), at(low), at(high), at(close));
    };
    Host host;
    no::RequestHandle parent;
    host.calculation = [&](Host& base) {
        if (base.calculations != 1) return;
        no::Request entry = tx(units, "entry");
        entry.trigger = turned(c.entry);
        parent = put(base, entry);
        no::Request child = reduce(1.0, "child");
        child.trigger = turned(c.child);
        child.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working, c.first, scope};
        put(base, child);
        if (!c.other) return;
        no::Request other = tx(units, "other");
        other.trigger = turned(*c.other);
        put(base, other);
    };
    host.notification = [&](Host& base, const no::ExecutionAppliedEvent& fill) {
        if (!c.notice || fill.handle() != parent) return;
        no::Request resting = tx(units, "resting");
        resting.trigger = turned(no::Limit{50.0});
        put(base, resting);
    };
    REQUIRE(host.configure_native(arm_spec("reached-at-the-fill")).status
            == NativeSetupStatus::Applied);
    const std::vector<Bar> bars = {
        bar(0, 100.0, 100.0, 100.0, 100.0),
        bar(1, 100.0, c.high, c.low, c.close),
        bar(2, c.close, std::max(c.close, c.last), std::min(c.close, c.last), c.last),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    int trades = 0;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host)) {
        if (fill.request().label != "child") continue;
        ++trades;
        near(fill.resolved_price, at(c.price));
        CHECK(fill.interval_index() == c.interval);
    }
    CHECK(trades == (c.interval ? 1 : 0));
    if (!c.interval) near(host.physical_position().signed_units, units);
}

void a_price_reached_at_the_fill() {
    const ReachedCase cases[] = {
        // The path goes on through the child's price.
        {"stop", no::Stop{101.0}, no::Stop{101.25}, 103.0, 100.0, 103.0, 101.25},
        {"limit", no::Limit{99.0}, no::Limit{98.5}, 100.0, 97.0, 97.0, 98.5},
        // A stop-limit meets its stop there, and its limit on the rest of the path.
        {"stop-limit", no::Stop{101.0}, no::StopLimit{101.25, 102.0}, 103.0, 100.0, 103.0, 102.0},
        // A trail starts there, with that price as its first best.
        {"trail", no::Limit{99.0}, no::Trail{0.5, 98.5}, 100.0, 97.0, 97.0, 98.0},
        // Neither another order's price on the way nor an order from the notice
        // gives the child a turn before its own price.
        {"stop behind another order", no::Stop{101.0}, no::Stop{101.5}, 103.0, 100.0, 103.0, 101.5, 1,
         no::Stop{101.25}},
        {"stop and a notice", no::Stop{101.0}, no::Stop{101.25}, 103.0, 100.0, 103.0, 101.25, 1,
         std::nullopt, true},
        // At a turn the price leaves the way it came. The child's first price is
        // the start of the next stretch.
        {"stop at a turn", no::Stop{103.0}, no::Stop{103.25}, 103.0, 100.0, 101.0, 103.0},
        {"trail at a turn", no::Limit{99.0}, no::Trail{1.0, 98.5}, 104.0, 99.0, 102.0, 103.0},
        // The fill's own price is no later crossing. The next bar brings one.
        {"stop at the fill's price", no::Stop{101.0}, no::Stop{101.0}, 103.0, 100.0, 102.0, 101.0, 2},
        // Bought at 98 on the way 100, 93, 108.5, 100. A price above the fill waits for
        // the corner, one below it is met on the way down.
        {"stop above the fill", no::Limit{98.0}, no::Stop{99.0}, 108.5, 93.0, 100.0, 93.0},
        {"limit below the fill", no::Limit{98.0}, no::Limit{97.0}, 108.5, 93.0, 100.0, 97.0},
        {"trail from below the fill", no::Limit{98.0}, no::Trail{1.0, 97.0}, 108.5, 93.0, 100.0, 96.0},
        // A trail that starts at the fill's price starts when the price is back there. If
        // it never comes back, the position stays.
        {"trail from the fill's price", no::Limit{98.0}, no::Trail{1.0, 98.0}, 108.5, 93.0, 100.0, 107.5},
        {"trail on falling bars", no::Limit{98.0}, no::Trail{1.0, 98.0}, 100.0, 97.5, 97.5, 0.0, 0,
         std::nullopt, false, 94.0},
        // By default the fill's price counts, for the start and for the best price.
        {"trail from the fill's price, by default", no::Limit{98.0}, no::Trail{1.0, 98.0}, 108.5, 93.0,
         100.0, 97.0, 1, std::nullopt, false, 100.0, no::NativeArmFirstMatch::AtArmPrint},
        {"trail from below the fill, by default", no::Limit{98.0}, no::Trail{1.0, 97.0}, 108.5, 93.0,
         100.0, 97.0, 1, std::nullopt, false, 100.0, no::NativeArmFirstMatch::AtArmPrint},
        {"trail on falling bars, by default", no::Limit{98.0}, no::Trail{1.0, 98.0}, 100.0, 97.5, 97.5,
         97.0, 2, std::nullopt, false, 94.0, no::NativeArmFirstMatch::AtArmPrint},
        // A stop-limit that meets its stop on that way needs the way for its limit, too.
        // The price at which the stop is met is none for a limit at the same price.
        {"stop-limit on the way down", no::Limit{99.0}, no::StopLimit{98.5, 98.0}, 100.0, 97.0, 97.0, 98.0},
        {"stop and limit at one price", no::Limit{99.0}, no::StopLimit{98.5, 98.5}, 100.0, 97.0, 97.0,
         98.5, 2},
        // Bought at 102 on the way 104, 101 to the close. Behind the close comes no other
        // stretch but the next bar's first price.
        {"stop beyond the close", no::StopLimit{103.0, 102.0}, no::Stop{102.5}, 104.0, 99.0, 101.0, 101.0, 2},
        {"limit at the close", no::StopLimit{103.0, 102.0}, no::Limit{101.0}, 104.0, 99.0, 101.0, 101.0},
    };
    for (const auto& c : cases)
        for (const double units : {1.0, -1.0})
            for (const auto scope : {no::NativeArmScope::OwnerLot, no::NativeArmScope::Book}) {
                const int before = failures;
                play_reached(c, units, scope);
                if (failures != before)
                    std::printf("  %s, %s, %s\n", c.name, units > 0 ? "long" : "short",
                                scope == no::NativeArmScope::Book ? "Book" : "OwnerLot");
            }
}

// ── NativeArmScope ──────────────────────────────────────────────────────
// A protective stop placed with its entry, and a later add. OwnerLot closes
// the lot the entry opened and leaves the add; Book closes the position.
struct BookHost final : Host {
    native_order::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        native_order::ExecutionTerms terms = Host::resolve_execution_terms(facts);
        const auto* sized = std::get_if<no::HostSized>(&facts.definition->request.intent);
        if (sized && sized->kind == no::HostSizedKind::Close) {
            terms.units = facts.scope_exposure_units;      // the whole scope
        }
        return terms;
    }
};

std::vector<Bar> scope_feed() {
    return {
        ohlc(0, 100.0, 100.0, 100.0, 100.0),   // entry + stop placed
        ohlc(1, 100.0, 101.0, 100.0, 101.0),   // entry fills @100, stop arms @98
        ohlc(2, 101.0, 101.0, 101.0, 101.0),   // add placed
        ohlc(3, 101.0, 101.0, 100.5, 100.5),   // add fills @101
        ohlc(4, 100.5, 100.5,  97.0,  97.0),   // through 98
        ohlc(5,  97.0,  97.0,  97.0,  97.0),
    };
}

enum class ScopeHost { OwnerLot, Book, CallbackTwin };

Outcome run_scope(ScopeHost kind, const char* key) {
    BookHost host;
    no::RequestHandle parent;
    int calculation = 0;
    const auto stop_leg = [&](no::Owner owner, double level, no::TriggerAnchor anchor,
                              bool host_sized) {
        no::Request leg{host_sized
                            ? no::OrderIntent{no::HostSized{no::HostSizedKind::Close,
                                                            std::nullopt}}
                            : no::OrderIntent{no::Reduce{no::OwnerOpenedUnits{}}},
                        "sl", ""};
        leg.trigger = no::Stop{level};
        leg.owner = std::move(owner);
        leg.anchor = anchor;
        return leg;
    };
    host.calculation = [&](Host& base) {
        const int bar = calculation++;
        if (bar == 0) {
            parent = put(base, tx(1.0, "entry"));
            if (kind == ScopeHost::OwnerLot) {
                put(base, stop_leg(no::WaitForApplied{parent}, 0.0, no::FromOwnerFill{-2.0},
                                   false));
            } else if (kind == ScopeHost::Book) {
                put(base, stop_leg(no::WaitForApplied{parent, no::NativeArmVisibility::Working,
                                                      no::NativeArmFirstMatch::AtArmPrint,
                                                      no::NativeArmScope::Book},
                                   0.0, no::FromOwnerFill{-2.0}, true));
            }
        }
        if (bar == 2) put(base, tx(1.0, "add"));
    };
    host.notification = [&](Host& base, const no::ExecutionAppliedEvent& event) {
        if (kind != ScopeHost::CallbackTwin || event.handle() != parent) return;
        put(base, stop_leg(no::Independent{}, event.resolved_price - 2.0, no::Absolute{}, true));
    };
    REQUIRE(host.configure_native(arm_spec(key)).status == NativeSetupStatus::Applied);
    const auto bars = scope_feed();
    host.run(bars.data(), static_cast<int>(bars.size()));
    return finish(host);
}

void book_scope_covers_a_later_add() {
    const Outcome lot = run_scope(ScopeHost::OwnerLot, "n13-scope-lot");
    const Outcome book = run_scope(ScopeHost::Book, "n13-scope-book");
    const Outcome twin = run_scope(ScopeHost::CallbackTwin, "n13-scope-twin");
    print_rows("OwnerLot", lot);
    print_rows("Book", book);
    print_rows("callback twin", twin);
    CHECK(lot.ok); CHECK(book.ok); CHECK(twin.ok);
    // The established default: only the lot the owner opened leaves at 98.
    CHECK(lot.position == 1.0);
    // Book: the armed close is the position's; both lots leave at 98.
    CHECK(book.position == 0.0);
    REQUIRE(book.rows.size() == 2);
    CHECK(book.rows[0].exit_price == 98.0 && book.rows[1].exit_price == 98.0);
    CHECK(book.rows[0].open_at_end == 0 && book.rows[1].open_at_end == 0);
    // ...exactly what an Independent host-sized close born in the owner's
    // fill callback does.
    CHECK(same_rows(book.rows, twin.rows));
    CHECK(twin.position == 0.0);
}

// A Book child is armed INTO the book authority: its ArmedEvent carries a
// BookClose for the cycle and side the owner's fill left, bound at that
// fill's cursor.
void book_scope_arms_into_the_book_authority() {
    BookHost host;
    no::RequestHandle parent, leg_handle;
    bool placed = false;
    host.calculation = [&](Host& base) {
        if (placed) return;
        placed = true;
        parent = put(base, tx(-2.0, "short-entry"));
        no::Request leg{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "sl", ""};
        leg.trigger = no::Stop{0.0};
        leg.owner = no::WaitForApplied{parent, no::NativeArmVisibility::PendingUntilArmed,
                                       no::NativeArmFirstMatch::AfterArmPrint,
                                       no::NativeArmScope::Book};
        leg.anchor = no::FromOwnerFill{3.0};
        leg_handle = put(base, leg);
    };
    REQUIRE(host.configure_native(arm_spec("n13-scope-authority")).status
            == NativeSetupStatus::Applied);
    const std::vector<Bar> bars = {
        ohlc(0, 100.0, 100.0, 100.0, 100.0),
        ohlc(1, 100.0, 100.5,  99.5, 100.0),
        ohlc(2, 100.0, 100.5,  99.5, 100.0),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    const auto armed = events<no::ArmedEvent>(host);
    REQUIRE(armed.size() == 1);
    CHECK(armed[0].definition->handle == leg_handle);
    CHECK(std::holds_alternative<no::Wait>(armed[0].before));
    const auto* book = std::get_if<no::BookClose>(&armed[0].after);
    REQUIRE(book != nullptr);
    CHECK(book->side == no::Side::Short);
    CHECK(book->cycle == host.cycle());
    CHECK(book->binding_event.ordinal == armed[0].ordinal);
    // The installed level is the owner's fill + 3, and the armed child is a
    // working order from its arm on.
    const auto* stop = std::get_if<no::Stop>(&armed[0].definition->request.trigger);
    REQUIRE(stop != nullptr);
    CHECK(stop->price == 103.0);
    const auto working = host.native_working_requests();
    REQUIRE(working.size() == 1);
    CHECK(working[0].definition->handle == leg_handle);
    CHECK(host.physical_position().signed_units == -2.0);
}

// ── Acceptance rules ────────────────────────────────────────────────────
void only_closing_legs_accept_arm_options() {
    Host host;
    bool probed = false;
    host.calculation = [&](Host& base) {
        if (probed) return;
        probed = true;
        const auto parent = put(base, [] {
            no::Request entry = tx(1.0, "entry");
            entry.trigger = no::Limit{50.0};          // rests for the whole run
            return entry;
        }());
        const auto status = [&](const no::Request& request) { return base.submit(request); };
        no::Request host_close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "c", ""};
        host_close.trigger = no::Stop{90.0};

        // The established refusal stands: an owner-lot child has no
        // host-sized quantity.
        host_close.owner = no::WaitForApplied{parent};
        auto out = status(host_close);
        CHECK(out.status == no::SubmitStatus::Rejected);
        CHECK(out.reason && *out.reason == no::RequestRejectReason::InvalidOwner);

        // Under Book it is accepted.
        host_close.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working,
                                              no::NativeArmFirstMatch::AtArmPrint,
                                              no::NativeArmScope::Book};
        out = status(host_close);
        CHECK(out.status == no::SubmitStatus::Accepted);

        // Neither arm scope nor first-match timing grants an opening a handle.
        no::Request add = tx(1.0, "add");
        add.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working,
                                       no::NativeArmFirstMatch::AtArmPrint,
                                       no::NativeArmScope::Book};
        out = status(add);
        CHECK(out.status == no::SubmitStatus::Rejected);
        CHECK(out.reason && *out.reason == no::RequestRejectReason::InvalidOwner);
        add.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working,
                                       no::NativeArmFirstMatch::AfterArmPrint};
        out = status(add);
        CHECK(out.status == no::SubmitStatus::Rejected && !out.handle);
        CHECK(out.reason == no::RequestRejectReason::InvalidOwner);

        // An unknown value is refused, never read as the default.
        no::Request reduce_leg = reduce(1.0, "r");
        reduce_leg.trigger = no::Stop{90.0};
        reduce_leg.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working,
                                              static_cast<no::NativeArmFirstMatch>(7)};
        out = status(reduce_leg);
        CHECK(out.status == no::SubmitStatus::Rejected);
        CHECK(out.reason && *out.reason == no::RequestRejectReason::InvalidOwner);
        reduce_leg.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working,
                                              no::NativeArmFirstMatch::AtArmPrint,
                                              static_cast<no::NativeArmScope>(7)};
        out = status(reduce_leg);
        CHECK(out.status == no::SubmitStatus::Rejected);
        CHECK(out.reason && *out.reason == no::RequestRejectReason::InvalidOwner);
    };
    run(host, arm_spec("n13-acceptance"), {100.0, 100.0, 100.0});
    CHECK(host.last_error().empty());
    CHECK(probed);
}

// ── Continuation identity ───────────────────────────────────────────────
// Both options fold only when set: a default-spelled child keeps the identity
// it had before the options existed, and each non-default value moves it.
void options_fold_only_when_set() {
    const auto identity = [&](std::optional<no::WaitForApplied> spelled, const char* key) {
        Host host;
        bool placed = false;
        host.calculation = [&](Host& base) {
            if (placed) return;
            placed = true;
            no::Request entry = tx(1.0, "entry");
            entry.trigger = no::Limit{50.0};          // never fills: nothing arms
            const auto parent = put(base, entry);
            no::Request leg = reduce(1.0, "leg");
            leg.trigger = no::Stop{40.0};
            no::WaitForApplied owner = spelled ? *spelled : no::WaitForApplied{};
            owner.parent = parent;
            leg.owner = owner;
            put(base, leg);
        };
        run(host, arm_spec(key), {100.0, 100.0, 100.0});
        CHECK(host.last_error().empty());
        return host.native_continuation_hash();
    };
    const auto plain = identity(std::nullopt, "n13-fold");
    no::WaitForApplied explicit_defaults;
    explicit_defaults.first_match = no::NativeArmFirstMatch::AtArmPrint;
    explicit_defaults.scope = no::NativeArmScope::OwnerLot;
    CHECK(identity(explicit_defaults, "n13-fold") == plain);
    no::WaitForApplied after;
    after.first_match = no::NativeArmFirstMatch::AfterArmPrint;
    no::WaitForApplied book;
    book.scope = no::NativeArmScope::Book;
    no::WaitForApplied hidden;
    hidden.visibility = no::NativeArmVisibility::PendingUntilArmed;
    const auto after_id = identity(after, "n13-fold");
    const auto book_id = identity(book, "n13-fold");
    const auto hidden_id = identity(hidden, "n13-fold");
    CHECK(after_id != plain);
    CHECK(book_id != plain);
    // Tagged folds: no option can read as another.
    CHECK(after_id != book_id);
    CHECK(after_id != hidden_id);
    CHECK(book_id != hidden_id);
}

}  // namespace

int main() {
    test("first match after the arm print", first_match_after_the_arm_print);
    test("first match at a discrete print", first_match_at_a_discrete_print);
    test("first match in a run of prints", first_match_in_a_run_of_prints);
    test("a trail in a run of prints", a_trail_in_a_run_of_prints);
    test("a price reached at the fill", a_price_reached_at_the_fill);
    test("book scope covers a later add", book_scope_covers_a_later_add);
    test("book scope arms into the book authority", book_scope_arms_into_the_book_authority);
    test("only closing legs accept arm options", only_closing_legs_accept_arm_options);
    test("options fold only when set", options_fold_only_when_set);
    std::printf("%s native arm options: %d checks, %d failures\n",
                failures == 0 ? "PASS" : "FAIL", checks, failures);
    return failures == 0 ? 0 : 1;
}
