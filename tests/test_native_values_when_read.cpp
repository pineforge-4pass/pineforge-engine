// SPDX-License-Identifier: Apache-2.0
// A run's highest and lowest equity, its largest drawdown and run-up, its counts of won, lost
// and even trades, and what an open lot was worth at best and at worst are worked out when
// somebody reads them. A program that reads none of them has no step for them at a bar. One
// that reads them finds what it would find if they were taken at every bar: in the middle of
// a bar, at the second question, behind a fill, and behind a run that was broken off.
//
// Only a library built with assertions counts the steps.
#include "native_current_fixture.hpp"
#include "../src/native_execution_consumer.hpp"
#include <pineforge/order_action.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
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
bool same(const Answer& a, const Answer& b) {
    return a.size() == b.size() && !std::memcmp(a.data(), b.data(), a.size() * sizeof(double));
}

double close_of(int bar) { return 100 + bar * bar % 17 - 5 * bar % 9; }

std::vector<Bar> feed() {
    std::vector<Bar> bars;
    for (int i = 0; i < kBars; ++i) {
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
    REQUIRE(taken.calculations == kBars && taken.answers.size() > 2u * kBars);
    REQUIRE(asked.answers.size() == taken.answers.size());
    REQUIRE(seldom.answers.size() > 2u * kBars / 7);
    int wrong = 0;
    for (const auto* run : {&asked, &seldom, &filed})
        for (const auto& [at, answer] : run->answers) wrong += !same(answer, taken.answers.at(at));
    CHECK(!wrong);
    for (const auto* run : {&asked, &seldom, &never, &filed, &marked})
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
        REQUIRE(taken.calculations >= 315 && taken.calculations < kBars);
        for (const auto* run : {&asked, &never})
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

// Opens two units, adds one, closes one of the first two and lets all other bars go by. It
// reckons by hand what each lot was worth at best and at worst, and compares behind each fill
// and at one bar of `every`, or only behind the run with 0.
class Holder : public Host {
public:
    Holder(double side, int every, int stops_at) : side_(side) {
        calculation = [this, side, every, stops_at](Host&) {
            passed(current_bar_);
            if (every && calculations % every == 0) compare();
            if (calculations == 3) put(*this, tx(2 * side));
            if (calculations == 200) put(*this, tx(side));
            if (calculations == 202) worked_out = TradeWork::active->lot_values;
            if (calculations == stops_at) throw std::runtime_error("enough");
            if (calculations == 399) worked_out = TradeWork::active->lot_values - worked_out;
            if (calculations == 400) put(*this, reduce(1));
        };
        notification = [this, every](Host&, const no::ExecutionAppliedEvent& fill) {
            filled(fill);
            if (every) compare();
        };
    }

    void compare() {
        bool right = pyramid_entries_.size() == by_hand_.size();
        for (std::size_t i = 0; right && i < by_hand_.size(); ++i) {
            const auto& lot = pyramid_entries_[i];
            const auto& hand = by_hand_[i];
            right = lot.price == hand.price && lot.qty == hand.units
                 && lot.max_runup == hand.best && lot.max_drawdown == hand.worst;
            if (!right && !wrong)
                std::printf("bar %d, lot %zu: %.17g and %.17g, by hand %.17g and %.17g\n", calculations,
                            i, lot.max_runup, lot.max_drawdown, hand.best, hand.worst);
        }
        wrong += !right;
    }

    int wrong = 0;
    std::uint64_t worked_out = 0; // in the 197 bars between two fills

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

void hold(NativeReportPolicy policy, double side, int every, int stops_at) {
    Holder program(side, every, stops_at);
    auto terms = spec("lots-when-read");
    terms.event_retention = NativeEventRetention::Window;
    terms.close_execution = NativeCloseExecution::NextEligiblePoint;
    terms.report_policy = policy;
    REQUIRE(program.configure_native(terms).status == NativeSetupStatus::Applied);
    const auto bars = feed();
    Watch watch;
    program.run(bars.data(), kBars);
    CHECK(program.calculations == (stops_at ? stops_at : kBars));
    const auto before = watch.work.lot_values;
    program.compare();
    const auto asked = watch.work.lot_values;
    program.compare();
    CHECK(program.lots().size() == 2 && !program.wrong);
    CHECK(asked - before <= 2 && watch.work.lot_values == asked);
    if (every || stops_at) return;
    std::printf("197 bars, nobody asks: worked out %llu times, want 0\n",
                static_cast<unsigned long long>(program.worked_out));
    CHECK(!program.worked_out);
}

void the_open_lots() {
    for (const auto policy : {NativeReportPolicy::HostRecorded, NativeReportPolicy::KernelRecorded})
        for (const double side : {1.0, -1.0})
            for (const int every : {0, 1, 7})
                for (const int stops_at : {0, 300}) hold(policy, side, every, stops_at);
}

} // namespace

int main() {
    test("nothing for nobody", nothing_for_nobody);
    test("the same answers", the_same_answers);
    test("behind a run broken off", behind_a_run_broken_off);
    test("read and not set", read_and_not_set);
    test("the open lots", the_open_lots);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
