// A report point's digest costs what has changed since the point before it.
//
// A run whose report the kernel records makes one digest a bar, and mostly
// nobody asks for its value. The driver's values are kept for a reader as they
// are, and the words of the orders and the lots stand from point to point until
// one of them changes. Four witnesses:
//
//   1. Whoever asks gets the value that a run mixes at the point itself: at the
//      next input, at the opening before any fill, after its first fill, after
//      its second, in the calculation, behind the calls that it makes there,
//      after the run, and after a run that threw or was ended halfway. The books
//      send, fill, replace and cancel orders of every kind.
//   2. The same where nothing happens but new prices, which leave the words of
//      an order that waits as they were:
//      entries of three kinds, two entries in a group, a position with and
//      without its exits, a trail, two trails that name units, a bracket behind
//      an entry that never fills, one whose entry has filled and of which a leg
//      moves each bar, one whose legs wait while the entry moves, and one at each
//      bar whose legs get their prices from the fill, exits sent anew each bar
//      under texts of every length. Such a price, like that of a call, can be
//      written over what the last point has kept of the order. Once more with a
//      limit of the account, whose words come behind the lots, once with a higher
//      series beside it, which few runs have, and whose words are written at each
//      point, and with a curve of rates, once exchanged halfway. The orders that
//      the way to a bar's close has run past have words of their own there,
//      beside a lot and without one. They are gone at the next price, also where
//      nobody has a turn at it. Where trails go by where they began, one that
//      closes and has no lot yet has a word for that, and so has one that goes on
//      under its handle.
//   3. A run that nobody asks mixes its last value alone, and 5,000 bars on
//      which nothing happens write no more words than 1,250, with rates or
//      without, and also while entries wait. An order's number has no digits
//      until somebody asks, and its request no words: orders sent anew each bar
//      cost the same under a long comment as without one, and few beyond it. The
//      request is held once and not beyond the next point. An exit that waits is
//      bound to the position by an event of its run, and a leg to its entry, also
//      while that one waits itself, and the run's name is not spelled for any of
//      them: where another order changes each bar, a bar costs the same under a
//      long name as under a short one. Thousands
//      of orders in memory are kept like a few, and the plan of the run counts the
//      memory for them.
//   4. A book with more orders than the run keeps in memory has some of them in
//      its work file. They are read there when somebody asks, as they stood at
//      the point: orders of the file have ended since or have a new price, new
//      ones lie there, and the file has been packed. Closes of certain lots, an
//      entry with its legs and a close on a roster lie there too. A run that
//      nobody asks doesn't read them at each bar.
//
// Source-free: this TU runs in the kernel-only profile.
#include "native_run_outcome_compare.hpp"

#include "../src/native_execution_consumer.hpp"

#include <pineforge/memory_plan.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace pineforge;

namespace {
using k3_book::BookConfig;
using k3_book::Path;
using outcome_compare::Tally;
namespace no = pineforge::native_order;

Tally tally;
#define CHECK(condition) OUTCOME_CHECK(tally, condition)

// The moments at which somebody can ask first for the last point's digest.
enum Moment { AtInput, AtOpening, FirstFill, SecondFill, InCalculation, BehindCalls, AtTheEnd, Everywhere };

// OtherRates: the program exchanges the run's rates behind its back. The run
// goes on to its last bar and fails there.
enum class Ending { Whole, Thrown, Aborted, OtherRates };

// A program that asks at one moment of every bar.
template <class Program>
struct Asking final : Program {
    template <class What>
    Asking(const What& what, Moment asks) : Program(what), moment(asks) {}

    Moment moment;
    Ending ending = Ending::Whole;
    int last = 0;  // the bar on which a run that is not whole ends
    std::vector<std::uint64_t> reads[AtTheEnd];

    void on_native_input(const Bar&, const NativeInputContext&) override {
        fills_ = 0;
        ask(AtInput);
    }
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override { ask(AtOpening); }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& at) override {
        ++fills_;
        if (fills_ == 1) ask(FirstFill);
        if (fills_ == 2) ask(SecondFill);
        Program::on_native_applied(event, at);
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& at) override {
        ask(InCalculation);
        if (ending != Ending::Whole && calls_++ == last) {
            if (ending == Ending::Thrown) throw std::runtime_error("the program stops here");
            if (ending == Ending::Aborted) this->request_abort();
            if (ending == Ending::OtherRates)
                CHECK(NativeExecutionConsumer::bound(*this).stage_account_currency_fx_series(
                    {bar.timestamp}, {0.5}));
        }
        Program::on_native_bar(bar, at);
        ask(BehindCalls);
    }

private:
    int fills_ = 0;
    int calls_ = 0;
    void ask(Moment now) {
        if (moment == now || moment == Everywhere) reads[now].push_back(this->broker_state_hash());
    }
};

// What few runs have: a curve of rates, a higher series and a limit of the
// account beside it, or a way that doesn't see a level of 0. Window: the
// events of a bar go with it, where the other books keep them all. TrailsAtBest:
// a trail can meet its stop at its best price, and the one that began first has
// its turn first.
enum class With { Nothing, Limits, Rates, Everything, UnseenZero, Window, TrailsAtBest };

// Bar 1 opens at 0.25, turns at -3 and at 4 and closes at -1. The others stand still.
void across_zero(std::vector<Bar>& bars) {
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double price = i == 0 ? 1.0 : 5.0;
        bars[i].open = bars[i].high = bars[i].low = bars[i].close = price;
    }
    bars[1].open = 0.25;
    bars[1].high = 4.0;
    bars[1].low = -3.0;
    bars[1].close = -1.0;
}

template <class Host>
void drive(Host& host, const BookConfig& config, With with = With::Nothing,
           const std::string& session = {},
           NativeReportPolicy policy = NativeReportPolicy::KernelRecorded) {
    k3_book::Tape tape = k3_book::make_tape(config);
    if (with == With::UnseenZero) across_zero(tape.bars);
    NativeRunSpec spec = k3_book::make_spec(config, tape);
    // Such a run takes bars below zero.
    if (with == With::UnseenZero) spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    outcome_compare::walk_lower_bars(spec);
    if (!session.empty()) spec.identity.session_key = session;
    spec.report_policy = policy;
    spec.order_rules.zero_level_unseen = with == With::UnseenZero;
    spec.order_rules.trail_meets_at_best = with == With::TrailsAtBest;
    if (with == With::Window) spec.event_retention = NativeEventRetention::Window;
    if (with == With::Everything) spec.subscriptions.push_back({"30", {}, false, false});
    if (with == With::Limits || with == With::Everything)
        spec.risk.emplace().max_drawdown = NativeLossLimit{1.0e8, false};
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    if (with == With::Rates || with == With::Everything) {
        const NativeFxCurve rates{{tape.bars.front().timestamp, tape.bars.back().timestamp},
                                  {1.25, 0.8}};
        CHECK(host.configure_native_fx_curve(rates).status == NativeSetupStatus::Applied);
    }
    host.run(tape.bars.data(), static_cast<int>(tape.bars.size()));
}

// The reference records a hash a bar, so each of its values is mixed at the
// point itself. Every other run asks first at one moment, and the last of them
// only when it is over. The answer is the value of the last point.
std::size_t asked[AtTheEnd] = {};

template <class Program, class What>
std::uint64_t every_moment(const What& what, const BookConfig& config, const char* name,
                           Ending ending = Ending::Whole, With with = With::Nothing) {
    const auto kind = ending == Ending::Whole ? NativeLifecycleKind::Completed
                                              : NativeLifecycleKind::Failed;
    Asking<Program> reference(what, Everywhere);
    reference.ending = ending;
    reference.last = config.bars / 2;
    reference.set_broker_state_hash_recording(true);
    drive(reference, config, with);
    CHECK(reference.native_state().kind == kind);
    for (int moment = AtInput; moment <= AtTheEnd; ++moment) {
        const int before = tally.failures;
        Asking<Program> late(what, static_cast<Moment>(moment));
        late.ending = ending;
        late.last = reference.last;
        drive(late, config, with);
        CHECK(late.native_state().kind == kind);
        if (moment != AtTheEnd) {
            asked[moment] += late.reads[moment].size();
            CHECK(late.reads[moment] == reference.reads[moment]);
        }
        CHECK(late.broker_state_hash() == reference.broker_state_hash());
        if (tally.failures != before)
            std::fprintf(stderr, "  %s with %d, asked at moment %d, ending %d\n", name,
                         static_cast<int>(with), moment, static_cast<int>(ending));
    }
    return reference.broker_state_hash();
}

// ---------------------------------------------------------------------------
// 1. Books on which something happens at every bar.
// ---------------------------------------------------------------------------

void busy_books() {
    std::uint64_t seed = 2301;
    for (const int live : {1, 12, 60}) {
        for (const Path path : {Path::None, Path::Synthesized, Path::Lower}) {
            BookConfig config;
            config.seed = seed++;
            config.live = live;
            config.bars = 30;
            config.path = path;
            config.calc_on_fills = live == 12;
            for (const Ending ending : {Ending::Whole, Ending::Thrown, Ending::Aborted})
                every_moment<k3_book::BookHost>(config, config, "a busy book", ending);
        }
    }
    // Not vacuous: every moment came, a second fill on one bar among them.
    for (int moment = AtInput; moment < AtTheEnd; ++moment) CHECK(asked[moment] > 0);
}

// ---------------------------------------------------------------------------
// 2. Books on which only the prices move.
// ---------------------------------------------------------------------------

enum class Still {
    Nothing, Entries, Group, Position, Exits, Trail, Bracket, Renewed, Beside, Listed, Units, Legs, Ahead,
    Priced
};
constexpr const char* kNames[] = {
    "no order", "entries", "entries in a group", "a position", "exits", "a trail", "a bracket",
    "exits sent anew", "exits beside an entry sent anew", "an exit for a list of openings",
    "trails that name units", "the legs of an entry, one of them moved", "legs behind an entry that moves",
    "legs that a fill gives their prices",
};

// No price of the tape comes near these.
constexpr double kLow = 1.0;
constexpr double kHigh = 100000.0;

struct Quiet : NativeStrategyHost {
    explicit Quiet(Still what) : still(what) {}

    Still still;
    std::string remark;  // behind the comment of an exit that is sent anew
    int of_each = 1;  // entries of each kind
    int bar = 0;
    std::uint64_t mixed = 0;  // digests before the last calculation
    std::uint64_t names = 0;  // of the last point before it, still numbers
    std::uint64_t requests = 0;  // held for that point
    std::uint64_t living = 0;  // bytes of the run's living tables then
    no::RequestHandle entry, target, stop, more;

    static no::Request order(no::OrderIntent intent, no::Trigger trigger) {
        no::Request request{intent, "q", ""};
        request.trigger = trigger;
        return request;
    }
    no::RequestHandle send(const no::Request& request) {
        const auto result = submit(request);
        CHECK(result.handle.has_value());
        return result.handle ? *result.handle : no::RequestHandle{};
    }
    void renew(no::RequestHandle& old, const no::Request& request) {
        const auto result = replace(old, request);
        CHECK(result.successor.has_value());
        if (result.successor) old = *result.successor;
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto& consumer = NativeExecutionConsumer::bound(*this);
        mixed = consumer.mixed_digests();
        names = consumer.waiting_digest_names();
        requests = consumer.held_digest_requests();
        const auto* tables = detail::LiveMemory::current();
        living = tables ? tables->held() : 0;
        const int now = bar++;
        const bool holds = still == Still::Position || still == Still::Exits
            || still == Still::Trail || still == Still::Renewed || still == Still::Beside
            || still == Still::Listed;
        if (now == 0 && holds) entry = send(order(no::Transact{1.0}, no::Market{}));
        for (int i = 0; now == 0 && still == Still::Entries && i < of_each; ++i) {
            send(order(no::Transact{1.0}, no::Limit{kLow}));
            send(order(no::Transact{1.0}, no::Stop{kHigh}));
            send(order(no::Transact{1.0}, no::StopLimit{kHigh, kHigh + 1.0}));
        }
        if (now == 0 && still == Still::Group) {
            auto below = order(no::Transact{1.0}, no::Limit{kLow});
            auto above = order(no::Transact{1.0}, no::Stop{kHigh});
            below.group = no::Member{1, 1, no::GroupEffect::Cancel};
            above.group = no::Member{1, 2, no::GroupEffect::Cancel};
            send(below);
            send(above);
        }
        if (now == 0 && (still == Still::Bracket || still == Still::Legs || still == Still::Ahead)) {
            no::Trigger at = no::Limit{kLow};
            if (still == Still::Legs) at = no::Market{};
            no::WaitForApplied behind;
            behind.parent = entry = send(order(no::Transact{1.0}, at));
            auto take = order(no::Reduce{no::ExplicitUnits{1.0}}, no::Limit{kHigh});
            auto loss = order(no::Reduce{no::ExplicitUnits{1.0}}, no::Stop{kLow / 2});
            take.owner = behind;
            loss.owner = behind;
            target = send(take);
            send(loss);
        }
        // Each bar ends what the last one has opened. No price comes near the legs.
        if (still == Still::Priced) {
            if (now > 0) {
                CHECK(cancel(target).status == no::CancelStatus::Cancelled);
                CHECK(cancel(stop).status == no::CancelStatus::Cancelled);
                send(order(no::Flatten{}, no::Market{}));
            }
            no::WaitForApplied behind;
            behind.parent = send(order(no::Transact{1.0}, no::Market{}));
            auto take = order(no::Reduce{no::OwnerOpenedUnits{}}, no::Limit{});
            auto loss = order(no::Reduce{no::OwnerOpenedUnits{}}, no::Stop{});
            take.owner = behind;
            loss.owner = behind;
            take.anchor = no::FromOwnerFill{kHigh};
            loss.anchor = no::FromOwnerFill{-kHigh};
            target = send(take);
            stop = send(loss);
        }
        // The position stands from the second bar on.
        if (now == 1 && still == Still::Trail) {
            no::Trail trail;
            trail.offset = 50.0;
            send(order(no::Flatten{}, trail));
        }
        // Such a trail closes like that one, but it hears of each price like an entry that waits.
        // The first never starts, the second runs from bar 21 on.
        if (still == Still::Units && (now == 0 || now == 20)) {
            no::Trail trail;
            trail.offset = 50.0;
            if (now == 0) trail.arm_price = kHigh;
            send(order(no::Transact{-1.0}, trail));
        }
        if (still == Still::Units && now == 39) CHECK(native_working_requests().size() == 2);
        if (now == 1 && still == Still::Listed) {
            auto part = order(no::Reduce{no::ExplicitUnits{1.0}}, no::Limit{kHigh});
            part.owner = no::BindOpenings::from_incarnations(entry.run, &entry.incarnation, 1,
                                                             position_cycle_seq_);
            send(part);
        }
        const double step = 0.25 * (now % 4);
        auto take = order(no::Flatten{}, no::Limit{kHigh + step});
        auto loss = order(no::Flatten{}, no::Stop{kLow + step});
        if (still == Still::Renewed) {
            take.label = std::string("abcdefghijklmnopqrstuvw").substr(0, now % 24);
            loss.comment = take.label + remark;
        }
        if (now == 1 && (still == Still::Exits || still == Still::Renewed || still == Still::Beside)) {
            target = send(take);
            stop = send(loss);
        } else if (now > 1 && still == Still::Renewed) {
            renew(target, take);
            renew(stop, loss);
        }
        if (now > 0 && still == Still::Beside) {
            const auto adds = order(no::Transact{1.0}, no::Limit{kLow + step});
            if (now == 1) more = send(adds);
            else renew(more, adds);
        }
        if (now > 0 && still == Still::Legs)
            CHECK(reprice(target, kHigh + step).status == no::ReplaceStatus::Replaced);
        if (now > 0 && still == Still::Ahead)
            CHECK(reprice(entry, kLow + step).status == no::ReplaceStatus::Replaced);
    }
};

void still_books() {
    std::uint64_t seed = 2401;
    for (const Path path : {Path::None, Path::Synthesized, Path::Lower}) {
        for (int still = 0; still <= static_cast<int>(Still::Priced); ++still) {
            BookConfig config;
            config.seed = seed++;
            config.bars = 40;
            config.path = path;
            for (const With with : {With::Nothing, With::Limits, With::Everything})
                every_moment<Quiet>(static_cast<Still>(still), config, kNames[still],
                                    Ending::Whole, with);
            // Only a journal that nobody reads leaves a definition to be written over.
            if (still >= static_cast<int>(Still::Renewed))
                every_moment<Quiet>(static_cast<Still>(still), config, kNames[still],
                                    Ending::Whole, With::Window);
        }
    }
    BookConfig config;
    config.seed = seed;
    config.bars = 40;
    every_moment<Quiet>(Still::Exits, config, "other rates halfway", Ending::OtherRates, With::Rates);
}

// `holds`: a unit is held when bar 1 closes. `quick`: the bars that stand still go by without a walk.
struct Crossing {
    bool holds, quick;
};

// Where bar 1 turns at 4, a fill makes the program send a stop at 0. The way to the close at -1 runs
// past it: "Those left at the close of a bar are orders like any other at the next opening"
// (NativeOrderRules::zero_level_unseen). That one is at 5, so the stop only waits from there on.
struct RunPast : Quiet {
    explicit RunPast(const Crossing& at) : Quiet(Still::Nothing), holds(at.holds) {
        NativeExecutionConsumer::bound(*this).set_quiet_point_match(at.quick);
    }

    const bool holds;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bar++ != 0) {
            // A stop that was seen at 0 would have sold there.
            CHECK(physical_position().signed_units == (holds ? 1.0 : 0.0));
        } else if (holds) {
            send(order(no::Transact{1.0}, no::Stop{4.0}));
        } else {
            send(order(no::Transact{1.0}, no::Market{}));
            send(order(no::Transact{-1.0}, no::Limit{4.0}));
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        if (fill.resolved_price == 4.0) send(order(no::Transact{-1.0}, no::Stop{0.0}));
    }
};

void orders_run_past() {
    BookConfig config;
    config.bars = 4;
    for (const bool holds : {false, true}) {
        const auto last = [&](bool quick) {
            return every_moment<RunPast>(Crossing{holds, quick}, config,
                                         holds ? "an order run past beside a lot" : "an order run past",
                                         Ending::Whole, With::UnseenZero);
        };
        CHECK(last(false) == last(true));
    }
}

// Trails that never come to their start, and nothing beside them. `closes`: each bar sends one that would
// close a position, and there is none, so it has yet to begin. The other kind would open: a trail began with
// its call and keeps that under its handle, where it stands behind all others with each replace.
struct Began : Quiet {
    explicit Began(bool close) : Quiet(Still::Nothing), closes(close) {}

    const bool closes;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        no::Trail trail;
        trail.offset = 50.0 + bar;
        trail.arm_price = kHigh;
        const auto request = order(closes ? no::OrderIntent{no::Flatten{}} : no::OrderIntent{no::Transact{-1.0}},
                                   trail);
        if (bar++ == 0 || closes) {
            target = send(request);
        } else {
            no::ReplaceOptions options;
            options.keep_handle = true;
            CHECK(replace(target, request, options).status == no::ReplaceStatus::Replaced);
        }
    }
};

void trails_that_began_elsewhere() {
    BookConfig config;
    config.bars = 6;
    every_moment<Began>(true, config, "a trail without a lot", Ending::Whole, With::TrailsAtBest);
    every_moment<Began>(false, config, "a trail that keeps its handle", Ending::Whole, With::TrailsAtBest);
}

// ---------------------------------------------------------------------------
// 3. The work.
// ---------------------------------------------------------------------------

struct Written {
    unsigned long long parts = 0, words = 0, names = 0, requests = 0;
};

Written written(Still still, int bars, With with = With::Nothing, const std::string& remark = {},
                const std::string& session = {}) {
    BookConfig config;
    config.bars = bars;
    Quiet host(still);
    host.remark = remark;
    drive(host, config, with, session);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.bar == bars);
    const auto& consumer = NativeExecutionConsumer::bound(host);
    CHECK(host.mixed == 0);
    // The run leaves its host the last point's value.
    CHECK(consumer.mixed_digests() == 1);
    return {consumer.written_digest_parts(), consumer.written_digest_words(), host.names, host.requests};
}

void more_bars(Still still, With with, const char* name) {
    const auto shorter = written(still, 1250, with);
    const auto longer = written(still, 5000, with);
    CHECK(shorter.parts == longer.parts);
    CHECK(shorter.words == longer.words);
    std::printf("%s: %llu parts of the digest, %llu words written in 1,250 bars, "
                "%llu and %llu in 5,000\n", name,
                shorter.parts, shorter.words, longer.parts, longer.words);
}

void nobody_asks() {
    for (const Still still : {Still::Nothing, Still::Entries, Still::Group, Still::Position,
                              Still::Exits})
        more_bars(still, With::Nothing, kNames[static_cast<int>(still)]);
    more_bars(Still::Position, With::Rates, "a position with rates");
    // The versions, the zone, and the orders of the journal with those of the
    // machine: one writing each, at the first point.
    CHECK(written(Still::Nothing, 100).parts == 3);
    // Each of the three entries goes by its number, and so does what it opens.
    CHECK(written(Still::Entries, 100).names == 6);
    // Two exits, both sent anew at every bar.
    const auto plain = written(Still::Renewed, 100);
    const auto remarked = written(Still::Renewed, 100, With::Nothing, std::string(300, 'r'));
    CHECK(plain.words == remarked.words);
    CHECK(plain.requests == 2 && remarked.requests == 2);
    // Of an order that was just sent only what its definition doesn't say is written: with
    // what the journal carries, two of them take a bar less than forty words.
    const auto sent = written(Still::Renewed, 200).words - plain.words;
    CHECK(sent < 100 * 40);
    std::printf("exits sent anew: %llu words written in 100 bars more\n", sent);
    // A list that lies elsewhere is read at each point, so that a damaged one
    // ends the run there.
    CHECK(written(Still::Listed, 100).requests == 0);
    std::printf("exits sent anew: %llu words written in 100 bars, %llu under a comment of 300 letters\n",
                plain.words, remarked.words);
    // The run's own name is written once for the whole run, so a hundred bars
    // more show what a bar costs.
    for (const Still still : {Still::Beside, Still::Legs, Still::Ahead}) {
        const auto hundred_bars = [still](const std::string& session) {
            return written(still, 200, With::Nothing, {}, session).words
                - written(still, 100, With::Nothing, {}, session).words;
        };
        const auto near = hundred_bars("k3-book"), far = hundred_bars(std::string(300, 's'));
        CHECK(near == far);
        std::printf("%s: %llu words written in 100 bars, %llu in a run whose name has 300 letters\n",
                    kNames[static_cast<int>(still)], near, far);
    }
}

// What the plan counts for the waiting orders of a run.
std::uint64_t planned(const BookConfig& config, NativeReportPolicy policy) {
    NativeRunSpec spec = k3_book::make_spec(config, k3_book::make_tape(config));
    spec.report_policy = policy;
    Quiet host(Still::Nothing);
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = config.bars;
    input.input_tf = input.script_tf = "5";
    pf_memory_plan_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    CHECK(strategy_memory_plan_v1(static_cast<BacktestEngine*>(&host), &input, &plan) == 0);
    return plan.order_bytes;
}

// 3,900 orders, which all stay in memory. The first points are mixed at once,
// because their room has to grow. The same run with a report of its own keeps
// no point, so what it holds less is the points' memory.
void a_large_book() {
    BookConfig config;
    config.bars = 100;
    const auto run = [&](NativeReportPolicy policy) {
        Quiet host(Still::Entries);
        host.of_each = 1300;
        drive(host, config, With::Nothing, {}, policy);
        CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
        CHECK(host.mixed < 20);
        std::printf("3,900 waiting entries: %llu of 100 points mixed at once, %llu bytes of tables\n",
                    static_cast<unsigned long long>(host.mixed),
                    static_cast<unsigned long long>(host.living));
        return host.living;
    };
    const auto own = run(NativeReportPolicy::HostRecorded);
    const auto kept = run(NativeReportPolicy::KernelRecorded);
    CHECK(own > 0 && kept > own + 1000000);
    CHECK(planned(config, NativeReportPolicy::KernelRecorded)
              - planned(config, NativeReportPolicy::HostRecorded) >= kept - own);
}

// ---------------------------------------------------------------------------
// 4. More orders than a run keeps in memory.
// ---------------------------------------------------------------------------

// Buy limits that no price comes near. The first 4,096 stay in memory and the newer ones go to
// the file, until later ones take their place.
struct Filed : NativeStrategyHost {
    explicit Filed(int orders) : first(orders) {}

    const int first;
    int bar = 0;
    std::uint64_t mixed = 0;                 // digests before the last calculation
    std::vector<no::RequestHandle> waiting;  // in the order of their first calls

    void send(int count) {
        for (; count != 0; --count) {
            no::Request request{no::Transact{1.0}, "waits", ""};
            request.trigger = no::Limit{kLow + 0.25 * static_cast<double>(waiting.size() % 8)};
            const auto result = submit(request);
            CHECK(result.handle.has_value());
            if (result.handle) waiting.push_back(*result.handle);
        }
    }
    void drop(std::size_t at) {
        CHECK(cancel(waiting[at]).status == no::CancelStatus::Cancelled);
        waiting.erase(waiting.begin() + static_cast<std::ptrdiff_t>(at));
    }
    void move(std::size_t at) {
        CHECK(reprice(waiting[at], kLow + 2.0 + 0.25 * (bar % 8)).status == no::ReplaceStatus::Replaced);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        mixed = NativeExecutionConsumer::bound(*this).mixed_digests();
        const int now = bar++;
        if (now == 0) return send(first);
        // One that stays in memory, and one that mostly lies in the file.
        const auto resident = waiting.size() / 2, filed = waiting.size() - 30;
        if (now == 8) { // so many of the file end that it is packed
            for (int i = 0; i < 250; ++i) drop(waiting.size() - 30);
        } else if (now == 12) {
            send(900);
        } else if (now == 16) { // and here all that lie in the file, more than a point has room for
            while (waiting.size() > 3000) drop(waiting.size() - 1);
        } else if (now == 20) {
            send(1500);
        } else if (now % 4 == 1) {
            move(filed);
            move(resident);
            CHECK(submit(no::Request{no::Transact{1.0}, "in", ""}).handle.has_value());
            CHECK(submit(no::Request{no::Transact{-1.0}, "out", ""}).handle.has_value());
        } else if (now % 4 == 2) {
            drop(filed);
            drop(resident);
            send(1);
        } else if (now % 4 == 3) {
            drop(filed);
            move(filed - 1);
            send(3);
        }
    }
};

// Orders in the file that hold on to others. They are sent while three lots are open, ten for each
// lot, and the limits behind them take their places in memory.
struct Tied : Filed {
    explicit Tied(int orders) : Filed(orders) {}

    enum Kind : std::size_t {
        Take, Loss,                 // of the lot alone, one ends the other
        Listed,                     // closes any of the three lots
        Entry, LegAbove, LegBelow,  // the legs wait for it, and each takes its units from the other
        Trailing, OfRoster, Whole, Through, kinds
    };
    std::vector<no::RequestHandle> lots, ties;
    no::CohortHandle roster;

    no::RequestHandle tie(no::OrderIntent intent, no::Trigger trigger, no::Owner owner = no::Independent{},
                          no::Group group = no::NoGroup{}) {
        no::Request request{intent, "holds on to another one", "and lies in the file beside it"};
        request.trigger = trigger;
        request.owner = owner;
        request.group = group;
        const auto result = submit(request);
        CHECK(result.handle.has_value());
        ties.push_back(result.handle ? *result.handle : no::RequestHandle{});
        return ties.back();
    }
    void tie_all() {
        const no::Reduce one{no::ExplicitUnits{1.0}};
        const auto cycle = position_cycle_seq_;
        std::vector<std::uint64_t> numbers;
        for (const auto& lot : lots) numbers.push_back(lot.incarnation);
        no::Trail trail;
        trail.offset = 50.0;
        trail.arm_price = kHigh;
        for (std::size_t i = 0; i < lots.size(); ++i) {
            const no::Member either{10 + i, 0, no::GroupEffect::Cancel};
            const no::Member less{20 + i, 0, no::GroupEffect::Reduce};
            tie(one, no::Limit{kHigh}, no::BindOpening{lots[i], cycle}, either);
            tie(one, no::Stop{kLow}, no::BindOpening{lots[i], cycle}, either);
            tie(one, no::Limit{kHigh}, i == 1
                ? no::BindOpenings::from_incarnations(lots[0].run, numbers.data(), numbers.size(), cycle)
                : no::BindOpenings{lots, cycle, nullptr});
            no::WaitForApplied behind;
            behind.parent = tie(no::Transact{1.0}, no::Limit{kLow});
            tie(one, no::Limit{kHigh}, behind, less);
            tie(one, no::Stop{kLow}, behind, less);
            tie(no::Transact{-1.0}, trail);
            tie(no::HostSized{no::HostSizedKind::Close, std::nullopt}, no::Limit{kHigh}, no::BindCohort{roster});
            tie(no::Flatten{}, no::Stop{kLow});
            tie(no::Transact{1.0}, no::StopLimit{kHigh, kHigh + 1.0});
        }
        CHECK(ties.size() == kinds * lots.size());
    }
    void end(std::size_t lot, Kind kind) {
        CHECK(cancel(ties[lot * kinds + kind]).status == no::CancelStatus::Cancelled);
    }
    void to(std::size_t lot, Kind kind, double price) {
        CHECK(reprice(ties[lot * kinds + kind], price).status == no::ReplaceStatus::Replaced);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const int now = bar++;
        if (now == 0) {
            roster = cohort_open();
            for (int i = 0; i < 3; ++i) {
                const auto lot = submit(no::Request{no::Transact{1.0}, "in", ""});
                CHECK(lot.handle.has_value());
                lots.push_back(lot.handle ? *lot.handle : no::RequestHandle{});
                cohort_add(roster, lots.back());
            }
            send(first);
        } else if (now == 1) {
            tie_all();
        } else if (now == 3) { // all of them lie in the file
            const auto& core = NativeExecutionConsumer::bound(*this).request_core();
            const auto before = core.book_lookup_reads().rows;
            for (const auto& order : ties) CHECK(core.hold_live(order) != nullptr);
            CHECK(core.book_lookup_reads().rows == before + ties.size());
        } else if (now == 4) {
            end(0, OfRoster);
            to(1, Listed, kHigh + 1.0);
        } else if (now == 6) { // the oldest lot goes, and the orders for it alone
            CHECK(submit(no::Request{no::Transact{-1.0}, "out", ""}).handle.has_value());
        } else if (now == 8) { // trades at the next opening, and its legs meet their lot
            to(1, Entry, kHigh);
        } else if (now == 10) {
            to(1, LegAbove, kLow);
        } else if (now == 12) {
            to(2, Take, kLow);
        } else if (now == 14) { // its legs end with it
            end(0, Entry);
            CHECK(physical_position().signed_units == 1.0);
        } else {
            send(now == 2 ? 300 : 40); // those that have changed lie in the file again
        }
    }
};

void orders_in_the_file() {
    BookConfig config;
    config.bars = 28;
    for (const Ending ending : {Ending::Whole, Ending::Thrown})
        every_moment<Filed>(4400, config, "orders in the work file", ending);
    config.bars = 18;
    for (const With with : {With::Nothing, With::Limits})
        every_moment<Tied>(4000, config, "orders in the work file that hold on to others",
                           Ending::Whole, with);
    // Nobody asks. The first points are mixed at once, because their room has to grow.
    config.bars = 100;
    Filed host(4400);
    drive(host, config);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(NativeExecutionConsumer::bound(host).request_core().book_spilled());
    CHECK(host.mixed < 20);
    std::printf("4,400 waiting entries, some in the work file: %llu of 100 points mixed at once\n",
                static_cast<unsigned long long>(host.mixed));
}

}  // namespace

int main() {
    busy_books();
    still_books();
    orders_run_past();
    trails_that_began_elsewhere();
    nobody_asks();
    a_large_book();
    orders_in_the_file();
    if (tally.failures != 0) {
        std::fprintf(stderr, "test_native_report_digest_parts: %d failure(s) in %ld checks\n",
                     tally.failures, tally.checks);
        return 1;
    }
    std::printf("test_native_report_digest_parts: ok (%ld checks)\n", tally.checks);
    return 0;
}
