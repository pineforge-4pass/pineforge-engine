// SPDX-License-Identifier: Apache-2.0
// A run's highest and lowest equity, its largest drawdown and run-up, its counts of won, lost
// and even trades, and what an open lot was worth at best and at worst are worked out when
// somebody reads them. A program that reads none of them has no step for them at a bar. One
// that reads them finds what it would find if they were taken at every bar: in the middle of
// a bar, at the second question, behind a fill, and behind a run that was broken off.
//
// The curve gets the points of bars that go by in one go, too, and a run without points takes
// their closes in one go. A program that asks in its call finds those of all bars before, and so
// does what it copies out of its run there. Asked at every bar, each is worked out once.
//
// The points of a flat book are all alike. The run keeps only their times, and they come into the
// list when somebody reads it.
//
// Only a library built with assertions counts the steps.
#include "fail_alloc_seam.hpp"
#include "native_current_fixture.hpp"
#include "../src/native_execution_consumer.hpp"
#include <pineforge/order_action.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {

constexpr int kBars = 600;

// Counts on this thread while it stands.
struct Watch {
    TradeWork work;
    TradeWork* before = std::exchange(TradeWork::active, &work);
    ~Watch() { TradeWork::active = before; }
};

enum class Asks { Never, Seldom, Always };
enum class Ends { Itself, Aborted, Thrown };

// The six extremes and the three counts, and behind them the best and the worst of each open lot.
using Answer = std::vector<double>;
constexpr std::size_t kNumbers = 9;
using Curve = std::vector<pf_equity_point_t>;
template<class Row>
bool same(const std::vector<Row>& a, const std::vector<Row>& b) {
    return a.size() == b.size() && (a.empty() || !std::memcmp(a.data(), b.data(), a.size() * sizeof(Row)));
}

double close_of(int bar) { return 100 + bar * bar % 17 - 5 * bar % 9; }

std::vector<Bar> feed(int count = kBars) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double open = close_of(i ? i - 1 : 0), close = close_of(i);
        bars.push_back({open, std::max(open, close) + 1, std::min(open, close) - 1, close, 1,
                        T + int64_t(i) * 60000});
    }
    return bars;
}

// Sends an order on nine bars of forty and lets the others go by. Before and behind its
// orders and behind each fill it comes past a place where it can ask.
class Program : public Host {
public:
    Program(Asks asks, Ends ends, bool marks = false) : asks_(asks), ends_(ends) {
        calculation = [this, marks](Host&) {
            place();
            trade();
            place();
            if (marks) CHECK(mark_native_report_point(current_bar_.timestamp));
            // In the middle of the quiet bars.
            if (calculations == 315 && ends_ == Ends::Aborted) request_abort();
            if (calculations == 315 && ends_ == Ends::Thrown) throw std::runtime_error("enough");
        };
        notification = [this](Host&, const no::ExecutionAppliedEvent&) { place(); };
    }

    Answer read() const {
        Answer out{max_equity_, min_equity_, max_drawdown_, max_runup_, max_drawdown_pct_,
                   max_runup_pct_, static_cast<double>(win_trades_count_),
                   static_cast<double>(loss_trades_count_), static_cast<double>(eventrades_count_)};
        for (const auto& lot : pyramid_entries_) {
            out.push_back(lot.max_runup);
            out.push_back(lot.max_drawdown);
        }
        return out;
    }

    // What the expression of a script can do with them: a cast, a sum, an argument.
    void in_a_script() const {
        const auto best = equity_extremes();
        CHECK(std::max(double(max_drawdown_), 0.0) == best.drawdown);
        CHECK(std::max(0.0, double(max_runup_)) == best.runup);
        CHECK(max_runup_ - max_drawdown_ * 2 + 1 == best.runup - best.drawdown * 2 + 1);
        CHECK(std::abs(max_drawdown_) == best.drawdown && std::isfinite(max_runup_));
        near(max_runup_, best.runup);
    }

    bool one_can_be_set() {
        return std::is_assignable_v<decltype((max_equity_)), double>
            || std::is_assignable_v<decltype((min_equity_)), double>
            || std::is_assignable_v<decltype((max_drawdown_)), double>
            || std::is_assignable_v<decltype((max_runup_)), double>
            || std::is_assignable_v<decltype((max_drawdown_pct_)), double>
            || std::is_assignable_v<decltype((max_runup_pct_)), double>
            || std::is_assignable_v<decltype((win_trades_count_)), int>
            || std::is_assignable_v<decltype((loss_trades_count_)), int>
            || std::is_assignable_v<decltype((eventrades_count_)), int>
            || std::is_assignable_v<decltype((equity_curve_)), std::vector<pf_equity_point_t>>
            || std::is_assignable_v<decltype((equity_curve_)), decltype(equity_curve_)>
            || std::is_assignable_v<decltype((equity_curve_[0])), pf_equity_point_t>
            || std::is_assignable_v<decltype((equity_curve_.back().equity)), double>
            || std::is_assignable_v<decltype(*equity_curve_.begin()), pf_equity_point_t>;
    }

    // The curve answers like a list of points, in each of the ways one can ask it.
    bool curve_is(const pf_equity_point_t* points, std::size_t count) {
        const std::vector<pf_equity_point_t>& list = equity_curve_;
        bool right = !equity_curve_.empty() && equity_curve_.size() == count && list.size() == count
            && list.data() == equity_curve_.data() && &equity_curve_.front() == &equity_curve_[0]
            && &equity_curve_.back() == &equity_curve_[count - 1];
        for (const auto& point : equity_curve_)
            right = right && !std::memcmp(&point, points++, sizeof point);
        return right;
    }

    std::map<int, Answer> answers; // by the number of the place

private:
    void place() {
        const int at = places_++;
        if (asks_ == Asks::Never || (asks_ == Asks::Seldom && at % 7 != 3)) return;
        const auto first = answers[at] = read();
        CHECK(same(read(), first));
    }

    void trade() {
        switch (calculations % 40) {
        case 1: put(*this, tx(2)); break;
        case 4: put(*this, tx(1)); break;     // a second lot
        case 7: put(*this, reduce(1)); break; // half of the first one
        case 10: put(*this, tx(-4)); break;   // two short
        case 13: put(*this, flat()); break;
        case 16: put(*this, tx(-1)); break;
        case 19: put(*this, tx(1)); break;    // the first time at the price it was sold at
        case 22: put(*this, tx(3)); break;
        case 25: put(*this, flat()); break;
        default: break;
        }
    }

    Asks asks_;
    Ends ends_;
    int places_ = 0;
};

struct Run {
    std::map<int, Answer> answers;
    Answer last;
    std::uint64_t moved, moved_when_asked; // before and behind the question after the run
    int calculations;
};

// A run whose program records the points itself takes the values at every bar. `room` is the
// number of points that stay in memory, 0 for all of them.
Run play(Asks asks, NativeReportPolicy policy, Ends ends = Ends::Itself, std::size_t room = 0) {
    Program program(asks, ends, policy == NativeReportPolicy::KernelRecordedAtHostMarks);
    auto terms = spec("values-when-read");
    terms.event_retention = NativeEventRetention::Window;
    terms.close_execution = NativeCloseExecution::NextEligiblePoint;
    terms.report_policy = policy;
    if (room) NativeExecutionConsumer::set_row_store_bytes(program, room * sizeof(pf_equity_point_t));
    REQUIRE(program.configure_native(terms).status == NativeSetupStatus::Applied);
    const auto bars = feed();
    Watch watch;
    program.run(bars.data(), kBars);
    const auto moved = watch.work.running_values;
    if (ends == Ends::Itself) completed(program);
    const auto last = program.read();
    const auto moved_when_asked = watch.work.running_values;
    program.in_a_script();
    return {std::move(program.answers), last, moved, moved_when_asked, program.calculations};
}

void nothing_for_nobody() {
    for (const auto policy : {NativeReportPolicy::KernelRecorded,
                              NativeReportPolicy::KernelRecordedAtHostMarks}) {
        const auto run = play(Asks::Never, policy);
        std::printf("%d bars, nobody asks: moved %llu times, want 0\n", kBars,
                    static_cast<unsigned long long>(run.moved));
        CHECK(run.answers.empty() && run.moved == 0);
    }
    // Each point is taken once, however often one asks.
    const auto asked = play(Asks::Always, NativeReportPolicy::KernelRecorded);
    std::printf("%zu questions: moved %llu times, want %d\n", 2 * asked.answers.size(),
                static_cast<unsigned long long>(asked.moved_when_asked), kBars);
    CHECK(asked.moved_when_asked == 0 || asked.moved_when_asked == kBars);
}

void the_same_answers() {
    const auto taken = play(Asks::Always, NativeReportPolicy::HostRecorded);
    const auto asked = play(Asks::Always, NativeReportPolicy::KernelRecorded);
    const auto seldom = play(Asks::Seldom, NativeReportPolicy::KernelRecorded);
    const auto never = play(Asks::Never, NativeReportPolicy::KernelRecorded);
    const auto filed = play(Asks::Seldom, NativeReportPolicy::KernelRecorded, Ends::Itself, 3);
    const auto marked = play(Asks::Never, NativeReportPolicy::KernelRecordedAtHostMarks);
    const auto closes = play(Asks::Seldom, NativeReportPolicy::HostRecorded);
    const auto silent = play(Asks::Never, NativeReportPolicy::HostRecorded);
    REQUIRE(taken.calculations == kBars && taken.answers.size() > 2u * kBars);
    REQUIRE(asked.answers.size() == taken.answers.size());
    REQUIRE(seldom.answers.size() > 2u * kBars / 7 && closes.answers.size() == seldom.answers.size());
    int wrong = 0;
    for (const auto* run : {&asked, &seldom, &filed, &closes})
        for (const auto& [at, answer] : run->answers) wrong += !same(answer, taken.answers.at(at));
    CHECK(!wrong);
    for (const auto* run : {&asked, &seldom, &never, &filed, &marked, &closes, &silent})
        CHECK(same(run->last, taken.last));
    // Every value has had something to do.
    CHECK(taken.last[0] > 10000 && taken.last[1] < taken.last[0]);
    CHECK(std::all_of(taken.last.begin() + 2, taken.last.begin() + kNumbers,
                      [](double x) { return x > 0; }));
    CHECK(std::any_of(taken.answers.begin(), taken.answers.end(),
                      [](const auto& row) { return row.second.size() == kNumbers + 4; }));
}

void behind_a_run_broken_off() {
    for (const auto ends : {Ends::Aborted, Ends::Thrown}) {
        const auto taken = play(Asks::Always, NativeReportPolicy::HostRecorded, ends);
        const auto asked = play(Asks::Always, NativeReportPolicy::KernelRecorded, ends);
        const auto never = play(Asks::Never, NativeReportPolicy::KernelRecorded, ends);
        const auto silent = play(Asks::Never, NativeReportPolicy::HostRecorded, ends);
        REQUIRE(taken.calculations >= 315 && taken.calculations < kBars);
        for (const auto* run : {&asked, &never, &silent})
            CHECK(run->calculations == taken.calculations && same(run->last, taken.last));
    }
}

void read_and_not_set() {
    Program program(Asks::Never, Ends::Itself);
    CHECK(!program.one_can_be_set());
    auto terms = spec("curve-when-read");
    terms.report_policy = NativeReportPolicy::KernelRecorded;
    REQUIRE(program.configure_native(terms).status == NativeSetupStatus::Applied);
    const auto bars = feed();
    program.run(bars.data(), kBars);
    completed(program);
    ReportC report{};
    program.fill_report(&report);
    CHECK(report.equity_curve_len == kBars);
    CHECK(program.curve_is(report.equity_curve, static_cast<std::size_t>(report.equity_curve_len)));
    BacktestEngine::free_report(&report);
}

// What a program can copy out of its run in its call.
struct Copy {
    Curve curve;
    Answer extremes;
    pineforge::detail::LotBook lots;
};

class Copying : public Host {
public:
    Copy copied() const {
        const auto curve = equity_curve_; // first, so that nobody has asked for anything before
        return {list(curve),
                {max_equity_, min_equity_, max_drawdown_, max_runup_, max_drawdown_pct_, max_runup_pct_},
                pyramid_entries_};
    }

private:
    static const Curve& list(const Curve& points) { return points; }
};

// Opens two units, adds one, closes one of the first two and lets all other bars go by. It
// reckons by hand what each lot was worth at best and at worst, and compares behind each fill
// and at one bar of `every`, or only behind the run with 0. At those bars it asks for the
// size of the curve and for the largest drawdown as well.
class Holder : public Copying {
public:
    Holder(double side, int every, int stops_at) : side_(side) {
        calculation = [this, side, every, stops_at](Host&) {
            passed(current_bar_);
            if (calculations == copies_at) {
                const Copy copy = copied();
                extremes = copy.extremes;
                points = copy.curve;
                compare(copy.lots);
            }
            if (every && calculations % every == 0) {
                compare();
                sizes.push_back(equity_curve_.size());
                const double drop = max_drawdown_;
                CHECK(drop == max_drawdown_);
            }
            if (calculations == 3) put(*this, tx(2 * side));
            if (calculations == 200) put(*this, tx(side));
            if (calculations == 203) quiet = *TradeWork::active;
            if (calculations == stops_at) throw std::runtime_error("enough");
            if (calculations == 399) {
                quiet.lot_values = TradeWork::active->lot_values - quiet.lot_values;
                quiet.curve_rows = TradeWork::active->curve_rows - quiet.curve_rows;
                quiet.running_values = TradeWork::active->running_values - quiet.running_values;
            }
            if (calculations == 400) put(*this, reduce(1));
        };
        notification = [this, every](Host&, const no::ExecutionAppliedEvent& fill) {
            filled(fill);
            if (every) compare();
        };
    }

    void compare() { compare(pyramid_entries_); }
    template<class Lots>
    void compare(Lots& lots) {
        bool right = lots.size() == by_hand_.size();
        for (std::size_t i = 0; right && i < by_hand_.size(); ++i) {
            const auto& lot = lots[i];
            const auto& hand = by_hand_[i];
            right = lot.price == hand.price && lot.qty == hand.units
                 && lot.max_runup == hand.best && lot.max_drawdown == hand.worst;
            if (!right && !wrong)
                std::printf("bar %d, lot %zu: %.17g and %.17g, by hand %.17g and %.17g\n", calculations,
                            i, lot.max_runup, lot.max_drawdown, hand.best, hand.worst);
        }
        wrong += !right;
    }

    const Curve& curve() const { return equity_curve_; }

    int wrong = 0;
    TradeWork quiet; // of 196 bars between two fills
    std::vector<std::size_t> sizes;
    int copies_at = 0;
    Answer extremes; // of the copy, and its curve
    Curve points;

private:
    struct Lot {
        double price, units, best = 0, worst = 0;
    };

    // Each bar opens where the last one closed, so a fill at the opening shows no new price.
    void filled(const no::ExecutionAppliedEvent& fill) {
        if (fill.opened_units != 0) {
            by_hand_.push_back({fill.resolved_price, std::abs(fill.opened_units)});
        } else { // one of the first two units goes, and half of what they have seen
            auto& first = by_hand_.front();
            first = {first.price, first.units / 2, first.best / 2, first.worst / 2};
        }
    }

    void passed(const Bar& bar) {
        for (auto& lot : by_hand_) {
            const double above = (bar.high - lot.price) * lot.units;
            const double below = (lot.price - bar.low) * lot.units;
            lot.best = std::max(lot.best, side_ > 0 ? above : below);
            lot.worst = std::max(lot.worst, side_ > 0 ? below : above);
        }
    }

    double side_;
    std::vector<Lot> by_hand_;
};

// It hears its inputs as well. Of such a run no bars go by together, so what this test asks for is
// taken at every one of them.
template<class Program>
struct Walked : Program {
    using Program::Program;
    int inputs = 0; // an empty function could be taken for the engine's own
    void on_native_input(const Bar&, const NativeInputContext&) override { ++inputs; }
};

// With `most_lost` the run has a limit for its losses.
void go(Host& program, NativeReportPolicy policy, int bars = kBars,
        NativeEventRetention kept = NativeEventRetention::Window, const std::vector<Bar>& all = feed(),
        double most_lost = 0) {
    auto terms = spec("lots-when-read");
    terms.event_retention = kept;
    terms.close_execution = NativeCloseExecution::NextEligiblePoint;
    terms.report_policy = policy;
    if (most_lost > 0) terms.risk.emplace().max_drawdown = NativeLossLimit{most_lost, false};
    REQUIRE(program.configure_native(terms).status == NativeSetupStatus::Applied);
    program.run(all.data(), bars);
}

Curve hold(NativeReportPolicy policy, double side, int every, int stops_at) {
    Holder program(side, every, stops_at);
    Watch watch;
    go(program, policy);
    CHECK(program.calculations == (stops_at ? stops_at : kBars));
    const auto before = watch.work.lot_values;
    program.compare();
    const auto asked = watch.work.lot_values;
    program.compare();
    CHECK(program.lots().size() == 2 && !program.wrong);
    CHECK(asked - before <= 2 && watch.work.lot_values == asked);
    const bool kept = policy == NativeReportPolicy::KernelRecorded;
    for (std::size_t i = 0; i < program.sizes.size(); ++i)
        CHECK(program.sizes[i] == (kept ? (i + 1) * every - 1 : 0));
    if (every > 1 || stops_at) return program.curve();
    // The first of the bars that go by one behind the other makes its point alone, or takes its
    // close alone in a run without points. Asked at each of them, a lot and a point come once a bar.
    const auto& quiet = program.quiet;
    const unsigned lots = every ? 2 * 196 : 0, points = every ? 196 : 2;
    std::printf("196 bars, %s: lots worked out %llu times, %u at most; %llu points made and %llu closes "
                "taken, %u at most\n", every ? "asked at each" : "nobody asks",
                static_cast<unsigned long long>(quiet.lot_values), lots,
                static_cast<unsigned long long>(quiet.curve_rows),
                static_cast<unsigned long long>(quiet.running_values), points);
    CHECK(quiet.lot_values <= lots && quiet.curve_rows <= points && quiet.running_values <= points);
    CHECK(program.curve().size() == (kept ? std::size_t{kBars} : 0));
    return program.curve();
}

void the_open_lots() {
    for (const auto policy : {NativeReportPolicy::HostRecorded, NativeReportPolicy::KernelRecorded})
        for (const double side : {1.0, -1.0})
            for (const int stops_at : {0, 300}) {
                const auto never = hold(policy, side, 0, stops_at);
                for (const int every : {1, 7}) CHECK(same(hold(policy, side, every, stops_at), never));
            }
}

// Takes an equity of its own in its call, higher than all others, and asks for the largest
// drawdown from then on. The close of that bar and all behind it count from there.
class Taker : public Host {
public:
    explicit Taker(bool holds) {
        calculation = [this, holds](Host&) {
            if (holds && calculations == 3) put(*this, tx(1));
            if (calculations > 100 && calculations % 7 == 0) drops.push_back(max_drawdown_);
            if (calculations == 100) fold_closing_equity(12000);
        };
    }

    Answer drops;
};

void an_equity_of_its_own() {
    for (const auto policy : {NativeReportPolicy::HostRecorded, NativeReportPolicy::KernelRecorded})
        for (const bool holds : {false, true}) {
            Taker program(holds);
            Walked<Taker> walked(holds);
            go(program, policy);
            go(walked, policy, kBars, NativeEventRetention::Full);
            completed(program);
            completed(walked);
            REQUIRE(walked.drops.size() == 71 && walked.drops.front() > 1900);
            CHECK(same(program.drops, walked.drops));
        }
}

// Gives a curve of its own more room than may stay in memory. Behind the close of that bar the
// engine takes it back, and the allocation for that fails.
class Crowded : public Host {
public:
    static constexpr std::size_t room = 8;

    explicit Crowded(bool fails) {
        calculation = [this, fails](Host&) {
            if (calculations == 3) put(*this, tx(1));
            if (calculations != 200 || !fails) return;
            equity_curve_.reserve(2 * room);
            fail_alloc::arm(1);
        };
        NativeExecutionConsumer::set_row_store_bytes(*this, room * sizeof(pf_equity_point_t));
    }

    Answer extremes() const { return {max_equity_, min_equity_, max_drawdown_, max_runup_}; }
};

// The run ends there, and its last close is in the extremes like that of a run which ends well.
void a_failure_behind_a_close() {
    auto bars = feed();
    bars[199].close = bars[200].open = 20; // the lowest of all
    bars[199].low = bars[200].low = 19;
    Crowded program(true), whole(false);
    go(program, NativeReportPolicy::HostRecorded, kBars, NativeEventRetention::Window, bars);
    CHECK(fail_alloc::disarm() && program.calculations == 200 && !program.last_error().empty());
    go(whole, NativeReportPolicy::HostRecorded, 200, NativeEventRetention::Window, bars);
    completed(whole);
    CHECK(whole.extremes()[2] > 70 && same(program.extremes(), whole.extremes()));
}

// A program copies its curve, its extremes and its lots in the middle of bars that go by, before it
// has asked anything. They are as far as in a run that ends with the bar before and has walked all
// of its bars, and the program's own run goes on as if nothing had been.
void in_the_middle() {
    for (const auto policy : {NativeReportPolicy::HostRecorded, NativeReportPolicy::KernelRecorded}) {
        Watch watch; // the program reads its counts
        Holder alone(1, 0, 0);
        go(alone, policy);
        for (const int at : {6, 7, 8, 300}) {
            Holder program(1, 0, 0);
            Walked<Holder> before(1, 0, 0);
            program.copies_at = at;
            go(program, policy);
            go(before, policy, at - 1, NativeEventRetention::Full);
            completed(program);
            completed(before);
            CHECK(!program.wrong && same(program.extremes, before.copied().extremes)
                  && same(program.points, before.curve()));
            CHECK(same(program.copied().extremes, alone.copied().extremes)
                  && same(program.curve(), alone.curve()));
        }
    }
}

enum class Reads { Nothing, Length, Extremes, Last, List, Copied };

// Its book is flat but for three bars in the middle, or all the time. It reads at one bar of
// `every`.
class Flat : public Copying {
public:
    Flat(Reads reads, int every, bool trades) {
        calculation = [this, reads, every, trades](Host&) {
            if (every && calculations % every == 0)
                for (const double number : read(reads)) answers.push_back(number);
            if (calculations == 40) { // a flat book asks for no price
                current_bar_.close += 5;
                current_bar_.timestamp += 7;
            }
            if (trades && calculations == 300) put(*this, tx(1));
            if (trades && calculations == 303) put(*this, flat());
        };
    }

    const Curve& curve() const { return equity_curve_; }

    Answer answers; // one behind the other
    int runs = 0;

private:
    static Answer behind(Answer numbers, const Curve& points) {
        for (const auto& point : points)
            for (const double number : {static_cast<double>(point.time_ms), point.equity, point.open_profit})
                numbers.push_back(number);
        return numbers;
    }

    Answer read(Reads reads) const {
        switch (reads) {
        case Reads::Length: return {static_cast<double>(equity_curve_.size())};
        case Reads::Extremes: return {max_equity_, min_equity_, max_drawdown_, max_runup_};
        case Reads::Last: return equity_curve_.empty() ? Answer{} : behind({}, {equity_curve_.back()});
        case Reads::List: return behind({}, equity_curve_);
        case Reads::Copied: {
            const Copy copy = copied();
            return behind(copy.extremes, copy.curve);
        }
        case Reads::Nothing: break;
        }
        return {};
    }
};

Curve reported(Host& program) {
    ReportC report{};
    program.fill_report(&report);
    const Curve points(report.equity_curve, report.equity_curve + report.equity_curve_len);
    BacktestEngine::free_report(&report);
    return points;
}

struct FlatRun {
    Answer answers;
    Curve report, curve;
    std::uint64_t listed; // points that came into the list before anybody has read it behind the run
};

// `room` is as in `play`.
void go(Flat& program, const std::vector<Bar>& bars, NativeEventRetention kept, std::size_t room = 0) {
    auto terms = spec("flat-when-read");
    terms.identity.run_number = ++program.runs; // each run of a host has a higher one
    terms.event_retention = kept;
    terms.close_execution = NativeCloseExecution::NextEligiblePoint;
    terms.report_policy = NativeReportPolicy::KernelRecorded;
    if (room) NativeExecutionConsumer::set_row_store_bytes(program, room * sizeof(pf_equity_point_t));
    REQUIRE(program.configure_native(terms).status == NativeSetupStatus::Applied);
    program.calculations = 0;
    program.answers.clear();
    program.run(bars.data(), static_cast<int>(bars.size()));
    completed(program);
}

FlatRun run_flat(Flat& program, const std::vector<Bar>& bars, NativeEventRetention kept,
                 std::size_t room = 0) {
    Watch watch;
    go(program, bars, kept, room);
    auto report = reported(program);
    CHECK(same(reported(program), report));
    const auto listed = watch.work.curve_rows;
    auto curve = program.curve();
    CHECK(same(reported(program), report));
    return {program.answers, std::move(report), std::move(curve), listed};
}

void a_flat_book() {
    const std::pair<Reads, int> all[] = {{Reads::Nothing, 0}, {Reads::Length, 1}, {Reads::Extremes, 1},
                                         {Reads::Last, 1}, {Reads::Last, 7}, {Reads::List, 50},
                                         {Reads::Copied, 50}};
    auto bars = feed(); // with two gaps, the second one over night
    for (int i = 150; i < kBars; ++i) bars[i].timestamp += i < 450 ? 7 * 60000 : 24 * 3600000;
    for (const bool trades : {false, true}) {
        for (const auto& [reads, every] : all) {
            Walked<Flat> walks(reads, every, trades);
            Flat program(reads, every, trades);
            const auto walked = run_flat(walks, bars, NativeEventRetention::Full);
            REQUIRE(walked.report.size() == kBars && same(walked.curve, walked.report));
            REQUIRE(walked.answers.empty() == (reads == Reads::Nothing));
            for (int turn = 0; turn < 2; ++turn) { // the second run finds nothing of the first one
                const auto run = run_flat(program, bars, NativeEventRetention::Window);
                CHECK(same(run.answers, walked.answers) && same(run.report, walked.report)
                      && same(run.curve, walked.curve));
                if (reads != Reads::Nothing && reads != Reads::Length && reads != Reads::Extremes) continue;
                // The first bars come into the list, and all others in front of an open lot.
                const unsigned most = trades ? 310 : 3;
                std::printf("%d bars, the list is not read: %llu points in it, %u at most\n", kBars,
                            static_cast<unsigned long long>(run.listed), most);
                CHECK(run.listed <= most);
            }
        }
        Walked<Flat> walks(Reads::Nothing, 0, trades);
        Flat program(Reads::Nothing, 0, trades);
        CHECK(same(run_flat(program, bars, NativeEventRetention::Window, 3).report,
                   run_flat(walks, bars, NativeEventRetention::Full).report));
        // Nobody has read the list of the first run when a shorter second one begins.
        Flat again(Reads::Nothing, 0, trades);
        go(again, bars, NativeEventRetention::Window);
        const std::vector<Bar> fewer(bars.begin(), bars.begin() + 320);
        const auto second = run_flat(again, fewer, NativeEventRetention::Window);
        CHECK(same(second.report, second.curve)
              && same(second.report, run_flat(walks, fewer, NativeEventRetention::Full).report));
    }
}

// Behind the first twenty bars each one has a gap, so the time of each would be kept alone. That
// ends at a number that no memory feels, and from there on the points go into the list.
void a_gap_behind_every_bar() {
    constexpr int many = 4500;
    auto bars = feed(many);
    for (int i = 20; i < many; ++i) bars[i].timestamp += int64_t(i - 19) * 60000;
    Walked<Flat> walks(Reads::Nothing, 0, false);
    const auto walked = run_flat(walks, bars, NativeEventRetention::Full);
    REQUIRE(walked.report.size() == many);
    for (const std::size_t room : {0, 3, 100}) {
        Flat program(Reads::Nothing, 0, false);
        const auto run = run_flat(program, bars, NativeEventRetention::Window, room);
        CHECK(same(run.report, walked.report));
        CHECK(run.listed == 0 || run.listed == many);
    }
}

// Three bars bring a hundred openings each, and two of them a sale of one and a half lots in
// between, all at the opening of a bar that lies far from the last close. Every open lot looks
// at the price of each fill. This one reckons that by hand, and compares behind each fill and
// each bar or only behind the run.
class Crowd : public Host {
public:
    Crowd(double side, bool asks) : side_(side) {
        calculation = [this, side, asks](Host&) {
            look(current_bar_.low, current_bar_.high, by_hand_.size());
            if (asks) compare();
            if (calculations % 10 != 3 || calculations > 30) return;
            for (int i = 0; i < 50; ++i) put(*this, tx(side));
            if (calculations > 10) put(*this, reduce(1.5));
            for (int i = 0; i < 50; ++i) put(*this, tx(side));
        };
        notification = [this, asks](Host&, const no::ExecutionAppliedEvent& fill) {
            sell(std::abs(fill.closed_units));
            const auto before = by_hand_.size();
            if (fill.opened_units != 0) by_hand_.push_back({fill.resolved_price, 1});
            look(fill.resolved_price, fill.resolved_price, before);
            if (asks && lots().size() == by_hand_.size()) compare();
        };
    }

    void compare() {
        const auto& book = lots();
        bool right = book.size() == by_hand_.size();
        for (std::size_t i = 0; right && i < by_hand_.size(); ++i)
            right = book[i].price == by_hand_[i].price && book[i].qty == by_hand_[i].units
                 && book[i].max_runup == by_hand_[i].best && book[i].max_drawdown == by_hand_[i].worst;
        wrong += !right;
    }

    int wrong = 0;

private:
    struct Lot {
        double price, units, best = 0, worst = 0;
    };

    void sell(double units) {
        while (units > 0) {
            auto& first = by_hand_.front();
            const double share = 1 - std::min(1.0, units / first.units);
            units -= first.units * (1 - share);
            first = {first.price, first.units * share, first.best * share, first.worst * share};
            if (!share) by_hand_.erase(by_hand_.begin());
        }
    }

    void look(double low, double high, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            auto& lot = by_hand_[i];
            const double above = (high - lot.price) * lot.units, below = (lot.price - low) * lot.units;
            lot.best = std::max(lot.best, side_ > 0 ? above : below);
            lot.worst = std::max(lot.worst, side_ > 0 ? below : above);
        }
    }

    double side_;
    std::vector<Lot> by_hand_;
};

void many_fills_at_one_price() {
    std::vector<Bar> bars;
    for (int i = 0; i < 40; ++i) {
        const double open = 100 + i * 7 % 23 - i * 5 % 11;
        bars.push_back({open, open + 2, open - 3, open + 1, 1, T + int64_t(i) * 60000});
    }
    for (const auto policy : {NativeReportPolicy::HostRecorded, NativeReportPolicy::KernelRecorded})
        for (const double side : {1.0, -1.0})
            for (const bool asks : {true, false}) {
                Crowd program(side, asks);
                auto terms = spec("lots-at-one-price");
                terms.initial_capital = 1e9;
                terms.event_retention = NativeEventRetention::Window;
                terms.close_execution = NativeCloseExecution::NextEligiblePoint;
                terms.report_policy = policy;
                REQUIRE(program.configure_native(terms).status == NativeSetupStatus::Applied);
                Watch watch;
                program.run(bars.data(), static_cast<int>(bars.size()));
                const auto looks = watch.work.lot_values;
                program.compare();
                CHECK(program.last_error().empty() && program.lots().size() == 297 && !program.wrong);
                if (asks) continue;
                // Each of these bars has a few looks for every lot, however many orders fill there: at
                // the bars before, at the price of the fills and behind the sale that leaves half a
                // lot. A build with assertions proves the bars that went by, which takes some more.
                // Ten for each lot are plenty. A look at every fill makes over 40,000 in all.
                constexpr unsigned most = 10 * (100 + 199 + 297); // the lots behind each of the three
                std::printf("300 lots opened on three bars: worked out %llu times, %u at most\n",
                            static_cast<unsigned long long>(looks), most);
                CHECK(looks <= most);
            }
}

// Sends its one order anew at every bar: to buy at 94, and behind that trade to sell at 114. So
// each trade lies behind bars that went by with an order in their call, and others follow it. It
// looks at its position itself, so the run need not tell it of a trade.
class Sender : public Host {
public:
    Sender(bool hears, int every) {
        if (!hears)
            NativeExecutionConsumer::bound(*this).declare_hook(NativeExecutionConsumer::HostHook::Applied,
                                                               false);
        calculation = [this, every](Host&) {
            if (every && calculations % every == 0) ask();
            const bool holds = position_side_ != PositionSide::FLAT;
            auto order = tx(holds ? -1 : 1);
            order.trigger = no::Limit{holds ? 114.0 : 94.0};
            if (sent_ && holds == held_) sent_ = replace(*sent_, order).successor;
            else sent_ = put(*this, order);
            CHECK(sent_.has_value());
            held_ = holds;
        };
    }

    void ask() {
        for (const double number : {double(max_equity_), double(min_equity_), double(max_drawdown_),
                                    double(max_runup_), double(win_trades_count_), double(loss_trades_count_),
                                    double(bars_in_market_), double(equity_curve_.size())})
            answers.push_back(number);
        for (const auto& lot : pyramid_entries_)
            for (const double number : {double(lot.max_runup), double(lot.max_drawdown)})
                answers.push_back(number);
    }
    const Curve& curve() const { return equity_curve_; }

    Answer answers; // one behind the other

private:
    std::optional<no::RequestHandle> sent_;
    bool held_ = false;
};

// The bars before a trade have their points and closes with the book as it was, and those behind it
// with the new one. A limit for the losses of the run, which is never near, changes nothing in it.
void a_trade_behind_orders() {
    const std::pair<int, double> all[] = {{0, 0.0}, {7, 0.0}, {7, 5000.0}};
    for (const auto policy : {NativeReportPolicy::HostRecorded, NativeReportPolicy::KernelRecorded})
        for (const bool hears : {true, false})
            for (const auto& [every, most_lost] : all) {
                Sender program(hears, every);
                Walked<Sender> walked(hears, every);
                Watch watch;
                go(program, policy, kBars, NativeEventRetention::Window, feed(), most_lost);
                const auto by = watch.work.order_bars;
                const bool counts = watch.work.journal_steps != 0;
                go(walked, policy, kBars, NativeEventRetention::Full, feed(), most_lost);
                completed(program);
                completed(walked);
                program.ask();
                walked.ask();
                std::printf("%d bars with an order at each: %llu went by, %zu trades closed\n", kBars,
                            static_cast<unsigned long long>(by), walked.rows().size());
                REQUIRE(walked.rows().size() > 30);
                CHECK(by >= (counts ? 300U : 0U));
                CHECK(same(program.answers, walked.answers) && same(program.curve(), walked.curve()));
            }
}

} // namespace

int main() {
    test("nothing for nobody", nothing_for_nobody);
    test("the same answers", the_same_answers);
    test("behind a run broken off", behind_a_run_broken_off);
    test("read and not set", read_and_not_set);
    test("the open lots", the_open_lots);
    test("an equity of its own", an_equity_of_its_own);
    test("a failure behind a close", a_failure_behind_a_close);
    test("in the middle", in_the_middle);
    test("a flat book", a_flat_book);
    test("a gap behind every bar", a_gap_behind_every_bar);
    test("many fills at one price", many_fills_at_one_price);
    test("a trade behind orders", a_trade_behind_orders);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
